#pragma once
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <array>
#include <vector>
#include <cstdint>
namespace godot {
class NBNativeCollisionWorld;
class Resource;
}
namespace nbvm {
void inject_authored_array_di_defaults(const godot::Ref<godot::Resource> &emitter, godot::Dictionary &parameters);
using ExternalInputs = std::array<uint32_t, 16>;
using ExternalOutputs = std::array<uint32_t, 16>;
struct RichKey {
    float time = 0, value = 0, arrive = 0, leave = 0;
    int interpolation = 0;
};
struct RichChannel {
    std::vector<RichKey> keys;
    float default_value = 0;
    godot::String pre, post;
    double sample(double time) const;
};
struct ExternalBinding {
    enum Kind { Curve, Field, Reader, Collision, SpriteRenderer, VolumeControl, MatrixQuaternion, ObjectReader, Bounds, DebugBox, AudioNoOp, CameraQuery, SkeletalQuery, StaticMeshQuery, SplineQuery, HeightfieldQuery, ArrayData };
    Kind kind = Curve;
    int width = 0;
    int array_stride = 0;
    int array_count = 0;
    bool array_is_int = false;
    bool array_is_color = false;
    bool array_has_instance_ptr = true;
    godot::String function;
    godot::Dictionary metadata;
    std::vector<float> lut;
    std::vector<uint32_t> array_words;
    std::vector<RichChannel> rich;
    double minimum = 0, inverse = 0;
    std::array<int, 3> size{}, tiling{};
    std::array<double, 3> bounds_min{}, bounds_max{};
    bool cpu_access = false;
    mutable uint32_t next_audio_handle = 0;
    std::array<bool, 16> integer_outputs{};
    std::array<uint32_t, 6> renderer_values{};
    bool bind(const godot::Dictionary &info, const godot::Dictionary &signature,
              const godot::Dictionary &parameters, godot::TypedArray<godot::String> &errors);
    godot::String bind_volume(const godot::Dictionary &info, const godot::Dictionary &signature);
    void control_volume(const ExternalInputs &inputs, godot::Dictionary &state, ExternalOutputs &outputs) const;
    bool writes_system_state() const { return kind == VolumeControl || kind == Bounds || kind == DebugBox; }
    bool has_instance_pointer() const { return kind == Reader || kind == Collision || kind == ObjectReader || kind == AudioNoOp || kind == CameraQuery || kind == SkeletalQuery || kind == StaticMeshQuery || kind == SplineQuery || kind == HeightfieldQuery || (kind == ArrayData && array_has_instance_ptr) || writes_system_state(); }
    void sample(const ExternalInputs &inputs, const godot::Dictionary &reader_data,
                ExternalOutputs &outputs) const;
    bool is_pod_safe() const {
        return kind == Curve || kind == Field || kind == SpriteRenderer || kind == MatrixQuaternion ||
               kind == AudioNoOp || kind == ObjectReader || kind == CameraQuery || kind == ArrayData;
    }
    void sample_pod(const ExternalInputs &inputs, const float *camera_props, int camera_props_len,
                    ExternalOutputs &outputs) const;
    bool collide(const ExternalInputs &inputs, godot::NBNativeCollisionWorld &world,
                 const godot::String &scope, ExternalOutputs &outputs) const;
    static int reader_index(const godot::Dictionary &data, int id, int tag);
};
} // namespace nbvm
