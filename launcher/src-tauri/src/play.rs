// SPDX-License-Identifier: GPL-3.0-or-later
//! Starts xc2_boot.exe in the run folder, watches it, and reports how it ended. On Linux xc2_boot.exe (a Windows program) runs through a
//! runner: the launcher's `runner` setting, else Steam's own Proton, else umu-run, else wine.

use serde::Serialize;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::Mutex;
use std::time::{Duration, SystemTime};
use tauri::{AppHandle, Emitter, Manager};

/// Files the launcher may open for the player, by name, inside the run folder (the runtime writes the reports next to the log).
/// The names come from the exe (`<exe name>_crash.txt` and so on, runtime/src/diag and src/services/logfault.cpp).
pub const REPORT_FILES: [&str; 6] = ["xc2_boot_crash.txt", "xc2_boot_devicelost.txt", "xc2_boot_freeze.txt", "xc2_boot_fatal.txt", RUN_LOGS[0], RUN_LOGS[1]];
/// The logs a run may leave in the run folder: `boot.log` is the one `native_command` asks for, `nxrt.log` the runtime's default name ([log] path
/// may say it too). A native run writes a line to nxrt.log before it opens boot.log, so both can be there: the log is the one written last.
pub const RUN_LOGS: [&str; 2] = ["boot.log", "nxrt.log"];

#[derive(Serialize, Clone, Default)]
pub struct ReportFile {
    pub name: String,
    /// written since this run started
    pub fresh: bool,
    /// the log of the run, not a report about a crash
    pub log: bool,
}

#[derive(Serialize, Clone)]
pub struct Status {
    /// "idle", "running" or "exited"
    pub state: String,
    pub code: Option<i32>,
    pub crashed: bool,
    pub files: Vec<ReportFile>,
    pub message: String,
}

impl Default for Status {
    fn default() -> Self {
        Status { state: "idle".into(), code: None, crashed: false, files: vec![], message: String::new() }
    }
}

#[derive(Default)]
pub struct PlayState(pub Mutex<Status>);

fn set_status(app: &AppHandle, s: Status) {
    *app.state::<PlayState>().0.lock().unwrap() = s.clone();
    let _ = app.emit("game-status", s);
}

fn report_files(dir: &Path, started: SystemTime) -> Vec<ReportFile> {
    let written = |n: &str| std::fs::metadata(dir.join(n)).and_then(|m| m.modified()).ok();
    let run_log = RUN_LOGS.iter().filter_map(|n| written(n).map(|t| (t, *n))).max_by_key(|(t, _)| *t).map(|(_, n)| n);
    REPORT_FILES
        .iter()
        .filter(|n| !RUN_LOGS.contains(n) || run_log == Some(**n))
        .filter_map(|n| {
            let md = std::fs::metadata(dir.join(n)).ok()?;
            let fresh = md.modified().map(|m| m + Duration::from_secs(2) >= started).unwrap_or(false);
            Some(ReportFile { name: n.to_string(), fresh, log: RUN_LOGS.contains(n) })
        })
        .collect()
}

/// The command that starts xc2_boot.exe: the program and its arguments before the exe. On Windows nothing (the exe itself). On Linux
/// `custom` (the runner setting, split into words like a shell does, so `"/path/Proton - Experimental/proton" run` works), else
/// Steam's Proton (in the Steam Linux Runtime, as Steam starts a game), else umu-run, else wine.
pub fn runner(custom: &str) -> Result<Vec<String>, String> {
    if cfg!(windows) {
        return Ok(vec![]);
    }
    let words = words(custom);
    if !words.is_empty() {
        return Ok(words);
    }
    if let Some(w) = steam_proton() {
        return Ok(w);
    }
    for r in ["umu-run", "wine"] {
        if on_path(r) {
            return Ok(vec![r.to_string()]);
        }
    }
    Err("xc2_boot.exe is a Windows program: on Linux it runs through Proton or Wine. Install Steam and its Proton (Library, Tools, Proton Experimental), umu-launcher (umu-run) or \
         Wine, set the runner in Settings, or build the native Linux xc2_boot (xc2/release/linux) and place it next to xc2_boot.exe."
        .into())
}

/// The values of `"key" "value"` lines in a Valve KeyValues file (libraryfolders.vdf, toolmanifest.vdf, appmanifest_*.acf).
fn vdf_values(text: &str, key: &str) -> Vec<String> {
    let quoted = format!("\"{key}\"");
    text.lines()
        .filter_map(|l| l.trim().strip_prefix(quoted.as_str()))
        .filter_map(|rest| rest.trim().strip_prefix('"').and_then(|v| v.strip_suffix('"')))
        .map(|v| v.replace("\\\\", "\\"))
        .collect()
}

/// (Steam root, its library folders) from libraryfolders.vdf. None without Steam.
fn steam_libraries() -> Option<(PathBuf, Vec<PathBuf>)> {
    let home = PathBuf::from(std::env::var_os("HOME")?);
    for r in [".local/share/Steam", ".steam/steam", ".steam/root", ".var/app/com.valvesoftware.Steam/.local/share/Steam"] {
        let Ok(root) = std::fs::canonicalize(home.join(r)) else { continue };
        let Ok(text) = std::fs::read_to_string(root.join("steamapps/libraryfolders.vdf")) else { continue };
        let mut libs: Vec<PathBuf> = Vec::new();
        for lib in std::iter::once(root.clone()).chain(vdf_values(&text, "path").into_iter().map(PathBuf::from)) {
            let Ok(lib) = std::fs::canonicalize(lib) else { continue };
            if lib.join("steamapps").is_dir() && !libs.contains(&lib) {
                libs.push(lib);
            }
        }
        return Some((root, libs));
    }
    None
}

/// Proton Experimental, else the newest "Proton N.N" Steam installed. `PROTON_DIR` (a folder with `proton`) overrides it.
fn pick_proton(libs: &[PathBuf]) -> Option<PathBuf> {
    if let Some(p) = std::env::var_os("PROTON_DIR").map(PathBuf::from) {
        return p.join("proton").is_file().then_some(p);
    }
    let rank = |name: &str| -> (u8, Vec<u32>) {
        if name.contains("Experimental") {
            return (2, vec![]);
        }
        let nums: Vec<u32> = name.split(|c: char| !c.is_ascii_digit()).filter_map(|x| x.parse().ok()).collect();
        (u8::from(!nums.is_empty()), nums)
    };
    let mut found: Vec<(String, PathBuf)> = Vec::new();
    for lib in libs {
        let Ok(rd) = std::fs::read_dir(lib.join("steamapps/common")) else { continue };
        for e in rd.flatten() {
            let name = e.file_name().to_string_lossy().to_string();
            if name.starts_with("Proton") && e.path().join("proton").is_file() {
                found.push((name, e.path()));
            }
        }
    }
    found.into_iter().max_by_key(|(n, _)| rank(n)).map(|(_, p)| p)
}

