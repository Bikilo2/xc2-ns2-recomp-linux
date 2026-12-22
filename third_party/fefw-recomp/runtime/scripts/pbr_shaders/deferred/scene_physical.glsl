    // =========================================================================
    // Phase B4 Branch A: Scene Physical PBR (mat_class in {0, 1, 4})
    // True single-pass energy-conserving deferred PBR:
    //   Pre-lighting M1/M4 material & micro-normal detail -> 256-cluster + dir GGX
    //   -> split-sum (1 - env_f)*(DiffGIBL + SSGI) + env_f*spec_ao*mix(SpecGIBL+SkyIBL, SSR).
    // Retires legacy post-process delight, g2_dedup, top-8 pt_pbr overlay, and mix*0.65.
    // =========================================================================
    {
        float eff_rough = gm.r1;
        float eff_metal = gm.m1;
        float spec_scale = gm.spec_scale;
        float one_m_metal = 1.0 - eff_metal;
        vec3 diff_albedo = albedo_lin * one_m_metal;

        // R3-A: authoritative native Deferred Water marker written by fb989ad91197db5f / e375276fd912a7ab into RT1.w low nibble.
        bool is_def_water = ((flags & 0x0Fu) == 9u);
        bool r3_water_on = is_def_water && (ubo.gen2_world_cfg0.x > 0.5) && (ubo.gen2_water_cfg0.x > 0.5);
        float w_refl_str = clamp(ubo.gen2_water_cfg0.y, 0.0, 1.5);
        float w_glint_str = clamp(ubo.gen2_water_cfg0.z, 0.0, 1.5);
        float w_clarity_sss = clamp(ubo.gen2_water_cfg0.w, 0.0, 1.5);
        if (r3_water_on) {
            eff_rough = clamp(eff_rough, 0.035, 0.22);
        }

        // 1) Single-Source Wetness (M4 weather wetness owns rain; native C3[19..21] covers local waterfall/cave wet zones)
        // §1122 Phase 3: authoritative Semantic Material ID disambiguation for foliage vs rock/metal/architecture (0 = legacy fallback).
        bool sem_is_foliage = (sem_id == 6u || sem_id == 7u);
        bool sem_not_foliage = (sem_id == 1u || sem_id == 2u || sem_id == 3u || sem_id == 4u ||
                                sem_id == 5u || sem_id == 8u || sem_id == 13u || sem_id == 15u || sem_id == 17u);
        bool m4_is_foliage = sem_is_foliage || (!sem_not_foliage && ((mat_class == 4u) || (mat_id == 0u && (flags & 0x04u) != 0u)));
        Gen2M4WetResult m4w = pbr_eval_m4_wetness(flags, mat_id, eff_rough, eff_metal, N_ws.y, linear_z);
        m4_wet_mask = m4w.wet_mask;
        eff_rough = m4w.eff_rough;
        diff_albedo *= m4w.albedo_mul;

        if (has_wet && m4_wet_mask < 0.01) {
            // Exact native Class 1/0/4 Wet fallback (matches cbf4f58f38db7955.frag: puddle factor = ETC.b * C3[21].y)
            float puddle_f = (mat_class == 1u) ? (getc.b * dubo.c3[21].y) : 0.0;
            float wet_w = (mat_class == 1u)
                ? clamp(puddle_f + dubo.c3[20].x, 0.0, 1.0)
                : clamp((dot(N, dubo.c3[19].xyz) - dubo.c3[19].w) * dubo.c3[21].y * dubo.c3[20].x, 0.0, 1.0);
            float w_r = clamp((eff_rough - dubo.c3[20].y) * dubo.c3[21].x, 0.0, 1.0) * one_m_metal * (dubo.c3[20].z - 1.0);
            eff_rough = clamp((w_r * wet_w * dubo.c3[20].w + 1.0) * (eff_rough - 0.04) + 0.04, 0.04, 0.995);
            diff_albedo *= clamp(1.0 + wet_w * w_r, 0.25, 1.0);
            if (puddle_f > 1e-4) {
                N = normalize(mix(N, dubo.c3[19].xyz, clamp(puddle_f, 0.0, 1.0)));
                N_ws = vs_to_ws(N);
                R_ws = reflect(V_ray_ws, N_ws);
            }
        }

        // 2) Pre-Lighting World Detail (modifies albedo, roughness, and actual shading normal N BEFORE lighting!)
        if (!r3_water_on && have_world_pos && eff_metal < 0.25 && linear_z < 380.0 && ubo.cfg10.y > 0.001) {
            float mac_fade = smoothstep(0.8, 3.5, linear_z) * (1.0 - smoothstep(220.0, 380.0, linear_z))
                           * smoothstep(0.18, 0.45, gm.r1)
                           * mix(0.45, 1.0, smoothstep(0.10, 0.75, abs(N_ws.y)));
            if (mac_fade > 0.005) {
                float n0 = vnoise2(world_pos.xz * 0.06);
                float n1 = vnoise2(world_pos.xz * 0.19 + vec2(17.3, 9.1));
                float m_val = clamp(((n0 * 0.62 + n1 * 0.38) - 0.5) * 3.0, -1.0, 1.0);
                float mac_str = clamp(ubo.cfg10.y, 0.0, 1.5) * mac_fade;
                float luma_mod = 1.0 + m_val * 0.26 * mac_str;
                vec3 tint_mod = mix(vec3(0.91, 0.98, 1.08), vec3(1.09, 1.02, 0.91), m_val * 0.5 + 0.5);
                diff_albedo *= clamp(tint_mod * luma_mod, vec3(0.68), vec3(1.36));
                eff_rough = clamp(eff_rough - m_val * 0.14 * mac_str, 0.04, 0.995);
            }
        }

        float rock_tri_cov = 0.0;
        vec3 rock_glint_add = vec3(0.0);
        // §1122 Phase 3: when Semantic Material ID is stamped, restrict M4 Rock Triplanar strictly to geological/masonry classes
        // (eliminates the ~52% false-positive misfire on grass/foliage, wood, snow, metal, and water).
        bool sem_allow_rock_tri = (sem_id == 0u) || (sem_id == 1u || sem_id == 4u || sem_id == 15u || sem_id == 17u);
        if (!r3_water_on && have_world_pos && sem_allow_rock_tri && ubo.gen2_world_cfg0.x > 0.5 &&
            (ubo.gen2_world_cfg3.y > 0.005 || ubo.gen2_world_cfg3.z > 0.005) &&
            eff_metal < 0.30 && linear_z < 210.0) {
            float rough_gate = smoothstep(0.28, 0.52, gm.r1);
            float emis_gate  = 1.0 - smoothstep(0.10, 0.35, gcol.a);
            float foam_gate  = 1.0 - smoothstep(0.68, 0.90, dot(gcol.rgb, kLumaW));
            float dist_fade  = smoothstep(0.25, 0.90, linear_z) * (1.0 - smoothstep(135.0, 210.0, linear_z));
            float cliff_w    = 1.0 - smoothstep(0.32, 0.80, abs(N_ws.y));
            float surf_w     = mix(0.82, 1.0, cliff_w);
            if (m4_is_foliage) {
                float green_ex = gcol.g - max(gcol.r, gcol.b);
                float grass_skip = smoothstep(0.012, 0.08, green_ex) * smoothstep(0.18, 0.55, N_ws.y);
                surf_w = mix(0.78 * (1.0 - grass_skip), 0.96, cliff_w) * (1.0 - grass_skip * 0.92);
            }
            float rock_w = dist_fade * rough_gate * emis_gate * foam_gate * surf_w;
            if (rock_w > 0.01) {
                float tri_str   = clamp(ubo.gen2_world_cfg3.y, 0.0, 1.5);
                float slope_str = clamp(ubo.gen2_world_cfg3.z, 0.0, 1.5);
                float px_world = max(linear_z * max(ubo.proj_xy.x * ubo.dims.z, ubo.proj_xy.y * ubo.dims.w) * 2.0, 1e-4);
                float w0 = 1.0 - smoothstep(0.18, 0.45, 0.72 * px_world);
                float w1 = 1.0 - smoothstep(0.18, 0.45, 1.65 * px_world);
                float w2 = 1.0 - smoothstep(0.18, 0.45, 5.20 * px_world);

                vec3 tw = pow(max(abs(N_ws) - 0.15, vec3(0.0)), vec3(4.0));
                tw /= max(tw.x + tw.y + tw.z, 1e-4);
                vec3 grad_ws = vec3(0.0);
                float rock_h = 0.0;
                if (tw.x > 0.04) {
                    vec3 rx = rock_plane_eval(world_pos.zy, vec2(0.48, 0.72), w0, w1, w2);
                    rock_h += rx.x * tw.x;
                    grad_ws += vec3(0.0, rx.z, rx.y) * tw.x;
                }
                if (tw.y > 0.04) {
                    vec3 ry = rock_plane_eval(world_pos.xz + vec2(11.3, 5.7), vec2(0.56, 0.56), w0, w1, w2);
                    rock_h += ry.x * tw.y;
                    grad_ws += vec3(ry.y, 0.0, ry.z) * tw.y;
                }
                if (tw.z > 0.04) {
                    vec3 rz = rock_plane_eval(world_pos.xy + vec2(23.1, 19.4), vec2(0.48, 0.72), w0, w1, w2);
                    rock_h += rz.x * tw.z;
                    grad_ws += vec3(rz.y, rz.z, 0.0) * tw.z;
                }

                vec3 alb_grad_ws = vec3(0.0);
                float alb_cavity = 0.0;
                float alb_detail = 0.0;
                float alb_dist_w = 1.0 - smoothstep(45.0, 110.0, linear_z);
                if (tri_str > 0.005 && alb_dist_w > 0.01) {
                    vec2 step_a = ubo.dims.zw * 1.25;
                    float z_tol_a = max(linear_z * 0.04, 0.15);
                    vec2 uvR = clamp(uv + vec2( step_a.x, 0.0), vec2(0.0), vec2(1.0));
                    vec2 uvL = clamp(uv - vec2( step_a.x, 0.0), vec2(0.0), vec2(1.0));
                    vec2 uvD = clamp(uv + vec2(0.0,  step_a.y), vec2(0.0), vec2(1.0));
                    vec2 uvU = clamp(uv - vec2(0.0,  step_a.y), vec2(0.0), vec2(1.0));
                    float Lc = dot(gcol.rgb, kLumaW);
                    float Lr = (abs(textureLod(u_lin_depth, uvR, 0.0).r - center_z) < z_tol_a) ? dot(textureLod(u_gbuf_col, uvR, 0.0).rgb, kLumaW) : Lc;
                    float Ll = (abs(textureLod(u_lin_depth, uvL, 0.0).r - center_z) < z_tol_a) ? dot(textureLod(u_gbuf_col, uvL, 0.0).rgb, kLumaW) : Lc;
                    float Ld = (abs(textureLod(u_lin_depth, uvD, 0.0).r - center_z) < z_tol_a) ? dot(textureLod(u_gbuf_col, uvD, 0.0).rgb, kLumaW) : Lc;
                    float Lu = (abs(textureLod(u_lin_depth, uvU, 0.0).r - center_z) < z_tol_a) ? dot(textureLod(u_gbuf_col, uvU, 0.0).rgb, kLumaW) : Lc;
                    float dLx = (Lr - Ll) * 0.5;
                    float dLy = (Ld - Lu) * 0.5;
                    alb_detail = clamp((abs(dLx) + abs(dLy)) * 8.0, 0.0, 1.0) * alb_dist_w;
                    alb_cavity = clamp(Lc - 0.25 * (Lr + Ll + Ld + Lu), -0.22, 0.22) * alb_dist_w;
                    vec3 cam_R = vs_to_ws(vec3(1.0, 0.0, 0.0));
                    vec3 cam_U = vs_to_ws(vec3(0.0, 1.0, 0.0));
                    alb_grad_ws = (cam_R * dLx - cam_U * dLy) * (3.8 * alb_dist_w);
                }

                vec3 N_orig = N_ws;
                vec3 combined_grad = grad_ws * mix(1.0, 0.58, alb_detail) + alb_grad_ws;
                vec3 tang_grad = clamp(combined_grad - N_orig * dot(combined_grad, N_orig), vec3(-1.8), vec3(1.8));
                float eff_tri = tri_str * rock_w;
                vec3 N_rock = normalize(N_orig - tang_grad * (0.85 * eff_tri));
                N_ws = N_rock;
                N = ws_to_vs(N_ws);
                R_ws = reflect(V_ray_ws, N_ws);
                rock_tri_cov = clamp(eff_tri, 0.0, 1.0);

                // Cavity micro-AO + gentle sky-facing delta directly in albedo & roughness (direct sun/cluster GGX now uses perturbed N!).
                float cav_total = clamp(rock_h * 1.45 + alb_cavity * 2.2, -0.65, 0.65);
                float d_sky = (N_rock.y - N_orig.y) * 0.35;
                diff_albedo *= clamp(1.0 + (cav_total * 0.45 + d_sky) * eff_tri, 0.58, 1.38);

                float ridge_mask = smoothstep(-0.04, 0.26, cav_total);
                eff_rough = mix(eff_rough, max(eff_rough * 0.52, 0.28), ridge_mask * rock_tri_cov * 0.72);
                eff_rough = clamp(eff_rough + max(-cav_total, 0.0) * 0.12 * eff_tri, 0.08, 0.995);

                if (slope_str > 0.005) {
                    float eff_slope = slope_str * rock_w;
                    float patch_n = vnoise2(world_pos.xz * 0.14 + vec2(4.2, 8.9)) * 0.65
                                  + vnoise2(world_pos.xz * 0.42 + vec2(7.1, 3.3)) * 0.35;
                    float damp_w = clamp(ubo.gen2_world_cfg0.y, 0.0, 1.0);
                    float ledge_w = smoothstep(0.40, 0.82, N_rock.y)
                                  * smoothstep(0.30, 0.72, patch_n - cav_total * 0.35);
                    float gnd_green = clamp((gnd.g - max(gnd.r, gnd.b)) * 7.0 + 0.18, 0.0, 1.0);
                    vec3 moss_tint = mix(vec3(0.68, 0.73, 0.78), vec3(0.58, 0.78, 0.54), max(gnd_green, damp_w * 0.35));
                    diff_albedo *= mix(vec3(1.0), moss_tint, ledge_w * clamp(eff_slope * 0.52, 0.0, 0.68));
                    eff_rough = mix(eff_rough, max(eff_rough * 0.60, 0.22), ledge_w * clamp(eff_slope * (0.28 + 0.55 * damp_w), 0.0, 0.75));

                    float seam_w = smoothstep(0.04, -0.26, rock_h) * cliff_w;
                    diff_albedo *= (1.0 - seam_w * clamp(eff_slope * 0.46, 0.0, 0.55));
                    float base_damp = max(damp_w, 0.32);
                    float streak_warp = (vnoise2(vec2((world_pos.x - world_pos.z) * 0.22, world_pos.y * 0.18)) - 0.5) * 1.4;
                    float streak_n = vnoise2(vec2((world_pos.x + world_pos.z) * 0.55 + streak_warp, world_pos.y * 0.14));
                    float wet_cliff = cliff_w * base_damp * smoothstep(0.38, 0.78, streak_n) * clamp(eff_slope, 0.0, 1.2);
                    diff_albedo *= (1.0 - wet_cliff * 0.24);
                    eff_rough = mix(eff_rough, max(eff_rough * 0.45, 0.14), wet_cliff * 0.70);
                    vec3 rk_env = mix(hor, zen, clamp(R_ws.y * 0.5 + 0.5, 0.0, 1.0));
                    float rk_fres = pow(1.0 - max(dot(N_rock, -V_ray_ws), 0.0), 3.5);
                    rock_glint_add += rk_env * rk_fres * 0.14 * wet_cliff;
                }
            }
        }

        // M4 Grass & Foliage (mat_class == 4 / 0x04,0x84 / sem_id == GrassFoliage) tuft relief & root stratification BEFORE lighting
        float m4_veg_w = 0.0;
        float m4_veg_tip = 0.5;
        if (ubo.gen2_world_cfg0.x > 0.5 && m4_is_foliage && sem_id != 7u && eff_metal < 0.25 && linear_z < 150.0) {
            float veg_chroma = smoothstep(0.018, 0.090, gcol.g - max(gcol.r * 0.92, gcol.b * 0.96));
            if (sem_id == 6u) veg_chroma = max(veg_chroma, 0.85); // Phase 3: shaded/autumn grass still gets tuft relief
            float veg_rough_g = smoothstep(0.24, 0.48, gm.r1);
            float veg_emis_g  = 1.0 - smoothstep(0.10, 0.35, gcol.a);
            float veg_foam_g  = 1.0 - smoothstep(0.70, 0.90, dot(gcol.rgb, kLumaW));
            m4_veg_w = veg_chroma * veg_rough_g * veg_emis_g * veg_foam_g;
            float base_tip = clamp(smoothstep(0.28, 0.88, ao) * mix(0.65, 1.0, cs), 0.0, 1.0);
            m4_veg_tip = base_tip;

            float veg_dep_str = clamp(ubo.gen2_world_cfg3.w, 0.0, 1.5);
            if (have_world_pos && veg_dep_str > 0.005 && m4_veg_w > 0.01 && linear_z < 130.0) {
                float veg_dist = smoothstep(0.20, 0.75, linear_z) * (1.0 - smoothstep(75.0, 130.0, linear_z));
                float eff_veg = veg_dep_str * m4_veg_w * veg_dist * (1.0 - rock_tri_cov * 0.85);
                if (eff_veg > 0.01) {
                    float px_world_v = max(linear_z * max(ubo.proj_xy.x * ubo.dims.z, ubo.proj_xy.y * ubo.dims.w) * 2.0, 1e-4);
                    float gw0 = 1.0 - smoothstep(0.18, 0.45, 1.15 * px_world_v);
                    float gw1 = 1.0 - smoothstep(0.18, 0.45, 3.80 * px_world_v);
                    vec3 gt = grass_tuft_eval(world_pos.xz, gw0, gw1);
                    vec3 tuft_grad_ws = vec3(gt.y, 0.0, gt.z);

                    vec3 veg_alb_grad = vec3(0.0);
                    float veg_alb_cav = 0.0;
                    float veg_alb_det = 0.0;
                    float veg_alb_dist = 1.0 - smoothstep(28.0, 62.0, linear_z);
                    if (veg_alb_dist > 0.01) {
                        vec2 step_v = ubo.dims.zw * 1.15;
                        float z_tol_v = max(linear_z * 0.035, 0.12);
                        vec2 uvR = clamp(uv + vec2( step_v.x, 0.0), vec2(0.0), vec2(1.0));
                        vec2 uvL = clamp(uv - vec2( step_v.x, 0.0), vec2(0.0), vec2(1.0));
                        vec2 uvD = clamp(uv + vec2(0.0,  step_v.y), vec2(0.0), vec2(1.0));
                        vec2 uvU = clamp(uv - vec2(0.0,  step_v.y), vec2(0.0), vec2(1.0));
                        float Lc = dot(gcol.rgb, kLumaW);
                        float Lr = (abs(textureLod(u_lin_depth, uvR, 0.0).r - center_z) < z_tol_v) ? dot(textureLod(u_gbuf_col, uvR, 0.0).rgb, kLumaW) : Lc;
                        float Ll = (abs(textureLod(u_lin_depth, uvL, 0.0).r - center_z) < z_tol_v) ? dot(textureLod(u_gbuf_col, uvL, 0.0).rgb, kLumaW) : Lc;
                        float Ld = (abs(textureLod(u_lin_depth, uvD, 0.0).r - center_z) < z_tol_v) ? dot(textureLod(u_gbuf_col, uvD, 0.0).rgb, kLumaW) : Lc;
                        float Lu = (abs(textureLod(u_lin_depth, uvU, 0.0).r - center_z) < z_tol_v) ? dot(textureLod(u_gbuf_col, uvU, 0.0).rgb, kLumaW) : Lc;
                        float dLx = (Lr - Ll) * 0.5;
                        float dLy = (Ld - Lu) * 0.5;
                        veg_alb_det = clamp((abs(dLx) + abs(dLy)) * 7.5, 0.0, 1.0) * veg_alb_dist;
                        veg_alb_cav = clamp(Lc - 0.25 * (Lr + Ll + Ld + Lu), -0.20, 0.20) * veg_alb_dist;
                        vec3 cam_R = vs_to_ws(vec3(1.0, 0.0, 0.0));
                        vec3 cam_U = vs_to_ws(vec3(0.0, 1.0, 0.0));
                        veg_alb_grad = (cam_R * dLx - cam_U * dLy) * (3.2 * veg_alb_dist);
                    }

                    vec3 N_veg_orig = N_ws;
                    vec3 comb_vgrad = tuft_grad_ws * mix(1.0, 0.55, veg_alb_det) + veg_alb_grad;
                    vec3 tang_vgrad = clamp(comb_vgrad - N_veg_orig * dot(comb_vgrad, N_veg_orig), vec3(-1.35), vec3(1.35));
                    N_ws = normalize(N_veg_orig - tang_vgrad * (0.52 * eff_veg));
                    N = ws_to_vs(N_ws);
                    R_ws = reflect(V_ray_ws, N_ws);
                    rock_tri_cov = max(rock_tri_cov, clamp(eff_veg, 0.0, 1.0));

                    float micro_h = clamp(gt.x * 1.55 + veg_alb_cav * 2.4, -0.55, 0.55);
                    m4_veg_tip = clamp(base_tip * 0.45 + (micro_h * 0.5 + 0.5) * 0.55, 0.0, 1.0);
                    // Drive root crevice shading from local tuft micro-height (not raw screen-space AO) to avoid double-darkening meadows.
                    float root_w = smoothstep(0.10, -0.40, micro_h);
                    vec3 root_mul = mix(vec3(1.0), vec3(0.80, 0.86, 0.82), clamp(root_w * eff_veg * 0.45, 0.0, 0.30));
                    vec3 tip_tint = mix(vec3(1.0), vec3(1.06, 1.09, 0.94), smoothstep(0.50, 0.92, m4_veg_tip) * clamp(eff_veg * sun_w * 0.55, 0.0, 0.55));
                    diff_albedo *= root_mul * tip_tint;
                }
            }
        }

        // <22 m Micro-Normals (smoothly yields where M4 Rock/Grass triplanar is active)
        if (!r3_water_on && have_world_pos && eff_metal < 0.45 && linear_z < 22.0 && ubo.cfg10.z > 0.001 && rock_tri_cov < 0.95) {
            float micro_fade = (1.0 - smoothstep(10.0, 22.0, linear_z)) * smoothstep(0.25, 0.90, linear_z)
                             * smoothstep(0.15, 0.42, gm.r1) * (1.0 - rock_tri_cov * 0.90);
            if (micro_fade > 0.005) {
                vec3 tw = pow(abs(N_ws), vec3(4.0));
                tw /= max(tw.x + tw.y + tw.z, 1e-4);
                const float m_scale = 3.5;
                const float m_eps = 0.05;
                const float inv_eps = 1.0 / m_eps;
                vec3 grad_ws = vec3(0.0);
                float h_avg = 0.0;
                if (tw.x > 0.08) {
                    vec2 p_x = world_pos.yz * m_scale;
                    float hc = vnoise2(p_x) * 0.74 + vnoise2(p_x * 3.0) * 0.26;
                    float hy = vnoise2(p_x + vec2(m_eps, 0.0)) * 0.74 + vnoise2((p_x + vec2(m_eps, 0.0)) * 3.0) * 0.26;
                    float hz = vnoise2(p_x + vec2(0.0, m_eps)) * 0.74 + vnoise2((p_x + vec2(0.0, m_eps)) * 3.0) * 0.26;
                    grad_ws += vec3(0.0, (hc - hy) * inv_eps, (hc - hz) * inv_eps) * tw.x;
                    h_avg += hc * tw.x;
                }
                if (tw.y > 0.08) {
                    vec2 p_y = world_pos.xz * m_scale + vec2(11.3, 5.7);
                    float hc = vnoise2(p_y) * 0.74 + vnoise2(p_y * 3.0) * 0.26;
                    float hx = vnoise2(p_y + vec2(m_eps, 0.0)) * 0.74 + vnoise2((p_y + vec2(m_eps, 0.0)) * 3.0) * 0.26;
                    float hz = vnoise2(p_y + vec2(0.0, m_eps)) * 0.74 + vnoise2((p_y + vec2(0.0, m_eps)) * 3.0) * 0.26;
                    grad_ws += vec3((hc - hx) * inv_eps, 0.0, (hc - hz) * inv_eps) * tw.y;
                    h_avg += hc * tw.y;
                }
                if (tw.z > 0.08) {
                    vec2 p_z = world_pos.xy * m_scale + vec2(23.1, 19.4);
                    float hc = vnoise2(p_z) * 0.74 + vnoise2(p_z * 3.0) * 0.26;
                    float hx = vnoise2(p_z + vec2(m_eps, 0.0)) * 0.74 + vnoise2((p_z + vec2(m_eps, 0.0)) * 3.0) * 0.26;
                    float hy = vnoise2(p_z + vec2(0.0, m_eps)) * 0.74 + vnoise2((p_z + vec2(0.0, m_eps)) * 3.0) * 0.26;
                    grad_ws += vec3((hc - hx) * inv_eps, (hc - hy) * inv_eps, 0.0) * tw.z;
                    h_avg += hc * tw.z;
                }
                vec3 tang_grad = clamp(grad_ws - N_ws * dot(grad_ws, N_ws), vec3(-1.5), vec3(1.5));
                float micro_str = clamp(ubo.cfg10.z, 0.0, 1.5) * micro_fade;
                N_ws = normalize(N_ws + tang_grad * (0.42 * micro_str));
                N = ws_to_vs(N_ws);
                R_ws = reflect(V_ray_ws, N_ws);
                diff_albedo *= clamp(1.0 + (h_avg - 0.5) * 0.22 * micro_str, 0.80, 1.22);
            }
        }

        // Recompute NdotV after all normal perturbations (§1116 invariant).
        float NdotV = clamp(dot(N, V_cam), 0.0, 1.0);

        // 3) Single-Source Physical Occlusion: Multi-Bounce XeGTAO cleanly replaces t447 TSSAO (ZERO delight needed!)
        // §1122 Phase 3 & issue #266: attenuate screen-space XeGTAO & Contact Shadows on thin grass/foliage cards
        // (adjacent blades look like deep walls in 2.5D depth, previously darkening meadows by ~44%), and restore the
        // matching native TSSAO weight (1 - eff_gtao_w) on foliage so grass keeps 100% conserved AO and blends naturally
        // with the terrain instead of losing ~55% AO when XeGTAO is enabled.
        float fol_ao_scale = m4_is_foliage ? 0.35 : 1.0;
        float fol_cs_scale = m4_is_foliage ? 0.50 : 1.0;
        float eff_gtao_w = (ubo.cfg1.y > 0.5 && ubo.cfg0.x > 0.001)
            ? clamp(ubo.cfg0.x * fol_ao_scale, 0.0, 1.0)
            : 0.0;
        float eff_tssao_w = m4_is_foliage ? clamp(1.0 - eff_gtao_w, 0.0, 1.0) : dubo.params.y;
        float tssao_f = 1.0;
        if ((flags & 0x80u) == 0u && ((tex_mask & kTexTssao) != 0u) && eff_tssao_w > 0.001) {
            float raw_ao = textureLod(u_def_tssao, half_uv, 0.0).x;
            float ao_w = ((flags & 0x20u) != 0u) ? dubo.c3[6].z : dubo.c3[6].x;
            tssao_f = 1.0 - (1.0 - raw_ao) * ao_w * dubo.c3[6].w * eff_tssao_w;
        }
        float eff_xegtao = (eff_gtao_w > 0.001) ? mix(1.0, ao, eff_gtao_w) : 1.0;
        vec3 diff_ao_rgb = gbuf_ao * tssao_f * multi_bounce_ao(gcol.rgb, eff_xegtao);
        float scalar_ao = gbuf_ao * tssao_f * eff_xegtao;
        float spec_ao = clamp(scalar_ao + safe_pow(scalar_ao + NdotV, eff_rough) - 1.0, 0.0, 1.0);
        float eff_cs = (ubo.cfg1.z > 0.5 && ubo.cfg0.y > 0.001)
            ? mix(1.0, cs, clamp(ubo.cfg0.y * fol_cs_scale, 0.0, 1.0))
            : 1.0;
        float eff_local_cs = (ubo.cfg1.z > 0.5 && ubo.cfg0.y > 0.001)
            ? mix(1.0, cs_local, clamp(ubo.cfg0.y * fol_cs_scale, 0.0, 1.0))
            : 1.0;

        vec3 F0 = r3_water_on ? vec3(0.02) : mix(vec3(0.04), speccol_lin, eff_metal);
        vec3 one_m_F0 = 1.0 - F0;

        bool g2_light_en = (ubo.gen2_light_cfg0.x > 0.5);
        float g2_pt_spec_scale = g2_light_en ? clamp(ubo.gen2_light_cfg0.z, 0.0, 2.0) : 1.0;
        float g2_night_floor = g2_light_en ? clamp(ubo.gen2_light_cfg1.x, 0.0, 0.50) : 0.0;
        float local_spec_mul = spec_scale * g2_pt_spec_scale;

        // Class-specific parameters
        float wrap = (mat_class == 0u) ? getc.b : 0.0;
        float inv_wrap_sq = (mat_class == 0u) ? (1.0 / ((wrap + 1.0) * (wrap + 1.0))) : 1.0;
        float dep_w = gdep.w;
        float sss_str = (mat_class == 4u) ? (getc.b * 4.0) : 0.0;
        float sss_a = (mat_class == 4u) ? (clamp(1.0 - getc.b, 0.04, 0.995) * clamp(1.0 - getc.b, 0.04, 0.995)) : 1.0;
        vec3 fol_tint = vec3(1.0);
        if (mat_class == 4u) {
            float ft = clamp((eff_rough - dubo.c3[28].x) * dubo.c3[28].y, 0.0, dubo.c3[28].z);
            fol_tint = mix(vec3(1.0), diff_albedo, ft);
        }

        // 4) Full 256-Point + 256-Spot Clustered Direct Lighting (single pass — retires top-8 pt_pbr & g2_dedup)
        float spec_rough = def_spec_aa_rough(eff_rough, N, linear_z, uv);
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
            float ndh = clamp(dot(N, H), 0.0, 1.0);
            float ldh = clamp(dot(L, H), 0.0, 1.0);
            float raw_ndl = dot(N, L);
            float ndl = clamp(raw_ndl, 0.0, 1.0);
            float r_loc = clamp(spec_rough + pl.att_params.z, 0.0, 1.0);
            float sc = native_ggx_core(ndh, ldh, r_loc * r_loc);
            vec3 F = F0 + one_m_F0 * schlick5(ldh);
            vec3 contrib;
            if (mat_class == 1u) {
                contrib = ndl * (diff_ao_rgb * one_m_F0 * diff_albedo * INV_PI + spec_ao * local_spec_mul * F * sc);
            } else if (mat_class == 0u) {
                float w_ndl = clamp((raw_ndl + wrap) * inv_wrap_sq, 0.0, 1.0) * INV_PI;
                contrib = diff_ao_rgb * one_m_F0 * diff_albedo * w_ndl + ndl * spec_ao * local_spec_mul * F * sc;
            } else {
                float d_ndl = mix(ndl, 0.25, dep_w) * INV_PI;
                float back_ndl = clamp(-raw_ndl, 0.0, 1.0);
                float vdl = clamp(dot(V_ray, L), 0.0, 1.0);
                float s_den = vdl * vdl * (sss_a - 1.0) + 1.0;
                float s_phase = sss_a / max(PI * s_den * s_den, 1e-7);
                float sss_k = sss_str * mix(back_ndl, 0.25, dep_w) * s_phase;
                contrib = diff_ao_rgb * diff_albedo * (sss_k + one_m_F0 * d_ndl) + ndl * spec_ao * local_spec_mul * fol_tint * F * sc;
            }
            local_accum += att * contrib * pl.col_inner.rgb;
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
            float ndh = clamp(dot(N, H), 0.0, 1.0);
            float ldh = clamp(dot(L, H), 0.0, 1.0);
            float raw_ndl = dot(N, L);
            float ndl = clamp(raw_ndl, 0.0, 1.0);
            float r_loc = clamp(spec_rough + sl.cone_params.z, 0.0, 1.0);
            float sc = native_ggx_core(ndh, ldh, r_loc * r_loc);
            vec3 F = F0 + one_m_F0 * schlick5(ldh);
            vec3 contrib;
            if (mat_class == 1u) {
                contrib = ndl * (diff_ao_rgb * one_m_F0 * diff_albedo * INV_PI + spec_ao * local_spec_mul * F * sc);
            } else if (mat_class == 0u) {
                float w_ndl = clamp((raw_ndl + wrap) * inv_wrap_sq, 0.0, 1.0) * INV_PI;
                contrib = diff_ao_rgb * one_m_F0 * diff_albedo * w_ndl + ndl * spec_ao * local_spec_mul * F * sc;
            } else {
                float d_ndl = mix(ndl, 0.25, dep_w) * INV_PI;
                float back_ndl = clamp(-raw_ndl, 0.0, 1.0);
                float vdl = clamp(dot(V_ray, L), 0.0, 1.0);
                float s_den = vdl * vdl * (sss_a - 1.0) + 1.0;
                float s_phase = sss_a / max(PI * s_den * s_den, 1e-7);
                float sss_k = sss_str * mix(back_ndl, 0.25, dep_w) * s_phase;
                contrib = diff_ao_rgb * diff_albedo * (sss_k + one_m_F0 * d_ndl) + ndl * spec_ao * local_spec_mul * fol_tint * F * sc;
            }
            local_accum += w * contrib * sl.col_inner.rgb;
        }
        // R4-A2: Independent Top-2 local point/spot light screen-space occlusion (active both day indoors/caves and night).
        local_accum *= mix(0.28, 1.0, eff_local_cs);

        // 5) Primary (C3[13]/C3[15]) & Secondary (C3[14]/C3[16]) Directional Lights
        float sun_shadow = ((tex_mask & kTexShadowMask) != 0u) ? textureLod(u_def_shadow_mask, half_uv, 0.0).x : 1.0;
        float sun_vis_eff = sun_shadow * eff_cs;
        float r_sq = spec_rough * spec_rough;
        vec3 dir_accum = vec3(0.0);
        for (int di = 0; di < 2; ++di) {
            vec3 L = (di == 0) ? dubo.c3[15].xyz : dubo.c3[16].xyz;
            vec3 lcol = (di == 0) ? (sun_vis_eff * dubo.c3[13].rgb) : dubo.c3[14].rgb;
            vec3 H_raw = L + V_cam;
            float h_len2 = dot(H_raw, H_raw);
            vec3 H = (h_len2 > 1e-8) ? (H_raw * inversesqrt(h_len2)) : N;
            float ndh = clamp(dot(N, H), 0.0, 1.0);
            float ldh = clamp(dot(L, H), 0.0, 1.0);
            float raw_ndl = dot(N, L);
            float ndl = clamp(raw_ndl, 0.0, 1.0);
            float sc = native_ggx_core(ndh, ldh, r_sq);
            vec3 F = F0 + one_m_F0 * schlick5(ldh);
            vec3 contrib;
            if (mat_class == 1u) {
                contrib = ndl * (diff_ao_rgb * one_m_F0 * diff_albedo * INV_PI + spec_ao * spec_scale * F * sc);
            } else if (mat_class == 0u) {
                float w_ndl = clamp((raw_ndl + wrap) * inv_wrap_sq, 0.0, 1.0) * INV_PI;
                contrib = diff_ao_rgb * one_m_F0 * diff_albedo * w_ndl + ndl * spec_ao * spec_scale * F * sc;
            } else {
                float d_ndl = mix(ndl, 0.25, dep_w) * INV_PI;
                float back_ndl = clamp(-raw_ndl, 0.0, 1.0);
                float vdl = clamp(dot(V_ray, L), 0.0, 1.0);
                float s_den = vdl * vdl * (sss_a - 1.0) + 1.0;
                float s_phase = sss_a / max(PI * s_den * s_den, 1e-7);
                float sss_k = sss_str * mix(back_ndl, 0.25, dep_w) * s_phase;
                contrib = diff_ao_rgb * diff_albedo * (sss_k + one_m_F0 * d_ndl) + ndl * spec_ao * spec_scale * fol_tint * F * sc;
            }
            dir_accum += contrib * lcol;
        }

        // Outdoor Night Moonlight Fallback (yields smoothly to clustered local lights)
        float sky_vis = clamp(N_ws.y * 0.5 + 0.5, 0.0, 1.0) * ao;
        float g2_indoor_w = 0.0;
        if (g2_light_en) {
            if (ubo.gen2_light_cfg1.y >= -0.001) {
                g2_indoor_w = clamp(ubo.gen2_light_cfg1.y, 0.0, 1.0);
            } else {
                float no_sun_w = (1.0 - sun_w) * (1.0 - sun_shadow * 0.5);
                g2_indoor_w = clamp((1.0 - smoothstep(0.15, 0.65, sky_vis)) * no_sun_w * 0.75, 0.0, 0.85);
            }
        }
        if (ubo.cfg9.w > 0.001 && sun_w < 0.25 && have_engine_lights && ubo.engine_sun_dir.y > 0.08) {
            float night_w = (1.0 - smoothstep(0.0, 0.25, sun_w)) * smoothstep(0.08, 0.22, ubo.engine_sun_dir.y);
            float local_l = dot(max(local_accum, vec3(0.0)), kLumaW);
            float moon_yield = 1.0 - smoothstep(0.03, 0.18, local_l);
            vec3 moon_L_vs = ws_to_vs(normalize(ubo.engine_sun_dir.xyz));
            vec3 moon_col = max(ubo.engine_sun_col.rgb, vec3(0.14, 0.24, 0.42));
            float m_ndl = max(dot(N, moon_L_vs), 0.0);
            vec3 H_m = normalize(moon_L_vs + V_cam);
            float m_sc = native_ggx_core(clamp(dot(N, H_m), 0.0, 1.0), clamp(dot(moon_L_vs, H_m), 0.0, 1.0), r_sq);
            vec3 m_F = F0 + one_m_F0 * schlick5(clamp(dot(moon_L_vs, H_m), 0.0, 1.0));
            float moon_atten = (g2_light_en ? mix(1.0, 0.15, g2_indoor_w) : 1.0) * night_w * moon_yield * ubo.cfg9.w * eff_cs;
            dir_accum += moon_col * (diff_ao_rgb * one_m_F0 * diff_albedo * m_ndl * 0.055 + spec_ao * spec_scale * m_F * m_sc * m_ndl * 0.14) * moon_atten;
        }

        direct_lit_rgb = dir_accum + local_accum;

        // 6) Energy-Conserving Split-Sum Indirect Lighting (Native GIBL + SSGI + Sky IBL + SSR; NO mix*0.65!)
        vec3 diff_gibl = ((tex_mask & kTexDiffGibl) != 0u) ? textureLod(u_def_diff_gibl, half_uv, 0.0).rgb : vec3(0.0);
        vec3 spec_gibl = ((tex_mask & kTexSpecGibl) != 0u) ? textureLod(u_def_spec_gibl, half_uv, 0.0).rgb : vec3(0.0);
        float gibl_ref = max(dot(max(spec_gibl, vec3(0.0)), kLumaW),
                             dot(max(diff_gibl, vec3(0.0)), kLumaW) * 0.65);
        vec2 brdf = ((tex_mask & kTexBrdfLut) != 0u) ? textureLod(u_def_brdf_lut, vec2(NdotV, eff_rough), 0.0).xy : vec2(1.0, 0.0);
        vec3 env_f = clamp((F0 * brdf.x + brdf.y) * spec_scale, vec3(0.0), vec3(0.98));

        // Sky directional grounding on diffuse GIBL (indoor-aware, never shifts direct sun or emissives).
        vec3 diff_gibl_mod = diff_gibl;
        if (ubo.cfg3.x > 0.5 && ubo.cfg4.x > 0.001) {
            float sky_str = ubo.cfg4.x * mix(1.0, 0.25, g2_indoor_w);
            float sky_mod = mix(1.0 - 0.28 * sky_str, 1.0 + 0.14 * sky_str, sky_vis);
            vec3 cool_zen = normalize(zen) * 1.35;
            vec3 sh_tint = mix(vec3(1.0), cool_zen, clamp((1.0 - sky_vis) * 0.18 * sky_str, 0.0, 0.42));
            diff_gibl_mod = diff_gibl * sky_mod * sh_tint;
        }

        // SSGI indirect colored bounce enters the physical diffuse irradiance term cleanly.
        vec3 ssgi_irrad = vec3(0.0);
        if (ubo.cfg1.w > 0.5 && ubo.cfg2.x > 0.001) {
            vec3 gi_rgb = max(gi_sample.rgb, vec3(0.0));
            float gi_l = dot(gi_rgb, kLumaW);
            ssgi_irrad = max(mix(vec3(gi_l), gi_rgb, ubo.cfg2.y), vec3(0.0)) * ubo.cfg2.x;
        }

        indirect_diff_rgb = diff_ao_rgb * diff_albedo * (1.0 - env_f) * (diff_gibl_mod + ssgi_irrad);

        // Specular IBL: native SpecGIBL + optional live SkyProbe enrichment -> physically replaced by SSR where hit.
        // Anchor SkyIBL strictly to local GIBL irradiance & real shadowed native sun (dubo.c3[13]) so enclosed
        // dark caverns (e.g. Uraya) never fabricate unshadowed daytime sunlight on wet rock or pool water.
        float smooth_f = clamp(1.0 - eff_rough, 0.0, 1.0);
        float dist_nonmetal = 1.0 - smoothstep(30.0, 110.0, linear_z);
        float dist_metal = 1.0 - smoothstep(80.0, 260.0, linear_z);
        float refl_dist = r3_water_on
            ? (1.0 - smoothstep(180.0, 460.0, linear_z))
            : mix(dist_nonmetal, dist_metal, smoothstep(0.25, 0.55, eff_metal));
        vec3 real_sun_col = max(dubo.c3[13].rgb, vec3(0.0)) * sun_vis_eff;
        // R3-A: smoothly calm high-frequency wave ripples over distance so mid/far lake reflections stay crisp & noise-free.
        vec3 N_w_ws = N_ws;
        vec3 N_w = N;
        float w_fres = 0.0;
        if (r3_water_on) {
            float w_calm = smoothstep(14.0, 88.0, linear_z) * 0.76 * smoothstep(0.35, 0.75, N_ws.y);
            N_w_ws = normalize(mix(N_ws, vec3(0.0, 1.0, 0.0), w_calm));
            N_w = ws_to_vs(N_w_ws);
            float NdotV_w = clamp(dot(N_w, V_cam), 0.0, 1.0);
            // Smooth shoreline-aware Schlick Fresnel (F0=0.02..0.06): crystal-clear looking down, crisp mirror at grazing angles.
            float shore_w = smoothstep(0.02, 0.18, eff_metal + smooth_f * 0.25);
            w_fres = clamp((0.02 + 0.96 * pow(1.0 - NdotV_w, 4.5)) * shore_w, 0.015, 0.95);
        }

        vec3 env_spec_col = spec_gibl;
        if (!r3_water_on && ubo.cfg3.x > 0.5 && ubo.cfg3.y > 0.001) {
            vec3 hemi_sky = (R_ws.y >= 0.0)
                ? mix(hor, zen, pow(clamp(R_ws.y, 0.0, 1.0), 0.65))
                : mix(hor, gnd, pow(clamp(-R_ws.y, 0.0, 1.0), 0.55));
            float hs_l = dot(max(hemi_sky, vec3(0.0)), kLumaW);
            float hs_cap = min(0.55, gibl_ref * 1.45 + 0.002);
            if (hs_l > hs_cap) hemi_sky *= (hs_cap / hs_l);
            float sun_glint = pow(max(dot(R_ws, sun_dir_ws), 0.0), mix(128.0, 8.0, eff_rough)) * (smooth_f * smooth_f);
            if (have_engine_lights) sun_glint *= mix(0.20, 1.0, sun_w);
            vec3 sky_ibl_col = min(hemi_sky, vec3(0.55)) + min(real_sun_col, vec3(0.75)) * (sun_glint * 0.90);
            float night_ibl = have_engine_lights ? mix(mix(0.55, 1.0, smoothstep(0.25, 0.55, eff_metal)), 1.0, sun_w) : 1.0;
            float g2_ibl_atten = g2_light_en ? mix(1.0, 0.30, g2_indoor_w) : 1.0;
            float sky_blend = clamp(ubo.cfg3.y * 0.42 * refl_dist * night_ibl * g2_ibl_atten * smooth_f, 0.0, 0.62);
            env_spec_col = mix(spec_gibl, max(spec_gibl, sky_ibl_col), sky_blend);
        }
        // For R3-A deferred water, NEVER wash out native dark tree/cliff reflections in spec_gibl with max(..., sky_ibl_col);
        // keep spec_gibl intact and upgrade it seamlessly with crisp screen-space reflections where SSR hits.
        float ssr_a = (ubo.cfg2.z > 0.5)
            ? (r3_water_on
                ? clamp(ssr_sample.a * max(ubo.cfg2.w, 0.85) * refl_dist * clamp(w_refl_str, 0.0, 1.25), 0.0, 0.92)
                : clamp(ssr_sample.a * ubo.cfg2.w * refl_dist * smooth_f, 0.0, 1.0))
            : 0.0;
        vec3 env_spec_src = mix(env_spec_col, max(ssr_sample.rgb, vec3(0.0)), ssr_a);
        vec3 ibl_spec = r3_water_on
            ? (max(env_f, vec3(w_fres)) * clamp(w_refl_str, 0.0, 1.5) * mix(0.75, 1.0, spec_ao) * env_spec_src)
            : (env_f * spec_ao * env_spec_src);
        if (r3_water_on) {
            // Keep shallow-water underwater refraction crisp; gently conserve diffuse energy at grazing mirror angles.
            vec3 water_tint = mix(vec3(1.0), vec3(0.95, 1.02, 1.04), (1.0 - w_fres) * clamp(w_clarity_sss, 0.0, 1.0) * 0.22);
            indirect_diff_rgb = indirect_diff_rgb * water_tint * (1.0 - w_fres * 0.45);
        }

        float rk_l = dot(max(rock_glint_add, vec3(0.0)), kLumaW);
        float rk_cap = gibl_ref * 0.50 + 0.001;
        if (rk_l > rk_cap) rock_glint_add *= (rk_cap / rk_l);

        lit_rgb = direct_lit_rgb + indirect_diff_rgb + ibl_spec + rock_glint_add;

        // 7) M4 World Surface Response (4.7a Rain Puddle Glaze, 4.7b Foliage Backlit SSS, 4.7c Smooth Water/Crystal)
        if (ubo.gen2_world_cfg0.x > 0.5) {
            float m4_puddle = clamp(ubo.gen2_world_cfg1.x, 0.0, 1.5);
            if (m4_wet_mask > 0.01 && m4_puddle > 0.005 && mat_class == 1u) {
                float fres_wet = pow(1.0 - NdotV, 4.0);
                float puddle_patch = smoothstep(0.45, 0.88, N_ws.y);
                float wet_gain = m4_wet_mask * m4_puddle * (0.08 + 0.32 * fres_wet) * mix(0.45, 1.0, puddle_patch) * spec_ao;
                lit_rgb += min(env_spec_src * wet_gain, vec3(0.60));
            }

            float m4_f_sss  = clamp(ubo.gen2_world_cfg2.x, 0.0, 1.5);
            float m4_f_soft = clamp(ubo.gen2_world_cfg2.y, 0.0, 1.0);
            if (m4_is_foliage && (m4_f_sss > 0.005 || m4_f_soft > 0.005) && linear_z < 145.0) {
                float f_dist = 1.0 - smoothstep(80.0, 145.0, linear_z);
                float f_veg_mask = mix(0.20, 1.0, m4_veg_w);
                float f_sun_vis = mix(0.18, 1.0, sun_shadow);
                float f_graz = pow(1.0 - NdotV, 2.2);
                vec3 f_add = vec3(0.0);
                float sun_real_gate = clamp(dot(max(dubo.c3[13].rgb, vec3(0.0)), kLumaW) / 0.15, 0.0, 1.0);
                if (m4_f_sss > 0.005 && sun_w > 0.01 && sun_real_gate > 0.005) {
                    float v_dot_s   = clamp(dot(V_ray_ws, sun_dir_ws), 0.0, 1.0);
                    float back_core = pow(v_dot_s, 5.0);
                    float back_wide = pow(v_dot_s, 2.0) * (0.35 + 0.65 * f_graz);
                    float wrap_sun  = clamp(dot(N_ws, sun_dir_ws) * 0.45 + 0.55, 0.0, 1.0);
                    float tip_sss   = mix(0.35, 1.32, m4_veg_tip);
                    vec3 leaf_tint  = albedo_lin * vec3(1.22, 1.38, 0.52);
                    f_add += leaf_tint * sun_tint * (back_core * 0.68 + back_wide * 0.36 + wrap_sun * 0.16)
                           * sun_w * sun_real_gate * f_sun_vis * tip_sss * mix(0.28, 1.0, ao) * f_dist * f_veg_mask * m4_f_sss * 0.55;
                }
                if (m4_f_soft > 0.005 && m4_veg_w > 0.01) {
                    float f_velvet = f_graz * smoothstep(0.15, 0.85, N_ws.y) * m4_veg_tip * ao * f_dist * m4_veg_w;
                    vec3 canopy_sky = mix(hor, zen, 0.45) * mix(0.38, 0.95, sun_w);
                    float cs_l = dot(max(canopy_sky, vec3(0.0)), kLumaW);
                    float cs_cap = gibl_ref * 1.45 + 0.002;
                    if (cs_l > cs_cap) canopy_sky *= (cs_cap / cs_l);
                    f_add += albedo_lin * vec3(1.05, 1.12, 0.92) * canopy_sky * f_velvet * m4_f_soft * 0.24;
                }
                lit_rgb += min(f_add, vec3(0.80)) / (vec3(1.0) + max(lit_rgb, vec3(0.0)) * 0.65);
            }

            float m4_wc = clamp(ubo.gen2_world_cfg2.z, 0.0, 1.5);
            if (!r3_water_on && m4_wc > 0.005 && mat_class == 1u && gm.r1 < 0.35 && eff_metal < 0.35 && linear_z < 220.0) {
                float wc_dist = 1.0 - smoothstep(120.0, 220.0, linear_z);
                float wc_fres = pow(1.0 - NdotV, 3.5);
                vec3 H_wc = normalize(sun_dir_ws + (-V_ray_ws));
                float wc_glint = pow(max(dot(N_ws, H_wc), 0.0), mix(128.0, 24.0, eff_rough)) * 0.25 * mix(0.10, 1.0, sun_w);
                vec3 wc_spec = env_spec_src * (wc_fres * 0.35) + real_sun_col * wc_glint;
                lit_rgb += min(wc_spec * (m4_wc * wc_dist * spec_ao), vec3(0.65));
            }

            // R3-A: Next-Gen Deferred Water SpecAA dual-lobe sun/moon wave glints & subtle backlit turquoise SSS
            if (r3_water_on && linear_z < 420.0) {
                if (w_glint_str > 0.005) {
                    float w_spec_aa = def_spec_aa_rough(eff_rough, N_w, linear_z, uv);
                    float a_tight = max(0.055, w_spec_aa * 0.65);
                    float a_wide = max(0.16, w_spec_aa * 1.10);
                    vec3 Lw = dubo.c3[15].xyz;
                    vec3 Hw_raw = Lw + V_cam;
                    float hw_len2 = dot(Hw_raw, Hw_raw);
                    if (hw_len2 > 1e-8) {
                        vec3 Hw = Hw_raw * inversesqrt(hw_len2);
                        float w_ndh = clamp(dot(N_w, Hw), 0.0, 1.0);
                        float w_ldh = clamp(dot(Lw, Hw), 0.0, 1.0);
                        float w_ndl = clamp(dot(N_w, Lw), 0.0, 1.0);
                        float w_f_spec = 0.02 + 0.98 * schlick5(w_ldh);
                        float tight_sc = native_ggx_core(w_ndh, w_ldh, a_tight * a_tight) * 0.28;
                        float wide_sc = native_ggx_core(w_ndh, w_ldh, a_wide * a_wide) * 0.12;
                        vec3 glint_rgb = real_sun_col * (w_ndl * w_f_spec * (tight_sc + wide_sc) * w_glint_str * refl_dist * mix(0.55, 1.0, spec_ao));
                        lit_rgb += min(glint_rgb, vec3(3.2));
                    }
                    // Night moonlight silver sparkle on ripples
                    if (ubo.cfg9.w > 0.001 && sun_w < 0.25 && have_engine_lights && ubo.engine_sun_dir.y > 0.08) {
                        float w_night = (1.0 - smoothstep(0.0, 0.25, sun_w)) * smoothstep(0.08, 0.22, ubo.engine_sun_dir.y) * mix(1.0, 0.15, g2_indoor_w);
                        vec3 mL = ws_to_vs(normalize(ubo.engine_sun_dir.xyz));
                        vec3 mH_raw = mL + V_cam;
                        float mh_len2 = dot(mH_raw, mH_raw);
                        if (mh_len2 > 1e-8) {
                            vec3 mH = mH_raw * inversesqrt(mh_len2);
                            float m_ndh = clamp(dot(N_w, mH), 0.0, 1.0);
                            float m_ldh = clamp(dot(mL, mH), 0.0, 1.0);
                            float m_ndl = clamp(dot(N_w, mL), 0.0, 1.0);
                            float m_gl = native_ggx_core(m_ndh, m_ldh, a_tight * a_tight) * (0.02 + 0.98 * schlick5(m_ldh)) * m_ndl;
                            vec3 m_col = max(ubo.engine_sun_col.rgb, vec3(0.16, 0.26, 0.46));
                            lit_rgb += min(m_col * (m_gl * 0.16 * w_night * ubo.cfg9.w * w_glint_str * refl_dist * eff_cs), vec3(0.9));
                        }
                    }
                }
                if (w_clarity_sss > 0.005) {
                    float wave_slope = clamp(1.0 - max(N_w_ws.y, 0.0), 0.0, 1.0);
                    float back_v = pow(clamp(dot(V_ray_ws, sun_dir_ws), 0.0, 1.0), 3.5);
                    vec3 sss_tint = mix(vec3(0.06, 0.36, 0.40), max(albedo_lin, vec3(0.04, 0.16, 0.18)) * vec3(0.75, 1.20, 1.24), 0.55);
                    vec3 sss_add = sss_tint * real_sun_col * ((back_v * 0.45 + 0.12) * (0.20 + 1.2 * wave_slope) * (1.0 - w_fres) * w_clarity_sss * 0.24 * refl_dist);
                    lit_rgb += min(sss_add, vec3(0.32));
                }
            }
        }

        // M2 Night Ambient Shadow Floor (replaces legacy double-lighting dedup; dark troughs only)
        if (g2_light_en && sun_w < 0.25 && g2_night_floor > 0.001) {
            float g2_night_w = 1.0 - smoothstep(0.0, 0.25, sun_w);
            float lit_l = dot(max(lit_rgb, vec3(0.0)), kLumaW);
            float alb_l = max(dot(albedo_lin, kLumaW), 0.04);
            float dark_w = (1.0 - smoothstep(0.06, 0.55, lit_l / alb_l)) * g2_night_w;
            lit_rgb *= mix(1.0, 1.0 - g2_night_floor, dark_w);
        }

        // Subtle Shadow Micro-Contrast (applied to lit scene before emissive & fog)
        if (ubo.cfg3.x > 0.5 && ubo.cfg4.y > 0.001) {
            float sc = clamp(ubo.cfg4.y, 0.0, 1.0);
            float lum = max(dot(lit_rgb, kLumaW), 1e-4);
            float target_lum = pow(lum / 0.18, 1.0 + sc * 0.36) * 0.18;
            lit_rgb *= mix(1.0, clamp(target_lum / lum, 0.50, 1.75), sc);
        }
    }
