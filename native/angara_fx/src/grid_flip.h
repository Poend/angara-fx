#pragma once
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/texture2drd.hpp>
#include <godot_cpp/classes/texture3drd.hpp>
#include <mutex>

namespace godot {
namespace nbflip {

void clear_flip_pipeline_cache();

// GPU-resident 3D FLIP Liquid solver on RenderingDevice (Vulkan Compute).
// Implements GPU tank/nozzle seeding, P2G (atomicAdd / NeighborGrid), Free-Surface & OBB/Sphere/Capsule
// Moving+Rotating Boundaries, Velocity Extrapolation, Red-Black Checkerboard SOR Pressure Projection,
// G2P (PIC/FLIP + open boundary ballistic exit), separable Gaussian Surface SDF reconstruction,
// and GPU-resident Secondary Whitewater (Spray / Surface Foam / Underwater Bubbles).
class Execution {
  public:
    static constexpr int kMaxParticlesLimit = 2500000;
    static constexpr int kMaxColliders = 128;
    static constexpr int kSecondaryTexWidth = 256;
    static constexpr int kPrimaryWWMaxCount = 8192;
    static constexpr int kPrimaryWWTexWidth = 256;

  private:
    Vector3i grid_size = Vector3i(32, 32, 32);
    Vector3 bounds_min = Vector3(0.0f, 0.0f, 0.0f);
    Vector3 bounds_max = Vector3(3.2f, 3.2f, 3.2f);
    Vector3 gravity = Vector3(0.0f, -9.8f, 0.0f);
    int particle_count = 0;
    int tank_particle_count = 0;
    int max_particles = 0;
    int write_cursor = 0;
    int64_t total_emitted_births = 0;
    uint32_t rng_seed = 4242u;
    int pressure_iterations = 16;
    int extrapolate_iterations = 2;
    float flip_ratio = 0.95f;
    float relaxation = 0.9f;
    float collision_velocity_mult = 1.0f;
    bool neighbor_transfer = false;
    bool indexed_tank = false;
    bool tank_reset_pending = false;
    int boundary_width = 2;
    int open_faces = 8;
    int particles_per_cell = 8;
    int64_t allocated_vram_bytes = 0;

    // Buffers
    RID particle_buf;   // max_particles * 32 bytes: vec4(pos.xyz, alive_flag), vec4(vel.xyz, pad)
    RID p2g_accum_buf;  // cells * 4 * int32 (fixed-point vx, vy, vz, weight)
    RID nq_count_buf;   // cells * int32 (per-NQ-cell particle counter matching UE NeighborGrid3D)
    RID vel_buf[2];     // cells * 4 * float (vx, vy, vz, cell_type: 0=fluid, 1=solid, 2=air)
    RID vel_old_buf;    // cells * 4 * float (pre-projection grid velocity for FLIP delta)
    RID press_buf[2];   // cells * 2 * float (divergence/rhs, pressure/inv_div)
    RID press_ping_buf; // cells * float (L2-resident scalar pressure buffer for Red-Black SOR)
    RID tile_mask_buf;  // (nx/16)*(ny/4)*(nz/2) * uint32 active fluid workgroup mask
    RID collider_buf;   // 32 bytes header + kMaxColliders * 144 bytes (OBB/Sphere/Capsule + inv_basis + vel_grad)
    RID mesh_sdf_buf;   // cells * 4 * float (solid_vel.xyz, signed_distance; <= 0 means solid)
    RID surface_img;    // RGBA16F Texture3DRD (fluid_mask, vx, vy, vz)
    Ref<Texture3DRD> surface_tex;
    Array pending_colliders;
    bool colliders_dirty = true;
    bool had_nonzero_colliders = true;
    PackedFloat32Array pending_mesh_sdf;
    bool mesh_sdf_dirty = false;

    int vel_idx = 0;
    int press_idx = 0;

    // Profiling state
    bool profiling_enabled = false;
    uint64_t prof_step_counter = 0;
    mutable std::mutex timings_mutex;
    Dictionary last_stage_timings;

