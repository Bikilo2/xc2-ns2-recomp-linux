struct Gen2MatResult {
    uint flags;
    uint etc_b;
    uint mat_id;
    float r0;
    float m0;
    float r1;
    float m1;
    float spec_scale;
    int hit_rule;
    bool sem_applied;
};

// §1122 Phase 3: Semantic-ID-aware M1 physical material calibration (bit-identical fallback when sem_id == 0).
Gen2MatResult pbr_eval_material_sem(vec4 getc, uint sem_id) {
    Gen2MatResult res;
    res.flags = uint(getc.a * 255.0 + 0.1);
    res.etc_b = unpack_etc_b(getc.b);
    res.mat_id = res.flags & 3u;
    res.m0 = getc.r;
    res.r0 = clamp(1.0 - getc.g, 0.04, 0.995);
    res.r1 = res.r0;
    res.m1 = res.m0;
    res.spec_scale = 1.0;
    res.hit_rule = -1;
    res.sem_applied = false;

    bool want_eval = (ubo.gen2_mat_cfg.x > 0.5) || (ubo.gen2_mat_cfg.y > 0.5);
    if (!want_eval) return res;
    // Characters (mat_id == 2), character accessories (mat_id == 3), and sky (flags == 0) are strictly protected.
    if (res.mat_id == 2u || res.mat_id == 3u || res.flags == 0u) return res;

    for (int i = 0; i < 8; ++i) {
        vec4 rm = ubo.gen2_rule_match[i];
        if (rm.x < 0.5) continue;
        // Phase 3 guard: when Semantic Material ID is stamped, generic Rule 1 wood-band fires strictly on WoodBark (2)
        // (protects StoneRock, Architecture, MetalArmor, TitanBody/Uraya cavern walls, SnowIce, and flora).
        if (i == 1 && sem_id != 0u && sem_id != 2u) continue;
        uint want_flags = uint(rm.y + 0.5);
        if (res.flags != want_flags) continue;
        if (rm.z > 0.5) {
            uint want_b = uint(rm.w + 0.5);
            if (res.etc_b != want_b) continue;
        }
        vec4 rg = ubo.gen2_rule_gate[i];
        if (res.r0 < rg.x || res.r0 > rg.y) continue;
        if (res.m0 < rg.z || res.m0 > rg.w) continue;
        res.hit_rule = i;
        if (ubo.gen2_mat_cfg.x > 0.5) {
            vec4 ra = ubo.gen2_rule_adj[i];
            vec4 re = ubo.gen2_rule_ext[i];
            float rmin = clamp(ra.z, 0.04, 0.995);
            float rmax = clamp(max(ra.w, rmin), 0.04, 0.995);
            res.r1 = clamp(res.r0 * ra.x + ra.y, rmin, rmax);
            res.m1 = clamp(res.m0 + re.x, 0.0, 1.0);
            res.spec_scale = max(re.y, 0.0);
        }
        break;
    }

    // Phase 3: Semantic Material ID physical priors on world pixels not already remapped by an explicit M1 rule.
    if (res.hit_rule < 0 && sem_id != 0u && ubo.gen2_mat_cfg.x > 0.5) {
        if (sem_id == 1u || sem_id == 15u || sem_id == 17u) {
            // StoneRock / Architecture / TitanBody: crisp mineral matte floor (prevents plastic stone)
            res.r1 = max(res.r0, 0.52);
            res.spec_scale = 0.92;
            res.sem_applied = true;
        } else if (sem_id == 2u) {
            // WoodBark: warm organic matte (true wood only, zero Tantal stone false positives)
            res.r1 = clamp(res.r0 * 1.05 + 0.04, 0.55, 0.96);
            res.spec_scale = 0.85;
            res.sem_applied = true;
        } else if (sem_id == 3u) {
            // MetalArmor (world metal props/airships/pipes): crisp metallic sheen
            res.r1 = clamp(res.r0 * 0.82, 0.14, 0.68);
            res.spec_scale = 1.15;
            res.sem_applied = true;
        } else if (sem_id == 4u) {
            // SoilSand: matte earth
            res.r1 = max(res.r0, 0.68);
            res.spec_scale = 0.82;
            res.sem_applied = true;
        } else if (sem_id == 5u) {
            // SnowIce: crisp dielectric snow/ice sparkle
            res.r1 = clamp(res.r0 * 0.85, 0.22, 0.72);
            res.spec_scale = 1.12;
            res.sem_applied = true;
        } else if (sem_id == 6u || sem_id == 7u) {
            // GrassFoliage / GlowingFlora: soft organic dielectric (kills plastic grass specular without dulling meadows)
            res.r1 = max(res.r0, 0.56);
            res.spec_scale = 0.95;
            res.sem_applied = true;
        } else if (sem_id == 8u || sem_id == 13u) {
            // WaterLiquid / CrystalGlass: clean smooth dielectric
            res.r1 = min(res.r0, 0.22);
            res.spec_scale = 1.15;
            res.sem_applied = true;
        } else if (sem_id == 11u) {
            // ClothLeather (world banners/tents/rugs): soft matte fabric
            res.r1 = max(res.r0, 0.62);
            res.spec_scale = 0.88;
            res.sem_applied = true;
        }
    }
    return res;
}

Gen2MatResult pbr_eval_material(vec4 getc) {
    return pbr_eval_material_sem(getc, 0u);
}

