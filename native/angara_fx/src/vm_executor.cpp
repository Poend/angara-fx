#include "vm_program.h"
#include "vm_datasets.h"
#include "particle_buffer.h"
#include "effect_revision.h"
#include "user_parameters.h"
#include "vm_scalar.h"
#include "vm_skeletal.h"
#include <optional>
#include "vm_ops.generated.h"
#include "vm_simd.h"
#include <godot_cpp/core/class_db.hpp>
#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <cstring>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>

using namespace godot;
namespace {
enum Kind {
    Primitive,
    Done,
    AcquireIndex,
    Output,
    ExecIndex,
    ExecIndexF,
    ExecIndexAdd,
    ExternalCall,
    Random,
    RandomAdd,
    Random2x,
    SinCos,
    AcquireId,
    UpdateId
};
int integer(const Dictionary &d, const char *key, int fallback = 0) {
    return int(int64_t(d.get(key, fallback)));
}
bool uint_value(const Variant &v) {
    if (v.get_type() != Variant::INT && v.get_type() != Variant::FLOAT)
        return false;
    double n = v;
    return std::isfinite(n) && n >= 0 && n <= 4294967295. && n == std::floor(n);
}
bool table(const Dictionary &d, const char *key) {
    if (d.get(key, Variant()).get_type() != Variant::ARRAY)
        return false;
    Array a = d[key];
    for (int i = 0; i < a.size(); i++)
        if (a[i].get_type() != Variant::DICTIONARY)
            return false;
    return true;
}
bool scalar_value(const Variant &v, bool is_int) {
    if (v.get_type() == Variant::STRING)
        return !is_int && (v == Variant("-0") || v == Variant("NaN") || v == Variant("Infinity") || v == Variant("-Infinity"));
    if (v.get_type() != Variant::INT && v.get_type() != Variant::FLOAT)
        return false;
    if (!is_int)
        return true;
    double n = v;
    return std::isfinite(n) && n == std::floor(n) && n >= -2147483648. && n <= 2147483647.;
}
uint32_t word(const Variant &v, bool is_int) {
    if (is_int)
        return uint32_t(int64_t(v));
    if (v.get_type() == Variant::STRING) {
        String s = v;
        if (s == "-0") return nbvm::bits(-0.f);
        return nbvm::bits(s == "Infinity" ? INFINITY : s == "-Infinity" ? -INFINITY : NAN);
    }
    return nbvm::bits(float(double(v)));
}
struct Register {
    uint32_t *words = nullptr;
    size_t size = 0;
    size_t offset = 0;
    bool broadcast = false;
    uint32_t read(size_t lane) const {
        return words[offset + (broadcast ? (lane & 3) : lane)];
    }
    void write(size_t lane, uint32_t value) {
        words[offset + lane] = value;
    }
};
void compact(const Register &source, Register &target, const std::vector<int> &kept, int count) {
    if (count > 4 && int(kept.size()) == count) {
        if (source.words != target.words || source.offset != target.offset) {
            if (source.broadcast) {
                for (int n = 0; n < count; n++)
                    target.write(n, source.read(n));
            } else {
                std::memmove(target.words + target.offset, source.words + source.offset,
                             size_t(count) * sizeof(uint32_t));
            }
        }
        return;
    }
    if (count > 4 && kept.empty())
        return;
    if (count > 4 && source.broadcast) {
        std::fill_n(target.words + target.offset, (kept.size() + 3) & ~size_t(3), source.read(0));
        return;
    }
    size_t destination = 0, selected = 0;
    for (int group = 0; group < ((count + 3) & ~3); group += 4) {
        std::array<uint32_t, 4> values{};
        int advance = 0;
        while (selected < kept.size() && kept[selected] < group + 4)
            values[advance++] = source.read(kept[selected++]);
        for (int lane = 0; lane < 4; lane++)
            target.write(destination + lane, values[lane]);
        destination += advance;
    }
}
int kind_for(const String &name) {
    if (name == "done")
        return Done;
    if (name == "acquireindex")
        return AcquireIndex;
    if (name == "outputdata_float" || name == "outputdata_int32")
        return Output;
    if (name == "exec_index")
        return ExecIndex;
    if (name == "exec_indexf")
        return ExecIndexF;
    if (name == "exec_index_addi")
        return ExecIndexAdd;
    if (name == "external_func_call")
        return ExternalCall;
    if (name == "random")
        return Random;
    if (name == "random_add")
        return RandomAdd;
    if (name == "random_2x")
        return Random2x;
    if (name == "sin_cos")
        return SinCos;
    if (name == "acquire_id")
        return AcquireId;
    if (name == "update_id")
        return UpdateId;
    return Primitive;
}
} // namespace

void NBNativeVMExecutor::_bind_methods() {
    ClassDB::bind_static_method("NBNativeVMExecutor", D_METHOD("validate_program", "source"),
                                &NBNativeVMExecutor::validate_program);
    ClassDB::bind_static_method("NBNativeVMExecutor", D_METHOD("chunk_capacity", "source", "count"),
                                &NBNativeVMExecutor::chunk_capacity);
    ClassDB::bind_static_method("NBNativeVMExecutor", D_METHOD("parameter_component", "row", "parameters"),
                                &NBNativeVMExecutor::parameter_component);
    ClassDB::bind_static_method("NBNativeVMExecutor",
                                D_METHOD("_curve_table", "source", "interfaces", "parameters"),
                                &NBNativeVMExecutor::curve_table, DEFVAL(Dictionary()));
    ClassDB::bind_static_method("NBNativeVMExecutor", D_METHOD("_sample_curve", "curve", "time"),
                                &NBNativeVMExecutor::sample_curve);
    ClassDB::bind_static_method("NBNativeVMExecutor", D_METHOD("curve_parameter_names", "info", "owner"),
                                &NBNativeVMExecutor::curve_parameter_names, DEFVAL(String()));
    ClassDB::bind_method(D_METHOD("configure", "source", "interfaces", "parameters"),
                         &NBNativeVMExecutor::configure, DEFVAL(Array()), DEFVAL(Dictionary()));
    ClassDB::bind_method(D_METHOD("update_user_curves", "parameters"),
                         &NBNativeVMExecutor::update_user_curves);
    ClassDB::bind_method(
        D_METHOD("execute", "parameters", "datasets", "count", "random_stream", "id_states", "packed_output"),
        &NBNativeVMExecutor::execute, DEFVAL(Variant()), DEFVAL(Dictionary()), DEFVAL(false));
    ClassDB::bind_method(D_METHOD("get_program"), &NBNativeVMExecutor::get_program);
    ClassDB::bind_method(D_METHOD("get_curves"), &NBNativeVMExecutor::get_curves);
    ClassDB::bind_method(D_METHOD("get_interfaces"), &NBNativeVMExecutor::get_interfaces);
    ClassDB::bind_method(D_METHOD("get_errors"), &NBNativeVMExecutor::get_errors);
    ClassDB::bind_method(D_METHOD("get_statistics"), &NBNativeVMExecutor::get_statistics);
    ClassDB::bind_method(D_METHOD("set_particle_context", "value"),
                         &NBNativeVMExecutor::set_particle_context);
    ClassDB::bind_method(D_METHOD("get_particle_context"), &NBNativeVMExecutor::get_particle_context);
    ClassDB::bind_method(D_METHOD("set_collision_context", "value"),
                         &NBNativeVMExecutor::set_collision_context);
    ClassDB::bind_method(D_METHOD("get_collision_context"), &NBNativeVMExecutor::get_collision_context);
    ClassDB::bind_method(D_METHOD("set_reader_scope", "value"), &NBNativeVMExecutor::set_reader_scope);
    ClassDB::bind_method(D_METHOD("get_reader_scope"), &NBNativeVMExecutor::get_reader_scope);
    ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "program", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
                 "", "get_program");
    ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "curves", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
                 "get_curves");
    ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "_interfaces", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
                 "get_interfaces");
    ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "errors", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
                 "get_errors");
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "particle_context", PROPERTY_HINT_RESOURCE_TYPE, "RefCounted",
                              PROPERTY_USAGE_NONE),
                 "set_particle_context", "get_particle_context");
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "reader_scope", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
                 "set_reader_scope", "get_reader_scope");
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "collision_context", PROPERTY_HINT_RESOURCE_TYPE,
                              "NBNativeCollisionWorld", PROPERTY_USAGE_NONE),
                 "set_collision_context", "get_collision_context");
}

TypedArray<String> NBNativeVMExecutor::validate_program(const Dictionary &d) {
    TypedArray<String> out;
    if (!uint_value(d.get("schema_version", Variant())) || int64_t(d.get("schema_version", 0)) != 1 ||
        d.get("available", Variant()).get_type() != Variant::BOOL ||
        d.get("complete", Variant()).get_type() != Variant::BOOL ||
        d.get("errors", Variant()).get_type() != Variant::ARRAY) {
        out.append("Malformed optimized VM program header.");
        return out;
    }
    if (!bool(d["available"]) || !bool(d["complete"])) {
        out.append("Optimized CPU program is unavailable or incomplete.");
        return out;
    }
    for (const char *key :
         {"temporary_register_count", "constant_register_count", "input_register_count",
          "output_register_count", "register_count", "source_byte_count", "trailing_done_padding",
          "constant_table_byte_size", "input_dataset_count", "output_dataset_count"})
        if (!uint_value(d.get(key, Variant())))
            out.append(String("Invalid VM count: ") + key);
    if (!out.is_empty())
        return out;
    if (integer(d, "register_count") > 65535 || integer(d, "input_dataset_count") > 256 ||
        integer(d, "output_dataset_count") > 256) {
        out.append("VM register/dataset count exceeds supported index space.");
        return out;
    }
    if (d.get("batch_layout", Variant()).get_type() != Variant::DICTIONARY)
        out.append("Invalid native VM batch layout.");
    else {
        Dictionary b = d["batch_layout"];
        if (!uint_value(b.get("overhead_bytes", Variant())) ||
            !uint_value(b.get("page_size_bytes", Variant())) || integer(b, "register_bytes") != 16 ||
            integer(b, "vector_width") != 4 || integer(b, "loop_count_alignment") != 4 ||
            b.get("has_random_instructions", Variant()).get_type() != Variant::BOOL)
            out.append("Invalid native VM batch layout.");
    }
    for (const char *key :
         {"constants", "inputs", "outputs", "external_functions", "instructions", "constant_buffers"})
        if (!table(d, key))
            out.append(String("Invalid VM table: ") + key);
    if (!out.is_empty())
        return out;
    Array cs = d["constants"], ins = d["inputs"], outs = d["outputs"], ext = d["external_functions"],
          instructions = d["instructions"];
    int temporary = integer(d, "temporary_register_count"), constant = integer(d, "constant_register_count"),
        input = integer(d, "input_register_count"), output = integer(d, "output_register_count"),
        input_start = temporary + constant, output_start = input_start + input * 2;
    if (integer(d, "register_count") != output_start + output || cs.size() != constant ||
        ins.size() != input || outs.size() != output)
        out.append("VM register regions/table sizes differ.");
    for (int n = 0; n < cs.size(); n++) {
        Dictionary row = cs[n];
        if (integer(row, "register", -1) != temporary + n ||
            !uint_value(row.get("constant_word", Variant())) ||
            int64_t(row.get("constant_word", 0)) * 4 >= int64_t(d["constant_table_byte_size"]))
            out.append("Invalid VM constant address.");
        String type = row.get("type", "");
        String buffer = row.get("buffer", "");
        if (type != "float32" && type != "int32")
            out.append("Unsupported VM constant type.");
        if (row.get("parameter", Variant()).get_type() != Variant::STRING ||
            row.get("previous", Variant()).get_type() != Variant::BOOL ||
            !uint_value(row.get("component", Variant())) ||
            (buffer != "global" && buffer != "system" && buffer != "owner" && buffer != "emitter" &&
             buffer != "external" && buffer != "literals"))
            out.append("Unbound VM constant.");
        if (buffer == "literals" && !scalar_value(row.get("value", Variant()), type == "int32"))
            out.append("Invalid typed VM literal.");
    }
    for (int direction = 0; direction < 2; direction++) {
        Array rows = direction ? outs : ins;
        for (int n = 0; n < rows.size(); n++) {
            Dictionary row = rows[n];
            String type = row.get("type", "");
            if (integer(row, "register", -1) != (direction ? output_start : input_start) + n ||
                !uint_value(row.get("dataset", Variant())) ||
                integer(row, "dataset") >=
                    integer(d, direction ? "output_dataset_count" : "input_dataset_count") ||
                !uint_value(row.get("component", Variant())) || integer(row, "component") > 65535 ||
                (type != "float32" && type != "int32"))
                out.append("Invalid/unsupported VM dataset mapping.");
            if (!direction && (integer(row, "base_register", -1) != input_start + input + n ||
                               row.get("no_advance", Variant()).get_type() != Variant::BOOL))
                out.append("Invalid VM input base mapping.");
        }
    }
    for (int n = 0; n < ext.size(); n++) {
        Dictionary row = ext[n];
        if (integer(row, "index", -1) != n || !uint_value(row.get("num_inputs", Variant())) ||
            !uint_value(row.get("num_outputs", Variant())))
            out.append("Invalid VM external signature.");
    }
    int64_t offset = 0;
    bool done = false;
    for (int n = 0; n < instructions.size(); n++) {
        Dictionary row = instructions[n];
        String op = row.get("op", "");
        if (done || op.is_empty() || !uint_value(row.get("source_offset", Variant())) ||
            int64_t(row.get("source_offset", 0)) != offset ||
            !uint_value(row.get("source_size", Variant())) || integer(row, "source_size") < 1) {
            out.append("Invalid VM instruction order or extent.");
            break;
        }
        offset += int64_t(row["source_size"]);
        if (row.has("dataset") &&
            (!uint_value(row["dataset"]) || integer(row, "dataset") >= integer(d, "output_dataset_count")))
            out.append("VM instruction dataset exceeds output table.");
        bool arrays = true;
        for (const char *key : {"inputs", "outputs"}) {
            if (row.get(key, Variant()).get_type() != Variant::ARRAY) {
                out.append("Missing VM instruction operands.");
                arrays = false;
                continue;
            }
            Array operands = row[key];
            for (int j = 0; j < operands.size(); j++)
                if (!uint_value(operands[j]) ||
                    (int64_t(operands[j]) >= integer(d, "register_count") &&
                     !(op == "external_func_call" && int64_t(operands[j]) == 65535)))
                    out.append("Invalid VM register address.");
        }
        if (!arrays)
            continue;
        Array a = row["inputs"], b = row["outputs"];
        int kind = kind_for(op);
        if (kind == Primitive) {
            auto info = nbvm::find_op(op.utf8().get_data());
            if (info.op == nbvm::Op::Invalid)
                out.append("Unsupported optimized CPU opcode: " + op);
            else if (a.size() != info.inputs || b.size() != info.outputs)
                out.append("Invalid VM opcode arity: " + op);
        } else if (kind == ExternalCall) {
            int f = integer(row, "function", -1);
            if (!uint_value(row.get("function", Variant())) || f < 0 || f >= ext.size())
                out.append("Invalid external function index.");
            else {
                Dictionary signature = ext[f];
                if (a.size() != integer(signature, "num_inputs") ||
                    b.size() != integer(signature, "num_outputs"))
                    out.append("External function arity mismatch.");
            }
        } else {
            int expected_in = 0, expected_out = 0;
            switch (kind) {
            case Done:
                break;
            case AcquireIndex:
                expected_in = 1;
                break;
            case Output:
                expected_in = int(a.size());
                expected_out = expected_in;
                break;
            case ExecIndex:
            case ExecIndexF:
                expected_out = 1;
                break;
            case ExecIndexAdd:
            case Random:
                expected_in = 1;
                expected_out = 1;
                break;
            case RandomAdd:
                expected_in = 2;
                expected_out = 1;
                break;
            case Random2x:
            case SinCos:
                expected_in = 1;
                expected_out = 2;
                break;
            case AcquireId:
                expected_out = 2;
                break;
            case UpdateId:
                expected_in = 2;
                break;
            }
            if (a.size() != expected_in || b.size() != expected_out)
                out.append("Invalid special opcode arity: " + op);
        }
        if (kind == Done) {
            done = true;
            if (integer(row, "source_size") != 1)
                out.append("Malformed VM terminator.");
        }
    }
    if (!done || integer(d, "trailing_done_padding") != 8 || offset + 8 != int64_t(d["source_byte_count"]) ||
        !Array(d["errors"]).is_empty() || d.get("semantic_roundtrip_matches", false) != Variant(true))
        out.append("Invalid complete VM termination or native errors.");
    return out;
}

