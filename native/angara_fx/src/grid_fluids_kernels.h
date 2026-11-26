#pragma once

namespace godot::nbgrid {

// High-performance GLSL 450 kernels for Niagara Fluids 3D Gas & FLIP simulations.
// All functions are pure GLSL and injected only into stages that reference them.

inline constexpr const char *trilinear_helpers = R"GLSL(
float nb_read_ch(ivec3 p, ivec3 sz, int ch, int count, int stride_base) {
    ivec3 c = clamp(p, ivec3(0), sz - ivec3(1));
    int idx = c.x + sz.x * (c.y + sz.y * c.z);
    return buf.v[idx + ch * count];
}
)GLSL";

inline constexpr const char *turbulence_kernel = R"GLSL(
vec3 nb_hash33(vec3 p3) {
    p3 = fract(p3 * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yxz + 33.33);
    return fract((p3.xxy + p3.yxx) * p3.zyx) * 2.0 - 1.0;
}
float nb_gnoise3(vec3 p) {
    vec3 i = floor(p);
    vec3 f = fract(p);
    vec3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    return mix(
        mix(mix(dot(nb_hash33(i + vec3(0,0,0)), f - vec3(0,0,0)),
                dot(nb_hash33(i + vec3(1,0,0)), f - vec3(1,0,0)), u.x),
            mix(dot(nb_hash33(i + vec3(0,1,0)), f - vec3(0,1,0)),
                dot(nb_hash33(i + vec3(1,1,0)), f - vec3(1,1,0)), u.x), u.y),
        mix(mix(dot(nb_hash33(i + vec3(0,0,1)), f - vec3(0,0,1)),
                dot(nb_hash33(i + vec3(1,0,1)), f - vec3(1,0,1)), u.x),
            mix(dot(nb_hash33(i + vec3(0,1,1)), f - vec3(0,1,1)),
                dot(nb_hash33(i + vec3(1,1,1)), f - vec3(1,1,1)), u.x), u.y),
        u.z);
}
vec3 nb_curl_noise3(vec3 p) {
    const float e = 0.1;
    vec3 dx = vec3(e, 0.0, 0.0);
    vec3 dy = vec3(0.0, e, 0.0);
    vec3 dz = vec3(0.0, 0.0, e);
    vec3 off1 = vec3(31.416, -47.853, 12.793);
    vec3 off2 = vec3(-23.141, 19.372, -61.518);
    float py1 = nb_gnoise3(p + dy + off1) - nb_gnoise3(p - dy + off1);
    float pz1 = nb_gnoise3(p + dz + off1) - nb_gnoise3(p - dz + off1);
    float px2 = nb_gnoise3(p + dx + off2) - nb_gnoise3(p - dx + off2);
    float pz2 = nb_gnoise3(p + dz + off2) - nb_gnoise3(p - dz + off2);
    float px0 = nb_gnoise3(p + dx) - nb_gnoise3(p - dx);
    float py0 = nb_gnoise3(p + dy) - nb_gnoise3(p - dy);
    return vec3(py1 - pz2, pz1 - px0, px2 - py0) * (0.25 / (2.0 * e));
}
float nb_band_mask(float v, vec2 band) {
    float lo = band.x;
    float hi = max(band.y, lo + 1e-5);
    return (v >= lo && v <= hi) ? 1.0 : 0.0;
}
vec3 nb_grid3d_turbulence(vec3 pos, float freq, float speed, float time_val, vec3 bias,
                          float density, vec2 d_band, float d_gain,
                          float temp, vec2 t_band, float t_gain) {
    float weight = d_gain * nb_band_mask(density, d_band) + t_gain * nb_band_mask(temp, t_band);
    if (abs(weight) < 1e-8) return vec3(0.0);
    float f = max(freq, 1e-6);
    vec3 q = pos * f + bias + vec3(0.0, 0.0, time_val * speed * 0.1);
    // Chain rule: curl_pos(N(pos * freq)) = freq * curl_q(N(q))
    return nb_curl_noise3(q) * (weight * f);
}
)GLSL";

inline constexpr const char *boundary_kernel = R"GLSL(
float nb_compute_box_boundary(ivec3 p, ivec3 sz, int open_flags, int width) {
    // Modern Grid3D resolves overlapping face masks in X, Y, Z order.
    // The legacy one-cell kernel returns its first matching face.
    int faces = (p.x < width ? 1 : 0) | (p.x >= sz.x-width ? 2 : 0) |
                (p.y < width ? 4 : 0) | (p.y >= sz.y-width ? 8 : 0) |
                (p.z < width ? 16 : 0) | (p.z >= sz.z-width ? 32 : 0);
    if (faces == 0) return 0.0;
    int side = width == 1 ? findLSB(faces) : findMSB(faces);
    return (open_flags & (1 << side)) != 0 ? 2.0 : 1.0;
}
)GLSL";

inline constexpr const char *pressure_v2_kernel = R"GLSL(
float nb_solve_pressure_v2(ivec3 pos, ivec3 sz, float spacing, float dt, float divergence,
                           int iteration, float center, float boundary, vec3 velocity,
                           vec3 solid_vel, bool use_solid_vel, float relaxation) {
    if (int(roundEven(boundary)) != 0) return 0.0;
    float neighbors = 0.0;
    float flux = 0.0;
    int divisor = 6;
    for (int axis = 0; axis < 3; ++axis) {
        for (int side = 1; side >= -1; side -= 2) {
            ivec3 other = pos;
            other[axis] += side;
            bool inside = all(greaterThanEqual(other, ivec3(0))) && all(lessThan(other, sz));
            int cell_type = inside ? int(roundEven(nb_read_boundary(other, sz))) : 2;
            if (cell_type == 1) {
                --divisor;
                float sv = use_solid_vel ? solid_vel[axis] : velocity[axis];
                flux += float(side) * (spacing / max(dt, 1e-6)) * sv;
            } else if (cell_type != 2) {
                neighbors += nb_read_pressure(other, sz);
            }
        }
    }
    if (divisor == 0) return 0.0;
    float next_p = (neighbors - spacing * spacing * divergence / max(dt, 1e-6) + flux) / float(divisor);
    float r = clamp(relaxation, 0.0, 1.0);
    float weight = r < 1e-8 ? 1.0 : float((pos.x + pos.y + pos.z + iteration + 1) & 1) * min(1.93, 1.0 + r);
    return (1.0 - weight) * center + weight * next_p;
}
)GLSL";

inline constexpr const char *dissipate_kernel = R"GLSL(
float nb_dissipate_float(float v, float rate, float dt, float sub_amount) {
    float d = v / (1.0 + max(0.0, rate * max(dt, 0.0)));
    return max(0.0, d - max(0.0, sub_amount * max(dt, 0.0)));
}
vec3 nb_dissipate_vec3(vec3 v, float rate, float dt) {
    return v / (1.0 + max(0.0, rate * max(dt, 0.0)));
}
)GLSL";

inline constexpr const char *vector_helpers = R"GLSL(
float nb_safe_vec_length(vec3 v, float threshold, float fallback_len) {
    float l = length(v);
    return l > threshold ? l : fallback_len;
}
vec3 nb_max_vec_by_length(vec3 a, vec3 b) {
    return dot(a, a) >= dot(b, b) ? a : b;
}
)GLSL";

} // namespace godot::nbgrid
