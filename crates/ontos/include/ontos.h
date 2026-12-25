/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Conduit Ontos — Cross-title Xenoblade (XC1DE / XC2 / XC3) native asset & pose C-ABI. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OntosAsset OntosAsset;

typedef enum OntosResult {
    ONTOS_OK = 0,
    ONTOS_ERR_INVALID_ARG = 1,
    ONTOS_ERR_PARSE = 2,
    ONTOS_ERR_UNSUPPORTED = 3,
    ONTOS_ERR_OUT_OF_RANGE = 4,
} OntosResult;

/* Matches native GPU block-compressed formats (linear row-major mip 0, deswizzled). */
typedef enum OntosPixelFormat {
    ONTOS_FMT_UNKNOWN = 0,
    ONTOS_FMT_RGBA8_UNORM = 1,
    ONTOS_FMT_BC1_UNORM = 2,
    ONTOS_FMT_BC3_UNORM = 3,
    ONTOS_FMT_BC4_UNORM = 4,
    ONTOS_FMT_BC5_UNORM = 5,
    ONTOS_FMT_BC7_UNORM = 6,
    ONTOS_FMT_BC6H_UFLOAT = 7,
} OntosPixelFormat;

typedef enum OntosTexUsage {
    ONTOS_USAGE_UNKNOWN = 0,
    ONTOS_USAGE_ALBEDO = 1,
    ONTOS_USAGE_NORMAL = 2,
    ONTOS_USAGE_ORM = 3,
    ONTOS_USAGE_EMISSIVE = 4,
    ONTOS_USAGE_MASK = 5,
} OntosTexUsage;

/* Compact 48-byte GPU-ready skinned vertex. */
typedef struct OntosVertex {
    float pos[3];
    float normal[3];
    float uv0[2];
    uint16_t bone_indices[4];
    float bone_weights[4];
} OntosVertex;

typedef struct OntosSubmesh {
    uint32_t vertex_offset;
    uint32_t vertex_count;
    uint32_t index_offset;
    uint32_t index_count;
    uint32_t material_index;
    uint16_t lod_index;      /* 0 = highest detail / base LOD */
    uint8_t is_base_lod;     /* 1 if part of base LOD group, 0 otherwise */
    uint8_t reserved;
} OntosSubmesh;

typedef struct OntosMaterial {
    const char* name;
    int32_t albedo_tex;      /* -1 if none */
    int32_t normal_tex;      /* -1 if none */
    int32_t orm_tex;         /* -1 if none (*_SPM / *_PRM metallic-gloss-AO) */
    int32_t emissive_tex;    /* -1 if none (*_GLO / *_EMI self-illumination) */
    float base_color[4];
    float alpha_test_ref;
    uint8_t has_alpha_test;
    uint8_t alpha_blend;     /* 0 = opaque, 1 = alpha blend, 2 = additive blend */
    uint8_t double_sided;
    uint8_t is_outline;      /* 1 for skipped outline / stencil-clean / cutscene / EFF_mat noise cards */
    uint8_t wrap_u;          /* 0 = ClampToEdge, 1 = Repeat, 2 = MirrorRepeat */
    uint8_t wrap_v;          /* 0 = ClampToEdge, 1 = Repeat, 2 = MirrorRepeat */
    uint8_t emissive_is_mask;/* 1 if emissive_tex is single-channel BC4 mask (*_GLO) to tint by albedo */
} OntosMaterial;

typedef struct OntosTexture {
    const char* name;
    uint32_t width;
    uint32_t height;
    OntosPixelFormat format;
    OntosTexUsage usage;
    const uint8_t* data;     /* linear mip 0 bytes (native BCn or RGBA8) */
    size_t data_size;
} OntosTexture;

typedef struct OntosBone {
    const char* name;
    int32_t parent_index;    /* -1 for root */
    float inv_bind_mat[16];  /* column-major 4x4 */
    float rest_model_mat[16];/* column-major 4x4 */
} OntosBone;

typedef struct OntosAssetInfo {
    const OntosVertex* vertices;
    uint32_t vertex_count;
    const uint32_t* indices;
    uint32_t index_count;
    const OntosSubmesh* submeshes;
    uint32_t submesh_count;
    const OntosMaterial* materials;
    uint32_t material_count;
    const OntosTexture* textures;
    uint32_t texture_count;
    const OntosBone* bones;
    uint32_t bone_count;
    uint32_t clip_count;
    float bounds_min[3];
    float bounds_max[3];
} OntosAssetInfo;

/* Returns library version string (static lifetime). */
const char* ontos_version(void);

/* Returns last error message on the calling thread (valid until next Ontos call on this thread). */
const char* ontos_last_error(void);

/*
 * Loads an XC2 (Switch 1 / Switch 2 Edition 3.0.1) model from in-memory archive blobs.
 * Bypasses `spch` shader chunks so NS2 NVN2 shaders never cause parse failures.
 *
 * - wimdo / wimdo_len: required (.wimdo)
 * - wismt / wismt_len: optional (.wismt; pass NULL/0 if packed-only)
 * - arc   / arc_len:   optional (.arc skeleton container; pass NULL/0 for unrigged/weapons)
 * - mot   / mot_len:   optional (.mot animation container; pass NULL/0 if static)
 */
OntosAsset* ontos_load_xc2_memory(
    const uint8_t* wimdo, size_t wimdo_len,
    const uint8_t* wismt, size_t wismt_len,
    const uint8_t* arc,   size_t arc_len,
    const uint8_t* mot,   size_t mot_len);

/* Releases all memory owned by `asset`. Safe to pass NULL. */
void ontos_free(OntosAsset* asset);

/* Populates `out_info` with borrowed views valid for the lifetime of `asset`. */
OntosResult ontos_get_info(const OntosAsset* asset, OntosAssetInfo* out_info);

/* Finds a bone index by exact ASCII name (e.g. "JU_head", "EX_wp_R", "EX_back"), or -1 if absent. */
int32_t ontos_find_bone(const OntosAsset* asset, const char* name);

/* Returns animation clip name (valid for lifetime of `asset`) or NULL if out of range. */
const char* ontos_clip_name(const OntosAsset* asset, uint32_t clip_index);

/* Returns animation duration in seconds (0.0 if single-frame or invalid). */
float ontos_clip_duration(const OntosAsset* asset, uint32_t clip_index);

/* Finds first clip whose stem/suffix matches `suffix` (e.g. "idle", "btidle"), or -1 if absent. */
int32_t ontos_find_clip(const OntosAsset* asset, const char* suffix);

/*
 * Evaluates a pose for `clip_index` at `time_sec` (pass clip_index = -1 for bind/rest pose).
 * - out_skin_mats_4x4:  optional, receives `bone_count * 16` column-major floats for GPU skinning.
 * - out_model_mats_4x4: optional, receives `bone_count * 16` column-major floats in model space
 *                       (for head framing, weapon mounting on EX_wp_R/EX_back, etc.).
 * - max_bones:          capacity in bones of non-NULL output buffers.
 */
OntosResult ontos_eval_pose(
    const OntosAsset* asset,
    int32_t clip_index,
    float time_sec,
    float* out_skin_mats_4x4,
    float* out_model_mats_4x4,
    uint32_t max_bones);

#ifdef __cplusplus
}
#endif