int NBNativeVMExecutor::chunk_capacity(const Dictionary &source, int count) {
    Dictionary layout = source.get("batch_layout", Dictionary());
    int64_t available = int64_t(layout.get("page_size_bytes", 0)) - int64_t(layout.get("overhead_bytes", 0));
    if (count < 0 || available <= 0)
        return 0;
    int64_t loops = std::max<int64_t>((int64_t(count) + 3) >> 2, 1),
            loop_bytes = 16 * int64_t(source.get("temporary_register_count", 0)) +
                         int64_t(source.get("output_dataset_count", 0)),
            total = ((loops + 3) & ~int64_t(3)) * loop_bytes;
    int64_t chunks = available < total ? (total + available - 1) / available : 1;
    return int(((loops + chunks - 1) / chunks) * 4);
}
namespace {
Variant component_value(Variant value, const Variant &type, int component, bool particle_value) {
    if (particle_value) {
        switch (value.get_type()) {
            case Variant::BOOL:
                return component == 0 ? Variant(bool(value) ? -1 : 0) : Variant();
            case Variant::VECTOR2:
            case Variant::VECTOR3:
            case Variant::VECTOR4:
            case Variant::COLOR:
            case Variant::QUATERNION: {
                bool valid = false, out_of_bounds = false;
                auto part = value.get_indexed(component, valid, out_of_bounds);
                return valid && !out_of_bounds ? part : Variant();
            }
            default: break;
        }
    }
    if (value.get_type() == Variant::DICTIONARY) {
        Dictionary d = value;
        value = d.get(type, Variant());
    }
    if (value.get_type() == Variant::INT || value.get_type() == Variant::FLOAT ||
        value.get_type() == Variant::STRING)
        return component == 0 ? value : Variant();
    if (value.get_type() == Variant::ARRAY) {
        Array a = value;
        return component < a.size() ? a[component] : Variant();
    }
    if (value.get_type() == Variant::PACKED_FLOAT32_ARRAY) {
        PackedFloat32Array a = value;
        return component < a.size() ? Variant(a[component]) : Variant();
    }
    if (value.get_type() == Variant::PACKED_FLOAT64_ARRAY) {
        PackedFloat64Array a = value;
        return component < a.size() ? Variant(a[component]) : Variant();
    }
    if (value.get_type() == Variant::PACKED_INT32_ARRAY) {
        PackedInt32Array a = value;
        return component < a.size() ? Variant(a[component]) : Variant();
    }
    if (value.get_type() == Variant::PACKED_INT64_ARRAY) {
        PackedInt64Array a = value;
        return component < a.size() ? Variant(a[component]) : Variant();
    }
    return Variant();
}

} // namespace
Variant NBNativeVMExecutor::parameter_component(const Dictionary &row, const Dictionary &parameters) {
    if (row.get("buffer", "") == Variant("literals"))
        return row.get("value", Variant());
    Dictionary frame =
        parameters.get(bool(row.get("previous", false)) ? "previous" : "current", Dictionary());
    String name = row.get("parameter", "");
    Variant value;
    bool found = NBNativeUserParameters::lookup_user_parameter(frame, name, value);
    if (!found) {
        Dictionary base = frame.get("_nb_shared_base", Dictionary());
        if (!base.is_empty()) {
            found = NBNativeUserParameters::lookup_user_parameter(base, name, value);
            if (!found && base.has("_nb_system_layout")) {
                Ref<NBNativeVMDataset> layout = base["_nb_system_layout"];
                if (layout.is_valid())
                    found = layout->read_flat_value(base["_nb_system_packed"], name, value);
            }
        }
    }
    if (!found)
        return Variant();
    int component = integer(row, "component");
    return component_value(value, row.get("type", ""), component, false);
}

TypedArray<String> NBNativeVMExecutor::configure(const Dictionary &source, const Array &data_interfaces,
                                                 const Dictionary &parameters) {
    struct CachedVMProgram {
        Dictionary retained_source;
        TypedArray<String> validation_errors;
        std::vector<Instruction> code;
        std::vector<Binding> constants, inputs, outputs;
    };
    static std::mutex vm_cache_mutex;
    static std::unordered_map<uint64_t, CachedVMProgram> vm_program_cache;
    if (source.is_empty() && data_interfaces.is_empty() && parameters.has("__nb_clear_vm_cache__")) {
        std::lock_guard<std::mutex> guard(vm_cache_mutex);
        vm_program_cache.clear();
        return TypedArray<String>();
    }
    program.clear();
    curves.clear();
    code.clear();
    constants.clear();
    inputs.clear();
    outputs.clear();
    external.clear();
    auto dict_identity = [](const Dictionary &d) -> uint64_t {
        uint64_t ptr_val = 0;
        std::memcpy(&ptr_val, d._native_ptr(), sizeof(uint64_t));
        return ptr_val;
    };
    const bool saved_mode = NBNativeEffectRevision::current_revision != nullptr && !source.is_empty();
    interfaces = saved_mode ? data_interfaces : data_interfaces.duplicate(true);
    if (saved_mode) {
        const uint64_t src_id = dict_identity(source);
        bool cache_hit = false;
        {
            std::lock_guard<std::mutex> guard(vm_cache_mutex);
            auto found = vm_program_cache.find(src_id);
            if (found != vm_program_cache.end()) {
                errors = found->second.validation_errors.duplicate();
                if (!errors.is_empty())
                    return errors.duplicate();
                program = found->second.retained_source;
                constants = found->second.constants;
                inputs = found->second.inputs;
                outputs = found->second.outputs;
                code = found->second.code;
                cache_hit = true;
            }
        }
        if (cache_hit) {
            bind_external(parameters);
            register_reader_fields(get_particle_context());
            if (!errors.is_empty())
                program.clear();
            return errors.duplicate();
        }
    }
    errors = validate_program(source);
    if (!errors.is_empty()) {
        if (saved_mode) {
            std::lock_guard<std::mutex> guard(vm_cache_mutex);
            if (vm_program_cache.size() >= 512)
                vm_program_cache.clear();
            vm_program_cache[dict_identity(source)] = {source, errors.duplicate(), {}, {}, {}, {}};
        }
        return errors.duplicate();
    }
    program = saved_mode ? source : source.duplicate(true);
    auto map = [&](const char *name, std::vector<Binding> &target) {
        Array rows = program[name];
        target.reserve(size_t(rows.size()));
        for (int n = 0; n < rows.size(); n++) {
            Dictionary row = rows[n];
            Binding b;
            b.reg = integer(row, "register");
            b.base = integer(row, "base_register");
            b.dataset = integer(row, "dataset");
            b.component = integer(row, "component");
            b.integer = row.get("type", "") == Variant("int32");
            b.broadcast = bool(row.get("no_advance", false));
            if (&target == &constants) {
                b.name = row["parameter"];
                b.name_str = b.name;
                b.name_sn = StringName(b.name_str);
                b.is_user = b.name_str.begins_with("User.");
                if (b.is_user) {
                    b.lower_name = b.name_str.to_lower();
                    b.prefix_kind = 0;
                } else if (b.name_str.begins_with("Engine.Owner.") || b.name_str.begins_with("Engine.System.") ||
                           b.name_str == "Engine.DeltaTime" || b.name_str == "Engine.WorldDeltaTime" ||
                           b.name_str == "Engine.QualityLevel" || b.name_str == "Engine.Time" ||
                           b.name_str == "Engine.RealTime" || b.name_str == "Engine.InverseDeltaTime") {
                    b.prefix_kind = 1;
                } else if (b.name_str.begins_with("Emitter.") || b.name_str.begins_with("Engine.Emitter.")) {
                    b.prefix_kind = 2;
                } else if (b.name_str.begins_with("System.")) {
                    b.prefix_kind = 3;
                } else {
                    b.prefix_kind = 4;
                }
                b.type = row["type"];
                b.previous = row["previous"];
                b.literal = row["buffer"] == Variant("literals");
                if (b.literal) b.literal_word = word(row["value"], b.integer);
            }
            target.push_back(b);
        }
    };
    map("constants", constants);
    map("inputs", inputs);
    map("outputs", outputs);
    Array instructions = program["instructions"];
    code.reserve(size_t(instructions.size()));
    for (int n = 0; n < instructions.size(); n++) {
        Dictionary row = instructions[n];
        String name = row["op"];
        Instruction op;
        op.kind = kind_for(name);
        op.primitive = int(nbvm::find_op(name.utf8().get_data()).op);
        if (op.kind == Primitive) {
            op.kernel = nbvm::simd_kernel_for(nbvm::Op(op.primitive));
            if (!op.kernel)
                op.kernel = nbvm::kernel_for(nbvm::Op(op.primitive));
        }
        op.dataset = integer(row, "dataset");
        op.function = integer(row, "function");
        for (const char *key : {"inputs", "outputs"}) {
            Array a = row[key];
            auto &target = String(key) == "inputs" ? op.inputs : op.outputs;
            for (int j = 0; j < a.size(); j++)
                target.push_back(int(int64_t(a[j])));
        }
        code.push_back(std::move(op));
    }
    if (saved_mode) {
        std::lock_guard<std::mutex> guard(vm_cache_mutex);
        if (vm_program_cache.size() >= 512)
            vm_program_cache.clear();
        vm_program_cache[dict_identity(source)] = {program, errors.duplicate(), code, constants, inputs, outputs};
    }
    bind_external(parameters);
    register_reader_fields(get_particle_context());
    if (!errors.is_empty())
        program.clear();
    return errors.duplicate();
}
void NBNativeVMExecutor::clear_cache() {
    Ref<NBNativeVMExecutor> dummy;
    dummy.instantiate();
    Dictionary sentinel;
    sentinel["__nb_clear_vm_cache__"] = true;
    dummy->configure(Dictionary(), Array(), sentinel);
}
bool NBNativeVMExecutor::bind_external(const Dictionary &parameters) {
    uses_system_interfaces = false;
    has_parameter_dependent_externals = false;
    registers_verified = false;
    external.clear();
    curves.clear();
    Array functions = program.get("external_functions", Array());
    for (int index = 0; index < functions.size(); index++) {
        Dictionary function = functions[index], info;
        int matches = 0;
        for (int n = 0; n < interfaces.size(); n++) {
            if (interfaces[n].get_type() != Variant::DICTIONARY)
                continue;
            Dictionary candidate = interfaces[n];
            if (candidate.get("name", Variant()) == function.get("owner_name", Variant()) ||
                candidate.get("compile_name", Variant()) == function.get("owner_name", Variant())) {
                info = candidate;
                matches++;
            }
        }
        if (matches == 0 && function.get("owner_name", Variant()) == Variant("FastPathLibrary") &&
            function.get("name", Variant()) == Variant("FastMatrixToQuaternion")) {
            info["type"] = "FastPathLibrary";
            matches = 1;
        }
        if (matches != 1) {
            errors.append("Missing or ambiguous native external interface: " +
                          String(function.get("owner_name", "")));
            continue;
        }
        if (info.get("type", "") == Variant("NiagaraDataInterfaceUObjectPropertyReader") ||
            !curve_parameter_names(info, function.get("owner_name", "")).is_empty())
            has_parameter_dependent_externals = true;
        nbvm::ExternalBinding bound;
        if (!bound.bind(info, function, parameters, errors))
            continue;
        if (bound.writes_system_state() && !allow_system_interfaces) {
            errors.append("This scene interface requires a system instance.");
            continue;
        }
        uses_system_interfaces |= bound.writes_system_state();
        curves[index] = bound.metadata;
        external.push_back(std::move(bound));
    }
    const int in_ds_count = integer(program, "input_dataset_count");
    const int out_ds_count = integer(program, "output_dataset_count");
    cached_set_count = std::max(in_ds_count, out_ds_count);
    cached_temp_count = integer(program, "temporary_register_count");
    cached_reg_count = integer(program, "register_count");
    Dictionary bl = program.get("batch_layout", Dictionary());
    cached_batch_available = int64_t(bl.get("page_size_bytes", 0)) - int64_t(bl.get("overhead_bytes", 0));
    cached_batch_loop_bytes = 16 * int64_t(cached_temp_count) + int64_t(out_ds_count);
    cached_has_random = bool(bl.get("has_random_instructions", false));
    cached_uses_ids = false;
    for (const auto &op : code) {
        if (op.kind == AcquireId || op.kind == UpdateId) {
            cached_uses_ids = true;
            break;
        }
    }
    cached_pod_safe = errors.is_empty() && out_ds_count <= 1 && in_ds_count <= 2 && !uses_system_interfaces;
    if (cached_pod_safe) {
        for (const auto &b : outputs) {
            if (b.dataset != 0) {
                cached_pod_safe = false;
                break;
            }
        }
    }
    if (cached_pod_safe) {
        for (const auto &b : inputs) {
            if (b.dataset != 0 && b.dataset != 1) {
                cached_pod_safe = false;
                break;
            }
        }
    }
    if (cached_pod_safe) {
        for (const auto &b : external) {
            if (!b.is_pod_safe()) {
                cached_pod_safe = false;
                break;
            }
        }
    }
    if (cached_pod_safe) {
        for (const auto &op : code) {
            if ((op.kind == AcquireId || op.kind == UpdateId) && op.dataset != 0) {
                cached_pod_safe = false;
                break;
            }
        }
    }
    return errors.is_empty();
}
TypedArray<String> NBNativeVMExecutor::update_user_curves(const Dictionary &parameters) {
    if (!program.is_empty() && !has_parameter_dependent_externals && errors.is_empty())
        return TypedArray<String>();
    errors.clear();
    if (program.is_empty())
        errors.append("Configure a valid native program first.");
    else
        bind_external(parameters);
    return errors.duplicate();
}
Dictionary NBNativeVMExecutor::curve_table(const Dictionary &source, const Array &interfaces,
                                           const Dictionary &parameters) {
    Ref<NBNativeVMExecutor> vm;
    vm.instantiate();
    vm->program = source.duplicate(true);
    vm->interfaces = interfaces.duplicate(true);
    vm->bind_external(parameters);
    Dictionary result;
    result["errors"] = vm->errors;
    result["curves"] = vm->curves;
    return result;
}
TypedArray<String> NBNativeVMExecutor::curve_parameter_names(const Dictionary &info, const String &owner) {
    TypedArray<String> names;
    if (owner.begins_with("User."))
        names.append(owner);
    for (const char *key :
         {"name", "compile_name", "registered_parameter_map_read", "registered_parameter_map_write"}) {
        Variant value = info.get(key, Variant());
        if (value.get_type() == Variant::STRING) {
            String name = value;
            if (name.begins_with("User.") && !names.has(name))
                names.append(name);
        }
    }
    return names;
}
Array NBNativeVMExecutor::sample_curve(const Dictionary &curve, double time) {
    int width = integer(curve, "elements_per_sample");
    Dictionary function;
    function["name"] = width == 1   ? "SampleCurve"
                       : width == 2 ? "SampleVector2DCurve"
                       : width == 3 ? "SampleVectorCurve"
                                    : "SampleColorCurve";
    function["num_inputs"] = 1;
    function["num_outputs"] = width;
    function["owner_name"] = curve.get("name", "");
    Dictionary parameters;
    if (curve.has("runtime_curve"))
        parameters[curve.get("runtime_parameter", "")] = curve["runtime_curve"];
    nbvm::ExternalBinding binding;
    TypedArray<String> invalid;
    Array result;
    if (!binding.bind(curve, function, parameters, invalid))
        return result;
    nbvm::ExternalInputs words{};
    words[0] = nbvm::bits(float(time));
    nbvm::ExternalOutputs values{};
    binding.sample(words, Dictionary(), values);
    for (int n = 0; n < binding.width; n++)
        result.append(nbvm::number(values[n]));
    return result;
}

