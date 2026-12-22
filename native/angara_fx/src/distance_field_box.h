#pragma once

#include <godot_cpp/variant/vector3.hpp>
#include <algorithm>
#include <cmath>

namespace godot {

// A primitive box has a normalized cube distance field. UE scales interior
// mesh distances by the smallest axis, then bounds them by world-space box
// distance. Page boundaries overlap by one sample on the same world lattice.
struct NBDistanceFieldBox {
    Vector3 center, u, v, w, extent;
    float voxel;
    // Non-Lumen UE defaults: 20000 cm view distance, four clipmaps at 2x,
    // and a nominal 128 grid rounded up to groups of four 7-voxel pages.
    static constexpr float default_voxel_cm = (20000.f * 2.f / 8.f) / 140.f;

    NBDistanceFieldBox(Vector3 face, Vector3 du, Vector3 dv, Vector3 dw, float spacing)
        : center(face - dw), u(du.normalized()), v(dv.normalized()), w(dw.normalized()),
          extent(du.length(), dv.length(), dw.length()), voxel(spacing) {}

    bool valid() const {
        return center.is_finite() && extent.is_finite() && extent[extent.min_axis_index()] > 0 &&
               std::isfinite(voxel) && voxel > 0 &&
               std::abs(u.dot(v)) < 1e-5f && std::abs(u.dot(w)) < 1e-5f && std::abs(v.dot(w)) < 1e-5f;
    }

    float lattice(Vector3 point, float step) const {
        const Vector3 scaled = point / step;
        const Vector3 cell = scaled.floor(), f = scaled - cell;
        const float span = step * 4.f;
        float value = 0.f;
        for (int corner = 0; corner < 8; ++corner) {
            const Vector3 bit(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
            const Vector3 rel = (cell + bit) * step - center;
            const Vector3 q = Vector3(rel.dot(u), rel.dot(v), rel.dot(w)).abs() - extent;
            const Vector3 unit = q / extent;
            const float inside = std::min(0.f, float(unit[unit.max_axis_index()])) * extent[extent.min_axis_index()];
            const float d = q.max(Vector3()).length() + inside;
            const float encoded = std::clamp(0.5f + d / (2 * span), 0.f, 1.f);
            const float decoded = (std::floor(encoded * 255.f + .5f) / 255.f - .5f) * (2 * span);
            const Vector3 weight(bit.x ? f.x : 1 - f.x, bit.y ? f.y : 1 - f.y, bit.z ? f.z : 1 - f.z);
            value += weight.x * weight.y * weight.z * decoded;
        }
        return value;
    }

    bool sample(Vector3 point, float &distance, Vector3 &gradient) const {
        float step = voxel;
        // GetDistanceToNearestSurfaceGlobal accepts any unsaturated value.
        // GetDistanceFieldGradientGlobal switches levels at encoded 0.9 so
        // both neighboring samples stay clear of the narrow-band cutoff.
        bool have_distance = false;
        for (int level = 0; level < 4; ++level, step *= 2) {
            const float value = lattice(point, step);
            if (!have_distance && value < step * 4.f * (1.f - 1e-6f)) {
                distance = value;
                have_distance = true;
            }
            if (value >= step * 3.2f) continue;
            for (int axis = 0; axis < 3; ++axis) {
                Vector3 delta;
                delta[axis] = step * .5f;
                gradient[axis] = (lattice(point + delta, step) - lattice(point - delta, step)) / (64.f * step);
            }
            return gradient.is_finite() && gradient.length_squared() >= 1e-10f;
        }
        return false;
    }
};

// Keep the eight R8 corner samples, half-voxel central differences and
// clipmap fallback identical to the CPU path. No per-frame volume upload.
inline constexpr const char *nb_box_field_glsl = R"GLSL(
float nb_box_field_page(vec3 p, vec3 center, mat3 axes, vec3 extent, float spacing) {
    vec3 q = p / spacing, cell = floor(q), f = fract(q);
    float span = 4.0 * spacing, d = 0.0;
    for (int k = 0; k < 8; ++k) {
        vec3 b = vec3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
        vec3 local = abs(((cell + b) * spacing - center) * axes) - extent;
        vec3 unit = local / extent;
        float inside = min(0.0, max(unit.x, max(unit.y,unit.z))) * min(extent.x, min(extent.y,extent.z));
        float dist = length(max(local, vec3(0))) + inside;
        float encoded = clamp(0.5 + dist / (2.0 * span), 0.0, 1.0);
        vec3 w = mix(1.0 - f, f, b);
        d += w.x*w.y*w.z * (floor(encoded*255.0 + 0.5)/255.0 - 0.5) * (2.0 * span);
    }
    return d;
}
bool nb_box_field_query(vec3 p, vec3 center, mat3 axes, vec3 extent, float spacing, out float d, out vec3 grad) {
    bool haveDistance = false;
    for (int level = 0; level < 4; ++level, spacing *= 2.0) {
        float value = nb_box_field_page(p, center, axes, extent, spacing);
        if (!haveDistance && value < spacing * 4.0 * (1.0 - 1e-6)) {
            d = value;
            haveDistance = true;
        }
        if (value >= spacing * 3.2) continue;
        for (int i = 0; i < 3; ++i) {
            vec3 offset = vec3(0);
            offset[i] = 0.5 * spacing;
            grad[i] = (nb_box_field_page(p + offset, center, axes, extent, spacing)
                     - nb_box_field_page(p - offset, center, axes, extent, spacing)) / (64.0 * spacing);
        }
        return dot(grad,grad) >= 1e-10 && !any(isnan(grad)) && !any(isinf(grad));
    }
    return false;
}
bool nb_box_field_project(inout vec3 p, vec3 face, vec3 u, vec3 v, vec3 w, float spacing, int passes,
                          out float distanceSum, out vec3 normal) {
    vec3 extent = vec3(length(u),length(v),length(w));
    mat3 axes = mat3(u/extent.x, v/extent.y, w/extent.z);
    normal = vec3(0);
    distanceSum = 0.0;
    bool found = false;
    for (int i = 0; i < passes; ++i) {
        float d;
        vec3 grad;
        if (!nb_box_field_query(p, face - w, axes, extent, spacing, d, grad)) break;
        vec3 n = normalize(grad);
        p -= n * d;
        normal += n;
        distanceSum += d;
        found = true;
    }
    normal = dot(normal,normal) >= 1e-10 ? normalize(normal) : vec3(0);
    return found;
}
)GLSL";
} // namespace godot
