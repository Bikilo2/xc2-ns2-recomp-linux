float late_depth_to_z(float d) {
    float denom = d * ubo.late_depth.y + ubo.late_depth.z;
    if (abs(denom) <= 1e-7) return -1.0;
    return ubo.late_depth.x / denom;
}

// Enhance XC2 Cloud Sea surface (drawn by f55686deaf0d98a0 into u_late_depth) with
// multi-scale crest/trough volume relief and dual-lobe Henyey-Greenstein sun transmittance.
vec3 enhance_cloud_sea(vec3 base_col, vec2 uv, float visible_z, float opaque_z,
                       vec3 sun_dir_ws, vec3 zen, float sun_w) {
    if (ubo.gen2_world_cfg0.x <= 0.5) return base_col;
    float relief_str = clamp(ubo.gen2_world_cfg2.w, 0.0, 1.5);
    float trans_str  = clamp(ubo.gen2_world_cfg3.x, 0.0, 1.5);
    if (relief_str <= 0.005 && trans_str <= 0.005) return base_col;

    vec3 P_vs = uv_to_view(uv, visible_z);
    vec3 view_dir_ws = vs_to_ws(normalize(P_vs));

    // Reconstruct smooth 3D cloud-wave normal from u_late_depth with silhouette-safe one-sided pick
    vec2 px = ubo.dims.zw * 2.0;
    float zR = late_depth_to_z(textureLod(u_late_depth, clamp(uv + vec2(px.x, 0.0), vec2(0.0), vec2(1.0)), 0.0).r);
    float zL = late_depth_to_z(textureLod(u_late_depth, clamp(uv - vec2(px.x, 0.0), vec2(0.0), vec2(1.0)), 0.0).r);
    float zD = late_depth_to_z(textureLod(u_late_depth, clamp(uv + vec2(0.0, px.y), vec2(0.0), vec2(1.0)), 0.0).r);
    float zU = late_depth_to_z(textureLod(u_late_depth, clamp(uv - vec2(0.0, px.y), vec2(0.0), vec2(1.0)), 0.0).r);

    float dR = (zR > 0.05) ? abs(zR - visible_z) : 1e9;
    float dL = (zL > 0.05) ? abs(zL - visible_z) : 1e9;
    float dD = (zD > 0.05) ? abs(zD - visible_z) : 1e9;
    float dU = (zU > 0.05) ? abs(zU - visible_z) : 1e9;
    float z_tol = visible_z * 0.08 + 0.5;
    vec3 cloud_N = vec3(0.0, 1.0, 0.0);
    if (min(dR, dL) < z_tol && min(dD, dU) < z_tol) {
        vec3 dPdx = (dR <= dL)
            ? (uv_to_view(uv + vec2(px.x, 0.0), zR) - P_vs)
            : (P_vs - uv_to_view(uv - vec2(px.x, 0.0), zL));
        vec3 dPdy = (dD <= dU)
            ? (uv_to_view(uv + vec2(0.0, px.y), zD) - P_vs)
            : (P_vs - uv_to_view(uv - vec2(0.0, px.y), zU));
        vec3 n_vs = cross(dPdy, dPdx);
        float nlen = length(n_vs);
        if (nlen > 1e-5) {
            n_vs /= nlen;
            if (dot(n_vs, -P_vs) < 0.0) n_vs = -n_vs;
            vec3 n_ws = vs_to_ws(n_vs);
            float dist_fade = 1.0 - smoothstep(180.0, 1400.0, visible_z);
            cloud_N = normalize(mix(vec3(0.0, 1.0, 0.0), n_ws, dist_fade * 0.85));
        }
    }

    // Multi-scale local crest/trough relief from rendered cloud luminance
    vec3 luma_w = vec3(0.2126, 0.7152, 0.0722);
    float c_luma = dot(base_col, luma_w);
    vec2 t1 = ubo.dims.zw * 3.0;
    vec2 t2 = ubo.dims.zw * 9.0;
    float avg_near = 0.25 * (
        dot(textureLod(u_scene, clamp(uv + vec2( t1.x, 0.0), vec2(0.0), vec2(1.0)), 0.0).rgb, luma_w) +
        dot(textureLod(u_scene, clamp(uv - vec2( t1.x, 0.0), vec2(0.0), vec2(1.0)), 0.0).rgb, luma_w) +
        dot(textureLod(u_scene, clamp(uv + vec2(0.0,  t1.y), vec2(0.0), vec2(1.0)), 0.0).rgb, luma_w) +
        dot(textureLod(u_scene, clamp(uv - vec2(0.0,  t1.y), vec2(0.0), vec2(1.0)), 0.0).rgb, luma_w)
    );
    float avg_wide = 0.25 * (
        dot(textureLod(u_scene, clamp(uv + vec2( t2.x,  t2.y), vec2(0.0), vec2(1.0)), 0.0).rgb, luma_w) +
        dot(textureLod(u_scene, clamp(uv + vec2(-t2.x,  t2.y), vec2(0.0), vec2(1.0)), 0.0).rgb, luma_w) +
        dot(textureLod(u_scene, clamp(uv + vec2( t2.x, -t2.y), vec2(0.0), vec2(1.0)), 0.0).rgb, luma_w) +
        dot(textureLod(u_scene, clamp(uv + vec2(-t2.x, -t2.y), vec2(0.0), vec2(1.0)), 0.0).rgb, luma_w)
    );
    float local_avg = mix(avg_near, avg_wide, 0.55);
    float relief = clamp((c_luma - local_avg) / max(local_avg, 0.06), -0.45, 0.45);

    // Optical thickness proxy (thins smoothly near island/titan shorelines) & near-camera fade
    float thickness = (opaque_z > 0.01) ? clamp((opaque_z - visible_z) / 35.0, 0.0, 1.0) : 1.0;
    float near_fade = smoothstep(2.0, 18.0, visible_z);
    float mask = thickness * near_fade;

    // Directional volume relief: cool sky-tinted troughs vs sunlit crests
    float ndl = dot(cloud_N, sun_dir_ws);
    float wrap_lit = clamp((ndl + 0.45) / 1.45, 0.0, 1.0);
    float sun_elev = clamp(sun_dir_ws.y, -0.2, 1.0);
    float sunset_w = smoothstep(0.02, 0.35, 1.0 - abs(sun_elev - 0.14) * 3.0) * smoothstep(-0.05, 0.06, sun_elev);
    float day_w = smoothstep(-0.05, 0.18, sun_elev);
    vec3 sun_tint_day = mix(vec3(1.00, 0.96, 0.88), vec3(1.00, 0.62, 0.32), sunset_w * 0.78);
    vec3 moon_tint = vec3(0.55, 0.72, 1.00);
    vec3 light_tint = mix(moon_tint, sun_tint_day, day_w);

    vec3 zen_norm = zen / max(max(zen.r, max(zen.g, zen.b)), 0.05);
    vec3 sky_shadow = mix(zen_norm * 0.85, vec3(0.72, 0.82, 0.98), 0.50);
    float trough_w = clamp(-relief * 1.6 + (1.0 - wrap_lit) * 0.35, 0.0, 1.0);
    float crest_w  = clamp( relief * 1.8 + wrap_lit * 0.25, 0.0, 1.0);

    vec3 out_col = base_col;
    out_col *= mix(vec3(1.0), mix(vec3(0.84), sky_shadow * 0.92, 0.45), trough_w * relief_str * 0.42 * mask);
    out_col *= (1.0 + crest_w * (0.14 + 0.12 * day_w) * relief_str * mask);

    // Dual-lobe Henyey-Greenstein forward scattering + silver lining on translucent cloud ridges
    float cos_theta = dot(view_dir_ws, sun_dir_ws);
    float g1 = 0.48;
    float g2 = 0.82;
    float hg1 = (1.0 - g1 * g1) / (12.56637 * pow(max(1.0 + g1 * g1 - 2.0 * g1 * cos_theta, 0.04), 1.5));
    float hg2 = (1.0 - g2 * g2) / (12.56637 * pow(max(1.0 + g2 * g2 - 2.0 * g2 * cos_theta, 0.04), 1.5));
    float broad_scatter = clamp(hg1 * 0.65, 0.0, 1.2);
    float silver_lobe   = clamp(hg2 * 0.12, 0.0, 1.8);
    float edge_trans = clamp(0.45 + relief * 1.4 + (1.0 - thickness) * 0.35, 0.12, 1.35);
    float weather_atten = mix(1.0, 0.42, clamp(ubo.gen2_world_cfg0.y, 0.0, 1.0));
    float light_energy = mix(0.22, 1.0, day_w) * mix(0.55, 1.0, sun_w) * weather_atten;

    float luma_anchor = clamp(c_luma, 0.06, 1.25);
    vec3 scatter_add = light_tint * (broad_scatter * 0.24 + silver_lobe * edge_trans * 0.42)
                     * trans_str * light_energy * luma_anchor * mask;
    out_col += scatter_add / (vec3(1.0) + max(out_col, vec3(0.0)) * 0.75);

    return max(out_col, vec3(0.0));
}

