#include "grid_flip.h"
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace godot {
namespace {

void render_call_flip_ext(const Callable &call, bool wait) {
    RenderingServer *rs = RenderingServer::get_singleton();
    if (!rs)
        return;
    if (rs->is_on_render_thread()) {
        call.call();
        return;
    }
    rs->call_on_render_thread(call);
    if (wait)
        rs->force_sync();
}

float point_triangle_dist_sq(const Vector3 &p, const Vector3 &a, const Vector3 &b, const Vector3 &c) {
    Vector3 ab = b - a, ac = c - a, ap = p - a;
    float d1 = ab.dot(ap), d2 = ac.dot(ap);
    if (d1 <= 0.0f && d2 <= 0.0f) return ap.length_squared();
    Vector3 bp = p - b;
    float d3 = ab.dot(bp), d4 = ac.dot(bp);
    if (d3 >= 0.0f && d4 <= d3) return bp.length_squared();
    float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
        float v = d1 / (d1 - d3);
        return (p - (a + ab * v)).length_squared();
    }
    Vector3 cp = p - c;
    float d5 = ab.dot(cp), d6 = ac.dot(cp);
    if (d6 >= 0.0f && d5 <= d6) return cp.length_squared();
    float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
        float w = d2 / (d2 - d6);
        return (p - (a + ac * w)).length_squared();
    }
    float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
        float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return (p - (b + (c - b) * w)).length_squared();
    }
    float denom = 1.0f / std::max(va + vb + vc, 1e-12f);
    float v = vb * denom, w = vc * denom;
    return (p - (a + ab * v + ac * w)).length_squared();
}

// 6 tetrahedra decomposition of a unit cube (corners 0..7: bit0=x, bit1=y, bit2=z)
constexpr int kCubeTets[6][4] = {
    {0, 5, 1, 6},
    {0, 1, 2, 6},
    {0, 2, 3, 6},
    {0, 3, 7, 6},
    {0, 7, 4, 6},
    {0, 4, 5, 6},
};

Vector3 interp_iso(const Vector3 &p0, const Vector3 &p1, float v0, float v1, float iso) {
    float dv = v1 - v0;
    float t = (std::abs(dv) > 1e-6f) ? std::clamp((iso - v0) / dv, 0.0f, 1.0f) : 0.5f;
    return p0.lerp(p1, t);
}

void polygonize_tet(const Vector3 p[4], const float v[4], float iso,
                    PackedVector3Array &verts) {
    int inside[4], outside[4];
    int ni = 0, no = 0;
    for (int i = 0; i < 4; ++i) {
        if (v[i] >= iso) inside[ni++] = i;
        else outside[no++] = i;
    }
    if (ni == 0 || ni == 4)
        return;
    if (ni == 1) {
        int a = inside[0], b = outside[0], c = outside[1], d = outside[2];
        verts.append(interp_iso(p[a], p[b], v[a], v[b], iso));
        verts.append(interp_iso(p[a], p[c], v[a], v[c], iso));
        verts.append(interp_iso(p[a], p[d], v[a], v[d], iso));
    } else if (ni == 3) {
        int a = outside[0], b = inside[0], c = inside[1], d = inside[2];
        verts.append(interp_iso(p[a], p[b], v[a], v[b], iso));
        verts.append(interp_iso(p[a], p[d], v[a], v[d], iso));
        verts.append(interp_iso(p[a], p[c], v[a], v[c], iso));
    } else {
        int i0 = inside[0], i1 = inside[1], o0 = outside[0], o1 = outside[1];
        Vector3 e00 = interp_iso(p[i0], p[o0], v[i0], v[o0], iso);
        Vector3 e01 = interp_iso(p[i0], p[o1], v[i0], v[o1], iso);
        Vector3 e10 = interp_iso(p[i1], p[o0], v[i1], v[o0], iso);
        Vector3 e11 = interp_iso(p[i1], p[o1], v[i1], v[o1], iso);
        verts.append(e00); verts.append(e01); verts.append(e11);
        verts.append(e00); verts.append(e11); verts.append(e10);
    }
}

} // namespace

