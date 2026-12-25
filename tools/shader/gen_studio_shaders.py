# SPDX-License-Identifier: GPL-3.0-or-later
"""Generates embedded SPIR-V headers for the Conduit Ontos Vulkan StudioViewport.

Includes:
  1. Mesh GGX PBR + M3 Anime Character Shading + ShadowMap + Emissive shader
     (*_SPM metal/gloss/AO + *_MTL/*_SPC 1-ch + *_GLO/*_GLOB self-illumination)
  2. Shadow-Map Depth-Only Pass (skinned + alpha-test support for hair/foliage)
  3. Radial Studio Backdrop shader (fullscreen gradient + anti-banding dither)
  4. 3D Aether Light-Ring Pedestal + Soft Contact/Levitation Shadow shader
"""
from pathlib import Path
import subprocess
import sys
import tempfile

MESH_VERT_GLSL = r"""#version 450

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_norm;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in uvec4 a_bones;
layout(location = 4) in vec4 a_weights;

layout(set = 0, binding = 0) uniform StudioUbo {
    mat4 view_proj;
    mat4 light_vp;
    vec4 cam_pos;
    vec4 key_dir;
    vec4 fill_dir;
    vec4 rim_dir;
    vec4 shadow_info; // x=enabled, y=inv_res, z=normal_bias, w=depth_bias
    vec4 key_color;   // rgb=key tint, w=env_spec_boost
    vec4 fill_color;  // rgb=fill tint, w=shadow_floor_bias
    vec4 rim_color;   // rgb=rim tint, w=0
    vec4 amb_ground;  // rgb=hemi ground ambient, w=0
    vec4 amb_sky;     // rgb=hemi sky ambient, w=0
    vec4 theme_info;  // x=theme_id(0..3), y=time_sec, z=cam_yaw, w=cam_pitch
} u;

layout(std430, set = 0, binding = 1) readonly buffer BoneBuf {
    mat4 mats[];
} b;

layout(push_constant) uniform Push {
    mat4 model_xform;
    vec4 mat_params;   // x=alpha_ref, y=has_normal, z=has_alpha_test, w=alpha_blend
    vec4 base_color;   // rgb=tint, a=translucent_alpha
    vec4 pbr_params;   // x=orm_mode, y=has_emissive, z=emissive_is_mask, w=emissive_boost
    vec4 style_params; // x=mat_class (0=def,1=skin,2=hair,3=eye,4=cloth), y=is_character, z=0, w=0
} pc;

layout(location = 0) out vec3 v_world_pos;
layout(location = 1) out vec3 v_world_norm;
layout(location = 2) out vec2 v_uv;

void main() {
    float wsum = a_weights.x + a_weights.y + a_weights.z + a_weights.w;
    mat4 skin = mat4(1.0);
    uint n = uint(b.mats.length());
    if (n > 0u && wsum > 0.001) {
        uvec4 bi = min(a_bones, uvec4(n - 1u));
        vec4 w = a_weights / wsum;
        skin = b.mats[bi.x] * w.x
             + b.mats[bi.y] * w.y
             + b.mats[bi.z] * w.z
             + b.mats[bi.w] * w.w;
    }

    mat4 world = pc.model_xform * skin;
    vec4 wp = world * vec4(a_pos, 1.0);
    vec3 wn = mat3(world) * a_norm;
    float nlen = length(wn);
    v_world_norm = (nlen > 1e-5) ? (wn / nlen) : vec3(0.0, 1.0, 0.0);
    v_world_pos = wp.xyz;
    v_uv = a_uv;
    gl_Position = u.view_proj * wp;
}
"""

SHADOW_VERT_GLSL = r"""#version 450

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_norm;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in uvec4 a_bones;
layout(location = 4) in vec4 a_weights;

layout(set = 0, binding = 0) uniform StudioUbo {
    mat4 view_proj;
    mat4 light_vp;
    vec4 cam_pos;
    vec4 key_dir;
    vec4 fill_dir;
    vec4 rim_dir;
    vec4 shadow_info;
    vec4 key_color;
    vec4 fill_color;
    vec4 rim_color;
    vec4 amb_ground;
    vec4 amb_sky;
    vec4 theme_info;
} u;

layout(std430, set = 0, binding = 1) readonly buffer BoneBuf {
    mat4 mats[];
} b;

layout(push_constant) uniform Push {
    mat4 model_xform;
    vec4 mat_params;
    vec4 base_color;
    vec4 pbr_params;
    vec4 style_params;
} pc;

layout(location = 0) out vec2 v_uv;

void main() {
    float wsum = a_weights.x + a_weights.y + a_weights.z + a_weights.w;
    mat4 skin = mat4(1.0);
    uint n = uint(b.mats.length());
    if (n > 0u && wsum > 0.001) {
        uvec4 bi = min(a_bones, uvec4(n - 1u));
        vec4 w = a_weights / wsum;
        skin = b.mats[bi.x] * w.x
             + b.mats[bi.y] * w.y
             + b.mats[bi.z] * w.z
             + b.mats[bi.w] * w.w;
    }

    vec4 wp = (pc.model_xform * skin) * vec4(a_pos, 1.0);
    v_uv = a_uv;
    gl_Position = u.light_vp * wp;
}
"""

SHADOW_FRAG_GLSL = r"""#version 450

layout(location = 0) in vec2 v_uv;

layout(set = 0, binding = 2) uniform sampler2D u_albedo;

layout(push_constant) uniform Push {
    mat4 model_xform;
    vec4 mat_params;
    vec4 base_color;
    vec4 pbr_params;
    vec4 style_params;
} pc;

void main() {
    if (pc.mat_params.z > 0.5) {
        float ref = (pc.mat_params.x >= 0.99) ? 0.45 : clamp(pc.mat_params.x, 0.35, 0.75);
        if (texture(u_albedo, v_uv).a < ref) {
            discard;
        }
    }
}
"""