struct Gen2CharSubmat {
    float eye;
    float hair;
    float metal;
    float skin;
    float cloth;
};

// §1122 Phase 3: Semantic-ID-aware M3 Character Sub-Material classification (bit-identical fallback when sem_id == 0).
Gen2CharSubmat pbr_eval_char_submat_sem(uint mat_id, uint flags, uint toon_row, float roughness, float metalness,
                                        float center_z, float raw_albedo_luma, float char_metal, float char_skin,
                                        uint sem_id) {
    Gen2CharSubmat s;
    bool is_acc_metal = (mat_id == 3u);
    bool sem_eye = (sem_id == 12u && !is_acc_metal && center_z < 12.0 && raw_albedo_luma > 0.010);
    s.eye = (sem_eye || (!is_acc_metal && toon_row == 1u && metalness < 0.15 && center_z < 8.0 && raw_albedo_luma > 0.015)) ? 1.0 : 0.0;
    // Hair: authoritative CharHair (10) OR legacy flags&0x40 / known toon rows.
    bool hair_row = (toon_row == 4u || toon_row == 6u || toon_row == 7u || toon_row == 123u || toon_row == 181u ||
                     (toon_row == 122u && (flags & 0x10u) == 0u));
    bool hair_flag = ((flags & 0x40u) != 0u && (flags & 0x10u) == 0u && toon_row != 234u);
    bool sem_hair = (sem_id == 10u && !is_acc_metal && metalness < 0.18);
    s.hair = (!is_acc_metal && (sem_hair || ((hair_flag || hair_row) && metalness < 0.08)) && s.eye < 0.5) ? 1.0 : 0.0;
    // Metal armor: boost stylized armor trim when sem_id == MetalArmor (3) and roughness < 0.72.
    float eff_cm = (sem_id == 3u && roughness < 0.72) ? max(char_metal, 0.78) : char_metal;
    s.metal = is_acc_metal ? 1.0 : ((s.eye < 0.5 && s.hair < 0.5) ? eff_cm * (1.0 - smoothstep(0.76, 0.86, roughness)) : 0.0);
    // Skin: authoritative CharSkin (9) on dedicated face/skin textures; on combined ClothLeather/Unknown atlases keep toon_row + RGB fallback.
    float skin_row = (!is_acc_metal && (toon_row == 2u || toon_row == 5u) && metalness < 0.05 && roughness > 0.85) ? 1.0 : 0.0;
    float sem_skin = (!is_acc_metal && sem_id == 9u && metalness < 0.25) ? 1.0 : 0.0;
    // Exclude CrystalGlass (13) / MetalArmor (3) / warm cloth/fur rows from RGB skin heuristic.
    bool block_rgb_skin = (toon_row == 15u || toon_row == 228u || sem_id == 13u || sem_id == 3u);
    float eff_char_skin = block_rgb_skin ? 0.0 : char_skin;
    s.skin = (!is_acc_metal && s.eye < 0.5 && s.hair < 0.5) ? max(sem_skin, max(eff_char_skin, skin_row)) * (1.0 - s.metal) : 0.0;
    s.cloth = clamp(1.0 - s.eye - s.hair - s.metal - s.skin, 0.0, 1.0);
    return s;
}

Gen2CharSubmat pbr_eval_char_submat(uint mat_id, uint flags, uint toon_row, float roughness, float metalness,
                                    float center_z, float raw_albedo_luma, float char_metal, float char_skin) {
    return pbr_eval_char_submat_sem(mat_id, flags, toon_row, roughness, metalness, center_z, raw_albedo_luma, char_metal, char_skin, 0u);
}

struct Gen2M4WetResult {
    float wet_mask;
    float eff_rough;
    float albedo_mul;
    bool is_foliage;
};

Gen2M4WetResult pbr_eval_m4_wetness(uint flags, uint mat_id, float base_rough, float metalness,
                                    float n_ws_y, float center_z) {
    Gen2M4WetResult r;
    r.wet_mask = 0.0;
    r.eff_rough = base_rough;
    r.albedo_mul = 1.0;
    r.is_foliage = (mat_id == 0u && (flags & 0x04u) != 0u);
    if (ubo.gen2_world_cfg0.x > 0.5) {
        float m4_w = clamp(ubo.gen2_world_cfg0.y, 0.0, 1.0);
        if (m4_w > 0.005 && flags != 0u && mat_id != 2u && mat_id != 3u) {
            float up_w = smoothstep(0.20, 0.80, n_ws_y);
            float dist_w = 1.0 - smoothstep(140.0, 420.0, center_z);
            r.wet_mask = m4_w * up_w * dist_w * (r.is_foliage ? 0.30 : 1.0);
            r.eff_rough = mix(r.eff_rough, mix(0.06, 0.16, metalness), r.wet_mask * clamp(ubo.gen2_world_cfg0.z, 0.0, 1.0) * (1.0 - metalness * 0.65));
            r.albedo_mul = mix(1.0, 1.0 - clamp(ubo.gen2_world_cfg0.w, 0.0, 0.6), r.wet_mask * (1.0 - metalness));
        }
        if (r.is_foliage && ubo.gen2_world_cfg2.y > 0.005) {
            float f_soft = clamp(ubo.gen2_world_cfg2.y, 0.0, 1.0);
            r.eff_rough = max(r.eff_rough, mix(0.48, 0.84, f_soft));
        }
    }
    return r;
}
