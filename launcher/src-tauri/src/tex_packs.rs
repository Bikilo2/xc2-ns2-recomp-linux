// SPDX-License-Identifier: GPL-3.0-or-later
//! MO2-style Texture Packs manager backend for `<game_dir>/tex_override/`:
//! - Discovers pack folders (skipping `.`-prefixed and `_disabled`/`.disabled` folders),
//!   optional `pack.json` metadata, and `<16hex>*.{dds,png}` texture overrides.
//! - Reads and atomically writes `_order.json` (`{"order": [...], "disabled": [...]}`) where
//!   index 0 is highest priority (top of list wins conflicts, matching `mods.rs` and `nvn_replay.cpp`).
//! - Detects per-hash conflicts across enabled packs (wins/loses + peer folder).
//! - Parses the latest game launch log for `T3 tex_override:` scan/hit/error lines to drive
//!   each pack's traffic-light health indicator (`green` | `yellow` | `red` | `off`).
//! - Imports `.zip`, `.7z`, or folder texture packs with smart wrapper unwrapping and validation.

use crate::mod_import::{copy_dir_merge, extract_7z_via_tar, extract_zip, sanitize_mod_name};
use crate::settings::write_atomic;
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, HashMap, HashSet};
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::{SystemTime, UNIX_EPOCH};

pub const ORDER_FILE: &str = "_order.json";
pub const ORDER_BACKUP_FILE: &str = "_order.prev.json";
const MAX_CONFLICT_SAMPLES_PER_PACK: usize = 60;
const MAX_ERROR_SAMPLES_PER_PACK: usize = 10;

#[derive(Serialize, Deserialize, Clone)]
pub struct SpecAuditIssue {
    pub level: String,
    pub file: String,
    pub msg_en: String,
    pub msg_zh: String,
}

#[derive(Serialize, Deserialize, Clone)]
pub struct SpecAuditCheck {
    pub id: String,
    pub title_en: String,
    pub title_zh: String,
    pub status: String,
    pub summary_en: String,
    pub summary_zh: String,
    #[serde(default)]
    pub issues: Vec<SpecAuditIssue>,
}

#[derive(Serialize, Deserialize, Clone, Default)]
#[serde(default)]
pub struct SpecAuditSummary {
    pub files: usize,
    pub dds: usize,
    pub png: usize,
    pub hashes: usize,
    pub est_vram_mb: f64,
    pub pass: usize,
    pub warn: usize,
    pub fail: usize,
    pub char_risk_count: usize,
    pub semantic_tags: Vec<String>,
}

#[derive(Serialize, Deserialize, Clone)]
pub struct PackSpecAuditReport {
    pub ok: bool,
    #[serde(default)]
    pub error: Option<String>,
    #[serde(default)]
    pub pack_dir: String,
    #[serde(default)]
    pub pack_name: String,
    #[serde(default)]
    pub summary: SpecAuditSummary,
    #[serde(default)]
    pub checks: Vec<SpecAuditCheck>,
}

#[derive(Serialize, Deserialize, Clone, Default)]
#[serde(default)]
pub struct TexPackOrderFile {
    pub order: Vec<String>,
    pub disabled: Vec<String>,
}

#[derive(Serialize, Clone, Default)]
pub struct TexPackMeta {
    pub name: String,
    pub version: String,
    pub author: String,
    pub description: String,
    pub map_res: String,
    pub enabled: bool,
    pub priority: i32,
}

#[derive(Serialize, Clone)]
pub struct TexPackConflict {
    pub hash: String,
    pub file: String,
    /// "wins" | "loses"
    pub role: String,
    pub peer: String,
}

#[derive(Serialize, Clone, Default)]
pub struct TexPackRuntimeStatus {
    pub indexed: bool,
    pub indexed_files: usize,
    pub hits: usize,
    pub hit_dds: usize,
    pub hit_png: usize,
    pub errors: usize,
    pub error_samples: Vec<String>,
}

#[derive(Serialize, Clone)]
pub struct TexPackItem {
    pub folder: String,
    pub enabled: bool,
    pub rank: usize,
    pub meta: Option<TexPackMeta>,
    pub meta_error: Option<String>,
    pub dds_count: usize,
    pub png_count: usize,
    pub unique_hashes: usize,
    pub total_bytes: u64,
    /// Traffic-light health indicator: "green" | "yellow" | "red" | "off"
    pub health: String,
    /// "active" | "partial" | "indexed" | "not_verified" | "error" | "empty" | "disabled"
    pub health_reason: String,
    pub runtime_status: TexPackRuntimeStatus,
    pub conflict_count: usize,
    pub conflicts: Vec<TexPackConflict>,
}

#[derive(Serialize, Clone)]
pub struct TexPacksSnapshot {
    pub tex_dir: String,
    pub game_running: bool,
    pub can_rollback: bool,
    pub root_loose_count: usize,
    pub total_unique_hashes: usize,
    pub total_conflicts: usize,
    pub packs: Vec<TexPackItem>,
}

#[derive(Serialize, Clone)]
pub struct ImportTexPackResult {
    pub folder: String,
    pub dds_count: usize,
    pub png_count: usize,
    pub auto_disabled: bool,
    pub audit: Option<PackSpecAuditReport>,
    pub warnings: Vec<String>,
    pub snapshot: TexPacksSnapshot,
}

#[derive(Serialize, Clone)]
pub struct DeleteTexPackResult {
    pub deleted: String,
    pub snapshot: TexPacksSnapshot,
}

#[derive(Serialize, Clone)]
pub struct TexPackLogView {
    pub file: String,
    pub lines: Vec<String>,
    pub total_matched: usize,
}

#[derive(Deserialize, Default)]
#[serde(default)]
pub struct SaveTexPacksStateInput {
    pub order: Vec<String>,
    pub disabled: Vec<String>,
}

/// Matches C++ `parse_hex16_prefix` in `nvn_replay.cpp`:
/// stem must start with 16 ASCII hex digits, optionally followed by `_`, `-`, or `.`.
pub fn parse_hex16_prefix(stem: &str) -> Option<String> {
    let bytes = stem.as_bytes();
    if bytes.len() < 16 {
        return None;
    }
    if !bytes[..16].iter().all(|b| b.is_ascii_hexdigit()) {
        return None;
    }
    if bytes.len() > 16 && !matches!(bytes[16], b'_' | b'-' | b'.') {
        return None;
    }
    Some(stem[..16].to_ascii_lowercase())
}

