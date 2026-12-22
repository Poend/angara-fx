#pragma once
#include "geometry_packet.h"
#include "composite_renderer.h"
#include "renderer_rows.h"
#include "particle_view.h"
#include "effect_revision.h"
#include <optional>
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/multi_mesh.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/script.hpp>
namespace godot {
struct NBRendererRows;
struct NBRendererRow;
enum class NBFacingMode { Camera, Plane, Custom, Position, DistanceBlend, Unknown };
enum class NBAlignmentMode { Unaligned, Velocity, Custom, Other };
struct NBSpriteFrame {
    // NiagaraSpriteVertexFactory selects the atlas frame before interpolation.
    // Carry a discrete cell center through the varying so fragment floor() cannot
    // round down to the preceding tile. Blended frames retain their fraction.
    bool discrete_atlas = false;
    double atlas_coordinate(double index) const {
        return discrete_atlas ? Math::floor(index) + 0.5 : index;
    }
    Transform3D space;
    Basis inverse, view, vector_transform;
    Vector3 camera_position, view_right, view_up, view_forward;
    bool has_camera = false, attributes_supported = false;
    String facing, alignment;
    NBFacingMode facing_mode=NBFacingMode::Unknown;
    NBAlignmentMode alignment_mode=NBAlignmentMode::Other;
    double min_blend_cm = 0., max_blend_cm = 0.;
    Variant facing_attribute, alignment_attribute, velocity_attribute;
    Vector2 pivot = Vector2(.5, .5);
};
// Renderer-specific row after attribute bindings. Numerical geometry consumes
// this directly; the public Dictionary adapter fills the same row.
struct NBSpriteRow {
    Vector3 position, custom_facing, custom_alignment, velocity;
    Vector2 size, pivot;
    double rotation = 0., uv_x = 1., uv_y = 1.;
};
struct NBCoverageFrame {
    bool enabled = false;
    Vector3 camera_position, forward;
    double width = 0., scale = 0.;
    Color blend;
};
struct NBCoverageSample {
    double size_ratio = 1.;
    Color color_scale = Color(1,1,1,1);
};
struct NBSpriteColumns {
    Ref<NBNativeParticleView> view;
    int64_t position, size, pivot, alignment, velocity, rotation, uv_x, uv_y;
    int64_t custom_facing, custom_alignment, custom_velocity;
};
struct NBMeshRow { Vector3 position,velocity,scale; Quaternion orientation; };
struct NBCompositeInput {
    Dictionary state;
    Array particles;
    String offset_name;
    bool visible = false;
    bool resident_rows = false;
};
struct NBMeshFacingPod {
    uint8_t mode = 0; // 0=Default, 1=Velocity, 2=CameraPosition, 3=CameraPlane
    bool locked = false;
    Vector3 axis = Vector3(0, 0, 1);
    uint8_t space = 0; // 0=Simulation, 1=World, 2=Local
};
struct NBMeshEntryPod {
    Transform3D local_transform;
    Vector3 pivot_offset;
    uint8_t pivot_space = 0; // 0=Mesh, 1=Local, 2=Simulation, 3=World
    Quaternion rotation;
    NBMeshFacingPod facing;
    int64_t source_index = 0;
};
struct NBCompositeContextPod {
    NBRendererRows rows;
    int64_t trivial_lane_count = 0;
    int64_t kind = 1; // 1=Sprite, 3=Mesh
    int64_t context_slot = 0;
    bool visible = true;
    bool local = false;
    Transform3D space;
    AABB mesh_aabb;
    uint8_t sort_mode = 0;
    uint8_t sort_custom_field = 0;
    int64_t sort_pos_h = -1, sort_id_h = -1, sort_custom_h = -1;
    bool fixed_offset = true;
    double shared_offset = 0.0;
    int64_t offset_h = -1;
    int64_t color_h = -1, subimage_h = -1, random_h = -1, age_h = -1;
    int64_t dyn_h[4] = {-1, -1, -1, -1};
    // Sprite fields:
    NBSpriteFrame sprite_frame;
    NBSpriteColumns sprite_cols;
    NBCoverageFrame coverage_frame;
    // Mesh fields:
    int64_t mesh_index_h = -1, pos_h = -1, vel_h = -1, scale_h = -1, orient_h = -1;
    NBMeshEntryPod mesh_entry;
    NBShapePointers mesh_shape;
};
struct NBPlayerCompositeJob {
    Node3D *host = nullptr;
    Ref<NBNativeEffectRevision> revision;
    Ref<NBNativeCompositeRenderer> native_composite;
    Transform3D owner;
    bool has_camera = false;
    Transform3D cam_xform;
    Vector3 cam_pos, cam_fwd;
    uint64_t cam_id = 0, comp_id = 0;
    int64_t early_tick = 0;
    double early_sim_time = 0.0, early_mat_time = 0.0;
    int64_t early_input_rev = 0;
    uint64_t early_emitter_data_hash = 0;
    int64_t early_params_hash = 0;
    bool visible_in_tree = true;
    bool bounds_verified = false;
    Variant bounds_override;
    uint64_t refractive_slot_mask = 0;
    NBShapePointers quad_shape;
    std::vector<NBCompositeContextPod> contexts;
    struct NBIndivMeshPodJob {
        size_t cache_idx = 0;
        Ref<NBNativeParticleView> rview;
        int64_t rcount = 0;
        NBMeshEntryPod mesh_entry;
        bool local = false;
        AABB mesh_aabb;
        uint8_t sort_mode = 0, sort_custom_field = 0;
        bool fixed_offset = true;
        double shared_off = 0.0;
        int64_t offset_h = -1;
        bool colors = false, custom = false;
        int64_t stride = 12;
        bool pack_attrs = false;
        int64_t out_count = 0;
        AABB out_bounds;
        std::vector<float> out_instances;
        std::vector<float> out_attr_floats;
        bool ran_on_worker = false;
    };
    std::vector<NBIndivMeshPodJob> indiv_mesh_jobs;
    // Worker-thread pure C++ outputs:
    NBCompositePodUpload upload;
    std::optional<AABB> computed_bounds;
    bool already_handled = false;
};
class NBNativeSpriteFacing : public RefCounted {
    GDCLASS(NBNativeSpriteFacing, RefCounted)
  protected:
    static void _bind_methods();

