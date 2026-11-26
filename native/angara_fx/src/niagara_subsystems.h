#pragma once
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/texture3drd.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/variant/vector3i.hpp>
#include <vector>

namespace godot {

// Phase 2A: Sparse Volume Texture / OpenVDB animated 3D volume player backed by zero-copy Texture3DRD.
class NBNativeVolumeSequence : public RefCounted {
    GDCLASS(NBNativeVolumeSequence, RefCounted)

    struct VolumeFrame {
        Vector3i size;
        Vector3 bounds_min;
        Vector3 bounds_max;
        PackedByteArray rgba16f_bytes; // Dense RGBA16F payload (or decoded from sparse blocks)
    };

    std::vector<VolumeFrame> frames;
    double fps = 24.0;
    bool loop = true;
    int current_frame = -1;
    Vector3i gpu_size;
    RID gpu_tex;
    Ref<Texture3DRD> tex_rd;

    void release_gpu();
    bool ensure_gpu_texture(const Vector3i &sz);

  protected:
    static void _bind_methods();

  public:
    NBNativeVolumeSequence() = default;
    ~NBNativeVolumeSequence() override;

    void set_fps(double p_fps) { fps = p_fps > 0.0 ? p_fps : 24.0; }
    double get_fps() const { return fps; }
    void set_loop(bool p_loop) { loop = p_loop; }
    bool get_loop() const { return loop; }

    // Add a dense RGBA16F or float32 (density, light/vel, temp, alpha) frame
    bool add_dense_frame(const Vector3i &size, const PackedFloat32Array &rgba_floats,
                         const Vector3 &bounds_min = Vector3(-1, -1, -1),
                         const Vector3 &bounds_max = Vector3(1, 1, 1));
    // Add a sparse block-encoded frame (tile_size^3 tiles: Array of {origin: Vector3i, data: PackedFloat32Array})
    bool add_sparse_frame(const Vector3i &size, int tile_size, const Array &tiles,
                          const Vector3 &bounds_min = Vector3(-1, -1, -1),
                          const Vector3 &bounds_max = Vector3(1, 1, 1));

    int get_frame_count() const { return int(frames.size()); }
    int get_current_frame() const { return current_frame; }
    Vector3i get_volume_size() const { return gpu_size; }
    Dictionary get_frame_bounds(int index) const;
    bool upload_frame(int index);
    bool set_time(double seconds);
    Ref<Texture3DRD> get_texture() const { return tex_rd; }
    PackedByteArray serialize_binary() const;
    bool deserialize_binary(const PackedByteArray &bytes);
    bool save_to_file(const String &path) const;
    bool load_from_file(const String &path);
    static String get_default_raymarch_shader_code();
    void clear();
};

// Phase 2F: Baked Niagara SimCache binary recorder & deterministic frame player.
class NBNativeSimCache : public RefCounted {
    GDCLASS(NBNativeSimCache, RefCounted)

    struct CachedFrame {
        double time_sec = 0.0;
        Dictionary emitters; // emitter_name -> {count, positions, velocities, colors, sizes}
    };

    std::vector<CachedFrame> frames;
    double frame_rate = 60.0;

  protected:
    static void _bind_methods();

  public:
    void set_frame_rate(double p_rate) { frame_rate = p_rate > 0.0 ? p_rate : 60.0; }
    double get_frame_rate() const { return frame_rate; }
    int get_frame_count() const { return int(frames.size()); }
    void record_frame(double time_sec, const Dictionary &emitter_snapshots);
    Dictionary get_frame(int index) const;
    Dictionary sample_time(double time_sec, bool loop = true) const;
    PackedByteArray serialize_binary() const;
    bool deserialize_binary(const PackedByteArray &bytes);
    void clear();
};

} // namespace godot
