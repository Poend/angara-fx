#pragma once
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/projection.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <atomic>
#include <deque>
#include <mutex>
#include <vector>

namespace godot {

struct NBGPUSpritePackParams {
    Transform3D space_xform;
    Basis vector_xform;
    Vector3 camera_position;
    bool has_camera = false;
    Vector3 view_right;
    Vector3 view_up;
    Vector3 view_forward;
    Vector3 view_col2;
    int facing_mode = 0;    // 0=Camera, 1=Plane, 2=Custom, 3=Position, 4=DistanceBlend
    int alignment_mode = 0; // 0=Unaligned, 1=Velocity, 2=Custom
    double min_blend_cm = 0.;
    double max_blend_cm = 0.;
    Vector2 pivot = Vector2(0.5, 0.5);
    double shared_camera_offset = 0.;
    bool use_particle_camera_offset = false;
    bool coverage_enabled = false;
    Vector3 coverage_forward;
    Color coverage_blend = Color(0, 0, 0, 0);
    double coverage_width = 0.;
    double coverage_scale = 0.;
    int context_slot = 0;
    bool gpu_visible = true;
    int sort_mode = 0; // 0=None, 1=ViewDepth, 2=ViewDistance, 3=AgeAsc, 4=AgeDesc, 5=NormAgeAsc, 6=NormAgeDesc, 7=LifetimeAsc, 8=LifetimeDesc, 9=IdAsc, 10=IdDesc
};

struct NBGPUMultiPackSegment {
    bool is_gpu = false;
    Ref<class NBNativeGPUPersistent> gpu;
    NBGPUSpritePackParams gpu_params;
    PackedByteArray cpu_sprites_bytes;
    int64_t cpu_count = 0;
};

// Persistent main-RenderingDevice compute + zero-readback sprite render-pack driver.
// All RenderingDevice operations run strictly on Godot's render thread via
// RenderingServer::call_on_render_thread, mirroring NBNativeGridVolumes.
class NBNativeGPUPersistent : public RefCounted {
    GDCLASS(NBNativeGPUPersistent, RefCounted)

    static constexpr int RENDER_ATTR_STRIDE = 11;
    static constexpr int RENDER_TEX_WIDTH = 1024;

    struct PendingBirths {
        uint64_t generation = 0;
        int64_t count = 0;
    };

    // Main-RD owned state (touched ONLY on render thread except under lock for shared metrics).
    bool rd_initialized = false;
    bool rd_disposed = false;
    int cur_slot = 0;
    int64_t particle_capacity = 0;
    int64_t birth_capacity = 0;
    int64_t param_capacity = 0;
    int64_t cpu_sprite_capacity = 0;
    int64_t render_particle_capacity = 0;
    int64_t sort_capacity = 0;
    int render_tex_height = 0;
    int64_t stride_vec4 = 48;
    int64_t stride_bytes = 768;

    RID sim_shader, sim_pipeline;
    RID prep_shader, prep_pipeline;
    RID compact_shader, compact_pipeline;
    RID pack_shader, pack_pipeline;
    RID sort_key_shader, sort_key_pipeline;
    RID bitonic_shader, bitonic_pipeline;

    RID particles_buf[2];
    RID births_buf;
    RID params_buf;
    RID output_count_buf;
    RID state_buf;
    RID render_params_buf;
    RID cpu_sprites_buf;
    RID sort_pairs_buf;
    RID composite_cursor_buf;
    RID render_tex_rid;

    RID sim_uniforms[2];
    RID prep_uniforms[2];
    RID compact_uniforms[2];
    RID pack_uniforms[2];
    RID sort_key_uniforms[2];
    RID bitonic_uniforms;

    std::vector<RID> field_textures;
    std::vector<RID> field_samplers;
    Array vector_field_specs;

    Ref<Texture2D> render_texture;

