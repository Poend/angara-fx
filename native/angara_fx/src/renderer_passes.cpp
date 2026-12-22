#include "renderer_geometry.h"
#include "effect_revision.h"
#include "raster_pass.h"
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/multi_mesh_instance3d.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
namespace godot {
Camera3D *NBNativeRendererGeometry::render_camera(Node3D *host) {
    if (!host || !host->is_inside_tree())
        return nullptr;
    Viewport *owner = host->get_viewport();
    Engine *engine = Engine::get_singleton();
    if (!owner || !engine->is_editor_hint() || !engine->has_singleton("EditorInterface"))
        return owner ? owner->get_camera_3d() : nullptr;
    Object *editor = engine->get_singleton("EditorInterface");
    Node *root = Object::cast_to<Node>(editor->call("get_edited_scene_root").get_validated_object());
    if (!root || owner != root->get_viewport() || (host != root && !root->is_ancestor_of(host)))
        return owner->get_camera_3d();
    static uint64_t last_frame = UINT64_MAX, last_root = 0, last_camera = 0;
    static int last_view = 0;
    uint64_t frame = engine->get_process_frames();
    if (last_frame == frame && last_root == root->get_instance_id()) {
        if (auto *cached = Object::cast_to<Camera3D>(ObjectDB::get_instance(last_camera)))
            return cached;
    }
    Camera3D *selected = nullptr;
    for (int slot = 0; slot < 4; ++slot) {
        auto *view = Object::cast_to<Viewport>(editor->call("get_editor_viewport_3d", slot).get_validated_object());
        Node *panel = view ? view->get_parent() : nullptr;
        Camera3D *cam = view ? view->get_camera_3d() : nullptr;
        if (!cam || (panel && panel->has_method("is_visible_in_tree") && !bool(panel->call("is_visible_in_tree"))) || cam->get_world_3d() != host->get_world_3d())
            continue;
        if (!selected || last_view == slot)
            selected = cam;
        if (view->get_visible_rect().has_point(view->get_mouse_position())) {
            selected = cam;
            last_view = slot;
            break;
        }
    }
    last_frame = frame;
    last_root = root->get_instance_id();
    last_camera = selected ? selected->get_instance_id() : 0;
    return selected ? selected : owner->get_camera_3d();
}

Ref<Resource> NBNativeRendererGeometry::scene_compositor(Camera3D *camera) {
    if (!camera || !camera->is_inside_tree())
        return {};
    Ref<Resource> direct = camera->get("compositor");
    if (direct.is_valid())
        return direct;
    Ref<World3D> world = camera->get_world_3d();
    if (world.is_null())
        return {};
    const StringName group = String("_world_compositor_") + String::num_uint64(world->get_scenario().get_id());
    Node *environment = camera->get_tree()->get_first_node_in_group(group);
    return environment ? Ref<Resource>(environment->get("compositor")) : Ref<Resource>();
}
namespace {
Ref<RefCounted> referenced(Node *host, const char *name) {
    Ref<RefCounted> weak = host->get(name);
    return weak.is_valid() ? Ref<RefCounted>(weak->call("get_ref")) : Ref<RefCounted>();
}
Array camera_passes(Camera3D *camera) {
    Ref<Resource> compositor = NBNativeRendererGeometry::scene_compositor(camera);
    return compositor.is_valid() ? Array(compositor->get("compositor_effects")) : Array();
}
Ref<RefCounted> select(const Array &passes, const Ref<Script> &type) {
    for (int n = 0; n < passes.size(); ++n) {
        Ref<RefCounted> pass = passes[n];
        if (pass.is_valid() && bool(pass->get("enabled")) && Ref<Script>(pass->get_script()) == type)
            return pass;
    }
    return Ref<RefCounted>();
}
Ref<RefCounted> select_pass_fast(Camera3D *camera, const Ref<Script> &type) {
    if (!camera || type.is_null())
        return Ref<RefCounted>();
    Engine *eng = Engine::get_singleton();
    const uint64_t cur_frame = eng ? eng->get_process_frames() : 0;
    const uint64_t cam_id = camera->get_instance_id();
    const uint64_t type_id = type->get_instance_id();
    struct PassCacheEntry {
        uint64_t frame = UINT64_MAX;
        uint64_t cam_id = 0;
        uint64_t type_id = 0;
        uint64_t pass_id = 0;
    };
    static thread_local PassCacheEntry cache[4];
    static thread_local uint32_t next_slot = 0;
    if (cur_frame != 0) {
        for (int i = 0; i < 4; ++i) {
            if (cache[i].frame == cur_frame && cache[i].cam_id == cam_id && cache[i].type_id == type_id) {
                if (cache[i].pass_id == 0)
                    return Ref<RefCounted>();
                Object *obj = ObjectDB::get_instance(cache[i].pass_id);
                if (auto *rc = Object::cast_to<RefCounted>(obj))
                    return Ref<RefCounted>(rc);
            }
        }
    }
    Ref<RefCounted> found = select(camera_passes(camera), type);
    if (cur_frame != 0) {
        PassCacheEntry &e = cache[next_slot++ & 3u];
        e.frame = cur_frame;
        e.cam_id = cam_id;
        e.type_id = type_id;
        e.pass_id = found.is_valid() ? found->get_instance_id() : 0;
    }
    return found;
}
void disable_refraction(const Ref<Material> &material) {
    Ref<ShaderMaterial> shader = material;
    if (shader.is_valid() &&
        shader->get_shader_parameter("nb_deferred_refraction").get_type() != Variant::NIL)
        shader->set_shader_parameter("nb_deferred_refraction", false);
}
} // namespace
void NBNativeRendererGeometry::release_lights(Node *host) {
    Ref<RefCounted> pass = referenced(host, "_particle_light_pass");
    if (pass.is_valid())
        pass->call("remove_particle_lights", host);
    host->set("_particle_light_pass", Variant());
    Dictionary status;
    status["active"] = false;
    status["records"] = 0;
    host->set("_particle_light_status", status);
    host->set("_particle_light_error_key", 0);
}
void NBNativeRendererGeometry::synchronize_lights(Node3D *host, Camera3D *camera,
                                                  const Ref<Script> &pass_type) {
    auto *rev = NBNativeEffectRevision::current_revision;
    if (rev && rev->all_lights_verified_empty && rev->particle_lights_clean) {
        Ref<RefCounted> previous = referenced(host, "_particle_light_pass");
        if (previous.is_null() && int64_t(host->get("_particle_light_error_key")) == 0)
            return;
    }
    Array records, emitters = host->get("_emitters");
    TypedArray<String> data_errors;
    for (int n = 0; n < emitters.size(); ++n) {
        Dictionary emitter = emitters[n];
        records.append_array(emitter.get("light_records", Array()));
        data_errors.append_array(emitter.get("light_errors", Array()));
    }
    if (!host->is_visible_in_tree() || !data_errors.is_empty())
        records.clear();
    Ref<RefCounted> selected =
        records.is_empty() ? Ref<RefCounted>() : select_pass_fast(camera, pass_type);
    Ref<RefCounted> previous = referenced(host, "_particle_light_pass");
    if (previous.is_valid() && previous != selected)
        previous->call("remove_particle_lights", host);
    if (previous != selected)
        host->set("_particle_light_pass", selected.is_valid() ? UtilityFunctions::weakref(selected) : Variant());
    TypedArray<String> errors;
    if (!records.is_empty()) {
        if (selected.is_null())
            errors.append("Active particle lights require a native surface pass and scene lighting context "
                          "on the active camera.");
        else
            errors.assign(selected->call("submit_player_particle_lights", host, records, camera));
    }
    Array combined = errors.duplicate();
    combined.append_array(data_errors);
    Dictionary status;
    status["active"] = !records.is_empty() && errors.is_empty();
    status["records"] = records.size();
    status["errors"] = combined;
    status["backend"] = "native_translucency";
    status["opaque_supported"] = false;
    status["volumetric_fog_supported"] = false;
    host->set("_particle_light_status", status);
    int64_t key = errors.is_empty() ? 0 : errors.hash();
    if (key != int64_t(host->get("_particle_light_error_key"))) {
        TypedArray<Dictionary> diagnostics;
        Array previous_diagnostics = host->get("diagnostics");
        for (int n = 0; n < previous_diagnostics.size(); ++n) {
            Dictionary row = previous_diagnostics[n];
            if (String(row.get("code", "")) != "particle_light_backend")
                diagnostics.append(row);
        }
        for (int n = 0; n < errors.size(); ++n) {
            Dictionary row;
            row["severity"] = "error";
            row["code"] = "particle_light_backend";
            row["message"] = errors[n];
            diagnostics.append(row);
        }
        host->set("diagnostics", diagnostics);
        host->set("_particle_light_error_key", key);
    }
    if (rev)
        rev->particle_lights_clean = (records.is_empty() && data_errors.is_empty() && errors.is_empty() &&
                                      selected.is_null() && key == 0);
}
void NBNativeRendererGeometry::release_surface(Node *host) {
    Ref<RefCounted> previous = referenced(host, "_native_surface_pass");
    if (auto *pass = Object::cast_to<NBNativeRasterPass>(previous.ptr()))
        pass->set_late_volume(host, false);
    if (previous.is_valid())
        previous->call("remove_surface", host);
    host->set("_native_surface_pass", Variant());
    Dictionary status;
    status["active"] = false;
    host->set("_native_surface_status", status);
    if (auto *rev = NBNativeEffectRevision::current_revision)
        rev->native_surface_clean = false;
}
void NBNativeRendererGeometry::synchronize_surface(Node3D *host, Camera3D *camera,
                                                   const Ref<Script> &pass_type) {
    Ref<RefCounted> selected = select_pass_fast(camera, pass_type), previous = referenced(host, "_native_surface_pass");
    auto *rev = NBNativeEffectRevision::current_revision;
    if (selected.is_null() && previous.is_null() && rev && rev->native_surface_clean)
        return;
    if (previous.is_valid() && previous != selected) {
        if (auto *pass = Object::cast_to<NBNativeRasterPass>(previous.ptr()))
            pass->set_late_volume(host, false);
        previous->call("remove_surface", host);
    }
    if (previous != selected)
        host->set("_native_surface_pass", selected.is_valid() ? UtilityFunctions::weakref(selected) : Variant());
    Dictionary status;
    status["active"] = false;
    status["errors"] = Array();
    host->set("_native_surface_status", status);
    if (selected.is_null()) {
        if (rev)
            rev->native_surface_clean = true;
        return;
    }
    if (rev)
        rev->native_surface_clean = false;
    if (auto *pass = Object::cast_to<NBNativeRasterPass>(selected.ptr())) {
        bool late_volume = false;
        const Dictionary scoped = host->get("_scoped_status");
        for (const Variant &id : Array(scoped.get("late_volume_instances", Array()))) {
            auto *proxy = Object::cast_to<MultiMeshInstance3D>(ObjectDB::get_instance(uint64_t(id)));
            if (proxy && proxy->is_visible_in_tree() && (proxy->get_layer_mask() & camera->get_cull_mask())) {
                late_volume = true;
                break;
            }
        }
        pass->set_late_volume(host, late_volume);
        status["volume_after_translucency"] = late_volume;
    }
    Ref<RefCounted> composite = host->get("_composite");
    MeshInstance3D *node =
        composite.is_valid()
            ? Object::cast_to<MeshInstance3D>(static_cast<Object *>(composite->get("instance")))
            : nullptr;
    if (!node || node->get_mesh().is_null() || !node->is_visible_in_tree() ||
        (int64_t(node->get("layers")) & camera->get_cull_mask()) == 0) {
        selected->call("remove_surface", host);
        return;
    }
    TypedArray<String> errors;
    errors.assign(selected->call("prepare_player_view", camera));
    Ref<ShaderMaterial> material = composite->get("material");
    Variant deferred = material->get_shader_parameter("nb_deferred_refraction");
    // The native ribbon program samples the pre-draw copy inline, including
    // its displaced lookup. Mixed deferred batches still need a later pass.
    const bool inline_scene = deferred.get_type() != Variant::NIL && !bool(deferred) &&
        material->get_shader().is_valid() &&
        material->get_shader()->get_code().contains("const bool nb_inline_scene_ribbon = true;");
    if (deferred.get_type() != Variant::NIL && !inline_scene) {
        Array passes = camera_passes(camera);
        Ref<RefCounted> distortion = referenced(host, "_refraction_pass");
        if (distortion.is_null() || passes.find(distortion) < passes.find(selected) || !bool(deferred))
            errors.append("Native particle color requires a supported distortion pass after it.");
    }
    if (errors.is_empty()) {
        AABB bounds = node->get_global_transform().xform(AABB(node->call("get_aabb")));
        Dictionary scoped = host->get("_scoped_status"), options;
        options["origin"] = bounds.get_center();
        options["priority"] = scoped["component_priority"];
        options["distance_offset_cm"] = scoped["component_distance_offset_cm"];
        errors.assign(selected->call("submit_surface", host, node, options));
    }
    if (!errors.is_empty()) {
        selected->call("remove_surface", host);
        status["errors"] = errors;
        return;
    }
    node->set_visible(false);
    status["active"] = true;
    status["native_visual_equivalence_verified"] = false;
    status["bounds_verified"] = Dictionary(host->get("_native_bounds_result")).get("verified", false);
    status["scene_wide_transparency_verified"] = false;
}
void NBNativeRendererGeometry::synchronize_refraction(Node *host, Camera3D *camera,
                                                      const Ref<Script> &pass_type) {
    const bool dist_culled = bool(host->get("_refraction_distance_culled"));
    Ref<RefCounted> selected = dist_culled ? Ref<RefCounted>() : select_pass_fast(camera, pass_type),
                    previous = referenced(host, "_refraction_pass");
    if (previous.is_valid() && previous != selected)
        previous->call("remove_player", host);
    if (previous != selected)
        host->set("_refraction_pass", selected.is_valid() ? UtilityFunctions::weakref(selected) : Variant());
    Ref<RefCounted> composite = host->get("_composite");
    const uint64_t comp_id = composite.is_valid() ? composite->get_instance_id() : 0;
    auto *rev = NBNativeEffectRevision::current_revision;
    if (selected.is_null() && previous.is_null() && rev && rev->refraction_disabled_clean &&
        rev->refraction_disabled_comp_id == comp_id) {
        return;
    }
    Array instances, emitters = host->get("_emitters");
    const uint32_t cam_mask = camera ? camera->get_cull_mask() : 0u;
    const bool use_non_hidden = selected.is_valid() && composite.is_valid() && rev && rev->non_hidden_emitters_cached;
    const int em_count = use_non_hidden ? int(rev->non_hidden_emitter_indices.size()) : emitters.size();
    for (int iter = 0; iter < em_count; ++iter) {
        const int n = use_non_hidden ? rev->non_hidden_emitter_indices[size_t(iter)] : iter;
        Array renderers = Dictionary(emitters[n])["renderers"];
        for (int slot = 0; slot < renderers.size(); ++slot) {
            Dictionary renderer = renderers[slot];
            if (selected.is_valid()) {
                if (composite.is_valid() && bool(renderer.get("scoped_hidden", false)))
                    continue;
                auto *node3d = Object::cast_to<Node3D>(renderer["instance"].get_validated_object());
                if (!node3d || !node3d->is_visible())
                    continue;
                if (!camera || (uint32_t(int64_t(node3d->get("layers"))) & cam_mask) != 0u)
                    instances.append(node3d);
            } else {
                Array materials = renderer["materials"];
                for (int index = 0; index < materials.size(); ++index)
                    disable_refraction(materials[index]);
            }
        }
    }
    if (composite.is_valid()) {
        Object *node = composite->get("instance");
        if (selected.is_valid() && node && (!camera || (uint32_t(int64_t(node->get("layers"))) & cam_mask) != 0u))
            instances.append(node);
        if (selected.is_null())
            disable_refraction(composite->get("material"));
    }
    if (selected.is_null() && rev) {
        rev->refraction_disabled_clean = true;
        rev->refraction_disabled_comp_id = comp_id;
    } else if (rev) {
        rev->refraction_disabled_clean = false;
    }
    if (selected.is_valid()) {
        Array errors;
        auto *raster_pass = Object::cast_to<NBNativeRasterPass>(selected.ptr());
        if (raster_pass) {
            raster_pass->submit_player(host, instances);
            if (raster_pass->has_report_errors())
                errors = raster_pass->report_errors();
        } else {
            selected->call("submit_player", host, instances);
            errors = Dictionary(selected->call("statistics"))["errors"];
        }
        if (!errors.is_empty()) {
            Array diagnostics = host->get("diagnostics");
            for (int n = 0; n < errors.size(); ++n) {
                bool found = false;
                for (int slot = 0; slot < diagnostics.size(); ++slot) {
                    Dictionary row = diagnostics[slot];
                    if (String(row.get("code", "")) == "refraction_pass" &&
                        row.get("message", Variant()) == errors[n]) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    Dictionary row;
                    row["severity"] = "error";
                    row["code"] = "refraction_pass";
                    row["message"] = errors[n];
                    diagnostics.append(row);
                }
            }
        }
    }
}
} // namespace godot