fn is_skipped_pack_dir_name(name: &str) -> bool {
    if name.is_empty() || name.starts_with('.') {
        return true;
    }
    let low = name.to_ascii_lowercase();
    low.ends_with("_disabled") || low.ends_with(".disabled")
}

fn value_as_string(v: &serde_json::Value) -> Option<String> {
    match v {
        serde_json::Value::String(s) => Some(s.clone()),
        serde_json::Value::Bool(b) => Some(if *b { "true" } else { "false" }.to_string()),
        serde_json::Value::Number(n) => Some(n.to_string()),
        _ => None,
    }
}

fn parse_pack_json(pack_dir: &Path) -> (Option<TexPackMeta>, Option<String>) {
    let path = pack_dir.join("pack.json");
    if !path.is_file() {
        return (None, None);
    }
    let text = match fs::read_to_string(&path) {
        Ok(t) => t,
        Err(e) => return (None, Some(format!("Cannot read pack.json: {e}"))),
    };
    let root: serde_json::Value = match serde_json::from_str(text.trim_start_matches('\u{feff}')) {
        Ok(v) => v,
        Err(e) => return (None, Some(format!("Invalid pack.json: {e}"))),
    };
    let Some(obj) = root.as_object() else {
        return (None, Some("pack.json must be a JSON object".into()));
    };
    let s = |k: &str| obj.get(k).and_then(value_as_string).unwrap_or_default().trim().to_string();
    let desc = {
        let d = s("description");
        if d.is_empty() { s("notes") } else { d }
    };
    let enabled = obj.get("enabled").and_then(|v| v.as_bool()).unwrap_or(true);
    let priority = obj
        .get("priority")
        .and_then(|v| v.as_i64())
        .map(|v| v.clamp(-100_000, 100_000) as i32)
        .unwrap_or(0);
    (
        Some(TexPackMeta {
            name: s("name"),
            version: s("version"),
            author: s("author"),
            description: desc,
            map_res: s("map_res"),
            enabled,
            priority,
        }),
        None,
    )
}

fn read_order_file(tex_dir: &Path) -> Option<TexPackOrderFile> {
    let p = tex_dir.join(ORDER_FILE);
    let text = fs::read_to_string(p).ok()?;
    serde_json::from_str(text.trim_start_matches('\u{feff}')).ok()
}

fn backup_order_file(tex_dir: &Path) {
    let cur = tex_dir.join(ORDER_FILE);
    if let Ok(text) = fs::read_to_string(&cur) {
        let _ = write_atomic(&tex_dir.join(ORDER_BACKUP_FILE), &text);
    }
}

fn write_order_file(tex_dir: &Path, order: &TexPackOrderFile) -> Result<(), String> {
    fs::create_dir_all(tex_dir).map_err(|e| format!("cannot create {}: {e}", tex_dir.display()))?;
    backup_order_file(tex_dir);
    let json = serde_json::to_string_pretty(order).map_err(|e| format!("cannot serialize _order.json: {e}"))?;
    write_atomic(&tex_dir.join(ORDER_FILE), &(json + "\n"))
}

/// Runs `tools/pbr/pack_spec.py validate <pack_dir> --json` (with optional `hash_dict.json` and
/// `semantic_mat.bin` from `scene_scan_dir`) and parses the structured 6-point audit report.
pub fn run_pack_spec_audit(
    python: &Path,
    pack_spec_script: &Path,
    pack_dir: &Path,
    scene_scan_dir: &Path,
) -> Result<PackSpecAuditReport, String> {
    if !pack_spec_script.is_file() {
        return Err(format!("pack_spec.py not found at {}", pack_spec_script.display()));
    }
    if !pack_dir.is_dir() {
        return Err(format!("Texture pack folder not found: {}", pack_dir.display()));
    }
    let mut cmd = Command::new(python);
    cmd.arg(pack_spec_script).arg("validate").arg(pack_dir).arg("--json");
    let hdict = scene_scan_dir.join("hash_dict.json");
    if hdict.is_file() {
        cmd.arg("--dict").arg(&hdict);
    }
    let sem = scene_scan_dir.join("semantic_mat.bin");
    if sem.is_file() {
        cmd.arg("--semantic").arg(&sem);
    }
    crate::setup::host_env(&mut cmd);
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        cmd.creation_flags(0x08000000); // CREATE_NO_WINDOW
    }
    let out = cmd
        .output()
        .map_err(|e| format!("Failed to run {}: {e}", python.display()))?;
    let stdout = String::from_utf8_lossy(&out.stdout).trim().to_string();
    if stdout.is_empty() {
        let stderr = String::from_utf8_lossy(&out.stderr).trim().to_string();
        return Err(if stderr.is_empty() {
            format!("pack_spec.py returned empty output (exit {:?})", out.status.code())
        } else {
            format!("pack_spec.py failed: {stderr}")
        });
    }
    serde_json::from_str::<PackSpecAuditReport>(&stdout)
        .map_err(|e| format!("Failed to parse pack_spec.py JSON: {e}"))
}

/// Triggers live `tex_override` hot reload in the running game via `scene_scan/workbench_cmd.json`.
pub fn trigger_live_tex_reload(scene_scan_dir: &Path) -> Result<(), String> {
    fs::create_dir_all(scene_scan_dir)
        .map_err(|e| format!("cannot create {}: {e}", scene_scan_dir.display()))?;
    let ts = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis())
        .unwrap_or(0);
    let payload = format!("{{\"action\":\"reload\",\"ts\":{ts}}}\n");
    write_atomic(&scene_scan_dir.join("workbench_cmd.json"), &payload)
}

/// Restores the previous `_order.prev.json` snapshot (swapping with current so rollback is reversible).
pub fn rollback_tex_packs_state(
    game_dir: &Path,
    tex_dir: &Path,
    game_running: bool,
) -> Result<TexPacksSnapshot, String> {
    let bak = tex_dir.join(ORDER_BACKUP_FILE);
    let prev_text = fs::read_to_string(&bak)
        .map_err(|_| "No previous texture pack state available to roll back.".to_string())?;
    let prev_order: TexPackOrderFile = serde_json::from_str(prev_text.trim_start_matches('\u{feff}'))
        .map_err(|e| format!("Backup _order.prev.json is invalid: {e}"))?;
    write_order_file(tex_dir, &prev_order)?;
    Ok(scan_tex_packs(game_dir, tex_dir, game_running))
}

