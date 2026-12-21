    vec4 dims;             // x: w, y: h, z: 1/w, w: 1/h
    vec4 proj_xy;          // x: |p32|/p00, y: |p32|/|p11|, z: jit_x, w: jit_y
    vec4 inv_v_row0;       // xyz: row 0 of inv(view) rotation, w: cam_valid
    vec4 inv_v_row1;       // xyz: row 1 of inv(view) rotation
    vec4 inv_v_row2;       // xyz: row 2 of inv(view) rotation
    vec4 inv_v_trans;      // xyz: camera world pos, w: inv_v_trans valid
    vec4 manual_sun_ws;    // xyz: normalized manual sun world dir, w: auto_sun
    vec4 engine_sun_dir;   // xyz: engine sun dir (toward sun), w: smoothed sun_weight [0, 1]
    vec4 engine_sun_col;   // rgb: engine sun color, a: sun_intensity
    vec4 engine_amb_col;   // rgb: engine ambient color, a: snapshot_valid
    vec4 engine_char_dir;  // xyz: engine char/toon key dir, w: point_light_count
    vec4 pt_pos_rad[8];    // xyz: world pos, w: radius
    vec4 pt_col_int[8];    // rgb: linear color, a: intensity
    vec4 cfg0;             // x: gtao_strength, y: cs_strength, z: toon_protection, w: split_x
    vec4 cfg1;             // x: debug_view, y: gtao_enable, z: cs_enable, w: ssgi_enable
    vec4 cfg2;             // x: ssgi_strength, y: ssgi_saturation, z: ssr_enable, w: ssr_strength
    vec4 cfg3;             // x: ibl_enable, y: ibl_strength, z: probe_px (-1 when idle), w: probe_py (-1 when idle)
    vec4 cfg4;             // x: skylight_strength, y: shadow_contrast, z: atmo_enable, w: atmo_strength
    vec4 cfg5;             // x: (retired atmo_density), y: (retired atmo_sun_halo), z: (retired atmo_start_dist), w: (retired relink_mode)
    vec4 cfg6;             // x: relink_ao_tint, y: relink_shadow_tint, z: relink_shadow_sat, w: relink_terminator_sss
    vec4 cfg7;             // x: relink_rim_strength, y: relink_rim_width, z: relink_rough_floor, w: relink_metal_boost
    vec4 cfg8;             // x: eye_strength (4.5d), y: relink_black_lift, z: shadow_mask_valid, w: point_light_pbr_strength
    vec4 cfg9;             // x: char_shadow_weight, y: char_armor_spec, z: cs_full_res, w: moon_strength
    vec4 cfg10;            // x: relink_char_light_couple, y: macro_variation, z: micro_normal_strength, w: (retired delight_strength, always 0)
    vec4 cfg11;            // x: atmo_height_fog, y: crystal_refract_strength, z: volumetric_strength, w: froxel_active
    vec4 csm_m0[4];        // LightViewProj cascade 0
    vec4 csm_m1[4];        // LightViewProj cascade 1
    vec4 csm_m2[4];        // LightViewProj cascade 2
    vec4 csm_dist;         // x: d0, y: d1, z: d2, w: csm_valid
    vec4 csm_bias;         // x: b0, y: b1, z: b2, w: convention_flags
    vec4 toon_cfg;         // x: ramp mode (0 off, 1 finished rgb, 2 base albedo), y: strength, z: DLC table, w: day-weight override (-1 = auto)
    vec4 eye_cfg2;         // x: environment colour (engine ambient + local GI), y: iris refraction/limbal, z: lid + sclera
    vec4 late_depth;       // xyz: rational depth transform, w: late_depth_mode (0=off, 1=generic fg, 2=cloud sea)
    vec4 eye_cfg3;         // x: sky reflection, y: limbal/pupil layer contrast, z: highlight level, w: continuous time (s)
    // ---- Gen-2 Material Remap & Unified Lighting (M0/M1/M2) ----
    vec4 gen2_mat_cfg;         // x: enabled, y: show_hit_mask, z: highlight_rule (-1 = all), w: version
    vec4 gen2_rule_match[8];   // x: enabled, y: flags, z: match_etc_b, w: etc_b
    vec4 gen2_rule_gate[8];    // x: r0_min, y: r0_max, z: m0_min, w: m0_max
    vec4 gen2_rule_adj[8];     // x: rough_scale, y: rough_bias, z: rough_min, w: rough_max
    vec4 gen2_rule_ext[8];     // x: metal_bias, y: spec_scale, z: 0, w: 0
    vec4 gen2_light_cfg0;      // x: enabled, y: (retired pt_diffuse_scale, always 0), z: pt_spec_scale, w: (retired native_light_dedup, always 0)
    vec4 gen2_light_cfg1;      // x: night_ambient_floor, y: indoor_outdoor_blend, z: cloud_sea_shore_fog, w: stage_mode (0=unified, 1=surface@#2409, 2=post@#3275)
    // ---- Gen-2 M3 Stylized Character Sub-Material & Shading ----
    vec4 gen2_char_cfg0;       // x: enabled, y: show_submat_mask, z: skin_sss_strength, w: skin_shadow_lift
    vec4 gen2_char_cfg1;       // x: hair_spec_strength, y: hair_stability, z: cloth_sheen_strength, w: cloth_shadow_sat
    vec4 gen2_char_cfg2;       // x: armor_spec_boost, y: shadow_ramp_strength, z: rim_strength, w: rim_width
    vec4 gen2_char_cfg3;       // x: contact_shadow_boost, y: skin_ssss_radius, z: hair_aniso_strand, w: face_shadow_softness
    // ---- Gen-2 M4 World Atmosphere & Environmental Response ----
    vec4 gen2_world_cfg0;      // x: enabled, y: eff_wetness, z: rain_roughness_drop, w: rain_albedo_darken
    vec4 gen2_world_cfg1;      // x: rain_puddle_strength, y: aerial_strength, z: aerial_start_dist, w: aerial_height_falloff
    vec4 gen2_world_cfg2;      // x: foliage_translucency, y: foliage_softness, z: water_crystal_boost, w: cloud_sea_relief
    vec4 gen2_world_cfg3;      // x: cloud_sea_transmittance, y: rock_triplanar_strength, z: rock_slope_detail, w: foliage_depth_detail
    // ---- R3-A Next-Gen Deferred Water (authoritative G-Buffer (flags & 0x0Fu) == 9u) ----
    vec4 gen2_water_cfg0;      // x: enabled, y: refl_strength, z: glint_strength, w: clarity_sss