    struct Pass {
        RID shader;
        RID pipeline;
        RID sets[4];
        bool shared = false;
    };
    Pass p_seed_tank;
    Pass p_emit_nozzle;
    Pass p_p2g;
    Pass p_normalize;
    Pass p_extrapolate;
    Pass p_divergence;
    Pass p_pressure;
    Pass p_wall_rhs, p_checkerboard;
    Pass p_project;
    Pass p_g2p;
    Pass p_sdf_raster, p_sdf_smooth, p_sdf_coarse;
    RID sdf_accum, sdf_weights, sdf_images[2], sdf_coarse_img, sdf_dirty_buf[2], sdf_any_active_buf;
    int sdf_dirty_idx = 0;
    Ref<Texture3DRD> sdf_texture, sdf_coarse_texture;
    Vector3i sdf_size, sdf_coarse_size;
    PackedByteArray sdf_raster_constants, sdf_smooth_constants[3], sdf_coarse_constants;

    // GPU-resident Secondary Whitewater (Spray / Surface Foam / Underwater Bubbles)
    struct SecondaryConfig {
        bool enabled = false;
        int max_particles = 16384;
        int max_per_frame = 512;
        bool emit_from_vorticity = true;
        float min_vorticity = 5.0f;
        float max_vorticity = 20.0f;
        float vorticity_mult = 1.0f;
        bool emit_from_velocity = false;
        float min_velocity = 1.5f;
        float max_velocity = 6.0f;
        float velocity_mult = 0.0f;
        float emission_mult = 1.0f;
        float sdf_min_cm = -15.0f;
        float sdf_max_cm = 8.0f;
        float fluid_vel_fraction = 1.0f;
        float spawn_vel_mult = 1.0f;
        float random_pos_m = 0.02f;
        float random_vel_m = 0.25f;
        float max_speed_m = 10.0f;
        float foam_thickness_cells = 1.0f;
        float spray_aging_rate = 1.0f;
        float foam_aging_rate = 0.65f;
        float bubble_aging_rate = 0.85f;
        Vector3 bubble_buoyancy = Vector3(0.0f, 3.2f, 0.0f);
        float life_min = 0.8f;
        float life_max = 1.8f;
        bool one_way_state_change = false;
    } sec_cfg;
    uint32_t sec_step_counter = 0;
    int active_collider_mask = 0;
    Pass p_sec_emit, p_sec_update;
    RID sec_buf;         // max_secondary * 48 bytes (pos_age, vel_life, state_size_seed_alive)
    RID sec_counter_buf; // 4 * uint32 (frame_spawned, write_cursor, pad, pad)
    RID sec_pack_img;    // RGBA32F Texture2DRD (256 x ceil(max_secondary/256)*2)
    Ref<Texture2DRD> sec_pack_tex;
    Vector2i sec_pack_size = Vector2i(0, 0);

    // Optional RFX_TankInitialProfile & RFX_FreeSurfaceTransport extensions (from imported UE graph)
    bool rfx_tank_profile = false;
    bool rfx_free_surface_transport = false;
    bool preserve_volume = false;
    Vector3 rfx_initial_flow = Vector3(0.0f, 0.0f, 0.0f);
    Vector3 rfx_bow_centre_ue = Vector3(0.0f, 0.0f, 0.0f);
    Vector3 rfx_bow_motion_ue = Vector3(0.0f, 0.0f, 0.0f);
    Vector3 rfx_release_flow_ue = Vector3(0.0f, 0.0f, 0.0f);
    Vector3 rfx_domain_origin_ue = Vector3(0.0f, 0.0f, 0.0f);
    RID rfx_flight_buf;  // max_particles * 32 bytes: vec4(flight_ue.xyz, age), vec4(site_ue.xyz, mark_pack)
    RID rfx_params_buf;  // 80 bytes: bow_centre_ue, bow_motion_ue, release_flow_ue, domain_origin_ue, flags_maxsec
    bool rfx_params_dirty = true;
    // GPU-resident Primary Whitewater (UE VisibilityTag==1 spindrift / aerated / breaking sprites)
    Pass p_primary_ww_pack;
    RID primary_ww_buf;         // kPrimaryWWMaxCount * 32 bytes: vec4(pos.xyz, class), vec4(id, diam_x_m, diam_y_m, age)
    RID primary_ww_counter_buf; // 16 bytes: uint count
    RID primary_ww_img;         // RGBA32F Texture2DRD (256 x ceil(8192/256)*2)
    Ref<Texture2DRD> primary_ww_tex;
    Vector2i primary_ww_size = Vector2i(0, 0);

