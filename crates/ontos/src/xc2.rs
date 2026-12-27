//! XC2 (Switch 1 / Switch 2 Edition 3.0.1) spch-free in-memory loader.

use std::collections::HashMap;
use std::ffi::CString;

use glam::{Mat4, Vec2, Vec3, Vec4};
use xc3_lib::{
    bc::{Bc, BcData},
    mibl::{ImageFormat, Mibl},
    msrd::{
        streaming::{ExtractedTexture, HighTexture},
        Msrd, StreamingData, StreamingInner,
    },
    mxmd::{
        BlendMode, CullMode, DepthFunc, Materials, Mxmd, MxmdInner, PackedTextures, Skinning,
        TextureUsage,
    },
    sar1::Sar1,
    vertex::VertexData,
    xbc1::Xbc1,
};
use xc3_model::{
    animation::Animation,
    vertex::{AttributeData, ModelBuffers},
    ImageTexture, LodData, Model, Skeleton,
};

use crate::{
    MorphDelta, OntosAsset, OntosPixelFormat, OntosSubmesh, OntosTexUsage, OntosVertex, OwnedBone,
    OwnedMaterial, OwnedMorphController, OwnedTexture,
};

fn strip_shape_suffix(raw: &str) -> &str {
    // Some XC2 models (e.g. pc000501 Morag, bl000301 Dromarch) append "Shape1" to name1.
    if let Some(pos) = raw.rfind("Shape") {
        let tail = &raw[pos + 5..];
        if tail.chars().all(|c| c.is_ascii_digit()) {
            return &raw[..pos];
        }
    }
    raw
}

fn sanitize_cstr(s: &str) -> CString {
    CString::new(s.replace('\0', "_")).unwrap_or_else(|_| CString::new("").unwrap())
}

fn map_pixel_format(fmt: ImageFormat) -> OntosPixelFormat {
    match fmt {
        ImageFormat::R8G8B8A8Unorm => OntosPixelFormat::Rgba8Unorm,
        ImageFormat::BC1Unorm => OntosPixelFormat::Bc1Unorm,
        ImageFormat::BC3Unorm => OntosPixelFormat::Bc3Unorm,
        ImageFormat::BC4Unorm => OntosPixelFormat::Bc4Unorm,
        ImageFormat::BC5Unorm => OntosPixelFormat::Bc5Unorm,
        ImageFormat::BC7Unorm => OntosPixelFormat::Bc7Unorm,
        _ => OntosPixelFormat::Unknown,
    }
}

fn classify_tex_usage(name: &str, usage: Option<TextureUsage>, fmt: OntosPixelFormat) -> OntosTexUsage {
    let up = name.to_ascii_uppercase();
    if up.contains("_NRM") || up.contains("NORMAL") {
        return OntosTexUsage::Normal;
    }
    if up.contains("_EMI") || up.contains("_GLM") || up.contains("_GLO") || up.contains("GLOW") {
        return OntosTexUsage::Emissive;
    }
    if up.contains("_DPS") || up.contains("DEPTH") {
        return OntosTexUsage::Unknown;
    }
    if up.contains("_PRM")
        || up.contains("_SPM")
        || up.contains("_MTL")
        || up.contains("_RGH")
        || up.contains("_SPC")
        || up.contains("_ORM")
    {
        return OntosTexUsage::Orm;
    }
    if up.contains("_COL") || up.contains("ALBEDO") || up.contains("DIFF") {
        return OntosTexUsage::Albedo;
    }
    if up.contains("_MSK") || up.contains("_ALP") || up.contains("MASK") || up.ends_with("_A") {
        return OntosTexUsage::Mask;
    }
    match usage {
        Some(TextureUsage::Nrm) | Some(TextureUsage::Nrm2) => OntosTexUsage::Normal,
        Some(TextureUsage::Col) | Some(TextureUsage::Col2) | Some(TextureUsage::Col3) | Some(TextureUsage::Col4) => {
            OntosTexUsage::Albedo
        }
        Some(TextureUsage::Temp) => {
            if fmt == OntosPixelFormat::Bc5Unorm {
                OntosTexUsage::Normal
            } else {
                OntosTexUsage::Unknown
            }
        }
        _ => {
            if fmt == OntosPixelFormat::Bc5Unorm {
                OntosTexUsage::Normal
            } else {
                OntosTexUsage::Unknown
            }
        }
    }
}

fn mip0_byte_size(w: u32, h: u32, fmt: OntosPixelFormat) -> usize {
    let bw = ((w.max(1) + 3) / 4) as usize;
    let bh = ((h.max(1) + 3) / 4) as usize;
    match fmt {
        OntosPixelFormat::Bc1Unorm | OntosPixelFormat::Bc4Unorm => bw * bh * 8,
        OntosPixelFormat::Bc3Unorm
        | OntosPixelFormat::Bc5Unorm
        | OntosPixelFormat::Bc7Unorm
        | OntosPixelFormat::Bc6hUfloat => bw * bh * 16,
        OntosPixelFormat::Rgba8Unorm => (w as usize) * (h as usize) * 4,
        OntosPixelFormat::Unknown => 0,
    }
}

fn build_owned_texture_from_extracted(ext: &ExtractedTexture<Mibl, TextureUsage>) -> Result<OwnedTexture, String> {
    let surface = ext
        .surface_final()
        .map_err(|e| format!("deswizzle texture '{}': {e}", ext.name))?;
    let img_fmt: ImageFormat = surface
        .image_format
        .try_into()
        .map_err(|e| format!("unsupported texture format for '{}': {e:?}", ext.name))?;
    let fmt = map_pixel_format(img_fmt);
    let (final_fmt, mip0) = if fmt != OntosPixelFormat::Unknown {
        let want = mip0_byte_size(surface.width, surface.height, fmt);
        if want > 0 && surface.data.len() >= want {
            (fmt, surface.data[..want].to_vec())
        } else {
            // Fallback to RGBA8 decode for edge formats / mip layouts.
            let rgba = surface
                .as_ref()
                .decode_layers_mipmaps_rgba8(0..1, 0..1)
                .map_err(|e| format!("decode fallback RGBA8 '{}': {e}", ext.name))?;
            (OntosPixelFormat::Rgba8Unorm, rgba.data)
        }
    } else {
        let rgba = surface
            .as_ref()
            .decode_layers_mipmaps_rgba8(0..1, 0..1)
            .map_err(|e| format!("decode RGBA8 '{}': {e}", ext.name))?;
        (OntosPixelFormat::Rgba8Unorm, rgba.data)
    };
    let usage = classify_tex_usage(&ext.name, Some(ext.usage), final_fmt);
    Ok(OwnedTexture {
        name: sanitize_cstr(&ext.name),
        width: surface.width,
        height: surface.height,
        format: final_fmt,
        usage,
        data: mip0,
    })
}