MESH_FRAG_GLSL = r"""#version 450

layout(location = 0) in vec3 v_world_pos;
layout(location = 1) in vec3 v_world_norm;
layout(location = 2) in vec2 v_uv;

layout(set = 0, binding = 0) uniform StudioUbo {
    mat4 view_proj;
    mat4 light_vp;
    vec4 cam_pos;
    vec4 key_dir;
    vec4 fill_dir;
    vec4 rim_dir;
    vec4 shadow_info; // x=enabled, y=inv_res, z=normal_bias, w=depth_bias
    vec4 key_color;   // rgb=key tint, w=env_spec_boost
    vec4 fill_color;  // rgb=fill tint, w=shadow_floor_bias
    vec4 rim_color;   // rgb=rim tint, w=0
    vec4 amb_ground;  // rgb=hemi ground ambient, w=0
    vec4 amb_sky;     // rgb=hemi sky ambient, w=0
    vec4 theme_info;  // x=theme_id(0..3), y=time_sec, z=cam_yaw, w=cam_pitch
} u;

layout(set = 0, binding = 2) uniform sampler2D u_albedo;
layout(set = 0, binding = 3) uniform sampler2D u_normal;
layout(set = 0, binding = 4) uniform sampler2D u_orm;
layout(set = 0, binding = 5) uniform sampler2D u_emissive;
layout(set = 0, binding = 6) uniform sampler2DShadow u_shadow;

layout(push_constant) uniform Push {
    mat4 model_xform;
    vec4 mat_params;   // x=alpha_ref, y=has_normal, z=has_alpha_test, w=alpha_blend
    vec4 base_color;   // rgb=tint, a=translucent_alpha
    vec4 pbr_params;   // x=orm_mode, y=has_emissive, z=emissive_is_mask, w=emissive_boost
    vec4 style_params; // x=mat_class (0=def,1=skin,2=hair,3=eye,4=cloth), y=is_character, z=0, w=0
} pc;

layout(location = 0) out vec4 o_color;

const float PI = 3.14159265359;
const float INV_PI = 0.31830988618;
const vec3 kLumaW = vec3(0.2126, 0.7152, 0.0722);

vec3 srgb_to_linear(vec3 c) {
    c = clamp(c, 0.0, 1.0);
    vec3 lo = c / 12.92;
    vec3 hi = pow((c + 0.055) / 1.055, vec3(2.4));
    return vec3(c.r <= 0.04045 ? lo.r : hi.r,
                c.g <= 0.04045 ? lo.g : hi.g,
                c.b <= 0.04045 ? lo.b : hi.b);
}

vec3 linear_to_srgb(vec3 c) {
    c = clamp(c, 0.0, 1.0);
    vec3 lo = c * 12.92;
    vec3 hi = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;
    return vec3(c.r <= 0.0031308 ? lo.r : hi.r,
                c.g <= 0.0031308 ? lo.g : hi.g,
                c.b <= 0.0031308 ? lo.b : hi.b);
}

// Khronos PBR Neutral tone mapper: preserves exact albedo hues & skin vibrancy below 0.76 linear
// while rolling off bright metallic speculars & emissive blades smoothly without ACES whiteout.
vec3 pbr_neutral_tonemap(vec3 color) {
    const float startCompression = 0.76;
    const float desaturation = 0.15;
    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08 ? (x - 6.25 * x * x) : 0.04;
    color -= offset;
    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression) {
        return max(color, vec3(0.0));
    }
    const float d = 1.0 - startCompression;
    float newPeak = 1.0 - d * d / (peak + d - startCompression);
    color *= newPeak / max(peak, 1e-5);
    float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return clamp(mix(color, vec3(newPeak), g), 0.0, 1.0);
}

vec3 perturb_normal(vec3 N, vec3 pos, vec2 uv) {
    vec2 nxy = texture(u_normal, uv).xy * 2.0 - 1.0;
    float nz = sqrt(max(0.001, 1.0 - dot(nxy, nxy)));
    // Match XC2 / codex341 normal strength (0.64, -0.64) for crisp relief without harsh creases.
    vec3 mapN = normalize(vec3(nxy.x * 0.64, -nxy.y * 0.64, nz));

    vec3 dp1 = dFdx(pos);
    vec3 dp2 = dFdy(pos);
    vec2 duv1 = dFdx(uv);
    vec2 duv2 = dFdy(uv);

    vec3 dp2perp = cross(dp2, N);
    vec3 dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float invmax = max(dot(T, T), dot(B, B));
    if (invmax < 1e-10) {
        return N;
    }
    float scale = inversesqrt(invmax);
    mat3 TBN = mat3(T * scale, B * scale, N);
    return normalize(TBN * mapN);
}

float D_GGX(float ndh, float rough) {
    float a = rough * rough;
    float a2 = a * a;
    float d = (ndh * ndh) * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1e-5);
}

float G_Smith(float ndv, float ndl, float rough) {
    float k = ((rough + 1.0) * (rough + 1.0)) * 0.125;
    float gv = ndv / max(ndv * (1.0 - k) + k, 1e-5);
    float gl = ndl / max(ndl * (1.0 - k) + k, 1e-5);
    return gv * gl;
}

vec3 F_Schlick(float cos_theta, vec3 F0) {
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cos_theta, 0.0, 1.0), 5.0);
}

vec3 F_SchlickRoughness(float cos_theta, vec3 F0, float rough) {
    return F0 + (max(vec3(1.0 - rough), F0) - F0) * pow(clamp(1.0 - cos_theta, 0.0, 1.0), 5.0);
}

float sample_studio_shadow(vec3 world_pos, vec3 N_geom, vec3 L_key) {
    if (u.shadow_info.x < 0.5) return 1.0;
    float ndl = dot(N_geom, L_key);
    if (ndl <= -0.05) return 0.0;
    float slope = 1.0 - clamp(ndl, 0.0, 1.0);
    vec3 sp = world_pos + N_geom * (u.shadow_info.z * (0.45 + 1.15 * slope));
    vec4 lp = u.light_vp * vec4(sp, 1.0);
    vec3 sc = lp.xyz / max(lp.w, 1e-5);
    vec2 uv = sc.xy * 0.5 + 0.5;
    if (uv.x < 0.01 || uv.x > 0.99 || uv.y < 0.01 || uv.y > 0.99 || sc.z < 0.0 || sc.z > 1.0) {
        return 1.0;
    }
    float ref_z = clamp(sc.z - u.shadow_info.w * (0.5 + slope), 0.0, 1.0);
    float texel = u.shadow_info.y * 1.45;
    // 9-tap soft PCF tent kernel for clean, banding-free studio shadows
    float sum = 0.0;
    sum += texture(u_shadow, vec3(uv + vec2(-texel, -texel), ref_z)) * 0.075;
    sum += texture(u_shadow, vec3(uv + vec2(   0.0, -texel), ref_z)) * 0.125;
    sum += texture(u_shadow, vec3(uv + vec2( texel, -texel), ref_z)) * 0.075;
    sum += texture(u_shadow, vec3(uv + vec2(-texel,    0.0), ref_z)) * 0.125;
    sum += texture(u_shadow, vec3(uv,                        ref_z)) * 0.200;
    sum += texture(u_shadow, vec3(uv + vec2( texel,    0.0), ref_z)) * 0.125;
    sum += texture(u_shadow, vec3(uv + vec2(-texel,  texel), ref_z)) * 0.075;
    sum += texture(u_shadow, vec3(uv + vec2(   0.0,  texel), ref_z)) * 0.125;
    sum += texture(u_shadow, vec3(uv + vec2( texel,  texel), ref_z)) * 0.075;
    return sum;
}

vec3 studio_env_reflect(vec3 R, float rough) {
    // Theme-aware photographic cyclorama IBL so metallic weapons & armor reflect the active studio.
    int theme = int(u.theme_info.x + 0.5);
    float h = clamp(R.y * 0.5 + 0.5, 0.0, 1.0);
    vec3 ground  = vec3(0.03, 0.045, 0.065);
    vec3 horizon = vec3(0.11, 0.16, 0.21);
    vec3 zenith  = vec3(0.24, 0.30, 0.37);
    vec3 sb1_col = vec3(1.45, 1.32, 1.14);
    vec3 sb2_col = vec3(0.52, 0.74, 0.96);
    vec3 sb3_col = vec3(0.65, 0.78, 0.88);
    if (theme == 1) {
        // Resonance Starlit Abyss: deep indigo floor + electric Aether cyan horizon & strips
        ground  = vec3(0.015, 0.032, 0.068);
        horizon = vec3(0.065, 0.185, 0.280);
        zenith  = vec3(0.090, 0.145, 0.265);
        sb1_col = vec3(1.15, 1.48, 1.65);
        sb2_col = vec3(0.35, 0.88, 1.20);
        sb3_col = vec3(0.68, 0.84, 1.25);
    } else if (theme == 2) {
        // Cloud Sea Daylight: warm cloud floor reflection + crisp Alrest cerulean sky
        ground  = vec3(0.20, 0.24, 0.27);
        horizon = vec3(0.36, 0.48, 0.58);
        zenith  = vec3(0.16, 0.34, 0.56);
        sb1_col = vec3(1.55, 1.44, 1.22);
        sb2_col = vec3(0.68, 0.86, 1.08);
        sb3_col = vec3(0.88, 0.92, 0.96);
    } else if (theme == 3) {
        // Obsidian Lightbox: ultra-dark museum cyclorama with sharp warm-gold & neutral strips
        ground  = vec3(0.012, 0.013, 0.016);
        horizon = vec3(0.042, 0.044, 0.048);
        zenith  = vec3(0.115, 0.118, 0.125);
        sb1_col = vec3(1.75, 1.50, 1.12);
        sb2_col = vec3(0.58, 0.64, 0.76);
        sb3_col = vec3(1.10, 0.98, 0.80);
    }
    vec3 base_env = mix(ground, horizon, smoothstep(0.0, 0.50, h));
    base_env = mix(base_env, zenith, smoothstep(0.48, 0.96, h));

    vec3 sb1_dir = normalize(vec3(0.62, 0.65, 0.44));
    vec3 sb2_dir = normalize(vec3(-0.76, 0.32, 0.56));
    vec3 sb3_dir = normalize(vec3(0.05, 0.94, -0.34));
    float sharp = mix(42.0, 3.5, rough * rough);
    float sb1 = pow(max(dot(R, sb1_dir), 0.0), sharp);
    float sb2 = pow(max(dot(R, sb2_dir), 0.0), sharp * 0.65);
    float sb3 = pow(max(dot(R, sb3_dir), 0.0), sharp * 0.85);
    float gloss_w = 1.0 - rough * 0.68;
    return base_env
         + sb1_col * sb1 * gloss_w
         + sb2_col * sb2 * gloss_w
         + sb3_col * sb3 * gloss_w;
}

vec3 eval_ggx_light(vec3 N, vec3 V, vec3 L, vec3 light_col, float intensity,
                    vec3 albedo, float metal, float rough, vec3 F0, float wrap_amt, float spec_scale) {
    float ndl_raw = dot(N, L);
    float ndl = max(ndl_raw, 0.0);
    float ndv = max(dot(N, V), 0.001);

    // Energy-conserving diffuse (albedo / PI) with optional gentle wrap for anime skin/dielectrics.
    float wrapped = clamp((ndl_raw + wrap_amt) / (1.0 + wrap_amt), 0.0, 1.0);
    float diff_term = mix(ndl, wrapped, (1.0 - metal) * step(0.001, wrap_amt));

    vec3 H = normalize(L + V);
    float ndh = max(dot(N, H), 0.0);
    float vdh = max(dot(V, H), 0.0);

    vec3 F = F_Schlick(vdh, F0);
    float D = D_GGX(ndh, rough);
    float G = G_Smith(ndv, max(ndl, 0.001), rough);
    vec3 spec = (D * G * F) / max(4.0 * ndv * max(ndl, 0.001), 0.025);
    spec = min(spec, vec3(4.5)) * ndl;

    vec3 kD = (vec3(1.0) - F) * (1.0 - metal);
    vec3 diff = kD * (albedo * INV_PI) * diff_term;
    return (diff + spec * spec_scale) * light_col * intensity;
}

void main() {
    vec4 tex = texture(u_albedo, v_uv);
    if (pc.mat_params.z > 0.5) {
        float ref = (pc.mat_params.x >= 0.99) ? 0.45 : clamp(pc.mat_params.x, 0.35, 0.75);
        if (tex.a < ref) {
            discard;
        }
    }

    // Additive VFX / aura pass: emissive glow weighted by mask & luminance.
    if (pc.mat_params.w > 1.5) {
        vec3 glow = srgb_to_linear(tex.rgb) * pc.base_color.rgb * 1.15;
        float lum = max(tex.r, max(tex.g, tex.b));
        float a = clamp(tex.a * lum * 0.75, 0.0, 1.0);
        if (a < 0.01) {
            discard;
        }
        o_color = vec4(linear_to_srgb(clamp(glow, 0.0, 1.0)), a);
        return;
    }

    vec3 albedo = srgb_to_linear(tex.rgb) * pc.base_color.rgb;
    vec3 N_geom = normalize(v_world_norm);
    if (!gl_FrontFacing) {
        N_geom = -N_geom;
    }
    vec3 N = N_geom;
    if (pc.mat_params.y > 0.5) {
        N = perturb_normal(N, v_world_pos, v_uv);
    }

    // XC2 PBR map modes (pbr_params.x):
    //   1.0 = 3-channel *_SPM / *_PRM (R = Metalness, G = Glossiness, B = Ambient Occlusion)
    //   2.0 = 1-channel grayscale *_MTL (R = Metalness only; do NOT darken dielectric cloth/skin AO with B=0!)
    //   3.0 = 1-channel grayscale *_SPC (R = Specular/Glossiness only)
    float metal = 0.02;
    float rough = 0.64;
    float ao = 1.0;
    if (pc.pbr_params.x > 2.5) {
        float spc = texture(u_orm, v_uv).r;
        rough = clamp(1.0 - spc * 0.78, 0.18, 0.88);
    } else if (pc.pbr_params.x > 1.5) {
        float mtl = texture(u_orm, v_uv).r;
        metal = clamp(mtl, 0.0, 0.94);
        rough = mix(0.62, 0.22, metal);
    } else if (pc.pbr_params.x > 0.5) {
        vec3 spm = texture(u_orm, v_uv).rgb;
        metal = clamp(spm.r, 0.0, 0.94);
        float gloss = clamp(spm.g + metal * 0.22, 0.05, 0.93);
        rough = clamp(1.0 - gloss, 0.13, 0.90);
        ao = mix(0.55, 1.0, spm.b);
    }

    // M3 forward sub-material classification from Ontos material name + character skin fallback
    int mat_cls = int(pc.style_params.x + 0.5);
    bool is_char = (pc.style_params.y > 0.5);
    float m3_eye  = (mat_cls == 3) ? 1.0 : 0.0;
    float m3_hair = (mat_cls == 2) ? 1.0 : 0.0;
    float m3_skin = (mat_cls == 1) ? 1.0 : 0.0;
    if (is_char && mat_cls == 0) {
        // Fallback skin detector matching main-game char_crystal_anime.glsl for combined body atlases
        float nonmetal = 1.0 - smoothstep(0.02, 0.15, metal);
        float warm_rg  = smoothstep(0.02, 0.08, tex.r - tex.g);
        float warm_gb  = smoothstep(-0.01, 0.05, tex.g - tex.b);
        float bright_r = smoothstep(0.38, 0.58, tex.r);
        float sat_ok   = 1.0 - smoothstep(0.42, 0.65, tex.r - tex.b);
        m3_skin = nonmetal * warm_rg * warm_gb * bright_r * sat_ok * 0.85;
    }
    float m3_cloth = (is_char && m3_eye < 0.5 && m3_hair < 0.5)
                   ? clamp((1.0 - m3_skin) * (1.0 - smoothstep(0.15, 0.45, metal)), 0.0, 1.0)
                   : 0.0;
    float m3_metal = smoothstep(0.25, 0.65, metal);

    // Keep anime skin & hair smooth without oily plastic glare
    if (m3_skin > 0.5) {
        rough = max(rough, 0.66);
        metal = min(metal, 0.02);
    } else if (m3_hair > 0.5) {
        rough = max(rough, 0.58);
        metal = min(metal, 0.05);
    }

    vec3 V = normalize(u.cam_pos.xyz - v_world_pos);
    float ndv = max(dot(N, V), 0.001);
    vec3 F0 = mix(vec3(0.04), albedo, metal);

    vec3 L_key = normalize(u.key_dir.xyz);
    vec3 L_fill = normalize(u.fill_dir.xyz);
    vec3 L_rim = normalize(u.rim_dir.xyz);

    // Soft studio key-light shadow map (eyes exempt, skin gentle, cloth/metal/weapons crisp)
    float raw_shadow = sample_studio_shadow(v_world_pos, N_geom, L_key);
    float shadow_floor = clamp(mix(0.24, 0.58, m3_skin) + u.fill_color.w, 0.12, 0.72);
    float shadow_vis = mix(shadow_floor, 1.0, raw_shadow);
    shadow_vis = mix(shadow_vis, 1.0, m3_eye);

    // Material-aware wrap & specular control
    float wrap_amt = mix(0.06, 0.24, m3_skin);
    float spec_scale = mix(0.68, 0.22, m3_skin) * (1.0 - m3_hair * 0.55);
    spec_scale = mix(spec_scale, 0.92, m3_metal);

    vec3 key_col  = u.key_color.rgb;
    vec3 fill_col = u.fill_color.rgb;

    vec3 key_lit  = eval_ggx_light(N, V, L_key,  key_col,  u.key_dir.w,  albedo, metal, rough, F0, wrap_amt, spec_scale);
    vec3 fill_lit = eval_ggx_light(N, V, L_fill, fill_col, u.fill_dir.w, albedo, metal, rough, F0, 0.10, spec_scale * 0.65);

    vec3 lit = key_lit * shadow_vis + fill_lit * mix(0.72, 1.0, ao);

    // Studio hemisphere diffuse + restrained IBL reflection (strong on metals/weapons, clean on skin/cloth)
    float hemi = clamp(N.y * 0.5 + 0.5, 0.0, 1.0);
    vec3 amb_diff = mix(u.amb_ground.rgb, u.amb_sky.rgb, hemi);
    vec3 F_ibl = F_SchlickRoughness(ndv, F0, rough);
    vec3 kD_ibl = (vec3(1.0) - F_ibl) * (1.0 - metal);
    vec3 R = reflect(-V, N);
    float env_spec_w = mix(0.14 * (1.0 - m3_skin * 0.65), 1.05, metal) * max(u.key_color.w, 0.5);
    vec3 env_spec = studio_env_reflect(R, rough) * F_ibl * env_spec_w;
    lit += (kD_ibl * albedo * amb_diff + env_spec) * ao;

    // -------------------------------------------------------------------------
    // M3 Stylized Character Forward Sub-Materials (ported cleanly from char_crystal_anime.glsl)
    // -------------------------------------------------------------------------
    float ndl_key = dot(N, L_key);
    float m3_lit_w = smoothstep(-0.14, 0.42, ndl_key) * shadow_vis;
    float m3_back_w = 1.0 - m3_lit_w;

    // 1) Skin: warm crimson-peach terminator SSS + clean shadow warmth (eliminates pale chalky skin)
    if (m3_skin > 0.05 && m3_eye < 0.5) {
        float term_band = exp(-pow((ndl_key - 0.05) / 0.28, 2.0));
        vec3 sss_col = albedo * vec3(1.00, 0.38, 0.20) * key_col;
        lit += sss_col * term_band * m3_skin * 0.20 * mix(0.45, 1.0, shadow_vis);

        // Warm rosy shadow hue preservation (prevents grey/cold undead skin in shadow)
        vec3 skin_sh_tint = mix(vec3(1.0), vec3(1.08, 0.96, 0.91), m3_back_w * m3_skin * 0.65);
        lit *= skin_sh_tint;

        // Subtle peach-fuzz velvet wrap at grazing angles
        float fuzz = pow(1.0 - ndv, 4.2) * m3_lit_w;
        lit += albedo * vec3(1.06, 0.92, 0.86) * fuzz * 0.06 * m3_skin;
    }

    // 2) Hair: dual-lobe Kajiya-Kay anisotropic angel-ring specular + backlit translucency
    if (m3_hair > 0.5) {
        vec3 T_raw = vec3(0.0, 1.0, 0.0) - N * N.y;
        vec3 T_h = (dot(T_raw, T_raw) > 1e-4) ? normalize(T_raw) : normalize(vec3(1.0, 0.0, 0.0) - N * N.x);
        vec3 H_h = normalize(L_key + V);
        vec3 T1 = normalize(T_h + N * 0.08);
        vec3 T2 = normalize(T_h - N * 0.16);
        float sin1 = sqrt(max(1.0 - pow(dot(T1, H_h), 2.0), 0.0));
        float sin2 = sqrt(max(1.0 - pow(dot(T2, H_h), 2.0), 0.0));
        float sp1 = pow(sin1, 48.0) * smoothstep(-0.10, 0.40, ndl_key);
        float sp2 = pow(sin2, 16.0) * smoothstep(-0.18, 0.36, ndl_key);
        vec3 h_col1 = mix(albedo * 1.15, vec3(1.0), 0.28) * key_col;
        vec3 h_col2 = pow(max(albedo, vec3(0.001)), vec3(0.88)) * key_col;
        vec3 h_add = (h_col1 * sp1 * 0.16 + h_col2 * sp2 * 0.11) * mix(0.35, 1.0, shadow_vis) * ao;
        lit += min(h_add, vec3(0.45));
    }

    // 3) Eye Jewel: crisp dual cornea catchlights + translucent lower-iris gem glow
    if (m3_eye > 0.5) {
        float cmax = max(tex.r, max(tex.g, tex.b));
        float cmin = min(tex.r, min(tex.g, tex.b));
        float iris_sat = cmax - cmin;
        float iris_mask = smoothstep(0.08, 0.24, iris_sat);
        float pupil_w = 1.0 - smoothstep(0.12, 0.26, cmax);
        float sclera_w = smoothstep(0.58, 0.85, cmin) * (1.0 - iris_mask);

        vec3 H_e1 = normalize(L_key + V);
        vec3 H_e2 = normalize(L_fill + V);
        float catch1 = pow(max(dot(N, H_e1), 0.0), 128.0) * 0.38;
        float catch2 = pow(max(dot(N, H_e2), 0.0), 48.0) * 0.14;
        vec3 catch_col = (key_col * catch1 + fill_col * catch2) * mix(1.0, 0.25, sclera_w);

        vec3 pure_iris = albedo / max(max(albedo.r, max(albedo.g, albedo.b)), 0.05);
        vec3 jewel_col = mix(albedo, albedo * (0.72 + 0.78 * pure_iris), 0.75);
        float crescent = smoothstep(0.30, 0.75, cmax) * iris_mask * (1.0 - pupil_w);
        lit += catch_col + jewel_col * crescent * 0.22;
    }

    // 4) Cloth: shadow saturation preservation + gentle fabric grazing sheen
    if (m3_cloth > 0.15) {
        float cl_l = dot(max(lit, vec3(0.0)), kLumaW);
        lit = max(mix(vec3(cl_l), lit, mix(1.0, 1.14, m3_back_w * m3_cloth)), vec3(0.0));
        float sheen = pow(1.0 - ndv, 3.6) * mix(0.35, 1.0, shadow_vis);
        lit += mix(albedo, vec3(1.0), 0.18) * key_col * sheen * 0.075 * m3_cloth;
    }

    // Restrained studio rim light strictly along back-lit silhouette edge
    float fresnel = pow(1.0 - ndv, 4.2);
    float rim_gate = smoothstep(0.02, 0.82, dot(N, L_rim));
    vec3 rim_tint = mix(u.rim_color.rgb, mix(albedo, vec3(0.95), 0.5), m3_skin * 0.65);
    lit += rim_tint * fresnel * rim_gate * u.rim_dir.w * mix(0.42, 0.95, metal) * (1.0 - m3_eye);

    // Emissive (*_GLOB RGB color or *_GLO BC4 scalar mask) added before tonemapping
    if (pc.pbr_params.y > 0.5) {
        vec4 emi_tex = texture(u_emissive, v_uv);
        vec3 emi = (pc.pbr_params.z > 0.5)
            ? (albedo * emi_tex.r)
            : srgb_to_linear(emi_tex.rgb);
        lit += emi * pc.pbr_params.w;
    }

    lit = pbr_neutral_tonemap(max(lit, vec3(0.0)));

    float alpha = 1.0;
    if (pc.mat_params.w > 0.5) {
        alpha = clamp(tex.a * pc.base_color.a, 0.0, 1.0);
        // Translucent crystal/glass/water materials (e.g. Sheba's AIJIN water spirit, Pandoria lenses):
        if (pc.base_color.a < 0.85) {
            float gf = pow(1.0 - ndv, 2.8);
            lit = clamp(lit + vec3(0.45, 0.72, 0.92) * gf * 0.55, 0.0, 1.0);
            alpha = clamp(alpha + gf * 0.30, 0.0, 0.92);
        }
        if (alpha < 0.01) {
            discard;
        }
    }
    // Both ConduitRT ChamferTex (which applies srgb_eotf + premul) and RGBA8 portrait capture expect straight sRGB.
    o_color = vec4(linear_to_srgb(lit), alpha);
}
"""