    String initialize_sdf(RenderingDevice *rd, const Dictionary &config);
    void clear_sdf_raster(RenderingDevice *rd);
    void draw_sdf(RenderingDevice *rd, int64_t list);
    void release_sdf(RenderingDevice *rd);
    String initialize_secondary(RenderingDevice *rd, const Dictionary &config);
    void step_secondary_gpu(RenderingDevice *rd, int64_t list, float dt);
    void release_secondary(RenderingDevice *rd);

    String build_pass(RenderingDevice *rd, Pass &pass, const String &glsl);
    void free_pass(RenderingDevice *rd, Pass &pass);

  public:
    String initialize(RenderingDevice *rd, const Dictionary &config, const PackedFloat32Array &initial_particles);
    void emit_particles(RenderingDevice *rd, const PackedFloat32Array &particles);
    void emit_nozzle(RenderingDevice *rd, int count, const Dictionary &params);
    void set_gravity(const Vector3 &g) { gravity = g; }
    void set_colliders(const Array &colliders);
    void set_mesh_colliders(const Array &mesh_entries);
    void set_rfx_transport(const Vector3 &bow_centre_ue, const Vector3 &bow_motion_ue, const Vector3 &release_flow_ue, const Vector3 &domain_origin_ue);
    void set_profiling_enabled(bool enabled) { profiling_enabled = enabled; }
    Dictionary get_stage_timings() const;
    String step(RenderingDevice *rd, float dt, bool local = true);
    void rebuild_sdf_only(RenderingDevice *rd, bool local = true);
    PackedFloat32Array read_sdf_field(RenderingDevice *rd) const;
    String set_sdf_field(RenderingDevice *rd, const PackedFloat32Array &values, Vector3i expected_size);
    PackedFloat32Array read_particles(RenderingDevice *rd) const;
    int get_particle_count() const { return particle_count; }
    int64_t get_total_emitted_births() const { return total_emitted_births; }
    int64_t get_allocated_vram_bytes() const { return allocated_vram_bytes; }
    Vector3i get_grid_size() const { return grid_size; }
    Vector3i get_sdf_size() const { return sdf_size; }
    Ref<ArrayMesh> extract_surface_mesh(RenderingDevice *rd, float iso_level = 0.25f) const;
    Ref<Texture3DRD> get_surface_texture() const { return surface_tex; }
    Ref<Texture3DRD> get_surface_sdf_texture() const { return sdf_texture; }
    Ref<Texture3DRD> get_surface_sdf_coarse_texture() const { return sdf_coarse_texture; }
    Ref<Texture2DRD> get_secondary_texture() const { return sec_pack_tex; }
    int get_secondary_max_count() const { return sec_cfg.enabled ? sec_cfg.max_particles : 0; }
    int get_secondary_tex_width() const { return kSecondaryTexWidth; }
    Ref<Texture2DRD> get_primary_whitewater_texture() const { return primary_ww_tex; }
    int get_primary_whitewater_max_count() const { return rfx_free_surface_transport ? kPrimaryWWMaxCount : 0; }
    int get_primary_whitewater_tex_width() const { return kPrimaryWWTexWidth; }
    PackedFloat32Array read_primary_whitewater(RenderingDevice *rd) const;
    void clear(RenderingDevice *rd);
};
} // namespace nbflip

class NBNativeFLIPFluid : public RefCounted {
    GDCLASS(NBNativeFLIPFluid, RefCounted)
    nbflip::Execution execution;
    RenderingDevice *local_rd = nullptr;
    bool use_render_thread = false;
    int host_particle_count = 0;
    int host_tank_count = 0;
    int host_max_particles = 0;
    int64_t host_emitted_births = 0;
    Vector3i host_grid_size = Vector3i(32, 32, 32);

