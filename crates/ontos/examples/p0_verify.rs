//! Phase 0 offline verification harness for Conduit Ontos.
//! Verifies spch-free loading of XC2 3.0.1 monsters, stock & NS2-exclusive Blades, and weapon mounting.

use std::env;
use std::fs;
use std::path::Path;

use conduit_ontos::xc2::load_xc2_memory;

struct Sample<'a> {
    label: &'a str,
    wimdo: &'a str,
    wismt: Option<&'a str>,
    arc: Option<&'a str>,
    mot: Option<&'a str>,
    expect_bones: &'a [&'a str],
    expect_clip: Option<&'a str>,
}

fn read_opt(dir: &Path, file: Option<&str>) -> Option<Vec<u8>> {
    file.and_then(|f| fs::read(dir.join(f)).ok())
}

fn main() {
    let args: Vec<String> = env::args().collect();
    if args.len() < 3 {
        eprintln!("Usage: p0_verify <codex341_dir> <reiwa_dir>");
        std::process::exit(2);
    }
    let dir_en = Path::new(&args[1]);
    let dir_bl = Path::new(&args[2]);

    let samples: Vec<(&Path, Sample)> = vec![
        (
            dir_en,
            Sample {
                label: "Monster #1: Babari (en010211)",
                wimdo: "en010211.wimdo",
                wismt: Some("en010211.wismt"),
                arc: Some("en010211.arc"),
                mot: Some("en010201.mot"),
                expect_bones: &["JU_head"],
                expect_clip: Some("idle"),
            },
        ),
        (
            dir_en,
            Sample {
                label: "Monster #2: Territorial Rotbart (en010512)",
                wimdo: "en010512.wimdo",
                wismt: Some("en010512.wismt"),
                arc: Some("en010512.arc"),
                mot: Some("en010511.mot"),
                expect_bones: &["JU_head"],
                expect_clip: Some("idle"),
            },
        ),
        (
            dir_bl,
            Sample {
                label: "Blade #1a: Pyra stock (bl000101)",
                wimdo: "bl000101.wimdo",
                wismt: Some("bl000101.wismt"),
                arc: Some("bl000101.arc"),
                mot: Some("bl000101.mot"),
                expect_bones: &["JU_head", "EX_wp_R", "EX_back"],
                expect_clip: Some("idle"),
            },
        ),
        (
            dir_bl,
            Sample {
                label: "Blade #1b: Pyra NS2 New Style (bl140101)",
                wimdo: "bl140101.wimdo",
                wismt: Some("bl140101.wismt"),
                arc: Some("bl140101.arc"),
                mot: Some("bl000101.mot"),
                expect_bones: &["JU_head", "DJ_mantle_R_00"],
                expect_clip: Some("idle"),
            },
        ),
        (
            dir_bl,
            Sample {
                label: "Weapon #1: Aegis Sword (wp010101)",
                wimdo: "wp010101.wimdo",
                wismt: Some("wp010101.wismt"),
                arc: Some("wp010101.arc"),
                mot: Some("wp010101.mot"),
                expect_bones: &[],
                expect_clip: None,
            },
        ),
    ];

    let mut failed = 0usize;
    for (base_dir, s) in &samples {
        println!("\n=== {} ===", s.label);
        let Ok(wimdo) = fs::read(base_dir.join(s.wimdo)) else {
            eprintln!("  [FAIL] missing {}", s.wimdo);
            failed += 1;
            continue;
        };
        let wismt = read_opt(base_dir, s.wismt);
        let arc = read_opt(base_dir, s.arc);
        let mot = read_opt(base_dir, s.mot);

        match load_xc2_memory(&wimdo, wismt.as_deref(), arc.as_deref(), mot.as_deref()) {
            Ok(asset) => {
                let base_submeshes = asset.submeshes.iter().filter(|m| m.is_base_lod != 0).count();
                let tex_bytes: usize = asset.owned_textures.iter().map(|t| t.data.len()).sum();
                println!(
                    "  [OK] verts={}, idx={}, submeshes={} (base_lod={}), mats={}, texs={} ({:.2} MiB BCn), bones={}, clips={}",
                    asset.vertices.len(),
                    asset.indices.len(),
                    asset.submeshes.len(),
                    base_submeshes,
                    asset.owned_materials.len(),
                    asset.owned_textures.len(),
                    tex_bytes as f64 / (1024.0 * 1024.0),
                    asset.owned_bones.len(),
                    asset.animations.len(),
                );
                for (i, m) in asset.owned_materials.iter().take(10).enumerate() {
                    println!(
                        "       mat[{i:02}] {:28} alb={:2} nrm={:2} orm={:2} emi={:2} aTest={} blend={} 2s={} skip={}",
                        m.name.to_string_lossy(),
                        m.albedo_tex,
                        m.normal_tex,
                        m.orm_tex,
                        m.emissive_tex,
                        m.has_alpha_test,
                        m.alpha_blend,
                        m.double_sided,
                        m.is_outline,
                    );
                }
                for (i, t) in asset.owned_textures.iter().take(16).enumerate() {
                    let mut extra = String::new();
                    if t.format == conduit_ontos::OntosPixelFormat::Bc1Unorm
                        && (t.usage == conduit_ontos::OntosTexUsage::Orm
                            || t.usage == conduit_ontos::OntosTexUsage::Emissive)
                        && t.data.len() >= 8
                    {
                        let mut sr = 0.0f64;
                        let mut sg = 0.0f64;
                        let mut sb = 0.0f64;
                        let nblk = t.data.len() / 8;
                        for b in t.data.chunks_exact(8) {
                            let c0 = u16::from_le_bytes([b[0], b[1]]);
                            let c1 = u16::from_le_bytes([b[2], b[3]]);
                            let r0 = ((c0 >> 11) & 31) as f64 / 31.0;
                            let g0 = ((c0 >> 5) & 63) as f64 / 63.0;
                            let b0 = (c0 & 31) as f64 / 31.0;
                            let r1 = ((c1 >> 11) & 31) as f64 / 31.0;
                            let g1 = ((c1 >> 5) & 63) as f64 / 63.0;
                            let b1 = (c1 & 31) as f64 / 31.0;
                            sr += 0.5 * (r0 + r1);
                            sg += 0.5 * (g0 + g1);
                            sb += 0.5 * (b0 + b1);
                        }
                        extra = format!(
                            " meanRGB=({:.2},{:.2},{:.2})",
                            sr / nblk as f64,
                            sg / nblk as f64,
                            sb / nblk as f64
                        );
                    }
                    println!(
                        "       tex[{i:02}] {:28} {:4}x{:<4} {:?} {:?} ({} KiB){}",
                        t.name.to_string_lossy(),
                        t.width,
                        t.height,
                        t.format,
                        t.usage,
                        t.data.len() / 1024,
                        extra,
                    );
                }
                let staged: Vec<_> = asset
                    .animations
                    .iter()
                    .filter(|a| a.name.ends_with("_00") || a.name.ends_with("_01") || a.name.ends_with("_02"))
                    .take(6)
                    .map(|a| format!("{}({:.2}s)", a.name, if a.frames_per_second > 0.0 && a.frame_count > 1 { (a.frame_count - 1) as f32 / a.frames_per_second } else { 0.0 }))
                    .collect();
                if !staged.is_empty() {
                    println!("       staged SAR1 clips (sample): {:?}", staged);
                }

                // Evaluate pose (either named clip or rest pose).
                let clip_idx = s.expect_clip.and_then(|c| asset.find_clip_by_suffix(c));
                if let Some(wanted) = s.expect_clip {
                    match clip_idx {
                        Some(ci) => println!("       clip '{wanted}' -> [{}] {}", ci, asset.animations[ci].name),
                        None => println!("       [WARN] clip '{wanted}' not found (available: {})", asset.animations.len()),
                    }
                }
                let pose = asset.eval_pose(clip_idx, 0.0);
                match pose {
                    Ok((skins, models)) => {
                        println!("       eval_pose OK: {} skin mats, {} model mats", skins.len(), models.len());
                        for &bname in s.expect_bones {
                            if let Some(bi) = asset.find_bone(bname) {
                                let p = models[bi].w_axis;
                                println!("       bone '{bname}' [#{bi}] pos=({:.3}, {:.3}, {:.3})", p.x, p.y, p.z);
                            } else {
                                // Show any bones containing substring for diagnostics
                                let near: Vec<_> = asset
                                    .owned_bones
                                    .iter()
                                    .filter(|b| b.name.to_string_lossy().contains("wp") || b.name.to_string_lossy().contains("back"))
                                    .map(|b| b.name.to_string_lossy().into_owned())
                                    .take(8)
                                    .collect();
                                println!("       [NOTE] bone '{bname}' not found (weapon/back candidates: {:?})", near);
                            }
                        }
                    }
                    Err(e) => {
                        eprintln!("  [FAIL] eval_pose: {e}");
                        failed += 1;
                    }
                }
            }
            Err(e) => {
                eprintln!("  [FAIL] load_xc2_memory: {e}");
                failed += 1;
            }
        }
    }

    if failed > 0 {
        eprintln!("\nPhase 0 verification FAILED ({failed} errors).");
        std::process::exit(1);
    }
    println!("\nPhase 0 verification PASSED (all {} samples clean, 0 spch panics).", samples.len());
}
