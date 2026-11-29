#pragma once
#include "runtime_operation.h"
#include <godot_cpp/classes/texture2d.hpp>
#include <cmath>

namespace godot::nbauthored {
inline bool custom(const String &name) {
    return name == "CustomHLSL" || name.contains("ScratchPad") ||
            name.begins_with("/Game/");
}
// The stack interpreter and GPU builder share this grammar. Native VectorVM runs its own bytecode.
struct Scale {
    String field;
    double factor = 0;
};
inline bool parse_scale(const Ref<Resource> &op, Scale &out) {
    Variant code;
    for (const char *key : {"HLSLCode", "Code", "Expression"}) {
        code = NBNativeRuntimeOperations::fast_input(op, key);
        if (code.get_type() == Variant::STRING && !String(code).strip_edges().is_empty()) break;
    }
    if (code.get_type() != Variant::STRING) return false;
    String text = String(code).strip_edges().trim_suffix(";").strip_edges();
    int eq = text.find("*=");
    if (eq < 0) return false;
    String lhs = text.substr(0, eq).strip_edges();
    String rhs = text.substr(eq + 2).strip_edges();
    if (!rhs.is_valid_float()) return false;
    if (lhs == "Particles.Color") out.field = "color";
    else if (lhs == "Particles.Velocity") out.field = "velocity";
    else if (lhs == "Particles.Position") out.field = "position";
    else return false;
    out.factor = rhs.to_float();
    return std::isfinite(float(out.factor));
}
inline Ref<Texture2D> texture(const Ref<Resource> &op, const Dictionary &params) {
    Variant input = NBNativeRuntimeOperations::fast_input(op, "Texture");
    if (input.get_type() == Variant::NIL)
        input = NBNativeRuntimeOperations::fast_input(op, "DissolveTexture");
    if (input.get_type() == Variant::OBJECT) return input;
    if (input.get_type() == Variant::DICTIONARY) {
        Dictionary ref = input;
        if (String(ref.get("kind", "")) != "reference") return {};
        input = ref.get("name", "");
    }
    if (input.get_type() == Variant::NIL)
        input = NBNativeRuntimeOperations::fast_input(op, "TextureParameter", "User.SampleTexture");
    if (input.get_type() != Variant::STRING) return {};
    return params.get(input, Variant());
}
constexpr const char *sampled_color = "Particles.SampleTexture.SampledColor";
constexpr const char *sampled_uv = "Particles.StaticMeshLocation.SampledUV";
} // namespace godot::nbauthored
