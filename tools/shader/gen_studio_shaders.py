# SPDX-License-Identifier: GPL-3.0-or-later
"""Generates embedded SPIR-V headers for the Conduit Ontos Vulkan StudioViewport."""
from pathlib import Path
import subprocess
import sys
import tempfile

VERT_GLSL = r"""#version 450

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_norm;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in uvec4 a_bones;
layout(location = 4) in vec4 a_weights;

layout(set = 0, binding = 0) uniform StudioUbo {
    mat4 view_proj;
    vec4 cam_pos;
    vec4 key_dir;
    vec4 fill_dir;
    vec4 rim_dir;
} u;

layout(std430, set = 0, binding = 1) readonly buffer BoneBuf {
    mat4 mats[];
} b;

layout(push_constant) uniform Push {
    mat4 model_xform;
    vec4 mat_params;   // x=alpha_ref, y=has_normal, z=has_alpha_test, w=alpha_blend
    vec4 base_color;   // rgb=tint, a=encode_srgb (0=linear premul RGBA16F, 1=sRGB RGBA8)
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

FRAG_GLSL = r"""#version 450

layout(location = 0) in vec3 v_world_pos;
layout(location = 1) in vec3 v_world_norm;
layout(location = 2) in vec2 v_uv;

layout(set = 0, binding = 0) uniform StudioUbo {
    mat4 view_proj;
    vec4 cam_pos;
    vec4 key_dir;
    vec4 fill_dir;
    vec4 rim_dir;
} u;

layout(set = 0, binding = 2) uniform sampler2D u_albedo;
layout(set = 0, binding = 3) uniform sampler2D u_normal;

layout(push_constant) uniform Push {
    mat4 model_xform;
    vec4 mat_params;   // x=alpha_ref, y=has_normal, z=has_alpha_test, w=alpha_blend
    vec4 base_color;   // rgb=tint, a=encode_srgb
} pc;

layout(location = 0) out vec4 o_color;

vec3 srgb_to_linear(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

vec3 linear_to_srgb(vec3 c) {
    return pow(clamp(c, 0.0, 1.0), vec3(1.0 / 2.2));
}

vec3 perturb_normal(vec3 N, vec3 pos, vec2 uv) {
    vec2 nxy = texture(u_normal, uv).xy * 2.0 - 1.0;
    float nz = sqrt(max(0.001, 1.0 - dot(nxy, nxy)));
    // Match XC2 / codex341 normal strength (0.62, -0.62) for clean surface relief without harsh creases.
    vec3 mapN = normalize(vec3(nxy.x * 0.62, -nxy.y * 0.62, nz));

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

void main() {
    vec4 tex = texture(u_albedo, v_uv);
    if (pc.mat_params.z > 0.5) {
        float ref = (pc.mat_params.x >= 0.99) ? 0.45 : clamp(pc.mat_params.x, 0.35, 0.75);
        if (tex.a < ref) {
            discard;
        }
    }

    // Additive VFX / aura pass (e.g. Aegis Sword flames): emissive glow weighted by mask & luminance.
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
    vec3 N = normalize(v_world_norm);
    if (!gl_FrontFacing) {
        N = -N;
    }
    if (pc.mat_params.y > 0.5) {
        N = perturb_normal(N, v_world_pos, v_uv);
    }

    vec3 V = normalize(u.cam_pos.xyz - v_world_pos);
    vec3 L_key = normalize(u.key_dir.xyz);
    vec3 L_fill = normalize(u.fill_dir.xyz);
    vec3 L_rim = normalize(u.rim_dir.xyz);

    // Balanced studio 3-point lighting: keeps pale anime skin & bright hair rich without clipping to white.
    float hemi = clamp(N.y * 0.5 + 0.5, 0.0, 1.0);
    vec3 amb = mix(vec3(0.14, 0.16, 0.20), vec3(0.26, 0.29, 0.32), hemi);

    float ndl_key = dot(N, L_key);
    float diff_key = pow(clamp(ndl_key * 0.52 + 0.48, 0.0, 1.0), 1.25) * u.key_dir.w;
    vec3 H = normalize(L_key + V);
    float spec = pow(max(dot(N, H), 0.0), 32.0) * 0.14 * max(ndl_key, 0.0) * u.key_dir.w;

    float diff_fill = max(dot(N, L_fill), 0.0) * u.fill_dir.w;

    float fresnel = pow(1.0 - max(dot(N, V), 0.0), 3.2);
    float rim_gate = clamp(dot(N, L_rim) * 0.5 + 0.5, 0.0, 1.0);
    float rim = fresnel * rim_gate * u.rim_dir.w;

    vec3 lit = albedo * (amb + vec3(1.00, 0.96, 0.91) * diff_key + vec3(0.76, 0.88, 0.98) * diff_fill)
             + vec3(1.00, 0.97, 0.93) * spec
             + vec3(0.68, 0.88, 0.92) * rim;

    // Gentle Filmic/ACES shoulder so highlights compress smoothly while preserving skin/hair saturation.
    lit *= 0.92;
    lit = (lit * (2.51 * lit + 0.03)) / (lit * (2.43 * lit + 0.59) + 0.14);
    lit = clamp(lit, 0.0, 1.0);

    float alpha = (pc.mat_params.w > 0.5) ? clamp(tex.a, 0.0, 1.0) : 1.0;
    // Both ConduitRT ChamferTex (which applies srgb_eotf + premul) and RGBA8 portrait capture expect straight sRGB.
    o_color = vec4(linear_to_srgb(lit), alpha);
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
    vert = compile_glsl(glslc, VERT_GLSL, "vert")
    frag = compile_glsl(glslc, FRAG_GLSL, "frag")
    repo_root = Path(__file__).resolve().parents[2]
    out_path = repo_root / "xc2" / "src" / "studio" / "studio_shaders.inc"
    out_path.parent.mkdir(parents=True, exist_ok=True)
    header = (
        "// SPDX-License-Identifier: GPL-3.0-or-later\n"
        "// Auto-generated by tools/shader/gen_studio_shaders.py (glslc -O). Do not hand-edit.\n"
        "#pragma once\n"
        "#include <cstdint>\n\n"
        + fmt_array("kStudioMeshVertSpv", vert)
        + "\n\n"
        + fmt_array("kStudioMeshFragSpv", frag)
        + "\n"
    )
    out_path.write_text(header, encoding="utf-8")
    print(f"wrote {out_path} (vert={len(vert)*4} B, frag={len(frag)*4} B)")


if __name__ == "__main__":
    main()