Dictionary NBNativeVMExecutor::execute(const Dictionary &parameters, const Array &datasets, int count,
                                       const Ref<NBNativeVMRandom> &random, const Dictionary &id_states,
                                       bool packed_output) {
    return execute_frame(parameters, datasets, count, random, id_states, packed_output, nullptr);
}
Dictionary NBNativeVMExecutor::execute_frame(const Dictionary &parameters, const Array &datasets, int count,
                                              const Ref<NBNativeVMRandom> &random, const Dictionary &id_states,
                                              bool packed_output, const Dictionary *particle_defaults) {
    auto start_time = std::chrono::steady_clock::now();
    last_output_packed = packed_output;
    Dictionary result;
    TypedArray<String> problems = errors.duplicate();
    Array result_sets, result_counts, result_indices;
    result["errors"] = problems;
    result["datasets"] = result_sets;
    result["dataset_counts"] = result_counts;
    result["dataset_indices"] = result_indices;
    result["max_instances_per_chunk"] = 0;
    auto fail = [&](const String &message) -> Dictionary {
        problems.append(message);
        result["errors"] = problems;
        return result;
    };
    if (program.is_empty())
        return fail("Configure a supported optimized CPU program first.");
    if (!problems.is_empty())
        return result;
    Ref<NBNativeVMReaders> readers = get_particle_context();
    if (count > 0 && readers.is_null() && std::any_of(external.begin(), external.end(), [](const auto &b) {
            return b.kind == nbvm::ExternalBinding::Reader;
        }))
        return fail("Native particle readers require a native per-player context.");
    if (count > 0 && collision_context.is_null() &&
        std::any_of(external.begin(), external.end(),
                    [](const auto &b) { return b.kind == nbvm::ExternalBinding::Collision; }))
        return fail("Native collision programs require the player's shared Godot Jolt context.");
    int capacity = chunk_capacity(program, count);
    if (count < 0 || count > 1000000 || capacity <= 0)
        return fail("Invalid VM instance count or batch capacity.");
    if (int64_t(capacity) * integer(program, "temporary_register_count") > 134217728)
        return fail("VM temporary working set is too large.");
    Ref<NBNativeVMRandom> stream = random;
    Dictionary batch = program["batch_layout"];
    if (count > 0 && bool(batch["has_random_instructions"]) && stream.is_null()) {
        stream.instantiate();
        stream->initialize_runtime();
    }
    for (const auto &op : code)
        if (op.kind == AcquireId || op.kind == UpdateId) {
            Ref<NBNativeVMIDs> ids = id_states.get(op.dataset, Variant());
            if (ids.is_null())
                return fail("Missing native persistent ID state.");
        }
    int set_count =
        std::max(integer(program, "input_dataset_count"), integer(program, "output_dataset_count"));
    struct Dataset {
        int offset = 0, count = 0;
        std::vector<Register> floats, ints;
        std::vector<int> indices;
    };
    std::vector<Dataset> sets(set_count);
    std::vector<Register> registers(integer(program, "register_count"));
    int padded = ((count + 3) & ~3) + 4;
    for (int n = 0; n < set_count; n++) {
        if (n < datasets.size()) {
            if (datasets[n].get_type() != Variant::DICTIONARY)
                return fail("Invalid VM input dataset.");
            Dictionary d = datasets[n];
            if (!uint_value(d.get("instance_offset", 0)) || int64_t(d.get("instance_offset", 0)) > 1000000)
                return fail("Invalid VM dataset instance offset.");
            sets[n].offset = integer(d, "instance_offset");
        }
        result_counts.append(0);
        result_indices.append(Array());
    }
    const int temporary_count = integer(program, "temporary_register_count");
    size_t total_words = size_t(temporary_count) * size_t(capacity) + 4 * constants.size();
    for (const auto &binding : inputs) {
        int ds_offset = binding.dataset >= 0 && binding.dataset < set_count ? sets[binding.dataset].offset : 0;
        total_words += size_t(padded + ds_offset) + (binding.broadcast ? 4 : 0);
    }
    for (const auto &binding : outputs) {
        int ds_offset = binding.dataset >= 0 && binding.dataset < set_count ? sets[binding.dataset].offset : 0;
        total_words += size_t(padded + ds_offset);
    }
    if (word_pool.size() < total_words)
        word_pool.resize(total_words);
    if (total_words)
        std::memset(word_pool.data(), 0, total_words * sizeof(uint32_t));
    size_t pool_cursor = 0;
    auto storage = [&](size_t word_count, bool broadcast = false) -> Register {
        uint32_t *ptr = word_pool.data() + pool_cursor;
        pool_cursor += word_count;
        return {ptr, word_count, 0, broadcast};
    };
    for (int n = 0; n < temporary_count; ++n)
        registers[n] = storage(capacity);
    const Dictionary current = parameters.get("current", Dictionary());
    const Dictionary previous = parameters.get("previous", Dictionary());
    const Dictionary current_base = current.get("_nb_shared_base", Dictionary());
    const Dictionary previous_base = previous.get("_nb_shared_base", Dictionary());
    const bool has_cur_base = !current_base.is_empty();
    const bool has_prev_base = !previous_base.is_empty();
    const bool has_cur_user_lower = has_cur_base && current_base.has("_nb_user_lower");
    const bool has_prev_user_lower = has_prev_base && previous_base.has("_nb_user_lower");
    const Dictionary cur_user_lower = has_cur_user_lower ? Dictionary(current_base["_nb_user_lower"]) : Dictionary();
    const Dictionary prev_user_lower = has_prev_user_lower ? Dictionary(previous_base["_nb_user_lower"]) : Dictionary();
    Ref<NBNativeVMDataset> cur_sys_layout =
        has_cur_base && current_base.has("_nb_system_layout")
            ? Ref<NBNativeVMDataset>(current_base["_nb_system_layout"])
            : Ref<NBNativeVMDataset>();
    const Dictionary cur_sys_packed =
        cur_sys_layout.is_valid() ? Dictionary(current_base["_nb_system_packed"]) : Dictionary();
    Ref<NBNativeVMDataset> prev_sys_layout =
        has_prev_base && previous_base.has("_nb_system_layout")
            ? Ref<NBNativeVMDataset>(previous_base["_nb_system_layout"])
            : Ref<NBNativeVMDataset>();
    const Dictionary prev_sys_packed =
        prev_sys_layout.is_valid() ? Dictionary(previous_base["_nb_system_packed"]) : Dictionary();
    Register constant_words = storage(4 * constants.size(), true);
    size_t offset = 0;
    String last_const_name;
    bool last_const_prev = false;
    bool has_last_const = false;
    Variant last_const_value;
    for (const auto &binding : constants) {
        uint32_t bits = binding.literal_word;
        if (!binding.literal) {
            Variant value;
            if (has_last_const && last_const_prev == binding.previous && last_const_name == binding.name_str) {
                value = last_const_value;
            } else {
                bool found = false;
                const String &key_str = binding.name_str;
                // Fast O(1) exact-key lookup across all layers before any case-insensitive User.* lookup.
                if (binding.previous) {
                    if (previous.has(key_str)) { value = previous[key_str]; found = true; }
                    else if (has_prev_base && previous_base.has(key_str)) { value = previous_base[key_str]; found = true; }
                    else if (prev_sys_layout.is_valid() && prev_sys_layout->read_flat_value(prev_sys_packed, key_str, value)) { found = true; }
                    else if (current.has(key_str)) { value = current[key_str]; found = true; }
                    else if (has_cur_base && current_base.has(key_str)) { value = current_base[key_str]; found = true; }
                    else if (cur_sys_layout.is_valid() && cur_sys_layout->read_flat_value(cur_sys_packed, key_str, value)) { found = true; }
                } else {
                    if (current.has(key_str)) { value = current[key_str]; found = true; }
                    else if (has_cur_base && current_base.has(key_str)) { value = current_base[key_str]; found = true; }
                    else if (cur_sys_layout.is_valid() && cur_sys_layout->read_flat_value(cur_sys_packed, key_str, value)) { found = true; }
                }
                if (!found && binding.is_user) {
                    if (binding.previous) {
                        if (has_prev_user_lower) {
                            if (prev_user_lower.has(binding.lower_name)) {
                                value = prev_user_lower[binding.lower_name];
                                found = true;
                            }
                        } else {
                            found = NBNativeUserParameters::lookup_user_parameter(previous, key_str, value);
                            if (!found && has_prev_base)
                                found = NBNativeUserParameters::lookup_user_parameter(previous_base, key_str, value);
                        }
                        if (!found) {
                            if (has_cur_user_lower) {
                                if (cur_user_lower.has(binding.lower_name)) {
                                    value = cur_user_lower[binding.lower_name];
                                    found = true;
                                }
                            } else {
                                found = NBNativeUserParameters::lookup_user_parameter(current, key_str, value);
                                if (!found && has_cur_base)
                                    found = NBNativeUserParameters::lookup_user_parameter(current_base, key_str, value);
                            }
                        }
                    } else {
                        if (has_cur_user_lower) {
                            if (cur_user_lower.has(binding.lower_name)) {
                                value = cur_user_lower[binding.lower_name];
                                found = true;
                            }
                        } else {
                            found = NBNativeUserParameters::lookup_user_parameter(current, key_str, value);
                            if (!found && has_cur_base)
                                found = NBNativeUserParameters::lookup_user_parameter(current_base, key_str, value);
                        }
                    }
                }
                if (!found && particle_defaults) {
                    if (particle_defaults->has(key_str)) {
                        value = (*particle_defaults)[key_str];
                        found = true;
                    } else if (binding.is_user) {
                        NBNativeUserParameters::lookup_user_parameter(*particle_defaults, key_str, value);
                    }
                }
                last_const_name = key_str;
                last_const_prev = binding.previous;
                last_const_value = value;
                has_last_const = true;
            }
            value = component_value(value, binding.type, binding.component, particle_defaults != nullptr);
            if (value.get_type() == Variant::NIL || !scalar_value(value, binding.integer))
                return fail("Missing or invalid CPU parameter: " + String(binding.name));
            bits = word(value, binding.integer);
        }
        std::fill_n(constant_words.words + offset, 4, bits);
        registers[binding.reg] = {constant_words.words, constant_words.size, offset, true};
        offset += 4;
    }
    for (const auto &binding : inputs) {
        if (binding.dataset >= datasets.size())
            return fail("Missing VM input dataset.");
        Dictionary d = datasets[binding.dataset];
        Array columns = d.get(binding.integer ? "int32" : "float32", Array());
        int offset = sets[binding.dataset].offset;
        if (binding.component >= columns.size())
            return fail("Missing VM input column.");
        Variant column = columns[binding.component];
        Register reg = storage(padded + offset);
        int required = offset + (binding.broadcast ? 1 : count);
        if (!binding.integer && column.get_type() == Variant::PACKED_FLOAT32_ARRAY) {
            PackedFloat32Array values = column;
            if (values.size() < required)
                return fail("Short packed VM input column.");
            size_t copied = std::min<size_t>(values.size(), reg.size);
            if (copied)
                std::memcpy(reg.words, values.ptr(), copied * sizeof(uint32_t));
        } else if (binding.integer && column.get_type() == Variant::PACKED_INT32_ARRAY) {
            PackedInt32Array values = column;
            if (values.size() < required)
                return fail("Short packed VM input column.");
            size_t copied = std::min<size_t>(values.size(), reg.size);
            if (copied)
                std::memcpy(reg.words, values.ptr(), copied * sizeof(uint32_t));
        } else if (column.get_type() == Variant::ARRAY) {
            Array values = column;
            if (values.size() < required)
                return fail("Short VM input column.");
            for (int n = 0; n < std::min<int64_t>(values.size(), int64_t(reg.size)); n++) {
                if (!scalar_value(values[n], binding.integer))
                    return fail("Invalid typed VM input scalar.");
                reg.words[n] = word(values[n], binding.integer);
            }
        } else {
            return fail("VM column requires Array or matching PackedFloat32Array/PackedInt32Array.");
        }
        reg.offset = offset;
        if (binding.broadcast) {
            auto broadcast = storage(4, true);
            std::fill_n(broadcast.words, broadcast.size, reg.words[offset]);
            reg = broadcast;
        }
        registers[binding.reg] = reg;
        registers[binding.base] = reg;
    }
    for (const auto &binding : outputs) {
        auto &columns = binding.integer ? sets[binding.dataset].ints : sets[binding.dataset].floats;
        if (binding.component == 65535) {
            registers[binding.reg] = storage(padded + sets[binding.dataset].offset);
            registers[binding.reg].offset = sets[binding.dataset].offset;
            continue;
        }
        if (size_t(binding.component) >= columns.size())
            columns.resize(size_t(binding.component) + 1);
        if (!columns[binding.component].words)
            columns[binding.component] = storage(padded + sets[binding.dataset].offset);
        registers[binding.reg] = columns[binding.component];
        registers[binding.reg].offset = sets[binding.dataset].offset;
    }
    // Reject reads/writes to unmapped registers before entering the native loop.
    if (!registers_verified) {
        for (const auto &op : code) {
            for (size_t n = 0; n < op.inputs.size(); n++) {
                int r = op.inputs[n];
                if (r == 65535) {
                    if (op.kind != ExternalCall ||
                        !external[op.function].has_instance_pointer() ||
                        n != 0)
                        return fail("Invalid ignored external input register.");
                } else if (!registers[r].words)
                    return fail("VM reads an unbound register.");
            }
            for (int r : op.outputs)
                if (r != 65535 && (!registers[r].words || registers[r].broadcast))
                    return fail("VM writes an unbound or constant register.");
        }
        registers_verified = true;
    }
    for (int start = 0; start < count; start += capacity) {
        int actual = std::min(capacity, count - start), lanes = (actual + 3) & ~3;
        std::vector<uint32_t> interface_counters;
        uint32_t interface_stream = 0;
        std::vector<std::vector<int>> masks(set_count);
        std::vector<bool> acquired(set_count, false);
        for (const auto &b : inputs)
            if (!b.broadcast)
                registers[b.reg].offset = sets[b.dataset].offset + start;
        for (const auto &b : outputs)
            registers[b.reg].offset = sets[b.dataset].offset + sets[b.dataset].count;
        for (const auto &op : code) {
            if (op.kind == Done)
                break;
            if (op.kind == AcquireIndex) {
                auto &mask = masks[op.dataset];
                mask.clear();
                for (int lane = 0; lane < actual; lane++)
                    if (registers[op.inputs[0]].read(lane) & 0x80000000u)
                        mask.push_back(lane);
                acquired[op.dataset] = true;
            } else if (op.kind == Output) {
                if (!acquired[op.dataset])
                    return fail("VM output before acquireindex.");
                for (size_t col = 0; col < op.inputs.size(); col++)
                    compact(registers[op.inputs[col]], registers[op.outputs[col]], masks[op.dataset], actual);
            } else if (op.kind == ExecIndex || op.kind == ExecIndexF || op.kind == ExecIndexAdd) {
                for (int lane = 0; lane < lanes; lane++) {
                    uint32_t index = uint32_t(lane + (lanes > 4 ? start : 0));
                    uint32_t value = op.kind == ExecIndexF ? nbvm::bits(float(index)) : index;
                    if (op.kind == ExecIndexAdd)
                        value += registers[op.inputs[0]].read(lane);
                    registers[op.outputs[0]].write(lane, value);
                }
            } else if (op.kind == AcquireId) {
                Ref<NBNativeVMIDs> ids = id_states[op.dataset];
                String id_error;
                Register &out0 = registers[op.outputs[0]], &out1 = registers[op.outputs[1]];
                if (!ids->acquire_native(actual, out0.words + out0.offset, out1.words + out1.offset, id_error))
                    return fail(id_error);
            } else if (op.kind == UpdateId) {
                if (!acquired[op.dataset])
                    return fail("Persistent ID update before acquireindex.");
                Ref<NBNativeVMIDs> ids = id_states[op.dataset];
                const Register &in0 = registers[op.inputs[0]];
                if (!in0.broadcast) {
                    String id_error;
                    if (!ids->update_native(in0.words + in0.offset, actual, masks[op.dataset],
                                            sets[op.dataset].offset + sets[op.dataset].count, id_error))
                        return fail(id_error);
                } else {
                    Array values, kept;
                    for (int lane = 0; lane < actual; lane++)
                        values.append(nbvm::signed_word(in0.read(lane)));
                    for (int n : masks[op.dataset])
                        kept.append(n);
                    auto invalid = ids->update(values, kept, sets[op.dataset].offset + sets[op.dataset].count);
                    if (!invalid.is_empty())
                        return fail(invalid[0]);
                }
            } else if (op.kind == Random || op.kind == RandomAdd || op.kind == Random2x) {
                for (int group = 0; group < lanes; group += 4) {
                    std::array<uint32_t, 4> a{}, b{};
                    if (stream.is_null() || !stream->next(a) || (op.kind == Random2x && !stream->next(b)))
                        return fail("Native random state is not initialized.");
                    for (int lane = 0; lane < 4; lane++) {
                        uint32_t multiplier = registers[op.inputs[0]].read(group + lane),
                                 value = nbvm::VectorMultiply(nbvm::bits(float(a[lane] >> 9) / 8388608.f),
                                                              multiplier);
                        if (op.kind == RandomAdd)
                            value = nbvm::VectorAdd(value, registers[op.inputs[1]].read(group + lane));
                        registers[op.outputs[0]].write(group + lane, value);
                        if (op.kind == Random2x)
                            registers[op.outputs[1]].write(
                                group + lane, nbvm::VectorMultiply(
                                                  nbvm::bits(float(b[lane] >> 9) / 8388608.f), multiplier));
                    }
                }
            } else if (op.kind == ExternalCall) {
                if (op.function >= int(external.size()))
                    return fail("Unbound native external function.");
                const auto &binding = external[op.function];
                Dictionary reader_data;
                std::optional<nbvm::SkeletalQuery> skeleton;
                if (binding.kind == nbvm::ExternalBinding::Reader)
                    reader_data = readers->source(binding.metadata, reader_scope);
                else if (binding.kind == nbvm::ExternalBinding::SkeletalQuery) {
                    if (interface_counters.empty()) {
                        interface_counters.resize(actual, 0);
                        interface_stream = uint32_t(std::chrono::steady_clock::now().time_since_epoch().count());
                    }
                    skeleton.emplace().prepare(binding, current, previous);
                }
                else if (binding.kind == nbvm::ExternalBinding::CameraQuery) {
                    if (current.has("@nb_camera_properties"))
                        reader_data["@nb_camera_properties"] = current["@nb_camera_properties"];
                    else if (has_cur_base && current_base.has("@nb_camera_properties"))
                        reader_data["@nb_camera_properties"] = current_base["@nb_camera_properties"];
                }
                for (int lane = 0; lane < actual; lane++) {
                    nbvm::ExternalInputs operands{};
                    for (size_t n = binding.has_instance_pointer() ? 1 : 0;
                         n < op.inputs.size(); n++)
                        operands[n] = registers[op.inputs[n]].read(lane);
                    nbvm::ExternalOutputs values{};
                    if (skeleton) {
                        skeleton->sample(operands, values, interface_counters[lane], interface_stream);
                    } else if (binding.kind == nbvm::ExternalBinding::Collision) {
                        if (!binding.collide(operands, *collision_context.ptr(), reader_scope, values))
                            return fail(collision_context->get_error());
                    } else if (binding.writes_system_state()) {
                        if (count != 1) return fail("Scene interface requires a single system instance.");
                        binding.control_volume(operands, system_interfaces, values);
                    } else
                        binding.sample(operands, reader_data, values);
                    for (int c = 0; c < binding.width; c++)
                        if (op.outputs[c] != 65535)
                            registers[op.outputs[c]].write(lane, values[c]);
                }
            } else if (op.kind == Primitive) {
                std::array<nbvm::KernelRead, 5> source{};
                std::array<uint32_t *, 2> target{};
                for (size_t n = 0; n < op.inputs.size(); n++) {
                    const auto &reg = registers[op.inputs[n]];
                    size_t required = reg.broadcast ? 1 : size_t(lanes);
                    if (reg.offset > reg.size || required > reg.size - reg.offset)
                        return fail("VM kernel input extent exceeds native storage.");
                    source[n] = {reg.words + reg.offset, reg.broadcast};
                }
                for (size_t n = 0; n < op.outputs.size(); n++) {
                    auto &reg = registers[op.outputs[n]];
                    if (reg.offset > reg.size || size_t(lanes) > reg.size - reg.offset)
                        return fail("VM kernel output extent exceeds native storage.");
                    target[n] = reg.words + reg.offset;
                }
                if (!op.kernel)
                    return fail("VM scalar kernel was not compiled.");
                op.kernel(source, target, lanes);
            } else {
                for (int lane = 0; lane < lanes; lane++) {
                    std::array<uint32_t, 5> operands{};
                    for (size_t n = 0; n < op.inputs.size(); n++)
                        operands[n] = registers[op.inputs[n]].read(lane);
                    if (op.kind == SinCos) {
                        registers[op.outputs[0]].write(lane, nbvm::VectorSin(operands[0]));
                        registers[op.outputs[1]].write(lane, nbvm::VectorCos(operands[0]));
                    } else {
                        uint32_t value = nbvm::scalar(nbvm::Op(op.primitive), operands);
                        for (int out : op.outputs)
                            registers[out].write(lane, value);
                    }
                }
            }
        }
        for (int n = 0; n < set_count; n++)
            if (acquired[n]) {
                sets[n].count += int(masks[n].size());
                for (int lane : masks[n])
                    sets[n].indices.push_back(start + lane);
            }
    }
    for (int n = 0; n < set_count; n++) {
        Dictionary output;
        for (int kind = 0; kind < 2; kind++) {
            Array columns;
            auto &source = kind ? sets[n].ints : sets[n].floats;
            if (!source.empty()) {
                columns.resize(int64_t(source.size()));
                for (size_t ci = 0; ci < source.size(); ++ci) {
                    const Register &reg = source[ci];
                    if (!reg.words) {
                        columns[int64_t(ci)] = Array();
                        continue;
                    }
                    if (packed_output) {
                        if (kind) {
                            PackedInt32Array values;
                            values.resize(sets[n].count);
                            if (sets[n].count)
                                std::memcpy(values.ptrw(), reg.words + sets[n].offset,
                                            sets[n].count * sizeof(uint32_t));
                            columns[int64_t(ci)] = values;
                        } else {
                            PackedFloat32Array values;
                            values.resize(sets[n].count);
                            if (sets[n].count)
                                std::memcpy(values.ptrw(), reg.words + sets[n].offset,
                                            sets[n].count * sizeof(uint32_t));
                            columns[int64_t(ci)] = values;
                        }
                    } else {
                        Array values;
                        values.resize(sets[n].count);
                        for (int row = 0; row < sets[n].count; row++) {
                            uint32_t v = reg.words[sets[n].offset + row];
                            values[row] = kind ? Variant(nbvm::signed_word(v)) : Variant(nbvm::number(v));
                        }
                        columns[int64_t(ci)] = values;
                    }
                }
            }
            output[kind ? "int32" : "float32"] = columns;
        }
        result_sets.append(output);
        result_counts[n] = sets[n].count;
        Array indices;
        for (int index : sets[n].indices)
            indices.append(index);
        result_indices[n] = indices;
    }
    result["max_instances_per_chunk"] = capacity;
    last_execute_usec =
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start_time).count();
    executions++;
    return result;
}
Dictionary NBNativeVMExecutor::get_statistics() const {
    Dictionary d;
    d["native_execution"] = true;
    d["packed_output"] = last_output_packed;
    d["requires_collision"] = std::any_of(external.begin(), external.end(), [](const auto &b) {
        return b.kind == nbvm::ExternalBinding::Collision;
    });
    d["executions"] = executions;
    d["last_execute_usec"] = last_execute_usec;
    d["compiled_instructions"] = int64_t(code.size());
    d["registered_scalar_opcodes"] = 150;
    d["configured"] = !program.is_empty() && errors.is_empty();
    return d;
}

