// Non-negative HDR colour in one uint (the RGB9E5 layout: three 9-bit mantissas, one 5-bit exponent).
uint rxPackRgb9e5(vec3 c) {
    c = clamp(c, 0.0, 65408.0);
    const float m = max(c.r, max(c.g, c.b));
    if (!(m > 0.0)) return 0u;
    int e = max(int(floor(log2(m))), -16) + 16;
    float s = exp2(float(e - 24));
    if (floor(m / s + 0.5) > 511.0) {
        ++e;
        s *= 2.0;
    }
    const uvec3 v = min(uvec3(floor(c / s + 0.5)), uvec3(511u));
    return v.r | (v.g << 9) | (v.b << 18) | (uint(e) << 27);
}

vec3 rxUnpackRgb9e5(uint v) {
    return vec3(v & 511u, (v >> 9) & 511u, (v >> 18) & 511u) * exp2(float(int(v >> 27) - 24));
}
