#pragma once
#include "runtime_operation.h"
#include <godot_cpp/classes/texture2d.hpp>
#include <cmath>

namespace godot::nbauthored {
inline bool custom(const String &name) {
    return name == "CustomHLSL" || name.contains("ScratchPad") ||
            name.begins_with("/Game/");
}
inline String custom_basename(const String &name) {
    String base = name.get_file();
    int at = base.find("@");
    if (at >= 0) base = base.substr(0, at);
    return base;
}
inline bool is_color_scale_module(const String &name) {
    String b = custom_basename(name);
    return b == "NMS_Color_Core" || b == "NMS_MyColorScale" || b.ends_with("ColorScale");
}
inline bool is_infinite_deactivate_module(const String &name) {
    return custom_basename(name) == "NMS_infiniteDeactivate";
}
inline bool is_custom_shape_module(const String &name) {
    return custom_basename(name) == "NS_Custom_Shape_Module";
}
// Polar curve inputs are distinct from the older offset/radius operation.
inline bool polar_shape(const Ref<Resource> &op) {
    for (const char *key : {"X(U)Radius", "Y(V)Thinkness", "Z(C)Height", "ShapeOrigin", "Quaternion",
                            "SpiralorLine", "DirectionThincness", "HeightDirection", "InvertDirestion"})
        if (NBNativeRuntimeOperations::fast_input(op, key).get_type() == Variant::NIL)
            return false;
    return true;
}
inline bool is_global_velocity_module(const String &name) {
    return custom_basename(name) == "NMS_GlobalVelocity";
}
inline bool is_global_scale_module(const String &name) {
    return custom_basename(name) == "NMS_GlobalScale";
}
inline bool is_vortex_velocity_module(const String &name) {
    String b = custom_basename(name);
    return b == "NMS_VortexVelocity" || b.ends_with("VortexVelocity");
}
inline bool is_spline_module(const String &name) {
    return custom_basename(name) == "NM_Spline";
}
inline bool is_random_color_module(const String &name) {
    String b = custom_basename(name);
    return b.ends_with("Random_Color") || b.ends_with("RandomColor");
}
inline bool known_custom_module(const String &name) {
    return is_color_scale_module(name) || is_infinite_deactivate_module(name) ||
           is_custom_shape_module(name) || is_global_velocity_module(name) ||
           is_global_scale_module(name) || is_vortex_velocity_module(name) ||
           is_spline_module(name) || is_random_color_module(name);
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
    if (op->has_meta("niagara_texture_resource") && input == op->get_meta("niagara_texture_input", Variant())) {
        const Variant user = op->get_meta("niagara_texture_parameter", "");
        const Variant value = params.get(user, Variant());
        const Ref<Texture2D> override_texture = value.get_type() == Variant::OBJECT ? Ref<Texture2D>(value) : Ref<Texture2D>();
        if (override_texture.is_valid())
            return override_texture;
        return op->get_meta("niagara_texture_resource");
    }
    const Variant value = params.get(input, Variant());
    return value.get_type() == Variant::OBJECT ? Ref<Texture2D>(value) : Ref<Texture2D>();
}
constexpr const char *sampled_color = "Particles.SampleTexture.SampledColor";
constexpr const char *sampled_uv = "Particles.StaticMeshLocation.SampledUV";
constexpr const char *sampled_normal = "Particles.StaticMeshLocation.SampledNormal";
} // namespace godot::nbauthored
