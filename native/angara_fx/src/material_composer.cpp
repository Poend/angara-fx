#include "material_composer.h"
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <mutex>
#include <unordered_map>
namespace godot {
namespace {
using namespace nbmaterial;
struct ComposedShaderEntry {
    String code;
    Ref<Shader> shader;
    bool interface_ok = false;
};
std::mutex composed_shader_mutex;
std::unordered_map<int64_t, ComposedShaderEntry> composed_shader_cache;
Array filter(const Array &modes, const String &prefix, bool include) {
    Array result;
    for (int64_t i = 0; i < modes.size(); ++i) {
        String mode = modes[i];
        if (mode.begins_with(prefix) == include)
            result.append(mode);
    }
    return result;
}
Array lit_modes(const Array &modes) {
    Array result;
    if (modes.has("specular_disabled"))
        result.append("specular_disabled");
    return result;
}
Array remove_lighting(const Array &modes) {
    Array result;
    for (int64_t i = 0; i < modes.size(); ++i) {
        String mode = modes[i];
        if (mode != "unshaded" && mode != "specular_disabled")
            result.append(mode);
    }
    return result;
}
String context_label(int64_t index) {
    return "Context" + String::num_int64(index) + ": ";
}
} // namespace
Array NBNativeMaterialComposer::common_modes(const Array &modes) {
    Array result;
    for (int64_t i = 0; i < modes.size(); ++i) {
        String mode = modes[i];
        if (!mode.begins_with("cull_") && !mode.begins_with("blend_") && mode != "unshaded" &&
            mode != "specular_disabled")
            result.append(mode);
    }
    return result;
}
Dictionary NBNativeMaterialComposer::check_binding_limits(int64_t textures, int64_t samplers,
                                                          const Dictionary &reported, const String &driver) {
    TypedArray<String> errors, requirements;
    Dictionary observations,
        result = dict({{"errors", errors}, {"requirements", requirements}, {"observations", observations}});
    const RenderingDevice::Limit limits[] = {RenderingDevice::LIMIT_MAX_TEXTURES_PER_UNIFORM_SET,
                                             RenderingDevice::LIMIT_MAX_TEXTURES_PER_SHADER_STAGE,
                                             RenderingDevice::LIMIT_MAX_SAMPLERS_PER_UNIFORM_SET,
                                             RenderingDevice::LIMIT_MAX_SAMPLERS_PER_SHADER_STAGE};
    const char *names[] = {"textures_per_uniform_set", "textures_per_shader_stage",
                           "samplers_per_uniform_set", "samplers_per_shader_stage"};
    for (int i = 0; i < 4; ++i) {
        int64_t value = reported.get(int64_t(limits[i]), 0), count = i < 2 ? textures : samplers;
        String status = "finite", name = names[i];
        if (driver == "d3d12" && limits[i] == RenderingDevice::LIMIT_MAX_TEXTURES_PER_SHADER_STAGE &&
            value == -1)
            status = "unbounded_uint64_sentinel";
        else if (value <= 0) {
            status = "unknown";
            errors.append("Cannot validate composed " + name + String(": device returned ") +
                          String::num_int64(value) + ".");
        } else if (driver == "d3d12" && value == (1LL << 30)) {
            status = "engine_safe_unbounded";
            if (!requirements.has("d3d12_synthetic_limits_require_gpu_shader_validation"))
                requirements.append("d3d12_synthetic_limits_require_gpu_shader_validation");
            if (count > value)
                errors.append("Composed " + name + String(" count") + String::num_int64(count) +
                              " exceeds engine bound" + String::num_int64(value) + ".");
        } else if (count > value)
            errors.append("Composed " + name + String(" count") + String::num_int64(count) +
                          " exceeds device limit" + String::num_int64(value) + ".");
        observations[name] = dict({{"reported", value}, {"classification", status}, {"requested", count}});
    }
    return result;
}
Dictionary NBNativeMaterialComposer::build(const TypedArray<Dictionary> &contexts, const String &render_pass,
                                           const Ref<Script> &schema) {
    TypedArray<String> errors;
    Dictionary result =
        dict({{"supported", false}, {"material", Variant()}, {"errors", errors}, {"protocol_version", 1}});
    if (render_pass != "surface" && render_pass != "distortion" && render_pass != "native_surface") {
        errors.append("Unsupported system material pass.");
        return result;
    }
    TypedArray<Dictionary> aliases, compiled;
    bool refractive = false, has_refractive_ribbon = false, all_inline = true;
    if (contexts.is_empty() || contexts.size() > 64) {
        errors.append("System composition requires between1 and64 renderer contexts.");
        return result;
    }
    Dictionary features = dict({{"particle", true}}), blend_modes, uniforms, mesh_uv_contexts,
               sampler_states = dict({{"filter_nearest, repeat_disable", true}}), global_values;
    Array modes, first_culling, lighting_modes;
    bool mixed_depth = false;
    bool mixed_culling = false, light_present = false, lit_seen = false, unlit_seen = false,
         native_premultiplied = false;
    TypedArray<String> declarations, requirements;
    int64_t texture_count = 1;
    for (int64_t index = 0; index < contexts.size(); ++index) {
        Dictionary context = contexts[index];
        Ref<ShaderMaterial> material = context.get("material", Variant());
        TypedArray<String> validation = NBNativeMaterialPrograms::validate(material, schema);
        for (int64_t i = 0; i < validation.size(); ++i)
            errors.append(context_label(index) + String(validation[i]));
        if (!validation.is_empty())
            continue;
        int64_t kind = context.get("renderer_kind", -1);
        if (kind < 1 || kind > 3) {
            errors.append(context_label(index) +
                          "system composition requires sprite, ribbon or mesh geometry.");
            continue;
        }
        Variant grid_v = context.get("subimage_size", Variant());
        Vector2 grid = grid_v.get_type() == Variant::VECTOR2 ? Vector2(grid_v) : Vector2();
        if (grid_v.get_type() != Variant::VECTOR2 || !grid.is_finite() || grid.x < 1 || grid.y < 1) {
            errors.append(context_label(index) + "invalid renderer atlas grid.");
            continue;
        }
        int64_t mask = context.get("dynamic_mask", 0);
        if (mask < 0 || mask > 65535) {
            errors.append(context_label(index) + "invalid material parameter validity mask.");
            continue;
        }
        Dictionary program = material->get_meta("angara_fx_material_program"),
                   values = NBNativeMaterialPrograms::current_values(material);
        Ref<Resource> graph = program["graph"];
        String prefix = "nb_m" + String::num_int64(index) + "_";
        Dictionary roots = graph->get("outputs");
        if (roots.has("MaterialAttributes") || roots.has("FrontMaterial")) {
            nbmaterial::Context links(graph);
            links.resolve_outputs(graph->get("material_properties"), links.node_map(graph->get("nodes")));
            roots = links.output_pins;
        }
        bool has_refraction = roots.has("Refraction") && !text(roots["Refraction"], "source").is_empty();
        refractive |= has_refraction;
        String component_pass =
            render_pass == "distortion" && !has_refraction ? String("surface") : render_pass;
        Dictionary comp_opts = dict({{"embedded", true},
                                     {"batch", true},
                                     {"symbol_prefix", prefix},
                                     {"values", values},
                                     {"native_texture_formats", program["native_texture_formats"]},
                                     {"render_pass", component_pass}});
        // Both native passes sample the same UVs and resident mip chain.
        comp_opts["native_refractive_ribbon"] = kind == 2 && has_refraction &&
                                                (component_pass == "native_surface" || component_pass == "distortion");
        comp_opts["native_sprite"] = kind == 1 && component_pass == "native_surface";
        Dictionary vr_map;
        auto merge_dict_residency = [&](const Dictionary &src) {
            Array ks = src.keys();
            for (int64_t ki = 0; ki < ks.size(); ++ki) {
                String k = String(ks[ki]);
                if (k.ends_with("verified_residency") && src[ks[ki]].get_type() == Variant::DICTIONARY)
                    vr_map.merge(Dictionary(src[ks[ki]]), true);
            }
        };
        auto merge_obj_residency = [&](const Ref<Resource> &res) {
            if (res.is_null())
                return;
            TypedArray<StringName> mlist = res->get_meta_list();
            for (int64_t mi = 0; mi < mlist.size(); ++mi) {
                if (String(mlist[mi]).ends_with("verified_residency")) {
                    Variant mv = res->get_meta(mlist[mi]);
                    if (mv.get_type() == Variant::DICTIONARY)
                        vr_map.merge(Dictionary(mv), true);
                }
            }
        };
        merge_dict_residency(program);
        merge_obj_residency(material);
        merge_obj_residency(graph);
        merge_dict_residency(context);
        // Also inspect bound Texture2D resources on the material for attached verified residency metadata
        Array val_keys = values.keys();
        for (int64_t vi = 0; vi < val_keys.size(); ++vi) {
            Variant vv = values[val_keys[vi]];
            if (vv.get_type() != Variant::OBJECT)
                continue;
            Ref<Resource> tres = vv;
            if (tres.is_null())
                continue;
            Variant tvr;
            TypedArray<StringName> tmlist = tres->get_meta_list();
            for (int64_t mi = 0; mi < tmlist.size(); ++mi) {
                if (String(tmlist[mi]).ends_with("verified_residency")) {
                    tvr = tres->get_meta(tmlist[mi]);
                    break;
                }
            }
            if (tvr.get_type() == Variant::DICTIONARY && !Dictionary(tvr).is_empty()) {
                Dictionary tvd = tvr;
                String tpath = String(tvd.get("texture_path", tvd.get("path", "")));
                String psha = String(tvd.get("source_package_sha256", ""));
                if (!tpath.is_empty())
                    vr_map[tpath] = tvd;
                if (!psha.is_empty()) {
                    vr_map[psha] = tvd;
                    if (!tpath.is_empty())
                        vr_map[tpath + "|" + psha] = tvd;
                }
                vr_map[String(val_keys[vi])] = tvd;
            }
        }
        if (!vr_map.is_empty())
            comp_opts["verified_residency"] = vr_map;
        auto is_explicit_false = [](const Variant &v) -> bool {
            if (v.get_type() == Variant::BOOL)
                return !bool(v);
            if (v.get_type() == Variant::INT)
                return int64_t(v) == 0;
            return false;
        };
        const int64_t mat_slot = int64_t(context.get("material_slot", index));
        comp_opts["material_slot"] = mat_slot;
        // A world-oriented sprite can be just as oblique as a mesh. Bind
        // its verified resident tail so hardware filters both UV axes.
        comp_opts["geometry_uvs"] = kind == 1 || kind == 2 || kind == 3;
        Dictionary sec_contract;
        if (context.get("section_contract", Variant()).get_type() == Variant::DICTIONARY)
            sec_contract = Dictionary(context["section_contract"]);
        else if (material->has_meta("section_contract") &&
                 material->get_meta("section_contract").get_type() == Variant::DICTIONARY)
            sec_contract = Dictionary(material->get_meta("section_contract"));
        if (sec_contract.has(mat_slot) && sec_contract[mat_slot].get_type() == Variant::DICTIONARY)
            sec_contract = Dictionary(sec_contract[mat_slot]);
        else if (sec_contract.has(String::num_int64(mat_slot)) &&
                 sec_contract[String::num_int64(mat_slot)].get_type() == Variant::DICTIONARY)
            sec_contract = Dictionary(sec_contract[String::num_int64(mat_slot)]);
        if (bool(context.get("disable_direct_specular", false)) ||
            bool(sec_contract.get("disable_direct_specular", false)) ||
            (material->has_meta("disable_direct_specular") && bool(material->get_meta("disable_direct_specular"))) ||
            (context.has("direct_specular_enabled") && is_explicit_false(context["direct_specular_enabled"])) ||
            (sec_contract.has("direct_specular_enabled") && is_explicit_false(sec_contract["direct_specular_enabled"])) ||
            (material->has_meta("direct_specular_enabled") &&
             is_explicit_false(material->get_meta("direct_specular_enabled"))) ||
            (context.has("direct_specular_participation") &&
             is_explicit_false(context["direct_specular_participation"])) ||
            (sec_contract.has("direct_specular_participation") &&
             is_explicit_false(sec_contract["direct_specular_participation"])) ||
            (material->has_meta("direct_specular_participation") &&
             is_explicit_false(material->get_meta("direct_specular_participation"))))
            comp_opts["disable_direct_specular"] = true;
        String sec_lighting = String(context.get("lighting_model", sec_contract.get("lighting_model", "")));
        if (sec_lighting.is_empty() && material->has_meta("lighting_model"))
            sec_lighting = String(material->get_meta("lighting_model"));
        if (!sec_lighting.is_empty())
            comp_opts["lighting_model"] = sec_lighting;
        Dictionary trace, component = NBNativeMaterialCompiler::compile(
                              graph, Dictionary(), comp_opts, trace);
        Array diagnostics = component["diagnostics"];
        for (int64_t i = 0; i < diagnostics.size(); ++i) {
            Dictionary diagnostic = diagnostics[i];
            if (diagnostic.get("severity", Variant()) == Variant("error"))
                errors.append(
                    context_label(index) +
                    Variant(diagnostic.get("message", Variant(diagnostic).stringify())).stringify());
        }
        if (text(component, "shader_code").is_empty())
            continue;
        Dictionary parts = component["parts"];
        if (render_pass == "distortion" && !has_refraction)
            parts["fragment"] = list({"discard;"});
        aliases.append(Dictionary(parts["uniform_aliases"]).duplicate());
        String source_blend = parts["source_blend"],
               blending = source_blend == "BLEND_Additive"
                              ? "blend_add"
                              : (source_blend == "BLEND_Translucent" ? "blend_mix" :
                                 (source_blend == "BLEND_AlphaComposite" ? "blend_premul_alpha" : "opaque"));
        if (blending == "opaque")
            errors.append(context_label(index) + "opaque geometry belongs in the depth-writing pass.");
        blend_modes[blending] = true;
        native_premultiplied |= bool(parts["native_premultiplied_additive"]);
        Array component_modes = parts["render_modes"];
        // NiagaraRendererRibbons applies the shape's backface override at mesh
        // submission, independently of whether the material is two-sided.
        if (kind == 2 && bool(context.get("disable_ribbon_culling", false))) {
            component_modes = filter(component_modes, "cull_", false);
            component_modes.push_front("cull_disabled");
            parts["render_modes"] = component_modes;
        }
        if (index == 0) {
            modes = component_modes.duplicate();
            first_culling = filter(modes, "cull_", true);
        } else if (common_modes(component_modes) != common_modes(modes)) {
            Array lhs = common_modes(component_modes), rhs = common_modes(modes);
            lhs.erase("depth_test_disabled");
            rhs.erase("depth_test_disabled");
            // Distortion uses the same reverse-Z comparison per draw as the
            // surface pass. A pass-wide depth test would clip overlay slots.
            if (lhs == rhs)
                mixed_depth = true;
            else
                errors.append(context_label(index) +
                              "incompatible render modes cannot share one ordered surface.");
        }
        if (render_pass == "surface") {
            if (component_modes.has("unshaded"))
                unlit_seen = true;
            else {
                Array current_lit = lit_modes(component_modes);
                bool current_light = !text(parts, "light").is_empty();
                if (lit_seen) {
                    if (current_light != light_present)
                        errors.append(context_label(index) +
                                      "incompatible lit paths (default/custom lighting) "
                                      "require an explicit common implementation.");
                    // Allow mixed per-section direct specular: only keep shader-wide specular_disabled
                    // when every lit section disables direct specular; otherwise suppress per-slot via SPECULAR = 0.0.
                    if (current_lit != lighting_modes) {
                        lighting_modes = Array();
                        modes = filter(modes, "specular_disabled", false);
                    }
                } else {
                    lit_seen = true;
                    lighting_modes = current_lit;
                    light_present = current_light;
                }
            }
        }
        if (filter(component_modes, "cull_", true) != first_culling)
            mixed_culling = true;
        // Direct SceneColor reads in this pass share the pre-translucency snapshot.
        // A single deferred context requires a deferred pass for the batch.
        has_refractive_ribbon |= has_refraction && kind == 2;
        if (has_refraction && (source_blend != "BLEND_Translucent" ||
                               text(parts, "lighting_model") != "MSM_Unlit" ||
                               !Dictionary(parts["features"]).has("scene_color_direct")))
            all_inline = false;
        features.merge(parts["features"], true);
        Array component_declarations = parts["declarations"];
        for (int64_t i = 0; i < component_declarations.size(); ++i) {
            String declaration = component_declarations[i];
            const bool is_surface_light_decl =
                declaration == "varying float nb_mat_specular;" ||
                declaration == "varying float nb_mat_anisotropy;" ||
                declaration.begins_with("vec2 nb_env_brdf_approx(") ||
                declaration.begins_with("uniform float nb_direct_light_scale");
            if (is_surface_light_decl && render_pass != "surface")
                continue;
            // These declarations are shared by all scene-normal readers.
            // Compare the whole guarded sampler block or helper definition.
            if ((declaration.contains("uniform sampler2D nb_scene_normals :") ||
                 declaration.begins_with("vec3 nb_reconstruct_scene_world_normal(") ||
                 declaration == "const bool nb_scene_color_direct = true;" ||
                 declaration.begins_with("varying vec4 nb_vi_pack_") ||
                 declaration == "varying float nb_mat_specular;" ||
                 declaration == "varying float nb_mat_anisotropy;" ||
                 declaration.begins_with("vec2 nb_env_brdf_approx(")) &&
                declarations.has(declaration))
                continue;
            if ((declaration == "uniform vec4 nb_directional_extent[8];" || declaration == "const bool nb_scene_color_direct = true;") && declarations.has(declaration))
                continue;
            if (declaration.begins_with("uniform float nb_source_angle_degrees") &&
                declarations.has(declaration))
                continue;
            if (declaration.begins_with("uniform float nb_direct_light_scale")) {
                bool has_dls = false;
                for (int64_t di = 0; di < declarations.size(); ++di) {
                    if (String(declarations[di]).begins_with("uniform float nb_direct_light_scale")) {
                        has_dls = true;
                        break;
                    }
                }
                if (has_dls)
                    continue;
            }
            declarations.append(declaration);
            if (declaration.begins_with("uniform sampler")) {
                ++texture_count;
                sampler_states[declaration.get_slice(":", 1).strip_edges()] = true;
            }
        }
        Dictionary mapping = parts["uniform_aliases"], component_uniforms = component["uniforms"];
        Array keys = mapping.keys();
        for (int64_t i = 0; i < keys.size(); ++i)
            uniforms[keys[i]] = component_uniforms[keys[i]];
        for (const char *key :
             {"simulation_time", "nb_source_exposure", "nb_mesh_bounds_min", "nb_mesh_bounds_size", "nb_object_world_center",
              "nb_component_to_world", "nb_has_component_transform", "nb_view_temporal_aa_jitter"}) {
            if (!component_uniforms.has(key))
                continue;
            Variant value = values.get(key, component_uniforms[key]);
            if (global_values.has(key) && global_values[key] != value)
                errors.append(context_label(index) + "shared " + key + " differs across renderer contexts.");
            global_values[key] = value;
        }
        String c = "nb_c" + String::num_int64(index);
        // A composed draw can contain several unrelated mesh surfaces. The
        // UV texture, stride and fallback must travel with each source slot.
        const Dictionary component_features = parts["features"];
        if (kind == 3 && component_features.has("uv1_fallback")) {
            const bool extra = component_features.has("extra_uv") && values.get("nb_extra_uv", Variant()).get_type() == Variant::OBJECT;
            mesh_uv_contexts[String::num_int64(index)] = extra;
            Dictionary slot_aliases = aliases[index];
            auto bind_uv = [&](const String &suffix, const Variant &initial) {
                const String key = c + "_" + suffix;
                const String original = "nb_" + suffix;
                slot_aliases[key] = original;
                uniforms[key] = values.get(original, initial);
            };
            bind_uv("uv1_fallback_to_uv0", false);
            if (extra) {
                bind_uv("extra_uv", Variant());
                bind_uv("extra_uv_enabled", false);
                bind_uv("extra_uv_channels", 0);
                ++texture_count;
            }
        }
        declarations.append("uniform vec2 " + c + "_grid = vec2(1.0);\nuniform int " + c +
                            "_mask = 0;\nuniform int " + c + "_blend = 0;\nuniform int " + c + "_kind = 1;");
        uniforms[c + "_grid"] = grid;
        uniforms[c + "_mask"] = mask;
        uniforms[c + "_blend"] = bool(context.get("subimage_blend", false)) ? 1 : 0;
        uniforms[c + "_kind"] = kind;
        Array component_requirements = component["requirements"];
        for (int64_t i = 0; i < component_requirements.size(); ++i) {
            String requirement = component_requirements[i];
            if (!requirements.has(requirement))
                requirements.append(requirement);
        }
        compiled.append(component);
    }
    if (!errors.is_empty() || compiled.size() != contexts.size())
        return result;
    if (mixed_culling) {
        modes = filter(modes, "cull_", false);
        modes.push_front("cull_disabled");
    }
    if (render_pass == "distortion" && !refractive) {
        errors.append("System distortion requires a refractive context.");
        return result;
    }
    if (!modes.has("blend_mix") && !modes.has("blend_add") && !modes.has("blend_premul_alpha")) {
        errors.append("Initial shared-surface composition requires compatible transparent render modes.");
        return result;
    }
    bool mixed_blending = blend_modes.size() > 1 && render_pass == "surface",
         premultiplied_surface = render_pass == "surface" && (mixed_blending || native_premultiplied);
    if (premultiplied_surface) {
        modes = filter(modes, "blend_", false);
        modes.append("blend_premul_alpha");
    }
    result["mixed_blending"] = mixed_blending;
    bool mixed_lighting = lit_seen && unlit_seen;
    if (mixed_lighting) {
        modes = remove_lighting(modes);
        modes.append_array(lighting_modes);
        declarations.append("uniform float nb_unlit_emission_scale = 1.0;");
        uniforms["nb_unlit_emission_scale"] = 1.0;
        requirements.append("mixed_lighting_requires_active_view_emission_normalization");
    }
    result["mixed_lighting"] = mixed_lighting;
    if (has_refractive_ribbon && all_inline && render_pass == "surface")
        declarations.append("const bool nb_inline_scene_ribbon = true;");
    // One hardware depth state cannot represent a mixed translucent queue.
    // Compare reverse-Z scene depth in the branches that actually test depth.
    if (mixed_depth) {
        if (!modes.has("depth_test_disabled"))
            modes.append("depth_test_disabled");
        features["depth"] = true;
    }
    if (features.has("depth"))
        ++texture_count;
    if (features.has("pno") || features.has("scene_color_direct")) {
        ++texture_count;
        sampler_states["filter_linear, repeat_disable"] = true;
    }
    result["texture_uniform_count"] = texture_count;
    result["sampler_state_count"] = sampler_states.size();
    RenderingDevice *device = RenderingServer::get_singleton()->get_rendering_device();
    if (device) {
        Dictionary reported;
        for (RenderingDevice::Limit limit : {RenderingDevice::LIMIT_MAX_TEXTURES_PER_UNIFORM_SET,
                                             RenderingDevice::LIMIT_MAX_TEXTURES_PER_SHADER_STAGE,
                                             RenderingDevice::LIMIT_MAX_SAMPLERS_PER_UNIFORM_SET,
                                             RenderingDevice::LIMIT_MAX_SAMPLERS_PER_SHADER_STAGE})
            reported[int64_t(limit)] = int64_t(device->limit_get(limit));
        Dictionary limits =
            check_binding_limits(texture_count, sampler_states.size(), reported,
                                 RenderingServer::get_singleton()->get_current_rendering_driver_name());
        result["binding_limits"] = limits["observations"];
        errors.append_array(limits["errors"]);
        requirements.append_array(limits["requirements"]);
        if (!errors.is_empty())
            return result;
    } else
        requirements.append("rendering_device_limits_require_validation_when_a_device_is_available");
    TypedArray<String> composed_frag_refs, composed_vert_refs;
    for (int64_t index = 0; index < compiled.size(); ++index) {
        Dictionary component = compiled[index], parts = component["parts"];
        composed_frag_refs.append(join(parts["fragment"], "\n"));
        String ltext = text(parts, "light");
        if (!ltext.is_empty())
            composed_frag_refs.append(ltext);
        composed_vert_refs.append(join(parts["vertex"], "\n"));
    }
    if (mixed_depth)
        composed_frag_refs.append("nb_depth_texture");
    features["mesh_uv_contexts"] = mesh_uv_contexts;
    Dictionary support = NBNativeMaterialCompiler::support_for_features_pruned(
        features, true, join(composed_frag_refs, "\n"), join(composed_vert_refs, "\n"));
    uniforms.merge(support["uniforms"], true);
    uniforms.merge(global_values, true);
    bool gpu_quad_mode = false;
    if (render_pass == "surface") {
        for (int64_t index = 0; index < contexts.size(); ++index) {
            if (bool(Dictionary(contexts[index]).get("gpu_quad_mode", false))) {
                gpu_quad_mode = true;
                break;
            }
        }
    }
    TypedArray<String> vertex, fragment, light;
    if (gpu_quad_mode) {
        declarations.append("uniform bool nb_gpu_quad_active = false;\nuniform int nb_gpu_quad_stride = 11;");
        uniforms["nb_gpu_quad_active"] = false;
        uniforms["nb_gpu_quad_stride"] = 11;
        vertex.append(
            "int nb_attr_idx = int(CUSTOM1.y);\n"
            "int nb_ctx_slot = int(CUSTOM1.x);\n"
            "vec4 nb_gpu_dyn0 = CUSTOM0;\n"
            "if (nb_gpu_quad_active) {\n"
            "  int nb_w = max(textureSize(nb_particle_attributes, 0).x, 1);\n"
            "  int nb_total = int(texelFetch(nb_particle_attributes, ivec2(0, 0), 0).x + 0.5);\n"
            "  if (nb_attr_idx >= nb_total) {\n"
            "    VERTEX = vec3(0.0);\n"
            "    NORMAL = vec3(0.0, 0.0, 1.0);\n"
            "    TANGENT = vec3(1.0, 0.0, 0.0);\n"
            "    BINORMAL = vec3(0.0, 1.0, 0.0);\n"
            "    nb_ctx_slot = -1;\n"
            "    nb_attr_idx = -1;\n"
            "  } else {\n"
            "    nb_attr_idx = nb_attr_idx + 1;\n"
            "    int nb_base = nb_attr_idx * max(nb_gpu_quad_stride, 1);\n"
            "    COLOR = texelFetch(nb_particle_attributes, ivec2((nb_base + 4) % nb_w, (nb_base + 4) / nb_w), 0);\n"
            "    vec4 nb_c0 = texelFetch(nb_particle_attributes, ivec2((nb_base + 5) % nb_w, (nb_base + 5) / nb_w), 0);\n"
            "    vec4 nb_c1 = texelFetch(nb_particle_attributes, ivec2((nb_base + 6) % nb_w, (nb_base + 6) / nb_w), 0);\n"
            "    vec4 nb_c2 = texelFetch(nb_particle_attributes, ivec2((nb_base + 7) % nb_w, (nb_base + 7) / nb_w), 0);\n"
            "    vec4 nb_or = texelFetch(nb_particle_attributes, ivec2((nb_base + 8) % nb_w, (nb_base + 8) / nb_w), 0);\n"
            "    vec4 nb_rt = texelFetch(nb_particle_attributes, ivec2((nb_base + 9) % nb_w, (nb_base + 9) / nb_w), 0);\n"
            "    nb_gpu_dyn0 = texelFetch(nb_particle_attributes, ivec2((nb_base + 10) % nb_w, (nb_base + 10) / nb_w), 0);\n"
            "    nb_ctx_slot = int(nb_rt.y + 0.5);\n"
            "    float nb_src_tsign = dot(cross(NORMAL, TANGENT), BINORMAL) < 0.0 ? -1.0 : 1.0;\n"
            "    VERTEX = nb_c0.xyz * VERTEX.x + nb_c1.xyz * VERTEX.y + nb_c2.xyz * VERTEX.z + nb_or.xyz;\n"
            "    mat3 nb_b = mat3(nb_c0.xyz, nb_c1.xyz, nb_c2.xyz);\n"
            "    float nb_det = determinant(nb_b);\n"
            "    mat3 nb_nb = abs(nb_det) > 1e-20 ? transpose(inverse(nb_b)) : mat3(1.0);\n"
            "    vec3 nb_n_out = nb_nb * NORMAL;\n"
            "    float nb_n_len = length(nb_n_out);\n"
            "    NORMAL = nb_n_len > 0.0 ? nb_n_out / nb_n_len : vec3(0.0, 0.0, 1.0);\n"
            "    vec3 nb_t_out = nb_b * TANGENT;\n"
            "    float nb_t_len = length(nb_t_out);\n"
            "    TANGENT = nb_t_len > 0.0 ? nb_t_out / nb_t_len : vec3(1.0, 0.0, 0.0);\n"
            "    vec3 nb_bn_out = cross(NORMAL, TANGENT) * (nb_src_tsign * nb_rt.z);\n"
            "    float nb_bn_len = length(nb_bn_out);\n"
            "    BINORMAL = nb_bn_len > 0.0 ? nb_bn_out / nb_bn_len : vec3(0.0, 1.0, 0.0);\n"
            "  }\n"
            "}");
        vertex.append("nb_context_slot = nb_ctx_slot;");
    } else {
        vertex.append("nb_context_slot = int(CUSTOM1.x);");
    }
    vertex.append("nb_subimage_size = vec3(1.0, 1.0, 0.0); nb_dynamic_parameter_valid_mask = 0; nb_subimage_blend_flag "
                  "= 0; nb_renderer_kind = -1;");
    for (int64_t index = 0; index < contexts.size(); ++index) {
        String i = String::num_int64(index), c = "nb_c" + i;
        vertex.append(String(index == 0 ? "if" : "else if") + " (nb_context_slot == " + i +
                      ") { nb_subimage_size.xy = " + c + "_grid; nb_dynamic_parameter_valid_mask = " + c +
                      "_mask; nb_subimage_blend_flag = " + c + "_blend; nb_renderer_kind = " + c +
                      "_kind; }");
    }
    if (gpu_quad_mode) {
        Array sv = support["vertex"];
        for (int64_t i = 0; i < sv.size(); ++i) {
            String line = sv[i];
            line = line.replace("int(CUSTOM1.y)", "nb_attr_idx").replace("CUSTOM0", "nb_gpu_dyn0");
            vertex.append(line);
        }
    } else {
        vertex.append_array(support["vertex"]);
    }
    for (int64_t index = 0; index < compiled.size(); ++index) {
        Dictionary component = compiled[index], parts = component["parts"];
        Array lines = parts["vertex"];
        if (!lines.is_empty())
            vertex.append("if (nb_context_slot == " + String::num_int64(index) + ") {\n" + join(lines, "\n") +
                          "\n}");
    }
    fragment.append("ALBEDO = vec3(0.0); EMISSION = vec3(0.0); ALPHA = 0.0;");
    if (render_pass == "surface" && declarations.has("varying float nb_mat_specular;"))
        fragment.append("nb_mat_specular = 0.5;");
    for (int64_t index = 0; index < compiled.size(); ++index) {
        Dictionary component = compiled[index], parts = component["parts"];
        Array component_modes = parts["render_modes"];
        String culling, blending, lighting;
        if (mixed_lighting && component_modes.has("unshaded"))
            lighting = "\nEMISSION = ALBEDO * nb_unlit_emission_scale; ALBEDO = vec3(0.0); SPECULAR = 0.0; "
                       "METALLIC = 0.0; ROUGHNESS = 1.0; AO = 1.0;";
        else if (!component_modes.has("unshaded") && component_modes.has("specular_disabled") &&
                 !modes.has("specular_disabled"))
            lighting = "\nSPECULAR = 0.0;";
        if (premultiplied_surface && !bool(parts["native_premultiplied_additive"]) &&
            parts["source_blend"] != Variant("BLEND_AlphaComposite"))
            blending = String("\nPREMUL_ALPHA_FACTOR = ALPHA; EMISSION *= ALPHA;") +
                       (parts["source_blend"] == Variant("BLEND_Additive") ? " ALPHA = 0.0;" : "");
        else if (premultiplied_surface && bool(parts["native_premultiplied_additive"]) && mixed_lighting &&
                 component_modes.has("unshaded"))
            blending = "\nEMISSION *= PREMUL_ALPHA_FACTOR;";
        if (mixed_culling) {
            if (component_modes.has("cull_back"))
                culling = "if (!FRONT_FACING) { discard; }\n";
            else if (component_modes.has("cull_front"))
                culling = "if (FRONT_FACING) { discard; }\n";
        }
        if (mixed_depth && !component_modes.has("depth_test_disabled"))
            culling += "if (FRAGCOORD.z < textureLod(nb_depth_texture, SCREEN_UV, 0.0).r) discard;\n";
        String condition = String(index == 0 ? "if" : "else if") +
                           " (nb_context_slot == " + String::num_int64(index) + ") {\n";
        fragment.append(condition + culling + join(parts["fragment"], "\n") + lighting + blending + "\n}");
        if (light_present)
            light.append(condition + text(parts, "light") + "\n}");
    }
    String shader_code = "shader_type spatial;\nrender_mode " + join(modes, ", ") + ";\n" +
                         text(support, "header") + "\n" + join(declarations, "\n") + "\nvoid vertex() {\n" +
                         join(vertex, "\n") + "\n}\nvoid fragment() {\n" + join(fragment, "\n") + "\n}\n";
    if (light_present)
        shader_code += "void light() {\n" + join(light, "\n") + "\n}\n";
    result["parts"] = dict({{"support", dict({{"header", support["header"]}, {"vertex", Array()}})},
                            {"declarations", declarations},
                            {"vertex", vertex},
                            {"fragment", fragment},
                            {"light", light_present ? join(light, "\n") : String()},
                            {"render_modes", modes}});
    result["uniforms"] = uniforms;
    result["shader_code"] = shader_code;
    Array source_blends, texture_bindings;
    for (int64_t i = 0; i < compiled.size(); ++i) {
        Dictionary component = compiled[i], parts = component["parts"];
        source_blends.append(parts["source_blend"]);
        // Each component already uses its context prefix. Preserve that exact
        // uniform name so raster lowering can resolve its UE sampler state.
        const Array bindings = component.get("parameter_bindings", Array());
        for (const Variant &entry : bindings) {
            const Dictionary binding = entry;
            if (binding.has("effective_filter") && binding.has("uniform"))
                texture_bindings.append(binding);
        }
    }
    result["source_blends"] = source_blends;
    if (render_pass == "distortion" || render_pass == "native_surface") {
        result["parameter_bindings"] = texture_bindings;
        result["supported"] = true;
        return result;
    }
    Ref<Shader> shader;
    bool interface_ok = false;
    const int64_t code_hash = shader_code.hash();
    {
        std::lock_guard<std::mutex> guard(composed_shader_mutex);
        auto found = composed_shader_cache.find(code_hash);
        if (found != composed_shader_cache.end() && found->second.code == shader_code &&
            found->second.shader.is_valid()) {
            shader = found->second.shader;
            interface_ok = found->second.interface_ok;
        }
    }
    if (shader.is_null()) {
        shader.instantiate();
        shader->set_code(shader_code);
        Dictionary declared;
        TypedArray<Dictionary> shader_uniforms = shader->get_shader_uniform_list();
        for (int64_t i = 0; i < shader_uniforms.size(); ++i) {
            Dictionary uniform = shader_uniforms[i];
            declared[Variant(uniform["name"]).stringify()] = true;
        }
        interface_ok =
            declared.has("nb_particle_attributes") && declared.has("nb_particle_attribute_stride");
        std::lock_guard<std::mutex> guard(composed_shader_mutex);
        if (composed_shader_cache.size() >= 128)
            composed_shader_cache.clear();
        composed_shader_cache[code_hash] = {shader_code, shader, interface_ok};
    }
    if (!interface_ok) {
        errors.append("Generated system shader did not pass the shader-language interface check.");
        return result;
    }
    Ref<ShaderMaterial> material;
    material.instantiate();
    material->set_shader(shader);
    Array keys = uniforms.keys();
    for (int64_t i = 0; i < keys.size(); ++i)
        material->set_shader_parameter(keys[i], uniforms[keys[i]]);
    material->set_meta("angara_fx_system_material", dict({{"schema_version", 1},
                                                               {"protocol_version", 1},
                                                               {"contexts", contexts.size()},
                                                               {"requirements", requirements},
                                                               {"mixed_lighting", mixed_lighting},
                                                               {"visual_parity", "unverified"}}));
    material->set_meta("angara_fx_system_program",
                       NBNativeMaterialPrograms::seal_system(shader_code, contexts, aliases, uniforms));
    if (gpu_quad_mode)
        material->set_meta("angara_fx_gpu_quad_mode", true);
    result["material"] = material;
    result["supported"] = true;
    result["requirements"] = requirements;
    result["texture_uniform_count"] = texture_count;
    return result;
}
void NBNativeMaterialComposer::clear_cache() {
    std::lock_guard<std::mutex> guard(composed_shader_mutex);
    composed_shader_cache.clear();
}
void NBNativeMaterialComposer::_bind_methods() {
    ClassDB::bind_static_method("NBNativeMaterialComposer",
                                D_METHOD("build", "contexts", "render_pass", "schema"),
                                &NBNativeMaterialComposer::build);
    ClassDB::bind_static_method("NBNativeMaterialComposer", D_METHOD("common_modes", "modes"),
                                &NBNativeMaterialComposer::common_modes);
    ClassDB::bind_static_method(
        "NBNativeMaterialComposer",
        D_METHOD("check_binding_limits", "textures", "samplers", "reported", "driver"),
        &NBNativeMaterialComposer::check_binding_limits);
}
} // namespace godot