fn build_owned_textures_from_packed(packed: Option<&PackedTextures>) -> Result<Vec<OwnedTexture>, String> {
    let Some(packed) = packed else {
        return Ok(Vec::new());
    };
    let mut out = Vec::with_capacity(packed.textures.len());
    for pt in &packed.textures {
        let mibl = Mibl::from_bytes(&pt.mibl_data)
            .map_err(|e| format!("parse packed Mibl '{}': {e}", pt.name))?;
        let img = ImageTexture::from_mibl(&mibl, Some(pt.name.clone()), Some(pt.usage))
            .map_err(|e| format!("deswizzle packed '{}': {e}", pt.name))?;
        let fmt = map_pixel_format(img.image_format);
        let want = mip0_byte_size(img.width, img.height, fmt);
        let (final_fmt, mip0) = if fmt != OntosPixelFormat::Unknown && want > 0 && img.image_data.len() >= want {
            (fmt, img.image_data[..want].to_vec())
        } else {
            let rgba = img
                .to_surface()
                .decode_layers_mipmaps_rgba8(0..1, 0..1)
                .map_err(|e| format!("decode packed RGBA8 '{}': {e}", pt.name))?;
            (OntosPixelFormat::Rgba8Unorm, rgba.data)
        };
        let usage = classify_tex_usage(&pt.name, Some(pt.usage), final_fmt);
        out.push(OwnedTexture {
            name: sanitize_cstr(&pt.name),
            width: img.width,
            height: img.height,
            format: final_fmt,
            usage,
            data: mip0,
        });
    }
    Ok(out)
}

struct DecodedRgba {
    width: u32,
    height: u32,
    rgba: Vec<u8>,
}

