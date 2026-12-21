// Shared helpers for Stage 2B Phase B4 single-pass deferred PBR & Anime Toon takeover.

const float PI = 3.14159265359;
const float INV_PI = 0.31830988618;
const vec3 kLumaW = vec3(0.2126, 0.7152, 0.0722);

// Texture presence bits in dubo.flags.y
const uint kTexDep        = 1u << 0u;
const uint kTexSpecCol    = 1u << 1u;
const uint kTexHalfDepth  = 1u << 2u;
const uint kTexTssao      = 1u << 3u;
const uint kTexDiffGibl   = 1u << 4u;
const uint kTexSpecGibl   = 1u << 5u;
const uint kTexBrdfLut    = 1u << 6u;
const uint kTexShadowMask = 1u << 7u;
const uint kTexToonDark   = 1u << 8u;
const uint kTexToonBright = 1u << 9u;
const uint kTexToonClamp  = 1u << 10u;
const uint kTexLiveRt1    = 1u << 11u;

float safe_pow(float x, float p) {
    return (x > 1e-6) ? pow(x, p) : 0.0;
}

vec3 safe_pow3(vec3 v, float p) {
    return vec3(safe_pow(v.x, p), safe_pow(v.y, p), safe_pow(v.z, p));
}

float schlick5(float cos_theta) {
    float t = clamp(1.0 - cos_theta, 0.0, 1.0);
    float t2 = t * t;
    return t2 * t2 * t;
}

vec3 vs_to_ws_vec(vec3 v) {
    if (ubo.inv_v_row0.w < 0.5) return v;
    return vec3(dot(ubo.inv_v_row0.xyz, v),
                dot(ubo.inv_v_row1.xyz, v),
                dot(ubo.inv_v_row2.xyz, v));
}

vec3 vs_to_ws(vec3 v) {
    if (ubo.inv_v_row0.w < 0.5) return v;
    return normalize(vs_to_ws_vec(v));
}

vec3 ws_to_vs_vec(vec3 w) {
    if (ubo.inv_v_row0.w < 0.5) return w;
    return ubo.inv_v_row0.xyz * w.x + ubo.inv_v_row1.xyz * w.y + ubo.inv_v_row2.xyz * w.z;
}

vec3 ws_to_vs(vec3 w) {
    if (ubo.inv_v_row0.w < 0.5) return w;
    return normalize(ws_to_vs_vec(w));
}

// Native Monolith Soft GGX microfacet specular kernel (Kelemen/Smith-fast visibility, matches shd_lgt.wishp 1:1).
// Softly cap extreme sub-pixel spikes to prevent 1-px HDR fireflies on razor-thin silhouette bevels.
float native_ggx_core(float ndh, float ldh, float rough_sq) {
    float a = rough_sq;
    float a2 = a * a;
    float d_den = ndh * ndh * (a2 - 1.0) + 1.0;
    float D = a2 / max(PI * d_den * d_den, 1e-7);
    float V = 1.0 / (ldh * ldh * (1.0 - a) + a + 1e-5);
    return min(D * V * 0.25, 48.0);
}

