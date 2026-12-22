#include "effect_controller.h"
#include <cmath>
#include "vm_external.h"
#include "effect_revision.h"
#include "player_runtime_state.h"
#include "runtime_control.h"
#include "gpu_backend.h"
#include "renderer_geometry.h"
#include "vm_datasets.h"
#include "vm_events.h"
#include "collision_world.h"
#include "ribbon_geometry.h"
#include "particle_view.h"
#include <godot_cpp/classes/random_number_generator.hpp>
#include <godot_cpp/core/object.hpp>
#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <unordered_map>

namespace godot {
namespace {
struct CachedCompiledPlan {
    uint64_t effect_id = 0;
    int64_t effect_revision = 0;
    String effect_path;
    Dictionary plan;
};
std::mutex compiled_plan_mutex;
std::unordered_map<uint64_t, CachedCompiledPlan> compiled_plan_cache;
Dictionary system_instance_seed_inputs(const Dictionary &stages) {
    Dictionary inputs;
    for (const char *name : {"SystemSpawn", "SystemUpdate"}) {
        Dictionary stage = stages.get(name, Dictionary());
        Array layout = stage.get("instance_input_layout", Array());
        for (int i = 0; i < layout.size(); ++i) {
            Dictionary row = layout[i];
            String field = row.get("name", "");
            if (field.ends_with(".InstanceSeed") && bool(row.get("constant_buffer_bound", false)))
                inputs[field] = true;
        }
    }
    return inputs;
}

TypedArray<String> bind_grid_volumes(const Array &emitters, const Dictionary &parameters) {
    TypedArray<String> errors;
    Dictionary targets;
    for (int i = 0; i < emitters.size(); ++i) {
        Dictionary state = emitters[i];
        Ref<NBNativeGPUBackend> gpu = state.get("gpu", Variant());
        if (gpu.is_null())
            continue;
        Dictionary volumes = gpu->get_volume_textures();
        Array keys = volumes.keys();
        Dictionary emitter_targets;
        for (int j = 0; j < keys.size(); ++j) {
            String key = keys[j];
            if (key.begins_with("User.")) {
                Variant object = parameters.get(key, Variant());
                if (object.get_type() == Variant::NIL ||
                    (object.get_type() == Variant::STRING &&
                     (String(object).is_empty() || String(object) == "None")))
                    continue;
                if (targets.has(key)) {
                    errors.append("Multiple Grid3D fields publish to " + key);
                    targets[key] = Variant();
                } else
                    targets[key] = volumes[key];
            } else {
                emitter_targets[key] = volumes[key];
            }
        }
        if (!emitter_targets.is_empty()) {
            Array renderers = state["renderers"];
            for (int r = 0; r < renderers.size(); ++r) {
                Dictionary renderer = renderers[r];
                NBNativeRendererGeometry::bind_renderer_volumes(renderer, emitter_targets);
            }
        }
    }
    if (targets.is_empty())
        return errors;
    for (int i = 0; i < emitters.size(); ++i) {
        Array renderers = Dictionary(emitters[i])["renderers"];
        for (int j = 0; j < renderers.size(); ++j) {
            Dictionary renderer = renderers[j];
            NBNativeRendererGeometry::bind_renderer_volumes(renderer, targets);
        }
    }
    return errors;
}
} // namespace
void NBNativeEffectController::release(Node *player) {
    if (!player)
        return;
    player->call("_release_particle_lights");
    if (Node *debug = Object::cast_to<Node>(player->get("_native_debug_boxes"))) {
        debug->queue_free();
        player->set("_native_debug_boxes", Variant());
    }
    Ref<RefCounted> weak_pass = player->get("_refraction_pass");
    if (weak_pass.is_valid()) {
        Ref<RefCounted> pass = weak_pass->call("get_ref");
        if (pass.is_valid())
            pass->call("remove_player", player);
    }
    player->call("_dispose_composite");
    Array emitters = player->get("_emitters");
    for (int n = 0; n < emitters.size(); ++n) {
        Dictionary em_dict = emitters[n];
        Array renderers = em_dict.get("renderers", Array());
        for (int r = 0; r < renderers.size(); ++r) {
            Dictionary r_dict = renderers[r];
            Ref<RefCounted> sq = r_dict.get("_standalone_gpu_quad", Variant());
            if (sq.is_valid())
                sq->call("dispose");
            r_dict.erase("_standalone_gpu_quad");
        }
        Ref<RefCounted> gpu = em_dict.get("gpu", Variant());
        if (gpu.is_valid())
            gpu->call("dispose");
    }
    NBPlayerStateStore::erase(player);
}
TypedArray<String> NBNativeEffectController::bind_world(Node3D *player,
                                                        const Ref<NBNativeVMExecutor> &executor,
                                                        const String &scope) {
    TypedArray<String> errors;
    if (!player || executor.is_null()) {
        errors.append("Native world binding requires a player and VM executor.");
        return errors;
    }
    executor->bind_player_readers(player->get("_particle_readers"));
    executor->set_reader_scope(scope);
    Array initialization = player->get("_collision_initialization_errors");
    if (bool(executor->get_statistics().get("requires_collision", false))) {
        Ref<NBNativeCollisionWorld> world = player->get("_collision_world");
        if (world.is_null()) {
            world.instantiate();
            player->set("_collision_world", world);
            initialization.assign(
                world->configure(player->get_world_3d(), player->get("collision_settings")));
        }
        executor->set_collision_context(world);
        player->set("_uses_collision", true);
    }
    errors.assign(initialization);
    return errors;
}
void NBNativeEffectController::collision_failure(Node *player, const Array &errors) {
    if (!player)
        return;
    player->set("_lifecycle_failed", true);
    Array diagnostics = player->get("diagnostics");
    for (int n = 0; n < errors.size(); ++n) {
        Dictionary row;
        row["severity"] = "error";
        row["message"] = "Native collision: " + String(errors[n]);
        diagnostics.append(row);
    }
}
void NBNativeEffectController::ribbon_history(Dictionary emitter) {
    Array renderers = emitter["renderers"];
    for (int n = 0; n < renderers.size(); ++n) {
        Dictionary renderer = renderers[n];
        Ref<Resource> source = renderer["source"];
        if (String(source->get("renderer_type")) == "RibbonRenderer") {
            auto view=NBNativeParticleView::for_emitter(emitter);
            bool unique=source->call("get_input","bLinkOrderUseUniqueID",true);double tension=source->call("get_input","CurveTension",0.);
            Dictionary topology;
            if(view.is_valid() && view->get_errors().is_empty()) topology=NBNativeRibbonGeometry::resident_history(view,unique,tension);
            else {
                NBNativeParticleView::materialize(emitter);
                topology=NBNativeRibbonGeometry::topology(emitter["particles"],unique,tension);
            }
            NBNativeRibbonGeometry::update_history(topology, renderer["history"]);
        }
    }
}
void NBNativeEffectController::clear_cache() {
    std::lock_guard<std::mutex> guard(compiled_plan_mutex);
    compiled_plan_cache.clear();
    NBPlayerStateStore::clear();
}
void NBNativeEffectController::restart(Node3D *player, const Ref<Script> &compiler,
                                       const Ref<Script> &lifecycle_module, const Dictionary &prepared) {
    if (!player || compiler.is_null() || lifecycle_module.is_null())
        return;
    Ref<NBNativeEffectRevision> revision = player->get("_saved_revision");
    NBNativeEffectRevision::RevisionScope revision_scope(revision.ptr());
    player->call("_release_particle_lights");
    player->set("_native_system", Variant());
    player->set("_collision_world", Variant());
    Array collision_errors = player->get("_collision_initialization_errors");
    collision_errors.clear();
    player->set("_uses_collision", false);
    Ref<NBNativeVMEvents> events;
    events.instantiate();
    player->set("_native_events", events);
    Ref<NBNativeVMReaders> readers;
    readers.instantiate();
    player->set("_particle_readers", readers);
    player->set("_temporal_view_reported", false);
    Ref<RefCounted> weak_pass = player->get("_refraction_pass");
    if (weak_pass.is_valid()) {
        Ref<RefCounted> pass = weak_pass->call("get_ref");
        if (pass.is_valid())
            pass->call("remove_player", player);
    }
    player->set("_refraction_pass", Variant());
    player->call("_dispose_composite");
    NBPlayerStateStore::erase(player);
    player->set("_scoped_signature", 0);
    player->set("_scoped_status", Dictionary());
    player->set("_native_bounds", Variant());
    player->set("_native_bounds_result", Dictionary());
    Array emitters = player->get("_emitters");
    for (int n = 0; n < emitters.size(); ++n) {
        Dictionary emitter = emitters[n];
        Ref<RefCounted> gpu = emitter.get("gpu", Variant());
        if (gpu.is_valid())
            gpu->call("dispose");
        Array renderers = emitter.get("renderers", Array());
        for (int slot = 0; slot < renderers.size(); ++slot) {
            Dictionary renderer = renderers[slot];
            auto *instance = Object::cast_to<Node>(renderer["instance"].get_validated_object());
            if (instance) {
                player->remove_child(instance);
                instance->queue_free();
            }
        }
    }
    emitters.clear();
    player->set("simulation_time", 0.);
    player->set("_accumulator", 0.);
    player->set("_tick", 0);
    player->set("_capacity_reported", false);
    player->set("_run_step", std::max(double(player->get("fixed_step")), .001));
    player->set("_source_clock", Variant());
    player->set("_source_variable_tick", false);
    player->set("_simulation_started", false);
    Transform3D transform =
        player->is_inside_tree() ? player->get_global_transform() : player->get_transform();
    player->set("_source_transform", transform);
    player->set("_step_source_start", transform);
    player->set("_step_source_end", transform);
    Ref<Resource> effect = player->get("effect");
    Dictionary source_execution =
        effect.is_valid() ? Dictionary(effect->get("source_execution")) : Dictionary();
    Dictionary selected_profile;
    if (player->has_meta("_nb_execution_profile")) {
        Variant mp = player->get_meta("_nb_execution_profile");
        if (mp.get_type() == Variant::DICTIONARY)
            selected_profile = Dictionary(mp);
    }
    if (selected_profile.is_empty() && source_execution.get("selected_profile", Variant()).get_type() == Variant::DICTIONARY)
        selected_profile = Dictionary(source_execution["selected_profile"]);
    if (selected_profile.is_empty() && String(source_execution.get("seed_mode", "")) == "transient_deterministic")
        selected_profile = source_execution;
    if (player->has_meta("_nb_host_step")) player->remove_meta("_nb_host_step");
    // Resolve the host before constructing instance defaults or compiling the
    // plan. Undo only our own writes when a player changes comparison profiles.
    Dictionary inputs = player->get("user_parameters");
    if (player->has_meta("_nb_host_restore")) {
        const Dictionary restore = player->get_meta("_nb_host_restore");
        const Dictionary applied = restore["applied"];
        const Dictionary previous = restore["previous"];
        for (const Variant &key : applied.keys()) {
            if (!inputs.has(key) || inputs[key] != applied[key]) continue;
            if (previous.has(key)) inputs[key] = previous[key];
            else inputs.erase(key);
        }
        player->remove_meta("_nb_host_restore");
    }
    Dictionary host;
    if (bool(selected_profile.get("verified", false))) {
        host = selected_profile.get("host_user_parameters", Dictionary());
        const Array samples = selected_profile.get("host_step_parameters", Array());
        if (!samples.is_empty()) {
            host = samples[0];
            player->set_meta("_nb_host_step", int64_t(0));
        }
    }
    if (!host.is_empty()) {
        Dictionary restore, previous;
        for (const Variant &key : host.keys())
            if (inputs.has(key)) previous[key] = inputs[key];
        restore["previous"] = previous;
        restore["applied"] = host;
        player->set_meta("_nb_host_restore", restore);
        inputs.merge(host, true);
    }
    Dictionary parameters = NBNativeEffectRevision::parameters(player, compiler);
    player->set("_instance_parameters", parameters);
    Dictionary options;
    const bool opt_authoring_preview = bool(player->get("_authoring_preview"));
    const bool opt_fallback = bool(player->get("allow_gpu_cpu_fallback"));
    const bool opt_saved = revision.is_valid();
    const bool opt_rng = bool(player->get("use_compiled_source_rng"));
    const bool opt_prefer_gpu = bool(player->get("prefer_gpu_simulation"));
    options["allow_gpu_cpu_fallback"] = opt_fallback;
    options["enabled_emitters_only"] = opt_saved;
    options["use_compiled_source_rng"] = opt_rng;
    options["prefer_gpu_simulation"] = opt_prefer_gpu;
    Dictionary user_params = player->get("user_parameters");
    Dictionary comparison = player->get_meta("_nb_execution_profile", Dictionary());
    const bool comparison_gpu = bool(comparison.get("verified", false)) &&
        Dictionary(comparison.get("profile", Dictionary())).get("seed_mode", "") == Variant("transient_deterministic");
    if (comparison_gpu)
        options["comparison_programs"] = comparison.get("programs", Dictionary());
    Dictionary compiled = (comparison_gpu || !host.is_empty()) ? Dictionary() : prepared;
    if (compiled.is_empty()) {
        const bool cacheable =
            !comparison_gpu && !opt_authoring_preview && opt_saved && effect.is_valid() && user_params.is_empty() &&
            compiler->get_path() == "res://addons/angara_fx/compiler/effect_compiler.gd";
        const int64_t effect_revision = effect.is_valid() ? int64_t(effect->get("_edit_revision")) : 0;
        uint64_t cache_key = 0;
        if (cacheable) {
            cache_key = (uint64_t(effect->get_instance_id()) << 3) | (opt_prefer_gpu ? 4ULL : 0ULL) |
                        (opt_fallback ? 2ULL : 0ULL) | (opt_rng ? 1ULL : 0ULL);
            std::lock_guard<std::mutex> guard(compiled_plan_mutex);
            auto found = compiled_plan_cache.find(cache_key);
            if (found != compiled_plan_cache.end() &&
                found->second.effect_id == uint64_t(effect->get_instance_id()) &&
                found->second.effect_revision == effect_revision &&
                found->second.effect_path == effect->get_path()) {
                compiled = found->second.plan;
            }
        }
        if (compiled.is_empty()) {
            compiled = compiler->call("compile_effect", effect, user_params, options);
            if (cacheable && Array(compiled.get("emitters", Array())).size() > 0) {
                std::lock_guard<std::mutex> guard(compiled_plan_mutex);
                if (compiled_plan_cache.size() >= 64)
                    compiled_plan_cache.clear();
                compiled_plan_cache[cache_key] = {uint64_t(effect->get_instance_id()), effect_revision,
                                                  effect->get_path(), compiled};
            }
        }
    }
    player->set("_event_execution_order", compiled.get("event_execution_order", Array()));
    player->set("_system_state", NBNativeLifecycle::initial());
    player->set("_system_updated", false);
    Dictionary profile_body =
        selected_profile.get("profile", Variant()).get_type() == Variant::DICTIONARY
            ? Dictionary(selected_profile["profile"])
            : selected_profile;
    Dictionary profile_programs =
        selected_profile.get("programs", Variant()).get_type() == Variant::DICTIONARY
            ? Dictionary(selected_profile["programs"])
            : Dictionary();
    const String profile_mode = String(profile_body.get("seed_mode", selected_profile.get("seed_mode", "")));
    const bool is_transient_deterministic = (profile_mode == "transient_deterministic");
    const bool system_seed_deterministic =
        is_transient_deterministic ||
        bool(profile_body.get("profile_system_deterministic", false)) ||
        (bool(profile_body.get("deterministic", false)) &&
         (profile_body.has("profile_system_seed") || profile_body.has("seed")));
    const Variant profile_seed_val =
        profile_body.get("profile_system_seed",
                         profile_body.get("system_seed",
                                          profile_body.get("seed", selected_profile.get("seed", Variant()))));
    const String profile_key =
        profile_mode + String(":") + profile_seed_val.stringify() + String(":") +
        String(selected_profile.get("manifest_sha256",
                                    profile_body.get("profile_sha256",
                                                     profile_body.get("execution_profile_id", ""))));
    const String prev_profile_key = String(player->get_meta("_active_execution_profile_key", ""));
    if (prev_profile_key != profile_key) {
        player->set_meta("_active_execution_profile_key", profile_key);
        if (revision.is_valid())
            revision->saved_random_seeds.clear();
    }
    auto norm_guid = [](const String &raw) -> String {
        String s = raw.strip_edges().replace("-", "").to_lower();
        if (s == "00000000000000000000000000000000")
            return String();
        return s;
    };
    struct ProfileStageEntry {
        String guid;
        String usage;
        String usage_id;
        String emitter;
        Variant program;
    };
    std::vector<ProfileStageEntry> profile_stage_index;
    if (!profile_programs.is_empty()) {
        Array pkeys = profile_programs.keys();
        for (int pi = 0; pi < pkeys.size(); ++pi) {
            String pk = pkeys[pi];
            if (profile_programs[pk].get_type() != Variant::DICTIONARY)
                continue;
            Dictionary prow = profile_programs[pk];
            if (!prow.has("program"))
                continue;
            Dictionary pst = prow.get("stage", Dictionary()).get_type() == Variant::DICTIONARY
                                 ? Dictionary(prow["stage"])
                                 : Dictionary();
            ProfileStageEntry entry;
            entry.program = prow["program"];
            entry.emitter = String(pst.get("emitter", ""));
            entry.guid = norm_guid(String(pst.get("emitter_handle_guid", pst.get("emitter_guid", ""))));
            entry.usage = String(pst.get("usage", ""));
            entry.usage_id = norm_guid(String(pst.get("usage_id", "")));
            // Parse canonical "<guid>/<usage>/<usage_id>" key if stage metadata was omitted
            if (entry.usage.is_empty() && pk.contains("/")) {
                PackedStringArray parts = pk.split("/");
                if (parts.size() >= 3) {
                    if (entry.guid.is_empty())
                        entry.guid = norm_guid(parts[0]);
                    entry.usage = parts[1];
                    if (entry.usage_id.is_empty())
                        entry.usage_id = norm_guid(parts[2]);
                }
            }
            profile_stage_index.push_back(std::move(entry));
        }
    }
    auto lookup_profile_stage = [&](const String &em_guid, const PackedStringArray &allowed_usages,
                                    const String &req_usage_id, Variant &out_program, String &out_error) -> bool {
        const String ng = norm_guid(em_guid);
        const String nu = norm_guid(req_usage_id);
        std::vector<int> matches;
        for (int i = 0; i < int(profile_stage_index.size()); ++i) {
            const auto &e = profile_stage_index[i];
            if (e.guid != ng)
                continue;
            bool usage_ok = false;
            for (int u = 0; u < allowed_usages.size(); ++u) {
                if (e.usage == allowed_usages[u]) {
                    usage_ok = true;
                    break;
                }
            }
            if (!usage_ok)
                continue;
            if (!nu.is_empty() && e.usage_id != nu)
                continue;
            if (nu.is_empty() && !e.usage_id.is_empty())
                continue;
            matches.push_back(i);
        }
        String usage_desc = String("|").join(allowed_usages);
        if (matches.size() == 1) {
            out_program = profile_stage_index[matches[0]].program;
            return true;
        }
        out_error = String("Comparison profile stage ") +
                    (matches.empty() ? "missing" : "ambiguous") +
                    " for (emitter_guid='" + ng + "', usage='" + usage_desc +
                    "', usage_id='" + nu + "') [matches=" + String::num_int64(int64_t(matches.size())) + "].";
        return false;
    };

    Dictionary profile_em_seeds = profile_body.get("emitter_seeds", Dictionary()).duplicate(false);
    Dictionary profile_em_inst_seeds = profile_body.get("emitter_instance_seeds", Dictionary()).duplicate(false);
    Dictionary profile_guid_seeds;
    Dictionary profile_guid_inst_seeds;
    Array seed_overrides = profile_body.get("seed_overrides", Array());
    for (int oi = 0; oi < seed_overrides.size(); ++oi) {
        if (seed_overrides[oi].get_type() == Variant::DICTIONARY) {
            Dictionary ov = seed_overrides[oi];
            String em_guid = norm_guid(String(ov.get("emitter_handle_guid", ov.get("emitter_guid", ""))));
            String em_n = String(ov.get("emitter", ""));
            if (ov.has("profile_seed") || ov.has("random_seed")) {
                int64_t rseed = int64_t(ov.get("random_seed", ov.get("profile_seed", 0)));
                if (!em_guid.is_empty())
                    profile_guid_seeds[em_guid] = rseed;
                if (!em_n.is_empty())
                    profile_em_seeds[em_n] = rseed;
            }
            if (ov.has("instance_seed")) {
                int64_t iseed = int64_t(ov["instance_seed"]);
                if (!em_guid.is_empty())
                    profile_guid_inst_seeds[em_guid] = iseed;
                if (!em_n.is_empty())
                    profile_em_inst_seeds[em_n] = iseed;
            }
        }
    }
    // Separate replay path for recorded authored seed sequences (does not alter normal entropy).
    Array replay_seed_sequence;
    if (player->has_meta("_nb_authored_seed_replay")) {
        Variant rv = player->get_meta("_nb_authored_seed_replay");
        if (rv.get_type() == Variant::ARRAY)
            replay_seed_sequence = Array(rv);
    }
    const bool has_signed_authored_instance =
        !is_transient_deterministic &&
        selected_profile.get("authored_instance", Variant()).get_type() == Variant::DICTIONARY;
    if (replay_seed_sequence.is_empty() && has_signed_authored_instance) {
        // Native bridge r29+ signed authored_instance snapshot format.
        Dictionary snap = selected_profile["authored_instance"];
        int64_t snap_max = int64_t(snap.get("rand_max", 32767));
        Array snap_ems = snap.get("emitters", Array());
        for (int si = 0; si < snap_ems.size(); ++si) {
            if (snap_ems[si].get_type() != Variant::DICTIONARY)
                continue;
            Dictionary se = snap_ems[si];
            Dictionary row;
            row["role"] = "emitter";
            row["emitter"] = String(se.get("emitter", se.get("emitter_name", "")));
            row["emitter_guid"] = norm_guid(String(se.get("emitter_handle_guid", se.get("emitter_guid", ""))));
            row["reset_sequence_index"] = int64_t(se.get("reset_sequence_index", si));
            row["instance_seed"] = int64_t(se.get("emitter_instance_seed", 0));
            row["seed"] = int64_t(se.get("emitter_instance_seed", 0));
            row["random_seed"] = int64_t(se.get("emitter_random_seed", 0));
            row["limit"] = snap_max;
            replay_seed_sequence.append(row);
        }
        if (snap.has("system_instance_seed") || snap.has("system_simulation_seed")) {
            Dictionary srow;
            srow["role"] = "system";
            srow["seed"] = int64_t(snap.get("system_simulation_seed", snap.get("system_instance_seed", 0)));
            srow["instance_seed"] = int64_t(snap.get("system_instance_seed", 0));
            srow["limit"] = snap_max;
            replay_seed_sequence.append(srow);
        }
    }
    if (replay_seed_sequence.is_empty() && profile_mode == "authored_instance_replay") {
        Variant rv = profile_body.get("authored_seed_sequence",
                                      profile_body.get("live_seed_acquisition",
                                                       profile_body.get("seed_sequence", Variant())));
        if (rv.get_type() == Variant::ARRAY)
            replay_seed_sequence = Array(rv);
    }
    const bool has_authored_replay = !is_transient_deterministic && !replay_seed_sequence.is_empty();
    int64_t system_seed = effect.is_valid() ? int64_t(effect->call("get_input", "RandomSeed", 0)) : 0;
    Dictionary native_system = compiled.get("native_system", Dictionary());
    Array profile_system_errors;
    // A seed-only comparison remains stochastic. Exact CPU replay requires
    // an explicit receipt inside the hash-verified profile, never image data.
    Dictionary vm_dispatches;
    if (profile_body.has("vm_batch_replay")) {
        auto validate_batches = [&]() -> bool {
            if (!opt_authoring_preview || selected_profile.get("verified", Variant()) != Variant(true) ||
                profile_body.get("vm_batch_replay", Variant()).get_type() != Variant::DICTIONARY)
                return false;
            // Godot JSON stores numeric literals as doubles. Check exactness
            // before conversion so malformed receipts cannot alias valid jobs.
            auto index = [](const Variant &v) -> int64_t {
                if (v.get_type() != Variant::INT && v.get_type() != Variant::FLOAT)
                    return -1;
                const double d = v;
                return std::isfinite(d) && d >= 0 && d <= INT32_MAX && d == std::floor(d)
                           ? int64_t(d) : -1;
            };
            const Dictionary receipt = profile_body["vm_batch_replay"];
            const String profile_id = profile_body.get("execution_profile_id", "");
            const String system = source_execution.get("source_system", "");
            if (system.is_empty() || profile_id.is_empty() ||
                index(receipt.get("schema_version", Variant())) != 1 ||
                receipt.get("boundary", "") != Variant("SetupRandStateForBatch") ||
                receipt.get("complete", Variant()) != Variant(true) ||
                receipt.get("source_system", "") != Variant(system) ||
                receipt.get("execution_profile_id", "") != Variant(profile_id) ||
                receipt.get("dispatches", Variant()).get_type() != Variant::ARRAY ||
                profile_body.get("stages", Variant()).get_type() != Variant::ARRAY)
                return false;
            Dictionary hashes;
            for (const Variant &value : Array(profile_body["stages"])) {
                if (value.get_type() != Variant::DICTIONARY)
                    return false;
                const Dictionary stage = value;
                if (stage.get("sha256", Variant()).get_type() != Variant::DICTIONARY)
                    continue;
                const String key = stage.get("stage_key", "");
                if (hashes.has(key))
                    return false;
                hashes[key] = Dictionary(stage["sha256"]).get("vm_program", "");
            }
            if (receipt.get("required_stages", Variant()).get_type() != Variant::ARRAY)
                return false;
            Dictionary required;
            for (const Variant &value : Array(receipt["required_stages"])) {
                if (value.get_type() != Variant::DICTIONARY)
                    return false;
                const Dictionary row = value;
                const String key = row.get("stage_key", "");
                const String guid = norm_guid(String(row.get("emitter_handle_guid", "")));
                if (!hashes.has(key) || required.has(key) || guid.length() != 32 ||
                    !key.begins_with(guid + String("/")) || row.get("vm_program_sha256", "") != hashes[key])
                    return false;
                required[key] = false;
            }
            const Array records = receipt["dispatches"];
            if (records.is_empty() || index(receipt.get("dispatch_count", Variant())) != records.size())
                return false;
            for (const Variant &value : records) {
                if (value.get_type() != Variant::DICTIONARY)
                    return false;
                const Dictionary r = value;
                const String guid = norm_guid(String(r.get("emitter_handle_guid", "")));
                const String key = r.get("stage_key", "");
                const String hash = hashes.get(key, "");
                const String usage = key.get_slice("/", 1);
                const bool spawn = usage == "ParticleSpawnScript" || usage == "ParticleSpawnScriptInterpolated";
                if (guid.length() != 32 || !key.begins_with(guid + String("/")) || (!spawn && usage != "ParticleUpdateScript") ||
                    hash.length() != 64 || !hash.is_valid_hex_number(false) ||
                    r.get("vm_program_sha256", "") != Variant(hash))
                    return false;
                if (!required.has(key))
                    return false;
                required[key] = true;
                const int64_t tick = index(r.get("tick", Variant()));
                const int64_t dispatch = index(r.get("dispatch", Variant()));
                const int64_t count = index(r.get("instances", Variant()));
                const int64_t capacity = index(r.get("max_instances_per_chunk", Variant()));
                if (tick < 1 || dispatch < 0 || count < 1 || capacity < 1)
                    return false;
                Dictionary by_tick = vm_dispatches.get(guid, Dictionary());
                Dictionary by_draw = by_tick.get(tick, Dictionary());
                String slot = String(spawn ? "spawn/" : "update/") + String::num_int64(dispatch);
                if (by_draw.has(slot))
                    return false;
                Dictionary normalized = r.duplicate(false);
                normalized["instances"] = count;
                normalized["max_instances_per_chunk"] = capacity;
                by_draw[slot] = normalized;
                by_tick[tick] = by_draw;
                vm_dispatches[guid] = by_tick;
            }
            return !required.values().has(false);
        };
        if (!validate_batches()) {
            vm_dispatches.clear();
            profile_system_errors.append("Invalid or incomplete CPU VectorVM comparison batch receipt.");
        }
    }
    if (!native_system.is_empty() && !profile_programs.is_empty()) {
        native_system = native_system.duplicate(false);
        Dictionary sys_stages = native_system.get("stages", Dictionary()).duplicate(false);
        for (const char *skey : {"SystemSpawn", "SystemUpdate"}) {
            if (!sys_stages.has(skey) && !native_system.has(skey))
                continue;
            PackedStringArray allowed;
            allowed.append(String(skey) + "Script");
            Variant matched_prog;
            String err;
            if (!lookup_profile_stage(String(), allowed, String(), matched_prog, err)) {
                profile_system_errors.append(err);
                continue;
            }
            if (sys_stages.has(skey)) {
                Dictionary st_copy = Dictionary(sys_stages[skey]).duplicate(false);
                st_copy["program"] = matched_prog;
                sys_stages[skey] = st_copy;
            } else {
                Dictionary st_copy = Dictionary(native_system[skey]).duplicate(false);
                st_copy["program"] = matched_prog;
                native_system[skey] = st_copy;
            }
        }
        if (!sys_stages.is_empty())
            native_system["stages"] = sys_stages;
    }
    Dictionary seed_inputs = system_instance_seed_inputs(native_system);
    Array plans = compiled["emitters"];
    // Single per-instance entropy source matching UE 5.8 call order:
    // NiagaraEmitterInstanceImpl.cpp:282,484-488,507 (emitter resets first, by GUID + reset_sequence_index)
    // -> NiagaraSystemInstance.cpp:847-894,973 (non-deterministic registration system seed after emitters).
    Ref<RandomNumberGenerator> instance_entropy;
    instance_entropy.instantiate();
    {
        const char *fixed_env = std::getenv("NB_DETERMINISTIC_TEST_SEED");
        if (fixed_env && fixed_env[0] != '\0' && fixed_env[0] != '0')
            instance_entropy->set_seed(1337);
        else
            instance_entropy->randomize();
    }
    Array authored_seed_sequence;
    struct PreallocatedEmitterSeed {
        bool has_seed = false;
        bool invalid_limit = false;
        int64_t seed = 0;
        int64_t reset_sequence_index = 0;
        String guid;
        String unique_name;
    };
    std::vector<PreallocatedEmitterSeed> preallocated_emitter_seeds(size_t(plans.size()));
    std::unordered_map<std::string, int64_t> preallocated_by_guid_seq;
    int64_t reset_seq_counter = 0;
    // Grid/volume plans can have no compiled RNG contract. The bridge
    // preserves the Niagara emitter handle on the resource in that case.
    auto source_handle = [&](const Ref<Resource> &src, const Dictionary &contracts,
                             const Dictionary &lineage) -> String {
        String guid = norm_guid(contracts.get("source_emitter_guid", ""));
        if (guid.is_empty())
            guid = norm_guid(lineage.get("emitter_handle_guid", ""));
        if (guid.is_empty())
            guid = norm_guid(lineage.get("handle_guid", ""));
        if (guid.is_empty())
            guid = norm_guid(src->get_meta("source_emitter_handle_guid", ""));
        return guid;
    };
    Dictionary signed_reset_indices;
    if (has_signed_authored_instance) {
        const Dictionary trace = source_execution.get("emitter_trace", Dictionary());
        for (const Variant &entry : trace.values()) {
            const Dictionary original = entry;
            const String guid = norm_guid(original.get("emitter_handle_guid", ""));
            if (!guid.is_empty() && original.has("source_emitter_index"))
                signed_reset_indices[guid] = original["source_emitter_index"];
        }
    }
    auto find_replay_emitter_seed = [&](const String &em_guid, const String &em_name, int64_t seq_idx,
                                        int64_t &out_seed, int64_t &out_limit) -> bool {
        // Exact match by (emitter_guid, reset_sequence_index) first.
        for (int ri = 0; ri < replay_seed_sequence.size(); ++ri) {
            if (replay_seed_sequence[ri].get_type() != Variant::DICTIONARY)
                continue;
            Dictionary row = replay_seed_sequence[ri];
            if (String(row.get("role", "")) != "emitter")
                continue;
            String rg = norm_guid(String(row.get("emitter_guid", row.get("emitter_handle_guid", ""))));
            int64_t rseq = row.has("reset_sequence_index") ? int64_t(row["reset_sequence_index"]) : -1;
            if (!em_guid.is_empty() && rg == em_guid && (rseq < 0 || rseq == seq_idx)) {
                out_seed = int64_t(row.get("instance_seed", row.get("seed", 0)));
                out_limit = int64_t(row.get("limit", INT32_MAX));
                return true;
            }
        }
        // Fallback match by emitter name + reset_sequence_index.
        for (int ri = 0; ri < replay_seed_sequence.size(); ++ri) {
            if (replay_seed_sequence[ri].get_type() != Variant::DICTIONARY)
                continue;
            Dictionary row = replay_seed_sequence[ri];
            if (String(row.get("role", "")) != "emitter")
                continue;
            String rn = String(row.get("emitter", ""));
            int64_t rseq = row.has("reset_sequence_index") ? int64_t(row["reset_sequence_index"]) : -1;
            const String rg = norm_guid(String(row.get("emitter_guid", row.get("emitter_handle_guid", ""))));
            if (!em_guid.is_empty() && !rg.is_empty() && rg != em_guid)
                continue;
            if (!em_name.is_empty() && rn == em_name && (rseq < 0 || rseq == seq_idx)) {
                out_seed = int64_t(row.get("instance_seed", row.get("seed", 0)));
                out_limit = int64_t(row.get("limit", INT32_MAX));
                return true;
            }
        }
        return false;
    };
    // Phase 1: Pre-allocate emitter instance seeds in real UE5 ResetSimulation order (precedes system registration seed).
    // Separate RNG draw on ResetSimulation from whether scripts consume Engine.<Emitter>.InstanceSeed.
    for (int n = 0; n < plans.size(); ++n) {
        Dictionary plan = plans[n];
        if (!bool(plan.get("runnable", false)))
            continue;
        Ref<Resource> source = plan["source"];
        Dictionary source_rng = plan.get("source_rng", Dictionary());
        Dictionary source_contracts = source->get("source_rng_contracts");
        Dictionary lineage = source->get("source_lineage");
        String unique_name = lineage.get("native_unique_name", source->get("display_name"));
        String emitter_guid = source_handle(source, source_contracts, lineage);
        // The signed UE allocation order includes disabled emitter handles.
        // Runnable plans are compacted and can also be dependency-sorted.
        const int64_t seq_idx = signed_reset_indices.get(emitter_guid, reset_seq_counter);
        ++reset_seq_counter;
        auto &slot = preallocated_emitter_seeds[size_t(n)];
        slot.reset_sequence_index = seq_idx;
        slot.guid = emitter_guid;
        slot.unique_name = unique_name;
        const bool consumes_instance_seed = bool(source_rng.get("uses_instance_seed", false)) ||
                                            seed_inputs.has("Engine." + unique_name + ".InstanceSeed");
        const bool emitter_reset_draws = bool(source_rng.get("reset_simulation_draws_seed", true));
        const bool reset_draws_seed =
            has_signed_authored_instance ? true : (!system_seed_deterministic && emitter_reset_draws);
        if (!reset_draws_seed)
            continue;
        int64_t limit = source_rng.get("instance_seed_max", source_execution.get("source_platform_rand_max", 0));
        int64_t em_inst_seed = 0;
        if (has_authored_replay) {
            int64_t replay_limit = limit;
            if (find_replay_emitter_seed(emitter_guid, unique_name, seq_idx, em_inst_seed, replay_limit)) {
                limit = replay_limit > 0 ? replay_limit : limit;
            } else if (has_signed_authored_instance) {
                if (emitter_reset_draws || consumes_instance_seed) {
                    profile_system_errors.append(
                        "Signed authored_instance profile is missing required emitter reset row for '" + unique_name +
                        "' (guid='" + emitter_guid + "', reset_sequence_index=" + String::num_int64(seq_idx) + ").");
                    slot.invalid_limit = true;
                }
                continue;
            } else if (limit > 0 && limit <= INT32_MAX) {
                em_inst_seed = instance_entropy->randi_range(0, limit);
            } else {
                if (consumes_instance_seed)
                    slot.invalid_limit = true;
                continue;
            }
        } else {
            if (limit <= 0 || limit > INT32_MAX) {
                if (consumes_instance_seed)
                    slot.invalid_limit = true;
                continue;
            }
            em_inst_seed = instance_entropy->randi_range(0, limit);
        }
        slot.has_seed = true;
        slot.seed = em_inst_seed;
        String gkey_s = (emitter_guid.is_empty() ? unique_name : emitter_guid) + String("#") + String::num_int64(seq_idx);
        preallocated_by_guid_seq[std::string(gkey_s.utf8().get_data())] = em_inst_seed;
        Dictionary seq_row;
        seq_row["role"] = "emitter";
        seq_row["emitter"] = unique_name;
        seq_row["emitter_guid"] = emitter_guid;
        seq_row["reset_sequence_index"] = seq_idx;
        seq_row["seed"] = em_inst_seed;
        seq_row["limit"] = limit;
        seq_row["reset_simulation"] = true;
        seq_row["instance_seed_consumed"] = consumes_instance_seed;
        authored_seed_sequence.append(seq_row);
    }
    // Phase 2: Acquire registration system seed ONLY after emitter resets (UE5 NiagaraSystemInstance.cpp:894).
    reset_seq_counter = std::max(reset_seq_counter, int64_t(signed_reset_indices.size()));
    const bool sys_is_det =
        system_seed_deterministic || bool(source_execution.get("source_system_deterministic", false));
    if (has_signed_authored_instance) {
        int64_t limit = source_execution.get("source_platform_rand_max", 0);
        bool replayed_sys = false;
        for (int ri = 0; ri < replay_seed_sequence.size(); ++ri) {
            if (replay_seed_sequence[ri].get_type() != Variant::DICTIONARY)
                continue;
            Dictionary row = replay_seed_sequence[ri];
            if (String(row.get("role", "")) == "system") {
                system_seed = int64_t(row.get("seed", system_seed));
                if (row.has("limit") && int64_t(row["limit"]) > 0)
                    limit = int64_t(row["limit"]);
                replayed_sys = true;
                break;
            }
        }
        if (!replayed_sys && sys_is_det && profile_seed_val.get_type() != Variant::NIL)
            system_seed = int64_t(profile_seed_val);
        if (!replayed_sys && !sys_is_det && !native_system.is_empty()) {
            profile_system_errors.append(
                "Signed authored_instance profile is missing required system seed row.");
        }
        if (replayed_sys || sys_is_det) {
            Dictionary seq_row;
            seq_row["role"] = "system";
            seq_row["emitter_guid"] = String();
            seq_row["reset_sequence_index"] = reset_seq_counter;
            seq_row["seed"] = system_seed;
            seq_row["limit"] = limit;
            seq_row["deterministic"] = sys_is_det;
            authored_seed_sequence.append(seq_row);
        }
    } else if (system_seed_deterministic && profile_seed_val.get_type() != Variant::NIL) {
        system_seed = int64_t(profile_seed_val);
    } else if (!native_system.is_empty() && !bool(source_execution.get("source_system_deterministic", false))) {
        int64_t limit = source_execution.get("source_platform_rand_max", 0);
        bool replayed_sys = false;
        if (has_authored_replay) {
            for (int ri = 0; ri < replay_seed_sequence.size(); ++ri) {
                if (replay_seed_sequence[ri].get_type() != Variant::DICTIONARY)
                    continue;
                Dictionary row = replay_seed_sequence[ri];
                if (String(row.get("role", "")) == "system") {
                    system_seed = int64_t(row.get("seed", system_seed));
                    if (row.has("limit") && int64_t(row["limit"]) > 0)
                        limit = int64_t(row["limit"]);
                    replayed_sys = true;
                    break;
                }
            }
        }
        if (replayed_sys || limit > 0) {
            if (!replayed_sys)
                system_seed = instance_entropy->randi_range(0, limit);
            Dictionary seq_row;
            seq_row["role"] = "system";
            seq_row["emitter_guid"] = String();
            seq_row["reset_sequence_index"] = reset_seq_counter;
            seq_row["seed"] = system_seed;
            seq_row["limit"] = limit;
            authored_seed_sequence.append(seq_row);
        }
    }
    player->set("_native_system_seed", system_seed);
    player->set("_system_update_on_spawn", 1);
    player->set("_owner_execution_state", 0);
    player->set("_lifecycle_failed", false);
    Dictionary lifecycle = compiled.get("system_lifecycle", Dictionary());
    if (lifecycle.is_empty()) {
        Ref<Resource> operation = lifecycle_module->call("new");
        lifecycle = NBNativeLifecycle::configuration(operation, true);
    }
    player->set("_system_lifecycle", lifecycle);
    Array diagnostics = player->get("diagnostics");
    diagnostics.assign(compiled["diagnostics"]);
    auto diagnostic = [&](const String &message, const Ref<Resource> &source = Ref<Resource>()) {
        Dictionary row;
        row["severity"] = "error";
        row["message"] = message;
        if (source.is_valid())
            row["emitter"] = source->get("display_name");
        diagnostics.append(row);
    };
    for (int pe = 0; pe < profile_system_errors.size(); ++pe) {
        diagnostic(profile_system_errors[pe]);
        player->set("_lifecycle_failed", true);
    }
    Dictionary clock_settings = compiled.get("source_clock", Dictionary());
    bool clock_ok = Array(clock_settings.get("errors", Array())).is_empty();
    bool fixed_source = bool(clock_settings.get("enabled", false)) && clock_ok;
    player->set("_source_variable_tick", effect.is_valid() && !source_execution.is_empty() &&
                                             !bool(clock_settings.get("enabled", false)) && clock_ok);
    if (fixed_source) {
        Ref<NBNativeSourceClock> clock;
        clock.instantiate();
        clock->configure(clock_settings);
        player->set("_source_clock", clock);
        player->set("_run_step", double(clock_settings["delta"]));
    }
    int64_t emitter_index = 0;
    // NiagaraGpuComputeDispatch uses one process-wide TickCounter. A standalone
    // preview starts at zero, a UE batch replay can supply the preceding stages.
    std::shared_ptr<std::atomic<uint32_t>> preview_dispatch_counter;
    if (bool(player->get("_authoring_preview"))) {
        uint32_t base = 0;
        if (has_signed_authored_instance && bool(selected_profile.get("verified", false))) {
            const int64_t prior = selected_profile.get("prior_gpu_dispatches", 0);
            if (prior >= 0 && prior <= UINT32_MAX) base = uint32_t(prior);
        }
        preview_dispatch_counter = std::make_shared<std::atomic<uint32_t>>(base);
    }
    for (int n = 0; n < plans.size(); ++n) {
        Dictionary plan = Dictionary(plans[n]).duplicate(false);
        if (plan.has("stages") && plan["stages"].get_type() == Variant::DICTIONARY) {
            Dictionary orig_stages = plan["stages"];
            Dictionary own_stages;
            Array stage_keys = orig_stages.keys();
            for (int sk = 0; sk < stage_keys.size(); ++sk) {
                Variant val = orig_stages[stage_keys[sk]];
                own_stages[stage_keys[sk]] =
                    (val.get_type() == Variant::ARRAY) ? Variant(Array(val).duplicate(false)) : val;
            }
            plan["stages"] = own_stages;
        }
        plan.erase("runtime_source_stages");
        if (!bool(plan["runnable"]))
            continue;
        Ref<Resource> source = plan["source"];
        Ref<RandomNumberGenerator> rng;
        rng.instantiate();
        rng->set_seed(int64_t(player->get("seed")) + String(source->get("stable_id")).hash());
        Dictionary state;
        state["plan"] = plan;
        // A volume may have a single CPU-authored proxy mesh. Keep its gas grid on the main GPU.
        // A newly added particle update or different spawn graph restores the normal GPU path.
        if (source->has_meta("host_volume_carrier") && bool(source->get_meta("host_volume_carrier")) &&
            bool(Dictionary(plan.get("grid_stages", Dictionary())).get("gas3d", false))) {
            Dictionary stages = plan["stages"];
            Array spawn = stages.get("ParticleSpawn", Array());
            if (spawn.size() == 1 && Array(stages.get("ParticleUpdate", Array())).is_empty()) {
                Ref<Resource> init = spawn[0];
                if (init.is_valid() && String(init->get("module_name")) == "V2/InitializeParticle") {
                    state["host_volume_carrier"] = true;
                    if (source->has_meta("niagara_grid_dispatch_counts"))
                        state["source_grid_dispatch_counts"] = source->get_meta("niagara_grid_dispatch_counts");
                }
            }
        }
        state["particles"] = Array();
        state["rng"] = rng;
        state["emitted"] = 0;
        state["rate_carry"] = Dictionary();
        Array renderers;
        state["renderers"] = renderers;
        state["light_configurations"] = plan.get("light_configurations", Dictionary());
        state["light_records"] = Array();
        state["lifecycle"] = NBNativeLifecycle::initial();
        Dictionary source_rng = plan.get("source_rng", Dictionary());
        Dictionary source_contracts = source->get("source_rng_contracts");
        Dictionary lineage = source->get("source_lineage");
        String unique_name = lineage.get("native_unique_name", source->get("display_name"));
        String emitter_guid = source_handle(source, source_contracts, lineage);
        if (vm_dispatches.has(emitter_guid) && bool(plan.get("native_vm_requested", false))) {
            state["_comparison_vm_dispatches"] = vm_dispatches[emitter_guid];
            vm_dispatches.erase(emitter_guid);
        }
        const auto &prealloc_slot = preallocated_emitter_seeds[size_t(n)];
        state["reset_sequence_index"] = prealloc_slot.reset_sequence_index;
        const bool use_deterministic_emitter_profile =
            is_transient_deterministic || (system_seed_deterministic && !has_signed_authored_instance);
        if (use_deterministic_emitter_profile) {
            int64_t profile_em_seed =
                (!emitter_guid.is_empty() && profile_guid_seeds.has(emitter_guid))
                    ? int64_t(profile_guid_seeds[emitter_guid])
                    : (profile_em_seeds.has(unique_name)
                           ? int64_t(profile_em_seeds[unique_name])
                           : (profile_em_seeds.has(source->get("display_name"))
                                  ? int64_t(profile_em_seeds[source->get("display_name")])
                                  : (profile_seed_val.get_type() != Variant::NIL ? int64_t(profile_seed_val) : 0)));
            state["source_profile_seed"] = profile_em_seed;
            state["source_profile_mode"] = profile_mode.is_empty() ? String("transient_deterministic") : profile_mode;
            state["source_profile_key"] = profile_key;
        }
        bool needs_instance_seed = bool(source_rng.get("uses_instance_seed", false)) ||
                                   seed_inputs.has("Engine." + unique_name + ".InstanceSeed");
        if (needs_instance_seed) {
            if (use_deterministic_emitter_profile) {
                int64_t prof_inst_seed =
                    (!emitter_guid.is_empty() && profile_guid_inst_seeds.has(emitter_guid))
                        ? int64_t(profile_guid_inst_seeds[emitter_guid])
                        : (profile_em_inst_seeds.has(unique_name)
                               ? int64_t(profile_em_inst_seeds[unique_name])
                               : (profile_em_inst_seeds.has(source->get("display_name"))
                                      ? int64_t(profile_em_inst_seeds[source->get("display_name")])
                                      : int64_t(selected_profile.get(
                                            "instance_seed",
                                            state.get("source_profile_seed", selected_profile.get("seed", 0))))));
                state["source_instance_seed"] = prof_inst_seed;
            } else {
                if (prealloc_slot.invalid_limit || !prealloc_slot.has_seed) {
                    diagnostic("Emitter InstanceSeed requires the exported platform RAND_MAX.", source);
                    player->set("_lifecycle_failed", true);
                    continue;
                }
                String gkey_s = (emitter_guid.is_empty() ? unique_name : emitter_guid) + String("#") +
                                String::num_int64(prealloc_slot.reset_sequence_index);
                auto pit = preallocated_by_guid_seq.find(std::string(gkey_s.utf8().get_data()));
                state["source_instance_seed"] =
                    (pit != preallocated_by_guid_seq.end()) ? pit->second : prealloc_slot.seed;
            }
        }
        if (plan.has("source_rng"))
            player->set("_system_update_on_spawn", source_rng["system_update_on_spawn"]);
        state["variables"] = Dictionary();
        state["variable_cache"] = Dictionary();
        Array assignments = plan.get("emitter_assignments", Array());
        if (!bool(plan.get("native_system", false)))
            for (int slot = 0; slot < assignments.size(); ++slot)
                player->call("_execute_emitter_assignment", assignments[slot], state, 0., 0., "EmitterSpawn");
        state["curve_parameters"] = player->call("_curve_parameter_values", plan);
        if (bool(plan.get("native_vm_requested", false))) {
            Dictionary adapters;
            state["native_vm"] = adapters;
            state["vm_spawn_batches"] = Array();
            Ref<NBNativeVMIDs> ids;
            ids.instantiate();
            state["vm_ids"] = ids;
            TypedArray<String> invalid;
            Dictionary stages = source_rng["vm_stages"];
            Array names = stages.keys();
            Dictionary vm_params = parameters.duplicate(false);
            nbvm::inject_authored_array_di_defaults(source, vm_params);
            for (int slot = 0; slot < names.size(); ++slot) {
                String name = names[slot];
                Dictionary stage = stages[name];
                Variant stage_program = stage["program"];
                if (!profile_programs.is_empty()) {
                    PackedStringArray allowed_usages;
                    String req_usage_id;
                    if (name == "ParticleSpawn") {
                        // Only map ParticleSpawnScriptInterpolated -> ParticleSpawn when emitter uses
                        // interpolated spawn or the source contract explicitly records it.
                        Dictionary src_st = source_contracts.get("ParticleSpawn", Dictionary());
                        String src_usage = String(src_st.get("usage", ""));
                        req_usage_id = String(src_st.get("usage_id", ""));
                        if (src_usage == "ParticleSpawnScriptInterpolated" ||
                            bool(plan.get("interpolated_spawn", false))) {
                            allowed_usages.append("ParticleSpawnScriptInterpolated");
                            if (src_usage.is_empty())
                                allowed_usages.append("ParticleSpawnScript");
                        } else {
                            allowed_usages.append("ParticleSpawnScript");
                        }
                    } else if (name == "ParticleUpdate") {
                        Dictionary src_st = source_contracts.get("ParticleUpdate", Dictionary());
                        req_usage_id = String(src_st.get("usage_id", ""));
                        allowed_usages.append("ParticleUpdateScript");
                    } else if (name.begins_with("EventHandler:")) {
                        Dictionary eh = stage.get("event_handler", Dictionary());
                        Dictionary src_st = source_contracts.get(name, Dictionary());
                        req_usage_id = String(eh.get("usage_id", src_st.get("usage_id", "")));
                        allowed_usages.append("ParticleEventScript");
                    } else {
                        allowed_usages.append(name + "Script");
                    }
                    Variant matched_prog;
                    String match_err;
                    if (!lookup_profile_stage(emitter_guid, allowed_usages, req_usage_id, matched_prog, match_err)) {
                        invalid.append(match_err);
                        player->set("_lifecycle_failed", true);
                        continue;
                    }
                    stage_program = matched_prog;
                }
                Ref<NBNativeVMParticles> adapter;
                adapter.instantiate();
                invalid.append_array(
                    adapter->configure(stage_program, stage["interfaces"], vm_params, stage));
                invalid.append_array(
                    player->call("_bind_native_world", adapter->get_executor(), source->get("display_name")));
                adapters[name] = adapter;
            }
            if (!invalid.is_empty()) {
                for (int slot = 0; slot < invalid.size(); ++slot)
                    diagnostic(invalid[slot], source);
                continue;
            }
            state["vm_previous_parameters"] = player->call("_native_vm_frame", state, 0., 0.);
        }
        if (String(plan["backend"]) == "gpu_compute") {
            Ref<NBNativeGPUBackend> gpu;
            gpu.instantiate();
            gpu->set_preview_dispatch_counter(preview_dispatch_counter);
            Dictionary program = plan["gpu_program"];
            Ref<Resource> library;
            if (effect->has_meta("vulkan_compute_library")) library = effect->get_meta("vulkan_compute_library");
            if (library.is_valid()) {
                program = program.duplicate(false);
                program["effect_library"] = library->get_meta("spirv", Dictionary());
            }
            if (!gpu->configure(program, true)) {
                diagnostic(gpu->get_error_message(), source);
                continue;
            }
            state["gpu"] = gpu;
        }
        // Enable Godot Jolt collision world automatically when a curated Collision module is present
        {
            Dictionary stages = plan.get("stages", Dictionary());
            Array update_ops = stages.get("ParticleUpdate", Array());
            bool has_curated_collision = false;
            for (int u = 0; u < update_ops.size(); ++u) {
                Ref<Resource> op = update_ops[u];
                if (op.is_valid() && bool(op->get("enabled")) && String(op->get("module_name")) == "Collision") {
                    has_curated_collision = true;
                    break;
                }
            }
            if (has_curated_collision) {
                if (state.has("gpu")) {
                    Ref<NBNativeGPUBackend> gpu_ref = state["gpu"];
                    if (gpu_ref.is_valid())
                        gpu_ref->set_depth_collision(true, 0.5f, 0.2f, 0.25f);
                }
                Ref<NBNativeCollisionWorld> world = player->get("_collision_world");
                if (world.is_null()) {
                    world.instantiate();
                    player->set("_collision_world", world);
                    TypedArray<String> cerrs = world->configure(player->get_world_3d(), player->get("collision_settings"));
                    Array init_errs = player->get("_collision_initialization_errors");
                    init_errs.assign(cerrs);
                }
                player->set("_uses_collision", true);
                state["collision_world"] = world;
            }
        }
        // Preview captures filter draw creation after compiling the complete
        // authored plan. Altering renderer enable flags changes bounds history.
        const bool filter_draws = bool(player->get("_authoring_preview")) &&
                                  player->has_meta("_nb_preview_renderers");
        const Array visible_renderers = filter_draws
            ? Array(player->get_meta("_nb_preview_renderers")) : Array();
        Array sources = plan["renderers"];
        for (int slot = 0; slot < sources.size(); ++slot) {
            Ref<Resource> renderer = sources[slot];
            if (filter_draws && !visible_renderers.has(renderer)) {
                // A compiled volume carrier holds the exact authored resource.
                // An ID alone cannot distinguish slots in duplicated emitters.
                if (!renderer->has_meta("_nb_authored_renderer"))
                    continue;
                Ref<Resource> authored = renderer->get_meta("_nb_authored_renderer");
                if (authored.is_null() || !visible_renderers.has(authored))
                    continue;
            }
            String kind = renderer->get("renderer_type");
            if (kind == "LightRenderer")
                continue;
            Array entries = Array::make(Dictionary());
            if (kind == "MeshRenderer")
                entries = Dictionary(Dictionary(plan["mesh_bindings"])[renderer])["entries"];
            for (int entry = 0; entry < entries.size(); ++entry) {
                Dictionary created =
                    player->call("_create_renderer", renderer, emitter_index, entries[entry],
                                 compiler->call("renderer_dynamic_parameter_mask", plan, renderer));
                created["sprite_modes"] =
                    Dictionary(plan.get("sprite_modes", Dictionary())).get(renderer, Dictionary());
                if (plan.has("renderer_curve_inputs"))
                    created["curve_inputs"] = plan["renderer_curve_inputs"];
                renderers.append(created);
            }
        }
        emitters.append(state);
        if (!fixed_source) {
            player->call("_schedule_spawn", state, 0., true);
            if (state.has("gpu"))
                player->call("_run_gpu", state, 0., 0.);
        }
        ++emitter_index;
    }
    // The batch executor can also distribute one saved CPU system's emitter VM work.
    bool all_native_vm = revision.is_valid() && !emitters.is_empty();
    for (int index = 0; all_native_vm && index < emitters.size(); ++index) {
        Dictionary em_st = emitters[index];
        Dictionary em_pl = em_st.get("plan", Dictionary());
        all_native_vm = em_st.has("native_vm") && !em_pl.has("spawn_slot_overrides") &&
                        !em_pl.has("extra_spawn_ops") && !bool(em_pl.get("vm_authored_spawn", false)) &&
                        !bool(em_pl.get("vm_authored_update", false));
    }
    if (!vm_dispatches.is_empty()) {
        diagnostic("CPU comparison receipt references an unavailable VM emitter.");
        player->set("_lifecycle_failed", true);
    }
    NBPlayerStateStore::get(player).single_vm_batch_eligible = all_native_vm;
    TypedArray<String> volume_errors = bind_grid_volumes(emitters, parameters);
    for (int i = 0; i < volume_errors.size(); ++i) diagnostic(volume_errors[i]);
    player->set("_simulation_started", !fixed_source);
    if (!native_system.is_empty()) {
        Ref<NBNativeVMSystem> system;
        system.instantiate();
        player->set("_native_system", system);
        TypedArray<String> errors = system->configure(native_system, parameters);
        if (errors.is_empty()) {
            Array stages = system->get_stages().values();
            for (int slot = 0; slot < stages.size(); ++slot)
                errors.append_array(
                    player->call("_bind_native_world", Dictionary(stages[slot])["executor"], "System"));
        }
        if (errors.is_empty())
            player->call("_run_native_system", "SystemSpawn", 0.);
        else {
            player->set("_lifecycle_failed", true);
            for (int n = 0; n < errors.size(); ++n)
                diagnostic(errors[n]);
        }
    }
    if (player->has_meta("_nb_clock_trace"))
        player->remove_meta("_nb_clock_trace");
    player->set_meta("_nb_authored_seed_sequence", authored_seed_sequence);
    player->call("_prepare_native_bounds");
    player->call("_sync_renderers");
}
} // namespace godot