namespace nbflip {

void Execution::set_mesh_colliders(const Array &mesh_entries) {
    int64_t cells = int64_t(grid_size.x) * grid_size.y * grid_size.z;
    if (cells <= 0)
        return;
    pending_mesh_sdf.resize(cells * 4);
    for (int64_t ci = 0; ci < cells; ++ci) {
        pending_mesh_sdf.set(ci * 4 + 0, 0.0f);
        pending_mesh_sdf.set(ci * 4 + 1, 0.0f);
        pending_mesh_sdf.set(ci * 4 + 2, 0.0f);
        pending_mesh_sdf.set(ci * 4 + 3, 1e6f);
    }
    Vector3 bsize = bounds_max - bounds_min;
    Vector3 cell_size(bsize.x / std::max(grid_size.x, 1),
                      bsize.y / std::max(grid_size.y, 1),
                      bsize.z / std::max(grid_size.z, 1));
    float shell_r = std::max({cell_size.x, cell_size.y, cell_size.z}) * 0.75f;
    float shell_r_sq = shell_r * shell_r;

    for (int e = 0; e < mesh_entries.size(); ++e) {
        if (mesh_entries[e].get_type() != Variant::DICTIONARY)
            continue;
        Dictionary entry = mesh_entries[e];
        Ref<Mesh> mesh = entry.get("mesh", Variant());
        if (mesh.is_null())
            continue;
        Transform3D xform = entry.get("transform", Transform3D());
        Vector3 vel = entry.get("velocity", Vector3());
        PackedVector3Array faces = mesh->get_faces();
        int tri_count = faces.size() / 3;
        for (int t = 0; t < tri_count; ++t) {
            Vector3 a = xform.xform(faces[t * 3 + 0]);
            Vector3 b = xform.xform(faces[t * 3 + 1]);
            Vector3 c = xform.xform(faces[t * 3 + 2]);
            Vector3 tmin(std::min({a.x, b.x, c.x}) - shell_r,
                         std::min({a.y, b.y, c.y}) - shell_r,
                         std::min({a.z, b.z, c.z}) - shell_r);
            Vector3 tmax(std::max({a.x, b.x, c.x}) + shell_r,
                         std::max({a.y, b.y, c.y}) + shell_r,
                         std::max({a.z, b.z, c.z}) + shell_r);
            int x0 = std::clamp(int(std::floor((tmin.x - bounds_min.x) / std::max(cell_size.x, 1e-5f))), 0, grid_size.x - 1);
            int y0 = std::clamp(int(std::floor((tmin.y - bounds_min.y) / std::max(cell_size.y, 1e-5f))), 0, grid_size.y - 1);
            int z0 = std::clamp(int(std::floor((tmin.z - bounds_min.z) / std::max(cell_size.z, 1e-5f))), 0, grid_size.z - 1);
            int x1 = std::clamp(int(std::ceil((tmax.x - bounds_min.x) / std::max(cell_size.x, 1e-5f))), 0, grid_size.x - 1);
            int y1 = std::clamp(int(std::ceil((tmax.y - bounds_min.y) / std::max(cell_size.y, 1e-5f))), 0, grid_size.y - 1);
            int z1 = std::clamp(int(std::ceil((tmax.z - bounds_min.z) / std::max(cell_size.z, 1e-5f))), 0, grid_size.z - 1);
            for (int iz = z0; iz <= z1; ++iz) {
                for (int iy = y0; iy <= y1; ++iy) {
                    for (int ix = x0; ix <= x1; ++ix) {
                        Vector3 wp(bounds_min.x + (float(ix) + 0.5f) * cell_size.x,
                                   bounds_min.y + (float(iy) + 0.5f) * cell_size.y,
                                   bounds_min.z + (float(iz) + 0.5f) * cell_size.z);
                        float d2 = point_triangle_dist_sq(wp, a, b, c);
                        if (d2 <= shell_r_sq) {
                            float sd = std::sqrt(d2) - shell_r;
                            int64_t cell = ix + int64_t(grid_size.x) * (iy + int64_t(grid_size.y) * iz);
                            if (sd < pending_mesh_sdf[cell * 4 + 3]) {
                                pending_mesh_sdf.set(cell * 4 + 0, float(vel.x));
                                pending_mesh_sdf.set(cell * 4 + 1, float(vel.y));
                                pending_mesh_sdf.set(cell * 4 + 2, float(vel.z));
                                pending_mesh_sdf.set(cell * 4 + 3, sd);
                            }
                        }
                    }
                }
            }
        }
    }
    mesh_sdf_dirty = true;
}

Ref<ArrayMesh> Execution::extract_surface_mesh(RenderingDevice *rd, float iso_level) const {
    Ref<ArrayMesh> out;
    out.instantiate();
    if (!rd || !p2g_accum_buf.is_valid())
        return out;
    int sx = grid_size.x, sy = grid_size.y, sz = grid_size.z;
    int64_t cells = int64_t(sx) * sy * sz;
    if (sx < 2 || sy < 2 || sz < 2)
        return out;
    PackedInt32Array raw = rd->buffer_get_data(p2g_accum_buf).to_int32_array();
    if (raw.size() < cells * 4)
        return out;

    // 1. Extract scalar density field + 1-pass 3x3x3 box smooth for organic liquid surface
    std::vector<float> field(size_t(cells), 0.0f);
    std::vector<float> smooth(size_t(cells), 0.0f);
    for (int64_t i = 0; i < cells; ++i)
        field[size_t(i)] = std::min(float(raw[i * 4 + 3]) / 4096.0f, 2.0f);

    auto at = [&](const std::vector<float> &f, int x, int y, int z) -> float {
        x = std::clamp(x, 0, sx - 1);
        y = std::clamp(y, 0, sy - 1);
        z = std::clamp(z, 0, sz - 1);
        return f[size_t(x + sx * (y + sy * z))];
    };
    for (int z = 0; z < sz; ++z) {
        for (int y = 0; y < sy; ++y) {
            for (int x = 0; x < sx; ++x) {
                float sum = 0.0f;
                for (int dz = -1; dz <= 1; ++dz)
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx)
                            sum += at(field, x + dx, y + dy, z + dz);
                smooth[size_t(x + sx * (y + sy * z))] = sum / 27.0f;
            }
        }
    }

