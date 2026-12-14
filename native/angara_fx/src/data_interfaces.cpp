#include "data_interfaces.h"
#include "value_evaluator.h"
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace godot {
namespace {

struct SampledTri {
    Vector3 p[3];
    Vector3 n[3];
    Vector2 uv[3];
    int surface = 0, face = 0;
    int32_t bones[3][8]{};
    float weights[3][8]{};
    bool has_skin = false;
};

struct CachedMeshData {
    std::vector<SampledTri> tris;
    std::vector<double> area_cdf;
    std::vector<std::vector<int>> face_to_triangle;
    double total_area = 0.0;
};

std::mutex image_cache_mutex;
uint64_t image_frame = UINT64_MAX;
std::unordered_map<uint64_t, Ref<Image>> frame_images;
std::mutex mesh_cache_mutex;
std::unordered_map<uint64_t, CachedMeshData> mesh_cache;

const CachedMeshData *get_or_build_mesh(const Ref<Mesh> &mesh) {
    if (mesh.is_null())
        return nullptr;
    uint64_t id = mesh->get_instance_id();
    auto it = mesh_cache.find(id);
    if (it != mesh_cache.end())
        return &it->second;

    CachedMeshData data;
    int surf_count = mesh->get_surface_count();
    data.face_to_triangle.resize(surf_count);
    double accum_area = 0.0;

    for (int s = 0; s < surf_count; ++s) {
        Array arrays = mesh->surface_get_arrays(s);
        if (arrays.size() <= Mesh::ARRAY_VERTEX)
            continue;
        PackedVector3Array verts = arrays[Mesh::ARRAY_VERTEX];
        if (verts.is_empty())
            continue;
        PackedVector3Array norms = arrays.size() > Mesh::ARRAY_NORMAL && arrays[Mesh::ARRAY_NORMAL].get_type() == Variant::PACKED_VECTOR3_ARRAY
                                       ? PackedVector3Array(arrays[Mesh::ARRAY_NORMAL])
                                       : PackedVector3Array();
        PackedVector2Array uvs = arrays.size() > Mesh::ARRAY_TEX_UV && arrays[Mesh::ARRAY_TEX_UV].get_type() == Variant::PACKED_VECTOR2_ARRAY
                                     ? PackedVector2Array(arrays[Mesh::ARRAY_TEX_UV])
                                     : PackedVector2Array();
        PackedInt32Array indices = arrays.size() > Mesh::ARRAY_INDEX && arrays[Mesh::ARRAY_INDEX].get_type() == Variant::PACKED_INT32_ARRAY
                                       ? PackedInt32Array(arrays[Mesh::ARRAY_INDEX])
                                       : PackedInt32Array();
        PackedInt32Array bones = arrays.size() > Mesh::ARRAY_BONES && arrays[Mesh::ARRAY_BONES].get_type() == Variant::PACKED_INT32_ARRAY
                                     ? PackedInt32Array(arrays[Mesh::ARRAY_BONES])
                                     : PackedInt32Array();
        PackedFloat32Array weights = arrays.size() > Mesh::ARRAY_WEIGHTS && arrays[Mesh::ARRAY_WEIGHTS].get_type() == Variant::PACKED_FLOAT32_ARRAY
                                         ? PackedFloat32Array(arrays[Mesh::ARRAY_WEIGHTS])
                                         : PackedFloat32Array();

        int64_t vcount = verts.size();
        bool has_skin = (bones.size() >= vcount * 4 && weights.size() >= vcount * 4);
        int bone_stride = has_skin ? int(bones.size() / vcount) : 0;
        if (bone_stride != 4 && bone_stride != 8)
            has_skin = false;

        int64_t tri_count = indices.is_empty() ? (vcount / 3) : (indices.size() / 3);
        data.face_to_triangle[s].resize(tri_count, -1);
        for (int64_t t = 0; t < tri_count; ++t) {
            int64_t idx[3] = {
                indices.is_empty() ? (t * 3 + 0) : int64_t(indices[t * 3 + 0]),
                indices.is_empty() ? (t * 3 + 1) : int64_t(indices[t * 3 + 1]),
                indices.is_empty() ? (t * 3 + 2) : int64_t(indices[t * 3 + 2]),
            };
            if (idx[0] < 0 || idx[0] >= vcount || idx[1] < 0 || idx[1] >= vcount || idx[2] < 0 || idx[2] >= vcount)
                continue;
            SampledTri tri;
            tri.surface = s;
            tri.face = int(t);
            tri.has_skin = has_skin;
            for (int k = 0; k < 3; ++k) {
                tri.p[k] = verts[idx[k]];
                tri.uv[k] = idx[k] < uvs.size() ? uvs[idx[k]] : Vector2();
                for (int b = 0; b < 4; ++b) {
                    tri.bones[k][b] = 0;
                    tri.weights[k][b] = 0.f;
                }
                if (has_skin) {
                    for (int b = 0; b < bone_stride; ++b) {
                        tri.bones[k][b] = bones[idx[k] * bone_stride + b];
                        tri.weights[k][b] = weights[idx[k] * bone_stride + b];
                    }
                }
            }
            Vector3 cross = (tri.p[1] - tri.p[0]).cross(tri.p[2] - tri.p[0]);
            double area = 0.5 * cross.length();
            if (area <= 1e-12)
                continue;
            Vector3 face_n = cross.normalized();
            for (int k = 0; k < 3; ++k) {
                tri.n[k] = idx[k] < norms.size() ? norms[idx[k]] : face_n;
            }
            accum_area += area;
            data.face_to_triangle[s][t] = int(data.tris.size());
            data.tris.push_back(tri);
            data.area_cdf.push_back(accum_area);
        }
    }
    data.total_area = accum_area;
    auto res = mesh_cache.emplace(id, std::move(data));
    return &res.first->second;
}

int64_t pick_triangle(const CachedMeshData &data, double tri_u) {
    if (data.tris.empty() || data.total_area <= 0.0)
        return -1;
    double target = std::clamp(tri_u, 0.0, 1.0) * data.total_area;
    auto it = std::lower_bound(data.area_cdf.begin(), data.area_cdf.end(), target);
    int64_t idx = int64_t(it - data.area_cdf.begin());
    if (idx >= int64_t(data.tris.size()))
        idx = int64_t(data.tris.size()) - 1;
    return idx;
}

} // namespace

void NBNativeDataInterfaces::_bind_methods() {
    ClassDB::bind_static_method("NBNativeDataInterfaces", D_METHOD("mesh_triangle_count", "mesh"),
                                &NBNativeDataInterfaces::mesh_triangle_count);
    ClassDB::bind_static_method("NBNativeDataInterfaces", D_METHOD("sample_mesh", "mesh", "u", "v", "tri_u"),
                                &NBNativeDataInterfaces::sample_mesh);
    ClassDB::bind_static_method("NBNativeDataInterfaces", D_METHOD("sample_spline", "spline", "u"),
                                &NBNativeDataInterfaces::sample_spline);
    ClassDB::bind_static_method("NBNativeDataInterfaces", D_METHOD("sample_skeletal_mesh", "mesh_instance", "u", "v", "tri_u"),
                                &NBNativeDataInterfaces::sample_skeletal_mesh);
    ClassDB::bind_static_method("NBNativeDataInterfaces", D_METHOD("sample_skeletal_triangle", "mesh_instance", "surface", "triangle", "barycentric"),
                                &NBNativeDataInterfaces::sample_skeletal_triangle);
    ClassDB::bind_static_method("NBNativeDataInterfaces", D_METHOD("sample_skeletal_bone", "skeleton", "bone_index"),
                                &NBNativeDataInterfaces::sample_skeletal_bone);
    ClassDB::bind_static_method("NBNativeDataInterfaces", D_METHOD("get_bone_count", "skeleton"),
                                &NBNativeDataInterfaces::get_bone_count);
    ClassDB::bind_static_method("NBNativeDataInterfaces", D_METHOD("find_bone", "skeleton", "bone_name"),
                                &NBNativeDataInterfaces::find_bone);
    ClassDB::bind_static_method("NBNativeDataInterfaces", D_METHOD("sample_heightfield", "heightmap", "world_pos_ue", "origin_ue", "extents_ue"),
                                &NBNativeDataInterfaces::sample_heightfield);
    ClassDB::bind_static_method("NBNativeDataInterfaces", D_METHOD("sample_audio_spectrum", "spectrum_instance", "freq_min", "freq_max", "resolution"),
                                &NBNativeDataInterfaces::sample_audio_spectrum, DEFVAL(20.0), DEFVAL(20000.0), DEFVAL(32));
    ClassDB::bind_static_method("NBNativeDataInterfaces", D_METHOD("clear_cache"),
                                &NBNativeDataInterfaces::clear_cache);
}

Ref<Image> NBNativeDataInterfaces::frame_texture_image(const Ref<Texture2D> &texture) {
    if (texture.is_null()) return {};
    const uint64_t frame = Engine::get_singleton()->get_process_frames();
    std::lock_guard<std::mutex> guard(image_cache_mutex);
    if (frame != image_frame) {
        frame_images.clear();
        image_frame = frame;
    }
    auto entry = frame_images.try_emplace(texture->get_instance_id());
    if (entry.second) {
        Ref<Image> image = texture->get_image();
        if (image.is_valid() && !image->is_empty() && (!image->is_compressed() || image->decompress() == OK))
            entry.first->second = image;
    }
    return entry.first->second;
}

void NBNativeDataInterfaces::clear_cache() {
    {
        std::lock_guard<std::mutex> guard(image_cache_mutex);
        frame_images.clear();
    }
    std::lock_guard<std::mutex> lock(mesh_cache_mutex);
    mesh_cache.clear();
}

int64_t NBNativeDataInterfaces::mesh_triangle_count(const Ref<Mesh> &mesh) {
    if (mesh.is_null())
        return 0;
    Ref<ArrayMesh> array_mesh = mesh;
    if (array_mesh.is_null())
        return mesh->get_faces().size() / 3;
    int64_t triangles = 0;
    for (int surface = 0; surface < array_mesh->get_surface_count(); ++surface) {
        if (array_mesh->surface_get_primitive_type(surface) != Mesh::PRIMITIVE_TRIANGLES)
            continue;
        const int indices = array_mesh->surface_get_array_index_len(surface);
        triangles += (indices > 0 ? indices : array_mesh->surface_get_array_len(surface)) / 3;
    }
    return triangles;
}

Dictionary NBNativeDataInterfaces::sample_mesh(const Ref<Mesh> &mesh, double u, double v, double tri_u) {
    Dictionary out;
    out["valid"] = false;
    std::lock_guard<std::mutex> lock(mesh_cache_mutex);
    const CachedMeshData *data = get_or_build_mesh(mesh);
    if (!data || data->tris.empty())
        return out;
    int64_t ti = pick_triangle(*data, tri_u);
    if (ti < 0)
        return out;
    const SampledTri &tri = data->tris[size_t(ti)];
    double tu = std::clamp(u, 0.0, 1.0);
    double tv = std::clamp(v, 0.0, 1.0);
    if (tu + tv > 1.0) {
        tu = 1.0 - tu;
        tv = 1.0 - tv;
    }
    double b0 = 1.0 - tu - tv;
    double b1 = tu;
    double b2 = tv;

    Vector3 pos_g = tri.p[0] * b0 + tri.p[1] * b1 + tri.p[2] * b2;
    Vector3 nrm_g = (tri.n[0] * b0 + tri.n[1] * b1 + tri.n[2] * b2).normalized();
    Vector2 uv = tri.uv[0] * b0 + tri.uv[1] * b1 + tri.uv[2] * b2;
    if (!std::isfinite(uv.x)) uv.x = 0.0f;
    if (!std::isfinite(uv.y)) uv.y = 0.0f;

    out["valid"] = true;
    out["position_ue"] = NBNativeValues::godot_to_unreal(pos_g);
    out["normal_ue"] = NBNativeValues::godot_to_unreal(nrm_g).normalized();
    out["uv"] = uv;
    out["uv0"] = uv;
    out["triangle_index"] = ti;
    out["surface"] = tri.surface;
    out["triangle"] = tri.face;
    out["barycentric"] = Vector3(float(b0), float(b1), float(b2));
    return out;
}

static Dictionary evaluate_spline(Object *spline_obj, double u, bool packet) {
    Dictionary out;
    out["valid"] = false;
    if (!spline_obj)
        return out;

    Object *curve = spline_obj;
    Transform3D world_xform;
    bool has_xform = false;
    if (spline_obj->is_class("Path3D")) {
        Variant c_var = spline_obj->call("get_curve");
        curve = c_var.get_validated_object();
    }
    if (auto *n3d = Object::cast_to<Node3D>(spline_obj)) {
        world_xform = n3d->is_inside_tree() ? n3d->get_global_transform() : n3d->get_transform();
        has_xform = true;
    }

    struct CtrlPt {
        Vector3 pos;
        Vector3 out_handle; // Bezier relative handle (+leave_tangent / 3)
        Vector3 in_handle;  // Bezier relative handle (-arrive_tangent / 3)
        float tilt = 0.0f;
    };
    std::vector<CtrlPt> pts;
    bool closed = false;

    // Optional explicit UE Hermite spline control points metadata (converted to Bezier handles +/-tangent/3
    // in component-local space before applying component-to-world transform exactly once).
    Variant ue_pts_var = spline_obj->has_meta("ue_spline_points")
                             ? spline_obj->get_meta("ue_spline_points")
                             : ((curve && curve->has_meta("ue_spline_points")) ? curve->get_meta("ue_spline_points") : Variant());
    if (ue_pts_var.get_type() == Variant::ARRAY) {
        Array ue_pts = ue_pts_var;
        closed = bool(spline_obj->get_meta("ue_spline_closed",
                                           curve ? curve->get_meta("ue_spline_closed", false) : Variant(false)));
        pts.reserve(size_t(ue_pts.size()));
        for (int i = 0; i < ue_pts.size(); ++i) {
            if (ue_pts[i].get_type() != Variant::DICTIONARY)
                continue;
            Dictionary d = ue_pts[i];
            CtrlPt cp;
            Vector3 p_ue = NBNativeValues::vector3(d.get("position_ue", d.get("position", Vector3())));
            Vector3 lt_ue = NBNativeValues::vector3(d.get("leave_tangent_ue", d.get("leave_tangent", Vector3())));
            Vector3 at_ue = NBNativeValues::vector3(d.get("arrive_tangent_ue", d.get("arrive_tangent", lt_ue)));
            if (d.has("position_godot")) {
                cp.pos = NBNativeValues::vector3(d["position_godot"]);
                cp.out_handle = NBNativeValues::vector3(d.get("leave_tangent_godot", Vector3())) / 3.0f;
                cp.in_handle = -NBNativeValues::vector3(d.get("arrive_tangent_godot", Vector3())) / 3.0f;
            } else {
                cp.pos = NBNativeValues::unreal_to_godot(p_ue);
                cp.out_handle = NBNativeValues::unreal_to_godot(lt_ue) / 3.0f;
                cp.in_handle = -NBNativeValues::unreal_to_godot(at_ue) / 3.0f;
            }
            cp.tilt = float(double(d.get("tilt", 0.0)));
            pts.push_back(cp);
        }
    }

    if (pts.size() < 2) {
        Variant ctrl_var = spline_obj->has_meta("spline_control_points")
                               ? spline_obj->get_meta("spline_control_points")
                               : ((curve && curve->has_meta("spline_control_points")) ? curve->get_meta("spline_control_points") : Variant());
        if (ctrl_var.get_type() == Variant::ARRAY) {
            Array ctrl = ctrl_var;
            if (ctrl.size() >= 2) {
                pts.clear();
                pts.reserve(size_t(ctrl.size()));
                for (int i = 0; i < ctrl.size(); ++i) {
                    CtrlPt cp;
                    Vector3 p_ue = NBNativeValues::vector3(ctrl[i]);
                    cp.pos = NBNativeValues::unreal_to_godot(p_ue);
                    pts.push_back(cp);
                }
                for (size_t i = 0; i < pts.size(); ++i) {
                    Vector3 prev = i > 0 ? pts[i - 1].pos : pts[i].pos;
                    Vector3 next = (i + 1 < pts.size()) ? pts[i + 1].pos : pts[i].pos;
                    Vector3 tang = (next - prev) * 0.5f;
                    pts[i].out_handle = tang / 3.0f;
                    pts[i].in_handle = -tang / 3.0f;
                }
            }
        }
    }

    if (pts.size() < 2) {
        if (!curve || !curve->is_class("Curve3D"))
            return out;
        pts.clear();
        int64_t n_pts = int64_t(curve->call("get_point_count"));
        if (n_pts < 2)
            return out;
        closed = bool(curve->get("closed"));
        pts.reserve(size_t(n_pts));
        for (int64_t i = 0; i < n_pts; ++i) {
            CtrlPt cp;
            cp.pos = Vector3(curve->call("get_point_position", i));
            cp.out_handle = Vector3(curve->call("get_point_out", i));
            cp.in_handle = Vector3(curve->call("get_point_in", i));
            cp.tilt = float(double(curve->call("get_point_tilt", i)));
            pts.push_back(cp);
        }
    }

    const size_t n_segs = closed ? pts.size() : (pts.size() - 1);
    if (n_segs == 0)
        return out;

    auto eval_cubic = [&](size_t seg, double t, Vector3 &pos_out, Vector3 &deriv_out) {
        const CtrlPt &a = pts[seg];
        const CtrlPt &b = pts[(seg + 1) % pts.size()];
        const Vector3 p0 = a.pos;
        const Vector3 p1 = a.pos + a.out_handle;
        const Vector3 p2 = b.pos + b.in_handle;
        const Vector3 p3 = b.pos;
        const double omt = 1.0 - t;
        const double omt2 = omt * omt;
        const double t2 = t * t;
        pos_out = p0 * float(omt2 * omt) + p1 * float(3.0 * omt2 * t) +
                  p2 * float(3.0 * omt * t2) + p3 * float(t2 * t);
        deriv_out = (p1 - p0) * float(3.0 * omt2) + (p2 - p1) * float(6.0 * omt * t) +
                    (p3 - p2) * float(3.0 * t2);
    };

    // FSplineCurves builds a distance-to-input-key table by integrating each partial
    // segment from its start. Summing chords changes the parameter at tight bends.
    const int kStepsPerSeg = std::max(1, int(int64_t(spline_obj->get_meta(
        "ue_reparam_steps_per_segment", curve ? curve->get_meta("ue_reparam_steps_per_segment", 10) : Variant(10)))));
    if (n_segs > size_t(INT32_MAX / 16) / (size_t(kStepsPerSeg) + 5))
        return out;
    constexpr double nodes[] = {0., -.5384693, .5384693, -.90617985, .90617985};
    constexpr double weights[] = {.5688889, .47862867, .47862867, .23692688, .23692688};
    std::vector<double> cum_dist;
    cum_dist.reserve(n_segs * kStepsPerSeg + 1);
    cum_dist.push_back(0.);
    double total_len = 0.;
    for (size_t seg = 0; seg < n_segs; ++seg) {
        for (int k = 1; k <= kStepsPerSeg; ++k) {
            double half = .5 * double(k) / kStepsPerSeg, integral = 0.;
            for (int i = 0; i < 5; ++i) {
                Vector3 pos, derivative;
                eval_cubic(seg, half * (1. + nodes[i]), pos, derivative);
                if (has_xform)
                    derivative = world_xform.basis.xform(derivative);
                integral += weights[i] * derivative.length();
            }
            cum_dist.push_back(total_len + half * integral);
        }
        total_len = cum_dist.back();
    }
    if (total_len <= 1e-6)
        return out;

    if (packet) {
        PackedFloat32Array rows;
        auto append_row = [&](Vector3 xyz, float w) {
            rows.append(xyz.x);
            rows.append(xyz.y);
            rows.append(xyz.z);
            rows.append(w);
        };
        append_row(Vector3(n_segs, kStepsPerSeg, total_len * 100.), 0.);
        for (double d : cum_dist)
            append_row(Vector3(d * 100., 0, 0), 0.);
        for (size_t seg = 0; seg < n_segs; ++seg) {
            const CtrlPt &a = pts[seg], &b = pts[(seg + 1) % pts.size()];
            for (Vector3 p : {a.pos, a.pos + a.out_handle, b.pos + b.in_handle, b.pos})
                append_row(NBNativeValues::godot_to_unreal(has_xform ? world_xform.xform(p) : p), 0.);
        }
        out["packet"] = rows;
        return out;
    }
    double cu = closed ? (u - std::floor(u)) : std::clamp(u, 0.0, 1.0);
    if (cu < 0.0) cu += 1.0;
    const double target_dist = cu * total_len;
    auto it = std::upper_bound(cum_dist.begin(), cum_dist.end(), target_dist);
    size_t idx = (it == cum_dist.begin()) ? 0 : size_t(it - cum_dist.begin()) - 1;
    if (idx >= n_segs * kStepsPerSeg)
        idx = n_segs * kStepsPerSeg - 1;
    const double d0 = cum_dist[idx];
    const double d1 = cum_dist[idx + 1];
    const double frac = (d1 > d0 + 1e-12) ? std::clamp((target_dist - d0) / (d1 - d0), 0.0, 1.0) : 0.0;
    const size_t seg = idx / kStepsPerSeg;
    const double local_t = (double(idx % kStepsPerSeg) + frac) / double(kStepsPerSeg);
    const double input_key = double(seg) + local_t;

    Vector3 local_pos_g, local_deriv_g;
    eval_cubic(seg, local_t, local_pos_g, local_deriv_g);
    Vector3 pos_g = local_pos_g, deriv_g = local_deriv_g;
    // Transform position and derivative to world space exactly once before normalizing tangent,
    // preserving exact world-curve derivative orientation under non-uniform scale or rotation.
    if (has_xform) {
        pos_g = world_xform.xform(pos_g);
        deriv_g = world_xform.basis.xform(deriv_g);
    }
    Vector3 tangent_g;
    if (deriv_g.length_squared() > 1e-10f) {
        tangent_g = deriv_g.normalized();
    } else {
        Vector3 p_lo, p_hi, dummy;
        eval_cubic(seg, std::max(0.0, local_t - 0.002), p_lo, dummy);
        eval_cubic(seg, std::min(1.0, local_t + 0.002), p_hi, dummy);
        if (has_xform) {
            p_lo = world_xform.xform(p_lo);
            p_hi = world_xform.xform(p_hi);
        }
        tangent_g = (p_hi - p_lo).length_squared() > 1e-10f ? (p_hi - p_lo).normalized() : Vector3(0, 0, -1);
    }

    // Orthonormal world-space up vector with interpolated tilt.
    Vector3 ref_up = has_xform ? world_xform.basis.xform(Vector3(0.0f, 1.0f, 0.0f)).normalized() : Vector3(0.0f, 1.0f, 0.0f);
    if (ref_up.length_squared() < 1e-6f || std::abs(tangent_g.dot(ref_up)) > 0.999f)
        ref_up = std::abs(tangent_g.y) < 0.999f ? Vector3(0.0f, 1.0f, 0.0f) : Vector3(1.0f, 0.0f, 0.0f);
    Vector3 side_g = tangent_g.cross(ref_up).normalized();
    Vector3 up_g = side_g.cross(tangent_g).normalized();
    const float tilt = Math::lerp(pts[seg].tilt, pts[(seg + 1) % pts.size()].tilt, float(local_t));
    if (std::abs(tilt) > 1e-6f)
        up_g = up_g.rotated(tangent_g, tilt).normalized();

    out["valid"] = true;
    out["local_position_ue"] = NBNativeValues::godot_to_unreal(local_pos_g);
    out["local_derivative_ue"] = NBNativeValues::godot_to_unreal(local_deriv_g);
    const Vector3 local_up = has_xform ? world_xform.basis.inverse().xform(up_g).normalized() : up_g;
    out["local_up_ue"] = NBNativeValues::godot_to_unreal(local_up).normalized();
    out["position_ue"] = NBNativeValues::godot_to_unreal(pos_g);
    const Vector3 norm_world_deriv_ue = NBNativeValues::godot_to_unreal(tangent_g).normalized();
    out["tangent_ue"] = norm_world_deriv_ue;
    out["normalized_world_derivative_ue"] = norm_world_deriv_ue;
    out["world_derivative_ue"] = NBNativeValues::godot_to_unreal(deriv_g);
    out["up_ue"] = NBNativeValues::godot_to_unreal(up_g).normalized();
    out["length_cm"] = total_len * 100.0;
    out["distance_cm"] = target_dist * 100.0;
    out["input_key"] = input_key;
    return out;
}

Dictionary NBNativeDataInterfaces::sample_spline(Object *host, double u) {
    return evaluate_spline(host, u, false);
}
PackedFloat32Array NBNativeDataInterfaces::spline_packet(Object *host) {
    return evaluate_spline(host, 0., true).get("packet", PackedFloat32Array());
}

static Dictionary sample_skinned(Node *mesh_inst_node, int surface, int face, Vector3 bary, double tri_u) {
    Dictionary out;
    out["valid"] = false;
    if (!mesh_inst_node)
        return out;
    MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(mesh_inst_node);
    if (!mi)
        return out;
    Ref<Mesh> mesh = mi->get_mesh();
    if (mesh.is_null())
        return out;

    SampledTri tri;
    int64_t ti = -1;
    {
        std::lock_guard<std::mutex> lock(mesh_cache_mutex);
        const CachedMeshData *data = get_or_build_mesh(mesh);
        if (!data || data->tris.empty())
            return out;
        if (surface >= 0) {
            if (size_t(surface) >= data->face_to_triangle.size() || face < 0 ||
                    size_t(face) >= data->face_to_triangle[surface].size()) return out;
            ti = data->face_to_triangle[surface][face];
        } else ti = pick_triangle(*data, tri_u);
        if (ti < 0)
            return out;
        tri = data->tris[size_t(ti)];
    }

    Node *skel = nullptr;
    if (tri.has_skin) {
        NodePath sp = mi->get_skeleton_path();
        if (!sp.is_empty()) {
            Node *cand = mi->get_node_or_null(sp);
            if (cand && cand->is_class("Skeleton3D"))
                skel = cand;
        }
    }

    Vector3 skinned_p[3];
    Vector3 skinned_n[3];
    Node3D *space = mi;
    if (skel && tri.has_skin) {
        Ref<Resource> skin = mi->get("skin");
        int bind_count = skin.is_valid() ? int(int64_t(skin->call("get_bind_count"))) : 0;
        space = Object::cast_to<Node3D>(skel);
        int bone_count = int(int64_t(skel->call("get_bone_count")));
        for (int k = 0; k < 3; ++k) {
            Vector3 acc_p, acc_n;
            float w_sum = 0.f;
            for (int b = 0; b < 8; ++b) {
                float w = tri.weights[k][b];
                int32_t bi = tri.bones[k][b];
                if (w <= 0.f || bi < 0)
                    continue;
                Transform3D inverse_bind;
                if (skin.is_valid()) {
                    if (bi >= bind_count) continue;
                    int bind = bi;
                    StringName name = skin->call("get_bind_name", bind);
                    bi = name != StringName() ? int(int64_t(skel->call("find_bone", name)))
                                               : int(int64_t(skin->call("get_bind_bone", bind)));
                    if (bi < 0 || bi >= bone_count) continue;
                    inverse_bind = skin->call("get_bind_pose", bind);
                } else {
                    if (bi >= bone_count) continue;
                    Transform3D rest = skel->call("get_bone_global_rest", bi);
                    inverse_bind = rest.affine_inverse();
                }
                Transform3D pose = skel->call("get_bone_global_pose", bi);
                Transform3D skin_xf = pose * inverse_bind;
                acc_p += skin_xf.xform(tri.p[k]) * w;
                acc_n += skin_xf.basis.xform(tri.n[k]) * w;
                w_sum += w;
            }
            if (w_sum > 1e-5f) {
                skinned_p[k] = acc_p / w_sum;
                skinned_n[k] = acc_n.length_squared() > 1e-8f ? acc_n.normalized() : tri.n[k];
            } else {
                skinned_p[k] = tri.p[k];
                skinned_n[k] = tri.n[k];
            }
        }
    } else {
        for (int k = 0; k < 3; ++k) {
            skinned_p[k] = tri.p[k];
            skinned_n[k] = tri.n[k];
        }
    }

    double b0 = bary.x, b1 = bary.y, b2 = bary.z;
    Vector3 pos_g = skinned_p[0] * b0 + skinned_p[1] * b1 + skinned_p[2] * b2;
    Vector3 nrm_g = (skinned_n[0] * b0 + skinned_n[1] * b1 + skinned_n[2] * b2).normalized();
    Vector2 uv = tri.uv[0] * b0 + tri.uv[1] * b1 + tri.uv[2] * b2;

    Transform3D world_xf = space->is_inside_tree() ? space->get_global_transform() : space->get_transform();
    pos_g = world_xf.xform(pos_g);
    nrm_g = world_xf.basis.inverse().transposed().xform(nrm_g).normalized();

    out["valid"] = true;
    out["position_ue"] = NBNativeValues::godot_to_unreal(pos_g);
    out["normal_ue"] = NBNativeValues::godot_to_unreal(nrm_g).normalized();
    out["uv"] = uv;
    out["triangle_index"] = ti;
    out["surface"] = tri.surface;
    out["triangle"] = tri.face;
    out["barycentric"] = bary;
    return out;
}

Dictionary NBNativeDataInterfaces::sample_skeletal_mesh(Node *node, double u, double v, double tri_u) {
    double r = std::sqrt(std::clamp(u, 0.0, 1.0));
    double y = std::clamp(v, 0.0, 1.0);
    return sample_skinned(node, -1, -1, Vector3(1-r, r*(1-y), r*y), tri_u);
}

Dictionary NBNativeDataInterfaces::sample_skeletal_triangle(Node *node, int surface, int face, const Vector3 &bary) {
    if (surface < 0 || !bary.is_finite() || bary.x < 0 || bary.y < 0 || bary.z < 0 ||
            std::abs(bary.x + bary.y + bary.z - 1.0) > .0001) {
        Dictionary invalid;
        invalid["valid"] = false;
        return invalid;
    }
    return sample_skinned(node,surface,face,bary,0);
}

int NBNativeDataInterfaces::get_bone_count(Node *skeleton_node) {
    if (!skeleton_node || !skeleton_node->has_method("get_bone_count"))
        return 0;
    return int(skeleton_node->call("get_bone_count"));
}

int NBNativeDataInterfaces::find_bone(Node *skeleton_node, const String &bone_name) {
    if (!skeleton_node || !skeleton_node->has_method("find_bone"))
        return -1;
    return int(skeleton_node->call("find_bone", bone_name));
}

Dictionary NBNativeDataInterfaces::sample_skeletal_bone(Node *skeleton_node, int bone_index) {
    Dictionary out;
    out["valid"] = false;
    if (!skeleton_node || !skeleton_node->has_method("get_bone_count") ||
        !skeleton_node->has_method("get_bone_global_pose"))
        return out;
    int cnt = int(skeleton_node->call("get_bone_count"));
    if (bone_index < 0 || bone_index >= cnt)
        return out;
    Transform3D pose = skeleton_node->call("get_bone_global_pose", bone_index);
    Node3D *n3 = Object::cast_to<Node3D>(skeleton_node);
    if (n3) {
        Transform3D wxf = n3->is_inside_tree() ? n3->get_global_transform() : n3->get_transform();
        pose = wxf * pose;
    }
    out["valid"] = true;
    out["position_ue"] = NBNativeValues::godot_to_unreal(pose.origin);
    out["forward_ue"] = NBNativeValues::godot_to_unreal(-pose.basis.get_column(2)).normalized();
    out["up_ue"] = NBNativeValues::godot_to_unreal(pose.basis.get_column(1)).normalized();
    out["rotation"] = pose.basis.get_rotation_quaternion();
    out["bone_index"] = bone_index;
    return out;
}

Dictionary NBNativeDataInterfaces::sample_heightfield(const Ref<Image> &heightmap, const Vector3 &world_pos_ue,
                                                      const Vector3 &origin_ue, const Vector3 &extents_ue) {
    Dictionary out;
    out["valid"] = false;
    if (heightmap.is_null() || heightmap->get_width() < 2 || heightmap->get_height() < 2)
        return out;
    double ex = std::max(1e-4, double(extents_ue.x));
    double ey = std::max(1e-4, double(extents_ue.y));
    double ez = std::max(1e-4, double(extents_ue.z));
    double u = (double(world_pos_ue.x - origin_ue.x) / ex) + 0.5;
    double v = (double(world_pos_ue.y - origin_ue.y) / ey) + 0.5;
    if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0)
        return out;
    int w = heightmap->get_width(), h = heightmap->get_height();
    auto sample_h = [&](double su, double sv) -> double {
        double fx = std::clamp(su, 0.0, 1.0) * double(w - 1);
        double fy = std::clamp(sv, 0.0, 1.0) * double(h - 1);
        int x0 = std::clamp(int(std::floor(fx)), 0, w - 1);
        int y0 = std::clamp(int(std::floor(fy)), 0, h - 1);
        int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
        double tx = fx - x0, ty = fy - y0;
        double h00 = heightmap->get_pixel(x0, y0).r;
        double h10 = heightmap->get_pixel(x1, y0).r;
        double h01 = heightmap->get_pixel(x0, y1).r;
        double h11 = heightmap->get_pixel(x1, y1).r;
        double h0 = h00 + (h10 - h00) * tx;
        double h1 = h01 + (h11 - h01) * tx;
        return double(origin_ue.z) + (h0 + (h1 - h0) * ty) * ez;
    };
    double z_val = sample_h(u, v);
    double du = 1.0 / double(w - 1), dv = 1.0 / double(h - 1);
    double dz_dx = (sample_h(u + du, v) - sample_h(u - du, v)) / (2.0 * du * ex);
    double dz_dy = (sample_h(u, v + dv) - sample_h(u, v - dv)) / (2.0 * dv * ey);
    Vector3 normal_ue = Vector3(-dz_dx, -dz_dy, 1.0).normalized();
    out["valid"] = true;
    out["height_ue"] = z_val;
    out["position_ue"] = Vector3(world_pos_ue.x, world_pos_ue.y, float(z_val));
    out["normal_ue"] = normal_ue;
    return out;
}

PackedFloat32Array NBNativeDataInterfaces::sample_audio_spectrum(Object *spectrum_instance, double freq_min,
                                                                 double freq_max, int resolution) {
    int n = std::clamp(resolution, 1, 512);
    PackedFloat32Array bins;
    bins.resize(n);
    bins.fill(0.0f);
    if (!spectrum_instance || !spectrum_instance->has_method("get_magnitude_for_frequency_range"))
        return bins;
    double f0 = std::max(20.0, freq_min);
    double f1 = std::max(f0 + 1.0, freq_max);
    double step = (f1 - f0) / double(n);
    float *out = bins.ptrw();
    for (int i = 0; i < n; ++i) {
        double lo = f0 + step * double(i);
        double hi = lo + step;
        Variant mag_v = spectrum_instance->call("get_magnitude_for_frequency_range", lo, hi);
        if (mag_v.get_type() == Variant::VECTOR2) {
            Vector2 m = mag_v;
            out[i] = 0.5f * (m.x + m.y);
        }
    }
    return bins;
}

} // namespace godot
