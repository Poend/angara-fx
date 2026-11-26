#pragma once
#include "geometry_packet.h"
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>
namespace godot {
struct NBShapePointers {
    Array channels;
    const Vector3 *vertices = nullptr, *normals = nullptr;
    const Vector2 *uv = nullptr, *uv2 = nullptr;
    const Color *colors = nullptr;
    const float *tangents = nullptr;
    const int32_t *indices = nullptr;
    int64_t vertex_count = 0, index_count = 0;
    bool indexed = false;
    std::array<const float *, 4> custom_data{};
    std::array<int64_t, 4> custom_counts{};
};
struct NBCompositePodUpload {
    std::vector<Vector3> vertices, normals;
    std::vector<float> tangents, custom0, custom1;
    std::vector<Color> colors;
    std::vector<Vector2> uv, uv2;
    std::vector<int32_t> indices;
    std::vector<float> attr_floats;
    int64_t record_count = 0;
    int64_t attribute_count = 0;
    bool has_refraction_subset = false;
    bool refr_empty = false;
    std::vector<uint8_t> refr_geom_bytes;
    std::vector<int32_t> refr_indices;
    // Worker-packed RenderingServer dynamic surface buffers (for in-place mesh_surface_update_*):
    std::vector<uint8_t> rs_nt_bytes;
    std::vector<uint8_t> rs_attr_bytes;
    bool ok = true;
    const char *error_msg = nullptr;
};
class NBNativeCompositeRenderer : public RefCounted {
    GDCLASS(NBNativeCompositeRenderer, RefCounted)
    uint64_t instance_id = 0;
    Ref<ShaderMaterial> material;
    Ref<ArrayMesh> draw_mesh;
    Ref<ArrayMesh> gpu_quad_mesh;
    int64_t gpu_quad_capacity = 0;
    bool gpu_quad_active = false;
    Ref<Texture2D> bound_gpu_tex;
    Ref<Image> attributes_image;
    Ref<ImageTexture> attributes_texture;
    Array quad_arrays;
    Dictionary statistics, bounds_context;
    int capacity = 0;
    PackedByteArray attributes_bytes;
    uint64_t refractive_slot_mask = 0;
    bool has_refraction_subset = false;
    Dictionary refraction_packet;
    PackedVector3Array buf_vertices, buf_normals;
    PackedFloat32Array buf_tangents, buf_custom0, buf_custom1;
    PackedColorArray buf_colors;
    PackedVector2Array buf_uv, buf_uv2;
    PackedInt32Array buf_indices;
    PackedByteArray buf_refr_geom;
    PackedInt32Array buf_refr_indices;
    Array cached_arrays;
    bool dyn_surface_ready = false;
    int64_t dyn_vert_cap = 0;
    int64_t dyn_idx_cap = 0;
    int64_t dyn_prev_ic = 0;
    uint32_t dyn_off_n = 0;
    uint32_t dyn_i_stride = 2;
    PackedByteArray dyn_v_bytes, dyn_nt_bytes, dyn_a_bytes, dyn_i_bytes;
    NBShapePointers cached_quad_shape;
    bool has_cached_quad_shape = false;
    bool cached_mixed_lighting = false;
    bool cached_mesh_meta_set = false;
    std::unordered_map<uint64_t, NBShapePointers> cached_mesh_shapes;
    bool write_values_to(float *base, size_t float_capacity, int index, const Color &parameters,
                         const Color &color, const Color &dynamic1, const Color &dynamic2,
                         const Color &dynamic3, double relative_time, const Transform3D &transform);
    bool write_values(int index, const Color &parameters, const Color &color,
                      const Color &dynamic1, const Color &dynamic2, const Color &dynamic3,
                      double relative_time, const Transform3D &transform);
    bool write(int index, const Dictionary &record, const Transform3D &transform);
    void commit_image();
    void fail(const String &message);

  protected:
    static void _bind_methods();

  public:
    static constexpr int ATTRIBUTE_STRIDE = 10, TEXTURE_WIDTH = 1024;
    void configure(Node3D *parent, const Ref<ShaderMaterial> &value, int priority, double distance_offset);
    void dispose();
    Dictionary material_view(Camera3D *camera, bool physical_light_units);
    void update(const Array &records, double time, const Variant &bounds_override = Variant());
    void update_packet(const std::vector<NBGeometryRecord> &records, double time,
                       const Variant &bounds_override = Variant());
    static String prepare_shape_pointers(const Array &source, NBShapePointers &g);
    static void build_pod_upload(const std::vector<NBGeometryRecord> &records,
                                 const std::vector<const NBShapePointers *> &record_shapes,
                                 uint64_t refractive_slot_mask, NBCompositePodUpload &out);
    void commit_pod_upload(const NBCompositePodUpload &upload, double time,
                           const Variant &bounds_override = Variant());
    const Array &get_quad_arrays() const { return quad_arrays; }
    bool get_cached_quad_shape(NBShapePointers &out);
    bool get_cached_mesh_shape(uint64_t key, const Array &source, NBShapePointers &out);
    uint64_t get_refractive_slot_mask() const { return refractive_slot_mask; }
    bool is_gpu_quad_active() const { return gpu_quad_active; }
    void update_gpu_quad_mode(const Ref<Texture2D> &gpu_tex, int64_t quad_capacity, double time,
                              const Variant &bounds_override = Variant());
    void write_record(int index, const Dictionary &record, const Transform3D &transform);
    static Color custom(const Array &arrays, int slot, int index);
    MeshInstance3D *get_instance() const;
    Ref<ShaderMaterial> get_material() const {
        return material;
    }
    Ref<Image> get_attributes_image() const {
        return attributes_image;
    }
    void set_attributes_image(const Ref<Image> &value);
    Ref<ImageTexture> get_attributes_texture() const {
        return attributes_texture;
    }
    Dictionary get_statistics() const {
        return statistics;
    }
    Dictionary get_bounds_context() const {
        return bounds_context;
    }
    int get_capacity() const {
        return capacity;
    }
    void set_refractive_slot_mask(uint64_t mask) {
        refractive_slot_mask = mask;
    }
    bool has_refraction_packet() const {
        return has_refraction_subset;
    }
    Dictionary get_refraction_packet() const {
        return refraction_packet;
    }
};
} // namespace godot