    // 2. Marching Tetrahedra iso-surface extraction
    Vector3 bsize = bounds_max - bounds_min;
    Vector3 step(bsize.x / float(sx), bsize.y / float(sy), bsize.z / float(sz));
    PackedVector3Array verts;
    for (int z = 0; z < sz - 1; ++z) {
        for (int y = 0; y < sy - 1; ++y) {
            for (int x = 0; x < sx - 1; ++x) {
                Vector3 cp[8];
                float cv[8];
                bool any_in = false, any_out = false;
                for (int c = 0; c < 8; ++c) {
                    int cx = x + (c & 1);
                    int cy = y + ((c >> 1) & 1);
                    int cz = z + ((c >> 2) & 1);
                    cp[c] = bounds_min + Vector3((float(cx) + 0.5f) * step.x,
                                                 (float(cy) + 0.5f) * step.y,
                                                 (float(cz) + 0.5f) * step.z);
                    cv[c] = at(smooth, cx, cy, cz);
                    if (cv[c] >= iso_level) any_in = true;
                    else any_out = true;
                }
                if (!any_in || !any_out)
                    continue;
                for (int t = 0; t < 6; ++t) {
                    Vector3 tp[4];
                    float tv[4];
                    for (int k = 0; k < 4; ++k) {
                        tp[k] = cp[kCubeTets[t][k]];
                        tv[k] = cv[kCubeTets[t][k]];
                    }
                    polygonize_tet(tp, tv, iso_level, verts);
                }
            }
        }
    }
    if (verts.is_empty())
        return out;

    // 3. Smooth analytical gradient normals from the 3D scalar field
    PackedVector3Array normals;
    normals.resize(verts.size());
    for (int64_t i = 0; i < verts.size(); ++i) {
        Vector3 uvw = (verts[i] - bounds_min) / Vector3(std::max(bsize.x, 1e-5f), std::max(bsize.y, 1e-5f), std::max(bsize.z, 1e-5f));
        int gx = int(std::round(uvw.x * float(sx) - 0.5f));
        int gy = int(std::round(uvw.y * float(sy) - 0.5f));
        int gz = int(std::round(uvw.z * float(sz) - 0.5f));
        Vector3 grad(at(smooth, gx + 1, gy, gz) - at(smooth, gx - 1, gy, gz),
                     at(smooth, gx, gy + 1, gz) - at(smooth, gx, gy - 1, gz),
                     at(smooth, gx, gy, gz + 1) - at(smooth, gx, gy, gz - 1));
        Vector3 n = (-grad).normalized();
        if (n.length_squared() < 0.01f)
            n = Vector3(0.0f, 1.0f, 0.0f);
        normals.set(i, n);
    }

    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = verts;
    arrays[Mesh::ARRAY_NORMAL] = normals;
    out->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
    return out;
}

} // namespace nbflip

void NBNativeFLIPFluid::update_mesh_colliders(Ref<NBNativeFLIPFluid> job, Array mesh_entries) {
    job->execution.set_mesh_colliders(mesh_entries);
}

void NBNativeFLIPFluid::set_mesh_colliders(const Array &mesh_entries) {
    if (!use_render_thread && local_rd) {
        execution.set_mesh_colliders(mesh_entries);
        return;
    }
    render_call_flip_ext(callable_mp_static(&NBNativeFLIPFluid::update_mesh_colliders)
                             .bind(Ref<NBNativeFLIPFluid>(this), mesh_entries.duplicate(true)),
                         false);
}

void NBNativeFLIPFluid::extract_mesh_rt(Ref<NBNativeFLIPFluid> job, float iso_level, Dictionary receipt) {
    receipt["mesh"] = job->execution.extract_surface_mesh(RenderingServer::get_singleton()->get_rendering_device(), iso_level);
}

Ref<ArrayMesh> NBNativeFLIPFluid::extract_surface_mesh(float iso_level) {
    if (!use_render_thread && local_rd)
        return execution.extract_surface_mesh(local_rd, iso_level);
    Dictionary receipt;
    render_call_flip_ext(callable_mp_static(&NBNativeFLIPFluid::extract_mesh_rt)
                             .bind(Ref<NBNativeFLIPFluid>(this), iso_level, receipt),
                         true);
    return receipt.get("mesh", Ref<ArrayMesh>());
}

} // namespace godot
