#include "gpu_particle_reader.h"
#include "gpu_backend.h"
#include "particle_view.h"
#include <godot_cpp/classes/reg_ex.hpp>
#include <godot_cpp/classes/reg_ex_match.hpp>
#include <algorithm>
#include <cstring>

namespace godot::nbreader {
namespace {
Ref<RegEx> pattern(const char *expression) {
    return RegEx::create_from_string(expression);
}
String as_glsl(const String &type) {
    if (type == "float3") return "vec3";
    if (type == "float4") return "vec4";
    return type;
}
} // namespace
Dictionary lower(const String &body, const String &map, const String &alias) {
    const auto declaration = pattern("^(int|bool|float3|float4|float) (\\w+)(?: = (.+))?$");
    const auto assignment = pattern("^([\\w.]+) = (.+)$");
    const auto fetch =
        pattern("^Get(Vector|Position|Quaternion)ByIndex_(\\w+)_Attribute(Position|Velocity|SampledVelocity|SampledPosition|Scale|MeshOrientation)\\(([\\w.]+), (\\w+), (\\w+)\\)$");
    const auto modulo = pattern("^ModuloPrecise\\(([\\w.]+),\\s*([\\w.]+)\\)$");
    const auto token =
        pattern("[A-Za-z_]\\w*(?:\\.[A-Za-z_]\\w*)*|(?:[0-9]*\\.)?[0-9]+(?:[eE][+-]?[0-9]+)?|[,+*/()-]");
    Dictionary locals, types, pins, row, integer_literals, outputs;
    Array reads;
    String code, reader;
    bool writes = false;
    auto resolve = [&](const String &name, const String &type, bool target) -> String {
        String base = name.get_slice(".", 0);
        if (locals.has(base)) {
            String tail = name.substr(base.length());
            if (!tail.is_empty() && tail != ".x" && tail != ".y" && tail != ".z")
                return "";
            return String(locals[base]) + tail;
        }
        const String context = "Context." + map + ".";
        if (name == context + String("Particles.Position") || name == context + String("Particles.SampledPosition"))
            return "p.position";
        if (name == context + String("Particles.Velocity") || name == context + String("Particles.SampledVelocity"))
            return "p.velocity";
        if (name == context + String("Particles.Scale"))
            return "p.mesh_scale";
        if (name == context + String("Particles.MeshOrientation"))
            return "p.mesh_orientation";
        const String prefix = context + alias + ".";
        if (!target && name.begins_with(prefix)) {
            String pin = name.trim_prefix(prefix);
            if (!pin.is_valid_ascii_identifier() || (pins.has(pin) && pins[pin] != Variant(type)))
                return "";
            pins[pin] = type;
            return "NB_INPUT_" + pin;
        }
        return "";
    };
    PackedStringArray lines = body.strip_edges().split(";");
    for (int i = 0; i < lines.size(); ++i) {
        String line = lines[i].strip_edges();
        if (line.is_empty())
            continue;
        auto call = fetch->search(line);
        if (call.is_valid()) {
            const String symbol = call->get_string(2);
            if (!reader.is_empty() && reader != symbol)
                return {};
            const String attribute = call->get_string(3);
            const bool quaternion = call->get_string(1) == "Quaternion";
            if (quaternion != (attribute == "MeshOrientation") ||
                (call->get_string(1) == "Position" && attribute != "Position" && attribute != "SampledPosition"))
                return {};
            String index = call->get_string(4), valid = call->get_string(5), value = call->get_string(6);
            String index_expression = resolve(index, "int", false);
            if (index_expression.is_empty() || (locals.has(index) && types[index] != Variant("int")) ||
                types.get(valid, "") != Variant("bool") || types.get(value, "") != Variant(quaternion ? "vec4" : "vec3"))
                return {};
            reader = symbol;
            Dictionary column;
            column["attribute"] = attribute;
            if (integer_literals.has(index))
                column["fixed_index"] = integer_literals[index];
            code += String(quaternion ? "nb_read_quat(" : "nb_read_vector(") +
                    "NB_COLUMN_" + String::num_int64(reads.size()) + ", " + index_expression + " , " + String(locals[valid]) + ", " +
                    String(locals[value]) + ");\n";
            reads.append(column);
            continue;
        }
        auto decl = declaration->search(line);
        auto store = decl.is_valid() ? Ref<RegExMatch>() : assignment->search(line);
        if (decl.is_null() && store.is_null())
            return {};
        String target, type, expression, key;
        if (decl.is_valid()) {
            key = decl->get_string(2);
            if (locals.has(key))
                return {};
            target = "nb_v" + String::num_int64(locals.size());
            type = as_glsl(decl->get_string(1));
            locals[key] = target;
            types[key] = type;
            code += type + " " + target;
            expression = decl->get_string(3);
            if (expression.is_empty()) {
                code += ";\n";
                continue;
            }
        } else {
            key = store->get_string(1);
            target = resolve(key, "", true);
            expression = store->get_string(2);
            const String prefix = "Context." + map + ".Particles.";
            if (target.is_empty() && key.begins_with(prefix) && types.has(expression)) {
                const String field = key.trim_prefix(prefix);
                const String field_type = types[expression];
                if (!field.is_valid_ascii_identifier() || (field_type != "vec3" && field_type != "vec4") ||
                    (outputs.has(field) && outputs[field] != Variant(field_type)))
                    return {};
                outputs[field] = field_type;
                target = "NB_OUTPUT_" + field;
            }
            if (target.is_empty())
                return {};
            type = types.get(key.get_slice(".", 0), "vec3");
            if (target.ends_with(".x") || target.ends_with(".y") || target.ends_with(".z"))
                type = "float";
            writes |= target == "p.position" || target == "p.velocity";
            code += target;
        }
        integer_literals.erase(key);
        if (type == "int" && expression.is_valid_int() && expression.to_int() >= INT32_MIN &&
            expression.to_int() <= INT32_MAX)
            integer_literals[key] = expression.to_int();
        code += " = ";
        if (type == "int" && expression == "ExecIndex()") {
            code += "int(p.execution.x);\n";
            continue;
        }
        if (type == "int") {
            const Ref<RegExMatch> mod = modulo->search(expression);
            if (mod.is_valid()) {
                const String a = mod->get_string(1), b = mod->get_string(2);
                const String lhs = resolve(a, "int", false), rhs = resolve(b, "int", false);
                if (lhs.is_empty() || rhs.is_empty() || (types.has(a) && types[a] != Variant("int")) ||
                    (types.has(b) && types[b] != Variant("int")))
                    return {};
                code += "( " + rhs + " != 0 ? " + lhs + " % " + rhs + " : 0);\n";
                continue;
            }
        }
        int end = 0;
        for (const Ref<RegExMatch> &part : token->search_all(expression)) {
            if (!expression.substr(end, part->get_start() - end).strip_edges().is_empty())
                return {};
            String word = part->get_string();
            if ((word[0] >= 'A' && word[0] <= 'Z') || (word[0] >= 'a' && word[0] <= 'z') || word[0] == '_') {
                if (word == "float3" || word == "float4")
                    word = as_glsl(word);
                else
                    word = resolve(word, type, false);
                if (word.is_empty())
                    return {};
            }
            code += word + " ";
            end = part->get_end();
        }
        if (!expression.substr(end).strip_edges().is_empty())
            return {};
        code += ";\n";
    }
    if (!writes || reader.is_empty())
        return {};
    row["di_symbol"] = reader;
    row["reads"] = reads;
    row["outputs"] = outputs;
    if (reads.size() == 1)
        row.merge(Dictionary(reads[0]));
    row["pins"] = pins;
    row["code"] = code;
    row["alias"] = alias;
    return row;
}

Dictionary bind(const Dictionary &extracted, const Ref<Resource> &stage, const Array &interfaces) {
    Dictionary result;
    if (stage.is_null())
        return result;
    Array ops = stage->get("operations"), aliases = extracted.keys();
    for (int a = 0; a < aliases.size(); ++a) {
        String alias = aliases[a];
        Dictionary row = extracted[alias];
        Ref<Resource> match;
        for (int n = 0; n < ops.size(); ++n) {
            Ref<Resource> op = ops[n];
            String name = String(op->get("module_name")).get_file(), label = op->get("alias_name");
            if (!label.is_empty() ? label != alias : (name != alias && !name.ends_with("_" + alias)))
                continue;
            if (match.is_valid()) {
                match.unref();
                break;
            }
            match = op;
        }
        if (match.is_null())
            continue;
        String source;
        Array columns = Array(row.get("reads", Array::make(row))).duplicate(true);
        for (int i = 0; i < interfaces.size(); ++i) {
            Dictionary info = interfaces[i], binding = info.get("particle_reader", Dictionary());
            String symbol = String(info.get("compile_name", "")).replace(".", "_").replace(" ", "");
            if (symbol != String(row["di_symbol"]) || !bool(binding.get("resolved", false)))
                continue;
            if (!source.is_empty()) {
                source = "";
                break;
            }
            source = binding.get("source_emitter", "");
            Array attributes = Dictionary(binding.get("layout", Dictionary())).get("variables", Array());
            for (int j = 0; j < columns.size(); ++j) {
                Dictionary column = columns[j];
                column["has_attribute"] = false;
                for (int v = 0; v < attributes.size(); ++v) {
                    Dictionary item = attributes[v];
                    String type = item.get("type", "");
                    const bool quat = column["attribute"] == Variant("MeshOrientation");
                    if (item.get("name", "") == column["attribute"] &&
                        (quat ? (type == "Quat4f" || type == "NiagaraQuat") :
                                (type == "NiagaraPosition" || type == "Vector3f")))
                        column["has_attribute"] = true;
                }
            }
        }
        if (source.is_empty())
            continue;
        row = row.duplicate();
        row["source"] = source;
        row["reads"] = columns;
        if (columns.size() == 1)
            row["has_attribute"] = Dictionary(columns[0])["has_attribute"];
        result[match->get("stable_id")] = row;
    }
    return result;
}

void snapshot_spawn_counts(const Array &emitters) {
    // Capture the system-script count before the first particle dispatch. The
    // GPU reader later sees this tick's compacted rows, which can be fewer.
    if (emitters.size() < 2)
        return;
    Dictionary sources, previous_positions;
    for (int i = 0; i < emitters.size(); ++i) {
        Dictionary target = emitters[i];
        Object *gpu = target.get("gpu", nullptr);
        const auto *native = Object::cast_to<NBNativeGPUBackend>(gpu);
        if (!native)
            continue;
        const Array &columns = native->get_particle_reader_columns();
        for (int j = 0; j < columns.size(); ++j) {
            Dictionary column = columns[j];
            if (bool(column.get("spawn_count", false)))
                sources[column["source"]] = true;
            if (column.get("attribute", "") == Variant("Previous.Position"))
                previous_positions[column["source"]] = true;
        }
    }
    if (sources.is_empty() && previous_positions.is_empty())
        return;
    for (int i = 0; i < emitters.size(); ++i) {
        Dictionary source = emitters[i];
        if (!source.has("gpu"))
            continue;
        Ref<Resource> asset = Dictionary(source["plan"])["source"];
        const String name = asset->get("display_name");
        if (previous_positions.has(name)) {
            // Particle update can move the source before SolveForces. Match
            // rows by ID because compacting the source can reorder them.
            Dictionary previous;
            Ref<NBNativeParticleView> view = NBNativeParticleView::for_emitter(source);
            if (view.is_valid()) {
                const int64_t id = view->field_handle("id"), pos = view->field_handle("position");
                if (id >= 0 && pos >= 0)
                    for (int64_t j = 0; j < view->get_count(); ++j)
                        previous[view->read_int_or(id, j)] = view->read_native<Vector3>(pos, j);
            }
            source["_reader_previous_positions"] = previous;
        }
        if (!sources.has(name))
            continue;
        // As in publish_gpu, submitted births count immediately. A count
        // readback only retires deaths after the two outstanding frames.
        const int64_t live = NBNativeParticleView::particle_count(source);
        const int64_t submitted = source.get("emitted", 0);
        if (source.has("_reader_estimate") && submitted == int64_t(source.get("_reader_submitted", -1))) {
            source["_reader_spawn_count"] = source["_reader_estimate"];
            continue;
        }
        const int64_t dead = std::max<int64_t>(0, submitted - live);
        const Array history = source.get("_reader_spawn_history", Array());
        const bool reset = history.size() != 3 || submitted < int64_t(history[0]);
        const int64_t retired = reset ? 0 : int64_t(history[2]);
        source["_reader_spawn_count"] = std::max(live, submitted - retired);
        source["_reader_spawn_history"] = Array::make(submitted, dead, reset ? 0 : int64_t(history[1]));
    }
}
String pack(const Array &columns, const Array &emitters, PackedByteArray &packet) {
    if (columns.size() > INT32_MAX / 16 || packet.resize(columns.size() * 16) != OK)
        return "Cannot allocate indexed particle reader headers.";
    Dictionary views, spawn_counts, prior;
    for (int i = 0; i < columns.size(); ++i) {
        Dictionary column = columns[i];
        String source = column["source"], attr = column["attribute"];
        bool emitter_found = false;
        if (!views.has(source)) {
            for (int n = 0; n < emitters.size(); ++n) {
                Dictionary emitter = emitters[n];
                Ref<Resource> asset = Dictionary(emitter["plan"])["source"];
                if (asset->get("display_name") == Variant(source)) {
                    emitter_found = true;
                    views[source] = NBNativeParticleView::for_emitter(emitter);
                    if (emitter.has("_reader_spawn_count"))
                        spawn_counts[source] = emitter["_reader_spawn_count"];
                    if (emitter.has("_reader_previous_positions"))
                        prior[source] = emitter["_reader_previous_positions"];
                    break;
                }
            }
        } else {
            emitter_found = true;
        }
        Ref<NBNativeParticleView> view = views.get(source, Variant());
        if (view.is_null()) {
            if (!emitter_found)
                return "Missing particle reader source: " + source;
            int32_t offset = int32_t(packet.size() / 16);
            int32_t header[4] = {offset, 0, 0, 0};
            std::memcpy(packet.ptrw() + i * 16, header, sizeof(header));
            continue;
        }
        if (!view->get_errors().is_empty())
            return "Missing particle reader source: " + source;
        const bool history = attr == "Previous.Position" && prior.has(source);
        const Dictionary previous = history ? Dictionary(prior[source]) : Dictionary();
        const int64_t id_handle = history ? view->field_handle("id") : -1;
        String field_key = attr == "Previous.Position" ? String(history ? "initial_position" : "presolve_position") : attr.to_lower();
        if (attr == "MeshOrientation") field_key = "mesh_orientation";
        int64_t handle = bool(column["has_attribute"]) ? view->field_handle(field_key) : -1;
        int64_t age_handle = (attr == "Position") ? view->field_handle("age") : -1;
        int64_t count = handle < 0 ? 0 : view->get_count(), offset = packet.size() / 16, first = 0;
        if (column.has("fixed_index")) {
            int64_t index = column["fixed_index"];
            count = index >= 0 && index < count ? 1 : 0;
            first = std::max<int64_t>(0, index);
        }
        if (count > INT32_MAX / 16 - offset || packet.resize((offset + count) * 16) != OK)
            return "Particle reader buffer exceeds its capacity.";
        const int64_t reported = spawn_counts.get(source, count);
        if (reported < 0 || reported > INT32_MAX)
            return "Particle reader spawn count exceeds the supported integer range.";
        int32_t header[4] = {int32_t(offset), int32_t(count), int32_t(first), int32_t(reported)};
        std::memcpy(packet.ptrw() + i * 16, header, sizeof(header));
        auto *data = packet.ptrw() + offset * 16;
        for (int64_t j = 0; j < count; ++j) {
            if (attr == "MeshOrientation") {
                Quaternion q = view->read_native<Quaternion>(handle, first + j);
                float value[4] = {q.x, q.y, q.z, q.w};
                std::memcpy(data + j * 16, value, sizeof(value));
                continue;
            }
            Vector3 v = view->read_native<Vector3>(handle, first + j);
            if (id_handle >= 0)
                v = previous.get(view->read_int_or(id_handle, first + j), v);
            float age_val = age_handle >= 0 ? float(view->read_native<double>(age_handle, first + j)) : 0.f;
            float value[4] = {v.x, v.y, v.z, age_val};
            std::memcpy(data + j * 16, value, sizeof(value));
        }
    }
    return "";
}
} // namespace godot::nbreader
