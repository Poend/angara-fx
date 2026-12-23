#pragma once
#include "grid_stages.h"
#include "gpu_persistent.h"
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <atomic>
#include <memory>
#include <vector>
namespace godot {
class NBNativeGPUParticleBuffer;
class NBNativeVectorFieldGPU : public RefCounted {
    GDCLASS(NBNativeVectorFieldGPU, RefCounted)
  protected:
    static void _bind_methods();

  public:
    static int64_t float32_to_half(int64_t bits);
    static PackedByteArray texture_data(const Ref<Resource> &field);
    static RID create_texture(RenderingDevice *device, const Ref<Resource> &field);
    static RID create_sampler(RenderingDevice *device, const Vector3i &tiling = Vector3i(1, 1, 1),
                              const String &filter = String());
};
class NBNativeGPUBackend : public RefCounted {
    GDCLASS(NBNativeGPUBackend, RefCounted)
    RenderingDevice *device = nullptr;
    RID shader, pipeline, particles, parameter_buffer, uniforms, output_count;
    std::vector<RID> field_textures, field_samplers;
    int64_t capacity = 0, width = 192;
    Dictionary program;
    Array particle_reader_columns;
    int spline_header_slot = -1, distance_header_slot = -1, mesh_header_slot = -1;
    bool needs_collision_view = false;
    nbgrid::Execution grids;
    Ref<NBNativeGridVolumes> published_grids;
    Ref<NBNativeGPUPersistent> persistent;
    bool pending_depth_collision = false;
    float depth_collision_restitution = 0.5f;
    float depth_collision_friction = 0.2f;
    float depth_collision_thickness = 0.25f;
    Array grid_parameter_layouts;
    std::vector<uint32_t> positive_grid_parameters;
    Dictionary gas3d_program;
    bool source_grid_reset = true;
    Dictionary volume_textures;
    Dictionary phase_timings;
    bool profile_phases = false;
    std::shared_ptr<std::atomic<uint32_t>> preview_dispatch_counter;
    String error_message;
    int64_t last_source_dispatch_counter = 0, last_dispatch_usec = 0, dispatch_count = 0,
            bytes_transferred = 0;
    bool local_pending = false;
    bool ensure_local();
    bool resize(int64_t count);
    bool bind_buffers();
    int64_t parameter_capacity = 0;
    PackedByteArray dispatch_bytes(const PackedByteArray &upload, int64_t count,
                                  double delta, double time, double duration, bool local,
                                  const Transform3D &source, const Dictionary &parameters);

  protected:
    static void _bind_methods();

  public:
    ~NBNativeGPUBackend();
    static bool device_available();
    static PackedStringArray builtin_kernel_sources();
    static int64_t get_source_dispatch_counter();
    void set_preview_dispatch_counter(const std::shared_ptr<std::atomic<uint32_t>> &counter) {
        preview_dispatch_counter = counter;
    }
    uint32_t reserve_source_dispatches(uint32_t count);
    static void set_source_dispatch_counter(int64_t value);
    bool initialize(const Dictionary &compiled);
    bool configure(const Dictionary &compiled, bool defer_local);
    bool step_grids(const Dictionary &parameters, const Array &emitter_states,
                    const Dictionary &volume_state, const Array &scene_colliders);
    Dictionary grid_snapshot() const {
        return published_grids.is_valid() ? published_grids->snapshot()
                                          : (device ? grids.snapshot(device) : Dictionary());
    }
    Dictionary get_volume_textures() const {
        if (published_grids.is_valid()) {
            Dictionary g3d = published_grids->get_gas3d_textures();
            if (!g3d.is_empty())
                return g3d;
        }
        return volume_textures.duplicate();
    }
    bool align_volume_cache(const Ref<Resource> &texture, const Transform3D &box, const Transform3D &field) {
        return published_grids.is_valid() && published_grids->align_volume_cache(texture, box, field);
    }
    bool consume_volumes_dirty() {
        return published_grids.is_valid() && published_grids->consume_gas3d_textures_dirty();
    }
    bool run(const Array &values, double delta, double time, double duration, bool local,
             const Transform3D &source, const Dictionary &parameters);
    bool run_buffer(const Ref<NBNativeGPUParticleBuffer> &buffer, double delta, double time,
                    double duration, bool local, const Transform3D &source,
                    const Dictionary &parameters, bool compact = true);
    bool ensure_persistent();
    bool needs_mesh_packet() const { return mesh_header_slot >= 0; }
    bool needs_scene_view() const { return needs_collision_view; }
    bool has_persistent_active() const { return persistent.is_valid() && persistent->is_active(); }
    void seed_persistent(const PackedByteArray &initial_bytes, int64_t initial_count);
    void reset_persistent();
    void set_depth_collision(bool enabled, float restitution = 0.5f, float friction = 0.2f, float thickness_m = 0.25f);
    Ref<NBNativeGPUPersistent> get_persistent() const { return persistent; }
    bool step_persistent(const PackedByteArray &birth_bytes, int64_t birth_count, double delta, double time,
                         double duration, bool local, const Transform3D &source, const Dictionary &parameters);
    void pack_sprites_persistent(const NBGPUSpritePackParams &params, const PackedByteArray &cpu_sprites_bytes,
                                 int64_t pre_count, int64_t post_count);
    bool readback_persistent(PackedByteArray &out_bytes, int64_t &out_count);
    int64_t get_persistent_alive_count() const {
        return persistent.is_valid() ? persistent->get_approx_alive_count() : 0;
    }
    uint64_t get_persistent_generation() const {
        return persistent.is_valid() ? persistent->get_dispatch_generation() : 0;
    }
    int64_t get_persistent_render_capacity() const {
        return persistent.is_valid() ? persistent->get_render_capacity() : 0;
    }
    Ref<Texture2D> get_persistent_render_texture() const {
        return persistent.is_valid() ? persistent->get_render_texture() : Ref<Texture2D>();
    }
    void dispose();
    void set_profile_phases(bool value) { profile_phases = value; }
    bool get_profile_phases() const { return profile_phases; }
    Dictionary get_phase_timings() const { return phase_timings.duplicate(); }
    PackedByteArray pack(const Array &values) const;
    bool unpack(const PackedByteArray &bytes, const Array &values) const;
    PackedFloat32Array parameter_data(double delta, double time, double duration, int64_t count, bool local,
                                      const Transform3D &source, const Dictionary &values) const;
    Dictionary get_program() const {
        return program;
    }
    const Array &get_particle_reader_columns() const { return particle_reader_columns; }
    void set_program(const Dictionary &value) {
        program = value;
    }
    String get_error_message() const {
        return error_message;
    }
    void set_error_message(const String &value) {
        error_message = value;
    }
    int64_t get_last_source_dispatch_counter() const {
        return last_source_dispatch_counter;
    }
    int64_t get_last_dispatch_usec() const {
        return last_dispatch_usec;
    }
    int64_t get_dispatch_count() const {
        return dispatch_count;
    }
    int64_t get_bytes_transferred() const {
        return bytes_transferred;
    }
};
} // namespace godot
