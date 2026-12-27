    // =========================================================================
    // Phase B4 Branch B: Character & Crystal Anime PBR (mat_class in {2, 3})
    //   Class 2: Pre-lighting smooth face normal -> native Dual-LUT ToonDark/Bright
    //            + t574 clamp on unified physical irradiance (256-cluster + sun + GIBL + SSGI)
    //            -> irradiance-level Skin SSS (RETIRING scene/albedo SSSS division!)
    //            + M3 Eye Jewel 2.1, UV-locked Kajiya-Kay hair, cloth sheen, armor GGX+SSR, rim.
    //   Class 3: Single-pass Walter 2007 GGX reflection + Beer-Lambert transmission
    //            with 256-cluster + SSR/SSGI + M3 near-field accessory boost.
    // =========================================================================
    if (mat_class == 2u) {
        bool m3_on = (ubo.gen2_char_cfg0.x > 0.5);
        bool is_metal = (metal > 0.0);
        uint toon_row = gm.etc_b;
        float NdotV = clamp(dot(N, V_cam), 0.0, 1.0);
        float smooth_f = clamp(1.0 - rough0, 0.0, 1.0);

        float char_metal = smoothstep(0.20, 0.55, metal);
        float char_skin = 0.0;
        {
            float nonmetal = 1.0 - smoothstep(0.02, 0.15, metal);
            float warm_rg = smoothstep(0.02, 0.08, gcol.r - gcol.g);
            float warm_gb = smoothstep(-0.01, 0.05, gcol.g - gcol.b);
            float bright_r = smoothstep(0.38, 0.58, gcol.r);
            float sat_ok = 1.0 - smoothstep(0.42, 0.65, gcol.r - gcol.b);
            char_skin = nonmetal * warm_rg * warm_gb * bright_r * sat_ok;
        }
        // §1116 invariant: raw_albedo_luma >= 0.04 floor
        float raw_albedo_luma = max(dot(albedo_lin, kLumaW), 0.04);
        Gen2CharSubmat sm = pbr_eval_char_submat_sem(2u, flags, toon_row, rough0, metal, linear_z, raw_albedo_luma, char_metal, char_skin, sem_id);
        float m3_eye = m3_on ? sm.eye : 0.0;
        float m3_hair = m3_on ? sm.hair : 0.0;
        float m3_metal = m3_on ? sm.metal : 0.0;
        float m3_skin = m3_on ? sm.skin : 0.0;
        float m3_cloth = m3_on ? sm.cloth : 0.0;
        float eye_exempt = (m3_eye > 0.5) ? 1.0 : 0.0;

        float m3_skin_sss    = m3_on ? clamp(ubo.gen2_char_cfg0.z, 0.0, 1.5) : 0.0;
        float m3_skin_lift   = m3_on ? clamp(ubo.gen2_char_cfg0.w, 0.0, 1.0) : 0.0;
        float m3_hair_str    = m3_on ? clamp(ubo.gen2_char_cfg1.x, 0.0, 1.5) : 0.0;
        float m3_hair_stab   = m3_on ? clamp(ubo.gen2_char_cfg1.y, 0.0, 1.0) : 0.0;
        float m3_cloth_sheen = m3_on ? clamp(ubo.gen2_char_cfg1.z, 0.0, 1.5) : 0.0;
        float m3_cloth_sat   = m3_on ? clamp(ubo.gen2_char_cfg1.w, 0.8, 1.5) : 1.0;
        float m3_armor_boost = m3_on ? clamp(ubo.gen2_char_cfg2.x, 0.5, 2.5) : 1.0;
        float m3_ramp_str    = m3_on ? clamp(ubo.gen2_char_cfg2.y, 0.0, 1.2) : 0.0;
        float m3_rim_str     = m3_on ? clamp(ubo.gen2_char_cfg2.z, 0.0, 1.5) : 0.0;
        float m3_rim_w       = m3_on ? clamp(ubo.gen2_char_cfg2.w, 0.5, 2.0) : 1.0;
        float m3_cs_boost    = m3_on ? clamp(ubo.gen2_char_cfg3.x, 0.0, 1.0) : 0.0;
        float m3_skin_ssss   = m3_on ? clamp(ubo.gen2_char_cfg3.y, 0.0, 1.5) : 0.0;
        float m3_hair_aniso  = m3_on ? clamp(ubo.gen2_char_cfg3.z, 0.0, 1.5) : 0.0;
        float m3_face_soft   = m3_on ? clamp(ubo.gen2_char_cfg3.w, 0.0, 1.0) : 0.0;

        // 1) Pre-Lighting Smooth Face Normal (XC3 CEDEC 2022) — drives native Dual-LUT Toon u directly!
        vec3 N_face_vs = N;
        vec3 N_face_ws = N_ws;
        if (m3_on && m3_skin > 0.05 && m3_eye < 0.5 && m3_face_soft > 0.005 && linear_z < 12.0) {
            float fn_px = clamp(2.2 * (2.6 / max(linear_z, 0.7)) * (ubo.dims.y / 1080.0), 1.0, 4.5);
            const vec2 kFnOff[4] = vec2[4](vec2(1.0, 1.0), vec2(-1.0, 1.0), vec2(1.0, -1.0), vec2(-1.0, -1.0));
            vec3 n_acc = N * 1.5;
            float fz_tol = max(linear_z * 0.020, 0.022);
            for (int fi = 0; fi < 4; ++fi) {
                vec2 fuv = clamp(uv + kFnOff[fi] * fn_px * ubo.dims.zw, vec2(0.0), vec2(1.0));
                float fz = textureLod(u_lin_depth, fuv, 0.0).r;
                if (abs(fz - center_z) > fz_tol) continue;
                vec4 f_etc = textureLod(u_gbuf_etc, fuv, 0.0);
                uint f_fl = uint(f_etc.a * 255.0 + 0.1);
                if ((f_fl & 3u) != 2u || unpack_etc_b(f_etc.b) == 1u || (f_fl & 0x40u) != 0u) continue;
                n_acc += unpack_normal_rgba(textureLod(u_gbuf_nom, fuv, 0.0), true, false);
            }
            N_face_vs = normalize(mix(N, normalize(n_acc), m3_face_soft * 0.72 * m3_skin));
            N_face_ws = vs_to_ws(N_face_vs);
        }

        // 2) Single-Point Character Occlusion (AO & CS exempt on Eye Jewel; gentle on Skin; full grounding on Cloth/Armor)
        float char_scale = clamp(1.0 - ubo.cfg0.z, 0.0, 1.0);
        float char_ao_scale = mix(mix(char_scale, char_scale * 0.45, char_skin), max(char_scale, 0.85), char_metal) * mix(1.0, 0.12, eye_exempt);
        float eff_char_ao = (ubo.cfg1.y > 0.5 && ubo.cfg0.x > 0.001) ? mix(1.0, ao, clamp(ubo.cfg0.x * char_ao_scale, 0.0, 1.0)) : 1.0;
        vec3 char_ao_rgb = multi_bounce_ao(gcol.rgb, eff_char_ao);

        float char_cs_vis = 1.0;
        if (ubo.cfg1.z > 0.5 && m3_eye < 0.5) {
            if (m3_on) {
                float cs_w = mix(1.0, 0.30 * (1.0 - 0.45 * m3_face_soft), m3_skin) * m3_cs_boost;
                char_cs_vis = mix(1.0, cs, clamp(cs_w * 0.65, 0.0, 0.65));
            } else if (ubo.cfg0.y > 0.001) {
                float char_cs_scale = mix(mix(ubo.cfg9.x, char_scale * 0.35, char_skin), max(ubo.cfg9.x, 0.85), char_metal);
                char_cs_vis = mix(1.0, cs, clamp(ubo.cfg0.y * char_cs_scale, 0.0, 1.0));
            }
        }

        float rough_m_aa = is_metal ? def_spec_aa_rough(rough0, N, linear_z, uv) : rough0;
        float spec_ao = is_metal ? clamp(gbuf_ao * eff_char_ao + safe_pow(gbuf_ao * eff_char_ao + NdotV, rough_m_aa) - 1.0, 0.0, 1.0) : 0.0;
        vec3 F0_m = speccol_lin;
        vec3 one_m_F0_m = 1.0 - F0_m;

        float toon_v = float(toon_row) * (1.0 / 256.0) + (0.5 / 256.0);
        float sm_z = ((tex_mask & kTexShadowMask) != 0u) ? textureLod(u_def_shadow_mask, half_uv, 0.0).z : 1.0;
        float sun_vis_c2 = mix(dubo.c3[9].y, 1.0, sm_z * char_cs_vis);

        // 3) Full 256-Point + 256-Spot Clustered Lights for Character Irradiance, Key Dir & Metal GGX
        vec3 local_irrad = vec3(0.0);
        vec3 local_dir_sum = vec3(0.0);
        vec3 metal_spec = vec3(0.0);
        float best_cl_score = 0.0;
        vec3 best_cl_dir_vs = dubo.c3[15].xyz;
        vec3 best_cl_col = vec3(1.0, 0.65, 0.35);

        for (uint i = 0u; i < pt_cnt; ++i) {
            uint li = unpack_s2(list_off + i);
            PointLight pl = cl.pt[li];
            vec3 to_l = pl.pos_rad.xyz - view_pos;
            float dist2 = dot(to_l, to_l);
            float dist = sqrt(dist2);
            float att = safe_pow(1.0 - clamp(dist * pl.att_params.x, 0.0, 1.0), pl.att_params.w);
            if (att <= 0.0 || dist2 <= 1e-8) continue;
            vec3 L = to_l * inversesqrt(dist2);
            vec3 lcol = pl.col_inner.rgb;
            float l_e2 = dot(lcol, lcol);
            local_irrad += gbuf_ao * att * lcol;
            local_dir_sum += L * (att * l_e2);
            float sc_l = att * sqrt(l_e2) * mix(0.35, 1.0, max(dot(N_face_vs, L), 0.0));
            if (sc_l > best_cl_score) {
                best_cl_score = sc_l;
                best_cl_dir_vs = L;
                best_cl_col = lcol / (1.0 + max(lcol.r, max(lcol.g, lcol.b)) * 0.15);
            }
            if (is_metal) {
                vec3 H = normalize(L + V_cam);
                float ndh = clamp(dot(N, H), 0.0, 1.0);
                float ldh = clamp(dot(L, H), 0.0, 1.0);
                float ndl = clamp(dot(N, L), 0.0, 1.0);
                float r_loc = clamp(rough_m_aa + pl.att_params.z, 0.0, 1.0);
                float sc = native_ggx_core(ndh, ldh, r_loc * r_loc);
                vec3 F = F0_m + one_m_F0_m * schlick5(ldh);
                metal_spec += att * (ndl * spec_ao * F * sc) * lcol;
            }
        }

        uint spt_base = list_off + pt_cnt;
        for (uint i = 0u; i < spt_cnt; ++i) {
            uint li = unpack_s2(spt_base + i);
            SpotLight sl = cl.spt[li];
            vec3 to_l = sl.pos_rad.xyz - view_pos;
            float dist2 = dot(to_l, to_l);
            float dist = sqrt(dist2);
            float att = safe_pow(1.0 - clamp(dist * sl.dir_invrad.w, 0.0, 1.0), sl.cone_params.w);
            if (att <= 0.0 || dist2 <= 1e-8) continue;
            vec3 L = to_l * inversesqrt(dist2);
            float cone = clamp((dot(L, sl.dir_invrad.xyz) - sl.cone_params.x) * sl.cone_params.y, 0.0, 1.0);
            float w = att * cone * cone;
            if (w <= 0.0) continue;
            vec3 lcol = sl.col_inner.rgb;
            float l_e2 = dot(lcol, lcol);
            local_irrad += gbuf_ao * w * lcol;
            local_dir_sum += L * (w * l_e2);
            float sc_l = w * sqrt(l_e2) * mix(0.35, 1.0, max(dot(N_face_vs, L), 0.0));
            if (sc_l > best_cl_score) {
                best_cl_score = sc_l;
                best_cl_dir_vs = L;
                best_cl_col = lcol / (1.0 + max(lcol.r, max(lcol.g, lcol.b)) * 0.15);
            }
            if (is_metal) {
                vec3 H = normalize(L + V_cam);
                float ndh = clamp(dot(N, H), 0.0, 1.0);
                float ldh = clamp(dot(L, H), 0.0, 1.0);
                float ndl = clamp(dot(N, L), 0.0, 1.0);
                float r_loc = clamp(rough_m_aa + sl.cone_params.z, 0.0, 1.0);
                float sc = native_ggx_core(ndh, ldh, r_loc * r_loc);
                vec3 F = F0_m + one_m_F0_m * schlick5(ldh);
                metal_spec += w * (ndl * spec_ao * F * sc) * lcol;
            }
        }

        // 4) Native Dual-LUT Toon Ramp U driven by N_face_vs + XC3 +/-40 deg skin key elevation clamp
        // Exact 1:1 match to native 90e329a8dc398009.frag (half-Lambert + C3[8].z*7 local dir weight + C3[10].w/t574 remap).
        vec3 sun_vs_for_toon = dubo.c3[15].xyz;
        if (m3_on && m3_skin > 0.05 && m3_eye < 0.5 && m3_face_soft > 0.005) {
            vec3 s_ws = vs_to_ws(sun_vs_for_toon);
            vec3 s_ws_clamped = normalize(vec3(s_ws.x, clamp(s_ws.y, -0.6428, 0.6428), s_ws.z));
            sun_vs_for_toon = normalize(mix(sun_vs_for_toon, ws_to_vs(s_ws_clamped), m3_skin * m3_face_soft));
        }
        float ndl_sun = dot(N_face_vs, sun_vs_for_toon);
        float blend_hi = clamp(dubo.c3[10].z - 0.5, 0.0, 1.0) * 0.5;
        float char_w = mix(dubo.c3[10].y, 1.0, blend_hi);
        float ndl_char = dot(N_face_vs, dubo.c3[11].xyz);
        float ndl_mix = mix(ndl_sun, ndl_char, char_w);
        float ldir_len2 = dot(local_dir_sum, local_dir_sum);
        float ldir_len = sqrt(ldir_len2);
        if (ldir_len > 1e-4) {
            float ndl_loc = dot(N_face_vs, local_dir_sum / ldir_len);
            float loc_w = clamp(ldir_len / (dubo.c3[8].z * 7.0 + 1e-4), 0.0, 1.0) * dubo.c3[11].w;
            ndl_mix = mix(ndl_mix, ndl_loc, loc_w);
        }
        float u_base = clamp(ndl_mix * 0.5 + 0.5, 0.0, 1.0);
        float u_toon = u_base;
        if (u_base > dubo.c3[10].w) {
            float t574 = ((tex_mask & kTexToonClamp) != 0u) ? textureLod(u_def_toon_clamp, half_uv, 0.0).x : 0.0;
            float clamp_f = clamp((1.0 - t574) * dubo.c3[18].x + dubo.c3[18].y + dubo.c3[9].w, 0.0, 1.0);
            u_toon = mix(dubo.c3[10].w, u_base, clamp_f);
        }
        // Apply soft Contact Shadow pull on toon U for non-eye/cloth crevices
        u_toon *= mix(1.0, char_cs_vis, (1.0 - m3_skin * 0.65) * 0.30);

        // 5) Unified Physical Irradiance (exact native C3[9].z*INV_PI, gbuf_ao on DiffGIBL, hue-preserving C3[8].x cap,
        //    exact C3[12].xy lut_blend, and sRGB->linear pow(gamma) decode on Dual-LUT ToonDark/Bright)
        vec3 diff_gibl_c2 = ((tex_mask & kTexDiffGibl) != 0u) ? textureLod(u_def_diff_gibl, half_uv, 0.0).rgb : vec3(0.0);
        vec3 ssgi_irrad_c2 = vec3(0.0);
        if (ubo.cfg1.w > 0.5 && ubo.cfg2.x > 0.001) {
            vec3 gi_rgb = max(gi_sample.rgb, vec3(0.0));
            float gi_l = dot(gi_rgb, kLumaW);
            float gi_char = mix(0.20, 1.0, char_scale) * mix(1.0, 0.18, eye_exempt);
            ssgi_irrad_c2 = gbuf_ao * max(mix(vec3(gi_l), gi_rgb, ubo.cfg2.y), vec3(0.0)) * (ubo.cfg2.x * gi_char * 0.45);
        }
        vec3 direct_irrad = (gbuf_ao * sun_vis_c2 * dubo.c3[13].rgb + local_irrad) * (dubo.c3[9].z * INV_PI);
        vec3 amb_irrad = gbuf_ao * dubo.c3[9].x * diff_gibl_c2 + ssgi_irrad_c2;
        vec3 raw_irrad = direct_irrad + amb_irrad;
        float irrad_luma = dot(max(raw_irrad, vec3(0.0)), vec3(0.299, 0.587, 0.114));
        float cap_scale = min(dubo.c3[8].x / (irrad_luma + 1e-5), 1.0);
        vec3 total_irrad = raw_irrad * cap_scale;

        vec3 t_dark   = ((tex_mask & kTexToonDark)   != 0u) ? textureLod(u_def_toon_dark,   vec2(u_toon, toon_v), 0.0).rgb : vec3(u_toon);
        vec3 t_bright = ((tex_mask & kTexToonBright) != 0u) ? textureLod(u_def_toon_bright, vec2(u_toon, toon_v), 0.0).rgb : vec3(u_toon);
        float lut_blend = clamp((irrad_luma * cap_scale - dubo.c3[12].x) * dubo.c3[12].y, 0.0, 1.0);
        vec3 toon_lut_col = safe_pow3(abs(mix(t_dark, t_bright, lut_blend)), gamma);
        vec3 shaded_irrad = total_irrad * toon_lut_col * char_ao_rgb;

        // Character key direction & color in WS for M3 Eye / Hair / Skin / Rim
        float pt_w_char = clamp(best_cl_score * 2.2, 0.0, 1.0) * (1.0 - smoothstep(0.05, 0.30, sun_w));
        float day_b = smoothstep(0.08, 0.30, sun_w);
        vec3 d_key_col = mix(vec3(1.0), clamp(sun_tint, vec3(0.75), vec3(1.35)), 0.75);
        vec3 best_cl_dir_ws = vs_to_ws(best_cl_dir_vs);
        vec3 n_key_dir = normalize(mix((ubo.cfg9.w > 0.001 && ubo.engine_sun_dir.y > 0.08) ? eng_sun_d : vec3(0.15, 0.85, 0.50), best_cl_dir_ws, pt_w_char));
        vec3 n_key_col = mix(max(ubo.engine_sun_col.rgb, vec3(0.35, 0.50, 0.78)), best_cl_col, pt_w_char);
        vec3 k_dir_raw = normalize(mix(n_key_dir, eng_sun_d, day_b));
        vec3 k_dir = m3_on ? normalize(vec3(k_dir_raw.x, clamp(k_dir_raw.y, -0.6428, 0.6428), k_dir_raw.z)) : k_dir_raw;
        vec3 k_col = mix(n_key_col, d_key_col, day_b);
        float k_vis = mix(mix(0.55, 1.0, cs), sm_z * mix(1.0, cs, 0.35), day_b);
        float m3_nl = dot(N_face_ws, k_dir);
        float m3_lit = smoothstep(-0.18, 0.38, m3_nl) * k_vis;
        float m3_back = 1.0 - m3_lit;
        // Anchor M3 additive energy strictly to actual local irradiance so dark night/cavern scenes never blow out after Auto-Exposure.
        float local_irrad_ref = clamp(dot(max(total_irrad, vec3(0.0)), kLumaW), 0.0, 2.5);
        float m3_env_cap = clamp(local_irrad_ref * 1.15, 0.015, 1.25);
        float m3_energy = min(max(max(sun_w, pt_w_char * 0.85), 0.22), m3_env_cap);

        vec3 sky_tint_src = mix(zen, hor, 0.35) + vec3(0.04, 0.08, 0.20);
        vec3 cool_hue = clamp(sky_tint_src / max(dot(sky_tint_src, kLumaW), 1e-4), vec3(0.72), vec3(1.28));

        // 6) CLEAN IRRADIANCE-LEVEL SKIN SSS (RETIRES scene.rgb / max(albedo_lin, 0.04) SSSS DIVISION!)
        // Operates strictly in irradiance space BEFORE albedo_lin multiply -> zero dark-brow/lash ringing!
        if (m3_on && m3_skin > 0.05 && m3_eye < 0.5) {
            float irrad_l = dot(max(shaded_irrad, vec3(0.0)), kLumaW);
            float skin_hi_atten = mix(1.0, 0.14, smoothstep(0.55, 1.25, irrad_l));
            float sh_band = (1.0 - smoothstep(0.10, 0.72, irrad_l)) * smoothstep(0.01, 0.06, irrad_l);

            // Soft subsurface warmth & shadow cleanliness directly on skin irradiance
            if (m3_face_soft > 0.005 || m3_skin_ssss > 0.005) {
                float sss_soft = clamp(m3_face_soft * 0.65 + m3_skin_ssss * 0.35, 0.0, 1.0);
                vec3 warm_lift = mix(vec3(1.0), vec3(1.22, 1.10, 1.05), clamp(sh_band * sss_soft * m3_skin * 0.60, 0.0, 0.60));
                shaded_irrad *= warm_lift;

                // XC3 2-Light Cool Shadow Fill on shadow side of key light (scaled to actual local irradiance)
                vec3 k_dir2 = normalize(vec3(-k_dir.x, 0.48, -k_dir.z));
                float fill2 = smoothstep(-0.10, 0.65, dot(N_face_ws, k_dir2)) * m3_back;
                vec3 fill2_col = mix(cool_hue, mix(hor, zen, 0.35), 0.45);
                shaded_irrad += fill2_col * fill2 * 0.13 * m3_face_soft * m3_skin * m3_energy * skin_hi_atten;

                // XC3 Porcelain Skin Bloom & Velvet Peach-Fuzz
                vec3 bloom_tint = mix(vec3(1.05, 0.94, 0.89), k_col, 0.42);
                shaded_irrad += bloom_tint * m3_lit * 0.12 * m3_face_soft * m3_skin * m3_energy * skin_hi_atten;
                float peach_fuzz = pow(1.0 - NdotV, 4.0);
                shaded_irrad += vec3(1.08, 0.94, 0.88) * peach_fuzz * 0.07 * m3_face_soft * m3_skin * m3_energy * mix(0.45, 1.0, k_vis) * skin_hi_atten;
            }
            // Subsurface terminator scatter (warm crimson-peach wrap around the shadow terminator)
            float comb_sss = clamp(m3_skin_sss + m3_skin_ssss * 0.35, 0.0, 1.8);
            if (comb_sss > 0.005) {
                float term_band = exp(-pow((m3_nl - 0.04) / 0.25, 2.0));
                vec3 sss_tint = vec3(1.0, 0.38, 0.20) * mix(vec3(1.0), k_col, 0.45);
                shaded_irrad += sss_tint * term_band * m3_skin * comb_sss * 0.26 * m3_energy * mix(0.35, 1.0, k_vis) * skin_hi_atten;
            }
        }

        // Directional anime shadow ramp (preserves skin cleanliness, enriches cloth shadow hue)
        if (m3_on && m3_ramp_str > 0.001 && m3_eye < 0.5) {
            float skin_prot = mix(1.0, 1.0 - clamp(0.55 * m3_skin_lift + 0.35 * m3_face_soft, 0.0, 0.90), m3_skin);
            float sh_mul = mix(1.0, 0.78, clamp(m3_back * 0.62 * m3_ramp_str * skin_prot, 0.0, 0.40));
            vec3 sh_tint = mix(vec3(1.0), mix(cool_hue, vec3(0.84, 0.90, 1.06), 0.45), clamp(m3_back * 0.24 * m3_ramp_str * skin_prot, 0.0, 0.26));
            shaded_irrad *= sh_mul * sh_tint;
        }

        // Multiply by base diffuse albedo (optional user ToonGradBuf override when toon_cfg.x > 0.5)
        vec3 base_albedo_c2 = albedo_lin;
        if (ubo.toon_cfg.x > 0.5) {
            float tu = clamp(dot(N_face_ws, k_dir) * 0.5 + 0.5, 0.0, 1.0);
            float tg_day = toon_grad_day_w(day_b);
            vec3 grad_lin = pow(max(toon_grad_color(toon_row, tu, tg_day, ubo.toon_cfg.z > 0.5), vec3(0.0)), vec3(2.2));
            base_albedo_c2 *= mix(vec3(1.0), grad_lin, clamp(ubo.toon_cfg.y, 0.0, 1.0));
        }

        vec3 diff_albedo_c2 = base_albedo_c2 * (1.0 - metal);
        vec3 diff_lit_c2 = diff_albedo_c2 * shaded_irrad;

        if (m3_on && m3_ramp_str > 0.001 && m3_cloth > 0.01 && abs(m3_cloth_sat - 1.0) > 0.005) {
            float cl_l = dot(max(diff_lit_c2, vec3(0.0)), kLumaW);
            diff_lit_c2 = max(mix(vec3(cl_l), diff_lit_c2, mix(1.0, m3_cloth_sat, m3_back * m3_cloth)), vec3(0.0));
        }

        // Track ProbeOut Stage 1 breakdown cleanly
        float direct_frac = clamp(dot(max(direct_irrad * cap_scale, vec3(0.0)), kLumaW)
                                / max(dot(max(total_irrad, vec3(0.0)), kLumaW), 1e-4), 0.0, 1.0);
        direct_lit_rgb = diff_lit_c2 * direct_frac;
        indirect_diff_rgb = diff_lit_c2 * (1.0 - direct_frac);

        // 7) Character Metal / Armor GGX + SpecGIBL + SSR (exact native primary directional light C3[13]/C3[15] + cluster lights)
        vec3 spec_c2 = vec3(0.0);
        if (is_metal) {
            float r_sq_m = rough_m_aa * rough_m_aa;
            {
                vec3 L = dubo.c3[15].xyz;
                vec3 lcol = sun_vis_c2 * dubo.c3[13].rgb;
                vec3 H_raw = L + V_cam;
                float h_len2 = dot(H_raw, H_raw);
                vec3 H = (h_len2 > 1e-8) ? (H_raw * inversesqrt(h_len2)) : N;
                float ndh = clamp(dot(N, H), 0.0, 1.0);
                float ldh = clamp(dot(L, H), 0.0, 1.0);
                float ndl = clamp(dot(N, L), 0.0, 1.0);
                float sc = native_ggx_core(ndh, ldh, r_sq_m);
                vec3 F = F0_m + one_m_F0_m * schlick5(ldh);
                metal_spec += ndl * spec_ao * F * sc * lcol;
            }
            vec3 spec_gibl_c2 = ((tex_mask & kTexSpecGibl) != 0u) ? textureLod(u_def_spec_gibl, half_uv, 0.0).rgb : vec3(0.0);
            vec2 brdf_c2 = ((tex_mask & kTexBrdfLut) != 0u) ? textureLod(u_def_brdf_lut, vec2(NdotV, rough0), 0.0).xy : vec2(1.0, 0.0);
            vec3 env_f_m = F0_m * brdf_c2.x + brdf_c2.y;
            float refl_dist_m = 1.0 - smoothstep(80.0, 260.0, linear_z);
            float ssr_a_m = (ubo.cfg2.z > 0.5) ? clamp(ssr_sample.a * ubo.cfg2.w * refl_dist_m * smooth_f * clamp(ubo.cfg9.y, 0.5, 1.5), 0.0, 1.0) : 0.0;
            vec3 env_spec_m = mix(spec_gibl_c2, max(ssr_sample.rgb, vec3(0.0)), ssr_a_m);
            spec_c2 = metal * (metal_spec + env_f_m * spec_ao * env_spec_m);
        }

        vec3 char_rgb = diff_lit_c2 + spec_c2;

        // 8) M3 Eye Jewel 2.1 (4.5d — cfg8.x toggle/strength remains authoritative per #240!)
        float eye_str = clamp(ubo.cfg8.x, 0.0, 1.5);
        float eye_floor_raw = m3_on ? max(max(sun_w, pt_w_char), 0.58) : max(max(sun_w, pt_w_char), 0.25);
        float eye_light_floor = min(eye_floor_raw, max(local_irrad_ref * 1.8, 0.08));
        if (toon_row == 1u && metal < 0.15 && linear_z < 8.0 && raw_albedo_luma > 0.015 && eye_str > 0.001) {
            float gcol_max = max(gcol.r, max(gcol.g, gcol.b));
            float gcol_min = min(gcol.r, min(gcol.g, gcol.b));
            float iris_sat = gcol_max - gcol_min;
            float iris_mask = smoothstep(0.08, 0.24, iris_sat);
            float eye_alb_l = max(dot(albedo_lin, kLumaW), 0.0);
            float pupil_w = m3_on ? (1.0 - smoothstep(0.14, 0.30, gcol_max)) : (1.0 - smoothstep(0.014, 0.070, eye_alb_l));

            float baked_dot = 0.0;
            if (m3_on && gcol_min > 0.70 && iris_mask < 0.35) {
                vec2 dot_off = ubo.dims.zw * 2.5;
                vec3 n0 = textureLod(u_gbuf_col, clamp(uv + vec2( dot_off.x, 0.0), vec2(0.0), vec2(1.0)), 0.0).rgb;
                vec3 n1 = textureLod(u_gbuf_col, clamp(uv + vec2(-dot_off.x, 0.0), vec2(0.0), vec2(1.0)), 0.0).rgb;
                vec3 n2 = textureLod(u_gbuf_col, clamp(uv + vec2(0.0,  dot_off.y), vec2(0.0), vec2(1.0)), 0.0).rgb;
                vec3 n3 = textureLod(u_gbuf_col, clamp(uv + vec2(0.0, -dot_off.y), vec2(0.0), vec2(1.0)), 0.0).rgb;
                float nb_sat = 0.25 * ((max(n0.r, max(n0.g, n0.b)) - min(n0.r, min(n0.g, n0.b)))
                                     + (max(n1.r, max(n1.g, n1.b)) - min(n1.r, min(n1.g, n1.b)))
                                     + (max(n2.r, max(n2.g, n2.b)) - min(n2.r, min(n2.g, n2.b)))
                                     + (max(n3.r, max(n3.g, n3.b)) - min(n3.r, min(n3.g, n3.b))));
                float nb_max = 0.25 * (max(n0.r, max(n0.g, n0.b)) + max(n1.r, max(n1.g, n1.b))
                                     + max(n2.r, max(n2.g, n2.b)) + max(n3.r, max(n3.g, n3.b)));
                float surrounded_by_iris = max(smoothstep(0.08, 0.22, nb_sat), 1.0 - smoothstep(0.45, 0.72, nb_max));
                baked_dot = smoothstep(0.72, 0.88, gcol_min) * surrounded_by_iris;
            }
            float sclera_w = smoothstep(0.58, 0.86, gcol_min) * (1.0 - iris_mask) * (1.0 - baked_dot);
            vec3 eye_kcol = min(k_col, vec3(1.25));
            vec3 eye_zen = min(zen, vec3(0.90));

            vec3 H_eye = normalize(k_dir + (-V_ray_ws));
            float catch1 = pow(max(dot(N_ws, H_eye), 0.0), 144.0) * (m3_on ? 0.36 : 0.48) * mix(0.55, 1.0, k_vis) * eye_light_floor;
            vec3 sky_dir2 = normalize(vec3(-k_dir.x * 0.5, 0.88, -k_dir.z * 0.5));
            vec3 H_eye2 = normalize(sky_dir2 + (-V_ray_ws));
            float catch2 = pow(max(dot(N_ws, H_eye2), 0.0), 56.0) * 0.22 * eye_light_floor;
            float wet_sheen = pow(NdotV, 16.0) * 0.09 * eye_light_floor;
            vec3 catch_col = (eye_kcol * catch1 + mix(eye_zen, vec3(1.0), 0.55) * (catch2 + wet_sheen))
                           * mix(1.0, 0.22, sclera_w) * (1.0 - baked_dot);

            float caustic_w = pow(clamp(dot(-N_ws, k_dir) * 0.5 + 0.5, 0.0, 1.0), 1.8) * smoothstep(0.05, 0.45, NdotV);
            float crescent_grad = smoothstep(0.32, 0.76, gcol_max) * smoothstep(0.14, 0.38, iris_sat);
            vec3 pure_iris = albedo_lin / max(max(albedo_lin.r, max(albedo_lin.g, albedo_lin.b)), 0.05);
            vec3 jewel_col = mix(albedo_lin, albedo_lin * (0.65 + 0.95 * pure_iris), m3_on ? 0.85 : 0.0);
            float iris_trans = mix(caustic_w, max(caustic_w * 0.75, crescent_grad * 1.45), m3_on ? 0.85 : 0.0);
            vec3 iris_caustic = jewel_col * mix(vec3(1.0), eye_kcol, 0.55) * iris_trans * iris_mask * (1.0 - pupil_w) * (1.0 - baked_dot) * (m3_on ? 1.15 : 0.92) * eye_light_floor;

            vec3 R_eye = reflect(-V_ray_ws, N_ws);
            float eye_up = clamp(R_eye.y, -1.0, 1.0);
            vec3 env_eye_sky = (eye_up >= 0.0) ? mix(hor, zen, smoothstep(0.0, 0.55, eye_up)) : mix(hor, gnd, smoothstep(0.0, 0.65, -eye_up));
            float eye_sky_vis = clamp(N_ws.y * 0.5 + 0.5, 0.0, 1.0) * mix(0.60, 1.0, ao) * mix(0.50, 1.0, sm_z);
            vec3 amb_eye = have_engine_lights ? max(ubo.engine_amb_col.rgb, vec3(0.0)) : gnd * 0.5;
            vec3 env_local_eye = amb_eye * (0.55 + 0.45 * eye_sky_vis) * mix(0.60, 1.0, day_b) + max(gi_sample.rgb, vec3(0.0)) * 0.25;
            float env_gate = smoothstep(0.18, 0.36, gcol_max) * mix(0.35, 1.0, iris_mask) * (1.0 - pupil_w);
            float eye_luma_alb = max(eye_alb_l, 0.03);
            env_local_eye *= min(1.0, (eye_luma_alb * 0.26) / max(dot(env_local_eye, kLumaW), 1e-4)) * env_gate;
            vec3 env_sky_eye = env_eye_sky * (min(1.0, (eye_luma_alb * 0.52) / max(dot(env_eye_sky, kLumaW), 1e-4)) * eye_sky_vis) * env_gate * eye_light_floor;
            float eye_f5 = 0.10 + 0.90 * pow(1.0 - NdotV, 4.5);

            vec2 eye_off = N.xy * (1.0 - NdotV) * 2.5;
            vec2 eye_uv_r = clamp(uv + eye_off * ubo.dims.zw, vec2(0.0), vec2(1.0));
            vec3 iris_shift = safe_pow3(abs(textureLod(u_gbuf_col, eye_uv_r, 0.0).rgb), gamma);
            float ring_w = clamp(dot(abs(albedo_lin - iris_shift), kLumaW) * 6.0, 0.0, 1.0) * iris_mask * (1.0 - baked_dot);
            float lid_w = smoothstep(0.08, 0.65, N_ws.y) * (1.0 - sclera_w) * (1.0 - baked_dot);
            float upper_iris_dark = iris_mask * (1.0 - crescent_grad) * (1.0 - baked_dot) * (1.0 - pupil_w);

            float est_eye_lit = dot(max(shaded_irrad, vec3(0.0)), kLumaW);
            vec3 sclera_clean = vec3(0.0);
            if (m3_on && sclera_w > 0.05) {
                float sc_sh = (1.0 - smoothstep(0.08, 0.60, est_eye_lit)) * smoothstep(0.005, 0.04, est_eye_lit);
                sclera_clean = mix(vec3(0.92, 0.96, 1.04), eye_kcol, 0.25) * albedo_lin * sc_sh * sclera_w * 0.26 * eye_light_floor;
            }
            vec3 sclera_warm = vec3(0.18, 0.10, 0.08) * sclera_w * (1.0 - day_b) * eye_light_floor;
            vec3 eye_layer = env_local_eye * clamp(ubo.eye_cfg2.x, 0.0, 2.0)
                           + env_sky_eye * eye_f5 * clamp(ubo.eye_cfg3.x, 0.0, 2.0)
                           + sclera_warm * clamp(ubo.eye_cfg2.z, 0.0, 2.0)
                           + sclera_clean
                           + iris_shift * iris_mask * (1.0 - pupil_w) * 0.12 * clamp(ubo.eye_cfg2.y, 0.0, 2.0) * eye_light_floor;

            float dist_fade = 1.0 - smoothstep(4.5, 8.0, linear_z);
            float eye_layer_w = clamp(ubo.eye_cfg3.y, 0.0, 2.0);
            catch_col *= clamp(ubo.eye_cfg3.z, 0.0, 2.0);
            vec3 eye_add = max(catch_col + iris_caustic + eye_layer, vec3(0.0)) * dist_fade;
            char_rgb *= mix(1.0, 0.58, clamp(ring_w * ubo.eye_cfg2.y * eye_layer_w, 0.0, 1.0));
            char_rgb *= mix(1.0, 0.35, clamp(pupil_w * eye_layer_w, 0.0, 1.0));
            char_rgb *= mix(1.0, m3_on ? 0.72 : 0.86, clamp(lid_w * ubo.eye_cfg2.z, 0.0, 1.0));
            if (m3_on) char_rgb *= mix(1.0, 0.78, clamp(upper_iris_dark * 0.75, 0.0, 0.75));

            float cur_eye_l = dot(max(char_rgb, vec3(0.0)), kLumaW);
            float knee = m3_on ? mix(0.42, 0.72, max(day_b, smoothstep(0.06, 0.35, cur_eye_l)))
                               : mix(0.20, 0.38, max(day_b, smoothstep(0.08, 0.35, cur_eye_l)));
            float head = m3_on ? mix(0.38, 0.65, max(day_b, smoothstep(0.06, 0.35, cur_eye_l)))
                               : mix(0.18, 0.32, max(day_b, smoothstep(0.08, 0.35, cur_eye_l)));
            vec3 over = max(eye_add - vec3(knee), vec3(0.0));
            eye_add = min(eye_add, vec3(knee)) + over / (vec3(1.0) + over / max(head, 0.05));
            float eye_light = m3_on ? mix(0.14, 1.0, max(day_b, smoothstep(0.015, 0.22, cur_eye_l)))
                                    : mix(0.10, 1.0, max(day_b, smoothstep(0.0, 0.18, cur_eye_l)));
            float eye_hi_atten = mix(1.0, 0.18, smoothstep(0.35, 0.95, cur_eye_l));
            char_rgb += eye_add * eye_str * eye_light * eye_hi_atten;
            if (m3_on && baked_dot > 0.05) {
                float dot_hi_atten = mix(1.0, 0.45, smoothstep(0.55, 1.20, cur_eye_l));
                char_rgb += vec3(0.95, 0.98, 1.05) * baked_dot * dist_fade * clamp(eye_str, 0.0, 1.2) * mix(0.65, 1.0, day_b) * eye_light * eye_light_floor * dot_hi_atten;
            }
        }

        // 9) M3 UV-Locked Anisotropic Kajiya-Kay Hair + Backlit Translucency, Cloth Sheen, Armor Boost, Rim
        if (m3_on) {
            if (m3_hair > 0.01 && m3_hair_str > 0.001 && linear_z < 22.0) {
                vec3 N_h = normalize(mix(N_ws, normalize(N_ws * vec3(0.85, 1.0, 0.85) + vec3(0.0, 0.15, 0.0)), m3_hair_stab * 0.55));
                vec3 T_raw = vec3(0.0, 1.0, 0.0) - N_h * N_h.y;
                vec3 T_h = (dot(T_raw, T_raw) > 1e-4) ? normalize(T_raw) : normalize(vec3(1.0, 0.0, 0.0) - N_h * N_h.x);
                float strand_shift = 0.0;
                float strand_gain = 1.0;
                if (m3_hair_aniso > 0.005) {
                    vec2 b_off = vec2(1.5 * ubo.dims.z, 0.0);
                    float lc = dot(gcol.rgb, kLumaW);
                    float lp = dot(textureLod(u_gbuf_col, clamp(uv + b_off, vec2(0.0), vec2(1.0)), 0.0).rgb, kLumaW);
                    float lm = dot(textureLod(u_gbuf_col, clamp(uv - b_off, vec2(0.0), vec2(1.0)), 0.0).rgb, kLumaW);
                    float s_det = clamp((lc - 0.5 * (lp + lm)) * 6.5, -0.35, 0.35);
                    strand_shift = clamp((s_det + (lc - 0.35) * 0.18) * m3_hair_aniso, -0.30, 0.30);
                    strand_gain = mix(1.0, clamp(0.76 + s_det * 1.45, 0.35, 1.50), clamp(m3_hair_aniso, 0.0, 1.0));
                }
                vec3 H_h = normalize(k_dir + (-V_ray_ws));
                vec3 T1 = normalize(T_h + N_h * (0.08 + strand_shift * 0.65));
                vec3 T2 = normalize(T_h - N_h * (0.16 - strand_shift * 0.45));
                float sin1 = sqrt(max(1.0 - pow(dot(T1, H_h), 2.0), 0.0));
                float sin2 = sqrt(max(1.0 - pow(dot(T2, H_h), 2.0), 0.0));
                float exp1 = mix(mix(56.0, 24.0, m3_hair_stab), mix(82.0, 36.0, m3_hair_stab), clamp(m3_hair_aniso, 0.0, 1.0));
                float exp2 = mix(18.0, 10.0, m3_hair_stab);
                float sp1 = pow(sin1, exp1) * smoothstep(-0.12, 0.42, dot(N_h, k_dir)) * strand_gain;
                float sp2 = pow(sin2, exp2) * smoothstep(-0.18, 0.38, dot(N_h, k_dir));
                float hf = 1.0 - smoothstep(14.0, 22.0, linear_z);
                vec3 h_col1 = mix(albedo_lin * 1.15, vec3(1.0), 0.34) * mix(vec3(1.0), k_col, 0.50);
                vec3 h_col2 = pow(max(albedo_lin, vec3(0.001)), vec3(0.88)) * k_col;
                float back_h = pow(clamp(dot(V_ray_ws, k_dir), 0.0, 1.0), 3.0) * pow(1.0 - NdotV, 2.0);
                vec3 h_back = albedo_lin * k_col * back_h * 0.34 * clamp(m3_hair_aniso, 0.0, 1.5);
                vec3 h_add = (h_col1 * sp1 * 0.20 + h_col2 * sp2 * 0.15 + h_back) * m3_hair * m3_hair_str * m3_energy * mix(0.30, 1.0, k_vis) * mix(0.30, 1.0, ao) * hf;
                char_rgb += min(h_add, vec3(0.65));
            }
            if (m3_cloth > 0.01 && m3_cloth_sheen > 0.001) {
                float sheen_f = pow(1.0 - NdotV, 3.2);
                vec3 sheen_col = mix(albedo_lin, vec3(1.0), 0.22) * mix(hor, k_col, 0.55);
                char_rgb += sheen_col * sheen_f * m3_cloth * m3_cloth_sheen * 0.24 * m3_energy * mix(0.35, 1.0, k_vis);
            }
            if (m3_metal > 0.01 && m3_armor_boost > 1.005) {
                vec3 H_m = normalize(k_dir + (-V_ray_ws));
                float m_glint = pow(max(dot(N_ws, H_m), 0.0), mix(72.0, 14.0, rough0)) * (smooth_f * smooth_f);
                char_rgb += min(F0_m * k_col * m_glint * m3_metal * (m3_armor_boost - 1.0) * 0.45 * m3_energy * mix(0.30, 1.0, k_vis), vec3(1.2));
            }
            if (m3_rim_str > 0.001 && m3_eye < 0.5) {
                vec2 rdir = normalize(vec2(N.x, -N.y) + vec2(1e-4, 0.0));
                float rscale = max(ubo.dims.y / 720.0, 1.0);
                float roff = clamp(m3_rim_w * rscale * (4.0 / max(linear_z, 1.5)), 1.0, m3_rim_w * rscale * 1.5);
                vec2 ruv = clamp(uv + rdir * ubo.dims.zw * roff, vec2(0.0), vec2(1.0));
                float sz = textureLod(u_lin_depth, ruv, 0.0).r;
                float sil = smoothstep(0.06, 0.30, (sz - center_z) / max(center_z, 0.5));
                float rmask = pow(1.0 - NdotV, 3.2) * 0.35 + sil * pow(1.0 - NdotV, 1.3) * 1.10;
                float k_align = smoothstep(-0.25, 0.55, m3_nl);
                vec3 rcol = mix(mix(hor, zen, 0.25) * 0.65, k_col * 0.90, clamp(m3_energy, 0.25, 1.0));
                char_rgb += rcol * clamp(rmask, 0.0, 1.3) * mix(0.25, 1.0, k_align) * mix(0.30, 1.0, k_vis) * m3_rim_str * 0.45 * m3_energy;
            }
        }

        // 10) Character Core Crystal Micro-Refraction (4.6)
        if (ubo.cfg11.y > 0.001 && linear_z < 35.0) {
            float c_max = max(gcol.r, max(gcol.g, gcol.b));
            float c_min = min(gcol.r, min(gcol.g, gcol.b));
            float c_sat = (c_max - c_min) / max(c_max, 1e-4);
            float cur_l = dot(max(char_rgb, vec3(0.0)), kLumaW);
            bool is_char_crystal = char_skin < 0.15
                                && toon_row != 1u && toon_row != 122u && toon_row != 123u && toon_row != 4u
                                && rough0 < 0.45 && metal < 0.35
                                && c_sat > 0.28 && (cur_l > 0.18 || gcol.a > 0.15);
            if (is_char_crystal) {
                float cry_str = clamp(ubo.cfg11.y, 0.0, 1.5) * (1.0 - smoothstep(20.0, 35.0, linear_z));
                float cry_fres = pow(1.0 - NdotV, 3.0);
                float refr_px = clamp((1.5 + 2.5 * cry_fres) * (8.0 / max(linear_z, 2.5)), 0.5, 4.0);
                vec2 refr_off = N.xy * ubo.dims.zw * refr_px;
                vec2 uv_r = clamp(uv - refr_off * 1.15, vec2(0.0), vec2(1.0));
                vec2 uv_b = clamp(uv - refr_off * 0.85, vec2(0.0), vec2(1.0));
                if (abs(textureLod(u_lin_depth, uv_r, 0.0).r - center_z) < max(center_z * 0.18, 0.25)) {
                    vec3 refr_col = vec3(textureLod(u_orig_hdr, uv_r, 0.0).r,
                                         orig.g,
                                         textureLod(u_orig_hdr, uv_b, 0.0).b);
                    char_rgb = mix(char_rgb, refr_col, clamp((0.20 + 0.35 * cry_fres) * cry_str, 0.0, 0.55));
                }
                vec3 cry_caustic = min(max(char_rgb, vec3(0.0)), vec3(1.5)) * (0.18 + 0.32 * cry_fres) * cry_str;
                vec3 H_cry = normalize(sun_dir_ws + (-V_ray_ws));
                float cry_glint = pow(max(dot(N_ws, H_cry), 0.0), 96.0) * 0.65 * mix(0.35, 1.0, sun_w);
                char_rgb += cry_caustic + mix(hor, vec3(1.0), 0.5) * sun_tint * (cry_glint * cry_str);
            }
        }

        lit_rgb = char_rgb;
    }
    // =========================================================================
    // Class 3: Core Crystal / Glass Refraction (Walter 2007 Single-Pass + SSR + M3 Accessory Boost)
    // =========================================================================
    else {
        float ndv_abs = abs(dot(N, V_ray));
        float ndv_pos = clamp(dot(N, V_cam), 0.0, 1.0);
        float trans_rough = clamp(1.0 - getc.b, 0.0, 1.0);
        float eta_inv = 1.0 / (metal * 0.8 + 1.2);
        vec3 absorb = mix(vec3(1.0), albedo_lin, clamp(gdep.w, 0.0, 1.0));
        vec3 trans_col = albedo_lin * absorb;
        float eff_cs = (ubo.cfg1.z > 0.5 && ubo.cfg0.y > 0.001) ? mix(1.0, cs, clamp(ubo.cfg0.y, 0.0, 1.0)) : 1.0;

        vec3 local_accum = vec3(0.0);
        for (uint i = 0u; i < pt_cnt; ++i) {
            uint li = unpack_s2(list_off + i);
            PointLight pl = cl.pt[li];
            vec3 to_l = pl.pos_rad.xyz - view_pos;
            float dist2 = dot(to_l, to_l);
            float dist = sqrt(dist2);
            float att = safe_pow(1.0 - clamp(dist * pl.att_params.x, 0.0, 1.0), pl.att_params.w);
            if (att <= 0.0 || dist2 <= 1e-8) continue;
            vec3 L = to_l * inversesqrt(dist2);
            vec3 H = normalize(L + V_cam);
            float r_loc = clamp(rough0 + pl.att_params.z, 0.0, 1.0);
            float a2 = (r_loc * r_loc) * (r_loc * r_loc);
            float refl = native_c3_refl(ndv_abs, clamp(dot(N, L), 0.0, 1.0), clamp(dot(N, H), 0.0, 1.0), clamp(dot(L, H), 0.0, 1.0), a2);
            float tr_loc = clamp(rough0 + trans_rough + pl.att_params.z, 0.001, 0.999);
            float tr_a2 = (tr_loc * tr_loc) * (tr_loc * tr_loc);
            float trans = native_c3_trans(N, V_ray, L, eta_inv, tr_a2);
            local_accum += att * (vec3(refl) + trans_col * trans) * pl.col_inner.rgb;
        }

        uint spt_base = list_off + pt_cnt;
        for (uint i = 0u; i < spt_cnt; ++i) {
            uint li = unpack_s2(spt_base + i);
            SpotLight sl = cl.spt[li];
            vec3 to_l = sl.pos_rad.xyz - view_pos;
            float dist2 = dot(to_l, to_l);
            float dist = sqrt(dist2);
            float att = safe_pow(1.0 - clamp(dist * sl.dir_invrad.w, 0.0, 1.0), sl.cone_params.w);
            if (att <= 0.0 || dist2 <= 1e-8) continue;
            vec3 L = to_l * inversesqrt(dist2);
            float cone = clamp((dot(L, sl.dir_invrad.xyz) - sl.cone_params.x) * sl.cone_params.y, 0.0, 1.0);
            float w = att * cone * cone;
            if (w <= 0.0) continue;
            vec3 H = normalize(L + V_cam);
            float r_loc = clamp(rough0 + sl.cone_params.z, 0.0, 1.0);
            float a2 = (r_loc * r_loc) * (r_loc * r_loc);
            float refl = native_c3_refl(ndv_abs, clamp(dot(N, L), 0.0, 1.0), clamp(dot(N, H), 0.0, 1.0), clamp(dot(L, H), 0.0, 1.0), a2);
            float tr_loc = clamp(rough0 + trans_rough + sl.cone_params.z, 0.001, 0.999);
            float tr_a2 = (tr_loc * tr_loc) * (tr_loc * tr_loc);
            float trans = native_c3_trans(N, V_ray, L, eta_inv, tr_a2);
            local_accum += w * (vec3(refl) + trans_col * trans) * sl.col_inner.rgb;
        }

        float sun_shadow = ((tex_mask & kTexShadowMask) != 0u) ? textureLod(u_def_shadow_mask, half_uv, 0.0).x : 1.0;
        vec3 L0 = dubo.c3[15].xyz;
        vec3 H0_raw = L0 + V_cam;
        float h0_len2 = dot(H0_raw, H0_raw);
        vec3 H0 = (h0_len2 > 1e-8) ? (H0_raw * inversesqrt(h0_len2)) : N;
        float a2_0 = (rough0 * rough0) * (rough0 * rough0);
        float refl0 = native_c3_refl(ndv_abs, clamp(dot(N, L0), 0.0, 1.0), clamp(dot(N, H0), 0.0, 1.0), clamp(dot(L0, H0), 0.0, 1.0), a2_0);
        float tr0 = clamp(rough0 + trans_rough, 0.001, 0.999);
        float trans0 = native_c3_trans(N, V_ray, L0, eta_inv, (tr0 * tr0) * (tr0 * tr0));

        direct_lit_rgb = local_accum + (sun_shadow * eff_cs * dubo.c3[13].rgb) * (vec3(refl0) + trans_col * trans0);

        vec2 brdf_r = ((tex_mask & kTexBrdfLut) != 0u) ? textureLod(u_def_brdf_lut, vec2(ndv_pos, rough0), 0.0).xy : vec2(1.0, 0.0);
        vec2 brdf_t = ((tex_mask & kTexBrdfLut) != 0u) ? textureLod(u_def_brdf_lut, vec2(1.0, trans_rough), 0.0).xy : vec2(1.0, 0.0);
        vec3 diff_gibl = ((tex_mask & kTexDiffGibl) != 0u) ? textureLod(u_def_diff_gibl, half_uv, 0.0).rgb : vec3(0.0);
        vec3 spec_gibl = ((tex_mask & kTexSpecGibl) != 0u) ? textureLod(u_def_spec_gibl, half_uv, 0.0).rgb : vec3(0.0);
        float env_r = brdf_r.x * 0.08 + brdf_r.y;
        float env_t = (brdf_t.x + brdf_t.y) * ((0.1 + 0.9 * schlick5(ndv_pos)) + (1.0 - env_r));

        vec3 ssgi_c3 = (ubo.cfg1.w > 0.5 && ubo.cfg2.x > 0.001) ? max(gi_sample.rgb, vec3(0.0)) * ubo.cfg2.x * 0.5 : vec3(0.0);
        float smooth_c3 = clamp(1.0 - rough0, 0.0, 1.0);
        float ssr_a_c3 = (ubo.cfg2.z > 0.5) ? clamp(ssr_sample.a * ubo.cfg2.w * smooth_c3 * (1.0 - smoothstep(60.0, 200.0, linear_z)), 0.0, 1.0) : 0.0;
        vec3 env_spec_c3 = mix(spec_gibl, max(ssr_sample.rgb, vec3(0.0)), ssr_a_c3);

        indirect_diff_rgb = trans_col * (diff_gibl + ssgi_c3) * env_t;
        lit_rgb = direct_lit_rgb + indirect_diff_rgb + env_spec_c3 * env_r;

        // M3 near-field character metallic accessories (mat_class == 3, e.g. flags=0x03 B=128 m0=1.0)
        if (ubo.gen2_char_cfg0.x > 0.5 && metal > 0.45 && linear_z < 20.0) {
            float m3_ab = clamp(ubo.gen2_char_cfg2.x, 0.5, 2.5);
            if (m3_ab > 1.005) {
                vec3 H_acc = normalize(sun_dir_ws + (-V_ray_ws));
                float m_glint = pow(max(dot(N_ws, H_acc), 0.0), mix(72.0, 14.0, rough0)) * (smooth_c3 * smooth_c3);
                lit_rgb += min(albedo_lin * sun_tint * m_glint * (m3_ab - 1.0) * 0.45 * max(sun_w, 0.25), vec3(1.2));
            }
        }
        eff_emissive = gcol.a * trans_rough;
    }
