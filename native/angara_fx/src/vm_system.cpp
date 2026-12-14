#include "vm_datasets.h"
#include "particle_buffer.h"
#include "effect_revision.h"
#include "user_parameters.h"
#include "vm_scalar.h"
#include <godot_cpp/core/class_db.hpp>
#include <algorithm>
using namespace godot;
namespace {
int iv(const Dictionary &d, const String &key, int fallback = 0) {
    return int(int64_t(d.get(key, fallback)));
}
void append(TypedArray<String> &out, const Variant &values) {
    Array a = values;
    for (int n = 0; n < a.size(); n++)
        out.append(a[n]);
}
bool rows(const Dictionary &d, const char *name) {
    if (d.get(name, Variant()).get_type() != Variant::ARRAY)
        return false;
    Array a = d[name];
    for (int n = 0; n < a.size(); n++)
        if (a[n].get_type() != Variant::DICTIONARY)
            return false;
    return true;
}
bool is_determinism_column(const String &cname) {
    return cname == "User.Emitter.RandomSeed" || cname == "Emitter.RandomSeed" ||
           cname == "Engine.System.TickCount" || cname.ends_with(".RandomSeed") ||
           cname.ends_with(".InstanceSeed") || cname.ends_with(".TickCount");
}
bool resolve_determinism_input(const String &cname, const Dictionary &parameters,
                               const Dictionary &seed_bindings, Variant &out_val) {
    if (parameters.has(cname)) {
        out_val = parameters[cname];
        return true;
    }
    if (seed_bindings.has(cname)) {
        Variant b = seed_bindings[cname];
        if (b.get_type() == Variant::STRING || b.get_type() == Variant::STRING_NAME) {
            String key = String(b);
            if (parameters.has(key)) {
                out_val = parameters[key];
                return true;
            }
        } else if (b.get_type() == Variant::INT || b.get_type() == Variant::FLOAT) {
            out_val = int64_t(b);
            return true;
        }
    }
    // InputDataInt(1, ...) for User.* is an instance data-set column.
    // Without an explicit binding, retain its exported allocation/default word.
    // A matching suffix alone does not bind an engine or emitter constant.
    if (cname.begins_with("User."))
        return false;
    if (!is_determinism_column(cname))
        return false;
    if (cname == "Engine.System.TickCount" || cname.ends_with(".TickCount")) {
        out_val = parameters.get("Engine.System.TickCount", int64_t(0));
        return true;
    }
    if (cname.ends_with(".InstanceSeed")) {
        if (parameters.has("Engine.Emitter.InstanceSeed")) {
            out_val = parameters["Engine.Emitter.InstanceSeed"];
            return true;
        }
        out_val = parameters.get("Engine.System.RandomSeed", int64_t(0));
        return true;
    }
    if (cname == "User.Emitter.RandomSeed" || cname == "Emitter.RandomSeed" || cname.ends_with(".RandomSeed")) {
        if (parameters.has("Emitter.RandomSeed")) {
            out_val = parameters["Emitter.RandomSeed"];
            return true;
        }
        if (parameters.has("Engine.System.RandomSeed")) {
            out_val = parameters["Engine.System.RandomSeed"];
            return true;
        }
        out_val = int64_t(0);
        return true;
    }
    return false;
}
} // namespace
void NBNativeVMSystem::_bind_methods() {
    ClassDB::bind_method(D_METHOD("get_interface_state"), &NBNativeVMSystem::get_interface_state);
    ClassDB::bind_method(D_METHOD("configure", "contracts", "parameters"), &NBNativeVMSystem::configure,
                         DEFVAL(Dictionary()));
    ClassDB::bind_method(D_METHOD("reset_state"), &NBNativeVMSystem::reset_state);
    ClassDB::bind_method(D_METHOD("run", "stage", "parameters", "instance_inputs"), &NBNativeVMSystem::run);
    ClassDB::bind_method(D_METHOD("flat_values"), &NBNativeVMSystem::flat_values);
    ClassDB::bind_method(D_METHOD("spawn_events", "names"), &NBNativeVMSystem::spawn_events);
    ClassDB::bind_method(D_METHOD("get_stages"), &NBNativeVMSystem::get_stages);
    ClassDB::bind_method(D_METHOD("get_state"), &NBNativeVMSystem::get_state);
    ClassDB::bind_method(D_METHOD("get_ready"), &NBNativeVMSystem::get_ready);
    ClassDB::bind_method(D_METHOD("set_capture_execution", "value"),
                         &NBNativeVMSystem::set_capture_execution);
    ClassDB::bind_method(D_METHOD("get_capture_execution"), &NBNativeVMSystem::get_capture_execution);
    ClassDB::bind_method(D_METHOD("get_last_execution"), &NBNativeVMSystem::get_last_execution);
    ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "stages", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
                 "get_stages");
    ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "state", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
                 "get_state");
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "ready", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
                 "get_ready");
    ADD_PROPERTY(
        PropertyInfo(Variant::BOOL, "capture_execution", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
        "set_capture_execution", "get_capture_execution");
    ADD_PROPERTY(
        PropertyInfo(Variant::DICTIONARY, "last_execution", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
        "get_last_execution");
}
void NBNativeVMSystem::reset_state() {
    interface_state = Dictionary();
    state = Dictionary();
    packed_state = Dictionary();
    cached_flat_values = Dictionary();
    raw_state.reset();
    prev_raw_state.reset();
    packed_state_dirty = false;
    state_dirty = false;
    previous_parameters = Dictionary();
    last_execution = Dictionary();
    ++step_epoch;
    flat_cache_epoch = 0;
    Array stage_keys = stages.keys();
    for (int i = 0; i < stage_keys.size(); ++i) {
        Dictionary stage = stages[stage_keys[i]];
        Ref<NBNativeVMExecutor> executor = stage.get("executor", Variant());
        if (executor.is_valid()) {
            executor->set_system_interfaces(interface_state);
        }
    }
}
TypedArray<String> NBNativeVMSystem::configure(const Dictionary &contracts, const Dictionary &parameters) {
    stages = Dictionary();
    interface_state = Dictionary();
    state = Dictionary();
    packed_state = Dictionary();
    state_dirty = false;
    previous_parameters = Dictionary();
    ready = false;
    TypedArray<String> errors;
    for (String name : {String("SystemSpawn"), String("SystemUpdate")}) {
        Dictionary contract = contracts.get(name, Dictionary()),
                   program = contract.get("program", Dictionary());
        Ref<NBNativeVMExecutor> executor;
        executor.instantiate();
        executor->set_system_interfaces(interface_state);
        Ref<NBNativeVMDataset> layout, input;
        layout.instantiate();
        input.instantiate();
        append(errors, executor->configure(program, contract.get("interfaces", Array()), parameters));
        if (!errors.is_empty())
            continue;
        if (iv(program, "input_dataset_count") > 2 || iv(program, "output_dataset_count") != 1) {
            errors.append("Native system scripts require one output and at most two input datasets.");
            continue;
        }
        append(errors, layout->configure(program.get("system_dataset", Variant())));
        append(errors, input->configure(program.get("instance_input_dataset", Variant())));
        if (contract.get("external_parameter_defaults_producer", "") !=
                Variant("FNiagaraScriptRuntimeData.GetExecutionReadyParameterStore") ||
            !rows(contract, "external_parameter_defaults")) {
            errors.append("Native system script has no authoritative external defaults.");
            continue;
        }
        if (contract.get("instance_input_initialization_producer", "") !=
            Variant("FNiagaraDataSet::Allocate; compiled ParameterStore and constant-buffer bindings "
                    "inspected")) {
            errors.append("Native system input initialization provenance is missing.");
            continue;
        }
        if (!rows(contract, "instance_input_layout") || !rows(contract, "instance_parameter_defaults")) {
            errors.append("Malformed native system input metadata.");
            continue;
        }
        Array rows = contract["external_parameter_defaults"];
        Dictionary defaults;
        for (int n = 0; n < rows.size(); n++) {
            Dictionary row = rows[n];
            if (row.get("name", Variant()).get_type() != Variant::STRING ||
                row.get("float32", Variant()).get_type() != Variant::ARRAY ||
                row.get("int32", Variant()).get_type() != Variant::ARRAY) {
                errors.append("Invalid native system external default.");
                continue;
            }
            Dictionary raw;
            raw["float32"] = Array(row["float32"]).duplicate();
            raw["int32"] = Array(row["int32"]).duplicate();
            defaults[row["name"]] = raw;
        }
        Dictionary base_inputs;
        Array param_defaults = contract["instance_parameter_defaults"];
        for (int n = 0; n < param_defaults.size(); n++) {
            Dictionary row = param_defaults[n];
            if (row.get("name", Variant()).get_type() == Variant::STRING && row.has("value") &&
                !base_inputs.has(row["name"]))
                base_inputs[row["name"]] = row["value"];
        }
        Dictionary seed_bindings = program.get("determinism_seed_bindings",
                                               contract.get("determinism_seed_bindings", Dictionary()));
        Array input_layout = contract["instance_input_layout"];
        for (int n = 0; n < input_layout.size(); n++) {
            Dictionary row = input_layout[n];
            String cname = row.get("name", "");
            if (base_inputs.has(cname))
                continue;
            if (row.get("parameter_store_bound", Variant()) == Variant(false) &&
                row.get("constant_buffer_bound", Variant()) == Variant(false) &&
                iv(row, "int32_components") == 1 && iv(row, "float32_components") == 0 &&
                row.has("fresh_allocation_int32")) {
                base_inputs[cname] = int64_t(row["fresh_allocation_int32"]);
            } else if (iv(row, "int32_components") == 1 && iv(row, "float32_components") == 0 &&
                       (is_determinism_column(cname) || seed_bindings.has(cname))) {
                Variant def_val = int64_t(0);
                if (seed_bindings.has(cname) &&
                    (seed_bindings[cname].get_type() == Variant::INT ||
                     seed_bindings[cname].get_type() == Variant::FLOAT)) {
                    def_val = int64_t(seed_bindings[cname]);
                } else if (row.has("fresh_allocation_int32")) {
                    def_val = int64_t(row["fresh_allocation_int32"]);
                }
                base_inputs[cname] = def_val;
            }
        }
        Dictionary stage;
        stage["executor"] = executor;
        stage["layout"] = layout;
        stage["input"] = input;
        stage["contract"] =
            NBNativeEffectRevision::current_revision != nullptr ? contract : contract.duplicate(true);
        stage["defaults"] = defaults;
        stage["base_inputs"] = base_inputs;
        stage["determinism_seed_bindings"] = seed_bindings;
        stages[name] = stage;
    }
    if (errors.is_empty() && stages.size() == 2) {
        Ref<NBNativeVMDataset> spawn = Dictionary(stages["SystemSpawn"])["layout"],
                               update = Dictionary(stages["SystemUpdate"])["layout"];
        if (spawn->get_variables() != update->get_variables())
            errors.append("System spawn/update native layouts differ.");
    }
    ready = errors.is_empty() && stages.size() == 2;
    update_executor.unref();
    update_defaults.clear();
    update_default_const_words.clear();
    update_has_default_const.clear();
    update_ds1_plan.clear();
    update_pod_ready = false;
    raw_state.reset();
    prev_raw_state.reset();
    packed_state_dirty = false;
    if (ready) {
        Dictionary ustage = stages["SystemUpdate"];
        update_executor = ustage["executor"];
        update_defaults = ustage["defaults"];
        Ref<NBNativeVMDataset> uinput = ustage["input"];
        Dictionary base_inputs = ustage["base_inputs"];
        if (update_executor.is_valid() && update_executor->is_pod_parallel_safe() &&
            !update_executor->has_system_interfaces()) {
            update_executor->bake_default_constants(update_defaults, update_default_const_words,
                                                    update_has_default_const);
            bool plan_ok = true;
            Dictionary ucols = uinput.is_valid() ? uinput->get_columns() : Dictionary();
            Dictionary uvars = uinput.is_valid() ? uinput->get_variables() : Dictionary();
            Dictionary fcols = ucols.get("float32", Dictionary());
            Dictionary icols = ucols.get("int32", Dictionary());
            for (size_t ii = 0; ii < update_executor->inputs.size(); ++ii) {
                const auto &b = update_executor->inputs[ii];
                if (b.dataset != 1)
                    continue;
                const Dictionary &avail = b.integer ? icols : fcols;
                if (!avail.has(b.component)) {
                    plan_ok = false;
                    break;
                }
                Dictionary col = avail[b.component];
                String cname = col["name"];
                int vcomp = iv(col, "component");
                Dictionary row = uvars.get(cname, Dictionary());
                int exp_comps = iv(row, b.integer ? "int32_components" : "float32_components");
                int other_comps = iv(row, b.integer ? "float32_components" : "int32_components");
                if (exp_comps <= 0 || other_comps != 0 || vcomp < 0 || vcomp >= exp_comps) {
                    plan_ok = false;
                    break;
                }
                DS1PlanEntry entry;
                entry.name = cname;
                entry.is_user = cname.begins_with("User.");
                entry.integer = b.integer;
                entry.var_comp = vcomp;
                entry.expected_comps = exp_comps;
                entry.input_index = int(ii);
                if (base_inputs.has(cname)) {
                    Dictionary raw = NBNativeVMDataset::components(base_inputs[cname], row);
                    Array arr = raw[b.integer ? "int32" : "float32"];
                    if (arr.size() == exp_comps) {
                        const Variant &v = arr[vcomp];
                        entry.base_word = b.integer ? uint32_t(int32_t(int64_t(v))) : nbvm::bits(float(double(v)));
                        entry.has_base = true;
                    }
                }
                update_ds1_plan.push_back(std::move(entry));
            }
            update_pod_ready = plan_ok;
        }
    }
    return errors;
}
namespace {
bool extract_ds1_word(const Variant &input, bool integer, int comp, int expected_comps, uint32_t &out_word) {
    if (input.get_type() == Variant::DICTIONARY) {
        Dictionary d = input;
        Variant arr_v = d.get(integer ? "int32" : "float32", Variant());
        if (arr_v.get_type() != Variant::ARRAY)
            return false;
        Array arr = arr_v;
        if (arr.size() != expected_comps || comp >= arr.size())
            return false;
        const Variant &v = arr[comp];
        out_word = integer ? uint32_t(int32_t(int64_t(v))) : nbvm::bits(float(double(v)));
        return true;
    }
    if (integer) {
        if (expected_comps == 1 && comp == 0) {
            if (input.get_type() == Variant::BOOL) {
                out_word = bool(input) ? 0xFFFFFFFFu : 0u;
                return true;
            }
            if (input.get_type() == Variant::INT || input.get_type() == Variant::FLOAT) {
                out_word = uint32_t(int32_t(int64_t(input)));
                return true;
            }
        }
        if (input.get_type() == Variant::ARRAY) {
            Array arr = input;
            if (arr.size() == expected_comps && comp < arr.size()) {
                out_word = uint32_t(int32_t(int64_t(arr[comp])));
                return true;
            }
        }
        return false;
    }
    switch (input.get_type()) {
    case Variant::INT:
    case Variant::FLOAT:
        if (expected_comps == 1 && comp == 0) {
            out_word = nbvm::bits(float(double(input)));
            return true;
        }
        return false;
    case Variant::VECTOR2:
        if (expected_comps == 2 && comp < 2) {
            Vector2 v = input;
            out_word = nbvm::bits(comp == 0 ? v.x : v.y);
            return true;
        }
        return false;
    case Variant::VECTOR3:
        if (expected_comps == 3 && comp < 3) {
            Vector3 v = input;
            out_word = nbvm::bits(comp == 0 ? v.x : (comp == 1 ? v.y : v.z));
            return true;
        }
        return false;
    case Variant::VECTOR4:
        if (expected_comps == 4 && comp < 4) {
            Vector4 v = input;
            out_word = nbvm::bits(v[comp]);
            return true;
        }
        return false;
    case Variant::QUATERNION:
        if (expected_comps == 4 && comp < 4) {
            Quaternion v = input;
            out_word = nbvm::bits(v[comp]);
            return true;
        }
        return false;
    case Variant::COLOR:
        if (expected_comps == 4 && comp < 4) {
            Color v = input;
            out_word = nbvm::bits(v[comp]);
            return true;
        }
        return false;
    case Variant::ARRAY: {
        Array arr = input;
        if (arr.size() == expected_comps && comp < arr.size()) {
            out_word = nbvm::bits(float(double(arr[comp])));
            return true;
        }
        return false;
    }
    default:
        return false;
    }
}
} // namespace
bool NBNativeVMSystem::prepare_update_pod(NBVMPodJob &out_job, const Dictionary &parameters, String &out_error) {
    if (!is_update_pod_safe())
        return false;
    TypedArray<String> curve_errs = update_executor->update_user_curves(parameters);
    if (!curve_errs.is_empty()) {
        out_error = String(curve_errs[0]);
        return false;
    }
    Dictionary seed_bindings;
    bool loaded_seed_bindings = false;
    std::vector<uint32_t> ds1_words(update_executor->inputs.size(), 0);
    for (const auto &entry : update_ds1_plan) {
        Variant val;
        bool found = false;
        if (parameters.has(entry.name)) {
            val = parameters[entry.name];
            found = true;
        } else if (entry.is_user) {
            found = NBNativeUserParameters::lookup_user_parameter(parameters, entry.name, val);
        }
        if (!found && entry.integer && entry.expected_comps == 1) {
            if (!loaded_seed_bindings) {
                if (stages.has("SystemUpdate"))
                    seed_bindings = Dictionary(stages["SystemUpdate"]).get("determinism_seed_bindings", Dictionary());
                loaded_seed_bindings = true;
            }
            found = resolve_determinism_input(entry.name, parameters, seed_bindings, val);
        }
        if (found) {
            uint32_t w = 0;
            if (!extract_ds1_word(val, entry.integer, entry.var_comp, entry.expected_comps, w))
                return false;
            ds1_words[size_t(entry.input_index)] = w;
        } else if (entry.has_base) {
            ds1_words[size_t(entry.input_index)] = entry.base_word;
        } else {
            return false;
        }
    }
    Dictionary frame;
    frame["current"] = parameters;
    frame["previous"] = previous_parameters;
    if (raw_state != nullptr) {
        Dictionary empty_ds;
        return update_executor->prepare_pod_job(out_job, frame, empty_ds, 1, 0, Ref<NBNativeVMRandom>(), nullptr,
                                                &update_defaults, out_error, &update_default_const_words,
                                                &update_has_default_const, &ds1_words, &raw_state);
    }
    return update_executor->prepare_pod_job(out_job, frame, packed_state, 1, 0, Ref<NBNativeVMRandom>(), nullptr,
                                            &update_defaults, out_error, &update_default_const_words,
                                            &update_has_default_const, &ds1_words);
}
bool NBNativeVMSystem::commit_update_pod(NBVMPodJob &job, const Dictionary &parameters, TypedArray<String> &out_errors) {
    if (!job.ok) {
        out_errors.append(job.error_msg ? String(job.error_msg) : String("Native POD system update failed."));
        return false;
    }
    if (job.out_count != 1) {
        out_errors.append("Native system script removed its instance; scheduling unavailable.");
        return false;
    }
    prev_raw_state = raw_state;
    auto next_raw = std::make_shared<NBRawPodColumns>();
    next_raw->floats = std::move(job.out_floats);
    next_raw->ints = std::move(job.out_ints);
    raw_state = std::move(next_raw);
    packed_state_dirty = true;
    state_dirty = true;
    ++step_epoch;
    previous_parameters = parameters;
    return true;
}
void NBNativeVMSystem::ensure_packed_state() const {
    if (!packed_state_dirty)
        return;
    if (raw_state != nullptr)
        packed_state = NBNativeVMExecutor::build_pod_output_dataset(raw_state->floats, raw_state->ints);
    packed_state_dirty = false;
}
void NBNativeVMSystem::ensure_state_unpacked() const {
    if (!state_dirty)
        return;
    ensure_packed_state();
    if (!packed_state.is_empty() && stages.has("SystemUpdate")) {
        Ref<NBNativeVMDataset> layout = Dictionary(stages["SystemUpdate"])["layout"];
        if (layout.is_valid()) {
            Dictionary decoded = layout->unpack(packed_state);
            if (Array(decoded["errors"]).is_empty())
                state = decoded["values"];
        }
    }
    state_dirty = false;
}
Dictionary NBNativeVMSystem::run(const String &name, const Dictionary &parameters,
                                 const Dictionary &instance_inputs) {
    return run_for_step(name, parameters, instance_inputs, true);
}
Dictionary NBNativeVMSystem::run_for_step(const String &name, const Dictionary &parameters,
                                          const Dictionary &instance_inputs, bool copy_state) {
    Dictionary result, values;
    TypedArray<String> errors;
    result["errors"] = errors;
    result["values"] = values;
    if (!ready || !stages.has(name)) {
        errors.append("Configure valid original system programs first.");
        return result;
    }
    const bool fast_path = !capture_execution && !copy_state;
    if (fast_path && name == "SystemUpdate" && is_update_pod_safe()) {
        NBVMPodJob pod_job;
        String pod_err;
        if (prepare_update_pod(pod_job, parameters, pod_err)) {
            NBNativeVMExecutor::run_pod_job(pod_job);
            commit_update_pod(pod_job, parameters, errors);
            return result;
        }
    }
    Dictionary stage = stages[name];
    Dictionary stage_defaults = stage["defaults"];
    Ref<NBNativeVMExecutor> executor = stage["executor"];
    const Dictionary &program = executor->source_program();
    const int input_count = std::max(iv(program, "input_dataset_count"), 1);
    Dictionary inputs;
    if (input_count > 1) {
        inputs = Dictionary(stage["base_inputs"]).duplicate();
        NBNativeUserParameters::merge_user_parameters(inputs, instance_inputs);
        Ref<NBNativeVMDataset> input_ds = stage["input"];
        Dictionary stage_seed_bindings = stage.get("determinism_seed_bindings", Dictionary());
        if (input_ds.is_valid()) {
            Array var_names = input_ds->get_variables().keys();
            for (int vi = 0; vi < var_names.size(); ++vi) {
                String cname = var_names[vi];
                if (instance_inputs.has(cname))
                    continue;
                Variant resolved;
                if (resolve_determinism_input(cname, parameters, stage_seed_bindings, resolved))
                    inputs[cname] = resolved;
            }
        }
    }
    Array sets;
    Ref<NBNativeVMDataset> layout = stage["layout"], input = stage["input"];
    for (int n = 0; n < input_count; n++) {
        // Both stages share the validated source layout. The previous VM
        // output already has the component columns the next update consumes.
        if (n == 0 && name == "SystemUpdate" && fast_path) {
            ensure_packed_state();
            if (!packed_state.is_empty()) {
                sets.append(packed_state);
                continue;
            }
        }
        if (n == 0 && state_dirty)
            ensure_state_unpacked();
        Dictionary packed = (n == 0 ? layout : input)->pack(n == 0 ? state : inputs, program["inputs"], n);
        append(errors, packed["errors"]);
        sets.append(packed["dataset"]);
    }
    if (!errors.is_empty())
        return result;
    append(errors, executor->update_user_curves(parameters));
    if (!errors.is_empty())
        return result;
    Dictionary current;
    Dictionary frame;
    if (fast_path && name == "SystemUpdate") {
        frame["current"] = parameters;
        frame["previous"] = previous_parameters;
    } else {
        current = stage_defaults.duplicate();
        NBNativeUserParameters::merge_user_parameters(current, parameters);
        frame["current"] = current;
        frame["previous"] = previous_parameters;
    }
    Dictionary next_interfaces = interface_state;
    if (executor->has_system_interfaces()) {
        if (!fast_path)
            next_interfaces = interface_state.duplicate(true);
        next_interfaces.erase("@debug_boxes");
        executor->set_system_interfaces(next_interfaces);
    }
    Dictionary actual = fast_path
                            ? executor->execute_frame(frame, sets, 1, Ref<NBNativeVMRandom>(), Dictionary(),
                                                      true, &stage_defaults)
                            : executor->execute(frame, sets, 1);
    if (capture_execution) {
        last_execution = Dictionary();
        last_execution["parameters"] = frame.duplicate(true);
        last_execution["datasets"] = sets.duplicate(true);
        last_execution["result"] = actual.duplicate(true);
        Ref<NBNativeVMReaders> readers = executor->get_particle_context();
        if (readers.is_valid())
            last_execution["reader_sources"] =
                readers->capture(executor->get_curves(), executor->get_reader_scope());
    }
    append(errors, actual["errors"]);
    if (!errors.is_empty())
        return result;
    Array counts = actual["dataset_counts"], datasets = actual["datasets"];
    if (counts.is_empty() || int64_t(counts[0]) != 1) {
        errors.append("Native system script removed its instance; scheduling unavailable.");
        return result;
    }
    if (fast_path) {
        raw_state.reset();
        prev_raw_state.reset();
        packed_state_dirty = false;
        packed_state = datasets[0];
        state_dirty = true;
        ++step_epoch;
        interface_state = next_interfaces;
        previous_parameters = (name == "SystemUpdate") ? parameters : current;
        return result;
    }
    Dictionary decoded = layout->unpack(datasets[0]);
    append(errors, decoded["errors"]);
    if (errors.is_empty()) {
        raw_state.reset();
        prev_raw_state.reset();
        packed_state_dirty = false;
        state = decoded["values"];
        packed_state = datasets[0];
        state_dirty = false;
        ++step_epoch;
        interface_state = next_interfaces;
        previous_parameters = current.duplicate(true);
        if (copy_state)
            result["values"] = state.duplicate(true);
    }
    return result;
}
Dictionary NBNativeVMSystem::flat_values() const {
    ensure_packed_state();
    if (state_dirty && !packed_state.is_empty() && stages.has("SystemUpdate")) {
        Ref<NBNativeVMDataset> layout = Dictionary(stages["SystemUpdate"])["layout"];
        if (layout.is_valid())
            return layout->unpack_flat(packed_state);
    }
    Dictionary result;
    Array names = state.keys();
    for (int n = 0; n < names.size(); n++)
        result[names[n]] = NBNativeVMDataset::value(state[names[n]]);
    return result;
}
Dictionary NBNativeVMSystem::flat_values_cached() const {
    if (flat_cache_epoch == step_epoch && !cached_flat_values.is_empty())
        return cached_flat_values;
    cached_flat_values = flat_values();
    flat_cache_epoch = step_epoch;
    return cached_flat_values;
}
Ref<NBNativeVMDataset> NBNativeVMSystem::get_update_layout() const {
    if (!stages.has("SystemUpdate"))
        return Ref<NBNativeVMDataset>();
    return Dictionary(stages["SystemUpdate"]).get("layout", Variant());
}
bool NBNativeVMSystem::read_packed_value(const String &name, Variant &out) const {
    if (raw_state != nullptr && stages.has("SystemUpdate")) {
        Ref<NBNativeVMDataset> layout = Dictionary(stages["SystemUpdate"])["layout"];
        if (layout.is_valid()) {
            int32_t slot = layout->find_slot(name);
            if (slot >= 0)
                return layout->read_flat_by_slot_raw(*raw_state, slot, out);
        }
    }
    ensure_packed_state();
    if (!packed_state.is_empty() && stages.has("SystemUpdate")) {
        Ref<NBNativeVMDataset> layout = Dictionary(stages["SystemUpdate"])["layout"];
        if (layout.is_valid())
            return layout->read_flat_value(packed_state, name, out);
    }
    if (state.has(name)) {
        out = NBNativeVMDataset::value(state[name]);
        return true;
    }
    return false;
}
Array NBNativeVMSystem::variable_names() const {
    Ref<NBNativeVMDataset> layout = get_update_layout();
    if (layout.is_valid())
        return layout->variable_names();
    return state.keys();
}
Dictionary NBNativeVMSystem::spawn_events(const Array &names) const {
    Dictionary result;
    TypedArray<String> errors;
    Array events;
    result["errors"] = errors;
    result["events"] = events;
    if (!ready) {
        errors.append("Configure a valid native system before reading SpawnInfo.");
        return result;
    }
    ensure_packed_state();
    Ref<NBNativeVMDataset> layout = Dictionary(stages["SystemUpdate"])["layout"];
    if (state_dirty && !packed_state.is_empty()) {
        for (int n = 0; n < names.size(); n++) {
            if (names[n].get_type() != Variant::STRING) {
                errors.append("Missing native SpawnInfo output.");
                continue;
            }
            Dictionary event;
            String err;
            if (!layout->read_spawn_event(packed_state, String(names[n]), event, events.size(), err)) {
                errors.append(err);
                continue;
            }
            events.append(event);
        }
        if (!errors.is_empty())
            events.clear();
        return result;
    }
    for (int n = 0; n < names.size(); n++) {
        if (names[n].get_type() != Variant::STRING || !state.has(names[n])) {
            errors.append("Missing native SpawnInfo output.");
            continue;
        }
        Dictionary raw = state[names[n]];
        Array floats = raw.get("float32", Array()), ints = raw.get("int32", Array());
        Dictionary variable = layout->get_variables().get(names[n], Dictionary());
        if (floats.size() != 2 || ints.size() != 2 ||
            variable.get("type", "") != Variant("NiagaraSpawnInfo")) {
            errors.append("Invalid native SpawnInfo layout.");
            continue;
        }
        Dictionary event;
        event["count"] = std::max(int(int64_t(ints[0])), 0);
        event["start_dt"] = floats[0];
        event["interval"] = floats[1];
        event["group"] = ints[1];
        event["order"] = events.size();
        events.append(event);
    }
    if (!errors.is_empty())
        events.clear();
    return result;
}

void NBNativeVMParameters::_bind_methods() {
    ClassDB::bind_static_method("NBNativeVMParameters", D_METHOD("matrix", "value"),
                                &NBNativeVMParameters::matrix);
    ClassDB::bind_static_method(
        "NBNativeVMParameters",
        D_METHOD("frame", "context", "owner", "previous_owner", "delta", "total_spawned"),
        &NBNativeVMParameters::frame);
    ClassDB::bind_static_method(
        "NBNativeVMParameters",
        D_METHOD("spawn", "frame", "emitter_name", "total", "count", "interval", "start", "group"),
        &NBNativeVMParameters::spawn);
}
Array NBNativeVMParameters::matrix(const Transform3D &v) {
    Vector3 x = v.basis.get_column(0), y = v.basis.get_column(1), z = v.basis.get_column(2);
    return Array::make(x.x, x.y, x.z, 0., y.x, y.y, y.z, 0., z.x, z.y, z.z, 0., v.origin.x, v.origin.y,
                       v.origin.z, 1.);
}
NBNativeVMParameters::OwnerValues NBNativeVMParameters::owner_frame(const Transform3D &owner,
                                                                      const Transform3D &previous_owner,
                                                                      double delta) {
    OwnerValues out;
    out.owner = owner;
    out.previous_owner = previous_owner;
    out.delta = delta;
    out.valid = true;
    Basis conversion(Vector3(0, 0, -1), Vector3(1, 0, 0), Vector3(0, 1, 0));
    auto to_unreal = [](Vector3 p) { return Vector3(-p.z, p.x, p.y) * 100.f; };
    Transform3D transform(conversion.inverse() * owner.basis * conversion, to_unreal(owner.origin)),
        unscaled(conversion.inverse() * Basis(owner.basis.get_rotation_quaternion()) * conversion,
                 transform.origin);
    Vector3 scale = owner.basis.get_scale();
    out.fields.reserve(15);
    out.fields.emplace_back(String("Engine.DeltaTime"), float(delta));
    out.fields.emplace_back(String("Engine.InverseDeltaTime"), delta > 0 ? float(1. / float(delta)) : 0.f);
    out.fields.emplace_back(String("Engine.Owner.Position"), transform.origin);
    out.fields.emplace_back(String("Engine.Owner.LWCTile"), Array::make(0., 0., 0., 0.));
    out.fields.emplace_back(String("Engine.Owner.Velocity"),
                            delta > 0 ? to_unreal(owner.origin - previous_owner.origin) / float(delta)
                                      : Vector3());
    out.fields.emplace_back(String("Engine.Owner.Rotation"), unscaled.basis.get_rotation_quaternion());
    out.fields.emplace_back(String("Engine.Owner.Scale"), Vector3(scale.z, scale.x, scale.y));
    out.fields.emplace_back(String("Engine.Owner.SystemXAxis"), unscaled.basis.get_column(0));
    out.fields.emplace_back(String("Engine.Owner.SystemYAxis"), unscaled.basis.get_column(1));
    out.fields.emplace_back(String("Engine.Owner.SystemZAxis"), unscaled.basis.get_column(2));
    out.fields.emplace_back(String("Engine.Owner.SystemLocalToWorld"), matrix(transform));
    out.fields.emplace_back(String("Engine.Owner.SystemWorldToLocal"), matrix(transform.affine_inverse()));
    out.fields.emplace_back(String("Engine.Owner.SystemLocalToWorldNoScale"), matrix(unscaled));
    out.fields.emplace_back(String("Engine.Owner.SystemWorldToLocalNoScale"),
                            matrix(unscaled.affine_inverse()));
    return out;
}
void NBNativeVMParameters::apply_owner_frame(Dictionary &target, const OwnerValues &owner_values,
                                             int total_spawned) {
    for (const auto &entry : owner_values.fields)
        target[entry.first] = entry.second;
    target[String("Engine.Emitter.TotalSpawnedParticles")] = total_spawned;
}
Dictionary NBNativeVMParameters::frame(const Dictionary &context, const Transform3D &owner,
                                       const Transform3D &previous_owner, double delta, int total_spawned) {
    Dictionary result = context.duplicate();
    apply_owner_frame(result, owner_frame(owner, previous_owner, delta), total_spawned);
    return result;
}
Dictionary NBNativeVMParameters::spawn(const Dictionary &frame, const String &name, int total, int count,
                                       double interval, double start, int group) {
    Dictionary result = frame.duplicate();
    result["Engine.Emitter.TotalSpawnedParticles"] = total;
    result["Engine.ExecutionCount"] = count;
    result[name + String(".SpawnInterval")] = interval;
    result[name + String(".InterpSpawnStartDt")] = start;
    result[name + String(".SpawnGroup")] = group;
    return result;
}