enum TexDecodeSource<'a> {
    Extracted(&'a [ExtractedTexture<Mibl, TextureUsage>]),
    Packed(Option<&'a PackedTextures>),
}

impl<'a> TexDecodeSource<'a> {
    fn decode_rgba8(&self, idx: usize) -> Option<DecodedRgba> {
        match self {
            TexDecodeSource::Extracted(list) => {
                let ext = list.get(idx)?;
                let surface = ext.surface_final().ok()?;
                let rgba = surface.as_ref().decode_layers_mipmaps_rgba8(0..1, 0..1).ok()?;
                Some(DecodedRgba {
                    width: surface.width,
                    height: surface.height,
                    rgba: rgba.data,
                })
            }
            TexDecodeSource::Packed(Some(packed)) => {
                let pt = packed.textures.get(idx)?;
                let mibl = Mibl::from_bytes(&pt.mibl_data).ok()?;
                let img = ImageTexture::from_mibl(&mibl, Some(pt.name.clone()), Some(pt.usage)).ok()?;
                let rgba = img.to_surface().decode_layers_mipmaps_rgba8(0..1, 0..1).ok()?;
                Some(DecodedRgba {
                    width: img.width,
                    height: img.height,
                    rgba: rgba.data,
                })
            }
            TexDecodeSource::Packed(None) => None,
        }
    }
}

fn combine_albedo_and_mask(albedo: &DecodedRgba, mask: &DecodedRgba, name: &str) -> OwnedTexture {
    let w = albedo.width.max(1);
    let h = albedo.height.max(1);
    let mw = mask.width.max(1);
    let mh = mask.height.max(1);
    let mut out = albedo.rgba.clone();
    let pixels = (w as usize) * (h as usize);
    if out.len() >= pixels * 4 && mask.rgba.len() >= (mw as usize) * (mh as usize) * 4 {
        for y in 0..h as usize {
            let my = ((y * (mh as usize)) / (h as usize)).min(mh as usize - 1);
            for x in 0..w as usize {
                let mx = ((x * (mw as usize)) / (w as usize)).min(mw as usize - 1);
                let mi = (my * (mw as usize) + mx) * 4;
                let oi = (y * (w as usize) + x) * 4;
                // Mask textures store opacity in the R channel (single-channel or grayscale BC1/BC4).
                out[oi + 3] = mask.rgba[mi];
            }
        }
    }
    OwnedTexture {
        name: sanitize_cstr(name),
        width: w,
        height: h,
        format: OntosPixelFormat::Rgba8Unorm,
        usage: OntosTexUsage::Albedo,
        data: out,
    }
}

/// Extracts VertexData + highest-resolution Mibl textures from a `.wismt` `Msrd`
/// **without** touching `shader_entry_index` (`spch`).
fn extract_msrd_spch_free(
    streaming: &StreamingData,
    data: &[u8],
) -> Result<(VertexData, Vec<OwnedTexture>, Vec<ExtractedTexture<Mibl, TextureUsage>>), String> {
    let stream0 = streaming
        .decompress_stream(0, data)
        .map_err(|e| format!("decompress msrd stream 0: {e}"))?;

    let v_entry = streaming
        .stream_entries
        .get(streaming.vertex_data_entry_index as usize)
        .ok_or_else(|| "missing msrd vertex_data_entry_index".to_string())?;
    let v_start = v_entry.offset as usize;
    let v_end = v_start
        .checked_add(v_entry.size as usize)
        .ok_or_else(|| "vertex entry offset overflow".to_string())?;
    let v_bytes = stream0
        .get(v_start..v_end)
        .ok_or_else(|| "vertex entry out of stream0 bounds".to_string())?;
    let vertex_data =
        VertexData::from_bytes(v_bytes).map_err(|e| format!("parse VertexData: {e}"))?;

    // Low-res textures from stream0.
    let mut extracted: Vec<ExtractedTexture<Mibl, TextureUsage>> = Vec::new();
    if let Some(low_texs) = &streaming.texture_resources.low_textures {
        let low_entry = streaming
            .stream_entries
            .get(streaming.low_textures_entry_index as usize)
            .ok_or_else(|| "missing msrd low_textures_entry_index".to_string())?;
        let l_start = low_entry.offset as usize;
        let l_end = l_start
            .checked_add(low_entry.size as usize)
            .ok_or_else(|| "low textures entry overflow".to_string())?;
        let low_blob = stream0
            .get(l_start..l_end)
            .ok_or_else(|| "low textures out of stream0 bounds".to_string())?;

        for t in &low_texs.textures {
            let s = t.offset as usize;
            let e = s + t.length as usize;
            let bytes = low_blob
                .get(s..e)
                .ok_or_else(|| format!("low texture '{}' out of bounds", t.name))?;
            let low = Mibl::from_bytes(bytes)
                .map_err(|err| format!("parse low Mibl '{}': {err}", t.name))?;
            extracted.push(ExtractedTexture {
                name: t.name.clone(),
                usage: t.usage,
                low,
                high: None,
            });
        }
    }

    // High-res textures + optional base mip streams.
    if streaming.textures_stream_entry_count > 0 {
        let hi_stream = streaming
            .decompress_stream(streaming.textures_stream_index, data)
            .map_err(|e| format!("decompress msrd high texture stream: {e}"))?;
        let start = streaming.textures_stream_entry_start_index as usize;
        let count = streaming.textures_stream_entry_count as usize;
        let entries = streaming
            .stream_entries
            .get(start..start + count)
            .ok_or_else(|| "high texture stream entries out of range".to_string())?;

        for (entry, &tex_idx) in entries.iter().zip(&streaming.texture_resources.texture_indices) {
            let es = entry.offset as usize;
            let ee = es + entry.size as usize;
            let mid_bytes = hi_stream
                .get(es..ee)
                .ok_or_else(|| "high texture entry out of stream bounds".to_string())?;
            let mid = Mibl::from_bytes(mid_bytes)
                .map_err(|e| format!("parse mid Mibl: {e}"))?;

            let base_mip_stream_idx = entry.texture_base_mip_stream_index.saturating_sub(1);
            let base_mip = if base_mip_stream_idx != 0 {
                Some(
                    streaming
                        .decompress_stream(u32::from(base_mip_stream_idx), data)
                        .map_err(|e| format!("decompress base mip stream {base_mip_stream_idx}: {e}"))?,
                )
            } else {
                None
            };

            if let Some(slot) = extracted.get_mut(tex_idx as usize) {
                slot.high = Some(HighTexture { mid, base_mip });
            }
        }
    }

    let mut owned_textures = Vec::with_capacity(extracted.len());
    for ext in &extracted {
        owned_textures.push(build_owned_texture_from_extracted(ext)?);
    }

    Ok((vertex_data, owned_textures, extracted))
}

fn load_skeleton_from_arc(
    arc_bytes: &[u8],
    skinning: Option<&Skinning>,
) -> Option<(Skeleton, Vec<String>)> {
    let sar = Sar1::from_bytes(arc_bytes).ok()?;
    for entry in &sar.entries {
        if let Ok(bc) = entry.read_data::<Bc>() {
            if let BcData::Skel(skel) = bc.data {
                let extra_names: Vec<String> = skel
                    .skeleton
                    .extra_track_slots
                    .first()
                    .map(|s| s.unk2.elements.iter().map(|e| e.name.clone()).collect())
                    .unwrap_or_default();
                return Some((
                    Skeleton::from_skeleton(&skel.skeleton, skinning),
                    extra_names,
                ));
            }
        }
    }
    None
}

pub(crate) fn load_animations_from_mot(mot_bytes: &[u8]) -> Vec<Animation> {
    let mut anims = Vec::new();
    let collect_bc = |bc: Bc, sar_name: Option<&str>, out: &mut Vec<Animation>| {
        if let BcData::Anim(anim) = bc.data {
            let mut a = Animation::from_anim(&anim);
            // Preserve the SAR1 entry filename (minus .anm) so multi-stage _00/_01/_02 suffixes
            // are retained instead of being collapsed to the internal BC Anim name.
            if let Some(raw) = sar_name {
                let stem = raw
                    .strip_suffix(".anm")
                    .or_else(|| raw.strip_suffix(".ANM"))
                    .unwrap_or(raw);
                if !stem.is_empty() {
                    a.name = stem.to_string();
                }
            }
            out.push(a);
        }
    };

    if let Ok(sar) = Sar1::from_bytes(mot_bytes) {
        for entry in &sar.entries {
            if let Ok(bc) = entry.read_data::<Bc>() {
                collect_bc(bc, Some(&entry.name), &mut anims);
            }
        }
        return anims;
    }
    if mot_bytes.starts_with(b"xbc1") {
        if let Ok(xbc1) = Xbc1::from_bytes(mot_bytes) {
            if let Ok(sar) = xbc1.extract::<Sar1>() {
                for entry in &sar.entries {
                    if let Ok(bc) = entry.read_data::<Bc>() {
                        collect_bc(bc, Some(&entry.name), &mut anims);
                    }
                }
                return anims;
            }
        }
    }
    if let Ok(bc) = Bc::from_bytes(mot_bytes) {
        collect_bc(bc, None, &mut anims);
    }
    anims
}

fn build_materials_spch_free(
    materials: &Materials,
    texture_indices: Option<&[u16]>,
    textures: &mut Vec<OwnedTexture>,
    tex_src: &TexDecodeSource<'_>,
) -> Vec<OwnedMaterial> {
    let mut out = Vec::with_capacity(materials.materials.len());
    let base_tex_count = textures.len();
    let mut combined_cache: HashMap<(usize, usize), i32> = HashMap::new();
    let resolve_tex = |raw_idx: u16| -> i32 {
        let idx = if let Some(remap) = texture_indices {
            remap.get(raw_idx as usize).copied().unwrap_or(raw_idx) as usize
        } else {
            raw_idx as usize
        };
        if idx < base_tex_count {
            idx as i32
        } else {
            -1
        }
    };

    for mat in &materials.materials {
        let lower_name = mat.name.to_ascii_lowercase();
        let mut bound: Vec<i32> = Vec::with_capacity(mat.textures.len());
        for t in &mat.textures {
            bound.push(resolve_tex(t.texture_index));
        }

        let score_albedo = |up: &str, slot_i: usize| -> i32 {
            let mut sc: i32 = 100 - (slot_i as i32) * 2;
            if lower_name.contains("hair") && up.contains("HAIR") {
                sc += 60;
            }
            if lower_name.contains("face") && up.contains("FACE") {
                sc += 60;
            }
            if lower_name.contains("eye") && up.contains("EYE") {
                sc += 60;
            }
            if lower_name.contains("leg") && up.contains("LEG") {
                sc += 40;
            }
            if lower_name.contains("arm") && up.contains("ARM") {
                sc += 40;
            }
            if lower_name.contains("body") && up.contains("BODY") {
                sc += 40;
            }
            // Primary *_COL / *_COLA / *_LINE beats secondary scrolling/overlay *_COLB / *_LINEB / *_COL_ADD.
            if up.ends_with("_COLB") || up.ends_with("_LINEB") || up.contains("_COL_ADD") {
                sc -= 35;
            } else if up.ends_with("_COLA") || up.ends_with("_COL") || up.ends_with("_LINE") {
                sc += 20;
            }
            sc
        };

        let score_emissive = |up: &str, tinfo: &OwnedTexture| -> i32 {
            let mut sc: i32 = 0;
            if tinfo.format != OntosPixelFormat::Bc4Unorm {
                sc += 20;
            }
            if up.ends_with("_GLO_B") {
                sc -= 80;
            }
            if lower_name.contains("body") && up.contains("BODY") {
                sc += 40;
            }
            if lower_name.contains("skin") && up.contains("BODY") {
                sc += 30;
            }
            if lower_name.contains("hair") && up.contains("HAIR") {
                sc += 40;
            }
            if lower_name.contains("face") && up.contains("FACE") {
                sc += 40;
            }
            if lower_name.contains("leg") && up.contains("LEG") {
                sc += 30;
            }
            if lower_name.contains("arm") && up.contains("ARM") {
                sc += 30;
            }
            if tinfo.width >= 256 || tinfo.height >= 256 {
                sc += 25;
            }
            sc
        };

        let mut albedo_tex = -1i32;
        let mut albedo_score = i32::MIN;
        let mut albedo_slot: Option<usize> = None;
        let mut normal_tex = -1i32;
        let mut orm_tex = -1i32;
        let mut emissive_tex = -1i32;
        let mut emissive_score = i32::MIN;
        let mut explicit_alp_tex = -1i32;
        let mut has_gas_noise = false;
        let mut has_blade_beam_alp = false;

        for (slot_i, &ti) in bound.iter().enumerate() {
            if ti < 0 {
                continue;
            }
            let tinfo = &textures[ti as usize];
            let u = tinfo.usage;
            let up = tinfo.name.to_string_lossy().to_ascii_uppercase();
            if up.contains("KO_GAS_") || up.contains("KO_BETA_") {
                has_gas_noise = true;
            }
            if up.contains("MONADO_BLADEAURA") || up.contains("AURA_MAIN_") {
                has_blade_beam_alp = true;
            }
            if u == OntosTexUsage::Albedo {
                let sc = score_albedo(&up, slot_i);
                if sc > albedo_score {
                    albedo_score = sc;
                    albedo_tex = ti;
                    albedo_slot = Some(slot_i);
                }
            } else if normal_tex < 0 && u == OntosTexUsage::Normal {
                normal_tex = ti;
            } else if orm_tex < 0 && u == OntosTexUsage::Orm {
                orm_tex = ti;
            } else if u == OntosTexUsage::Emissive {
                // *_GLO_C is a tiny 64x64 color-ramp tint LUT (e.g. Brighid swimsuit LEG_GLO_C),
                // NOT a spatial self-illumination mask — never bind it raw as emissive!
                if up.ends_with("_GLO_C") {
                    continue;
                }
                let sc = score_emissive(&up, tinfo);
                if sc > emissive_score {
                    emissive_score = sc;
                    emissive_tex = ti;
                }
            } else if explicit_alp_tex < 0 && (up.contains("_ALP") || up.ends_with("_A")) {
                // Only explicit alpha textures (*_ALP / *_A); NEVER *_MSK / *_MSKB which are PBR/glow channel masks!
                explicit_alp_tex = ti;
            }
        }

        // Positional fallback when usage tags are generic — NEVER pick synthetic PBR/channel maps
        // (temp*, *_DPS, *_AO*, *_MSK*, *_BRM, *_YGM) or normal maps as albedo (fixes Vess green rings).
        if albedo_tex < 0 {
            if let Some((slot_i, &ti)) = bound.iter().enumerate().find(|&(_, &ti)| {
                if ti < 0 || ti == normal_tex || ti == orm_tex || ti == emissive_tex {
                    return false;
                }
                let tinfo = &textures[ti as usize];
                if tinfo.format == OntosPixelFormat::Bc5Unorm {
                    return false;
                }
                let up = tinfo.name.to_string_lossy().to_ascii_uppercase();
                !up.starts_with("TEMP")
                    && !up.contains("_DPS")
                    && !up.contains("_AO")
                    && !up.contains("_MSK")
                    && !up.contains("_BRM")
                    && !up.contains("_YGM")
                    && !up.contains("_ALP")
            }) {
                albedo_tex = ti;
                albedo_slot = Some(slot_i);
            }
        }
        if normal_tex < 0 {
            normal_tex = bound
                .iter()
                .copied()
                .find(|&ti| ti >= 0 && ti != albedo_tex && textures[ti as usize].format == OntosPixelFormat::Bc5Unorm)
                .unwrap_or(-1);
        }

        // Resolve per-material UV addressing from Mxmd SamplerFlags (0=ClampToEdge, 1=Repeat, 2=MirrorRepeat).
        let (mut wrap_u, mut wrap_v) = (1u8, 1u8);
        if let (Some(slot_i), Some(samplers)) = (albedo_slot, materials.samplers.as_ref()) {
            if let Some(tref) = mat.textures.get(slot_i) {
                if let Some(samp) = samplers.samplers.get(tref.sampler_index as usize) {
                    let f = samp.flags;
                    if f.repeat_uvw_3d() {
                        wrap_u = 1;
                        wrap_v = 1;
                    } else {
                        wrap_u = if f.mirror_u() { 2 } else if f.repeat_u() { 1 } else { 0 };
                        wrap_v = if f.mirror_v() { 2 } else if f.repeat_v() { 1 } else { 0 };
                    }
                }
            }
        }

        let has_alpha_test = mat.flags.alpha_mask();
        let mut alpha_blend: u8 = match mat.state_flags.blend_mode {
            BlendMode::Disabled | BlendMode::Disabled2 => 0,
            BlendMode::Unk2 | BlendMode::Add => 2, // Additive VFX/aura (e.g. Monado beam)
            _ => 1,                                // Standard alpha blend
        };
        let mut base_color = mat.color;
        let raw_albedo_is_bc1 = albedo_tex >= 0
            && textures[albedo_tex as usize].format == OntosPixelFormat::Bc1Unorm;

        // Deferred liquid-water refraction silhouette (Sheba's bathtub water attendant AIJIN/AIJIN_01):
        // renders as translucent crystal-blue water instead of an opaque pale-blue clay mannequin.
        if lower_name == "aijin" || lower_name.starts_with("aijin_") {
            alpha_blend = 1;
            base_color = [0.68, 0.88, 1.00, 0.44];
        }

        // Authoritative XC2 alpha-mask rule (mirrors xc3_model::material):
        // - If `alpha_mask && separate_mask`: read R channel of `materials.alpha_test_textures[alpha_test_texture_index]`.
        // - If `alpha_mask && !separate_mask`: opacity is ALREADY in A channel of `alpha_test_textures[...]` (e.g. BC3 COLB);
        //   NEVER overwrite it with *_MSKB!
        // - If `alpha_blend > 0` with an opaque BC1 albedo and an explicit *_ALP/*_A texture (e.g. MONADO_BLADEAURA_01_ALP):
        //   combine albedo RGB + *_ALP R-channel so additive/alpha VFX renders cleanly.
        let mut combine_mask_idx = -1i32;
        if has_alpha_test && mat.flags.separate_mask() {
            if let Some(att) = materials
                .alpha_test_textures
                .get(mat.alpha_test_texture_index as usize)
            {
                combine_mask_idx = resolve_tex(att.texture_index);
            }
        } else if alpha_blend > 0 && raw_albedo_is_bc1 && explicit_alp_tex >= 0 {
            combine_mask_idx = explicit_alp_tex;
        }

        if albedo_tex >= 0 && combine_mask_idx >= 0 && combine_mask_idx != albedo_tex {
            let pair = (albedo_tex as usize, combine_mask_idx as usize);
            if let Some(&cached) = combined_cache.get(&pair) {
                albedo_tex = cached;
            } else if let (Some(alb_rgba), Some(msk_rgba)) =
                (tex_src.decode_rgba8(pair.0), tex_src.decode_rgba8(pair.1))
            {
                let cname = format!(
                    "{}+{}",
                    textures[pair.0].name.to_string_lossy(),
                    textures[pair.1].name.to_string_lossy()
                );
                let new_idx = textures.len() as i32;
                textures.push(combine_albedo_and_mask(&alb_rgba, &msk_rgba, &cname));
                combined_cache.insert(pair, new_idx);
                albedo_tex = new_idx;
            }
        }

        let double_sided = matches!(mat.state_flags.cull_mode, CullMode::Disabled);
        // Systemic skip rule for non-resting / helper passes in showcase mode:
        // 1. Inverted-hull toon outline shells (*outline*) and speff z-prepass (*_speff_*)
        // 2. Stencil-clean duplicate redraws (DepthFunc::Equal)
        // 3. Cutscene-only bandages fallback (EX_houtai*; ext_meshes.start_hidden handles the rest authoritatively)
        // 4. Procedural spch-noise VFX cards without real silhouette masks:
        //    - Preserve masked additive energy blades (Monado EFF_mat_aura / EFF_mat_aura_rot, wp101401 AURA_MAIN)
        //    - Skip scrolling gas-noise aura blobs (Brighid EFF_aura_hair_* / EFF_aura_01 using KO_GAS_*/KO_BETA_*)
        //    - Skip maskless/distorted weapon flame cards (wp010101 EFF_mat_03/04)
        //    - Skip untextured additive Fresnel flare shells (Godfrey cry_flare_glo, albedo_tex < 0)
        let keep_blade_beam = alpha_blend == 2 && explicit_alp_tex >= 0 && has_blade_beam_alp;
        let is_untextured_add_shell =
            alpha_blend == 2 && albedo_tex < 0 && !lower_name.contains("eye");
        let is_spch_vfx_card = !keep_blade_beam
            && (lower_name.starts_with("eff_mat")
                || lower_name.contains("_eff_mat")
                || (alpha_blend > 0
                    && (lower_name.contains("eff_") || lower_name.contains("aura"))
                    && (has_gas_noise || raw_albedo_is_bc1))
                || is_untextured_add_shell);
        let is_outline = lower_name.contains("outline")
            || lower_name.contains("_speff_")
            || matches!(mat.state_flags.depth_func, DepthFunc::Equal)
            || lower_name.starts_with("ex_houtai")
            || is_spch_vfx_card;

        // Opaque untextured solid-color glow materials (e.g. Vess halo rings `glow`, Godfrey `glow_glo`,
        // Kasandra `line_glo`/`mark_glo`) use sentinel `emissive_is_mask = 2` for clean self-illumination.
        let is_self_glow = alpha_blend == 0
            && albedo_tex < 0
            && emissive_tex < 0
            && (lower_name.contains("glow")
                || lower_name.ends_with("_glo")
                || lower_name.contains("_glo_"));
        let emissive_is_mask: u8 = if is_self_glow {
            2
        } else if emissive_tex >= 0
            && textures[emissive_tex as usize].format == OntosPixelFormat::Bc4Unorm
        {
            1
        } else {
            0
        };

        out.push(OwnedMaterial {
            name: sanitize_cstr(&mat.name),
            albedo_tex,
            normal_tex,
            orm_tex,
            emissive_tex,
            base_color,
            alpha_test_ref: mat.alpha_test_ref,
            has_alpha_test,
            alpha_blend,
            double_sided,
            is_outline,
            wrap_u,
            wrap_v,
            emissive_is_mask,
        });
    }
    out
}

pub fn load_xc2_memory(
    wimdo: &[u8],
    wismt: Option<&[u8]>,
    arc: Option<&[u8]>,
    mot: Option<&[u8]>,
) -> Result<OntosAsset, String> {
    let mxmd = Mxmd::from_bytes(wimdo).map_err(|e| format!("parse Mxmd (.wimdo): {e}"))?;

    let (
        models_vec,
        materials_ref,
        skinning_ref,
        lod_data,
        vertex_data,
        mut owned_textures,
        extracted_texs,
        packed_texs_ref,
        texture_indices,
        min_xyz,
        max_xyz,
    ): (
        Vec<Model>,
        &Materials,
        Option<&Skinning>,
        Option<LodData>,
        VertexData,
        Vec<OwnedTexture>,
        Vec<ExtractedTexture<Mibl, TextureUsage>>,
        Option<&PackedTextures>,
        Option<Vec<u16>>,
        Vec3,
        Vec3,
    ) = match &mxmd.inner {
        MxmdInner::V112(v112) => {
            let (vdata, texs, ext_list, packed_ref, tidx) = if let Some(streaming) = &v112.streaming {
                match &streaming.inner {
                    StreamingInner::Streaming(_) => {
                        let wismt_bytes =
                            wismt.ok_or_else(|| "model requires .wismt streaming data".to_string())?;
                        let msrd = Msrd::from_bytes(wismt_bytes)
                            .map_err(|e| format!("parse Msrd (.wismt): {e}"))?;
                        let StreamingInner::Streaming(sdata) = &msrd.streaming.inner else {
                            return Err("expected modern Streaming inner in Msrd".to_string());
                        };
                        let (vd, tx, ex) = extract_msrd_spch_free(sdata, &msrd.data)?;
                        (vd, tx, ex, None, None)
                    }
                    StreamingInner::StreamingLegacy(legacy) => {
                        let wismt_bytes = wismt
                            .ok_or_else(|| "legacy-stream model requires .wismt data".to_string())?;
                        let (tidx, ext) = legacy
                            .extract_textures(wismt_bytes)
                            .map_err(|e| format!("extract legacy wismt textures: {e}"))?;
                        let vd = v112
                            .vertex_data
                            .clone()
                            .ok_or_else(|| "missing embedded vertex_data in MxmdV112".to_string())?;
                        let mut tx = Vec::with_capacity(ext.len());
                        for e in &ext {
                            tx.push(build_owned_texture_from_extracted(e)?);
                        }
                        (vd, tx, ext, None, Some(tidx))
                    }
                }
            } else {
                let vd = v112
                    .vertex_data
                    .clone()
                    .ok_or_else(|| "missing vertex_data in non-streaming MxmdV112".to_string())?;
                let tx = build_owned_textures_from_packed(v112.packed_textures.as_ref())?;
                (vd, tx, Vec::new(), v112.packed_textures.as_ref(), None)
            };

            let models = v112
                .models
                .models
                .iter()
                .map(|m| {
                    Model::from_model_v112(
                        m,
                        vec![Mat4::IDENTITY],
                        0,
                        v112.models.alpha_table.as_ref(),
                    )
                })
                .collect();
            let lod = v112.models.lod_data.as_ref().map(xc3_model::model::import::lod_data);
            (
                models,
                &v112.materials,
                v112.models.skinning.as_ref(),
                lod,
                vdata,
                texs,
                ext_list,
                packed_ref,
                tidx,
                v112.models.min_xyz.into(),
                v112.models.max_xyz.into(),
            )
        }
        MxmdInner::V111(v111) => {
            let (vdata, texs, ext_list, packed_ref, tidx) = if let Some(streaming) = &v111.streaming {
                match &streaming.inner {
                    StreamingInner::Streaming(_) => {
                        let wismt_bytes =
                            wismt.ok_or_else(|| "model requires .wismt streaming data".to_string())?;
                        let msrd = Msrd::from_bytes(wismt_bytes)
                            .map_err(|e| format!("parse Msrd (.wismt): {e}"))?;
                        let StreamingInner::Streaming(sdata) = &msrd.streaming.inner else {
                            return Err("expected modern Streaming inner in Msrd".to_string());
                        };
                        let (vd, tx, ex) = extract_msrd_spch_free(sdata, &msrd.data)?;
                        (vd, tx, ex, None, None)
                    }
                    StreamingInner::StreamingLegacy(legacy) => {
                        let wismt_bytes = wismt
                            .ok_or_else(|| "legacy-stream model requires .wismt data".to_string())?;
                        let (tidx, ext) = legacy
                            .extract_textures(wismt_bytes)
                            .map_err(|e| format!("extract legacy wismt textures: {e}"))?;
                        let vd = v111
                            .vertex_data
                            .clone()
                            .ok_or_else(|| "missing embedded vertex_data in MxmdV111".to_string())?;
                        let mut tx = Vec::with_capacity(ext.len());
                        for e in &ext {
                            tx.push(build_owned_texture_from_extracted(e)?);
                        }
                        (vd, tx, ext, None, Some(tidx))
                    }
                }
            } else {
                let vd = v111
                    .vertex_data
                    .clone()
                    .ok_or_else(|| "missing vertex_data in non-streaming MxmdV111".to_string())?;
                let tx = build_owned_textures_from_packed(v111.packed_textures.as_ref())?;
                (vd, tx, Vec::new(), v111.packed_textures.as_ref(), None)
            };

            let models = v111
                .models
                .models
                .iter()
                .map(|m| Model::from_model_v111(m, vec![Mat4::IDENTITY], 0, None))
                .collect();
            (
                models,
                &v111.materials,
                v111.models.skinning.as_ref(),
                None,
                vdata,
                texs,
                ext_list,
                packed_ref,
                tidx,
                v111.models.min_xyz.into(),
                v111.models.max_xyz.into(),
            )
        }
        _ => return Err("unsupported Mxmd version for XC2 loader".to_string()),
    };

    let buffers = ModelBuffers::from_vertex_data(&vertex_data)
        .map_err(|e| format!("decode ModelBuffers: {e}"))?;

    // Skeleton: prefer .arc skeleton merged with Mxmd skinning; otherwise synthesize from skinning alone.
    let (skeleton, extra_track_names): (Option<Skeleton>, Vec<String>) =
        match arc.and_then(|bytes| load_skeleton_from_arc(bytes, skinning_ref)) {
            Some((skel, extra_names)) => (Some(skel), extra_names),
            None => (
                skinning_ref.map(|sk| {
                    let bones = sk
                        .bones
                        .iter()
                        .enumerate()
                        .map(|(i, b)| {
                            let mat = sk
                                .inverse_bind_transforms
                                .get(i)
                                .map(|m| Mat4::from_cols_array_2d(m).inverse())
                                .unwrap_or(Mat4::IDENTITY);
                            xc3_model::Bone {
                                name: b.name.clone(),
                                transform: xc3_model::Transform::from_matrix(mat),
                                parent_index: None,
                            }
                        })
                        .collect();
                    Skeleton { bones }
                }),
                Vec::new(),
            ),
        };

    let mut owned_bones: Vec<OwnedBone> = Vec::new();
    let mut bone_name_to_idx: HashMap<String, u16> = HashMap::new();
    let mut fc_bone_mask: Vec<bool> = Vec::new();
    let mut fc_bone_count: u32 = 0;
    if let Some(skel) = &skeleton {
        let rest_xforms = skel.model_space_transforms();
        for (i, b) in skel.bones.iter().enumerate() {
            let rest = rest_xforms
                .get(i)
                .map(|t| t.to_matrix())
                .unwrap_or(Mat4::IDENTITY);
            let inv_bind = rest.inverse();
            bone_name_to_idx.insert(b.name.clone(), i as u16);
            let is_fc = b.name.starts_with("FC_") || b.name.starts_with("FA_");
            if is_fc {
                fc_bone_count += 1;
            }
            fc_bone_mask.push(is_fc);
            owned_bones.push(OwnedBone {
                name: sanitize_cstr(&b.name),
                parent_index: b.parent_index.map(|p| p as i32).unwrap_or(-1),
                inv_bind_mat: inv_bind,
                rest_model_mat: rest,
            });
        }
    }

    // Morph controllers & EX_extraControl animation slot mapping.
    let mut morph_controllers: Vec<OwnedMorphController> = Vec::new();
    let mut morph_lookup: HashMap<String, usize> = HashMap::new();
    let mut fallback_unk1_names: Vec<String> = Vec::new();
    if let MxmdInner::V112(v112) = &mxmd.inner {
        if let Some(mc) = &v112.models.morph_controllers {
            morph_controllers.reserve(mc.controllers.len());
            for (ci, c) in mc.controllers.iter().enumerate() {
                let raw_pref = c
                    .name2
                    .as_deref()
                    .filter(|s| !s.is_empty())
                    .unwrap_or(c.name1.as_str());
                let clean = strip_shape_suffix(raw_pref);
                let clean_lo = clean.to_ascii_lowercase();
                morph_lookup.entry(clean_lo.clone()).or_insert(ci);
                morph_lookup
                    .entry(c.name1.to_ascii_lowercase())
                    .or_insert(ci);
                morph_lookup
                    .entry(strip_shape_suffix(&c.name1).to_ascii_lowercase())
                    .or_insert(ci);
                if let Some(n2) = c.name2.as_deref() {
                    if !n2.is_empty() {
                        morph_lookup.entry(n2.to_ascii_lowercase()).or_insert(ci);
                    }
                }
                morph_controllers.push(OwnedMorphController {
                    name: sanitize_cstr(clean),
                    canonical_lower: clean_lo,
                    deltas: Vec::new(),
                });
            }
        }
        if let Some(u1) = &v112.models.model_unk1 {
            fallback_unk1_names = u1.items1.iter().map(|it| it.name.clone()).collect();
        }
    }
    let slot_names = if !extra_track_names.is_empty() {
        &extra_track_names
    } else {
        &fallback_unk1_names
    };
    let extra_track_slot_to_morph: Vec<Option<usize>> = slot_names
        .iter()
        .map(|slot_name| {
            let lo = slot_name.to_ascii_lowercase();
            morph_lookup
                .get(&lo)
                .or_else(|| morph_lookup.get(&strip_shape_suffix(slot_name).to_ascii_lowercase()))
                .copied()
        })
        .collect();

    // Map Mxmd skinning bone index -> unified skeleton bone index.
    let skin_to_skel: Vec<u16> = skinning_ref
        .map(|sk| {
            sk.bones
                .iter()
                .map(|b| bone_name_to_idx.get(&b.name).copied().unwrap_or(0))
                .collect()
        })
        .unwrap_or_default();

    let tex_src = if !extracted_texs.is_empty() {
        TexDecodeSource::Extracted(&extracted_texs)
    } else {
        TexDecodeSource::Packed(packed_texs_ref)
    };
    let owned_materials = build_materials_spch_free(
        materials_ref,
        texture_indices.as_deref(),
        &mut owned_textures,
        &tex_src,
    );

    // Authoritative XC2 ext_mesh visibility table (per model -> per mesh):
    // Respects `ext_meshes[mesh.ext_mesh_index].flags.start_hidden()` when `mesh.flags1 & 0x100 != 0`
    // (hides deko_aza, hoho_red, EX_eye/phong37, EX_Tear, EX_houtai, cc_zohar, max_mode, Morag hat/bun),
    // hides Corvin's expanded Special wing form (`mant_wide`) when normal `mant_scarf` is present,
    // and keeps only the canonical `moji_ki`/`moji_ki1` kanji on multi-symbol Monado models.
    let hidden_meshes: Vec<Vec<bool>> = match &mxmd.inner {
        MxmdInner::V112(v112) => {
            let exts = &v112.models.ext_meshes;
            let has_mant_scarf = exts
                .iter()
                .any(|e| e.name1.eq_ignore_ascii_case("mant_scarf"));
            let moji_count = exts
                .iter()
                .filter(|e| e.name1.to_ascii_lowercase().starts_with("moji_"))
                .count();
            v112.models
                .models
                .iter()
                .map(|m| {
                    m.meshes
                        .iter()
                        .map(|rm| {
                            if (rm.flags1 & 0x100) == 0 {
                                return false;
                            }
                            let Some(ext) = exts.get(rm.ext_mesh_index as usize) else {
                                return false;
                            };
                            let en = ext.name1.to_ascii_lowercase();
                            if ext.flags.start_hidden() && !en.ends_with("_model") {
                                return true;
                            }
                            if has_mant_scarf && en == "mant_wide" {
                                return true;
                            }
                            if moji_count > 2
                                && en.starts_with("moji_")
                                && en != "moji_ki"
                                && en != "moji_ki1"
                            {
                                return true;
                            }
                            false
                        })
                        .collect()
                })
                .collect()
        }
        _ => Vec::new(),
    };

    // Flatten meshes into unified GPU-ready vertex & index buffers.
    let mut vertices: Vec<OntosVertex> = Vec::new();
    let mut indices: Vec<u32> = Vec::new();
    let mut submeshes: Vec<OntosSubmesh> = Vec::new();
    let mut morph_vert_min: u32 = u32::MAX;
    let mut morph_vert_max: u32 = 0;

    for (model_i, model) in models_vec.iter().enumerate() {
        for (mesh_i, mesh) in model.meshes.iter().enumerate() {
            if hidden_meshes
                .get(model_i)
                .and_then(|row| row.get(mesh_i))
                .copied()
                .unwrap_or(false)
            {
                continue;
            }
            let Some(vb) = buffers.vertex_buffers.get(mesh.vertex_buffer_index) else {
                continue;
            };
            let Some(ib) = buffers.index_buffers.get(mesh.index_buffer_index) else {
                continue;
            };

            let mut positions: Option<&[Vec3]> = None;
            let mut normals: Option<&[Vec4]> = None;
            let mut uv0: Option<&[Vec2]> = None;
            let mut weight_idx: Option<&[[u16; 2]]> = None;
            let mut direct_bone_idx: Option<&[[u8; 4]]> = None;
            let mut direct_weights: Option<&[Vec4]> = None;

            // Scan both regular attributes and morph_blend_target (faces/eyebrows/mouths store their
            // base Position2 + Normal4 in morph_blend_target while UV0/WeightIndex live in attributes).
            for attr in vb.attributes.iter().chain(vb.morph_blend_target.iter()) {
                match attr {
                    AttributeData::Position(v) | AttributeData::Position2(v)
                        if positions.is_none() =>
                    {
                        positions = Some(v)
                    }
                    AttributeData::Normal(v)
                    | AttributeData::Normal2(v)
                    | AttributeData::Normal3(v)
                    | AttributeData::Normal4(v)
                        if normals.is_none() =>
                    {
                        normals = Some(v)
                    }
                    AttributeData::TexCoord0(v) if uv0.is_none() => uv0 = Some(v),
                    AttributeData::WeightIndex(v) | AttributeData::WeightIndex2(v)
                        if weight_idx.is_none() =>
                    {
                        weight_idx = Some(v)
                    }
                    AttributeData::BoneIndices(v) | AttributeData::BoneIndices2(v)
                        if direct_bone_idx.is_none() =>
                    {
                        direct_bone_idx = Some(v)
                    }
                    AttributeData::SkinWeights(v) if direct_weights.is_none() => {
                        direct_weights = Some(v)
                    }
                    _ => {}
                }
            }

            let Some(pos_slice) = positions else {
                continue;
            };
            let v_count = pos_slice.len();
            if v_count == 0 || ib.indices.is_empty() {
                continue;
            }

            // Authoritative xc3_model multi-buffer skinning lookup:
            // Use `techniques.last()`, `weights.weight_buffer(flags2)`, and `reindex(...)`.
            let tech_type = materials_ref
                .materials
                .get(mesh.material_index)
                .and_then(|m| m.techniques.last())
                .map(|t| t.technique_type)
                .unwrap_or(xc3_lib::mxmd::MaterialTechniqueType::Opaque);
            let lod_idx = mesh.lod_item_index;
            let flags2_u32: u32 = mesh.flags2.into();
            let reindexed_weights = match (weight_idx, buffers.weights.as_ref()) {
                (Some(wis), Some(w)) => {
                    let start = w.weight_groups.weights_start_index(flags2_u32, lod_idx, tech_type);
                    w.weight_buffer(flags2_u32)
                        .or_else(|| w.weight_buffers.first().cloned())
                        .map(|wb| wb.reindex(wis, start as u32))
                }
                _ => None,
            };

            let vertex_offset = vertices.len() as u32;
            let index_offset = indices.len() as u32;

            for vi in 0..v_count {
                let p = pos_slice[vi];
                let n = normals
                    .and_then(|ns| ns.get(vi))
                    .map(|v| {
                        let xyz = Vec3::new(v.x, v.y, v.z);
                        let len = xyz.length();
                        if len > 1e-5 { xyz / len } else { Vec3::Y }
                    })
                    .unwrap_or(Vec3::Y);
                let uv = uv0.and_then(|us| us.get(vi)).copied().unwrap_or(Vec2::ZERO);

                let (raw_bidx, bweights): ([u8; 4], [f32; 4]) =
                    if let Some(ref rw) = reindexed_weights {
                        let bi = rw.bone_indices.get(vi).copied().unwrap_or([0; 4]);
                        let bw = rw
                            .weights
                            .get(vi)
                            .map(|w| w.to_array())
                            .unwrap_or([1.0, 0.0, 0.0, 0.0]);
                        (bi, bw)
                    } else if let (Some(bis), Some(bws)) = (direct_bone_idx, direct_weights) {
                        (
                            bis.get(vi).copied().unwrap_or([0; 4]),
                            bws.get(vi).map(|w| w.to_array()).unwrap_or([1.0, 0.0, 0.0, 0.0]),
                        )
                    } else {
                        ([0; 4], [1.0, 0.0, 0.0, 0.0])
                    };

                let mapped_bidx = [
                    skin_to_skel.get(raw_bidx[0] as usize).copied().unwrap_or(0),
                    skin_to_skel.get(raw_bidx[1] as usize).copied().unwrap_or(0),
                    skin_to_skel.get(raw_bidx[2] as usize).copied().unwrap_or(0),
                    skin_to_skel.get(raw_bidx[3] as usize).copied().unwrap_or(0),
                ];

                vertices.push(OntosVertex {
                    pos: p.to_array(),
                    normal: n.to_array(),
                    uv0: uv.to_array(),
                    bone_indices: mapped_bidx,
                    bone_weights: bweights,
                });
            }

            for &idx in &ib.indices {
                indices.push(idx as u32);
            }

            let is_base_lod = lod_data
                .as_ref()
                .map(|l| l.is_base_lod(mesh.lod_item_index))
                .unwrap_or(mesh.lod_item_index.map(|i| i == 0).unwrap_or(true));

            // Collect sparse morph target deltas strictly for rendered (base-LOD, non-outline) vertices
            // actually referenced by this submesh's index buffer.
            let is_outline_mat = owned_materials
                .get(mesh.material_index)
                .map(|m| m.is_outline)
                .unwrap_or(false);
            if is_base_lod && !is_outline_mat && !vb.morph_targets.is_empty() && !morph_controllers.is_empty() {
                let mut used_vert = vec![false; v_count];
                for &idx in &ib.indices {
                    let u = idx as usize;
                    if u < v_count {
                        used_vert[u] = true;
                    }
                }
                for mt in &vb.morph_targets {
                    let ci = mt.morph_controller_index;
                    if ci >= morph_controllers.len() {
                        continue;
                    }
                    let target_deltas = &mut morph_controllers[ci].deltas;
                    for (k, &local_vi_u32) in mt.vertex_indices.iter().enumerate() {
                        let local_vi = local_vi_u32 as usize;
                        if local_vi >= v_count || !used_vert[local_vi] {
                            continue;
                        }
                        let Some(&pd) = mt.position_deltas.get(k) else {
                            continue;
                        };
                        if !pd.is_finite() {
                            continue;
                        }
                        let global_vi = vertex_offset + local_vi_u32;
                        let base_n = Vec3::from_array(vertices[global_vi as usize].normal);
                        let nd = mt
                            .normals
                            .get(k)
                            .map(|v| {
                                let tn = Vec3::new(v.x, v.y, v.z);
                                let l = tn.length();
                                if tn.is_finite() && l > 1e-4 {
                                    (tn / l) - base_n
                                } else {
                                    Vec3::ZERO
                                }
                            })
                            .unwrap_or(Vec3::ZERO);
                        if pd.length_squared() < 1e-10 && nd.length_squared() < 1e-6 {
                            continue;
                        }
                        morph_vert_min = morph_vert_min.min(global_vi);
                        morph_vert_max = morph_vert_max.max(global_vi + 1);
                        target_deltas.push(MorphDelta {
                            vertex_index: global_vi,
                            pos_delta: pd.to_array(),
                            norm_delta: nd.to_array(),
                        });
                    }
                }
            }

            submeshes.push(OntosSubmesh {
                vertex_offset,
                vertex_count: v_count as u32,
                index_offset,
                index_count: ib.indices.len() as u32,
                material_index: mesh.material_index as u32,
                lod_index: mesh.lod_item_index.unwrap_or(0) as u16,
                is_base_lod: u8::from(is_base_lod),
                reserved: 0,
            });
        }
    }

    if morph_vert_min >= morph_vert_max {
        morph_vert_min = 0;
        morph_vert_max = 0;
    }

    let animations = mot.map(load_animations_from_mot).unwrap_or_default();
    let clip_names = animations.iter().map(|a| sanitize_cstr(&a.name)).collect();

    let mut asset = OntosAsset {
        vertices,
        indices,
        submeshes,
        owned_materials,
        c_materials: Vec::new(),
        owned_textures,
        c_textures: Vec::new(),
        owned_bones,
        c_bones: Vec::new(),
        skeleton,
        animations,
        clip_names,
        morph_controllers,
        morph_vert_min,
        morph_vert_max,
        extra_track_slot_to_morph,
        fc_bone_mask,
        fc_bone_count,
        facial_clips: [None, None, None, None, None],
        lip_talk_peak_sec: 0.0,
        bounds_min: min_xyz.to_array(),
        bounds_max: max_xyz.to_array(),
    };
    let primary_anims = asset.animations.clone();
    asset.harvest_facial_clips_from(&primary_anims);
    Ok(asset)
}
