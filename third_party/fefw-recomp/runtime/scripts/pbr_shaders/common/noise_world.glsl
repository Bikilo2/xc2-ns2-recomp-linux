float hash21(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float vnoise2(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// Analytical 2D quintic-Hermite value noise: returns vec3(value [0..1], d/dx, d/dy)
vec3 vnoise2_grad(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u  = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    float k1 = b - a;
    float k2 = c - a;
    float k3 = a - b - c + d;
    float val = a + k1 * u.x + k2 * u.y + k3 * u.x * u.y;
    vec2 grad = du * vec2(k1 + k3 * u.y, k2 + k3 * u.x);
    return vec3(val, grad);
}

// Anti-aliased 3-band domain-warped geological rock height (zero-mean) + analytical 2D gradient:
// Domain warping breaks axis-aligned corduroy/parallel lines into organic broken rock shelves & facets.
// Band 0: warped tilted strata/ledges (~0.48-0.72 m^-1, visible up to ~180 m)
// Band 1: rotated chiseled rock facets (~1.65 m^-1, visible up to ~55 m)
// Band 2: fine mineral grain (~5.2 m^-1, visible up to ~16 m)
vec3 rock_plane_eval(vec2 uv_p, vec2 strata_scale, float w0, float w1, float w2) {
    float h = 0.0;
    vec2 g = vec2(0.0);

    // Organic low-frequency domain warp (destroys regular grid / parallel stripe alignment)
    vec2 warp = vec2(
        vnoise2(uv_p * 0.24 + vec2(3.1, 7.4)),
        vnoise2(uv_p * 0.24 + vec2(17.9, 11.2))
    ) - vec2(0.5);

    if (w0 > 0.005) {
        const mat2 rot12 = mat2(0.9781, -0.2079, 0.2079, 0.9781);
        vec2 p0 = (rot12 * (uv_p + warp * vec2(1.45, 0.95))) * strata_scale;
        vec3 n0 = vnoise2_grad(p0);
        float d0 = n0.x * 2.0 - 1.0;
        float r0_abs = sqrt(d0 * d0 + 0.035);
        float r0 = 1.0 - r0_abs;
        vec2 g0_lin = transpose(rot12) * (n0.yz * strata_scale);
        vec2 dr0 = (-2.0 * d0 / r0_abs) * g0_lin;
        h += (mix(n0.x, r0, 0.50) - 0.50) * (0.48 * w0);
        g += mix(g0_lin, dr0, 0.50) * (0.48 * w0);
    }
    if (w1 > 0.005) {
        const mat2 rot47 = mat2(0.6820, -0.7314, 0.7314, 0.6820);
        vec2 p1 = (rot47 * (uv_p + warp * 0.55)) * 1.65 + vec2(13.7, 7.3);
        vec3 n1 = vnoise2_grad(p1);
        float d1 = n1.x * 2.0 - 1.0;
        float r1_abs = sqrt(d1 * d1 + 0.035);
        float r1 = 1.0 - r1_abs;
        vec2 g1_uv = transpose(rot47) * (n1.yz * 1.65);
        vec2 dr1 = (-2.0 * d1 / r1_abs) * g1_uv;
        h += (mix(n1.x, r1, 0.55) - 0.50) * (0.36 * w1);
        g += mix(g1_uv, dr1, 0.55) * (0.24 * w1);
    }
    if (w2 > 0.005) {
        const mat2 rotm31 = mat2(0.8572, 0.5150, -0.5150, 0.8572);
        vec3 n2 = vnoise2_grad((rotm31 * uv_p) * 5.2 + vec2(29.1, 19.8));
        vec2 g2_uv = transpose(rotm31) * (n2.yz * 5.2);
        h += (n2.x - 0.50) * (0.16 * w2);
        g += g2_uv * (0.075 * w2);
    }
    return vec3(h, g);
}

// Anti-aliased 2-band domain-warped grass clump / blade-cluster relief (zero-mean) + analytical 2D gradient:
// Band 0: meadow tuft/clump undulation (~1.15 m^-1, visible up to ~95 m)
// Band 1: fine blade-cluster micro-tufts (~3.8 m^-1, visible up to ~30 m)
vec3 grass_tuft_eval(vec2 uv_p, float w0, float w1) {
    float h = 0.0;
    vec2 g = vec2(0.0);
    vec2 warp = vec2(
        vnoise2(uv_p * 0.35 + vec2(5.2, 13.7)),
        vnoise2(uv_p * 0.35 + vec2(19.4, 2.8))
    ) - vec2(0.5);
    if (w0 > 0.005) {
        const mat2 rot23 = mat2(0.9205, -0.3907, 0.3907, 0.9205);
        vec2 p0 = (rot23 * (uv_p + warp * 0.65)) * 1.15;
        vec3 n0 = vnoise2_grad(p0);
        float d0 = n0.x * 2.0 - 1.0;
        float d0_abs = sqrt(d0 * d0 + 0.08);
        float dome = 1.0 - d0_abs;
        vec2 g0 = transpose(rot23) * (n0.yz * 1.15);
        vec2 dd0 = (-2.0 * d0 / d0_abs) * g0;
        h += mix(n0.x - 0.50, dome - 0.55, 0.45) * (0.58 * w0);
        g += mix(g0, dd0, 0.45) * (0.42 * w0);
    }
    if (w1 > 0.005) {
        const mat2 rotm58 = mat2(0.5299, 0.8480, -0.8480, 0.5299);
        vec2 p1 = (rotm58 * (uv_p + warp * 0.25)) * 3.80 + vec2(17.1, 23.9);
        vec3 n1 = vnoise2_grad(p1);
        vec2 g1 = transpose(rotm58) * (n1.yz * 3.80);
        h += (n1.x - 0.50) * (0.42 * w1);
        g += g1 * (0.18 * w1);
    }
    return vec3(h, g);
}
