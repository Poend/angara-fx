#pragma once
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/texture2drd.hpp>
#include <vector>

namespace godot {
namespace nbgrid2d {
bool declaration(const Ref<Resource> &op);
bool rt_declaration(const Ref<Resource> &op);

// GPU-resident 2D Fluid solver (2D Gas Eulerian + 2D Shallow Water) on RenderingDevice.
// Publishes zero-copy RGBA16F Texture2DRD directly to ShaderMaterial uniforms.
class Execution {
  public:
    enum Mode { MODE_GAS_2D = 0, MODE_SHALLOW_WATER = 1, MODE_FLIP_2D = 2 };

  private:
    Mode mode = MODE_GAS_2D;
    Vector2i size = Vector2i(128, 128);
    int pressure_iterations = 12;
    float dx = 1.0f;
    float relaxation = 0.9f;
    float vorticity = 8.0f;
    float buoyancy_temp = 1.0f;
    float buoyancy_density = 0.0f;
    float density_dissipation = 1.5f;
    float temperature_dissipation = 2.0f;
    float velocity_dissipation = 0.1f;
    // Shallow Water parameters
    float sw_gravity = 9.81f;
    float sw_damping = 0.0f;
    float sw_rest_height = 0.5f;
    float sw_foam_decay = 0.8f;
    float sw_friction = 0.001f;
    float sw_vel_dissipation = 0.0f;
    float sw_max_velocity = 50.0f;
    bool sw_use_water_height_for_collision = false;
    Vector2 sw_world_size = Vector2(10.0f, 10.0f);

    // Ping-pong RGBA16F 2D images:
    // Gas mode:
    //   vel_img[2]    : (vx, vy, 0, 0)
    //   scalar_img[2] : (density, temperature, 0, 0)
    //   aux_img[2]    : (curl/divergence, pressure, 0, 0)
    //   rt_img        : published RGBA16F (density, temperature, vx, vy)
    // Shallow Water mode:
    //   scalar_img[2] : (height, vx, vy, foam)
    //   rt_img        : published RGBA16F (nx, ny, height_delta, foam)
    RID vel_img[2];
    RID scalar_img[2];
    RID aux_img[2];
    RID rt_img;
    RID sampler;
    Ref<Texture2DRD> texture;

    int vel_idx = 0;
    int scalar_idx = 0;
    int aux_idx = 0;

    struct Pass {
        RID shader;
        RID pipeline;
        RID sets[4];
    };
    Pass p_inject;
    Pass p_curl_vort;
    Pass p_advect_vel;
    Pass p_divergence;
    Pass p_pressure;
    Pass p_project;
    Pass p_advect_scalar;
    Pass p_publish;
    Pass p_sw_step;
    Pass p_sw_impulse;
    Pass p_sw_publish;
    Pass p_sw_collide;
    Pass p_sw_dist_overlap;
    Pass p_sw_advect;
    Pass p_sw_update_vel;
    Pass p_sw_update_depth;
    Pass p_sw_extrap_render;
    Pass p_sw_normals;

    // 2D FLIP Liquid buffers & passes
    int flip_max_particles = 0;
    int flip_particle_count = 0;
    int flip_write_cursor = 0;
    float flip_world_w = 10.24f;
    float flip_world_h = 5.12f;
    float flip_ratio = 0.85f;
    float flip_gravity = 9.81f;
    int flip_open_faces = 0; // bit 0=L, 1=R, 2=Bottom, 3=Top
    RID flip_particle_buf;
    RID flip_p2g_accum_buf;
    RID flip_vel_buf[2];
    RID flip_vel_old_buf;
    RID flip_press_buf[2];
    RID flip_surf_accum_buf;
    RID flip_pos_img;
    Ref<Texture2DRD> flip_pos_texture;
    int flip_vel_idx = 0;
    int flip_press_idx = 0;
    Pass p_flip_p2g, p_flip_norm, p_flip_extrap, p_flip_div, p_flip_press, p_flip_proj, p_flip_g2p, p_flip_splat, p_flip_publish, p_flip_pack;

    String build_pass(RenderingDevice *rd, Pass &pass, const String &glsl);
    void free_pass(RenderingDevice *rd, Pass &pass);

  public:
    String initialize(RenderingDevice *rd, const Dictionary &config);
    String step(RenderingDevice *rd, float dt, const Dictionary &impulse, bool local = true);
    Ref<Texture2DRD> get_texture() const { return texture; }
    Ref<Texture2DRD> get_particle_texture() const { return flip_pos_texture; }
    int get_active_particle_count() const { return flip_particle_count; }
    PackedFloat32Array snapshot(RenderingDevice *rd) const;
    void clear(RenderingDevice *rd);
};
} // namespace nbgrid2d

class NBNativeGrid2D : public RefCounted {
    GDCLASS(NBNativeGrid2D, RefCounted)
    nbgrid2d::Execution execution;
    RenderingDevice *local_rd = nullptr;
    bool use_render_thread = false;

    static void prepare(Ref<NBNativeGrid2D> job, Dictionary config, Dictionary receipt);
    static void advance(Ref<NBNativeGrid2D> job, float dt, Dictionary impulse);
    static void read(Ref<NBNativeGrid2D> job, Dictionary receipt);
    static void release_execution(uint64_t address);

  protected:
    static void _bind_methods();

  public:
    ~NBNativeGrid2D();
    String initialize(const Dictionary &config, bool local_device = false);
    void step(float dt, const Dictionary &impulse = Dictionary());
    Ref<Texture2DRD> get_texture() const;
    Ref<Texture2DRD> get_particle_texture() const;
    int get_active_particle_count() const;
    PackedFloat32Array snapshot();
    void dispose();
};
} // namespace godot
