vec3 unpack_normal_rgba(vec4 gnom, bool allow_neg_z, bool flip_y) {
    vec2 e = gnom.rg * 2.0 - 1.0;
    if (flip_y) e.y = -e.y;
    float nz = sqrt(max(1.0 - dot(e, e), 0.0));
    if (allow_neg_z && gnom.a < 0.25) nz = -nz;
    return normalize(vec3(e.x, e.y, nz));
}

uint unpack_etc_b(float b) {
    return uint(clamp(floor(b * 255.0 + 0.5), 0.0, 255.0));
}

float ign(vec2 p, float frame) {
    vec2 pf = p + vec2(frame * 5.588238, frame * 5.588238);
    return fract(52.9829189 * fract(dot(pf, vec2(0.06711056, 0.00583715))));
}

vec3 uv_to_view_proj(vec2 uv, float dist, vec4 pxy) {
    vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return vec3((ndc.x - pxy.z) * dist * pxy.x,
                (ndc.y - pxy.w) * dist * pxy.y,
                -dist);
}

vec2 view_to_uv_proj(vec3 vpos, vec4 pxy) {
    float dist = max(-vpos.z, 0.01);
    float ndc_x = vpos.x / (dist * pxy.x) + pxy.z;
    float ndc_y = vpos.y / (dist * pxy.y) + pxy.w;
    return vec2(ndc_x * 0.5 + 0.5, 0.5 - ndc_y * 0.5);
}