BG_VERT_GLSL = r"""#version 450

layout(location = 0) out vec2 v_uv;

void main() {
    // Fullscreen triangle without vertex buffer
    vec2 pos[3] = vec2[](
        vec2(-1.0, -1.0),
        vec2( 3.0, -1.0),
        vec2(-1.0,  3.0)
    );
    vec2 p = pos[gl_VertexIndex % 3];
    v_uv = p * 0.5 + 0.5;
    gl_Position = vec4(p, 0.9999, 1.0);
}
"""

BG_FRAG_GLSL = r"""#version 450

layout(set = 0, binding = 0) uniform StudioUbo {
    mat4 view_proj;
    mat4 light_vp;
    vec4 cam_pos;
    vec4 key_dir;
    vec4 fill_dir;
    vec4 rim_dir;
    vec4 shadow_info;
    vec4 key_color;
    vec4 fill_color;
    vec4 rim_color;
    vec4 amb_ground;
    vec4 amb_sky;
    vec4 theme_info; // x=theme_id(0..3), y=time_sec, z=cam_yaw, w=cam_pitch
} u;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

vec3 linear_to_srgb(vec3 c) {
    c = clamp(c, 0.0, 1.0);
    vec3 lo = c * 12.92;
    vec3 hi = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;
    return vec3(c.r <= 0.0031308 ? lo.r : hi.r,
                c.g <= 0.0031308 ? lo.g : hi.g,
                c.b <= 0.0031308 ? lo.b : hi.b);
}

float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float vnoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

float fbm(vec2 p) {
    float v = 0.0;
    float a = 0.5;
    for (int i = 0; i < 4; ++i) {
        v += a * vnoise(p);
        p = p * 2.04 + vec2(17.1, 31.7);
        a *= 0.5;
    }
    return v;
}

float star_layer(vec2 uv, float scale, float t) {
    vec2 gv = fract(uv * scale) - 0.5;
    vec2 id = floor(uv * scale);
    float rnd = hash21(id);
    if (rnd < 0.72) return 0.0;
    vec2 off = vec2(hash21(id + 13.7), hash21(id + 71.3)) - 0.5;
    vec2 d = gv - off * 0.62;
    float dist = length(d);
    float twinkle = 0.65 + 0.35 * sin(t * (1.2 + rnd * 2.5) + rnd * 42.0);
    float core = exp(-dist * dist * 165.0) * twinkle;
    float halo = exp(-dist * 11.0) * 0.18 * twinkle;
    return (core + halo) * smoothstep(0.72, 0.99, rnd);
}

void main() {
    int theme = int(u.theme_info.x + 0.5);
    float t = u.theme_info.y;
    float yaw = u.theme_info.z;
    float pitch = u.theme_info.w;
    vec3 col = vec3(0.0);

    if (theme == 1) {
        // Theme 1: Blade Resonance Starlit Abyss (deep sapphire-indigo void + Aether core veil + drifting star motes)
        vec2 c = v_uv - vec2(0.50, 0.48);
        vec2 d = c * vec2(1.25, 1.35);
        float r = length(d);
        vec3 edge_col = vec3(0.005, 0.009, 0.026);
        vec3 mid_col  = vec3(0.015, 0.036, 0.088);
        vec3 core_col = vec3(0.042, 0.145, 0.220);
        col = mix(edge_col, mid_col, smoothstep(1.30, 0.28, r));
        col = mix(col, core_col, exp(-r * r * 2.2) * 0.85);

        // Subtle sweeping Aether aurora rays radiating from center-top
        float ang = atan(c.y, c.x);
        float rays = pow(0.5 + 0.5 * sin(ang * 7.0 + yaw * 1.1 + t * 0.18), 4.0) * 0.6
                   + pow(0.5 + 0.5 * sin(ang * 13.0 - yaw * 0.7 - t * 0.12), 6.0) * 0.4;
        float ray_mask = smoothstep(0.95, 0.12, r) * smoothstep(0.04, 0.24, r);
        col += vec3(0.035, 0.125, 0.185) * rays * ray_mask * 0.55;

        // Parallax cosmic starfield + rising Aether motes (orbit shifts sky naturally)
        vec2 par = vec2(yaw * 0.14, pitch * 0.10);
        vec2 aspect_uv = vec2(v_uv.x * 1.77, v_uv.y);
        float s1 = star_layer(aspect_uv + par * 0.65, 14.0, t);
        float s2 = star_layer(aspect_uv + par * 1.15 + vec2(0.0, t * 0.012), 26.0, t * 1.3);
        float s3 = star_layer(aspect_uv + par * 1.65 + vec2(3.1, t * 0.024), 42.0, t * 0.9);
        col += vec3(0.45, 0.88, 1.00) * s1 * 0.55
             + vec3(0.75, 0.92, 1.00) * s2 * 0.42
             + vec3(0.62, 0.78, 1.00) * s3 * 0.28;

        // Subtle nebula whisper
        float neb = fbm(aspect_uv * 2.6 + par * 1.4 + vec2(t * 0.015, -t * 0.008));
        col += vec3(0.024, 0.068, 0.125) * smoothstep(0.42, 0.82, neb) * exp(-r * r * 0.8);
    } else if (theme == 2) {
        // Theme 2: Alrest Cloud Sea Daylight (rich cerulean sky + luminous layered white-gold cloud sea)
        float h = clamp(v_uv.y + pitch * 0.16, 0.0, 1.0);
        vec3 zenith  = vec3(0.024, 0.095, 0.265);
        vec3 mid_sky = vec3(0.075, 0.245, 0.485);
        vec3 horizon = vec3(0.245, 0.475, 0.665);
        col = mix(zenith, mid_sky, smoothstep(0.0, 0.46, h));
        col = mix(col, horizon, smoothstep(0.40, 0.74, h));

        // Soft upper-right golden daylight glow (aligned with 3/4 key sun)
        vec2 sun_p = vec2(0.76 - sin(yaw) * 0.08, 0.22 + pitch * 0.12);
        float sun_d = length((v_uv - sun_p) * vec2(1.45, 1.0));
        col += vec3(0.42, 0.34, 0.20) * exp(-sun_d * sun_d * 3.8);
        col += vec3(0.22, 0.20, 0.14) * exp(-sun_d * 2.2) * 0.45;

        // High thin cirrus wisps in upper sky
        vec2 sky_uv = vec2(v_uv.x * 3.2 + yaw * 0.35 + t * 0.012, v_uv.y * 4.5);
        float cirrus = fbm(sky_uv);
        float cirrus_mask = smoothstep(0.56, 0.84, cirrus) * smoothstep(0.04, 0.25, h) * smoothstep(0.68, 0.34, h);
        col = mix(col, vec3(0.52, 0.66, 0.78), cirrus_mask * 0.42);

        // Lower billowy Cloud Sea waves (depth-layered mist + warm sunlit tops)
        float sea_base = 0.64 + 0.035 * sin(v_uv.x * 5.2 + yaw * 1.4) + 0.018 * sin(v_uv.x * 11.0 - yaw * 2.1);
        float cloud_n1 = fbm(vec2(v_uv.x * 4.2 + yaw * 0.55 + t * 0.018, (h - 0.55) * 6.5));
        float cloud_n2 = fbm(vec2(v_uv.x * 8.5 + yaw * 0.90 - t * 0.012, (h - 0.60) * 10.0));
        float sea_edge = sea_base - (cloud_n1 - 0.5) * 0.11;
        float in_sea = smoothstep(sea_edge - 0.04, sea_edge + 0.06, h);
        vec3 cloud_shadow = vec3(0.23, 0.36, 0.49);
        vec3 cloud_lit    = vec3(0.64, 0.70, 0.75);
        vec3 cloud_crest  = vec3(0.84, 0.80, 0.72);
        float crest = smoothstep(0.42, 0.78, cloud_n1 * 0.65 + cloud_n2 * 0.35);
        vec3 sea_col = mix(cloud_shadow, cloud_lit, smoothstep(0.95, 0.60, h) * 0.65 + crest * 0.35);
        sea_col = mix(sea_col, cloud_crest, crest * smoothstep(0.82, 0.62, h) * 0.55);
        col = mix(col, sea_col, in_sea * 0.92);

        // Gentle atmospheric corner vignette so UI controls remain effortlessly legible
        float vig = smoothstep(1.38, 0.48, length((v_uv - vec2(0.5)) * vec2(1.15, 1.20)));
        col *= mix(0.76, 1.0, vig);
    } else if (theme == 3) {
        // Theme 3: Obsidian Collector Lightbox (museum charcoal void + crisp overhead spotlight cone + subtle dark-gold floor)
        vec2 c = v_uv - vec2(0.50, 0.44);
        float r = length(c * vec2(1.22, 1.32));
        vec3 outer_col = vec3(0.004, 0.0045, 0.006);
        vec3 mid_col   = vec3(0.016, 0.017, 0.020);
        vec3 core_col  = vec3(0.044, 0.042, 0.040);
        col = mix(outer_col, mid_col, smoothstep(1.15, 0.30, r));
        col = mix(col, core_col, exp(-r * r * 2.4) * 0.82);

        // Architectural overhead museum spotlight cone
        float cone_w = mix(0.24, 0.62, clamp(v_uv.y, 0.0, 1.0));
        float cone = exp(-pow((v_uv.x - 0.50) / cone_w, 2.0) * 2.2) * smoothstep(0.95, 0.0, v_uv.y);
        col += vec3(0.048, 0.042, 0.032) * cone * 0.75;

        // Subtle warm champagne-gold horizon reflection near the floor shelf
        float shelf = exp(-pow((v_uv.y - 0.84) * 9.0, 2.0)) * exp(-pow((v_uv.x - 0.5) * 1.9, 2.0));
        col += vec3(0.026, 0.020, 0.011) * shelf;
    } else {
        // Theme 0 (Default): Aether Studio Cyclorama (exact approved 3B teal-slate look)
        vec2 d = (v_uv - vec2(0.50, 0.44)) * vec2(1.18, 1.32);
        float r = clamp(length(d), 0.0, 1.35);
        float spot = exp(-r * r * 1.85);

        vec3 outer_col = vec3(0.007, 0.015, 0.025);
        vec3 mid_col   = vec3(0.022, 0.050, 0.070);
        vec3 core_col  = vec3(0.058, 0.128, 0.162);

        col = mix(outer_col, mid_col, smoothstep(1.25, 0.35, r));
        col = mix(col, core_col, spot * 0.82);

        float top_glow = exp(-pow((v_uv.x - 0.5) * 1.9, 2.0)) * smoothstep(0.45, 0.0, v_uv.y);
        col += vec3(0.020, 0.038, 0.050) * top_glow;

        float floor_haze = smoothstep(0.62, 0.96, v_uv.y) * exp(-pow((v_uv.x - 0.5) * 1.8, 2.0));
        col += vec3(0.010, 0.024, 0.034) * floor_haze;
    }

    // Anti-banding dither in sRGB space
    vec3 srgb = linear_to_srgb(col);
    float dither = (fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453) - 0.5) / 255.0;
    o_color = vec4(clamp(srgb + dither, 0.0, 1.0), 1.0);
}
"""