struct ScannedTexEntry {
    file_name: String,
    is_dds: bool,
}

struct ScannedPackFiles {
    dds_count: usize,
    png_count: usize,
    total_bytes: u64,
    /// hash -> winning file within this pack (DDS beats PNG)
    hashes: BTreeMap<String, ScannedTexEntry>,
}

fn scan_pack_files(root: &Path) -> ScannedPackFiles {
    let mut out = ScannedPackFiles {
        dds_count: 0,
        png_count: 0,
        total_bytes: 0,
        hashes: BTreeMap::new(),
    };
    let mut stack = vec![root.to_path_buf()];
    while let Some(dir) = stack.pop() {
        let Ok(rd) = fs::read_dir(&dir) else { continue };
        let mut entries: Vec<PathBuf> = rd.flatten().map(|e| e.path()).collect();
        entries.sort();
        for p in entries {
            if p.is_dir() {
                let name = p.file_name().and_then(|s| s.to_str()).unwrap_or("");
                if !name.starts_with('.') && name != "__MACOSX" {
                    stack.push(p);
                }
                continue;
            }
            if !p.is_file() {
                continue;
            }
            let Some(ext) = p.extension().and_then(|s| s.to_str()).map(|s| s.to_ascii_lowercase()) else {
                continue;
            };
            let is_dds = ext == "dds";
            let is_png = ext == "png";
            if !is_dds && !is_png {
                continue;
            }
            let stem = p.file_stem().and_then(|s| s.to_str()).unwrap_or("");
            let Some(hash) = parse_hex16_prefix(stem) else {
                continue;
            };
            let fsz = fs::metadata(&p).map(|m| m.len()).unwrap_or(0);
            out.total_bytes = out.total_bytes.saturating_add(fsz);
            if is_dds {
                out.dds_count += 1;
            } else {
                out.png_count += 1;
            }
            let fname = p.file_name().and_then(|s| s.to_str()).unwrap_or("").to_string();
            match out.hashes.get_mut(&hash) {
                None => {
                    out.hashes.insert(hash, ScannedTexEntry { file_name: fname, is_dds });
                }
                Some(prev) => {
                    if is_dds && !prev.is_dds {
                        *prev = ScannedTexEntry { file_name: fname, is_dds };
                    }
                }
            }
        }
    }
    out
}

fn count_root_loose_textures(tex_dir: &Path) -> usize {
    let Ok(rd) = fs::read_dir(tex_dir) else { return 0 };
    let mut hashes = HashSet::new();
    for e in rd.flatten() {
        let p = e.path();
        if !p.is_file() {
            continue;
        }
        let Some(ext) = p.extension().and_then(|s| s.to_str()).map(|s| s.to_ascii_lowercase()) else {
            continue;
        };
        if ext != "dds" && ext != "png" {
            continue;
        }
        let stem = p.file_stem().and_then(|s| s.to_str()).unwrap_or("");
        if let Some(h) = parse_hex16_prefix(stem) {
            hashes.insert(h);
        }
    }
    hashes.len()
}

fn find_latest_log_path(game_dir: &Path) -> Option<PathBuf> {
    let mut candidates: Vec<(SystemTime, PathBuf)> = Vec::new();
    let mut log_dirs = vec![game_dir.join("work").join("logs")];
    if let Some(parent) = game_dir.parent() {
        // Dev checkout fallback: game_dir = <repo>/work/play, logs may live in <repo>/work/logs
        let dev_logs = parent.join("logs");
        if dev_logs != log_dirs[0] && dev_logs.is_dir() {
            log_dirs.push(dev_logs);
        }
    }
    for logs_dir in log_dirs {
        if let Ok(rd) = fs::read_dir(&logs_dir) {
            for e in rd.flatten() {
                let p = e.path();
                if !p.is_file() {
                    continue;
                }
                let fname = e.file_name().to_string_lossy().to_string();
                if !(fname.starts_with("play-") && fname.ends_with(".log")) {
                    continue;
                }
                let mtime = e.metadata().and_then(|m| m.modified()).unwrap_or(UNIX_EPOCH);
                candidates.push((mtime, p));
            }
        }
    }
    for name in crate::play::RUN_LOGS.into_iter().chain(["fefw.log"]) {
        let p = game_dir.join(name);
        if p.is_file() {
            let mtime = fs::metadata(&p).and_then(|m| m.modified()).unwrap_or(UNIX_EPOCH);
            candidates.push((mtime, p));
        }
    }
    candidates.sort_by_key(|(t, _)| *t);
    candidates.pop().map(|(_, p)| p)
}

/// Extracts the pack folder name from a log path containing `tex_override/<folder>/...`.
fn extract_pack_folder_from_path(raw_path: &str, known_folders: &HashSet<String>) -> Option<String> {
    let norm = raw_path.trim().replace('\\', "/");
    let low = norm.to_ascii_lowercase();
    let marker = "tex_override/";
    let idx = low.rfind(marker)?;
    let rest = &norm[idx + marker.len()..];
    let folder = rest.split('/').next()?.trim();
    if folder.is_empty() {
        return None;
    }
    if known_folders.contains(folder) {
        return Some(folder.to_string());
    }
    known_folders
        .iter()
        .find(|k| k.eq_ignore_ascii_case(folder))
        .cloned()
}

fn parse_first_usize(s: &str) -> Option<usize> {
    s.trim().split_whitespace().next()?.parse::<usize>().ok()
}

/// Parses `T3 tex_override:` lines from the latest game log into per-pack runtime stats.
fn parse_runtime_tex_log(
    game_dir: &Path,
    known_folders: &HashSet<String>,
    name_to_folder: &HashMap<String, String>,
) -> HashMap<String, TexPackRuntimeStatus> {
    let mut map: HashMap<String, TexPackRuntimeStatus> = HashMap::new();
    let Some(log_path) = find_latest_log_path(game_dir) else {
        return map;
    };
    let Ok(text) = fs::read_to_string(&log_path) else {
        return map;
    };
    parse_runtime_tex_log_text(&text, known_folders, name_to_folder, &mut map);
    map
}

