    float char_metal = (mat_id == 2u) ? smoothstep(0.20, 0.55, metalness) : 0.0;
    float char_skin = 0.0;
    if (mat_id == 2u) {
        float nonmetal = 1.0 - smoothstep(0.02, 0.15, metalness);
        float warm_rg = smoothstep(0.02, 0.08, gcol.r - gcol.g);
        float warm_gb = smoothstep(-0.01, 0.05, gcol.g - gcol.b);
        float bright_r = smoothstep(0.38, 0.58, gcol.r);
        float sat_ok = 1.0 - smoothstep(0.42, 0.65, gcol.r - gcol.b);
        char_skin = nonmetal * warm_rg * warm_gb * bright_r * sat_ok;
    }
    float raw_albedo_luma = max(dot(pow(max(gcol.rgb, vec3(0.0)), vec3(2.2)), luma_w), 0.04);
    uint char_toon_row_early = gm.etc_b;
    bool is_char_eye_early = (!is_clay && mat_id == 2u && char_toon_row_early == 1u && metalness < 0.15 && center_z < 8.0 && raw_albedo_luma > 0.015);
    float eye_exempt = (is_char_eye_early && ubo.gen2_char_cfg0.x > 0.5) ? 1.0 : 0.0;

    float char_armor_spec = max(ubo.cfg9.y, 0.5);
    float char_cs_scale = (mat_id == 2u)
        ? mix(mix(ubo.cfg9.x, char_scale * 0.35, char_skin), max(ubo.cfg9.x, 0.85), char_metal) * mix(1.0, 0.08, eye_exempt)
        : 1.0;
    float char_ao_scale = (mat_id == 2u)
        ? mix(mix(char_scale, char_scale * 0.45, char_skin),
              max(char_scale, 0.85), char_metal) * mix(1.0, 0.12, eye_exempt)
        : 1.0;
    float char_sky_scale = (mat_id == 2u)
        ? mix(mix(char_scale, char_scale * 0.65, char_skin), max(char_scale, 0.85), char_metal) * mix(1.0, 0.15, eye_exempt)
        : 1.0;

    float est_lit = clamp(raw_scene_luma / raw_albedo_luma, 0.0, 2.0);
    vec3 out_rgb = is_clay ? vec3(0.42 * clamp(est_lit, 0.15, 1.35)) : (scene.rgb * macro_col_mul * micro_shade_mul * rock_col_mul * veg_col_mul);
    if (!is_clay) {
        out_rgb += rock_spec_add / (vec3(1.0) + max(out_rgb, vec3(0.0)) * 0.85);
    }
    float probe_y_detail = dot(max(out_rgb, vec3(0.0)), luma_w);

    // World Detail Item 3: Gentle De-lighting Shadow Recovery (prevents double-darkening with GTAO)
    if (!is_clay && ubo.cfg10.w > 0.001) {
        float dark_band = smoothstep(0.01, 0.08, est_lit) * (1.0 - smoothstep(0.28, 0.72, est_lit));
        float dl_char = (mat_id == 2u) ? (0.35 * (1.0 - 0.50 * char_skin)) : 1.0;
        float dl_day = have_engine_lights ? mix(0.75, 1.0, sun_w) : 1.0;
        out_rgb *= 1.0 + dark_band * clamp(ubo.cfg10.w, 0.0, 1.0) * 0.75 * dl_char * dl_day;
    }

    vec3 sky_tint_src = mix(zen, hor, 0.35) + vec3(0.04, 0.08, 0.20);
    vec3 cool_hue = sky_tint_src / max(dot(sky_tint_src, luma_w), 1e-4);
    cool_hue = clamp(cool_hue, vec3(0.72), vec3(1.28));

    // 1) Multi-bounce XeGTAO & Screen-Space Contact Shadows (single source)
    if (ubo.cfg1.y > 0.5 && ubo.cfg0.x > 0.001) {
        float eff_ao = mix(1.0, ao, clamp(ubo.cfg0.x * char_ao_scale, 0.0, 1.0));
        out_rgb *= multi_bounce_ao(is_clay ? vec3(0.5) : gcol.rgb, eff_ao);
    }
    bool skip_char_pass1_cs = (mat_id == 2u && !is_clay && ubo.gen2_char_cfg0.x > 0.5);
    if (!skip_char_pass1_cs && ubo.cfg1.z > 0.5 && ubo.cfg0.y > 0.001) {
        float eff_cs = mix(1.0, cs, clamp(ubo.cfg0.y * char_cs_scale, 0.0, 1.0));
        out_rgb *= eff_cs;
    }

    // 2) Unified Sky IBL Directional Grounding & Shadow Micro-Contrast (R2: merged Skylighting into Sky IBL, indoor-aware)
    bool g2_light_en = (ubo.gen2_light_cfg0.x > 0.5);
    float g2_pt_spec_scale = g2_light_en ? clamp(ubo.gen2_light_cfg0.z, 0.0, 2.0) : 1.0;
    float g2_dedup = g2_light_en ? clamp(ubo.gen2_light_cfg0.w, 0.0, 1.0) : 0.0;
    float g2_night_floor = g2_light_en ? clamp(ubo.gen2_light_cfg1.x, 0.0, 0.50) : 0.0;
    float sky_vis = clamp(N_ws.y * 0.5 + 0.5, 0.0, 1.0) * ao;
    float g2_indoor_w = 0.0;
    if (g2_light_en) {
        if (ubo.gen2_light_cfg1.y >= -0.001) {
            g2_indoor_w = clamp(ubo.gen2_light_cfg1.y, 0.0, 1.0);
        } else {
            float no_sun_w = have_sm ? (1.0 - sun_w) * (1.0 - sun_vis * 0.5) : (1.0 - sun_w);
            g2_indoor_w = clamp((1.0 - smoothstep(0.15, 0.65, sky_vis)) * no_sun_w * 0.75, 0.0, 0.85);
        }
    }
    if (ubo.cfg3.x > 0.5 && ubo.cfg4.x > 0.001) {
        float sky_str = ubo.cfg4.x * mix(1.0, 0.25, g2_indoor_w);
        float sky_mod = mix(1.0 - 0.30 * sky_str * char_sky_scale, 1.0 + 0.16 * sky_str * char_sky_scale, sky_vis);
        vec3 cool_zen = normalize(zen) * 1.35;
        vec3 shadow_tint = mix(vec3(1.0), cool_zen, clamp((1.0 - sky_vis) * 0.18 * sky_str * char_sky_scale, 0.0, 0.45));
        out_rgb = out_rgb * sky_mod * shadow_tint;
    }
    if (ubo.cfg3.x > 0.5 && ubo.cfg4.y > 0.001) {
        float char_sc_w = (mat_id == 2u) ? mix(char_scale * 0.25 * (1.0 - 0.6 * char_skin), 0.70, char_metal) * (1.0 - eye_exempt) : 1.0;
        float sc = clamp(ubo.cfg4.y, 0.0, 1.0) * char_sc_w;
        float lum = max(dot(out_rgb, luma_w), 1e-4);
        float target_lum = pow(lum / 0.18, 1.0 + sc * 0.42) * 0.18;
        out_rgb *= mix(1.0, clamp(target_lum / lum, 0.45, 1.85), sc);
    }

    // 3) SSGI indirect colored light bounce
    if (ubo.cfg1.w > 0.5 && ubo.cfg2.x > 0.001) {
        vec3 gi_rgb = max(gi_sample.rgb, vec3(0.0));
        float luma = dot(gi_rgb, luma_w);
        vec3 gi_sat = max(mix(vec3(luma), gi_rgb, ubo.cfg2.y), vec3(0.0));
        float gi_char = (mat_id == 2u) ? mix(0.20, 1.0, char_scale) * mix(1.0, 0.18, eye_exempt) : 1.0;
        out_rgb += gi_sat * albedo_wet * (1.0 - metalness * 0.85) * ubo.cfg2.x * gi_char;
    }
    float probe_y_occ_gi = dot(max(out_rgb, vec3(0.0)), luma_w);

    // 4) Unified Sky IBL + SSR specular reflections
    vec3 F0 = mix(vec3(0.04), albedo_wet, metalness);
    float NdotV = (ubo.inv_v_row0.w > 0.5)
        ? clamp(dot(N_ws, -V_ray_ws), 0.0, 1.0)
        : clamp(dot(N_vs, V_vs), 0.0, 1.0);
    vec3 F = F0 + (max(vec3(1.0 - eff_rough), F0) - F0) * pow(1.0 - NdotV, 5.0);

    float smooth_f = clamp(1.0 - eff_rough, 0.0, 1.0);
    vec3 hemi_sky = (R_ws.y >= 0.0)
        ? mix(hor, zen, pow(clamp(R_ws.y, 0.0, 1.0), 0.65))
        : mix(hor, gnd, pow(clamp(-R_ws.y, 0.0, 1.0), 0.55));
    float sun_glint = pow(max(dot(R_ws, sun_dir_ws), 0.0), mix(128.0, 8.0, eff_rough)) * (smooth_f * smooth_f);
    if (have_engine_lights) {
        sun_glint *= mix(0.20, 1.0, sun_w);
    }
    if (have_sm) {
        sun_glint *= mix(1.0, mix(0.15, 1.0, sun_vis * mix(1.0, cs, 0.6)), sun_w);
    }
    vec3 sky_ibl_col = min(hemi_sky, vec3(0.55)) + min(max(hor, vec3(0.35)) * sun_tint, vec3(0.75)) * (sun_glint * 0.90);
    float dist_nonmetal = 1.0 - smoothstep(30.0, 110.0, center_z);
    float dist_metal = 1.0 - smoothstep(80.0, 260.0, center_z);
    float refl_dist = mix(dist_nonmetal, dist_metal, smoothstep(0.25, 0.55, metalness));
    // The old "mat_id == 3 means foliage, so cut its IBL to 0.25" rule is gone. Five captured frames (grass / hair
    // closeup / heel closeup / pure sky / looking straight down, in-game 14:02 through 01:09) put mat_id 3 at 0.00-0.16%
    // of the screen and never on vegetation: grass and terrain are mat_id 0 with flags 0x04/0x84, sky is 0x00, world
    // props 0x01/0x11 and characters 0x02/0x12/0x42/0x52. See docs/internal/handover 202.
    float spec_occ = mix(0.25, 1.0, ao) * (smooth_f * smooth_f) * refl_dist;
    float night_ibl = have_engine_lights ? mix(mix(0.55, 1.0, smoothstep(0.25, 0.55, metalness)), 1.0, sun_w) : 1.0;
    float g2_ibl_atten = g2_light_en ? mix(1.0, 0.30, g2_indoor_w) : 1.0;
    vec3 ibl_refl = (ubo.cfg3.x > 0.5) ? (sky_ibl_col * spec_occ * ubo.cfg3.y * night_ibl * g2_ibl_atten) : vec3(0.0);

    float ssr_a = (ubo.cfg2.z > 0.5) ? clamp(ssr_sample.a * ubo.cfg2.w * refl_dist * smooth_f, 0.0, 1.0) : 0.0;
    vec3 final_refl = (ubo.cfg3.x > 0.5)
        ? mix(ibl_refl, max(ssr_sample.rgb, vec3(0.0)), ssr_a)
        : (max(ssr_sample.rgb, vec3(0.0)) * ssr_a);
    float nonmetal_refl = char_scale * 0.18 * (1.0 - 0.75 * char_skin);
    float refl_char = (mat_id == 2u)
        ? mix(nonmetal_refl, clamp(0.90 * char_armor_spec, 0.0, 1.5), smoothstep(0.30, 0.60, metalness))
        : 1.0;
    vec3 refl_w = clamp(F * refl_char * gm.spec_scale, vec3(0.0), vec3(0.95));

    if (dbg == 11) {
        if (p.y >= 16 && p.y < 52 && p.x >= 16 && p.x < 160) {
            int slot = (p.x - 16) / 36;
            vec3 sw = (slot == 0) ? zen : (slot == 1) ? hor : (slot == 2) ? gnd : (sun_dir_ws * 0.5 + 0.5);
            imageStore(u_out, p, vec4(hdr_debug_map(sw), 1.0));
            return;
        }
        imageStore(u_out, p, vec4(hdr_debug_map(final_refl * refl_w), 1.0));
        return;
    }

    if (!is_clay && ((ubo.cfg3.x > 0.5 && ubo.cfg3.y > 0.001) || ssr_a > 0.001)) {
        out_rgb = mix(out_rgb, final_refl, refl_w * 0.65);
    }

    // 4.2) Top-8 Engine Dynamic Point-Light Local PBR Shading (R2: Pure GGX Specular; diffuse owned solely by native deferred)
    vec3 pt_pbr_out = vec3(0.0);
    float best_pt_score = 0.0;
    vec3 best_pt_dir_ws = vec3(0.0, 1.0, 0.0);
    vec3 best_pt_col = vec3(1.0, 0.65, 0.35);
    if (((!is_clay && ubo.cfg8.w > 0.001) || dbg == 16) && ubo.inv_v_trans.w > 0.5) {
        int n_pts = clamp(int(ubo.engine_char_dir.w + 0.5), 0, 8);
        if (n_pts > 0) {
            vec3 V_ws = -V_ray_ws;
            float pt_rough = clamp(max(eff_rough, 0.16), 0.16, 0.995);
            float a = pt_rough * pt_rough;
            float a2 = a * a;
            float k = ((pt_rough + 1.0) * (pt_rough + 1.0)) * 0.125;
            float Gv = NdotV / (NdotV * (1.0 - k) + k);
            float pt_spec_char = (mat_id == 2u)
                ? mix(char_scale * 0.20 * (1.0 - 0.65 * char_skin), char_armor_spec, char_metal)
                : gm.spec_scale;
            float metal_pt_boost = mix(0.55, 1.85, smoothstep(0.25, 0.70, metalness));
            vec3 pt_accum = vec3(0.0);
            for (int i = 0; i < n_pts; ++i) {
                vec3 to_l = ubo.pt_pos_rad[i].xyz - world_pos;
                float dist2 = dot(to_l, to_l);
                float rad = max(ubo.pt_pos_rad[i].w, 0.25);
                if (dist2 >= rad * rad || dist2 <= 1e-5) continue;
                float ratio = sqrt(dist2) / rad;
                float r2 = ratio * ratio;
                float win = clamp(1.0 - r2 * r2, 0.0, 1.0);
                float att = (win * win) / (1.0 + dist2 / max(rad * rad * 0.22, 1.0));

                vec3 L_ws = to_l * inversesqrt(dist2);
                float raw_nl = dot(N_ws, L_ws);
                float NdotL = max(raw_nl, 0.0);
                vec3 spec = vec3(0.0);
                if (NdotL > 0.0) {
                    vec3 H = normalize(V_ws + L_ws);
                    float NdotH = max(dot(N_ws, H), 0.0);
                    float VdotH = max(dot(V_ws, H), 0.0);
                    float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
                    float D = a2 / max(3.14159265 * denom * denom, 1e-5);
                    float Gl = NdotL / (NdotL * (1.0 - k) + k);
                    vec3 F_pt = F0 + (1.0 - F0) * pow(1.0 - VdotH, 5.0);
                    spec = min((D * Gv * Gl * F_pt) / max(4.0 * NdotV * NdotL, 1e-4), vec3(4.5));
                }

                vec3 raw_lcol = max(ubo.pt_col_int[i].rgb, vec3(0.0));
                float lmax = max(raw_lcol.r, max(raw_lcol.g, raw_lcol.b));
                vec3 lcol = raw_lcol / (1.0 + lmax * 0.15);
                if (!(rad > 45.0 && ubo.pt_col_int[i].w < 0.15)) {
                    float pt_sc = ubo.pt_col_int[i].w * att * mix(0.35, 1.0, max(raw_nl, 0.0));
                    if (pt_sc > best_pt_score) {
                        best_pt_score = pt_sc;
                        best_pt_dir_ws = L_ws;
                        best_pt_col = lcol;
                    }
                }
                pt_accum += lcol * att * (spec * NdotL * pt_spec_char * metal_pt_boost * g2_pt_spec_scale) * mix(0.35, 1.0, ao);
            }
            float pt_cs_vis = (ubo.cfg1.z > 0.5 && sun_w < 0.15) ? mix(0.25, 1.0, cs) : 1.0;
            pt_pbr_out = min(pt_accum * ubo.cfg8.w * pt_cs_vis, vec3(3.0));
            out_rgb += pt_pbr_out;
        }
    }
    if (dbg == 16) {
        imageStore(u_out, p, vec4(hdr_debug_map(pt_pbr_out), 1.0));
        return;
    }

    // 4.3) Outdoor Night Moonlight Fallback (yields to local point lights)
    if (!is_clay && ubo.cfg9.w > 0.001 && sun_w < 0.25 && have_engine_lights && ubo.engine_sun_dir.y > 0.08) {
        float night_w = (1.0 - smoothstep(0.0, 0.25, sun_w)) * smoothstep(0.08, 0.22, ubo.engine_sun_dir.y);
        float pt_luma = dot(pt_pbr_out, luma_w);
        float moon_yield = 1.0 - smoothstep(0.02, 0.14, pt_luma);
        vec3 moon_dir_ws = normalize(ubo.engine_sun_dir.xyz);
        vec3 moon_col = max(ubo.engine_sun_col.rgb, vec3(0.14, 0.24, 0.42));
        float m_ndotl = max(dot(N_ws, moon_dir_ws), 0.0);
        float m_spec = pow(max(dot(R_ws, moon_dir_ws), 0.0), mix(96.0, 12.0, eff_rough)) * (smooth_f * smooth_f);
        float m_char_spec = (mat_id == 2u) ? mix(0.25 * (1.0 - 0.6 * char_skin), char_armor_spec, char_metal) : 1.0;
        vec3 moon_diff = albedo_wet * (1.0 - metalness * 0.85) * m_ndotl * 0.065 * ((mat_id == 2u) ? 0.55 : 1.0);
        vec3 moon_spec_c = F * m_spec * 0.35 * m_char_spec * refl_dist;
        float moon_vis = mix(0.30, 1.0, ao) * ((ubo.cfg1.z > 0.5) ? mix(0.35, 1.0, cs) : 1.0);
        float g2_moon_atten = g2_light_en ? mix(1.0, 0.15, g2_indoor_w) : 1.0;
        out_rgb += moon_col * (moon_diff + moon_spec_c) * moon_vis * night_w * moon_yield * ubo.cfg9.w * g2_moon_atten;
    }

    // 4.4) Gen-2 M2 Night Contrast & Native/PBR Double-Lighting Suppression (non-character world surfaces only)
    if (!is_clay && g2_light_en && mat_id != 2u && sun_w < 0.25) {
        float g2_night_w = 1.0 - smoothstep(0.0, 0.25, sun_w);
        if (g2_night_floor > 0.001) {
            float dark_w = (1.0 - smoothstep(0.06, 0.55, est_lit)) * g2_night_w;
            out_rgb *= mix(1.0, 1.0 - g2_night_floor, dark_w);
        }
        if (g2_dedup > 0.001) {
            float lit_band = smoothstep(0.22, 0.65, est_lit) * (1.0 - smoothstep(1.10, 1.85, est_lit)) * g2_night_w * (1.0 - metalness * 0.70);
            out_rgb *= mix(1.0, 1.0 - 0.28 * g2_dedup, lit_band);
        }
    }
    float probe_y_spec_pt = dot(max(out_rgb, vec3(0.0)), luma_w);
