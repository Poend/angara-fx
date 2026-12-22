#pragma once

#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/variant/vector3i.hpp>
#include <algorithm>
#include <cmath>

namespace godot {
// Packed samples are world distances in centimetres, with X varying fastest.
// Use the same grid contract for GPU uploads and CPU simulation fallbacks.
struct NBDistanceFieldGrid {
    Vector3i dimensions;
    Vector3 origin, spacing;
    PackedFloat32Array values;

    explicit NBDistanceFieldGrid(const Dictionary &grid)
        : dimensions(grid.get("dimensions", Vector3i())), origin(grid.get("origin_cm", Vector3())),
          spacing(grid.get("spacing_cm", Vector3())), values(grid.get("distances_cm", PackedFloat32Array())) {}

    bool valid() const {
        const auto &d = dimensions;
        return d.x >= 2 && d.y >= 2 && d.z >= 2 && origin.is_finite() && spacing.is_finite() &&
               spacing.x > 0 && spacing.y > 0 && spacing.z > 0 &&
               values.size() / d.x / d.y == d.z && int64_t(d.x) * d.y * d.z == values.size();
    }

    bool sample(const Vector3 &point, float &distance, Vector3 &gradient) const {
        const Vector3 q = (point - origin) / spacing;
        if (!q.is_finite()) return false;
        Vector3i cell;
        for (int axis = 0; axis < 3; ++axis) {
            if (q[axis] < 0 || q[axis] > dimensions[axis] - 1) return false;
            cell[axis] = std::min(int(q[axis]), dimensions[axis] - 2);
        }
        const Vector3 f = q - Vector3(cell);
        distance = 0;
        gradient = Vector3();
        for (int corner = 0; corner < 8; ++corner) {
            const Vector3i bit(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
            const Vector3i index = cell + bit;
            const int64_t j = index.x + int64_t(dimensions.x) * (index.y + int64_t(dimensions.y) * index.z);
            const float value = values[j];
            const Vector3 w(bit.x ? f.x : 1 - f.x, bit.y ? f.y : 1 - f.y, bit.z ? f.z : 1 - f.z);
            distance += w.x * w.y * w.z * value;
            const Vector3 slope(bit.x ? 1 : -1, bit.y ? 1 : -1, bit.z ? 1 : -1);
            gradient += value * slope * Vector3(w.y * w.z, w.x * w.z, w.x * w.y) / spacing;
        }
        // UE returns a +Z sentinel if the query has no resident field page.
        return std::isfinite(distance) && gradient.is_finite() && gradient.length_squared() >= 1e-10 &&
               !(distance > 0 && gradient == Vector3(0, 0, 0.001f));
    }

    template <class Field>
    static bool project(const Field &field, Vector3 &point, double &distance, Vector3 &normal) {
        distance = 0;
        normal = Vector3();
        if (!field.valid()) return false;
        bool any_sample = false;
        for (int pass = 0; pass < 3; ++pass) {
            float delta;
            Vector3 gradient;
            // An invalid query returns its input unchanged. It cannot undo a
            // previous projection or become resident by retrying that point.
            if (!field.sample(point, delta, gradient)) break;
            const Vector3 axis = gradient.normalized();
            point -= axis * delta;
            normal += axis;
            distance += delta;
            any_sample = true;
        }
        normal = normal.length_squared() >= 1e-10 ? normal.normalized() : Vector3();
        return any_sample;
    }
};
} // namespace godot
