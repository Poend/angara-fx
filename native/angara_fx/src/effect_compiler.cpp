#include "effect_compiler.h"
#include "particle_state_ops.h"
#include "authored_operation.h"
#include "source_program.h"
#include "fluid_source_attributes.h"
#include "grid_stages.h"
#include "compiler_frontend.h"
#include "attribute_values.h"
#include "curve_evaluator.h"
#include "runtime_control.h"
#include "vm_datasets.h"
#include "value_evaluator.h"
#include "renderer_geometry.h"
#include "rng_contract.h"
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/error_macros.hpp>
#include <godot_cpp/classes/rendering_server.hpp>

namespace godot {
void NBNativeEffectCompiler::_bind_methods() {
    ClassDB::bind_static_method("NBNativeEffectCompiler",
                                D_METHOD("invoke", "method", "arguments", "dependencies", "contracts"),
                                &NBNativeEffectCompiler::invoke);
}
Variant NBNativeEffectCompiler::invoke(const String &method, const Array &a, const Dictionary &dependencies,
                                       const Dictionary &contracts) {
    nbcompiler::Compiler c(dependencies, contracts);
    if (method == "effective_parameters")
        return c.parameters(a[0], a[1]);
    if (method == "compile_effect")
        return c.compile(a[0], a[1], a[2]);
    if (method == "resolved_sprite_modes")
        return NBNativeSpriteFacing::configuration(a[0], a[1]);
    if (method == "renderer_dynamic_parameter_mask")
        return c.dynamic_mask(a[0], a[1]);
    if (method == "_rate_value_supported")
        return c.rate_supported(a[0], a[1]);
    if (method == "_legacy_orientation_errors")
        return c.orientation_errors(a[0], a[1]);
    if (method == "_torus_errors")
        return c.torus_errors(a[0], a[1]);
    if (method == "_shape_errors")
        return c.shape_errors(a[0], a[1]);
    if (method == "_compile_mesh_renderer")
        return c.mesh_renderer(a[0], a[1], a[2], a[3]);
    if (method == "_check_value")
        return c.check_value(a[0], a[1]);
    if (method == "_math_arguments_valid")
        return c.math_arguments(a[0], a[1]);
    if (method == "_execution_index_arguments_valid")
        return c.index_arguments(a[0], a[1]);
    if (method == "_uses_execution_index")
        return c.uses_index(a[0]);
    if (method == "_lifecycle_expression_error")
        return c.lifecycle_expression(a[0], a[1]);
    if (method == "_lifecycle_errors")
        return c.lifecycle_errors(a[0], a[1], a[2], a[3]);
    if (method == "_curl_errors")
        return c.curl_errors(a[0], a[1]);
    if (method == "_attribute_types")
        return c.attribute_types(a[0], a[1]);
    if (method == "renderer_camera_offset_reference")
        return c.camera_offset(a[0]);
    if (method == "_camera_offset_binding_errors")
        return c.camera_errors(a[0], a[1], a[2], a[3]);
    if (method == "_written_renderer_attribute_errors")
        return c.written_errors(a[0], a[1]);
    if (method == "_curve_errors")
        return c.curve_errors(a[0], a[1]);
    if (method == "_missing_user_parameters")
        return c.missing_parameters(a[0], a[1]);
    if (method == "_source_spawn_order")
        return c.spawn_order(a[0]);
    if (method == "_mesh_scale_default")
        return c.mesh_scale(a[0]);
    if (method == "_issue") {
        c.issue(a[0], a[1], a[2], a[3], a[4]);
        return Variant();
    }
    ERR_FAIL_V_MSG(Variant(), "Unknown native Niagara compiler method: " + method);
}
} // namespace godot

