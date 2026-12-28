#include "ribbon_geometry.h"
#include "renderer_filter.h"
#include "value_evaluator.h"
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/templates/sort_array.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <vector>

namespace godot {
namespace {
// Niagara.Ribbon.MinSegmentLength is evaluated before the meter conversion.
constexpr double MIN_SEGMENT_CM = 1.0;
constexpr double PI = 3.14159265358979323846;
Variant input(const Ref<Resource> &source, const StringName &key, const Variant &fallback) {
    if (source.is_null()) return fallback;
    Ref<Script> script = source->get_script();
    if (script.is_valid() && script->get_path() == "res://addons/angara_fx/document/nb_renderer.gd")
        return NBNativeRendererFilter::input(source, String(key), fallback);
    return source->call("get_input", key, fallback);
}
String enum_name(const Variant &value) {
    if (value.get_type() == Variant::DICTIONARY) {
        Dictionary row = value;
        if (row.get("kind", "") == Variant("reference"))
            return row.get("name", "");
    }
    return String(value);
}
double lerp(double a, double b, double weight) {
    return a + (b - a) * weight;
}
Vector3 to_godot(const Vector3 &p) {
    return Vector3(p.y, p.z, -p.x) * .01f;
}
} // namespace
void NBNativeRibbonGeometry::_bind_methods() {
    ClassDB::bind_static_method("NBNativeRibbonGeometry",D_METHOD("resident_history","view","unique_id_order","tension"),&NBNativeRibbonGeometry::resident_history);
    ClassDB::bind_static_method("NBNativeRibbonGeometry", D_METHOD("settings", "source", "key"), &NBNativeRibbonGeometry::settings);
    ClassDB::bind_static_method("NBNativeRibbonGeometry", D_METHOD("errors", "source"), &NBNativeRibbonGeometry::errors);
    ClassDB::bind_static_method("NBNativeRibbonGeometry", D_METHOD("_acos_fast", "value"),
                                &NBNativeRibbonGeometry::acos_fast);
    ClassDB::bind_static_method("NBNativeRibbonGeometry",
                                D_METHOD("topology", "particles", "unique_id_order", "tension"),
                                &NBNativeRibbonGeometry::topology);
    ClassDB::bind_static_method("NBNativeRibbonGeometry", D_METHOD("update_history", "data", "history"),
                                &NBNativeRibbonGeometry::update_history);
    ClassDB::bind_static_method(
        "NBNativeRibbonGeometry",
        D_METHOD("tessellation", "data", "source", "history", "distance_cm", "advance_history"),
        &NBNativeRibbonGeometry::tessellation);
    ClassDB::bind_static_method("NBNativeRibbonGeometry", D_METHOD("_uv_parameters", "uv", "data"),
                                &NBNativeRibbonGeometry::uv_parameters);
    ClassDB::bind_static_method("NBNativeRibbonGeometry", D_METHOD("_uv_vector", "value", "fallback"),
                                &NBNativeRibbonGeometry::uv_vector);
    ClassDB::bind_static_method(
        "NBNativeRibbonGeometry",
        D_METHOD("build", "particles", "source", "space", "camera", "history", "advance_history"),
        &NBNativeRibbonGeometry::build);
}
double NBNativeRibbonGeometry::acos_fast(double value) {
    double absolute = std::abs(value),
           result = (-.156583 * absolute + PI * .5) * std::sqrt(std::max(0., 1. - absolute));
    return value >= 0. ? result : PI - result;
}
namespace {
struct RibbonPoint {
    Dictionary particle;
    Vector3 position;
    int64_t id = 0;
    double age = 0.;
    double link_order = 0.;
    bool has_link = false;
    size_t orig_idx = 0;
};
struct RibbonOrder {
    bool unique = true;
    bool operator()(const RibbonPoint &a, const RibbonPoint &b) const {
        if (a.has_link != b.has_link)
            return a.has_link;
        if (a.has_link && b.has_link && a.link_order != b.link_order)
            return a.link_order > b.link_order;
        if (unique) {
            if (a.id != b.id)
                return a.id > b.id;
            if (a.age != b.age)
                return a.age < b.age;
        } else {
            if (a.age != b.age)
                return a.age < b.age;
            if (a.id != b.id)
                return a.id > b.id;
        }
        return a.orig_idx < b.orig_idx;
    }
};
Dictionary topology_rows(std::vector<RibbonPoint> sorted,bool unique_id_order,double tension) {
    tension=std::min(tension,.99);
    SortArray<RibbonPoint,RibbonOrder> sorter;sorter.compare.unique=unique_id_order;
    if(!sorted.empty()) sorter.sort(sorted.data(),sorted.size());
    Dictionary result;
    Array points;
    PackedVector3Array tangents;
    PackedFloat32Array distances;
    result["points"] = points;
    result["tangents"] = tangents;
    result["distances"] = distances;
    double total = 0, weighted_length = 0, weighted_angle = 0, stat_length = 0;
    auto finish = [&]() {
        result["tangents"] = tangents;
        result["distances"] = distances;
        result["length"] = total;
        result["weighted_length"] = weighted_length;
        result["weighted_angle"] = weighted_angle;
        result["stat_length"] = stat_length;
        return result;
    };
    if (sorted.size() < 2)
        return finish();
    Vector3 first = sorted[0].position, previous_vector;
    double previous_length = 0;
    int current = 1;
    while (current < int(sorted.size())) {
        previous_vector = Vector3(sorted[current].position) - first;
        previous_length = previous_vector.length();
        if (previous_length > MIN_SEGMENT_CM)
            break;
        previous_length = 0.;
        ++current;
    }
    if (previous_length <= 0.)
        return finish();
    previous_vector /= previous_length;
    points.append(sorted[0].particle);
    tangents.append(previous_vector);
    distances.append(0);
    for (int next = current + 1; next < int(sorted.size()); ++next) {
        Vector3 next_vector = Vector3(sorted[next].position) - Vector3(sorted[current].position);
        double next_length = next_vector.length();
        if (next_length <= MIN_SEGMENT_CM && next != int(sorted.size()) - 1)
            continue;
        next_vector /= std::max(MIN_SEGMENT_CM, next_length);
        total += previous_length;
        points.append(sorted[current].particle);
        tangents.append((previous_vector + next_vector).normalized() * (1. - tension));
        distances.append(total);
        stat_length += next_length;
        weighted_length += next_length * next_length;
        weighted_angle += next_length * NBNativeRibbonGeometry::acos_fast(previous_vector.dot(next_vector));
        current = next;
        previous_vector = next_vector;
        previous_length = next_length;
    }
    if (previous_length > 0.) {
        total += previous_length;
        points.append(sorted[current].particle);
        tangents.append(previous_vector);
        distances.append(total);
    }
    if (points.size() > 2) {
        Vector3 first_tangent = tangents[0], second = tangents[1];
        tangents.set(0, 2. * first_tangent.dot(second) * first_tangent - second);
        Vector3 last = tangents[tangents.size() - 1], penultimate = tangents[tangents.size() - 2];
        tangents.set(tangents.size() - 1, 2. * last.dot(penultimate) * last - penultimate);
    }
    return finish();
}
Dictionary topology_with_link(const Array &particles, bool unique_id_order, double tension, const String &link_attr) {
    std::vector<RibbonPoint> rows;
    rows.reserve(particles.size());
    for (int64_t i = 0; i < particles.size(); ++i) {
        Dictionary p = particles[i];
        double lo = 0.;
        bool has_lo = false;
        // Niagara binds an explicit order before falling back to UniqueID or age.
        if (!link_attr.is_empty()) {
            Dictionary attrs = p.get("attributes", Dictionary());
            Variant lv = attrs.has(link_attr) ? attrs[link_attr] : p.get("ribbon_link_order", Variant());
            if (lv.get_type() == Variant::FLOAT || lv.get_type() == Variant::INT) {
                // UE RibbonLinkOrderSort: float ascending, integer descending.
                lo = lv.get_type() == Variant::FLOAT ? -double(lv) : double(lv);
                has_lo = std::isfinite(lo);
            }
        }
        rows.push_back({p, p["position"], int64_t(p.get("id", 0)), double(p.get("normalized_age", 0.)), lo, has_lo,
                        size_t(i)});
    }
    return topology_rows(std::move(rows), unique_id_order, tension);
}
} // namespace
Dictionary NBNativeRibbonGeometry::topology(const Array &particles,bool unique_id_order,double tension) {
    return topology_with_link(particles, unique_id_order, tension, String());
}
Dictionary NBNativeRibbonGeometry::resident_history(const Ref<NBNativeParticleView> &view,bool unique_id_order,double tension) {
    std::vector<RibbonPoint> rows;
    if(view.is_valid() && view->get_errors().is_empty()) {
        rows.reserve(view->get_count());int64_t position=view->field_handle("position"),id=view->field_handle("id"),age=view->field_handle("normalized_age");
        for(int64_t i=0;i<view->get_count();++i) rows.push_back({Dictionary(),view->read(position,i),int64_t(view->read(id,i)),double(view->read(age,i)),0.,false,size_t(i)});
    }
    Dictionary result=topology_rows(std::move(rows),unique_id_order,tension);
    result.erase("points");return result;
}
void NBNativeRibbonGeometry::update_history(const Dictionary &data, Dictionary history) {
    double length = data.get("stat_length", 0.);
    if (length > 0.) {
        double angle = double(data["weighted_angle"]) / std::max(1., length);
        double curvature = double(data["weighted_length"]) / std::max(1., length) /
                           std::max(1e-8, std::abs(std::sin(angle)));
        double old = history.get("length", 0.), blend = old / (length + old);
        history["angle"] = lerp(angle, std::max(double(history.get("angle", 0.)), angle), blend);
        history["curvature"] =
            lerp(curvature, std::max(double(history.get("curvature", 0.)), curvature), blend);
        for (const char *key : {"twist_angle", "twist_curvature"}) {
            double average = double(data.get(key, 0.));
            history[key] = lerp(average, std::max(double(history.get(key, 0.)), average), blend);
        }
        history["length"] = length;
    } else {
        history["angle"] = 0.;
        history["curvature"] = 0.;
        history["length"] = 0.;
        history["twist_angle"] = 0.;
        history["twist_curvature"] = 0.;
    }
}
int NBNativeRibbonGeometry::tessellation(const Dictionary &data, const Ref<Resource> &source,
                                         Dictionary history, double distance_cm, bool advance_history) {
    if (advance_history)
        update_history(data, history);
    String mode = enum_name(input(source, "TessellationMode", "Automatic"));
    if (mode == "Disabled")
        return 1;
    int maximum = 16;
    double minimum_angle = 15. * PI / 180., screen_percentage = .002;
    if (mode == "Custom") {
        maximum = std::clamp(int(int64_t(input(source, "TessellationFactor", 16))), 1, 16);
        if (bool(input(source, "bUseConstantFactor", false)))
            return maximum;
        double angle = input(source, "TessellationAngle", 15.);
        minimum_angle = (angle > 0. && angle < 1. ? 1. : angle) * PI / 180.;
        if (!bool(input(source, "bScreenSpaceTessellation", true)))
            screen_percentage = 0.;
    }
    double curvature = history.get("curvature", 0.);
    double angle = history.get("angle", 0.);
    if (curvature <= 1e-8 && double(data.get("stat_length", 0.)) > 0.) {
        double length = double(data.get("stat_length", 0.));
        angle = double(data.get("weighted_angle", 0.)) / std::max(1., length);
        curvature = double(data.get("weighted_length", 0.)) / std::max(1., length) /
                    std::max(1e-8, std::abs(std::sin(angle)));
    }
    if (curvature <= 1e-8)
        return 1;
    // The simulation prepass can cache centerline statistics before twist and
    // width are bound. Smoothing can only raise the current frame's demand.
    const double twist_angle = std::max(double(history.get("twist_angle", 0.)), double(data.get("twist_angle", 0.)));
    const double twist_curvature =
        std::max(double(history.get("twist_curvature", 0.)), double(data.get("twist_curvature", 0.)));
    double minimum = minimum_angle == 0. ? maximum : std::max(1., std::max(angle, twist_angle) / std::max(1e-8, minimum_angle));
    double displacement = std::max(.5, screen_percentage * distance_cm);
    double factor = angle / std::max(.002, acos_fast(curvature / (curvature + displacement)));
    if (twist_angle > 0. && twist_curvature > 0.)
        factor = std::max(factor, twist_angle / std::max(.002, acos_fast(twist_curvature / (twist_curvature + displacement))));
    return std::clamp(int(std::floor(factor + .5)), std::min(maximum, int(std::floor(minimum + .5))),
                      maximum);
}
Vector2 NBNativeRibbonGeometry::uv_vector(const Variant &value, const Vector2 &fallback) {
    if (value.get_type() == Variant::DICTIONARY) {
        Dictionary v = value;
        return Vector2(double(v.get("x", fallback.x)), double(v.get("y", fallback.y)));
    }
    if (value.get_type() == Variant::VECTOR2)
        return value;
    if (value.get_type() == Variant::ARRAY && Array(value).size() >= 2) {
        Array v = value;
        return Vector2(double(v[0]), double(v[1]));
    }
    if (value.get_type() == Variant::INT || value.get_type() == Variant::FLOAT)
        return Vector2(1, 1) * double(value);
    return fallback;
}
Vector3 NBNativeRibbonGeometry::uv_parameters(const Dictionary &uv, const Dictionary &data) {
    Array points = data["points"];
    PackedFloat32Array distances = data["distances"];
    if (points.size() < 2)
        return Vector3();
    double leading = 0, trailing = 0;
    auto age = [&](int n) { return double(Dictionary(points[n])["normalized_age"]); };
    if (uv.get("leadingEdgeMode", "Locked") == Variant("SmoothTransition")) {
        double interval = age(1) - age(0);
        if (interval > 0)
            leading = std::max(0., interval - age(0)) / interval;
    }
    if (uv.get("trailingEdgeMode", "Locked") == Variant("SmoothTransition")) {
        double interval = age(points.size() - 1) - age(points.size() - 2);
        if (interval > 0)
            trailing = std::max(0., interval - (1. - age(points.size() - 1))) / interval;
    }
    String mode = uv.get("distributionMode", "ScaledUsingRibbonSegmentLength");
    double length = data["length"], leading_length = distances[1] * leading;
    double trailing_length = (distances[distances.size() - 1] - distances[distances.size() - 2]) * trailing;
    double scale, offset, distribution = 1. / length;
    if (mode == "ScaledUniformly") {
        double segments = points.size() - 1.;
        if (segments - leading - trailing == 0)
            return Vector3(INFINITY, INFINITY, INFINITY);
        scale = segments / (segments - leading - trailing);
        offset = -leading / segments * scale;
        distribution = 1. / segments;
    } else if (mode == "TiledOverRibbonLength" || mode == "TiledFromStartOverRibbonLength") {
        double tile = std::max(double(uv.get("tilingLength", 100.)), 0.001);
        scale = length / tile;
        offset = (mode == "TiledFromStartOverRibbonLength") ? 0.0 : (-leading_length / tile);
    } else {
        if (length - leading_length - trailing_length == 0)
            return Vector3(INFINITY, INFINITY, INFINITY);
        scale = length / (length - leading_length - trailing_length);
        offset = -leading_length / length * scale;
    }
    Vector2 authored_scale = uv_vector(uv.get("scale", Dictionary()), Vector2(1, 1)),
            authored_offset = uv_vector(uv.get("offset", Dictionary()), Vector2());
    return Vector3(scale * authored_scale.x, offset * authored_scale.x + authored_offset.x, distribution);
}
namespace {
struct RibbonSample {
    Vector3 position;
    Vector3 facing;
    bool has_facing = false;
    double age = 0, width = 1, twist = 0, material_random = 0;
    Color color;
    std::array<Color, 4> dynamic;
};
Vector3 uv_parameters_from_samples(const Dictionary &uv, const std::vector<RibbonSample> &samples,
                                   const PackedFloat32Array &distances, double length) {
    if (samples.size() < 2)
        return Vector3();
    double leading = 0, trailing = 0;
    auto age = [&](size_t n) { return samples[n].age; };
    if (uv.get("leadingEdgeMode", "Locked") == Variant("SmoothTransition")) {
        double interval = age(1) - age(0);
        if (interval > 0)
            leading = std::max(0., interval - age(0)) / interval;
    }
    if (uv.get("trailingEdgeMode", "Locked") == Variant("SmoothTransition")) {
        double interval = age(samples.size() - 1) - age(samples.size() - 2);
        if (interval > 0)
            trailing = std::max(0., interval - (1. - age(samples.size() - 1))) / interval;
    }
    String mode = uv.get("distributionMode", "ScaledUsingRibbonSegmentLength");
    double leading_length = distances[1] * leading;
    double trailing_length = (distances[distances.size() - 1] - distances[distances.size() - 2]) * trailing;
    double scale, offset, distribution = 1. / length;
    if (mode == "ScaledUniformly") {
        double segments = double(samples.size()) - 1.;
        if (segments - leading - trailing == 0)
            return Vector3(INFINITY, INFINITY, INFINITY);
        scale = segments / (segments - leading - trailing);
        offset = -leading / segments * scale;
        distribution = 1. / segments;
    } else if (mode == "TiledOverRibbonLength" || mode == "TiledFromStartOverRibbonLength") {
        double tile = std::max(double(uv.get("tilingLength", 100.)), 0.001);
        scale = length / tile;
        offset = (mode == "TiledFromStartOverRibbonLength") ? 0.0 : (-leading_length / tile);
    } else {
        if (length - leading_length - trailing_length == 0)
            return Vector3(INFINITY, INFINITY, INFINITY);
        scale = length / (length - leading_length - trailing_length);
        offset = -leading_length / length * scale;
    }
    Vector2 authored_scale = NBNativeRibbonGeometry::uv_vector(uv.get("scale", Dictionary()), Vector2(1, 1)),
            authored_offset = NBNativeRibbonGeometry::uv_vector(uv.get("offset", Dictionary()), Vector2());
    return Vector3(scale * authored_scale.x, offset * authored_scale.x + authored_offset.x, distribution);
}
Dictionary build_from_samples(const std::vector<RibbonSample> &samples,
                              const PackedVector3Array &curve_tangents,
                              const PackedFloat32Array &distances,
                              const Dictionary &topo_data,
                              const Ref<Resource> &source, const Transform3D &space,
                              Camera3D *camera, Dictionary history, bool advance_history) {
    const int64_t point_count = int64_t(samples.size());
    Dictionary result;
    result["arrays"] = Array();
    result["points"] = point_count;
    result["segments"] = std::max(int(point_count) - 1, 0);
    result["subdivisions"] = 1;
    if (point_count < 2)
        return result;
    double total_length = topo_data["length"];
    std::array<Dictionary, 2> uv{NBNativeRibbonGeometry::settings(source, "UV0Settings"),
                                 NBNativeRibbonGeometry::settings(source, "UV1Settings")};
    std::array<Vector3, 2> uv_params{uv_parameters_from_samples(uv[0], samples, distances, total_length),
                                     uv_parameters_from_samples(uv[1], samples, distances, total_length)};
    std::array<Vector2, 2> uv_scale, uv_offset;
    std::array<bool, 2> uniform_distribution;
    for (int c = 0; c < 2; ++c) {
        uv_scale[c] = NBNativeRibbonGeometry::uv_vector(uv[c].get("scale", Dictionary()), Vector2(1, 1));
        uv_offset[c] = NBNativeRibbonGeometry::uv_vector(uv[c].get("offset", Dictionary()), Vector2());
        uniform_distribution[c] = uv[c].get("distributionMode", "") == Variant("ScaledUniformly");
    }
    AABB bounds(space.xform(to_godot(samples[0].position)), Vector3());
    for (int64_t n = 1; n < point_count; ++n)
        bounds.expand_to(space.xform(to_godot(samples[size_t(n)].position)));
    Vector3 camera_position = camera ? camera->get_global_position() : Vector3();
    double distance = 0;
    if (camera) {
        Vector3 closest = camera_position.clamp(bounds.position, bounds.get_end());
        distance = camera_position.distance_to(closest) * 100.;
    }
    Dictionary tessellation_data = topo_data.duplicate();
    double twist_sum = 0., width_sum = 0.;
    for (size_t i = 2; i < samples.size(); ++i) {
        double segment = distances[i] - distances[i - 1];
        twist_sum += segment * std::abs(samples[i].twist - samples[i - 1].twist);
        width_sum += segment * samples[i - 1].width;
    }
    double length_weight = std::max(1., double(topo_data.get("stat_length", 0.)));
    tessellation_data["twist_angle"] = twist_sum / length_weight;
    tessellation_data["twist_curvature"] = width_sum / length_weight;
    int subdivisions = NBNativeRibbonGeometry::tessellation(tessellation_data, source, history, distance, advance_history);
    result["subdivisions"] = subdivisions;
    String shape = enum_name(input(source, "Shape", "Plane"));
    const bool is_tube = shape == "Tube";
    const bool is_multiplane = shape == "MultiPlane";
    const bool shaped = is_tube || is_multiplane;
    const bool accurate = is_multiplane && bool(input(source, "bEnableAccurateGeometry", false));
    int width_segments = input(source, "WidthSegmentationCount", 1);
    if (width_segments < 1 || width_segments > 16)
        return result;
    int tube_subdivs = std::clamp<int>(int(input(source, "TubeSubdivisions", 6)), 3, 16);
    const int front_planes = is_multiplane ? std::clamp<int>(int(input(source, "MultiPlaneCount", 2)), 2, 8) : 1;
    const int plane_count = accurate ? 2 * front_planes : front_planes;
    int ring_segments = is_tube ? tube_subdivs : width_segments;
    int verts_per_plane = ring_segments + 1;
    int verts_per_slice = verts_per_plane * plane_count;
    int64_t slices = (point_count - 1) * subdivisions + 1, vertex_count = slices * verts_per_slice;
    if (vertex_count > INT32_MAX / 16)
        return result;
    PackedVector3Array vertices, normals;
    PackedFloat32Array tangents, relative_times, material_randoms;
    PackedColorArray colors;
    std::array<PackedVector2Array, 2> texcoords;
    std::array<PackedFloat32Array, 4> custom;
    vertices.resize(vertex_count);
    normals.resize(vertex_count);
    tangents.resize(vertex_count * 4);
    colors.resize(vertex_count);
    relative_times.resize(vertex_count);
    material_randoms.resize(vertex_count);
    float *out_random = material_randoms.ptrw();
    std::array<Vector2 *, 2> out_uv;
    std::array<float *, 4> out_custom;
    for (int c = 0; c < 2; ++c) {
        texcoords[c].resize(vertex_count);
        out_uv[c] = texcoords[c].ptrw();
    }
    for (int c = 0; c < 4; ++c) {
        custom[c].resize(vertex_count * 4);
        out_custom[c] = custom[c].ptrw();
    }
    Vector3 *out_vertices = vertices.ptrw(), *out_normals = normals.ptrw();
    float *out_tangents = tangents.ptrw(), *out_time = relative_times.ptrw();
    Color *out_color = colors.ptrw();
    Basis direction_basis(space.basis.get_column(0).normalized(), space.basis.get_column(1).normalized(),
                          space.basis.get_column(2).normalized());
    bool geometry_normals = input(source, "bUseGeometryNormals", false);
    String facing_mode = enum_name(input(source, "FacingMode", "Screen"));
    for (int slice = 0; slice < slices; ++slice) {
        int segment = std::min(slice / subdivisions, int(point_count) - 2);
        double alpha = double(slice - segment * subdivisions) / subdivisions, a2 = alpha * alpha,
               a3 = a2 * alpha;
        const RibbonSample &left = samples[segment], &right = samples[segment + 1];
        double length = distances[segment + 1] - distances[segment];
        Vector3 t0 = curve_tangents[segment], t1 = curve_tangents[segment + 1];
        Vector3 center = (2 * a3 - 3 * a2 + 1) * left.position + (a3 - 2 * a2 + alpha) * t0 * length +
                         (-2 * a3 + 3 * a2) * right.position + (a3 - a2) * t1 * length;
        center = space.xform(to_godot(center));
        Vector3 direction = direction_basis.xform(to_godot(t0.lerp(t1, alpha))).normalized();
        const Vector3 view = camera ? (camera_position - center).normalized() : Vector3(0, 0, 1);
        Vector3 facing = view;
        bool authored_facing_valid = false;
        if (facing_mode != "Screen" && left.has_facing && right.has_facing) {
            const Vector3 authored = left.facing.lerp(right.facing, alpha);
            const Vector3 candidate = direction_basis.xform(Vector3(authored.y, authored.z, -authored.x));
            // Shaped sections retain a zero facing. Planes keep their camera fallback.
            if (shaped || (authored.length_squared() > 1e-8 && candidate.length_squared() > 1e-8)) {
                facing = candidate.normalized();
                authored_facing_valid = true;
            }
        }
        Vector3 side = direction.cross(facing).normalized();
        if (facing_mode == "CustomSideVector" && (shaped || authored_facing_valid)) {
            Vector3 custom_side = -facing;
            facing = side;
            side = custom_side;
        }
        if (!shaped && side.is_zero_approx() && !direction.is_zero_approx()) {
            Vector3 fallback_axis = std::abs(direction.y) < 0.9 ? Vector3(0, 1, 0) : Vector3(1, 0, 0);
            side = direction.cross(fallback_axis).normalized();
        }
        const double twist_rad = lerp(left.twist, right.twist, alpha);
        Vector3 normal, up;
        if (shaped) {
            // The vertex factory twists in the right/facing frame. An oblique
            // facing can change the projected width, so preserve these lengths.
            if (twist_rad != 0.0) {
                const auto c = static_cast<real_t>(std::cos(twist_rad));
                const auto s = static_cast<real_t>(std::sin(twist_rad));
                side = side * c + facing * s;
            }
            // The Unreal -> Godot axis conversion reverses the cross product.
            up = side.cross(direction);
        } else {
            normal = (geometry_normals ? -direction.cross(side) : facing).normalized();
            if (facing_mode != "Screen" && normal.is_zero_approx())
                normal = Vector3(0, 1, 0); // Source safe-normalization fallback is world +Z.
            if (std::abs(twist_rad) > 1e-6 && !direction.is_zero_approx()) {
                Basis twist_rot(direction, twist_rad);
                side = twist_rot.xform(side).normalized();
                normal = twist_rot.xform(normal).normalized();
            }
        }
        double width = lerp(left.width, right.width, alpha) * .01;
        Color color = left.color.lerp(right.color, alpha);
        std::array<Color, 4> dynamic;
        for (int c = 0; c < 4; ++c)
            dynamic[c] = left.dynamic[c].lerp(right.dynamic[c], alpha);
        double along = lerp(distances[segment], distances[segment + 1], alpha);
        for (int plane = 0; plane < plane_count; ++plane) {
            Vector3 p_side = side, p_normal = normal;
            if (is_multiplane) {
                const double angle = PI * (plane % front_planes) / front_planes;
                const auto c = static_cast<real_t>(std::cos(angle));
                const auto s = static_cast<real_t>(std::sin(angle));
                p_side = side * c + up * s;
                p_normal = (up * c - side * s).normalized();
                if (plane >= front_planes)
                    p_normal = -p_normal;
                if (p_normal.is_zero_approx())
                    p_normal = Vector3(0, 1, 0);
                if (!accurate && p_normal.dot(view) < 0)
                    p_normal = -p_normal;
            }
            for (int across = 0; across <= ring_segments; ++across) {
                double v = double(across) / double(ring_segments);
                int index = slice * verts_per_slice + plane * verts_per_plane + across;
                if (is_tube) {
                    // A tube starts at (-1, 0) and rotates clockwise as V increases.
                    const double theta = v * (2.0 * PI);
                    const auto c = static_cast<real_t>(std::cos(theta));
                    const auto s = static_cast<real_t>(std::sin(theta));
                    const Vector3 radial = up * s - side * c;
                    out_vertices[index] = center + radial * (0.5 * width);
                    out_normals[index] = radial.is_zero_approx() ? Vector3(0, 1, 0) : radial.normalized();
                } else {
                    out_vertices[index] = center + p_side * (v - .5) * width;
                    out_normals[index] = p_normal;
                }
                out_tangents[index * 4] = direction.x;
                out_tangents[index * 4 + 1] = direction.y;
                out_tangents[index * 4 + 2] = direction.z;
                out_tangents[index * 4 + 3] = -1.f;
                out_color[index] = color;
                out_time[index] = lerp(left.age, right.age, alpha);
                // NiagaraRibbonVertexFactory interpolates ParticleRandom at the same
                // parametric position as color, including generated subdivisions.
                out_random[index] = lerp(left.material_random, right.material_random, alpha);
                for (int c = 0; c < 4; ++c) {
                    out_custom[c][index * 4] = dynamic[c].r;
                    out_custom[c][index * 4 + 1] = dynamic[c].g;
                    out_custom[c][index * 4 + 2] = dynamic[c].b;
                    out_custom[c][index * 4 + 3] = dynamic[c].a;
                }
                for (int c = 0; c < 2; ++c) {
                    double u = uniform_distribution[c] ? segment + alpha : along;
                    out_uv[c][index] = Vector2(u * uv_params[c].z * uv_params[c].x + uv_params[c].y,
                                               v * uv_scale[c].y + uv_offset[c].y);
                }
            }
        }
    }
    bool reverse = false;
    if (camera) {
        Vector3 forward = -camera->get_global_basis().get_column(2);
        double start = forward.dot(to_godot(samples.front().position) - camera_position),
               end = forward.dot(to_godot(samples.back().position) - camera_position);
        bool back_to_front = enum_name(input(source, "DrawDirection", "FrontToBack")) == "BackToFront";
        reverse = (start >= end && back_to_front) || (start < end && !back_to_front);
    }
    PackedInt32Array indices;
    indices.resize((point_count - 1) * subdivisions * plane_count * ring_segments * 6);
    int32_t *out_indices = indices.ptrw();
    // Niagara switches the diagonal halfway through the ordered slice edges.
    // The choice affects the actual surface when consecutive slices twist.
    const int first_half = (plane_count * ring_segments + 1) / 2;
    int at = 0;
    for (int order = 0; order < point_count - 1; ++order) {
        int segment = reverse ? int(point_count) - 2 - order : order;
        for (int sub = 0; sub < subdivisions; ++sub) {
            int slice_base = (segment * subdivisions + sub) * verts_per_slice;
            for (int face = 0; face < plane_count; ++face) {
                // Vertices store the reverse planes last. Indices pair each
                // accurate front with its reverse before advancing to the next.
                const int plane = accurate ? face / 2 + (face % 2) * front_planes : face;
                int base = slice_base + plane * verts_per_plane;
                for (int across = 0; across < ring_segments; ++across) {
                    int a = base + across, b = a + 1, c = a + verts_per_slice, d = c + 1;
                    if (plane >= front_planes) {
                        std::swap(a, b);
                        std::swap(c, d);
                    }
                    if (face * ring_segments + across < first_half) {
                        for (int index : {a, c, b, b, c, d})
                            out_indices[at++] = index;
                    } else {
                        for (int index : {a, d, b, a, c, d})
                            out_indices[at++] = index;
                    }
                }
            }
        }
    }
    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = vertices;
    arrays[Mesh::ARRAY_NORMAL] = normals;
    arrays[Mesh::ARRAY_TANGENT] = tangents;
    arrays[Mesh::ARRAY_COLOR] = colors;
    arrays[Mesh::ARRAY_TEX_UV] = texcoords[0];
    arrays[Mesh::ARRAY_TEX_UV2] = texcoords[1];
    for (int c = 0; c < 4; ++c)
        arrays[Mesh::ARRAY_CUSTOM0 + c] = custom[c];
    arrays[Mesh::ARRAY_INDEX] = indices;
    result["arrays"] = arrays;
    result["relative_times"] = relative_times;
    result["material_randoms"] = material_randoms;
    return result;
}
} // namespace
namespace {
Dictionary merge_ribbon_mesh_results(const std::vector<Dictionary> &parts) {
    Dictionary out;
    out["arrays"] = Array();
    out["points"] = int64_t(0);
    out["segments"] = int64_t(0);
    out["subdivisions"] = int64_t(1);
    if (parts.empty())
        return out;
    if (parts.size() == 1)
        return parts[0];
    PackedVector3Array verts, norms;
    PackedFloat32Array tangs, c0, c1, c2, c3, times, randoms;
    PackedVector2Array uv0, uv1;
    PackedColorArray cols;
    PackedInt32Array indices;
    int64_t total_points = 0, total_segments = 0, max_sub = 1;
    bool has_uv1 = false, has_c0 = false, has_c1 = false, has_c2 = false, has_c3 = false;
    for (const Dictionary &part : parts) {
        Array arr = part.get("arrays", Array());
        if (arr.size() < Mesh::ARRAY_MAX)
            continue;
        PackedVector3Array pv = arr[Mesh::ARRAY_VERTEX];
        if (pv.is_empty())
            continue;
        const int32_t vbase = int32_t(verts.size());
        verts.append_array(pv);
        times.append_array(part.get("relative_times", PackedFloat32Array()));
        randoms.append_array(part.get("material_randoms", PackedFloat32Array()));
        PackedVector3Array pn = arr[Mesh::ARRAY_NORMAL];
        if (!pn.is_empty()) norms.append_array(pn);
        PackedFloat32Array pt = arr[Mesh::ARRAY_TANGENT];
        if (!pt.is_empty()) tangs.append_array(pt);
        PackedVector2Array pu0 = arr[Mesh::ARRAY_TEX_UV];
        if (!pu0.is_empty()) uv0.append_array(pu0);
        if (arr[Mesh::ARRAY_TEX_UV2].get_type() == Variant::PACKED_VECTOR2_ARRAY) {
            PackedVector2Array pu1 = arr[Mesh::ARRAY_TEX_UV2];
            if (!pu1.is_empty()) { has_uv1 = true; uv1.append_array(pu1); }
        }
        PackedColorArray pc = arr[Mesh::ARRAY_COLOR];
        if (!pc.is_empty()) cols.append_array(pc);
        if (arr[Mesh::ARRAY_CUSTOM0].get_type() == Variant::PACKED_FLOAT32_ARRAY) {
            PackedFloat32Array p = arr[Mesh::ARRAY_CUSTOM0];
            if (!p.is_empty()) { has_c0 = true; c0.append_array(p); }
        }
        if (arr[Mesh::ARRAY_CUSTOM1].get_type() == Variant::PACKED_FLOAT32_ARRAY) {
            PackedFloat32Array p = arr[Mesh::ARRAY_CUSTOM1];
            if (!p.is_empty()) { has_c1 = true; c1.append_array(p); }
        }
        if (arr[Mesh::ARRAY_CUSTOM2].get_type() == Variant::PACKED_FLOAT32_ARRAY) {
            PackedFloat32Array p = arr[Mesh::ARRAY_CUSTOM2];
            if (!p.is_empty()) { has_c2 = true; c2.append_array(p); }
        }
        if (arr[Mesh::ARRAY_CUSTOM3].get_type() == Variant::PACKED_FLOAT32_ARRAY) {
            PackedFloat32Array p = arr[Mesh::ARRAY_CUSTOM3];
            if (!p.is_empty()) { has_c3 = true; c3.append_array(p); }
        }
        PackedInt32Array pi = arr[Mesh::ARRAY_INDEX];
        const int64_t idx_start = indices.size();
        indices.resize(idx_start + pi.size());
        int32_t *dst = indices.ptrw();
        const int32_t *src = pi.ptr();
        for (int64_t k = 0; k < pi.size(); ++k)
            dst[idx_start + k] = src[k] + vbase;
        total_points += int64_t(part.get("points", 0));
        total_segments += int64_t(part.get("segments", 0));
        max_sub = std::max(max_sub, int64_t(part.get("subdivisions", 1)));
    }
    if (verts.is_empty())
        return out;
    Array merged;
    merged.resize(Mesh::ARRAY_MAX);
    merged[Mesh::ARRAY_VERTEX] = verts;
    if (!norms.is_empty()) merged[Mesh::ARRAY_NORMAL] = norms;
    if (!tangs.is_empty()) merged[Mesh::ARRAY_TANGENT] = tangs;
    if (!uv0.is_empty()) merged[Mesh::ARRAY_TEX_UV] = uv0;
    if (has_uv1) merged[Mesh::ARRAY_TEX_UV2] = uv1;
    if (!cols.is_empty()) merged[Mesh::ARRAY_COLOR] = cols;
    if (has_c0) merged[Mesh::ARRAY_CUSTOM0] = c0;
    if (has_c1) merged[Mesh::ARRAY_CUSTOM1] = c1;
    if (has_c2) merged[Mesh::ARRAY_CUSTOM2] = c2;
    if (has_c3) merged[Mesh::ARRAY_CUSTOM3] = c3;
    merged[Mesh::ARRAY_INDEX] = indices;
    out["arrays"] = merged;
    out["relative_times"] = times;
    out["material_randoms"] = randoms;
    out["points"] = total_points;
    out["segments"] = total_segments;
    out["subdivisions"] = max_sub;
    out["ribbon_count"] = int64_t(parts.size());
    return out;
}
int64_t extract_ribbon_id_variant(const Variant &v) {
    switch (v.get_type()) {
    case Variant::INT:
        return int64_t(v);
    case Variant::FLOAT:
        return int64_t(double(v));
    case Variant::VECTOR2: {
        Vector2 vec = v;
        return int64_t((uint64_t(uint32_t(int32_t(vec.x))) << 32) | uint32_t(int32_t(vec.y)));
    }
    case Variant::VECTOR2I: {
        Vector2i vec = v;
        return int64_t((uint64_t(uint32_t(vec.x)) << 32) | uint32_t(vec.y));
    }
    case Variant::DICTIONARY: {
        Dictionary d = v;
        if (d.has("int32")) {
            Array a = d["int32"];
            if (a.size() >= 2)
                return int64_t((uint64_t(uint32_t(int32_t(int64_t(a[0])))) << 32) |
                               uint32_t(int32_t(int64_t(a[1]))));
            if (a.size() == 1)
                return int64_t(a[0]);
        }
        if (d.has("Index")) {
            int32_t idx = int32_t(int64_t(d.get("Index", 0)));
            int32_t tag = int32_t(int64_t(d.get("AcquireTag", 0)));
            return int64_t((uint64_t(uint32_t(idx)) << 32) | uint32_t(tag));
        }
        return 0;
    }
    case Variant::ARRAY: {
        Array a = v;
        if (a.size() >= 2)
            return int64_t((uint64_t(uint32_t(int32_t(int64_t(a[0])))) << 32) |
                           uint32_t(int32_t(int64_t(a[1]))));
        if (a.size() == 1)
            return int64_t(a[0]);
        return 0;
    }
    default:
        return 0;
    }
}
String ribbon_bound_attr(const Ref<Resource> &source, const StringName &key, const String &fallback) {
    Variant raw = input(source, key, Variant());
    if (raw.get_type() == Variant::STRING) {
        String s = String(raw);
        if (!s.is_empty() && s != "None")
            return s;
    }
    if (raw.get_type() == Variant::DICTIONARY) {
        Dictionary d = raw;
        if (bool(d.get("bBindingExistsOnSource", false))) {
            Variant pmv = d.get("paramMapVariable", Variant());
            if (pmv.get_type() == Variant::DICTIONARY) {
                String n = Dictionary(pmv).get("name", "");
                if (!n.is_empty() && n != "None")
                    return n;
            }
            String ds = d.get("dataSetName", "");
            if (!ds.is_empty() && ds != "None")
                return ds.begins_with("Particles.") ? ds : String("Particles.") + ds;
            String cdn = d.get("cachedDisplayName", "");
            if (!cdn.is_empty() && cdn != "None")
                return cdn;
        }
    }
    return fallback;
}
int64_t extract_ribbon_id_dict(const Dictionary &pt, const String &attr_name = "Particles.RibbonID") {
    if (pt.has("ribbon_id"))
        return extract_ribbon_id_variant(pt["ribbon_id"]);
    Variant attrs_v = pt.get("attributes", Variant());
    if (attrs_v.get_type() == Variant::DICTIONARY) {
        Dictionary attrs = attrs_v;
        if (attrs.has(attr_name))
            return extract_ribbon_id_variant(attrs[attr_name]);
        if (attr_name != "Particles.RibbonID" && attrs.has("Particles.RibbonID"))
            return extract_ribbon_id_variant(attrs["Particles.RibbonID"]);
    }
    return 0;
}
} // namespace

Dictionary NBNativeRibbonGeometry::build(const Array &particles, const Ref<Resource> &source,
                                         const Transform3D &space, Camera3D *camera, Dictionary history,
                                         bool advance_history) {
    const String rid_attr = ribbon_bound_attr(source, "RibbonIdBinding", "Particles.RibbonID");
    const String width_attr = ribbon_bound_attr(source, "RibbonWidthBinding", "Particles.RibbonWidth");
    const String color_attr = NBNativeRendererFilter::binding_reference(source, "Color", "ColorBinding", "Particles.Color");
    const String facing_attr = ribbon_bound_attr(source, "RibbonFacingBinding", "Particles.RibbonFacing");
    const String link_attr = ribbon_bound_attr(source, "RibbonLinkOrderBinding", "Particles.RibbonLinkOrder");
    // Check if particles belong to multiple RibbonIDs (Multi-Ribbon)
    if (particles.size() >= 2) {
        bool multi = false;
        int64_t first_rid = extract_ribbon_id_dict(particles[0], rid_attr);
        for (int i = 1; i < particles.size(); ++i) {
            if (extract_ribbon_id_dict(particles[i], rid_attr) != first_rid) {
                multi = true;
                break;
            }
        }
        if (multi) {
            std::vector<int64_t> order;
            std::unordered_map<int64_t, Array> buckets;
            for (int i = 0; i < particles.size(); ++i) {
                int64_t rid = extract_ribbon_id_dict(particles[i], rid_attr);
                auto it = buckets.find(rid);
                if (it == buckets.end()) {
                    order.push_back(rid);
                    Array a;
                    a.append(particles[i]);
                    buckets.emplace(rid, a);
                } else {
                    it->second.append(particles[i]);
                }
            }
            std::sort(order.begin(), order.end());
            std::vector<Dictionary> parts;
            parts.reserve(order.size());
            for (int64_t rid : order) {
                const Array &grp = buckets[rid];
                if (grp.size() < 2)
                    continue;
                Dictionary data = topology_with_link(grp, bool(input(source, "bLinkOrderUseUniqueID", true)),
                                                     double(input(source, "CurveTension", 0.)), link_attr);
                Array points = data["points"];
                std::vector<RibbonSample> samples;
                samples.reserve(points.size());
                for (int n = 0; n < points.size(); ++n) {
                    Dictionary point = points[n];
                    RibbonSample s;
                    s.position = point["position"];
                    Dictionary attrs = point.get("attributes", Dictionary());
                    if (facing_attr != "Particles.RibbonFacing" && attrs.has(facing_attr)) {
                        s.has_facing = true;
                        s.facing = attrs[facing_attr];
                    } else {
                        s.has_facing = point.has("ribbon_facing");
                        if (s.has_facing)
                            s.facing = point["ribbon_facing"];
                    }
                    s.age = point["normalized_age"];
                    s.material_random = point.get("material_random", 0.);
                    if (attrs.has(width_attr))
                        s.width = std::max(0., double(attrs[width_attr]));
                    else if (point.has("ribbon_width"))
                        s.width = std::max(0., double(point["ribbon_width"]));
                    else
                        s.width = 1.;
                    s.twist = double(point.get("ribbon_twist", attrs.get("Particles.RibbonTwist", 0.)));
                    s.color = color_attr == "Particles.Color"
                                  ? Color(point["color"])
                                  : NBNativeValues::color(attrs.get(color_attr, Variant()), Color(1, 1, 1, 1));
                    s.dynamic[0] = point["dynamic"];
                    for (int c = 1; c < 4; ++c)
                        s.dynamic[c] = point.get(String("dynamic") + String::num_int64(c), Color(0, 0, 0, 0));
                    samples.push_back(s);
                }
                String hkey = String("rid_") + String::num_int64(rid);
                Dictionary sub_hist = history.get(hkey, Dictionary());
                Dictionary part = build_from_samples(samples, data["tangents"], data["distances"], data, source, space,
                                                     camera, sub_hist, advance_history);
                history[hkey] = sub_hist;
                if (!Array(part.get("arrays", Array())).is_empty())
                    parts.push_back(part);
            }
            return merge_ribbon_mesh_results(parts);
        }
    }
    Dictionary data = topology_with_link(particles, bool(input(source, "bLinkOrderUseUniqueID", true)),
                                         double(input(source, "CurveTension", 0.)), link_attr);
    Array points = data["points"];
    std::vector<RibbonSample> samples;
    samples.reserve(points.size());
    for (int n = 0; n < points.size(); ++n) {
        Dictionary point = points[n];
        RibbonSample s;
        s.position = point["position"];
        Dictionary attrs = point.get("attributes", Dictionary());
        if (facing_attr != "Particles.RibbonFacing" && attrs.has(facing_attr)) {
            s.has_facing = true;
            s.facing = attrs[facing_attr];
        } else {
            s.has_facing = point.has("ribbon_facing");
            if (s.has_facing)
                s.facing = point["ribbon_facing"];
        }
        s.age = point["normalized_age"];
        s.material_random = point.get("material_random", 0.);
        if (attrs.has(width_attr))
            s.width = std::max(0., double(attrs[width_attr]));
        else if (point.has("ribbon_width"))
            s.width = std::max(0., double(point["ribbon_width"]));
        else
            s.width = 1.;
        s.twist = double(point.get("ribbon_twist", attrs.get("Particles.RibbonTwist", 0.)));
        s.color = color_attr == "Particles.Color"
                      ? Color(point["color"])
                      : NBNativeValues::color(attrs.get(color_attr, Variant()), Color(1, 1, 1, 1));
        s.dynamic[0] = point["dynamic"];
        for (int c = 1; c < 4; ++c)
            s.dynamic[c] = point.get(String("dynamic") + String::num_int64(c), Color(0, 0, 0, 0));
        samples.push_back(s);
    }
    return build_from_samples(samples, data["tangents"], data["distances"], data, source, space, camera, history,
                              advance_history);
}
Dictionary NBNativeRibbonGeometry::build_resident(const NBRendererRows &rows, const Ref<Resource> &source,
                                                  const Transform3D &space, Camera3D *camera, Dictionary history,
                                                  bool advance_history) {
    const bool unique_id_order = bool(input(source, "bLinkOrderUseUniqueID", true));
    double tension = std::min(double(input(source, "CurveTension", 0.)), .99);
    const String width_attr = ribbon_bound_attr(source, "RibbonWidthBinding", "Particles.RibbonWidth");
    const String color_attr = NBNativeRendererFilter::binding_reference(source, "Color", "ColorBinding", "Particles.Color");
    const String facing_attr = ribbon_bound_attr(source, "RibbonFacingBinding", "Particles.RibbonFacing");
    const String rid_attr = ribbon_bound_attr(source, "RibbonIdBinding", "Particles.RibbonID");
    const String link_attr = ribbon_bound_attr(source, "RibbonLinkOrderBinding", "Particles.RibbonLinkOrder");
    const int64_t pos_h = rows.source->field_handle("position"),
                  id_h = rows.source->field_handle("id"),
                  age_h = rows.source->field_handle("normalized_age"),
                  random_h = rows.source->field_handle("material_random"),
                  width_h = rows.source->field_handle("ribbon_width"),
                  width_attr_h = rows.source->attribute_handle(width_attr),
                  twist_h = rows.source->attribute_handle("Particles.RibbonTwist"),
                  rid_attr_h = rows.source->attribute_handle(rid_attr),
                  rid_default_attr_h = (rid_attr != "Particles.RibbonID") ? rows.source->attribute_handle("Particles.RibbonID") : -1,
                  rid_field_h = rows.source->field_handle("ribbon_id"),
                  link_attr_h = link_attr.is_empty() ? -1 : rows.source->attribute_handle(link_attr),
                  link_field_h = rows.source->field_handle("ribbon_link_order"),
                  facing_h = rows.source->field_handle("ribbon_facing"),
                  facing_attr_h = (facing_attr != "Particles.RibbonFacing") ? rows.source->attribute_handle(facing_attr) : -1,
                  color_h = rows.source->field_handle("color"),
                  color_attr_h = color_attr == "Particles.Color" ? -1 : rows.source->attribute_handle(color_attr),
                  dyn0_h = rows.source->field_handle("dynamic"),
                  dyn1_h = rows.source->field_handle("dynamic1"),
                  dyn2_h = rows.source->field_handle("dynamic2"),
                  dyn3_h = rows.source->field_handle("dynamic3");
    auto read_rid = [&](const auto &row) -> int64_t {
        if (rid_field_h >= 0) {
            Variant v = rows.field(row, rid_field_h, Variant());
            if (v.get_type() != Variant::NIL)
                return extract_ribbon_id_variant(v);
        }
        if (rid_attr_h >= 0) {
            Variant v = rows.attribute(row, rid_attr_h, Variant());
            if (v.get_type() != Variant::NIL)
                return extract_ribbon_id_variant(v);
        }
        if (rid_default_attr_h >= 0) {
            Variant v = rows.attribute(row, rid_default_attr_h, Variant());
            if (v.get_type() != Variant::NIL)
                return extract_ribbon_id_variant(v);
        }
        return 0;
    };
    struct ResidentPoint { size_t row_idx; Vector3 position; int64_t id = 0; double age = 0.; int64_t rid = 0; double link_order = 0.; bool has_link = false; };
    struct ResidentOrder {
        bool unique = true;
        bool operator()(const ResidentPoint &a, const ResidentPoint &b) const {
            if (a.has_link != b.has_link)
                return a.has_link;
            if (a.has_link && b.has_link && a.link_order != b.link_order)
                return a.link_order > b.link_order;
            if (unique) {
                if (a.id != b.id)
                    return a.id > b.id;
                if (a.age != b.age)
                    return a.age < b.age;
            } else {
                if (a.age != b.age)
                    return a.age < b.age;
                if (a.id != b.id)
                    return a.id > b.id;
            }
            return a.row_idx < b.row_idx;
        }
    };
    std::vector<ResidentPoint> all_points;
    all_points.reserve(rows.rows.size());
    bool multi_ribbon = false;
    int64_t first_rid = 0;
    for (size_t i = 0; i < rows.rows.size(); ++i) {
        const auto &row = rows.rows[i];
        int64_t rid = read_rid(row);
        if (i == 0)
            first_rid = rid;
        else if (rid != first_rid)
            multi_ribbon = true;
        double lo = 0.;
        bool has_lo = false;
        if (link_attr_h >= 0 || link_field_h >= 0) {
            Variant lv;
            if (link_attr_h >= 0)
                lv = rows.attribute(row, link_attr_h, Variant());
            if (lv.get_type() == Variant::NIL && link_field_h >= 0)
                lv = rows.field(row, link_field_h, Variant());
            if (lv.get_type() == Variant::FLOAT || lv.get_type() == Variant::INT) {
                // UE RibbonLinkOrderSort: float ascending, integer descending.
                lo = lv.get_type() == Variant::FLOAT ? -double(lv) : double(lv);
                has_lo = std::isfinite(lo);
            }
        }
        all_points.push_back({i, rows.field_native<Vector3>(row, pos_h),
                              int64_t(rows.field(row, id_h, 0)),
                              rows.field_native<double>(row, age_h), rid, lo, has_lo});
    }
    // NiagaraRibbonVertexReductionInitialization keeps every GPU adjacency.
    // The 1 cm reduction applies only to CPU-generated ribbons.
    const bool gpu_adjacency = rows.source->field_handle("gpu_output_index") >= 0;
    auto build_one_group = [&](std::vector<ResidentPoint> sorted, Dictionary grp_history) -> Dictionary {
        SortArray<ResidentPoint, ResidentOrder> sorter;
        sorter.compare.unique = unique_id_order;
        if (!sorted.empty())
            sorter.sort(sorted.data(), sorted.size());
        std::vector<size_t> kept;
        PackedVector3Array tangents;
        PackedFloat32Array distances;
        double total = 0, weighted_length = 0, weighted_angle = 0, stat_length = 0;
        if (sorted.size() >= 2) {
            Vector3 first = sorted[0].position, previous_vector;
            double previous_length = 0;
            int current = 1;
            while (current < int(sorted.size())) {
                previous_vector = sorted[current].position - first;
                previous_length = previous_vector.length();
                if (gpu_adjacency || previous_length > MIN_SEGMENT_CM)
                    break;
                previous_length = 0.;
                ++current;
            }
            if (gpu_adjacency || previous_length > 0.) {
                if (previous_length > 0.)
                    previous_vector /= previous_length;
                kept.push_back(sorted[0].row_idx);
                tangents.append(previous_vector);
                distances.append(0);
                for (int next = current + 1; next < int(sorted.size()); ++next) {
                    Vector3 next_vector = sorted[next].position - sorted[current].position;
                    double next_length = next_vector.length();
                    if (!gpu_adjacency && next_length <= MIN_SEGMENT_CM && next != int(sorted.size()) - 1)
                        continue;
                    if (next_length > 0.)
                        next_vector /= gpu_adjacency ? next_length : std::max(MIN_SEGMENT_CM, next_length);
                    total += previous_length;
                    kept.push_back(sorted[current].row_idx);
                    tangents.append((previous_vector + next_vector).normalized() * (1. - tension));
                    distances.append(total);
                    stat_length += next_length;
                    weighted_length += next_length * next_length;
                    weighted_angle += next_length * acos_fast(previous_vector.dot(next_vector));
                    current = next;
                    previous_vector = next_vector;
                    previous_length = next_length;
                }
                if (gpu_adjacency || previous_length > 0.) {
                    total += previous_length;
                    kept.push_back(sorted[current].row_idx);
                    tangents.append(previous_vector);
                    distances.append(total);
                }
                if (kept.size() > 2) {
                    Vector3 first_tangent = tangents[0], second = tangents[1];
                    tangents.set(0, 2. * first_tangent.dot(second) * first_tangent - second);
                    Vector3 last = tangents[tangents.size() - 1], penultimate = tangents[tangents.size() - 2];
                    tangents.set(tangents.size() - 1, 2. * last.dot(penultimate) * last - penultimate);
                }
            }
        }
        Dictionary topo_data;
        topo_data["length"] = total;
        topo_data["weighted_length"] = weighted_length;
        topo_data["weighted_angle"] = weighted_angle;
        topo_data["stat_length"] = stat_length;
        std::vector<RibbonSample> samples;
        samples.reserve(kept.size());
        for (size_t row_idx : kept) {
            const auto &row = rows.rows[row_idx];
            RibbonSample s;
            s.position = rows.field_native<Vector3>(row, pos_h);
            Variant facing_v = facing_attr_h >= 0 ? rows.attribute(row, facing_attr_h, Variant()) : Variant();
            if (facing_v.get_type() == Variant::NIL && facing_h >= 0)
                facing_v = rows.field(row, facing_h, Variant());
            s.has_facing = facing_v.get_type() != Variant::NIL;
            if (s.has_facing)
                s.facing = facing_v;
            s.age = rows.field_native<double>(row, age_h);
            if (random_h >= 0) s.material_random = rows.field_native<double>(row, random_h);
            Variant width_v = width_attr_h >= 0 ? rows.attribute(row, width_attr_h, Variant()) : Variant();
            if (width_v.get_type() == Variant::NIL && width_h >= 0) {
                Variant fw = rows.field(row, width_h, Variant());
                if (fw.get_type() != Variant::NIL)
                    width_v = fw;
            }
            s.width = width_v.get_type() != Variant::NIL ? std::max(0., double(width_v)) : 1.;
            Variant twist_v = twist_h >= 0 ? rows.attribute(row, twist_h, Variant()) : Variant();
            s.twist = twist_v.get_type() != Variant::NIL ? double(twist_v) : 0.;
            s.color = color_attr == "Particles.Color"
                          ? rows.field_native<Color>(row, color_h)
                          : NBNativeValues::color(rows.attribute(row, color_attr_h, Variant()), Color(1, 1, 1, 1));
            s.dynamic[0] = rows.field_native<Color>(row, dyn0_h);
            Variant d1 = dyn1_h >= 0 ? rows.field(row, dyn1_h, Variant()) : Variant();
            Variant d2 = dyn2_h >= 0 ? rows.field(row, dyn2_h, Variant()) : Variant();
            Variant d3 = dyn3_h >= 0 ? rows.field(row, dyn3_h, Variant()) : Variant();
            s.dynamic[1] = d1.get_type() != Variant::NIL ? Color(d1) : Color(0, 0, 0, 0);
            s.dynamic[2] = d2.get_type() != Variant::NIL ? Color(d2) : Color(0, 0, 0, 0);
            s.dynamic[3] = d3.get_type() != Variant::NIL ? Color(d3) : Color(0, 0, 0, 0);
            samples.push_back(s);
        }
        return build_from_samples(samples, tangents, distances, topo_data, source, space, camera, grp_history, advance_history);
    };
    if (!multi_ribbon)
        return build_one_group(std::move(all_points), history);
    std::vector<int64_t> order;
    std::unordered_map<int64_t, std::vector<ResidentPoint>> buckets;
    for (const auto &pt : all_points) {
        auto it = buckets.find(pt.rid);
        if (it == buckets.end()) {
            order.push_back(pt.rid);
            buckets[pt.rid].push_back(pt);
        } else {
            it->second.push_back(pt);
        }
    }
    std::sort(order.begin(), order.end());
    std::vector<Dictionary> parts;
    parts.reserve(order.size());
    for (int64_t rid : order) {
        auto &vec = buckets[rid];
        if (vec.size() < 2)
            continue;
        String hkey = String("rid_") + String::num_int64(rid);
        Dictionary sub_hist = history.get(hkey, Dictionary());
        Dictionary part = build_one_group(std::move(vec), sub_hist);
        history[hkey] = sub_hist;
        if (!Array(part.get("arrays", Array())).is_empty())
            parts.push_back(part);
    }
    return merge_ribbon_mesh_results(parts);
}
} // namespace godot