    static void prepare(Ref<NBNativeFLIPFluid> job, Dictionary config, PackedFloat32Array particles, Dictionary receipt);
    static void append_particles(Ref<NBNativeFLIPFluid> job, PackedFloat32Array particles);
    static void append_nozzle(Ref<NBNativeFLIPFluid> job, int count, Dictionary params);
    static void update_gravity(Ref<NBNativeFLIPFluid> job, Vector3 g);
    static void update_colliders(Ref<NBNativeFLIPFluid> job, Array colliders);
    static void update_mesh_colliders(Ref<NBNativeFLIPFluid> job, Array mesh_entries);
    static void update_rfx_transport(Ref<NBNativeFLIPFluid> job, Vector3 bow_centre_ue, Vector3 bow_motion_ue, Vector3 release_flow_ue, Vector3 domain_origin_ue);
    static void advance(Ref<NBNativeFLIPFluid> job, float dt);
    static void rebuild_sdf_rt(Ref<NBNativeFLIPFluid> job);
    static void read(Ref<NBNativeFLIPFluid> job, Dictionary receipt);
    static void read_primary_ww_rt(Ref<NBNativeFLIPFluid> job, Dictionary receipt);
    static void read_sdf_rt(Ref<NBNativeFLIPFluid> job, Dictionary receipt);
    static void write_sdf_rt(Ref<NBNativeFLIPFluid> job, PackedFloat32Array values, Vector3i expected_size, Dictionary receipt);
    static void extract_mesh_rt(Ref<NBNativeFLIPFluid> job, float iso_level, Dictionary receipt);
    static void release_execution(uint64_t address);

  protected:
    static void _bind_methods();

  public:
    ~NBNativeFLIPFluid();
    String initialize(const Dictionary &config, const PackedFloat32Array &initial_particles, bool local_device = false);
    void emit_particles(const PackedFloat32Array &particles);
    void emit_nozzle(int count, const Dictionary &params);
    void set_gravity(const Vector3 &g);
    void set_colliders(const Array &colliders);
    void set_mesh_colliders(const Array &mesh_entries);
    void set_rfx_transport(const Vector3 &bow_centre_ue, const Vector3 &bow_motion_ue, const Vector3 &release_flow_ue, const Vector3 &domain_origin_ue);
    void set_profiling_enabled(bool enabled);
    Dictionary get_stage_timings() const;
    void step(float dt);
    void rebuild_sdf_only();
    PackedFloat32Array read_sdf_field();
    String set_sdf_field(const PackedFloat32Array &values, Vector3i expected_size);
    PackedFloat32Array read_particles();
    int get_particle_count() const { return host_particle_count; }
    int64_t get_total_emitted_births() const { return host_emitted_births; }
    int64_t get_allocated_vram_bytes() const { return execution.get_allocated_vram_bytes(); }
    Vector3i get_grid_size() const { return host_grid_size; }
    Vector3i get_sdf_size() const { return execution.get_sdf_size(); }
    Ref<ArrayMesh> extract_surface_mesh(float iso_level = 0.25f);
    Ref<Texture3DRD> get_surface_texture() const;
    Ref<Texture3DRD> get_surface_sdf_texture() const { return execution.get_surface_sdf_texture(); }
    Ref<Texture3DRD> get_surface_sdf_coarse_texture() const { return execution.get_surface_sdf_coarse_texture(); }
    Ref<Texture2DRD> get_secondary_texture() const { return execution.get_secondary_texture(); }
    int get_secondary_max_count() const { return execution.get_secondary_max_count(); }
    int get_secondary_tex_width() const { return execution.get_secondary_tex_width(); }
    Ref<Texture2DRD> get_primary_whitewater_texture() const { return execution.get_primary_whitewater_texture(); }
    int get_primary_whitewater_max_count() const { return execution.get_primary_whitewater_max_count(); }
    int get_primary_whitewater_tex_width() const { return execution.get_primary_whitewater_tex_width(); }
    PackedFloat32Array read_primary_whitewater();
    static String get_default_surface_shader_code();
    void dispose();
};
} // namespace godot
