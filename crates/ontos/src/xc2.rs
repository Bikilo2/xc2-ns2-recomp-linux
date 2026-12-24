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
        BlendMode, CullMode, Materials, Mxmd, MxmdInner, PackedTextures, Skinning, TextureUsage,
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
    OntosAsset, OntosPixelFormat, OntosSubmesh, OntosTexUsage, OntosVertex, OwnedBone,
    OwnedMaterial, OwnedTexture,
};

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
    if up.contains("_COL") || up.contains("ALBEDO") || up.contains("DIFF") {
        return OntosTexUsage::Albedo;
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
    if up.contains("_EMI") || up.contains("_GLM") || up.contains("GLOW") {
        return OntosTexUsage::Emissive;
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
                OntosTexUsage::Orm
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

/// Extracts VertexData + highest-resolution Mibl textures from a `.wismt` `Msrd`
/// **without** touching `shader_entry_index` (`spch`).
fn extract_msrd_spch_free(
    streaming: &StreamingData,
    data: &[u8],
) -> Result<(VertexData, Vec<OwnedTexture>), String> {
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

    Ok((vertex_data, owned_textures))
}

fn load_skeleton_from_arc(arc_bytes: &[u8], skinning: Option<&Skinning>) -> Option<Skeleton> {
    let sar = Sar1::from_bytes(arc_bytes).ok()?;
    for entry in &sar.entries {
        if let Ok(bc) = entry.read_data::<Bc>() {
            if let BcData::Skel(skel) = bc.data {
                return Some(Skeleton::from_skeleton(&skel.skeleton, skinning));
            }
        }
    }
    None
}

fn load_animations_from_mot(mot_bytes: &[u8]) -> Vec<Animation> {
    let mut anims = Vec::new();
    let collect_bc = |bc: Bc, out: &mut Vec<Animation>| {
        if let BcData::Anim(anim) = bc.data {
            out.push(Animation::from_anim(&anim));
        }
    };

    if let Ok(sar) = Sar1::from_bytes(mot_bytes) {
        for entry in &sar.entries {
            if let Ok(bc) = entry.read_data::<Bc>() {
                collect_bc(bc, &mut anims);
            }
        }
        return anims;
    }
    if mot_bytes.starts_with(b"xbc1") {
        if let Ok(xbc1) = Xbc1::from_bytes(mot_bytes) {
            if let Ok(sar) = xbc1.extract::<Sar1>() {
                for entry in &sar.entries {
                    if let Ok(bc) = entry.read_data::<Bc>() {
                        collect_bc(bc, &mut anims);
                    }
                }
                return anims;
            }
        }
    }
    if let Ok(bc) = Bc::from_bytes(mot_bytes) {
        collect_bc(bc, &mut anims);
    }
    anims
}

fn build_materials_spch_free(
    materials: &Materials,
    texture_indices: Option<&[u16]>,
    textures: &[OwnedTexture],
) -> Vec<OwnedMaterial> {
    let mut out = Vec::with_capacity(materials.materials.len());
    let resolve_tex = |raw_idx: u16| -> i32 {
        let idx = if let Some(remap) = texture_indices {
            remap.get(raw_idx as usize).copied().unwrap_or(raw_idx) as usize
        } else {
            raw_idx as usize
        };
        if idx < textures.len() {
            idx as i32
        } else {
            -1
        }
    };

    for mat in &materials.materials {
        let mut bound: Vec<i32> = Vec::with_capacity(mat.textures.len());
        for t in &mat.textures {
            bound.push(resolve_tex(t.texture_index));
        }

        let mut albedo_tex = -1i32;
        let mut normal_tex = -1i32;
        let mut orm_tex = -1i32;

        for &ti in &bound {
            if ti < 0 {
                continue;
            }
            let u = textures[ti as usize].usage;
            if albedo_tex < 0 && u == OntosTexUsage::Albedo {
                albedo_tex = ti;
            } else if normal_tex < 0 && u == OntosTexUsage::Normal {
                normal_tex = ti;
            } else if orm_tex < 0 && u == OntosTexUsage::Orm {
                orm_tex = ti;
            }
        }

        // Positional fallback when usage tags are generic (standard XC2 slot 0 = albedo, 1 = normal/orm).
        if albedo_tex < 0 {
            albedo_tex = bound
                .iter()
                .copied()
                .find(|&ti| ti >= 0 && ti != normal_tex)
                .unwrap_or(-1);
        }
        if normal_tex < 0 {
            normal_tex = bound
                .iter()
                .copied()
                .find(|&ti| ti >= 0 && ti != albedo_tex && textures[ti as usize].format == OntosPixelFormat::Bc5Unorm)
                .unwrap_or(-1);
        }

        let has_alpha_test = mat.flags.alpha_mask();
        let alpha_blend = !matches!(
            mat.state_flags.blend_mode,
            BlendMode::Disabled | BlendMode::Disabled2
        );
        let double_sided = matches!(mat.state_flags.cull_mode, CullMode::Disabled);
        let is_outline = mat.name.to_ascii_lowercase().contains("outline");

        out.push(OwnedMaterial {
            name: sanitize_cstr(&mat.name),
            albedo_tex,
            normal_tex,
            orm_tex,
            base_color: mat.color,
            alpha_test_ref: mat.alpha_test_ref,
            has_alpha_test,
            alpha_blend,
            double_sided,
            is_outline,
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
        owned_textures,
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
        Option<Vec<u16>>,
        Vec3,
        Vec3,
    ) = match &mxmd.inner {
        MxmdInner::V112(v112) => {
            let (vdata, texs, tidx) = if let Some(streaming) = &v112.streaming {
                match &streaming.inner {
                    StreamingInner::Streaming(_) => {
                        let wismt_bytes =
                            wismt.ok_or_else(|| "model requires .wismt streaming data".to_string())?;
                        let msrd = Msrd::from_bytes(wismt_bytes)
                            .map_err(|e| format!("parse Msrd (.wismt): {e}"))?;
                        let StreamingInner::Streaming(sdata) = &msrd.streaming.inner else {
                            return Err("expected modern Streaming inner in Msrd".to_string());
                        };
                        let (vd, tx) = extract_msrd_spch_free(sdata, &msrd.data)?;
                        (vd, tx, None)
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
                        (vd, tx, Some(tidx))
                    }
                }
            } else {
                let vd = v112
                    .vertex_data
                    .clone()
                    .ok_or_else(|| "missing vertex_data in non-streaming MxmdV112".to_string())?;
                let tx = build_owned_textures_from_packed(v112.packed_textures.as_ref())?;
                (vd, tx, None)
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
                tidx,
                v112.models.min_xyz.into(),
                v112.models.max_xyz.into(),
            )
        }
        MxmdInner::V111(v111) => {
            let (vdata, texs, tidx) = if let Some(streaming) = &v111.streaming {
                match &streaming.inner {
                    StreamingInner::Streaming(_) => {
                        let wismt_bytes =
                            wismt.ok_or_else(|| "model requires .wismt streaming data".to_string())?;
                        let msrd = Msrd::from_bytes(wismt_bytes)
                            .map_err(|e| format!("parse Msrd (.wismt): {e}"))?;
                        let StreamingInner::Streaming(sdata) = &msrd.streaming.inner else {
                            return Err("expected modern Streaming inner in Msrd".to_string());
                        };
                        let (vd, tx) = extract_msrd_spch_free(sdata, &msrd.data)?;
                        (vd, tx, None)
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
                        (vd, tx, Some(tidx))
                    }
                }
            } else {
                let vd = v111
                    .vertex_data
                    .clone()
                    .ok_or_else(|| "missing vertex_data in non-streaming MxmdV111".to_string())?;
                let tx = build_owned_textures_from_packed(v111.packed_textures.as_ref())?;
                (vd, tx, None)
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
    let skeleton = arc
        .and_then(|bytes| load_skeleton_from_arc(bytes, skinning_ref))
        .or_else(|| {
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
            })
        });

    let mut owned_bones: Vec<OwnedBone> = Vec::new();
    let mut bone_name_to_idx: HashMap<String, u16> = HashMap::new();
    if let Some(skel) = &skeleton {
        let rest_xforms = skel.model_space_transforms();
        for (i, b) in skel.bones.iter().enumerate() {
            let rest = rest_xforms
                .get(i)
                .map(|t| t.to_matrix())
                .unwrap_or(Mat4::IDENTITY);
            let inv_bind = rest.inverse();
            bone_name_to_idx.insert(b.name.clone(), i as u16);
            owned_bones.push(OwnedBone {
                name: sanitize_cstr(&b.name),
                parent_index: b.parent_index.map(|p| p as i32).unwrap_or(-1),
                inv_bind_mat: inv_bind,
                rest_model_mat: rest,
            });
        }
    }

    // Map Mxmd skinning bone index -> unified skeleton bone index.
    let skin_to_skel: Vec<u16> = skinning_ref
        .map(|sk| {
            sk.bones
                .iter()
                .map(|b| bone_name_to_idx.get(&b.name).copied().unwrap_or(0))
                .collect()
        })
        .unwrap_or_default();

    let owned_materials = build_materials_spch_free(
        materials_ref,
        texture_indices.as_deref(),
        &owned_textures,
    );

    // Flatten meshes into unified GPU-ready vertex & index buffers.
    let mut vertices: Vec<OntosVertex> = Vec::new();
    let mut indices: Vec<u32> = Vec::new();
    let mut submeshes: Vec<OntosSubmesh> = Vec::new();

    for model in &models_vec {
        for mesh in &model.meshes {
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

            for attr in &vb.attributes {
                match attr {
                    AttributeData::Position(v) => positions = Some(v),
                    AttributeData::Normal(v) | AttributeData::Normal2(v) if normals.is_none() => {
                        normals = Some(v)
                    }
                    AttributeData::TexCoord0(v) => uv0 = Some(v),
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

            // Compute weight buffer start index if indirect WeightIndex is used.
            let tech_type = materials_ref
                .materials
                .get(mesh.material_index)
                .and_then(|m| m.techniques.first())
                .map(|t| t.technique_type)
                .unwrap_or(xc3_lib::mxmd::MaterialTechniqueType::Opaque);
            let lod_idx = mesh.lod_item_index;
            let weight_start = buffers
                .weights
                .as_ref()
                .map(|w| w.weight_groups.weights_start_index(mesh.flags2.into(), lod_idx, tech_type))
                .unwrap_or(0);
            let weight_buf = buffers
                .weights
                .as_ref()
                .and_then(|w| w.weight_buffers.first());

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
                    if let (Some(wis), Some(wb)) = (weight_idx, weight_buf) {
                        let wi = wis.get(vi).map(|a| a[0] as usize + weight_start).unwrap_or(0);
                        let bi = wb.bone_indices.get(wi).copied().unwrap_or([0; 4]);
                        let bw = wb
                            .weights
                            .get(wi)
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

    let animations = mot.map(load_animations_from_mot).unwrap_or_default();
    let clip_names = animations.iter().map(|a| sanitize_cstr(&a.name)).collect();

    Ok(OntosAsset {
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
        bounds_min: min_xyz.to_array(),
        bounds_max: max_xyz.to_array(),
    })
}
