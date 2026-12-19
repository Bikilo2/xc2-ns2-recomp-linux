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
};

Gen2MatResult pbr_eval_material(vec4 getc) {
    Gen2MatResult res;
    res.flags = uint(getc.a * 255.0 + 0.1);
    res.etc_b = uint(clamp(floor(getc.b * 255.0 + 0.5), 0.0, 255.0));
    res.mat_id = res.flags & 3u;
    res.m0 = getc.r;
    res.r0 = clamp(1.0 - getc.g, 0.04, 0.995);
    res.r1 = res.r0;
    res.m1 = res.m0;
    res.spec_scale = 1.0;
    res.hit_rule = -1;

    bool want_eval = (ubo.gen2_mat_cfg.x > 0.5) || (ubo.gen2_mat_cfg.y > 0.5);
    if (!want_eval) return res;
    // Characters (mat_id == 2), character accessories (mat_id == 3), and sky (flags == 0) are strictly protected.
    if (res.mat_id == 2u || res.mat_id == 3u || res.flags == 0u) return res;

    for (int i = 0; i < 8; ++i) {
        vec4 rm = ubo.gen2_rule_match[i];
        if (rm.x < 0.5) continue;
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
    return res;
}

struct Gen2CharSubmat {
    float eye;
    float hair;
    float metal;
    float skin;
    float cloth;
};

Gen2CharSubmat pbr_eval_char_submat(uint mat_id, uint flags, uint toon_row, float roughness, float metalness,
                                    float center_z, float raw_albedo_luma, float char_metal, float char_skin) {
    Gen2CharSubmat s;
    bool is_acc_metal = (mat_id == 3u);
    s.eye = (!is_acc_metal && toon_row == 1u && metalness < 0.15 && center_z < 8.0 && raw_albedo_luma > 0.015) ? 1.0 : 0.0;
    // Hair: flags&0x40 (excluding 0x52 with 0x10 bit) OR known character hair toon rows (4=Pyra, 6=Rex/Nia, 7=Driver Nia, 122=Blade Nia hair [flags&0x10==0], 123=Mythra, 181=DLC Blade Nia).
    // Real hair has m0 ~ 0.00; tightening metalness < 0.08 excludes Blade Nia DLC dress (m0=0.271), Mythra boots (0x52, m0=0.125), and NS2 Mythra dress (0x42, B=234, m0=0.157).
    bool hair_row = (toon_row == 4u || toon_row == 6u || toon_row == 7u || toon_row == 123u || toon_row == 181u ||
                     (toon_row == 122u && (flags & 0x10u) == 0u));
    bool hair_flag = ((flags & 0x40u) != 0u && (flags & 0x10u) == 0u && toon_row != 234u);
    s.hair = (!is_acc_metal && (hair_flag || hair_row) && metalness < 0.08 && s.eye < 0.5) ? 1.0 : 0.0;
    // High-roughness fabric (e.g. Nia dress r0=0.902, m0=0.443) is cloth, not shiny metal armor.
    s.metal = is_acc_metal ? 1.0 : ((s.eye < 0.5 && s.hair < 0.5) ? char_metal * (1.0 - smoothstep(0.76, 0.86, roughness)) : 0.0);
    float skin_row = (!is_acc_metal && (toon_row == 2u || toon_row == 5u) && metalness < 0.05 && roughness > 0.85) ? 1.0 : 0.0;
    // Exclude known warm-colored cloth/fur rows (B=15 Driver Nia jumpsuit, B=228 Nopon fur / Pyra plush cloak) from RGB skin heuristic.
    float eff_char_skin = (toon_row == 15u || toon_row == 228u) ? 0.0 : char_skin;
    s.skin = (!is_acc_metal && s.eye < 0.5 && s.hair < 0.5) ? max(eff_char_skin, skin_row) * (1.0 - s.metal) : 0.0;
    s.cloth = clamp(1.0 - s.eye - s.hair - s.metal - s.skin, 0.0, 1.0);
    return s;
}
