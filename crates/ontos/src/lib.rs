//! Conduit Ontos — Cross-title Xenoblade (XC1DE / XC2 / XC3) native asset parser & pose evaluator.

use std::cell::RefCell;
use std::ffi::{CStr, CString};
use std::os::raw::c_char;
use std::ptr;
use std::slice;

use glam::{Mat4, Quat, Vec2, Vec3};
use xc3_model::{
    animation::{Animation, BlendMode, BoneIndex},
    Skeleton,
};

pub mod xc2;

const VERSION_CSTR: &[u8] = concat!(env!("CARGO_PKG_VERSION"), "\0").as_bytes();

thread_local! {
    static LAST_ERROR: RefCell<CString> = RefCell::new(CString::new("").unwrap());
}

fn set_last_error(msg: impl Into<String>) {
    let s = msg.into().replace('\0', " ");
    LAST_ERROR.with(|slot| {
        *slot.borrow_mut() = CString::new(s).unwrap_or_else(|_| CString::new("ontos error").unwrap());
    });
}

#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum OntosResult {
    Ok = 0,
    ErrInvalidArg = 1,
    ErrParse = 2,
    ErrUnsupported = 3,
    ErrOutOfRange = 4,
}

#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum OntosPixelFormat {
    Unknown = 0,
    Rgba8Unorm = 1,
    Bc1Unorm = 2,
    Bc3Unorm = 3,
    Bc4Unorm = 4,
    Bc5Unorm = 5,
    Bc7Unorm = 6,
    Bc6hUfloat = 7,
}

