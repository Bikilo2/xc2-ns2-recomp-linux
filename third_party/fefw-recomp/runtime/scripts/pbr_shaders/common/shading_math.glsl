// Activision GTAO multi-bounce approximation, Jimenez et al. 2016 ("Practical Realtime Strategies for Accurate
// Indirect Occlusion"). The six-line expression follows Community Shaders' MultiBounceAO (package/Shaders/Common/
// Shading.hlsli, GPL-3.0); see THIRD_PARTY_NOTICES.md.
vec3 multi_bounce_ao(vec3 albedo, float ao) {
    vec3 a = 2.0404 * albedo - 0.3324;
    vec3 b = -4.7951 * albedo + 0.6417;
    vec3 c = 2.7552 * albedo + 0.6903;
    return max(vec3(ao), ((ao * a + b) * ao + c) * ao);
}
