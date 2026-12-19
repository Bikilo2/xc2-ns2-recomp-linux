vec3 uv_to_view(vec2 uv, float dist) {
    vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return vec3((ndc.x - ubo.proj_xy.z) * dist * ubo.proj_xy.x,
                (ndc.y - ubo.proj_xy.w) * dist * ubo.proj_xy.y,
                -dist);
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

vec3 unpack_normal(vec2 g) {
    float nx = g.x * 2.0 - 1.0;
    float ny = g.y * 2.0 - 1.0;
    float nz = sqrt(max(1.0 - nx * nx - ny * ny, 0.0));
    return normalize(vec3(nx, ny, nz));
}

void bilateral_sample(vec2 uv, float center_z, out vec4 out_gi, out vec4 out_ssr) {
    vec2 half_texel = ubo.dims.zw * 2.0;
    float w_sum = 0.0;
    vec4 gi_sum = vec4(0.0);
    vec4 ssr_sum = vec4(0.0);
    float z_scale = 1.0 / max(center_z * 0.05, 0.05);

    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            vec2 suv = clamp(uv + vec2(float(dx), float(dy)) * half_texel, vec2(0.0), vec2(1.0));
            float sz = textureLod(u_lin_depth, suv, 0.0).r;
            float dz = abs(sz - center_z) * z_scale;
            float w = exp(-dz * dz) * ((dx == 0 && dy == 0) ? 1.5 : 1.0);
            gi_sum += textureLod(u_gi_hist, suv, 0.0) * w;
            ssr_sum += textureLod(u_ssr_hist, suv, 0.0) * w;
            w_sum += w;
        }
    }
    float inv_w = 1.0 / max(w_sum, 1e-5);
    out_gi = gi_sum * inv_w;
    out_ssr = ssr_sum * inv_w;
}

float sample_contact_shadow(vec2 uv, float center_z, vec3 center_N, bool full_res) {
    if (center_z <= 0.01 || center_z > 1500.0) return 1.0;
    vec2 step_uv = full_res ? ubo.dims.zw : (ubo.dims.zw * 2.0);
    float z_scale = 1.0 / max(center_z * 0.018, 0.025);
    float w_sum = 0.0;
    float cs_sum = 0.0;

    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            vec2 suv = clamp(uv + vec2(float(dx), float(dy)) * step_uv, vec2(0.0), vec2(1.0));
            float sz = textureLod(u_lin_depth, suv, 0.0).r;
            vec3 sample_N = unpack_normal(textureLod(u_gbuf_nom, suv, 0.0).rg);
            float dz = abs(sz - center_z) * z_scale;
            float w_sp = (dx == 0 && dy == 0) ? 1.5 : ((dx == 0 || dy == 0) ? 1.0 : 0.7);
            float w_z = exp(-dz * dz);
            float w_n = pow(max(dot(center_N, sample_N), 0.0), 8.0);
            float w = w_sp * w_z * w_n;
            cs_sum += textureLod(u_shadow_raw, suv, 0.0).r * w;
            w_sum += w;
        }
    }
    return cs_sum / max(w_sum, 1e-5);
}

vec3 hdr_debug_map(vec3 c) {
    vec3 v = max(c, vec3(0.0));
    return (v / (vec3(1.0) + v)) * 0.55;
}

bool draw_light_swatches(ivec2 p, vec3 sun_dir_ws, float sun_w, out vec3 sw_out) {
    sw_out = vec3(0.0);
    if (p.y < 16 || p.y >= 52 || p.x < 16) return false;
    int n_pts = clamp(int(ubo.engine_char_dir.w + 0.5), 0, 8);
    int total_slots = 3 + n_pts;
    int rel_x = p.x - 16;
    int slot = rel_x / 36;
    if (slot >= total_slots || (rel_x % 36) >= 32) return false;
    if (slot == 0) sw_out = sun_dir_ws * 0.5 + 0.5;
    else if (slot == 1) sw_out = mix(vec3(0.20, 0.02, 0.02), ubo.engine_sun_col.rgb * ubo.engine_sun_col.a, sun_w);
    else if (slot == 2) sw_out = ubo.engine_amb_col.rgb;
    else sw_out = ubo.pt_col_int[slot - 3].rgb;
    return true;
}

vec3 csm_proj_vs(vec4 m[4], vec3 view_pos) {
    return (m[0] * view_pos.x + m[1] * view_pos.y + m[2] * view_pos.z + m[3]).xyz;
}

float sample_csm_3d(vec3 view_pos, out int cascade_idx, out vec3 dbg_uvz) {
    cascade_idx = -1;
    dbg_uvz = vec3(0.0);
    if (ubo.csm_dist.w < 0.5) return 1.0;

    vec3 p0 = csm_proj_vs(ubo.csm_m0, view_pos);
    if (all(greaterThanEqual(p0.xy, vec2(0.002))) && all(lessThanEqual(p0.xy, vec2(0.998))) &&
        p0.z >= 0.0 && p0.z <= 1.0) {
        cascade_idx = 0;
        dbg_uvz = p0;
        float sd = textureLod(u_csm0, p0.xy, 0.0).r;
        return (sd >= 0.9999 || (p0.z - ubo.csm_bias.x) <= sd) ? 1.0 : 0.0;
    }

    vec3 p1 = csm_proj_vs(ubo.csm_m1, view_pos);
    if (all(greaterThanEqual(p1.xy, vec2(0.002))) && all(lessThanEqual(p1.xy, vec2(0.998))) &&
        p1.z >= 0.0 && p1.z <= 1.0) {
        cascade_idx = 1;
        dbg_uvz = p1;
        float sd = textureLod(u_csm1, p1.xy, 0.0).r;
        return (sd >= 0.9999 || (p1.z - ubo.csm_bias.y) <= sd) ? 1.0 : 0.0;
    }

    vec3 p2 = csm_proj_vs(ubo.csm_m2, view_pos);
    if (all(greaterThanEqual(p2.xy, vec2(0.002))) && all(lessThanEqual(p2.xy, vec2(0.998))) &&
        p2.z >= 0.0 && p2.z <= 1.0) {
        cascade_idx = 2;
        dbg_uvz = p2;
        float sd = textureLod(u_csm2, p2.xy, 0.0).r;
        return (sd >= 0.9999 || (p2.z - ubo.csm_bias.z) <= sd) ? 1.0 : 0.0;
    }

    return 1.0;
}

vec4 sample_froxel(vec2 uv, float dist) {
    float z_near = 0.5;
    float z_far = 260.0;
    float fz = log(clamp(dist, z_near, z_far) / z_near) / log(z_far / z_near);
    return textureLod(u_froxel_acc, vec3(uv, clamp(fz, 0.0, 1.0)), 0.0);
}