// Depth-gated Tokuyoshi & Kaplanyan (2019) Geometric Specular Anti-Aliasing.
// Widens GGX roughness^4 strictly where 1-px G-Buffer normal curvature is high on the same surface
// (sharp metallic weapon bevels, brazier rims, architectural metal trim); flat polished metal is untouched.
float def_spec_aa_rough(float r, vec3 N_vs, float linear_z, vec2 uv) {
    if (r >= 0.55) return r;
    vec2 px = dubo.dims.zw;
    float z_tol = max(linear_z * 0.035, 0.03);
    vec2 uvx0 = clamp(uv - vec2(px.x, 0.0), vec2(0.0), vec2(1.0));
    vec2 uvx1 = clamp(uv + vec2(px.x, 0.0), vec2(0.0), vec2(1.0));
    vec2 uvy0 = clamp(uv - vec2(0.0, px.y), vec2(0.0), vec2(1.0));
    vec2 uvy1 = clamp(uv + vec2(0.0, px.y), vec2(0.0), vec2(1.0));

    vec4 d0 = textureLod(u_def_dep, uvx0, 0.0);
    vec4 d1 = textureLod(u_def_dep, uvx1, 0.0);
    vec4 d2 = textureLod(u_def_dep, uvy0, 0.0);
    vec4 d3 = textureLod(u_def_dep, uvy1, 0.0);
    float zx0 = d0.z * 8128.125 + d0.y * 31.875 + d0.x * 0.125;
    float zx1 = d1.z * 8128.125 + d1.y * 31.875 + d1.x * 0.125;
    float zy0 = d2.z * 8128.125 + d2.y * 31.875 + d2.x * 0.125;
    float zy1 = d3.z * 8128.125 + d3.y * 31.875 + d3.x * 0.125;

    bool vx0 = (zx0 > 1e-4 && abs(zx0 - linear_z) <= z_tol);
    bool vx1 = (zx1 > 1e-4 && abs(zx1 - linear_z) <= z_tol);
    bool vy0 = (zy0 > 1e-4 && abs(zy0 - linear_z) <= z_tol);
    bool vy1 = (zy1 > 1e-4 && abs(zy1 - linear_z) <= z_tol);

    vec3 nx0 = vx0 ? unpack_normal_rgba(textureLod(u_gbuf_nom, uvx0, 0.0), true, false) : N_vs;
    vec3 nx1 = vx1 ? unpack_normal_rgba(textureLod(u_gbuf_nom, uvx1, 0.0), true, false) : N_vs;
    vec3 ny0 = vy0 ? unpack_normal_rgba(textureLod(u_gbuf_nom, uvy0, 0.0), true, false) : N_vs;
    vec3 ny1 = vy1 ? unpack_normal_rgba(textureLod(u_gbuf_nom, uvy1, 0.0), true, false) : N_vs;

    vec3 dndx = (vx0 && vx1) ? (0.5 * (nx1 - nx0)) : (nx1 - nx0);
    vec3 dndy = (vy0 && vy1) ? (0.5 * (ny1 - ny0)) : (ny1 - ny0);
    vec3 rdx = (vx0 && vx1) ? (0.5 * (nx0 + nx1) - N_vs) : vec3(0.0);
    vec3 rdy = (vy0 && vy1) ? (0.5 * (ny0 + ny1) - N_vs) : vec3(0.0);
    float var_n = max(max(dot(dndx, dndx), dot(dndy, dndy)), max(dot(rdx, rdx), dot(rdy, rdy)));

    float a = r * r;
    float a2 = a * a;
    float kernel_a2 = min(0.5 * var_n, 0.18);
    float a2_aa = clamp(a2 + kernel_a2, a2, 1.0);
    return sqrt(sqrt(a2_aa));
}

// Native Walter 2007 GGX reflection & transmission helpers (Class 3 Core Crystal).
float native_c3_refl(float ndv_abs, float ndl, float ndh, float ldh, float a2) {
    float d_den = ndh * ndh * (a2 - 1.0) + 1.0;
    float D = a2 / max(PI * d_den * d_den, 1e-7);
    float gv = ndv_abs + sqrt(max(ndv_abs * (ndv_abs - ndv_abs * a2) + a2, 0.0));
    float gl = ndl + sqrt(max(ndl * (ndl - ndl * a2) + a2, 0.0));
    float F = 0.08 + 0.92 * schlick5(ldh);
    return min(ndl * F * D / max(gv * gl, 1e-6), 48.0);
}

float native_c3_trans(vec3 N, vec3 V_ray, vec3 L, float eta_inv, float trans_a2) {
    vec3 ht_raw = L - V_ray * eta_inv;
    float ht_len2 = dot(ht_raw, ht_raw);
    if (ht_len2 < 1e-8) return 0.0;
    vec3 Ht = ht_raw * inversesqrt(ht_len2);
    float ndl_neg = dot(-N, L);
    float ndv_ray = dot(N, V_ray);
    float ldh = dot(-Ht, L);
    float vdh = dot(V_ray, Ht);
    float ndh = clamp(dot(N, Ht), 0.0, 1.0);
    float denom_ht = vdh * eta_inv + ldh;
    float denom_ht2 = max(denom_ht * denom_ht, 1.0);

    float tan2_l = max(1.0 - ndl_neg * ndl_neg, 0.0) / (ndl_neg * ndl_neg + 1e-5);
    float tan2_v = max(1.0 - ndv_ray * ndv_ray, 0.0) / (ndv_ray * ndv_ray + 1e-5);
    float g1_l = ((ldh * ndl_neg) > 0.0) ? (2.0 / (1.0 + sqrt(1.0 + (trans_a2 * tan2_l) * (trans_a2 * tan2_l)))) : 0.0;
    float g1_v = ((vdh * ndv_ray) > 0.0) ? (2.0 / (1.0 + sqrt(1.0 + (trans_a2 * tan2_v) * (trans_a2 * tan2_v)))) : 0.0;
    float G = g1_l * g1_v;

    float d_den = ndh * ndh * (trans_a2 - 1.0) + 1.0;
    float D = trans_a2 / max(PI * d_den * d_den, 1e-7);
    float abs_lv = abs(ldh) * abs(vdh);
    float term = G * ((1.0 / denom_ht2) * (1.0 / (abs(ndl_neg) * abs(ndv_ray) + 1e-4)) * (G * abs_lv * abs_lv)) * D;
    float one_minus_F = 0.92 * (1.0 - schlick5(clamp(ldh, 0.0, 1.0)));
    return term * one_minus_F * clamp(ndl_neg, 0.0, 1.0);
}