void NBNativeVMExecutor::bake_default_constants(const Dictionary &defaults, std::vector<uint32_t> &out_words,
                                                std::vector<uint8_t> &out_has) const {
    out_words.assign(constants.size(), 0);
    out_has.assign(constants.size(), 0);
    for (size_t ci = 0; ci < constants.size(); ++ci) {
        const auto &binding = constants[ci];
        if (binding.literal)
            continue;
        Variant value;
        bool found = false;
        if (defaults.has(binding.name_str)) {
            value = defaults[binding.name_str];
            found = true;
        } else if (binding.is_user) {
            found = NBNativeUserParameters::lookup_user_parameter(defaults, binding.name_str, value);
        }
        if (!found)
            continue;
        value = component_value(value, binding.type, binding.component, true);
        if (value.get_type() != Variant::NIL && scalar_value(value, binding.integer)) {
            out_words[ci] = word(value, binding.integer);
            out_has[ci] = 1;
        }
    }
}

bool NBNativeVMExecutor::prepare_pod_job(NBVMPodJob &job, const Dictionary &parameters, const Dictionary &ds0,
                                         int count, int ds0_offset, const Ref<NBNativeVMRandom> &random,
                                         NBNativeVMIDs *ids_ptr, const Dictionary *particle_defaults,
                                         String &out_error, const std::vector<uint32_t> *baked_default_words,
                                         const std::vector<uint8_t> *baked_has_default,
                                         const std::vector<uint32_t> *ds1_inline_words,
                                         const std::shared_ptr<NBRawPodColumns> *raw_ds0) {
    if (!is_pod_parallel_safe()) {
        out_error = "Executor is not POD parallel safe.";
        return false;
    }
    int cap = chunk_capacity_fast(count);
    if (count < 0 || count > 1000000 || cap <= 0 || int64_t(cap) * cached_temp_count > 134217728) {
        out_error = "Invalid VM instance count or batch capacity.";
        return false;
    }
    if (cached_uses_ids && !ids_ptr) {
        out_error = "Missing native persistent ID state.";
        return false;
    }
    if (!registers_verified) {
        for (const auto &op : code) {
            if (op.kind == Primitive && !op.kernel) {
                out_error = "VM scalar kernel was not compiled.";
                return false;
            }
            for (size_t n = 0; n < op.inputs.size(); n++) {
                int r = op.inputs[n];
                if (r == 65535) {
                    if (op.kind != ExternalCall || !external[op.function].has_instance_pointer() || n != 0) {
                        out_error = "Invalid ignored external input register.";
                        return false;
                    }
                } else if (r < 0 || r >= cached_reg_count) {
                    out_error = "VM reads an unbound register.";
                    return false;
                }
            }
            for (int r : op.outputs) {
                if (r != 65535 && (r < 0 || r >= cached_reg_count)) {
                    out_error = "VM writes an unbound register.";
                    return false;
                }
            }
        }
        registers_verified = true;
    }
    job.executor = this;
    job.ids = ids_ptr;
    job.count = count;
    job.temporary_count = cached_temp_count;
    job.register_count = cached_reg_count;
    job.capacity = cap;
    job.ds0_offset = ds0_offset;
    job.ok = true;
    job.error_msg = nullptr;
    job.out_count = 0;
    job.out_indices.clear();
    job.use_inline_random = false;
    if (count > 0 && cached_has_random) {
        if (random.is_valid()) {
            job.retained_random = random;
            job.random = job.retained_random.ptr();
        } else {
            NBNativeVMRandom::initialize_runtime_pod(job.inline_rand_words, job.inline_rand_counters);
            job.use_inline_random = true;
            job.random = nullptr;
        }
    } else {
        job.random = random.ptr();
    }
    const Dictionary current = parameters.get("current", Dictionary());
    const Dictionary previous = parameters.get("previous", Dictionary());
    const Dictionary current_base = current.get("_nb_shared_base", Dictionary());
    const Dictionary previous_base = previous.get("_nb_shared_base", Dictionary());
    const bool has_cur_base = !current_base.is_empty();
    const bool has_prev_base = !previous_base.is_empty();
    const bool has_cur_user_lower = has_cur_base && current_base.has("_nb_user_lower");
    const bool has_prev_user_lower = has_prev_base && previous_base.has("_nb_user_lower");
    const Dictionary cur_user_lower = has_cur_user_lower ? Dictionary(current_base["_nb_user_lower"]) : Dictionary();
    const Dictionary prev_user_lower = has_prev_user_lower ? Dictionary(previous_base["_nb_user_lower"]) : Dictionary();
    Ref<NBNativeVMDataset> cur_sys_layout =
        has_cur_base && current_base.has("_nb_system_layout")
            ? Ref<NBNativeVMDataset>(current_base["_nb_system_layout"])
            : Ref<NBNativeVMDataset>();
    const Dictionary cur_sys_packed =
        cur_sys_layout.is_valid() ? Dictionary(current_base["_nb_system_packed"]) : Dictionary();
    const Array cur_sys_floats = cur_sys_layout.is_valid() ? Array(cur_sys_packed.get("float32", Array())) : Array();
    const Array cur_sys_ints = cur_sys_layout.is_valid() ? Array(cur_sys_packed.get("int32", Array())) : Array();
    Ref<NBNativeVMDataset> prev_sys_layout =
        has_prev_base && previous_base.has("_nb_system_layout")
            ? Ref<NBNativeVMDataset>(previous_base["_nb_system_layout"])
            : Ref<NBNativeVMDataset>();
    const Dictionary prev_sys_packed =
        prev_sys_layout.is_valid() ? Dictionary(previous_base["_nb_system_packed"]) : Dictionary();
    const Array prev_sys_floats = prev_sys_layout.is_valid() ? Array(prev_sys_packed.get("float32", Array())) : Array();
    const Array prev_sys_ints = prev_sys_layout.is_valid() ? Array(prev_sys_packed.get("int32", Array())) : Array();

    const uint64_t sys_lid = cur_sys_layout.is_valid() ? cur_sys_layout->get_instance_id() : 0;
    if (sys_lid != 0 && (cached_sys_layout_id != sys_lid || cached_sys_slots.size() != constants.size())) {
        cached_sys_slots.resize(constants.size(), -1);
        for (size_t ci = 0; ci < constants.size(); ++ci) {
            const auto &b = constants[ci];
            if (!b.literal && (b.prefix_kind == 3 || b.prefix_kind == 4))
                cached_sys_slots[ci] = cur_sys_layout->find_slot_sn(b.name_sn);
        }
        cached_sys_layout_id = sys_lid;
    }
    const bool use_sys_slots = (sys_lid != 0 && cached_sys_layout_id == sys_lid);
    const bool same_prev_layout = prev_sys_layout.is_valid() && prev_sys_layout->get_instance_id() == sys_lid;
    const bool use_baked = baked_default_words && baked_has_default && baked_default_words->size() == constants.size();

    job.has_camera_props = false;
    Variant cam_v;
    if (current.has("@nb_camera_properties"))
        cam_v = current["@nb_camera_properties"];
    else if (has_cur_base && current_base.has("@nb_camera_properties"))
        cam_v = current_base["@nb_camera_properties"];
    if (cam_v.get_type() == Variant::PACKED_FLOAT32_ARRAY) {
        PackedFloat32Array cp = cam_v;
        int n = std::min<int>(int(cp.size()), 15);
        for (int i = 0; i < n; ++i)
            job.camera_props[i] = cp[i];
        job.has_camera_props = true;
    }

    job.const_words.resize(constants.size());
    String last_const_name;
    bool last_const_prev = false;
    bool has_last_const = false;
    Variant last_const_value;
    for (size_t ci = 0; ci < constants.size(); ++ci) {
        const auto &binding = constants[ci];
        uint32_t bits = binding.literal_word;
        if (!binding.literal) {
            // Ultra-fast direct packed word path for System.* / <Emitter>.* variables when not overridden in current/base.
            if (use_sys_slots && cached_sys_slots[ci] >= 0) {
                const int32_t sslot = cached_sys_slots[ci];
                const String &key_str = binding.name_str;
                bool direct_hit = false;
                if (binding.previous) {
                    if (!previous.has(key_str) && !(has_prev_base && previous_base.has(key_str))) {
                        if (same_prev_layout &&
                            prev_sys_layout->read_flat_word_by_slot(prev_sys_floats, prev_sys_ints, sslot,
                                                                    binding.component, binding.integer, bits)) {
                            direct_hit = true;
                        } else if (!current.has(key_str) && !(has_cur_base && current_base.has(key_str)) &&
                                   cur_sys_layout->read_flat_word_by_slot(cur_sys_floats, cur_sys_ints, sslot,
                                                                          binding.component, binding.integer, bits)) {
                            direct_hit = true;
                        }
                    }
                } else {
                    if (!current.has(key_str) && !(has_cur_base && current_base.has(key_str)) &&
                        cur_sys_layout->read_flat_word_by_slot(cur_sys_floats, cur_sys_ints, sslot,
                                                               binding.component, binding.integer, bits)) {
                        direct_hit = true;
                    }
                }
                if (direct_hit) {
                    job.const_words[ci] = bits;
                    continue;
                }
            }
            Variant value;
            bool found = false;
            if (has_last_const && last_const_prev == binding.previous && last_const_name == binding.name_str) {
                value = last_const_value;
                found = (value.get_type() != Variant::NIL);
            } else {
                const String &key_str = binding.name_str;
                const uint8_t pk = binding.prefix_kind;
                if (binding.previous) {
                    if ((!has_prev_base || (pk != 1 && pk != 0)) && previous.has(key_str)) { value = previous[key_str]; found = true; }
                    else if (has_prev_base && previous_base.has(key_str)) { value = previous_base[key_str]; found = true; }
                    else if (prev_sys_layout.is_valid() && (pk == 3 || pk == 4) && prev_sys_layout->read_flat_value(prev_sys_packed, key_str, value)) { found = true; }
                    else if ((!has_cur_base || (pk != 1 && pk != 0)) && current.has(key_str)) { value = current[key_str]; found = true; }
                    else if (has_cur_base && current_base.has(key_str)) { value = current_base[key_str]; found = true; }
                    else if (cur_sys_layout.is_valid() && (pk == 3 || pk == 4) && cur_sys_layout->read_flat_value(cur_sys_packed, key_str, value)) { found = true; }
                } else {
                    if ((!has_cur_base || (pk != 1 && pk != 0)) && current.has(key_str)) { value = current[key_str]; found = true; }
                    else if (has_cur_base && current_base.has(key_str)) { value = current_base[key_str]; found = true; }
                    else if (cur_sys_layout.is_valid() && (pk == 3 || pk == 4) && cur_sys_layout->read_flat_value(cur_sys_packed, key_str, value)) { found = true; }
                }
                if (!found && binding.is_user) {
                    if (binding.previous) {
                        if (has_prev_user_lower) {
                            if (prev_user_lower.has(binding.lower_name)) { value = prev_user_lower[binding.lower_name]; found = true; }
                        } else {
                            found = NBNativeUserParameters::lookup_user_parameter(previous, key_str, value);
                            if (!found && has_prev_base)
                                found = NBNativeUserParameters::lookup_user_parameter(previous_base, key_str, value);
                        }
                        if (!found) {
                            if (has_cur_user_lower) {
                                if (cur_user_lower.has(binding.lower_name)) { value = cur_user_lower[binding.lower_name]; found = true; }
                            } else {
                                found = NBNativeUserParameters::lookup_user_parameter(current, key_str, value);
                                if (!found && has_cur_base)
                                    found = NBNativeUserParameters::lookup_user_parameter(current_base, key_str, value);
                            }
                        }
                    } else {
                        if (has_cur_user_lower) {
                            if (cur_user_lower.has(binding.lower_name)) { value = cur_user_lower[binding.lower_name]; found = true; }
                        } else {
                            found = NBNativeUserParameters::lookup_user_parameter(current, key_str, value);
                            if (!found && has_cur_base)
                                found = NBNativeUserParameters::lookup_user_parameter(current_base, key_str, value);
                        }
                    }
                }
                if (!found && use_baked && (*baked_has_default)[ci]) {
                    job.const_words[ci] = (*baked_default_words)[ci];
                    continue;
                }
                if (!found && particle_defaults) {
                    if (particle_defaults->has(key_str)) {
                        value = (*particle_defaults)[key_str];
                        found = true;
                    } else if (binding.is_user) {
                        found = NBNativeUserParameters::lookup_user_parameter(*particle_defaults, key_str, value);
                    }
                }
                last_const_name = key_str;
                last_const_prev = binding.previous;
                last_const_value = value;
                has_last_const = true;
            }
            if (!found && use_baked && (*baked_has_default)[ci]) {
                job.const_words[ci] = (*baked_default_words)[ci];
                continue;
            }
            value = component_value(value, binding.type, binding.component, particle_defaults != nullptr);
            if (value.get_type() == Variant::NIL || !scalar_value(value, binding.integer)) {
                out_error = "Missing or invalid CPU parameter: " + binding.name_str;
                return false;
            }
            bits = word(value, binding.integer);
        }
        job.const_words[ci] = bits;
    }

    const bool use_raw_ds0 = (raw_ds0 != nullptr && *raw_ds0 != nullptr);
    job.retained_input_ds = use_raw_ds0 ? Dictionary() : ds0;
    job.retained_raw_ds0 = use_raw_ds0 ? std::shared_ptr<const void>(*raw_ds0) : std::shared_ptr<const void>();
    job.in_ptrs.assign(inputs.size(), nullptr);
    job.in_sizes.assign(inputs.size(), 0);
    job.in_inline_idx.assign(inputs.size(), -1);
    if (ds1_inline_words)
        job.inline_ds1_words = *ds1_inline_words;
    else
        job.inline_ds1_words.clear();
    if (!inputs.empty()) {
        Array f_cols = use_raw_ds0 ? Array() : Array(ds0.get("float32", Array()));
        Array i_cols = use_raw_ds0 ? Array() : Array(ds0.get("int32", Array()));
        for (size_t ii = 0; ii < inputs.size(); ++ii) {
            const auto &binding = inputs[ii];
            if (binding.dataset == 1) {
                if (!ds1_inline_words || ii >= job.inline_ds1_words.size() || ds0_offset != 0 ||
                    (!binding.broadcast && count > 1)) {
                    out_error = "Missing inline ds1 POD input.";
                    return false;
                }
                job.in_inline_idx[ii] = int(ii);
                job.in_sizes[ii] = 1;
                continue;
            }
            const int required = ds0_offset + (binding.broadcast ? 1 : count);
            if (use_raw_ds0) {
                const auto &rcols = binding.integer ? (*raw_ds0)->ints : (*raw_ds0)->floats;
                if (binding.component < 0 || size_t(binding.component) >= rcols.size()) {
                    out_error = "Missing raw VM input column.";
                    return false;
                }
                const auto &col = rcols[size_t(binding.component)];
                if (int(col.size()) < required) {
                    out_error = "Short raw VM input column.";
                    return false;
                }
                job.in_ptrs[ii] = col.data();
                job.in_sizes[ii] = col.size();
                continue;
            }
            const Array &cols = binding.integer ? i_cols : f_cols;
            if (binding.component >= cols.size()) {
                out_error = "Missing VM input column.";
                return false;
            }
            Variant col = cols[binding.component];
            if (!binding.integer && col.get_type() == Variant::PACKED_FLOAT32_ARRAY) {
                PackedFloat32Array arr = col;
                if (arr.size() < required) {
                    out_error = "Short packed VM input column.";
                    return false;
                }
                job.in_ptrs[ii] = reinterpret_cast<const uint32_t *>(arr.ptr());
                job.in_sizes[ii] = size_t(arr.size());
            } else if (binding.integer && col.get_type() == Variant::PACKED_INT32_ARRAY) {
                PackedInt32Array arr = col;
                if (arr.size() < required) {
                    out_error = "Short packed VM input column.";
                    return false;
                }
                job.in_ptrs[ii] = reinterpret_cast<const uint32_t *>(arr.ptr());
                job.in_sizes[ii] = size_t(arr.size());
            } else {
                out_error = "POD VM requires packed input columns.";
                return false;
            }
        }
    }
    return true;
}