/// Steam's Proton as runner words: the Steam Linux Runtime's entry point around it when its toolmanifest.vdf asks for one (as Steam
/// starts a game), and STEAM_COMPAT_* set. The prefix is ~/.local/share/fefw-recomp/proton.
fn steam_proton() -> Option<Vec<String>> {
    let (root, libs) = steam_libraries()?;
    let pdir = pick_proton(&libs)?;
    let s = |p: &Path| p.to_string_lossy().into_owned();
    let data = std::env::var_os("XDG_DATA_HOME")
        .map(PathBuf::from)
        .filter(|p| p.is_absolute())
        .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".local/share")))?
        .join("fefw-recomp/proton");
    std::fs::create_dir_all(&data).ok()?;
    let mut w = vec![format!("STEAM_COMPAT_DATA_PATH={}", s(&data)), format!("STEAM_COMPAT_CLIENT_INSTALL_PATH={}", s(&root))];
    let manifest = std::fs::read_to_string(pdir.join("toolmanifest.vdf")).unwrap_or_default();
    if let Some(appid) = vdf_values(&manifest, "require_tool_appid").first() {
        for lib in &libs {
            let acf = std::fs::read_to_string(lib.join(format!("steamapps/appmanifest_{appid}.acf"))).unwrap_or_default();
            let Some(dir) = vdf_values(&acf, "installdir").into_iter().next() else { continue };
            let entry = lib.join("steamapps/common").join(&dir).join("_v2-entry-point");
            if entry.is_file() {
                w.extend([s(&entry), "--verb=waitforexitandrun".into(), "--".into()]);
                break;
            }
        }
    }
    w.extend([s(&pdir.join("proton")), "waitforexitandrun".into()]);
    Some(w)
}

/// Shell-like words: spaces separate them, "..." and '...' group them, a backslash outside quotes takes the next character as is
/// (inside "..." only before " \\ $ `, as in a shell).
fn words(s: &str) -> Vec<String> {
    let (mut out, mut cur, mut any) = (Vec::new(), String::new(), false);
    let mut quote: Option<char> = None;
    let mut it = s.chars();
    while let Some(c) = it.next() {
        match (quote, c) {
            (Some(q), c) if c == q => quote = None,
            (Some('\''), c) => cur.push(c),
            (q, '\\') => {
                match it.next() {
                    Some(n) if q.is_none() || matches!(n, '"' | '\\' | '$' | '`') => cur.push(n),
                    Some(n) => {
                        cur.push('\\');
                        cur.push(n);
                    }
                    None => cur.push('\\'),
                }
                any = true;
            }
            (Some(_), c) => cur.push(c),
            (None, '"' | '\'') => {
                quote = Some(c);
                any = true;
            }
            (None, c) if c.is_whitespace() => {
                if any || !cur.is_empty() {
                    out.push(std::mem::take(&mut cur));
                }
                any = false;
            }
            (None, c) => cur.push(c),
        }
    }
    if any || !cur.is_empty() {
        out.push(cur);
    }
    out
}

/// Whether the runner is umu-run, also behind `env [-u NAME] VAR=...`.
fn is_umu(runner: &[String]) -> bool {
    let mut it = runner.iter();
    let mut in_env = false;
    while let Some(w) = it.next() {
        if !in_env && w == "env" {
            in_env = true;
        } else if in_env && (w == "-u" || w == "--unset") {
            it.next(); // the name it unsets
        } else if !(in_env && w.starts_with('-')) && !w.contains('=') {
            return Path::new(w).file_name().is_some_and(|n| n == "umu-run");
        }
    }
    false
}

fn on_path(name: &str) -> bool {
    std::env::var_os("PATH").is_some_and(|p| std::env::split_paths(&p).any(|d| d.join(name).is_file()))
}

/// `launcher_dir`: the folder the package's upscalers/ is in (the AppImage's folder, not its mount).
/// The switches the setup engine wrote into <install>\launch.env: one KEY=VALUE per line, '#' comments.
fn read_launch_env(dir: &Path) -> Vec<(String, String)> {
    std::fs::read_to_string(dir.join("launch.env"))
        .unwrap_or_default()
        .lines()
        .filter(|l| !l.trim_start().starts_with('#'))
        .filter_map(|l| l.split_once('='))
        .map(|(k, v)| (k.trim().to_string(), v.trim().to_string()))
        .collect()
}

// Resolve package inputs without syncing DLLs, deleting packs or creating log files.
// Both Play and Report use the result. Only the child game receives launch.env.
fn package_inputs(dir: &Path) -> (PathBuf, std::collections::BTreeMap<String, String>) {
    let patched_exefs = dir.join("build").join("exefs-patched");
    let exefs = if patched_exefs.join("m3_state.json").is_file() && patched_exefs.join("main").is_file() {
        patched_exefs
    } else {
        dir.join("exefs")
    };
    let mut env: std::collections::BTreeMap<_, _> = read_launch_env(dir).into_iter().collect();
    if let Some(lang) = ini_value(dir, "system", "language") {
        env.insert("NXRT_SYSTEM_LANGUAGE".into(), lang);
    }
    let (fps, hz) = fps_env_for_dir(dir);
    env.insert("NXRT_XC2_FPS".into(), fps);
    env.insert("NXRT_NVN_PRESENT_INTERVAL_HZ".into(), hz);
    for (key, path) in [
        ("NXRT_INI", "nxrt.ini"),
        ("NXRT_FS_ROMFS", "game/romfs-301"),
        ("NXRT_FS_SAVE_DIR", "save"),
        ("NXRT_NVN_SHADER_CACHE", "shader_cache/spirv"),
        ("NXRT_NVN_DUMP_MISSING", "work/missing"),
    ] {
        env.insert(key.into(), dir.join(path).to_string_lossy().into_owned());
    }
    let dlc = dir.join("game").join("dlc-301");
    if dlc.is_dir() {
        env.insert("NXRT_AOC_DIR".into(), dlc.to_string_lossy().into_owned());
    }
    (exefs, env)
}

pub fn report_inputs(dir: &Path, launcher: &Path, native: bool) -> Result<String, String> {
    let (exefs, mut env) = if native { native_inputs(dir) } else { package_inputs(dir) };
    env.insert("NXRT_LAUNCHER_DIR".into(), launcher.to_string_lossy().into_owned());
    serde_json::to_string(&(exefs, env)).map_err(|e| e.to_string())
}

/// A value as the shell that sources launch.env in play-linux.sh reads it, for the one form a hand edit uses: in matching quotes.
fn unquote(v: &str) -> &str {
    ['"', '\''].iter().find_map(|q| v.strip_prefix(*q).and_then(|r| r.strip_suffix(*q))).unwrap_or(v)
}