STAGE_VERT_GLSL = r"""#version 450

layout(set = 0, binding = 0) uniform StudioUbo {
    mat4 view_proj;
    mat4 light_vp;
    vec4 cam_pos;
    vec4 key_dir;
    vec4 fill_dir;
    vec4 rim_dir;
    vec4 shadow_info;
    vec4 key_color;
    vec4 fill_color;
    vec4 rim_color;
    vec4 amb_ground;
    vec4 amb_sky;
    vec4 theme_info;
} u;

layout(push_constant) uniform StagePush {
    vec4 center_rad;    // xyz = world center on floor (cx, min_y, cz), w = stage radius
    vec4 shadow_params; // x = footprint_rx, y = footprint_rz, z = hover_glow, w = shadow_strength
    vec4 foot_offset;   // xy = live foot XZ offset from stage center, z = foot height, w = unused
} pc;

layout(location = 0) out vec2 v_local_xz;

void main() {
    vec2 quad[6] = vec2[](
        vec2(-1.0, -1.0), vec2( 1.0, -1.0), vec2( 1.0,  1.0),
        vec2(-1.0, -1.0), vec2( 1.0,  1.0), vec2(-1.0,  1.0)
    );
    vec2 q = quad[gl_VertexIndex % 6];
    v_local_xz = q;
    vec3 wp = vec3(
        pc.center_rad.x + q.x * pc.center_rad.w,
        pc.center_rad.y,
        pc.center_rad.z + q.y * pc.center_rad.w
    );
    gl_Position = u.view_proj * vec4(wp, 1.0);
}
"""