bool NBNativeVMExecutor::prepare_pod_job_fast(NBVMPodJob &job, const NBPlayerFastFrame &pf,
                                              const NBEmitterFastFrame &cur_ef, const NBEmitterFastFrame &prev_ef,
                                              const String &emitter_prefix, const Array &sys_aliases,
                                              const Dictionary &ds0, int count, int ds0_offset,
                                              const Ref<NBNativeVMRandom> &random, NBNativeVMIDs *ids_ptr,
                                              const Dictionary *particle_defaults, String &out_error,
                                              const std::vector<uint32_t> *baked_default_words,
                                              const std::vector<uint8_t> *baked_has_default,
                                              const std::shared_ptr<NBRawPodColumns> *raw_ds0) {
    if (!is_pod_parallel_safe() || (!pf.shared_base && !pf.cur_pw)) {
        out_error = "Executor is not POD fast-path eligible.";
        return false;
    }
    int cap = chunk_capacity_fast(count);
    if (count < 0 || count > 1000000 || cap <= 0 || int64_t(cap) * cached_temp_count > 134217728) {
        out_error = "Invalid VM instance count or batch capacity.";
        return false;
    }
    if (cached_uses_ids && !ids_ptr) {
        out_error = "Missing native persistent ID state.";
        return false;
    }
    if (!registers_verified) {
        for (const auto &op : code) {
            if (op.kind == Primitive && !op.kernel) {
                out_error = "VM scalar kernel was not compiled.";
                return false;
            }
            for (size_t n = 0; n < op.inputs.size(); n++) {
                int r = op.inputs[n];
                if (r == 65535) {
                    if (op.kind != ExternalCall || !external[op.function].has_instance_pointer() || n != 0) {
                        out_error = "Invalid ignored external input register.";
                        return false;
                    }
                } else if (r < 0 || r >= cached_reg_count) {
                    out_error = "VM reads an unbound register.";
                    return false;
                }
            }
            for (int r : op.outputs) {
                if (r != 65535 && (r < 0 || r >= cached_reg_count)) {
                    out_error = "VM writes an unbound register.";
                    return false;
                }
            }
        }
        registers_verified = true;
    }

    job.executor = this;
    job.ids = ids_ptr;
    job.count = count;
    job.temporary_count = cached_temp_count;
    job.register_count = cached_reg_count;
    job.capacity = cap;
    job.ds0_offset = ds0_offset;
    job.ok = true;
    job.error_msg = nullptr;
    job.out_count = 0;
    job.out_indices.clear();
    job.use_inline_random = false;
    if (count > 0 && cached_has_random) {
        if (random.is_valid()) {
            job.retained_random = random;
            job.random = job.retained_random.ptr();
        } else {
            NBNativeVMRandom::initialize_runtime_pod(job.inline_rand_words, job.inline_rand_counters);
            job.use_inline_random = true;
            job.random = nullptr;
        }
    } else {
        job.random = random.ptr();
    }
    job.has_camera_props = pf.has_camera_props;
    if (pf.has_camera_props)
        job.camera_props = pf.camera_props;

    enum : uint8_t {
        EF_NONE = 0,
        EF_EXEC_COUNT,
        EF_TOTAL_SPAWNED,
        EF_INSTANCE_SEED,
        EF_SIM_POS,
        EF_AGE,
        EF_LOOPED_AGE,
        EF_NORM_LOOP_AGE,
        EF_LOOP_COUNT,
        EF_DELAY,
        EF_DURATION,
        EF_EXEC_STATE,
        EF_EXEC_SOURCE,
        EF_RANDOM_SEED,
        EF_SPAWN_INTERVAL,
        EF_START_DT,
        EF_SPAWN_GROUP,
    };

    enum : uint8_t {
        PW_NONE = 0,
        PW_DELTA,
        PW_INV_DELTA,
        PW_WORLD_DELTA,
        PW_ENGINE_TIME,
        PW_REAL_TIME,
        PW_QUALITY,
        PW_TICK,
        PW_OWNER_EXEC,
        PW_LOD_DIST,
        PW_OWNER_POS,
        PW_OWNER_LWCTILE,
        PW_OWNER_VEL,
        PW_OWNER_ROT,
        PW_OWNER_SCALE,
        PW_OWNER_X,
        PW_OWNER_Y,
        PW_OWNER_Z,
        PW_OWNER_L2W,
        PW_OWNER_W2L,
        PW_OWNER_L2W_NS,
        PW_OWNER_W2L_NS,
        PW_SYS_AGE,
        PW_SYS_LOOPED_AGE,
        PW_SYS_NORM_LOOP_AGE,
        PW_SYS_LOOP_COUNT,
        PW_SYS_DELAY,
        PW_SYS_DURATION,
        PW_SYS_EXEC,
        PW_SYS_EXEC_SRC,
    };

    const bool use_baked =
        baked_default_words && baked_has_default && baked_default_words->size() == constants.size() &&
        baked_has_default->size() == constants.size();

    // Build per-(executor, sys_layout, emitter_prefix) constant plan ONCE.
    if (fast_const_plan.size() != constants.size() || fast_plan_sys_id != pf.cur_sys_layout_id ||
        fast_plan_prefix != emitter_prefix) {
        fast_const_plan.resize(constants.size());
        fast_plan_sys_id = pf.cur_sys_layout_id;
        fast_plan_prefix = emitter_prefix;

        // Build quick map of system_variable_aliases: ("Emitter.<F>" and "<prefix><F>") -> sys_slot
        auto match_emitter_field = [&](const String &k) -> uint8_t {
            if (k == "Engine.ExecutionCount") return EF_EXEC_COUNT;
            if (k == "Engine.Emitter.TotalSpawnedParticles") return EF_TOTAL_SPAWNED;
            if (k == "Engine.Emitter.InstanceSeed") return EF_INSTANCE_SEED;
            if (k == "Engine.Emitter.SimulationPosition") return EF_SIM_POS;
            String tail;
            if (k.begins_with("Emitter."))
                tail = k.substr(8);
            else if (!emitter_prefix.is_empty() && k.begins_with(emitter_prefix))
                tail = k.substr(emitter_prefix.length());
            else
                return EF_NONE;
            if (tail == "Age") return EF_AGE;
            if (tail == "LoopedAge") return EF_LOOPED_AGE;
            if (tail == "NormalizedLoopAge") return EF_NORM_LOOP_AGE;
            if (tail == "LoopCount") return EF_LOOP_COUNT;
            if (tail == "CurrentLoopDelay") return EF_DELAY;
            if (tail == "CurrentLoopDuration") return EF_DURATION;
            if (tail == "ExecutionState") return EF_EXEC_STATE;
            if (tail == "ExecutionStateSource") return EF_EXEC_SOURCE;
            if (tail == "RandomSeed") return EF_RANDOM_SEED;
            if (tail == "SpawnInterval" && k.begins_with(emitter_prefix)) return EF_SPAWN_INTERVAL;
            if (tail == "InterpSpawnStartDt" && k.begins_with(emitter_prefix)) return EF_START_DT;
            if (tail == "SpawnGroup" && k.begins_with(emitter_prefix)) return EF_SPAWN_GROUP;
            return EF_NONE;
        };

        auto find_alias_sys_slot = [&](const String &k) -> int32_t {
            if (!pf.cur_sys_layout)
                return -1;
            int32_t direct = pf.cur_sys_layout->find_slot(k);
            if (direct >= 0)
                return direct;
            for (int i = 0; i < sys_aliases.size(); i += 2) {
                String ek = sys_aliases[i + 1];
                if (ek == k)
                    return pf.cur_sys_layout->find_slot(String(sys_aliases[i]));
                if (ek.begins_with("Emitter.")) {
                    String pk = emitter_prefix + ek.substr(8);
                    if (pk == k)
                        return pf.cur_sys_layout->find_slot(String(sys_aliases[i]));
                }
            }
            return -1;
        };

        auto match_player_word = [&](const String &k) -> uint8_t {
            if (k.begins_with("Engine.")) {
                String t = k.substr(7);
                if (t == "DeltaTime") return PW_DELTA;
                if (t == "InverseDeltaTime") return PW_INV_DELTA;
                if (t == "WorldDeltaTime") return PW_WORLD_DELTA;
                if (t == "Time") return PW_ENGINE_TIME;
                if (t == "RealTime") return PW_REAL_TIME;
                if (t == "QualityLevel") return PW_QUALITY;
                if (t == "System.TickCount") return PW_TICK;
                if (t.begins_with("Owner.")) {
                    String ot = t.substr(6);
                    if (ot == "ExecutionState") return PW_OWNER_EXEC;
                    if (ot == "LODDistance") return PW_LOD_DIST;
                    if (ot == "Position") return PW_OWNER_POS;
                    if (ot == "LWCTile") return PW_OWNER_LWCTILE;
                    if (ot == "Velocity") return PW_OWNER_VEL;
                    if (ot == "Rotation") return PW_OWNER_ROT;
                    if (ot == "Scale") return PW_OWNER_SCALE;
                    if (ot == "SystemXAxis") return PW_OWNER_X;
                    if (ot == "SystemYAxis") return PW_OWNER_Y;
                    if (ot == "SystemZAxis") return PW_OWNER_Z;
                    if (ot == "SystemLocalToWorld") return PW_OWNER_L2W;
                    if (ot == "SystemWorldToLocal") return PW_OWNER_W2L;
                    if (ot == "SystemLocalToWorldNoScale") return PW_OWNER_L2W_NS;
                    if (ot == "SystemWorldToLocalNoScale") return PW_OWNER_W2L_NS;
                }
                return PW_NONE;
            }
            if (k.begins_with("System.")) {
                String t = k.substr(7);
                if (t == "Age") return PW_SYS_AGE;
                if (t == "LoopedAge") return PW_SYS_LOOPED_AGE;
                if (t == "NormalizedLoopAge") return PW_SYS_NORM_LOOP_AGE;
                if (t == "LoopCount") return PW_SYS_LOOP_COUNT;
                if (t == "CurrentLoopDelay") return PW_SYS_DELAY;
                if (t == "CurrentLoopDuration") return PW_SYS_DURATION;
                if (t == "ExecutionState") return PW_SYS_EXEC;
                if (t == "ExecutionStateSource") return PW_SYS_EXEC_SRC;
            }
            return PW_NONE;
        };

        bool pure_pod = true;
        bool has_user = false;
        for (size_t ci = 0; ci < constants.size(); ++ci) {
            const auto &b = constants[ci];
            FastConstSlot slot;
            if (b.literal) {
                slot.kind = FastConstSlot::Literal;
            } else {
                uint8_t efid = match_emitter_field(b.name_str);
                if (efid != EF_NONE) {
                    slot.kind = FastConstSlot::EmitterField;
                    slot.field_id = efid;
                } else if (b.is_user) {
                    slot.kind = FastConstSlot::UserParam;
                    has_user = true;
                } else if (uint8_t pwid = match_player_word(b.name_str); pwid != PW_NONE) {
                    slot.kind = FastConstSlot::PlayerWord;
                    slot.field_id = pwid;
                } else if (pf.shared_base && pf.shared_base->has(b.name_str)) {
                    slot.kind = FastConstSlot::SharedBase;
                    pure_pod = false;
                } else {
                    int32_t sslot = find_alias_sys_slot(b.name_str);
                    if (sslot >= 0) {
                        slot.kind = FastConstSlot::SysSlot;
                        slot.sys_slot = sslot;
                    } else if (use_baked && (*baked_has_default)[ci]) {
                        slot.kind = FastConstSlot::BakedDefault;
                    } else {
                        slot.kind = FastConstSlot::SharedBase;
                        pure_pod = false;
                    }
                }
            }
            fast_const_plan[ci] = slot;
        }
        fast_plan_pure_pod = pure_pod;
        fast_plan_has_user_slots = has_user;
        fast_plan_user_valid = false;
        fast_plan_built = true;
    }

    auto read_pw_word = [](const NBPlayerFastWords &pw, uint8_t fid, int comp, bool is_int, uint32_t &out_w) -> bool {
        auto fword = [&](float v) { out_w = is_int ? uint32_t(int32_t(v)) : nbvm::bits(v); return true; };
        auto iword = [&](int32_t v) { out_w = is_int ? uint32_t(v) : nbvm::bits(float(v)); return true; };
        auto v3word = [&](const Vector3 &v) {
            if (is_int || comp < 0 || comp > 2) return false;
            out_w = nbvm::bits(float(comp == 0 ? v.x : (comp == 1 ? v.y : v.z)));
            return true;
        };
        auto mword = [&](const std::array<float, 16> &m) {
            if (is_int || comp < 0 || comp >= 16) return false;
            out_w = nbvm::bits(m[size_t(comp)]);
            return true;
        };
        switch (fid) {
        case PW_DELTA: return fword(pw.delta);
        case PW_INV_DELTA: return fword(pw.inv_delta);
        case PW_WORLD_DELTA: return fword(pw.world_delta);
        case PW_ENGINE_TIME: return fword(pw.engine_time);
        case PW_REAL_TIME: return fword(pw.real_time);
        case PW_QUALITY: return iword(pw.quality);
        case PW_TICK: return iword(pw.tick);
        case PW_OWNER_EXEC: return iword(pw.owner_exec);
        case PW_LOD_DIST: return fword(pw.lod_dist);
        case PW_OWNER_POS: return v3word(pw.owner_pos);
        case PW_OWNER_LWCTILE:
            if (is_int || comp < 0 || comp > 3) return false;
            out_w = 0u;
            return true;
        case PW_OWNER_VEL: return v3word(pw.owner_vel);
        case PW_OWNER_ROT:
            if (is_int || comp < 0 || comp > 3) return false;
            out_w = nbvm::bits(float(comp == 0 ? pw.owner_rot.x : (comp == 1 ? pw.owner_rot.y : (comp == 2 ? pw.owner_rot.z : pw.owner_rot.w))));
            return true;
        case PW_OWNER_SCALE: return v3word(pw.owner_scale);
        case PW_OWNER_X: return v3word(pw.owner_x);
        case PW_OWNER_Y: return v3word(pw.owner_y);
        case PW_OWNER_Z: return v3word(pw.owner_z);
        case PW_OWNER_L2W: return mword(pw.l2w);
        case PW_OWNER_W2L: return mword(pw.w2l);
        case PW_OWNER_L2W_NS: return mword(pw.l2w_ns);
        case PW_OWNER_W2L_NS: return mword(pw.w2l_ns);
        case PW_SYS_AGE: return fword(pw.sys_age);
        case PW_SYS_LOOPED_AGE: return pw.has_sys_looped && fword(pw.sys_looped_age);
        case PW_SYS_NORM_LOOP_AGE: return pw.has_sys_norm && fword(pw.sys_norm_loop_age);
        case PW_SYS_LOOP_COUNT: return pw.has_sys_loop_count && iword(pw.sys_loop_count);
        case PW_SYS_DELAY: return pw.has_sys_delay && fword(pw.sys_delay);
        case PW_SYS_DURATION: return pw.has_sys_duration && fword(pw.sys_duration);
        case PW_SYS_EXEC: return pw.has_sys_exec && iword(pw.sys_exec);
        case PW_SYS_EXEC_SRC: return pw.has_sys_exec_src && iword(pw.sys_exec_src);
        default: return false;
        }
    };

    auto read_ef_word = [](const NBEmitterFastFrame &ef, uint8_t fid, int comp, bool is_int, uint32_t &out_w) -> bool {
        switch (fid) {
        case EF_EXEC_COUNT:
            out_w = is_int ? uint32_t(int32_t(ef.exec_count)) : nbvm::bits(float(ef.exec_count));
            return true;
        case EF_TOTAL_SPAWNED:
            out_w = is_int ? uint32_t(int32_t(ef.total_spawned)) : nbvm::bits(float(ef.total_spawned));
            return true;
        case EF_INSTANCE_SEED:
            if (!ef.has_instance_seed)
                return false;
            out_w = is_int ? uint32_t(int32_t(ef.instance_seed)) : nbvm::bits(float(ef.instance_seed));
            return true;
        case EF_SIM_POS:
            if (is_int || comp < 0 || comp > 2)
                return false;
            out_w = nbvm::bits(float(comp == 0 ? ef.sim_pos.x : (comp == 1 ? ef.sim_pos.y : ef.sim_pos.z)));
            return true;
        case EF_AGE:
            out_w = is_int ? uint32_t(int32_t(ef.age)) : nbvm::bits(float(ef.age));
            return true;
        case EF_LOOPED_AGE:
            out_w = is_int ? uint32_t(int32_t(ef.looped_age)) : nbvm::bits(float(ef.looped_age));
            return true;
        case EF_NORM_LOOP_AGE:
            out_w = is_int ? uint32_t(int32_t(ef.norm_loop_age)) : nbvm::bits(float(ef.norm_loop_age));
            return true;
        case EF_LOOP_COUNT:
            out_w = is_int ? uint32_t(ef.lc_loop_count) : nbvm::bits(float(ef.lc_loop_count));
            return true;
        case EF_DELAY:
            out_w = is_int ? uint32_t(int32_t(ef.lc_delay)) : nbvm::bits(float(ef.lc_delay));
            return true;
        case EF_DURATION:
            out_w = is_int ? uint32_t(int32_t(ef.lc_duration)) : nbvm::bits(float(ef.lc_duration));
            return true;
        case EF_EXEC_STATE:
            out_w = is_int ? uint32_t(ef.lc_exec_state) : nbvm::bits(float(ef.lc_exec_state));
            return true;
        case EF_EXEC_SOURCE:
            out_w = is_int ? uint32_t(ef.lc_exec_source) : nbvm::bits(float(ef.lc_exec_source));
            return true;
        case EF_RANDOM_SEED:
            out_w = is_int ? uint32_t(int32_t(ef.random_seed)) : nbvm::bits(float(ef.random_seed));
            return true;
        case EF_SPAWN_INTERVAL:
            if (!ef.has_spawn_batch)
                return false;
            out_w = is_int ? uint32_t(int32_t(ef.spawn_interval)) : nbvm::bits(float(ef.spawn_interval));
            return true;
        case EF_START_DT:
            if (!ef.has_spawn_batch)
                return false;
            out_w = is_int ? uint32_t(int32_t(ef.start_dt)) : nbvm::bits(float(ef.start_dt));
            return true;
        case EF_SPAWN_GROUP:
            if (!ef.has_spawn_batch)
                return false;
            out_w = is_int ? uint32_t(int32_t(ef.spawn_group)) : nbvm::bits(float(ef.spawn_group));
            return true;
        default:
            return false;
        }
    };

    const bool same_prev_sys =
        pf.prev_sys_layout && pf.prev_sys_floats && pf.prev_sys_ints && pf.prev_sys_layout_id == pf.cur_sys_layout_id;
    const NBEmitterFastFrame &eff_prev_ef = prev_ef.valid ? prev_ef : cur_ef;
    const Dictionary *eff_prev_base = pf.prev_shared_base ? pf.prev_shared_base : pf.shared_base;
    const Dictionary *eff_prev_ul = pf.prev_user_lower ? pf.prev_user_lower : pf.cur_user_lower;

    job.const_words.resize(constants.size());
    String last_name;
    bool last_prev = false;
    bool has_last = false;
    Variant last_val;

    for (size_t ci = 0; ci < constants.size(); ++ci) {
        const auto &b = constants[ci];
        const auto &slot = fast_const_plan[ci];
        switch (slot.kind) {
        case FastConstSlot::Literal:
            job.const_words[ci] = b.literal_word;
            continue;
        case FastConstSlot::BakedDefault:
            job.const_words[ci] = (*baked_default_words)[ci];
            continue;
        case FastConstSlot::EmitterField: {
            uint32_t w = 0;
            if (b.previous) {
                if (read_ef_word(eff_prev_ef, slot.field_id, b.component, b.integer, w) ||
                    read_ef_word(cur_ef, slot.field_id, b.component, b.integer, w)) {
                    job.const_words[ci] = w;
                    continue;
                }
            } else {
                if (read_ef_word(cur_ef, slot.field_id, b.component, b.integer, w)) {
                    job.const_words[ci] = w;
                    continue;
                }
            }
            if (use_baked && (*baked_has_default)[ci]) {
                job.const_words[ci] = (*baked_default_words)[ci];
                continue;
            }
            break;
        }
        case FastConstSlot::SysSlot: {
            uint32_t w = 0;
            if (b.previous) {
                if (pf.prev_sys_raw && pf.cur_sys_layout &&
                    pf.cur_sys_layout->read_flat_word_raw(*pf.prev_sys_raw, slot.sys_slot, b.component, b.integer, w)) {
                    job.const_words[ci] = w;
                    continue;
                }
                if (same_prev_sys &&
                    pf.prev_sys_layout->read_flat_word_by_slot(*pf.prev_sys_floats, *pf.prev_sys_ints, slot.sys_slot,
                                                               b.component, b.integer, w)) {
                    job.const_words[ci] = w;
                    continue;
                }
            }
            if (pf.cur_sys_raw && pf.cur_sys_layout &&
                pf.cur_sys_layout->read_flat_word_raw(*pf.cur_sys_raw, slot.sys_slot, b.component, b.integer, w)) {
                job.const_words[ci] = w;
                continue;
            }
            if (pf.cur_sys_layout && pf.cur_sys_floats && pf.cur_sys_ints &&
                pf.cur_sys_layout->read_flat_word_by_slot(*pf.cur_sys_floats, *pf.cur_sys_ints, slot.sys_slot,
                                                          b.component, b.integer, w)) {
                job.const_words[ci] = w;
                continue;
            }
            if (use_baked && (*baked_has_default)[ci]) {
                job.const_words[ci] = (*baked_default_words)[ci];
                continue;
            }
            break;
        }
        case FastConstSlot::PlayerWord: {
            uint32_t w = 0;
            const NBPlayerFastWords *pw_cur = pf.cur_pw;
            const NBPlayerFastWords *pw_prev = (pf.prev_pw && pf.prev_pw->valid) ? pf.prev_pw : pw_cur;
            if (pw_cur && pw_cur->valid) {
                if (b.previous) {
                    if (read_pw_word(*pw_prev, slot.field_id, b.component, b.integer, w) ||
                        read_pw_word(*pw_cur, slot.field_id, b.component, b.integer, w)) {
                        job.const_words[ci] = w;
                        continue;
                    }
                } else if (read_pw_word(*pw_cur, slot.field_id, b.component, b.integer, w)) {
                    job.const_words[ci] = w;
                    continue;
                }
            }
            if (use_baked && (*baked_has_default)[ci]) {
                job.const_words[ci] = (*baked_default_words)[ci];
                continue;
            }
            break;
        }
        case FastConstSlot::UserParam: {
            Variant val;
            bool found = false;
            const Dictionary *cur_dict = pf.inst_params ? pf.inst_params : pf.shared_base;
            const Dictionary *prev_dict = eff_prev_base ? eff_prev_base : cur_dict;
            if (has_last && last_prev == b.previous && last_name == b.name_str) {
                val = last_val;
                found = (val.get_type() != Variant::NIL);
            } else {
                if (b.previous) {
                    if (prev_dict && prev_dict->has(b.name_str)) { val = (*prev_dict)[b.name_str]; found = true; }
                    else if (eff_prev_ul && eff_prev_ul->has(b.lower_name)) { val = (*eff_prev_ul)[b.lower_name]; found = true; }
                    else if (cur_dict && cur_dict->has(b.name_str)) { val = (*cur_dict)[b.name_str]; found = true; }
                    else if (pf.cur_user_lower && pf.cur_user_lower->has(b.lower_name)) { val = (*pf.cur_user_lower)[b.lower_name]; found = true; }
                } else {
                    if (cur_dict && cur_dict->has(b.name_str)) { val = (*cur_dict)[b.name_str]; found = true; }
                    else if (pf.cur_user_lower && pf.cur_user_lower->has(b.lower_name)) { val = (*pf.cur_user_lower)[b.lower_name]; found = true; }
                }
                last_name = b.name_str;
                last_prev = b.previous;
                last_val = val;
                has_last = true;
            }
            if (!found) {
                if (use_baked && (*baked_has_default)[ci]) {
                    job.const_words[ci] = (*baked_default_words)[ci];
                    continue;
                }
                break;
            }
            val = component_value(val, b.type, b.component, particle_defaults != nullptr);
            if (val.get_type() == Variant::NIL || !scalar_value(val, b.integer)) {
                out_error = "Missing or invalid User parameter: " + b.name_str;
                return false;
            }
            job.const_words[ci] = word(val, b.integer);
            continue;
        }
        case FastConstSlot::SharedBase: {
            if (!pf.shared_base) {
                if (use_baked && (*baked_has_default)[ci]) {
                    job.const_words[ci] = (*baked_default_words)[ci];
                    continue;
                }
                if (particle_defaults && particle_defaults->has(b.name_str)) {
                    Variant val = component_value((*particle_defaults)[b.name_str], b.type, b.component, true);
                    if (val.get_type() != Variant::NIL && scalar_value(val, b.integer)) {
                        job.const_words[ci] = word(val, b.integer);
                        continue;
                    }
                }
                return false;
            }
            Variant val;
            bool found = false;
            if (has_last && last_prev == b.previous && last_name == b.name_str) {
                val = last_val;
                found = (val.get_type() != Variant::NIL);
            } else {
                if (b.previous) {
                    if (eff_prev_base && eff_prev_base->has(b.name_str)) { val = (*eff_prev_base)[b.name_str]; found = true; }
                    else if (pf.shared_base->has(b.name_str)) { val = (*pf.shared_base)[b.name_str]; found = true; }
                } else {
                    if (pf.shared_base->has(b.name_str)) { val = (*pf.shared_base)[b.name_str]; found = true; }
                }
                last_name = b.name_str;
                last_prev = b.previous;
                last_val = val;
                has_last = true;
            }
            if (!found) {
                if (use_baked && (*baked_has_default)[ci]) {
                    job.const_words[ci] = (*baked_default_words)[ci];
                    continue;
                }
                break;
            }
            val = component_value(val, b.type, b.component, particle_defaults != nullptr);
            if (val.get_type() == Variant::NIL || !scalar_value(val, b.integer)) {
                out_error = "Missing or invalid SharedBase parameter: " + b.name_str;
                return false;
            }
            job.const_words[ci] = word(val, b.integer);
            continue;
        }
        }
        // Fallback to particle_defaults if any slot missed.
        if (particle_defaults && particle_defaults->has(b.name_str)) {
            Variant val = component_value((*particle_defaults)[b.name_str], b.type, b.component, true);
            if (val.get_type() != Variant::NIL && scalar_value(val, b.integer)) {
                job.const_words[ci] = word(val, b.integer);
                continue;
            }
        }
        out_error = "Missing or invalid fast POD parameter: " + b.name_str;
        return false;
    }
    if (fast_plan_has_user_slots && (!fast_plan_user_valid || fast_plan_user_hash != pf.user_params_hash)) {
        fast_plan_user_words = job.const_words;
        fast_plan_user_hash = pf.user_params_hash;
        fast_plan_user_valid = true;
    }

    const bool use_raw_ds0 = (raw_ds0 != nullptr && *raw_ds0 != nullptr);
    job.retained_input_ds = use_raw_ds0 ? Dictionary() : ds0;
    job.retained_raw_ds0 = use_raw_ds0 ? std::shared_ptr<const void>(*raw_ds0) : std::shared_ptr<const void>();
    job.in_ptrs.assign(inputs.size(), nullptr);
    job.in_sizes.assign(inputs.size(), 0);
    job.in_inline_idx.assign(inputs.size(), -1);
    job.inline_ds1_words.clear();
    if (!inputs.empty()) {
        Array f_cols = use_raw_ds0 ? Array() : Array(ds0.get("float32", Array()));
        Array i_cols = use_raw_ds0 ? Array() : Array(ds0.get("int32", Array()));
        for (size_t ii = 0; ii < inputs.size(); ++ii) {
            const auto &binding = inputs[ii];
            const int required = ds0_offset + (binding.broadcast ? 1 : count);
            if (use_raw_ds0) {
                const auto &rcols = binding.integer ? (*raw_ds0)->ints : (*raw_ds0)->floats;
                if (binding.component < 0 || size_t(binding.component) >= rcols.size()) {
                    out_error = "Missing raw VM input column.";
                    return false;
                }
                const auto &col = rcols[size_t(binding.component)];
                if (int(col.size()) < required) {
                    out_error = "Short raw VM input column.";
                    return false;
                }
                job.in_ptrs[ii] = col.data();
                job.in_sizes[ii] = col.size();
                continue;
            }
            const Array &cols = binding.integer ? i_cols : f_cols;
            if (binding.component >= cols.size()) {
                out_error = "Missing VM input column.";
                return false;
            }
            Variant col = cols[binding.component];
            if (!binding.integer && col.get_type() == Variant::PACKED_FLOAT32_ARRAY) {
                PackedFloat32Array arr = col;
                if (arr.size() < required) {
                    out_error = "Short packed VM input column.";
                    return false;
                }
                job.in_ptrs[ii] = reinterpret_cast<const uint32_t *>(arr.ptr());
                job.in_sizes[ii] = size_t(arr.size());
            } else if (binding.integer && col.get_type() == Variant::PACKED_INT32_ARRAY) {
                PackedInt32Array arr = col;
                if (arr.size() < required) {
                    out_error = "Short packed VM input column.";
                    return false;
                }
                job.in_ptrs[ii] = reinterpret_cast<const uint32_t *>(arr.ptr());
                job.in_sizes[ii] = size_t(arr.size());
            } else {
                out_error = "POD VM requires packed input columns.";
                return false;
            }
        }
    }
    return true;
}