uint unpack_s2(uint idx) {
    if (idx >= 76800u) return 0u;
    uint w = cl.s2[idx >> 2u];
    return (w >> ((idx & 3u) << 3u)) & 0xFFu;
}

uint unpack_sub_s2(uint idx) {
    if (idx >= 76800u) return 0u;
    uint w = subcl.s2[idx >> 2u];
    return (w >> ((idx & 3u) << 3u)) & 0xFFu;
}

uint compute_cluster_idx(vec2 uv, float linear_z, uint tiles_x, uint tiles_y, uint slices_z,
                         float logz_bias, float logz_scale, float max_slice) {
    if (tiles_x == 0u || tiles_y == 0u || slices_z == 0u) return 0u;
    uint tx = min(uint(max(uv.x * float(tiles_x), 0.0)), tiles_x - 1u);
    uint ty_raw = min(uint(max(uv.y * float(tiles_y), 0.0)), tiles_y - 1u);
    uint ty = (tiles_y - 1u) - ty_raw;
    float zf = (log2(max(linear_z, 1e-4)) * 0.69314718 + logz_bias) * logz_scale + 1.0;
    uint tz = uint(max(trunc(min(max_slice, max(0.0, zf))), 0.0));
    tz = min(tz, slices_z - 1u);
    return min(slices_z * (tx * tiles_y + ty) + tz, 3839u);
}

vec3 apply_native_fog(vec3 rgb, vec3 V_ray, float linear_z) {
    float up_d = clamp(1.0 - abs(dot(V_ray, dubo.c3[22].xyz)), 0.0, 1.0);
    float hor_p = safe_pow(up_d, dubo.c3[25].w);
    float hor_f = mix(hor_p, up_d * 0.95, clamp(hor_p * 5.0 - 4.0, 0.0, 1.0));
    float sun_f = safe_pow(clamp(dot(V_ray, dubo.c3[23].xyz), 0.0, 1.0), dubo.c3[26].w);
    float fog_d = max(0.0, (linear_z - dubo.c3[27].x) * dubo.c3[27].y);
    float fog_a = min(safe_pow(fog_d, dubo.c3[27].z), 1.0) * dubo.c3[27].w;
    vec3 fog_col = dubo.c3[24].rgb + hor_f * dubo.c3[25].rgb + sun_f * dubo.c3[26].rgb;
    return mix(rgb, fog_col, clamp(fog_a, 0.0, 1.0));
}

float eval_subtract_dark_mul(vec2 uv, vec3 view_pos, float linear_z) {
    if (dubo.flags.z == 0u) return 1.0;
    uint tx = subcl.s0[4], ty = subcl.s0[5], tz = subcl.s0[6];
    if (tx == 0u || ty == 0u || tz == 0u) return 1.0;
    uint cidx = compute_cluster_idx(uv, linear_z, tx, ty, tz,
                                    uintBitsToFloat(subcl.s0[8]),
                                    uintBitsToFloat(subcl.s0[9]),
                                    uintBitsToFloat(subcl.s0[10]));
    uvec2 hdr = subcl.s1[cidx];
    uint base_off = hdr.x;
    uint pt_cnt = min(hdr.y & 0xFFFFu, 256u);
    uint spt_cnt = min(hdr.y >> 16u, 256u);
    float dark_sum = 0.0;
    for (uint i = 0u; i < pt_cnt; ++i) {
        uint li = unpack_sub_s2(base_off + i);
        PointLight pl = subcl.pt[li];
        vec3 to_l = pl.pos_rad.xyz - view_pos;
        float dist = length(to_l);
        float inner = pl.col_inner.w;
        float t = clamp(max(0.0, dist - inner) / (pl.pos_rad.w - inner + 1e-5), 0.0, 1.0);
        float att = 1.0 - safe_pow(t, pl.att_params.w);
        if (att > 0.0) {
            dark_sum += att * (1.0 - pl.col_inner.x);
        }
    }
    uint spt_base = base_off + pt_cnt;
    for (uint i = 0u; i < spt_cnt; ++i) {
        uint li = unpack_sub_s2(spt_base + i);
        SpotLight sl = subcl.spt[li];
        vec3 to_l = sl.pos_rad.xyz - view_pos;
        float dist2 = dot(to_l, to_l);
        float dist = sqrt(dist2);
        float inner = sl.col_inner.w;
        float t = clamp(max(0.0, dist - inner) / (sl.pos_rad.w - inner + 1e-5), 0.0, 1.0);
        float att = 1.0 - safe_pow(t, sl.cone_params.w);
        if (att > 0.0 && dist2 > 1e-8) {
            vec3 L = to_l * inversesqrt(dist2);
            float cone = clamp((dot(L, sl.dir_invrad.xyz) - sl.cone_params.x) * sl.cone_params.y, 0.0, 1.0);
            dark_sum += (att * cone * cone) * (1.0 - sl.col_inner.x);
        }
    }
    return clamp(1.0 - dark_sum, 0.0, 1.0);
}