    // Extended zero-readback GPU Mesh Instancing, GPU Ribbon, and GPU Depth-Buffer Collision state
    RID mesh_pack_shader, mesh_pack_pipeline;
    RID mesh_pack_params_buf;
    RID mesh_render_tex_rid;
    RID mesh_pack_uniforms[2];
    int64_t mesh_render_capacity = 0;
    int mesh_render_tex_height = 0;
    Ref<Texture2D> mesh_render_texture;

    RID ribbon_pack_shader, ribbon_pack_pipeline;
    RID ribbon_pack_params_buf;
    RID ribbon_render_tex_rid;
    RID ribbon_pack_uniforms[2];
    int64_t ribbon_render_capacity = 0;
    int ribbon_render_tex_height = 0;
    Ref<Texture2D> ribbon_render_texture;

    RID depth_collide_shader, depth_collide_pipeline;
    RID depth_collide_params_buf;
    RID depth_collide_sampler;
    bool depth_collision_enabled = false;
    float depth_restitution = 0.5f;
    float depth_friction = 0.2f;
    float depth_thickness_m = 0.25f;
    Transform3D depth_effect_xform;
    bool depth_registered = false;

    // Cross-thread tracking (protected by track_mutex or atomics).
    mutable std::mutex track_mutex;
    bool active = false;
    String last_error;
    std::atomic<int64_t> approx_alive{0};
    int64_t cpu_upper_bound = 0;
    int64_t last_render_capacity = 0;
    int64_t packed_quad_limit = 0;
    uint64_t dispatch_gen = 0;
    uint64_t last_readback_gen = 0;
    std::deque<PendingBirths> pending_births;

    // Render-thread helpers
    bool ensure_particle_capacity_rt(RenderingDevice *rd, int64_t required);
    bool ensure_birth_capacity_rt(RenderingDevice *rd, int64_t required);
    bool ensure_param_capacity_rt(RenderingDevice *rd, int64_t required_bytes);
    bool ensure_cpu_sprite_capacity_rt(RenderingDevice *rd, int64_t required_sprites);
    bool ensure_render_texture_rt(RenderingDevice *rd, int64_t required_particles);
    bool ensure_sort_capacity_rt(RenderingDevice *rd, int64_t required_power_of_two);
    bool rebuild_sim_prep_compact_uniforms_rt(RenderingDevice *rd);
    bool rebuild_pack_uniforms_rt(RenderingDevice *rd);
    bool rebuild_sort_uniforms_rt(RenderingDevice *rd);
    void run_bitonic_sort_rt(RenderingDevice *rd, int64_t dispatch_count, int sort_mode);
    void clear_rt(RenderingDevice *rd);
    void clear_ext_rt(RenderingDevice *rd);
    bool ensure_mesh_pack_rt(RenderingDevice *rd, int64_t required_particles);
    bool ensure_ribbon_pack_rt(RenderingDevice *rd, int64_t required_particles);
    bool ensure_depth_collide_rt(RenderingDevice *rd);
    void apply_depth_collision_rt(RenderingDevice *rd, RID depth_tex, const Projection &cam_proj,
                                  const Transform3D &cam_xform, const Vector2i &vp_size);

    // Static trampolines for RenderingServer::call_on_render_thread
    static void rt_pack_mesh(Ref<NBNativeGPUPersistent> self, Transform3D space_xform, int64_t dispatch_count);
    static void rt_pack_ribbon(Ref<NBNativeGPUPersistent> self, Transform3D space_xform, Vector3 cam_pos,
                               float default_width, int64_t dispatch_count);
    static void rt_init(Ref<NBNativeGPUPersistent> self, Dictionary program, Dictionary receipt);
    static void rt_seed(Ref<NBNativeGPUPersistent> self, PackedByteArray initial_bytes, int64_t initial_count);
    static void rt_reset_state(Ref<NBNativeGPUPersistent> self);
    static void rt_step(Ref<NBNativeGPUPersistent> self, PackedByteArray birth_bytes, int64_t birth_count,
                        PackedByteArray param_bytes, int64_t upper_bound, uint64_t generation);
    static void rt_pack_sprites(Ref<NBNativeGPUPersistent> self, PackedByteArray render_param_bytes,
                                PackedByteArray cpu_sprite_bytes, int64_t pre_count, int64_t post_count,
                                int64_t required_render_cap, int64_t dispatch_count, int sort_mode);
    static void rt_pack_multi_sprites(Ref<NBNativeGPUPersistent> primary, Array segment_specs,
                                      int64_t required_render_cap);
    static void rt_readback(Ref<NBNativeGPUPersistent> self, Dictionary receipt);
    static void rt_dispose(Ref<NBNativeGPUPersistent> self);
    void accept_count_readback(PackedByteArray data, uint64_t generation);