// Zero-Noise 3D Volumetric Coastal Mist on opaque cliffs/beaches/piers:
// Analytically intersects the camera ray with the live Cloud Sea mist slab [sea_level_y - 4m, sea_level_y + mist_top]
// using exact per-frame sea_level_y & mean Cloud Sea color from u_sky_probe(4..5, 0).
// Zero screen-space neighbor probing, zero display noise, zero foreground halos!
vec3 apply_volumetric_shore_mist(vec3 in_col, ivec2 pix, vec2 uv, float center_z, vec3 world_pos,
                                 vec3 sun_dir_ws, float sun_w) {
    if (ubo.gen2_world_cfg0.x <= 0.5 || ubo.late_depth.x == 0.0) return in_col;
    float shore_str = clamp(ubo.gen2_light_cfg1.z, 0.0, 1.5);
    if (shore_str <= 0.005 || center_z <= 3.0 || center_z >= 1100.0) return in_col;

    vec4 sea_info = texelFetch(u_sky_probe, ivec2(4, 0), 0);
    if (sea_info.y < 0.5) return in_col;
    float sea_y = sea_info.x;
    float mist_top = 8.0 + 11.0 * shore_str;
    float y_lo = sea_y - 4.0;
    float y_hi = sea_y + mist_top;

    // Fast vertical slab reject
    vec3 ro = ubo.inv_v_trans.xyz;
    if (ro.y > y_hi && world_pos.y > y_hi) return in_col;
    if (ro.y < y_lo && world_pos.y < y_lo) return in_col;

    vec3 rd = normalize(vs_to_ws_vec(uv_to_view(uv, 1.0)));
    float t0 = 2.0;
    float t1 = center_z;
    if (abs(rd.y) > 1e-4) {
        float ta = (y_lo - ro.y) / rd.y;
        float tb = (y_hi - ro.y) / rd.y;
        t0 = max(t0, min(ta, tb));
        t1 = min(t1, max(ta, tb));
    }
    if (t1 <= t0 + 0.25) return in_col;

    // Clamp max march segment so grazing horizontal rays stay crisp and fast
    t1 = min(t1, t0 + 90.0);
    float dt = (t1 - t0) / 8.0;
    float ign = fract(52.9829189 * fract(dot(vec2(pix), vec2(0.06711056, 0.00583715))));
    float time_s = ubo.eye_cfg3.w;
    vec3 wind = vec3(time_s * 0.009, 0.0, time_s * 0.0055);
    float h_scale = 4.2 + 3.8 * shore_str;

    float od = 0.0;
    for (int i = 0; i < 8; ++i) {
        float t = t0 + (float(i) + ign) * dt;
        vec3 P = ro + rd * t;
        float h_above = max(P.y - sea_y, 0.0);
        float h_env = exp(-h_above / h_scale) * smoothstep(mist_top, mist_top * 0.25, h_above);
        vec4 vn = textureLod(u_cloud_vol_3d, P * vec3(0.014, 0.028, 0.014) + wind, 0.0);
        float wisp = mix(0.45, 1.15, vn.r * 0.65 + vn.g * 0.35);
        od += h_env * wisp * dt * (0.018 * shore_str);
    }

    float mist_a = clamp(1.0 - exp(-od), 0.0, 0.62);
    if (mist_a <= 0.002) return in_col;

    vec3 sea_col = max(texelFetch(u_sky_probe, ivec2(5, 0), 0).rgb, vec3(0.03));
    float sun_elev = clamp(sun_dir_ws.y, -0.2, 1.0);
    float day_w = smoothstep(-0.05, 0.18, sun_elev);
    float cos_t = clamp(dot(rd, sun_dir_ws), -1.0, 1.0);
    float fwd = pow(max(cos_t, 0.0), 4.0) * 0.25 * day_w * sun_w;
    vec3 mist_col = sea_col * (1.04 + fwd);
    float dist_w = smoothstep(3.0, 10.0, center_z) * (1.0 - smoothstep(650.0, 1100.0, center_z));
    return mix(in_col, mist_col, mist_a * dist_w);
}