fn parse_runtime_tex_log_text(
    text: &str,
    known_folders: &HashSet<String>,
    name_to_folder: &HashMap<String, String>,
    map: &mut HashMap<String, TexPackRuntimeStatus>,
) {
    let mut seen_hits: HashMap<String, HashSet<String>> = HashMap::new();

    for line in text.lines() {
        let Some(pos) = line.find("T3 tex_override: ") else { continue };
        let body = line[pos + "T3 tex_override: ".len()..].trim();

        // 1. Per-pack scan line: "pack <folder>: <N> file(s) (<D> DDS, <P> PNG)"
        if let Some(rest) = body.strip_prefix("pack ") {
            if let Some((folder_raw, detail)) = rest.split_once(": ") {
                let folder = folder_raw.trim();
                let resolved = if known_folders.contains(folder) {
                    Some(folder.to_string())
                } else {
                    known_folders.iter().find(|k| k.eq_ignore_ascii_case(folder)).cloned()
                };
                if let Some(f) = resolved {
                    let st = map.entry(f).or_default();
                    st.indexed = true;
                    if let Some(n) = parse_first_usize(detail) {
                        st.indexed_files = n;
                    }
                }
            }
            continue;
        }

        // 2. Loaded DDS / PNG hit:
        // "loaded DDS <16hex> (...) [<pack_name>] from <path>"
        // "loaded PNG <16hex> (...) [<pack_name>] from <path>"
        if let Some(rest) = body.strip_prefix("loaded DDS ").or_else(|| body.strip_prefix("loaded PNG ")) {
            let is_dds = body.starts_with("loaded DDS ");
            let hash = rest.split_whitespace().next().unwrap_or("").to_ascii_lowercase();
            let folder = rest
                .rfind(" from ")
                .and_then(|i| extract_pack_folder_from_path(&rest[i + 6..], known_folders))
                .or_else(|| {
                    let from_pos = rest.rfind(" from ")?;
                    let before = rest[..from_pos].trim_end();
                    let lb = before.rfind('[')?;
                    let rb = before.rfind(']')?;
                    if rb > lb {
                        let pname = &before[lb + 1..rb];
                        if known_folders.contains(pname) {
                            return Some(pname.to_string());
                        }
                        return name_to_folder.get(&pname.to_ascii_lowercase()).cloned();
                    }
                    None
                });
            if let Some(f) = folder {
                let st = map.entry(f.clone()).or_default();
                st.indexed = true;
                let key = if hash.len() == 16 { hash } else { format!("line:{}", seen_hits.get(&f).map_or(0, |s| s.len())) };
                if seen_hits.entry(f).or_default().insert(key) {
                    st.hits += 1;
                    if is_dds {
                        st.hit_dds += 1;
                    } else {
                        st.hit_png += 1;
                    }
                }
            }
            continue;
        }

        // 3. Load/decode failure lines:
        // "failed to open DDS <path>" / "DDS too small (...): <path>" / "failed to read DDS <path>"
        // "invalid DDS <path>: <err>" / "GPU lacks BCn support for <path> (...)" / "failed to decode <path>"
        if body.starts_with("failed ")
            || body.starts_with("invalid DDS ")
            || body.starts_with("DDS too small ")
            || body.starts_with("GPU lacks BCn ")
        {
            if let Some(f) = extract_pack_folder_from_path(body, known_folders) {
                let st = map.entry(f).or_default();
                st.errors += 1;
                if st.error_samples.len() < MAX_ERROR_SAMPLES_PER_PACK {
                    st.error_samples.push(body.to_string());
                }
            }
        }
    }
}

