#include "composite_renderer.h"
#include "geometry_cache.h"
#include "raster_buffers.h"
#include "material_exposure.h"
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/quad_mesh.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
using namespace godot;
namespace {
// NiagaraMeshVertexFactory.ush uses GetParticleRotationNoScale for both
// tangent axes. Preserve mirrored axes while removing each instance scale.
static Basis particle_rotation(const Basis &basis) {
    Basis rotation;
    for (int i = 0; i < 3; ++i)
        rotation.set_column(i, basis.get_column(i).normalized());
    return rotation;
}

struct Geometry {
    // Hold the packed arrays for the entire upload. Their COW data pointers
    // remain valid even if a texture notification changes the source arrays.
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
template<class Packed>
auto channel(const Variant &slot, int64_t required) -> decltype(Packed().ptr()) {
    if (slot.get_type() != Variant::Type(GetTypeInfo<Packed>::VARIANT_TYPE)) return nullptr;
    Packed values = slot;
    return values.size() == required ? values.ptr() : nullptr;
}
String prepare_geometry(const Array &source, Geometry &g) {
    if (source.size() != Mesh::ARRAY_MAX || source[Mesh::ARRAY_VERTEX].get_type() != Variant::PACKED_VECTOR3_ARRAY)
        return "Missing geometry arrays or transform.";
    g.channels = source.duplicate();
    const Array &channels = g.channels;
    PackedVector3Array vertices = channels[Mesh::ARRAY_VERTEX];
    g.vertices = vertices.ptr();
    g.vertex_count = vertices.size();
    g.normals = channel<PackedVector3Array>(channels[Mesh::ARRAY_NORMAL], g.vertex_count);
    g.tangents = channel<PackedFloat32Array>(channels[Mesh::ARRAY_TANGENT], g.vertex_count * 4);
    g.colors = channel<PackedColorArray>(channels[Mesh::ARRAY_COLOR], g.vertex_count);
    g.uv = channel<PackedVector2Array>(channels[Mesh::ARRAY_TEX_UV], g.vertex_count);
    g.uv2 = channel<PackedVector2Array>(channels[Mesh::ARRAY_TEX_UV2], g.vertex_count);
    g.indexed = channels[Mesh::ARRAY_INDEX].get_type() == Variant::PACKED_INT32_ARRAY;
    g.index_count = g.vertex_count;
    if (g.indexed) {
        PackedInt32Array indices = channels[Mesh::ARRAY_INDEX];
        g.index_count = indices.size();
        g.indices = indices.ptr();
        for (int64_t i = 0; i < g.index_count; ++i)
            if (g.indices[i] < 0 || g.indices[i] >= g.vertex_count) return "Geometry index exceeds vertices.";
    }
    for (int c = 0; c < 4; ++c) {
        const Variant &slot = channels[Mesh::ARRAY_CUSTOM0 + c];
        if (slot.get_type() != Variant::PACKED_FLOAT32_ARRAY) continue;
        PackedFloat32Array values = slot;
        g.custom_data[c] = values.ptr();
        g.custom_counts[c] = values.size();
    }
    return String();
}
Color custom_color(const PackedFloat32Array &data, int index) {
    if (data.size() < (int64_t(index) + 1) * 4)
        return Color(0, 0, 0, 0);
    const float *v = data.ptr() + index * 4;
    return Color(v[0], v[1], v[2], v[3]);
}
// A packed surface uses CUSTOM1.w to preserve the otherwise unrepresentable
// zero direction from the source mesh tangent buffer. The other three slots
// are allocated by the batcher. Ribbon dynamic parameters are separate.
template<class Shape>
float source_tangent_flag(const Shape &shape, int index) {
    return shape.custom_counts[1] == shape.vertex_count * 4 &&
           shape.custom_data[1][index * 4 + 3] == -1.f ? -1.f : 0.f;
}
Color geometry_custom(const Geometry &geometry, int slot, int index) {
    if (geometry.custom_counts[slot] < (int64_t(index) + 1) * 4)
        return Color(0, 0, 0, 0);
    const float *v = geometry.custom_data[slot] + index * 4;
    return Color(v[0], v[1], v[2], v[3]);
}
} // namespace
void NBNativeCompositeRenderer::_bind_methods() {
    ClassDB::bind_method(D_METHOD("material_view", "camera", "physical_light_units"), &NBNativeCompositeRenderer::material_view);
    BIND_CONSTANT(ATTRIBUTE_STRIDE);
    BIND_CONSTANT(TEXTURE_WIDTH);
    ClassDB::bind_method(D_METHOD("configure", "parent", "material", "component_priority", "distance_offset"),
                         &NBNativeCompositeRenderer::configure);
    ClassDB::bind_method(D_METHOD("dispose"), &NBNativeCompositeRenderer::dispose);
    ClassDB::bind_method(D_METHOD("update", "records", "time", "bounds_override"),
                         &NBNativeCompositeRenderer::update, DEFVAL(Variant()));
    ClassDB::bind_method(D_METHOD("_write_record", "index", "record", "transform"),
                         &NBNativeCompositeRenderer::write_record);
    ClassDB::bind_static_method("NBNativeCompositeRenderer", D_METHOD("_custom", "arrays", "slot", "index"),
                                &NBNativeCompositeRenderer::custom);
    ClassDB::bind_method(D_METHOD("get_instance"), &NBNativeCompositeRenderer::get_instance);
    ClassDB::bind_method(D_METHOD("get_material"), &NBNativeCompositeRenderer::get_material);
    ClassDB::bind_method(D_METHOD("get_attributes_image"), &NBNativeCompositeRenderer::get_attributes_image);
    ClassDB::bind_method(D_METHOD("set_attributes_image", "value"),
                         &NBNativeCompositeRenderer::set_attributes_image);
    ClassDB::bind_method(D_METHOD("get_attributes_texture"),
                         &NBNativeCompositeRenderer::get_attributes_texture);
    ClassDB::bind_method(D_METHOD("get_statistics"), &NBNativeCompositeRenderer::get_statistics);
    ClassDB::bind_method(D_METHOD("get_bounds_context"), &NBNativeCompositeRenderer::get_bounds_context);
    ClassDB::bind_method(D_METHOD("get_capacity"), &NBNativeCompositeRenderer::get_capacity);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "instance", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
                 "get_instance");
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "material", PROPERTY_HINT_RESOURCE_TYPE, "ShaderMaterial",
                              PROPERTY_USAGE_NONE),
                 "", "get_material");
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "attributes_image", PROPERTY_HINT_RESOURCE_TYPE, "Image",
                              PROPERTY_USAGE_NONE),
                 "set_attributes_image", "get_attributes_image");
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "attributes_texture", PROPERTY_HINT_RESOURCE_TYPE,
                              "ImageTexture", PROPERTY_USAGE_NONE),
                 "", "get_attributes_texture");
    ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "statistics", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
                 "", "get_statistics");
    ADD_PROPERTY(
        PropertyInfo(Variant::DICTIONARY, "bounds_context", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
        "get_bounds_context");
    ADD_PROPERTY(PropertyInfo(Variant::INT, "capacity", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
                 "get_capacity");
}
Dictionary NBNativeCompositeRenderer::material_view(Camera3D *camera, bool physical_light_units) {
    if (!cached_mixed_lighting) {
        Dictionary result; result["supported"] = true; return result;
    }
    Dictionary result = NBNativeMaterialExposure::for_camera(camera, physical_light_units);
    if (bool(result["supported"])) material->set_shader_parameter("nb_unlit_emission_scale", result["emission_scale"]);
    return result;
}
MeshInstance3D *NBNativeCompositeRenderer::get_instance() const {
    return Object::cast_to<MeshInstance3D>(ObjectDB::get_instance(instance_id));
}
void NBNativeCompositeRenderer::fail(const String &message) {
    statistics["error"] = message;
    if (auto *node = get_instance()) {
        node->set_mesh(Ref<Mesh>());
        node->set_visible(false);
    }
    UtilityFunctions::push_error("Native particle geometry: " + message);
}
void NBNativeCompositeRenderer::configure(Node3D *parent, const Ref<ShaderMaterial> &value, int priority,
                                          double distance_offset) {
    dispose();
    if (!parent || value.is_null()) {
        fail("Missing renderer parent or authored shader material.");
        return;
    }
    material = value;
    cached_mixed_lighting =
        bool(Dictionary(material->get_meta("angara_fx_system_material", Dictionary())).get("mixed_lighting", false));
    cached_mesh_meta_set = false;
    material->set_render_priority(priority);
    bounds_context["materials"] = Array::make(material);
    Ref<QuadMesh> quad;
    quad.instantiate();
    quad->set_size(Vector2(1, 1));
    quad_arrays = quad->surface_get_arrays(0);
    set_attributes_image(Image::create_empty(ATTRIBUTE_STRIDE, 1, false, Image::FORMAT_RGBAF));
    attributes_texture = ImageTexture::create_from_image(attributes_image);
    material->set_shader_parameter("nb_particle_attributes", attributes_texture);
    material->set_shader_parameter("nb_particle_attributes_enabled", true);
    material->set_shader_parameter("nb_particle_attribute_stride", ATTRIBUTE_STRIDE);
    auto *node = memnew(MeshInstance3D);
    instance_id = node->get_instance_id();
    node->set_name("ScopedParticleSystem");
    node->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
    node->set_material_override(material);
    node->set_sorting_use_aabb_center(true);
    node->set_sorting_offset(distance_offset);
    parent->add_child(node);
    node->set_as_top_level(true);
    node->set_global_transform(Transform3D());
}
void NBNativeCompositeRenderer::dispose() {
    if (auto *node = get_instance()) {
        if (node->get_parent())
            node->get_parent()->remove_child(node);
        node->queue_free();
    }
    instance_id = 0;
    material.unref();
    if (draw_mesh.is_valid())
        draw_mesh->clear_surfaces();
    draw_mesh.unref();
    dyn_surface_ready = false;
    dyn_vert_cap = 0;
    dyn_idx_cap = 0;
    dyn_prev_ic = 0;
    if (gpu_quad_mesh.is_valid())
        gpu_quad_mesh->clear_surfaces();
    gpu_quad_mesh.unref();
    gpu_quad_capacity = 0;
    gpu_quad_active = false;
    bound_gpu_tex.unref();
    attributes_image.unref();
    attributes_texture.unref();
    capacity = 0;
    attributes_bytes.clear();
    bounds_context.clear();
    has_cached_quad_shape = false;
    cached_quad_shape = NBShapePointers();
    cached_mesh_shapes.clear();
}
void NBNativeCompositeRenderer::set_attributes_image(const Ref<Image> &value) {
    attributes_image = value;
    attributes_bytes.clear();
    if (value.is_null())
        return;
    if (value->get_format() != Image::FORMAT_RGBAF) {
        fail("Particle attribute image must be RGBAF.");
        return;
    }
    attributes_bytes = value->get_data();
}
void NBNativeCompositeRenderer::commit_image() {
    if (attributes_image.is_null())
        return;
    attributes_image->set_data(attributes_image->get_width(), attributes_image->get_height(), false,
                               Image::FORMAT_RGBAF, attributes_bytes);
}
bool NBNativeCompositeRenderer::write(int index, const Dictionary &record, const Transform3D &transform) {
    return write_values(index, record.get("attributes", Color(0, 0, 1, 1)),
                        record.get("color", Color(1, 1, 1, 1)),
                        record.get("dynamic1", Color(0, 0, 0, 0)),
                        record.get("dynamic2", Color(0, 0, 0, 0)),
                        record.get("dynamic3", Color(0, 0, 0, 0)),
                        double(record.get("relative_time", 0.0)), transform);
}
bool NBNativeCompositeRenderer::write_values_to(float *base, size_t float_capacity, int index,
                                                const Color &parameters, const Color &source_color,
                                                const Color &dynamic1, const Color &dynamic2,
                                                const Color &dynamic3, double relative_time,
                                                const Transform3D &transform) {
    if (index < 0 || (size_t(index) + 1) * ATTRIBUTE_STRIDE * 4 > float_capacity)
        return false;
    float *target = base + size_t(index) * ATTRIBUTE_STRIDE * 4;
    auto write_c = [&](int slot, const Color &value) {
        float *p = target + slot * 4;
        p[0] = value.r;
        p[1] = value.g;
        p[2] = value.b;
        p[3] = value.a;
    };
    write_c(0, parameters);
    write_c(1, dynamic1);
    write_c(2, dynamic2);
    write_c(3, dynamic3);
    write_c(4, source_color);
    for (int column = 0; column < 3; column++) {
        Vector3 axis = transform.basis.get_column(column);
        float *p = target + (5 + column) * 4;
        p[0] = float(axis.x);
        p[1] = float(axis.y);
        p[2] = float(axis.z);
        p[3] = 0.f;
    }
    float *p8 = target + 8 * 4;
    p8[0] = float(transform.origin.x);
    p8[1] = float(transform.origin.y);
    p8[2] = float(transform.origin.z);
    p8[3] = 1.f;
    float *p9 = target + 9 * 4;
    p9[0] = float(relative_time);
    p9[1] = 0.f;
    p9[2] = 0.f;
    p9[3] = 0.f;
    return true;
}
bool NBNativeCompositeRenderer::write_values(int index, const Color &parameters, const Color &source_color,
                                             const Color &dynamic1, const Color &dynamic2,
                                             const Color &dynamic3, double relative_time,
                                             const Transform3D &transform) {
    return write_values_to(reinterpret_cast<float *>(attributes_bytes.ptrw()),
                           size_t(attributes_bytes.size()) / sizeof(float), index, parameters, source_color,
                           dynamic1, dynamic2, dynamic3, relative_time, transform);
}
void NBNativeCompositeRenderer::write_record(int index, const Dictionary &record,
                                             const Transform3D &transform) {
    if (!write(index, record, transform)) {
        fail("Particle attribute record exceeds image capacity.");
        return;
    }
    commit_image();
}
Color NBNativeCompositeRenderer::custom(const Array &arrays, int slot, int index) {
    return slot >= 0 && slot < arrays.size() && arrays[slot].get_type() == Variant::PACKED_FLOAT32_ARRAY
               ? custom_color(arrays[slot], index)
               : Color(0, 0, 0, 0);
}
void NBNativeCompositeRenderer::update(const Array &records, double time, const Variant &bounds_override) {
    auto begin = std::chrono::steady_clock::now();
    std::vector<NBGeometryRecord> packet;
    packet.reserve(records.size());
    for (int64_t n = 0; n < records.size(); ++n) {
        NBGeometryRecord record;
        Variant value = records[n];
        if (value.get_type() != Variant::DICTIONARY)
            record.error = "Invalid geometry record.";
        else {
            Dictionary row = value;
            if (row.get("transform", Variant()).get_type() != Variant::TRANSFORM3D)
                record.error = "Missing geometry arrays or transform.";
            else {
                record.transform = row["transform"];
                if (row.has("arrays")) record.arrays = Array(row["arrays"]);
                record.per_vertex = row.get("per_vertex_attributes", false);
                record.geometry_colors = row.get("geometry_colors", false);
                record.dynamic = row.get("dynamic", Color(0, 0, 0, 0));
                record.dynamic1 = row.get("dynamic1", Color(0, 0, 0, 0));
                record.dynamic2 = row.get("dynamic2", Color(0, 0, 0, 0));
                record.dynamic3 = row.get("dynamic3", Color(0, 0, 0, 0));
                record.color = row.get("color", Color(1, 1, 1, 1));
                record.attributes = row.get("attributes", Color(0, 0, 1, 1));
                record.context_slot = row.get("context_slot", 0);
                record.relative_time = row.get("relative_time", 0.0);
                record.relative_times = row.get("relative_times", PackedFloat32Array());
                record.material_randoms = row.get("material_randoms", PackedFloat32Array());
            }
        }
        packet.push_back(std::move(record));
    }
    update_packet(packet, time, bounds_override);
    if (statistics.has("upload_usec"))
        statistics["upload_usec"] = std::chrono::duration<double, std::micro>(
            std::chrono::steady_clock::now() - begin).count();
}
void NBNativeCompositeRenderer::update_packet(const std::vector<NBGeometryRecord> &records, double time, const Variant &bounds_override) {
    auto begin = std::chrono::steady_clock::now();
    auto *node = get_instance();
    statistics = Dictionary();
    statistics["particles"] = records.size();
    statistics["surfaces"] = 0;
    statistics["vertices"] = records.size() * 4;
    statistics["attribute_stride"] = ATTRIBUTE_STRIDE;
    statistics["native_execution"] = true;
    if (!node || material.is_null()) {
        fail("Configure the native geometry renderer before update.");
        return;
    }
    if (gpu_quad_active) {
        material->set_shader_parameter("nb_particle_attributes", attributes_texture);
        material->set_shader_parameter("nb_particle_attributes_enabled", true);
        material->set_shader_parameter("nb_particle_attribute_stride", ATTRIBUTE_STRIDE);
        material->set_shader_parameter("nb_gpu_quad_active", false);
        bound_gpu_tex.unref();
        gpu_quad_active = false;
    }
    material->set_shader_parameter("simulation_time", time);
    auto elapsed = [&]() {
        return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count();
    };
    if (records.empty()) {
        node->set_mesh(Ref<Mesh>());
        node->set_visible(false);
        has_refraction_subset = (refractive_slot_mask != 0);
        if (has_refraction_subset) {
            refraction_packet = Dictionary();
            refraction_packet["geometry"] = PackedByteArray();
            refraction_packet["indices"] = PackedInt32Array();
        }
        statistics["upload_usec"] = elapsed();
        return;
    }
    std::vector<Geometry> shapes;
    std::vector<size_t> shape_indices;
    shape_indices.reserve(records.size());
    std::optional<size_t> quad, previous_mesh;
    const Array *previous_source = nullptr;
    int64_t vertex_count = 0, index_count = 0, attribute_count = 0;
    for (const NBGeometryRecord &record : records) {
        if (!record.error.is_empty()) {
            fail(record.error);
            return;
        }
        auto &index = record.arrays ? previous_mesh : quad;
        if (record.arrays && (!previous_source || !UtilityFunctions::is_same(*previous_source, *record.arrays))) {
            index.reset();
            previous_source = &*record.arrays;
        }
        if (!index) {
            index = shapes.size();
            auto &shape = shapes.emplace_back();
            String error = prepare_geometry(record.arrays ? *record.arrays : quad_arrays, shape);
            if (!error.is_empty()) {
                fail(error);
                return;
            }
        }
        shape_indices.push_back(*index);
        const Geometry &shape = shapes[*index];
        vertex_count += shape.vertex_count;
        index_count += shape.index_count;
        attribute_count += record.per_vertex ? shape.vertex_count : 1;
        if (vertex_count > 16000000 || index_count > 48000000 || attribute_count > 16000000) {
            fail("Geometry packet exceeds native capacity limit.");
            return;
        }
    }
    if (attribute_count > capacity) {
        capacity = int(std::max<int64_t>(16, attribute_count * 2));
        int width = std::min(TEXTURE_WIDTH, capacity * ATTRIBUTE_STRIDE);
        int height = (capacity * ATTRIBUTE_STRIDE + width - 1) / width;
        set_attributes_image(Image::create_empty(width, height, false, Image::FORMAT_RGBAF));
        attributes_texture->set_image(attributes_image);
    }
    if (buf_vertices.size() != vertex_count) buf_vertices.resize(vertex_count);
    if (buf_normals.size() != vertex_count) buf_normals.resize(vertex_count);
    if (buf_tangents.size() != vertex_count * 4) buf_tangents.resize(vertex_count * 4);
    if (buf_colors.size() != vertex_count) buf_colors.resize(vertex_count);
    if (buf_uv.size() != vertex_count) buf_uv.resize(vertex_count);
    if (buf_uv2.size() != vertex_count) buf_uv2.resize(vertex_count);
    if (buf_custom0.size() != vertex_count * 4) buf_custom0.resize(vertex_count * 4);
    if (buf_custom1.size() != vertex_count * 4) buf_custom1.resize(vertex_count * 4);
    if (buf_indices.size() != index_count) buf_indices.resize(index_count);
    Vector3 *v_out = buf_vertices.ptrw(), *n_out = buf_normals.ptrw();
    float *t_out = buf_tangents.ptrw(), *c0_out = buf_custom0.ptrw(), *c1_out = buf_custom1.ptrw();
    Color *color_out = buf_colors.ptrw();
    Vector2 *uv_out = buf_uv.ptrw(), *uv2_out = buf_uv2.ptrw();
    int32_t *i_out = buf_indices.ptrw();
    std::vector<int> vertex_offsets(records.size()), index_offsets(records.size()), attribute_offsets(records.size());
    {
        int vb = 0, ib = 0, ab = 0;
        for (size_t i = 0; i < records.size(); ++i) {
            const NBGeometryRecord &r = records[i];
            const Geometry &g = shapes[shape_indices[i]];
            vertex_offsets[i] = vb;
            index_offsets[i] = ib;
            attribute_offsets[i] = ab;
            vb += int(g.vertex_count);
            ib += int(g.index_count);
            ab += r.per_vertex ? int(g.vertex_count) : 1;
        }
    }
    float *attr_ptr = reinterpret_cast<float *>(attributes_bytes.ptrw());
    const size_t attr_floats = size_t(attributes_bytes.size()) / sizeof(float);
    if (size_t(attribute_count) * ATTRIBUTE_STRIDE * 4 > attr_floats) {
        fail("Attribute packet extent mismatch.");
        return;
    }
    auto process_record = [&](size_t i) {
        const NBGeometryRecord &r = records[i];
        const Geometry &g = shapes[shape_indices[i]];
        const int vertex_base = vertex_offsets[i];
        const int index_base = index_offsets[i];
        int attribute_index = attribute_offsets[i];
        if (!r.per_vertex)
            write_values_to(attr_ptr, attr_floats, attribute_index, r.attributes, r.color,
                            r.dynamic1, r.dynamic2, r.dynamic3, r.relative_time, r.transform);
        const int64_t count_vertices = g.vertex_count;
        if (!r.per_vertex && !g.normals && !g.tangents) {
            const Vector3 c0 = r.transform.basis.get_column(0);
            const Vector3 c1 = r.transform.basis.get_column(1);
            const Vector3 c2 = r.transform.basis.get_column(2);
            const Vector3 cross01 = c0.cross(c1);
            const auto det = cross01.dot(c2);
            const float det_sign = det < 0 ? -1.f : 1.f;
            const Vector3 out_normal =
                std::abs(det) > 1e-20 ? (cross01 * det_sign).normalized() : Vector3(0, 0, 1);
            const Vector3 out_tangent = c0.normalized();
            const Color base_color = r.color;
            for (int index = 0; index < count_vertices; index++) {
                int dst = vertex_base + index;
                v_out[dst] = r.transform.xform(g.vertices[index]);
                n_out[dst] = out_normal;
                t_out[dst * 4] = out_tangent.x;
                t_out[dst * 4 + 1] = out_tangent.y;
                t_out[dst * 4 + 2] = out_tangent.z;
                t_out[dst * 4 + 3] = det_sign;
                color_out[dst] = r.geometry_colors ? (g.colors ? g.colors[index] : Color(1, 1, 1, 1)) : base_color;
                uv_out[dst] = g.uv ? g.uv[index] : Vector2();
                uv2_out[dst] = g.uv2 ? g.uv2[index] : Vector2();
                c0_out[dst * 4] = r.dynamic.r;
                c0_out[dst * 4 + 1] = r.dynamic.g;
                c0_out[dst * 4 + 2] = r.dynamic.b;
                c0_out[dst * 4 + 3] = r.dynamic.a;
                c1_out[dst * 4] = float(r.context_slot);
                c1_out[dst * 4 + 1] = float(attribute_index);
                // UV2..7 are indexed within the source surface, even when
                // this instance starts midway through a composite draw.
                c1_out[dst * 4 + 2] = float(index);
                c1_out[dst * 4 + 3] = 0;
            }
        } else {
            const auto determinant = r.transform.basis.determinant();
            const Basis normal_basis =
                std::abs(determinant) > 1e-20 ? particle_rotation(r.transform.basis) : Basis();
            const int64_t relative_count = r.per_vertex ? r.relative_times.size() : 0;
            const float *relative_data = relative_count ? r.relative_times.ptr() : nullptr;
            const float det_sign = determinant < 0 ? -1.f : 1.f;
            Vector3 prev_src_normal, prev_out_normal;
            bool has_prev_normal = false;
            Vector3 prev_src_tangent, prev_out_tangent;
            bool has_prev_tangent = false;
            for (int index = 0; index < count_vertices; index++) {
                int dst = vertex_base + index;
                Color dynamic = r.per_vertex ? geometry_custom(g, 0, index) : r.dynamic;
                Color source_color = g.colors ? g.colors[index] : Color(1, 1, 1, 1);
                if (r.per_vertex) {
                    Color vertex_attributes = r.attributes;
                    if (index < r.material_randoms.size()) vertex_attributes.g = r.material_randoms[index];
                    write_values_to(attr_ptr, attr_floats, attribute_index, vertex_attributes, source_color,
                                    geometry_custom(g, 1, index), geometry_custom(g, 2, index),
                                    geometry_custom(g, 3, index),
                                    index < relative_count ? relative_data[index] : 0.f,
                                    r.transform);
                }
                v_out[dst] = r.transform.xform(g.vertices[index]);
                Vector3 src_normal = g.normals ? g.normals[index] : Vector3(0, 0, 1);
                if (!has_prev_normal || src_normal != prev_src_normal) {
                    prev_src_normal = src_normal;
                    prev_out_normal = normal_basis.xform(src_normal).normalized();
                    has_prev_normal = true;
                }
                n_out[dst] = prev_out_normal;
                Vector3 src_tangent = g.tangents
                                          ? Vector3(g.tangents[index * 4], g.tangents[index * 4 + 1],
                                                    g.tangents[index * 4 + 2])
                                          : Vector3(1, 0, 0);
                if (!has_prev_tangent || src_tangent != prev_src_tangent) {
                    prev_src_tangent = src_tangent;
                    prev_out_tangent = normal_basis.xform(src_tangent);
                    prev_out_tangent.normalize();
                    has_prev_tangent = true;
                }
                t_out[dst * 4] = prev_out_tangent.x;
                t_out[dst * 4 + 1] = prev_out_tangent.y;
                t_out[dst * 4 + 2] = prev_out_tangent.z;
                t_out[dst * 4 + 3] = (g.tangents ? g.tangents[index * 4 + 3] : 1.f) * det_sign;
                color_out[dst] = r.geometry_colors ? source_color : r.color;
                uv_out[dst] = g.uv ? g.uv[index] : Vector2();
                uv2_out[dst] = g.uv2 ? g.uv2[index] : Vector2();
                c0_out[dst * 4] = dynamic.r;
                c0_out[dst * 4 + 1] = dynamic.g;
                c0_out[dst * 4 + 2] = dynamic.b;
                c0_out[dst * 4 + 3] = dynamic.a;
                c1_out[dst * 4] = float(r.context_slot);
                c1_out[dst * 4 + 1] = float(attribute_index);
                c1_out[dst * 4 + 2] = float(index);
                c1_out[dst * 4 + 3] = r.per_vertex ? 0.f : source_tangent_flag(g, index);
                if (r.per_vertex)
                    attribute_index++;
            }
        }
        int count = int(g.index_count);
        const int32_t *source_indices = g.indices;
        if (g.indexed) {
            for (int index = 0; index < count; index++)
                i_out[index_base + index] = vertex_base + source_indices[index];
        } else {
            for (int index = 0; index < count; index++)
                i_out[index_base + index] = vertex_base + index;
        }
    };
    auto process_mesh_range = [&](const NBGeometryRecord &r, const Geometry &g, int vertex_base,
                                  int attribute_index, int v_start, int v_end) {
        const auto determinant = r.transform.basis.determinant();
        const Basis normal_basis =
            std::abs(determinant) > 1e-20 ? particle_rotation(r.transform.basis) : Basis();
        const float det_sign = determinant < 0 ? -1.f : 1.f;
        const float slot_f = float(r.context_slot);
        const float attr_f = float(attribute_index);
        const Color dyn = r.dynamic;
        const Color base_color = r.color;
        const bool use_geo_col = r.geometry_colors;
        const Vector3 *src_v = g.vertices;
        const Vector3 *src_n = g.normals;
        const float *src_t = g.tangents;
        const Color *src_c = g.colors;
        const Vector2 *src_uv = g.uv;
        const Vector2 *src_uv2 = g.uv2;
        Vector3 prev_src_normal, prev_out_normal;
        bool has_prev_normal = false;
        Vector3 prev_src_tangent, prev_out_tangent;
        bool has_prev_tangent = false;
        for (int index = v_start; index < v_end; ++index) {
            int dst = vertex_base + index;
            v_out[dst] = r.transform.xform(src_v[index]);
            Vector3 sn = src_n ? src_n[index] : Vector3(0, 0, 1);
            if (!has_prev_normal || sn != prev_src_normal) {
                prev_src_normal = sn;
                prev_out_normal = normal_basis.xform(sn).normalized();
                has_prev_normal = true;
            }
            n_out[dst] = prev_out_normal;
            Vector3 st = src_t ? Vector3(src_t[index * 4], src_t[index * 4 + 1], src_t[index * 4 + 2])
                               : Vector3(1, 0, 0);
            if (!has_prev_tangent || st != prev_src_tangent) {
                prev_src_tangent = st;
                prev_out_tangent = normal_basis.xform(st);
                prev_out_tangent.normalize();
                has_prev_tangent = true;
            }
            t_out[dst * 4] = prev_out_tangent.x;
            t_out[dst * 4 + 1] = prev_out_tangent.y;
            t_out[dst * 4 + 2] = prev_out_tangent.z;
            t_out[dst * 4 + 3] = (src_t ? src_t[index * 4 + 3] : 1.f) * det_sign;
            color_out[dst] = use_geo_col ? (src_c ? src_c[index] : Color(1, 1, 1, 1)) : base_color;
            uv_out[dst] = src_uv ? src_uv[index] : Vector2();
            uv2_out[dst] = src_uv2 ? src_uv2[index] : Vector2();
            c0_out[dst * 4] = dyn.r;
            c0_out[dst * 4 + 1] = dyn.g;
            c0_out[dst * 4 + 2] = dyn.b;
            c0_out[dst * 4 + 3] = dyn.a;
            c1_out[dst * 4] = slot_f;
            c1_out[dst * 4 + 1] = attr_f;
            c1_out[dst * 4 + 2] = float(index);
            c1_out[dst * 4 + 3] = 0;
        }
    };
    auto *pool = (records.size() >= 64 || vertex_count >= 4096) ? WorkerThreadPool::get_singleton() : nullptr;
    const bool can_parallel = pool && pool->get_caller_task_id() < 0 && pool->get_caller_group_id() < 0;
    std::vector<size_t> small_records;
    std::vector<size_t> large_records;
    small_records.reserve(records.size());
    for (size_t i = 0; i < records.size(); ++i) {
        const Geometry &g = shapes[shape_indices[i]];
        if (can_parallel && !records[i].per_vertex && g.vertex_count >= 2048)
            large_records.push_back(i);
        else
            small_records.push_back(i);
    }
    if (can_parallel && small_records.size() >= 64) {
        const size_t chunk_size = std::clamp<size_t>((small_records.size() + 3) / 4, 32, 256);
        const uint32_t chunks = uint32_t((small_records.size() + chunk_size - 1) / chunk_size);
        auto run_chunk = [&](uint32_t chunk) {
            const size_t start = size_t(chunk) * chunk_size;
            const size_t end = std::min(small_records.size(), start + chunk_size);
            for (size_t k = start; k < end; ++k)
                process_record(small_records[k]);
        };
        if (chunks > 1) {
            const auto task = pool->add_native_group_task(
                [](void *data, uint32_t i) { (*static_cast<decltype(run_chunk) *>(data))(i + 1); },
                &run_chunk, chunks - 1, std::min(3u, chunks - 1), true);
            run_chunk(0);
            pool->wait_for_group_task_completion(task);
        } else {
            run_chunk(0);
        }
    } else {
        for (size_t i : small_records)
            process_record(i);
    }
    for (size_t i : large_records) {
        const NBGeometryRecord &r = records[i];
        const Geometry &g = shapes[shape_indices[i]];
        const int vertex_base = vertex_offsets[i];
        const int index_base = index_offsets[i];
        const int attribute_index = attribute_offsets[i];
        write_values_to(attr_ptr, attr_floats, attribute_index, r.attributes, r.color,
                        r.dynamic1, r.dynamic2, r.dynamic3, r.relative_time, r.transform);
        const int vcount = int(g.vertex_count);
        const uint32_t vchunks = 4;
        const int vstep = (vcount + int(vchunks) - 1) / int(vchunks);
        auto run_vchunk = [&](uint32_t c) {
            int s = int(c) * vstep;
            int e = std::min(vcount, s + vstep);
            if (s < e)
                process_mesh_range(r, g, vertex_base, attribute_index, s, e);
        };
        const auto vtask = pool->add_native_group_task(
            [](void *data, uint32_t ci) { (*static_cast<decltype(run_vchunk) *>(data))(ci + 1); },
            &run_vchunk, vchunks - 1, vchunks - 1, true);
        run_vchunk(0);
        pool->wait_for_group_task_completion(vtask);
        int icount = int(g.index_count);
        const int32_t *source_indices = g.indices;
        if (g.indexed) {
            for (int index = 0; index < icount; ++index)
                i_out[index_base + index] = vertex_base + source_indices[index];
        } else {
            for (int index = 0; index < icount; ++index)
                i_out[index_base + index] = vertex_base + index;
        }
    }
    // Build compact refraction subset packet (only refractive context_slots) to avoid reading back
    // and rasterizing tens of thousands of non-refractive mesh triangles in RefractionPass.
    has_refraction_subset = false;
    if (refractive_slot_mask != 0) {
        int64_t refr_verts = 0, refr_inds = 0;
        for (size_t i = 0; i < records.size(); ++i) {
            int slot = records[i].context_slot;
            if (slot >= 0 && slot < 64 && ((refractive_slot_mask & (uint64_t(1) << slot)) != 0)) {
                const Geometry &g = shapes[shape_indices[i]];
                refr_verts += g.vertex_count;
                refr_inds += g.index_count;
            }
        }
        if (refr_verts == 0) {
            refraction_packet = Dictionary();
            refraction_packet["geometry"] = PackedByteArray();
            refraction_packet["indices"] = PackedInt32Array();
            has_refraction_subset = true;
        } else if (refr_verts < vertex_count) {
            PackedVector3Array rv, rn;
            PackedFloat32Array rt, rc0, rc1;
            PackedColorArray rcol;
            PackedVector2Array ruv, ruv2;
            PackedInt32Array ri;
            rv.resize(refr_verts);
            rn.resize(refr_verts);
            rt.resize(refr_verts * 4);
            rcol.resize(refr_verts);
            ruv.resize(refr_verts);
            ruv2.resize(refr_verts);
            rc0.resize(refr_verts * 4);
            rc1.resize(refr_verts * 4);
            ri.resize(refr_inds);
            Vector3 *rv_p = rv.ptrw(), *rn_p = rn.ptrw();
            float *rt_p = rt.ptrw(), *rc0_p = rc0.ptrw(), *rc1_p = rc1.ptrw();
            Color *rcol_p = rcol.ptrw();
            Vector2 *ruv_p = ruv.ptrw(), *ruv2_p = ruv2.ptrw();
            int32_t *ri_p = ri.ptrw();
            int vb_r = 0, ib_r = 0;
            for (size_t i = 0; i < records.size(); ++i) {
                int slot = records[i].context_slot;
                if (slot < 0 || slot >= 64 || ((refractive_slot_mask & (uint64_t(1) << slot)) == 0))
                    continue;
                const Geometry &g = shapes[shape_indices[i]];
                int src_vb = vertex_offsets[i];
                int src_ib = index_offsets[i];
                int vc = int(g.vertex_count);
                int ic = int(g.index_count);
                std::memcpy(rv_p + vb_r, v_out + src_vb, size_t(vc) * sizeof(Vector3));
                std::memcpy(rn_p + vb_r, n_out + src_vb, size_t(vc) * sizeof(Vector3));
                std::memcpy(rt_p + vb_r * 4, t_out + src_vb * 4, size_t(vc) * 4 * sizeof(float));
                std::memcpy(rcol_p + vb_r, color_out + src_vb, size_t(vc) * sizeof(Color));
                std::memcpy(ruv_p + vb_r, uv_out + src_vb, size_t(vc) * sizeof(Vector2));
                std::memcpy(ruv2_p + vb_r, uv2_out + src_vb, size_t(vc) * sizeof(Vector2));
                std::memcpy(rc0_p + vb_r * 4, c0_out + src_vb * 4, size_t(vc) * 4 * sizeof(float));
                std::memcpy(rc1_p + vb_r * 4, c1_out + src_vb * 4, size_t(vc) * 4 * sizeof(float));
                int delta_v = vb_r - src_vb;
                for (int k = 0; k < ic; ++k)
                    ri_p[ib_r + k] = i_out[src_ib + k] + delta_v;
                vb_r += vc;
                ib_r += ic;
            }
            Array r_arrays;
            r_arrays.resize(Mesh::ARRAY_MAX);
            r_arrays[Mesh::ARRAY_VERTEX] = rv;
            r_arrays[Mesh::ARRAY_NORMAL] = rn;
            r_arrays[Mesh::ARRAY_TANGENT] = rt;
            r_arrays[Mesh::ARRAY_COLOR] = rcol;
            r_arrays[Mesh::ARRAY_TEX_UV] = ruv;
            r_arrays[Mesh::ARRAY_TEX_UV2] = ruv2;
            r_arrays[Mesh::ARRAY_CUSTOM0] = rc0;
            r_arrays[Mesh::ARRAY_CUSTOM1] = rc1;
            r_arrays[Mesh::ARRAY_INDEX] = ri;
            bool ok = false;
            PackedByteArray r_geom = NBNativeRasterBuffers::quantized_geometry_bytes_fused(r_arrays, ok);
            if (ok) {
                refraction_packet = Dictionary();
                refraction_packet["geometry"] = r_geom;
                refraction_packet["indices"] = ri;
                has_refraction_subset = true;
            }
        }
    }
    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = buf_vertices;
    arrays[Mesh::ARRAY_NORMAL] = buf_normals;
    arrays[Mesh::ARRAY_TANGENT] = buf_tangents;
    arrays[Mesh::ARRAY_COLOR] = buf_colors;
    arrays[Mesh::ARRAY_TEX_UV] = buf_uv;
    arrays[Mesh::ARRAY_TEX_UV2] = buf_uv2;
    arrays[Mesh::ARRAY_CUSTOM0] = buf_custom0;
    arrays[Mesh::ARRAY_CUSTOM1] = buf_custom1;
    arrays[Mesh::ARRAY_INDEX] = buf_indices;
    if (draw_mesh.is_null()) {
        draw_mesh.instantiate();
        cached_mesh_meta_set = false;
    }
    Ref<ArrayMesh> mesh = draw_mesh;
    mesh->clear_surfaces();
    dyn_surface_ready = false;
    dyn_vert_cap = 0;
    dyn_idx_cap = 0;
    dyn_prev_ic = 0;
    if (!cached_mesh_meta_set) {
        mesh->set_meta("angara_fx_immutable_geometry", true);
        cached_mesh_meta_set = true;
    }
    uint64_t flags = (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT) << Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT) |
                     (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT) << Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT);
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays, Array(), Dictionary(),
                                  BitField<Mesh::ArrayFormat>(flags));
    mesh->set_custom_aabb(bounds_override.get_type() == Variant::AABB ? AABB(bounds_override) : AABB());
    if (!has_refraction_subset)
        NBNativeGeometryCache::seed_composite(mesh, arrays);
    if (node->get_mesh() != mesh)
        node->set_mesh(mesh);
    if (!node->is_visible())
        node->set_visible(true);
    commit_image();
    attributes_texture->update(attributes_image);
    statistics["surfaces"] = mesh->get_surface_count();
    statistics["vertices"] = buf_vertices.size();
    statistics["attribute_records"] = attribute_count;
    statistics["bounds"] = mesh->get_aabb();
    statistics["attribute_texture_bytes"] = attributes_image->get_data_size();
    statistics["upload_usec"] = elapsed();
}
void NBNativeCompositeRenderer::update_gpu_quad_mode(const Ref<Texture2D> &gpu_tex, int64_t quad_capacity,
                                                     double time, const Variant &bounds_override) {
    auto begin = std::chrono::steady_clock::now();
    auto *node = get_instance();
    statistics = Dictionary();
    statistics["native_execution"] = true;
    statistics["gpu_quad_mode"] = true;
    statistics["attribute_stride"] = 11;
    if (!node || material.is_null() || gpu_tex.is_null()) {
        fail("Configure the native geometry renderer before GPU quad update.");
        return;
    }
    material->set_shader_parameter("simulation_time", time);
    int64_t required = std::max<int64_t>(16, quad_capacity);
    if (gpu_quad_mesh.is_null() || required > gpu_quad_capacity) {
        int64_t next_cap = gpu_quad_capacity ? gpu_quad_capacity * 2 : 16;
        while (next_cap < required)
            next_cap *= 2;
        Geometry g;
        String err = prepare_geometry(quad_arrays, g);
        if (!err.is_empty() || g.vertex_count <= 0 || g.index_count <= 0) {
            fail(err.is_empty() ? String("Invalid unit quad geometry.") : err);
            return;
        }
        const int64_t v_total = next_cap * g.vertex_count;
        const int64_t i_total = next_cap * g.index_count;
        PackedVector3Array vertices, normals;
        PackedFloat32Array tangents, custom0, custom1;
        PackedColorArray colors;
        PackedVector2Array uv, uv2;
        PackedInt32Array indices;
        vertices.resize(v_total);
        normals.resize(v_total);
        tangents.resize(v_total * 4);
        colors.resize(v_total);
        uv.resize(v_total);
        uv2.resize(v_total);
        custom0.resize(v_total * 4);
        custom1.resize(v_total * 4);
        indices.resize(i_total);
        Vector3 *v_out = vertices.ptrw(), *n_out = normals.ptrw();
        float *t_out = tangents.ptrw(), *c0_out = custom0.ptrw(), *c1_out = custom1.ptrw();
        Color *color_out = colors.ptrw();
        Vector2 *uv_out = uv.ptrw(), *uv2_out = uv2.ptrw();
        int32_t *i_out = indices.ptrw();
        for (int64_t q = 0; q < next_cap; ++q) {
            const int64_t vb = q * g.vertex_count;
            const int64_t ib = q * g.index_count;
            for (int64_t k = 0; k < g.vertex_count; ++k) {
                const int64_t dst = vb + k;
                v_out[dst] = g.vertices[k];
                n_out[dst] = g.normals ? g.normals[k] : Vector3(0, 0, 1);
                if (g.tangents) {
                    t_out[dst * 4 + 0] = g.tangents[k * 4 + 0];
                    t_out[dst * 4 + 1] = g.tangents[k * 4 + 1];
                    t_out[dst * 4 + 2] = g.tangents[k * 4 + 2];
                    t_out[dst * 4 + 3] = g.tangents[k * 4 + 3];
                } else {
                    t_out[dst * 4 + 0] = 1.f; t_out[dst * 4 + 1] = 0.f;
                    t_out[dst * 4 + 2] = 0.f; t_out[dst * 4 + 3] = 1.f;
                }
                color_out[dst] = Color(1, 1, 1, 1);
                uv_out[dst] = g.uv ? g.uv[k] : Vector2();
                uv2_out[dst] = g.uv2 ? g.uv2[k] : Vector2();
                c0_out[dst * 4 + 0] = 0.f; c0_out[dst * 4 + 1] = 0.f;
                c0_out[dst * 4 + 2] = 0.f; c0_out[dst * 4 + 3] = 0.f;
                c1_out[dst * 4 + 0] = 0.f; c1_out[dst * 4 + 1] = float(q);
                c1_out[dst * 4 + 2] = 0.f; c1_out[dst * 4 + 3] = 0.f;
            }
            if (g.indexed) {
                for (int64_t k = 0; k < g.index_count; ++k)
                    i_out[ib + k] = int32_t(vb + g.indices[k]);
            } else {
                for (int64_t k = 0; k < g.index_count; ++k)
                    i_out[ib + k] = int32_t(vb + k);
            }
        }
        Array arrays;
        arrays.resize(Mesh::ARRAY_MAX);
        arrays[Mesh::ARRAY_VERTEX] = vertices;
        arrays[Mesh::ARRAY_NORMAL] = normals;
        arrays[Mesh::ARRAY_TANGENT] = tangents;
        arrays[Mesh::ARRAY_COLOR] = colors;
        arrays[Mesh::ARRAY_TEX_UV] = uv;
        arrays[Mesh::ARRAY_TEX_UV2] = uv2;
        arrays[Mesh::ARRAY_CUSTOM0] = custom0;
        arrays[Mesh::ARRAY_CUSTOM1] = custom1;
        arrays[Mesh::ARRAY_INDEX] = indices;
        if (gpu_quad_mesh.is_null())
            gpu_quad_mesh.instantiate();
        gpu_quad_mesh->clear_surfaces();
        uint64_t flags = (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT) << Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT) |
                         (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT) << Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT);
        gpu_quad_mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays, Array(), Dictionary(),
                                               BitField<Mesh::ArrayFormat>(flags));
        gpu_quad_capacity = next_cap;
        node->set_mesh(gpu_quad_mesh);
    }
    if (!gpu_quad_active || bound_gpu_tex != gpu_tex) {
        material->set_shader_parameter("nb_particle_attributes", gpu_tex);
        material->set_shader_parameter("nb_particle_attributes_enabled", true);
        material->set_shader_parameter("nb_particle_attribute_stride", 11);
        material->set_shader_parameter("nb_gpu_quad_active", true);
        material->set_shader_parameter("nb_gpu_quad_stride", 11);
        bound_gpu_tex = gpu_tex;
        gpu_quad_active = true;
        node->set_mesh(gpu_quad_mesh);
    }
    gpu_quad_mesh->set_custom_aabb(bounds_override.get_type() == Variant::AABB ? AABB(bounds_override) : AABB());
    node->set_visible(true);
    statistics["surfaces"] = 1;
    statistics["vertices"] = gpu_quad_capacity * 4;
    statistics["bounds"] = gpu_quad_mesh->get_aabb();
    statistics["upload_usec"] = std::chrono::duration<double, std::micro>(
        std::chrono::steady_clock::now() - begin).count();
}
String NBNativeCompositeRenderer::prepare_shape_pointers(const Array &source, NBShapePointers &g) {
    if (source.size() != Mesh::ARRAY_MAX || source[Mesh::ARRAY_VERTEX].get_type() != Variant::PACKED_VECTOR3_ARRAY)
        return "Missing geometry arrays or transform.";
    g.channels = source.duplicate();
    const Array &channels = g.channels;
    PackedVector3Array vertices = channels[Mesh::ARRAY_VERTEX];
    g.vertices = vertices.ptr();
    g.vertex_count = vertices.size();
    g.normals = channel<PackedVector3Array>(channels[Mesh::ARRAY_NORMAL], g.vertex_count);
    g.tangents = channel<PackedFloat32Array>(channels[Mesh::ARRAY_TANGENT], g.vertex_count * 4);
    g.colors = channel<PackedColorArray>(channels[Mesh::ARRAY_COLOR], g.vertex_count);
    g.uv = channel<PackedVector2Array>(channels[Mesh::ARRAY_TEX_UV], g.vertex_count);
    g.uv2 = channel<PackedVector2Array>(channels[Mesh::ARRAY_TEX_UV2], g.vertex_count);
    g.indexed = channels[Mesh::ARRAY_INDEX].get_type() == Variant::PACKED_INT32_ARRAY;
    g.index_count = g.vertex_count;
    g.indices = nullptr;
    if (g.indexed) {
        PackedInt32Array indices = channels[Mesh::ARRAY_INDEX];
        g.index_count = indices.size();
        g.indices = indices.ptr();
        for (int64_t i = 0; i < g.index_count; ++i)
            if (g.indices[i] < 0 || g.indices[i] >= g.vertex_count) return "Geometry index exceeds vertices.";
    }
    for (int c = 0; c < 4; ++c) {
        g.custom_data[c] = nullptr;
        g.custom_counts[c] = 0;
        const Variant &slot = channels[Mesh::ARRAY_CUSTOM0 + c];
        if (slot.get_type() != Variant::PACKED_FLOAT32_ARRAY) continue;
        PackedFloat32Array values = slot;
        g.custom_data[c] = values.ptr();
        g.custom_counts[c] = values.size();
    }
    return String();
}
bool NBNativeCompositeRenderer::get_cached_quad_shape(NBShapePointers &out) {
    if (!has_cached_quad_shape) {
        if (!prepare_shape_pointers(quad_arrays, cached_quad_shape).is_empty())
            return false;
        has_cached_quad_shape = true;
    }
    out = cached_quad_shape;
    return true;
}
bool NBNativeCompositeRenderer::get_cached_mesh_shape(uint64_t key, const Array &source, NBShapePointers &out) {
    auto it = cached_mesh_shapes.find(key);
    if (it != cached_mesh_shapes.end()) {
        out = it->second;
        return true;
    }
    NBShapePointers shape;
    if (!prepare_shape_pointers(source, shape).is_empty())
        return false;
    cached_mesh_shapes.emplace(key, shape);
    out = std::move(shape);
    return true;
}
namespace {
inline bool write_attr_pod(float *base, size_t float_capacity, int index, const Color &parameters,
                           const Color &source_color, const Color &dynamic1, const Color &dynamic2,
                           const Color &dynamic3, double relative_time, const Transform3D &transform) {
    if (index < 0 || (size_t(index) + 1) * NBNativeCompositeRenderer::ATTRIBUTE_STRIDE * 4 > float_capacity)
        return false;
    float *target = base + size_t(index) * NBNativeCompositeRenderer::ATTRIBUTE_STRIDE * 4;
    auto write_c = [&](int slot, const Color &value) {
        float *p = target + slot * 4;
        p[0] = value.r;
        p[1] = value.g;
        p[2] = value.b;
        p[3] = value.a;
    };
    write_c(0, parameters);
    write_c(1, dynamic1);
    write_c(2, dynamic2);
    write_c(3, dynamic3);
    write_c(4, source_color);
    for (int column = 0; column < 3; column++) {
        Vector3 axis = transform.basis.get_column(column);
        float *p = target + (5 + column) * 4;
        p[0] = float(axis.x);
        p[1] = float(axis.y);
        p[2] = float(axis.z);
        p[3] = 0.f;
    }
    float *p8 = target + 8 * 4;
    p8[0] = float(transform.origin.x);
    p8[1] = float(transform.origin.y);
    p8[2] = float(transform.origin.z);
    p8[3] = 1.f;
    float *p9 = target + 9 * 4;
    p9[0] = float(relative_time);
    p9[1] = 0.f;
    p9[2] = 0.f;
    p9[3] = 0.f;
    return true;
}
} // namespace
void NBNativeCompositeRenderer::build_pod_upload(const std::vector<NBGeometryRecord> &records,
                                                 const std::vector<const NBShapePointers *> &record_shapes,
                                                 uint64_t refractive_slot_mask, NBCompositePodUpload &out) {
    out.ok = true;
    out.error_msg = nullptr;
    out.record_count = int64_t(records.size());
    out.attribute_count = 0;
    out.has_refraction_subset = false;
    out.refr_empty = false;
    out.refr_geom_bytes.clear();
    out.refr_indices.clear();
    if (records.empty()) {
        out.vertices.clear();
        out.normals.clear();
        out.tangents.clear();
        out.colors.clear();
        out.uv.clear();
        out.uv2.clear();
        out.custom0.clear();
        out.custom1.clear();
        out.indices.clear();
        out.attr_floats.clear();
        out.has_refraction_subset = (refractive_slot_mask != 0);
        out.refr_empty = out.has_refraction_subset;
        return;
    }
    int64_t vertex_count = 0, index_count = 0, attribute_count = 0;
    std::vector<int> vertex_offsets(records.size()), index_offsets(records.size()), attribute_offsets(records.size());
    for (size_t i = 0; i < records.size(); ++i) {
        const NBShapePointers *g = record_shapes[i];
        if (!g) {
            out.ok = false;
            out.error_msg = "Missing shape pointers in POD composite.";
            return;
        }
        vertex_offsets[i] = int(vertex_count);
        index_offsets[i] = int(index_count);
        attribute_offsets[i] = int(attribute_count);
        vertex_count += g->vertex_count;
        index_count += g->index_count;
        attribute_count += 1;
        if (vertex_count > 16000000 || index_count > 48000000 || attribute_count > 16000000) {
            out.ok = false;
            out.error_msg = "Geometry packet exceeds native capacity limit.";
            return;
        }
    }
    out.attribute_count = attribute_count;
    out.vertices.resize(size_t(vertex_count));
    out.normals.resize(size_t(vertex_count));
    out.tangents.resize(size_t(vertex_count) * 4);
    out.colors.resize(size_t(vertex_count));
    out.uv.resize(size_t(vertex_count));
    out.uv2.resize(size_t(vertex_count));
    out.custom0.resize(size_t(vertex_count) * 4);
    out.custom1.resize(size_t(vertex_count) * 4);
    out.indices.resize(size_t(index_count));
    out.attr_floats.resize(size_t(attribute_count) * ATTRIBUTE_STRIDE * 4);

    Vector3 *v_out = out.vertices.data();
    Vector3 *n_out = out.normals.data();
    float *t_out = out.tangents.data();
    float *c0_out = out.custom0.data();
    float *c1_out = out.custom1.data();
    Color *color_out = out.colors.data();
    Vector2 *uv_out = out.uv.data();
    Vector2 *uv2_out = out.uv2.data();
    int32_t *i_out = out.indices.data();
    float *attr_ptr = out.attr_floats.data();
    const size_t attr_floats = out.attr_floats.size();

    for (size_t i = 0; i < records.size(); ++i) {
        const NBGeometryRecord &r = records[i];
        const NBShapePointers &g = *record_shapes[i];
        const int vertex_base = vertex_offsets[i];
        const int index_base = index_offsets[i];
        const int attribute_index = attribute_offsets[i];
        write_attr_pod(attr_ptr, attr_floats, attribute_index, r.attributes, r.color,
                       r.dynamic1, r.dynamic2, r.dynamic3, r.relative_time, r.transform);
        const int64_t count_vertices = g.vertex_count;
        if (!g.normals && !g.tangents) {
            const Vector3 c0 = r.transform.basis.get_column(0);
            const Vector3 c1 = r.transform.basis.get_column(1);
            const Vector3 c2 = r.transform.basis.get_column(2);
            const Vector3 cross01 = c0.cross(c1);
            const auto det = cross01.dot(c2);
            const float det_sign = det < 0 ? -1.f : 1.f;
            const Vector3 out_normal =
                std::abs(det) > 1e-20 ? (cross01 * det_sign).normalized() : Vector3(0, 0, 1);
            const Vector3 out_tangent = c0.normalized();
            const Color base_color = r.color;
            for (int index = 0; index < count_vertices; ++index) {
                int dst = vertex_base + index;
                v_out[dst] = r.transform.xform(g.vertices[index]);
                n_out[dst] = out_normal;
                t_out[dst * 4] = out_tangent.x;
                t_out[dst * 4 + 1] = out_tangent.y;
                t_out[dst * 4 + 2] = out_tangent.z;
                t_out[dst * 4 + 3] = det_sign;
                color_out[dst] = r.geometry_colors ? (g.colors ? g.colors[index] : Color(1, 1, 1, 1)) : base_color;
                uv_out[dst] = g.uv ? g.uv[index] : Vector2();
                uv2_out[dst] = g.uv2 ? g.uv2[index] : Vector2();
                c0_out[dst * 4] = r.dynamic.r;
                c0_out[dst * 4 + 1] = r.dynamic.g;
                c0_out[dst * 4 + 2] = r.dynamic.b;
                c0_out[dst * 4 + 3] = r.dynamic.a;
                c1_out[dst * 4] = float(r.context_slot);
                c1_out[dst * 4 + 1] = float(attribute_index);
                c1_out[dst * 4 + 2] = float(index);
                c1_out[dst * 4 + 3] = 0;
            }
        } else {
            const auto determinant = r.transform.basis.determinant();
            const Basis normal_basis =
                std::abs(determinant) > 1e-20 ? particle_rotation(r.transform.basis) : Basis();
            const float det_sign = determinant < 0 ? -1.f : 1.f;
            Vector3 prev_src_normal, prev_out_normal;
            bool has_prev_normal = false;
            Vector3 prev_src_tangent, prev_out_tangent;
            bool has_prev_tangent = false;
            for (int index = 0; index < count_vertices; ++index) {
                int dst = vertex_base + index;
                Color source_color = g.colors ? g.colors[index] : Color(1, 1, 1, 1);
                v_out[dst] = r.transform.xform(g.vertices[index]);
                Vector3 src_normal = g.normals ? g.normals[index] : Vector3(0, 0, 1);
                if (!has_prev_normal || src_normal != prev_src_normal) {
                    prev_src_normal = src_normal;
                    prev_out_normal = normal_basis.xform(src_normal).normalized();
                    has_prev_normal = true;
                }
                n_out[dst] = prev_out_normal;
                Vector3 src_tangent = g.tangents
                                          ? Vector3(g.tangents[index * 4], g.tangents[index * 4 + 1],
                                                    g.tangents[index * 4 + 2])
                                          : Vector3(1, 0, 0);
                if (!has_prev_tangent || src_tangent != prev_src_tangent) {
                    prev_src_tangent = src_tangent;
                    prev_out_tangent = normal_basis.xform(src_tangent);
                    prev_out_tangent.normalize();
                    has_prev_tangent = true;
                }
                t_out[dst * 4] = prev_out_tangent.x;
                t_out[dst * 4 + 1] = prev_out_tangent.y;
                t_out[dst * 4 + 2] = prev_out_tangent.z;
                t_out[dst * 4 + 3] = (g.tangents ? g.tangents[index * 4 + 3] : 1.f) * det_sign;
                color_out[dst] = r.geometry_colors ? source_color : r.color;
                uv_out[dst] = g.uv ? g.uv[index] : Vector2();
                uv2_out[dst] = g.uv2 ? g.uv2[index] : Vector2();
                c0_out[dst * 4] = r.dynamic.r;
                c0_out[dst * 4 + 1] = r.dynamic.g;
                c0_out[dst * 4 + 2] = r.dynamic.b;
                c0_out[dst * 4 + 3] = r.dynamic.a;
                c1_out[dst * 4] = float(r.context_slot);
                c1_out[dst * 4 + 1] = float(attribute_index);
                c1_out[dst * 4 + 2] = float(index);
                c1_out[dst * 4 + 3] = source_tangent_flag(g, index);
            }
        }
        const int icount = int(g.index_count);
        const int32_t *source_indices = g.indices;
        if (g.indexed) {
            for (int index = 0; index < icount; ++index)
                i_out[index_base + index] = vertex_base + source_indices[index];
        } else {
            for (int index = 0; index < icount; ++index)
                i_out[index_base + index] = vertex_base + index;
        }
    }

    if (refractive_slot_mask != 0) {
        int64_t refr_verts = 0, refr_inds = 0;
        for (size_t i = 0; i < records.size(); ++i) {
            int slot = records[i].context_slot;
            if (slot >= 0 && slot < 64 && ((refractive_slot_mask & (uint64_t(1) << slot)) != 0)) {
                const NBShapePointers &g = *record_shapes[i];
                refr_verts += g.vertex_count;
                refr_inds += g.index_count;
            }
        }
        if (refr_verts == 0) {
            out.has_refraction_subset = true;
            out.refr_empty = true;
        } else if (refr_verts < vertex_count) {
            std::vector<Vector3> rv(static_cast<size_t>(refr_verts)), rn(static_cast<size_t>(refr_verts));
            std::vector<float> rt(static_cast<size_t>(refr_verts) * 4), rc0(static_cast<size_t>(refr_verts) * 4), rc1(static_cast<size_t>(refr_verts) * 4);
            std::vector<Color> rcol(static_cast<size_t>(refr_verts));
            std::vector<Vector2> ruv(static_cast<size_t>(refr_verts)), ruv2(static_cast<size_t>(refr_verts));
            out.refr_indices.resize(size_t(refr_inds));
            int vb_r = 0, ib_r = 0;
            for (size_t i = 0; i < records.size(); ++i) {
                int slot = records[i].context_slot;
                if (slot < 0 || slot >= 64 || ((refractive_slot_mask & (uint64_t(1) << slot)) == 0))
                    continue;
                const NBShapePointers &g = *record_shapes[i];
                int src_vb = vertex_offsets[i];
                int src_ib = index_offsets[i];
                int vc = int(g.vertex_count);
                int ic = int(g.index_count);
                std::memcpy(rv.data() + vb_r, v_out + src_vb, size_t(vc) * sizeof(Vector3));
                std::memcpy(rn.data() + vb_r, n_out + src_vb, size_t(vc) * sizeof(Vector3));
                std::memcpy(rt.data() + vb_r * 4, t_out + src_vb * 4, size_t(vc) * 4 * sizeof(float));
                std::memcpy(rcol.data() + vb_r, color_out + src_vb, size_t(vc) * sizeof(Color));
                std::memcpy(ruv.data() + vb_r, uv_out + src_vb, size_t(vc) * sizeof(Vector2));
                std::memcpy(ruv2.data() + vb_r, uv2_out + src_vb, size_t(vc) * sizeof(Vector2));
                std::memcpy(rc0.data() + vb_r * 4, c0_out + src_vb * 4, size_t(vc) * 4 * sizeof(float));
                std::memcpy(rc1.data() + vb_r * 4, c1_out + src_vb * 4, size_t(vc) * 4 * sizeof(float));
                int delta_v = vb_r - src_vb;
                for (int k = 0; k < ic; ++k)
                    out.refr_indices[size_t(ib_r + k)] = i_out[src_ib + k] + delta_v;
                vb_r += vc;
                ib_r += ic;
            }
            if (NBNativeRasterBuffers::quantized_geometry_bytes_raw(
                    refr_verts, rv.data(), rn.data(), rt.data(), rcol.data(), ruv.data(), ruv2.data(),
                    rc0.data(), rc1.data(), out.refr_geom_bytes)) {
                out.has_refraction_subset = true;
                out.refr_empty = false;
            }
        }
    }
    // Worker-side pre-packing of Godot 4.7 RenderingServer dynamic surface buffers (normal/tangent + 52B attributes):
    const int packed_vc = int(out.vertices.size());
    if (packed_vc > 0) {
        out.rs_nt_bytes.resize(size_t(packed_vc) * 8);
        out.rs_attr_bytes.resize(size_t(packed_vc) * 52);
        uint32_t *nt_dst = reinterpret_cast<uint32_t *>(out.rs_nt_bytes.data());
        uint8_t *attr_dst = out.rs_attr_bytes.data();
        auto pack_oct = [](const Vector2 &oct) -> uint32_t {
            const uint32_t x = uint32_t(CLAMP(int32_t(oct.x * 65535.0f), 0, 65535));
            const uint32_t y = uint32_t(CLAMP(int32_t(oct.y * 65535.0f), 0, 65535));
            return x | (y << 16);
        };
        auto to_u8 = [](float v) -> uint8_t {
            return uint8_t(CLAMP(int32_t(v * 255.0f), 0, 255));
        };
        for (int i = 0; i < packed_vc; ++i) {
            const Vector3 &n = n_out[i];
            const float *t = t_out + i * 4;
            nt_dst[i * 2 + 0] = pack_oct(n.octahedron_encode());
            nt_dst[i * 2 + 1] = pack_oct(Vector3(t[0], t[1], t[2]).octahedron_tangent_encode(t[3]));
            uint8_t *a = attr_dst + size_t(i) * 52;
            const Color &c = color_out[i];
            a[0] = to_u8(c.r);
            a[1] = to_u8(c.g);
            a[2] = to_u8(c.b);
            a[3] = to_u8(c.a);
            std::memcpy(a + 4, &uv_out[i], 8);
            std::memcpy(a + 12, &uv2_out[i], 8);
            std::memcpy(a + 20, c0_out + i * 4, 16);
            std::memcpy(a + 36, c1_out + i * 4, 16);
        }
    } else {
        out.rs_nt_bytes.clear();
        out.rs_attr_bytes.clear();
    }
}
void NBNativeCompositeRenderer::commit_pod_upload(const NBCompositePodUpload &upload, double time,
                                                  const Variant &bounds_override) {
    auto begin = std::chrono::steady_clock::now();
    auto *node = get_instance();
    static const String k_particles("particles"), k_surfaces("surfaces"), k_vertices("vertices"),
        k_attr_stride("attribute_stride"), k_native_exec("native_execution"), k_upload_usec("upload_usec"),
        k_attr_records("attribute_records"), k_bounds("bounds"), k_attr_bytes("attribute_texture_bytes"),
        k_geom("geometry"), k_indices("indices");
    statistics[k_particles] = upload.record_count;
    statistics[k_surfaces] = 0;
    statistics[k_vertices] = upload.record_count * 4;
    statistics[k_attr_stride] = ATTRIBUTE_STRIDE;
    statistics[k_native_exec] = true;
    if (!node || material.is_null()) {
        fail("Configure the native geometry renderer before update.");
        return;
    }
    if (!upload.ok) {
        fail(upload.error_msg ? String(upload.error_msg) : String("POD composite build failed."));
        return;
    }
    if (gpu_quad_active) {
        material->set_shader_parameter("nb_particle_attributes", attributes_texture);
        material->set_shader_parameter("nb_particle_attributes_enabled", true);
        material->set_shader_parameter("nb_particle_attribute_stride", ATTRIBUTE_STRIDE);
        material->set_shader_parameter("nb_gpu_quad_active", false);
        bound_gpu_tex.unref();
        gpu_quad_active = false;
    }
    material->set_shader_parameter("simulation_time", time);
    auto elapsed = [&]() {
        return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count();
    };
    if (upload.record_count == 0 || upload.vertices.empty()) {
        if (!dyn_surface_ready)
            node->set_mesh(Ref<Mesh>());
        if (node->is_visible())
            node->set_visible(false);
        has_refraction_subset = (refractive_slot_mask != 0);
        if (has_refraction_subset) {
            refraction_packet = Dictionary();
            refraction_packet["geometry"] = PackedByteArray();
            refraction_packet["indices"] = PackedInt32Array();
        }
        statistics["upload_usec"] = elapsed();
        return;
    }
    const int64_t attribute_count = upload.attribute_count;
    if (attribute_count > capacity) {
        capacity = int(std::max<int64_t>(16, attribute_count * 2));
        int width = std::min(TEXTURE_WIDTH, capacity * ATTRIBUTE_STRIDE);
        int height = (capacity * ATTRIBUTE_STRIDE + width - 1) / width;
        set_attributes_image(Image::create_empty(width, height, false, Image::FORMAT_RGBAF));
        attributes_texture->set_image(attributes_image);
    }
    const size_t attr_bytes_needed = upload.attr_floats.size() * sizeof(float);
    if (attr_bytes_needed > size_t(attributes_bytes.size())) {
        fail("Attribute packet extent mismatch.");
        return;
    }
    if (attr_bytes_needed > 0)
        std::memcpy(attributes_bytes.ptrw(), upload.attr_floats.data(), attr_bytes_needed);

    const int64_t vc = int64_t(upload.vertices.size());
    const int64_t ic = int64_t(upload.indices.size());

    has_refraction_subset = upload.has_refraction_subset;
    if (has_refraction_subset) {
        if (upload.refr_empty) {
            refraction_packet[k_geom] = PackedByteArray();
            refraction_packet[k_indices] = PackedInt32Array();
        } else {
            const int64_t gsz = int64_t(upload.refr_geom_bytes.size());
            if (buf_refr_geom.size() != gsz)
                buf_refr_geom.resize(gsz);
            if (gsz > 0)
                std::memcpy(buf_refr_geom.ptrw(), upload.refr_geom_bytes.data(), size_t(gsz));
            const int64_t isz = int64_t(upload.refr_indices.size());
            if (buf_refr_indices.size() != isz)
                buf_refr_indices.resize(isz);
            if (isz > 0)
                std::memcpy(buf_refr_indices.ptrw(), upload.refr_indices.data(), size_t(isz) * sizeof(int32_t));
            refraction_packet[k_geom] = buf_refr_geom;
            refraction_packet[k_indices] = buf_refr_indices;
        }
    }

    if (draw_mesh.is_null()) {
        draw_mesh.instantiate();
        cached_mesh_meta_set = false;
        dyn_surface_ready = false;
    }
    Ref<ArrayMesh> mesh = draw_mesh;
    if (!cached_mesh_meta_set) {
        mesh->set_meta("angara_fx_immutable_geometry", true);
        cached_mesh_meta_set = true;
    }
    RenderingServer *rs = RenderingServer::get_singleton();
    const bool can_dyn_update =
        rs && dyn_surface_ready && mesh->get_surface_count() > 0 && vc <= dyn_vert_cap && ic <= dyn_idx_cap &&
        upload.rs_nt_bytes.size() == size_t(vc) * 8 && upload.rs_attr_bytes.size() == size_t(vc) * 52;
    if (can_dyn_update) {
        const RID rid = mesh->get_rid();
        const int64_t vb_sz = vc * 12;
        if (dyn_v_bytes.size() != vb_sz)
            dyn_v_bytes.resize(vb_sz);
        std::memcpy(dyn_v_bytes.ptrw(), upload.vertices.data(), size_t(vb_sz));
        rs->mesh_surface_update_vertex_region(rid, 0, 0, dyn_v_bytes);

        const int64_t ntb_sz = vc * 8;
        if (dyn_nt_bytes.size() != ntb_sz)
            dyn_nt_bytes.resize(ntb_sz);
        std::memcpy(dyn_nt_bytes.ptrw(), upload.rs_nt_bytes.data(), size_t(ntb_sz));
        rs->mesh_surface_update_vertex_region(rid, 0, int32_t(dyn_off_n), dyn_nt_bytes);

        const int64_t ab_sz = vc * 52;
        if (dyn_a_bytes.size() != ab_sz)
            dyn_a_bytes.resize(ab_sz);
        std::memcpy(dyn_a_bytes.ptrw(), upload.rs_attr_bytes.data(), size_t(ab_sz));
        rs->mesh_surface_update_attribute_region(rid, 0, 0, dyn_a_bytes);

        const int64_t write_ic = std::max(ic, dyn_prev_ic);
        const int64_t ib_sz = write_ic * int64_t(dyn_i_stride);
        if (dyn_i_bytes.size() != ib_sz)
            dyn_i_bytes.resize(ib_sz);
        if (dyn_i_stride == 2) {
            uint16_t *dst = reinterpret_cast<uint16_t *>(dyn_i_bytes.ptrw());
            const int32_t *src = upload.indices.data();
            for (int64_t k = 0; k < ic; ++k)
                dst[k] = uint16_t(src[k]);
            if (write_ic > ic)
                std::memset(dst + ic, 0, size_t(write_ic - ic) * sizeof(uint16_t));
        } else {
            uint32_t *dst = reinterpret_cast<uint32_t *>(dyn_i_bytes.ptrw());
            std::memcpy(dst, upload.indices.data(), size_t(ic) * sizeof(uint32_t));
            if (write_ic > ic)
                std::memset(dst + ic, 0, size_t(write_ic - ic) * sizeof(uint32_t));
        }
        rs->mesh_surface_update_index_region(rid, 0, 0, dyn_i_bytes);
        dyn_prev_ic = ic;
    } else {
        auto next_cap = [](int64_t n, int64_t min_cap) -> int64_t {
            int64_t c = min_cap;
            while (c < n)
                c <<= 1;
            return c;
        };
        const int64_t cap_v = next_cap(vc, 256);
        int64_t cap_i = next_cap(ic, 384);
        if ((cap_i % 3) != 0)
            cap_i += (3 - (cap_i % 3));
        if (buf_vertices.size() != cap_v) buf_vertices.resize(cap_v);
        if (buf_normals.size() != cap_v) buf_normals.resize(cap_v);
        if (buf_tangents.size() != cap_v * 4) buf_tangents.resize(cap_v * 4);
        if (buf_colors.size() != cap_v) buf_colors.resize(cap_v);
        if (buf_uv.size() != cap_v) buf_uv.resize(cap_v);
        if (buf_uv2.size() != cap_v) buf_uv2.resize(cap_v);
        if (buf_custom0.size() != cap_v * 4) buf_custom0.resize(cap_v * 4);
        if (buf_custom1.size() != cap_v * 4) buf_custom1.resize(cap_v * 4);
        if (buf_indices.size() != cap_i) buf_indices.resize(cap_i);
        std::memcpy(buf_vertices.ptrw(), upload.vertices.data(), size_t(vc) * sizeof(Vector3));
        std::memcpy(buf_normals.ptrw(), upload.normals.data(), size_t(vc) * sizeof(Vector3));
        std::memcpy(buf_tangents.ptrw(), upload.tangents.data(), size_t(vc) * 4 * sizeof(float));
        std::memcpy(buf_colors.ptrw(), upload.colors.data(), size_t(vc) * sizeof(Color));
        std::memcpy(buf_uv.ptrw(), upload.uv.data(), size_t(vc) * sizeof(Vector2));
        std::memcpy(buf_uv2.ptrw(), upload.uv2.data(), size_t(vc) * sizeof(Vector2));
        std::memcpy(buf_custom0.ptrw(), upload.custom0.data(), size_t(vc) * 4 * sizeof(float));
        std::memcpy(buf_custom1.ptrw(), upload.custom1.data(), size_t(vc) * 4 * sizeof(float));
        std::memcpy(buf_indices.ptrw(), upload.indices.data(), size_t(ic) * sizeof(int32_t));
        if (cap_v > vc) {
            std::memset(buf_vertices.ptrw() + vc, 0, size_t(cap_v - vc) * sizeof(Vector3));
            Vector3 *np = buf_normals.ptrw();
            float *tp = buf_tangents.ptrw();
            for (int64_t k = vc; k < cap_v; ++k) {
                np[k] = Vector3(0, 0, 1);
                tp[k * 4 + 0] = 1.f; tp[k * 4 + 1] = 0.f; tp[k * 4 + 2] = 0.f; tp[k * 4 + 3] = 1.f;
            }
            std::memset(buf_colors.ptrw() + vc, 0, size_t(cap_v - vc) * sizeof(Color));
            std::memset(buf_uv.ptrw() + vc, 0, size_t(cap_v - vc) * sizeof(Vector2));
            std::memset(buf_uv2.ptrw() + vc, 0, size_t(cap_v - vc) * sizeof(Vector2));
            std::memset(buf_custom0.ptrw() + vc * 4, 0, size_t(cap_v - vc) * 4 * sizeof(float));
            std::memset(buf_custom1.ptrw() + vc * 4, 0, size_t(cap_v - vc) * 4 * sizeof(float));
        }
        if (cap_i > ic)
            std::memset(buf_indices.ptrw() + ic, 0, size_t(cap_i - ic) * sizeof(int32_t));
        if (cached_arrays.size() != Mesh::ARRAY_MAX)
            cached_arrays.resize(Mesh::ARRAY_MAX);
        Array &arrays = cached_arrays;
        arrays[Mesh::ARRAY_VERTEX] = buf_vertices;
        arrays[Mesh::ARRAY_NORMAL] = buf_normals;
        arrays[Mesh::ARRAY_TANGENT] = buf_tangents;
        arrays[Mesh::ARRAY_COLOR] = buf_colors;
        arrays[Mesh::ARRAY_TEX_UV] = buf_uv;
        arrays[Mesh::ARRAY_TEX_UV2] = buf_uv2;
        arrays[Mesh::ARRAY_CUSTOM0] = buf_custom0;
        arrays[Mesh::ARRAY_CUSTOM1] = buf_custom1;
        arrays[Mesh::ARRAY_INDEX] = buf_indices;
        mesh->clear_surfaces();
        uint64_t flags = (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT) << Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT) |
                         (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT) << Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT) |
                         uint64_t(Mesh::ARRAY_FLAG_USE_DYNAMIC_UPDATE);
        mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays, Array(), Dictionary(),
                                      BitField<Mesh::ArrayFormat>(flags));
        dyn_surface_ready = false;
        if (rs && mesh->get_surface_count() > 0) {
            Dictionary surf = rs->mesh_get_surface(mesh->get_rid(), 0);
            const uint64_t fmt = uint64_t(int64_t(surf.get("format", 0)));
            const BitField<RenderingServer::ArrayFormat> bfmt(fmt);
            const uint32_t vs = rs->mesh_surface_get_format_vertex_stride(bfmt, int32_t(cap_v));
            const uint32_t nts = rs->mesh_surface_get_format_normal_tangent_stride(bfmt, int32_t(cap_v));
            const uint32_t as = rs->mesh_surface_get_format_attribute_stride(bfmt, int32_t(cap_v));
            const uint32_t is = rs->mesh_surface_get_format_index_stride(bfmt, int32_t(cap_v));
            const uint32_t off_n = rs->mesh_surface_get_format_offset(bfmt, int32_t(cap_v), Mesh::ARRAY_NORMAL);
            const uint32_t off_t = rs->mesh_surface_get_format_offset(bfmt, int32_t(cap_v), Mesh::ARRAY_TANGENT);
            const uint32_t off_c = rs->mesh_surface_get_format_offset(bfmt, int32_t(cap_v), Mesh::ARRAY_COLOR);
            const uint32_t off_u = rs->mesh_surface_get_format_offset(bfmt, int32_t(cap_v), Mesh::ARRAY_TEX_UV);
            const uint32_t off_u2 = rs->mesh_surface_get_format_offset(bfmt, int32_t(cap_v), Mesh::ARRAY_TEX_UV2);
            const uint32_t off_c0 = rs->mesh_surface_get_format_offset(bfmt, int32_t(cap_v), Mesh::ARRAY_CUSTOM0);
            const uint32_t off_c1 = rs->mesh_surface_get_format_offset(bfmt, int32_t(cap_v), Mesh::ARRAY_CUSTOM1);
            if (vs == 12 && nts == 8 && as == 52 && (is == 2 || is == 4) &&
                off_t == off_n + 4 && off_c == 0 && off_u == 4 && off_u2 == 12 && off_c0 == 20 && off_c1 == 36) {
                dyn_vert_cap = cap_v;
                dyn_idx_cap = cap_i;
                dyn_prev_ic = ic;
                dyn_off_n = off_n;
                dyn_i_stride = is;
                dyn_surface_ready = true;
            }
        }
    }
    mesh->set_custom_aabb(bounds_override.get_type() == Variant::AABB ? AABB(bounds_override) : AABB());
    if (node->get_mesh() != mesh)
        node->set_mesh(mesh);
    if (!node->is_visible())
        node->set_visible(true);
    commit_image();
    attributes_texture->update(attributes_image);
    statistics[k_surfaces] = mesh->get_surface_count();
    statistics[k_vertices] = vc;
    statistics[k_attr_records] = attribute_count;
    statistics[k_bounds] = mesh->get_aabb();
    statistics[k_attr_bytes] = attributes_image->get_data_size();
    statistics[k_upload_usec] = elapsed();
}
