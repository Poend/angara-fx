#pragma once
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/texture3drd.hpp>

namespace godot {
namespace nbflip {

// GPU-resident 3D FLIP Liquid solver on RenderingDevice (Vulkan Compute).
// Implements P2G (atomicAdd), Free-Surface Boundary, Velocity Extrapolation,
// Red-Black SOR Pressure Projection (Dirichlet air / Neumann solid), and G2P (PIC/FLIP).
class Execution {
    Vector3i grid_size = Vector3i(32, 32, 32);
    Vector3 bounds_min = Vector3(0.0f, 0.0f, 0.0f);
    Vector3 bounds_max = Vector3(3.2f, 3.2f, 3.2f);
    Vector3 gravity = Vector3(0.0f, -9.81f, 0.0f);
    int particle_count = 0;
    int max_particles = 0;
    int write_cursor = 0;
    int pressure_iterations = 16;
    int extrapolate_iterations = 2;
    float flip_ratio = 0.95f;
    float relaxation = 0.9f;
    bool neighbor_transfer = false;
    int boundary_width = 1;
    int open_faces = 8;

    // Buffers
    RID particle_buf;   // N * 32 bytes: vec4(pos.xyz, 1.0), vec4(vel.xyz, 0.0)
    RID p2g_accum_buf;  // cells * 4 * int32 (fixed-point vx, vy, vz, weight)
    RID vel_buf[2];     // cells * 4 * float (vx, vy, vz, cell_type: 0=fluid, 1=solid, 2=air)
    RID vel_old_buf;    // cells * 4 * float (pre-projection grid velocity for FLIP delta)
    RID press_buf[2];   // cells * 2 * float (divergence, pressure)
    RID collider_buf;   // 26 * vec4 (bmin_cnt, bmax_pad, pos_rad[8], ext_type[8], vel[8])
    RID mesh_sdf_buf;   // cells * 4 * float (solid_vel.xyz, signed_distance; <= 0 means solid)
    RID surface_img;    // RGBA16F Texture3DRD (fluid_mask, vx, vy, vz)
    Ref<Texture3DRD> surface_tex;
    Array pending_colliders;
    bool colliders_dirty = true;
    PackedFloat32Array pending_mesh_sdf;
    bool mesh_sdf_dirty = false;

    int vel_idx = 0;
    int press_idx = 0;

    struct Pass {
        RID shader;
        RID pipeline;
        RID sets[4];
    };
    Pass p_p2g;
    Pass p_normalize;
    Pass p_extrapolate;
    Pass p_divergence;
    Pass p_pressure;
    Pass p_wall_rhs, p_checkerboard;
    Pass p_project;
    Pass p_g2p;
    Pass p_sdf_raster, p_sdf_smooth;
    RID sdf_accum, sdf_weights, sdf_images[2];
    Ref<Texture3DRD> sdf_texture;
    Vector3i sdf_size;
    PackedByteArray sdf_raster_constants, sdf_smooth_constants[3];
    String initialize_sdf(RenderingDevice *rd, const Dictionary &config);
    void clear_sdf_raster(RenderingDevice *rd);
    void draw_sdf(RenderingDevice *rd, int64_t list);
    void release_sdf(RenderingDevice *rd);

    String build_pass(RenderingDevice *rd, Pass &pass, const String &glsl);
    void free_pass(RenderingDevice *rd, Pass &pass);

  public:
    String initialize(RenderingDevice *rd, const Dictionary &config, const PackedFloat32Array &initial_particles);
    void emit_particles(RenderingDevice *rd, const PackedFloat32Array &particles);
    void set_colliders(const Array &colliders) { pending_colliders = colliders.duplicate(true); colliders_dirty = true; }
    void set_mesh_colliders(const Array &mesh_entries);
    String step(RenderingDevice *rd, float dt, bool local = true);
    PackedFloat32Array read_particles(RenderingDevice *rd) const;
    int get_particle_count() const { return particle_count; }
    Vector3i get_grid_size() const { return grid_size; }
    Ref<ArrayMesh> extract_surface_mesh(RenderingDevice *rd, float iso_level = 0.25f) const;
    Ref<Texture3DRD> get_surface_texture() const { return surface_tex; }
    Ref<Texture3DRD> get_surface_sdf_texture() const { return sdf_texture; }
    void clear(RenderingDevice *rd);
};
} // namespace nbflip

class NBNativeFLIPFluid : public RefCounted {
    GDCLASS(NBNativeFLIPFluid, RefCounted)
    nbflip::Execution execution;
    RenderingDevice *local_rd = nullptr;
    bool use_render_thread = false;
    int host_particle_count = 0;
    int host_max_particles = 0;
    Vector3i host_grid_size = Vector3i(32, 32, 32);

    static void prepare(Ref<NBNativeFLIPFluid> job, Dictionary config, PackedFloat32Array particles, Dictionary receipt);
    static void append_particles(Ref<NBNativeFLIPFluid> job, PackedFloat32Array particles);
    static void update_colliders(Ref<NBNativeFLIPFluid> job, Array colliders);
    static void update_mesh_colliders(Ref<NBNativeFLIPFluid> job, Array mesh_entries);
    static void advance(Ref<NBNativeFLIPFluid> job, float dt);
    static void read(Ref<NBNativeFLIPFluid> job, Dictionary receipt);
    static void extract_mesh_rt(Ref<NBNativeFLIPFluid> job, float iso_level, Dictionary receipt);
    static void release_execution(uint64_t address);

  protected:
    static void _bind_methods();

  public:
    ~NBNativeFLIPFluid();
    String initialize(const Dictionary &config, const PackedFloat32Array &initial_particles, bool local_device = false);
    void emit_particles(const PackedFloat32Array &particles);
    void set_colliders(const Array &colliders);
    void set_mesh_colliders(const Array &mesh_entries);
    void step(float dt);
    PackedFloat32Array read_particles();
    int get_particle_count() const { return host_particle_count; }
    Vector3i get_grid_size() const { return host_grid_size; }
    Ref<ArrayMesh> extract_surface_mesh(float iso_level = 0.25f);
    Ref<Texture3DRD> get_surface_texture() const;
    Ref<Texture3DRD> get_surface_sdf_texture() const { return execution.get_surface_sdf_texture(); }
    static String get_default_surface_shader_code();
    void dispose();
};
} // namespace godot
