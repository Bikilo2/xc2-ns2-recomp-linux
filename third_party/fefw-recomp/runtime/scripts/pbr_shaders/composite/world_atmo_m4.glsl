    // 4.7) Gen-2 M4 World Atmosphere & Environmental Response (Wet sheen, Foliage SSS, Water/Crystal Fresnel, Aerial Perspective)
    vec3 atmo_vis = vec3(0.0);
    if (!is_clay && ubo.gen2_world_cfg0.x > 0.5) {
        // 4.7a) Rain puddle / wet-surface Fresnel glaze on upward-facing world geometry (mat_id == 1)
        float m4_puddle = clamp(ubo.gen2_world_cfg1.x, 0.0, 1.5);
        if (m4_wet_mask > 0.01 && m4_puddle > 0.005 && mat_id == 1u) {
            float fres_wet = pow(1.0 - NdotV, 4.0);
            float puddle_patch = smoothstep(0.45, 0.88, N_ws.y);
            vec3 wet_sky = mix(hor, zen, clamp(0.25 + 0.55 * N_ws.y, 0.0, 1.0)) * mix(0.22, 0.85, sun_w);
            float wet_gain = m4_wet_mask * m4_puddle * (0.14 + 0.52 * fres_wet) * mix(0.45, 1.0, puddle_patch) * mix(0.35, 1.0, ao);
            out_rgb += min(wet_sky * wet_gain, vec3(0.85));
        }

        // 4.7b) Foliage & grass (0x04 / 0x84) dual-lobe emerald-gold backlit SSS + soft canopy velvet scatter
        float m4_f_sss  = clamp(ubo.gen2_world_cfg2.x, 0.0, 1.5);
        float m4_f_soft = clamp(ubo.gen2_world_cfg2.y, 0.0, 1.0);
        if (m4_is_foliage && (m4_f_sss > 0.005 || m4_f_soft > 0.005) && center_z < 145.0) {
            float f_dist = 1.0 - smoothstep(80.0, 145.0, center_z);
            float f_veg_mask = mix(0.20, 1.0, m4_veg_w);
            float f_sun_vis = have_sm ? mix(0.18, 1.0, sun_vis) : 1.0;
            float f_graz = pow(1.0 - NdotV, 2.2);
            vec3 f_add = vec3(0.0);
            if (m4_f_sss > 0.005 && sun_w > 0.01) {
                float v_dot_s   = clamp(dot(V_ray_ws, sun_dir_ws), 0.0, 1.0);
                float back_core = pow(v_dot_s, 5.0);
                float back_wide = pow(v_dot_s, 2.0) * (0.35 + 0.65 * f_graz);
                float wrap_sun  = clamp(dot(N_ws, sun_dir_ws) * 0.45 + 0.55, 0.0, 1.0);
                float tip_sss   = mix(0.35, 1.32, m4_veg_tip);
                vec3 leaf_tint  = albedo_lin * vec3(1.22, 1.38, 0.52);
                f_add += leaf_tint * sun_tint * (back_core * 0.68 + back_wide * 0.36 + wrap_sun * 0.16)
                       * sun_w * f_sun_vis * tip_sss * mix(0.28, 1.0, ao) * f_dist * f_veg_mask * m4_f_sss * 0.62;
            }
            if (m4_f_soft > 0.005 && m4_veg_w > 0.01) {
                // Soft sky-tinted botanical velvet sheen on upward canopy/blade tips (works on overcast days & in caverns)
                float f_velvet = f_graz * smoothstep(0.15, 0.85, N_ws.y) * m4_veg_tip * ao * f_dist * m4_veg_w;
                vec3 canopy_sky = mix(hor, zen, 0.45) * mix(0.38, 0.95, sun_w);
                f_add += albedo_lin * vec3(1.05, 1.12, 0.92) * canopy_sky * f_velvet * m4_f_soft * 0.26;
            }
            out_rgb += min(f_add, vec3(0.85)) / (vec3(1.0) + max(out_rgb, vec3(0.0)) * 0.65);
        }

        // 4.7c) Water & smooth crystal Fresnel clarity boost (non-character)
        float m4_wc = clamp(ubo.gen2_world_cfg2.z, 0.0, 1.5);
        if (m4_wc > 0.005 && mat_id == 1u && roughness < 0.35 && metalness < 0.35 && center_z < 220.0) {
            float wc_dist = 1.0 - smoothstep(120.0, 220.0, center_z);
            float wc_fres = pow(1.0 - NdotV, 3.5);
            vec3 wc_sky = mix(hor, zen, clamp(N_ws.y * 0.5 + 0.5, 0.0, 1.0)) * mix(0.28, 1.0, sun_w);
            vec3 H_wc = normalize(sun_dir_ws + (-V_ray_ws));
            float wc_glint = pow(max(dot(N_ws, H_wc), 0.0), mix(128.0, 24.0, eff_rough)) * 0.45 * mix(0.25, 1.0, sun_w);
            out_rgb += min((wc_sky * wc_fres * 0.38 + sun_tint * wc_glint) * m4_wc * wc_dist, vec3(0.95));
        }

        // 4.7d) Single-Source Distant Aerial Perspective (post-translucency in Stage 2 or unified mode)
        if (stage_mode != 1) {
            float m4_aer = clamp(ubo.gen2_world_cfg1.y, 0.0, 1.5);
            float m4_aer_start = clamp(ubo.gen2_world_cfg1.z, 10.0, 200.0);
            float m4_aer_hf = clamp(ubo.gen2_world_cfg1.w, 0.0, 1.0);
            if (m4_aer > 0.005 && mat_id != 2u && center_z > m4_aer_start && center_z < 1800.0) {
                float sky_frac = texelFetch(u_sky_probe, ivec2(0, 0), 0).a;
                vec3 raw_hor = max(texelFetch(u_sky_probe, ivec2(1, 0), 0).rgb, vec3(0.0));
                vec3 raw_gnd = max(texelFetch(u_sky_probe, ivec2(2, 0), 0).rgb, vec3(0.0));
                float raw_hor_luma = dot(raw_hor, luma_w);
                float raw_gnd_luma = dot(raw_gnd, luma_w);
                float outdoor_aer_gate = smoothstep(0.03, 0.14, sky_frac) * smoothstep(0.07, 0.24, raw_hor_luma);
                if (outdoor_aer_gate > 0.001) {
                    float d_aer = max(center_z - m4_aer_start, 0.0);
                    float h_att = exp(-max(V_ray_ws.y, 0.0) * (1.0 + 4.0 * m4_aer_hf));
                    float aer_w = clamp((1.0 - exp(-d_aer * 0.0014 * m4_aer)) * h_att, 0.0, 0.24) * outdoor_aer_gate;
                    vec3 hor_soft = raw_hor / (vec3(1.0) + raw_hor * 2.5);
                    vec3 amb_base = have_engine_lights ? max(ubo.engine_amb_col.rgb, vec3(0.0)) : hor_soft;
                    vec3 aer_col = mix(hor_soft, amb_base, have_engine_lights ? 0.65 : 0.0) * mix(0.28, 0.72, sun_w);
                    float aer_l = dot(aer_col, luma_w);
                    float aer_cap = min(0.22, min(raw_hor_luma * 0.65, raw_gnd_luma * 1.8 + 0.01));
                    if (aer_l > aer_cap && aer_l > 1e-5) aer_col *= (aer_cap / aer_l);
                    aer_col = mix(aer_col, vec3(dot(aer_col, luma_w) * 0.78), clamp(ubo.gen2_world_cfg0.y, 0.0, 1.0) * 0.35);
                    atmo_vis = aer_col * aer_w;
                    out_rgb = mix(out_rgb, aer_col, aer_w);
                }
            }

            // 4.7e) Zero-Noise 3D Volumetric Coastal Mist on cliffs/shorelines above live sea_level_y
            if (have_world_pos && mat_id != 2u && mat_id != 3u) {
                out_rgb = apply_volumetric_shore_mist(out_rgb, p, uv, center_z, world_pos, sun_dir_ws, sun_w);
            }
        }
    }

    if (dbg == 12) {
        imageStore(u_out, p, vec4(hdr_debug_map(atmo_vis), 1.0));
        return;
    }

    float probe_y_stylized = dot(max(out_rgb, vec3(0.0)), luma_w);
    if (stage_mode != 1) {
        out_rgb = composite_volume(out_rgb, uv, center_z);
    }
    float probe_y_vol = dot(max(out_rgb, vec3(0.0)), luma_w);

    // M0/M1 Rule Hit Mask diagnostic overlay (Stage 2 or unified mode only; never written into pre-translucency HDR)
    if (stage_mode != 1 && dbg == 0 && ubo.gen2_mat_cfg.y > 0.5 && gm.hit_rule >= 0) {
        int want_rule = int(floor(ubo.gen2_mat_cfg.z + 0.5));
        if (want_rule < 0 || gm.hit_rule == want_rule) {
            vec3 mask_col = (gm.hit_rule == 0) ? vec3(0.45, 0.05, 0.36) :
                            (gm.hit_rule == 1) ? vec3(0.04, 0.38, 0.44) :
                            (gm.hit_rule == 2) ? vec3(0.45, 0.34, 0.04) :
                                                 vec3(0.08, 0.42, 0.14);
            out_rgb = mix(max(out_rgb, vec3(0.0)), mask_col, 0.62);
        }
    }

    // M3 Character Sub-Material diagnostic mask (Stage 2 or unified mode only)
    if (stage_mode != 1 && dbg == 0 && ubo.gen2_char_cfg0.y > 0.5 && (mat_id == 2u || (mat_id == 3u && metalness > 0.45 && center_z < 20.0))) {
        uint tr_m = gm.etc_b;
        Gen2CharSubmat sm = pbr_eval_char_submat(mat_id, flags, tr_m, roughness, metalness, center_z, raw_albedo_luma, char_metal, char_skin);
        vec3 cmask = vec3(0.95, 0.95, 0.95) * sm.eye
                   + vec3(0.05, 0.30, 0.95) * sm.hair
                   + vec3(0.95, 0.65, 0.03) * sm.metal
                   + vec3(0.95, 0.28, 0.22) * sm.skin
                   + vec3(0.05, 0.78, 0.22) * sm.cloth;
        float shade = mix(0.06, 0.16, clamp(dot(N_ws, normalize(vec3(0.25, 0.85, 0.45))) * 0.5 + 0.5, 0.0, 1.0));
        out_rgb = cmask * shade;
    }

