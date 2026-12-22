#include "renderer_geometry.h"
#include "material_programs.h"
#include "player_runtime_state.h"
#include "renderer_filter.h"
#include "ribbon_geometry.h"
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <cstring>
namespace godot {
Ref<ImageTexture> NBNativeRendererGeometry::vertex_colors(const Ref<ImageTexture> &texture,
                                                          const PackedColorArray &colors) {
    if (colors.is_empty())
        return texture;
    int64_t width = std::min(colors.size(), int64_t(1024)), height = (colors.size() + width - 1) / width;
    PackedByteArray bytes = colors.to_byte_array();
    bytes.resize(width * height * 16);
    Ref<Image> image = Image::create_from_data(width, height, false, Image::FORMAT_RGBAF, bytes);
    if (texture.is_null())
        return ImageTexture::create_from_image(image);
    if (texture->get_width() == width && texture->get_height() == height)
        texture->update(image);
    else
        texture->set_image(image);
    return texture;
}
namespace {
void synchronize_ribbon_impl(Node3D *host, Dictionary emitter, Dictionary renderer,
                             const Array &particles, const NBRendererRows *resident_rows,
                             Camera3D *camera, const Transform3D &space) {
    Ref<Resource> source = renderer["source"];
    Ref<Material> selected = source->get("material");
    Variant raw = NBNativeRendererFilter::input(source, "MaterialUserParamBinding", Dictionary());
    if (raw.get_type() == Variant::STRING)
        raw = JSON::parse_string(raw);
    Dictionary parameter = raw.get_type() == Variant::DICTIONARY ? Dictionary(raw) : Dictionary();
    String name = UtilityFunctions::str(Dictionary(parameter.get("parameter", Dictionary())).get("name", ""));
    Dictionary values = host->get("_instance_parameters"), plan = emitter["plan"];
    Ref<Resource> emitter_source = plan["source"];
    String emitter_name = emitter_source->get("display_name");
    Array diagnostics = host->get("diagnostics");
    auto diagnostic = [&](const String &severity, const String &message) {
        Dictionary d;
        d["severity"] = severity;
        d["emitter"] = emitter_name;
        d["message"] = message;
        diagnostics.append(d);
    };
    Variant override_value = values.get(name, Variant());
    Ref<Material> override_material;
    if (override_value.get_type() == Variant::OBJECT)
        override_material = override_value;
    Object *object = renderer["instance"];
    auto *instance = Object::cast_to<MeshInstance3D>(object);
    if (!instance)
        return;
    if (override_value.get_type() != Variant::NIL && override_value.get_type() != Variant::STRING &&
        override_material.is_null()) {
        if (!bool(renderer.get("material_invalid", false)))
            diagnostic("error", "Ribbon material override must be a Material resource: " + name);
        renderer["material_invalid"] = true;
        instance->set_visible(false);
        return;
    }
    renderer["material_invalid"] = false;
    if (override_material.is_valid())
        selected = override_material;
    Array materials = renderer["materials"];
    Ref<Material> previous = renderer.get("selected_material", Variant());
    if (materials.is_empty() || previous != selected) {
        Ref<Material> material = selected.is_valid() ? Ref<Material>(selected->duplicate())
                                                     : Ref<Material>(host->call("_diagnostic_material"));
        NBNativeRendererGeometry::apply_surface_switches(host, source, material);
        renderer["float_vertex_colors"] = false;
        renderer["relative_time_supported"] = false;
        Ref<ShaderMaterial> shader_material = material;
        if (shader_material.is_valid()) {
            Ref<Shader> shader = shader_material->get_shader();
            // Only upgrade the sealed import on this ribbon's private clone.
            if (shader.is_valid() && shader_material->has_meta("angara_fx_material_program")) {
                Dictionary program = shader_material->get_meta("angara_fx_material_program");
                const String legacy = " = clamp(nb_attributes.y, 0.0, 1.0);";
                const String code = shader->get_code();
                if (code.contains(legacy) && program.get("shader_sha256", Variant()) ==
                                                 Variant(NBNativeMaterialPrograms::shader_code_sha256(shader))) {
                    Ref<Shader> revised;
                    revised.instantiate();
                    revised->set_code(code.replace(legacy, " = nb_attributes.y;"));
                    shader_material->set_shader(revised);
                    program = program.duplicate();
                    program["shader_sha256"] = NBNativeMaterialPrograms::shader_code_sha256(revised);
                    shader_material->set_meta("angara_fx_material_program", program);
                    shader = revised;
                }
            }
            if (shader.is_valid()) {
                TypedArray<Dictionary> uniforms = shader->get_shader_uniform_list();
                for (int n = 0; n < uniforms.size(); ++n) {
                    String uniform = Dictionary(uniforms[n]).get("name", "");
                    if (uniform == "nb_vertex_colors_enabled")
                        renderer["float_vertex_colors"] = true;
                    if (uniform == "nb_particle_relative_time_record")
                        renderer["relative_time_supported"] = true;
                }
            }
            if (!bool(renderer["float_vertex_colors"]))
                diagnostic(
                    "warning",
                    "Ribbon shader has no float vertex-color input. Reimport its material to preserve "
                    "signed/HDR ParticleColor; the legacy ArrayMesh COLOR path clamps to normalized bytes.");
            shader_material->set_shader_parameter("nb_renderer_kind", 2);
            shader_material->set_shader_parameter("nb_use_vertex_custom", true);
            shader_material->set_shader_parameter("nb_particle_attributes_enabled", false);
            shader_material->set_shader_parameter("nb_dynamic_parameter_valid_mask",
                                                  renderer["dynamic_mask"]);
        }
        materials = Array::make(material);
        renderer["materials"] = materials;
        renderer["selected_material"] = selected;
        instance->set_material_override(material);
    }
    host->call("_sync_renderer_primitive_bounds", renderer);
    const auto *pst_rib = NBPlayerStateStore::find(host);
    const double mat_time = (pst_rib && pst_rib->has_resolved_material_time)
                                ? pst_rib->resolved_material_time
                                : double(host->get("simulation_time"));
    for (int n = 0; n < materials.size(); ++n) {
        Ref<ShaderMaterial> material = materials[n];
        if (material.is_valid())
            material->set_shader_parameter("simulation_time", mat_time);
    }
    instance->set_visible(bool(source->get("enabled")) &&
                          bool(host->call("_render_emitter_visible", emitter)) &&
                          !bool(emitter.get("curve_parameters_invalid", false)));
    Dictionary geometry =
        resident_rows
            ? NBNativeRibbonGeometry::build_resident(*resident_rows, source, space, camera,
                                                     renderer["history"], false)
            : NBNativeRibbonGeometry::build(particles, source, space, camera, renderer["history"], false);
    renderer["last_tick"] = host->get("_tick");
    Dictionary stats;
    for (const char *key : {"points", "segments", "subdivisions"})
        stats[key] = geometry[key];
    stats["float_vertex_colors"] = renderer.get("float_vertex_colors", false);
    renderer["geometry_statistics"] = stats;
    if (geometry.has("error") && geometry["error"] != renderer.get("geometry_error", ""))
        diagnostic("error", geometry["error"]);
    renderer["geometry_error"] = geometry.get("error", "");
    Array arrays = geometry["arrays"];
    Ref<ArrayMesh> mesh = renderer.get("ribbon_mesh", Variant());
    if (arrays.is_empty()) {
        if (mesh.is_valid())
            mesh->clear_surfaces();
        instance->set_mesh(Ref<Mesh>());
        return;
    }
    if (bool(renderer.get("relative_time_supported", false))) {
        host->call("_sync_ribbon_relative_times", renderer, geometry["relative_times"]);
    }
    // Build a dedicated per-vertex nb_particle_attributes buffer (stride = 6, vertex_count records)
    // WITHOUT overwriting renderer["relative_time_image"] / renderer["relative_time_texture"]:
    //   field 0 = (subimage_index, material_random, 1, 1)
    //   field 1..3 = dynamic1..3 (CUSTOM1..3)
    //   field 4 = (relative_times[v], 0, 0, 0)  [ParticleRelativeTime along full ribbon length]
    //   field 5 = vertex_color[v]
    {
        double sub_idx = 0.0;
        double mat_rand = 0.0;
        if (resident_rows && resident_rows->source.is_valid() && !resident_rows->rows.empty()) {
            const int64_t lane = resident_rows->rows[0].lane;
            int64_t sub_h = resident_rows->source->attribute_handle("Particles.SubImageIndex");
            int64_t rnd_h = resident_rows->source->attribute_handle("Particles.MaterialRandom");
            if (sub_h >= 0) sub_idx = resident_rows->source->read_native_or<double>(sub_h, lane, 0.0);
            if (rnd_h >= 0) mat_rand = resident_rows->source->read_native_or<double>(rnd_h, lane, 0.0);
        } else if (!particles.is_empty()) {
            Dictionary p0 = particles[0];
            sub_idx = double(p0.get("subimage_index", 0.0));
            mat_rand = double(p0.get("material_random", 0.0));
        }
        if (!std::isfinite(mat_rand))
            mat_rand = 0.5;
        PackedVector3Array verts = arrays[Mesh::ARRAY_VERTEX];
        const int64_t vcount = std::max<int64_t>(1, verts.size());
        PackedFloat32Array randoms = geometry.get("material_randoms", PackedFloat32Array());
        PackedFloat32Array rel_times = geometry.get("relative_times", PackedFloat32Array());
        PackedColorArray vcols = arrays[Mesh::ARRAY_COLOR];
        PackedFloat32Array c1 = arrays[Mesh::ARRAY_CUSTOM1].get_type() == Variant::PACKED_FLOAT32_ARRAY
                                    ? PackedFloat32Array(arrays[Mesh::ARRAY_CUSTOM1])
                                    : PackedFloat32Array();
        PackedFloat32Array c2 = arrays[Mesh::ARRAY_CUSTOM2].get_type() == Variant::PACKED_FLOAT32_ARRAY
                                    ? PackedFloat32Array(arrays[Mesh::ARRAY_CUSTOM2])
                                    : PackedFloat32Array();
        PackedFloat32Array c3 = arrays[Mesh::ARRAY_CUSTOM3].get_type() == Variant::PACKED_FLOAT32_ARRAY
                                    ? PackedFloat32Array(arrays[Mesh::ARRAY_CUSTOM3])
                                    : PackedFloat32Array();
        constexpr int64_t stride = 6;
        const int64_t total_texels = vcount * stride;
        const int64_t width = std::min<int64_t>(total_texels, 4092);
        const int64_t height = (total_texels + width - 1) / width;
        PackedByteArray raw;
        raw.resize(width * height * 16);
        float *dst = reinterpret_cast<float *>(raw.ptrw());
        std::memset(dst, 0, size_t(width * height) * 4 * sizeof(float));
        for (int64_t v = 0; v < vcount; ++v) {
            float *rec = dst + (v * stride) * 4;
            // field 0: SubImageIndex, MaterialRandom, 1, 1
            rec[0] = float(sub_idx);
            rec[1] = v < randoms.size() ? randoms[v] : float(mat_rand);
            rec[2] = 1.0f;
            rec[3] = 1.0f;
            // field 1..3: dynamic1..3
            if ((v + 1) * 4 <= c1.size()) {
                rec[4] = c1[v * 4 + 0]; rec[5] = c1[v * 4 + 1]; rec[6] = c1[v * 4 + 2]; rec[7] = c1[v * 4 + 3];
            }
            if ((v + 1) * 4 <= c2.size()) {
                rec[8] = c2[v * 4 + 0]; rec[9] = c2[v * 4 + 1]; rec[10] = c2[v * 4 + 2]; rec[11] = c2[v * 4 + 3];
            }
            if ((v + 1) * 4 <= c3.size()) {
                rec[12] = c3[v * 4 + 0]; rec[13] = c3[v * 4 + 1]; rec[14] = c3[v * 4 + 2]; rec[15] = c3[v * 4 + 3];
            }
            // field 4: ParticleRelativeTime
            rec[16] = (v < rel_times.size()) ? rel_times[v] : 0.0f;
            // field 5: vertex color
            Color vc = (v < vcols.size()) ? vcols[v] : Color(1, 1, 1, 1);
            rec[20] = vc.r; rec[21] = vc.g; rec[22] = vc.b; rec[23] = vc.a;
        }
        Ref<Image> attr_img = Image::create_from_data(int(width), int(height), false, Image::FORMAT_RGBAF, raw);
        Ref<ImageTexture> attr_tex = renderer.get("ribbon_attr_texture", Variant());
        if (attr_tex.is_null() || attr_tex->get_width() != int(width) || attr_tex->get_height() != int(height)) {
            attr_tex = ImageTexture::create_from_image(attr_img);
            renderer["ribbon_attr_texture"] = attr_tex;
        } else {
            attr_tex->update(attr_img);
        }
        renderer["ribbon_attr_image"] = attr_img;
        for (int n = 0; n < materials.size(); ++n) {
            Ref<ShaderMaterial> material = materials[n];
            if (material.is_null())
                continue;
            material->set_shader_parameter("nb_particle_attributes", attr_tex);
            material->set_shader_parameter("nb_particle_attributes_enabled", true);
            material->set_shader_parameter("nb_particle_attribute_stride", int(stride));
            material->set_shader_parameter("nb_particle_relative_time_record", 4);
        }
    }
    if (arrays.size() > Mesh::ARRAY_TEX_UV2 &&
        arrays[Mesh::ARRAY_TEX_UV2].get_type() == Variant::NIL &&
        arrays[Mesh::ARRAY_TEX_UV].get_type() == Variant::PACKED_VECTOR2_ARRAY) {
        arrays[Mesh::ARRAY_TEX_UV2] = arrays[Mesh::ARRAY_TEX_UV];
    }
    if (bool(renderer.get("float_vertex_colors", false))) {
        Ref<ImageTexture> texture = NBNativeRendererGeometry::vertex_colors(
            renderer.get("vertex_colors_texture", Variant()), arrays[Mesh::ARRAY_COLOR]);
        renderer["vertex_colors_texture"] = texture;
        for (int n = 0; n < materials.size(); ++n) {
            Ref<ShaderMaterial> material = materials[n];
            material->set_shader_parameter("nb_vertex_colors", texture);
            material->set_shader_parameter("nb_vertex_colors_enabled", true);
        }
    }
    if (mesh.is_null()) {
        mesh.instantiate();
        mesh->set_meta("angara_fx_immutable_geometry", true);
        renderer["ribbon_mesh"] = mesh;
    } else {
        mesh->clear_surfaces();
    }
    uint64_t flags = 0;
    for (int shift : {Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT, Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT,
                      Mesh::ARRAY_FORMAT_CUSTOM2_SHIFT, Mesh::ARRAY_FORMAT_CUSTOM3_SHIFT})
        flags |= uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT) << shift;
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays, Array(), Dictionary(), flags);
    if (instance->get_mesh() != mesh)
        instance->set_mesh(mesh);
}
} // namespace
void NBNativeRendererGeometry::synchronize_ribbon(Node3D *host, Dictionary emitter, Dictionary renderer,
                                                  const Array &particles, Camera3D *camera,
                                                  const Transform3D &space) {
    synchronize_ribbon_impl(host, emitter, renderer, particles, nullptr, camera, space);
}
void NBNativeRendererGeometry::synchronize_ribbon_resident(Node3D *host, Dictionary emitter,
                                                           Dictionary renderer,
                                                           const NBRendererRows &rows, Camera3D *camera,
                                                           const Transform3D &space) {
    synchronize_ribbon_impl(host, emitter, renderer, Array(), &rows, camera, space);
}
} // namespace godot