// Apply foreground scattering even where distant materials skip surface relighting.
// Otherwise a far silhouette cuts a hole in a nearby light shaft.
vec3 composite_volume(vec3 color, vec2 uv, float depth) {
    if (ubo.cfg11.w <= 0.5 || ubo.cfg11.z <= 0.001) return color;
    vec4 fvol = sample_froxel(uv, depth);
    float strength = ubo.cfg11.z * smoothstep(0.35, 1.5, depth);
    vec3 scatter = max(fvol.rgb * strength, vec3(0.0));
    float trans = mix(1.0, fvol.a, clamp(strength * 0.15, 0.0, 0.28));
    return color * trans + scatter / (vec3(1.0) + scatter * 1.4);
}

vec3 flags7_palette(uint v) {
    // Eight distinct colours for the low three bits of the material flags byte (debug view 20, middle band).
    if (v == 0u) return vec3(0.22, 0.22, 0.24);
    if (v == 1u) return vec3(0.15, 0.85, 0.30);
    if (v == 2u) return vec3(0.10, 0.80, 0.95);
    if (v == 3u) return vec3(0.95, 0.85, 0.15);
    if (v == 4u) return vec3(0.85, 0.20, 0.75);
    if (v == 5u) return vec3(0.25, 0.35, 0.95);
    if (v == 6u) return vec3(0.95, 0.50, 0.12);
    return vec3(0.95, 0.95, 0.95);
}