  public:
    static Dictionary configuration(const Ref<Resource> &renderer, const Dictionary &attributes);
    static Vector3 safe_normalize(const Vector3 &vector);
    static Dictionary tangents(const Dictionary &parameters);
    static Dictionary parameters(const Dictionary &config, const Dictionary &particle, Camera3D *camera,
                                 const Transform3D &space);
};
class NBNativeRendererGeometry : public RefCounted {
    GDCLASS(NBNativeRendererGeometry, RefCounted)
  protected:
    static void _bind_methods();

  public:
    static void apply_surface_switches(Node3D *host, const Ref<Resource> &renderer, const Ref<Material> &copy);
    static Dictionary create_renderer(Node3D *host, const Ref<Resource> &renderer, int64_t index,
                                      const Dictionary &binding, int64_t dynamic_mask);
    static Ref<ArrayMesh> opaque_sections(const Dictionary &renderer, const Array &sections);
    static Array primitive_bounds(Dictionary renderer, const Dictionary &bounds);
    static void ribbon_relative_times(Dictionary renderer, const PackedFloat32Array &times);
    static Ref<ImageTexture> vertex_colors(const Ref<ImageTexture> &texture, const PackedColorArray &colors);
    static void synchronize_ribbon(Node3D *host, Dictionary emitter, Dictionary renderer,
                                   const Array &particles, Camera3D *camera, const Transform3D &space);
    static void synchronize_ribbon_resident(Node3D *host, Dictionary emitter, Dictionary renderer,
                                            const NBRendererRows &rows, Camera3D *camera,
                                            const Transform3D &space);
    static void synchronize_player(Node3D *host, const Ref<Script> &compiler,const Dictionary &builtins=Dictionary());
    static bool prepare_player_composite_pod(Node3D *host, Camera3D *camera, const Ref<Script> &compiler,
                                             const Dictionary &builtins, NBPlayerCompositeJob &out_job);
    static void run_player_composite_pod(NBPlayerCompositeJob &job);
    static void commit_player_composite_pod(NBPlayerCompositeJob &job, Camera3D *camera,
                                            const Ref<Script> &compiler, const Dictionary &builtins);
    static bool is_aabb_in_camera_frustum(Camera3D *camera, const AABB &aabb);
    static bool is_player_in_frustum(Node3D *host, Camera3D *camera, double margin = 4.0);
    static bool is_standalone_gpu_sprite_eligible(Node *host, const Dictionary &emitter);
    static void dispose_composite(Node *host);
    static int64_t composite_signature(Node3D *host, const Ref<Script> &exposure);
    static Ref<Material> composite_ribbon_material(Node *host, const Ref<Resource> &source);
    static String material_pass(const Ref<Material> &material, const Ref<Script> &program);
    static void prepare_composite(Node3D *host, const Ref<Script> &composer, const Ref<Script> &program,
                                  const Ref<Script> &composite_type);
    static void composite_unavailable(Node *host, const String &message);
    static void sync_material_views(Node3D *host);
    static void synchronize_composite(Node3D *host, Camera3D *camera, const Ref<Script> &compiler,
                                      const Dictionary &builtins);
    static void release_lights(Node *host);
    static void synchronize_lights(Node3D *host, Camera3D *camera, const Ref<Script> &pass_type);
    static void release_surface(Node *host);
    static void synchronize_surface(Node3D *host, Camera3D *camera, const Ref<Script> &pass_type);
    static void synchronize_refraction(Node *host, Camera3D *camera, const Ref<Script> &pass_type);
    static Dictionary mesh_resource_parameters(Node *host, const Ref<Resource> &source);
    static void bind_renderer_volumes(Dictionary renderer, const Dictionary &targets);
    static void bind_renderer_material_parameters(Dictionary renderer, const Dictionary &values);
    static Ref<Material> volume_material(const Ref<Material> &source, const Dictionary &bindings, bool copy);
    static void refresh_mesh_resources(Node *host, const Ref<Script> &compiler);
    static void refresh_dynamic_masks(Node *host);
    static Dictionary renderer_view(Node3D *host, Dictionary emitter, const Ref<Resource> &source, const Dictionary &builtins);
    static void renderer_view_errors(Node3D *host, Dictionary emitter, const Ref<Resource> &source, const Array &errors);
    static void refresh_coverage(Node *host, const Ref<Script> &policy);
    static Camera3D *render_camera(Node3D *host);
    static Ref<Resource> scene_compositor(Camera3D *camera);
    static bool validate_temporal(Node3D *host);
    static Ref<Material> diagnostic_material();
    static void synchronize(Dictionary renderer, Dictionary emitter, const Array &particles, Camera3D *camera,
                            const Transform3D &owner, const Dictionary &frame, const Dictionary &builtins,
                            const String &offset_name, bool mesh);
    static Dictionary synchronize_resident(Dictionary renderer, Dictionary emitter, Camera3D *camera,
                                            const Transform3D &owner, const Dictionary &frame,
                                            const Dictionary &builtins, const Dictionary &parameters,
                                            const String &offset_name, bool mesh);
    static Dictionary composite_records(const Array &states, Camera3D *camera, const Transform3D &owner,
                                        const Dictionary &frame, const Dictionary &builtins, int64_t tick);
    static NBGeometryPacket composite_packet(const Array &states, Camera3D *camera, const Transform3D &owner,
                                              const Dictionary &frame, const Dictionary &builtins, int64_t tick);
    static NBGeometryPacket composite_packet_native(const std::vector<NBCompositeInput> &inputs, Node3D *host,
                                                     const Dictionary &parameters, Camera3D *camera,
                                                     const Transform3D &owner, const Dictionary &frame,
                                                     const Dictionary &builtins, int64_t tick);
    static Array packet_records(const std::vector<NBGeometryRecord> &records);
    static Dictionary coverage(const Dictionary &config, const Vector2 &size_cm, const Vector3 &position,
                               Camera3D *camera);
    static NBCoverageFrame prepare_coverage(const Dictionary &config, Camera3D *camera);
    static double coverage_raster_width(Viewport *viewport);
    static NBCoverageSample coverage_prepared(const NBCoverageFrame &frame, const Vector2 &size_cm,
                                              const Vector3 &position);
    static NBCoverageSample coverage_sample(const Dictionary &config, const Vector2 &size_cm,
                                             const Vector3 &position, Camera3D *camera);
    static Transform3D sprite_transform(const Dictionary &renderer, const Dictionary &particle,
                                        Camera3D *camera, const Transform3D &space, double camera_offset,
                                        double size_ratio);
    static NBSpriteFrame prepare_sprite_frame(const Dictionary &renderer, Camera3D *camera,
                                               const Transform3D &space);
    static Transform3D sprite_transform_prepared(const NBSpriteFrame &frame, const Dictionary &particle,
                                                 double camera_offset, double size_ratio);
    static NBSpriteRow sprite_row(const NBSpriteFrame &frame, const Dictionary &particle);
    static NBSpriteColumns sprite_columns(const NBSpriteFrame &frame, const Ref<NBNativeParticleView> &view);
    static NBSpriteRow sprite_resident_row(const NBSpriteFrame &frame, const NBSpriteColumns &columns,
                                           int64_t lane, const Dictionary &overrides);
    static NBSpriteRow sprite_renderer_row(const NBSpriteFrame &frame, const NBSpriteColumns &columns,
                                            const NBRendererRows &rows, const NBRendererRow &row);
    static Transform3D sprite_transform_row(const NBSpriteFrame &frame, const NBSpriteRow &particle,
                                             double camera_offset, double size_ratio);
    static Transform3D sprite_transform_resident(const Dictionary &renderer, const Ref<NBNativeParticleView> &view,
                                                  int64_t lane, const Dictionary &overrides, Camera3D *camera,
                                                  const Transform3D &space, double camera_offset, double size_ratio);
    static Transform3D mesh_transform(const Ref<Resource> &entry, const Dictionary &particle, bool local,
                                      const Transform3D &owner, Camera3D *camera, double camera_offset,
                                      const Dictionary &facing);
    static Transform3D mesh_transform_row(const Ref<Resource> &entry,const NBMeshRow &particle,bool local,
                                           const Transform3D &owner,Camera3D *camera,double offset,const Dictionary &facing);
    static Transform3D mesh_transform_pod(const NBMeshEntryPod &entry, const NBMeshRow &particle, bool local,
                                          const Transform3D &owner, bool has_camera, const Transform3D &cam_xform,
                                          double offset);
    static bool mesh_selected(const Dictionary &renderer, const Dictionary &particle);
    static Array sorted_particles(const Array &particles, const Ref<Resource> &renderer, Camera3D *camera,
                                  const Transform3D &space);
    static void write_attributes(const Ref<Image> &image, int64_t index, const Dictionary &particle,
                                 const Color &attributes);
    static double camera_offset(const String &name, Dictionary particle, Dictionary emitter,
                                const Dictionary &frame, const Dictionary &builtins);
    static bool pack_shared_transforms(const Ref<MultiMesh> &dst, const Array &transforms);
    static int64_t pack_shared_multimesh(const Ref<MultiMesh> &dst, const Ref<MultiMesh> &src, const Array &transforms);
    static Ref<Image> pack_shared_attributes(const Ref<ImageTexture> &dst_tex, const Ref<Image> &dst_img,
                                             const Ref<Image> &src_img, int64_t vcount, int64_t follower_count,
                                             int64_t stride);
};
} // namespace godot
