#pragma once

#include "value_evaluator.h"
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <cmath>

namespace godot::nbstate {
inline Array floats(Variant raw) {
    if (raw.get_type() == Variant::STRING)
        raw = JSON::parse_string(raw);
    if (raw.get_type() == Variant::DICTIONARY)
        raw = Dictionary(raw).get("FloatData", Variant());
    if (raw.get_type() != Variant::ARRAY)
        return {};
    const Array values = raw;
    for (int i = 0; i < values.size(); ++i)
        if ((values[i].get_type() != Variant::FLOAT && values[i].get_type() != Variant::INT) ||
            !std::isfinite(double(values[i])))
            return {};
    return values;
}

inline String constant_array(const Array &values) {
    String result = "float[" + String::num_int64(values.size()) + "](";
    for (int i = 0; i < values.size(); ++i) {
        if (i > 0)
            result += ",";
        result += "float(" + String::num_real(double(values[i])) + ")";
    }
    return result + ")";
}

// The array module uses an inclusive integer draw over its element indices.
// Keep the caller's evaluation policy and the compiled random site.
inline Dictionary index_call(const Array &args, int count) {
    Array inputs;
    for (int i = 0; i < args.size(); ++i) {
        Dictionary a = args[i];
        const String name = a.get("name", "");
        if (name == "EvaluationType" || name == "RandomnessMode")
            inputs.append(a);
    }
    for (const char *name : {"Minimum", "Maximum"}) {
        Dictionary a;
        a["name"] = name;
        a["value"] = String(name) == "Minimum" ? 0 : count - 1;
        inputs.append(a);
    }
    Dictionary call;
    call["kind"] = "call";
    call["name"] = "RandomRangeInt";
    call["arguments"] = inputs;
    return call;
}
inline String prefix(const Ref<Resource> &op) {
    String alias = op->get("alias_name");
    if (alias.is_empty())
        alias = op->get("module_name");
    if (alias.begins_with("V2/SubUVAnimation"))
        alias = "SubUVAnimation";
    return String("Particles.") + alias + ".";
}
inline bool has_loop_clock(const Ref<Resource> &op) {
    return NBNativeValues::enum_name(op->call("get_input", "SubUVAnimationMode", "Linear")) == "InfiniteLoop" &&
           NBNativeValues::enum_name(op->call("get_input", "PlaybackMode", "")) == "LoopsPerSecond";
}
inline Dictionary outputs(const Ref<Resource> &op) {
    const String name = op->get("module_name");
    Dictionary result;
    if ((name == "RotateAroundPoint" || name == "Location/RotateAroundPoint") &&
        op->call("get_input", "RotationPhase", Variant()).get_type() != Variant::NIL) {
        const String domain = prefix(op);
        result[domain + String("IncrementingCounter")] = "float";
        result[domain + String("VectorFromCenter")] = "vec3";
    } else if (name.begins_with("V2/SubUVAnimation") && has_loop_clock(op)) {
        const String domain = prefix(op);
        result[domain + String("AccumulatedLoopTime")] = "float";
        result[domain + String("DoOnce")] = "bool";
    } else if (name == "DoOnce") {
        const String domain = prefix(op);
        result[domain + String("TriggeredOnce")] = "bool";
        result[domain + String("Execute")] = "bool";
    } else if (name == "Timeline") {
        const String domain = prefix(op);
        for (const char *key : {"Time", "NormalizedTime", "InverseNormalizedTime", "Float"})
            result[domain + String(key)] = "float";
        result[domain + String("IsPlaying")] = "bool";
        result[domain + String("IsRewinding")] = "bool";
    }
    return result;
}
inline String particle_key(const String &key) {
    return key.begins_with("StackContext.") ? String("Particles.") + key.substr(13) : key;
}
// Renderer paths are indices into the emitter's authored list, including
// disabled renderers. A missing or ambiguous binding cannot define wrapping.
inline Ref<Resource> bound_renderer(const Ref<Resource> &emitter, Variant binding, const String &type) {
    if (emitter.is_null())
        return {};
    if (binding.get_type() == Variant::STRING)
        binding = JSON::parse_string(binding);
    if (binding.get_type() != Variant::DICTIONARY)
        return {};
    const Variant target = Dictionary(binding).get(type, Variant());
    String path;
    if (target.get_type() == Variant::DICTIONARY) {
        path = Dictionary(target).get("refPath", "");
    } else if (target.get_type() == Variant::STRING) {
        // Earlier bridge versions encoded reflected renderer objects as a
        // class-qualified Unreal reference instead of a refPath dictionary.
        const String value = target;
        const String tag = String("/Script/Niagara.Niagara") + type + "Properties'";
        if (!value.begins_with(tag) || !value.ends_with("'"))
            return {};
        path = value.substr(tag.length(), value.length() - tag.length() - 1);
    } else {
        return {};
    }
    const String prefix = String("dfxself://renderer/") + String(emitter->get("display_name")) + "/";
    if (!path.begins_with(prefix))
        return {};
    const String index = path.substr(prefix.length());
    const Array renderers = emitter->get("renderers");
    if (!index.is_valid_int() || index.to_int() < 0 || index.to_int() >= renderers.size())
        return {};
    const Ref<Resource> renderer = renderers[index.to_int()];
    if (!renderer.is_valid() || String(renderer->get("renderer_type")) != type)
        return {};
    return renderer;
}
inline int mesh_count(const Ref<Resource> &emitter, Variant binding) {
    const Ref<Resource> renderer = bound_renderer(emitter, binding, "MeshRenderer");
    return renderer.is_valid() ? Array(renderer->get("mesh_entries")).size() : -1;
}
} // namespace godot::nbstate
