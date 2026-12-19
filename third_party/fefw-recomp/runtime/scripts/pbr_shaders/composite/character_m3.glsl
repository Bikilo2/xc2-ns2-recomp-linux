    // 4.5) Single-Source Character Shading: Official XC2 ToonGrad (mode 1), Layered Eye, and Gen-2 M3 Sub-Materials
    // (Retired Gen-1 relink_mode block and Gen-1 4.5e Pyra/Mythra-only angel ring.)
    if (!is_clay && mat_id == 2u) {
        uint toon_row = uint(getc.b * 256.0);
        float pt_w_char = clamp(best_pt_score * 3.5, 0.0, 1.0) * (1.0 - smoothstep(0.05, 0.30, sun_w));
        float day_b = smoothstep(0.08, 0.30, sun_w);
        vec3 d_key_col = mix(vec3(1.0), clamp(sun_tint, vec3(0.75), vec3(1.35)), 0.75);
        vec3 n_key_dir = normalize(mix((ubo.cfg9.w > 0.001 && ubo.engine_sun_dir.y > 0.08) ? eng_sun_d : vec3(0.15, 0.85, 0.50), best_pt_dir_ws, pt_w_char));
        vec3 n_key_col = mix(max(ubo.engine_sun_col.rgb, vec3(0.35, 0.50, 0.78)), best_pt_col, pt_w_char);
        vec3 k_dir_raw = normalize(mix(n_key_dir, eng_sun_d, day_b));
        // XC3 CEDEC 2022: clamp character key-light elevation to +/-40 deg (|y| <= 0.6428) to prevent harsh overhead socket/nose shadows
        vec3 k_dir = (ubo.gen2_char_cfg0.x > 0.5)
            ? normalize(vec3(k_dir_raw.x, clamp(k_dir_raw.y, -0.6428, 0.6428), k_dir_raw.z))
            : k_dir_raw;
        vec3 k_col = mix(n_key_col, d_key_col, day_b);
        float d_vis = have_sm ? (sun_vis * mix(1.0, cs, 0.35)) : mix(1.0, cs, 0.35);
        float n_vis = mix(mix(0.55, 1.0, cs), mix(0.30, 1.0, cs), pt_w_char);
        float k_vis = mix(n_vis, d_vis, day_b);
        float eye_light_floor = (ubo.gen2_char_cfg0.x > 0.5)
            ? max(max(sun_w, pt_w_char), 0.58)
            : max(max(sun_w, pt_w_char), 0.25);

        // 4.5a) Official XC2 toon gradient (mode 1 finished-rgb multiply; mode 2 already applied to albedo_lin above)
        if (ubo.toon_cfg.x > 0.5 && ubo.toon_cfg.x < 1.5) {
            uint trow = uint(clamp(floor(getc.b * 255.0 + 0.5), 0.0, 255.0));
            float tu = clamp(dot(N_ws, k_dir) * 0.5 + 0.5, 0.0, 1.0);
            float tg_day = toon_grad_day_w(day_b);
            vec3 grad_lin = pow(max(toon_grad_color(trow, tu, tg_day, ubo.toon_cfg.z > 0.5), vec3(0.0)), vec3(2.2));
            out_rgb *= mix(vec3(1.0), grad_lin, clamp(ubo.toon_cfg.y, 0.0, 1.0));
        }

        // 4.5d) Eye Jewel 2.1 (AO/CS-exempt Sclera Clarity + maxRGB Pupil Lock + Lower-Iris Crescent + HDR10 Baked Sparkle)
        bool m3_eye_boost = (ubo.gen2_char_cfg0.x > 0.5);
        // The eye toggle and master strength (cfg8.x = 0 when eye_enable is false) must remain authoritative.
        // M3 only selects the Eye Jewel style; it must not pin the strength to 1.0 when the user turns it down/off (#240).
        float eye_str = clamp(ubo.cfg8.x, 0.0, 1.5);
        if (toon_row == 1u && metalness < 0.15 && center_z < 8.0 && raw_albedo_luma > 0.015 && eye_str > 0.001) {
            float gcol_max = max(gcol.r, max(gcol.g, gcol.b));
            float gcol_min = min(gcol.r, min(gcol.g, gcol.b));
            float iris_sat = gcol_max - gcol_min;
            float iris_mask = smoothstep(0.08, 0.24, iris_sat);
            float eye_alb_l = max(dot(albedo_lin, luma_w), 0.0);
            // True black pupil is dark in ALL channels (maxRGB), preventing red/blue/amber irises from being misclassified as pupil
            float pupil_w = m3_eye_boost
                ? (1.0 - smoothstep(0.14, 0.30, gcol_max))
                : (1.0 - smoothstep(0.014, 0.070, eye_alb_l));

            // Separate baked iris white catchlight dot from broad sclera using 4 tiny neighbors
            float baked_dot = 0.0;
            if (m3_eye_boost && gcol_min > 0.70 && iris_mask < 0.35) {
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

            // Restrained dynamic cornea catchlight so it complements (never fights) the game's baked iris white dot
            vec3 H_eye = normalize(k_dir + (-V_ray_ws));
            float catch1 = pow(max(dot(N_ws, H_eye), 0.0), 144.0) * (m3_eye_boost ? 0.36 : 0.48) * mix(0.55, 1.0, k_vis) * eye_light_floor;
            vec3 sky_dir2 = normalize(vec3(-k_dir.x * 0.5, 0.88, -k_dir.z * 0.5));
            vec3 H_eye2 = normalize(sky_dir2 + (-V_ray_ws));
            float catch2 = pow(max(dot(N_ws, H_eye2), 0.0), 56.0) * 0.22 * eye_light_floor;
            float wet_sheen = pow(NdotV, 16.0) * 0.09 * eye_light_floor;
            vec3 catch_col = (eye_kcol * catch1 + mix(eye_zen, vec3(1.0), 0.55) * (catch2 + wet_sheen))
                           * mix(1.0, 0.22, sclera_w) * (1.0 - baked_dot);

            // Lower-iris translucent jewel crescent: maxRGB-driven so red/amber/gold/blue irises all glow like translucent gems
            float caustic_w = pow(clamp(dot(-N_ws, k_dir) * 0.5 + 0.5, 0.0, 1.0), 1.8)
                            * smoothstep(0.05, 0.45, NdotV);
            float crescent_grad = smoothstep(0.32, 0.76, gcol_max) * smoothstep(0.14, 0.38, iris_sat);
            // Boost chroma purity of the iris color (self-colored internal scatter)
            vec3 pure_iris = albedo_lin / max(max(albedo_lin.r, max(albedo_lin.g, albedo_lin.b)), 0.05);
            vec3 jewel_col = mix(albedo_lin, albedo_lin * (0.65 + 0.95 * pure_iris), m3_eye_boost ? 0.85 : 0.0);
            float iris_trans = mix(caustic_w, max(caustic_w * 0.75, crescent_grad * 1.45), m3_eye_boost ? 0.85 : 0.0);
            vec3 iris_caustic = jewel_col * mix(vec3(1.0), eye_kcol, 0.55) * iris_trans * iris_mask * (1.0 - pupil_w) * (1.0 - baked_dot) * (m3_eye_boost ? 1.15 : 0.92) * eye_light_floor;

            // 1) Cornea environment (Model B: engine ambient + local GI + luma-clamped sky probe Fresnel; SSR is 0 on convex front eyes)
            vec3 R_eye = reflect(-V_ray_ws, N_ws);
            float eye_up = clamp(R_eye.y, -1.0, 1.0);
            vec3 env_eye_sky = (eye_up >= 0.0)
                ? mix(hor, zen, smoothstep(0.0, 0.55, eye_up))
                : mix(hor, gnd, smoothstep(0.0, 0.65, -eye_up));
            float eye_sky_vis = clamp(N_ws.y * 0.5 + 0.5, 0.0, 1.0) * mix(0.60, 1.0, clamp(ao, 0.0, 1.0));
            if (have_sm) eye_sky_vis *= mix(0.50, 1.0, sun_vis);
            vec3 amb_eye = have_engine_lights ? max(ubo.engine_amb_col.rgb, vec3(0.0)) : gnd * 0.5;
            vec3 env_local_eye = amb_eye * (0.55 + 0.45 * eye_sky_vis) * mix(0.60, 1.0, day_b)
                               + max(gi_sample.rgb, vec3(0.0)) * 0.25;
            float env_gate = smoothstep(0.18, 0.36, gcol_max) * mix(0.35, 1.0, iris_mask) * (1.0 - pupil_w);
            float eye_luma_alb = max(eye_alb_l, 0.03);
            float env_local_l = max(dot(env_local_eye, luma_w), 1e-4);
            env_local_eye *= min(1.0, (eye_luma_alb * 0.26) / env_local_l) * env_gate;
            float env_sky_l = max(dot(env_eye_sky, luma_w), 1e-4);
            vec3 env_sky_eye = env_eye_sky * (min(1.0, (eye_luma_alb * 0.52) / env_sky_l) * eye_sky_vis) * env_gate;
            float eye_f5 = 0.10 + 0.90 * pow(1.0 - clamp(NdotV, 0.0, 1.0), 4.5);

            // 2) Iris refraction & limbal ring + upper-lid depth contrast
            vec2 eye_off = N_vs.xy * (1.0 - clamp(NdotV, 0.0, 1.0)) * 2.5;
            vec2 eye_uv_r = clamp(uv + eye_off * ubo.dims.zw, vec2(0.0), vec2(1.0));
            vec3 iris_shift = pow(max(textureLod(u_gbuf_col, eye_uv_r, 0.0).rgb, vec3(0.0)), vec3(2.2));
            vec3 iris_edge = abs(albedo_lin - iris_shift);
            float ring_w = clamp(dot(iris_edge, luma_w) * 6.0, 0.0, 1.0) * iris_mask * (1.0 - baked_dot);
            float lid_w = smoothstep(0.08, 0.65, N_ws.y) * (1.0 - sclera_w) * (1.0 - baked_dot);
            // Upper-iris dark band reinforcement (Mio-style upper-dark vs lower-glowing depth contrast)
            float upper_iris_dark = iris_mask * (1.0 - crescent_grad) * (1.0 - baked_dot) * (1.0 - pupil_w);

            // 3) Clean luminous sclera in shade/night (never muddy grey, never glowing flashlight)
            vec3 sclera_clean = vec3(0.0);
            if (m3_eye_boost && sclera_w > 0.05) {
                float sc_sh = (1.0 - smoothstep(0.08, 0.60, est_lit)) * smoothstep(0.005, 0.04, est_lit);
                sclera_clean = mix(vec3(0.92, 0.96, 1.04), eye_kcol, 0.25) * albedo_lin * sc_sh * sclera_w * 0.26 * eye_light_floor;
            }
            vec3 sclera_warm = vec3(0.18, 0.10, 0.08) * sclera_w * (1.0 - day_b);

            vec3 eye_layer = env_local_eye * clamp(ubo.eye_cfg2.x, 0.0, 2.0)
                           + env_sky_eye * eye_f5 * clamp(ubo.eye_cfg3.x, 0.0, 2.0)
                           + sclera_warm * clamp(ubo.eye_cfg2.z, 0.0, 2.0)
                           + sclera_clean
                           + iris_shift * iris_mask * (1.0 - pupil_w) * 0.12 * clamp(ubo.eye_cfg2.y, 0.0, 2.0);

            float dist_fade = 1.0 - smoothstep(4.5, 8.0, center_z);
            const float eye_layer_w = clamp(ubo.eye_cfg3.y, 0.0, 2.0);
            catch_col *= clamp(ubo.eye_cfg3.z, 0.0, 2.0);
            vec3 eye_add = max(catch_col + iris_caustic + eye_layer, vec3(0.0)) * dist_fade;
            out_rgb *= mix(1.0, 0.58, clamp(ring_w * ubo.eye_cfg2.y * eye_layer_w, 0.0, 1.0));
            out_rgb *= mix(1.0, 0.35, clamp(pupil_w * eye_layer_w, 0.0, 1.0));
            out_rgb *= mix(1.0, m3_eye_boost ? 0.72 : 0.86, clamp(lid_w * ubo.eye_cfg2.z, 0.0, 1.0));
            if (m3_eye_boost) {
                out_rgb *= mix(1.0, 0.78, clamp(upper_iris_dark * 0.75, 0.0, 0.75));
            }
            // HDR10-aware shoulder curve: keeps sclera controlled while giving lower-iris crescent genuine jewel brilliance
            float knee = m3_eye_boost
                ? mix(0.42, 0.72, max(day_b, smoothstep(0.06, 0.35, raw_scene_luma)))
                : mix(0.20, 0.38, max(day_b, smoothstep(0.08, 0.35, raw_scene_luma)));
            float head = m3_eye_boost
                ? mix(0.38, 0.65, max(day_b, smoothstep(0.06, 0.35, raw_scene_luma)))
                : mix(0.18, 0.32, max(day_b, smoothstep(0.08, 0.35, raw_scene_luma)));
            vec3 over = max(eye_add - vec3(knee), vec3(0.0));
            eye_add = min(eye_add, vec3(knee)) + over / (vec3(1.0) + over / max(head, 0.05));
            // Preserve crisp eye brilliance even in night / forest shade, while attenuating additive boost under bright torches/sun
            float cur_eye_l = dot(max(out_rgb, vec3(0.0)), luma_w);
            float eye_light = m3_eye_boost
                ? mix(0.55, 1.0, max(day_b, smoothstep(0.02, 0.16, cur_eye_l)))
                : mix(0.10, 1.0, max(day_b, smoothstep(0.0, 0.18, cur_eye_l)));
            float eye_hi_atten = mix(1.0, 0.18, smoothstep(0.35, 0.95, cur_eye_l));
            out_rgb += eye_add * eye_str * eye_light * eye_hi_atten;
            // HDR10 wet-glass sparkle on baked iris catchlight white dot (feeds 5-Mip Karis Soft Bloom cleanly)
            if (m3_eye_boost && baked_dot > 0.05) {
                float dot_hi_atten = mix(1.0, 0.45, smoothstep(0.55, 1.20, cur_eye_l));
                out_rgb += vec3(0.95, 0.98, 1.05) * baked_dot * dist_fade * clamp(eye_str, 0.0, 1.2) * mix(0.65, 1.0, day_b) * dot_hi_atten;
            }
        }

        // 4.5f) Gen-2 M3 Stylized Character Sub-Material Pass (single source for hair/skin/cloth/metal/rim)
        if (ubo.gen2_char_cfg0.x > 0.5) {
            Gen2CharSubmat sm = pbr_eval_char_submat(mat_id, flags, toon_row, roughness, metalness, center_z, raw_albedo_luma, char_metal, char_skin);
            float m3_eye = sm.eye;
            float m3_hair = sm.hair;
            float m3_metal = sm.metal;
            float m3_skin = sm.skin;
            float m3_cloth = sm.cloth;

            float m3_skin_sss = clamp(ubo.gen2_char_cfg0.z, 0.0, 1.5);
            float m3_skin_lift = clamp(ubo.gen2_char_cfg0.w, 0.0, 1.0);
            float m3_hair_str = clamp(ubo.gen2_char_cfg1.x, 0.0, 1.5);
            float m3_hair_stab = clamp(ubo.gen2_char_cfg1.y, 0.0, 1.0);
            float m3_cloth_sheen = clamp(ubo.gen2_char_cfg1.z, 0.0, 1.5);
            float m3_cloth_sat = clamp(ubo.gen2_char_cfg1.w, 0.8, 1.5);
            float m3_armor_boost = clamp(ubo.gen2_char_cfg2.x, 0.5, 2.5);
            float m3_ramp_str = clamp(ubo.gen2_char_cfg2.y, 0.0, 1.2);
            float m3_rim_str = clamp(ubo.gen2_char_cfg2.z, 0.0, 1.5);
            float m3_rim_w = clamp(ubo.gen2_char_cfg2.w, 0.5, 2.0);
            float m3_cs_boost = clamp(ubo.gen2_char_cfg3.x, 0.0, 1.0);
            float m3_skin_ssss = clamp(ubo.gen2_char_cfg3.y, 0.0, 1.5);
            float m3_hair_aniso = clamp(ubo.gen2_char_cfg3.z, 0.0, 1.5);
            float m3_face_soft = clamp(ubo.gen2_char_cfg3.w, 0.0, 1.0);

            // XC3 CEDEC 2022: 4-tap depth/skin-gated smoothed face normal for clean, sweeping anime shadow terminators
            vec3 N_face = N_ws;
            if (m3_skin > 0.05 && m3_eye < 0.5 && m3_face_soft > 0.005 && center_z < 12.0) {
                float fn_px = clamp(2.2 * (2.6 / max(center_z, 0.7)) * (ubo.dims.y / 1080.0), 1.0, 4.5);
                const vec2 kFnOff[4] = vec2[4](vec2(1.0, 1.0), vec2(-1.0, 1.0), vec2(1.0, -1.0), vec2(-1.0, -1.0));
                vec3 n_acc = N_ws * 1.5;
                float fz_tol = max(center_z * 0.020, 0.022);
                for (int fi = 0; fi < 4; ++fi) {
                    vec2 fuv = clamp(uv + kFnOff[fi] * fn_px * ubo.dims.zw, vec2(0.0), vec2(1.0));
                    float fz = textureLod(u_lin_depth, fuv, 0.0).r;
                    if (abs(fz - center_z) > fz_tol) continue;
                    vec4 f_etc = textureLod(u_gbuf_etc, fuv, 0.0);
                    uint f_fl = uint(f_etc.a * 255.0 + 0.1);
                    if ((f_fl & 3u) != 2u || uint(f_etc.b * 256.0) == 1u || (f_fl & 0x40u) != 0u) continue;
                    n_acc += vs_to_ws(unpack_normal(textureLod(u_gbuf_nom, fuv, 0.0).rg));
                }
                N_face = normalize(mix(N_ws, normalize(n_acc), m3_face_soft * 0.72 * m3_skin));
            }

            float m3_nl = dot(N_face, k_dir);
            float m3_lit = smoothstep(-0.18, 0.38, m3_nl) * k_vis;
            float m3_back = 1.0 - m3_lit;
            float m3_energy = max(max(sun_w, pt_w_char * 0.85), 0.22);

            // (a0) Cross-bilateral Screen-Space Skin Subsurface Diffusion (Jimenez-style irradiance-only SSSS)
            // Softens harsh facial/skin shadow boundaries while keeping hand-painted anime blush/lines razor sharp.
            // Strictly depth- & skin-gated so eyes (row 1), brows/lashes, hair (0x40), metal, and background never bleed.
            if (m3_skin > 0.05 && m3_eye < 0.5 && m3_skin_ssss > 0.005 && center_z < 14.0) {
                float sss_fade = 1.0 - smoothstep(9.0, 14.0, center_z);
                float sss_px = clamp((1.6 + 2.6 * m3_skin_ssss) * (2.6 / max(center_z, 0.7)) * (ubo.dims.y / 1080.0), 0.75, 7.5);
                const vec2 kSssOff[8] = vec2[8](
                    vec2( 0.45,  0.15), vec2(-0.15,  0.45), vec2(-0.45, -0.15), vec2( 0.15, -0.45),
                    vec2( 0.92, -0.38), vec2( 0.38,  0.92), vec2(-0.92,  0.38), vec2(-0.38, -0.92)
                );
                vec3 c_irrad = max(scene.rgb, vec3(0.0)) / max(albedo_lin, vec3(0.04));
                vec3 irrad_acc = c_irrad * vec3(1.25);
                vec3 w_acc = vec3(1.25);
                float z_tol = max(center_z * 0.022, 0.025);
                float c_luma = dot(gcol.rgb, luma_w);
                for (int si = 0; si < 8; ++si) {
                    vec2 suv = clamp(uv + kSssOff[si] * sss_px * ubo.dims.zw, vec2(0.0), vec2(1.0));
                    float sz = textureLod(u_lin_depth, suv, 0.0).r;
                    float dz = abs(sz - center_z) / z_tol;
                    if (dz > 2.5) continue;
                    vec4 s_etc = textureLod(u_gbuf_etc, suv, 0.0);
                    uint s_flags = uint(s_etc.a * 255.0 + 0.1);
                    uint s_mid = s_flags & 3u;
                    uint s_row = uint(s_etc.b * 256.0);
                    if (s_mid != 2u || s_row == 1u || (s_flags & 0x40u) != 0u || s_etc.r > 0.12) continue;
                    vec3 s_gcol = textureLod(u_gbuf_col, suv, 0.0).rgb;
                    float s_luma = dot(s_gcol, luma_w);
                    // Reject dark eyebrows/eyelashes/lip lines/collars from bleeding into skin
                    if (s_gcol.r < 0.30 || (s_gcol.r - s_gcol.g) < -0.01 || abs(s_luma - c_luma) > 0.28) continue;
                    float z_w = exp(-dz * dz);
                    vec3 s_alb = pow(max(s_gcol, vec3(0.0)), vec3(2.2));
                    vec3 s_scn = max(textureLod(u_scene, suv, 0.0).rgb, vec3(0.0));
                    vec3 s_irrad = min(s_scn / max(s_alb, vec3(0.04)), vec3(4.0));
                    vec3 prof = (si < 4) ? vec3(0.85, 0.56, 0.36) : vec3(0.65, 0.22, 0.10);
                    vec3 w_rgb = prof * z_w;
                    irrad_acc += s_irrad * w_rgb;
                    w_acc += w_rgb;
                }
                vec3 sss_lit = (irrad_acc / max(w_acc, vec3(1e-4))) * albedo_lin;
                float sss_blend = clamp(m3_skin * m3_skin_ssss * 0.46 * sss_fade, 0.0, 0.68);
                out_rgb = mix(out_rgb, sss_lit, sss_blend);
            }

            // (a1) Facial / Skin Shadow Softening + XC3 2-Light Cool Shadow Fill + Skin Bloom + Velvet Peach-Fuzz
            float cur_skin_l = dot(max(out_rgb, vec3(0.0)), luma_w);
            float skin_hi_atten = mix(1.0, 0.12, smoothstep(0.45, 1.05, cur_skin_l));
            if (m3_skin > 0.05 && m3_eye < 0.5 && m3_face_soft > 0.005) {
                float sh_band = (1.0 - smoothstep(0.08, 0.68, est_lit)) * smoothstep(0.01, 0.06, est_lit);
                vec3 warm_lift = mix(vec3(1.0), vec3(1.22, 1.11, 1.06), clamp(sh_band * m3_face_soft * m3_skin * 0.62, 0.0, 0.62));
                out_rgb *= warm_lift;
                // XC3 2-Light Toon Shading: apply clean cool sky/moonlight directional fill onto the shadow side of the primary key light
                vec3 k_dir2 = normalize(vec3(-k_dir.x, 0.48, -k_dir.z));
                float fill2 = smoothstep(-0.10, 0.65, dot(N_face, k_dir2)) * m3_back;
                vec3 fill2_col = mix(cool_hue, mix(hor, zen, 0.35), 0.45) * albedo_lin;
                out_rgb += fill2_col * fill2 * 0.14 * m3_face_soft * m3_skin * max(m3_energy, 0.30) * skin_hi_atten;
                // XC3 Skin Bloom: gentle sunlit porcelain diffusion on key-lit skin (attenuated under bright torches/sun)
                vec3 skin_bloom_col = albedo_lin * mix(vec3(1.05, 0.94, 0.89), k_col, 0.42);
                out_rgb += skin_bloom_col * m3_lit * 0.13 * m3_face_soft * m3_skin * m3_energy * skin_hi_atten;
                float peach_fuzz = pow(1.0 - clamp(NdotV, 0.0, 1.0), 4.0);
                out_rgb += albedo_lin * vec3(1.08, 0.94, 0.88) * peach_fuzz * 0.08 * m3_face_soft * m3_skin * m3_energy * mix(0.45, 1.0, k_vis) * skin_hi_atten;
            }

            // (a) Directional anime shadow ramp + skin shadow cleanliness + cloth shadow saturation
            if (m3_ramp_str > 0.001 && m3_eye < 0.5) {
                float skin_prot = mix(1.0, 1.0 - clamp(0.55 * m3_skin_lift + 0.35 * m3_face_soft, 0.0, 0.90), m3_skin);
                float sh_mul = mix(1.0, 0.76, clamp(m3_back * 0.65 * m3_ramp_str * skin_prot, 0.0, 0.42));
                vec3 sh_tint = mix(vec3(1.0), mix(cool_hue, vec3(0.84, 0.90, 1.06), 0.45), clamp(m3_back * 0.25 * m3_ramp_str * skin_prot, 0.0, 0.28));
                out_rgb *= sh_mul * sh_tint;
                if (m3_cloth > 0.01 && abs(m3_cloth_sat - 1.0) > 0.005) {
                    float cl_l = dot(max(out_rgb, vec3(0.0)), luma_w);
                    out_rgb = max(mix(vec3(cl_l), out_rgb, mix(1.0, m3_cloth_sat, m3_back * m3_cloth)), vec3(0.0));
                }
            }

            // (b) Character contact shadow grounding (stronger on cloth/armor, gentle on skin/eyes)
            if (m3_cs_boost > 0.001 && ubo.cfg1.z > 0.5 && m3_eye < 0.5) {
                float cs_w = mix(1.0, 0.30 * (1.0 - 0.45 * m3_face_soft), m3_skin) * m3_cs_boost;
                out_rgb *= mix(1.0, cs, clamp(cs_w * 0.65, 0.0, 0.65));
            }

            // (c) Skin terminator SSS (warm translucent scattering strictly gated to skin, attenuated on already-bright skin)
            if (m3_skin > 0.01 && m3_skin_sss > 0.001) {
                float term_band = exp(-pow((m3_nl - 0.04) / 0.24, 2.0));
                vec3 sss_col = albedo_lin * vec3(1.0, 0.36, 0.18) * mix(vec3(1.0), k_col, 0.45);
                out_rgb += sss_col * term_band * m3_skin * m3_skin_sss * 0.30 * m3_energy * mix(0.35, 1.0, k_vis) * skin_hi_atten;
            }

            // (d) UV-Locked Anisotropic Strand Kajiya-Kay + Backlit Hair Translucency (horizontal SNN omitted per handover 205 §798)
            if (m3_hair > 0.01 && m3_hair_str > 0.001 && center_z < 22.0) {
                vec3 N_h = normalize(mix(N_ws, normalize(N_ws * vec3(0.85, 1.0, 0.85) + vec3(0.0, 0.15, 0.0)), m3_hair_stab * 0.55));
                vec3 T_raw = vec3(0.0, 1.0, 0.0) - N_h * N_h.y;
                vec3 T_h = (dot(T_raw, T_raw) > 1e-4) ? normalize(T_raw) : normalize(vec3(1.0, 0.0, 0.0) - N_h * N_h.x);

                // UV-locked texture-driven strand shift: extracts hand-painted hair strand detail from gcol with zero swimming
                float strand_shift = 0.0;
                float strand_gain = 1.0;
                if (m3_hair_aniso > 0.005) {
                    vec2 b_off = vec2(1.5 * ubo.dims.z, 0.0);
                    float lc = dot(gcol.rgb, luma_w);
                    float lp = dot(textureLod(u_gbuf_col, clamp(uv + b_off, vec2(0.0), vec2(1.0)), 0.0).rgb, luma_w);
                    float lm = dot(textureLod(u_gbuf_col, clamp(uv - b_off, vec2(0.0), vec2(1.0)), 0.0).rgb, luma_w);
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
                float nl_g = smoothstep(-0.12, 0.42, dot(N_h, k_dir));
                float sp1 = pow(sin1, exp1) * nl_g * strand_gain;
                float sp2 = pow(sin2, exp2) * smoothstep(-0.18, 0.38, dot(N_h, k_dir));
                float hf = 1.0 - smoothstep(14.0, 22.0, center_z);
                vec3 h_col1 = mix(albedo_lin * 1.15, vec3(1.0), 0.34) * mix(vec3(1.0), k_col, 0.50);
                vec3 h_col2 = pow(max(albedo_lin, vec3(0.001)), vec3(0.88)) * k_col;
                // Backlit hair translucency when sun/key is behind character (XC3 CEDEC 2022)
                float back_h = pow(clamp(dot(V_ray_ws, k_dir), 0.0, 1.0), 3.0) * pow(1.0 - clamp(NdotV, 0.0, 1.0), 2.0);
                vec3 h_back = albedo_lin * k_col * back_h * 0.34 * clamp(m3_hair_aniso, 0.0, 1.5);
                vec3 h_add = (h_col1 * sp1 * 0.20 + h_col2 * sp2 * 0.15 + h_back) * m3_hair * m3_hair_str * m3_energy * mix(0.30, 1.0, k_vis) * mix(0.30, 1.0, ao) * hf;
                out_rgb += min(h_add, vec3(0.65));
            }

            // (e) Cloth soft grazing Fresnel sheen
            if (m3_cloth > 0.01 && m3_cloth_sheen > 0.001) {
                float sheen_f = pow(1.0 - clamp(NdotV, 0.0, 1.0), 3.2);
                vec3 sheen_col = mix(albedo_lin, vec3(1.0), 0.22) * mix(hor, k_col, 0.55);
                out_rgb += sheen_col * sheen_f * m3_cloth * m3_cloth_sheen * 0.24 * m3_energy * mix(0.35, 1.0, k_vis);
            }

            // (f) Armor / Metal character accessory specular boost
            if (m3_metal > 0.01 && abs(m3_armor_boost - 1.0) > 0.005) {
                vec3 H_m = normalize(k_dir + (-V_ray_ws));
                float ndh = max(dot(N_ws, H_m), 0.0);
                float m_glint = pow(ndh, mix(72.0, 14.0, eff_rough)) * (smooth_f * smooth_f);
                vec3 m_add = F0 * k_col * m_glint * m3_metal * max(m3_armor_boost - 1.0, 0.0) * 0.45 * m3_energy * mix(0.30, 1.0, k_vis);
                out_rgb += min(m_add, vec3(1.2));
            }

            // (g) Directional depth-gated anime rim light
            if (m3_rim_str > 0.001 && m3_eye < 0.5) {
                vec2 rdir = normalize(vec2(N_vs.x, -N_vs.y) + vec2(1e-4, 0.0));
                float rscale = max(ubo.dims.y / 720.0, 1.0);
                float roff = clamp(m3_rim_w * rscale * (4.0 / max(center_z, 1.5)), 1.0, m3_rim_w * rscale * 1.5);
                vec2 ruv = clamp(uv + rdir * ubo.dims.zw * roff, vec2(0.0), vec2(1.0));
                float sz = textureLod(u_lin_depth, ruv, 0.0).r;
                float sil = smoothstep(0.06, 0.30, (sz - center_z) / max(center_z, 0.5));
                float rmask = pow(1.0 - NdotV, 3.2) * 0.35 + sil * pow(1.0 - NdotV, 1.3) * 1.10;
                float k_align = smoothstep(-0.25, 0.55, m3_nl);
                vec3 rcol = mix(mix(hor, zen, 0.25) * 0.65, k_col * 0.90, clamp(m3_energy, 0.25, 1.0));
                out_rgb += rcol * clamp(rmask, 0.0, 1.3) * mix(0.25, 1.0, k_align) * mix(0.30, 1.0, k_vis) * m3_rim_str * 0.45 * m3_energy;
            }
        }
    }

    // 4.5f-ext) Gen-2 M3 Character Metallic Accessories (mat_id == 3, e.g. flags=0x03 B=128 m0=1.000; near-field only so distant crystals stay excluded)
    if (!is_clay && ubo.gen2_char_cfg0.x > 0.5 && mat_id == 3u && metalness > 0.45 && center_z < 20.0) {
        float m3_ab = clamp(ubo.gen2_char_cfg2.x, 0.5, 2.5);
        if (m3_ab > 1.005) {
            float pt_w_acc = clamp(best_pt_score * 3.5, 0.0, 1.0) * (1.0 - smoothstep(0.05, 0.30, sun_w));
            vec3 acc_kdir = normalize(mix(mix(vec3(0.15, 0.85, 0.50), best_pt_dir_ws, pt_w_acc), eng_sun_d, smoothstep(0.08, 0.30, sun_w)));
            vec3 acc_kcol = mix(mix(max(ubo.engine_sun_col.rgb, vec3(0.35, 0.50, 0.78)), best_pt_col, pt_w_acc), vec3(1.0), smoothstep(0.08, 0.30, sun_w));
            vec3 H_acc = normalize(acc_kdir + (-V_ray_ws));
            float m_glint = pow(max(dot(N_ws, H_acc), 0.0), mix(72.0, 14.0, eff_rough)) * (smooth_f * smooth_f);
            float acc_e = max(max(sun_w, pt_w_acc * 0.85), 0.22);
            out_rgb += min(F0 * acc_kcol * m_glint * (m3_ab - 1.0) * 0.45 * acc_e, vec3(1.2));
        }
    }

    // 4.6) Character Core Crystal Micro-Refraction (mat_id == 2 only; world water/crystal owned solely by M4 4.7c)
    if (!is_clay && ubo.cfg11.y > 0.001 && center_z < 35.0 && mat_id == 2u) {
        uint toon_row_c = uint(getc.b * 256.0);
        float c_max = max(gcol.r, max(gcol.g, gcol.b));
        float c_min = min(gcol.r, min(gcol.g, gcol.b));
        float c_sat = (c_max - c_min) / max(c_max, 1e-4);
        bool is_char_crystal = char_skin < 0.15
                            && toon_row_c != 1u && toon_row_c != 122u && toon_row_c != 123u && toon_row_c != 4u
                            && roughness < 0.45 && metalness < 0.35
                            && c_sat > 0.28 && raw_scene_luma > 0.18 && est_lit > 1.15;
        if (is_char_crystal) {
            float cry_str = clamp(ubo.cfg11.y, 0.0, 1.5) * (1.0 - smoothstep(20.0, 35.0, center_z));
            float cry_fres = pow(1.0 - NdotV, 3.0);
            float refr_px = clamp((1.5 + 2.5 * cry_fres) * (8.0 / max(center_z, 2.5)), 0.5, 4.0);
            vec2 refr_off = N_vs.xy * ubo.dims.zw * refr_px;
            vec2 uv_r = clamp(uv - refr_off * 1.15, vec2(0.0), vec2(1.0));
            vec2 uv_b = clamp(uv - refr_off * 0.85, vec2(0.0), vec2(1.0));
            float z_ref = textureLod(u_lin_depth, uv_r, 0.0).r;
            if (abs(z_ref - center_z) < max(center_z * 0.18, 0.25)) {
                vec3 refr_col = vec3(textureLod(u_scene, uv_r, 0.0).r,
                                     scene.g,
                                     textureLod(u_scene, uv_b, 0.0).b);
                out_rgb = mix(out_rgb, refr_col, clamp((0.20 + 0.35 * cry_fres) * cry_str, 0.0, 0.55));
            }
            vec3 cry_caustic = min(max(scene.rgb, vec3(0.0)), vec3(1.5)) * (0.18 + 0.32 * cry_fres) * cry_str;
            vec3 H_cry = normalize(sun_dir_ws + (-V_ray_ws));
            float cry_glint = pow(max(dot(N_ws, H_cry), 0.0), 96.0) * 0.65 * mix(0.35, 1.0, sun_w);
            out_rgb += cry_caustic + mix(hor, vec3(1.0), 0.5) * sun_tint * (cry_glint * cry_str);
        }
    }
