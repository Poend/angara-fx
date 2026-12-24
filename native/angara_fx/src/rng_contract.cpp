#include "rng_contract.h"
#include "gpu_particle_reader.h"
#include "effect_compiler.h"
#include <godot_cpp/classes/reg_ex_match.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <vector>

namespace godot {
namespace {
// Unreal emits the particle permutation at stage zero alongside the Grid3D permutations.
// Keep line numbers and unknown preprocessor branches for the conservative RNG analysis.
String particle_permutation(const String &hlsl) {
    if (!hlsl.contains("SimulationStageIndex"))
        return hlsl;
    struct Branch { bool parent, may_fall_through; };
    std::vector<Branch> stack;
    auto stage_condition = [](String condition) {
        condition = condition.get_slice("//", 0).replace(" ", "").replace("\t", "").strip_edges();
        // Only the OR of equality tests emitted for shared Niagara stage functions.
        // Other preprocessor expressions remain unknown.
        PackedStringArray terms = condition.split("||");
        bool includes_zero = false;
        for (int i = 0; i < terms.size(); ++i) {
            String term = terms[i].strip_edges();
            while (term.begins_with("(")) term = term.substr(1);
            while (term.ends_with(")")) term = term.left(-1);
            if (!term.begins_with("SimulationStageIndex==")) return -1;
            String index = term.trim_prefix("SimulationStageIndex==");
            if (!index.is_valid_int()) return -1;
            includes_zero |= index.to_int() == 0;
        }
        return int(includes_zero);
    };
    PackedStringArray lines = hlsl.split("\n");
    bool visible = true;
    for (int i = 0; i < lines.size(); ++i) {
        String line = lines[i].strip_edges();
        if (!line.begins_with("#")) {
            if (!visible) lines.set(i, "");
            continue;
        }
        String directive = line.substr(1).strip_edges().replace("\t", " ");
        String keyword = directive.get_slice(" ", 0);
        if (keyword == "if" || keyword == "ifdef" || keyword == "ifndef") {
            int test = keyword == "if" ? stage_condition(directive.substr(2)) : -1;
            stack.push_back({visible, test != 1});
            visible &= test != 0;
        } else if (!stack.empty() && (keyword == "else" || keyword == "elif")) {
            int test = keyword == "else" ? 1 : stage_condition(directive.substr(4));
            visible = stack.back().parent && stack.back().may_fall_through && test != 0;
            stack.back().may_fall_through &= test != 1;
        } else if (keyword == "endif" && !stack.empty()) {
            visible = stack.back().parent;
            stack.pop_back();
        }
    }
    return String("\n").join(lines);
}
} // namespace
void NBNativeRNGContract::_bind_methods() {
    ClassDB::bind_method(D_METHOD("extract", "hlsl", "entry_function"), &NBNativeRNGContract::extract);
    ClassDB::bind_method(D_METHOD("get_functions"), &NBNativeRNGContract::get_functions);
    ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "_functions", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
                 "", "get_functions");
}
Dictionary NBNativeRNGContract::get_functions() const {
    std::lock_guard<std::mutex> guard(lock);
    return functions.duplicate(true);
}
// Niagara evaluates the random candidate before the conditional selection.
// Exclude only the unused value. The unseeded draws still occupy their slots.
bool NBNativeRNGContract::disabled_collision_normal(const Array &stack) {
    if (stack.size() != 5 || String(stack[0]) != "SimulateMapUpdate" ||
        !String(stack[1]).ends_with("_Emitter_Func") ||
        !String(stack[3]).begins_with("RandomizeCollisionNormals_") ||
        !String(stack[4]).begins_with("RandomRangeFloat_") ||
        !functions.has(stack[0]) || !functions.has(stack[1]) || !functions.has(stack[2]))
        return false;
    const String alias = String(stack[1]).trim_suffix("_Emitter_Func");
    const String query = String(stack[2]).trim_prefix(alias + String("_")).trim_suffix("_Emitter_Func");
    if (!query.begins_with("CollisionQueryAndResponse"))
        return false;
    const String entry_body = Dictionary(functions[stack[0]])["body"];
    const String module_body = Dictionary(functions[stack[1]])["body"];
    const String response = Dictionary(functions[stack[2]])["body"];
    const String field = "Context.MapUpdate." + alias + ".RandomizeCollisionNormalVector";
    const String gate = "Context.MapUpdate." + alias + "." + query + ".RandomizeCollisionNormal";
    const String input = field.replace(".", "\\."), condition = gate.replace(".", "\\.");
    if (regex(input + String("\\s*="))->search_all(entry_body).size() != 1 ||
        !regex("bool\\s+(Constant\\d+)\\s*=\\s*false\\s*;\\s*" + input + "\\s*=\\s*\\1\\s*;")->search(entry_body).is_valid() ||
        regex(condition + String("\\s*="))->search_all(module_body).size() != 1 ||
        !regex(condition + String("\\s*=\\s*") + input + String("\\s*;"))->search(module_body).is_valid())
        return false;
    auto test = regex("bool\\s+(\\w+)\\s*=\\s*\\w+\\s*&&\\s*" + condition + "\\s*;")->search(response);
    if (!test.is_valid())
        return false;
    const String helper = stack[3];
    auto select = regex("if\\s*\\(\\s*" + test->get_string(1) + R"(\s*\)\s*\{\s*(\w+)\s*=\s*()" +
                        helper + R"(Output_\w+)\s*;\s*\}\s*else\s*\{\s*\1\s*=\s*Context\.MapUpdate\.Transient\.CollisionNormal\s*;\s*\})")
                      ->search(response);
    if (!select.is_valid())
        return false;
    const String value = select->get_string(2);
    return regex("\\b" + value + "\\b")->search_all(response).size() == 3 &&
           regex("\\b" + helper + "\\([^;]*,\\s*" + value + "\\s*,\\s*Context\\s*\\)")->search(response).is_valid();
}
Dictionary NBNativeRNGContract::extract(const String &hlsl, const String &entry_function) {
    std::lock_guard<std::mutex> guard(lock);
    source = (entry_function == "SimulateMapSpawn" || entry_function == "SimulateMapUpdate")
                 ? particle_permutation(hlsl) : hlsl;
    entry = entry_function;
    functions = Dictionary();
    globals = Dictionary();
    calls = Array();
    samples = Array();
    diagnostics = Array();
    counter = 0;
    unseeded_counter = 0;
    read_functions();
    zero_spawn_id = entry_function == "SimulateMapUpdate" &&
                    NBNativeLegacyRNGShape::zero_spawn_id_on_update(source, functions);
    if (!functions.has(entry_function))
        error("Missing compiled stage entry: " + entry_function, 0);
    else
        walk(entry_function, Array(), Dictionary(), Array(), false);
    for (int i = 0; i < calls.size(); ++i) {
        Dictionary call = calls[i];
        Array targets = call["semantic_targets"];
        targets.sort();
        Array stack = call["call_stack"];
        if (stack.size() == 4 && String(stack[2]).begins_with("CalculateRandomUnitVector_") &&
            functions.has(stack[1]) && functions.has(stack[2])) {
            // The standard full-sphere helper computes both a sphere and a circle.
            // Check both function bodies before discarding a draw for the unused circle.
            String outer = Dictionary(functions[stack[1]])["body"], unit = Dictionary(functions[stack[2]])["body"];
            const String alias = String(stack[1]).trim_suffix("_Emitter_Func");
            outer = outer.replace("." + alias + ".VectorScale", ".UnitVector.VectorScale");
            auto generated = regex("(CalculateRandom(?:UnitVector|RangeFloat|Range))_[A-Z0-9]+_Func");
            auto circle_output = regex(R"(\bfloat2\s+(\w+_FuncOutput_UnitVector2D\d*)\s*;)")->search(outer);
            bool unused_circle = false;
            if (circle_output.is_valid()) {
                String variable = circle_output->get_string(1);
                // Exactly the declaration and the out-argument: no downstream read.
                unused_circle = regex("\\b" + variable + "\\b")->search_all(outer).size() == 2 &&
                    regex(",\\s*" + variable + ",\\s*Context\\s*\\)")->search(outer).is_valid();
            }
            if ((unused_circle || NBNativeLegacyRNGShape::signature(generated->sub(outer,"$1_Func",true)) ==
                    "c154279684336f84cbde98ef801dd69e32e0bf2c4e138b9424bf7bdfcc0f95dc") &&
                NBNativeLegacyRNGShape::signature(generated->sub(unit,"$1_Func",true)) ==
                    "ad54beb5143df33a3d331c1a7c7b6e4221f0df00365f7d5a30319acfa904fdab") {
                if (String(stack[3]).begins_with("CalculateRandomRangeFloat_") && targets.is_empty() &&
                    (call.get("random_mode","") == Variant("seeded") ||
                     (call.get("random_mode","") == Variant("unseeded") &&
                      call.get("primitive","") == Variant("rand_float") && int64_t(call["components"]) == 1)))
                    call["unused_circle_draw"] = true;
                else if (String(stack[3]).begins_with("CalculateRandomRange_") && int64_t(call["components"]) == 2)
                    call["unit_sphere_draw"] = true;
            }
        }
        // This legacy helper passes through the full sphere and discards its separate
        // circle output. Verify both bodies before identifying either draw.
        if (call.has("legacy_helper_shapes") && stack.size() >= 3 &&
            String(stack[stack.size() - 1]).begins_with("RandomRangeFloat_")) {
            String unit = stack[stack.size() - 2], caller = stack[stack.size() - 3];
            if (unit.begins_with("RandomUnitVector_") && caller.begins_with("RandomVector_")) {
                auto generated = regex("(Random(?:UnitVector|RangeFloat))_[A-Z0-9]+_Func");
                auto signature = [&](const String &function) {
                    return NBNativeLegacyRNGShape::signature(generated->sub(Dictionary(functions[function])["body"], "$1_Func", true));
                };
                // The second wrapper passes the fixed override flag through to
                // the unit-vector helper. Both return only the sphere output.
                const String wrapper = signature(caller);
                if (signature(unit) == "e119c4b2151787ff120a2d56b52339211132e0b13c9b60206d500c33502c3393" &&
                    (wrapper == "b6dbc6312702f1e9636c90cfb973b01c8b8af391201ec71b7b33393373b5640b" ||
                     wrapper == "fa4232d3da5cf72f1c048672d9a4f77b697679636114391ee23b3f8cc8129093")) {
                    if (targets.is_empty() && int64_t(call["components"]) == 1)
                        call["unused_circle_draw"] = true;
                    else if (int64_t(call["components"]) == 2)
                        call["unit_sphere_draw"] = true;
                }
            }
        }
        if (targets.is_empty() &&
            nbcompiler::equal(call.get("random_mode", "seeded"), String("seeded")) &&
            nbcompiler::equal(call.get("seed1_expression", ""), String("-1")) &&
            nbcompiler::equal(call.get("seed2_expression", ""), String("-1")) &&
            nbcompiler::equal(call.get("seed3_expression", ""), String("-1")))
            call["unused_dead_seeded_branch"] = true;
        if (targets.is_empty() && int64_t(call.get("components", 0)) == 2 &&
            nbcompiler::equal(call.get("primitive", ""), String("rand_float")) && disabled_collision_normal(stack))
            call["unused_collision_normal_draw"] = true;
        if (targets.is_empty() && bool(call.get("grid_jitter_candidate", false)) &&
            Array(call.get("parameter_uses", Array())).is_empty() &&
            nbcompiler::equal(call.get("primitive", ""), String("rand_float")))
            call["unused_grid_jitter_draw"] = true;
        call.erase("grid_jitter_candidate");
        if (targets.is_empty() && !bool(call.get("verified_tick_seed", false)) &&
            !bool(call.get("unused_collision_normal_draw", false)) &&
            !bool(call.get("unused_grid_jitter_draw", false)) &&
            !bool(call.get("unused_circle_draw", false)) &&
            !bool(call.get("unused_dead_seeded_branch", false)))
            error("RNG call has no traceable parameter-map destination.", call["line"]);
    }
    Array curves, values;
    for (int i = 0; i < samples.size(); ++i) {
        Dictionary item = samples[i];
        if (nbcompiler::equal(item.get("kind", "curve_sample"), String("curve_sample")))
            curves.append(item);
        if (nbcompiler::equal(item.get("kind", ""), String("value_call")))
            values.append(item);
    }
    Dictionary result;
    result["schema_version"] = 1;
    result["hlsl_sha256"] = hlsl.sha256_text();
    result["entry_function"] = entry_function;
    if (functions.has(entry_function) &&
        (entry_function == "SimulateMapSpawn" || entry_function == "SimulateMapUpdate")) {
        const String map = entry_function == "SimulateMapSpawn" ? "MapSpawn" : "MapUpdate";
        const String body = Dictionary(functions[entry_function])["body"];
        Dictionary readers;
        Array function_names = functions.keys();
        for (int i = 0; i < function_names.size(); ++i) {
            String name = function_names[i];
            if (!name.ends_with("_Emitter_Func") || !body.contains(name + "(Context);")) continue;
            String module_body = Dictionary(functions[name])["body"];
            if (!module_body.contains("GetVectorByIndex_") && !module_body.contains("GetPositionByIndex_") &&
                !module_body.contains("GetQuaternionByIndex_")) continue;
            String alias = name.trim_suffix("_Emitter_Func");
            Dictionary reader = nbreader::lower(module_body, map, alias);
            if (!reader.is_empty()) readers[alias] = reader;
        }
        if (!readers.is_empty()) result["indexed_reader_modules"] = readers;
        // Only a constant definition, a store and its sole direct use on consecutive lines.
        // There can be no intervening branch, parameter update or module invocation.
        String field = "Context\\." + map + "\\.OUTPUT_VAR\\.([A-Za-z_]\\w*\\.[A-Za-z_]\\w*)";
        String pattern = "(?m)^\\s*float (Constant[0-9]+) = ([-+0-9.eE]+);[\\t \\r]*\\n"
                         "[\\t ]*" + field + " = \\1;[\\t \\r]*\\n"
                         "[\\t ]*Context\\." + map + "\\.[\\w.]+ = Context\\." + map + "\\.OUTPUT_VAR\\.\\3;";
        Dictionary defaults;
        for (const Ref<RegExMatch> &match : regex(pattern)->search_all(body)) {
            String name = match->get_string(3), literal = match->get_string(2);
            if (literal.is_valid_float() && source.count("Context." + map + ".OUTPUT_VAR." + name) == 2)
                defaults["Output." + name] = double(float(literal.to_float()));
        }
        if (!defaults.is_empty()) result["literal_module_outputs"] = defaults;
    }
    result["calls"] = calls.duplicate(true);
    result["unseeded_draw_count"] = unseeded_counter;
    result["curve_samples"] = curves.duplicate(true);
    result["value_calls"] = values.duplicate(true);
    result["diagnostics"] = diagnostics.duplicate(true);
    result["complete"] = diagnostics.is_empty();
    result["analysis"] = "straight-line emitted function calls with scalar/vector dependency propagation; "
                         "dynamic RNG control flow rejected";
    return result;
}
void NBNativeRNGContract::read_functions() {
    TypedArray<RegExMatch> matches =
        regex("(?m)^void[ \\t]+([A-Za-z_][A-Za-z0-9_]*)[ \\t]*\\(([^;\\n]*)\\)[ \\t\\r\\n]*\\{")
            ->search_all(source);
    for (int i = 0; i < matches.size(); ++i) {
        Ref<RegExMatch> match = matches[i];
        String name = match->get_string(1);
        if (name.begins_with("SampleCurve_") || name.begins_with("SampleColorCurve_") ||
            name.begins_with("SampleVector2DCurve_") || name.begins_with("SampleVectorCurve_"))
            continue;
        int64_t begin = match->get_end() - 1, end = close_brace(source, begin);
        if (end < 0) {
            error("Unbalanced emitted function braces: " + name, line(begin));
            continue;
        }
        if (functions.has(name)) {
            error("Multiple emitted definitions need preprocessing: " + name, line(begin));
            continue;
        }
        Array parameters, args = arguments(match->get_string(2));
        for (int a = 0; a < args.size(); ++a) {
            String argument = args[a];
            PackedStringArray words = argument.strip_edges().split(" ", false);
            if (words.size() < 2) {
                error("Unsupported emitted function parameter: " + argument, line(begin));
                continue;
            }
            Dictionary p;
            p["name"] = words[words.size() - 1];
            p["type"] = words[words.size() - 2];
            p["out"] = words[0] == "out" || words[0] == "inout";
            parameters.append(p);
        }
        Dictionary definition;
        definition["body"] = source.substr(begin + 1, end - begin - 1);
        definition["parameters"] = parameters;
        definition["line"] = line(begin);
        functions[name] = definition;
    }
}
} // namespace godot
