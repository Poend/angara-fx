#pragma once
#include "grid_gas_colliders.h"
#include <array>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/texture3drd.hpp>

namespace godot::nbgrid {

// Four std430 vectors: position/radius, velocity/density, temperature/tint
// and the independent Niagara fluid source RGBA value.
inline constexpr int gas_particle_words = 16;
inline constexpr int gas_particle_bytes = gas_particle_words * sizeof(float);

// Detects whether an emitter uses the Niagara Fluids 3D Gas pipeline
// (e.g. Grid3D_GAS_CONTROLS_SPAWN / Grid3D_Turbulence / Grid3D_AdvectVector / Grid3D_SetRTValues).
bool is_gas3d_emitter(const Ref<Resource> &emitter);

// Compiles a Niagara Fluids 3D Gas emitter into a program dictionary for Gas3DExecution.
String compile_gas3d(const Ref<Resource> &emitter, Dictionary &result);

// High-performance GPU-resident 3D Eulerian Gas Fluid solver on RenderingDevice (Vulkan Compute).
// Uses FP16 3D textures (RGBA16F / RG16F) with hardware trilinear filtering and fused compute passes,
// publishing a zero-copy RGBA16F Texture3DRD (Density, Light0, Temperature, Light1) to ShaderMaterials.
class Gas3DExecution {
    bool density_only = false;
    bool paired_source = false;
    bool has_volume_carrier = false;
    bool incident_cache = false;
    float lighting_divisor = 2.f, shadow_step = 2.f, shadow_bias = 0.5f;
    bool has_color = false;
    bool has_prev_w2l3 = false;
    Vector3 prev_w2l3;
    int advection_group_height = 4;
    bool compact_pressure = true;
    float grid_relaxation = 0.9f;
    Vector3i scalar_size = Vector3i(64, 64, 64);
    Vector3i sim_size = Vector3i(64, 64, 64);
    Vector3i light_size = Vector3i(32, 32, 32);
    String rt_name = "Emitter.SimRT";
    String emitter_name;
    String reader_emitter;
    bool initialized = false;
    bool first_tick = true;
    bool textures_dirty = false;

    // Ping-pong FP16 3D textures (single in-place press_img saves 50% pressure VRAM & 2x bandwidth!)
    RID scalar_img[2]; // RGBA16F: (Density, Temperature, 0, 0)
    RID vel_img[2];    // RGBA16F: (vx, vy, vz, boundary_type)
    RID press_img;     // Scalar pressure used by the alternating red / black iterations.
    RID pressure_rhs;  // Effective divergence and number of fluid/open neighbors.
    RID light_img;     // RGBA16F: Dual directional light cache or density_only InscatteringVolume
    RID occupancy_img; // RGBA16F: Brick occupancy mask + bounds for density_only
    RID color_rt; // independent unpremultiplied ColorRT publication
    RID color_img[2];  // RGBA16F: optional advected particle RGB color for ColoredSmoke
    RID sim_rt_img;    // RGBA16F / R16F: published SimRT
    Ref<Texture3DRD> sim_rt_tex;
    Ref<Texture3DRD> occupancy_tex;
    Ref<Texture3DRD> inscattering_tex;
    Ref<Texture3DRD> color_tex;
    RID sampler;
    RID noise_lattice;
    RID default_white_2d;
    RID spot_proj_img;
    uint64_t spot_proj_id = 0;

    // Legacy gas accumulates six words per scalar voxel. The density-only path
    // uses one scalar word and a writer index plus three values per velocity voxel.
    RID raster_accum_buf;
    RID particle_buf;
    RID particle_set;
    int64_t particle_bytes = 0;

    // Zero-copy GPU-to-GPU scatter uniform set ping-pong cache (binds NBNativeGPUPersistent SSBO[0..1] + state_buf)
    RID gpu_src_set[2];
    RID gpu_src_part_rid[2];
    RID gpu_src_state_rid[2];
    int gpu_src_evict_cursor = 0;

    // Frame UBO (shared across all stages in a tick, updated once per tick)
    RID frame_ubo;

    int scalar_idx = 0;
    int vel_idx = 0;
    bool light_has_data = false;
    int64_t lighting_generation = -1;
    Transform3D lighting_box, lighting_field;

    struct Pass {
        RID shader;
        RID pipeline;
        RID sets[4];
    };
    Pass p_scatter;
    Pass p_publish;
    Pass p_publish_gpu;
    Pass p_source_scalar;
    Pass p_scatter_gpu;   // Zero-readback direct GPU SSBO particle scatter (UE5 ParticleRead style)
    Pass p_pre_sim;       // Fused: Boundary + Buoyancy + Curl/Vorticity + Dual Turbulence + Force Integration + Raster Velocity
    Pass p_pre_sim_matched;
    Pass p_pre_indexed[2];
    GasColliderIndex collider_index;
    Array static_collision_snapshot;
    std::array<float, 21> static_collision_domain{};
    float static_collision_min[4]{}, static_collision_max[4]{};
    Pass p_advect_vel;    // Hardware-trilinear Semi-Lagrangian velocity advection
    Pass p_divergence;    // Divergence + zero pressure
    Pass p_pressure_even; // In-place Red-Black SOR pressure iteration (even parity, 0 loads/stores on odd)
    Pass p_pressure_odd;  // In-place Red-Black SOR pressure iteration (odd parity, 0 loads/stores on even)
    Pass p_project;       // Pressure gradient projection + velocity dissipation
    Pass p_lighting;        // Dual directional light Beer-Lambert shadow raymarch (half-res)
    Pass p_density_lighting;// Scene-lit InscatteringVolume for density_only raymarching
    Pass p_occupancy;
    Pass p_occupancy_bounds;
    Pass p_advect_publish;// Fused: Scalar advection + Raster Scalar Sourcing + Dissipation + Lighting Resample + SimRT Publish

    String build_pass(RenderingDevice *rd, Pass &pass, const String &glsl);
    void free_pass(RenderingDevice *rd, Pass &pass);
    String allocate_grids(RenderingDevice *rd);
    void free_grids(RenderingDevice *rd);
    String build_uniform_sets(RenderingDevice *rd);

  public:
    String initialize(RenderingDevice *rd, const Dictionary &program);
    String step(RenderingDevice *rd, const Dictionary &frame_data, bool local = true);
    bool owns_incident_cache(const Ref<Resource> &field) const {
        return incident_cache && field.is_valid() && sim_rt_tex.ptr() == field.ptr();
    }
    void align_lighting(RenderingDevice *rd, const Transform3D &box, const Transform3D &field);
    Dictionary textures() const;
    bool consume_textures_dirty() { bool d = textures_dirty; textures_dirty = false; return d; }
    void clear(RenderingDevice *rd);
};

} // namespace godot::nbgrid
