// Activision GTAO multi-bounce approximation, Jimenez et al. 2016 ("Practical Realtime Strategies for Accurate
// Indirect Occlusion"). The six-line expression follows Community Shaders' MultiBounceAO (package/Shaders/Common/
// Shading.hlsli, GPL-3.0); see THIRD_PARTY_NOTICES.md.
vec3 multi_bounce_ao(vec3 albedo, float ao) {
    vec3 a = 2.0404 * albedo - 0.3324;
    vec3 b = -4.7951 * albedo + 0.6417;
    vec3 c = 2.7552 * albedo + 0.6903;
    return max(vec3(ao), ((ao * a + b) * ao + c) * ao);
}

vec3 hdr_debug_map(vec3 c) {
    vec3 v = max(c, vec3(0.0));
    return (v / (vec3(1.0) + v)) * 0.55;
}

vec3 flags7_palette(uint v) {
    // Eight distinct colours for the low three bits of the material flags byte (debug view 20, middle band).
    if (v == 0u) return vec3(0.22, 0.22, 0.24);
    if (v == 1u) return vec3(0.15, 0.85, 0.30);
    if (v == 2u) return vec3(0.10, 0.80, 0.95);
    if (v == 3u) return vec3(0.95, 0.85, 0.15);
    if (v == 4u) return vec3(0.85, 0.20, 0.75);
    if (v == 5u) return vec3(0.25, 0.35, 0.95);
    if (v == 6u) return vec3(0.95, 0.50, 0.12);
    return vec3(0.95, 0.95, 0.95);
}