pub fn scan_tex_packs(game_dir: &Path, tex_dir: &Path, game_running: bool) -> TexPacksSnapshot {
    let order_file = read_order_file(tex_dir);
    let disabled_set: HashSet<String> = order_file
        .as_ref()
        .map(|o| o.disabled.iter().cloned().collect())
        .unwrap_or_default();
    let order_set: HashSet<String> = order_file
        .as_ref()
        .map(|o| o.order.iter().cloned().collect())
        .unwrap_or_default();

    struct RawPack {
        folder: String,
        meta: Option<TexPackMeta>,
        meta_error: Option<String>,
        files: ScannedPackFiles,
    }

    let mut raw_by_folder: HashMap<String, RawPack> = HashMap::new();
    let mut discovered: Vec<String> = Vec::new();

    if let Ok(rd) = fs::read_dir(tex_dir) {
        for e in rd.flatten() {
            let p = e.path();
            if !p.is_dir() {
                continue;
            }
            let folder = e.file_name().to_string_lossy().to_string();
            if is_skipped_pack_dir_name(&folder) {
                continue;
            }
            let (meta, meta_error) = parse_pack_json(&p);
            let files = scan_pack_files(&p);
            discovered.push(folder.clone());
            raw_by_folder.insert(folder.clone(), RawPack { folder, meta, meta_error, files });
        }
    }

    // Resolve display order (index 0 = highest priority, wins conflicts):
    // 1. Folders listed in `_order.json`'s `order` array, in that exact order.
    // 2. Remaining folders sorted by (priority DESC, folder DESC) to mirror C++'s (priority ASC, folder ASC) where last wins.
    let mut ordered_folders: Vec<String> = Vec::with_capacity(discovered.len());
    let mut seen: HashSet<String> = HashSet::new();
    if let Some(ref of) = order_file {
        for f in &of.order {
            if raw_by_folder.contains_key(f) && seen.insert(f.clone()) {
                ordered_folders.push(f.clone());
            }
        }
    }
    let mut remaining: Vec<String> = discovered.into_iter().filter(|f| !seen.contains(f)).collect();
    remaining.sort_by(|a, b| {
        let pa = raw_by_folder.get(a).and_then(|r| r.meta.as_ref()).map(|m| m.priority).unwrap_or(0);
        let pb = raw_by_folder.get(b).and_then(|r| r.meta.as_ref()).map(|m| m.priority).unwrap_or(0);
        pb.cmp(&pa).then_with(|| b.cmp(a))
    });
    ordered_folders.extend(remaining);

    // Determine enabled state per pack.
    let mut enabled_map: HashMap<String, bool> = HashMap::new();
    for f in &ordered_folders {
        let en = if order_file.is_some() {
            if disabled_set.contains(f) {
                false
            } else if order_set.contains(f) {
                true
            } else {
                raw_by_folder.get(f).and_then(|r| r.meta.as_ref()).map(|m| m.enabled).unwrap_or(true)
            }
        } else {
            raw_by_folder.get(f).and_then(|r| r.meta.as_ref()).map(|m| m.enabled).unwrap_or(true)
        };
        enabled_map.insert(f.clone(), en);
    }

    // Hash conflict detection across enabled packs (top-of-list index 0 wins).
    let mut hash_owners: BTreeMap<String, Vec<String>> = BTreeMap::new();
    for f in &ordered_folders {
        if !enabled_map.get(f).copied().unwrap_or(false) {
            continue;
        }
        if let Some(raw) = raw_by_folder.get(f) {
            for h in raw.files.hashes.keys() {
                hash_owners.entry(h.clone()).or_default().push(f.clone());
            }
        }
    }

    let mut per_pack_conflicts: HashMap<String, (usize, Vec<TexPackConflict>)> = HashMap::new();
    let mut total_conflicts = 0usize;
    for (hash, owners) in &hash_owners {
        if owners.len() < 2 {
            continue;
        }
        total_conflicts += 1;
        let winner = &owners[0];
        let winner_file = raw_by_folder
            .get(winner)
            .and_then(|r| r.files.hashes.get(hash))
            .map(|e| e.file_name.clone())
            .unwrap_or_else(|| hash.clone());
        for loser in &owners[1..] {
            let w_entry = per_pack_conflicts.entry(winner.clone()).or_default();
            w_entry.0 += 1;
            if w_entry.1.len() < MAX_CONFLICT_SAMPLES_PER_PACK {
                w_entry.1.push(TexPackConflict {
                    hash: hash.clone(),
                    file: winner_file.clone(),
                    role: "wins".into(),
                    peer: loser.clone(),
                });
            }

            let loser_file = raw_by_folder
                .get(loser)
                .and_then(|r| r.files.hashes.get(hash))
                .map(|e| e.file_name.clone())
                .unwrap_or_else(|| hash.clone());
            let l_entry = per_pack_conflicts.entry(loser.clone()).or_default();
            l_entry.0 += 1;
            if l_entry.1.len() < MAX_CONFLICT_SAMPLES_PER_PACK {
                l_entry.1.push(TexPackConflict {
                    hash: hash.clone(),
                    file: loser_file,
                    role: "loses".into(),
                    peer: winner.clone(),
                });
            }
        }
    }

    // Parse latest runtime log for traffic-light health.
    let known_folders: HashSet<String> = ordered_folders.iter().cloned().collect();
    let mut name_to_folder: HashMap<String, String> = HashMap::new();
    for (folder, raw) in &raw_by_folder {
        if let Some(ref m) = raw.meta {
            if !m.name.is_empty() {
                name_to_folder.insert(m.name.to_ascii_lowercase(), folder.clone());
            }
        }
    }
    let runtime_map = parse_runtime_tex_log(game_dir, &known_folders, &name_to_folder);

    let mut packs = Vec::with_capacity(ordered_folders.len());
    for (idx, f) in ordered_folders.into_iter().enumerate() {
        let raw = raw_by_folder.remove(&f).unwrap();
        let enabled = enabled_map.get(&raw.folder).copied().unwrap_or(true);
        let rt = runtime_map.get(&raw.folder).cloned().unwrap_or_default();
        let unique_hashes = raw.files.hashes.len();
        let (conflict_count, conflicts) = per_pack_conflicts.remove(&raw.folder).unwrap_or_default();

        let (health, health_reason) = if !enabled {
            ("off", "disabled")
        } else if unique_hashes == 0 {
            ("red", "empty")
        } else if rt.errors > 0 && rt.hits == 0 {
            ("red", "error")
        } else if rt.errors > 0 && rt.hits > 0 {
            ("yellow", "partial")
        } else if rt.hits > 0 {
            ("green", "active")
        } else if rt.indexed {
            ("yellow", "indexed")
        } else {
            ("yellow", "not_verified")
        };

        packs.push(TexPackItem {
            folder: raw.folder,
            enabled,
            rank: idx + 1,
            meta: raw.meta,
            meta_error: raw.meta_error,
            dds_count: raw.files.dds_count,
            png_count: raw.files.png_count,
            unique_hashes,
            total_bytes: raw.files.total_bytes,
            health: health.into(),
            health_reason: health_reason.into(),
            runtime_status: rt,
            conflict_count,
            conflicts,
        });
    }

    TexPacksSnapshot {
        tex_dir: crate::dump::fwd(tex_dir),
        game_running,
        can_rollback: tex_dir.join(ORDER_BACKUP_FILE).is_file(),
        root_loose_count: count_root_loose_textures(tex_dir),
        total_unique_hashes: hash_owners.len(),
        total_conflicts,
        packs,
    }
}

pub fn save_tex_packs_state(
    game_dir: &Path,
    tex_dir: &Path,
    input: SaveTexPacksStateInput,
    game_running: bool,
) -> Result<TexPacksSnapshot, String> {
    let mut order = Vec::new();
    let mut seen = HashSet::new();
    for f in input.order {
        let trimmed = f.trim().to_string();
        if !trimmed.is_empty() && seen.insert(trimmed.clone()) {
            order.push(trimmed);
        }
    }
    let mut disabled = Vec::new();
    let mut dseen = HashSet::new();
    for f in input.disabled {
        let trimmed = f.trim().to_string();
        if !trimmed.is_empty() && dseen.insert(trimmed.clone()) {
            disabled.push(trimmed);
        }
    }
    write_order_file(tex_dir, &TexPackOrderFile { order, disabled })?;
    Ok(scan_tex_packs(game_dir, tex_dir, game_running))
}

fn temp_stage_dir(tag: &str) -> Result<PathBuf, String> {
    let stamp = SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_nanos()).unwrap_or(0);
    let p = std::env::temp_dir().join(format!("xc2-texpack-{tag}-{}-{stamp}", std::process::id()));
    fs::create_dir_all(&p).map_err(|e| format!("cannot create temp staging dir: {e}"))?;
    Ok(p)
}