#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum OntosTexUsage {
    Unknown = 0,
    Albedo = 1,
    Normal = 2,
    Orm = 3,
    Emissive = 4,
    Mask = 5,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct OntosVertex {
    pub pos: [f32; 3],
    pub normal: [f32; 3],
    pub uv0: [f32; 2],
    pub bone_indices: [u16; 4],
    pub bone_weights: [f32; 4],
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct OntosSubmesh {
    pub vertex_offset: u32,
    pub vertex_count: u32,
    pub index_offset: u32,
    pub index_count: u32,
    pub material_index: u32,
    pub lod_index: u16,
    pub is_base_lod: u8,
    pub reserved: u8,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct OntosMaterial {
    pub name: *const c_char,
    pub albedo_tex: i32,
    pub normal_tex: i32,
    pub orm_tex: i32,
    pub emissive_tex: i32,
    pub base_color: [f32; 4],
    pub alpha_test_ref: f32,
    pub has_alpha_test: u8,
    pub alpha_blend: u8,
    pub double_sided: u8,
    pub is_outline: u8,
    pub wrap_u: u8,
    pub wrap_v: u8,
    pub emissive_is_mask: u8,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct OntosTexture {
    pub name: *const c_char,
    pub width: u32,
    pub height: u32,
    pub format: OntosPixelFormat,
    pub usage: OntosTexUsage,
    pub data: *const u8,
    pub data_size: usize,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct OntosBone {
    pub name: *const c_char,
    pub parent_index: i32,
    pub inv_bind_mat: [f32; 16],
    pub rest_model_mat: [f32; 16],
}

#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum OntosFacialClipKind {
    EyeClose = 0,
    EyeBattle = 1,
    LipTalk = 2,
    EyeSurprise = 3,
    BrowSurprise = 4,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct OntosFacialInfo {
    pub morph_count: u32,
    pub morph_vert_min: u32,
    pub morph_vert_max: u32,
    pub fc_bone_count: u32,
    pub has_eye_close: u8,
    pub has_eye_battle: u8,
    pub has_lip_talk: u8,
    pub has_surprise: u8,
    pub lip_talk_duration: f32,
    pub lip_talk_peak_sec: f32,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct OntosAssetInfo {
    pub vertices: *const OntosVertex,
    pub vertex_count: u32,
    pub indices: *const u32,
    pub index_count: u32,
    pub submeshes: *const OntosSubmesh,
    pub submesh_count: u32,
    pub materials: *const OntosMaterial,
    pub material_count: u32,
    pub textures: *const OntosTexture,
    pub texture_count: u32,
    pub bones: *const OntosBone,
    pub bone_count: u32,
    pub clip_count: u32,
    pub bounds_min: [f32; 3],
    pub bounds_max: [f32; 3],
}

pub struct OwnedTexture {
    pub name: CString,
    pub width: u32,
    pub height: u32,
    pub format: OntosPixelFormat,
    pub usage: OntosTexUsage,
    pub data: Vec<u8>,
}

pub struct OwnedMaterial {
    pub name: CString,
    pub albedo_tex: i32,
    pub normal_tex: i32,
    pub orm_tex: i32,
    pub emissive_tex: i32,
    pub base_color: [f32; 4],
    pub alpha_test_ref: f32,
    pub has_alpha_test: bool,
    pub alpha_blend: u8,
    pub double_sided: bool,
    pub is_outline: bool,
    pub wrap_u: u8,
    pub wrap_v: u8,
    pub emissive_is_mask: u8,
}

pub struct OwnedBone {
    pub name: CString,
    pub parent_index: i32,
    pub inv_bind_mat: Mat4,
    pub rest_model_mat: Mat4,
}

#[derive(Debug, Clone, Copy)]
pub struct MorphDelta {
    pub vertex_index: u32,
    pub pos_delta: [f32; 3],
    pub norm_delta: [f32; 3],
}

pub struct OwnedMorphController {
    pub name: CString,
    pub canonical_lower: String,
    pub deltas: Vec<MorphDelta>,
}

pub struct OntosAsset {
    pub vertices: Vec<OntosVertex>,
    pub indices: Vec<u32>,
    pub submeshes: Vec<OntosSubmesh>,
    pub owned_materials: Vec<OwnedMaterial>,
    pub c_materials: Vec<OntosMaterial>,
    pub owned_textures: Vec<OwnedTexture>,
    pub c_textures: Vec<OntosTexture>,
    pub owned_bones: Vec<OwnedBone>,
    pub c_bones: Vec<OntosBone>,
    pub skeleton: Option<Skeleton>,
    pub animations: Vec<Animation>,
    pub clip_names: Vec<CString>,
    pub morph_controllers: Vec<OwnedMorphController>,
    pub morph_vert_min: u32,
    pub morph_vert_max: u32,
    pub extra_track_slot_to_morph: Vec<Option<usize>>,
    pub fc_bone_mask: Vec<bool>,
    pub fc_bone_count: u32,
    /// Official facial overlay clips harvested from primary or secondary `.mot`:
    /// [0]=eye_close, [1]=eye_battle, [2]=lip_talk, [3]=eye_surprise, [4]=brow_surprise
    pub facial_clips: [Option<Animation>; 5],
    pub lip_talk_peak_sec: f32,
    pub bounds_min: [f32; 3],
    pub bounds_max: [f32; 3],
}

impl OntosAsset {
    pub fn finalize_c_views(&mut self) {
        self.c_materials = self
            .owned_materials
            .iter()
            .map(|m| OntosMaterial {
                name: m.name.as_ptr(),
                albedo_tex: m.albedo_tex,
                normal_tex: m.normal_tex,
                orm_tex: m.orm_tex,
                emissive_tex: m.emissive_tex,
                base_color: m.base_color,
                alpha_test_ref: m.alpha_test_ref,
                has_alpha_test: u8::from(m.has_alpha_test),
                alpha_blend: m.alpha_blend,
                double_sided: u8::from(m.double_sided),
                is_outline: u8::from(m.is_outline),
                wrap_u: m.wrap_u,
                wrap_v: m.wrap_v,
                emissive_is_mask: m.emissive_is_mask,
            })
            .collect();

        self.c_textures = self
            .owned_textures
            .iter()
            .map(|t| OntosTexture {
                name: t.name.as_ptr(),
                width: t.width,
                height: t.height,
                format: t.format,
                usage: t.usage,
                data: if t.data.is_empty() { ptr::null() } else { t.data.as_ptr() },
                data_size: t.data.len(),
            })
            .collect();

        self.c_bones = self
            .owned_bones
            .iter()
            .map(|b| OntosBone {
                name: b.name.as_ptr(),
                parent_index: b.parent_index,
                inv_bind_mat: b.inv_bind_mat.to_cols_array(),
                rest_model_mat: b.rest_model_mat.to_cols_array(),
            })
            .collect();
    }

    pub fn find_bone(&self, name: &str) -> Option<usize> {
        self.owned_bones.iter().position(|b| b.name.to_str().ok() == Some(name))
    }

    pub fn find_morph(&self, name: &str) -> Option<usize> {
        let want = name.to_ascii_lowercase();
        self.morph_controllers
            .iter()
            .position(|m| m.canonical_lower == want)
    }

    pub fn harvest_facial_clips_from(&mut self, anims: &[Animation]) {
        const SUFFIXES: [&str; 5] = [
            "eye_close",
            "eye_battle",
            "lip_talk",
            "eye_surprise",
            "brow_surprise",
        ];
        for (slot, suf) in SUFFIXES.iter().enumerate() {
            if self.facial_clips[slot].is_some() {
                continue;
            }
            let under = format!("_{suf}");
            if let Some(found) = anims.iter().find(|a| {
                let stem = a.name.split('.').next().unwrap_or(&a.name).to_ascii_lowercase();
                stem == *suf || stem.ends_with(&under)
            }) {
                self.facial_clips[slot] = Some(found.clone());
            }
        }
        if self.lip_talk_peak_sec <= 0.0 {
            self.lip_talk_peak_sec = self.compute_lip_talk_peak_sec();
        }
    }

    fn compute_lip_talk_peak_sec(&self) -> f32 {
        let Some(anim) = self.facial_clips[2].as_ref() else {
            return 0.0;
        };
        let fps = if anim.frames_per_second > 0.0 {
            anim.frames_per_second
        } else {
            30.0
        };
        let fc = anim.frame_count.max(1);
        let mut best_frame = 0u32;
        let mut best_score = 0.0f32;

        if let Some(mt) = &anim.morph_tracks {
            let active_cnt = mt.track_indices.iter().filter(|&&x| x >= 0).count();
            if active_cnt > 0 && !self.extra_track_slot_to_morph.is_empty() {
                for f in 0..fc {
                    let mut sum = 0.0f32;
                    for (slot, &ti) in mt.track_indices.iter().enumerate() {
                        if ti < 0 {
                            continue;
                        }
                        let Some(Some(ctrl_idx)) = self.extra_track_slot_to_morph.get(slot) else {
                            continue;
                        };
                        let idx = (f as usize) * active_cnt + (ti as usize);
                        if let Some(&v) = mt.track_values.get(idx) {
                            if v.is_finite() && v > 0.0 {
                                let name = self
                                    .morph_controllers
                                    .get(*ctrl_idx)
                                    .map(|m| m.canonical_lower.as_str())
                                    .unwrap_or("");
                                let bonus = if name.contains("shout") || name.contains("open") {
                                    1.6
                                } else {
                                    1.0
                                };
                                sum += v * bonus;
                            }
                        }
                    }
                    if sum > best_score {
                        best_score = sum;
                        best_frame = f;
                    }
                }
            }
        } else if !anim.tracks.is_empty() {
            for f in 0..fc {
                let mut score = 0.0f32;
                for tr in &anim.tracks {
                    let Some(bi) = self.resolve_track_bone(&tr.bone_index) else {
                        continue;
                    };
                    if !self.fc_bone_mask.get(bi).copied().unwrap_or(false) {
                        continue;
                    }
                    if let Some(xf) = tr.sample_transform(f as f32, anim.frame_count) {
                        let rot_mag = (1.0 - xf.rotation.w.abs().min(1.0)) * 20.0;
                        let pos_mag = xf.translation.length() * 40.0;
                        score += rot_mag + pos_mag;
                    }
                }
                if score > best_score {
                    best_score = score;
                    best_frame = f;
                }
            }
        }
        (best_frame as f32) / fps
    }

    fn resolve_track_bone(&self, bi: &BoneIndex) -> Option<usize> {
        match bi {
            BoneIndex::Index(i) => (*i < self.owned_bones.len()).then_some(*i),
            BoneIndex::Name(n) => self.find_bone(n),
            BoneIndex::Hash(h) => self
                .owned_bones
                .iter()
                .position(|b| xc3_model::animation::murmur3(b.name.as_bytes()) == *h),
        }
    }

    /// Samples an `Animation`'s morph tracks at `frame` into `out_weights`.
    /// Returns true if at least one mapped morph controller slot was driven by this animation.
    pub fn sample_anim_morph_tracks(
        &self,
        anim: &Animation,
        frame: f32,
        weight_scale: f32,
        additive: bool,
        out_weights: &mut [f32],
    ) -> bool {
        let Some(mt) = &anim.morph_tracks else {
            return false;
        };
        let active_cnt = mt.track_indices.iter().filter(|&&x| x >= 0).count();
        if active_cnt == 0 || self.extra_track_slot_to_morph.is_empty() {
            return false;
        }
        let max_f = anim.frame_count.saturating_sub(1) as usize;
        let clamped_f = frame.clamp(0.0, max_f as f32);
        let f0 = (clamped_f.floor() as usize).min(max_f);
        let f1 = (clamped_f.ceil() as usize).min(max_f);
        let frac = clamped_f - (f0 as f32);

        let mut any_mapped = false;
        for (slot, &ti) in mt.track_indices.iter().enumerate() {
            if ti < 0 {
                continue;
            }
            let Some(Some(ctrl_idx)) = self.extra_track_slot_to_morph.get(slot).copied() else {
                continue;
            };
            if ctrl_idx >= out_weights.len() {
                continue;
            }
            let tiu = ti as usize;
            let idx0 = f0 * active_cnt + tiu;
            let idx1 = f1 * active_cnt + tiu;
            let Some(&v0) = mt.track_values.get(idx0) else {
                continue;
            };
            let v1 = mt.track_values.get(idx1).copied().unwrap_or(v0);
            if !v0.is_finite() || !v1.is_finite() {
                continue;
            }
            let val = (v0 + (v1 - v0) * frac) * weight_scale;
            if additive {
                out_weights[ctrl_idx] = (out_weights[ctrl_idx] + val).clamp(-0.5, 1.25);
            } else {
                out_weights[ctrl_idx] = val.clamp(-0.5, 1.25);
            }
            any_mapped = true;
        }
        any_mapped
    }

    pub fn overlay_facial_clip(
        &self,
        kind: usize,
        time_sec: f32,
        weight: f32,
        in_out_morphs: Option<&mut [f32]>,
        in_out_models: Option<&mut [f32]>,
        out_skins: Option<&mut [f32]>,
    ) -> Result<(), String> {
        let Some(anim) = self.facial_clips.get(kind).and_then(|o| o.as_ref()) else {
            return Ok(());
        };
        let w = weight.clamp(0.0, 1.25);
        if w <= 1e-4 {
            return Ok(());
        }
        let max_f = anim.frame_count.saturating_sub(1) as f32;
        let frame = if time_sec < 0.0 || anim.frame_count <= 1 || anim.frames_per_second <= 0.0 {
            max_f
        } else {
            anim.current_frame(time_sec.max(0.0)).clamp(0.0, max_f)
        };

        if let Some(mw) = in_out_morphs {
            if anim.morph_tracks.is_some() {
                self.sample_anim_morph_tracks(anim, frame, w, true, mw);
            }
        }

        // Apply FC_* bone overlay when this facial clip carries bone tracks.
        if !anim.tracks.is_empty() && self.fc_bone_count > 0 {
            if let (Some(skel), Some(models_f32)) = (self.skeleton.as_ref(), in_out_models) {
                let nb = self.owned_bones.len().min(models_f32.len() / 16);
                if nb > 0 {
                    let mut deltas: Vec<Option<Mat4>> = vec![None; nb];
                    let mut any_fc = false;
                    for tr in &anim.tracks {
                        let Some(bi) = self.resolve_track_bone(&tr.bone_index) else {
                            continue;
                        };
                        if bi >= nb || !self.fc_bone_mask.get(bi).copied().unwrap_or(false) {
                            continue;
                        }
                        let Some(src_xf) = tr.sample_transform(frame, anim.frame_count) else {
                            continue;
                        };
                        let (dt, dq, ds) = match anim.blend_mode {
                            BlendMode::Add => (
                                src_xf.translation,
                                src_xf.rotation.normalize(),
                                src_xf.scale,
                            ),
                            BlendMode::Blend => {
                                let rest_loc = skel.bones[bi].transform.to_matrix();
                                let rel = rest_loc.inverse() * src_xf.to_matrix();
                                let (s, q, t) = rel.to_scale_rotation_translation();
                                (t, q.normalize(), s)
                            }
                        };
                        let dq_short = if dq.w < 0.0 { -dq } else { dq };
                        let s_scaled = Vec3::ONE.lerp(ds, w);
                        let q_scaled = Quat::IDENTITY.slerp(dq_short, w).normalize();
                        let t_scaled = Vec3::ZERO.lerp(dt, w);
                        let dm = Mat4::from_scale_rotation_translation(s_scaled, q_scaled, t_scaled);
                        if dm.is_finite() {
                            deltas[bi] = Some(dm);
                            any_fc = true;
                        }
                    }

                    if any_fc {
                        // Snapshot original model matrices so we can compute exact local transforms before updating parents.
                        let orig_models: Vec<Mat4> = (0..nb)
                            .map(|i| {
                                let mut arr = [0.0f32; 16];
                                arr.copy_from_slice(&models_f32[i * 16..(i + 1) * 16]);
                                Mat4::from_cols_array(&arr)
                            })
                            .collect();
                        let mut cur_models = orig_models.clone();
                        let mut dirty_bone = vec![false; nb];

                        // Propagate in bone order (parents precede children; second pass handles rare out-of-order parents).
                        for _pass in 0..2 {
                            for bi in 0..nb {
                                let par = self.owned_bones[bi].parent_index;
                                let par_u = if par >= 0 && (par as usize) < nb {
                                    Some(par as usize)
                                } else {
                                    None
                                };
                                let par_dirty = par_u.map_or(false, |p| dirty_bone[p]);
                                if deltas[bi].is_none() && !par_dirty {
                                    continue;
                                }
                                let orig_local = match par_u {
                                    Some(p) => orig_models[p].inverse() * orig_models[bi],
                                    None => orig_models[bi],
                                };
                                let new_local = match deltas[bi] {
                                    Some(dm) => orig_local * dm,
                                    None => orig_local,
                                };
                                let new_model = match par_u {
                                    Some(p) => cur_models[p] * new_local,
                                    None => new_local,
                                };
                                if new_model.is_finite() {
                                    cur_models[bi] = new_model;
                                    dirty_bone[bi] = true;
                                }
                            }
                        }

                        let skins_nb = out_skins
                            .as_ref()
                            .map(|s| nb.min(s.len() / 16))
                            .unwrap_or(0);
                        let mut skins_opt = out_skins;
                        for bi in 0..nb {
                            if !dirty_bone[bi] {
                                continue;
                            }
                            models_f32[bi * 16..(bi + 1) * 16]
                                .copy_from_slice(&cur_models[bi].to_cols_array());
                            if let Some(ref mut skins_f32) = skins_opt {
                                if bi < skins_nb {
                                    let sk = cur_models[bi] * self.owned_bones[bi].inv_bind_mat;
                                    skins_f32[bi * 16..(bi + 1) * 16]
                                        .copy_from_slice(&sk.to_cols_array());
                                }
                            }
                        }
                    }
                }
            }
        }

        Ok(())
    }

    pub fn apply_morphs(
        &self,
        weights: &[f32],
        out_vertices: &mut [OntosVertex],
        vert_start: u32,
    ) {
        let start = vert_start as usize;
        let count = out_vertices.len();
        if start >= self.vertices.len() || count == 0 {
            return;
        }
        let avail = (self.vertices.len() - start).min(count);
        out_vertices[..avail].copy_from_slice(&self.vertices[start..start + avail]);

        let end = start + avail;
        let n_ctrl = self.morph_controllers.len().min(weights.len());
        let mut norm_dirty = vec![false; avail];
        let mut any_applied = false;

        for ci in 0..n_ctrl {
            let w = weights[ci];
            if !w.is_finite() || w.abs() <= 1e-4 {
                continue;
            }
            let ctrl = &self.morph_controllers[ci];
            for d in &ctrl.deltas {
                let vi = d.vertex_index as usize;
                if vi < start || vi >= end {
                    continue;
                }
                let li = vi - start;
                let v = &mut out_vertices[li];
                v.pos[0] += d.pos_delta[0] * w;
                v.pos[1] += d.pos_delta[1] * w;
                v.pos[2] += d.pos_delta[2] * w;
                v.normal[0] += d.norm_delta[0] * w;
                v.normal[1] += d.norm_delta[1] * w;
                v.normal[2] += d.norm_delta[2] * w;
                norm_dirty[li] = true;
                any_applied = true;
            }
        }

        if any_applied {
            for li in 0..avail {
                if !norm_dirty[li] {
                    continue;
                }
                let n = &mut out_vertices[li].normal;
                let len = (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt();
                if len > 1e-5 {
                    let inv = 1.0 / len;
                    n[0] *= inv;
                    n[1] *= inv;
                    n[2] *= inv;
                }
            }
        }
    }

    pub fn find_clip_by_suffix(&self, suffix: &str) -> Option<usize> {
        let lower = suffix.to_ascii_lowercase();
        let under = format!("_{lower}");
        let mut best: Option<(i32, usize)> = None;
        for (i, a) in self.animations.iter().enumerate() {
            let stem = a.name.split('.').next().unwrap_or(&a.name);
            let stem_lo = stem.to_ascii_lowercase();
            if stem_lo == lower || stem_lo.ends_with(&under) {
                // Prefer exact match, then Rex/pc000101 owner clip on multi-owner weapons
                // (e.g. wp513011_pc000101_btidle 161f straight vs pc000501_btidle 2f tilted),
                // then longer multi-frame clips over 2-frame static poses.
                let mut score: i32 = 0;
                if stem_lo == lower {
                    score += 100_000;
                }
                if stem_lo.contains("_pc000101_") {
                    score += 10_000;
                }
                score += (a.frame_count as i32).min(5000);
                if best.map_or(true, |(bs, _)| score > bs) {
                    best = Some((score, i));
                }
            }
        }
        best.map(|(_, i)| i)
    }

    pub fn eval_pose(
        &self,
        clip_index: Option<usize>,
        time_sec: f32,
    ) -> Result<(Vec<Mat4>, Vec<Mat4>), String> {
        let bone_count = self.owned_bones.len();
        if bone_count == 0 {
            return Ok((Vec::new(), Vec::new()));
        }

        let Some(idx) = clip_index else {
            let skins = vec![Mat4::IDENTITY; bone_count];
            let models = self.owned_bones.iter().map(|b| b.rest_model_mat).collect();
            return Ok((skins, models));
        };

        let anim = self
            .animations
            .get(idx)
            .ok_or_else(|| format!("clip_index {idx} out of range ({})", self.animations.len()))?;
        let skel = self
            .skeleton
            .as_ref()
            .ok_or_else(|| "asset has no skeleton".to_string())?;

        let frame = if anim.frame_count <= 1 || anim.frames_per_second <= 0.0 {
            0.0
        } else {
            anim.current_frame(time_sec.max(0.0))
        };

        let mut model_mats: Vec<Mat4> = anim
            .model_space_transforms(skel, frame)
            .into_iter()
            .enumerate()
            .map(|(i, t)| {
                let m = t.to_matrix();
                if m.is_finite() {
                    m
                } else {
                    self.owned_bones
                        .get(i)
                        .map(|b| b.rest_model_mat)
                        .unwrap_or(Mat4::IDENTITY)
                }
            })
            .collect();
        while model_mats.len() < bone_count {
            model_mats.push(self.owned_bones[model_mats.len()].rest_model_mat);
        }

        // Systemic dual-character companion T-pose guard (e.g. Ursula bl301501_BoneA + Beary bl301501_BoneB):
        // In battle-idle / max-affinity / guard clips, XC2 leaves secondary companion rigs frozen in exact
        // rest T-pose because the engine overlays a separate companion idle layer at runtime.
        // Detect any secondary root-level subtree (>= 15 bones) that is 100% frozen at rest pose in the
        // current clip, and drive that subtree from the asset's `idle` clip when `idle` actively poses it.
        if let Some(idle_idx) = self.find_clip_by_suffix("idle") {
            if idle_idx != idx {
                let root_children: Vec<usize> = self
                    .owned_bones
                    .iter()
                    .enumerate()
                    .filter(|(_, b)| b.parent_index == 0)
                    .map(|(i, _)| i)
                    .collect();
                if root_children.len() >= 2 {
                    // Assign each bone to its root-level child group.
                    let mut group_of: Vec<Option<usize>> = vec![None; bone_count];
                    for i in 0..bone_count {
                        let mut cur = i;
                        let mut guard = 0;
                        while cur < bone_count && guard < bone_count {
                            let p = self.owned_bones[cur].parent_index;
                            if p == 0 {
                                group_of[i] = Some(cur);
                                break;
                            }
                            if p < 0 {
                                break;
                            }
                            cur = p as usize;
                            guard += 1;
                        }
                    }

                    let mut frozen_groups: Vec<usize> = Vec::new();
                    for &rc in &root_children {
                        let mut cnt = 0usize;
                        let mut frozen_cnt = 0usize;
                        for i in 0..bone_count {
                            if group_of[i] == Some(rc) {
                                cnt += 1;
                                let r = self.owned_bones[i].rest_model_mat;
                                let m = model_mats[i];
                                let dp = (m.w_axis - r.w_axis).length();
                                let dr = (m.x_axis - r.x_axis).length()
                                    + (m.y_axis - r.y_axis).length();
                                if dp < 0.01 && dr < 0.01 {
                                    frozen_cnt += 1;
                                }
                            }
                        }
                        // Trigger if >= 85% of a >= 15-bone companion rig is frozen in bind T-pose.
                        if cnt >= 15 && frozen_cnt * 100 >= cnt * 85 {
                            frozen_groups.push(rc);
                        }
                    }

                    if !frozen_groups.is_empty() {
                        if let Some(idle_anim) = self.animations.get(idle_idx) {
                            let idle_dur = if idle_anim.frames_per_second > 0.0
                                && idle_anim.frame_count > 1
                            {
                                (idle_anim.frame_count - 1) as f32 / idle_anim.frames_per_second
                            } else {
                                0.0
                            };
                            let idle_t = if idle_dur > 0.001 {
                                time_sec.max(0.0) % idle_dur
                            } else {
                                0.0
                            };
                            let idle_frame = if idle_anim.frame_count <= 1
                                || idle_anim.frames_per_second <= 0.0
                            {
                                0.0
                            } else {
                                idle_anim.current_frame(idle_t)
                            };
                            let idle_xforms = idle_anim.model_space_transforms(skel, idle_frame);
                            for &fg in &frozen_groups {
                                // Only substitute if `idle` actually animates this companion subtree.
                                let mut idle_max = 0.0f32;
                                for i in 0..bone_count {
                                    if group_of[i] == Some(fg) {
                                        if let Some(t) = idle_xforms.get(i) {
                                            let m = t.to_matrix();
                                            let r = self.owned_bones[i].rest_model_mat;
                                            let dp = (m.w_axis - r.w_axis).length();
                                            let dr = (m.x_axis - r.x_axis).length()
                                                + (m.y_axis - r.y_axis).length();
                                            idle_max = idle_max.max(dp).max(dr);
                                        }
                                    }
                                }
                                if idle_max > 0.05 {
                                    // Preserve spatial clearance between the primary rig and the substituted
                                    // companion rig: e.g. in `idle`, Ursula rides on Beary's back at (0,0,0),
                                    // whereas in `btidle` Ursula stands on the ground at (0,0,0) and Beary
                                    // stands behind her (btstart last frame: Z=-0.93m, btend frame 0: Z=-0.84m).
                                    // Placing `idle`'s Beary unshifted at (0,0,0) would swallow Ursula inside Beary.
                                    let idle_fg_pos = idle_xforms
                                        .get(fg)
                                        .map(|t| t.to_matrix().w_axis.truncate())
                                        .unwrap_or(Vec3::ZERO);
                                    let cur_fg_pos = model_mats[fg].w_axis.truncate();

                                    // Pick primary (non-frozen) character hip/root to measure clearance.
                                    let pri_bone = root_children
                                        .iter()
                                        .copied()
                                        .find(|rc| !frozen_groups.contains(rc))
                                        .and_then(|pri_rc| {
                                            self.owned_bones
                                                .iter()
                                                .enumerate()
                                                .find(|(_, b)| b.parent_index == pri_rc as i32)
                                                .map(|(i, _)| i)
                                                .or(Some(pri_rc))
                                        });
                                    let cur_pri_pos = pri_bone
                                        .map(|bi| model_mats[bi].w_axis.truncate())
                                        .unwrap_or(Vec3::ZERO);
                                    let idle_pri_pos = pri_bone
                                        .and_then(|bi| idle_xforms.get(bi))
                                        .map(|t| t.to_matrix().w_axis.truncate())
                                        .unwrap_or(cur_pri_pos);

                                    let idle_horiz_sep = Vec2::new(
                                        idle_fg_pos.x - cur_pri_pos.x,
                                        idle_fg_pos.z - cur_pri_pos.z,
                                    )
                                    .length();
                                    let needs_clearance = idle_horiz_sep < 0.85
                                        || (idle_pri_pos.y - cur_pri_pos.y).abs() > 0.35;

                                    let shift = if needs_clearance {
                                        // Prefer official battle stance anchor from `btstart` end frame or `btend` start frame.
                                        let mut anchor_xz: Option<Vec2> = None;
                                        if let Some(bs_idx) = self.find_clip_by_suffix("btstart") {
                                            if let Some(bs) = self.animations.get(bs_idx) {
                                                let end_f = bs.frame_count.saturating_sub(1) as f32;
                                                let xf = bs.model_space_transforms(skel, end_f);
                                                if let Some(t) = xf.get(fg) {
                                                    let p = t.to_matrix().w_axis;
                                                    let rel = Vec2::new(p.x - cur_pri_pos.x, p.z - cur_pri_pos.z);
                                                    if rel.length() >= 0.50 {
                                                        anchor_xz = Some(rel);
                                                    }
                                                }
                                            }
                                        }
                                        if anchor_xz.is_none() {
                                            if let Some(be_idx) = self.find_clip_by_suffix("btend") {
                                                if let Some(be) = self.animations.get(be_idx) {
                                                    let xf = be.model_space_transforms(skel, 0.0);
                                                    if let Some(t) = xf.get(fg) {
                                                        let p = t.to_matrix().w_axis;
                                                        let rel = Vec2::new(p.x - cur_pri_pos.x, p.z - cur_pri_pos.z);
                                                        if rel.length() >= 0.50 {
                                                            anchor_xz = Some(rel);
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                        let rel = anchor_xz.unwrap_or_else(|| {
                                            let r = Vec2::new(
                                                cur_fg_pos.x - cur_pri_pos.x,
                                                cur_fg_pos.z - cur_pri_pos.z,
                                            );
                                            if r.length() >= 0.25 { r } else { Vec2::new(0.0, -1.12) }
                                        });
                                        let dir = rel.normalize_or_zero();
                                        // Keep companion tightly behind primary with zero mesh overlap (1.12m).
                                        let dist = rel.length().clamp(1.12, 1.35);
                                        let target_xz = Vec2::new(cur_pri_pos.x, cur_pri_pos.z) + dir * dist;
                                        Mat4::from_translation(Vec3::new(
                                            target_xz.x - idle_fg_pos.x,
                                            0.0,
                                            target_xz.y - idle_fg_pos.z,
                                        ))
                                    } else {
                                        Mat4::IDENTITY
                                    };

                                    for i in 0..bone_count {
                                        if group_of[i] == Some(fg) {
                                            if let Some(t) = idle_xforms.get(i) {
                                                let m = shift * t.to_matrix();
                                                if m.is_finite() {
                                                    model_mats[i] = m;
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        let mut skin_mats = Vec::with_capacity(bone_count);
        for (i, bone) in self.owned_bones.iter().enumerate() {
            skin_mats.push(model_mats[i] * bone.inv_bind_mat);
        }
        Ok((skin_mats, model_mats))
    }
}

#[no_mangle]
pub extern "C" fn ontos_version() -> *const c_char {
    VERSION_CSTR.as_ptr() as *const c_char
}

#[no_mangle]
pub extern "C" fn ontos_last_error() -> *const c_char {
    LAST_ERROR.with(|slot| slot.borrow().as_ptr())
}

#[no_mangle]
pub unsafe extern "C" fn ontos_load_xc2_memory(
    wimdo: *const u8,
    wimdo_len: usize,
    wismt: *const u8,
    wismt_len: usize,
    arc: *const u8,
    arc_len: usize,
    mot: *const u8,
    mot_len: usize,
) -> *mut OntosAsset {
    if wimdo.is_null() || wimdo_len == 0 {
        set_last_error("wimdo buffer is null or empty");
        return ptr::null_mut();
    }
    let wimdo_slice = slice::from_raw_parts(wimdo, wimdo_len);
    let wismt_slice = if !wismt.is_null() && wismt_len > 0 {
        Some(slice::from_raw_parts(wismt, wismt_len))
    } else {
        None
    };
    let arc_slice = if !arc.is_null() && arc_len > 0 {
        Some(slice::from_raw_parts(arc, arc_len))
    } else {
        None
    };
    let mot_slice = if !mot.is_null() && mot_len > 0 {
        Some(slice::from_raw_parts(mot, mot_len))
    } else {
        None
    };

    match xc2::load_xc2_memory(wimdo_slice, wismt_slice, arc_slice, mot_slice) {
        Ok(mut asset) => {
            asset.finalize_c_views();
            set_last_error("");
            Box::into_raw(Box::new(asset))
        }
        Err(e) => {
            set_last_error(e);
            ptr::null_mut()
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn ontos_free(asset: *mut OntosAsset) {
    if !asset.is_null() {
        drop(Box::from_raw(asset));
    }
}

#[no_mangle]
pub unsafe extern "C" fn ontos_get_info(
    asset: *const OntosAsset,
    out_info: *mut OntosAssetInfo,
) -> OntosResult {
    if asset.is_null() || out_info.is_null() {
        set_last_error("null pointer passed to ontos_get_info");
        return OntosResult::ErrInvalidArg;
    }
    let a = &*asset;
    *out_info = OntosAssetInfo {
        vertices: if a.vertices.is_empty() { ptr::null() } else { a.vertices.as_ptr() },
        vertex_count: a.vertices.len() as u32,
        indices: if a.indices.is_empty() { ptr::null() } else { a.indices.as_ptr() },
        index_count: a.indices.len() as u32,
        submeshes: if a.submeshes.is_empty() { ptr::null() } else { a.submeshes.as_ptr() },
        submesh_count: a.submeshes.len() as u32,
        materials: if a.c_materials.is_empty() { ptr::null() } else { a.c_materials.as_ptr() },
        material_count: a.c_materials.len() as u32,
        textures: if a.c_textures.is_empty() { ptr::null() } else { a.c_textures.as_ptr() },
        texture_count: a.c_textures.len() as u32,
        bones: if a.c_bones.is_empty() { ptr::null() } else { a.c_bones.as_ptr() },
        bone_count: a.c_bones.len() as u32,
        clip_count: a.animations.len() as u32,
        bounds_min: a.bounds_min,
        bounds_max: a.bounds_max,
    };
    OntosResult::Ok
}

#[no_mangle]
pub unsafe extern "C" fn ontos_find_bone(asset: *const OntosAsset, name: *const c_char) -> i32 {
    if asset.is_null() || name.is_null() {
        return -1;
    }
    let Ok(s) = CStr::from_ptr(name).to_str() else {
        return -1;
    };
    (*asset).find_bone(s).map(|i| i as i32).unwrap_or(-1)
}

#[no_mangle]
pub unsafe extern "C" fn ontos_clip_name(
    asset: *const OntosAsset,
    clip_index: u32,
) -> *const c_char {
    if asset.is_null() {
        return ptr::null();
    }
    let a = &*asset;
    a.clip_names
        .get(clip_index as usize)
        .map(|s| s.as_ptr())
        .unwrap_or(ptr::null())
}

#[no_mangle]
pub unsafe extern "C" fn ontos_clip_duration(
    asset: *const OntosAsset,
    clip_index: u32,
) -> f32 {
    if asset.is_null() {
        return 0.0;
    }
    let asset_ref = &*asset;
    let Some(a) = asset_ref.animations.get(clip_index as usize) else {
        return 0.0;
    };
    if a.frames_per_second > 0.0 && a.frame_count > 1 {
        (a.frame_count - 1) as f32 / a.frames_per_second
    } else {
        0.0
    }
}

#[no_mangle]
pub unsafe extern "C" fn ontos_find_clip(asset: *const OntosAsset, suffix: *const c_char) -> i32 {
    if asset.is_null() || suffix.is_null() {
        return -1;
    }
    let Ok(s) = CStr::from_ptr(suffix).to_str() else {
        return -1;
    };
    (*asset).find_clip_by_suffix(s).map(|i| i as i32).unwrap_or(-1)
}

#[no_mangle]
pub unsafe extern "C" fn ontos_eval_pose(
    asset: *const OntosAsset,
    clip_index: i32,
    time_sec: f32,
    out_skin_mats_4x4: *mut f32,
    out_model_mats_4x4: *mut f32,
    max_bones: u32,
) -> OntosResult {
    if asset.is_null() {
        set_last_error("null asset passed to ontos_eval_pose");
        return OntosResult::ErrInvalidArg;
    }
    let a = &*asset;
    let clip = if clip_index < 0 {
        None
    } else {
        Some(clip_index as usize)
    };
    match a.eval_pose(clip, time_sec) {
        Ok((skins, models)) => {
            let n = skins.len().min(max_bones as usize);
            if !out_skin_mats_4x4.is_null() {
                let dst = slice::from_raw_parts_mut(out_skin_mats_4x4, n * 16);
                for (i, m) in skins.iter().take(n).enumerate() {
                    dst[i * 16..(i + 1) * 16].copy_from_slice(&m.to_cols_array());
                }
            }
            if !out_model_mats_4x4.is_null() {
                let dst = slice::from_raw_parts_mut(out_model_mats_4x4, n * 16);
                for (i, m) in models.iter().take(n).enumerate() {
                    dst[i * 16..(i + 1) * 16].copy_from_slice(&m.to_cols_array());
                }
            }
            OntosResult::Ok
        }
        Err(e) => {
            set_last_error(e);
            OntosResult::ErrOutOfRange
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn ontos_load_extra_mot(
    asset: *mut OntosAsset,
    mot: *const u8,
    mot_len: usize,
) -> OntosResult {
    if asset.is_null() || mot.is_null() || mot_len == 0 {
        return OntosResult::ErrInvalidArg;
    }
    let a = &mut *asset;
    let mot_slice = slice::from_raw_parts(mot, mot_len);
    let anims = xc2::load_animations_from_mot(mot_slice);
    a.harvest_facial_clips_from(&anims);
    // When primary .mot (e.g. Blade Drawn Vanguard blXXXX09.mot) lacks Blade Arts / Specials,
    // merge the base .mot's arts_* / deathblow_* clips so Drawn stance plays all weapon-transforming
    // Blade Arts & Specials in lockstep with mounted wp*.mot animations.
    let has_arts_or_special = a.animations.iter().any(|an| {
        let lo = an.name.to_ascii_lowercase();
        lo.contains("_arts_") || lo.contains("_deathblow_")
    });
    if !has_arts_or_special {
        for an in anims {
            let lo = an.name.to_ascii_lowercase();
            if lo.contains("_arts_") || lo.contains("_deathblow_") {
                if let Ok(cs) = CString::new(an.name.clone()) {
                    a.clip_names.push(cs);
                    a.animations.push(an);
                }
            }
        }
    }
    OntosResult::Ok
}

#[no_mangle]
pub unsafe extern "C" fn ontos_get_facial_info(
    asset: *const OntosAsset,
    out_info: *mut OntosFacialInfo,
) -> OntosResult {
    if asset.is_null() || out_info.is_null() {
        return OntosResult::ErrInvalidArg;
    }
    let a = &*asset;
    let lip_dur = a.facial_clips[2].as_ref().map_or(0.0, |an| {
        if an.frames_per_second > 0.0 && an.frame_count > 1 {
            (an.frame_count - 1) as f32 / an.frames_per_second
        } else {
            0.0
        }
    });
    *out_info = OntosFacialInfo {
        morph_count: a.morph_controllers.len() as u32,
        morph_vert_min: a.morph_vert_min,
        morph_vert_max: a.morph_vert_max,
        fc_bone_count: a.fc_bone_count,
        has_eye_close: u8::from(a.facial_clips[0].is_some()),
        has_eye_battle: u8::from(a.facial_clips[1].is_some()),
        has_lip_talk: u8::from(a.facial_clips[2].is_some()),
        has_surprise: u8::from(a.facial_clips[3].is_some() || a.facial_clips[4].is_some()),
        lip_talk_duration: lip_dur,
        lip_talk_peak_sec: a.lip_talk_peak_sec,
    };
    OntosResult::Ok
}

#[no_mangle]
pub unsafe extern "C" fn ontos_morph_name(
    asset: *const OntosAsset,
    morph_index: u32,
) -> *const c_char {
    if asset.is_null() {
        return ptr::null();
    }
    let a = &*asset;
    a.morph_controllers
        .get(morph_index as usize)
        .map(|m| m.name.as_ptr())
        .unwrap_or(ptr::null())
}

#[no_mangle]
pub unsafe extern "C" fn ontos_find_morph(
    asset: *const OntosAsset,
    name: *const c_char,
) -> i32 {
    if asset.is_null() || name.is_null() {
        return -1;
    }
    let Ok(s) = CStr::from_ptr(name).to_str() else {
        return -1;
    };
    (*asset).find_morph(s).map(|i| i as i32).unwrap_or(-1)
}

#[no_mangle]
pub unsafe extern "C" fn ontos_eval_clip_morphs(
    asset: *const OntosAsset,
    clip_index: i32,
    time_sec: f32,
    out_weights: *mut f32,
    max_weights: u32,
    out_has_tracks: *mut u8,
) -> OntosResult {
    if asset.is_null() {
        return OntosResult::ErrInvalidArg;
    }
    if !out_has_tracks.is_null() {
        *out_has_tracks = 0;
    }
    let a = &*asset;
    let n = a.morph_controllers.len().min(max_weights as usize);
    if !out_weights.is_null() && n > 0 {
        let dst = slice::from_raw_parts_mut(out_weights, n);
        dst.fill(0.0);
        if clip_index >= 0 {
            if let Some(anim) = a.animations.get(clip_index as usize) {
                let frame = if anim.frame_count <= 1 || anim.frames_per_second <= 0.0 {
                    0.0
                } else {
                    anim.current_frame(time_sec.max(0.0))
                };
                let has = a.sample_anim_morph_tracks(anim, frame, 1.0, false, dst);
                if !out_has_tracks.is_null() {
                    *out_has_tracks = u8::from(has);
                }
            }
        }
    }
    OntosResult::Ok
}

#[no_mangle]
pub unsafe extern "C" fn ontos_overlay_facial_clip(
    asset: *const OntosAsset,
    facial_kind: u32,
    time_sec: f32,
    weight: f32,
    in_out_morph_weights: *mut f32,
    max_morphs: u32,
    in_out_model_mats_4x4: *mut f32,
    out_skin_mats_4x4: *mut f32,
    max_bones: u32,
) -> OntosResult {
    if asset.is_null() || facial_kind >= 5 {
        return OntosResult::ErrInvalidArg;
    }
    let a = &*asset;
    let morphs = if !in_out_morph_weights.is_null() && max_morphs > 0 {
        Some(slice::from_raw_parts_mut(
            in_out_morph_weights,
            a.morph_controllers.len().min(max_morphs as usize),
        ))
    } else {
        None
    };
    let nb = a.owned_bones.len().min(max_bones as usize);
    let models = if !in_out_model_mats_4x4.is_null() && nb > 0 {
        Some(slice::from_raw_parts_mut(in_out_model_mats_4x4, nb * 16))
    } else {
        None
    };
    let skins = if !out_skin_mats_4x4.is_null() && nb > 0 {
        Some(slice::from_raw_parts_mut(out_skin_mats_4x4, nb * 16))
    } else {
        None
    };
    match a.overlay_facial_clip(facial_kind as usize, time_sec, weight, morphs, models, skins) {
        Ok(()) => OntosResult::Ok,
        Err(e) => {
            set_last_error(e);
            OntosResult::ErrOutOfRange
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn ontos_apply_morphs(
    asset: *const OntosAsset,
    weights: *const f32,
    weight_count: u32,
    out_vertices: *mut OntosVertex,
    vert_start: u32,
    vert_count: u32,
) -> OntosResult {
    if asset.is_null() || out_vertices.is_null() {
        return OntosResult::ErrInvalidArg;
    }
    let a = &*asset;
    let w_slice = if !weights.is_null() && weight_count > 0 {
        slice::from_raw_parts(weights, weight_count as usize)
    } else {
        &[]
    };
    let out_slice = slice::from_raw_parts_mut(out_vertices, vert_count as usize);
    a.apply_morphs(w_slice, out_slice, vert_start);
    OntosResult::Ok
}
