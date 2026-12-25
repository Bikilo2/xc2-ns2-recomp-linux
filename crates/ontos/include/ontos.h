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

typedef enum OntosFacialClipKind {
    ONTOS_FACIAL_EYE_CLOSE = 0,
    ONTOS_FACIAL_EYE_BATTLE = 1,
    ONTOS_FACIAL_LIP_TALK = 2,
    ONTOS_FACIAL_EYE_SURPRISE = 3,
    ONTOS_FACIAL_BROW_SURPRISE = 4,
} OntosFacialClipKind;

typedef struct OntosFacialInfo {
    uint32_t morph_count;        /* number of morph controllers (0 if bone-only / none) */
    uint32_t morph_vert_min;     /* first global vertex affected by any morph (0 if none) */
    uint32_t morph_vert_max;     /* exclusive end global vertex affected by any morph (0 if none) */
    uint32_t fc_bone_count;      /* number of FC_* facial bones in skeleton */
    uint8_t  has_eye_close;      /* 1 if official eye_close clip exists */
    uint8_t  has_eye_battle;     /* 1 if official eye_battle clip exists */
    uint8_t  has_lip_talk;       /* 1 if official lip_talk clip exists */
    uint8_t  has_surprise;       /* 1 if official eye_surprise or brow_surprise clip exists */
    float    lip_talk_duration;  /* duration in seconds of official lip_talk clip */
    float    lip_talk_peak_sec;  /* time in seconds of widest mouth opening in lip_talk */
} OntosFacialInfo;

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

/*
 * Loads an optional secondary .mot archive solely to harvest missing official facial clips
 * (eye_close / eye_battle / lip_talk / eye_surprise / brow_surprise) without altering body clip indices.
 */
OntosResult ontos_load_extra_mot(
    OntosAsset* asset,
    const uint8_t* mot,
    size_t mot_len);

/* Queries morph target and FC_* facial rig capabilities of `asset`. */
OntosResult ontos_get_facial_info(
    const OntosAsset* asset,
    OntosFacialInfo* out_info);

/* Returns canonical morph controller name (e.g. "mabu_close_L", "mouth_smile") or NULL. */
const char* ontos_morph_name(
    const OntosAsset* asset,
    uint32_t morph_index);

/* Finds morph controller index by case-insensitive ASCII name (or -1 if absent). */
int32_t ontos_find_morph(
    const OntosAsset* asset,
    const char* name);

/*
 * Evaluates embedded morph tracks on body `clip_index` at `time_sec` (e.g. damage/down/dead/rise).
 * Writes `morph_count` weights into `out_weights` (clamped to `max_weights`), and sets `*out_has_tracks`
 * to 1 if the clip actively drives at least one facial morph controller.
 */
OntosResult ontos_eval_clip_morphs(
    const OntosAsset* asset,
    int32_t clip_index,
    float time_sec,
    float* out_weights,
    uint32_t max_weights,
    uint8_t* out_has_tracks);

/*
 * Applies an official facial overlay clip (OntosFacialClipKind) scaled by `weight` [0..1].
 * Pass `time_sec < 0.0f` to sample the canonical hold/final frame (recommended for eye_close/eye_battle/surprise).
 * - If the facial clip drives morph tracks, blends weights into `in_out_morph_weights`.
 * - If the facial clip drives FC_* facial bones, composes scaled local deltas onto `in_out_model_mats_4x4`
 *   and updates `out_skin_mats_4x4` for affected FC_* bones and their descendants.
 */
OntosResult ontos_overlay_facial_clip(
    const OntosAsset* asset,
    uint32_t facial_kind,
    float time_sec,
    float weight,
    float* in_out_morph_weights,
    uint32_t max_morphs,
    float* in_out_model_mats_4x4,
    float* out_skin_mats_4x4,
    uint32_t max_bones);

/*
 * Applies sparse morph target deltas for `[vert_start, vert_start + vert_count)` into `out_vertices`.
 * Copies base vertices first, then accumulates only controllers with |weight| > 1e-4 and renormalizes normals.
 */
OntosResult ontos_apply_morphs(
    const OntosAsset* asset,
    const float* weights,
    uint32_t weight_count,
    OntosVertex* out_vertices,
    uint32_t vert_start,
    uint32_t vert_count);

#ifdef __cplusplus
}
#endif