/// What a native Linux `xc2_boot` is started with, by Play and by Report: `launch.env` and `nxrt.ini` from the run folder, and the game's
/// folders from that ini (the package layout's romfs/save overrides do not apply to a hand-built run folder). The exefs is `<run>/exefs`,
/// else `XC2_EXEFS` (launch.env, then the launcher's environment).
fn native_inputs(dir: &Path) -> (PathBuf, std::collections::BTreeMap<String, String>) {
    let mut env: std::collections::BTreeMap<_, _> = read_launch_env(dir).into_iter().map(|(k, v)| (k, unquote(&v).to_string())).collect();
    let exefs = if dir.join("exefs").is_dir() {
        dir.join("exefs")
    } else {
        env.get("XC2_EXEFS").map(PathBuf::from).or_else(|| std::env::var_os("XC2_EXEFS").map(PathBuf::from)).unwrap_or_else(|| dir.join("exefs"))
    };
    let path = |p: PathBuf| p.to_string_lossy().into_owned();
    env.insert("NXRT_INI".into(), path(dir.join("nxrt.ini")));
    // the environment wins over nxrt.ini in the runtime: the frame rate chosen in the launcher has to replace launch.env's
    if ini_value(dir, "xc2", "fps").is_some() {
        let (fps, hz) = fps_env_for_dir(dir);
        env.insert("NXRT_XC2_FPS".into(), fps);
        env.insert("NXRT_NVN_PRESENT_INTERVAL_HZ".into(), hz);
    }
    // the runtime puts scene_scan/ and tex_export/ beside the save folder, where the launcher and the texture workbench look for them, but
    // only when that folder's path is absolute
    if let Some(save) = ini_value(dir, "fs", "save_dir") {
        env.entry("NXRT_FS_SAVE_DIR".into()).or_insert_with(|| path(dir.join(save)));
    }
    // the shaders the cache lacks, for fill_missing_shaders
    if ini_value(dir, "nvn", "dump_missing").is_none() && std::env::var_os("NXRT_NVN_DUMP_MISSING").is_none() {
        env.entry("NXRT_NVN_DUMP_MISSING".into()).or_insert_with(|| path(dir.join("work").join("missing")));
    }
    (exefs, env)
}

/// Start a native Linux `xc2_boot` the way tools/run/play-linux.sh does, in the run folder.
fn native_command(dir: &Path, exe: &Path) -> Command {
    let logs = dir.join("work").join("logs");
    let _ = std::fs::create_dir_all(&logs);
    let (exefs, env) = native_inputs(dir);
    let mut c = Command::new(exe);
    c.current_dir(dir).envs(env).arg("--exefs").arg(exefs).args(["--link", "host", "--gfx", "window", "--log"]).arg("boot.log");
    if let Ok(f) = std::fs::File::create(logs.join("play-native.err.txt")) {
        c.stderr(f);
    }
    c
}

