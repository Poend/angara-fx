#pragma once

#include "vm_external.h"
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/transform3d.hpp>

namespace nbvm {
// A frame contains source-space component and bone transforms. Store it with
// the VM parameters, so all spawn batches see the same animation history.
godot::Dictionary skeleton_frame(const godot::Variant &host);

struct SkeletalQuery {
    enum Operation { Count, FilteredCount, FilteredAt, Random, RandomFiltered, Transform } op = Count;
    struct Pose {
        godot::Vector3 position;
        godot::Quaternion rotation;
        godot::Vector3 scale;
    };
    struct Frame {
        godot::Transform3D component;
        godot::Array bones;
        Pose pose(int index, bool world) const;
    } current, previous;

    bool world = false, interpolated = false;
    int excluded = -1;
    float inv_delta = 0;
    std::vector<int> filtered;
    static bool bind(ExternalBinding &binding, const godot::Dictionary &info,
                     const godot::Dictionary &parameters, int inputs, godot::TypedArray<godot::String> &errors);
    void prepare(const ExternalBinding &binding, const godot::Dictionary &now, const godot::Dictionary &prev);
    void sample(const ExternalInputs &in, ExternalOutputs &out, uint32_t &counter, uint32_t &random_state) const;
};
} // namespace nbvm
