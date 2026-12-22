# SPDX-License-Identifier: GPL-3.0-or-later
# Compiles the ConduitRT player-UI shaders (Linear Premultiplied text, analytic Uber-SDF, and
# exact linear SDR/HDR10/scRGB compositor) with glslc, validates every module with spirv-val,
# and writes src/gfx/extras/conduit_ui_shaders.inc (committed uint32 arrays).
# Run: python -I scripts/gen_conduit_ui_shaders.py [--check]
import os, struct, subprocess, sys, tempfile

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
glslc = r"C:\VulkanSDK\1.4.363.0\Bin\glslc.exe"
spirv_val = r"C:\VulkanSDK\1.4.363.0\Bin\spirv-val.exe"
out_path = os.path.join(root, "src", "gfx", "extras", "conduit_ui_shaders.inc")

COLOR_HELPERS = r"""
vec3 srgb_eotf(vec3 x) {
    x = clamp(x, 0.0, 1.0);
    vec3 lo = x / 12.92;
    vec3 hi = pow((x + 0.055) / 1.055, vec3(2.4));
    return vec3(x.r <= 0.04045 ? lo.r : hi.r,
                x.g <= 0.04045 ? lo.g : hi.g,
                x.b <= 0.04045 ? lo.b : hi.b);
}

vec3 srgb_oetf(vec3 x) {
    x = clamp(x, 0.0, 1.0);
    vec3 lo = x * 12.92;
    vec3 hi = 1.055 * pow(x, vec3(1.0 / 2.4)) - 0.055;
    return vec3(x.r <= 0.0031308 ? lo.r : hi.r,
                x.g <= 0.0031308 ? lo.g : hi.g,
                x.b <= 0.0031308 ? lo.b : hi.b);
}

vec4 unpack_rgba_srgb(uint c) {
    // 0xRRGGBBAA big-endian color convention used across HudCanvas/ConduitRT.
    return vec4(
        float((c >> 24) & 0xFFu) / 255.0,
        float((c >> 16) & 0xFFu) / 255.0,
        float((c >>  8) & 0xFFu) / 255.0,
        float((c      ) & 0xFFu) / 255.0
    );
}
"""

# 1) Linear Premultiplied ImGui text & icon batch shaders (matches ImDrawVert layout: pos, uv, col).
CONDUIT_TEXT_VERT = r"""#version 450
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_col;   // VK_FORMAT_R8G8B8A8_UNORM (sRGB encoded RGB + linear alpha)

layout(push_constant) uniform PushConstants {
    vec2 u_scale;
    vec2 u_translate;
    uvec4 u_meta;   // x: bit0 = 1 if u_tex is UNORM sRGB color image (decode RGB), 0 = font alpha atlas
} pc;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_col;

void main() {
    v_uv = a_uv;
    v_col = a_col;
    gl_Position = vec4(a_pos * pc.u_scale + pc.u_translate, 0.0, 1.0);
}
"""

CONDUIT_TEXT_FRAG = "#version 450\n" + COLOR_HELPERS + r"""
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_col;
layout(location = 0) out vec4 o_color;

layout(set = 0, binding = 0) uniform texture2D u_tex;
layout(set = 1, binding = 0) uniform sampler   u_samp;

layout(push_constant) uniform PushConstants {
    vec2 u_scale;
    vec2 u_translate;
    uvec4 u_meta;
} pc;

void main() {
    vec4 tex = texture(sampler2D(u_tex, u_samp), v_uv);
    vec3 col_lin = srgb_eotf(v_col.rgb);
    if ((pc.u_meta.x & 1u) != 0u) {
        col_lin *= srgb_eotf(tex.rgb);
    } else {
        col_lin *= tex.rgb;
    }
    float a = clamp(v_col.a * tex.a, 0.0, 1.0);
    o_color = vec4(col_lin * a, a);
}
"""

