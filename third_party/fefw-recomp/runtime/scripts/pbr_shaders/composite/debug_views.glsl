    if (dbg > 0 && dbg <= 10) {
        if (dbg == 9) {
            imageStore(u_out, p, vec4(hdr_debug_map(gi_sample.rgb * ubo.cfg2.x), 1.0));
            return;
        }
        if (dbg == 10) {
            imageStore(u_out, p, vec4(hdr_debug_map(ssr_sample.rgb * ssr_sample.a * ubo.cfg2.w), 1.0));
            return;
        }

        vec3 vis = scene.rgb;
        if (dbg == 1) {
            vis = gcol.rgb;
        } else if (dbg == 2) {
            vis = center_N * 0.5 + 0.5;
        } else if (dbg == 3) {
            vis = vec3(clamp(1.0 - getc.g, 0.04, 0.995));
        } else if (dbg == 4) {
            vis = vec3(getc.r);
        } else if (dbg == 5) {
            uint mid = flags & 3u;
            if (mid == 0u) vis = vec3(0.25, 0.25, 0.28);
            else if (mid == 1u) vis = vec3(0.20, 0.85, 0.35);
            else if (mid == 2u) vis = vec3(0.15, 0.80, 0.95);
            else vis = vec3(0.95, 0.75, 0.15);
        } else if (dbg == 6) {
            vis = vec3(ao);
        } else if (dbg == 7) {
            vis = vec3(cs);
        } else if (dbg == 8) {
            vis = vec3(clamp(log2(1.0 + center_z) / 10.0, 0.0, 1.0));
        }
        imageStore(u_out, p, vec4(pow(max(vis, vec3(0.0)), vec3(2.2)) * 0.35, 1.0));
        return;
    }

    if (dbg == 15) {
        if (p.y >= 16 && p.y < 52 && p.x >= 16 && p.x < 88) {
            int rel_x = p.x - 16;
            if ((rel_x % 36) < 32) {
                int slot = rel_x / 36;
                vec3 st_col = (slot == 0)
                    ? (have_sm ? vec3(0.05, 0.85, 0.20) : vec3(0.85, 0.05, 0.05))
                    : vec3(sun_vis);
                imageStore(u_out, p, vec4(hdr_debug_map(st_col), 1.0));
                return;
            }
        }
        imageStore(u_out, p, vec4(pow(max(sm.rgb, vec3(0.0)), vec3(2.2)) * 0.35, 1.0));
        return;
    }

    if (center_z <= 0.01 || center_z > 2000.0) {
        if (dbg == 14) {
            vec3 sw;
            if (draw_light_swatches(p, sun_dir_ws, sun_w, sw)) {
                imageStore(u_out, p, vec4(hdr_debug_map(sw), 1.0));
                return;
            }
            imageStore(u_out, p, vec4(scene.rgb * 0.18, 1.0));
            return;
        }
        if (dbg == 11) {
            // Top-left 4 swatches show live Sky Probe: Zenith | Horizon | Ground | Sun Dir
            if (p.y >= 16 && p.y < 52 && p.x >= 16 && p.x < 160) {
                int slot = (p.x - 16) / 36;
                vec3 sw = (slot == 0) ? zen : (slot == 1) ? hor : (slot == 2) ? gnd : (sun_dir_ws * 0.5 + 0.5);
                imageStore(u_out, p, vec4(hdr_debug_map(sw), 1.0));
                return;
            }
            imageStore(u_out, p, vec4(0.0, 0.0, 0.0, 1.0));
            return;
        }
        if (dbg == 12 || dbg == 16 || dbg == 19) {
            imageStore(u_out, p, vec4(0.0, 0.0, 0.0, 1.0));
            return;
        }
        if (dbg == 17) {
            if (p.y >= 16 && p.y < 52 && p.x >= 16 && p.x < 160) {
                int rel_x = p.x - 16;
                if ((rel_x % 36) < 32) {
                    int slot = rel_x / 36;
                    vec3 sw = (slot == 0) ? ((ubo.csm_dist.w > 0.5) ? vec3(0.05, 0.85, 0.20) : vec3(0.85, 0.05, 0.05))
                            : (slot == 1) ? vec3(0.15, 0.85, 0.95)
                            : (slot == 2) ? vec3(0.95, 0.85, 0.15)
                                          : vec3(0.95, 0.45, 0.15);
                    imageStore(u_out, p, vec4(hdr_debug_map(sw), 1.0));
                    return;
                }
            }
            imageStore(u_out, p, vec4(scene.rgb * 0.18, 1.0));
            return;
        }
        if (dbg == 18) {
            if (p.y >= 16 && p.y < 52 && p.x >= 16 && p.x < 52) {
                vec3 sw = (ubo.cfg11.w > 0.5) ? vec3(0.05, 0.85, 0.20) : vec3(0.85, 0.05, 0.05);
                imageStore(u_out, p, vec4(hdr_debug_map(sw), 1.0));
                return;
            }
            vec4 fvol = (ubo.cfg11.w > 0.5) ? sample_froxel(uv, 260.0) : vec4(0.0, 0.0, 0.0, 1.0);
            imageStore(u_out, p, vec4(hdr_debug_map(fvol.rgb * 2.5), 1.0));
            return;
        }
        vec3 sky_out = (dbg == 0 && stage_mode != 1) ? composite_volume(scene.rgb, uv, 260.0) : scene.rgb;
        if (dbg == 0) {
            float y_sky_vol = dot(max(sky_out, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
            probe_write_stages(p, probe_y_base, probe_y_base, probe_y_base, probe_y_base,
                               probe_y_base, y_sky_vol, ao, 0.0, center_N, 1.0);
        }
        imageStore(u_out, p, vec4(max(sky_out, vec3(0.0)), scene.a));
        return;
    }

    if (dbg == 18) {
        if (p.y >= 16 && p.y < 52 && p.x >= 16 && p.x < 52) {
            vec3 sw = (ubo.cfg11.w > 0.5) ? vec3(0.05, 0.85, 0.20) : vec3(0.85, 0.05, 0.05);
            imageStore(u_out, p, vec4(hdr_debug_map(sw), 1.0));
            return;
        }
        vec4 fvol = (ubo.cfg11.w > 0.5) ? sample_froxel(uv, center_z) : vec4(0.0, 0.0, 0.0, 1.0);
        float near_w = smoothstep(0.35, 1.5, center_z);
        imageStore(u_out, p, vec4(hdr_debug_map(fvol.rgb * 2.5 * near_w), 1.0));
        return;
    }

    if (dbg == 17) {
        if (p.y >= 16 && p.y < 52 && p.x >= 16 && p.x < 160) {
            int rel_x = p.x - 16;
            if ((rel_x % 36) < 32) {
                int slot = rel_x / 36;
                vec3 sw = (slot == 0) ? ((ubo.csm_dist.w > 0.5) ? vec3(0.05, 0.85, 0.20) : vec3(0.85, 0.05, 0.05))
                        : (slot == 1) ? vec3(0.15, 0.85, 0.95)
                        : (slot == 2) ? vec3(0.95, 0.85, 0.15)
                                      : vec3(0.95, 0.45, 0.15);
                imageStore(u_out, p, vec4(hdr_debug_map(sw), 1.0));
                return;
            }
        }
        vec3 view_pos = uv_to_view(uv, center_z);
        int casc = -1;
        vec3 dbg_uvz = vec3(0.0);
        float csm_vis = sample_csm_3d(view_pos, casc, dbg_uvz);
        bool sm_lit = (!have_sm) || (sm.r > 0.5);
        bool csm_lit = (csm_vis > 0.5);
        vec3 casc_tint = (casc == 0) ? vec3(0.68, 0.84, 0.88)
                       : (casc == 1) ? vec3(0.86, 0.84, 0.66)
                       : (casc == 2) ? vec3(0.84, 0.72, 0.88)
                                     : vec3(0.50, 0.50, 0.50);
        vec3 vis_col;
        if (casc < 0) {
            vis_col = vec3(0.35, 0.35, 0.12);
        } else if (csm_lit && sm_lit) {
            vis_col = casc_tint;
        } else if (!csm_lit && !sm_lit) {
            vis_col = vec3(0.12, 0.16, 0.28);
        } else if (!csm_lit && sm_lit) {
            vis_col = vec3(0.10, 0.90, 0.20); // CSM shadowed, native SunShadowMask lit
        } else {
            vis_col = vec3(0.90, 0.15, 0.75); // CSM lit, native SunShadowMask shadowed (char/cloud/mismatch)
        }
        imageStore(u_out, p, vec4(hdr_debug_map(vis_col), 1.0));
        return;
    }

    if (dbg == 14) {
        vec3 sw;
        if (draw_light_swatches(p, sun_dir_ws, sun_w, sw)) {
            imageStore(u_out, p, vec4(hdr_debug_map(sw), 1.0));
            return;
        }
        vec3 view_pos = uv_to_view(uv, center_z);
        vec3 world_pos = (ubo.inv_v_trans.w > 0.5) ? (ubo.inv_v_trans.xyz + vs_to_ws_vec(view_pos)) : vec3(0.0);
        vec3 diag_vis = scene.rgb * 0.22;
        int n_pts = clamp(int(ubo.engine_char_dir.w + 0.5), 0, 8);
        if (ubo.inv_v_trans.w > 0.5) {
            for (int i = 0; i < n_pts; ++i) {
                vec3 pt_pos = ubo.pt_pos_rad[i].xyz;
                float pt_rad = max(ubo.pt_pos_rad[i].w, 0.1);
                vec3 pt_col = ubo.pt_col_int[i].rgb;
                float d = length(world_pos - pt_pos);
                float att = pow(clamp(1.0 - d / pt_rad, 0.0, 1.0), 2.0);
                float ring = smoothstep(0.08, 0.0, abs(d - pt_rad));
                diag_vis += pt_col * (att * 0.55 + ring * 0.20);
            }
        }
        imageStore(u_out, p, vec4(hdr_debug_map(diag_vis), 1.0));
        return;
    }

    // mat_id is flags & 3 and, measured over five frames (handover 202), it splits as
    //   0 = sky/background (flags 0x00) and terrain/grass (0x04, 0x84 - the grass lands here, not in 3),
    //   1 = world props (0x01, 0x11), 2 = characters (0x02, 0x12, 0x42, 0x52; 0x42 is the hair pass, toon row 123),
    //   3 = a tiny character-adjacent class (0.00-0.16% of the screen, toon row 128) - not foliage, not hair.
    // The distance rule below therefore reads "skip distant terrain and sky", which is what it always did.

    // Debug 20: the three readings of the flags byte side by side, so one screenshot answers "what is in this byte".
    // Left third = the whole Etc.a byte, middle third = Etc.a & 7, right third = Etc.b (the toon row the ramp indexes).
    if (dbg == 20) {
        float band_w = ubo.dims.x / 3.0;
        int band = (float(p.x) < band_w) ? 0 : ((float(p.x) < band_w * 2.0) ? 1 : 2);
        vec3 vis = vec3(0.0);
        if (p.y < 16) {
            // Legend strip: the ramp each band is showing, so the colours stay decodable in a saved screenshot.
            float lx = clamp((float(p.x) - float(band) * band_w) / band_w, 0.0, 1.0);
            vis = (band == 1) ? flags7_palette(uint(clamp(floor(lx * 8.0), 0.0, 7.0)))
                              : vec3(floor(lx * 255.0) / 255.0);
        } else if (band == 0) {
            vis = vec3(float(flags) / 255.0);
        } else if (band == 1) {
            vis = flags7_palette(flags & 7u);
        } else {
            vis = vec3(float(unpack_etc_b(getc.b)) / 255.0);
        }
        imageStore(u_out, p, vec4(vis, 1.0));
        return;
    }
    if (mat_id == 0u && center_z > 150.0 && dbg != 11 && dbg != 12 && dbg != 19) {
        vec4 far_color = scene;
        if (dbg == 0) {
            if (stage_mode != 1) {
                far_color.rgb = composite_volume(scene.rgb, uv, center_z);
            }
            float y_far_vol = dot(max(far_color.rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
            probe_write_stages(p, probe_y_base, probe_y_base, probe_y_base, probe_y_base,
                               probe_y_base, y_far_vol, ao, 0.0, center_N, 1.0);
        }
        imageStore(u_out, p, (dbg == 16) ? vec4(0.0, 0.0, 0.0, 1.0) : far_color);
        return;
    }
    bool is_clay = (dbg == 13);

    if (dbg == 21) {
        uint eye_dbg_row = unpack_etc_b(getc.b);
        vec3 eye_dbg = vec3(0.04, 0.04, 0.05);
        if (eye_dbg_row == 1u) eye_dbg = vec3(0.85, 0.75, 0.10);
        if (eye_dbg_row == 1u && mat_id == 2u) {
            // Green: recognised eye pixel; orange tint: the local environment brightness the cornea uses
            // (engine ambient + screen-space GI). Bright orange = bright surroundings, dark = a dim corner.
            vec3 amb_dbg = (ubo.engine_amb_col.w > 0.5) ? max(ubo.engine_amb_col.rgb, vec3(0.0)) : gnd * 0.5;
            vec3 env_dbg = amb_dbg + max(gi_sample.rgb, vec3(0.0)) * 0.5;
            eye_dbg = mix(vec3(0.10, 1.0, 0.30), vec3(1.0, 0.60, 0.10),
                          clamp(dot(env_dbg, vec3(0.299, 0.587, 0.114)) * 1.5, 0.0, 1.0));
        }
        imageStore(u_out, p, vec4(hdr_debug_map(eye_dbg), 1.0));
        return;
    }
    if (dbg == 22) {
        // §1122 Phase 1.5: Per-pixel Semantic Material ID palette (0..17 from slot-7 R8_UINT u_gbuf_sem).
        ivec2 sem_sz = textureSize(u_gbuf_sem, 0);
        ivec2 sem_p = clamp(ivec2(uv * vec2(sem_sz)), ivec2(0), max(sem_sz - ivec2(1), ivec2(0)));
        uint sid = texelFetch(u_gbuf_sem, sem_p, 0).r;
        vec3 scol = vec3(0.06, 0.06, 0.08);
        if (sid == 1u)       scol = vec3(0.50, 0.54, 0.58); // StoneRock
        else if (sid == 2u)  scol = vec3(0.55, 0.32, 0.12); // WoodBark
        else if (sid == 3u)  scol = vec3(0.95, 0.78, 0.18); // MetalArmor
        else if (sid == 4u)  scol = vec3(0.76, 0.60, 0.34); // SoilSand
        else if (sid == 5u)  scol = vec3(0.84, 0.94, 1.00); // SnowIce
        else if (sid == 6u)  scol = vec3(0.16, 0.76, 0.24); // GrassFoliage
        else if (sid == 7u)  scol = vec3(0.10, 0.95, 1.00); // GlowingFlora
        else if (sid == 8u)  scol = vec3(0.08, 0.48, 0.95); // WaterLiquid
        else if (sid == 9u)  scol = vec3(0.98, 0.68, 0.54); // CharSkin
        else if (sid == 10u) scol = vec3(0.32, 0.22, 0.85); // CharHair
        else if (sid == 11u) scol = vec3(0.86, 0.18, 0.32); // ClothLeather
        else if (sid == 12u) scol = vec3(1.00, 1.00, 1.00); // CharEye
        else if (sid == 13u) scol = vec3(0.92, 0.22, 0.92); // CrystalGlass
        else if (sid == 14u) scol = vec3(0.52, 0.82, 0.98); // CloudSkyVfx
        else if (sid == 15u) scol = vec3(0.36, 0.46, 0.62); // Architecture
        else if (sid == 16u) scol = vec3(1.00, 0.58, 0.08); // EmissiveLamp
        else if (sid == 17u) scol = vec3(0.56, 0.28, 0.68); // TitanBody
        float shade = mix(0.55, 1.05, clamp(center_N.y * 0.5 + 0.5, 0.0, 1.0));
        imageStore(u_out, p, vec4(hdr_debug_map(scol * shade), 1.0));
        return;
    }
    float char_scale = (mat_id == 2u) ? clamp(1.0 - ubo.cfg0.z, 0.0, 1.0) : 1.0;

    vec3 view_pos = uv_to_view(uv, center_z);
    vec3 V_vs = normalize(-view_pos);
    vec3 N_vs = center_N;
    vec3 R_vs = reflect(-V_vs, N_vs);
    vec3 N_ws = vs_to_ws(N_vs);
    vec3 R_ws = vs_to_ws(R_vs);
    vec3 V_ray_ws = vs_to_ws(normalize(view_pos));
    bool have_world_pos = (ubo.inv_v_trans.w > 0.5 && ubo.inv_v_row0.w > 0.5);
    vec3 world_pos = have_world_pos ? (ubo.inv_v_trans.xyz + vs_to_ws_vec(view_pos)) : vec3(0.0);

    if (dbg == 19) {
        if (mat_id != 2u) {
            imageStore(u_out, p, vec4(0.0, 0.0, 0.0, 1.0));
            return;
        }
        uint drow = unpack_etc_b(getc.b);
        vec3 dbg_key = normalize(mix(eng_chr_d, eng_sun_d, smoothstep(0.02, 0.25, sun_w)));
        float dtu = clamp(dot(N_ws, dbg_key) * 0.5 + 0.5, 0.0, 1.0);
        vec3 dgrad = toon_grad_color(drow, dtu, toon_grad_day_w(smoothstep(0.08, 0.30, sun_w)), ubo.toon_cfg.z > 0.5);
        imageStore(u_out, p, vec4(hdr_debug_map(pow(max(dgrad, vec3(0.0)), vec3(2.2)) * 1.5), 1.0));
        return;
    }
