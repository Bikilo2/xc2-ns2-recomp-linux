    const vec3 luma_w = vec3(0.2126, 0.7152, 0.0722);
    vec3 sun_tint = vec3(1.0);
    if (sun_w > 0.001) {
        vec3 sc = max(ubo.engine_sun_col.rgb, vec3(0.0));
        float sl = max(dot(sc, luma_w), 1e-4);
        sun_tint = mix(vec3(1.0), clamp(sc / sl, vec3(0.65), vec3(1.45)), sun_w);
    }
    vec3 albedo_lin = is_clay ? vec3(0.5) : pow(max(gcol.rgb, vec3(0.0)), vec3(2.2));
    Gen2MatResult gm = pbr_eval_material(getc);
    float metalness = gm.m1;
    float roughness = gm.r1;

    // 4.5a-2b) Official ramp placement: the game multiplies the base albedo, so only the diffuse terms are graded and
    // specular/IBL keep their own colour. Mode 2 of toon_cfg.x selects this; mode 1 multiplies the finished rgb below.
    if (!is_clay && mat_id == 2u && ubo.toon_cfg.x > 1.5) {
        uint tg_row = uint(clamp(floor(getc.b * 255.0 + 0.5), 0.0, 255.0));
        vec3 tg_key = normalize(mix(eng_chr_d, eng_sun_d, smoothstep(0.02, 0.25, sun_w)));
        float tg_u = clamp(dot(N_ws, tg_key) * 0.5 + 0.5, 0.0, 1.0);
        float tg_day = toon_grad_day_w(smoothstep(0.08, 0.30, sun_w));
        vec3 tg_grad = pow(max(toon_grad_color(tg_row, tg_u, tg_day, ubo.toon_cfg.z > 0.5), vec3(0.0)), vec3(2.2));
        albedo_lin *= mix(vec3(1.0), tg_grad, clamp(ubo.toon_cfg.y, 0.0, 1.0));
    }

    // Single-source material roughness & albedo (owned by pbr_eval_material + Gen-2 M4 world wetness/foliage).
    float eff_rough = roughness;
    vec3 albedo_wet = albedo_lin;

    // Gen-2 M4 World Wetness & Foliage Softness (single source; retired Gen-1 cfg3.z wetness & relink_rough_floor)
    float m4_wet_mask = 0.0;
    bool m4_is_foliage = (mat_id == 0u && (flags & 0x04u) != 0u);
    if (!is_clay && ubo.gen2_world_cfg0.x > 0.5) {
        float m4_w = clamp(ubo.gen2_world_cfg0.y, 0.0, 1.0);
        if (m4_w > 0.005 && mat_id != 2u && mat_id != 3u) {
            float up_w = smoothstep(0.20, 0.80, N_ws.y);
            float dist_w = 1.0 - smoothstep(140.0, 420.0, center_z);
            m4_wet_mask = m4_w * up_w * dist_w * (m4_is_foliage ? 0.30 : 1.0);
            eff_rough = mix(eff_rough, 0.06, m4_wet_mask * clamp(ubo.gen2_world_cfg0.z, 0.0, 1.0));
            albedo_wet *= mix(1.0, 1.0 - clamp(ubo.gen2_world_cfg0.w, 0.0, 0.6), m4_wet_mask * (1.0 - metalness));
        }
        if (m4_is_foliage && ubo.gen2_world_cfg2.y > 0.005) {
            float f_soft = clamp(ubo.gen2_world_cfg2.y, 0.0, 1.0);
            eff_rough = max(eff_rough, mix(0.48, 0.84, f_soft));
        }
    }

    // World Detail Item 1: Terrain Macro Variation (break grass/rock tiling via world_pos.xz)
    vec3 macro_col_mul = vec3(1.0);
    if (!is_clay && have_world_pos && mat_id != 2u && metalness < 0.25 && center_z < 380.0 && ubo.cfg10.y > 0.001) {
        float mac_fade = smoothstep(0.8, 3.5, center_z) * (1.0 - smoothstep(220.0, 380.0, center_z))
                       * smoothstep(0.18, 0.45, roughness)
                       * mix(0.45, 1.0, smoothstep(0.10, 0.75, abs(N_ws.y)));
        if (mac_fade > 0.005) {
            float n0 = vnoise2(world_pos.xz * 0.06);
            float n1 = vnoise2(world_pos.xz * 0.19 + vec2(17.3, 9.1));
            float m_val = clamp(((n0 * 0.62 + n1 * 0.38) - 0.5) * 3.0, -1.0, 1.0);
            float mac_str = clamp(ubo.cfg10.y, 0.0, 1.5) * mac_fade;
            float luma_mod = 1.0 + m_val * 0.26 * mac_str;
            vec3 tint_mod = mix(vec3(0.91, 0.98, 1.08), vec3(1.09, 1.02, 0.91), m_val * 0.5 + 0.5);
            macro_col_mul = clamp(tint_mod * luma_mod, vec3(0.68), vec3(1.36));
            albedo_wet *= macro_col_mul;
            eff_rough = clamp(eff_rough - m_val * 0.14 * mac_str, 0.04, 0.995);
        }
    }

    float raw_scene_luma = dot(max(scene.rgb, vec3(0.0)), luma_w);

    // Gen-2 M4 Rock / Cliff World-Space Triplanar + Albedo-Coupled Micro-Normal, Mineral Specular & Slope Weathering
    // Combines Nyquist-band-limited 3-band geological triplanar (repairs UV-stretched cliffs & blurry stone paths)
    // with depth-guarded albedo-crack detail coupling (makes 2K BC7 & vanilla rock walls pop in 3D even in caverns).
    vec3 rock_col_mul = vec3(1.0);
    vec3 rock_spec_add = vec3(0.0);
    float rock_tri_cov = 0.0;
    if (!is_clay && have_world_pos && ubo.gen2_world_cfg0.x > 0.5 &&
        (ubo.gen2_world_cfg3.y > 0.005 || ubo.gen2_world_cfg3.z > 0.005) &&
        mat_id != 2u && mat_id != 3u && metalness < 0.30 && center_z < 210.0) {
        float rough_gate = smoothstep(0.28, 0.52, roughness);
        float emis_gate  = 1.0 - smoothstep(1.2, 2.6, raw_scene_luma);
        float foam_gate  = 1.0 - smoothstep(0.68, 0.90, dot(gcol.rgb, luma_w));
        float dist_fade  = smoothstep(0.25, 0.90, center_z) * (1.0 - smoothstep(135.0, 210.0, center_z));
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

            // World-space pixel footprint for analytical Nyquist band-limiting (zero distance shimmer)
            float px_world = max(center_z * max(ubo.proj_xy.x * ubo.dims.z, ubo.proj_xy.y * ubo.dims.w) * 2.0, 1e-4);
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

            // Depth-guarded 4-tap albedo micro-relief coupling (locks onto 2K/vanilla rock cracks without silhouette halo)
            vec3 alb_grad_ws = vec3(0.0);
            float alb_cavity = 0.0;
            float alb_detail = 0.0;
            float alb_dist_w = 1.0 - smoothstep(45.0, 110.0, center_z);
            if (tri_str > 0.005 && alb_dist_w > 0.01) {
                vec2 step_a = ubo.dims.zw * 1.25;
                float z_tol_a = max(center_z * 0.04, 0.15);
                vec2 uvR = clamp(uv + vec2( step_a.x, 0.0), vec2(0.0), vec2(1.0));
                vec2 uvL = clamp(uv - vec2( step_a.x, 0.0), vec2(0.0), vec2(1.0));
                vec2 uvD = clamp(uv + vec2(0.0,  step_a.y), vec2(0.0), vec2(1.0));
                vec2 uvU = clamp(uv - vec2(0.0,  step_a.y), vec2(0.0), vec2(1.0));
                float Lc = dot(gcol.rgb, luma_w);
                float Lr = (abs(textureLod(u_lin_depth, uvR, 0.0).r - center_z) < z_tol_a) ? dot(textureLod(u_gbuf_col, uvR, 0.0).rgb, luma_w) : Lc;
                float Ll = (abs(textureLod(u_lin_depth, uvL, 0.0).r - center_z) < z_tol_a) ? dot(textureLod(u_gbuf_col, uvL, 0.0).rgb, luma_w) : Lc;
                float Ld = (abs(textureLod(u_lin_depth, uvD, 0.0).r - center_z) < z_tol_a) ? dot(textureLod(u_gbuf_col, uvD, 0.0).rgb, luma_w) : Lc;
                float Lu = (abs(textureLod(u_lin_depth, uvU, 0.0).r - center_z) < z_tol_a) ? dot(textureLod(u_gbuf_col, uvU, 0.0).rgb, luma_w) : Lc;
                float dLx = (Lr - Ll) * 0.5;
                float dLy = (Ld - Lu) * 0.5;
                alb_detail = clamp((abs(dLx) + abs(dLy)) * 8.0, 0.0, 1.0) * alb_dist_w;
                alb_cavity = clamp(Lc - 0.25 * (Lr + Ll + Ld + Lu), -0.22, 0.22) * alb_dist_w;
                vec3 cam_R = vs_to_ws(vec3(1.0, 0.0, 0.0));
                vec3 cam_U = vs_to_ws(vec3(0.0, 1.0, 0.0));
                alb_grad_ws = (cam_R * dLx - cam_U * dLy) * (3.8 * alb_dist_w);
            }

            vec3 N_orig = N_ws;
            // Smart synergy: blurry low-detail stone gets full triplanar; crisp 2K rock walls couple strongly with albedo cracks
            vec3 combined_grad = grad_ws * mix(1.0, 0.58, alb_detail) + alb_grad_ws;
            vec3 tang_grad = clamp(combined_grad - N_orig * dot(combined_grad, N_orig), vec3(-1.8), vec3(1.8));
            float eff_tri = tri_str * rock_w;
            vec3 N_rock = normalize(N_orig - tang_grad * (0.85 * eff_tri));
            N_ws = N_rock;
            R_ws = reflect(V_ray_ws, N_ws);
            rock_tri_cov = clamp(eff_tri, 0.0, 1.0);

            // Cavern/shade-aware directional relief: blends top-down skylight key with sun key
            vec3 sky_key_dir = normalize(vec3(sun_dir_ws.x * 0.35, 0.90, sun_dir_ws.z * 0.35));
            float sun_direct_w = sun_w * (have_sm ? mix(0.30, 1.0, sun_vis) : 1.0);
            vec3 key_dir = normalize(mix(sky_key_dir, sun_dir_ws, sun_direct_w));
            float key_energy = mix(0.65, 1.0, sun_direct_w);

            float ndl_orig = max(dot(N_orig, key_dir), 0.0);
            float ndl_rock = max(dot(N_rock, key_dir), 0.0);
            float d_ndl = ((ndl_rock - ndl_orig) / max(ndl_orig + 0.22, 0.22)) * key_energy;
            float d_sky = (N_rock.y - N_orig.y) * 0.65;
            float cav_total = clamp(rock_h * 1.45 + alb_cavity * 2.2, -0.65, 0.65);
            float rock_shade = clamp(1.0 + (d_ndl * 0.85 + d_sky * 0.45 + cav_total * 0.55) * eff_tri, 0.48, 1.58);
            rock_col_mul *= vec3(rock_shade);

            // Exposed mineral cleavage planes get crisper roughness & directional micro-specular catchlight
            float ridge_mask = smoothstep(-0.04, 0.26, cav_total);
            eff_rough = mix(eff_rough, max(eff_rough * 0.52, 0.28), ridge_mask * clamp(eff_tri, 0.0, 1.0) * 0.72);
            eff_rough = clamp(eff_rough + max(-cav_total, 0.0) * 0.12 * eff_tri, 0.08, 0.995);

            vec3 H_rk = normalize(key_dir + (-V_ray_ws));
            float rk_spec = pow(max(dot(N_rock, H_rk), 0.0), mix(18.0, 56.0, ridge_mask));
            float rk_fres = pow(1.0 - max(dot(N_rock, -V_ray_ws), 0.0), 3.5);
            vec3 rk_env = mix(hor, zen, clamp(R_ws.y * 0.5 + 0.5, 0.0, 1.0));
            vec3 rk_light_col = mix(rk_env * 0.90, sun_tint * max(hor, vec3(0.45)), sun_direct_w * 0.55);
            float rk_spec_luma = clamp(raw_scene_luma, 0.04, 0.85);
            rock_spec_add = rk_light_col * (rk_spec * 0.24 * (0.40 + 0.60 * ridge_mask) + rk_fres * 0.14 * ridge_mask)
                          * eff_tri * key_energy * rk_spec_luma;

            // Cliff Ledge Moss/Damp Transition, Steep Strata Fracture Seams & Vertical Runoff Sheen
            if (slope_str > 0.005) {
                float eff_slope = slope_str * rock_w;
                float patch_n = vnoise2(world_pos.xz * 0.14 + vec2(4.2, 8.9)) * 0.65
                              + vnoise2(world_pos.xz * 0.42 + vec2(7.1, 3.3)) * 0.35;
                float damp_w = clamp(ubo.gen2_world_cfg0.y, 0.0, 1.0);
                // Upward-facing cliff ledges & stone paths: organic moss/lichen & damp porous darkening
                float ledge_w = smoothstep(0.40, 0.82, N_rock.y)
                              * smoothstep(0.30, 0.72, patch_n - cav_total * 0.35);
                float gnd_green = clamp((gnd.g - max(gnd.r, gnd.b)) * 7.0 + 0.18, 0.0, 1.0);
                vec3 moss_tint = mix(vec3(0.68, 0.73, 0.78), vec3(0.58, 0.78, 0.54), max(gnd_green, damp_w * 0.35));
                vec3 ledge_mul = mix(vec3(1.0), moss_tint, ledge_w * clamp(eff_slope * 0.52, 0.0, 0.68));
                rock_col_mul *= ledge_mul;
                albedo_wet *= ledge_mul;
                eff_rough = mix(eff_rough, max(eff_rough * 0.60, 0.22), ledge_w * clamp(eff_slope * (0.28 + 0.55 * damp_w), 0.0, 0.75));

                // Steep cliff deep strata crevices + domain-warped humid/rain mineral runoff streaks
                float seam_w = smoothstep(0.04, -0.26, rock_h) * cliff_w;
                rock_col_mul *= (1.0 - seam_w * clamp(eff_slope * 0.46, 0.0, 0.55));
                float base_damp = max(damp_w, 0.32);
                float streak_warp = (vnoise2(vec2((world_pos.x - world_pos.z) * 0.22, world_pos.y * 0.18)) - 0.5) * 1.4;
                float streak_n = vnoise2(vec2((world_pos.x + world_pos.z) * 0.55 + streak_warp, world_pos.y * 0.14));
                float wet_cliff = cliff_w * base_damp * smoothstep(0.38, 0.78, streak_n) * clamp(eff_slope, 0.0, 1.2);
                rock_col_mul *= (1.0 - wet_cliff * 0.24);
                eff_rough = mix(eff_rough, max(eff_rough * 0.45, 0.14), wet_cliff * 0.70);
                rock_spec_add += rk_env * (rk_fres * 0.20 + rk_spec * 0.18) * wet_cliff * rk_spec_luma;
            }
        }
    }

    // Gen-2 M4 Grass & Foliage (0x04 / 0x84) World-Space Tuft Relief, Albedo Blade Coupling & Root Contact Darkening
    // Breaks flat card/terrain uniformity via Nyquist-band-limited clump relief, root-to-tip stratification, and lush shadow depth.
    vec3 veg_col_mul = vec3(1.0);
    float m4_veg_w = 0.0;
    float m4_veg_tip = 0.5;
    if (!is_clay && ubo.gen2_world_cfg0.x > 0.5 && m4_is_foliage && metalness < 0.25 && center_z < 150.0) {
        // Select green, yellow-green, and Uraya emerald/teal vegetation while rejecting gray rock, brown dirt, and white foam
        float veg_chroma = smoothstep(0.018, 0.090, gcol.g - max(gcol.r * 0.92, gcol.b * 0.96));
        float veg_rough_g = smoothstep(0.24, 0.48, roughness);
        float veg_emis_g  = 1.0 - smoothstep(1.2, 2.5, raw_scene_luma);
        float veg_foam_g  = 1.0 - smoothstep(0.70, 0.90, dot(gcol.rgb, luma_w));
        m4_veg_w = veg_chroma * veg_rough_g * veg_emis_g * veg_foam_g;
        float base_tip = clamp(smoothstep(0.28, 0.88, ao) * mix(0.65, 1.0, cs), 0.0, 1.0);
        m4_veg_tip = base_tip;

        float veg_dep_str = clamp(ubo.gen2_world_cfg3.w, 0.0, 1.5);
        if (have_world_pos && veg_dep_str > 0.005 && m4_veg_w > 0.01 && center_z < 130.0) {
            float veg_dist = smoothstep(0.20, 0.75, center_z) * (1.0 - smoothstep(75.0, 130.0, center_z));
            float eff_veg = veg_dep_str * m4_veg_w * veg_dist * (1.0 - rock_tri_cov * 0.85);
            if (eff_veg > 0.01) {
                float px_world_v = max(center_z * max(ubo.proj_xy.x * ubo.dims.z, ubo.proj_xy.y * ubo.dims.w) * 2.0, 1e-4);
                float gw0 = 1.0 - smoothstep(0.18, 0.45, 1.15 * px_world_v);
                float gw1 = 1.0 - smoothstep(0.18, 0.45, 3.80 * px_world_v);
                vec3 gt = grass_tuft_eval(world_pos.xz, gw0, gw1);
                vec3 tuft_grad_ws = vec3(gt.y, 0.0, gt.z);

                // Depth-guarded 4-tap albedo blade-edge micro-relief (locks onto 2K BC7 & vanilla grass blades without silhouette halo)
                vec3 veg_alb_grad = vec3(0.0);
                float veg_alb_cav = 0.0;
                float veg_alb_det = 0.0;
                float veg_alb_dist = 1.0 - smoothstep(28.0, 62.0, center_z);
                if (veg_alb_dist > 0.01) {
                    vec2 step_v = ubo.dims.zw * 1.15;
                    float z_tol_v = max(center_z * 0.035, 0.12);
                    vec2 uvR = clamp(uv + vec2( step_v.x, 0.0), vec2(0.0), vec2(1.0));
                    vec2 uvL = clamp(uv - vec2( step_v.x, 0.0), vec2(0.0), vec2(1.0));
                    vec2 uvD = clamp(uv + vec2(0.0,  step_v.y), vec2(0.0), vec2(1.0));
                    vec2 uvU = clamp(uv - vec2(0.0,  step_v.y), vec2(0.0), vec2(1.0));
                    float Lc = dot(gcol.rgb, luma_w);
                    float Lr = (abs(textureLod(u_lin_depth, uvR, 0.0).r - center_z) < z_tol_v) ? dot(textureLod(u_gbuf_col, uvR, 0.0).rgb, luma_w) : Lc;
                    float Ll = (abs(textureLod(u_lin_depth, uvL, 0.0).r - center_z) < z_tol_v) ? dot(textureLod(u_gbuf_col, uvL, 0.0).rgb, luma_w) : Lc;
                    float Ld = (abs(textureLod(u_lin_depth, uvD, 0.0).r - center_z) < z_tol_v) ? dot(textureLod(u_gbuf_col, uvD, 0.0).rgb, luma_w) : Lc;
                    float Lu = (abs(textureLod(u_lin_depth, uvU, 0.0).r - center_z) < z_tol_v) ? dot(textureLod(u_gbuf_col, uvU, 0.0).rgb, luma_w) : Lc;
                    float dLx = (Lr - Ll) * 0.5;
                    float dLy = (Ld - Lu) * 0.5;
                    veg_alb_det = clamp((abs(dLx) + abs(dLy)) * 7.5, 0.0, 1.0) * veg_alb_dist;
                    veg_alb_cav = clamp(Lc - 0.25 * (Lr + Ll + Ld + Lu), -0.20, 0.20) * veg_alb_dist;
                    vec3 cam_R = vs_to_ws(vec3(1.0, 0.0, 0.0));
                    vec3 cam_U = vs_to_ws(vec3(0.0, 1.0, 0.0));
                    veg_alb_grad = (cam_R * dLx - cam_U * dLy) * (3.2 * veg_alb_dist);
                }

                // Soft organic normal perturbation (plush botanical clumps, never rocky)
                vec3 N_veg_orig = N_ws;
                vec3 comb_vgrad = tuft_grad_ws * mix(1.0, 0.55, veg_alb_det) + veg_alb_grad;
                vec3 tang_vgrad = clamp(comb_vgrad - N_veg_orig * dot(comb_vgrad, N_veg_orig), vec3(-1.35), vec3(1.35));
                vec3 N_veg = normalize(N_veg_orig - tang_vgrad * (0.52 * eff_veg));
                N_ws = N_veg;
                R_ws = reflect(V_ray_ws, N_ws);
                rock_tri_cov = max(rock_tri_cov, clamp(eff_veg, 0.0, 1.0));

                // Root-to-tip stratification combining XeGTAO, contact shadow, tuft height & blade cavity
                float micro_h = clamp(gt.x * 1.55 + veg_alb_cav * 2.4, -0.55, 0.55);
                m4_veg_tip = clamp(base_tip * 0.62 + (micro_h * 0.5 + 0.5) * 0.38, 0.0, 1.0);
                float root_w = pow(clamp(1.0 - m4_veg_tip, 0.0, 1.0), 1.35);

                // Root contact darkening with lush deep-emerald shadow saturation (avoids muddy gray roots)
                float root_dk = clamp(root_w * eff_veg * 0.42, 0.0, 0.44);
                vec3 root_mul = mix(vec3(1.0), vec3(0.62, 0.72, 0.66), root_dk);

                // Directional tuft micro-relief & gentle sunlit crown lift (cavern & overcast safe)
                vec3 vsky_dir = normalize(vec3(sun_dir_ws.x * 0.30, 0.92, sun_dir_ws.z * 0.30));
                float vsun_w = sun_w * (have_sm ? mix(0.25, 1.0, sun_vis) : 1.0);
                vec3 vkey_dir = normalize(mix(vsky_dir, sun_dir_ws, vsun_w));
                float vndl0 = max(dot(N_veg_orig, vkey_dir), 0.0);
                float vndl1 = max(dot(N_veg, vkey_dir), 0.0);
                float vd_ndl = ((vndl1 - vndl0) / max(vndl0 + 0.28, 0.28)) * mix(0.60, 1.0, vsun_w);
                float vd_sky = (N_veg.y - N_veg_orig.y) * 0.45;
                float tip_lift = smoothstep(0.52, 0.96, m4_veg_tip) * 0.14 * mix(0.55, 1.0, vsun_w);
                float veg_shade = clamp(1.0 + (vd_ndl * 0.52 + vd_sky * 0.35 + tip_lift) * eff_veg, 0.62, 1.34);
                vec3 tip_tint = mix(vec3(1.0), vec3(1.04, 1.06, 0.93), smoothstep(0.55, 0.95, m4_veg_tip) * clamp(eff_veg * vsun_w * 0.55, 0.0, 0.55));
                veg_col_mul = root_mul * tip_tint * veg_shade;
            }
        }
    }

    // World Detail Item 2: <22 m Procedural Triplanar Micro-Normals (crisp close-up rock/wall relief)
    // Smoothly yields where M4 Rock Triplanar is active to avoid double-bumping.
    float micro_shade_mul = 1.0;
    if (!is_clay && have_world_pos && mat_id != 2u && mat_id != 3u && metalness < 0.45 && center_z < 22.0 && ubo.cfg10.z > 0.001 && rock_tri_cov < 0.95) {
        float micro_fade = (1.0 - smoothstep(10.0, 22.0, center_z)) * smoothstep(0.25, 0.90, center_z)
                         * smoothstep(0.15, 0.42, roughness) * (1.0 - rock_tri_cov * 0.90);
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
            R_ws = reflect(V_ray_ws, N_ws);
            vec3 key_micro_dir = normalize(mix(vec3(0.25, 0.85, 0.35), sun_dir_ws, sun_w));
            float key_rel = dot(tang_grad, key_micro_dir) * mix(0.65, 1.0, sun_w) * (have_sm ? mix(0.45, 1.0, sun_vis) : 1.0);
            float cav_rel = (h_avg - 0.5) * 0.22;
            micro_shade_mul = clamp(1.0 + (key_rel * 0.26 + cav_rel) * micro_str, 0.72, 1.32);
        }
    }