# 2) Analytic Uber-SDF quad shaders (6-vertex instanceless draw, 96-byte push constants).
CONDUIT_SDF_VERT = r"""#version 450
layout(push_constant) uniform SdfPush {
    vec4 rect;      // x, y, w, h in pixels
    vec4 inv_vp;    // 2/vp_w, 2/vp_h, bevel_px, border_px
    vec4 style;     // glow_softness_px, focus_t, alpha, radius_px
    uvec4 colors;   // fill_rgba0, fill_rgba1, border_rgba, glow_rgba (0xRRGGBBAA)
    vec4 uv;        // u0, v0, u1, v1
    uvec4 meta;     // x: mode (0=chamfer, 1=round, 2=diamond_tex, 3=chamfer_tex), y: flags
} pc;

layout(location = 0) out vec2 v_local;   // pixel coords relative to rect center
layout(location = 1) out vec2 v_uv;      // [0,1]^2 inside rect (may extend slightly for outer glow)

void main() {
    const vec2 corners[6] = vec2[6](
        vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0),
        vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0)
    );
    vec2 c = corners[gl_VertexIndex];
    float pad = max(pc.style.x, 2.0);
    vec2 p0 = pc.rect.xy - vec2(pad);
    vec2 sz = pc.rect.zw + vec2(pad * 2.0);
    vec2 pos = p0 + c * sz;
    vec2 center = pc.rect.xy + pc.rect.zw * 0.5;
    v_local = pos - center;
    v_uv = (pos - pc.rect.xy) / max(pc.rect.zw, vec2(1.0));
    gl_Position = vec4(pos * pc.inv_vp.xy - vec2(1.0), 0.0, 1.0);
}
"""

CONDUIT_SDF_FRAG = "#version 450\n" + COLOR_HELPERS + r"""
layout(location = 0) in vec2 v_local;
layout(location = 1) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 0, binding = 0) uniform texture2D u_tex;
layout(set = 1, binding = 0) uniform sampler   u_samp;

layout(push_constant) uniform SdfPush {
    vec4 rect;
    vec4 inv_vp;
    vec4 style;
    uvec4 colors;
    vec4 uv;
    uvec4 meta;
} pc;

float sd_round_box(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + vec2(r);
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

float sd_chamfer_box(vec2 p, vec2 b, float ch) {
    vec2 q = abs(p) - b;
    float d_box = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0);
    float d_diag = (abs(p.x) + abs(p.y) - (b.x + b.y - ch)) * 0.70710678;
    return max(d_box, d_diag);
}

float sd_diamond(vec2 p, vec2 b) {
    // 45-degree diamond inscribed in [-b.x, b.x] x [-b.y, b.y]
    vec2 n = abs(p) / max(b, vec2(1.0));
    float scale = min(b.x, b.y) * 0.70710678;
    return (n.x + n.y - 1.0) * scale;
}

void main() {
    vec2 half_sz = pc.rect.zw * 0.5;
    uint mode = pc.meta.x;
    float d = 0.0;
    if (mode == 1u) {
        d = sd_round_box(v_local, half_sz, min(pc.style.w, min(half_sz.x, half_sz.y)));
    } else if (mode == 2u) {
        d = sd_diamond(v_local, half_sz);
    } else {
        float ch = min(pc.inv_vp.z, min(half_sz.x, half_sz.y) * 0.85);
        d = sd_chamfer_box(v_local, half_sz, ch);
    }

    float aa = max(fwidth(d), 0.75);
    float fill_cov = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, d);

    vec4 c0 = unpack_rgba_srgb(pc.colors.x);
    vec4 c1 = unpack_rgba_srgb(pc.colors.y);
    vec4 cb = unpack_rgba_srgb(pc.colors.z);
    vec4 cg = unpack_rgba_srgb(pc.colors.w);

    float grad_t = clamp(v_uv.y * 0.75 + v_uv.x * 0.25, 0.0, 1.0);
    vec3 fill_lin = mix(srgb_eotf(c0.rgb), srgb_eotf(c1.rgb), grad_t);
    float fill_a = mix(c0.a, c1.a, grad_t);

    if (mode == 2u || mode == 3u) {
        // Inset UV slightly inside atlas cell to avoid cross-cell bleed under linear filtering.
        vec2 suv = mix(pc.uv.xy, pc.uv.zw, clamp(v_uv, 0.0, 1.0));
        vec4 t = texture(sampler2D(u_tex, u_samp), suv);
        fill_lin = srgb_eotf(t.rgb) * fill_lin;
        fill_a *= t.a;
    }

    // Subtle diagonal focus sweep shimmer driven by focus_t in [0,1].
    if (pc.style.y > 0.001 && fill_cov > 0.0) {
        float sweep = (v_uv.x * 0.7 + v_uv.y * 0.3) - (pc.style.y * 1.4 - 0.2);
        float band = exp(-sweep * sweep * 28.0) * pc.style.y * 0.28;
        fill_lin += srgb_eotf(cb.rgb) * band;
    }

    vec4 accum = vec4(fill_lin * (fill_a * fill_cov), fill_a * fill_cov);

    // Crisp analytic border band along the inner edge [-border_px, 0].
    float bw = pc.inv_vp.w;
    if (bw > 0.05 && cb.a > 0.001) {
        float outer_m = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, d);
        float inner_m = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, d + bw);
        float border_cov = clamp(outer_m - inner_m, 0.0, 1.0);
        float ba = cb.a * border_cov;
        vec3 b_lin = srgb_eotf(cb.rgb);
        // Premultiplied "over": border over fill
        accum = vec4(b_lin * ba + accum.rgb * (1.0 - ba), ba + accum.a * (1.0 - ba));
    }

    // Soft outer glow (outside d > 0).
    float glow_r = pc.style.x;
    if (glow_r > 0.5 && cg.a > 0.001 && d > -aa) {
        float g = exp(-max(d, 0.0) * (2.6 / glow_r)) * smoothstep(-aa, aa, d);
        float ga = cg.a * g;
        vec3 g_lin = srgb_eotf(cg.rgb);
        // Premultiplied "under": glow behind accum
        accum = vec4(accum.rgb + g_lin * ga * (1.0 - accum.a), accum.a + ga * (1.0 - accum.a));
    }

    accum *= clamp(pc.style.z, 0.0, 1.0);
    o_color = accum;
}
"""

