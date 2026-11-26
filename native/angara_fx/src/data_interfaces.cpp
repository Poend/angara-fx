#include "data_interfaces.h"
#include "value_evaluator.h"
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
            if (area <= 1e-10)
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
    double su = std::sqrt(std::clamp(u, 0.0, 1.0));
    double b0 = 1.0 - su;
    double b1 = su * (1.0 - std::clamp(v, 0.0, 1.0));
    double b2 = su * std::clamp(v, 0.0, 1.0);

    Vector3 pos_g = tri.p[0] * b0 + tri.p[1] * b1 + tri.p[2] * b2;
    Vector3 nrm_g = (tri.n[0] * b0 + tri.n[1] * b1 + tri.n[2] * b2).normalized();
    Vector2 uv = tri.uv[0] * b0 + tri.uv[1] * b1 + tri.uv[2] * b2;

    out["valid"] = true;
    out["position_ue"] = NBNativeValues::godot_to_unreal(pos_g);
    out["normal_ue"] = NBNativeValues::godot_to_unreal(nrm_g).normalized();
    out["uv"] = uv;
    out["triangle_index"] = ti;
    return out;
}

Dictionary NBNativeDataInterfaces::sample_spline(Object *spline_obj, double u) {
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
        if (auto *n3d = Object::cast_to<Node3D>(spline_obj)) {
            world_xform = n3d->is_inside_tree() ? n3d->get_global_transform() : n3d->get_transform();
            has_xform = true;
        }
    }
    if (!curve || !curve->is_class("Curve3D"))
        return out;

    double baked_len = double(curve->call("get_baked_length"));
    if (baked_len <= 1e-6)
        return out;
    double cu = std::clamp(u, 0.0, 1.0);
    double offset = cu * baked_len;
    Transform3D sample_xf = curve->call("sample_baked_with_rotation", offset, true, true);
    Vector3 pos_g = sample_xf.origin;
    Vector3 tangent_g = -sample_xf.basis.get_column(2); // Godot forward is -Z
    Vector3 up_g = sample_xf.basis.get_column(1);
    if (tangent_g.length_squared() < 1e-8) {
        double eps = std::min(baked_len * 0.005, 0.01);
        Vector3 p0 = curve->call("sample_baked", std::max(0.0, offset - eps));
        Vector3 p1 = curve->call("sample_baked", std::min(baked_len, offset + eps));
        tangent_g = (p1 - p0).length_squared() > 1e-10 ? (p1 - p0).normalized() : Vector3(0, 0, -1);
    } else {
        tangent_g.normalize();
    }
    if (has_xform) {
        pos_g = world_xform.xform(pos_g);
        tangent_g = world_xform.basis.xform(tangent_g).normalized();
        up_g = world_xform.basis.xform(up_g).normalized();
    }

    out["valid"] = true;
    out["position_ue"] = NBNativeValues::godot_to_unreal(pos_g);
    out["tangent_ue"] = NBNativeValues::godot_to_unreal(tangent_g).normalized();
    out["up_ue"] = NBNativeValues::godot_to_unreal(up_g).normalized();
    out["length_cm"] = baked_len * 100.0;
    return out;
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