fn dir_has_direct_pack_content(dir: &Path) -> bool {
    let Ok(rd) = fs::read_dir(dir) else { return false };
    for e in rd.flatten() {
        let p = e.path();
        if !p.is_file() {
            continue;
        }
        let name = e.file_name().to_string_lossy().to_ascii_lowercase();
        if name == "pack.json" {
            return true;
        }
        if let Some(ext) = p.extension().and_then(|s| s.to_str()).map(|s| s.to_ascii_lowercase()) {
            if ext == "dds" || ext == "png" {
                let stem = p.file_stem().and_then(|s| s.to_str()).unwrap_or("");
                if parse_hex16_prefix(stem).is_some() {
                    return true;
                }
            }
        }
    }
    false
}

/// Unwraps redundant single-subdirectory wrappers (e.g. `PackZip/01_uraya_2k/pack.json` -> `01_uraya_2k`).
fn unwrap_tex_pack_root(start: &Path) -> PathBuf {
    let mut cur = start.to_path_buf();
    for _ in 0..6 {
        if dir_has_direct_pack_content(&cur) {
            break;
        }
        let Ok(rd) = fs::read_dir(&cur) else { break };
        let entries: Vec<PathBuf> = rd
            .flatten()
            .filter(|e| {
                let n = e.file_name().to_string_lossy().to_string();
                n != "__MACOSX" && n != ".DS_Store" && n != "Thumbs.db"
            })
            .map(|e| e.path())
            .collect();
        if entries.len() == 1 && entries[0].is_dir() {
            cur = entries[0].clone();
        } else {
            break;
        }
    }
    cur
}

fn pick_unique_folder_name(tex_dir: &Path, base: &str) -> String {
    let mut clean = sanitize_mod_name(base);
    // Avoid `_disabled` / `.disabled` suffix on newly imported packs.
    let low = clean.to_ascii_lowercase();
    if low.ends_with("_disabled") || low.ends_with(".disabled") {
        clean.push_str("_pack");
    }
    if !tex_dir.join(&clean).exists() {
        return clean;
    }
    for i in 2..=999 {
        let cand = format!("{clean}-{i}");
        if !tex_dir.join(&cand).exists() {
            return cand;
        }
    }
    format!("{clean}-new")
}

/// Imports a `.zip`, `.7z`, or folder into `<tex_dir>/`, validates that it contains at least one
/// `<16hex>*.{dds,png}` texture override, optionally runs the 6-point `pack_spec.py` audit,
/// and registers it at the top of `_order.json` (auto-disabled if the Spec audit reports FAILs).
#[cfg(test)]
pub fn import_tex_pack(
    game_dir: &Path,
    tex_dir: &Path,
    source: &Path,
    game_running: bool,
) -> Result<ImportTexPackResult, String> {
    import_tex_pack_with_audit(game_dir, tex_dir, source, game_running, None)
}

pub fn import_tex_pack_with_audit(
    game_dir: &Path,
    tex_dir: &Path,
    source: &Path,
    game_running: bool,
    audit_env: Option<(&Path, &Path, &Path)>,
) -> Result<ImportTexPackResult, String> {
    if !source.exists() {
        return Err(format!("Path does not exist: {}", source.display()));
    }
    let mut temp_to_clean: Option<PathBuf> = None;
    let (stage_root, default_name) = if source.is_dir() {
        let name = source
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("texture_pack")
            .to_string();
        (source.to_path_buf(), name)
    } else if source.is_file() {
        let ext = source
            .extension()
            .and_then(|s| s.to_str())
            .unwrap_or("")
            .to_ascii_lowercase();
        let stem = source
            .file_stem()
            .and_then(|s| s.to_str())
            .unwrap_or("texture_pack")
            .to_string();
        let tmp = temp_stage_dir("extract")?;
        let res = match ext.as_str() {
            "zip" => extract_zip(source, &tmp),
            "7z" => extract_7z_via_tar(source, &tmp),
            _ => Err(format!(
                "Unsupported file type '.{ext}'. Please import a .zip, .7z archive, or a texture pack folder."
            )),
        };
        if let Err(e) = res {
            let _ = fs::remove_dir_all(&tmp);
            return Err(e);
        }
        temp_to_clean = Some(tmp.clone());
        (tmp, stem)
    } else {
        return Err(format!("Unsupported path: {}", source.display()));
    };

    let unwrapped = unwrap_tex_pack_root(&stage_root);
    let scanned = scan_pack_files(&unwrapped);
    if scanned.hashes.is_empty() {
        if let Some(ref tmp) = temp_to_clean {
            let _ = fs::remove_dir_all(tmp);
        }
        return Err(
            "No valid texture overrides found. Texture files must be .dds or .png named with a 16-character hex hash prefix (e.g. 8738cbe4a02a1088_rock.dds)."
                .into(),
        );
    }

    // Prefer the unwrapped subfolder name if it was a meaningful wrapper inside the archive.
    let preferred_name = if unwrapped != stage_root {
        unwrapped
            .file_name()
            .and_then(|s| s.to_str())
            .filter(|s| !s.is_empty() && !s.eq_ignore_ascii_case("tex_override"))
            .map(|s| s.to_string())
            .unwrap_or(default_name)
    } else {
        default_name
    };

    fs::create_dir_all(tex_dir).map_err(|e| format!("cannot create {}: {e}", tex_dir.display()))?;
    let folder = pick_unique_folder_name(tex_dir, &preferred_name);
    let dst = tex_dir.join(&folder);

    let copy_res = copy_dir_merge(&unwrapped, &dst);
    if let Some(ref tmp) = temp_to_clean {
        let _ = fs::remove_dir_all(tmp);
    }
    if let Err(e) = copy_res {
        let _ = fs::remove_dir_all(&dst);
        return Err(e);
    }

    let mut warnings = Vec::new();
    if scanned.png_count > 0 && scanned.dds_count == 0 {
        warnings.push(format!(
            "Contains {} PNG file(s) and no pre-compressed DDS. PNGs work but use more VRAM and CPU decode time than BC7/BC5 DDS.",
            scanned.png_count
        ));
    }

    // Optional 6-point Spec audit (via pack_spec.py + semantic_mat.bin).
    // If any FAIL is reported (corrupt DDS, missing mipmaps, format mismatch), install the pack
    // safely in disabled state so the player can inspect the diagnostics without breaking visuals.
    let mut audit: Option<PackSpecAuditReport> = None;
    let mut auto_disabled = false;
    if let Some((py, script, scan_dir)) = audit_env {
        match run_pack_spec_audit(py, script, &dst, scan_dir) {
            Ok(rep) => {
                if rep.summary.fail > 0 {
                    auto_disabled = true;
                    warnings.push(format!(
                        "Spec audit found {} FAIL(s) — imported safely as DISABLED. Expand the pack card to inspect diagnostics before enabling.",
                        rep.summary.fail
                    ));
                }
                if rep.summary.char_risk_count > 0 {
                    warnings.push(format!(
                        "Character guard: {} texture(s) touch character models (skin/hair/eye). Verify anime facial shading in-game.",
                        rep.summary.char_risk_count
                    ));
                }
                audit = Some(rep);
            }
            Err(e) => {
                warnings.push(format!("Skipped automatic 6-point Spec audit: {e}"));
            }
        }
    }

    // Update `_order.json` so the newly installed pack sits at the top (enabled unless auto_disabled).
    let prev_snap = scan_tex_packs(game_dir, tex_dir, game_running);
    let mut new_order: Vec<String> = vec![folder.clone()];
    let mut new_disabled: Vec<String> = Vec::new();
    if auto_disabled {
        new_disabled.push(folder.clone());
    }
    for p in prev_snap.packs {
        if p.folder == folder {
            continue;
        }
        new_order.push(p.folder.clone());
        if !p.enabled {
            new_disabled.push(p.folder);
        }
    }
    write_order_file(tex_dir, &TexPackOrderFile { order: new_order, disabled: new_disabled })?;

    let snapshot = scan_tex_packs(game_dir, tex_dir, game_running);
    Ok(ImportTexPackResult {
        folder,
        dds_count: scanned.dds_count,
        png_count: scanned.png_count,
        auto_disabled,
        audit,
        warnings,
        snapshot,
    })
}