# 3) Exact linear compositor for RGBA16F Linear Rec.709 Premultiplied canvases onto SDR / HDR10 / scRGB.
CONDUIT_COMP_VERT = r"""#version 450
layout(location = 0) out vec2 v_dst;
void main() {
    vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    v_dst = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
"""

CONDUIT_COMP_FRAG = "#version 450\n" + COLOR_HELPERS + r"""
layout(location = 0) in vec2 v_dst;
layout(location = 0) out vec4 o_color;

layout(set = 0, binding = 0) uniform sampler2D u_canvas;  // RGBA16F Linear Rec.709 Premultiplied
layout(set = 0, binding = 1) uniform sampler2D u_scene;   // Swapchain snapshot copy (used in SDR/HDR10 exact mode)

layout(push_constant) uniform CompPush {
    vec4 dest_rect;   // x0, y0, x1, y1 in normalized destination UV (supports 2D full or SBS half-screen)
    vec4 params;      // x: mode (0=scRGB_blend, 1=SDR_exact, 2=HDR10_exact), y: paper_white_nits, z: peak_nits, w: ui_white_scale
} pc;

const float PQ_M1 = 2610.0 / 16384.0;
const float PQ_M2 = 2523.0 / 4096.0 * 128.0;
const float PQ_C1 = 3424.0 / 4096.0;
const float PQ_C2 = 2413.0 / 4096.0 * 32.0;
const float PQ_C3 = 2392.0 / 4096.0 * 32.0;

vec3 pq_encode(vec3 nits) {
    vec3 y = clamp(nits / 10000.0, 0.0, 1.0);
    vec3 ym = pow(y, vec3(PQ_M1));
    return pow((vec3(PQ_C1) + PQ_C2 * ym) / (vec3(1.0) + PQ_C3 * ym), vec3(PQ_M2));
}

vec3 pq_decode(vec3 e) {
    e = clamp(e, 0.0, 1.0);
    vec3 ep = pow(e, vec3(1.0 / PQ_M2));
    vec3 num = max(ep - vec3(PQ_C1), vec3(0.0));
    vec3 den = max(vec3(PQ_C2) - PQ_C3 * ep, vec3(1e-6));
    return pow(num / den, vec3(1.0 / PQ_M1)) * 10000.0;
}

vec3 bt709_to_bt2020(vec3 c) {
    return vec3(
        dot(vec3(0.6274, 0.3293, 0.0433), c),
        dot(vec3(0.0691, 0.9195, 0.0114), c),
        dot(vec3(0.0164, 0.0880, 0.8956), c)
    );
}

void main() {
    int mode = int(pc.params.x + 0.5);
    vec2 rsz = max(pc.dest_rect.zw - pc.dest_rect.xy, vec2(1e-6));
    vec2 cuv = (v_dst - pc.dest_rect.xy) / rsz;
    bool inside = all(greaterThanEqual(cuv, vec2(0.0))) && all(lessThanEqual(cuv, vec2(1.0)));
    vec4 ui = inside ? texture(u_canvas, cuv) : vec4(0.0);
    float a = clamp(ui.a, 0.0, 1.0);
    float ui_scale = max(pc.params.w, 0.0);

    if (mode == 0) {
        // scRGB swapchain is already linear (1.0 = 80 nits): direct hardware ONE / ONE_MINUS_SRC_ALPHA blend is exact.
        vec3 scrgb_premul = ui.rgb * (pc.params.y * ui_scale / 80.0);
        o_color = vec4(scrgb_premul, a);
        return;
    }

    vec3 dst_raw = texture(u_scene, v_dst).rgb;
    if (a <= 1e-5) {
        o_color = vec4(dst_raw, 1.0);
        return;
    }

    if (mode == 2) {
        // HDR10 exact linear over in BT.2020 nits, single PQ encode.
        vec3 dst_nits = pq_decode(dst_raw);
        vec3 ui_nits = max(bt709_to_bt2020(ui.rgb), vec3(0.0)) * (pc.params.y * ui_scale);
        vec3 comp_nits = clamp(min(dst_nits * (1.0 - a) + ui_nits, vec3(pc.params.z)), 0.0, 10000.0);
        o_color = vec4(pq_encode(comp_nits), 1.0);
        return;
    }

    // Mode 1: SDR exact linear over in Rec.709, single sRGB encode.
    vec3 dst_lin = srgb_eotf(dst_raw);
    vec3 comp_lin = clamp(dst_lin * (1.0 - a) + ui.rgb * ui_scale, 0.0, 1.0);
    o_color = vec4(srgb_oetf(comp_lin), 1.0);
}
"""

