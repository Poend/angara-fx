#include "raster_pass.h"
#include "composite_renderer.h"
#include "effect_revision.h"
#include "lighting_volume.h"
#include "geometry_cache.h"
#include "render_policy.h"
#include "particle_lights.h"
#include "material_programs.h"
#include "material_derived.h"
#include "raster_material_program.h"
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/classes/multi_mesh_instance3d.hpp>
#include <godot_cpp/classes/multi_mesh.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/texture3d.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <cmath>
#include <chrono>
namespace godot {
namespace {
Variant cached_shader_param(const Ref<ShaderMaterial> &material, const StringName &name) {
    if (auto *revision = NBNativeEffectRevision::current_revision) {
        uint64_t id = material->get_instance_id();
        Dictionary &params = revision->frame_shader_params[id];
        if (params.has(name))
            return params[name];
        Variant v = material->get_shader_parameter(name);
        params[name] = v;
        return v;
    }
    return material->get_shader_parameter(name);
}
void invalidate_material_frame_cache(const Ref<ShaderMaterial> &material) {
    if (auto *revision = NBNativeEffectRevision::current_revision) {
        uint64_t id = material->get_instance_id();
        revision->frame_live_values.erase(id << 1);
        revision->frame_live_values.erase((id << 1) | 1ULL);
        revision->frame_shader_params.erase(id);
    }
}
void set_refraction_flag(const Ref<ShaderMaterial> &material, bool enabled) {
    static const StringName sn_flag("nb_deferred_refraction");
    Variant cur = cached_shader_param(material, sn_flag);
    if (cur.get_type() == Variant::BOOL && bool(cur) == enabled)
        return;
    material->set_shader_parameter(sn_flag, enabled);
    invalidate_material_frame_cache(material);
}
void collect_sampler_fast(const Ref<ShaderMaterial> &material, const StringName &name, bool is_3d,
                          Dictionary &textures) {
    Variant value = cached_shader_param(material, name);
    if (value.get_type() != Variant::OBJECT)
        return;
    Object *object = value.get_validated_object();
    if ((is_3d && Object::cast_to<Texture3D>(object)) || (!is_3d && Object::cast_to<Texture2D>(object)))
        textures[String(name)] = value;
}
bool is_raster_builtin_field(const String &name) {
    return name == "PROJECTION_MATRIX" || name == "INV_PROJECTION_MATRIX" || name == "VIEW_MATRIX" ||
           name == "INV_VIEW_MATRIX" || name == "MODEL_MATRIX" || name == "MODELVIEW_MATRIX" ||
           name == "MODEL_NORMAL_MATRIX" || name == "MODELVIEW_NORMAL_MATRIX" || name == "VIEWPORT_SIZE" ||
           name == "nb_instance_color" || name == "INSTANCE_CUSTOM" || name == "INSTANCE_ID";
}
Ref<Script> resolve_graph_schema(Dictionary &deps, const Ref<Script> &material_program, const Ref<Script> &builder) {
    Ref<Script> cached = deps.get("_cached_graph_schema", Variant());
    if (cached.is_valid())
        return cached;
    if (material_program.is_valid()) {
        Variant g = material_program->get("Graph");
        if (g.get_type() == Variant::OBJECT)
            cached = g;
    }
    if (cached.is_null() && builder.is_valid()) {
        Variant p = builder->get("Program");
        if (p.get_type() == Variant::OBJECT) {
            Ref<Script> ps = p;
            if (ps.is_valid()) {
                Variant g = ps->get("Graph");
                if (g.get_type() == Variant::OBJECT)
                    cached = g;
            }
        }
    }
    if (cached.is_valid())
        deps["_cached_graph_schema"] = cached;
    return cached;
}
} // namespace
const NBNativeRasterPass::CachedProgramLayout &NBNativeRasterPass::cached_program_layout(
    const String &key, const Dictionary &program) {
    if (auto *found = program_layouts.getptr(key))
        return *found;
    CachedProgramLayout layout;
    Array fields = program["fields"], samplers = program["samplers"];
    layout.extra_fields.reserve(size_t(fields.size()));
    for (int n = 0; n < fields.size(); ++n) {
        String name = Dictionary(fields[n])["name"];
        if (!is_raster_builtin_field(name))
            layout.extra_fields.emplace_back(name);
    }
    layout.samplers.reserve(size_t(samplers.size()));
    for (int n = 0; n < samplers.size(); ++n) {
        Dictionary s = samplers[n];
        String type = s["type"];
        if (type == "sampler3D" || type == "sampler2D")
            layout.samplers.emplace_back(StringName(String(s["name"])), type == "sampler3D");
    }
    program_layouts[key] = std::move(layout);
    return *program_layouts.getptr(key);
}
String NBNativeRasterPass::set_view_parameters(double exposure, double limit, const Vector4 &fog) {
    if (!std::isfinite(exposure) || exposure <= 0. || !std::isfinite(limit) || limit <= 0. ||
        !fog.is_finite() || fog.w < 0. || fog.w > 1. ||
        std::min(double(fog.x), std::min(double(fog.y), double(fog.z))) < 0.)
        return "Native view inputs require positive finite exposure/limit and nonnegative integrated fog "
               "with transmittance in [0,1].";
    std::lock_guard<std::mutex> guard(lock);
    view.clear();
    view["nb_view_pre_exposure"] = exposure;
    view["nb_view_color_limit"] = limit;
    view["nb_integrated_fog"] = fog;
    return String();
}
TypedArray<String> NBNativeRasterPass::set_height_fog(const Ref<Resource> &settings) {
    TypedArray<String> errors;
    if (settings.is_valid())
        errors.assign(settings->call("validate"));
    if (!errors.is_empty())
        return errors;
    Dictionary values;
    if (settings.is_valid()) {
        values = settings->call("uniforms");
        values["nb_integrated_fog"] = Vector4(0, 0, 0, 1);
    } else
        values["nb_height_fog_enabled"] = false;
    std::lock_guard<std::mutex> guard(lock);
    height_fog = values;
    return errors;
}
TypedArray<String> NBNativeRasterPass::prepare_player_view(Camera3D *camera) {
    TypedArray<String> errors;
    Dictionary settings;
    {
        std::lock_guard<std::mutex> guard(lock);
        settings = options.duplicate();
        if (disposed)
            errors.append("Native particle rendering requires a live Forward+ camera.");
    }
    auto *server = RenderingServer::get_singleton();
    if (!errors.is_empty() || !camera || server->get_current_rendering_method() != "forward_plus" ||
        !server->get_rendering_device()) {
        if (errors.is_empty())
            errors.append("Native particle rendering requires a live Forward+ camera.");
        return errors;
    }
    Ref<Resource> fog = settings["source_height_fog"], context = settings["source_scene_context"];
    Dictionary sort;
    {
        std::lock_guard<std::mutex> guard(lock);
        sort_override = sort;
    }
    if (context.is_valid()) {
        errors.append_array(context->call("validate"));
        if (!errors.is_empty())
            return errors;
        sort["policy"] = context->get("component_sort_policy");
        sort["axis"] = context->get("component_sort_axis");
        fog = context->get("height_fog");
    }
    {
        std::lock_guard<std::mutex> guard(lock);
        sort_override = sort;
    }
    Ref<Resource> environment = camera->get("environment");
    if (environment.is_null())
        environment = camera->get_world_3d()->get("environment");
    if (fog.is_null() && environment.is_valid() &&
        (bool(environment->get("fog_enabled")) || bool(environment->get("volumetric_fog_enabled"))))
        errors.append("Godot scene fog has no exported native fog context; retain spatial rendering.");
    int64_t policy = settings["component_sort_policy"];
    Vector3 axis = settings["component_sort_axis"];
    if (context.is_null() &&
        (policy < 0 || policy > 2 || !axis.is_finite() || (policy == 2 && !axis.is_normalized())))
        errors.append("Native component sort policy/axis is invalid.");
    String problem = set_view_parameters(settings["source_pre_exposure"], settings["source_color_limit"],
                                         Vector4(0, 0, 0, 1));
    if (!problem.is_empty())
        errors.append(problem);
    errors.append_array(set_height_fog(fog));

    Dictionary config = NBNativeLightingVolume::configuration(context);
    if (context.is_null() && camera && camera->get_tree() && camera->get_tree()->get_root()) {
        static const bool physical = bool(ProjectSettings::get_singleton()->get_setting_with_override(
            "rendering/lights_and_shadows/use_physical_light_units"));
        Ref<World3D> target_world = camera->get_world_3d();
        Array scene_lights = config.get("lights", Array());
        Array stack;
        stack.append(camera->get_tree()->get_root());
        while (!stack.is_empty()) {
            Node *node = Object::cast_to<Node>(stack.pop_back());
            if (!node)
                continue;
            if (node->is_class("DirectionalLight3D")) {
                Node3D *dir = Object::cast_to<Node3D>(node);
                if (dir && dir->is_visible_in_tree() &&
                    (target_world.is_null() || dir->get_world_3d() == target_world)) {
                    Vector3 fwd = (-dir->get_global_transform().basis.get_column(2)).normalized();
                    Vector3 dir_ue = NBNativeLightingVolume::ue(fwd);
                    Color lin = Color(dir->get("light_color")).srgb_to_linear();
                    // Godot nonphysical directional energy represents lux / pi.
                    // The volume injection shader already divides irradiance by
                    // pi, as in TranslucentLightInjectionShaders.usf.
                    const double energy = double(dir->get("light_energy")) *
                                          (physical ? double(dir->get("light_intensity_lux")) : 3.141592653589793);
                    if (std::isfinite(energy) && energy > 0.0) {
                        Dictionary entry;
                        entry["class"] = "DirectionalLightComponent";
                        entry["position_ue_cm"] = Array::make(0.0, 0.0, 0.0);
                        entry["direction_ue"] = Array::make(dir_ue.x, dir_ue.y, dir_ue.z);
                        entry["renderer_color_linear"] =
                            Array::make(lin.r * energy, lin.g * energy, lin.b * energy);
                        entry["attenuation_radius_cm"] = 0.0;
                        entry["inverse_squared"] = false;
                        entry["falloff_exponent"] = 0.0;
                        scene_lights.append(entry);
                    }
                }
            }
            int child_count = node->get_child_count();
            for (int c = 0; c < child_count; ++c)
                stack.append(node->get_child(c));
        }
        config["lights"] = scene_lights;
    }
    {
        std::lock_guard<std::mutex> guard(lock);
        lighting_config = config;
    }
    errors.append_array(statistics()["errors"]);
    return errors;
}
TypedArray<String> NBNativeRasterPass::submit_surface(Node *owner, MeshInstance3D *instance,
                                                      const Dictionary &sort_context) {
    TypedArray<String> errors;
    {
        std::lock_guard<std::mutex> guard(lock);
        if (disposed)
            errors.append("Native raster submission requires a live owner and mesh surface.");
    }
    if (!errors.is_empty() || !owner || !instance || instance->get_mesh().is_null()) {
        if (owner)
            remove_surface(owner);
        if (errors.is_empty())
            errors.append("Native raster submission requires a live owner and mesh surface.");
        return errors;
    }
    bool needs_cold_prep = false;
    {
        std::lock_guard<std::mutex> guard(lock);
        needs_cold_prep = lighting_config.is_empty() ||
                          (bool(lighting_config.get("standalone", false)) &&
                           Array(lighting_config.get("lights", Array())).is_empty());
    }
    if (needs_cold_prep && owner->get_viewport()) {
        Camera3D *cam = owner->get_viewport()->get_camera_3d();
        if (cam)
            prepare_player_view(cam);
    }
    Array draws;
    Ref<Mesh> mesh = instance->get_mesh();
    Ref<Script> system = dependencies["system"], material_program = dependencies["material"],
                raster = dependencies["raster"], builder = dependencies["builder"],
                cache = dependencies["geometry"];
    for (int surface = 0; surface < mesh->get_surface_count(); ++surface) {
        Ref<Material> selected = instance->get_material_override();
        if (selected.is_null())
            selected = instance->get_active_material(surface);
        Ref<ShaderMaterial> material = selected;
        Ref<ArrayMesh> array_mesh = mesh;
        // ArrayMesh already owns the primitive metadata. Requesting the entire
        // RenderingServer surface here also retrieves its vertex/index buffers.
        // Other Mesh implementations retain the generic metadata fallback.
        int64_t primitive = array_mesh.is_valid() ? int64_t(array_mesh->surface_get_primitive_type(surface))
                                                  : int64_t(RenderingServer::get_singleton()
                                                                ->mesh_get_surface(mesh->get_rid(), surface)
                                                                .get("primitive", -1));
        if (material.is_null() || primitive != Mesh::PRIMITIVE_TRIANGLES) {
            errors.append("Native raster requires sealed triangle ShaderMaterials.");
            continue;
        }
        bool batch = material->has_meta("angara_fx_system_material");
        Ref<Script> program_type = batch ? system : material_program;
        const bool stock_prog = program_type.is_valid() &&
            program_type->get_path() == (batch ? "res://addons/angara_fx/materials/conversion/system_material_program.gd"
                                               : "res://addons/angara_fx/materials/conversion/material_program.gd");
        const bool stock_raster = raster.is_valid() &&
            raster->get_path() == "res://addons/angara_fx/materials/conversion/raster_material_program.gd";
        Array invalid;
        if (stock_prog) {
            Ref<Script> graph_schema = resolve_graph_schema(dependencies, material_program, builder);
            invalid = batch ? Array(NBNativeMaterialPrograms::cached_validate_system(material, graph_schema))
                            : Array(NBNativeMaterialPrograms::cached_validate(material, graph_schema));
        } else {
            invalid = program_type->call("cached_validate", material);
        }
        if (!invalid.is_empty()) {
            errors.append_array(invalid);
            continue;
        }
        String key = stock_raster ? NBNativeRasterProgram::source_key(material)
                                  : String(raster->call("source_key", material));
        if (!programs.has(key))
            programs[key] = builder->call("build", material);
        Dictionary program = programs[key];
        // The compositor submits a separate RD program. Replacing the hidden
        // scene node's shader does not affect this draw. Instrument a private
        // copy only for a uniquely identified source slot on this owner.
        if (batch && stock_raster && owner->has_meta("_nb_surface_observation") &&
            program.has("fragment") && material->has_meta("angara_fx_system_material")) {
            Dictionary request = owner->get_meta("_nb_surface_observation");
            Dictionary system_info = material->get_meta("angara_fx_system_material");
            Array contexts = system_info.get("contexts", Array());
            Dictionary scoped = owner->get("_scoped_status");
            Array order = scoped.get("draw_order", Array());
            String emitter_id = request.get("emitter", ""), renderer_id = request.get("renderer", "");
            int slot = -1;
            for (int i = 0; i < order.size(); ++i) {
                Dictionary ctx = order[i];
                if (String(ctx.get("emitter_stable_id", "")) != emitter_id ||
                    String(ctx.get("renderer_stable_id", "")) != renderer_id) continue;
                if (slot >= 0) { slot = -1; break; }
                slot = int64_t(ctx.get("context_slot", -1));
                if (slot < 0 || slot >= contexts.size()) { slot = -1; break; }
            }
            const String mode = request.get("mode", "");
            String output;
            if (mode == "count") output = "out_color=vec4(1.,1.,1.,0.);";
            if (mode == "blank") output = "discard;";
            if (mode == "rgb") output = "out_color=vec4(nb_final_color,1.);";
            if (mode == "depth") output =
                "float z=textureLod(nb_depth_texture,SCREEN_UV,0.).r;"
                "vec4 h=INV_PROJECTION_MATRIX*vec4(SCREEN_UV*2.-1.,z,1.);"
                "out_color=vec4(ALPHA,max(0.,-VERTEX.z),z>0.?max(0.,-h.z/max(h.w,1e-6)):0.,1.);";
            String fragment = program["fragment"];
            const int end = fragment.rfind("}");
            if (slot >= 0 && !renderer_id.is_empty() && !emitter_id.is_empty() && !output.is_empty() &&
                end > 0 && fragment.contains("nb_context_slot") && fragment.contains("nb_final_color")) {
                const String index = String::num_int64(slot);
                key += ":observation:" + index + ":" + mode;
                program = program.duplicate(false);
                program["fragment"] = fragment.left(end) + "\n{ if(nb_context_slot!=" + index +
                                      ") discard; " + output + " }\n" + fragment.substr(end);
                request["slot"] = slot;
                request["material_rid"] = int64_t(material->get_rid().get_id());
            }
        }
        Array program_errors = program["errors"];
        if (!program_errors.is_empty()) {
            errors.append_array(program_errors);
            continue;
        }
        if (bool(program.get("requires_lighting_volume", false))) {
            Array lighting_errors;
            {
                std::lock_guard<std::mutex> guard(lock);
                lighting_errors = Array(lighting_config["errors"]).duplicate();
            }
            if (!lighting_errors.is_empty()) {
                errors.append_array(lighting_errors);
                continue;
            }
        }
        Dictionary values = stock_prog ? (batch ? NBNativeMaterialPrograms::system_values(material)
                                                : NBNativeMaterialPrograms::current_values(material))
                                       : Dictionary(program_type->call("current_values", material));
        Dictionary textures;
        const CachedProgramLayout &layout = cached_program_layout(key, program);
        for (const StringName &name : layout.extra_fields) {
            if (values.has(name))
                continue;
            Variant live = cached_shader_param(material, name);
            if (live.get_type() != Variant::NIL)
                values[String(name)] = live;
        }
        for (const auto &entry : layout.samplers)
            collect_sampler_fast(material, entry.first, entry.second, textures);
        Dictionary packet = NBNativeGeometryCache::raster_packet(mesh, surface);
        PackedInt32Array indices = packet["indices"];
        if (indices.is_empty())
            continue;
        values["nb_instance_color"] = Color(1, 1, 1, 1);
        values["INSTANCE_CUSTOM"] = Color(0, 0, 0, 0);
        values["INSTANCE_ID"] = 0;
        Dictionary draw;
        draw["key"] = key;
        draw["program"] = program;
        draw["values"] = values;
        draw["textures"] = textures;
        draw["model"] = instance->get_global_transform();
        draw["geometry"] = packet["geometry"];
        draw["indices"] = indices;
        draws.append(draw);
    }
    std::lock_guard<std::mutex> guard(lock);
    if (errors.is_empty()) {
        Dictionary group;
        group["owner"] = UtilityFunctions::weakref(owner);
        group["draws"] = draws;
        group["sort"] = sort_context.duplicate();
        group["identity"] = owner->get_instance_id();
        submissions[owner->get_instance_id()] = group;
    } else
        submissions.erase(owner->get_instance_id());
    return errors;
}
void NBNativeRasterPass::remove_surface(Node *owner) {
    if (owner) {
        std::lock_guard<std::mutex> guard(lock);
        submissions.erase(owner->get_instance_id());
    }
}
TypedArray<String> NBNativeRasterPass::submit_particle_lights(Node *owner, const Array &records,
                                                              double exposure) {
    Dictionary prepared = NBNativeParticleLights::translucency_lights(records, exposure);
    Array errors = prepared["errors"];
    std::lock_guard<std::mutex> guard(lock);
    if (disposed || !owner)
        errors.append("Particle-light submission requires a live owner and compositor.");
    if (owner) {
        Array lights = prepared["lights"];
        if (errors.is_empty() && !lights.is_empty()) {
            Dictionary group;
            group["owner"] = UtilityFunctions::weakref(owner);
            group["lights"] = lights;
            light_submissions[owner->get_instance_id()] = group;
        } else
            light_submissions.erase(owner->get_instance_id());
    }
    TypedArray<String> result;
    result.assign(errors);
    return result;
}
TypedArray<String> NBNativeRasterPass::submit_player_particle_lights(Node *owner, const Array &records,
                                                                     Camera3D *camera) {
    TypedArray<String> errors = prepare_player_view(camera);

    Dictionary settings;
    {
        std::lock_guard<std::mutex> guard(lock);
        settings = options.duplicate();
    }
    Dictionary config = NBNativeLightingVolume::configuration(settings["source_scene_context"]);
    errors.append_array(config["errors"]);
    bool standalone_context = Ref<Resource>(settings["source_scene_context"]).is_null();
    bool needs_exposure = false;
    for (int n = 0; n < records.size(); ++n)
        needs_exposure |= double(Dictionary(records[n]).get("inverse_exposure_blend", 0.)) != 0.;
    if (needs_exposure && !standalone_context &&
        (!bool(settings["source_eye_adaptation_exposure_observed"]) ||
         !std::isfinite(double(settings["source_eye_adaptation_exposure"]))))
        errors.append("Particle lights with inverse exposure require an observed source eye-adaptation "
                      "exposure; view pre-exposure is a separate input.");
    if (!errors.is_empty()) {
        remove_particle_lights(owner);
        return errors;
    }
    double exposure = (needs_exposure && bool(settings["source_eye_adaptation_exposure_observed"]) &&
                       std::isfinite(double(settings["source_eye_adaptation_exposure"])))
                          ? double(settings["source_eye_adaptation_exposure"])
                          : 1.;
    return submit_particle_lights(owner, records, exposure);
}
void NBNativeRasterPass::remove_particle_lights(Node *owner) {
    if (owner) {
        std::lock_guard<std::mutex> guard(lock);
        light_submissions.erase(owner->get_instance_id());
    }
}
void NBNativeRasterPass::submit_player(Node *owner, const Array &instances) {
    const bool profile=owner && bool(owner->get_meta("angara_fx_profile_renderer",false));
    Dictionary phases;
    auto phase_start=profile ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    auto mark=[&](const char *name) {
        if(!profile) return;
        auto now=std::chrono::steady_clock::now();
        phases[name]=double(phases.get(name,0.))+std::chrono::duration<double,std::micro>(now-phase_start).count();phase_start=now;
    };
    bool use_imported_policy = false;
    bool high_precision_offsets = false;
    {
        std::lock_guard<std::mutex> guard(lock);
        if (disposed)
            return;
        static const String k_use_imp("use_imported_policy"), k_hpo("high_precision_offsets");
        use_imported_policy = bool(options.get(k_use_imp, false));
        high_precision_offsets = bool(options.get(k_hpo, false));
    }
    if (!owner)
        return;
    Ref<NBNativeEffectRevision> owner_rev;
    if (!NBNativeEffectRevision::current_revision) {
        static const StringName sn_saved_rev("_saved_revision");
        owner_rev = owner->get(sn_saved_rev);
    }
    NBNativeEffectRevision::RevisionScope rev_scope(
        NBNativeEffectRevision::current_revision ? NBNativeEffectRevision::current_revision : owner_rev.ptr());
    Ref<Script> policy_type = dependencies["policy"], builder = dependencies["builder"],
                raster = dependencies["raster"], cache = dependencies["geometry"];
    Dictionary policy;
    if (use_imported_policy) {
        if (auto *revision = NBNativeEffectRevision::current_revision) {
            if (!revision->saved_refraction_policy)
                revision->saved_refraction_policy = NBNativeRenderPolicy::for_effect(owner->get("effect"));
            policy = *revision->saved_refraction_policy;
        } else {
            policy = NBNativeRenderPolicy::for_effect(owner->get("effect"));
        }
    } else {
        policy["supported"] = true;
        policy["verified"] = false;
        policy["enabled"] = true;
        policy["high_precision_offsets"] = high_precision_offsets;
        policy["key"] = high_precision_offsets ? String("enabled:true") : String("enabled:false");
        policy["errors"] = Array();
        policy["limitations"] = Array();
    }
    mark("policy_setup");
    Array draws;
    TypedArray<String> errors;
    int64_t refractive_surfaces = 0;
    for (int n = 0; n < instances.size(); ++n) {
        auto *instance = Object::cast_to<GeometryInstance3D>(instances[n].get_validated_object());
        if (!instance || !instance->is_inside_tree() || !instance->is_visible_in_tree())
            continue;
        auto *single = Object::cast_to<MeshInstance3D>(instance);
        auto *multi = Object::cast_to<MultiMeshInstance3D>(instance);
        Ref<MultiMesh> multimesh = multi ? multi->get_multimesh() : Ref<MultiMesh>();
        Ref<Mesh> mesh = single                 ? single->get_mesh()
                         : multimesh.is_valid() ? multimesh->get_mesh()
                                                : Ref<Mesh>();
        if (mesh.is_null())
            continue;
        for (int surface = 0; surface < mesh->get_surface_count(); ++surface) {
            Ref<Material> selected = instance->get_material_override();
            if (selected.is_null())
                selected = mesh->surface_get_material(surface);
            if (instance->get_material_override().is_null() && single &&
                single->get_surface_override_material(surface).is_valid())
                selected = single->get_surface_override_material(surface);
            Ref<ShaderMaterial> material = selected;
            static const StringName sn_refrac("nb_deferred_refraction");
            if (material.is_null() || material->get_shader().is_null())
                continue;
            auto needs_distortion_pass = [&]() {
                if (cached_shader_param(material, sn_refrac).get_type() == Variant::NIL)
                    return false;
                // A SceneColor lookup does not cancel lit IOR distortion (DistortAccumulatePS.usf).
                // Keep the inline scene-copy path for unlit screen effects only.
                const String shader_code = material->get_shader()->get_code();
                if (shader_code.contains("const bool nb_scene_color_direct = true;") &&
                    shader_code.get_slice("\n", 1).contains("unshaded")) {
                    set_refraction_flag(material, false);
                    return false;
                }
                return true;
            };
            bool has_refrac_param = false;
            if (auto *rev_r = NBNativeEffectRevision::current_revision) {
                const uint64_t rkey =
                    material->get_instance_id() ^ (material->get_shader()->get_instance_id() * 0x9e3779b97f4a7c15ULL);
                auto rit = rev_r->saved_has_refraction.find(rkey);
                if (rit != rev_r->saved_has_refraction.end()) {
                    has_refrac_param = rit->second;
                } else {
                    has_refrac_param = needs_distortion_pass();
                    rev_r->saved_has_refraction.emplace(rkey, has_refrac_param);
                }
            } else {
                has_refrac_param = needs_distortion_pass();
            }
            if (!has_refrac_param)
                continue;
            ++refractive_surfaces;
            if (!bool(policy["supported"])) {
                errors.append_array(policy["errors"]);
                errors.append_array(policy["limitations"]);
                set_refraction_flag(material, false);
                continue;
            }
            mark("selection");
            const bool stock_builder = builder.is_valid() &&
                builder->get_path() == "res://addons/angara_fx/materials/conversion/distortion_program.gd";
            const bool stock_raster = raster.is_valid() &&
                raster->get_path() == "res://addons/angara_fx/materials/conversion/raster_material_program.gd";
            Array invalid;
            if (stock_builder) {
                auto *revision = NBNativeEffectRevision::current_revision;
                const uint64_t vkey =
                    material->get_instance_id() ^ (material->get_shader()->get_instance_id() * 0x9e3779b97f4a7c15ULL);
                if (revision) {
                    auto found = revision->saved_refraction_validation.find(vkey);
                    if (found != revision->saved_refraction_validation.end()) {
                        invalid = found->second;
                    } else {
                        Ref<Script> graph_schema = resolve_graph_schema(dependencies, Ref<Script>(), builder);
                        invalid = NBNativeMaterialDerived::validate(material, graph_schema);
                        revision->saved_refraction_validation.emplace(vkey, invalid);
                    }
                } else {
                    Ref<Script> graph_schema = resolve_graph_schema(dependencies, Ref<Script>(), builder);
                    invalid = NBNativeMaterialDerived::validate(material, graph_schema);
                }
            } else {
                invalid = builder->call("validate", material);
            }
            mark("validation");
            if (!bool(policy["enabled"])) {
                errors.append_array(invalid);
                set_refraction_flag(material, invalid.is_empty());
                continue;
            }
            if (!invalid.is_empty()) {
                errors.append_array(invalid);
                continue;
            }
            String key;
            if (stock_raster) {
                auto *rev_k = NBNativeEffectRevision::current_revision;
                const uint64_t kkey =
                    material->get_instance_id() ^ (material->get_shader()->get_instance_id() * 0x9e3779b97f4a7c15ULL);
                if (rev_k) {
                    auto kit = rev_k->saved_source_keys.find(kkey);
                    if (kit != rev_k->saved_source_keys.end()) {
                        key = kit->second;
                    } else {
                        key = NBNativeRasterProgram::source_key(material);
                        rev_k->saved_source_keys.emplace(kkey, key);
                    }
                } else {
                    key = NBNativeRasterProgram::source_key(material);
                }
            } else {
                key = String(raster->call("source_key", material));
            }
            if (!programs.has(key))
                programs[key] = builder->call("build", material);
            Dictionary program = programs[key];
            Array program_errors = program["errors"];
            if (!program_errors.is_empty()) {
                errors.append_array(program_errors);
                continue;
            }
            mark("source_key_build");
            set_refraction_flag(material, true);
            const int64_t count = multimesh.is_null() ? 1
                                : multimesh->get_visible_instance_count() < 0
                                    ? multimesh->get_instance_count()
                                    : multimesh->get_visible_instance_count();
            if (count <= 0)
                continue;
            Dictionary values, textures;
            bool immutable_cached_single_values = false;
            bool has_sim_override = false, has_emit_override = false;
            Variant sim_override_val, emit_override_val;
            static const String k_sim_time("simulation_time"), k_emit_scale("nb_unlit_emission_scale");
            static const StringName sn_sim_time("simulation_time"), sn_emit_scale("nb_unlit_emission_scale");
            if (stock_builder) {
                auto *rev_lv = NBNativeEffectRevision::current_revision;
                const uint64_t mid = material->get_instance_id();
                if (rev_lv && rev_lv->cached_refr_mat_id == mid &&
                    rev_lv->cached_refr_params_hash == rev_lv->last_synced_user_params_hash &&
                    rev_lv->cached_refr_extras_ready && !rev_lv->cached_refr_base_values.is_empty()) {
                    values = rev_lv->cached_refr_base_values;
                    textures = rev_lv->cached_refr_textures;
                    immutable_cached_single_values = multimesh.is_null();
                    if (rev_lv->cached_refr_has_sim_time) {
                        has_sim_override = true;
                        sim_override_val = material->get_shader_parameter(sn_sim_time);
                    }
                    if (rev_lv->cached_refr_has_emit_scale) {
                        has_emit_override = true;
                        emit_override_val = material->get_shader_parameter(sn_emit_scale);
                    }
                } else {
                    const CachedProgramLayout &layout = cached_program_layout(key, program);
                    values = NBNativeMaterialDerived::current_values(material);
                    for (const StringName &name : layout.extra_fields) {
                        if (values.has(name))
                            continue;
                        Variant value = cached_shader_param(material, name);
                        if (value.get_type() != Variant::NIL)
                            values[String(name)] = value;
                    }
                    for (const auto &entry : layout.samplers)
                        collect_sampler_fast(material, entry.first, entry.second, textures);
                    if (rev_lv) {
                        rev_lv->cached_refr_has_sim_time = values.has(k_sim_time);
                        rev_lv->cached_refr_has_emit_scale = values.has(k_emit_scale);
                        if (multimesh.is_null()) {
                            values["INSTANCE_ID"] = int64_t(0);
                            values["nb_instance_color"] = Color(1, 1, 1, 1);
                            values["INSTANCE_CUSTOM"] = Color(0, 0, 0, 0);
                            immutable_cached_single_values = true;
                        }
                        rev_lv->cached_refr_mat_id = mid;
                        rev_lv->cached_refr_params_hash = rev_lv->last_synced_user_params_hash;
                        rev_lv->cached_refr_base_values = values;
                        rev_lv->cached_refr_textures = textures;
                        rev_lv->cached_refr_extras_ready = true;
                    }
                }
            } else {
                const CachedProgramLayout &layout = cached_program_layout(key, program);
                values = Dictionary(builder->call("current_values", material));
                for (const StringName &name : layout.extra_fields) {
                    if (values.has(name))
                        continue;
                    Variant value = cached_shader_param(material, name);
                    if (value.get_type() != Variant::NIL)
                        values[String(name)] = value;
                }
                for (const auto &entry : layout.samplers)
                    collect_sampler_fast(material, entry.first, entry.second, textures);
            }
            mark("live_values");
            Dictionary packet;
            bool used_composite_subset = false;
            {
                Ref<NBNativeCompositeRenderer> comp = owner->get("_composite");
                MeshInstance3D *comp_inst = comp.is_valid() ? comp->get_instance() : nullptr;
                if (comp.is_valid() && comp->has_refraction_packet() &&
                    (comp_inst == single || (multi && comp_inst && comp_inst->get_mesh() == mesh))) {
                    packet = comp->get_refraction_packet();
                    used_composite_subset = true;
                }
            }
            if (!used_composite_subset)
                packet = NBNativeGeometryCache::raster_packet(mesh, surface);
            mark("geometry_packet");
            static const String k_key("key"), k_program("program"), k_geometry("geometry"), k_indices("indices"),
                k_values("values"), k_textures("textures"), k_model("model"),
                k_sim_ov("sim_time_override"), k_emit_ov("emit_scale_override");
            Variant pkt_geom = packet[k_geometry], pkt_idx = packet[k_indices];
            if (PackedByteArray(pkt_geom).is_empty() || PackedInt32Array(pkt_idx).is_empty())
                continue;
            const Transform3D base_model = instance->get_global_transform();
            const bool shared_comp_values = used_composite_subset && multimesh.is_valid() &&
                                            !multimesh->is_using_colors() && !multimesh->is_using_custom_data();
            Dictionary shared_vals;
            if (shared_comp_values) {
                shared_vals = values.duplicate();
                if (has_sim_override)
                    shared_vals[k_sim_time] = sim_override_val;
                if (has_emit_override)
                    shared_vals[k_emit_scale] = emit_override_val;
                shared_vals["INSTANCE_ID"] = int64_t(0);
                shared_vals["nb_instance_color"] = Color(1, 1, 1, 1);
                shared_vals["INSTANCE_CUSTOM"] = Color(0, 0, 0, 0);
            }
            for (int64_t index = 0; index < count; ++index) {
                Transform3D model = base_model;
                Dictionary draw;
                draw[k_key] = key;
                draw[k_program] = program;
                draw[k_geometry] = pkt_geom;
                draw[k_indices] = pkt_idx;
                if (immutable_cached_single_values) {
                    draw[k_values] = values;
                    if (has_sim_override)
                        draw[k_sim_ov] = sim_override_val;
                    if (has_emit_override)
                        draw[k_emit_ov] = emit_override_val;
                } else if (shared_comp_values) {
                    model = model * multimesh->get_instance_transform(index);
                    draw[k_values] = shared_vals;
                } else {
                    Dictionary instance_values = values.duplicate();
                    if (has_sim_override)
                        instance_values[k_sim_time] = sim_override_val;
                    if (has_emit_override)
                        instance_values[k_emit_scale] = emit_override_val;
                    instance_values["INSTANCE_ID"] = index;
                    instance_values["nb_instance_color"] = Color(1, 1, 1, 1);
                    instance_values["INSTANCE_CUSTOM"] = Color(0, 0, 0, 0);
                    if (multimesh.is_valid()) {
                        model = model * multimesh->get_instance_transform(index);
                        if (multimesh->is_using_colors())
                            instance_values["nb_instance_color"] = multimesh->get_instance_color(index);
                        if (multimesh->is_using_custom_data())
                            instance_values["INSTANCE_CUSTOM"] = multimesh->get_instance_custom_data(index);
                    }
                    draw[k_values] = instance_values;
                }
                draw[k_textures] = textures;
                draw[k_model] = model;
                draws.append(draw);
            }
            mark("draw_records");
        }
    }
    mark("tail");
    if(profile) owner->set_meta("angara_fx_refraction_timings_usec",phases);
    Variant owner_wr;
    if (auto *rev_wr = NBNativeEffectRevision::current_revision) {
        if (rev_wr->cached_owner_weakref.get_type() == Variant::NIL)
            rev_wr->cached_owner_weakref = UtilityFunctions::weakref(owner);
        owner_wr = rev_wr->cached_owner_weakref;
    } else {
        owner_wr = UtilityFunctions::weakref(owner);
    }
    static const String k_owner("owner"), k_draws("draws"), k_policy("policy"), k_refr_surf("refractive_surfaces");
    std::lock_guard<std::mutex> guard(lock);
    Dictionary group;
    group[k_owner] = owner_wr;
    group[k_draws] = draws;
    group[k_policy] = policy;
    group[k_refr_surf] = refractive_surfaces;
    players[owner->get_instance_id()] = group;
    Array previous_errors = report["errors"];
    for (int n = 0; n < errors.size(); ++n)
        if (!previous_errors.has(errors[n]))
            previous_errors.append(errors[n]);
}
void NBNativeRasterPass::remove_player(Node *owner) {
    if (!owner)
        return;
    std::lock_guard<std::mutex> guard(lock);
    players.erase(owner->get_instance_id());
    if (players.is_empty()) {
        Array errors = report["errors"];
        errors.clear();
    }
}
} // namespace godot
