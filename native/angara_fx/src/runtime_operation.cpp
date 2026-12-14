#include "runtime_operation.h"
#include "curve_evaluator.h"
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
namespace godot {
namespace {
thread_local const NBCachedOp *g_tl_active_op = nullptr;
} // namespace

NBCachedOpScope::NBCachedOpScope(const NBCachedOp *cur) : prev(g_tl_active_op) {
    g_tl_active_op = cur;
}

NBCachedOpScope::~NBCachedOpScope() {
    g_tl_active_op = prev;
}

Variant NBNativeRuntimeOperations::fast_input(const Ref<Resource> &op, const String &key,
                                              const Variant &fallback, int64_t occurrence) {
    if (op.is_null())
        return fallback;
    if (g_tl_active_op && g_tl_active_op->op == op.ptr() && g_tl_active_op->has_indexed)
        return input_value(g_tl_active_op->indexed, key, fallback, occurrence);
    return op->call("get_input", key, fallback, occurrence);
}

String NBNativeRuntimeOperations::fast_stable_id(const Ref<Resource> &op) {
    if (op.is_null())
        return String();
    if (g_tl_active_op && g_tl_active_op->op == op.ptr())
        return g_tl_active_op->stable_id;
    return op->get("stable_id");
}

String NBNativeRuntimeOperations::fast_module_name(const Ref<Resource> &op) {
    if (op.is_null())
        return String();
    if (g_tl_active_op && g_tl_active_op->op == op.ptr())
        return g_tl_active_op->module_name;
    return op->get("module_name");
}

String NBNativeRuntimeOperations::fast_alias_name(const Ref<Resource> &op) {
    if (op.is_null())
        return String();
    if (g_tl_active_op && g_tl_active_op->op == op.ptr())
        return g_tl_active_op->alias_name;
    return op->get("alias_name");
}

String NBNativeRuntimeOperations::fast_operation_kind(const Ref<Resource> &op) {
    if (op.is_null())
        return String();
    if (g_tl_active_op && g_tl_active_op->op == op.ptr())
        return g_tl_active_op->operation_kind;
    return op->get("operation_kind");
}
void NBNativeRuntimeOperations::_bind_methods() {
    ClassDB::bind_static_method(
        "NBNativeRuntimeOperations",
        D_METHOD("refresh_emitters", "emitters", "runtime_script", "input_script", "writes"),
        &NBNativeRuntimeOperations::refresh_emitters);
    ClassDB::bind_static_method("NBNativeRuntimeOperations", D_METHOD("references", "value", "output"),
                                &NBNativeRuntimeOperations::references);
    ClassDB::bind_static_method("NBNativeRuntimeOperations", D_METHOD("signature", "operation"),
                                &NBNativeRuntimeOperations::signature);
    ClassDB::bind_static_method("NBNativeRuntimeOperations",
                                D_METHOD("create", "operation", "runtime_script", "input_script"),
                                &NBNativeRuntimeOperations::create);
    ClassDB::bind_static_method("NBNativeRuntimeOperations", D_METHOD("prepare_value", "value", "type"),
                                &NBNativeRuntimeOperations::prepare_value, DEFVAL(String()));
    ClassDB::bind_static_method("NBNativeRuntimeOperations",
                                D_METHOD("input_value", "indexed", "key", "fallback", "occurrence"),
                                &NBNativeRuntimeOperations::input_value, DEFVAL(Variant()), DEFVAL(0));
    ClassDB::bind_static_method("NBNativeRuntimeOperations",
                                D_METHOD("grid2d_step_stamp", "prev", "scratch", "alpha"),
                                &NBNativeRuntimeOperations::grid2d_step_stamp);
    ClassDB::bind_static_method("NBNativeRuntimeOperations",
                                D_METHOD("grid2d_step_wave", "curr", "prev", "w", "h", "c2", "damp"),
                                &NBNativeRuntimeOperations::grid2d_step_wave);
    ClassDB::bind_static_method("NBNativeRuntimeOperations",
                                D_METHOD("grid2d_step_diffusion", "curr", "w", "h", "diff", "damp"),
                                &NBNativeRuntimeOperations::grid2d_step_diffusion);
    ClassDB::bind_static_method("NBNativeRuntimeOperations",
                                D_METHOD("grid2d_pack_rgba", "curr", "w", "h"),
                                &NBNativeRuntimeOperations::grid2d_pack_rgba);
}
void NBNativeRuntimeOperations::refresh_emitters(const Array &emitters, const Ref<Script> &runtime_script,
                                                 const Ref<Script> &input_script, const Dictionary &writes) {
    if (runtime_script.is_null() || input_script.is_null())
        return;
    const bool is_editor = Engine::get_singleton() && Engine::get_singleton()->is_editor_hint();
    for (int n = 0; n < emitters.size(); ++n) {
        Dictionary emitter = emitters[n];
        Dictionary plan = emitter["plan"];
        if (emitter.has("gpu"))
            continue;
        if (emitter.has("native_vm") && !bool(plan.get("vm_authored_spawn", false)) &&
            !bool(plan.get("vm_authored_update", false)))
            continue;
        Dictionary stages = plan["stages"];
        if (!is_editor && plan.has("runtime_source_stages"))
            continue;
        bool changed = false;
        if (!plan.has("runtime_source_stages")) {
            Dictionary source_copy;
            Dictionary own_stages;
            Array stage_keys = stages.keys();
            for (int sk = 0; sk < stage_keys.size(); ++sk) {
                Variant val = stages[stage_keys[sk]];
                if (val.get_type() == Variant::ARRAY) {
                    Array arr = val;
                    source_copy[stage_keys[sk]] = arr.duplicate(false);
                    own_stages[stage_keys[sk]] = arr.duplicate(false);
                } else {
                    source_copy[stage_keys[sk]] = val;
                    own_stages[stage_keys[sk]] = val;
                }
            }
            plan["runtime_source_stages"] = source_copy;
            plan["stages"] = own_stages;
            stages = own_stages;
        }
        Dictionary source_stages = plan["runtime_source_stages"];
        Array names = source_stages.keys();
        for (int stage = 0; stage < names.size(); ++stage) {
            Array source = source_stages[names[stage]], current = stages[names[stage]];
            if (current.size() != source.size()) {
                current = source.duplicate(false);
                stages[names[stage]] = current;
            }
            for (int index = 0; index < source.size(); ++index) {
                Ref<Resource> prepared = current[index], operation = source[index];
                if (prepared.is_null() || !runtime_script->instance_has(prepared.ptr()) ||
                    prepared->get("source") != Variant(operation) ||
                    int64_t(prepared->get("source_signature")) != signature(operation)) {
                    current[index] = create(operation, runtime_script, input_script);
                    changed = true;
                }
            }
        }
        if (changed) {
            Dictionary reads;
            reads["Particles.Position"] = true;
            reads["StackContext.Position"] = true;
            reads["Particles.NormalizedAge"] = true;
            bool known = true;
            Array operations = source_stages.get("ParticleUpdate", Array());
            for (int i = 0; i < operations.size(); ++i) {
                Ref<Resource> operation = operations[i];
                if (operation.is_null() || !bool(operation->get("enabled")))
                    continue;
                if (String(operation->get("operation_kind")) != "assignment" &&
                    !writes.has(operation->get("module_name")))
                    known = false;
                Array inputs = operation->get("inputs");
                for (int j = 0; j < inputs.size(); ++j) {
                    Ref<Resource> input = inputs[j];
                    if (input.is_valid())
                        references(input->get("value"), reads);
                }
            }
            if (known)
                plan["context_reads"] = reads;
            else
                plan.erase("context_reads");
        }
    }
}
void NBNativeRuntimeOperations::references(const Variant &value, Dictionary output) {
    references_depth(value, output, 0);
}
void NBNativeRuntimeOperations::references_depth(const Variant &value, Dictionary output, int depth) {
    if (depth > 256)
        return;
    if (value.get_type() == Variant::DICTIONARY) {
        Dictionary d = value;
        if (d.get("kind", Variant()) == Variant("reference"))
            output[String(d.get("name", ""))] = true;
        Array children = d.values();
        for (int n = 0; n < children.size(); ++n)
            references_depth(children[n], output, depth + 1);
    } else if (value.get_type() == Variant::ARRAY) {
        Array children = value;
        for (int n = 0; n < children.size(); ++n)
            references_depth(children[n], output, depth + 1);
    }
}
int64_t NBNativeRuntimeOperations::signature(const Ref<Resource> &operation) {
    if (operation.is_null())
        return 0;
    Array values;
    for (const char *field :
         {"stable_id", "module_name", "alias_name", "enabled", "operation_kind", "target_type"})
        values.append(operation->get(field));
    Array inputs = operation->get("inputs");
    for (int n = 0; n < inputs.size(); ++n) {
        Ref<Resource> input = inputs[n];
        if (input.is_null())
            continue;
        Array row;
        row.append(input->get("input_name"));
        row.append(input->get("target_type"));
        row.append(input->get("value"));
        values.append(row);
    }
    return UtilityFunctions::hash(values);
}
Ref<Resource> NBNativeRuntimeOperations::create(const Ref<Resource> &operation,
                                                const Ref<Script> &runtime_script,
                                                const Ref<Script> &input_script) {
    if (operation.is_null() || runtime_script.is_null() || input_script.is_null())
        return Ref<Resource>();
    Ref<Resource> result = runtime_script->call("new");
    if (result.is_null())
        return result;
    result->set("source", operation);
    result->set("source_signature", signature(operation));
    for (const char *field :
         {"stable_id", "module_name", "alias_name", "enabled", "line", "operation_kind", "target_type"})
        result->set(field, operation->get(field));
    Array inputs = operation->get("inputs");
    TypedArray<Resource> prepared;
    Dictionary indexed;
    for (int n = 0; n < inputs.size(); ++n) {
        Ref<Resource> input = inputs[n], copy = input_script->call("new");
        if (input.is_null() || copy.is_null())
            return Ref<Resource>();
        String name = input->get("input_name"), type = input->get("target_type");
        Variant value = prepare_value(input->get("value"), type);
        copy->set("input_name", name);
        copy->set("target_type", type);
        copy->set("value", value);
        prepared.append(copy);
        Array occurrences = indexed.get(name, Array());
        occurrences.append(value);
        indexed[name] = occurrences;
    }
    result->set("inputs", prepared);
    result->set("indexed", indexed);
    return result;
}
Variant NBNativeRuntimeOperations::prepare_value(const Variant &value, const String &type) {
    return prepare_depth(value, type, 0);
}
Variant NBNativeRuntimeOperations::prepare_depth(const Variant &value, const String &type, int depth) {
    if (depth > 256)
        return value;
    bool curve_type = type == "DI<Curve>" || type == "DI<ColorCurve>" || type == "DI<Vector2DCurve>" ||
                      type == "DI<VectorCurve>";
    if (curve_type && !(value.get_type() == Variant::DICTIONARY &&
                        Dictionary(value).get("kind", Variant()) == Variant("reference")))
        return NBNativeCurves::prepare(value, type);
    if (value.get_type() != Variant::DICTIONARY)
        return value;
    Dictionary original = value, result = original.duplicate();
    String kind = original.get("kind", "");
    if (kind == "curve")
        result["_prepared_curve"] = NBNativeCurves::prepare(value, "DI<Curve>");
    if (kind != "call")
        return result;
    String call = original.get("name", ""), curve_key, curve_target;
    if (call == "FloatFromCurve") {
        curve_key = "FloatCurve";
        curve_target = "DI<Curve>";
    } else if (call == "ColorFromCurve") {
        curve_key = "ColorCurve";
        curve_target = "DI<ColorCurve>";
    } else if (call == "Vector2DFromCurve") {
        curve_key = "Vector2Curve";
        curve_target = "DI<Vector2DCurve>";
    } else if (call == "VectorFromCurve") {
        curve_key = "VectorCurve";
        curve_target = "DI<VectorCurve>";
    }
    Array arguments = original.get("arguments", Array()), prepared;
    Dictionary indexed;
    for (int n = 0; n < arguments.size(); ++n) {
        Dictionary argument = arguments[n], copy = argument.duplicate();
        String name = copy.get("name", "");
        copy["value"] =
            prepare_depth(argument.get("value", Variant()),
                          !curve_target.is_empty() && name == curve_key ? curve_target : String(), depth + 1);
        prepared.append(copy);
        if (!indexed.has(name))
            indexed[name] = copy["value"];
    }
    result["arguments"] = prepared;
    result["_indexed_arguments"] = indexed;
    return result;
}
Variant NBNativeRuntimeOperations::input_value(const Dictionary &indexed, const String &key,
                                               const Variant &fallback, int64_t occurrence) {
    if (!indexed.has(key))
        return fallback;
    Array values = indexed[key];
    return occurrence >= 0 && occurrence < values.size() ? values[occurrence] : fallback;
}

PackedFloat32Array NBNativeRuntimeOperations::grid2d_step_stamp(const PackedFloat32Array &prev,
                                                                const PackedFloat32Array &scratch,
                                                                double alpha) {
    const int64_t n = std::min(prev.size(), scratch.size());
    PackedFloat32Array out;
    out.resize(n);
    const float *p = prev.ptr();
    const float *s = scratch.ptr();
    float *o = out.ptrw();
    const float a = float(alpha);
    for (int64_t i = 0; i < n; ++i)
        o[i] = p[i] + (s[i] - p[i]) * a;
    return out;
}

PackedFloat32Array NBNativeRuntimeOperations::grid2d_step_wave(const PackedFloat32Array &curr,
                                                               const PackedFloat32Array &prev,
                                                               int64_t w, int64_t h,
                                                               double c2_in, double damp_in) {
    const int64_t n = w * h;
    PackedFloat32Array out;
    out.resize(n);
    if (curr.size() < n || prev.size() < n || w < 3 || h < 3)
        return out;
    const float *c = curr.ptr();
    const float *p = prev.ptr();
    float *o = out.ptrw();
    std::fill(o, o + n, 0.0f);
    const float c2 = float(c2_in);
    const float damp = float(damp_in);
    for (int64_t y = 1; y < h - 1; ++y) {
        const int64_t row = y * w;
        for (int64_t x = 1; x < w - 1; ++x) {
            const int64_t idx = row + x;
            const float lap = c[idx - 1] + c[idx + 1] + c[idx - w] + c[idx + w] - 4.0f * c[idx];
            const float nxt = (2.0f * c[idx] - p[idx] + c2 * lap) * damp;
            o[idx] = nxt < -2.0f ? -2.0f : (nxt > 2.0f ? 2.0f : nxt);
        }
    }
    return out;
}

PackedFloat32Array NBNativeRuntimeOperations::grid2d_step_diffusion(const PackedFloat32Array &curr,
                                                                    int64_t w, int64_t h,
                                                                    double diff_in, double damp_in) {
    const int64_t n = w * h;
    PackedFloat32Array out;
    out.resize(n);
    if (curr.size() < n || w < 3 || h < 3)
        return out;
    const float *c = curr.ptr();
    float *o = out.ptrw();
    std::fill(o, o + n, 0.0f);
    const float diff = float(diff_in);
    const float damp = float(damp_in);
    for (int64_t y = 1; y < h - 1; ++y) {
        const int64_t row = y * w;
        for (int64_t x = 1; x < w - 1; ++x) {
            const int64_t idx = row + x;
            const float avg = (c[idx - 1] + c[idx + 1] + c[idx - w] + c[idx + w]) * 0.25f;
            const float nxt = (c[idx] + (avg - c[idx]) * diff) * damp;
            o[idx] = nxt < 0.0f ? 0.0f : (nxt > 2.0f ? 2.0f : nxt);
        }
    }
    return out;
}

PackedByteArray NBNativeRuntimeOperations::grid2d_pack_rgba(const PackedFloat32Array &curr,
                                                            int64_t w, int64_t h) {
    const int64_t n = w * h;
    PackedByteArray out;
    out.resize(n * 4);
    if (curr.size() < n || w < 1 || h < 1)
        return out;
    const float *c = curr.ptr();
    uint8_t *rgba = out.ptrw();
    auto to_u8 = [](float v) -> uint8_t {
        int iv = int((v * 0.5f + 0.5f) * 255.0f);
        return uint8_t(iv < 0 ? 0 : (iv > 255 ? 255 : iv));
    };
    for (int64_t y = 0; y < h; ++y) {
        const int64_t row = y * w;
        const int64_t ym = (y > 0 ? y - 1 : 0) * w;
        const int64_t yp = (y + 1 < h ? y + 1 : h - 1) * w;
        for (int64_t x = 0; x < w; ++x) {
            const int64_t idx = row + x;
            const int64_t xm = x > 0 ? x - 1 : 0;
            const int64_t xp = x + 1 < w ? x + 1 : w - 1;
            const float gx = (c[row + xp] - c[row + xm]) * 0.5f;
            const float gy = (c[yp + x] - c[ym + x]) * 0.5f;
            const int64_t b = idx * 4;
            rgba[b + 0] = to_u8(gx);
            rgba[b + 1] = to_u8(gy);
            rgba[b + 2] = to_u8(c[idx]);
            rgba[b + 3] = 255;
        }
    }
    return out;
}
} // namespace godot