bool NBNativeVMExecutor::prepare_pod_job_pure_worker(
    NBVMPodJob &job, const NBPlayerFastSnapshot &snap, const NBEmitterFastFrame &cur_ef,
    const NBEmitterFastFrame &prev_ef, int count, NBNativeVMIDs *ids_ptr,
    const std::vector<uint32_t> *baked_default_words, const std::vector<uint8_t> *baked_has_default,
    const std::shared_ptr<NBRawPodColumns> *raw_ds0, uint64_t pre_rng_nonce) const {
    if (!cached_pod_safe || !fast_plan_built || !fast_plan_pure_pod ||
        fast_const_plan.size() != constants.size() || !snap.cur_sys_layout || !snap.cur_sys_raw)
        return false;
    const int capacity = chunk_capacity_fast(count);
    if (capacity <= 0)
        return false;
    if (cached_uses_ids && !ids_ptr)
        return false;

    job.executor = this;
    job.ids = ids_ptr;
    job.random = nullptr;
    job.retained_random.unref();
    job.use_inline_random = (count > 0 && cached_has_random);
    if (job.use_inline_random) {
        if (pre_rng_nonce != UINT64_MAX)
            NBNativeVMRandom::initialize_runtime_pod_with_nonce(job.inline_rand_words, job.inline_rand_counters,
                                                                pre_rng_nonce);
        else
            NBNativeVMRandom::initialize_runtime_pod(job.inline_rand_words, job.inline_rand_counters);
    }
    job.count = count;
    job.temporary_count = cached_temp_count;
    job.register_count = cached_reg_count;
    job.capacity = capacity;
    job.ds0_offset = 0;
    job.ok = true;
    job.error_msg = nullptr;
    job.has_camera_props = snap.has_camera_props;
    if (snap.has_camera_props)
        job.camera_props = snap.camera_props;

    enum : uint8_t {
        EF_NONE = 0, EF_EXEC_COUNT, EF_TOTAL_SPAWNED, EF_INSTANCE_SEED, EF_SIM_POS,
        EF_AGE, EF_LOOPED_AGE, EF_NORM_LOOP_AGE, EF_LOOP_COUNT, EF_DELAY, EF_DURATION,
        EF_EXEC_STATE, EF_EXEC_SOURCE, EF_RANDOM_SEED, EF_SPAWN_INTERVAL, EF_START_DT, EF_SPAWN_GROUP,
    };
    enum : uint8_t {
        PW_NONE = 0, PW_DELTA, PW_INV_DELTA, PW_WORLD_DELTA, PW_ENGINE_TIME, PW_REAL_TIME,
        PW_QUALITY, PW_TICK, PW_OWNER_EXEC, PW_LOD_DIST, PW_OWNER_POS, PW_OWNER_LWCTILE,
        PW_OWNER_VEL, PW_OWNER_ROT, PW_OWNER_SCALE, PW_OWNER_X, PW_OWNER_Y, PW_OWNER_Z,
        PW_OWNER_L2W, PW_OWNER_W2L, PW_OWNER_L2W_NS, PW_OWNER_W2L_NS,
        PW_SYS_AGE, PW_SYS_LOOPED_AGE, PW_SYS_NORM_LOOP_AGE, PW_SYS_LOOP_COUNT,
        PW_SYS_DELAY, PW_SYS_DURATION, PW_SYS_EXEC, PW_SYS_EXEC_SRC,
    };

    auto read_pw_word = [](const NBPlayerFastWords &pw, uint8_t fid, int comp, bool is_int, uint32_t &out_w) -> bool {
        auto fword = [&](float v) { out_w = is_int ? uint32_t(int32_t(v)) : nbvm::bits(v); return true; };
        auto iword = [&](int32_t v) { out_w = is_int ? uint32_t(v) : nbvm::bits(float(v)); return true; };
        auto v3word = [&](const Vector3 &v) {
            if (is_int || comp < 0 || comp > 2) return false;
            out_w = nbvm::bits(float(comp == 0 ? v.x : (comp == 1 ? v.y : v.z)));
            return true;
        };
        auto mword = [&](const std::array<float, 16> &m) {
            if (is_int || comp < 0 || comp >= 16) return false;
            out_w = nbvm::bits(m[size_t(comp)]);
            return true;
        };
        switch (fid) {
        case PW_DELTA: return fword(pw.delta);
        case PW_INV_DELTA: return fword(pw.inv_delta);
        case PW_WORLD_DELTA: return fword(pw.world_delta);
        case PW_ENGINE_TIME: return fword(pw.engine_time);
        case PW_REAL_TIME: return fword(pw.real_time);
        case PW_QUALITY: return iword(pw.quality);
        case PW_TICK: return iword(pw.tick);
        case PW_OWNER_EXEC: return iword(pw.owner_exec);
        case PW_LOD_DIST: return fword(pw.lod_dist);
        case PW_OWNER_POS: return v3word(pw.owner_pos);
        case PW_OWNER_LWCTILE:
            if (is_int || comp < 0 || comp > 3) return false;
            out_w = 0u;
            return true;
        case PW_OWNER_VEL: return v3word(pw.owner_vel);
        case PW_OWNER_ROT:
            if (is_int || comp < 0 || comp > 3) return false;
            out_w = nbvm::bits(float(comp == 0 ? pw.owner_rot.x : (comp == 1 ? pw.owner_rot.y : (comp == 2 ? pw.owner_rot.z : pw.owner_rot.w))));
            return true;
        case PW_OWNER_SCALE: return v3word(pw.owner_scale);
        case PW_OWNER_X: return v3word(pw.owner_x);
        case PW_OWNER_Y: return v3word(pw.owner_y);
        case PW_OWNER_Z: return v3word(pw.owner_z);
        case PW_OWNER_L2W: return mword(pw.l2w);
        case PW_OWNER_W2L: return mword(pw.w2l);
        case PW_OWNER_L2W_NS: return mword(pw.l2w_ns);
        case PW_OWNER_W2L_NS: return mword(pw.w2l_ns);
        case PW_SYS_AGE: return fword(pw.sys_age);
        case PW_SYS_LOOPED_AGE: return pw.has_sys_looped && fword(pw.sys_looped_age);
        case PW_SYS_NORM_LOOP_AGE: return pw.has_sys_norm && fword(pw.sys_norm_loop_age);
        case PW_SYS_LOOP_COUNT: return pw.has_sys_loop_count && iword(pw.sys_loop_count);
        case PW_SYS_DELAY: return pw.has_sys_delay && fword(pw.sys_delay);
        case PW_SYS_DURATION: return pw.has_sys_duration && fword(pw.sys_duration);
        case PW_SYS_EXEC: return pw.has_sys_exec && iword(pw.sys_exec);
        case PW_SYS_EXEC_SRC: return pw.has_sys_exec_src && iword(pw.sys_exec_src);
        default: return false;
        }
    };

    auto read_ef_word = [](const NBEmitterFastFrame &ef, uint8_t fid, int comp, bool is_int, uint32_t &out_w) -> bool {
        switch (fid) {
        case EF_EXEC_COUNT: out_w = is_int ? uint32_t(int32_t(ef.exec_count)) : nbvm::bits(float(ef.exec_count)); return true;
        case EF_TOTAL_SPAWNED: out_w = is_int ? uint32_t(int32_t(ef.total_spawned)) : nbvm::bits(float(ef.total_spawned)); return true;
        case EF_INSTANCE_SEED: if (!ef.has_instance_seed) return false; out_w = is_int ? uint32_t(int32_t(ef.instance_seed)) : nbvm::bits(float(ef.instance_seed)); return true;
        case EF_SIM_POS: if (is_int || comp < 0 || comp > 2) return false; out_w = nbvm::bits(float(comp == 0 ? ef.sim_pos.x : (comp == 1 ? ef.sim_pos.y : ef.sim_pos.z))); return true;
        case EF_AGE: out_w = is_int ? uint32_t(int32_t(ef.age)) : nbvm::bits(float(ef.age)); return true;
        case EF_LOOPED_AGE: out_w = is_int ? uint32_t(int32_t(ef.looped_age)) : nbvm::bits(float(ef.looped_age)); return true;
        case EF_NORM_LOOP_AGE: out_w = is_int ? uint32_t(int32_t(ef.norm_loop_age)) : nbvm::bits(float(ef.norm_loop_age)); return true;
        case EF_LOOP_COUNT: out_w = is_int ? uint32_t(ef.lc_loop_count) : nbvm::bits(float(ef.lc_loop_count)); return true;
        case EF_DELAY: out_w = is_int ? uint32_t(int32_t(ef.lc_delay)) : nbvm::bits(float(ef.lc_delay)); return true;
        case EF_DURATION: out_w = is_int ? uint32_t(int32_t(ef.lc_duration)) : nbvm::bits(float(ef.lc_duration)); return true;
        case EF_EXEC_STATE: out_w = is_int ? uint32_t(ef.lc_exec_state) : nbvm::bits(float(ef.lc_exec_state)); return true;
        case EF_EXEC_SOURCE: out_w = is_int ? uint32_t(ef.lc_exec_source) : nbvm::bits(float(ef.lc_exec_source)); return true;
        case EF_RANDOM_SEED: out_w = is_int ? uint32_t(int32_t(ef.random_seed)) : nbvm::bits(float(ef.random_seed)); return true;
        case EF_SPAWN_INTERVAL: if (!ef.has_spawn_batch) return false; out_w = is_int ? uint32_t(int32_t(ef.spawn_interval)) : nbvm::bits(float(ef.spawn_interval)); return true;
        case EF_START_DT: if (!ef.has_spawn_batch) return false; out_w = is_int ? uint32_t(int32_t(ef.start_dt)) : nbvm::bits(float(ef.start_dt)); return true;
        case EF_SPAWN_GROUP: if (!ef.has_spawn_batch) return false; out_w = is_int ? uint32_t(int32_t(ef.spawn_group)) : nbvm::bits(float(ef.spawn_group)); return true;
        default: return false;
        }
    };

    const bool use_baked =
        baked_default_words && baked_has_default && baked_default_words->size() == constants.size() &&
        baked_has_default->size() == constants.size();
    const NBEmitterFastFrame &eff_prev_ef = prev_ef.valid ? prev_ef : cur_ef;
    const NBPlayerFastWords &pw_cur = snap.cur_pw;
    const NBPlayerFastWords &pw_prev = snap.prev_pw.valid ? snap.prev_pw : snap.cur_pw;

    job.const_words.resize(constants.size());
    for (size_t ci = 0; ci < constants.size(); ++ci) {
        const auto &b = constants[ci];
        const auto &slot = fast_const_plan[ci];
        switch (slot.kind) {
        case FastConstSlot::Literal:
            job.const_words[ci] = b.literal_word;
            continue;
        case FastConstSlot::BakedDefault:
            job.const_words[ci] = (*baked_default_words)[ci];
            continue;
        case FastConstSlot::UserParam:
            if (!fast_plan_user_valid || ci >= fast_plan_user_words.size())
                return false;
            job.const_words[ci] = fast_plan_user_words[ci];
            continue;
        case FastConstSlot::EmitterField: {
            uint32_t w = 0;
            if (b.previous) {
                if (read_ef_word(eff_prev_ef, slot.field_id, b.component, b.integer, w) ||
                    read_ef_word(cur_ef, slot.field_id, b.component, b.integer, w)) {
                    job.const_words[ci] = w;
                    continue;
                }
            } else if (read_ef_word(cur_ef, slot.field_id, b.component, b.integer, w)) {
                job.const_words[ci] = w;
                continue;
            }
            if (use_baked && (*baked_has_default)[ci]) {
                job.const_words[ci] = (*baked_default_words)[ci];
                continue;
            }
            return false;
        }
        case FastConstSlot::SysSlot: {
            uint32_t w = 0;
            if (b.previous && snap.prev_sys_raw &&
                snap.cur_sys_layout->read_flat_word_raw(*snap.prev_sys_raw, slot.sys_slot, b.component, b.integer, w)) {
                job.const_words[ci] = w;
                continue;
            }
            if (snap.cur_sys_layout->read_flat_word_raw(*snap.cur_sys_raw, slot.sys_slot, b.component, b.integer, w)) {
                job.const_words[ci] = w;
                continue;
            }
            if (use_baked && (*baked_has_default)[ci]) {
                job.const_words[ci] = (*baked_default_words)[ci];
                continue;
            }
            return false;
        }
        case FastConstSlot::PlayerWord: {
            uint32_t w = 0;
            if (pw_cur.valid) {
                if (b.previous) {
                    if (read_pw_word(pw_prev, slot.field_id, b.component, b.integer, w) ||
                        read_pw_word(pw_cur, slot.field_id, b.component, b.integer, w)) {
                        job.const_words[ci] = w;
                        continue;
                    }
                } else if (read_pw_word(pw_cur, slot.field_id, b.component, b.integer, w)) {
                    job.const_words[ci] = w;
                    continue;
                }
            }
            if (use_baked && (*baked_has_default)[ci]) {
                job.const_words[ci] = (*baked_default_words)[ci];
                continue;
            }
            return false;
        }
        default:
            return false;
        }
    }

    job.retained_raw_ds0 = (raw_ds0 && *raw_ds0) ? std::shared_ptr<const void>(*raw_ds0) : std::shared_ptr<const void>();
    job.in_ptrs.assign(inputs.size(), nullptr);
    job.in_sizes.assign(inputs.size(), 0);
    job.in_inline_idx.assign(inputs.size(), -1);
    job.inline_ds1_words.clear();
    if (!inputs.empty()) {
        if (!raw_ds0 || !*raw_ds0)
            return false;
        for (size_t ii = 0; ii < inputs.size(); ++ii) {
            const auto &binding = inputs[ii];
            const int required = binding.broadcast ? 1 : count;
            const auto &rcols = binding.integer ? (*raw_ds0)->ints : (*raw_ds0)->floats;
            if (binding.component < 0 || size_t(binding.component) >= rcols.size())
                return false;
            const auto &col = rcols[size_t(binding.component)];
            if (int(col.size()) < required)
                return false;
            job.in_ptrs[ii] = col.data();
            job.in_sizes[ii] = col.size();
        }
    }
    return true;
}