STAGE_FRAG_GLSL = r"""#version 450

layout(set = 0, binding = 0) uniform StudioUbo {
    mat4 view_proj;
    mat4 light_vp;
    vec4 cam_pos;
    vec4 key_dir;
    vec4 fill_dir;
    vec4 rim_dir;
    vec4 shadow_info;
    vec4 key_color;
    vec4 fill_color;
    vec4 rim_color;
    vec4 amb_ground;
    vec4 amb_sky;
    vec4 theme_info; // x=theme_id(0..3), y=time_sec, z=cam_yaw, w=cam_pitch
} u;

layout(location = 0) in vec2 v_local_xz;
layout(location = 0) out vec4 o_color;

layout(push_constant) uniform StagePush {
    vec4 center_rad;    // xyz = world center on floor, w = stage radius
    vec4 shadow_params; // x = footprint_rx, y = footprint_rz, z = hover_glow, w = shadow_strength
    vec4 foot_offset;   // xy = live foot XZ offset from stage center, z = foot height, w = unused
} pc;

vec3 linear_to_srgb(vec3 c) {
    c = clamp(c, 0.0, 1.0);
    vec3 lo = c * 12.92;
    vec3 hi = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;
    return vec3(c.r <= 0.0031308 ? lo.r : hi.r,
                c.g <= 0.0031308 ? lo.g : hi.g,
                c.b <= 0.0031308 ? lo.b : hi.b);
}

void main() {
    float r = length(v_local_xz);
    if (r > 1.0) {
        discard;
    }

    int theme = int(u.theme_info.x + 0.5);
    float t = u.theme_info.y;

    // Live elliptical contact / levitation shadow following character XZ displacement & jump height
    float jump_h = max(pc.foot_offset.z, 0.0);
    float h_scale = 1.0 + clamp(jump_h * 0.45, 0.0, 0.90);
    float h_fade = exp(-jump_h * 0.85);
    vec2 rel_world_xz = v_local_xz * pc.center_rad.w - pc.foot_offset.xy;
    vec2 foot = rel_world_xz / max(pc.shadow_params.xy * h_scale, vec2(0.16));
    float f2 = dot(foot, foot);
    float shadow = exp(-f2 * 1.45) * pc.shadow_params.w * h_fade;

    float disc_fade = smoothstep(1.0, 0.72, r);
    float inner_fill = smoothstep(0.92, 0.0, r);
    float hover_pool = exp(-r * r * 6.5) * pc.shadow_params.z;
    float ang = atan(v_local_xz.y, v_local_xz.x);

    vec3 base_col = vec3(0.0);
    float alpha = 0.0;
    vec3 ring_col = vec3(0.0);
    float ring_a = 0.0;

    if (theme == 1) {
        // Theme 1: Blade Resonance Magic Circle (luminous sapphire-cyan core-crystal glyph)
        base_col = mix(vec3(0.010, 0.028, 0.068), vec3(0.025, 0.095, 0.165), inner_fill);
        alpha = disc_fade * 0.46;
        base_col *= (1.0 - shadow * 0.82);
        alpha = clamp(alpha + shadow * 0.40, 0.0, 0.92);

        float d_outer = abs(r - 0.88);
        float d_ring2 = abs(r - 0.72);
        float d_inner = abs(r - 0.48);
        float rot_ticks = smoothstep(-0.10, 0.45, cos(ang * 16.0 + t * 0.28));
        float rot_arc   = smoothstep(0.15, 0.65, cos(ang * 4.0 - t * 0.18));

        // Core-crystal diamond motif in center
        vec2 dp = abs(v_local_xz);
        float diamond = abs(dp.x * 1.15 + dp.y * 0.85 - 0.42);
        float diamond_line = smoothstep(0.013, 0.002, diamond) * smoothstep(0.55, 0.35, r);

        float ro_c = smoothstep(0.014, 0.002, d_outer);
        float ro_g = exp(-d_outer * d_outer * 140.0);
        float r2_c = smoothstep(0.011, 0.002, d_ring2) * mix(0.28, 1.0, rot_ticks);
        float r2_g = exp(-d_ring2 * d_ring2 * 220.0);
        float ri_c = smoothstep(0.009, 0.002, d_inner) * mix(0.35, 1.0, rot_arc);

        vec3 aether_hi = vec3(0.34, 0.90, 1.00);
        vec3 aether_lo = vec3(0.22, 0.56, 0.98);
        ring_col = aether_hi * (ro_c * 1.25 + ro_g * 0.55 + diamond_line * 0.85 + hover_pool * 0.52)
                 + mix(aether_hi, aether_lo, 0.45) * (r2_c * 0.95 + r2_g * 0.32 + ri_c * 0.72);
        ring_a = clamp(ro_c * 0.90 + ro_g * 0.48 + r2_c * 0.72 + r2_g * 0.25
                     + ri_c * 0.58 + diamond_line * 0.68 + hover_pool * 0.34, 0.0, 0.94);
    } else if (theme == 2) {
        // Theme 2: Cloud Sea Daylight Platform (clean translucent alabaster-gold ring + crisp sky daylight shadow)
        base_col = mix(vec3(0.18, 0.26, 0.34), vec3(0.36, 0.44, 0.50), inner_fill);
        alpha = disc_fade * 0.24;
        base_col *= (1.0 - shadow * 0.76);
        alpha = clamp(alpha + shadow * 0.46, 0.0, 0.84);

        float d_outer = abs(r - 0.84);
        float d_inner = abs(r - 0.62);
        float ro_c = smoothstep(0.014, 0.002, d_outer);
        float ro_g = exp(-d_outer * d_outer * 220.0);
        float seg  = smoothstep(-0.15, 0.35, cos(ang * 12.0));
        float ri_c = smoothstep(0.009, 0.002, d_inner) * mix(0.30, 1.0, seg);

        vec3 warm_ivory = vec3(0.95, 0.92, 0.84);
        vec3 sun_gold   = vec3(0.96, 0.80, 0.42);
        ring_col = warm_ivory * (ro_c * 0.85 + ro_g * 0.28 + hover_pool * 0.35)
                 + sun_gold * (ri_c * 0.68);
        ring_a = clamp(ro_c * 0.68 + ro_g * 0.24 + ri_c * 0.52 + hover_pool * 0.22, 0.0, 0.82);
    } else if (theme == 3) {
        // Theme 3: Obsidian Collector Display Base (brushed dark slate turntable + fine champagne-gold bezel)
        float brush = 0.96 + 0.04 * sin(r * 160.0);
        base_col = mix(vec3(0.012, 0.013, 0.016), vec3(0.036, 0.038, 0.042), inner_fill) * brush;
        alpha = smoothstep(1.0, 0.88, r) * 0.84;
        base_col *= (1.0 - shadow * 0.88);
        alpha = clamp(alpha + shadow * 0.14, 0.0, 0.95);

        float d_bezel = abs(r - 0.88);
        float d_in    = abs(r - 0.83);
        float b_c = smoothstep(0.011, 0.002, d_bezel);
        float b_g = exp(-d_bezel * d_bezel * 260.0);
        float i_c = smoothstep(0.005, 0.001, d_in) * 0.45;
        vec3 champagne = vec3(0.88, 0.72, 0.42);
        ring_col = champagne * (b_c * 0.95 + b_g * 0.26 + i_c + hover_pool * 0.32);
        ring_a = clamp(b_c * 0.88 + b_g * 0.25 + i_c + hover_pool * 0.22, 0.0, 0.92);
    } else {
        // Theme 0 (Default): Aether Light-Ring Pedestal (exact approved 3B look)
        base_col = mix(vec3(0.014, 0.032, 0.048), vec3(0.032, 0.072, 0.095), inner_fill);
        alpha = disc_fade * 0.44;
        base_col *= (1.0 - shadow * 0.85);
        alpha = clamp(alpha + shadow * 0.44, 0.0, 0.92);

        float d_outer = abs(r - 0.84);
        float ring_outer_core = smoothstep(0.015, 0.002, d_outer);
        float ring_outer_glow = exp(-d_outer * d_outer * 180.0);

        float d_inner = abs(r - 0.62);
        float seg = smoothstep(-0.15, 0.35, cos(ang * 12.0));
        float ring_inner_core = smoothstep(0.010, 0.002, d_inner) * mix(0.35, 1.0, seg);
        float ring_inner_glow = exp(-d_inner * d_inner * 280.0);

        float d_mid = abs(r - 0.40);
        float ring_mid = smoothstep(0.007, 0.001, d_mid) * 0.32;

        vec3 cyan_glow = vec3(0.18, 0.78, 0.94);
        vec3 gold_glow = vec3(0.95, 0.76, 0.34);

        ring_col = cyan_glow * (ring_outer_core * 1.15 + ring_outer_glow * 0.45 + ring_mid + hover_pool * 0.42)
                 + mix(cyan_glow, gold_glow, 0.65) * (ring_inner_core * 0.85 + ring_inner_glow * 0.25);

        ring_a = clamp(ring_outer_core * 0.85 + ring_outer_glow * 0.42
                     + ring_inner_core * 0.65 + ring_inner_glow * 0.22 + ring_mid + hover_pool * 0.28, 0.0, 0.92);
    }

    vec3 final_col = base_col + ring_col * (1.0 - shadow * 0.50);
    float final_a = max(alpha, ring_a) * smoothstep(1.0, 0.93, r);
    if (final_a < 0.004) {
        discard;
    }
    o_color = vec4(linear_to_srgb(clamp(final_col, 0.0, 1.0)), final_a);
}
"""