pub fn delete_tex_pack(
    game_dir: &Path,
    tex_dir: &Path,
    name: &str,
    game_running: bool,
) -> Result<DeleteTexPackResult, String> {
    if game_running {
        return Err("Cannot delete a texture pack while the game is running.".into());
    }
    let clean = name.trim();
    if clean.is_empty()
        || clean.starts_with('.')
        || clean.contains('/')
        || clean.contains('\\')
        || clean.contains(':')
        || clean == ".."
    {
        return Err(format!("Invalid texture pack folder name: '{name}'"));
    }
    let target = tex_dir.join(clean);
    if !target.is_dir() {
        return Err(format!("Texture pack folder not found: {clean}"));
    }
    fs::remove_dir_all(&target).map_err(|e| format!("cannot remove {}: {e}", target.display()))?;

    if let Some(mut of) = read_order_file(tex_dir) {
        of.order.retain(|x| x != clean);
        of.disabled.retain(|x| x != clean);
        let _ = write_order_file(tex_dir, &of);
    }

    let snapshot = scan_tex_packs(game_dir, tex_dir, game_running);
    Ok(DeleteTexPackResult {
        deleted: clean.to_string(),
        snapshot,
    })
}

pub fn read_last_tex_pack_log(game_dir: &Path) -> Result<TexPackLogView, String> {
    let log_path = find_latest_log_path(game_dir)
        .ok_or_else(|| "No game launch log found yet. Start the game once first.".to_string())?;
    let text = fs::read_to_string(&log_path).map_err(|e| format!("cannot read {}: {e}", log_path.display()))?;
    let mut matched = Vec::new();
    let mut total_matched = 0usize;
    for line in text.lines() {
        if line.contains("T3 tex_override") || line.contains("tex_override:") {
            total_matched += 1;
            if matched.len() < 500 {
                matched.push(line.to_string());
            }
        }
    }
    Ok(TexPackLogView {
        file: crate::dump::fwd(&log_path),
        lines: matched,
        total_matched,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn mk_temp(tag: &str) -> PathBuf {
        let p = temp_stage_dir(tag).unwrap();
        p
    }

    #[test]
    fn hex16_prefix_matches_cpp_rules() {
        assert_eq!(parse_hex16_prefix("8738CBE4A02A1088_uraya_rock"), Some("8738cbe4a02a1088".into()));
        assert_eq!(parse_hex16_prefix("f5a726bf65c9ab4c"), Some("f5a726bf65c9ab4c".into()));
        assert_eq!(parse_hex16_prefix("f5a726bf65c9ab4c-eye"), Some("f5a726bf65c9ab4c".into()));
        assert_eq!(parse_hex16_prefix("f5a726bf65c9ab4c.bc7"), Some("f5a726bf65c9ab4c".into()));
        assert_eq!(parse_hex16_prefix("f5a726bf65c9ab4cEXTRA"), None);
        assert_eq!(parse_hex16_prefix("short_name"), None);
        assert_eq!(parse_hex16_prefix("zzzzzzzzzzzzzzzz_bad"), None);
    }

    #[test]
    fn order_conflicts_and_traffic_light_health() {
        let root = mk_temp("scan");
        let tex_dir = root.join("tex_override");
        let p_a = tex_dir.join("01_alpha");
        let p_b = tex_dir.join("02_beta");
        let p_empty = tex_dir.join("03_empty");
        fs::create_dir_all(&p_a).unwrap();
        fs::create_dir_all(&p_b).unwrap();
        fs::create_dir_all(&p_empty).unwrap();

        fs::write(p_a.join("pack.json"), r#"{"name":"Alpha Pack","priority":10,"enabled":true}"#).unwrap();
        fs::write(p_b.join("pack.json"), r#"{"name":"Beta Pack","priority":20,"enabled":true}"#).unwrap();

        // Shared hash between Alpha and Beta, plus unique hashes
        fs::write(p_a.join("1111111111111111_shared.dds"), b"dds-a").unwrap();
        fs::write(p_a.join("2222222222222222_only_a.dds"), b"dds-a2").unwrap();
        fs::write(p_b.join("1111111111111111_shared.dds"), b"dds-b").unwrap();
        fs::write(p_b.join("3333333333333333_only_b.png"), b"png-b").unwrap();

        // Write a mock runtime log
        let logs = root.join("work").join("logs");
        fs::create_dir_all(&logs).unwrap();
        fs::write(
            logs.join("play-1000.log"),
            concat!(
                "[00:01] I nvn.tex: T3 tex_override: pack 02_beta: 2 file(s) (1 DDS, 1 PNG)\n",
                "[00:01] I nvn.tex: T3 tex_override: pack 01_alpha: 2 file(s) (2 DDS, 0 PNG)\n",
                "[00:02] I nvn.tex: T3 tex_override: loaded DDS 1111111111111111 (2048x2048, 12 mips, BC7 sRGB, 5.33 MB, 1.2 ms) [Beta Pack] from E:/game/tex_override/02_beta/1111111111111111_shared.dds\n",
            ),
        )
        .unwrap();

        // Without _order.json: Beta (priority 20) ranks above Alpha (priority 10)
        let snap = scan_tex_packs(&root, &tex_dir, false);
        assert_eq!(snap.packs.len(), 3);
        assert_eq!(snap.packs[0].folder, "02_beta");
        assert_eq!(snap.packs[0].health, "green");
        assert_eq!(snap.packs[0].runtime_status.hits, 1);
        assert_eq!(snap.packs[0].conflict_count, 1);
        assert_eq!(snap.packs[0].conflicts[0].role, "wins");
        assert_eq!(snap.packs[0].conflicts[0].peer, "01_alpha");

        assert_eq!(snap.packs[1].folder, "01_alpha");
        assert_eq!(snap.packs[1].health, "yellow");
        assert_eq!(snap.packs[1].health_reason, "indexed");
        assert_eq!(snap.packs[1].conflicts[0].role, "loses");
        assert_eq!(snap.packs[1].conflicts[0].peer, "02_beta");

        assert_eq!(snap.packs[2].folder, "03_empty");
        assert_eq!(snap.packs[2].health, "red");
        assert_eq!(snap.packs[2].health_reason, "empty");

        // Now save _order.json putting Alpha on top and disabling Empty
        let snap2 = save_tex_packs_state(
            &root,
            &tex_dir,
            SaveTexPacksStateInput {
                order: vec!["01_alpha".into(), "02_beta".into(), "03_empty".into()],
                disabled: vec!["03_empty".into()],
            },
            false,
        )
        .unwrap();
        assert_eq!(snap2.packs[0].folder, "01_alpha");
        assert_eq!(snap2.packs[0].conflicts[0].role, "wins");
        assert_eq!(snap2.packs[1].folder, "02_beta");
        assert_eq!(snap2.packs[1].conflicts[0].role, "loses");
        assert_eq!(snap2.packs[2].folder, "03_empty");
        assert_eq!(snap2.packs[2].health, "off");

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn import_folder_unwraps_and_rejects_empty() {
        let root = mk_temp("import");
        let tex_dir = root.join("tex_override");

        // Empty folder rejected
        let empty_src = root.join("empty_src");
        fs::create_dir_all(&empty_src).unwrap();
        fs::write(empty_src.join("readme.txt"), b"hello").unwrap();
        assert!(import_tex_pack(&root, &tex_dir, &empty_src, false).is_err());

        // Wrapped valid folder accepted
        let wrapped = root.join("outer_wrap").join("uraya_2k");
        fs::create_dir_all(&wrapped).unwrap();
        fs::write(wrapped.join("8738cbe4a02a1088_rock.dds"), b"DDS ").unwrap();
        let res = import_tex_pack(&root, &tex_dir, &root.join("outer_wrap"), false).unwrap();
        assert_eq!(res.folder, "uraya_2k");
        assert_eq!(res.dds_count, 1);
        assert_eq!(res.snapshot.packs.len(), 1);
        assert!(tex_dir.join("_order.json").is_file());

        // Delete works
        let del = delete_tex_pack(&root, &tex_dir, "uraya_2k", false).unwrap();
        assert_eq!(del.deleted, "uraya_2k");
        assert!(del.snapshot.packs.is_empty());

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn rollback_and_live_reload_signal() {
        let root = mk_temp("rollback");
        let tex_dir = root.join("tex_override");
        let p_a = tex_dir.join("01_alpha");
        let p_b = tex_dir.join("02_beta");
        fs::create_dir_all(&p_a).unwrap();
        fs::create_dir_all(&p_b).unwrap();
        fs::write(p_a.join("1111111111111111_a.dds"), b"DDS ").unwrap();
        fs::write(p_b.join("2222222222222222_b.dds"), b"DDS ").unwrap();

        // First save creates _order.json (no backup yet)
        let s1 = save_tex_packs_state(
            &root,
            &tex_dir,
            SaveTexPacksStateInput {
                order: vec!["01_alpha".into(), "02_beta".into()],
                disabled: vec![],
            },
            false,
        )
        .unwrap();
        assert!(!s1.can_rollback);
        assert_eq!(s1.packs[0].folder, "01_alpha");

        // Second save backs up previous order into _order.prev.json
        let s2 = save_tex_packs_state(
            &root,
            &tex_dir,
            SaveTexPacksStateInput {
                order: vec!["02_beta".into(), "01_alpha".into()],
                disabled: vec!["01_alpha".into()],
            },
            false,
        )
        .unwrap();
        assert!(s2.can_rollback);
        assert_eq!(s2.packs[0].folder, "02_beta");
        assert!(!s2.packs[1].enabled);

        // Rollback restores s1 order and enabled state
        let s3 = rollback_tex_packs_state(&root, &tex_dir, false).unwrap();
        assert_eq!(s3.packs[0].folder, "01_alpha");
        assert!(s3.packs[0].enabled);

        // Live reload writes workbench_cmd.json
        let scan_dir = root.join("scene_scan");
        trigger_live_tex_reload(&scan_dir).unwrap();
        let cmd_txt = fs::read_to_string(scan_dir.join("workbench_cmd.json")).unwrap();
        assert!(cmd_txt.contains("\"action\":\"reload\""));

        let _ = fs::remove_dir_all(&root);
    }
}
