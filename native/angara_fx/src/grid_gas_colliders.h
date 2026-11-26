#pragma once
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/variant/aabb.hpp>
#include <vector>

namespace godot::nbgrid {
// Nine vec4 rows, shared with the large-collider variant of the gas boundary shader.
struct GasCollider {
    float position_radius[4], extents_type[4], velocity[4];
    float to_shape[3][4], velocity_gradient[3][4];
};

class GasColliderIndex {
    RID buffer;
    RID sets[2];
    int64_t capacity = 0;
    PackedByteArray last_rows;
    std::vector<PackedByteArray> last_masks;

  public:
    String prepare(RenderingDevice *rd, RID shader, bool matched, const std::vector<GasCollider> &shapes,
                   const std::vector<AABB> &bounds, const std::vector<PackedByteArray> &masks);
    RID get_set(bool matched) const { return sets[matched]; }
    void clear(RenderingDevice *rd);
};
} // namespace godot::nbgrid
