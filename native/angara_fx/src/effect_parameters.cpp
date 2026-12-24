#include "effect_controller.h"
#include "effect_revision.h"
#include "user_parameters.h"
#include "curve_evaluator.h"
#include "gpu_backend.h"
#include "spawn_scheduler.h"
#include "particle_view.h"
#include "runtime_control.h"
#include "value_evaluator.h"
#include "vm_program.h"
#include "vm_datasets.h"
#include <godot_cpp/classes/random_number_generator.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
namespace godot {
namespace {
void inject_runtime_di_overrides(Node *player, Dictionary &values) {
    if (!player)
        return;
    Variant skel = player->get("skeleton_override");
    if (skel.get_type() == Variant::OBJECT && Object::cast_to<Object>(skel) != nullptr)
        values["__angara_skeleton_override"] = skel;
    Variant spl = player->get("spline_override");
    if (spl.get_type() == Variant::OBJECT && Object::cast_to<Object>(spl) != nullptr)
        values["__angara_spline_override"] = spl;
    Variant hf = player->get("heightfield_texture");
    if (hf.get_type() == Variant::OBJECT && Object::cast_to<Object>(hf) != nullptr)
        values["__angara_heightfield_texture"] = hf;
}
double spawn_f32(double v) {
    return double(float(v));
}
bool eval_spawn_override(Node *player, Dictionary emitter, const Variant &op_var, double lifecycle_delta,
                         double delta, int &out_count, double &out_start_dt, double &out_interval,
                         int &out_group, String &out_err) {
    out_count = 0;
    out_start_dt = 0.0;
    out_interval = 0.0;
    out_group = 0;
    if (op_var.get_type() != Variant::OBJECT)
        return true;
    Ref<Resource> op = op_var;
    if (op.is_null() || !bool(op->get("enabled")))
        return true;
    Dictionary state = emitter.get("lifecycle", Dictionary());
    double age = double(state.get("LoopedAge", emitter.get("source_looped_age", 0.0)));
    double sim_time = double(player->get("simulation_time"));
    String name = op->get("module_name");
    Array inputs = op->get("inputs");
    auto get_in = [&](const String &key, const Variant &fb) -> Variant {
        return NBNativeDocument::input_value(inputs, key, fb);
    };
    Dictionary ctx = player->call("_emitter_context", emitter, lifecycle_delta, sim_time + delta);
    auto eval_scalar = [&](const Variant &raw, double fb) -> double {
        Variant r = (raw.get_type() == Variant::DICTIONARY) ? NBNativeValues::evaluate(raw, ctx) : raw;
        if ((r.get_type() == Variant::FLOAT || r.get_type() == Variant::INT) && std::isfinite(double(r)))
            return double(r);
        return fb;
    };
    auto check_spawn_gates = [&]() -> bool {
        if (bool(get_in("UseLoopCountLimit", false))) {
            int64_t limit = int64_t(std::floor(eval_scalar(get_in("LoopCountLimit", 1), 1.0)));
            int64_t loops = int64_t(state.get("LoopCount", 0));
            if (limit <= 0 || loops >= limit)
                return false;
        }
        if (bool(get_in("UseSpawnProbability", false))) {
            double prob = eval_scalar(get_in("SpawnProbability", 1.0), 1.0);
            if (prob <= 0.0)
                return false;
            if (prob < 1.0) {
                Ref<RandomNumberGenerator> rng = emitter.get("rng", Variant());
                double draw = rng.is_valid() ? double(rng->randf()) : 0.0;
                if (draw >= prob)
                    return false;
            }
        }
        return true;
    };
    if (name == "SpawnRate") {
        if (age < 0.0)
            return true;
        if (!check_spawn_gates())
            return true;
        Variant resolved = NBNativeValues::evaluate(get_in("SpawnRate", 0.0), ctx);
        if ((resolved.get_type() != Variant::FLOAT && resolved.get_type() != Variant::INT) ||
            !std::isfinite(double(resolved))) {
            out_err = "SpawnRate override requires a finite scalar.";
            return false;
        }
        double rate = spawn_f32(double(resolved));
        Dictionary carry = emitter.get("rate_carry", Dictionary());
        String id = op->get("stable_id");
        if (rate <= 0.0) {
            carry[id] = 0.0;
            emitter["rate_carry"] = carry;
            return true;
        }
        double previous = double(carry.get(id, 0.0));
        double total = spawn_f32(spawn_f32(rate * lifecycle_delta) + previous);
        if (!std::isfinite(total) || total >= double(INT32_MAX)) {
            out_err = "SpawnRate override exceeds the supported integer population range.";
            return false;
        }
        out_interval = spawn_f32(1.0 / rate);
        out_start_dt = spawn_f32(out_interval * spawn_f32(1.0 - previous));
        int64_t count = int64_t(std::floor(total));
        carry[id] = spawn_f32(total - double(count));
        emitter["rate_carry"] = carry;
        out_count = int(std::max<int64_t>(0, count));
    } else if (name == "SpawnBurst_Instantaneous@1.0") {
        if (!check_spawn_gates())
            return true;
        double spawn_t = spawn_f32(eval_scalar(get_in("SpawnTime", 0.0), 0.0));
        out_start_dt = spawn_f32(spawn_t - spawn_f32(age - lifecycle_delta));
        if (out_start_dt >= 0.0 && spawn_f32(spawn_t - age) < 0.0)
            out_count = int(std::max<int64_t>(0, int64_t(std::floor(eval_scalar(get_in("SpawnCount", 0), 0.0)))));
    } else if (name == "SpawnBurst_Instantaneous") {
        if (!check_spawn_gates())
            return true;
        double spawn_t = spawn_f32(eval_scalar(get_in("SpawnTime", 0.0), 0.0));
        out_start_dt = spawn_f32(spawn_t - spawn_f32(age - lifecycle_delta));
        if (out_start_dt >= 0.0 && spawn_f32(spawn_t - age) < 0.0)
            out_count = int(std::max<int64_t>(0, int64_t(std::floor(eval_scalar(get_in("SpawnCount", 1), 0.0)))));
    } else if (name == "SpawnPerUnit") {
        if (age < 0.0)
            return true;
        double dist_cm = double(emitter.get("_step_distance_cm", 0.0));
        double tol = std::max(0.0, eval_scalar(get_in("MovementTolerance", 0.1), 0.1));
        if (dist_cm <= tol)
            return true;
        double per_unit = std::max(0.0, eval_scalar(get_in("SpawnPerUnit", 1.0), 1.0));
        double spacing = std::max(1e-4, eval_scalar(get_in("SpawnSpacing", 10.0), 10.0));
        int64_t max_frame = std::max<int64_t>(1, int64_t(eval_scalar(get_in("MaxFrameSpawnCount", 500), 500.0)));
        Dictionary carry = emitter.get("rate_carry", Dictionary());
        String id = op->get("stable_id");
        double previous = double(carry.get(id, 0.0));
        double total = previous + (dist_cm / spacing) * per_unit;
        if (!std::isfinite(total) || total <= 0.0)
            return true;
        int64_t count = std::min<int64_t>(max_frame, int64_t(std::floor(total)));
        carry[id] = total - double(std::floor(total));
        emitter["rate_carry"] = carry;
        out_count = int(std::max<int64_t>(0, count));
        if (out_count > 0) {
            out_interval = spawn_f32(lifecycle_delta / double(out_count));
            out_start_dt = spawn_f32(out_interval * 0.5);
        }
    }
    Variant group_v = NBNativeValues::evaluate(get_in("SpawnGroup", 0), ctx);
    if ((group_v.get_type() != Variant::FLOAT && group_v.get_type() != Variant::INT) ||
        !std::isfinite(double(group_v)) || double(group_v) != std::floor(double(group_v))) {
        out_err = "SpawnGroup override must resolve to an integer.";
        return false;
    }
    out_group = int(int64_t(group_v));
    return true;
}
} // namespace
Dictionary NBNativeEffectRevision::parameters(Node *player, const Ref<Script> &compiler) {
    Ref<Resource> effect = player->get("effect");
    Dictionary overrides = player->get("user_parameters");
    Ref<NBNativeEffectRevision> revision = player->get("_saved_revision");
    if (revision.is_null()) {
        Dictionary direct = compiler->call("effective_parameters", effect, overrides);
        inject_runtime_di_overrides(player, direct);
        return direct;
    }
    if (!revision->parameter_defaults) {
        revision->parameter_defaults = Dictionary(compiler->call("effective_parameters", effect, Dictionary()));
        Array declarations = effect->get("user_parameters");
        for (int64_t i = 0; i < declarations.size(); ++i) {
            Ref<Resource> declaration = declarations[i];
            String name = declaration->get("input_name");
            if (!name.begins_with("User."))
                name = "User." + name;
            Array types = revision->parameter_types.get(name, Array());
            types.append(declaration->get("target_type"));
            revision->parameter_types[name] = types;
        }
    }
    Dictionary values = revision->parameter_defaults->duplicate();
    Array keys = overrides.keys();
    Array default_keys = values.keys();
    for (int64_t i = 0; i < keys.size(); ++i) {
        const Variant &key = keys[i];
        Variant value = overrides[key];
        Variant type_entry;
        if (key.get_type() == Variant::STRING &&
            NBNativeUserParameters::lookup_user_parameter(revision->parameter_types, String(key), type_entry) &&
            type_entry.get_type() == Variant::ARRAY) {
            Array types = type_entry;
            for (int64_t j = 0; j < types.size(); ++j)
                value = NBNativeCurves::prepare(value, types[j]);
        }
        values[key] = value;
        if (key.get_type() == Variant::STRING) {
            String sk = key;
            if (sk.begins_with("User.")) {
                for (int64_t d = 0; d < default_keys.size(); ++d) {
                    if (default_keys[d].get_type() != Variant::STRING)
                        continue;
                    String dk = default_keys[d];
                    if (dk != sk && dk.begins_with("User.") && dk.nocasecmp_to(sk) == 0)
                        values[dk] = value;
                }
            }
        }
    }
    inject_runtime_di_overrides(player, values);
    return values;
}
void NBNativeEffectController::collect_curve_parameters(Node *player, const Variant &value,
                                                        Dictionary result) {
    if (value.get_type() != Variant::DICTIONARY)
        return;
    Dictionary expression = value;
    String kind = expression.get("kind", "");
    if (kind == "reference") {
        String name = UtilityFunctions::str(expression.get("name", ""));
        Variant resolved = Dictionary(player->get("_instance_parameters")).get(name, Variant());
        if (resolved.get_type() != Variant::DICTIONARY)
            return;
        String type = Dictionary(resolved).get("kind", "");
        if (type == "curve_di" || type == "color_curve_di" || type == "vector2_curve_di" ||
            type == "vector3_curve_di")
            result[name] = resolved.hash();
    } else if (kind == "call") {
        Array arguments = expression.get("arguments", Array());
        for (int n = 0; n < arguments.size(); ++n)
            collect_curve_parameters(player, Dictionary(arguments[n]).get("value", Variant()), result);
    }
}
namespace {
void collect_stage_reference_names(const Variant &value, Dictionary &seen, Array &names) {
    if (value.get_type() != Variant::DICTIONARY)
        return;
    Dictionary expression = value;
    String kind = expression.get("kind", "");
    if (kind == "reference") {
        String name = UtilityFunctions::str(expression.get("name", ""));
        if (!name.is_empty() && !seen.has(name)) {
            seen[name] = true;
            names.append(name);
        }
    } else if (kind == "call") {
        Array arguments = expression.get("arguments", Array());
        for (int n = 0; n < arguments.size(); ++n)
            collect_stage_reference_names(Dictionary(arguments[n]).get("value", Variant()), seen, names);
    }
}
} // namespace
Dictionary NBNativeEffectController::curve_parameters(Node *player, const Dictionary &plan) {
    Dictionary result, parameters = player->get("_instance_parameters");
    if (bool(plan.get("native_vm_requested", false))) {
        constexpr const char *keys = "_saved_curve_parameter_names";
        if (plan.has(keys)) {
            Array names = plan[keys];
            for (int64_t i = 0; i < names.size(); ++i)
                result[names[i]] = parameters.get(names[i], Variant()).hash();
            return result;
        }
        Ref<Resource> source = plan["source"];
        Dictionary contracts = source->get("source_rng_contracts");
        for (const char *name : {"ParticleSpawn", "ParticleUpdate"}) {
            Dictionary contract = contracts.get(name, Dictionary());
            Array functions =
                Dictionary(contract.get("vm_program", Dictionary())).get("external_functions", Array());
            Array interfaces = contract.get("cached_default_data_interfaces", Array());
            for (int n = 0; n < functions.size(); ++n) {
                Dictionary function = functions[n];
                Variant owner = function.get("owner_name", Variant());
                for (int slot = 0; slot < interfaces.size(); ++slot) {
                    Dictionary interface = interfaces[slot];
                    Variant equal;
                    bool valid = false;
                    Variant::evaluate(Variant::OP_EQUAL, owner, interface.get("name", Variant()), equal,
                                      valid);
                    bool match = valid && bool(equal);
                    Variant::evaluate(Variant::OP_EQUAL, owner, interface.get("compile_name", Variant()),
                                      equal, valid);
                    if (!match && !(valid && bool(equal)))
                        continue;
                    TypedArray<String> names =
                        NBNativeVMExecutor::curve_parameter_names(interface, UtilityFunctions::str(owner));
                    for (int index = 0; index < names.size(); ++index) {
                        String parameter = names[index];
                        result[parameter] = parameters.get(parameter, Variant()).hash();
                    }
                }
            }
        }
        if (player->get("_saved_revision").get_validated_object()) {
            Dictionary stored_plan = plan;
            stored_plan[keys] = result.keys();
        }
        return result;
    }
    constexpr const char *stage_refs_key = "_saved_stage_reference_names";
    if (plan.has(stage_refs_key)) {
        Array names = plan[stage_refs_key];
        for (int64_t i = 0; i < names.size(); ++i) {
            const Variant &name = names[i];
            Variant resolved = parameters.get(name, Variant());
            if (resolved.get_type() != Variant::DICTIONARY)
                continue;
            String type = Dictionary(resolved).get("kind", "");
            if (type == "curve_di" || type == "color_curve_di" || type == "vector2_curve_di" ||
                type == "vector3_curve_di")
                result[name] = resolved.hash();
        }
        return result;
    }
    if (player->get("_saved_revision").get_validated_object()) {
        Dictionary seen;
        Array names;
        Array stages = Dictionary(plan["stages"]).values();
        for (int n = 0; n < stages.size(); ++n) {
            Array operations = stages[n];
            for (int slot = 0; slot < operations.size(); ++slot) {
                Ref<Resource> operation = operations[slot];
                if (!bool(operation->get("enabled")))
                    continue;
                Array inputs = operation->get("inputs");
                for (int index = 0; index < inputs.size(); ++index) {
                    Ref<Resource> input = inputs[index];
                    collect_stage_reference_names(input->get("value"), seen, names);
                }
            }
        }
        Dictionary stored_plan = plan;
        stored_plan[stage_refs_key] = names;
        for (int64_t i = 0; i < names.size(); ++i) {
            const Variant &name = names[i];
            Variant resolved = parameters.get(name, Variant());
            if (resolved.get_type() != Variant::DICTIONARY)
                continue;
            String type = Dictionary(resolved).get("kind", "");
            if (type == "curve_di" || type == "color_curve_di" || type == "vector2_curve_di" ||
                type == "vector3_curve_di")
                result[name] = resolved.hash();
        }
        return result;
    }
    Array stages = Dictionary(plan["stages"]).values();
    for (int n = 0; n < stages.size(); ++n) {
        Array operations = stages[n];
        for (int slot = 0; slot < operations.size(); ++slot) {
            Ref<Resource> operation = operations[slot];
            if (!bool(operation->get("enabled")))
                continue;
            Array inputs = operation->get("inputs");
            for (int index = 0; index < inputs.size(); ++index) {
                Ref<Resource> input = inputs[index];
                collect_curve_parameters(player, input->get("value"), result);
            }
        }
    }
    return result;
}
void NBNativeEffectController::refresh_curves(Node *player, const Ref<Script> &gpu_program) {
    auto *rev = NBNativeEffectRevision::current_revision;
    const int64_t up_hash = rev ? Dictionary(player->get("user_parameters")).hash() : 0;
    if (rev && rev->has_curves_clean && rev->curves_clean_hash == up_hash)
        return;
    Array emitters = player->get("_emitters"), diagnostics = player->get("diagnostics");
    Dictionary parameters = player->get("_instance_parameters");
    const bool stock_curve_fn = NBNativeParticleView::stock_player_method(player, "_curve_parameter_values");
    for (int n = 0; n < emitters.size(); ++n) {
        Dictionary emitter = emitters[n], plan = emitter["plan"];
        if (stock_curve_fn) {
            if (bool(plan.get("native_vm_requested", false)) && plan.has("_saved_curve_parameter_names") &&
                Array(plan["_saved_curve_parameter_names"]).is_empty() &&
                Dictionary(emitter.get("curve_parameters", Dictionary())).is_empty())
                continue;
        }
        Dictionary values = stock_curve_fn ? curve_parameters(player, plan)
                                           : Dictionary(player->call("_curve_parameter_values", plan));
        if (values == Dictionary(emitter.get("curve_parameters", Dictionary())))
            continue;
        emitter["curve_parameters"] = values;
        TypedArray<String> errors;
        Array names = values.keys();
        for (int slot = 0; slot < names.size(); ++slot) {
            String name = names[slot];
            Variant value = parameters.get(name, Variant());
            if (value.get_type() != Variant::DICTIONARY)
                continue;
            Array reasons = Dictionary(value).get("errors", Array());
            for (int index = 0; index < reasons.size(); ++index)
                errors.append(name + ": " + String(reasons[index]));
        }
        if (emitter.has("native_vm")) {
            Array adapters = Dictionary(emitter["native_vm"]).values();
            for (int slot = 0; slot < adapters.size(); ++slot) {
                Ref<RefCounted> adapter = adapters[slot], executor = adapter->get("executor");
                Array reasons = executor->call("update_user_curves", parameters);
                for (int index = 0; index < reasons.size(); ++index)
                    if (!errors.has(reasons[index]))
                        errors.append(reasons[index]);
            }
        }
        if (emitter.has("gpu") && errors.is_empty()) {
            Dictionary program = gpu_program->call("build", plan, parameters);
            errors.append_array(program["errors"]);
            if (program["cache_slots"] != Dictionary(plan["gpu_program"])["cache_slots"])
                errors.append("Live curve edit changed GPU random-cache layout; restart is required.");
            if (errors.is_empty()) {
                Ref<NBNativeGPUBackend> replacement;
                replacement.instantiate();
                if (replacement->initialize(program)) {
                    Ref<RefCounted> previous = emitter["gpu"];
                    previous->call("dispose");
                    emitter["gpu"] = replacement;
                    plan["gpu_program"] = program;
                } else {
                    errors.append(replacement->get_error_message());
                    replacement->dispose();
                }
            }
        }
        emitter["curve_parameters_invalid"] = !errors.is_empty();
        Ref<Resource> source = plan["source"];
        for (int slot = 0; slot < errors.size(); ++slot) {
            Dictionary row;
            row["severity"] = "error";
            row["emitter"] = source->get("display_name");
            row["message"] = "Live curve update blocked: " + String(errors[slot]);
            diagnostics.append(row);
        }
    }
    if (rev && stock_curve_fn) {
        rev->curves_clean_hash = up_hash;
        rev->has_curves_clean = true;
    }
}
namespace {
void capacity_warning(Node *player, Dictionary emitter, const String &message) {
    if (bool(player->get("_capacity_reported")))
        return;
    Ref<Resource> source = Dictionary(emitter["plan"])["source"];
    Dictionary row;
    row["severity"] = "warning";
    row["message"] = message;
    row["emitter"] = source->get("display_name");
    Array diagnostics = player->get("diagnostics");
    if (player->has_method("_stamp_player_diagnostic_id"))
        row = player->call("_stamp_player_diagnostic_id", row);
    diagnostics.append(row);
    player->set("_capacity_reported", true);
}
} // namespace
void NBNativeEffectController::schedule_spawn(Node *player, Dictionary emitter, double delta,
                                              bool include_initial) {
    Dictionary plan = emitter["plan"];
    Transform3D step_start = player->get("_step_source_start");
    Transform3D step_end = player->get("_step_source_end");
    emitter["_step_distance_cm"] = double(step_start.origin.distance_to(step_end.origin)) * 100.0;
    if (plan.has("lifecycle")) {
        if (!include_initial) {
            if (NBNativeParticleView::stock_player_method(player, "_schedule_source_spawn"))
                schedule_source(player, emitter, delta);
            else
                player->call("_schedule_source_spawn", emitter, delta);
        }
        return;
    }
    Dictionary scheduled = NBNativeSpawnScheduler::legacy(
        emitter, player->get("simulation_time"), delta, NBNativeParticleView::emitter_capacity(plan, player->get("max_particles_per_emitter")),
        include_initial, Callable(player, "_emitter_context"),
        Callable(player, "_execute_emitter_assignment"));
    Array diagnostics = player->get("diagnostics");
    diagnostics.append_array(scheduled["diagnostics"]);
    if (bool(scheduled["capacity_reached"]))
        capacity_warning(player, emitter, "Particle capacity reached; additional births are dropped.");
    NBNativeSpawnScheduler::append_legacy(emitter, scheduled["births"], delta, player->call("_context_frame"),
                                          player->call("_particle_schema"), player->get("_step_source_start"),
                                          player->get("_step_source_end"));
}
void NBNativeEffectController::schedule_source_stock(Node *player, Dictionary emitter, double delta,
                                                     double step_distance_cm, double lifecycle_delta,
                                                     NBNativeVMSystem *native_sys, NBNativeVMDataset *sys_layout,
                                                     const NBRawPodColumns *sys_raw, int64_t system_exec,
                                                     int64_t max_particles, int emitter_index) {
    auto *rev = NBNativeEffectRevision::current_revision;
    NBNativeEffectRevision::CachedLCWords *lc_cache =
        (rev && emitter_index >= 0 && size_t(emitter_index) < rev->cached_emitter_lc_words.size())
            ? &rev->cached_emitter_lc_words[size_t(emitter_index)]
            : nullptr;
    if (!lc_cache || lc_cache->last_step_dist_cm != step_distance_cm) {
        emitter["_step_distance_cm"] = step_distance_cm;
        if (lc_cache)
            lc_cache->last_step_dist_cm = step_distance_cm;
    }
    Dictionary em_plan = emitter.get("plan", Dictionary());
    if (em_plan.has("spawn_slot_overrides") || em_plan.has("extra_spawn_ops") ||
        bool(em_plan.get("vm_authored_spawn", false))) {
        schedule_source(player, emitter, delta);
        return;
    }
    const bool has_nvm = (lc_cache && lc_cache->sched_ready) ? lc_cache->has_native_vm : emitter.has("native_vm");
    const bool pure_hot_pod =
        lc_cache && lc_cache->sched_ready && lc_cache->fast_spawn_ok && lc_cache->hot_ready &&
        lc_cache->pod_meta_ready && lc_cache->has_native_vm && !lc_cache->hot_has_gpu;
    if (pure_hot_pod) {
        lc_cache->hot_pod_spawns.clear();
        if (!lc_cache->hot_spawn_batches.is_empty())
            lc_cache->hot_spawn_batches.clear();
    } else if (has_nvm) {
        Array batches = emitter["vm_spawn_batches"];
        if (!batches.is_empty())
            batches.clear();
    }
    if (lifecycle_delta < 0.)
        return;
    if (native_sys && sys_layout && sys_raw && has_nvm) {
        const int64_t emitter_exec =
            (lc_cache && lc_cache->valid && lc_cache->has_word[6])
                ? int64_t(int32_t(lc_cache->words[6]))
                : int64_t(Dictionary(emitter.get("lifecycle", Dictionary())).get("ExecutionState", 0));
        if (emitter_exec != 0 || system_exec != 0)
            return;
        if (lc_cache && lc_cache->sched_ready && lc_cache->fast_spawn_ok) {
            if (lc_cache->cached_max_particles != max_particles) {
                lc_cache->cached_em_capacity = NBNativeParticleView::emitter_capacity(emitter["plan"], max_particles);
                lc_cache->cached_max_particles = max_particles;
            }
            const int64_t maximum = lc_cache->cached_em_capacity;
            int64_t pending_fast_births = 0;
            bool capacity_reached = false;
            TypedArray<String> errs;
            const auto &slots = lc_cache->spawn_slots;
            const int64_t cur_particles =
                lc_cache->hot_particle_count_valid ? lc_cache->hot_particle_count
                                                   : NBNativeParticleView::particle_count(emitter);
            Ref<RandomNumberGenerator> stream =
                lc_cache->hot_rng.is_valid() ? Ref<RandomNumberGenerator>(lc_cache->hot_rng)
                                             : Ref<RandomNumberGenerator>(emitter.get("rng", Variant()));
            if (stream.is_valid() && lc_cache->hot_rng.is_null())
                lc_cache->hot_rng = stream;
            for (size_t n = 0; n < slots.size(); ++n) {
                int count = 0, group = 0;
                double start_dt = 0., interval = 0.;
                String err;
                if (!sys_layout->read_spawn_event_raw(*sys_raw, slots[n], count, start_dt, interval, group, err)) {
                    errs.append(err);
                    break;
                }
                if (count <= 0)
                    continue;
                int64_t available = std::max(int64_t(0), maximum - cur_particles - pending_fast_births);
                int64_t created_count = std::min<int64_t>(count, available);
                if (count > available)
                    capacity_reached = true;
                if (created_count > 0) {
                    if (created_count > 1000000) {
                        errs.append("Invalid native spawn template count.");
                        break;
                    }
                    if (stream.is_null()) {
                        errs.append("Native spawn templates require the emitter RNG.");
                        break;
                    }
                    for (int64_t i = 0; i < created_count; ++i)
                        stream->randi();
                    if (pure_hot_pod) {
                        if (!lc_cache->hot_emitted_valid) {
                            lc_cache->hot_emitted = int64_t(emitter.get("emitted", 0));
                            lc_cache->hot_emitted_valid = true;
                        }
                        const int64_t first = lc_cache->hot_emitted;
                        lc_cache->hot_emitted = first + created_count;
                        pending_fast_births += created_count;
                        lc_cache->hot_pod_spawns.push_back(
                            {int(created_count), first, int64_t(group), interval, start_dt});
                    } else {
                        if (!emitter.has("_fast_spawn_meta")) {
                            Dictionary adapters = emitter["native_vm"];
                            Ref<NBNativeVMParticles> fsa = adapters.get("ParticleSpawn", Variant());
                            emitter["_fast_spawn_meta"] = NBNativeVMParticles::build_fast_spawn_meta(emitter, fsa);
                        }
                        int64_t first = int64_t(emitter.get("emitted", 0));
                        Dictionary batch;
                        batch["total"] = first;
                        batch["interval"] = interval;
                        batch["start_dt"] = start_dt;
                        batch["group"] = group;
                        batch["fast_count"] = created_count;
                        emitter["emitted"] = first + created_count;
                        lc_cache->hot_emitted = first + created_count;
                        lc_cache->hot_emitted_valid = true;
                        pending_fast_births += created_count;
                        Array batches = emitter["vm_spawn_batches"];
                        batches.append(batch);
                    }
                }
            }
            if (!errs.is_empty()) {
                player->call("_native_vm_failure", emitter, errs);
                return;
            }
            if (capacity_reached)
                capacity_warning(player, emitter,
                                 "Particle capacity limits source SpawnInfo count; source population is truncated.");
            return;
        }
        if (!emitter.has("_compiled_spawn_attrs")) {
            Ref<Resource> source = Dictionary(emitter["plan"])["source"];
            emitter["_compiled_spawn_attrs"] =
                Dictionary(source->get("source_lineage"))["compiled_spawn_attributes"];
        }
        Array spawn_attrs = emitter["_compiled_spawn_attrs"];
        PackedInt32Array spawn_slots = emitter.get("_compiled_spawn_slots", PackedInt32Array());
        if (spawn_slots.size() != spawn_attrs.size()) {
            spawn_slots.resize(spawn_attrs.size());
            int32_t *sp = spawn_slots.ptrw();
            for (int n = 0; n < spawn_attrs.size(); ++n)
                sp[n] = spawn_attrs[n].get_type() == Variant::STRING
                            ? sys_layout->find_slot(String(spawn_attrs[n]))
                            : -1;
            emitter["_compiled_spawn_slots"] = spawn_slots;
        }
        Dictionary adapters = emitter["native_vm"];
        Ref<NBNativeVMParticles> fast_spawn_adapter = adapters.get("ParticleSpawn", Variant());
        const bool fast_sp_ok = fast_spawn_adapter.is_valid() && !fast_spawn_adapter->get_capture_execution() &&
                                !fast_spawn_adapter->has_dataset0_inputs();
        if (lc_cache) {
            lc_cache->has_native_vm = true;
            lc_cache->fast_spawn_ok = fast_sp_ok;
            lc_cache->spawn_slots.assign(spawn_slots.ptr(), spawn_slots.ptr() + spawn_slots.size());
            lc_cache->cached_em_capacity = NBNativeParticleView::emitter_capacity(emitter["plan"], max_particles);
            lc_cache->cached_max_particles = max_particles;
            lc_cache->sched_ready = true;
        }
        if (fast_sp_ok) {
            const int32_t *sp = spawn_slots.ptr();
            const int64_t maximum = NBNativeParticleView::emitter_capacity(emitter["plan"], max_particles);
            int64_t pending_fast_births = 0;
            bool capacity_reached = false;
            TypedArray<String> errs;
            for (int n = 0; n < spawn_slots.size(); ++n) {
                int count = 0, group = 0;
                double start_dt = 0., interval = 0.;
                String err;
                if (!sys_layout->read_spawn_event_raw(*sys_raw, sp[n], count, start_dt, interval, group, err)) {
                    errs.append(err);
                    break;
                }
                if (count <= 0)
                    continue;
                int64_t available = std::max(
                    int64_t(0), maximum - NBNativeParticleView::particle_count(emitter) - pending_fast_births);
                int64_t created_count = std::min<int64_t>(count, available);
                if (count > available)
                    capacity_reached = true;
                if (created_count > 0) {
                    if (created_count > 1000000) {
                        errs.append("Invalid native spawn template count.");
                        break;
                    }
                    Ref<RandomNumberGenerator> stream = emitter.get("rng", Variant());
                    if (stream.is_null()) {
                        errs.append("Native spawn templates require the emitter RNG.");
                        break;
                    }
                    for (int64_t i = 0; i < created_count; ++i)
                        stream->randi();
                    if (!emitter.has("_fast_spawn_meta"))
                        emitter["_fast_spawn_meta"] =
                            NBNativeVMParticles::build_fast_spawn_meta(emitter, fast_spawn_adapter);
                    int64_t first = int64_t(emitter.get("emitted", 0));
                    Dictionary batch;
                    batch["total"] = first;
                    batch["interval"] = interval;
                    batch["start_dt"] = start_dt;
                    batch["group"] = group;
                    batch["fast_count"] = created_count;
                    emitter["emitted"] = first + created_count;
                    pending_fast_births += created_count;
                    Array batches = emitter["vm_spawn_batches"];
                    batches.append(batch);
                }
            }
            if (!errs.is_empty()) {
                player->call("_native_vm_failure", emitter, errs);
                return;
            }
            if (capacity_reached)
                capacity_warning(player, emitter,
                                 "Particle capacity limits source SpawnInfo count; source population is truncated.");
            return;
        }
    }
    schedule_source(player, emitter, delta);
}
void NBNativeEffectController::schedule_source(Node *player, Dictionary emitter, double delta) {
    if (emitter.has("native_vm")) {
        Array batches = emitter["vm_spawn_batches"];
        if (!batches.is_empty())
            batches.clear();
    }
    if (double(player->get("_lifecycle_delta")) < 0.)
        return;
    Ref<RefCounted> system = player->get("_native_system");
    if (system.is_valid()) {
        // In Unreal Niagara (FNiagaraEmitterInstanceImpl::Tick), emitters only spawn new
        // particles while both the emitter and system ExecutionState are Active (0).
        // Inactive (1) / InactiveClear (2) / Complete (3) / Disabled (4) suppress new births
        // even if the EmitterUpdate script wrote a SpawnInfo struct on the boundary tick.
        int64_t emitter_exec = int64_t(Dictionary(emitter.get("lifecycle", Dictionary())).get("ExecutionState", 0));
        int64_t system_exec = int64_t(Dictionary(player->get("_system_state")).get("ExecutionState", 0));
        if (emitter_exec != 0 || system_exec != 0)
            return;
        if (!emitter.has("_compiled_spawn_attrs")) {
            Ref<Resource> source = Dictionary(emitter["plan"])["source"];
            Dictionary lineage = source->get("source_lineage");
            emitter["_compiled_spawn_attrs"] = lineage.get("compiled_spawn_attributes", Array());
            emitter["_compiled_spawn_order_available"] = bool(lineage.get("compiled_spawn_order_available", false));
        }
        Array spawn_attrs = emitter["_compiled_spawn_attrs"];
        Dictionary em_plan_check = emitter["plan"];
        bool has_authored_fallback =
            spawn_attrs.is_empty() && !bool(emitter.get("_compiled_spawn_order_available", false)) &&
            Dictionary(em_plan_check.get("spawn_slot_overrides", Dictionary())).is_empty() &&
            Array(em_plan_check.get("extra_spawn_ops", Array())).is_empty();
        if (!has_authored_fallback) {
        if (auto *native_sys = Object::cast_to<NBNativeVMSystem>(system.ptr())) {
            Dictionary em_plan = emitter["plan"];
            Dictionary slot_overrides = em_plan.get("spawn_slot_overrides", Dictionary());
            Array extra_ops = em_plan.get("extra_spawn_ops", Array());
            const bool vm_authored_spawn = bool(em_plan.get("vm_authored_spawn", false));
            const double lifecycle_delta = double(player->get("_lifecycle_delta"));
            Ref<NBNativeVMDataset> sys_layout = native_sys->get_update_layout();
            const std::shared_ptr<NBRawPodColumns> sys_raw = native_sys->get_raw_state();
            Dictionary packed_sys = (sys_raw != nullptr) ? Dictionary() : native_sys->get_packed_state();
            if ((sys_raw != nullptr || !packed_sys.is_empty()) && sys_layout.is_valid() && emitter.has("native_vm") &&
                !vm_authored_spawn &&
                NBNativeParticleView::stock_player_method(player, "_spawn_events")) {
                PackedInt32Array spawn_slots = emitter.get("_compiled_spawn_slots", PackedInt32Array());
                if (spawn_slots.size() != spawn_attrs.size()) {
                    spawn_slots.resize(spawn_attrs.size());
                    int32_t *sp = spawn_slots.ptrw();
                    for (int n = 0; n < spawn_attrs.size(); ++n)
                        sp[n] = spawn_attrs[n].get_type() == Variant::STRING
                                    ? sys_layout->find_slot(String(spawn_attrs[n]))
                                    : -1;
                    emitter["_compiled_spawn_slots"] = spawn_slots;
                }
                Array sys_floats = sys_raw ? Array() : Array(packed_sys.get("float32", Array()));
                Array sys_ints = sys_raw ? Array() : Array(packed_sys.get("int32", Array()));
                const int32_t *sp = spawn_slots.ptr();
                Dictionary adapters = emitter["native_vm"];
                Ref<NBNativeVMParticles> fast_spawn_adapter = adapters.get("ParticleSpawn", Variant());
                const bool fast_spawn_ready = fast_spawn_adapter.is_valid() &&
                                              !fast_spawn_adapter->get_capture_execution() &&
                                              !fast_spawn_adapter->has_dataset0_inputs();
                if (fast_spawn_ready) {
                    const int64_t maximum =
                        NBNativeParticleView::emitter_capacity(emitter["plan"], player->get("max_particles_per_emitter"));
                    int64_t pending_fast_births = 0;
                    bool capacity_reached = false;
                    TypedArray<String> errs;
                    auto emit_fast_batch = [&](int count, double start_dt, double interval, int group) -> bool {
                        if (count <= 0)
                            return true;
                        int64_t available = std::max(
                            int64_t(0), maximum - NBNativeParticleView::particle_count(emitter) - pending_fast_births);
                        int64_t created_count = std::min<int64_t>(count, available);
                        if (count > available)
                            capacity_reached = true;
                        if (created_count > 0) {
                            if (created_count > 1000000) {
                                errs.append("Invalid native spawn template count.");
                                return false;
                            }
                            Ref<RandomNumberGenerator> stream = emitter.get("rng", Variant());
                            if (stream.is_null()) {
                                errs.append("Native spawn templates require the emitter RNG.");
                                return false;
                            }
                            for (int64_t i = 0; i < created_count; ++i)
                                stream->randi();
                            if (!emitter.has("_fast_spawn_meta"))
                                emitter["_fast_spawn_meta"] =
                                    NBNativeVMParticles::build_fast_spawn_meta(emitter, fast_spawn_adapter);
                            int64_t first = int64_t(emitter.get("emitted", 0));
                            Dictionary batch;
                            batch["total"] = first;
                            batch["interval"] = interval;
                            batch["start_dt"] = start_dt;
                            batch["group"] = group;
                            batch["fast_count"] = created_count;
                            emitter["emitted"] = first + created_count;
                            pending_fast_births += created_count;
                            Array batches = emitter["vm_spawn_batches"];
                            batches.append(batch);
                        }
                        return true;
                    };
                    for (int n = 0; n < spawn_slots.size(); ++n) {
                        int count = 0, group = 0;
                        double start_dt = 0., interval = 0.;
                        String err;
                        bool read_ok = false;
                        if (slot_overrides.has(int64_t(n))) {
                            read_ok = eval_spawn_override(player, emitter, slot_overrides[int64_t(n)], lifecycle_delta,
                                                          delta, count, start_dt, interval, group, err);
                            if (read_ok && sp[n] >= 0) {
                                if (sys_raw)
                                    sys_layout->write_spawn_event_raw(*sys_raw, sp[n], count, start_dt, interval, group);
                                else
                                    sys_layout->write_spawn_event_pod(sys_floats, sys_ints, sp[n], count, start_dt,
                                                                      interval, group);
                            }
                        } else {
                            read_ok = sys_raw
                                          ? sys_layout->read_spawn_event_raw(*sys_raw, sp[n], count, start_dt,
                                                                             interval, group, err)
                                          : sys_layout->read_spawn_event_pod(sys_floats, sys_ints, sp[n], count,
                                                                             start_dt, interval, group, err);
                        }
                        if (!read_ok) {
                            errs.append(err);
                            break;
                        }
                        if (!emit_fast_batch(count, start_dt, interval, group))
                            break;
                    }
                    for (int e = 0; errs.is_empty() && e < extra_ops.size(); ++e) {
                        int count = 0, group = 0;
                        double start_dt = 0., interval = 0.;
                        String err;
                        if (!eval_spawn_override(player, emitter, extra_ops[e], lifecycle_delta, delta, count,
                                                 start_dt, interval, group, err)) {
                            errs.append(err);
                            break;
                        }
                        if (!emit_fast_batch(count, start_dt, interval, group))
                            break;
                    }
                    if (!errs.is_empty()) {
                        player->call("_native_vm_failure", emitter, errs);
                        return;
                    }
                    if (capacity_reached)
                        capacity_warning(player, emitter,
                                         "Particle capacity limits source SpawnInfo count; source population is truncated.");
                    return;
                }
            }
            Dictionary events = native_sys->spawn_events(spawn_attrs);
            if (!Array(events["errors"]).is_empty()) {
                player->call("_native_vm_failure", emitter, events["errors"]);
                return;
            }
            Array ev_list = events["events"];
            if (!slot_overrides.is_empty() || !extra_ops.is_empty()) {
                Array updated_list = ev_list.duplicate(false);
                TypedArray<String> override_errs;
                Array sys_floats = (sys_raw == nullptr && !packed_sys.is_empty()) ? Array(packed_sys.get("float32", Array())) : Array();
                Array sys_ints = (sys_raw == nullptr && !packed_sys.is_empty()) ? Array(packed_sys.get("int32", Array())) : Array();
                for (int n = 0; n < spawn_attrs.size(); ++n) {
                    if (!slot_overrides.has(int64_t(n)))
                        continue;
                    int count = 0, group = 0;
                    double start_dt = 0., interval = 0.;
                    String err;
                    if (!eval_spawn_override(player, emitter, slot_overrides[int64_t(n)], lifecycle_delta, delta,
                                             count, start_dt, interval, group, err)) {
                        override_errs.append(err);
                        break;
                    }
                    if (sys_layout.is_valid() && spawn_attrs[n].get_type() == Variant::STRING) {
                        int32_t sidx = sys_layout->find_slot(String(spawn_attrs[n]));
                        if (sidx >= 0) {
                            if (sys_raw)
                                sys_layout->write_spawn_event_raw(*sys_raw, sidx, count, start_dt, interval, group);
                            else if (!sys_floats.is_empty())
                                sys_layout->write_spawn_event_pod(sys_floats, sys_ints, sidx, count, start_dt, interval,
                                                                  group);
                        }
                    }
                    Dictionary ev;
                    ev["count"] = count;
                    ev["start_dt"] = start_dt;
                    ev["interval"] = interval;
                    ev["group"] = group;
                    if (n < updated_list.size())
                        updated_list[n] = ev;
                    else
                        updated_list.append(ev);
                }
                for (int e = 0; override_errs.is_empty() && e < extra_ops.size(); ++e) {
                    int count = 0, group = 0;
                    double start_dt = 0., interval = 0.;
                    String err;
                    if (!eval_spawn_override(player, emitter, extra_ops[e], lifecycle_delta, delta, count, start_dt,
                                             interval, group, err)) {
                        override_errs.append(err);
                        break;
                    }
                    if (count > 0) {
                        Dictionary ev;
                        ev["count"] = count;
                        ev["start_dt"] = start_dt;
                        ev["interval"] = interval;
                        ev["group"] = group;
                        updated_list.append(ev);
                    }
                }
                if (!override_errs.is_empty()) {
                    player->call("_native_vm_failure", emitter, override_errs);
                    return;
                }
                ev_list = updated_list;
            }
            if (ev_list.is_empty())
                return;
            if (NBNativeParticleView::stock_player_method(player, "_spawn_events"))
                spawn_events(player, emitter, ev_list, delta);
            else
                player->call("_spawn_events", emitter, ev_list, delta);
            return;
        }
        Dictionary events = system->call("spawn_events", spawn_attrs);
        if (!Array(events["errors"]).is_empty()) {
            player->call("_native_vm_failure", emitter, events["errors"]);
            return;
        }
        Array ev_list = events["events"];
        if (ev_list.is_empty())
            return;
        if (NBNativeParticleView::stock_player_method(player, "_spawn_events"))
            spawn_events(player, emitter, ev_list, delta);
        else
            player->call("_spawn_events", emitter, ev_list, delta);
        return;
        }
        emitter["_skip_emitter_state_tick"] = true;
    } else {
        emitter.erase("_skip_emitter_state_tick");
    }
    Dictionary sibling_counts;
    Array all_emitters = player->get("_emitters");
    for (int s = 0; s < all_emitters.size(); ++s) {
        Dictionary se = all_emitters[s];
        Dictionary sp = se.get("plan", Dictionary());
        Ref<Resource> ss = sp.get("source", Variant());
        if (ss.is_valid())
            sibling_counts[String(ss->get("display_name"))] = se.has("_reader_spawn_count")
                ? int64_t(se["_reader_spawn_count"]) : se.has("_reader_estimate")
                ? int64_t(se["_reader_estimate"]) : NBNativeParticleView::particle_count(se);
    }
    emitter["_sibling_emitter_counts"] = sibling_counts;
    Dictionary scheduled = NBNativeSpawnScheduler::source(
        emitter, player->get("_system_state"), player->get("simulation_time"), delta,
        player->get("_lifecycle_delta"), Callable(player, "_emitter_context"),
        Callable(player, "_execute_emitter_assignment"));
    String lifecycle_error = scheduled["lifecycle_error"];
    if (!lifecycle_error.is_empty()) {
        player->set("_lifecycle_failed", true);
        Ref<Resource> source = Dictionary(emitter["plan"])["source"];
        Dictionary row;
        row["severity"] = "error";
        row["emitter"] = source->get("display_name");
        row["message"] = lifecycle_error;
        Array diagnostics = player->get("diagnostics");
        diagnostics.append(row);
        return;
    }
    if (!Array(scheduled["errors"]).is_empty()) {
        player->call("_native_vm_failure", emitter, scheduled["errors"]);
        return;
    }
    player->call("_spawn_events", emitter, scheduled["events"], delta);
}
void NBNativeEffectController::spawn_events(Node *player, Dictionary emitter, const Array &events,
                                            double delta) {
    if (events.is_empty())
        return;
    Dictionary ctx_frame, schema;
    Dictionary plan = emitter["plan"];
    const bool has_vm_spawn = emitter.has("native_vm") && Dictionary(emitter["native_vm"]).has("ParticleSpawn");
    if (!has_vm_spawn || bool(plan.get("vm_authored_spawn", false))) {
        ctx_frame = player->call("_context_frame");
        schema = player->call("_particle_schema");
    } else {
        ctx_frame["simulation_time"] = player->get("simulation_time");
    }
    Dictionary result = NBNativeSpawnScheduler::append_events(
        emitter, events, delta, NBNativeParticleView::emitter_capacity(emitter["plan"], player->get("max_particles_per_emitter")), ctx_frame,
        schema, player->get("_step_source_start"), player->get("_step_source_end"));
    if (bool(result["capacity_reached"]))
        capacity_warning(player, emitter,
                         "Particle capacity limits source SpawnInfo count; source population is truncated.");
    if (!Array(result["errors"]).is_empty())
        player->call("_native_vm_failure", emitter, result["errors"]);
}
} // namespace godot
