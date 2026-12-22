#include "material_compiler.h"
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace godot::nbmaterial {
namespace {
struct CustomBodyAnalysis {
    String sanitized_body;
    PackedStringArray hoisted_declarations;
    PackedStringArray undeclared_identifiers;
};

bool is_ident_start(char32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
bool is_ident_char(char32_t c) {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

const std::unordered_set<std::string> &glsl_types() {
    static const std::unordered_set<std::string> kTypes = {
        "float", "int", "uint", "bool",
        "vec2", "vec3", "vec4",
        "ivec2", "ivec3", "ivec4",
        "uvec2", "uvec3", "uvec4",
        "bvec2", "bvec3", "bvec4",
        "mat2", "mat3", "mat4",
        "sampler2D", "sampler3D", "samplerCube"
    };
    return kTypes;
}

const std::unordered_set<std::string> &glsl_keywords_and_builtins() {
    static const std::unordered_set<std::string> kBuiltins = {
        "if", "else", "for", "while", "do", "switch", "case", "default",
        "break", "continue", "return", "discard", "const", "in", "out", "inout",
        "true", "false", "void", "struct", "precision", "highp", "mediump", "lowp",
        "sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh", "tanh",
        "pow", "exp", "log", "exp2", "log2", "sqrt", "inversesqrt",
        "abs", "sign", "floor", "trunc", "round", "roundEven", "ceil", "fract",
        "mod", "modf", "min", "max", "clamp", "mix", "step", "smoothstep",
        "isnan", "isinf", "floatBitsToInt", "floatBitsToUint", "intBitsToFloat", "uintBitsToFloat",
        "length", "distance", "dot", "cross", "normalize", "faceforward", "reflect", "refract",
        "matrixCompMult", "outerProduct", "transpose", "determinant", "inverse",
        "lessThan", "lessThanEqual", "greaterThan", "greaterThanEqual", "equal", "notEqual",
        "any", "all", "not",
        "texture", "textureLod", "textureGrad", "textureProj", "textureSize", "texelFetch",
        "dFdx", "dFdy", "fwidth", "fma",
        "PI", "TAU", "E",
        "TIME", "UV", "UV2", "COLOR", "NORMAL", "TANGENT", "BINORMAL", "VERTEX",
        "FRAGCOORD", "SCREEN_UV", "VIEWPORT_SIZE", "FRONT_FACING", "VIEW",
        "MODEL_MATRIX", "VIEW_MATRIX", "INV_VIEW_MATRIX", "PROJECTION_MATRIX", "INV_PROJECTION_MATRIX",
        "CAMERA_POSITION_WORLD"
    };
    return kBuiltins;
}

String zero_initializer_for_type(const String &glsl_type) {
    if (glsl_type == "int") return "0";
    if (glsl_type == "uint") return "0u";
    if (glsl_type == "bool") return "false";
    if (glsl_type == "float") return "0.0";
    if (glsl_type.begins_with("vec") || glsl_type.begins_with("mat")) return glsl_type + String("(0.0)");
    if (glsl_type.begins_with("ivec")) return glsl_type + String("(0)");
    if (glsl_type.begins_with("uvec")) return glsl_type + String("(0u)");
    if (glsl_type.begins_with("bvec")) return glsl_type + String("(false)");
    return "0.0";
}

// Lexical + scope-aware def-use analysis over a translated custom shader body.
// - Tracks block scopes `{ ... }` across branches and loops/back-edges.
// - Detects local variables declared inside nested blocks that escape to outer/sibling scopes,
//   hoisting their declaration with a zero initializer to function scope.
// - Reports any identifier read without a dominating declaration in scope.
CustomBodyAnalysis analyze_custom_body(const String &body_src,
                                       const std::unordered_set<std::string> &known_symbols) {
    CustomBodyAnalysis out;
    struct Token {
        std::string text;
        int64_t start = 0;
        int64_t end = 0;
        bool is_ident = false;
    };
    std::vector<Token> tokens;
    const int64_t len = body_src.length();
    int64_t i = 0;
    while (i < len) {
        char32_t c = body_src[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < len && body_src[i + 1] == '/') {
            i += 2;
            while (i < len && body_src[i] != '\n') ++i;
            continue;
        }
        if (c == '/' && i + 1 < len && body_src[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(body_src[i] == '*' && body_src[i + 1] == '/')) ++i;
            i = MIN(len, i + 2);
            continue;
        }
        if (is_ident_start(c)) {
            int64_t start = i;
            ++i;
            while (i < len && is_ident_char(body_src[i])) ++i;
            CharString utf = body_src.substr(start, i - start).utf8();
            tokens.push_back({std::string(utf.get_data()), start, i, true});
            continue;
        }
        if (c >= '0' && c <= '9') {
            int64_t start = i;
            ++i;
            while (i < len && (is_ident_char(body_src[i]) || body_src[i] == '.')) ++i;
            CharString utf = body_src.substr(start, i - start).utf8();
            tokens.push_back({std::string(utf.get_data()), start, i, false});
            continue;
        }
        CharString utf = body_src.substr(i, 1).utf8();
        tokens.push_back({std::string(utf.get_data()), i, i + 1, false});
        ++i;
    }

    const auto &types = glsl_types();
    const auto &builtins = glsl_keywords_and_builtins();

    struct DeclInfo {
        std::string type;
        int depth = 0;
        int64_t type_token_start = -1;
        int64_t name_token_start = -1;
        bool has_initializer = false;
        int64_t stmt_end = -1;
        bool escaped = false;
    };

    // Scope stack: maps variable name -> scope depth at declaration.
    std::vector<std::unordered_map<std::string, std::string>> scopes(1);
    std::unordered_map<std::string, DeclInfo> all_decls;
    std::unordered_set<std::string> undeclared_set;
    int depth = 0;

    auto is_in_scope = [&](const std::string &name) -> bool {
        if (known_symbols.count(name) || types.count(name) || builtins.count(name))
            return true;
        for (int s = int(scopes.size()) - 1; s >= 0; --s) {
            if (scopes[s].count(name))
                return true;
        }
        return false;
    };

    for (size_t t = 0; t < tokens.size(); ++t) {
        const Token &tok = tokens[t];
        if (tok.text == "{") {
            ++depth;
            scopes.emplace_back();
            continue;
        }
        if (tok.text == "}") {
            if (scopes.size() > 1) {
                scopes.pop_back();
                --depth;
            }
            continue;
        }
        if (!tok.is_ident)
            continue;

        // Skip member/swizzle access after `.`
        if (t > 0 && tokens[t - 1].text == ".")
            continue;

        // Check for declaration: `<glsl_type> <ident>` (not followed by `(` which would be a constructor)
        if (types.count(tok.text) && t + 1 < tokens.size() && tokens[t + 1].is_ident &&
            !(t + 2 < tokens.size() && tokens[t + 2].text == "(")) {
            const std::string &var_type = tok.text;
            const std::string &var_name = tokens[t + 1].text;
            scopes.back()[var_name] = var_type;
            if (!all_decls.count(var_name)) {
                DeclInfo info;
                info.type = var_type;
                info.depth = depth;
                info.type_token_start = tok.start;
                info.name_token_start = tokens[t + 1].start;
                info.has_initializer = (t + 2 < tokens.size() && tokens[t + 2].text == "=");
                size_t scan = t + 2;
                while (scan < tokens.size() && tokens[scan].text != ";") ++scan;
                info.stmt_end = scan < tokens.size() ? tokens[scan].end : tokens[t + 1].end;
                all_decls[var_name] = info;
            }
            ++t; // consume declared name
            continue;
        }

        // Skip function call names `<ident>(`
        if (t + 1 < tokens.size() && tokens[t + 1].text == "(")
            continue;

        if (!is_in_scope(tok.text)) {
            auto dit = all_decls.find(tok.text);
            if (dit != all_decls.end()) {
                // Variable was declared in a sibling/inner block and escaped its scope!
                dit->second.escaped = true;
            } else if (!undeclared_set.count(tok.text)) {
                undeclared_set.insert(tok.text);
                out.undeclared_identifiers.append(String::utf8(tok.text.c_str()));
            }
        }
    }

    // Hoist any escaped inner-block declarations to function prologue, and zero-initialize bare top-level
    // declarations (e.g. `float nbl36;` / `vec4 nbl37;`) so GLSL never reads uninitialized locals.
    String rewritten = body_src;
    std::vector<std::pair<int64_t, std::pair<int64_t, String>>> edits;
    for (const auto &kv : all_decls) {
        String t_str = String::utf8(kv.second.type.c_str());
        String n_str = String::utf8(kv.first.c_str());
        if (kv.second.depth == 0 && !kv.second.has_initializer && kv.second.stmt_end > kv.second.name_token_start) {
            edits.push_back({kv.second.type_token_start,
                             {kv.second.stmt_end,
                              t_str + " " + n_str + " = " + zero_initializer_for_type(t_str) + ";"}});
            continue;
        }
        if (!kv.second.escaped || kv.second.depth == 0)
            continue;
        out.hoisted_declarations.append(t_str + " " + n_str + " = " + zero_initializer_for_type(t_str) + ";");
        if (kv.second.has_initializer) {
            // Remove the type token so `<type> <name> = expr;` becomes `<name> = expr;`
            edits.push_back({kv.second.type_token_start, {kv.second.name_token_start, String()}});
        } else {
            // Bare inner declaration `<type> <name>;` is now redundant
            edits.push_back({kv.second.type_token_start, {kv.second.stmt_end, String()}});
        }
    }
    // Apply edits from back to front so offsets stay valid.
    std::sort(edits.begin(), edits.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    for (const auto &e : edits) {
        rewritten = rewritten.substr(0, e.first) + e.second.second + rewritten.substr(e.second.first);
    }
    out.sanitized_body = rewritten;
    return out;
}
} // namespace

Dictionary Context::translated_custom(const Dictionary &node, const Dictionary &scope, int output,
                                      const Dictionary &program) {
    String stage = text(scope, "stage", "fragment");
    String key = text(scope, "id") + ":" + stage + ":" + text(node, "id");
    Array results = custom_results.get(key, Array());
    Array outputs = program.get("outputs", Array());
    if (output < 0 || output >= outputs.size() || outputs.size() > 8) {
        error("custom_shader_output", "Incompatible Custom output index.");
        return constant(0.0);
    }
    String program_stage = text(program, "stage").to_lower();
    if (!program_stage.is_empty() && program_stage != "both" && program_stage != "any" && program_stage != stage) {
        error("custom_shader_stage",
              "Incompatible shader stage for Custom expression: expected " + program_stage + ", got " + stage + ".");
        return constant(0.0);
    }
    if (!results.is_empty())
        return results[output];
    Array parameters = program.get("inputs", Array());
    Dictionary pins = node["inputs"];
    PackedStringArray signature, arguments;
    std::unordered_set<std::string> known_symbols;
    for (int i = 0; i < parameters.size(); ++i) {
        Dictionary param = parameters[i];
        if (!bool(param.get("used", false)))
            continue;
        String name = text(param, "name"), shader_type;
        Dictionary value;
        const String builtin = text(param, "builtin");
        if (builtin == "CameraVectorWS") {
            feature("world");
            value = expression(
                "nb_to_ue_direction(normalize(CAMERA_POSITION_WORLD - nb_original_world_position))", 3);
        } else if (builtin == "LocalObjectBoundsMin" || builtin == "LocalObjectBoundsMax") {
            value = primitive_local_bounds(builtin == "LocalObjectBoundsMax");
        } else if (builtin == "WorldPosition" || builtin == "ObjectPositionWS" || builtin == "WorldCameraOrigin") {
            bool handled = false;
            const String op = builtin == "WorldCameraOrigin" ? String("CameraPositionWS") : builtin;
            value = node_scene(op, dict({{"properties", Dictionary()}, {"inputs", Dictionary()}}), scope, 0, handled);
        } else if (builtin == "PreViewTranslation") {
            feature("world");
            value = expression("(-nb_to_ue_direction(CAMERA_POSITION_WORLD) * 100.0)", 3);
        } else if (builtin == "ViewSizeAndInvSize") {
            value = expression("vec4(VIEWPORT_SIZE, 1.0 / VIEWPORT_SIZE)", 4);
        } else if (builtin == "BufferBilinearUVMinMax") {
            value = expression("vec4(0.5 / VIEWPORT_SIZE, 1.0 - 0.5 / VIEWPORT_SIZE)", 4);
        } else if (builtin == "TemporalAAJitter") {
            feature("temporal_aa_jitter");
            require("projection_jitter_uniform_for_temporally_jittered_views");
            value = expression("nb_view_temporal_aa_jitter", 4);
        } else if (builtin == "DeviceDepthToView") {
            feature("depth");
            feature("device_depth_coefficients");
            value = expression("nb_depth_coefficients(INV_PROJECTION_MATRIX)", 4);
        } else if (builtin == "SceneDepthTexture") {
            if (stage != "fragment" || text(param, "texture") != "Texture2D") {
                error("custom_shader_texture", "Scene depth requires a fragment texture binding.");
                return constant(0.0);
            }
            feature("depth");
            value = dict({{"code", "nb_depth_texture"}, {"channels", -1}});
        } else if (builtin.begins_with("ViewToTranslatedWorldRow") ||
                   builtin.begins_with("CameraViewToTranslatedWorldRow") ||
                   builtin.begins_with("TranslatedWorldToClipRow") || builtin.begins_with("WorldToClipRow")) {
            int row = String("0,1,2,3").split(",").find(builtin.get_slice("Row", 1));
            if (row < 0 || int64_t(param.get("width", 0)) != 4) {
                error("custom_shader_input", "Invalid view matrix row: " + builtin);
                return constant(0.0);
            }
            feature("world");
            feature("translated_view");
            static constexpr const char *basis[] = {
                "vec4(1.0, 0.0, 0.0, 0.0)", "vec4(0.0, 1.0, 0.0, 0.0)",
                "vec4(0.0, 0.0, 1.0, 0.0)", "vec4(0.0, 0.0, 0.0, 1.0)"};
            if (builtin.begins_with("TranslatedWorldToClipRow") || builtin.begins_with("WorldToClipRow")) {
                String vector = basis[row];
                if (row == 3 && builtin.begins_with("WorldToClipRow"))
                    vector = "vec4(-nb_to_ue_direction(CAMERA_POSITION_WORLD) * 100.0, 1.0)";
                value = expression("nb_translated_to_clip(" + vector + ", VIEW_MATRIX, PROJECTION_MATRIX)", 4);
            } else {
                value = expression(String("nb_view_to_translated(") + basis[row] + ", INV_VIEW_MATRIX)", 4);
            }
        } else if (builtin.begins_with("ScreenToWorldRow")) {
            int row = String("ScreenToWorldRow0,ScreenToWorldRow1,ScreenToWorldRow2,ScreenToWorldRow3")
                          .split(",").find(builtin);
            if (row < 0 || int64_t(param.get("width", 0)) != 4) {
                error("custom_shader_input", "Invalid screen-to-world matrix row: " + builtin);
                return constant(0.0);
            }
            feature("world");
            feature("screen_to_world");
            static constexpr const char *basis[] = {
                "vec4(1.0, 0.0, 0.0, 0.0)", "vec4(0.0, 1.0, 0.0, 0.0)",
                "vec4(0.0, 0.0, 1.0, 0.0)", "vec4(0.0, 0.0, 0.0, 1.0)"};
            value = expression(String("nb_screen_to_world_row(") + basis[row] +
                                   ", PROJECTION_MATRIX, INV_PROJECTION_MATRIX, INV_VIEW_MATRIX)", 4);
        } else if (!builtin.is_empty()) {
            error("custom_shader_input", "Unsupported built-in Custom shader input: " + builtin);
            return constant(0.0);
        } else {
            if (!pins.has(name)) {
                error("custom_shader_input", "Source permutation requires an unconnected input: " + name);
                return constant(0.0);
            }
            value = input(node, name, scope, constant(0.0));
        }
        if (builtin == "SceneDepthTexture") {
            shader_type = "sampler2D";
        } else if (param.has("texture")) {
            if (width(value) != -1) {
                error("custom_shader_texture", "Custom texture is missing: " + name);
                return constant(0.0);
            }
            Dictionary sample = dict(
                {{"op", "TextureSample"},
                 {"raw_sampler", true},
                 {"inputs", Dictionary()},
                 {"properties", dict({{"SamplerType", value.get("sampler_type", "SAMPLERTYPE_Color")}})}});
            const String sampler_pin = text(param, "sampler_from");
            if (!sampler_pin.is_empty()) {
                const Dictionary sampler = input(node, sampler_pin, scope, constant(0.0));
                if (width(sampler) != -1 || text(sampler, "texture").is_empty()) {
                    error("custom_shader_texture", "Custom sampler input is missing: " + sampler_pin);
                    return constant(0.0);
                }
                sample["sampler_texture"] = sampler["texture"];
            }
            value = texture(sample, scope, value);
            if (value.get("texture_type", Variant()) != param["texture"]) {
                error("custom_shader_texture",
                      "Texture dimensions differ from the source signature: " + name);
                return constant(0.0);
            }
            shader_type = param["texture"] == Variant("Texture3D") ? "sampler3D"
                          : (param["texture"] == Variant("TextureCube") ? "samplerCube" : "sampler2D");
        } else {
            int lanes = int64_t(param.get("width", 0));
            if (lanes < 1 || lanes > 4 || width(value) < 1) {
                error("custom_shader_input", "Invalid numeric Custom input: " + name);
                return constant(0.0);
            }
            value = cast(value, lanes);
            shader_type = type(lanes);
        }
        String param_id = "nbin" + String::num_int64(i);
        known_symbols.insert(std::string(param_id.utf8().get_data()));
        signature.append(shader_type + " " + param_id);
        arguments.append(code(value));
    }
    String id = String::num_int64(serial++);
    String helper = "nb_custom_" + text(options, "symbol_prefix") + id;
    PackedStringArray output_inits;
    for (int i = 0; i < outputs.size(); ++i) {
        Dictionary pin = outputs[i];
        int lanes = int64_t(pin.get("width", 0));
        if (lanes < 1 || lanes > 4) {
            error("custom_shader_output", "Invalid Custom expression result type.");
            return constant(0.0);
        }
        String index = String::num_int64(i), local = "nb_result_" + id + "_" + index;
        String out_param = "nbout" + index;
        known_symbols.insert(std::string(out_param.utf8().get_data()));
        signature.append("out " + type(lanes) + " " + out_param);
        arguments.append(local);
        body.append(type(lanes) + " " + local + " = " + zero_initializer_for_type(type(lanes)) + ";");
        output_inits.append("\t" + out_param + " = " + zero_initializer_for_type(type(lanes)) + ";");
        results.append(expression(local, lanes));
    }
    // Include any producer-supplied preamble/declarations/globals from N2 before def-use analysis.
    String raw_body;
    for (const char *preamble_key : {"globals", "declarations", "preamble"}) {
        Variant pv = program.get(preamble_key, Variant());
        if (pv.get_type() == Variant::STRING && !String(pv).is_empty()) {
            raw_body += String(pv) + "\n";
        } else if (pv.get_type() == Variant::ARRAY || pv.get_type() == Variant::PACKED_STRING_ARRAY) {
            Array arr = pv;
            for (int64_t k = 0; k < arr.size(); ++k)
                raw_body += Variant(arr[k]).stringify() + "\n";
        }
    }
    raw_body += text(program, "body");
    // Register known shader uniforms and helper functions as in-scope symbols.
    Array ukeys = uniforms.keys();
    for (int64_t k = 0; k < ukeys.size(); ++k) {
        CharString u = Variant(ukeys[k]).stringify().utf8();
        known_symbols.insert(std::string(u.get_data()));
    }
    CustomBodyAnalysis analysis = analyze_custom_body(raw_body, known_symbols);
    if (!analysis.undeclared_identifiers.is_empty()) {
        error("custom_shader_undeclared",
              "Custom shader body references undeclared identifier(s): " +
                  String(", ").join(analysis.undeclared_identifiers));
        return constant(0.0);
    }
    PackedStringArray prologue;
    for (int64_t k = 0; k < output_inits.size(); ++k)
        prologue.append(output_inits[k]);
    for (int64_t k = 0; k < analysis.hoisted_declarations.size(); ++k)
        prologue.append("\t" + analysis.hoisted_declarations[k]);
    String full_body = (prologue.is_empty() ? String() : String("\n").join(prologue) + "\n") +
                       analysis.sanitized_body;
    declarations.append("void " + helper + "(" + String(", ").join(signature) + ") {\n" +
                        full_body + "\n}");
    body.append(helper + "(" + String(", ").join(arguments) + ");");
    custom_results[key] = results;
    return results[output];
}
} // namespace godot::nbmaterial