  protected:
    static void _bind_methods();

  public:
    static constexpr int ATTRIBUTE_STRIDE = RENDER_ATTR_STRIDE;

    NBNativeGPUPersistent() = default;
    ~NBNativeGPUPersistent();

    String initialize(const Dictionary &program);
    void seed_particles(const PackedByteArray &initial_bytes, int64_t initial_count);
    void reset_state();
    bool step(const PackedByteArray &birth_bytes, int64_t birth_count, const PackedByteArray &param_bytes);
    void pack_sprites(const NBGPUSpritePackParams &params, const PackedByteArray &cpu_sprites_bytes,
                      int64_t pre_count, int64_t post_count);
    static void pack_multi_sprites(const Ref<NBNativeGPUPersistent> &primary,
                                   const std::vector<NBGPUMultiPackSegment> &segments);
    static PackedByteArray build_render_params_bytes(const NBGPUSpritePackParams &params, int64_t pre_count,
                                                     int64_t post_count, int64_t req_cap,
                                                     uint32_t multi_mode = 0u, uint32_t cursor_phase = 0u);
    bool readback(PackedByteArray &out_bytes, int64_t &out_count);
    void dispose();

    bool is_initialized() const { return rd_initialized && !rd_disposed; }
    bool is_active() const {
        std::lock_guard<std::mutex> g(track_mutex);
        return active;
    }
    int64_t get_approx_alive_count() const { return approx_alive.load(std::memory_order_relaxed); }
    uint64_t get_dispatch_generation() const {
        std::lock_guard<std::mutex> g(track_mutex);
        return dispatch_gen;
    }
    int64_t get_render_capacity() const {
        std::lock_guard<std::mutex> g(track_mutex);
        return last_render_capacity;
    }
    int64_t get_packed_quad_limit() const {
        std::lock_guard<std::mutex> g(track_mutex);
        return packed_quad_limit;
    }
    RID get_current_particles_rid_rt() const { return particles_buf[cur_slot]; }
    RID get_state_rid_rt() const { return state_buf; }
    int64_t get_stride_vec4() const { return stride_vec4; }
    int64_t get_dispatch_upper_bound() const {
        std::lock_guard<std::mutex> g(track_mutex);
        return std::max<int64_t>(cpu_upper_bound, approx_alive.load(std::memory_order_relaxed));
    }
    Ref<Texture2D> get_render_texture() const { return render_texture; }
    Ref<Texture2D> get_mesh_render_texture() const { return mesh_render_texture; }
    Ref<Texture2D> get_ribbon_render_texture() const { return ribbon_render_texture; }
    void pack_mesh_instances(const Transform3D &space_xform);
    void pack_ribbon_segments(const Transform3D &space_xform, const Vector3 &cam_pos, float default_width = 0.1f);
    void set_depth_collision(bool enabled, float restitution = 0.5f, float friction = 0.2f, float thickness_m = 0.25f);
    void set_depth_effect_transform(const Transform3D &xform);
    static bool has_depth_collision_emitters();
    static void dispatch_depth_collisions_rt(RenderingDevice *rd, RID depth_tex, const Projection &cam_proj,
                                             const Transform3D &cam_xform, const Vector2i &vp_size);
    static String get_gpu_mesh_vertex_shader_snippet();
    static String get_gpu_ribbon_vertex_shader_snippet();
    String get_error() const {
        std::lock_guard<std::mutex> g(track_mutex);
        return last_error;
    }
};

} // namespace godot