namespace godot::nbcompiler {
// The enum-based Dynamic Material Parameters module emits an empty function
// when all four modes are Off. Explicitly require every selector. A missing
// first selector defaults to Float in Niagara and cannot be elided.
static bool inactive_material_parameters(const Ref<Resource> &op) {
    if (op->get("module_name") != Variant("DynamicMaterialParameters") ||
        Array(op->get("inputs")).size() != 4)
        return false;
    for (int i = 0; i < 4; ++i) {
        const Variant value = op->call("get_input", String("WriteParameterIndex") + String::num_int64(i));
        if (value.get_type() == Variant::BOOL && !bool(value))
            continue;
        if (value.get_type() != Variant::DICTIONARY)
            return false;
        const Dictionary mode = value;
        if (mode.get("kind", "") != Variant("reference") || mode.get("name", "") != Variant("Off"))
            return false;
    }
    return true;
}

Dictionary Compiler::compile(const Ref<Resource> &effect, Dictionary p, Dictionary options) const {
    options = options.duplicate();
    const int64_t inc_start = int64_t(options.get("incremental_start", 0));
    const int64_t inc_count = int64_t(options.get("incremental_count", -1));
    const bool is_incremental = inc_count > 0;
    const bool resuming = is_incremental && inc_start > 0 && options.has("incremental_state");

    Dictionary result;
    Array emitters, diagnostics, unresolved;
    Dictionary system_lifecycle, native_system;
    Array clock_errors;
    Array original_diagnostics;
    bool system_errors = false;
    bool explicit_strict_rng = false;
    bool source_rng = false;

    if (resuming) {
        result = options["incremental_state"];
        emitters = result["emitters"];
        diagnostics = result["diagnostics"];
        unresolved = result["unresolved_gpu_emitters"];
        system_lifecycle = result["system_lifecycle"];
        native_system = result["native_system"];
        clock_errors = Dictionary(result.get("source_clock", Dictionary())).get("errors", Array());
        if (effect.is_valid())
            original_diagnostics = effect->get("diagnostics");
        system_errors = bool(result.get("_inc_system_errors", false));
        p = result.get("_inc_parameters", Dictionary());
        source_rng = bool(result.get("_inc_source_rng", false));
        explicit_strict_rng = bool(result.get("_inc_explicit_strict_rng", false));
        if (effect.is_null())
            return result;
    } else {
        result["emitters"] = emitters;
        result["diagnostics"] = diagnostics;
        result["fully_supported"] = true;
        result["unresolved_gpu_emitters"] = unresolved;
        if (effect.is_null())
            return result;
        explicit_strict_rng = bool(options.get("use_compiled_source_rng", false));
        Dictionary execution = effect->get("source_execution");
        if (!execution.is_empty())
            options["use_compiled_source_rng"] = true;
        source_rng = bool(options.get("use_compiled_source_rng", false));
        Dictionary clock = NBNativeSourceClock::configuration(effect, explicit_strict_rng);
        result["source_clock"] = clock;
        clock_errors = clock["errors"];
        for (int i = 0; i < clock_errors.size(); ++i)
            issue(result, Ref<Resource>(), Ref<Resource>(), "error", clock_errors[i]);
        p = parameters(effect, p);
        original_diagnostics = effect->get("diagnostics");
        for (int i = 0; i < original_diagnostics.size(); ++i) {
            Dictionary d = original_diagnostics[i];
            diagnostics.append(d.duplicate(true));
            if (named(d.get("severity", ""), {"error", "warning"}))
                result["fully_supported"] = false;
        }
        result["system_lifecycle"] = system_lifecycle;
        result["native_system"] = native_system;
        if (execution.has("system_programs")) {
            Ref<NBNativeVMSystem> native;
            native.instantiate();
            TypedArray<String> errors = native->configure(execution["system_programs"], p);
            for (int i = 0; i < errors.size(); ++i)
                issue(result, Ref<Resource>(), Ref<Resource>(), "error", errors[i]);
            system_errors = !errors.is_empty();
            if (!system_errors) {
                native_system = execution["system_programs"];
                result["native_system"] = native_system;
            }
            if (!bool(execution.get("source_system_deterministic", false)) &&
                int64_t(execution.get("source_platform_rand_max", 0)) < 1) {
                issue(result, Ref<Resource>(), Ref<Resource>(), "error",
                      "Native nondeterministic system requires its exported platform RAND_MAX.");
                system_errors = true;
            }
            if (!native_system.is_empty()) {
                bool explicit_scalability_policy = false;
                Array eff_settings = effect->get("settings");
                for (int si = 0; si < eff_settings.size(); ++si) {
                    Ref<Resource> st = eff_settings[si];
                    if (st.is_null()) continue;
                    String sname = st->get("input_name");
                    if (sname == "bOverrideScalability" && bool(st->get("value")))
                        explicit_scalability_policy = true;
                }
                issue(result, Ref<Resource>(), Ref<Resource>(),
                      explicit_scalability_policy ? "warning" : "info",
                      "Native System/Emitter programs use explicit player LOD distance and spawn-count scale "
                      "inputs; automatic scene scalability policy remains unimplemented.",
                      explicit_scalability_policy ? "scalability_policy_unsupported" : "backend_lod_policy",
                      "system");
            }
        }
        Array system_stages = effect->get("stages");
        for (int s = 0; s < system_stages.size(); ++s) {
            if (!native_system.is_empty())
                continue;
            Ref<Resource> stage = system_stages[s];
            Array ops = stage->get("operations");
            for (int o = 0; o < ops.size(); ++o) {
                Ref<Resource> op = ops[o];
                if (!bool(op->get("enabled")))
                    continue;
                if (!equal(op->get("module_name"), String("SystemState")) ||
                    !equal(stage->get("stage_name"), String("SystemUpdate"))) {
                    issue(result, Ref<Resource>(), op, "error",
                          "System operation is preserved but not implemented.");
                    system_errors = true;
                } else {
                    if (!system_lifecycle.is_empty()) {
                        issue(result, Ref<Resource>(), op, "error",
                              "Multiple SystemState modules are not implemented.");
                        system_errors = true;
                    }
                    system_lifecycle = NBNativeLifecycle::configuration(op, true);
                    result["system_lifecycle"] = system_lifecycle;
                    Dictionary empty_layout;
                    empty_layout["declarations"] = Dictionary();
                    empty_layout["particle"] = Array();
                    TypedArray<String> errors =
                        lifecycle_errors(op, p, attribute_types(effect, empty_layout), true);
                    for (int i = 0; i < errors.size(); ++i) {
                        issue(result, Ref<Resource>(), op, "error", errors[i]);
                        system_errors = true;
                    }
                }
            }
        }
        if (is_incremental) {
            result["_inc_system_errors"] = system_errors;
            result["_inc_parameters"] = p;
            result["_inc_source_rng"] = source_rng;
            result["_inc_explicit_strict_rng"] = explicit_strict_rng;
        }
    }
    Array sources = effect->get("emitters");
    const bool enabled_only = options.get("enabled_emitters_only", false);
    const int64_t total_sources = sources.size();
    const int64_t e_begin = is_incremental ? std::max<int64_t>(0, std::min<int64_t>(inc_start, total_sources)) : 0;
    const int64_t e_end = is_incremental ? std::min<int64_t>(e_begin + inc_count, total_sources) : total_sources;
    for (int64_t e = e_begin; e < e_end; ++e) {
        Ref<Resource> emitter = sources[e];
        if (enabled_only && !bool(emitter->get("enabled")))
            continue;
        Array settings = emitter->get("settings");
        Variant local = NBNativeValues::input_value(settings, "LocalSpace",
                                                    NBNativeValues::input_value(settings, "bLocalSpace"));
        Dictionary plan, plan_stages, bindings;
        Array renderers;
        plan["source"] = emitter;
        plan["stages"] = plan_stages;
        plan["renderers"] = renderers;
        plan["mesh_bindings"] = bindings;
        plan["runnable"] = emitter->get("enabled");
        plan["duration"] = 1.0;
        plan["loop"] = true;
        plan["local_space"] = local.get_type() != Variant::NIL && bool(local);
        plan["interpolated_spawn"] = NBNativeValues::enum_name(NBNativeValues::input_value(
                                         settings, "InterpolatedSpawnMode", "None")) == "Interpolation";
        plan["native_system"] = !native_system.is_empty();
        Dictionary lineage = emitter->get("source_lineage");
        if (!native_system.is_empty()) {
            Dictionary c;
            c["mode"] = "Native";
            c["response"] = "Native";
            plan["lifecycle"] = c;
            if (!equal(lineage.get("verified", Variant()), true) ||
                !equal(lineage.get("compiled_spawn_order_available", Variant()), true) ||
                lineage.get("compiled_spawn_attributes", Variant()).get_type() != Variant::ARRAY) {
                issue(result, emitter, Ref<Resource>(), "warning",
                      "Native system scheduling lacks verified compiled SpawnInfo order; using authored emitter spawn order.",
                      "", "emitter", "spawn_info_order_unverified");
                plan["native_system"] = false;
            }
        }
        if (!clock_errors.is_empty() || system_errors)
            plan["runnable"] = false;
        String spawn_mode = NBNativeValues::enum_name(NBNativeValues::input_value(
            settings, "InterpolatedSpawnMode",
            NBNativeValues::input_value(settings, "InterpolatedSpawning", "RunUpdateScript")));
        plan["spawn_update_mode"] = spawn_mode;
        plan["mesh_scale_default"] = mesh_scale(emitter);
        Dictionary spawn = spawn_order(emitter);
        plan["spawn_info_order"] = spawn["order"];
        Array errors = spawn["errors"];
        for (int i = 0; i < errors.size(); ++i) {
            issue(result, emitter, Ref<Resource>(), "error", errors[i]);
            plan["runnable"] = false;
        }
        plan["interpolated_spawn"] = spawn_mode == "Interpolation";
        if (!named(spawn_mode, {"NoInterpolation", "RunUpdateScript", "Interpolation"})) {
            issue(result, emitter, Ref<Resource>(), "error",
                  "Unknown interpolated spawn mode: " + spawn_mode);
            plan["runnable"] = false;
        }
        const bool emitter_source_rng = source_rng || emitter->has_meta("niagara_particle_source_document");
        Dictionary scoped = p.duplicate(), source_contracts = emitter->get("source_rng_contracts"),
                   source_spawn = source_contracts.get("ParticleSpawn", Dictionary());
        if (source_contracts.has("max_instance_count"))
            plan["max_instance_count"] = source_contracts["max_instance_count"];
        else {
            String mode = NBNativeValues::enum_name(NBNativeValues::input_value(settings, "AllocationMode"));
            if (mode == "Fixed" || mode == "FixedCount")
                plan["max_instance_count"] = std::max<int64_t>(0, NBNativeValues::input_value(settings, "PreAllocationCount", 0));
        }
        String backend = NBNativeValues::enum_name(NBNativeValues::input_value(settings, "SimTarget", "CPU"));
        // A forced-deterministic UE permutation has its own call order and RNG primitives.
        if (named(backend, {"GPU", "GPUComputeSim"}) && options.has("comparison_programs")) {
            Dictionary programs = options["comparison_programs"];
            for (const Variant &key : programs.keys()) {
                Dictionary row = programs[key], stage = row.get("stage", Dictionary());
                if (!row.has("gpu_hlsl") || !equal(stage.get("emitter_handle_guid", ""), source_contracts.get("source_emitter_guid", "")) ||
                    !equal(stage.get("emitter", ""), emitter->get("display_name")))
                    continue;
                String path = row["gpu_hlsl"];
                Dictionary hashes = stage.get("sha256", Dictionary());
                String expected = hashes.get("gpu_hlsl", "");
                if (expected.length() != 64 || FileAccess::get_sha256(path).to_lower() != expected.to_lower()) {
                    issue(result, emitter, Ref<Resource>(), "error", "Selected GPU comparison shader digest mismatch.");
                    plan["runnable"] = false;
                    break;
                }
                String hlsl = FileAccess::get_file_as_string(path);
                source_contracts = source_contracts.duplicate(false);
                for (const char *usage : {"ParticleSpawn", "ParticleUpdate"}) {
                    Dictionary original = source_contracts.get(usage, Dictionary());
                    if (String(original.get("hlsl_sha256", "")) == expected)
                        continue;
                    Ref<NBNativeRNGContract> parser;
                    parser.instantiate();
                    Dictionary selected = original.duplicate(false);
                    selected.merge(parser->extract(hlsl, String(usage) == "ParticleSpawn" ? "SimulateMapSpawn" : "SimulateMapUpdate"), true);
                    selected["cached_default_data_interfaces"] = stage.get("cached_default_data_interfaces", Array());
                    selected["external_parameter_defaults"] = stage.get("external_parameter_defaults", Array());
                    source_contracts[usage] = selected;
                }
                Dictionary gas = row.get("compiled_gas_buoyancy", Dictionary());
                if (gas.get("sha256", "") == Variant(expected))
                    plan["comparison_gas_buoyancy"] = gas;
                plan["comparison_rng_packet"] = source_contracts;
                break;
            }
        }
        bool native_vm =
            source_rng && !named(backend, {"GPU", "GPUComputeSim"}) && source_spawn.has("vm_program");
        bool source_fp_matches = false;
        if (!source_contracts.is_empty()) {
            Ref<Resource> source_doc = emitter;
            if (emitter->has_meta("niagara_particle_source_document"))
                source_doc = emitter->get_meta("niagara_particle_source_document");
            if (source_doc.is_valid() &&
                equal(source_contracts.get("document_fingerprint", ""),
                      NBNativeSourceProgram::fingerprint(source_doc))) {
                source_fp_matches = true;
            }
        }
        Dictionary bdiff = source_fp_matches ? Dictionary() : baseline_diff(effect, emitter);
        Dictionary dirty_stages = bdiff.get("dirty_stages", Dictionary());
        Dictionary edited_ops_by_stage = bdiff.get("edited_ops", Dictionary());
        Dictionary removed_ops_by_stage = bdiff.get("removed_ops", Dictionary());
        const bool has_baseline = bool(bdiff.get("has_baseline", false));
        bool emitter_edited = bool(bdiff.get("any_dirty", false));
        if (!source_fp_matches && !has_baseline && !explicit_strict_rng && !source_contracts.is_empty()) {
            emitter_edited = true;
            dirty_stages["EmitterUpdate"] = true;
            dirty_stages["ParticleSpawn"] = true;
            dirty_stages["ParticleUpdate"] = true;
            Ref<Resource> eu = emitter->call("get_stage", "EmitterUpdate");
            if (eu.is_valid())
                edited_ops_by_stage["EmitterUpdate"] = eu->get("operations");
        }
        Dictionary spawn_slot_overrides;
        Array extra_spawn_ops = spawn.get("extra_ops", Array());
        if (!native_system.is_empty()) {
            Dictionary em_lineage = emitter->get("source_lineage");
            Array compiled_attrs = em_lineage.get("compiled_spawn_attributes", Array());
            if (!bool(em_lineage.get("compiled_spawn_order_available", false)) || compiled_attrs.is_empty()) {
                Ref<Resource> eu_stage = emitter->call("get_stage", "EmitterUpdate");
                if (eu_stage.is_valid()) {
                    Array eu_ops = eu_stage->get("operations");
                    for (int i = 0; i < eu_ops.size(); ++i) {
                        Ref<Resource> op = eu_ops[i];
                        if (op.is_null() || !bool(op->get("enabled")))
                            continue;
                        String mn = op->get("module_name");
                        if (named(mn, {"SpawnRate", "SpawnBurst_Instantaneous", "SpawnBurst_Instantaneous@1.0",
                                       "SpawnPerUnit"}) &&
                            !extra_spawn_ops.has(op)) {
                            extra_spawn_ops.append(op);
                        }
                    }
                }
            }
        }
        Dictionary overridden_spawn_ids;
        if (!native_system.is_empty() && !explicit_strict_rng &&
            (dirty_stages.has("EmitterUpdate") || !extra_spawn_ops.is_empty())) {
            Dictionary all_slots = spawn.get("all_slots", Dictionary());
            Dictionary by_alias = spawn.get("by_alias", Dictionary());
            Array eu_edited = edited_ops_by_stage.get("EmitterUpdate", Array());
            for (int i = 0; i < eu_edited.size(); ++i) {
                Ref<Resource> op = eu_edited[i];
                if (op.is_null())
                    continue;
                String mn = op->get("module_name");
                if (!named(mn, {"SpawnRate", "SpawnBurst_Instantaneous", "SpawnBurst_Instantaneous@1.0"}))
                    continue;
                String sid = op->get("stable_id");
                if (all_slots.has(sid)) {
                    spawn_slot_overrides[int64_t(all_slots[sid])] = op;
                    overridden_spawn_ids[sid] = true;
                } else if (bool(op->get("enabled")) && !extra_spawn_ops.has(op)) {
                    extra_spawn_ops.append(op);
                    overridden_spawn_ids[sid] = true;
                }
            }
            Array eu_removed = removed_ops_by_stage.get("EmitterUpdate", Array());
            for (int i = 0; i < eu_removed.size(); ++i) {
                Dictionary bf = eu_removed[i];
                String mn = bf.get("module_name", "");
                if (!named(mn, {"SpawnRate", "SpawnBurst_Instantaneous", "SpawnBurst_Instantaneous@1.0"}))
                    continue;
                String alias = bf.get("alias_name", "");
                if (alias.is_empty())
                    alias = mn.get_slice("@", 0).get_file();
                if (by_alias.has(alias)) {
                    int64_t slot_idx = int64_t(by_alias[alias]);
                    if (!spawn_slot_overrides.has(slot_idx))
                        spawn_slot_overrides[slot_idx] = Variant();
                }
            }
            for (int i = 0; i < extra_spawn_ops.size(); ++i) {
                Ref<Resource> op = extra_spawn_ops[i];
                if (op.is_valid())
                    overridden_spawn_ids[op->get("stable_id")] = true;
            }
        }
        if (!spawn_slot_overrides.is_empty())
            plan["spawn_slot_overrides"] = spawn_slot_overrides;
        if (!extra_spawn_ops.is_empty())
            plan["extra_spawn_ops"] = extra_spawn_ops;
        bool vm_authored_spawn = false;
        bool vm_authored_update = false;
        bool events_dirty = false;
        Array dirty_keys = dirty_stages.keys();
        for (int i = 0; i < dirty_keys.size(); ++i) {
            if (String(dirty_keys[i]).begins_with("EventHandler:"))
                events_dirty = true;
        }
        const bool spawn_dirty = dirty_stages.has("ParticleSpawn");
        const bool update_dirty = dirty_stages.has("ParticleUpdate");
        if (native_vm && !explicit_strict_rng && (spawn_dirty || update_dirty || events_dirty)) {
            if ((spawn_dirty && update_dirty) || events_dirty) {
                native_vm = false;
            } else {
                vm_authored_spawn = spawn_dirty;
                vm_authored_update = update_dirty;
            }
        }
        plan["native_vm_requested"] = native_vm;
        plan["vm_authored_spawn"] = vm_authored_spawn;
        plan["vm_authored_update"] = vm_authored_update;
        plan["allow_edited_source"] =
            !explicit_strict_rng && (emitter_edited || !spawn_slot_overrides.is_empty() || !extra_spawn_ops.is_empty());
        Dictionary source_defaults;
        if (source_rng && named(backend, {"GPU", "GPUComputeSim"}) &&
            !bool(options.get("allow_gpu_cpu_fallback", false))) {
            for (const char *stage_name : {"ParticleSpawn", "ParticleUpdate"}) {
                Dictionary packet = source_contracts.get(stage_name, Dictionary());
                Dictionary literals = packet.get("literal_module_outputs", Dictionary());
                Ref<Resource> stage = emitter->call("get_stage", stage_name);
                if (literals.is_empty() || stage.is_null()) continue;
                Dictionary disabled_outputs;
                Array ops = stage->get("operations"), names = literals.keys();
                for (int i = 0; i < ops.size(); ++i) {
                    Ref<Resource> op = ops[i];
                    if (bool(op->get("enabled"))) continue;
                    String alias = op->get("alias_name");
                    if (alias.is_empty()) alias = String(op->get("module_name")).get_slice("@", 0).get_file();
                    for (int k = 0; k < names.size(); ++k)
                        if (String(names[k]).begins_with("Output." + alias + "."))
                            disabled_outputs[names[k]] = literals[names[k]];
                }
                if (!disabled_outputs.is_empty()) source_defaults[stage_name] = disabled_outputs;
            }
        }
        plan["source_output_defaults"] = source_defaults;
        Dictionary gpu_readers;
        if (source_rng && named(backend, {"GPU", "GPUComputeSim"}) &&
            !bool(options.get("allow_gpu_cpu_fallback", false)))
            for (const char *key : {"ParticleSpawn","ParticleUpdate"})
                gpu_readers.merge(Dictionary(source_contracts.get(key,Dictionary())).get("gpu_readers",Dictionary()));
        plan["gpu_readers"] = gpu_readers;
        Dictionary layout = NBNativeCompilerAttributes::build(emitter, native_vm, builtins,
                                                              contracts["module_outputs"], source_defaults),
                   declarations = layout["declarations"];
        Array particle_rows = layout["particle"];
        if (!declarations.has("Transient.ParticleColorScaleFactor")) {
            declarations["Transient.ParticleColorScaleFactor"] = "vec4";
            Dictionary row;
            row["name"] = String("Transient.ParticleColorScaleFactor");
            row["type"] = String("vec4");
            row["slot"] = particle_rows.size();
            particle_rows.append(row);
        }
        if (native_vm) {
            Array variables =
                Dictionary(Dictionary(source_spawn["vm_program"]).get("particle_dataset", Dictionary()))
                    .get("variables", Array());
            Dictionary table = NBNativeVMParticles::type_table();
            for (int i = 0; i < variables.size(); ++i) {
                Dictionary variable = variables[i];
                String actual = table.get(variable["type"], "");
                if (actual.is_empty())
                    continue;
                String name = "Particles." + String(variable["name"]);
                declarations[name] = actual;
                if (!builtins.has(name)) {
                    Dictionary row;
                    row["name"] = name;
                    row["type"] = actual;
                    row["slot"] = particle_rows.size();
                    particle_rows.append(row);
                }
            }
        }
        plan["attribute_layout"] = layout;
        Dictionary types = attribute_types(effect, layout), renderer_types = types.duplicate();
        plan["attribute_types"] = types;
        plan["renderer_parameter_types"] = renderer_types;
        Array keys = p.keys();
        for (int i = 0; i < keys.size(); ++i)
            if (!renderer_types.has(keys[i]))
                renderer_types[keys[i]] = type(p[keys[i]], Dictionary());
        errors = layout["errors"];
        for (int i = 0; i < errors.size(); ++i) {
            Dictionary d = errors[i];
            String msg = d.get("message", "");
            if (msg.contains("Transient.ParticleColorScaleFactor"))
                continue;
            issue(result, emitter, d["operation"], "error", msg);
            plan["runnable"] = false;
        }
        keys = declarations.keys();
        for (int i = 0; i < keys.size(); ++i)
            scoped[keys[i]] = NBNativeAttributeValues::zero(declarations[keys[i]]);
        for (int i = 0; i < particle_rows.size(); ++i) {
            Dictionary row = particle_rows[i];
            scoped[row["name"]] = NBNativeAttributeValues::zero(row["type"]);
        }
        Dictionary outputs = layout["outputs"];
        // Niagara may trim particle map writes after a stage's last local read.
        // Keep these typed temporaries available to subsequent modules.
        Array readers = gpu_readers.values();
        for (int n = 0; n < readers.size(); ++n) {
            Dictionary writes = Dictionary(readers[n]).get("outputs", Dictionary());
            Array fields = writes.keys();
            for (int j = 0; j < fields.size(); ++j)
                outputs["Particles." + String(fields[j])] = writes[fields[j]];
        }
        keys = outputs.keys();
        for (int i = 0; i < keys.size(); ++i)
            scoped[keys[i]] = NBNativeAttributeValues::zero(outputs[keys[i]]);
        Array assignments;
        plan["emitter_assignments"] = assignments;
        Ref<Resource> emitter_spawn = emitter->call("get_stage", "EmitterSpawn");
        if (emitter_spawn.is_valid()) {
            Array ops = emitter_spawn->get("operations");
            for (int i = 0; i < ops.size(); ++i) {
                Ref<Resource> op = ops[i];
                String name = op->get("module_name");
                if (bool(op->get("enabled")) && equal(op->get("operation_kind"), String("assignment")) &&
                    name.begins_with("Emitter.") && declarations.has(name))
                    assignments.append(op);
            }
        }
        for (int i = 0; i < original_diagnostics.size(); ++i) {
            Dictionary d = original_diagnostics[i];
            String name = d.get("emitter", "");
            if (bool(d.get("blocks_execution", false)) &&
                (name.is_empty() || equal(name, emitter->get("display_name"))))
                plan["runnable"] = false;
        }
        plan["source_backend"] = backend;
        plan["backend"] = "cpu";
        plan["native_backend_supported"] = !named(backend, {"GPU", "GPUComputeSim"});
        Variant parent = emitter->get("parent_emitter_source");
        if (parent.get_type() != Variant::NIL && !String(parent).is_empty()) {
            issue(result, emitter, Ref<Resource>(), "error",
                  "Inherited emitter contains overrides only; unresolved parent " + String(parent) +
                      " must be composed before execution.");
            plan["runnable"] = false;
        }
        if (NBNativeValues::enum_name(
                NBNativeValues::input_value(settings, "CalculateBoundsMode", "Dynamic")) == "Fixed")
            issue(result, emitter, Ref<Resource>(), "warning",
                  "Source fixed bounds are retained; this renderer derives dynamic bounds from particles and "
                  "does not reproduce source fixed-bounds culling.",
                  "", "emitter", "fixed_bounds_retained");
        if (local.get_type() == Variant::NIL)
            issue(result, emitter, Ref<Resource>(), "warning",
                  "LocalSpace metadata is absent. World space is the provisional default; provide an "
                  "explicit setting to confirm it.",
                  "", "emitter", "local_space_metadata_absent");
        if (bool(plan["interpolated_spawn"]))
            issue(result, emitter, Ref<Resource>(), "info",
                  "Interpolated spawning uses event birth times and source transform interpolation; exact "
                  "Niagara interpolation compensation is not validated.",
                  "interpolated_spawn_runtime_info", "emitter");
        Array stages = emitter->get("stages");
        Dictionary grid_program;
        String grid_error = nbgrid::compile(emitter, grid_program);
        if (!grid_error.is_empty() || (!grid_program.is_empty() &&
            (!named(backend, {"GPU","GPUComputeSim"}) || bool(options.get("allow_gpu_cpu_fallback",false))))) {
            issue(result, emitter, Ref<Resource>(), "error", grid_error.is_empty() ?
                String("Grid3D simulation stages require the native GPU backend.") : grid_error);
            plan["runnable"] = false;
        }
        if (bool(grid_program.get("literal_buoyancy_stage", false))) {
            Dictionary gas = options.has("comparison_programs")
                ? plan.get("comparison_gas_buoyancy", Dictionary())
                : emitter->get_meta("source_gas_buoyancy", Dictionary());
            if (int(gas.get("stage_index", -1)) == 10 && String(gas.get("sha256", "")).length() == 64 &&
                gas.has("density") && gas.has("temperature"))
                grid_program["compiled_buoyancy"] = gas;
        }
        if (!grid_program.is_empty()) plan["grid_stages"] = grid_program;
        Dictionary module_stages = contracts["module_stages"];
        Array bool_inputs = contracts["constant_bool_inputs"];
        for (int s = 0; s < stages.size(); ++s) {
            Ref<Resource> stage = stages[s];
            String stage_name = stage->get("stage_name");
            Dictionary stage_values = scoped;
            if (source_defaults.has(stage_name)) {
                stage_values = scoped.duplicate();
                stage_values.merge(source_defaults[stage_name], true);
            }
            Array ops = Array(stage->get("operations")).duplicate(false);
            if (stage_name == "ParticleSpawn" || stage_name == "ParticleUpdate") {
                for (int i = ops.size() - 1; i >= 0; --i)
                    if (inactive_material_parameters(ops[i]))
                        ops.remove_at(i);
            }
            plan_stages[stage_name] = ops;
            if (stage_name.begins_with("SimulationStage:")) continue;
            for (int o = 0; o < ops.size(); ++o) {
                Ref<Resource> op = ops[o];
                String name = op->get("module_name");
                if (!bool(op->get("enabled")))
                    continue;
                String op_target_type = op->get("target_type");
                if ((stage_name == "EmitterSpawn" || stage_name == "EmitterUpdate") &&
                    (nbgrid::declaration(op) || nbgrid::rt_declaration(op) || nbgrid::reader_declaration(op) ||
                     op_target_type == "DI<Grid2DCollection>" ||
                     op_target_type == "DI<RenderTarget2D>" ||
                     op_target_type == "DI<AudioPlayer>" ||
                     op_target_type == "DI<ColorCurve>" ||
                     op_target_type == "DI<Curve>" ||
                     op_target_type == "DI<Vector2DCurve>" ||
                     op_target_type == "DI<VectorCurve>")) {
                    if (op_target_type == "DI<ColorCurve>" || op_target_type == "DI<Curve>" ||
                        op_target_type == "DI<Vector2DCurve>" || op_target_type == "DI<VectorCurve>") {
                        Array di_inputs = op->get("inputs");
                        if (di_inputs.size() == 1) {
                            Ref<Resource> di_in = di_inputs[0];
                            if (di_in.is_valid()) {
                                stage_values[name] = NBNativeCurves::prepare(di_in->get("value"), op_target_type);
                                // The VM parameter store only retains numeric fields. A renderer can
                                // still read the texture exposed by an emitter data interface.
                                Dictionary pins = plan.get("renderer_curve_inputs", Dictionary());
                                pins[name] = di_in;
                                plan["renderer_curve_inputs"] = pins;
                            }
                        }
                    }
                    continue;
                }
                if (!native_system.is_empty() && named(stage_name, {"EmitterSpawn", "EmitterUpdate"}) &&
                    !overridden_spawn_ids.has(op->get("stable_id")))
                    continue;
                if (native_vm &&
                    ((stage_name == "ParticleSpawn" && !vm_authored_spawn) ||
                     (stage_name == "ParticleUpdate" && !vm_authored_update) ||
                     (stage_name.begins_with("EventHandler:") && source_contracts.has(stage_name) && !events_dirty)))
                    continue;
                Array inputs = op->get("inputs");
                if (!named(stage_name, {"ParticleSpawn", "ParticleUpdate"}))
                    for (int i = 0; i < inputs.size(); ++i) {
                        Ref<Resource> item = inputs[i];
                        if (uses_index(item->get("value"))) {
                            issue(
                                result, emitter, op, "error",
                                "Normalized execution index requires a supported particle execution stage.");
                            plan["runnable"] = false;
                        }
                    }
                if (equal(op->get("operation_kind"), String("assignment"))) {
                    if (!declarations.has(name)) {
                        issue(result, emitter, op, "error", "Unsupported/untyped assignment target.");
                        plan["runnable"] = false;
                        continue;
                    }
                    for (int i = 0; i < inputs.size(); ++i) {
                        Ref<Resource> item = inputs[i];
                        Variant value = item->get("value");
                        errors = curve_errors(value, p);
                        for (int r = 0; r < errors.size(); ++r) {
                            issue(result, emitter, op, "error", errors[r]);
                            plan["runnable"] = false;
                        }
                        if (!check_value(value, stage_values)) {
                            issue(result, emitter, op, "error",
                                  "Unsupported or unresolved assignment input.");
                            plan["runnable"] = false;
                        }
                        String error;
                        String target_t = NBNativeAttributeValues::type_name(op->get("target_type"));
                        if (target_t.is_empty() && name == "Transient.ParticleColorScaleFactor")
                            target_t = "vec4";
                        String expr_t = type(value, types);
                        if (expr_t.is_empty()) {
                            error = NBNativeCompilerAttributes::assignment_error(
                                value, target_t, types, builtins, specs);
                        } else if (!NBNativeAttributeValues::compatible(expr_t, target_t) &&
                                   !((expr_t == "float" || expr_t == "int") && (target_t == "float" || target_t == "int")) &&
                                   !(target_t == "quat" && expr_t == "vec4")) {
                            error = "Assignment expects " + target_t + " but expression has type " + expr_t + ".";
                        }
                        if (!error.is_empty()) {
                            issue(result, emitter, op, "error", error);
                            plan["runnable"] = false;
                        }
                    }
                    continue;
                }
                const bool reader_module = gpu_readers.has(op->get("stable_id"));
                const bool custom_gpu_module =
                    (stage_name == "ParticleSpawn" || stage_name == "ParticleUpdate") &&
                    (name.ends_with("ColorScale") || name.ends_with("VortexVelocity") ||
                     name.contains("GetOwnerSpeed") || name.begins_with("/Game/") || name.contains("ScratchPad") || name == "CustomHLSL");
                String check_stage = stage_name.begins_with("SimulationStage") ? String("ParticleUpdate") : stage_name;
                const bool extra_builtin_module =
                    named(name, {"V2/MeshRotationForce", "MeshRotationForce", "V2/MeshRotationForce@1.0"}) &&
                    named(check_stage, {"ParticleSpawn", "ParticleUpdate"});
                if ((!reader_module && !custom_gpu_module && !extra_builtin_module &&
                     (!module_stages.has(name) || !Array(module_stages[name]).has(check_stage))) ||
                    ((name == nbfluid::source_module || name == nbfluid::source_module_v4 || name == nbfluid::colored_smoke_spin || name == "CalculateAccurateVelocity") && !named(backend, {"GPU", "GPUComputeSim"}))) {
                    issue(result, emitter, op, "error",
                          "Module/version or stage is not implemented by the shared runtime.");
                    plan["runnable"] = false;
                    continue;
                }
                if (name == "V2/InitializeParticle" &&
                    mode(op, "MeshRendererArrayVisibilityMode", "Unset") == "DirectSet" &&
                    bool(input(op, "WrapIndexByMeshCount", false))) {
                    const int count = nbstate::mesh_count(emitter, input(op, "MeshRendererInfo", Variant()));
                    if (count <= 0) {
                        issue(result, emitter, op, "error", "Wrapped mesh selection requires a bound nonempty mesh renderer.");
                        plan["runnable"] = false;
                        continue;
                    }
                    Dictionary counts = plan.get("mesh_index_counts", Dictionary());
                    counts[op->get("stable_id")] = count;
                    plan["mesh_index_counts"] = counts;
                }
                if (name.begins_with("V2/SubUVAnimation") &&
                    mode(op, "DefineSubUVSetupManually", "Manual") == "Automatic" &&
                    mode(op, "RendererType", "Sprite") == "Sprite") {
                    const Ref<Resource> renderer = nbstate::bound_renderer(emitter, input(op, "SpriteRenderer", Variant()), "SpriteRenderer");
                    if (renderer.is_valid()) {
                        const Vector2 grid = NBNativeValues::vector2(input(renderer, "SubImageSize", Array::make(1, 1)));
                        Dictionary ends = plan.get("subuv_end_frames", Dictionary());
                        ends[op->get("stable_id")] = double(MAX(grid.x * grid.y - 1.0f, 0.0f));
                        plan["subuv_end_frames"] = ends;
                    }
                }
                bool invalid_controls = false;
                Array checked;
                for (int i = 0; i < inputs.size(); ++i) {
                    Ref<Resource> item = inputs[i];
                    String key = item->get("input_name");
                    if (name == "SolveForcesAndVelocity" && key == "WritetoIntrinsicProperties")
                        continue;
                    bool dynamic =
                        named(name, {"DynamicMaterialParameters@1.0", "DynamicMaterialParameters@1.1", "DynamicMaterialParameters@1.2"}) &&
                        named(key.trim_suffix("1").trim_suffix("2").trim_suffix("3"),
                              {"Param0WriteEnabled", "Param1WriteEnabled", "Param2WriteEnabled",
                               "Param3WriteEnabled"});
                    if ((!bool_inputs.has(key) && !dynamic) || checked.has(key))
                        continue;
                    checked.append(key);
                    if (item->get("value").get_type() != Variant::BOOL) {
                        issue(result, emitter, op, "error",
                              "Control input requires an authored boolean constant: " + key);
                        invalid_controls = true;
                    }
                }
                if (invalid_controls) {
                    plan["runnable"] = false;
                    continue;
                }
                for (int i = 0; i < inputs.size(); ++i) {
                    Ref<Resource> item = inputs[i];
                    String key = item->get("input_name");
                    Variant value = item->get("value");
                    if (key.ends_with("RandomnessMode") && !(key == "RandomnessMode" && uses_box_point(op)) &&
                        NBNativeValues::enum_name(value) != "SimulationDefaults") {
                        issue(result, emitter, op, "error",
                              "Randomness override mode is not implemented: " + key);
                        plan["runnable"] = false;
                    }
                    bool spline_di_input = nbauthored::is_spline_module(name) && key == "Spline";
                    errors = missing_parameters(value, p);
                    for (int r = 0; r < errors.size(); ++r) {
                        if (spline_di_input) {
                            issue(result, emitter, op, "warning",
                                  "Per-instance spline parameter " + String(errors[r]) +
                                      " is not bound; using default spline axis until bound.");
                        } else {
                            issue(result, emitter, op, "error",
                                  "Missing per-instance parameter " + String(errors[r]) + " for input " + key);
                            plan["runnable"] = false;
                        }
                    }
                    bool unit_sphere = false;
                    if (reader_module && value.get_type() == Variant::DICTIONARY) {
                        Dictionary call = value;
                        if (call.get("name","") == Variant("V2/RandomVector")) {
                            Array args = call.get("arguments",Array());
                            unit_sphere = !bool(NBNativeValues::input_value(args,"ConstraintoHemisphere",false)) &&
                                check_value(NBNativeValues::input_value(args,"VectorScale",1.),stage_values);
                        }
                    }
                    if (!unit_sphere && !spline_di_input && !check_value(value, stage_values)) {
                        issue(result, emitter, op, "error", "Unsupported dynamic input: " + key);
                        plan["runnable"] = false;
                    }
                    errors = curve_errors(value, p);
                    for (int r = 0; r < errors.size(); ++r) {
                        issue(result, emitter, op, "error", errors[r]);
                        plan["runnable"] = false;
                    }
                    if (value.get_type() == Variant::DICTIONARY) {
                        Dictionary d = value;
                        if (equal(d.get("kind", ""), String("reference")) &&
                            String(d.get("name", "")).begins_with("User.") &&
                            (key.ends_with("Mode") || key.ends_with("CoordinateSpace") ||
                             key.begins_with("Use") || key.begins_with("Write") ||
                             key.begins_with("Adjust"))) {
                            issue(result, emitter, op, "error",
                                  "Mode switches require authored constants: " + key);
                            plan["runnable"] = false;
                        }
                    }
                }
                validate_operation(emitter, op, plan, result, p, stage_values, options, stage_name);
            }
        }
        Array renderer_sources = emitter->get("renderers");
        for (int r = 0; r < renderer_sources.size(); ++r) {
            Ref<Resource> source = renderer_sources[r];
            if (bool(source->get("enabled")))
                renderer(effect, emitter, source, plan, result, p, backend);
        }
        if (named(backend, {"GPU", "GPUComputeSim"})) {
            if (source_rng) {
                plan["backend"] = "gpu_compute";
                plan["source_rng"] = external("source_rng", "build", Array::make(effect, plan, p));
            }
            Dictionary gpu = external("gpu", "build", Array::make(plan, scoped));
            if (!grid_program.is_empty()) gpu["grid_stages"] = grid_program;
            plan["gpu_program"] = gpu;
            plan["native_backend_supported"] = bool(gpu["supported"]) && bool(plan["runnable"]);
            plan["gpu_device_available"] = bool(options.get(
                "native_gpu_available", RenderingServer::get_singleton()->get_rendering_device() != nullptr));
            if (bool(options.get("allow_gpu_cpu_fallback", false))) {
                plan["backend"] = "cpu_fallback";
                unresolved.append(emitter->get("stable_id"));
                issue(result, emitter, Ref<Resource>(), "warning",
                      "GPU emitter explicitly uses the CPU comparison fallback. Source GPU requirements "
                      "remain unresolved in this mode.");
            } else {
                plan["backend"] = "gpu_compute";
                errors = gpu["errors"];
                for (int i = 0; i < errors.size(); ++i) {
                    issue(result, emitter, Ref<Resource>(), "error", errors[i]);
                    plan["runnable"] = false;
                }
                if (!bool(plan["gpu_device_available"])) {
                    Dictionary cap_diag;
                    cap_diag["severity"] = "error";
                    cap_diag["code"] = "headless_capability";
                    cap_diag["phase"] = "headless_capability";
                    cap_diag["capability_only"] = true;
                    cap_diag["emitter"] = emitter->get("display_name");
                    cap_diag["module"] = "";
                    cap_diag["line"] = 0;
                    cap_diag["message"] =
                        "Native GPU particles require Forward+ or Mobile RenderingDevice; Compatibility "
                        "and headless cannot execute compute shaders.";
                    Array diags = result["diagnostics"];
                    diags.append(cap_diag);
                    plan["runnable"] = false;
                    plan["needs_rd_reinit"] = true;
                }
                if (!bool(plan["runnable"]))
                    unresolved.append(emitter->get("stable_id"));
                else if (!emitter_source_rng)
                    issue(result, emitter, Ref<Resource>(), "warning",
                          "Native GPU modules use an independent deterministic RNG and synchronous snapshot "
                          "readback. Niagara RNG/order and interpolated GPU first-frame behavior remain "
                          "unverified; this backend has no performance-equivalence claim.",
                          "", "emitter", "gpu_rng_independent");
                else
                    issue(result, emitter, Ref<Resource>(), "info",
                          "Native GPU comparison uses synchronous snapshot readback; it has no "
                          "performance-equivalence claim.");
                if (bool(plan["runnable"]) && plan.has("lifecycle")) {
                    Dictionary lifecycle = plan["lifecycle"];
                    if (equal(lifecycle["mode"], String("System")) ||
                        equal(lifecycle["response"], String("Complete")))
                        issue(result, emitter, Ref<Resource>(), "info",
                              "GPU completion uses synchronously observed particle counts. Niagara's fenced "
                              "asynchronous count can delay execution-state completion; exact completion "
                              "timing remains unverified.");
                }
            }
        } else if (bool(options.get("prefer_gpu_simulation", false)) &&
                   bool(plan["runnable"]) && !bool(options.get("allow_gpu_cpu_fallback", false))) {
            const bool gpu_avail = bool(options.get(
                "native_gpu_available", RenderingServer::get_singleton()->get_rendering_device() != nullptr));
            if (gpu_avail && Array(plan.get("event_handlers", Array())).is_empty()) {
                bool compatible_renderers = true;
                Array rlist = plan.get("renderers", Array());
                for (int ri = 0; ri < rlist.size(); ++ri) {
                    Ref<Resource> rr = rlist[ri];
                    if (rr.is_null())
                        continue;
                    String rt = rr->get("renderer_type");
                    if (rt != "SpriteRenderer" && rt != "MeshRenderer") {
                        compatible_renderers = false;
                        break;
                    }
                }
                if (compatible_renderers) {
                    Dictionary gpu;
                    bool promoted_from_vm = false;
                    if (!bool(plan.get("native_vm_requested", false))) {
                        gpu = external("gpu", "build", Array::make(plan, scoped));
                    } else if (!vm_authored_spawn && !vm_authored_update) {
                        Dictionary source_update = source_contracts.get("ParticleUpdate", Dictionary());
                        Dictionary spawn_vm = source_spawn.get("vm_program", Dictionary());
                        Dictionary update_vm = source_update.get("vm_program", Dictionary());
                        Dictionary ds_layout = spawn_vm.get("particle_dataset", Dictionary());
                        if (!spawn_vm.is_empty() && !update_vm.is_empty() && !ds_layout.is_empty()) {
                            gpu = external("gpu", "translate_vm", Array::make(spawn_vm, update_vm, ds_layout, scoped));
                            promoted_from_vm = true;
                        }
                    }
                    if (bool(gpu.get("supported", false)) && Array(gpu.get("errors", Array())).is_empty()) {
                        plan["gpu_program"] = gpu;
                        plan["gpu_device_available"] = true;
                        plan["backend"] = "gpu_compute";
                        plan["native_backend_supported"] = true;
                        plan["gpu_promoted"] = true;
                        if (promoted_from_vm) {
                            plan["gpu_promoted_from_vm"] = true;
                            plan["native_vm_requested"] = false;
                            native_vm = false;
                        }
                    }
                }
            }
        }
        plan["rng_backend"] = "godot_independent";
        if (emitter_source_rng) {
            plan["rng_backend"] = explicit_strict_rng ? "ue_compiled_unsupported" : "godot_independent";
            Dictionary rng = external("source_rng", "build", Array::make(effect, plan, p));
            plan["source_rng"] = rng;
            errors = rng["errors"];
            Dictionary error_conditions = rng.get("error_conditions", Dictionary());
            for (int i = 0; i < errors.size(); ++i) {
                String err_msg = errors[i];
                String err_cond = error_conditions.get(err_msg, "");
                issue(result, emitter, Ref<Resource>(), explicit_strict_rng ? "error" : "warning", err_msg,
                      "", "emitter", err_cond);
                if (explicit_strict_rng)
                    plan["runnable"] = false;
            }
            if (bool(rng["supported"])) {
                plan["rng_backend"] = "ue_compiled_deterministic";
                if (native_vm)
                    plan["rng_backend"] = (vm_authored_spawn || vm_authored_update) ? "ue_native_vm_hybrid" : "ue_native_vm";
                if (!native_vm &&
                    (bool(rng.get("uses_unseeded_gpu", false)) || bool(rng.get("uses_instance_seed", false))))
                    plan["rng_backend"] = "ue_compiled_source_random";
                if (equal(plan["backend"], String("gpu_compute")) && !bool(plan.get("gpu_promoted_from_vm", false))) {
                    Dictionary gpu = external("gpu", "build", Array::make(plan, scoped));
                    if (!grid_program.is_empty()) gpu["grid_stages"] = grid_program;
                    plan["gpu_program"] = gpu;
                    errors = gpu["errors"];
                    for (int i = 0; i < errors.size(); ++i) {
                        issue(result, emitter, Ref<Resource>(), "error", errors[i]);
                        plan["runnable"] = false;
                    }
                    plan["native_backend_supported"] = bool(gpu["supported"]) && bool(plan["runnable"]);
                }
                if (!bool(plan.get("allow_edited_source", false))) {
                    issue(result, emitter, Ref<Resource>(), "info",
                          "Compiled source RNG uses its explicit seed provenance and source SpawnInfo order. "
                          "Platform VM/GPU arithmetic and material parity remain unverified.",
                          "compiled_rng_backend_info", "emitter");
                }
            }
        }
        Dictionary exec_sources;
        exec_sources["spawn_schedule"] =
            !native_system.is_empty()
                ? ((!spawn_slot_overrides.is_empty() || !extra_spawn_ops.is_empty())
                       ? String("native_system+authored_override")
                       : String("native_system"))
                : String("authored_scheduler");
        exec_sources["ParticleSpawn"] =
            equal(plan["backend"], String("gpu_compute"))
                ? (bool(plan.get("gpu_promoted_from_vm", false)) ? String("gpu_vm") : String("gpu_authored"))
                : (native_vm && !vm_authored_spawn ? String("ue_native_vm") : String("authored_cpu"));
        exec_sources["ParticleUpdate"] =
            equal(plan["backend"], String("gpu_compute"))
                ? (bool(plan.get("gpu_promoted_from_vm", false)) ? String("gpu_vm") : String("gpu_authored"))
                : (native_vm && !vm_authored_update ? String("ue_native_vm") : String("authored_cpu"));
        plan["execution_sources"] = exec_sources;
        if (bool(plan.get("allow_edited_source", false))) {
            issue(result, emitter, Ref<Resource>(), "info",
                  "Edited source execution: schedule=" + String(exec_sources["spawn_schedule"]) +
                      ", spawn=" + String(exec_sources["ParticleSpawn"]) +
                      ", update=" + String(exec_sources["ParticleUpdate"]) + ".");
        }
        emitters.append(plan);
    }
    if (is_incremental) {
        result["_inc_next"] = e_end;
        result["_inc_total"] = total_sources;
        result["_inc_done"] = (e_end >= total_sources);
        if (e_end < total_sources)
            return result;
        result.erase("_inc_system_errors");
        result.erase("_inc_parameters");
        result.erase("_inc_source_rng");
        result.erase("_inc_explicit_strict_rng");
    }
    Dictionary graph = external("events", "graph", Array::make(emitters));
    result["event_execution_order"] = graph["order"];
    Array errors = graph["errors"];
    for (int i = 0; i < errors.size(); ++i)
        issue(result, Ref<Resource>(), Ref<Resource>(), "error", errors[i]);
    issue(result, Ref<Resource>(), Ref<Resource>(), "info",
          "Bridge runtime uses the inspected UE5.8.3 solver/size branches. RNG backend is reported per "
          "emitter; source RNG requires a matched compiled contract. Unversioned source module identity and "
          "Unreal visual equivalence remain unverified.",
          "bridge_runtime_backend_info", "system");
    String src_sys;
    if (effect.is_valid()) {
        Dictionary ex = effect->get("source_execution");
        src_sys = String(ex.get("source_system", "")).strip_edges();
        if (src_sys.is_empty() && effect->has_meta("source_system"))
            src_sys = String(effect->get_meta("source_system", "")).strip_edges();
        if (src_sys.is_empty()) {
            Variant raw_diags = effect->get("diagnostics");
            if (raw_diags.get_type() == Variant::ARRAY) {
                Array eff_diags = raw_diags;
                for (int i = 0; i < eff_diags.size(); ++i) {
                    if (eff_diags[i].get_type() != Variant::DICTIONARY)
                        continue;
                    String cand = String(Dictionary(eff_diags[i]).get("source_system", "")).strip_edges();
                    if (!cand.is_empty()) {
                        src_sys = cand;
                        break;
                    }
                }
            }
        }
        if (src_sys.is_empty()) {
            Variant sp = effect->get("source_path");
            if (sp.get_type() == Variant::STRING || sp.get_type() == Variant::STRING_NAME) {
                String cand = String(sp).strip_edges();
                if (cand.begins_with("/"))
                    src_sys = cand;
            }
        }
    }
    stamp_diagnostic_ids(result, src_sys);
    return result;
}
} // namespace godot::nbcompiler