// Only prepared CPU comparison jobs may replace the local initial state.
bool NBNativeVMExecutor::bind_batch_state(NBVMPodJob &job, const Dictionary &record) {
    if (!job.use_inline_random || job.count <= 0 || job.capacity <= 0 ||
        record.get("instances", Variant()) != Variant(job.count) ||
        record.get("max_instances_per_chunk", Variant()) != Variant(job.capacity) ||
        record.get("words", Variant()).get_type() != Variant::ARRAY ||
        record.get("counters", Variant()).get_type() != Variant::ARRAY)
        return false;
    Ref<NBNativeVMRandom> captured;
    captured.instantiate();
    if (!captured->configure(record["words"], record["counters"]))
        return false;
    job.retained_random = captured;
    job.random = captured.ptr();
    job.use_inline_random = false;
    return true;
}

void NBNativeVMExecutor::run_pod_job(NBVMPodJob &job) {
    const NBNativeVMExecutor &exec = *job.executor;
    const int count = job.count;
    const int capacity = job.capacity;
    const int ds_off = job.ds0_offset;
    const int padded = ((count + 3) & ~3) + 4;

    size_t total_words = size_t(job.temporary_count) * size_t(capacity) + 4 * exec.constants.size();
    for (const auto &binding : exec.inputs)
        total_words += size_t(padded + ds_off) + (binding.broadcast ? 4 : 0);
    for (size_t n = 0; n < exec.outputs.size(); ++n)
        total_words += size_t(padded + ds_off);

    static thread_local std::vector<uint32_t> tls_pool;
    if (tls_pool.size() < total_words)
        tls_pool.resize(total_words);
    if (total_words > 0)
        std::memset(tls_pool.data(), 0, total_words * sizeof(uint32_t));
    size_t pool_cursor = 0;
    auto storage = [&](size_t word_count, bool broadcast = false) -> Register {
        uint32_t *ptr = tls_pool.data() + pool_cursor;
        pool_cursor += word_count;
        return {ptr, word_count, 0, broadcast};
    };

    static thread_local std::vector<Register> tls_registers;
    if (tls_registers.size() < size_t(job.register_count))
        tls_registers.resize(size_t(job.register_count));
    std::vector<Register> &registers = tls_registers;
    for (int n = 0; n < job.temporary_count; ++n)
        registers[n] = storage(size_t(capacity));

    Register constant_words = storage(4 * exec.constants.size(), true);
    size_t coff = 0;
    for (size_t ci = 0; ci < exec.constants.size(); ++ci) {
        const uint32_t bits = job.const_words[ci];
        constant_words.words[coff + 0] = bits;
        constant_words.words[coff + 1] = bits;
        constant_words.words[coff + 2] = bits;
        constant_words.words[coff + 3] = bits;
        registers[exec.constants[ci].reg] = {constant_words.words, constant_words.size, coff, true};
        coff += 4;
    }

    for (size_t ii = 0; ii < exec.inputs.size(); ++ii) {
        const auto &binding = exec.inputs[ii];
        Register reg = storage(size_t(padded + ds_off));
        size_t copied = std::min<size_t>(job.in_sizes[ii], reg.size);
        const uint32_t *src_ptr =
            (ii < job.in_inline_idx.size() && job.in_inline_idx[ii] >= 0)
                ? &job.inline_ds1_words[size_t(job.in_inline_idx[ii])]
                : job.in_ptrs[ii];
        if (copied && src_ptr)
            std::memcpy(reg.words, src_ptr, copied * sizeof(uint32_t));
        reg.offset = size_t(ds_off);
        if (binding.broadcast) {
            Register bc = storage(4, true);
            uint32_t v = reg.words[ds_off];
            bc.words[0] = bc.words[1] = bc.words[2] = bc.words[3] = v;
            reg = bc;
        }
        registers[binding.reg] = reg;
        registers[binding.base] = reg;
    }

    std::vector<Register> out_f_regs, out_i_regs;
    for (const auto &binding : exec.outputs) {
        if (binding.component == 65535) {
            registers[binding.reg] = storage(size_t(padded + ds_off));
            registers[binding.reg].offset = size_t(ds_off);
            continue;
        }
        auto &cols = binding.integer ? out_i_regs : out_f_regs;
        if (size_t(binding.component) >= cols.size())
            cols.resize(size_t(binding.component) + 1);
        if (!cols[binding.component].words)
            cols[binding.component] = storage(size_t(padded + ds_off));
        registers[binding.reg] = cols[binding.component];
        registers[binding.reg].offset = size_t(ds_off);
    }

    int out_count = 0;
    job.out_indices.clear();
    job.out_indices.reserve(size_t(count));
    std::vector<int> mask;
    mask.reserve(size_t(capacity));
    const float *cam_ptr = job.has_camera_props ? job.camera_props.data() : nullptr;

    for (int start = 0; start < count; start += capacity) {
        const int actual = std::min(capacity, count - start);
        const int lanes = (actual + 3) & ~3;
        mask.clear();
        bool acquired = false;
        for (const auto &b : exec.inputs)
            if (!b.broadcast)
                registers[b.reg].offset = size_t(ds_off + start);
        for (const auto &b : exec.outputs)
            registers[b.reg].offset = size_t(ds_off + out_count);

        for (const auto &op : exec.code) {
            if (op.kind == Done)
                break;
            if (op.kind == AcquireIndex) {
                mask.clear();
                for (int lane = 0; lane < actual; lane++)
                    if (registers[op.inputs[0]].read(lane) & 0x80000000u)
                        mask.push_back(lane);
                acquired = true;
            } else if (op.kind == Output) {
                if (!acquired) {
                    job.ok = false;
                    job.error_msg = "VM output before acquireindex.";
                    return;
                }
                for (size_t col = 0; col < op.inputs.size(); col++)
                    compact(registers[op.inputs[col]], registers[op.outputs[col]], mask, actual);
            } else if (op.kind == ExecIndex || op.kind == ExecIndexF || op.kind == ExecIndexAdd) {
                for (int lane = 0; lane < lanes; lane++) {
                    uint32_t index = uint32_t(lane + (lanes > 4 ? start : 0));
                    uint32_t value = op.kind == ExecIndexF ? nbvm::bits(float(index)) : index;
                    if (op.kind == ExecIndexAdd)
                        value += registers[op.inputs[0]].read(lane);
                    registers[op.outputs[0]].write(lane, value);
                }
            } else if (op.kind == AcquireId) {
                String id_err;
                Register &out0 = registers[op.outputs[0]], &out1 = registers[op.outputs[1]];
                if (!job.ids || !job.ids->acquire_native(actual, out0.words + out0.offset, out1.words + out1.offset, id_err)) {
                    job.ok = false;
                    job.error_msg = "Failed to acquire persistent ID.";
                    return;
                }
            } else if (op.kind == UpdateId) {
                if (!acquired) {
                    job.ok = false;
                    job.error_msg = "Persistent ID update before acquireindex.";
                    return;
                }
                const Register &in0 = registers[op.inputs[0]];
                String id_err;
                if (!job.ids || in0.broadcast ||
                    !job.ids->update_native(in0.words + in0.offset, actual, mask, ds_off + out_count, id_err)) {
                    job.ok = false;
                    job.error_msg = "Failed to update persistent ID.";
                    return;
                }
            } else if (op.kind == Random || op.kind == RandomAdd || op.kind == Random2x) {
                for (int group = 0; group < lanes; group += 4) {
                    std::array<uint32_t, 4> a{}, b{};
                    bool rng_ok = false;
                    if (job.use_inline_random) {
                        rng_ok = NBNativeVMRandom::next_pod(job.inline_rand_words, job.inline_rand_counters, a) &&
                                 (op.kind != Random2x ||
                                  NBNativeVMRandom::next_pod(job.inline_rand_words, job.inline_rand_counters, b));
                    } else if (job.random) {
                        rng_ok = job.random->next(a) && (op.kind != Random2x || job.random->next(b));
                    }
                    if (!rng_ok) {
                        job.ok = false;
                        job.error_msg = "Native random state is not initialized.";
                        return;
                    }
                    for (int lane = 0; lane < 4; lane++) {
                        uint32_t multiplier = registers[op.inputs[0]].read(group + lane),
                                 value = nbvm::VectorMultiply(nbvm::bits(float(a[lane] >> 9) / 8388608.f),
                                                              multiplier);
                        if (op.kind == RandomAdd)
                            value = nbvm::VectorAdd(value, registers[op.inputs[1]].read(group + lane));
                        registers[op.outputs[0]].write(group + lane, value);
                        if (op.kind == Random2x)
                            registers[op.outputs[1]].write(
                                group + lane, nbvm::VectorMultiply(
                                                  nbvm::bits(float(b[lane] >> 9) / 8388608.f), multiplier));
                    }
                }
            } else if (op.kind == ExternalCall) {
                const auto &binding = exec.external[op.function];
                for (int lane = 0; lane < actual; lane++) {
                    nbvm::ExternalInputs operands{};
                    for (size_t n = binding.has_instance_pointer() ? 1 : 0; n < op.inputs.size(); n++)
                        operands[n] = registers[op.inputs[n]].read(lane);
                    nbvm::ExternalOutputs values{};
                    binding.sample_pod(operands, cam_ptr, cam_ptr ? 15 : 0, values);
                    for (int c = 0; c < binding.width; c++)
                        if (op.outputs[c] != 65535)
                            registers[op.outputs[c]].write(lane, values[c]);
                }
            } else if (op.kind == Primitive) {
                std::array<nbvm::KernelRead, 5> source{};
                std::array<uint32_t *, 2> target{};
                for (size_t n = 0; n < op.inputs.size(); n++) {
                    const auto &reg = registers[op.inputs[n]];
                    source[n] = {reg.words + reg.offset, reg.broadcast};
                }
                for (size_t n = 0; n < op.outputs.size(); n++) {
                    auto &reg = registers[op.outputs[n]];
                    target[n] = reg.words + reg.offset;
                }
                op.kernel(source, target, lanes);
            } else {
                for (int lane = 0; lane < lanes; lane++) {
                    std::array<uint32_t, 5> operands{};
                    for (size_t n = 0; n < op.inputs.size(); n++)
                        operands[n] = registers[op.inputs[n]].read(lane);
                    if (op.kind == SinCos) {
                        registers[op.outputs[0]].write(lane, nbvm::VectorSin(operands[0]));
                        registers[op.outputs[1]].write(lane, nbvm::VectorCos(operands[0]));
                    } else {
                        uint32_t value = nbvm::scalar(nbvm::Op(op.primitive), operands);
                        for (int out : op.outputs)
                            registers[out].write(lane, value);
                    }
                }
            }
        }
        if (acquired) {
            out_count += int(mask.size());
            for (int lane : mask)
                job.out_indices.push_back(start + lane);
        }
    }

    job.out_count = out_count;
    job.out_floats.resize(out_f_regs.size());
    for (size_t ci = 0; ci < out_f_regs.size(); ++ci) {
        job.out_floats[ci].resize(size_t(out_count));
        if (out_count > 0 && out_f_regs[ci].words)
            std::memcpy(job.out_floats[ci].data(), out_f_regs[ci].words + ds_off,
                        size_t(out_count) * sizeof(uint32_t));
    }
    job.out_ints.resize(out_i_regs.size());
    for (size_t ci = 0; ci < out_i_regs.size(); ++ci) {
        job.out_ints[ci].resize(size_t(out_count));
        if (out_count > 0 && out_i_regs[ci].words)
            std::memcpy(job.out_ints[ci].data(), out_i_regs[ci].words + ds_off,
                        size_t(out_count) * sizeof(uint32_t));
    }
}