SHADERS = [
    ("kConduitTextVert", "vert", CONDUIT_TEXT_VERT),
    ("kConduitTextFrag", "frag", CONDUIT_TEXT_FRAG),
    ("kConduitSdfVert",  "vert", CONDUIT_SDF_VERT),
    ("kConduitSdfFrag",  "frag", CONDUIT_SDF_FRAG),
    ("kConduitCompVert", "vert", CONDUIT_COMP_VERT),
    ("kConduitCompFrag", "frag", CONDUIT_COMP_FRAG),
]

def compile_one(name, stage, src):
    with tempfile.TemporaryDirectory() as td:
        in_f = os.path.join(td, f"{name}.{stage}")
        spv_f = os.path.join(td, f"{name}.spv")
        with open(in_f, "w", encoding="utf-8", newline="\n") as f:
            f.write(src)
        subprocess.run([glslc, f"-fshader-stage={stage}", "-O", "-o", spv_f, in_f], check=True)
        subprocess.run([spirv_val, "--target-env", "vulkan1.3", spv_f], check=True)
        with open(spv_f, "rb") as f:
            data = f.read()
        assert len(data) % 4 == 0
        return struct.unpack(f"<{len(data)//4}I", data)

def main():
    check_only = "--check" in sys.argv[1:]
    lines = [
        "// Generated by scripts/gen_conduit_ui_shaders.py -- do not edit by hand.",
        "// SPDX-License-Identifier: GPL-3.0-or-later",
        "#pragma once",
        "#include <cstdint>",
        "",
    ]
    for name, stage, src in SHADERS:
        words = compile_one(name, stage, src)
        lines.append(f"static const uint32_t {name}[{len(words)}] = {{")
        for i in range(0, len(words), 8):
            chunk = ", ".join(f"0x{w:08x}u" for w in words[i:i+8])
            lines.append(f"    {chunk},")
        lines.append("};")
        lines.append("")
    text = "\n".join(lines) + "\n"
    if check_only:
        if not os.path.exists(out_path):
            print(f"MISSING {out_path}", file=sys.stderr)
            return 1
        with open(out_path, "r", encoding="utf-8") as f:
            cur = f.read()
        if cur != text:
            print(f"STALE {out_path}: re-run python -I scripts/gen_conduit_ui_shaders.py", file=sys.stderr)
            return 1
        print(f"OK {out_path} ({len(SHADERS)} shaders verified)")
        return 0
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print(f"WROTE {out_path} ({len(SHADERS)} shaders)")
    return 0

if __name__ == "__main__":
    sys.exit(main())
