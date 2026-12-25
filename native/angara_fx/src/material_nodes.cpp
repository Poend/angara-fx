#include "material_compiler.h"
namespace godot::nbmaterial {
Dictionary Context::node_map(const Array &nodes) {
    Dictionary result;
    for (int64_t i = 0; i < nodes.size(); ++i) {
        Dictionary n = nodes[i];
        result[n["id"]] = n;
    }
    return result;
}
bool Context::connected(const String &name) const {
    return output_pins.has(name) && !text(output_pins[name], "source").is_empty();
}
Dictionary Context::root_pin(const String &name, const Dictionary &fallback, const Dictionary &scope) {
    if (!output_pins.has(name))
        return fallback;
    const Dictionary input = output_pins[name];
    // FMaterialInput::CompileWithDefault tests the inline constant before
    // the expression. The editor retains wires when that switch is set.
    // Match MaterialTranslatorUtils::IsValidPropertyForInlineConst.
    if (bool(input.get("use_constant", false))) {
        if (name != "WorldPositionOffset" && name != "Anisotropy" &&
            name != "PixelDepthOffset" && name != "Displacement") {
            const Variant value = input.get("constant", Variant());
            return value.get_type() == Variant::NIL ? fallback : constant(value);
        }
        if (text(input, "source").is_empty())
            return fallback;
    }
    return pin(input, scope, fallback);
}
Dictionary Context::pin(const Dictionary &value, const Dictionary &scope, const Dictionary &fallback) {
    String id = text(value, "source");
    if (id.is_empty()) {
        if (bool(value.get("use_constant", false)) &&
            value.get("constant", Variant()).get_type() != Variant::NIL)
            return constant(value["constant"]);
        return fallback;
    }
    Dictionary nodes = scope["nodes"];
    if (!nodes.has(id)) {
        error("node_reference", "Expression is absent from its graph scope: " + id);
        return constant(0.0);
    }
    Dictionary n = nodes[id];
    int output = int64_t(value.get("output", 0));
    Dictionary result = node(n, scope, output);
    Array mask = value.get("mask", Array());
    if (mask.is_empty()) {
        // Check producer-supplied source_pins metadata (N2 contract) before falling back to static output_mask.
        Dictionary mp = property("material_properties");
        Dictionary source_pins = mp.get("_source_pins", Dictionary());
        Dictionary exprs = source_pins.get("expressions", Dictionary());
        if (exprs.has(id) && exprs[id].get_type() == Variant::DICTIONARY) {
            Array outs = Dictionary(exprs[id]).get("outputs", Array());
            for (int64_t oi = 0; oi < outs.size(); ++oi) {
                if (outs[oi].get_type() != Variant::DICTIONARY) continue;
                Dictionary orec = outs[oi];
                if (int64_t(orec.get("output_index", -1)) != output) continue;
                if (bool(orec.get("mask_enabled", false))) {
                    Array comps = orec.get("components", Array());
                    for (int64_t ci = 0; ci < comps.size(); ++ci) {
                        String c = Variant(comps[ci]).stringify().to_lower();
                        if (c == "r" || c == "x" || c == "0") mask.append(0);
                        else if (c == "g" || c == "y" || c == "1") mask.append(1);
                        else if (c == "b" || c == "z" || c == "2") mask.append(2);
                        else if (c == "a" || c == "w" || c == "3") mask.append(3);
                    }
                }
                break;
            }
        }
    }
    if (mask.is_empty())
        mask = output_mask(text(n, "op"), output);
    return mask.is_empty() ? result : swizzle(result, mask);
}
Dictionary Context::input(const Dictionary &n, const String &name, const Dictionary &scope,
                          const Dictionary &fallback) {
    Dictionary inputs = n["inputs"];
    Dictionary value = inputs.has(name) ? pin(inputs[name], scope, fallback) : fallback;
    note_uniform(value);
    return value;
}
Dictionary Context::node(const Dictionary &n, const Dictionary &scope, int output) {
    String op = n["op"], id = n["id"], scope_id = scope["id"],
           key = scope_id + ":" + id + ":" +
                 String::num_int64(
                     op == "MaterialFunctionCall" || op == "ScreenPosition" || op == "ViewProperty" || op == "Custom" ? output
                                                                                                    : 0);
    if (memo.has(key)) {
        Dictionary result = memo[key];
        note_uniform(result);
        return result;
    }
    if (active.has(key)) {
        error("expression_cycle", "Cycle in material expression graph: " + id);
        return constant(0.0);
    }
    active[key] = true;
    uniform_stack.push_back(true);
    if (!used_ops.has(op))
        used_ops.append(op);
    PackedStringArray fragment_only = String("DepthFade,SceneDepth,SceneColor,SceneTexture,ScreenPosition,ViewProperty,"
                                             "ParticleSubUV,TextureSampleParameterSubUV,TwoSidedSign")
                                          .split(",");
    if (scope.get("stage", Variant()) == Variant("vertex") && fragment_only.has(op))
        error("node_stage", op + String(" is only implemented in the fragment stage."));
    Dictionary p = n["properties"], inputs = n["inputs"], parameters = property("parameters"),
               value = constant(0.0);
    bool handled = true;
    if (op == "Constant")
        value = constant(p.get("R", 0.0));
    else if (op == "Constant2Vector")
        value = constant(list({p.get("R", 0.0), p.get("G", 0.0)}));
    else if (op == "Constant3Vector" || op == "Constant4Vector")
        value = constant(components(p.get("Constant", Dictionary()), op == "Constant3Vector" ? 3 : 4));
    else if (op == "ScalarParameter" || op == "VectorParameter") {
        if (bool(p.get("bUseCustomPrimitiveData", false)))
            error("custom_primitive_data", "Custom primitive parameter data is not implemented.");
        String kind = op == "ScalarParameter" ? "scalar" : "vector", name = text(p, "ParameterName", "Param");
        int channels = kind == "scalar" ? 1 : 4;
        Dictionary params = parameters[kind];
        Variant initial =
            params.get(name, p.get("DefaultValue", channels == 1 ? Variant(0.0) : Variant(Dictionary())));
        value = parameter(kind, name, initial, channels);
    } else if (op == "CollectionParameter") {
        String name = text(p, "ParameterName", "Param");
        Dictionary scalars = parameters.get("scalar", Dictionary());
        Variant initial = scalars.get(name, p.get("DefaultValue", Variant(1.0)));
        value = parameter("scalar", name, initial, 1);
    } else if (op == "ParticleColor") {
        value = expression("nb_particle_color", 4);
        feature("particle");
        feature("particle_color");
    } else if (op == "VertexColor") {
        value = expression("COLOR", 4);
    } else if (op == "DecalColor") {
        if (text(property("material_properties"), "MaterialDomain", "") == "MD_DeferredDecal") {
            feature("decal_color");
            value = expression("nb_decal_color", 4);
        } else {
            value = expression("COLOR", 4);
        }
    } else if (op == "ParticleRelativeTime") {
        value = expression("nb_particle_relative_time", 1);
        feature("particle");
        feature("particle_relative_time");
    } else if (op == "StaticBool" || op == "StaticBoolParameter") {
        Dictionary switches = parameters["static_switch"];
        bool boolean =
            op == "StaticBool"
                ? bool(p.get("Value", false))
                : bool(Dictionary(options.get("renderer_switches", Dictionary())).get(
                      text(p, "ParameterName", "Param"),
                      switches.get(text(p, "ParameterName", "Param"), p.get("DefaultValue", false))));
        value = dict({{"code", boolean ? "true" : "false"}, {"channels", 0}, {"constant", boolean}});
    } else if (op == "StaticSwitch" || op == "StaticSwitchParameter") {
        Dictionary switches = parameters["static_switch"];
        bool choose =
            op == "StaticSwitchParameter"
                ? bool(Dictionary(options.get("renderer_switches", Dictionary())).get(
                      text(p, "ParameterName", "Param"),
                      switches.get(text(p, "ParameterName", "Param"), p.get("DefaultValue", false))))
                : bool(p.get("DefaultValue", false));
        if (op == "StaticSwitch" && inputs.has("Value")) {
            Dictionary condition =
                input(n, "Value", scope, dict({{"code", "false"}, {"channels", 0}, {"constant", false}}));
            if (!condition.has("constant") || Variant(condition["constant"]).get_type() != Variant::BOOL)
                error("static_condition", "Static switch condition was not resolved at conversion time.");
            else
                choose = condition["constant"];
        }
        value = input(n, choose ? "A" : "B", scope, constant(0.0));
    } else if (op == "Switch")
        value = switch_node(n, scope);
    else if (op == "MaterialFunctionCall")
        value = function_call(n, scope, output);
    else if (op == "FunctionInput") {
        String input_id = text(p, "Id");
        Dictionary bound = scope["bindings"];
        if (bound.has(input_id)) {
            Dictionary binding = bound[input_id];
            Dictionary bind_scope = binding["scope"];
            if (scope.get("stage", Variant()) == Variant("vertex") &&
                bind_scope.get("stage", Variant()) != Variant("vertex")) {
                bind_scope = bind_scope.duplicate();
                bind_scope["stage"] = "vertex";
                bind_scope["id"] = text(bind_scope, "id") + ":v";
            }
            value = pin(binding["pin"], bind_scope, constant(0.0));
        } else if (bool(p.get("bUsePreviewValueAsDefault", false))) {
            Dictionary dimensions = dict({{"FunctionInput_Scalar", 1},
                                          {"FunctionInput_Vector2", 2},
                                          {"FunctionInput_Vector3", 3},
                                          {"FunctionInput_Vector4", 4},
                                          {"FunctionInput_StaticBool", 0},
                                          {"FunctionInput_Texture2D", -1}});
            int dimension = int64_t(dimensions.get(text(p, "InputType", "FunctionInput_Vector3"), -1));
            if (dimension < 0 && !inputs.has("Preview"))
                error("function_input_type",
                      "Texture function input requires an authored preview texture or connection.");
            Dictionary preview = constant(components(p.get("PreviewValue", Dictionary()), MAX(1, dimension)));
            if (dimension == 0) {
                bool selected = double(components(p.get("PreviewValue", Dictionary()), 1)[0]) != 0;
                preview =
                    dict({{"code", selected ? "true" : "false"}, {"channels", 0}, {"constant", selected}});
            }
            value = input(n, "Preview", scope, preview);
        } else
            error("function_input_missing",
                  "Required function input is unconnected: " + text(p, "InputName", input_id));
    } else if (op == "FunctionOutput" || op == "Reroute" || op == "NamedRerouteDeclaration")
        value = input(n, op == "FunctionOutput" ? "A" : "Input", scope, constant(0.0));
    else if (op == "NamedRerouteUsage") {
        String declaration = NBNativeMaterialGraphLoader::asset_path(text(p, "Declaration"));
        Dictionary nodes = scope["nodes"];
        Array all = nodes.values(), matches;
        for (int64_t i = 0; i < all.size(); ++i) {
            Dictionary item = all[i];
            String item_id = text(item, "id");
            if (item["op"] == Variant("NamedRerouteDeclaration") &&
                (item_id == declaration || item_id.ends_with(":" + declaration.get_slice(":", 1))))
                matches.append(item);
        }
        if (matches.size() != 1)
            error("named_reroute", "Named reroute declaration is absent or ambiguous: " + declaration);
        else
            value = node(matches[0], scope);
    } else if (op == "TextureObject" || op == "TextureObjectParameter") {
        String name = text(p, "ParameterName", "Param");
        Dictionary params = parameters["texture"];
        value = dict({{"code", ""},
                      {"channels", -1},
                      {"texture", op == "TextureObjectParameter" ? params.get(name, p.get("Texture", ""))
                                                                 : p.get("Texture", "")},
                      {"parameter", op == "TextureObjectParameter" ? name : String()},
                      {"sampler_type", text(p, "SamplerType", "SAMPLERTYPE_Color")}});
    } else if (op == "TextureProperty") {
        Dictionary tex_obj = input(n, "TextureObject", scope, constant(0.0));
        if (width(tex_obj) != -1) {
            error("texture_property_input", "TextureProperty requires a TextureObject input.");
            value = constant(list({1.0, 1.0}));
        } else {
            Dictionary sample = dict(
                {{"op", "TextureSample"},
                 {"raw_sampler", true},
                 {"inputs", Dictionary()},
                 {"properties", dict({{"SamplerType", tex_obj.get("sampler_type", "SAMPLERTYPE_LinearColor")}})}});
            Dictionary sampler_ref = texture(sample, scope, tex_obj);
            String sampler_name = code(sampler_ref);
            bool is_3d = text(sampler_ref, "texture_type") == "Texture3D";
            int dims = is_3d ? 3 : 2;
            String vtype = is_3d ? "vec3" : "vec2";
            String prop_name = text(p, "Property", "TMTM_TextureSize").trim_prefix("EMaterialExposedTextureProperty::");
            if (prop_name == "TMTM_TexelSize" || prop_name == "1") {
                value = expression("(" + vtype + "(1.0) / max(" + vtype + "(textureSize(" + sampler_name +
                                       ", 0)), " + vtype + "(1.0)))",
                                   dims);
            } else {
                value = expression(vtype + "(textureSize(" + sampler_name + ", 0))", dims);
            }
        }
    } else if (op == "VertexInterpolator") {
        if (scope.get("stage", Variant()) == Variant("vertex")) {
            value = input(n, "Input", scope, constant(0.0));
        } else {
            Dictionary vscope = scope.duplicate();
            vscope["stage"] = "vertex";
            vscope["id"] = text(scope, "id") == "root" ? String("vertex") : (text(scope, "id") + ":vi");
            TypedArray<String> saved_body;
            saved_body.assign(body);
            body.clear();
            Dictionary vval = input(n, "Input", vscope, constant(0.0));
            for (int64_t bi = 0; bi < body.size(); ++bi)
                vertex_body.append(body[bi]);
            body.assign(saved_body);
            if (vval.has("constant")) {
                value = vval;
            } else {
                int ch = CLAMP(width(vval), 1, 4);
                int slot = -1;
                int offset = 0;
                for (int s = 0; s < int(vi_pack_used.size()); ++s) {
                    if (vi_pack_used[s] + ch <= 4) {
                        slot = s;
                        offset = vi_pack_used[s];
                        vi_pack_used[s] += ch;
                        break;
                    }
                }
                if (slot < 0) {
                    slot = int(vi_pack_used.size());
                    vi_pack_used.push_back(ch);
                    offset = 0;
                    String pack_name = "nb_vi_pack_" + String::num_int64(slot);
                    declarations.append("varying vec4 " + pack_name + ";");
                    vertex_body.append(pack_name + " = vec4(0.0);");
                }
                String pack_name = "nb_vi_pack_" + String::num_int64(slot);
                String swiz = String("xyzw").substr(offset, ch);
                String ref = pack_name + "." + swiz;
                vertex_body.append(ref + " = " + code(cast(vval, ch)) + ";");
                value = expression(ref, ch);
            }
        }
    } else if (op == "DynamicParameter") {
        int index = int64_t(p.get("ParameterIndex", 0));
        if (index < 0 || index > 3)
            error("dynamic_parameter_index", "DynamicParameter index must be between 0 and 3.");
        feature("particle");
        String name = "nb_dynamic_values" + (index == 0 ? String() : String::num_int64(index));
        Dictionary defaults = dict({{"R", 1.0}, {"G", 1.0}, {"B", 1.0}, {"A", 1.0}});
        value = expression("nb_dynamic_parameters_at(" + name + String(", ") +
                               code(constant(components(p.get("DefaultValue", defaults), 4))) +
                               ", nb_use_vertex_custom || nb_particle_attributes_enabled, " +
                               String::num_int64(index) + ")",
                           4);
    } else if (op == "Custom")
        value = custom(n, scope, output);
    else if (op == "TextureSample" || op == "TextureSampleParameter2D" || op == "TextureSampleParameterVolume" ||
             op == "TextureSampleParameterCube" || op == "ParticleSubUV" ||
             op == "TextureSampleParameterSubUV")
        value = texture(n, scope);
    else if (op == "Convert") {
        Array outs = p.get("ConvertOutputs", Array());
        int out_w = 1;
        if (output >= 0 && output < outs.size() && outs[output].get_type() == Variant::DICTIONARY) {
            String otype = text(Dictionary(outs[output]), "Type", "Scalar");
            if (otype.contains("Vector2") || otype == "1") out_w = 2;
            else if (otype.contains("Vector3") || otype == "2") out_w = 3;
            else if (otype.contains("Vector4") || otype == "3") out_w = 4;
        }
        int in_count = 0;
        while (inputs.has("In" + String::num_int64(in_count))) ++in_count;
        std::vector<int> map_in(out_w, 0), map_comp(out_w, 0);
        for (int c = 0; c < out_w; ++c) {
            map_in[c] = (c < in_count) ? c : 0;
            map_comp[c] = (in_count <= 1) ? c : 0;
        }
        Array mappings = p.get("ConvertMappings", Array());
        for (int64_t m = 0; m < mappings.size(); ++m) {
            if (mappings[m].get_type() != Variant::DICTIONARY) continue;
            Dictionary md = mappings[m];
            if (int(md.get("OutputIndex", 0)) != output) continue;
            int oc = int(md.get("OutputComponentIndex", 0));
            if (oc >= 0 && oc < out_w) {
                map_in[oc] = int(md.get("InputIndex", 0));
                map_comp[oc] = int(md.get("InputComponentIndex", 0));
            }
        }
        TypedArray<String> parts;
        const char *xyzw = "xyzw";
        for (int c = 0; c < out_w; ++c) {
            String ikey = "In" + String::num_int64(map_in[c]);
            Dictionary iv = inputs.has(ikey) ? input(n, ikey, scope, constant(0.0)) : constant(0.0);
            int iw = MAX(1, width(iv));
            int ic = CLAMP(map_comp[c], 0, iw - 1);
            parts.append(iw == 1 ? code(iv) : "(" + code(iv) + ")." + String::chr(xyzw[ic]));
        }
        value = out_w == 1 ? expression(parts[0], 1) : expression("vec" + String::num_int64(out_w) + "(" + join(parts, ", ") + ")", out_w);
    }
    else {
        value = node_math(op, n, scope, handled);
        if (!handled)
            value = node_scene(op, n, scope, output, handled);
        if (!handled)
            error("unsupported_node", "Reachable node is not implemented: " + op + String(" at ") + id);
    }
    if (op == "FunctionInput") {
        Dictionary dimensions = dict({{"FunctionInput_Scalar", 1},
                                      {"FunctionInput_Vector2", 2},
                                      {"FunctionInput_Vector3", 3},
                                      {"FunctionInput_Vector4", 4},
                                      {"FunctionInput_StaticBool", 0},
                                      {"FunctionInput_Texture2D", -1}});
        int dimension = int64_t(dimensions.get(text(p, "InputType", "FunctionInput_Vector3"), -2));
        if (dimension > 0)
            value = cast(value, dimension);
        else if (dimension < -1 || width(value) != dimension)
            error("function_input_type",
                  "Function input does not match its declared type: " + text(p, "InputName"));
    }
    if (!value.has("constant") && width(value) > 0) {
        String temporary = "n" + String::num_int64(serial++);
        body.append(type(width(value)) + " " + temporary + " = " + code(value) + ";");
        value = expression(temporary, width(value));
    }
    bool uniform = uniform_stack.back();
    uniform_stack.pop_back();
    PackedStringArray varying =
        String(
            "Time,PixelDepth,ScreenPosition,ViewProperty,TextureCoordinate,TextureSample,"
            "TextureSampleParameter2D,TextureSampleParameterVolume,TextureSampleParameterCube,ParticleSubUV,TextureSampleParameterSubUV,ParticleColor,VertexColor,DecalColor,DecalLifetimeOpacity,"
            "ParticleRelativeTime,ParticleRandom,CurveAtlasRowParameter,DynamicParameter,WorldPosition,LocalPosition,ObjectPositionWS,ActorPositionWS,ObjectOrientation,ParticlePositionWS,CameraPositionWS,SceneDepth,SceneColor,SceneTexture,BumpOffset,VertexNormalWS,VertexTangentWS,TwoSidedSign,IsOrthographic,CameraVectorWS,Fresnel,DDX,DDY,Noise,"
            "Transform,TransformPosition,Custom,DepthFade,EyeAdaptation,EyeAdaptationInverse,VertexInterpolator,PerInstanceRandom")
            .split(",");
    if (varying.has(op))
        uniform = false;
    if (value.has("constant"))
        uniform = true;
    value["uniform"] = uniform;
    note_uniform(value);
    memo[key] = value;
    active.erase(key);
    return value;
}
Dictionary Context::switch_node(const Dictionary &n, const Dictionary &scope) {
    Dictionary properties = n["properties"];
    Array entries = properties.get("Inputs", Array());
    Dictionary selector = cast(input(n, "SwitchValue", scope, constant(properties.get("ConstSwitchValue", 0.0))), 1);
    Dictionary fallback = input(n, "Default", scope, constant(properties.get("ConstDefault", 0.0)));
    if (entries.is_empty()) {
        error("switch_inputs", "Material Switch requires at least one case.");
        return fallback;
    }
    Dictionary document = dict({{"objects", scope["nodes"]}});
    Array branches;
    int channels = width(fallback);
    for (int64_t i = 0; i < entries.size(); ++i) {
        Dictionary entry = entries[i].get_type() == Variant::DICTIONARY ? Dictionary(entries[i]) : Dictionary();
        Dictionary connection = NBNativeMaterialGraphLoader::pin(entry.get("Input", Dictionary()), document, graph);
        if (text(connection, "source").is_empty()) {
            error("switch_input", "Material Switch is missing its case input at index " + String::num_int64(i));
            return fallback;
        }
        Dictionary branch = pin(connection, scope, fallback);
        note_uniform(branch);
        if (width(branch) < 1 || channels < 1 || (channels != 1 && width(branch) != 1 && width(branch) != channels)) {
            error("switch_type", "Material Switch cases and default must have compatible numeric widths.");
            return fallback;
        }
        channels = MAX(channels, width(branch));
        branches.append(branch);
    }
    if (selector.has("constant")) {
        double index = float32(selector["constant"]);
        return cast(index >= 0 && index < branches.size() ? Dictionary(branches[int64_t(index)]) : fallback, channels);
    }
    String index_var = "n" + String::num_int64(serial++);
    body.append("float " + index_var + " = floor(" + code(selector) + ");");
    String selected = code(cast(fallback, channels));
    for (int64_t i = branches.size() - 1; i >= 0; --i)
        selected = "(" + index_var + " == " + number(i) + " ? " + code(cast(branches[i], channels)) + " : " + selected + ")";
    return expression(selected, channels);
}
Dictionary Context::function_call(const Dictionary &n, const Dictionary &scope, int output) {
    String path = n["function"];
    Array paths = scope["function_paths"];
    if (paths.has(path)) {
        error("function_cycle", "Recursive material function dependency: " + path);
        return constant(0.0);
    }
    Dictionary function;
    if (bool(options.get("embedded", false))) {
        String key = NBNativeMaterialGraphLoader::manifest_key(property("graph_dependencies"),
                                                               NBNativeMaterialGraphLoader::asset_path(path));
        Dictionary functions = property("functions");
        if (functions.has(key))
            function = functions[key];
        else
            error("sealed_function_missing", "Referenced function was not sealed into the program: " + path);
    } else
        function = NBNativeMaterialGraphLoader::load_function(graph, path);
    if (function.is_empty())
        return constant(0.0);
    Dictionary bound, inputs = function["function_inputs"];
    Array records = n["function_inputs"];
    for (int64_t i = 0; i < records.size(); ++i) {
        Dictionary record = records[i], p = record["pin"];
        String input_id = record["id"];
        if (!inputs.has(input_id))
            error("function_input_guid", "Function input GUID does not exist: " + input_id);
        if (!text(p, "source").is_empty())
            bound[input_id] = dict({{"pin", p}, {"scope", scope}});
    }
    String id;
    Array outputs = n["function_outputs"];
    if (output >= 0 && output < outputs.size() && outputs[output].get_type() == Variant::DICTIONARY)
        id = text(outputs[output], "ExpressionOutputId");
    Array matches, available = function["function_outputs"];
    for (int64_t i = 0; i < available.size(); ++i) {
        Dictionary record = available[i];
        if (record["id"] == Variant(id))
            matches.append(record);
    }
    if (matches.size() != 1) {
        error("function_output", "Function output GUID is absent/ambiguous: " + id);
        return constant(0.0);
    }
    paths = paths.duplicate();
    paths.append(path);
    Dictionary nodes = node_map(function["nodes"]),
               nested = dict({{"id", text(scope, "id") + "/" + text(n, "id")},
                              {"nodes", nodes},
                              {"bindings", bound},
                              {"function_paths", paths},
                              {"stage", scope.get("stage", "fragment")}});
    Dictionary selected = matches[0];
    return node(nodes[selected["node"]], nested);
}
} // namespace godot::nbmaterial