Dictionary NBNativeVMExecutor::build_pod_output_dataset(const std::vector<std::vector<uint32_t>> &floats,
                                                        const std::vector<std::vector<uint32_t>> &ints) {
    Dictionary output;
    static const String k_f32("float32"), k_i32("int32");
    Array f_cols;
    if (!floats.empty()) {
        f_cols.resize(int64_t(floats.size()));
        for (size_t ci = 0; ci < floats.size(); ++ci) {
            PackedFloat32Array arr;
            const size_t n = floats[ci].size();
            arr.resize(int64_t(n));
            if (n > 0)
                std::memcpy(arr.ptrw(), floats[ci].data(), n * sizeof(uint32_t));
            f_cols[int64_t(ci)] = arr;
        }
    }
    Array i_cols;
    if (!ints.empty()) {
        i_cols.resize(int64_t(ints.size()));
        for (size_t ci = 0; ci < ints.size(); ++ci) {
            PackedInt32Array arr;
            const size_t n = ints[ci].size();
            arr.resize(int64_t(n));
            if (n > 0)
                std::memcpy(arr.ptrw(), ints[ci].data(), n * sizeof(uint32_t));
            i_cols[int64_t(ci)] = arr;
        }
    }
    output[k_f32] = f_cols;
    output[k_i32] = i_cols;
    return output;
}
