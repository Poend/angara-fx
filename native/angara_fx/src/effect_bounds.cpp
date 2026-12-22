#include "effect_controller.h"
#include "effect_revision.h"
#include "component_bounds.h"
#include "renderer_geometry.h"
#include "vm_datasets.h"
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
namespace godot {
namespace {
Dictionary unverified(const String &message) {
    Dictionary result;
    result["verified"] = false;
    result["diagnostics"] = Array::make(message);
    return result;
}
} // namespace
int64_t NBNativeEffectController::bounds_signature(Node *player) {
    Ref<Resource> effect = player->get("effect");
    if (effect.is_null())
        return 0;
    Array values = Array::make(effect->get("source_hash"), effect->get("source_renderer_order"));
    auto settings = [&](const Array &inputs) {
        for (int n = 0; n < inputs.size(); ++n) {
            Ref<Resource> input = inputs[n];
            values.append(Array::make(input->get("input_name"), input->get("value")));
        }
    };
    settings(effect->get("settings"));
    Array emitters = effect->get("emitters");
    for (int n = 0; n < emitters.size(); ++n) {
        Ref<Resource> emitter = emitters[n];
        values.append(Array::make(emitter->get("stable_id"), emitter->get("enabled")));
        settings(emitter->get("settings"));
        Array renderers = emitter->get("renderers");
        for (int slot = 0; slot < renderers.size(); ++slot) {
            Ref<Resource> renderer = renderers[slot];
            values.append(Array::make(renderer->get("stable_id"), renderer->get("enabled"),
                                      renderer->get("renderer_type"), renderer->get("bindings")));
            Array entries = renderer->get("mesh_entries");
            for (int index = 0; index < entries.size(); ++index) {
                Ref<Resource> entry = entries[index];
                values.append(Array::make(entry->get("source_path"), entry->get("user_parameter"),
                                          entry->get("local_transform"), entry->get("pivot_offset"),
                                          entry->get("pivot_space"), entry->get("lod_index")));
            }
        }
    }
    return values.hash();
}
void NBNativeEffectController::prepare_bounds(Node3D *player) {
    Array omitted = player->get("_native_bounds_omitted");
    omitted.clear();
    player->set("_native_bounds_signature", player->call("_bounds_input_signature"));
    player->set("_native_bounds_result", unverified("No paired native component bounds policy."));
    Ref<Resource> effect = player->get("effect");
    if (effect.is_null())
        return;
    Dictionary order = effect->get("source_renderer_order");
    if (!order.has("bounds_policy") || !order.has("emitter_bindings"))
        return;
    if (order.get("verified", Variant()) != Variant(true) ||
        order.get("source_dfs_sha256", "") != effect->get("source_hash")) {
        player->set("_native_bounds_result", unverified("Bounds source pairing is stale."));
        return;
    }
    if (!order.has("bounds_authored_state") ||
        Dictionary(order["bounds_authored_state"]) != NBNativeComponentBounds::authored_state(effect)) {
        player->set("_native_bounds_result",
                    unverified("Bounds-affecting authored fields differ from the verified native policy."));
        return;
    }
    Dictionary scoped = order.duplicate(true);
    Array running, emitters = player->get("_emitters");
    Dictionary domains;
    for (int n = 0; n < emitters.size(); ++n) {
        Ref<Resource> source = Dictionary(Dictionary(emitters[n])["plan"])["source"];
        running.append(source->get("stable_id"));
        if (source->has_meta("programmable_bounds_cm"))
            domains[source->get("stable_id")] = source->get_meta("programmable_bounds_cm");
    }
    Array bindings = scoped["emitter_bindings"],
          policy_emitters = Dictionary(scoped["bounds_policy"])["emitters"];
    for (int n = 0; n < bindings.size(); ++n) {
        Dictionary binding = bindings[n];
        Variant stable = binding["emitter_stable_id"];
        if (running.has(stable) && !domains.has(stable))
            continue;
        String guid = UtilityFunctions::str(binding["emitter_handle_guid"]).replace("-", "").to_upper();
        for (int slot = 0; slot < policy_emitters.size(); ++slot) {
            Dictionary item = policy_emitters[slot];
            if (UtilityFunctions::str(item["emitter_handle_guid"]).replace("-", "").to_upper() == guid &&
                bool(item["enabled"])) {
                if (domains.has(stable))
                    item["programmable_bounds_local"] = domains[stable];
                else {
                    omitted.append(item["emitter_name"]);
                    item["enabled"] = false;
                }
            }
        }
    }
    Ref<NBNativeComponentBounds> helper;
    helper.instantiate();
    Dictionary configured = helper->configure(scoped);
    if (!bool(configured.get("verified", false))) {
        player->set("_native_bounds_result", configured);
        return;
    }
    player->set("_native_bounds", helper);
    player->set("_native_bounds_result",
                helper->step(Array(), player->get_global_transform(), 0., false, false));
    player->call("_mark_partial_bounds");
}
void NBNativeEffectController::check_bounds(Node *player) {
    Ref<RefCounted> helper = player->get("_native_bounds");
    if (helper.is_null() ||
        int64_t(player->call("_bounds_input_signature")) == int64_t(player->get("_native_bounds_signature")))
        return;
    player->set("_native_bounds", Variant());
    player->set("_native_bounds_result",
                unverified("Bounds-affecting document settings changed during playback; source policy and "
                           "complete history must be revalidated on restart."));
}
void NBNativeEffectController::advance_bounds(Node *player, double delta) {
    Ref<RefCounted> helper = player->get("_native_bounds");
    if (helper.is_null())
        return;
    Ref<NBNativeComponentBounds> native = helper;
    Ref<NBNativeVMSystem> system = player->get("_native_system");
    if (native.is_valid() && system.is_valid()) {
        Variant bounds = system->interface_value("@fixed_bounds");
        if (bounds.get_type() == Variant::DICTIONARY) native->set_runtime_fixed_bounds(bounds);
    }
    Array emitters = player->get("_emitters");
    Dictionary result;
    if (native.is_valid() && native->get_script().get_validated_object() == nullptr) {
        result = native->step_from_emitters(emitters, player->get("_step_source_end"), delta);
    } else {
        Dictionary collected = NBNativeComponentBounds::collect_snapshots(emitters);
        result = helper->call("step", collected["snapshots"], player->get("_step_source_end"), delta,
                              collected["any_post_tick"], collected["any_post_tick"]);
    }
    player->set("_native_bounds_result", result);
    if (!bool(result.get("verified", false)))
        player->set("_native_bounds", Variant());
    if (NBNativeParticleView::stock_player_method(player, "_mark_partial_bounds"))
        mark_partial_bounds(player);
    else
        player->call("_mark_partial_bounds");
}
void NBNativeEffectController::mark_partial_bounds(Node *player) {
    Array omitted = player->get("_native_bounds_omitted");
    Dictionary result = player->get("_native_bounds_result");
    if (omitted.is_empty() || !bool(result.get("verified", false)))
        return;
    result["verified"] = false;
    result["partial_simulation_bounds"] = true;
    result["omitted_emitters"] = omitted.duplicate();
    Array diagnostics = result["diagnostics"];
    diagnostics.append(
        "Bounds use only executable emitters; blocked simulations may change native component bounds.");
}
void NBNativeEffectController::sync_primitive_bounds(Node *player) {
    auto *rev = NBNativeEffectRevision::current_revision;
    if (rev && rev->primitive_bounds_needed == 0)
        return;
    Array emitters = player->get("_emitters");
    const bool stock_pb = NBNativeParticleView::stock_player_method(player, "_sync_renderer_primitive_bounds");
    if (stock_pb) {
        if (rev && rev->primitive_bounds_needed < 0) {
            bool any_needed = false;
            auto check_mats = [&](const Array &mats) {
                for (int m = 0; m < mats.size(); ++m) {
                    Ref<ShaderMaterial> mat = mats[m];
                    if (mat.is_valid() &&
                        ((mat->get_shader().is_valid() && mat->get_shader()->get_code().contains("uniform vec4 nb_directional_extent[8]")) ||
                         mat->get_shader_parameter("nb_mesh_bounds_min").get_type() != Variant::NIL ||
                         mat->get_shader_parameter("nb_has_component_transform").get_type() != Variant::NIL ||
                         mat->get_shader_parameter("nb_object_world_center").get_type() != Variant::NIL)) {
                        any_needed = true;
                        return;
                    }
                }
            };
            for (int n = 0; n < emitters.size() && !any_needed; ++n) {
                Array renderers = Dictionary(emitters[n])["renderers"];
                for (int slot = 0; slot < renderers.size() && !any_needed; ++slot)
                    check_mats(Dictionary(renderers[slot])["materials"]);
            }
            if (!any_needed) {
                Ref<RefCounted> composite = player->get("_composite");
                if (composite.is_valid())
                    check_mats(Dictionary(composite->get("bounds_context"))["materials"]);
            }
            rev->primitive_bounds_needed = any_needed ? 1 : 0;
            if (!any_needed)
                return;
        }
        PackedVector4Array angular_extents;
        auto *component = Object::cast_to<Node3D>(player);
        const Transform3D owner = component && component->is_inside_tree()
                                      ? component->get_global_transform() : Transform3D();
        const bool valid_owner = component && owner.is_finite() && owner.basis.determinant() != 0;
        auto sync_primitive_uniforms = [&](const Array &materials) {
            for (int i = 0; i < materials.size(); ++i) {
                Ref<ShaderMaterial> material = materials[i];
                if (material.is_null() || material->get_shader().is_null())
                    continue;
                if (material->get_shader_parameter("nb_has_component_transform").get_type() == Variant::BOOL) {
                    material->set_shader_parameter("nb_has_component_transform", valid_owner);
                    if (valid_owner)
                        material->set_shader_parameter("nb_component_to_world", owner);
                }
                if (!material->get_shader()->get_code().contains("uniform vec4 nb_directional_extent[8]"))
                    continue;
                if (angular_extents.is_empty()) {
                    angular_extents.resize(8);
                    Viewport *vp = player->get_viewport();
                    if (!vp)
                        return;
                    TypedArray<Node> lights = vp->find_children("*", "DirectionalLight3D", true, false);
                    int slot = 0;
                    for (int j = 0; j < lights.size() && slot < 8; ++j) {
                        auto *light = Object::cast_to<Node3D>(lights[j]);
                        if (!light || !light->is_visible_in_tree() || light->get_world_3d() != vp->find_world_3d())
                            continue;
                        Vector3 dir = light->get_global_basis().get_column(2).normalized();
                        double angle = double(light->get("light_angular_distance"));
                        angular_extents.set(slot++, Vector4(dir.x, dir.y, dir.z, std::sin(Math::deg_to_rad(angle) * .5)));
                    }
                }
                material->set_shader_parameter("nb_directional_extent", angular_extents);
            }
        };
        Dictionary bounds_result = player->get("_native_bounds_result");
        Array diagnostics;
        bool diag_loaded = false;
        auto push_diags = [&](const TypedArray<Dictionary> &errs) {
            if (errs.is_empty())
                return;
            if (!diag_loaded) {
                diagnostics = player->get("diagnostics");
                diag_loaded = true;
            }
            const bool can_stamp = player->has_method("_stamp_player_diagnostic_id");
            for (int i = 0; i < errs.size(); ++i) {
                Dictionary row = errs[i];
                if (can_stamp)
                    row = player->call("_stamp_player_diagnostic_id", row);
                diagnostics.append(row);
            }
        };
        for (int n = 0; n < emitters.size(); ++n) {
            Array renderers = Dictionary(emitters[n])["renderers"];
            for (int slot = 0; slot < renderers.size(); ++slot) {
                Dictionary r = renderers[slot];
                if (!r.has("index") || int64_t(r["index"]) < 0)
                    r["index"] = slot;
                sync_primitive_uniforms(r.get("materials", Array()));
                push_diags(NBNativeRendererGeometry::primitive_bounds(r, bounds_result));
            }
        }
        Ref<RefCounted> composite = player->get("_composite");
        if (composite.is_valid()) {
            Dictionary bc = composite->get("bounds_context");
            sync_primitive_uniforms(bc.get("materials", Array()));
            if (!bc.has("index") || int64_t(bc["index"]) < 0)
                bc["index"] = 0;
            if (!bc.has("renderer_id"))
                bc["renderer_id"] = "composite";
            if (!bc.has("renderer_type"))
                bc["renderer_type"] = "CompositeRenderer";
            push_diags(NBNativeRendererGeometry::primitive_bounds(bc, bounds_result));
        }
        return;
    }
    for (int n = 0; n < emitters.size(); ++n) {
        Array renderers = Dictionary(emitters[n])["renderers"];
        for (int slot = 0; slot < renderers.size(); ++slot)
            player->call("_sync_renderer_primitive_bounds", renderers[slot]);
    }
    Ref<RefCounted> composite = player->get("_composite");
    if (composite.is_valid())
        player->call("_sync_renderer_primitive_bounds", composite->get("bounds_context"));
}
} // namespace godot
