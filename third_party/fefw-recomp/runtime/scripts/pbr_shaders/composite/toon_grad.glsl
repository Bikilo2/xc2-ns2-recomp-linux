const uint kToonGradW = 512u;
const uint kToonGradH = 256u;

vec3 toon_grad_sample(uint table, uint row, float u) {
    float xf = clamp(u, 0.0, 1.0) * float(kToonGradW - 1u);
    uint x0 = uint(xf);
    uint x1 = min(x0 + 1u, kToonGradW - 1u);
    float fx = xf - float(x0);
    uint base = (table * kToonGradH + min(row, kToonGradH - 1u)) * kToonGradW;
    vec3 c0 = unpackUnorm4x8(tgrad.toon_grad_words[base + x0]).rgb;
    vec3 c1 = unpackUnorm4x8(tgrad.toon_grad_words[base + x1]).rgb;
    return mix(c0, c1, fx);
}

// day_w in [0,1] mixes the night table (0) with the day table (1); dlc picks the toon_dlc_grad pair.
vec3 toon_grad_color(uint row, float u, float day_w, bool dlc) {
    uint t0 = dlc ? 2u : 0u;
    vec3 g_day = toon_grad_sample(t0, row, u);
    vec3 g_night = toon_grad_sample(t0 + 1u, row, u);
    return mix(g_night, g_day, clamp(day_w, 0.0, 1.0));
}

// The runtime can force the day/night table mix (toon_cfg.w >= 0) so the night ramp can be judged in daylight; a
// negative value follows the engine's sun weight. This moves the table choice only, not the surrounding lighting.
float toon_grad_day_w(float auto_w) {
    return (ubo.toon_cfg.w >= 0.0) ? clamp(ubo.toon_cfg.w, 0.0, 1.0) : clamp(auto_w, 0.0, 1.0);
}

// XC3's hair "SNN" (symmetric nearest neighbour) post filter: compare a pixel with a pair of opposite neighbours and
// keep the one closer in colour, horizontally only (the game's own performance optimisation, see the research repo's
// hair page). Here it smooths the scene base under hair pixels before the character shading, so 4.5e's anisotropic
// highlight stays sharp on top of a calmer base. The row list is the subset of XC2 hair material ids that no non-hair