/// Start the package's own xc2_boot.exe: no script, no file outside the install, every path under it. `app` is the payload
/// root (<install>/app): the game itself reads nothing from there - its exe, its DLLs and every file it opens stay in `dir`,
/// the install root - but the runtime DLL it loads is synced out of `app/runtime` first. `NXRT_LAUNCHER_DIR` is set in
/// `start()` and stays the install root, where upscalers/ and fonts/ are.
fn package_command(app: &Path, dir: &Path, exe: &Path, _native: bool) -> Command {
    refresh_runtime_dll(app, dir);
    let logs = dir.join("work").join("logs");
    let _ = std::fs::create_dir_all(&logs);
    let stamp = SystemTime::now().duration_since(SystemTime::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
    let log = logs.join(format!("play-{stamp}.log"));
    // Keep spirv.preload.pack and spirv.preload.pack.new so the runtime promotes .new -> .pack and boots from the
    // sequential pack instead of re-reading thousands of loose .spv files on every launch (setup/patch flows drop stale
    // packs explicitly when shaders change, and the runtime also validates each entry against its results.tsv line hash).
    // Only remove a leftover .tmp from an interrupted background pack write.
    let _ = std::fs::remove_file(dir.join("shader_cache").join("spirv.preload.pack.tmp"));
    let (exefs, env) = package_inputs(dir);
    let mut c = Command::new(exe);
    c.current_dir(dir)
        .arg("--exefs")
        .arg(exefs)
        .arg("--link")
        .arg("host")
        .arg("--gfx")
        .arg("window")
        .arg("--log")
        .arg(&log);
    // The argument alone is not enough: log.cpp resolves the path as NXRT_LOG > [log] path > --log, and an install
    // set up while the template still pinned [log] path = nxrt.log outranks it - every session then overwrote one
    // nxrt.log and work/logs stayed empty (fixed for new installs in 9d1df2b, the ini is never rewritten for old
    // ones). The environment value wins over the file, so the per-session log works on both. --log stays for a
    // runtime that only knows the argument.
    c.envs(env).env("NXRT_LOG", &log);
    // The runtime writes its own log file; stderr carries what cannot reach it, and a guest nn::diag::Abort prints its
    // reason there. Discarding it turned a start-up abort into a bare "Stopped abnormally, code 4" with nothing to act
    // on (issue #106) - the same shape the setup's prefill had (issue #122).
    if let Ok(f) = std::fs::File::create(logs.join(format!("play-{stamp}.err.txt"))) {
        c.stderr(f);
    }
    c
}

pub fn start(app: &AppHandle, p: &crate::setup::Paths, launcher_dir: &Path, minimize: bool, runner_setting: &str, safe_mode: bool, close_on_exit: bool, discord_id: Option<String>) -> Result<(), String> {
    if app.state::<PlayState>().0.lock().unwrap().state == "running" {
        return Err("The game is already running.".into());
    }
    let exe = p.exe();
    if !exe.is_file() {
        return Err(format!("xc2_boot.exe was not found at {}. Run Set up first.", crate::dump::fwd(&exe)));
    }
    let package = p.package.is_some();
    let repo = p.repo.clone();
    // a native Linux build (an ELF file) starts directly: no Proton, no Wine, no container mounts
    let native = crate::setup::is_native_elf(&exe);
    let runner = if native { vec![] } else { runner(runner_setting)? };
    let app2 = app.clone();
    // A package starts the game itself: the switches come from <install>\launch.env (written by the setup engine), every
    // path from the install folder, and nothing is looked up outside it - walking up from the exe for a script is what
    // made Play fail in a package. A checkout keeps its developer script, reached through the checkout the launcher
    // already knows instead of by searching the ancestors of the exe.
    let dir = p.game_dir.clone();
    let payload = p.app.clone();
    let script = (!package && !native).then(|| repo.join("tools").join("run").join("play-301.cmd"));
    let launcher_dir = launcher_dir.to_path_buf();
    set_status(app, Status { state: "running".into(), message: if native { "Starting xc2_boot...".into() } else { "Starting xc2_boot.exe...".into() }, ..Default::default() });
    std::thread::spawn(move || {
        // leading NAME=value words are environment variables, as in a shell (there is none in between here)
        let n = runner.iter().take_while(|w| w.split_once('=').is_some_and(|(k, _)| !k.is_empty() && !k.contains('/'))).count();
        let (assign, _words) = runner.split_at(n);
            let fps_flag = if fps_env_for_dir(&dir).1 == "30" { "-30" } else { "-60" };
        let mut cmd = match &script {
            Some(script) => {
                let mut c = Command::new("cmd.exe");
                c.args(["/d", "/c"]).arg(script).arg(fps_flag);
                c
            }
            None if native => native_command(&dir, &exe),
            None => package_command(&payload, &dir, &exe, false),
        };
        crate::setup::host_env(&mut cmd);
        if safe_mode {
            // Non-existent path overrides [fs] mods so both fs_romfs.cpp and cheats.cpp skip all mods/cheats without modifying nxrt.ini.
            cmd.env("NXRT_FS_MODS", "__safe_mode_no_mods__");
        }
        cmd.envs(assign.iter().filter_map(|w| w.split_once('=')));
        // Steam's Proton (and umu-run) run in a container that does not see a dump outside the home folder, /mnt and /media (#142)
        if !cfg!(windows) && !native && std::env::var_os("STEAM_COMPAT_MOUNTS").is_none() && !assign.iter().any(|w| w.starts_with("STEAM_COMPAT_MOUNTS=")) {
            let home = std::env::var_os("HOME").map(PathBuf::from);
            if let Some(m) = container_mounts(&ini_dirs(&dir), home.as_deref()) {
                cmd.env("STEAM_COMPAT_MOUNTS", m);
            }
        }
        // umu-run wants a game id (it picks protonfixes for known games from it); "0" is the generic one its README uses
        if is_umu(&runner) && std::env::var_os("GAMEID").is_none() && !assign.iter().any(|w| w.starts_with("GAMEID=")) {
            cmd.env("GAMEID", "0");
        }
        // xc2_boot.exe reads fefw.ini from its working directory: every path comes from there
        cmd.current_dir(&dir);
        // the upscaler DLLs ship next to the launcher (upscalers/fsr, upscalers/streamline), which need not be the run folder
        // (on Linux as xc2_boot.exe sees it under Wine: Z:/...)
        if cfg!(windows) || native {
            cmd.env("NXRT_LAUNCHER_DIR", &launcher_dir);
        } else {
            cmd.env("NXRT_LAUNCHER_DIR", crate::dump::game_path(&launcher_dir));
        }
        #[cfg(windows)]
        {
            use std::os::windows::process::CommandExt;
            cmd.creation_flags(0x0800_0000); // CREATE_NO_WINDOW: no stray console
        }
        let started = SystemTime::now();
        let mut child = match cmd.spawn() {
            Ok(c) => c,
            Err(e) => {
                let what = if runner.is_empty() { String::new() } else { format!(" ({})", runner.join(" ")) };
                set_status(&app2, Status { state: "exited".into(), crashed: true, message: format!("Could not start xc2_boot.exe: {e}{what}"), ..Default::default() });
                return;
            }
        };
        set_status(&app2, Status { state: "running".into(), message: format!("xc2_boot.exe started (process {})", child.id()), ..Default::default() });
        if minimize || close_on_exit {
            if let Some(w) = app2.get_webview_window("main") {
                let _ = w.minimize();
            }
        }
        // Rich Presence for as long as the game runs; dropping it clears the status
        let presence = discord_id.as_deref().map(crate::discord::start);
        let (code, wait_err) = match child.wait() {
            Ok(s) => (s.code(), None),
            Err(e) => (None, Some(e.to_string())),
        };
        drop(presence);
        // Every block the game asked for and the cache lacked was written into [nvn] dump_missing. Translate them now:
        // this is the only way a player's cache grows past the archive scan, because those variants are built by the
        // game and exist in no file (measured: the maintainer's cache holds 21,171, the archive yields 12,149).
        if package || native {
            fill_missing_shaders(&payload, &dir);
        }
        let files = report_files(&dir, started);
        let crash_file = files.iter().any(|f| f.fresh && !f.log);
        let crashed = crash_file || code.map_or(true, |c| c != 0);
        // Code 4 is both the CPU check's exit and the crash handler's: only a fresh xc2_boot_fatal.txt means the processor (#82).
        // xc2_boot_fatal.txt is also written for other problems found before the game starts (the game's files cannot be read, #142):
        // those show its explanation, after its first line
        let fatal_text = files
            .iter()
            .any(|f| f.fresh && f.name == "xc2_boot_fatal.txt")
            .then(|| std::fs::read_to_string(dir.join("xc2_boot_fatal.txt")).unwrap_or_default());
        let cpu_fatal = fatal_text.as_deref().is_some_and(|t| t.is_empty() || t.starts_with("fefw cannot start on this processor"));
        let mut other_fatal = fatal_text.filter(|_| !cpu_fatal).map(|t| fatal_message(&t)).filter(|m| !m.is_empty());
        // a crash report that starts with the cause the game found beforehand (an incomplete dump, #64)
        if other_fatal.is_none() && files.iter().any(|f| f.fresh && f.name == "xc2_boot_crash.txt") {
            other_fatal = likely_cause(&std::fs::read_to_string(dir.join("xc2_boot_crash.txt")).unwrap_or_default());
        }
        let message = match (&wait_err, code) {
            (Some(e), _) => format!("Lost track of xc2_boot.exe: {e}"),
            (None, Some(0)) => "xc2_boot.exe exited normally.".to_string(),
            (None, Some(_)) if other_fatal.is_some() => other_fatal.unwrap_or_default(),
            (None, Some(4)) if cpu_fatal => match crate::cpu::build_variant() {
                // xc2_boot.exe was built for another processor (the folder moved, the processor changed): Set up builds the one for this
                Some(_) => "xc2_boot.exe stopped before the game started: it was built for a processor with features this one lacks (xc2_boot_fatal.txt says which). Run Set up again: it builds the version of the game for this processor.".to_string(),
                None => "xc2_boot.exe stopped before the game started: this processor lacks CMPXCHG16B, SSE4.2 or POPCNT, which the game needs (an Intel Core i3 / i5 / i7 of 2008 or an AMD FX of 2011, or newer). xc2_boot_fatal.txt says which.".to_string(),
            },
            (None, Some(c)) => format!("xc2_boot.exe exited with code {} (0x{:08X}).", c, c as u32),
            (None, None) => "xc2_boot.exe was ended by the system.".to_string(),
        };
        set_status(&app2, Status { state: "exited".into(), code, crashed, files, message });
        if close_on_exit && !crashed {
            app2.exit(0);
            return;
        }
        if minimize || close_on_exit {
            if let Some(w) = app2.get_webview_window("main") {
                let _ = w.unminimize();
                let _ = w.set_focus();
            }
        }
    });
    Ok(())
}

/// Reads a trimmed non-empty key from <install>\nxrt.ini.
fn ini_value(dir: &Path, section: &str, key: &str) -> Option<String> {
    let text = std::fs::read_to_string(dir.join(crate::settings::GAME_INI)).ok()?;
    let val = crate::ini::Ini::parse(&text).get(section, key)?;
    let trimmed = val.trim();
    (!trimmed.is_empty()).then(|| trimmed.to_string())
}

/// Maps [xc2] fps in nxrt.ini to (NXRT_XC2_FPS, NXRT_NVN_PRESENT_INTERVAL_HZ).
fn fps_env_for_dir(dir: &Path) -> (String, String) {
    match ini_value(dir, "xc2", "fps").as_deref() {
        Some("0") | Some("30") => ("0".into(), "30".into()),
        Some(v) => match v.parse::<u32>() {
            Ok(n) if (31..=240).contains(&n) => {
                let s = n.to_string();
                (s.clone(), s)
            }
            _ => ("60".into(), "60".into()),
        },
        None => ("60".into(), "60".into()),
    }
}

/// Translate the shader blocks the game dumped because the cache had none (`[nvn] dump_missing`). Idempotent: blocks
/// already in the cache are skipped, so a second run costs a second. The output goes to `work\logs\fill-cache.log`.
/// Keep the runtime DLL next to the exe in step with the one the package ships in runtime\. An install that had a
/// newer package unzipped over it keeps its old `xc2_rt.dll`, and Set up only writes that copy at the end of its link
/// step, which an already-built install skips - so a fixed runtime could sit unused while every setting it added
/// looked broken (measured 2026-11-18, issue #4: the NVIDIA default never took effect).
fn refresh_runtime_dll(app: &Path, dir: &Path) {
    // the source is the payload's copy (app/runtime in a migrated install); the target stays next to xc2_boot.exe, which
    // is the install root: a DLL is only found beside the exe
    let payload = app.join("runtime");
    refresh_file(&payload.join("xc2_rt.dll"), &dir.join("xc2_rt.dll"), false);
    // The map travels with the DLL. A new DLL beside an old map is a map the runtime refuses - its "Timestamp is" line
    // belongs to the other build - so an updated install would quietly lose the names in its crash reports. Copied when
    // missing too: an install that predates the map has none beside the exe.
    refresh_file(&payload.join("xc2_rt.map"), &dir.join("xc2_rt.map"), true);
}

/// Copy `shipped` over `live` when it is newer (or, when the timestamps cannot be compared, when the sizes differ).
/// With `copy_when_missing`, a `live` file that is not there yet is written as well.
fn refresh_file(shipped: &Path, live: &Path, copy_when_missing: bool) {
    let a = match std::fs::metadata(shipped) {
        Ok(m) => m,
        Err(_) => return,
    };
    if a.len() == 0 {
        return;
    }
    let live_meta = std::fs::metadata(live);
    if live_meta.is_err() {
        if copy_when_missing {
            let _ = std::fs::copy(shipped, live);
        }
        return;
    }
    let Ok(b) = live_meta else { return };
    let newer = match (a.modified(), b.modified()) {
        (Ok(ma), Ok(mb)) => ma > mb,
        _ => a.len() != b.len(),
    };
    if newer {
        let _ = std::fs::copy(shipped, live);
    }
}

/// The interpreter, build_cache.py and the shader translator under a payload: the Windows package's names, then the AppImage's.
fn shader_tools(app: &Path) -> Option<(PathBuf, PathBuf, PathBuf)> {
    let tools = app.join("tools");
    let first = |c: [PathBuf; 2]| c.into_iter().find(|p| p.is_file());
    Some((
        crate::payload_python(app)?,
        first([tools.join("shader-cache").join("build_cache.py"), tools.join("shader").join("cache").join("build_cache.py")])?,
        first([tools.join("spirv_harness").join("spirv_harness.exe"), app.join("spirv_harness").join("spirv_harness")])?,
    ))
}

fn fill_missing_shaders(app: &Path, dir: &Path) {
    let missing = dir.join("work").join("missing");
    let some = std::fs::read_dir(&missing)
        .map(|rd| {
            rd.flatten().any(|e| {
                let n = e.file_name().to_string_lossy().to_string();
                n.starts_with("code_") && n.ends_with(".bin")
            })
        })
        .unwrap_or(false);
    if !some {
        return;
    }
    // the tools ship in the payload root (app/tools, or the tree inside the AppImage); the cache they fill stays in the install
    // root (dir/shader_cache). A checkout carries none of them.
    let Some((py, tool, harness)) = shader_tools(app) else { return };
    let logs = dir.join("work").join("logs");
    let _ = std::fs::create_dir_all(&logs);
    let mut c = Command::new(py);
    c.arg(tool)
        .arg("--blocks")
        .arg(&missing)
        .arg("--cache")
        .arg(dir.join("shader_cache").join("spirv"))
        .arg("--harness")
        .arg(harness)
        .arg("--jobs")
        .arg("4")
        .current_dir(dir);
    if cfg!(target_os = "linux") {
        // as Set up does: no spirv-val, no ICU on the player's machine, and a read-only tree
        c.arg("--no-val").env("PYTHONDONTWRITEBYTECODE", "1").env("DOTNET_SYSTEM_GLOBALIZATION_INVARIANT", "1").env("DOTNET_CLI_TELEMETRY_OPTOUT", "1");
        crate::setup::host_env(&mut c);
    }
    if let Ok(f) = std::fs::File::create(logs.join("fill-cache.log")) {
        if let Ok(f2) = f.try_clone() {
            c.stdout(f2);
        }
        c.stderr(f);
    }
    let _ = c.status();
}

/// STEAM_COMPAT_MOUNTS for the folders the game reads (`dirs`, Linux paths) that Steam's container cannot see by itself, or None.
/// Proton 8 and newer run inside the Steam Linux Runtime, which shares only the home folder, /mnt, /media, /run/media and Steam's
/// libraries: a dump in /games or /cracks does not exist inside it, and the game aborts on its first file (#142). Folders inside
/// another one listed are left out; a path holding ':' (the list separator) cannot be passed.
pub fn container_mounts(dirs: &[PathBuf], home: Option<&Path>) -> Option<String> {
    let shared = ["/mnt", "/media", "/run/media"];
    let mut out: Vec<&Path> = vec![];
    for d in dirs {
        let s = d.to_string_lossy();
        if !s.starts_with('/') || s.contains(':') || shared.iter().any(|p| d.starts_with(p)) || home.is_some_and(|h| d.starts_with(h)) {
            continue;
        }
        if !out.iter().any(|k| d.starts_with(k)) {
            out.retain(|k| !k.starts_with(d));
            out.push(d);
        }
    }
    (!out.is_empty()).then(|| out.iter().map(|d| d.to_string_lossy().into_owned()).collect::<Vec<_>>().join(":"))
}

/// The Linux folders fefw.ini in `dir` points the game at ([fs] romfs, exefs, mods, [aoc] dir; Z:/x is /x) and the run folder.
fn ini_dirs(dir: &Path) -> Vec<PathBuf> {
    let ini = crate::ini::Ini::parse(&std::fs::read_to_string(dir.join(crate::settings::GAME_INI)).unwrap_or_default());
    let mut v = vec![dir.to_path_buf()];
    for (s, k) in [("fs", "romfs"), ("fs", "exefs"), ("fs", "mods"), ("aoc", "dir")] {
        let p = ini.get(s, k).unwrap_or_default().replace('\\', "/");
        if let Some(rest) = p.strip_prefix("Z:").or_else(|| p.strip_prefix("z:")) {
            v.push(PathBuf::from(rest));
        } else if p.starts_with('/') {
            v.push(PathBuf::from(p));
        }
    }
    v
}

/// "The game stopped: <cause>" from a crash report whose first line is "LIKELY CAUSE: <cause>" (runtime crash_set_hint), else None.
fn likely_cause(report: &str) -> Option<String> {
    let cause = report.lines().next()?.strip_prefix("LIKELY CAUSE: ")?.trim();
    (!cause.is_empty()).then(|| format!("The game stopped: {cause}"))
}

/// The explanation in xc2_boot_fatal.txt: the text after its first line (a heading), on one line. Empty for the
/// runtime's own report ("nxrt fatal report": a result code, registers and threads), which is to be opened, not read as a sentence.
fn fatal_message(text: &str) -> String {
    if text.starts_with("nxrt fatal report") {
        return String::new();
    }
    let body = text.split_once('\n').map_or(text, |(_, rest)| rest);
    body.split_whitespace().collect::<Vec<_>>().join(" ")
}

pub fn open_with_shell(path: &Path) -> Result<(), String> {
    let mut c = Command::new(if cfg!(windows) { "explorer.exe" } else { "xdg-open" });
    crate::setup::host_env(&mut c);
    #[cfg(windows)]
    {
        // explorer.exe rejects forward slashes (from dump::fwd / launcher.json) and \\?\ prefixes,
        // silently falling back to opening Documents. Always pass a clean backslash Windows path.
        let clean = path.to_string_lossy().replace('/', "\\");
        let clean = clean.strip_prefix(r"\\?\").unwrap_or(&clean);
        c.arg(clean);
    }
    #[cfg(not(windows))]
    {
        c.arg(path);
    }
    crate::setup::spawn_reaped(&mut c).map(|_| ()).map_err(|e| format!("Could not open {}: {}", path.display(), e))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_fatal_file_gives_its_explanation() {
        let t = "fefw cannot find the game's files.\n\nThe game's files cannot be read:\n  /x/romfs\n\nRun Set up again.\n";
        assert_eq!(fatal_message(t), "The game's files cannot be read: /x/romfs Run Set up again.");
        assert_eq!(fatal_message(""), "");
        assert_eq!(fatal_message("nxrt fatal report\n  ResultCode: 2001-0001 (0x00000201)\nthreads:\n"), "");
        assert_eq!(likely_cause("LIKELY CAUSE: the files are incomplete.\n\nHOST EXCEPTION").as_deref(), Some("The game stopped: the files are incomplete."));
        assert_eq!(likely_cause("HOST EXCEPTION 0xC0000005\n"), None);
    }

    #[test]
    fn the_reports_of_a_run_are_found_under_the_names_the_game_writes() {
        let dir = std::env::temp_dir().join(format!("xc2-play-reports-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        for n in ["xc2_boot_crash.txt", "xc2_boot_devicelost.txt", "nxrt.log", "other.txt"] {
            std::fs::write(dir.join(n), b"x").unwrap();
        }
        let names = |v: Vec<ReportFile>| v.into_iter().filter(|f| f.fresh).map(|f| f.name).collect::<Vec<_>>();
        assert_eq!(names(report_files(&dir, SystemTime::now())), ["xc2_boot_crash.txt", "xc2_boot_devicelost.txt", "nxrt.log"]);
        assert!(names(report_files(&dir, SystemTime::now() + Duration::from_secs(60))).is_empty(), "files of an earlier run are not fresh");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn the_log_of_a_run_is_the_one_written_last() {
        let dir = std::env::temp_dir().join(format!("xc2-play-log-name-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let start = SystemTime::now();
        let write = |n: &str, secs: u64| {
            std::fs::write(dir.join(n), b"x").unwrap();
            std::fs::File::options().write(true).open(dir.join(n)).unwrap().set_modified(start + Duration::from_secs(secs)).unwrap();
        };
        let logs = || report_files(&dir, start).into_iter().filter(|f| f.log).map(|f| f.name).collect::<Vec<_>>();
        assert!(logs().is_empty());
        write("nxrt.log", 1); // a native run's first line
        assert_eq!(logs(), ["nxrt.log"]);
        write("boot.log", 500); // the rest of the session
        assert_eq!(logs(), ["boot.log"]);
        write("nxrt.log", 900); // [log] path = nxrt.log: the whole of a later session
        assert_eq!(logs(), ["nxrt.log"]);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn folders_outside_the_container_are_mounted() {
        let p = |s: &str| PathBuf::from(s);
        let home = p("/home/me");
        let dirs = [p("/home/me/fefw"), p("/cracks/ROMs/FEFW/romfs"), p("/cracks/ROMs/FEFW/exefs"), p("/cracks/ROMs"), p("/mnt/sd/x"), p("/run/media/me/sd")];
        assert_eq!(container_mounts(&dirs, Some(&home)).as_deref(), Some("/cracks/ROMs"));
        assert_eq!(container_mounts(&[p("/home/me/a"), p("/media/b"), p("/a:b")], Some(&home)), None);
        assert_eq!(container_mounts(&[p("/games/r"), p("/srv/d")], None).as_deref(), Some("/games/r:/srv/d"));
    }

    #[test]
    fn a_runner_setting_is_split_into_words() {
        if cfg!(windows) {
            assert!(runner("wine").unwrap().is_empty());
        } else {
            assert_eq!(runner("  env WINEPREFIX=/p  wine ").unwrap(), ["env", "WINEPREFIX=/p", "wine"]);
            assert_eq!(runner(r#""/s/Proton - Experimental/proton" run"#).unwrap(), ["/s/Proton - Experimental/proton", "run"]);
            assert_eq!(runner(r"/a\ b/wine '' x").unwrap(), ["/a b/wine", "", "x"]);
            assert!(is_umu(&words("env GAMEID=1 /usr/bin/umu-run")));
            assert!(is_umu(&words("env -u WINEPREFIX -i umu-run")));
            assert!(is_umu(&words("PROTONPATH=/p umu-run")));
            assert_eq!(words(r#""C:\games" "a\"b""#), [r"C:\games", r#"a"b"#]);
            assert!(!is_umu(&words("wine")));
            let vdf = "\"path\"\t\t\"/mnt/a b\"\n  \"require_tool_appid\" \"1628350\"\n";
            assert_eq!(vdf_values(vdf, "path"), ["/mnt/a b"]);
            assert_eq!(vdf_values(vdf, "require_tool_appid"), ["1628350"]);
        }
    }

    #[test]
    fn refresh_runtime_dll_takes_the_payload_copy() {
        let root = std::env::temp_dir().join(format!("xc2-play-dll-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let app = root.join("app");
        std::fs::create_dir_all(app.join("runtime")).unwrap();
        // the copy beside the exe is the old one; the payload's is newer
        std::fs::write(root.join("xc2_rt.dll"), b"old").unwrap();
        std::thread::sleep(std::time::Duration::from_millis(20));
        std::fs::write(app.join("runtime/xc2_rt.dll"), b"new!").unwrap();
        refresh_runtime_dll(&app, &root);
        assert_eq!(std::fs::read(root.join("xc2_rt.dll")).unwrap(), b"new!", "app/runtime is the source");

        // a runtime/ folder at the root is not the source any more: a newer copy there must not be picked up
        std::fs::create_dir_all(root.join("runtime")).unwrap();
        std::thread::sleep(std::time::Duration::from_millis(20));
        std::fs::write(root.join("runtime/xc2_rt.dll"), b"residue").unwrap();
        refresh_runtime_dll(&app, &root);
        assert_eq!(std::fs::read(root.join("xc2_rt.dll")).unwrap(), b"new!", "the root runtime/ is ignored");

        // the map follows the DLL: a newer payload map replaces the one beside the exe, and an install that predates the
        // map gets it even though it has nothing there yet (otherwise the pair is new DLL + no names in a dump)
        std::fs::write(root.join("xc2_rt.map"), b"old-map").unwrap();
        std::thread::sleep(std::time::Duration::from_millis(20));
        std::fs::write(app.join("runtime/xc2_rt.map"), b"new-map").unwrap();
        refresh_runtime_dll(&app, &root);
        assert_eq!(std::fs::read(root.join("xc2_rt.map")).unwrap(), b"new-map", "the map is refreshed with the DLL");
        std::fs::remove_file(root.join("xc2_rt.map")).unwrap();
        refresh_runtime_dll(&app, &root);
        assert_eq!(std::fs::read(root.join("xc2_rt.map")).unwrap(), b"new-map", "a missing map is put there too");
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn package_command_keeps_preload_pack_and_drops_tmp() {
        let root = std::env::temp_dir().join(format!("xc2-play-pack-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(root.join("shader_cache")).unwrap();
        std::fs::write(root.join("shader_cache/spirv.preload.pack"), b"pack").unwrap();
        std::fs::write(root.join("shader_cache/spirv.preload.pack.new"), b"staged-pack").unwrap();
        std::fs::write(root.join("shader_cache/spirv.preload.pack.tmp"), b"interrupted-write").unwrap();
        let app = root.join("app");
        let _ = package_command(&app, &root, &root.join("xc2_boot.exe"), false);
        assert!(root.join("shader_cache/spirv.preload.pack").exists(), "runtime preload pack must be kept across launches");
        assert!(root.join("shader_cache/spirv.preload.pack.new").exists(), "staged .new pack is promoted by the runtime at start");
        assert!(!root.join("shader_cache/spirv.preload.pack.tmp").exists(), "interrupted .tmp pack write should be cleaned up");
        let _ = std::fs::remove_dir_all(&root);
    }
    #[test]
    fn package_command_hands_the_log_path_over_as_an_environment_value() {
        // NXRT_LOG outranks [log] path in log.cpp, and an install set up before 9d1df2b still has that key pinned in
        // its nxrt.ini: without the environment value every session of an old install overwrites one nxrt.log.
        let root = std::env::temp_dir().join(format!("xc2-play-log-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(&root).unwrap();
        let app = root.join("app");
        let cmd = package_command(&app, &root, &root.join("xc2_boot.exe"), false);
        let mut env_log = None;
        for (k, v) in cmd.get_envs() {
            if k.to_string_lossy() == "NXRT_LOG" {
                env_log = v.map(|v| v.to_string_lossy().into_owned());
            }
        }
        let log = env_log.expect("NXRT_LOG must be set beside --log");
        let want = root.join("work").join("logs");
        assert!(log.starts_with(&want.to_string_lossy().to_string()), "the session log goes under work/logs: {log}");
        assert!(log.ends_with(".log"), "one file per session: {log}");
        let args: Vec<String> = cmd.get_args().map(|a| a.to_string_lossy().into_owned()).collect();
        let i = args.iter().position(|a| a == "--log").expect("--log stays for a runtime that only knows the argument");
        assert_eq!(args[i + 1], log, "both name the same file");
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn reports_follow_play_inputs() {
        let dir = std::env::temp_dir().join(format!("xc2-report-{}", std::process::id()));
        let patched = dir.join("build/exefs-patched");
        std::fs::create_dir_all(&patched).unwrap();
        std::fs::write(patched.join("main"), "").unwrap();
        assert_eq!(package_inputs(&dir).0, dir.join("exefs"));
        std::fs::write(patched.join("m3_state.json"), "{}").unwrap();
        for (fps, rate, hz) in [(0,0,30), (30,0,30), (60,60,60), (90,90,90), (120,120,120), (240,240,240)] {
            std::fs::write(dir.join("nxrt.ini"), format!("[xc2]\nfps={fps}\n[system]\nlanguage=ja")).unwrap();
            let spec: serde_json::Value = serde_json::from_str(&report_inputs(&dir, &dir, false).unwrap()).unwrap();
            assert_eq!(Path::new(spec[0].as_str().unwrap()), patched);
            assert_eq!(spec[1]["NXRT_XC2_FPS"], rate.to_string());
            assert_eq!(spec[1]["NXRT_NVN_PRESENT_INTERVAL_HZ"], hz.to_string());
            assert_eq!(spec[1]["NXRT_SYSTEM_LANGUAGE"], "ja");
        }
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn a_native_elf_next_to_the_exe_is_preferred() {
        let root = std::env::temp_dir().join(format!("xc2-native-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(&root).unwrap();
        let exe = root.join("xc2_boot.exe");
        std::fs::write(&exe, b"MZ").unwrap();
        assert_eq!(crate::setup::native_sibling(&exe), exe);
        std::fs::write(root.join("xc2_boot"), b"not elf").unwrap();
        assert_eq!(crate::setup::native_sibling(&exe), exe, "a file without the ELF magic is ignored");
        std::fs::write(root.join("xc2_boot"), b"\x7fELF\x02\x01").unwrap();
        assert_eq!(crate::setup::native_sibling(&exe), root.join("xc2_boot"));
        assert!(crate::setup::is_native_elf(&root.join("xc2_boot")) && !crate::setup::is_native_elf(&exe));
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn the_run_folder_native_binary_is_found_and_started_like_play_linux() {
        let root = std::env::temp_dir().join(format!("xc2-native2-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(root.join("exefs")).unwrap();
        std::fs::write(root.join("xc2_boot"), b"\x7fELF\x02\x01").unwrap();
        std::fs::write(root.join("launch.env"), "# c\nNXRT_XC2_FPS=60\n").unwrap();
        let default = root.join("elsewhere").join("xc2_boot.exe");
        assert_eq!(crate::setup::resolve_exe(&root, default.clone()), root.join("xc2_boot"));
        let cmd = native_command(&root, &root.join("xc2_boot"));
        let args: Vec<_> = cmd.get_args().map(|a| a.to_string_lossy().to_string()).collect();
        assert_eq!(args[0], "--exefs");
        assert_eq!(&args[2..], ["--link", "host", "--gfx", "window", "--log", "boot.log"]);
        let env: Vec<_> = cmd.get_envs().map(|(k, v)| (k.to_string_lossy().to_string(), v.map(|v| v.to_string_lossy().to_string()))).collect();
        assert!(env.iter().any(|(k, v)| k == "NXRT_XC2_FPS" && v.as_deref() == Some("60")));
        assert!(env.iter().any(|(k, _)| k == "NXRT_INI") && !env.iter().any(|(k, _)| k == "NXRT_FS_ROMFS"));
        std::fs::remove_file(root.join("xc2_boot")).unwrap();
        assert_eq!(crate::setup::resolve_exe(&root, default.clone()), default);
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn a_native_start_reads_launch_env_like_the_script_and_keeps_the_chosen_frame_rate() {
        let root = std::env::temp_dir().join(format!("xc2-native3-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(&root).unwrap();
        std::fs::write(root.join("launch.env"), "NXRT_XC2_FPS=60\nXC2_EXEFS=\"/my games/exefs\"\nA='x y'\nB=it's\nC=\"\n").unwrap();
        std::fs::write(root.join("nxrt.ini"), "[xc2]\nfps = 30\n").unwrap();
        let cmd = native_command(&root, &root.join("xc2_boot"));
        let env: std::collections::HashMap<_, _> = cmd.get_envs().filter_map(|(k, v)| Some((k.to_str()?, v?.to_str()?))).collect();
        assert_eq!(cmd.get_args().nth(1).unwrap(), "/my games/exefs");
        assert_eq!((env["A"], env["B"], env["C"]), ("x y", "it's", "\""));
        assert_eq!((env["NXRT_XC2_FPS"], env["NXRT_NVN_PRESENT_INTERVAL_HZ"]), ("0", "30"));
        // Report starts the game with what Play starts it with
        let spec: serde_json::Value = serde_json::from_str(&report_inputs(&root, &root, true).unwrap()).unwrap();
        assert_eq!(spec[0], "/my games/exefs");
        for (k, v) in env.iter() {
            assert_eq!(spec[1][k], *v, "{k}");
        }
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn a_native_start_names_the_save_and_missing_shader_folders_unless_the_player_did() {
        let root = std::env::temp_dir().join(format!("xc2-native4-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(&root).unwrap();
        let at = |p: &str| root.join(p).to_string_lossy().into_owned();
        std::fs::write(root.join("nxrt.ini"), "[fs]\nsave_dir = save\n").unwrap();
        let (_, env) = native_inputs(&root);
        assert_eq!((&env["NXRT_FS_SAVE_DIR"], &env["NXRT_NVN_DUMP_MISSING"]), (&at("save"), &at("work/missing")));
        std::fs::write(root.join("nxrt.ini"), "[fs]\nsave_dir = /games/xc2\n[nvn]\ndump_missing = mine\n").unwrap();
        let (_, env) = native_inputs(&root);
        assert_eq!(env["NXRT_FS_SAVE_DIR"], "/games/xc2");
        assert!(!env.contains_key("NXRT_NVN_DUMP_MISSING"));
        std::fs::write(root.join("nxrt.ini"), "").unwrap();
        std::fs::write(root.join("launch.env"), "NXRT_NVN_DUMP_MISSING=/tmp/m\n").unwrap();
        let (_, env) = native_inputs(&root);
        assert!(!env.contains_key("NXRT_FS_SAVE_DIR"));
        assert_eq!(env["NXRT_NVN_DUMP_MISSING"], "/tmp/m");
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn the_shader_tools_are_found_in_a_package_and_in_an_appimage() {
        let root = std::env::temp_dir().join(format!("xc2-shader-tools-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        for (dir, files) in [
            ("win", ["tools/python/python.exe", "tools/shader-cache/build_cache.py", "tools/spirv_harness/spirv_harness.exe"]),
            ("app", ["tools/python/bin/python3", "tools/shader/cache/build_cache.py", "spirv_harness/spirv_harness"]),
        ] {
            assert!(shader_tools(&root.join(dir)).is_none());
            let want = files.map(|f| root.join(dir).join(f));
            for f in &want {
                std::fs::create_dir_all(f.parent().unwrap()).unwrap();
                std::fs::write(f, "").unwrap();
            }
            let (py, tool, harness) = shader_tools(&root.join(dir)).unwrap();
            assert_eq!([py, tool, harness], want);
        }
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn ini_fps_maps_to_30_or_60_hz() {
        let dir = std::env::temp_dir().join(format!("xc2-play-fps-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let ini = dir.join(crate::settings::GAME_INI);
        assert_eq!(fps_env_for_dir(&dir), ("60".into(), "60".into()));
        std::fs::write(&ini, "[xc2]\nfps = 0\n").unwrap();
        assert_eq!(fps_env_for_dir(&dir), ("0".into(), "30".into()));
        std::fs::write(&ini, "[xc2]\nfps = 30\n").unwrap();
        assert_eq!(fps_env_for_dir(&dir), ("0".into(), "30".into()));
        std::fs::write(&ini, "[xc2]\nfps = 90\n").unwrap();
        assert_eq!(fps_env_for_dir(&dir), ("90".into(), "90".into()));
        std::fs::write(&ini, "[xc2]\nfps = 120\n").unwrap();
        assert_eq!(fps_env_for_dir(&dir), ("120".into(), "120".into()));
        let _ = std::fs::remove_dir_all(&dir);
    }
}