def compile_glsl(glslc: Path, src: str, stage: str) -> list[int]:
    with tempfile.TemporaryDirectory() as td:
        in_p = Path(td) / f"shader.{stage}"
        out_p = Path(td) / f"shader.{stage}.spv"
        in_p.write_text(src, encoding="utf-8")
        subprocess.run([str(glslc), "-O", str(in_p), "-o", str(out_p)], check=True)
        raw = out_p.read_bytes()
        assert len(raw) % 4 == 0
        return [int.from_bytes(raw[i : i + 4], "little") for i in range(0, len(raw), 4)]


def fmt_array(name: str, words: list[int]) -> str:
    lines = [f"static constexpr uint32_t {name}[] = {{"]
    for i in range(0, len(words), 8):
        chunk = ", ".join(f"0x{w:08X}u" for w in words[i : i + 8])
        lines.append(f"    {chunk},")
    lines.append("};")
    return "\n".join(lines)


def main() -> None:
    glslc = Path(r"C:\VulkanSDK\1.4.363.0\Bin\glslc.exe")
    if not glslc.exists():
        import shutil
        found = shutil.which("glslc")
        if not found:
            sys.exit("glslc not found on PATH or VulkanSDK")
        glslc = Path(found)
    mesh_vert = compile_glsl(glslc, MESH_VERT_GLSL, "vert")
    mesh_frag = compile_glsl(glslc, MESH_FRAG_GLSL, "frag")
    shadow_vert = compile_glsl(glslc, SHADOW_VERT_GLSL, "vert")
    shadow_frag = compile_glsl(glslc, SHADOW_FRAG_GLSL, "frag")
    bg_vert = compile_glsl(glslc, BG_VERT_GLSL, "vert")
    bg_frag = compile_glsl(glslc, BG_FRAG_GLSL, "frag")
    stage_vert = compile_glsl(glslc, STAGE_VERT_GLSL, "vert")
    stage_frag = compile_glsl(glslc, STAGE_FRAG_GLSL, "frag")
    repo_root = Path(__file__).resolve().parents[2]
    out_path = repo_root / "xc2" / "src" / "studio" / "studio_shaders.inc"
    out_path.parent.mkdir(parents=True, exist_ok=True)
    header = (
        "// SPDX-License-Identifier: GPL-3.0-or-later\n"
        "// Auto-generated by tools/shader/gen_studio_shaders.py (glslc -O). Do not hand-edit.\n"
        "#pragma once\n"
        "#include <cstdint>\n\n"
        + fmt_array("kStudioMeshVertSpv", mesh_vert)
        + "\n\n"
        + fmt_array("kStudioMeshFragSpv", mesh_frag)
        + "\n\n"
        + fmt_array("kStudioShadowVertSpv", shadow_vert)
        + "\n\n"
        + fmt_array("kStudioShadowFragSpv", shadow_frag)
        + "\n\n"
        + fmt_array("kStudioBgVertSpv", bg_vert)
        + "\n\n"
        + fmt_array("kStudioBgFragSpv", bg_frag)
        + "\n\n"
        + fmt_array("kStudioStageVertSpv", stage_vert)
        + "\n\n"
        + fmt_array("kStudioStageFragSpv", stage_frag)
        + "\n"
    )
    out_path.write_text(header, encoding="utf-8")
    print(
        f"wrote {out_path} "
        f"(mesh={len(mesh_vert)*4}+{len(mesh_frag)*4} B, "
        f"shadow={len(shadow_vert)*4}+{len(shadow_frag)*4} B, "
        f"bg={len(bg_vert)*4}+{len(bg_frag)*4} B, "
        f"stage={len(stage_vert)*4}+{len(stage_frag)*4} B)"
    )


if __name__ == "__main__":
    main()
