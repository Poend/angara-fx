#include "renderer_geometry.h"
#include "material_programs.h"
#include "material_compiler.h"
#include "renderer_filter.h"
#include "value_evaluator.h"
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/multi_mesh_instance3d.hpp>
#include <godot_cpp/classes/multi_mesh.hpp>
#include <godot_cpp/classes/quad_mesh.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <cmath>
#include <algorithm>
namespace godot {
namespace {
// Upgrade only compiler-generated surface clones from older sealed imports.
// The prepass must execute the offset even when no pixels are alpha-tested.
void bind_opaque_depth(const Ref<ShaderMaterial> &material) {
    if (!material->has_meta("angara_fx_material_program"))
        return;
    Ref<Shader> source = material->get_shader();
    if (source.is_null())
        return;
    String code = source->get_code();
    const String marker = "float nb_pdo = ";
    if (!code.contains(marker) || code.contains("ALPHA_SCISSOR_THRESHOLD") || code.contains("ALPHA ="))
        return;
    Dictionary program = material->get_meta("angara_fx_material_program");
    Ref<Resource> graph = program.get("graph", Variant());
    if (graph.is_null() || program.get("shader_sha256", Variant()) != Variant(NBNativeMaterialPrograms::shader_code_sha256(source)))
        return;
    Dictionary properties = graph->get("material_properties");
    if (String(properties.get("BlendMode", "BLEND_Opaque")) != "BLEND_Opaque" ||
        String(properties.get("MaterialDomain", "MD_Surface")) != "MD_Surface")
        return;
    code = code.replace(marker, "ALPHA = 1.0; ALPHA_SCISSOR_THRESHOLD = 0.5;\n\tfloat nb_pdo = ");
    Ref<Shader> revised;
    revised.instantiate();
    revised->set_code(code);
    material->set_shader(revised);
    program = program.duplicate();
    program["shader_sha256"] = code.sha256_text();
    material->set_meta("angara_fx_material_program", program);
}

// Opaque and masked sprites bypass the compositor. Rebuild their sealed
// spatial material with the same source sampler checks as the native pass.
void bind_sprite_view(const Ref<ShaderMaterial> &material) {
    if (material.is_null() || !material->has_meta("angara_fx_material_program"))
        return;
    Ref<Shader> source = material->get_shader();
    if (source.is_null() || !source->get_code().contains("filter_linear_mipmap_anisotropic"))
        return;
    Dictionary program = material->get_meta("angara_fx_material_program");
    Ref<Resource> graph = program.get("graph", Variant());
    if (graph.is_null() || program.get("shader_sha256", Variant()) != Variant(NBNativeMaterialPrograms::shader_code_sha256(source)))
        return;
    const String blend = Dictionary(graph->get("material_properties")).get("BlendMode", "BLEND_Opaque");
    if (blend != "BLEND_Masked" && blend != "BLEND_Opaque")
        return;
    Dictionary opts;
    opts["embedded"] = true;
    opts["spatial_sprite"] = true;
    opts["values"] = NBNativeMaterialPrograms::current_values(material);
    opts["native_texture_formats"] = program.get("native_texture_formats", Dictionary());
    const Dictionary rebuilt = NBNativeMaterialCompiler::compile(graph, Dictionary(), opts, Dictionary());
    const String code = rebuilt.get("shader_code", "");
    if (!code.contains("nb_view_bias_") || !Array(rebuilt.get("diagnostics", Array())).is_empty())
        return;
    Ref<Shader> revised;
    revised.instantiate();
    revised->set_code(code);
    material->set_shader(revised);
    program = program.duplicate();
    program["shader_sha256"] = code.sha256_text();
    material->set_meta("angara_fx_material_program", program);
}

// NiagaraMeshVertexFactory.ush uses ParticleToWorldNoScale for the whole
// tangent frame. The compositor already does this in particle_rotation().
// Specialize the sealed spatial material clone here, where the renderer kind
// is known, so existing imports and newly compiled graphs use the same basis.
void bind_mesh_frame(Node3D *host, const Ref<ShaderMaterial> &material) {
    if (material.is_null() || !material->has_meta("angara_fx_material_program"))
        return;
    Ref<Shader> source = material->get_shader();
    if (source.is_null())
        return;
    Dictionary program = material->get_meta("angara_fx_material_program");
    Ref<Resource> graph = program.get("graph", Variant());
    if (graph.is_null() || program.get("shader_sha256", Variant()) != Variant(NBNativeMaterialPrograms::shader_code_sha256(source)))
        return;
    const String blend = Dictionary(graph->get("material_properties")).get("BlendMode", "BLEND_Opaque");
    String code = source->get_code();
    // Existing sealed mesh draws carry the previously emitted Transform
    // basis. Only patch the generated expression, never the normal map path.
    const String original = code;
    code = code.replace("mat3(nb_view_tangent, nb_view_binormal, nb_view_normal)",
                        "mat3(nb_view_tangent, (nb_renderer_kind == 3 ? -nb_view_binormal : nb_view_binormal), nb_view_normal)");
    // Legacy sealed mesh programs normalized the interpolated cross product.
    // UE assembles the signed basis first, then normalizes the transformed vector.
    code = code.replace("#define nb_view_binormal nb_reconstruct_binormal(nb_view_normal, nb_view_tangent_packed)",
                        "#define nb_view_binormal (cross(nb_view_normal, nb_view_tangent_packed.xyz) * nb_view_tangent_packed.w)");
    // Apply the same per-vertex projection as CalculateTangentToLocal on
    // legacy mesh programs. A newly compiled program already projects X.
    code = code.replace("nb_view_tangent_packed = vec4(nb_vt, nb_vb_sign);",
                        "nb_view_tangent_packed = vec4(cross(cross(nb_view_normal, nb_vt), nb_view_normal), nb_vb_sign);");
    // Upgrade the exact generated helper on sealed imports only.
    if (code.contains("vec3 nb_reconstruct_scene_world_normal(")) {
        const String legacy = "\tif (raw_d <= 0.000001 || raw_d >= 0.999999) {\n\t\treturn vec3(0.0);\n\t}\n";
        if (code.contains(legacy)) {
            code = code.replace(legacy, "\tif (raw_d == 0.0) return vec3(-1.0);\n");
        }
    }
    if (code != original) {
        Ref<Shader> revised;
        revised.instantiate();
        revised->set_code(code);
        material->set_shader(revised);
        program = program.duplicate();
        program["shader_sha256"] = code.sha256_text();
        material->set_meta("angara_fx_material_program", program);
    }
    if (blend != "BLEND_Masked" && blend != "BLEND_Opaque")
        return;
    // Older sealed mesh shaders used derivatives for an unwired UE MipLevel.
    // Reuse the graph compiler so the requested level is relative to the
    // resident view, including when the bound texture is already a mip tail.
    bool explicit_level = false;
    bool local_transform = false;
    if (!String(graph->get("source_manifest")).is_empty() &&
        (code.contains("uniform sampler2D ") || code.contains("nb_to_godot_direction"))) {
        for (const Variant &raw : Array(graph->get("nodes"))) {
            const Dictionary node = raw;
            const Dictionary props = node.get("properties", Dictionary());
            // Older programs conflated component and instance space and
            // treated an omitted TransformPosition target as World.
            explicit_level |= props.get("MipValueMode", "") == Variant("TMVM_MipLevel");
            if (node.get("op", "") == Variant("TransformPosition")) {
                local_transform |= props.get("TransformType", "TRANSFORMPOSSOURCE_Local") == Variant("TRANSFORMPOSSOURCE_Local") ||
                                   props.get("TransformSourceType", "TRANSFORMPOSSOURCE_Local") == Variant("TRANSFORMPOSSOURCE_Local");
            } else if (node.get("op", "") == Variant("Transform")) {
                local_transform |= props.get("TransformType", "") == Variant("TRANSFORM_Local") ||
                                   props.get("TransformSourceType", "") == Variant("TRANSFORMSOURCE_Local");
            }
        }
    }
    if (explicit_level || (local_transform && !code.contains("uniform bool nb_has_component_transform")) ||
        code.contains("uniform samplerCube ")) {
        Dictionary opts;
        // renderer_composite binds a sliced texture to opaque mesh instances.
        // Its mip zero already includes the current residency offset.
        opts["embedded"] = true;
        opts["implicit_fresnel_pixel_normal"] = true;
        opts["batch"] = false;
        if (host->is_inside_tree() && host->get_viewport())
            opts["spatial_anisotropy"] = 1 << int(host->get_viewport()->get_anisotropic_filtering_level());
        opts["values"] = NBNativeMaterialPrograms::current_values(material);
        opts["native_texture_formats"] = program.get("native_texture_formats", Dictionary());
        Dictionary rebuilt = NBNativeMaterialCompiler::compile(graph, Dictionary(), opts, Dictionary());
        String candidate = rebuilt.get("shader_code", "");
        if (!candidate.is_empty() && Array(rebuilt.get("diagnostics", Array())).is_empty() &&
            (!explicit_level || candidate.contains("textureLod(")))
            code = candidate;
    }
    const String start = "void vertex() {";
    if (!code.contains(start))
        return;
    // UE's tangent Y is the negative of the imported Godot binormal.
    // BumpOffset already handles the sign on its own view-space projection.
    String updated = code.replace("+ nb_view_binormal * (", "- nb_view_binormal * (")
                         .replace("(nb_nol * (1.0 - METALLIC) / PI)", "(nb_nol / PI)")
                         .replace("MODEL_NORMAL_MATRIX * NORMAL", "nb_mesh_rotation * NORMAL")
                         .replace("MODELVIEW_NORMAL_MATRIX * NORMAL", "nb_mesh_view_rotation * NORMAL")
                         .replace("(MODELVIEW_MATRIX * vec4(TANGENT,0.0)).xyz", "nb_mesh_view_rotation * TANGENT")
                         .replace("(MODELVIEW_MATRIX * vec4(BINORMAL,0.0)).xyz", "nb_mesh_view_rotation * BINORMAL");
    // Sealed mesh graphs predate the full signed range in GetAnisotropicRoughness.
    // Match the freshly generated light function and its scale-free tangent.
    if (updated.contains("varying float nb_mat_anisotropy;") && updated.contains("#define nb_view_tangent ")) {
        updated = updated.replace("clamp(nb_mat_anisotropy, -0.99, 0.99)", "clamp(nb_mat_anisotropy, -1.0, 1.0)")
                          .replace("abs(nb_aniso) > 0.0001", "nb_aniso != 0.0");
        if (!updated.contains("nb_mat_tangent = nb_view_tangent;"))
            updated = updated.replace("nb_mat_tangent = TANGENT;", "nb_mat_tangent = TANGENT; if (nb_renderer_kind == 3) { nb_mat_tangent = nb_view_tangent; }");
    }
    // MaterialTemplate.ush applies TwoSidedSign to the transformed world normal.
    // Our explicit tangent frame bypasses the spatial shader's default backface normal.
    if (code.contains("cull_disabled"))
        updated = updated.replace("NORMAL = normalize(nb_view_tangent *",
                                  "NORMAL = (FRONT_FACING ? 1.0 : -1.0) * normalize(nb_view_tangent *");
    // NiagaraMeshVertexFactory strips scale from every particle basis axis
    // before transforming TangentZ, including when the Normal input is open.
    // Pass the same basis to direct lighting as to vertex normal expressions.
    const bool implicit_normal = updated.contains("void light() {") && updated.contains("dot(NORMAL, LIGHT)") &&
                                 !updated.contains("NORMAL = ") && !updated.contains("NORMAL_MAP = ") &&
                                 !updated.contains("varying vec3 nb_mesh_lighting_normal;");
    if (implicit_normal) {
        const String sign = code.contains("cull_disabled") ? "(FRONT_FACING ? 1.0 : -1.0) * " : "";
        updated = updated.replace(start, String("varying vec3 nb_mesh_lighting_normal;\n") + start)
                      .replace("void fragment() {", String("void fragment() {\n    NORMAL = ") + sign +
                                                        String("normalize(nb_mesh_lighting_normal);"));
    }
    // Only sealed lit materials with a connected pixel normal use the camera
    // pass. AO belongs on base-pass emission, before direct lighting.
    const bool screen_ao = updated.contains("vec3 nb_pixel_world_normal =") &&
                           updated.contains("EMISSION = ") && updated.contains("void light()") &&
                           host->has_method("_bind_masked_occlusion");
    // Spatial samplers inherit the viewport limit. For a material asking for
    // twice that limit, split only the elongated part of the normal footprint.
    // Evaluate gradients before branching so both normal passes see helper lanes.
    if (updated.contains("nb_split_normal_sample(")) {
        updated = updated.replace(start, String(R"NB(
vec4 nb_split_normal_sample(sampler2D src, vec2 coords, float limit) {
    vec2 dims = vec2(textureSize(src, 0));
    vec2 dx = dFdx(coords), dy = dFdy(coords);
    vec2 a = dx * dims, b = dy * dims;
    float xx = dot(a,a), xy = dot(a,b), yy = dot(b,b);
    float major2 = 0.5 * (xx + yy + length(vec2(xx-yy, 2.0*xy)));
    float area = abs(a.x*b.y - a.y*b.x);
    if (major2 <= limit * max(sqrt(major2), area)) {
        return textureGrad(src, coords, dx, dy);
    }
    vec2 axis = normalize(xx >= yy ? vec2(major2-yy,xy) : vec2(xy,major2-xx));
    vec2 along = dx * axis.x + dy * axis.y;
    vec2 across = dy * axis.x - dx * axis.y;
    return 0.5 * (textureGrad(src, coords - along * 0.25, along * 0.5, across) +
                  textureGrad(src, coords + along * 0.25, along * 0.5, across));
}
)NB") + start);
    }
    if (screen_ao) {
        updated = updated.replace(start, "uniform sampler2D nb_base_ao : hint_default_white, filter_nearest, repeat_disable;\n" + start)
                         .replace("EMISSION = ", "EMISSION = textureLod(nb_base_ao, SCREEN_UV, 0.0).r * ");
    }
    if (updated == source->get_code())
        return;
    updated = updated.replace(start, start + String(R"NB(
    mat3 nb_mesh_rotation = mat3(MODEL_MATRIX);
    for (int axis = 0; axis < 3; ++axis) {
        vec3 basis_axis = nb_mesh_rotation[axis];
        nb_mesh_rotation[axis] = basis_axis * inversesqrt(max(dot(basis_axis, basis_axis), 1e-30));
    }
    mat3 nb_mesh_view_rotation = mat3(VIEW_MATRIX) * nb_mesh_rotation;)NB") +
                        (implicit_normal ? String("\n    nb_mesh_lighting_normal = nb_mesh_view_rotation * NORMAL;")
                                         : String()));
    Ref<Shader> shader;
    shader.instantiate();
    shader->set_code(updated);
    material->set_shader(shader);
    // The old serialized material has no entry for this new parameter.
    if (updated.contains("uniform bool nb_has_component_transform")) {
        material->set_shader_parameter("nb_has_component_transform", false);
        material->set_shader_parameter("nb_component_to_world", Transform3D());
    }
    if (screen_ao)
        host->call("_bind_masked_occlusion", material);
    Dictionary local = program.duplicate();
    local["shader_sha256"] = updated.sha256_text();
    material->set_meta("angara_fx_material_program", local);
}

static inline uint64_t make_edge_key(int32_t a, int32_t b) {
    const uint32_t lo = static_cast<uint32_t>(a < b ? a : b);
    const uint32_t hi = static_cast<uint32_t>(a < b ? b : a);
    return (uint64_t(lo) << 32) | uint64_t(hi);
}

static inline uint64_t hash_pos_key(const Vector3 &p) {
    const int64_t ix = static_cast<int64_t>(std::llround(double(p.x) * 2000.0));
    const int64_t iy = static_cast<int64_t>(std::llround(double(p.y) * 2000.0));
    const int64_t iz = static_cast<int64_t>(std::llround(double(p.z) * 2000.0));
    uint64_t h = static_cast<uint64_t>(ix) * 73856093ULL;
    h ^= static_cast<uint64_t>(iy) * 19349663ULL;
    h ^= static_cast<uint64_t>(iz) * 83492791ULL;
    return h;
}

static bool collapse_preserves_mesh(int32_t a, int32_t b, const Vector3 *vp, const Vector2 *uvp, bool has_uv,
                                    const std::vector<int32_t> &tris, const std::vector<int32_t> &v_off,
                                    const std::vector<int32_t> &v_adj) {
    const int32_t start = v_off[static_cast<size_t>(a)];
    const int32_t end = v_off[static_cast<size_t>(a + 1)];
    for (int32_t k = start; k < end; ++k) {
        const int32_t ti = v_adj[static_cast<size_t>(k)];
        const int32_t i0 = tris[static_cast<size_t>(ti) * 3 + 0];
        const int32_t i1 = tris[static_cast<size_t>(ti) * 3 + 1];
        const int32_t i2 = tris[static_cast<size_t>(ti) * 3 + 2];
        if (i0 == b || i1 == b || i2 == b)
            continue;
        const Vector3 &p0 = vp[i0], &p1 = vp[i1], &p2 = vp[i2];
        const Vector3 c_old = (p1 - p0).cross(p2 - p0);
        const float old_l2 = float(c_old.length_squared());
        const Vector3 &n0 = (i0 == a) ? vp[b] : p0;
        const Vector3 &n1 = (i1 == a) ? vp[b] : p1;
        const Vector3 &n2 = (i2 == a) ? vp[b] : p2;
        const Vector3 c_new = (n1 - n0).cross(n2 - n0);
        const float new_l2 = float(c_new.length_squared());
        if (new_l2 < 1e-14f)
            return false;
        if (old_l2 > 1e-14f) {
            const float cos_a = float(c_old.dot(c_new)) / std::sqrt(old_l2 * new_l2);
            if (cos_a < 0.45f)
                return false;
        }
        if (has_uv) {
            const Vector2 &u0 = uvp[i0], &u1 = uvp[i1], &u2 = uvp[i2];
            const float uv_old = float((u1.x - u0.x) * (u2.y - u0.y) - (u1.y - u0.y) * (u2.x - u0.x));
            const Vector2 &nu0 = (i0 == a) ? uvp[b] : u0;
            const Vector2 &nu1 = (i1 == a) ? uvp[b] : u1;
            const Vector2 &nu2 = (i2 == a) ? uvp[b] : u2;
            const float uv_new = float((nu1.x - nu0.x) * (nu2.y - nu0.y) - (nu1.y - nu0.y) * (nu2.x - nu0.x));
            if ((uv_old > 1e-10f && uv_new <= 1e-10f) || (uv_old < -1e-10f && uv_new >= -1e-10f))
                return false;
        }
    }
    return true;
}

// Topology-preserving, UV-seam-safe, normal-flip-guarded progressive edge-collapse decimator.
// Produces progressive LOD index buffers without holes, jagged seams, or flattened silhouettes.
static void build_progressive_lods(const PackedVector3Array &verts, const PackedVector3Array &normals,
                                   const PackedVector2Array &uvs, const PackedInt32Array &indices, float diag,
                                   Dictionary &out_lods) {
    const int64_t vc = verts.size();
    const int64_t ic = indices.size();
    if (vc <= 0 || ic < 12)
        return;
    const Vector3 *vp = verts.ptr();
    const bool has_uv = (uvs.size() == vc);
    const Vector2 *uvp = has_uv ? uvs.ptr() : nullptr;

    std::vector<Vector3> nrm;
    nrm.resize(static_cast<size_t>(vc), Vector3(0, 0, 0));
    if (normals.size() == vc) {
        const Vector3 *np = normals.ptr();
        for (int64_t i = 0; i < vc; ++i)
            nrm[static_cast<size_t>(i)] = np[i].length_squared() > 1e-10f ? np[i].normalized() : Vector3(0, 1, 0);
    } else {
        const int32_t *ip = indices.ptr();
        for (int64_t t = 0; t + 2 < ic; t += 3) {
            const int32_t a = ip[t], b = ip[t + 1], c = ip[t + 2];
            if (a < 0 || a >= vc || b < 0 || b >= vc || c < 0 || c >= vc)
                continue;
            Vector3 fn = (vp[b] - vp[a]).cross(vp[c] - vp[a]);
            nrm[static_cast<size_t>(a)] += fn;
            nrm[static_cast<size_t>(b)] += fn;
            nrm[static_cast<size_t>(c)] += fn;
        }
        for (int64_t i = 0; i < vc; ++i)
            nrm[static_cast<size_t>(i)] =
                nrm[static_cast<size_t>(i)].length_squared() > 1e-10f ? nrm[static_cast<size_t>(i)].normalized() : Vector3(0, 1, 0);
    }

    std::vector<int32_t> tris;
    tris.reserve(static_cast<size_t>(ic));
    const int32_t *ip = indices.ptr();
    for (int64_t t = 0; t + 2 < ic; t += 3) {
        const int32_t a = ip[t], b = ip[t + 1], c = ip[t + 2];
        if (a >= 0 && a < vc && b >= 0 && b < vc && c >= 0 && c < vc && a != b && b != c && c != a) {
            tris.push_back(a);
            tris.push_back(b);
            tris.push_back(c);
        }
    }
    const int64_t orig_tris = static_cast<int64_t>(tris.size()) / 3;
    if (orig_tris <= 4096)
        return;

    struct TargetSpec {
        float ratio;
        float err_mul;
    };
    const TargetSpec targets[3] = {{0.25f, 0.020f}, {0.10f, 0.055f}, {0.05f, 0.130f}};
    int next_target = 0;
    int64_t prev_emitted_tris = orig_tris;

    std::vector<int32_t> v_cnt, v_off, v_adj, remap, seam_partner;
    std::vector<uint8_t> is_border, locked;
    v_cnt.resize(static_cast<size_t>(vc));
    v_off.resize(static_cast<size_t>(vc) + 1);
    remap.resize(static_cast<size_t>(vc));
    seam_partner.resize(static_cast<size_t>(vc));
    is_border.resize(static_cast<size_t>(vc));
    locked.resize(static_cast<size_t>(vc));

    struct Candidate {
        int32_t a, b;
        int32_t pa, pb;
        float cost;
    };
    std::vector<Candidate> cands;
    std::vector<int32_t> next_tris;
    const float uv_weight = diag * diag * 0.04f;

    for (int pass = 0; pass < 36 && next_target < 3; ++pass) {
        const int64_t cur_tris = static_cast<int64_t>(tris.size()) / 3;
        while (next_target < 3) {
            const int64_t tgt_tris = std::max<int64_t>(1024, static_cast<int64_t>(double(orig_tris) * targets[next_target].ratio));
            if (cur_tris > tgt_tris)
                break;
            if (cur_tris < (prev_emitted_tris * 85) / 100) {
                PackedInt32Array li;
                li.resize(static_cast<int64_t>(tris.size()));
                std::memcpy(li.ptrw(), tris.data(), tris.size() * sizeof(int32_t));
                out_lods[double(diag * targets[next_target].err_mul)] = li;
                prev_emitted_tris = cur_tris;
            }
            ++next_target;
        }
        if (next_target >= 3)
            break;
        const int64_t goal_tris = std::max<int64_t>(1024, static_cast<int64_t>(double(orig_tris) * targets[next_target].ratio));

        // 1. Build CSR vertex->triangle adjacency & edge reference counts.
        std::fill(v_cnt.begin(), v_cnt.end(), 0);
        std::unordered_map<uint64_t, uint8_t> edge_refs;
        edge_refs.reserve(static_cast<size_t>(cur_tris) * 2);
        for (int64_t t = 0; t < cur_tris; ++t) {
            const int32_t a = tris[static_cast<size_t>(t) * 3 + 0];
            const int32_t b = tris[static_cast<size_t>(t) * 3 + 1];
            const int32_t c = tris[static_cast<size_t>(t) * 3 + 2];
            ++v_cnt[static_cast<size_t>(a)];
            ++v_cnt[static_cast<size_t>(b)];
            ++v_cnt[static_cast<size_t>(c)];
            uint8_t &e0 = edge_refs[make_edge_key(a, b)];
            if (e0 < 3) ++e0;
            uint8_t &e1 = edge_refs[make_edge_key(b, c)];
            if (e1 < 3) ++e1;
            uint8_t &e2 = edge_refs[make_edge_key(c, a)];
            if (e2 < 3) ++e2;
        }
        v_off[0] = 0;
        for (int64_t i = 0; i < vc; ++i)
            v_off[static_cast<size_t>(i) + 1] = v_off[static_cast<size_t>(i)] + v_cnt[static_cast<size_t>(i)];
        v_adj.resize(static_cast<size_t>(v_off[static_cast<size_t>(vc)]));
        std::vector<int32_t> cur_off = v_off;
        for (int64_t t = 0; t < cur_tris; ++t) {
            const int32_t a = tris[static_cast<size_t>(t) * 3 + 0];
            const int32_t b = tris[static_cast<size_t>(t) * 3 + 1];
            const int32_t c = tris[static_cast<size_t>(t) * 3 + 2];
            v_adj[static_cast<size_t>(cur_off[static_cast<size_t>(a)]++)] = static_cast<int32_t>(t);
            v_adj[static_cast<size_t>(cur_off[static_cast<size_t>(b)]++)] = static_cast<int32_t>(t);
            v_adj[static_cast<size_t>(cur_off[static_cast<size_t>(c)]++)] = static_cast<int32_t>(t);
        }

        // 2. Identify boundary / UV-seam vertices & pair matching UV-seam vertices by 3D position.
        std::fill(is_border.begin(), is_border.end(), 0);
        for (const auto &kv : edge_refs) {
            if (kv.second == 1) {
                is_border[static_cast<size_t>(kv.first >> 32)] = 1;
                is_border[static_cast<size_t>(kv.first & 0xFFFFFFFFULL)] = 1;
            }
        }
        std::fill(seam_partner.begin(), seam_partner.end(), -1);
        std::unordered_map<uint64_t, int32_t> pos_to_border;
        for (int64_t i = 0; i < vc; ++i) {
            if (!is_border[static_cast<size_t>(i)] || v_cnt[static_cast<size_t>(i)] == 0)
                continue;
            const uint64_t pk = hash_pos_key(vp[i]);
            auto it = pos_to_border.find(pk);
            if (it == pos_to_border.end()) {
                pos_to_border.emplace(pk, static_cast<int32_t>(i));
            } else if (vp[it->second].distance_squared_to(vp[i]) < 1e-6f && seam_partner[static_cast<size_t>(it->second)] < 0) {
                seam_partner[static_cast<size_t>(it->second)] = static_cast<int32_t>(i);
                seam_partner[static_cast<size_t>(i)] = it->second;
            }
        }

        // 3. Collect valid collapse candidates.
        cands.clear();
        cands.reserve(edge_refs.size());
        for (const auto &kv : edge_refs) {
            const int32_t u = static_cast<int32_t>(kv.first >> 32);
            const int32_t v = static_cast<int32_t>(kv.first & 0xFFFFFFFFULL);
            const bool bu = is_border[static_cast<size_t>(u)] != 0;
            const bool bv = is_border[static_cast<size_t>(v)] != 0;
            int32_t a = u, b = v, pa = -1, pb = -1;
            if (!bu && !bv) {
                a = u; b = v;
            } else if (!bu && bv) {
                a = u; b = v;
            } else if (bu && !bv) {
                a = v; b = u;
            } else {
                // Both on border/seam: only collapse along an actual border/seam edge.
                if (kv.second != 1)
                    continue;
                const int32_t pu = seam_partner[static_cast<size_t>(u)];
                const int32_t pv = seam_partner[static_cast<size_t>(v)];
                if (pu >= 0 && pv >= 0) {
                    // Paired UV seam edge: collapse both sides simultaneously in lockstep!
                    auto pit = edge_refs.find(make_edge_key(pu, pv));
                    if (pit == edge_refs.end() || pit->second != 1)
                        continue;
                    if (u > pu)
                        continue; // Keep only one canonical side of the seam pair.
                    a = u; b = v; pa = pu; pb = pv;
                } else {
                    // Preserve open mesh caps/boundaries completely intact!
                    continue;
                }
            }
            const float len2 = float(vp[a].distance_squared_to(vp[b]));
            const float ndiff = 1.0f - CLAMP(float(nrm[static_cast<size_t>(a)].dot(nrm[static_cast<size_t>(b)])), -1.0f, 1.0f);
            const float uv2 = has_uv ? float(uvp[a].distance_squared_to(uvp[b])) : 0.0f;
            const float cost = len2 * (1.0f + 8.0f * ndiff) + uv2 * uv_weight;
            cands.push_back({a, b, pa, pb, cost});
        }
        std::sort(cands.begin(), cands.end(), [](const Candidate &x, const Candidate &y) { return x.cost < y.cost; });

        // 4. Greedily collapse disjoint edges with flip/fold protection.
        for (int64_t i = 0; i < vc; ++i)
            remap[static_cast<size_t>(i)] = static_cast<int32_t>(i);
        std::fill(locked.begin(), locked.end(), 0);
        auto lock_ring = [&](int32_t v) {
            locked[static_cast<size_t>(v)] = 1;
            const int32_t s = v_off[static_cast<size_t>(v)];
            const int32_t e = v_off[static_cast<size_t>(v + 1)];
            for (int32_t k = s; k < e; ++k) {
                const int32_t ti = v_adj[static_cast<size_t>(k)];
                locked[static_cast<size_t>(tris[static_cast<size_t>(ti) * 3 + 0])] = 1;
                locked[static_cast<size_t>(tris[static_cast<size_t>(ti) * 3 + 1])] = 1;
                locked[static_cast<size_t>(tris[static_cast<size_t>(ti) * 3 + 2])] = 1;
            }
        };

        int64_t est_tris = cur_tris;
        int64_t collapsed = 0;
        for (const auto &c : cands) {
            if (est_tris <= goal_tris)
                break;
            if (locked[static_cast<size_t>(c.a)] || locked[static_cast<size_t>(c.b)])
                continue;
            if (c.pa >= 0 && (locked[static_cast<size_t>(c.pa)] || locked[static_cast<size_t>(c.pb)]))
                continue;
            if (!collapse_preserves_mesh(c.a, c.b, vp, uvp, has_uv, tris, v_off, v_adj))
                continue;
            if (c.pa >= 0 && !collapse_preserves_mesh(c.pa, c.pb, vp, uvp, has_uv, tris, v_off, v_adj))
                continue;
            remap[static_cast<size_t>(c.a)] = c.b;
            lock_ring(c.a);
            lock_ring(c.b);
            if (c.pa >= 0) {
                remap[static_cast<size_t>(c.pa)] = c.pb;
                lock_ring(c.pa);
                lock_ring(c.pb);
                est_tris -= 4;
            } else {
                est_tris -= 2;
            }
            ++collapsed;
        }
        if (collapsed == 0)
            break;

        next_tris.clear();
        next_tris.reserve(tris.size());
        for (int64_t t = 0; t < cur_tris; ++t) {
            const int32_t a = remap[static_cast<size_t>(tris[static_cast<size_t>(t) * 3 + 0])];
            const int32_t b = remap[static_cast<size_t>(tris[static_cast<size_t>(t) * 3 + 1])];
            const int32_t c = remap[static_cast<size_t>(tris[static_cast<size_t>(t) * 3 + 2])];
            if (a != b && b != c && c != a) {
                next_tris.push_back(a);
                next_tris.push_back(b);
                next_tris.push_back(c);
            }
        }
        const int64_t new_tris = static_cast<int64_t>(next_tris.size()) / 3;
        if (new_tris >= (cur_tris * 98) / 100)
            break;
        tris.swap(next_tris);
    }

    // Emit any remaining final LOD level if meaningful reduction occurred.
    const int64_t final_tris = static_cast<int64_t>(tris.size()) / 3;
    if (next_target < 3 && final_tris > 0 && final_tris < (prev_emitted_tris * 85) / 100) {
        PackedInt32Array li;
        li.resize(static_cast<int64_t>(tris.size()));
        std::memcpy(li.ptrw(), tris.data(), tris.size() * sizeof(int32_t));
        out_lods[double(diag * targets[next_target].err_mul)] = li;
    }
}

static Ref<Mesh> get_or_build_auto_lod_mesh(const Ref<Mesh> &original) {
    if (original.is_null())
        return original;
    Ref<ArrayMesh> am = original;
    if (am.is_null())
        return original;
    static const StringName kAutoLodMeta("_nb_auto_lod_mesh");
    if (original->has_meta(kAutoLodMeta)) {
        Variant cached = original->get_meta(kAutoLodMeta);
        Ref<Mesh> cached_mesh = cached;
        return cached_mesh.is_valid() ? cached_mesh : original;
    }
    const int scount = am->get_surface_count();
    bool needs_lod = false;
    RenderingServer *rs = RenderingServer::get_singleton();
    for (int s = 0; s < scount; ++s) {
        if (am->surface_get_primitive_type(s) != Mesh::PRIMITIVE_TRIANGLES)
            continue;
        const int64_t ilen = am->surface_get_array_index_len(s);
        if (ilen / 3 > 4096) {
            if (rs) {
                Dictionary sd = rs->mesh_get_surface(am->get_rid(), s);
                if (Array(sd.get("lods", Array())).is_empty()) {
                    needs_lod = true;
                    break;
                }
            }
        }
    }
    if (!needs_lod) {
        original->set_meta(kAutoLodMeta, Variant());
        return original;
    }
    Ref<ArrayMesh> rebuilt;
    rebuilt.instantiate();
    for (int s = 0; s < scount; ++s) {
        Array arrays = am->surface_get_arrays(s);
        const Mesh::PrimitiveType ptype = am->surface_get_primitive_type(s);
        Dictionary lods;
        if (ptype == Mesh::PRIMITIVE_TRIANGLES && arrays.size() > Mesh::ARRAY_INDEX) {
            PackedVector3Array verts = arrays[Mesh::ARRAY_VERTEX];
            PackedVector3Array norms = arrays.size() > Mesh::ARRAY_NORMAL && arrays[Mesh::ARRAY_NORMAL].get_type() == Variant::PACKED_VECTOR3_ARRAY
                                           ? PackedVector3Array(arrays[Mesh::ARRAY_NORMAL])
                                           : PackedVector3Array();
            PackedVector2Array uvs = arrays.size() > Mesh::ARRAY_TEX_UV && arrays[Mesh::ARRAY_TEX_UV].get_type() == Variant::PACKED_VECTOR2_ARRAY
                                         ? PackedVector2Array(arrays[Mesh::ARRAY_TEX_UV])
                                         : PackedVector2Array();
            PackedInt32Array idx = arrays[Mesh::ARRAY_INDEX];
            if (idx.size() / 3 > 4096 && !verts.is_empty()) {
                AABB box = am->get_aabb();
                const float diag = std::max(float(box.size.length()), 0.5f);
                build_progressive_lods(verts, norms, uvs, idx, diag, lods);
            }
        }
        rebuilt->add_surface_from_arrays(ptype, arrays, TypedArray<Array>(), lods);
        if (am->surface_get_material(s).is_valid())
            rebuilt->surface_set_material(s, am->surface_get_material(s));
    }
    original->set_meta(kAutoLodMeta, rebuilt);
    return rebuilt;
}
// Switching a static branch can change every uniform ordinal. Restore values by
// parameter type and name, and textures by their source plus binding name.
Dictionary permutation_options(const Dictionary &program, const Dictionary &values) {
    Dictionary named, textures, volumes;
    for (const Variant &raw : Array(program.get("bindings", Array()))) {
        const Dictionary slot = raw;
        const String kind = slot.get("kind", "");
        const String parameter = slot.get("parameter", "");
        const String symbol = slot.get("uniform", "");
        if (!values.has(symbol))
            continue;
        if (!parameter.is_empty() && symbol.begins_with("p"))
            named[kind + String(":") + parameter] = values[symbol];
        if (kind != "texture" && kind != "cube_texture" && kind != "volume_texture")
            continue;
        const String path = slot.get("source_path", "");
        if (path.is_empty())
            continue;
        Dictionary table = kind == "volume_texture" ? volumes : textures;
        const Variant texture = values[symbol];
        table[path + String(":") + parameter] = texture;
        // A new parameter can reuse a source only if all its original
        // bindings point at the same resource. Preserve distinct overrides.
        if (!table.has(path))
            table[path] = texture;
        else if (table[path] != texture)
            table[path] = Variant();
    }
    Dictionary opts;
    opts["embedded"] = true;
    opts["values"] = values;
    opts["renderer_volumes"] = volumes;
    opts["renderer_textures"] = textures;
    opts["renderer_named_parameters"] = named;
    opts["native_texture_formats"] = program.get("native_texture_formats", Dictionary());
    return opts;
}
} // namespace
Dictionary NBNativeMaterialCompiler::compile_fluid_surface(const Ref<ShaderMaterial> &material) {
    if (material.is_null() || material->get_shader().is_null() ||
        !material->has_meta("angara_fx_material_program"))
        return {};
    const Dictionary program = material->get_meta("angara_fx_material_program");
    const Ref<Resource> graph = program.get("graph", Variant());
    if (graph.is_null() || program.get("shader_sha256", Variant()) !=
                               Variant(NBNativeMaterialPrograms::shader_code_sha256(material->get_shader())) ||
        program.get("graph_sha256", Variant()) != Variant(NBNativeMaterialPrograms::graph_hash(graph)))
        return {};
    // The simulation supplies the ray intersection. Rebuilding the remaining
    // graph changes uniform ordinals, so reuse the renderer permutation map.
    Dictionary options = permutation_options(program, NBNativeMaterialPrograms::current_values(material));
    options["symbol_prefix"] = "nb_surface_";
    nbmaterial::Context context(graph, Dictionary(), options);
    return context.fluid_surface();
}
void NBNativeRendererGeometry::apply_surface_switches(Node3D *host, const Ref<Resource> &renderer,
                                                       const Ref<Material> &copy) {
    Ref<ShaderMaterial> material = copy;
    if (material.is_null() || material->get_shader().is_null() ||
        !material->has_meta("angara_fx_material_program"))
        return;
    Dictionary selected = renderer->get_meta("source_material_static_switches", Dictionary());
    if (selected.is_empty() && !renderer->has_meta("source_material_static_conflicts") && host &&
        host->has_meta("_nb_execution_profile")) {
        const Dictionary profile = host->get_meta("_nb_execution_profile");
        if (bool(profile.get("verified", false))) {
            const Dictionary slots = profile.get("renderer_static_switches", Dictionary());
            selected = slots.get(int64_t(renderer->get_instance_id()), Dictionary());
        }
    }
    // Existing authored materials keep their original shader until reimport.
    // Refresh only verified generated expressions on the private renderer copy
    // so direct draws agree with the graph recompiled for a composite pass.
    const String prior_code = material->get_shader()->get_code();
    const bool refresh_coordinates =
        prior_code.contains("nb_per_instance_random = nb_particle_attributes_enabled ?") ||
        (prior_code.contains("vec2(dot(nb_view_tangent, ") && prior_code.contains(", -dot(nb_view_binormal, "));
    if (selected.is_empty() && !refresh_coordinates)
        return;
    const Dictionary program = material->get_meta("angara_fx_material_program");
    Ref<Resource> source = program.get("graph", Variant());
    if (source.is_null() || program.get("shader_sha256", Variant()) !=
                                Variant(NBNativeMaterialPrograms::shader_code_sha256(material->get_shader())) ||
        program.get("graph_sha256", Variant()) != Variant(NBNativeMaterialPrograms::graph_hash(source)))
        return;
    // A renderer can select a different permutation of a shared material.
    // Seal a private graph so composite, distortion and raster recompiles
    // all evaluate the same static inputs without mutating the import.
    Dictionary params = Dictionary(source->get("parameters")).duplicate();
    Dictionary switches = Dictionary(params.get("static_switch", Dictionary())).duplicate();
    bool changed = false;
    for (const Variant &key : selected.keys()) {
        if (selected[key].get_type() == Variant::BOOL && switches.get(key, Variant()) != selected[key]) {
            switches[key] = selected[key];
            changed = true;
        }
    }
    if (!changed && !refresh_coordinates)
        return;
    params["static_switch"] = switches;
    Ref<Resource> graph = source->duplicate(false);
    graph->set("parameters", params);
    Dictionary opts = permutation_options(program, NBNativeMaterialPrograms::current_values(material));
    Dictionary result = NBNativeMaterialCompiler::compile(graph, Dictionary(), opts, Dictionary());
    const String code = result.get("shader_code", "");
    if (code.is_empty() || !Array(result.get("diagnostics", Array())).is_empty()) {
        material->set_meta("_nb_switch_compile_diagnostics", result.get("diagnostics", Array()));
        return;
    }
    result["graph"] = graph;
    result["native_texture_formats"] = opts["native_texture_formats"];
    Ref<Shader> shader;
    shader.instantiate();
    shader->set_code(code);
    material->set_shader(shader);
    const Dictionary uniforms = result["uniforms"];
    for (const Variant &name : uniforms.keys())
        material->set_shader_parameter(name, uniforms[name]);
    material->set_meta("angara_fx_material_program", NBNativeMaterialPrograms::seal(result));
}

Dictionary NBNativeRendererGeometry::create_renderer(Node3D *host, const Ref<Resource> &renderer,
                                                     int64_t index, const Dictionary &binding,
                                                     int64_t dynamic_mask) {
    Dictionary result;
    String kind = renderer->get("renderer_type");
    if (kind == "RibbonRenderer") {
        auto *instance = memnew(MeshInstance3D);
        instance->set_name("Ribbon_" + String::num_int64(index));
        instance->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
        host->add_child(instance);
        instance->set_as_top_level(true);
        instance->set_global_transform(Transform3D());
        result["source"] = renderer;
        result["instance"] = instance;
        result["materials"] = Array();
        result["selected_material"] = Variant();
        result["dynamic_mask"] = dynamic_mask;
        result["history"] = Dictionary();
        result["last_tick"] = -1;
        return result;
    }
    if (kind == "DecalRenderer" || kind == "ComponentRenderer") {
        auto *container = memnew(Node3D);
        container->set_name((kind == "ComponentRenderer" ? "Components_" : "Decals_") + String::num_int64(index));
        host->add_child(container);
        container->set_as_top_level(true);
        container->set_global_transform(Transform3D());
        result["source"] = renderer;
        result["instance"] = container;
        result["materials"] = Array();
        if (kind == "ComponentRenderer")
            result["component_pool"] = Array();
        else
            result["decal_pool"] = Array();
        result["dynamic_mask"] = dynamic_mask;
        return result;
    }
    Ref<Mesh> mesh;
    TypedArray<Material> materials;
    auto material_copy = [&](const Ref<Material> &selected) -> Ref<Material> {
        Ref<Material> copy = selected.is_valid() ? Ref<Material>(selected->duplicate())
                                                 : Ref<Material>(host->call("_diagnostic_material"));
        if (kind == "MeshRenderer" || kind == "SpriteRenderer")
            apply_surface_switches(host, renderer, copy);
        return copy;
    };
    bool use_mesh_override = false;
    if (kind == "MeshRenderer") {
        Ref<Mesh> original = binding["mesh"];
        Ref<Mesh> base_mesh = get_or_build_auto_lod_mesh(original);
        Array selected = binding["materials"];
        if (selected.size() == 1 && base_mesh.is_valid() && base_mesh->get_surface_count() == 1) {
            // Share single immutable LOD-enabled mesh across all player instances via material_override!
            mesh = base_mesh;
            materials.append(material_copy(selected[0]));
            use_mesh_override = true;
        } else {
            mesh = base_mesh.is_valid() ? Ref<Mesh>(base_mesh->duplicate()) : original->duplicate();
            for (int slot = 0; slot < selected.size(); ++slot) {
                Ref<Material> material = material_copy(selected[slot]);
                materials.append(material);
                mesh->surface_set_material(slot, material);
            }
        }
    } else {
        Ref<QuadMesh> quad;
        quad.instantiate();
        quad->set_size(Vector2(1, 1));
        mesh = quad;
        materials.append(material_copy(renderer->get("material")));
    }
    // A compiled volume material describes a point inside the medium.
    // Keep its graph and uniforms and integrate it on the exit faces of a unit box.
    if (kind == "VolumeRenderer" && materials.size() == 1) {
        Ref<ShaderMaterial> mat = materials[0];
        bool entry_sample = false;
        if (mat.is_valid() && host) {
            const Dictionary profile = host->get_meta("_nb_execution_profile", Dictionary());
            if (bool(profile.get("verified", false))) {
                const Dictionary slots = profile.get("volume_renderer_overrides", Dictionary());
                const Dictionary receipt = slots.get(int64_t(renderer->get_instance_id()), Dictionary());
                const Dictionary sites = receipt.get("volume_targets", Dictionary());
                if (!sites.is_empty()) {
                    mat->set_meta("_nb_live_volume_sites", sites);
                    // UE's capture commandlet can bind black in place of the
                    // scalar noise texture (GetBlueNoiseGlobalParameters).
                    // Revision 33 samples the segment entry even with jitter
                    // enabled. Other hosts keep the authored sampling policy.
                    const Dictionary capture = profile.get("profile", Dictionary());
                    entry_sample = capture.get("producer", "") == Variant("NiagaraBridgeCapture.ExecutionProfile") &&
                                   int64_t(capture.get("schema_version", 0)) == 1 &&
                                   int64_t(capture.get("capture_revision", 0)) == 33 &&
                                   int64_t(receipt.get("volume_sampler_schema", 0)) == 1;
                }
            }
        }
        Ref<Shader> original = mat.is_valid() ? mat->get_shader() : Ref<Shader>();
        String code = original.is_valid() ? original->get_code() : String();
        String legacy_sampler;
        Dictionary selected_uniforms;
        Dictionary volume_sampling;
        if (mat.is_valid() && mat->has_meta("angara_fx_material_program")) {
            Dictionary program = mat->get_meta("angara_fx_material_program");
            Ref<Resource> graph = program.get("graph", Variant());
            if (graph.is_valid()) {
                Dictionary properties = graph->get("material_properties");
                volume_sampling = properties.get("volume_sampling", Dictionary());
                Dictionary params = graph->get("parameters");
                Dictionary switches = params.get("static_switch", Dictionary());
                Dictionary selected = renderer->get_meta("source_material_static_switches", Dictionary());
                if (host && selected.is_empty() && !renderer->has_meta("source_material_static_conflicts")) {
                    const Dictionary profile = host->get_meta("_nb_execution_profile", Dictionary());
                    if (bool(profile.get("verified", false))) {
                        const Dictionary by_renderer = profile.get("volume_renderer_switches", Dictionary());
                        selected = by_renderer.get(int64_t(renderer->get_instance_id()), Dictionary());
                    }
                }
                if (!selected.is_empty()) {
                    Dictionary values = NBNativeMaterialPrograms::current_values(mat);
                    Dictionary overrides;
                    if (host) {
                        const Dictionary profile = host->get_meta("_nb_execution_profile", Dictionary());
                        if (bool(profile.get("verified", false))) {
                            Dictionary slots = profile.get("volume_renderer_overrides", Dictionary());
                            Dictionary receipt = slots.get(int64_t(renderer->get_instance_id()), Dictionary());
                            for (const Variant &raw : Array(receipt.get("texture_parameters", Array()))) {
                                Dictionary entry = raw;
                                if (bool(entry.get("overridden", false)) && int(entry.get("association", -1)) == 2)
                                    overrides[entry["parameter"]] = entry["texture"];
                            }
                        }
                    }
                    // Select only already imported textures with the exact package path.
                    for (const Variant &raw : Array(program.get("bindings", Array()))) {
                        Dictionary slot = raw;
                        const String name = slot.get("parameter", "");
                        if (!overrides.has(name)) continue;
                        for (const Variant &candidate : Array(program.get("bindings", Array()))) {
                            Dictionary match = candidate;
                            if (match.get("kind", "") == slot.get("kind", "") &&
                                match.get("source_path", "") == overrides[name] && values.has(match["uniform"])) {
                                values[slot["uniform"]] = values[match["uniform"]];
                                break;
                            }
                        }
                    }
                    Dictionary opts = permutation_options(program, values);
                    opts["renderer_switches"] = selected;
                    Dictionary rebuilt = NBNativeMaterialCompiler::compile(graph, Dictionary(), opts, Dictionary());
                    String candidate = rebuilt.get("shader_code", "");
                    if (!candidate.is_empty() && Array(rebuilt.get("diagnostics", Array())).is_empty()) {
                        code = candidate;
                        switches = switches.duplicate();
                        switches.merge(selected, true);
                        selected_uniforms = rebuilt["uniforms"];
                        program = program.duplicate();
                        program["bindings"] = rebuilt["parameter_bindings"];
                        program["defaults"] = selected_uniforms;
                        mat->set_meta("angara_fx_material_program", program);
                        mat->set_meta("_nb_volume_switches", selected);
                    } else {
                        mat->set_meta("_nb_volume_compile_diagnostics", rebuilt["diagnostics"]);
                    }
                }
                if (bool(switches.get("UseLegacyVolumeSample", false))) {
                    Array bindings = program.get("bindings", Array());
                    for (int i = 0; i < bindings.size(); ++i) {
                        Dictionary binding = bindings[i];
                        if (String(binding.get("kind", "")) == "volume_texture" &&
                            String(binding.get("parameter", "")) == "VolumeTex")
                            legacy_sampler = binding.get("uniform", "");
                    }
                }
            }
        }
        // The authored placeholder may be point-filtered. UE uses the bound
        // render target's sampler, whose default group has linear min/mag.
        // Resolve symbols after static folding as it can renumber both grids.
        if (mat.is_valid() && renderer.is_valid()) {
            const Dictionary contract = renderer->get_meta("source_renderer_contract", Dictionary());
            const Dictionary params = contract.get("MaterialParameters", Dictionary());
            Dictionary target_filters;
            for (const Variant &raw : Array(params.get("attributeBindings", Array()))) {
                const Dictionary site = raw;
                const Dictionary child = site.get("niagaraChildVariable", Dictionary());
                if (String(child.get("name", "")) == "RenderTarget")
                    target_filters[site.get("materialParameterName", "")] = 3;
            }
            if (host) {
                const Dictionary profile = host->get_meta("_nb_execution_profile", Dictionary());
                if (bool(profile.get("verified", false))) {
                    const Dictionary slots = profile.get("volume_renderer_overrides", Dictionary());
                    const Dictionary receipt = slots.get(int64_t(renderer->get_instance_id()), Dictionary());
                    for (const Variant &raw : Array(receipt.get("texture_parameters", Array()))) {
                        const Dictionary param = raw;
                        if (!param.has("data_interface") || int(param.get("association", -1)) != 2) continue;
                        const Dictionary di = param["data_interface"];
                        const Array sites = di.get("sample_sites", Array());
                        const String parameter = param["parameter"];
                        if (!sites.is_empty() && int(Dictionary(sites[0]).get("sampler_source", 0)) != 0) {
                            // A shared graph sampler ignores the texture resource filter.
                            target_filters.erase(parameter);
                            continue;
                        }
                        const int resource_filter = int(param.get("profile_sampler_filter", -1));
                        target_filters[parameter] = resource_filter < 0 ? int(param.get("filter", 3))
                                                                        : (resource_filter == 0 ? 0 : 1);
                    }
                }
            }
            const Dictionary program = mat->get_meta("angara_fx_material_program", Dictionary());
            for (const Variant &raw : Array(program.get("bindings", Array()))) {
                const Dictionary binding = raw;
                const String name = binding.get("parameter", "");
                if (String(binding.get("kind", "")) != "volume_texture" || !target_filters.has(name)) continue;
                const int filter = int(target_filters[name]);
                if (filter < 0 || filter > 3) continue;
                const String prefix = String("uniform sampler3D ") + String(binding["uniform"]) + " : ";
                const String hint = filter == 0 ? "filter_nearest" : "filter_linear";
                code = code.replace(prefix + String("filter_nearest,"), prefix + hint + ",")
                           .replace(prefix + String("filter_linear,"), prefix + hint + ",");
            }
        }
        String integrated = NBNativeMaterialCompiler::integrate_volume(code, legacy_sampler);
        if (!integrated.is_empty()) {
            Ref<Shader> shader;
            shader.instantiate();
            shader->set_code(integrated);
            mat->set_shader(shader);
            for (const Variant &key : selected_uniforms.keys())
                mat->set_shader_parameter(String(key), selected_uniforms[key]);
            mat->set_meta("_nb_grid_box", true);
            mat->set_shader_parameter("nb_volume_entry_sample", entry_sample);
            // UE composites its heterogeneous volume buffer as a separate
            // pass on either side of translucency, independently of draw rank.
            const int64_t composition = volume_sampling.get("composition", 1);
            mat->set_meta("_nb_volume_after_translucency", composition == 1);
            mat->set_render_priority(composition == 1 ? 127 : -128);
            if (!volume_sampling.is_empty()) {
                mat->set_shader_parameter("nb_volume_max_steps", int64_t(volume_sampling.get("max_steps", 256)));
                mat->set_shader_parameter("nb_volume_max_trace_cm", double(volume_sampling.get("max_trace_cm", 30000.0)));
                mat->set_shader_parameter("nb_volume_step_cm", double(volume_sampling.get("step_cm", -1.0)));
                mat->set_shader_parameter("nb_volume_downsample", int64_t(volume_sampling.get("downsample", 1)));
                mat->set_shader_parameter("nb_volume_upsample", int64_t(volume_sampling.get("upsample", 2)));
                mat->set_shader_parameter("nb_volume_filter", int64_t(volume_sampling.get("filter", 2)));
                const Array weights = volume_sampling.get("luminance", Array());
                if (weights.size() == 3)
                    mat->set_shader_parameter("nb_volume_luminance", Vector3(double(weights[0]), double(weights[1]), double(weights[2])));
            }
            if (integrated.contains("uniform bool nb_paired_rg"))
                mat->set_meta("_nb_legacy_volume_sample", true);
            mesh = ClassDB::instantiate("BoxMesh");
            mesh->set("size", Vector3(1,1,1));
            use_mesh_override = true;
        }
    }
    mesh->set_meta("angara_fx_immutable_geometry", true);
    Ref<MultiMesh> multimesh;
    multimesh.instantiate();
    multimesh->set_transform_format(MultiMesh::TRANSFORM_3D);
    // Both Godot and the native raster pass multiply vertex RGBA by the
    // instance tint. Niagara exposes VertexColor and ParticleColor separately.
    // Compiled mesh materials already read the latter from attribute record 5.
    bool independent_mesh_color = kind == "MeshRenderer" && !materials.is_empty();
    for (int i = 0; independent_mesh_color && i < materials.size(); ++i) {
        Ref<ShaderMaterial> material = materials[i];
        const Variant raw = material.is_valid() ? material->get_meta("angara_fx_material_program", Dictionary()) : Variant();
        independent_mesh_color = raw.get_type() == Variant::DICTIONARY &&
                                 material->get_shader().is_valid() &&
                                 Dictionary(raw).get("shader_sha256", Variant()) ==
                                     Variant(NBNativeMaterialPrograms::shader_code_sha256(material->get_shader()));
    }
    multimesh->set_use_colors(!independent_mesh_color);
    multimesh->set_use_custom_data(true);
    multimesh->set_mesh(mesh);
    auto *instance = memnew(MultiMeshInstance3D);
    instance->set_name("Particles_" + String::num_int64(index));
    instance->set_multimesh(multimesh);
    instance->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
    Variant lod_bias_v = host->get("mesh_lod_bias");
    if (lod_bias_v.get_type() == Variant::FLOAT || lod_bias_v.get_type() == Variant::INT) {
        const float lb = CLAMP(float(double(lod_bias_v)), 0.05f, 4.0f);
        if (lb != 1.0f)
            instance->set_lod_bias(lb);
    }
    if (kind == "SpriteRenderer" || use_mesh_override)
        instance->set_material_override(materials[0]);
    host->add_child(instance);
    instance->set_as_top_level(true);
    instance->set_global_transform(Transform3D());
    Ref<Image> image = Image::create_empty(6, 1, false, Image::FORMAT_RGBAF);
    image->fill(Color(0, 0, 1, 1));
    image->set_pixel(5, 0, Color(1, 1, 1, 1));
    Ref<ImageTexture> texture = ImageTexture::create_from_image(image);
    bool supported = false;
    for (int n = 0; n < materials.size(); ++n) {
        Ref<ShaderMaterial> material = materials[n];
        if (material.is_null())
            continue;
        if (kind == "MeshRenderer")
            bind_mesh_frame(host, material);
        else if (kind == "SpriteRenderer")
            bind_sprite_view(material);
        bind_opaque_depth(material);
        material->set_shader_parameter("nb_renderer_kind", kind == "SpriteRenderer" ? 1
                                                           : kind == "MeshRenderer" ? 3
                                                                                    : 0);
        material->set_shader_parameter("nb_dynamic_parameter_valid_mask", dynamic_mask);
        bool attributes = false;
        Ref<Shader> shader = material->get_shader();
        if (shader.is_valid()) {
            TypedArray<Dictionary> uniforms = shader->get_shader_uniform_list();
            for (int i = 0; i < uniforms.size(); ++i)
                if (String(Dictionary(uniforms[i]).get("name", "")) == "nb_particle_attributes")
                    attributes = true;
        }
        if (!attributes)
            continue;
        supported = true;
        material->set_shader_parameter("nb_particle_attributes", texture);
        material->set_shader_parameter("nb_particle_attributes_enabled", true);
        material->set_shader_parameter("nb_particle_attribute_stride", 6);
        material->set_shader_parameter(
            "nb_subimage_size",
            NBNativeValues::vector2(NBNativeRendererFilter::input(renderer, "SubImageSize", Vector2(1, 1))));
        material->set_shader_parameter(
            "nb_subimage_blend", bool(NBNativeRendererFilter::input(renderer, "bSubImageBlend", false)));
        Variant mv_str = NBNativeRendererFilter::input(renderer, "MotionVectorStrength", 0.0);
        if (mv_str.get_type() == Variant::FLOAT || mv_str.get_type() == Variant::INT)
            material->set_shader_parameter("nb_motion_vector_strength", double(mv_str));
        Variant mv_tex = NBNativeRendererFilter::input(renderer, "MotionVectorTexture", Variant());
        if (mv_tex.get_type() == Variant::OBJECT)
            material->set_shader_parameter("nb_motion_vector_texture", mv_tex);
    }
    result["source"] = renderer;
    result["index"] = index;
    result["instance"] = instance;
    // Recreated per-player materials need the current texture views even if the
    // caller restarts at the same frame and residency does not change.
    if (host->has_meta("_nb_instance_view_sig"))
        host->remove_meta("_nb_instance_view_sig");
    result["materials"] = materials;
    result["dynamic_mask"] = dynamic_mask;
    result["mesh_binding"] = binding;
    result["full_mesh"] = mesh;
    result["mesh_aabb"] = mesh->get_aabb();
    result["resource_parameter_values"] = host->call("_mesh_resource_parameters", renderer);
    result["capacity"] = 0;
    result["attributes_image"] = image;
    result["attributes_texture"] = texture;
    result["attributes_supported"] = supported;
    return result;
}
} // namespace godot