void def_bilateral_sample(vec2 uv, float center_z, vec3 center_N, out vec4 out_gi, out vec4 out_ssr) {
    vec2 half_texel = ubo.dims.zw * 2.0;
    float gi_w_sum = 0.0;
    float ssr_w_sum = 0.0;
    vec4 gi_sum = vec4(0.0);
    vec4 ssr_sum = vec4(0.0);
    float z_scale = 1.0 / max(center_z * 0.05, 0.05);
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            vec2 suv = clamp(uv + vec2(float(dx), float(dy)) * half_texel, vec2(0.0), vec2(1.0));
            float sz = textureLod(u_lin_depth, suv, 0.0).r;
            float dz = abs(sz - center_z) * z_scale;
            float w = exp(-dz * dz) * ((dx == 0 && dy == 0) ? 1.5 : 1.0);
            vec3 sample_N = unpack_normal_rgba(textureLod(u_gbuf_nom, suv, 0.0), sz > 0.01 && sz <= 2000.0, false);
            float w_n = pow(max(dot(center_N, sample_N), 0.0), 4.0);
            float w_ssr = w * ((dx == 0 && dy == 0) ? 1.0 : w_n);
            gi_sum += textureLod(u_gi_hist, suv, 0.0) * w;
            gi_w_sum += w;
            ssr_sum += textureLod(u_ssr_hist, suv, 0.0) * w_ssr;
            ssr_w_sum += w_ssr;
        }
    }
    out_gi = gi_sum / max(gi_w_sum, 1e-5);
    out_ssr = ssr_sum / max(ssr_w_sum, 1e-5);
}

vec2 def_sample_contact_shadow(vec2 uv, float center_z, vec3 center_N, bool full_res) {
    if (center_z <= 0.01 || center_z > 1500.0) return vec2(1.0);
    vec2 step_uv = full_res ? ubo.dims.zw : (ubo.dims.zw * 2.0);
    float z_scale = 1.0 / max(center_z * 0.018, 0.025);
    float w_sum = 0.0;
    vec2 cs_sum = vec2(0.0);
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            vec2 suv = clamp(uv + vec2(float(dx), float(dy)) * step_uv, vec2(0.0), vec2(1.0));
            float sz = textureLod(u_lin_depth, suv, 0.0).r;
            vec3 sample_N = unpack_normal_rgba(textureLod(u_gbuf_nom, suv, 0.0), sz > 0.01 && sz <= 2000.0, false);
            float dz = abs(sz - center_z) * z_scale;
            float w_sp = (dx == 0 && dy == 0) ? 1.5 : ((dx == 0 || dy == 0) ? 1.0 : 0.7);
            float w_z = exp(-dz * dz);
            float w_n = pow(max(dot(center_N, sample_N), 0.0), 8.0);
            float w = w_sp * w_z * w_n;
            cs_sum += textureLod(u_shadow_raw, suv, 0.0).rg * w;
            w_sum += w;
        }
    }
    return cs_sum / max(w_sum, 1e-5);
}

void probe_write_stages(ivec2 p, float y_base, float y_detail, float y_occ_gi,
                        float y_spec_pt, float y_stylized, float y_vol,
                        float ao_val, float wet_val, vec3 n_vs, float valid_flag) {
    if (ubo.cfg3.z >= 0.0 && p.x == int(ubo.cfg3.z + 0.5) && p.y == int(ubo.cfg3.w + 0.5)) {
        probe_out.data[8]  = vec4(y_base, y_detail, y_occ_gi, y_spec_pt);
        probe_out.data[9]  = vec4(y_stylized, y_vol, ao_val, wet_val);
        probe_out.data[10] = vec4(n_vs, valid_flag);
    }
}
