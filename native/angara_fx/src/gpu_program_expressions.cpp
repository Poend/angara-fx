#include "gpu_program.h"
#include "particle_state_ops.h"
#include "effect_compiler.h"
#include "compiler_frontend.h"
#include "attribute_values.h"
#include "authored_operation.h"
#include "value_evaluator.h"
#include <godot_cpp/classes/json.hpp>

namespace godot::nbgpu {
using nbcompiler::named;
using nbcompiler::reference;
String Builder::unit_direction(const String &phi_z) {
    const String definition = "vec3 nb_unit_sphere(vec2 angles){float radial=sqrt(1.0-angles.y*angles.y); "
                              "return vec3(cos(angles.x)*radial,sin(angles.x)*radial,angles.y);}";
    if (!helpers.has(definition))
        helpers.append(definition);
    return "nb_unit_sphere(" + phi_z + ")";
}
String Builder::expression(const Variant &value, const String &type, const String &path) {
    if (value.get_type() != Variant::DICTIONARY)
        return literal(value, type);
    Dictionary d = value;
    String kind = d.get("kind", ""), name = d.get("name", "");
    auto zero = [&]() {
        String zt = NBNativeAttributeValues::shader_type(type);
        if (zt == "bool") return String("false");
        if (zt == "int") return String("0");
        return cat({zt.is_empty() ? String("float") : zt, "(0.0)"});
    };
    if (kind == "reference") {
        if (name.begins_with("StackContext.") && (attribute_rows.has(nbstate::particle_key(name)) ||
                                                  module_outputs.has(nbstate::particle_key(name))))
            name = nbstate::particle_key(name);
        if (module_outputs.has(name))
            return typed_read(module_outputs[name], module_output_types[name], type);
        if (literal_outputs.has(name))
            return literal(literal_outputs[name], type);
        if (attribute_rows.has(name)) {
            Dictionary row = attribute_rows[name];
            String actual = NBNativeAttributeValues::shader_type(row["type"]),
                   storage = cat({"p.attributes[", row["slot"].stringify(), "]"});
            String text = actual == "int"    ? cat({"floatBitsToInt(", storage, ".x)"})
                          : actual == "bool" ? cat({"(", storage, ".x!=0.0)"})
                                             : cat({storage, actual == "float"  ? ".x"
                                                             : actual == "vec2" ? ".xy"
                                                             : actual == "vec3" ? ".xyz"
                                                                                : ""});
            return typed_read(text, actual, type);
        }
        if (builtins.has(name)) {
            Array builtin = builtins[name];
            String text = builtin[2];
            if (name == "Particles.UVScale")
                text = "vec2(p.uv_flip,p.uv_flip_y)";
            else if (name == "Particles.Alive")
                text = "(p.alive>0.0)";
            else if (name == "Particles.MeshIndex")
                text = "int(p.mesh_index)";
            else if (name == "Particles.SpriteRotation")
                text = "degrees(p.rotation)";
            if (text.is_empty())
                return unsupported("GPU attribute read: " + name);
            return typed_read(text, NBNativeAttributeValues::shader_type(builtin[0]), type);
        }
        if (references.has(name))
            return references[name];
        if (name.begins_with("User.") && !user_parameters.has(name)) {
            String lower = name.to_lower();
            Array ukeys = user_parameters.keys();
            for (int i = 0; i < ukeys.size(); ++i) {
                if (String(ukeys[i]).to_lower() == lower) {
                    name = String(ukeys[i]);
                    break;
                }
            }
        }
        if (((name.begins_with("User.") || name.begins_with("Emitter.")) && user_parameters.has(name)) ||
            ((name.begins_with("Emitter.") || name.begins_with("System.")) &&
             fields.has(name.get_slice(".", 1)))) {
            String actual = NBNativeAttributeValues::shader_type(attribute_types.get(name, type));
            if (actual.is_empty())
                actual = type;
            int index = -1;
            for (int i = 0; i < parameters.size(); ++i) {
                Dictionary parameter = parameters[i];
                if (nbcompiler::equal(parameter["name"], name) &&
                    nbcompiler::equal(parameter["type"], actual))
                    index = i;
            }
            if (index < 0) {
                index = parameters.size();
                Dictionary parameter;
                parameter["name"] = name;
                parameter["type"] = actual;
                parameters.append(parameter);
            }
            String storage = cat({"params.data[", integer(8 + index), "]"});
            String text = actual == "bool"  ? cat({"(", storage, ".x!=0.0)"})
                          : actual == "int" ? cat({"floatBitsToInt(", storage, ".x)"})
                                            : cat({storage, actual == "float"  ? ".x"
                                                            : actual == "vec2" ? ".xy"
                                                            : actual == "vec3" ? ".xyz"
                                                            : actual == "vec4" ? ""
                                                                               : ".x"});
            // UE interpolates System.Age between ticks at the particle's spawn fraction.
            // The lifecycle clock may have a different origin from dispatch time.
            if ((name == "System.Age" || name == "Engine.System.Age") &&
                stage_name == "ParticleSpawn" && interpolated_spawn)
                text = cat({"(", text, "-(params.data[0].y-p.birth_time))"});
            // Niagara interpolates numeric emitter attributes (including
            // emitter-script outputs) from their previous dispatch value just
            // like user inputs. Lifecycle fields have separate clock history.
            const bool emitter_input = name.begins_with("Emitter.") && user_parameters.has(name) &&
                                       !fields.has(name.get_slice(".", 1));
            const bool sampled_value = (name.begins_with("User.") || emitter_input) &&
                (actual == "float" || actual == "vec2" || actual == "vec3" || actual == "vec4") &&
                user_parameters.get(name, Variant()).get_type() != Variant::QUATERNION;
            if ((sampled_value || name == "Emitter.Age" || name == "Emitter.LoopedAge" || name == "Emitter.NormalizedLoopAge") &&
                stage_name == "ParticleSpawn" && interpolated_spawn) {
                const String previous_key = sampled_value ? String("_NB.Previous.") + name :
                                                           String("_NB.PreviousEmitter") + name.get_slice(".", 1);
                int previous = -1;
                for (int i = 0; i < parameters.size(); ++i)
                    if (nbcompiler::equal(Dictionary(parameters[i])["name"], previous_key))
                        previous = i;
                if (previous < 0) {
                    previous = parameters.size();
                    Dictionary parameter;
                    parameter["name"] = previous_key;
                    parameter["type"] = sampled_value ? actual : String("float");
                    if (sampled_value)
                        parameter["previous_user"] = name;
                    parameters.append(parameter);
                }
                const String channels = !sampled_value || actual == "float" ? ".x" :
                                        actual == "vec2" ? ".xy" : actual == "vec3" ? ".xyz" : "";
                text = cat({"mix(params.data[", integer(8 + previous), "]", channels, ",", text,
                            ",params.data[0].x>0.0?(p.birth_time-params.data[0].y+params.data[0].x)/"
                            "params.data[0].x:1.0)"});
            }
            return typed_read(text, actual, type);
        }
        if (name == "Transient.PhysicsDeltaTime")
            return typed_read("dt", "float", type);
        if (name == "Particles.Previous.Position")
            return typed_read("p.previous_position", "vec3", type);
        if (name == "Engine.InverseDeltaTime")
            return typed_read("(dt>0.0?1.0/dt:0.0)", "float", type);
        if (name == "Transient.PhysicsDrag")
            return typed_read("p.drag", "float", type);
        if (name == "Transient.PhysicsForce")
            return typed_read("p.force", "vec3", type);
        if (name == "Transient.PhysicsVelocity")
            return typed_read("p.velocity", "vec3", type);
        if (name == "Transient.PhysicsPosition")
            return typed_read("p.position", "vec3", type);
        if (name == "Particles.UniqueID")
            return typed_read("p.id", "float", type);
        if (name == "Particles.OwnerSpeed" || name == "Particles.Initial.OwnerSpeed")
            return typed_read("0.0", "float", type);
        if (name == "Particles.SampleTexture.SampledColor")
            return unsupported("sampled color read without a bound SampleTexture output");
        // MapSpawn initializes this float2 even when the mesh module is absent.
        // A real writer was resolved through attribute_rows above. An unlinked
        // texture UV pin still uses its own sampler default.
        if (name == nbauthored::sampled_uv)
            return typed_read("vec2(0.0)", "vec2", type);
        if (ring_frame && (name == "StackContext.ShapeLocation.ShapeTangent" || name == "Particles.ShapeLocation.ShapeTangent"))
            return typed_read("nb_ring_tangent", "vec3", type);
        if (ring_frame && (name == "StackContext.ShapeLocation.ShapeNormal" || name == "Particles.ShapeLocation.ShapeNormal"))
            return typed_read("nb_ring_normal", "vec3", type);
        if (name == "StackContext.ShapeLocation.ShapeTangent" || name == "Particles.ShapeLocation.ShapeTangent")
            return typed_read("normalize(cross(vec3(0.0,0.0,1.0),normalize(p.position+vec3(1e-5,0.0,0.0))))", "vec3", type);
        if (name == "StackContext.ShapeLocation.ShapeNormal" || name == "Particles.ShapeLocation.ShapeNormal")
            return typed_read("normalize(p.position+vec3(1e-5,0.0,0.0))", "vec3", type);
        if (name == "StackContext.ShapeLocation.ShapePosition" || name == "Particles.ShapeLocation.ShapePosition")
            return typed_read("p.position", "vec3", type);
        if (name == "Particles.Initial.Velocity") {
            if (initial_velocity_slot < 0)
                initial_velocity_slot = int(attribute_rows.size());
            return typed_read(cat({"(spawning?p.velocity:p.attributes[", integer(initial_velocity_slot), "].xyz)"}),
                              "vec3", type);
        }
        if (name == "Output.SampleParticlesFromOtherEmitter.SampledVelocity")
            return typed_read("p.velocity", "vec3", type);
        if (name == "Output.SampleParticlesFromOtherEmitter.SampledPosition")
            return typed_read("p.position", "vec3", type);
        if (name == "Output.SampleParticlesFromOtherEmitter.SampledColor")
            return typed_read("p.color", "vec4", type);
        if (name == "Particles.RotationalInertia" && !attribute_rows.has(name))
            return typed_read(mesh_torque ? "p.mass" : "1.0", "float", type);
        if (name == "Transient.PhysicsRotationalForce")
            return typed_read("p.angular_force", "vec3", type);
        if (name == "Particles.RotationalVelocity") {
            if (cache_slots.has("Particles.RotationalVelocity/Solver")) {
                String index = integer(Dictionary(cache_slots["Particles.RotationalVelocity/Solver"])["index"]);
                return typed_read(cat({"p.cache[", index, "].xyz"}), "vec3", type);
            }
            return typed_read("vec3(0.0)", "vec3", type);
        }
        if (name == "Engine.Time" || name == "Engine.System.Age" || name == "System.Age")
            return typed_read(stage_name == "ParticleSpawn" && interpolated_spawn ?
                              "p.birth_time" : "params.data[0].y", "float", type);
        if (name == "Engine.Owner.Velocity")
            return typed_read("vec3(0.0)", "vec3", type);
        if (name == "Engine.Owner.Position")
            return typed_read("params.data[1].xyz", "vec3", type);
        if (name == "Engine.Owner.Scale")
            return typed_read("vec3(1.0)", "vec3", type);
        if (name == "Engine.Owner.Rotation")
            return typed_read("vec4(0.0,0.0,0.0,1.0)", "vec4", type);
        if (name == "Engine.Owner.SystemXAxis")
            return typed_read("vec3(1.0,0.0,0.0)", "vec3", type);
        if (name == "Engine.Owner.SystemYAxis")
            return typed_read("vec3(0.0,1.0,0.0)", "vec3", type);
        if (name == "Engine.Owner.SystemZAxis")
            return typed_read("vec3(0.0,0.0,1.0)", "vec3", type);
        if (name == "Transient.ParticleColorScaleFactor")
            return typed_read("vec4(1.0)", "vec4", type);
        if (name.begins_with("Constants."))
            return zero();
        if (name.begins_with("User."))
            return zero();
        errors.append("Unsupported GPU reference: " + name);
        return zero();
    }
    if (kind == "curve")
        return cat({curve(value), "(nb_age(p))"});
    if (kind != "call") {
        errors.append("Unsupported GPU expression kind: " + kind);
        return zero();
    }
    Array args = d.get("arguments", Array());
    auto arg = [&](const String &key, const Variant &fallback = Variant()) {
        return NBNativeValues::input_value(args, key, fallback);
    };
    auto expr = [&](const String &key, const Variant &fallback, const String &expected,
                    const String &suffix) {
        return expression(arg(key, fallback), expected, cat({path, "/", suffix}));
    };
    if (name == "V2/RandomVector" && reader_modules.has(operation->get("stable_id"))) {
        if (type != "vec3") return unsupported("random vector input type");
        const String phi_z = source_rng.is_empty() ? String("vec2(nb_range(p,0.0,6.28319),nb_range(p,-1.0,1.0))")
            : native_range(path, {"vec2(0.0,-1.0)","vec2(6.28319,1.0)"}, "vec2");
        Variant scale = arg("VectorScale",1.0);
        String scale_type = NBNativeCompilerAttributes::value_type(scale,attribute_types,builtins,specs);
        if (scale_type != "float" && scale_type != "int" && scale_type != "vec3")
            return unsupported("random vector scale type");
        return "(" + unit_direction(phi_z) + "*" +
               expr("VectorScale",1.0,scale_type == "vec3" ? "vec3" : "float","scale") + ")";
    }
    if (type == "int" && name == "RandomRangeFloat")
        return cat({"int(", expression(value, "float", path), ")"});
    if (named(name, {"RandomRangeFloat", "RandomRangeVector", "RandomRangeVector2D", "RandomRangeInt"})) {
        String minimum = expr("Minimum", 0.0, type, "minimum"),
               maximum = expr("Maximum", 1.0, type, "maximum");
        if (!source_rng.is_empty())
            return native_range(path, {minimum, maximum}, type, name == "RandomRangeInt");
        String fn = "nb_expression_" + integer(helpers.size()),
               body = cat({type, " lo=", minimum, "; ", type, " hi=", maximum, "; ", type, " value;\n"});
        if (type == "int")
            body += "value=min(hi,lo+int(nb_random(p)*float(hi-lo+1)));\n";
        else if (type == "float")
            body +=
                cat({"value=",
                     name == "RandomRangeInt" ? "min(hi,floor(nb_range(p,lo,hi+1.0)))" : "nb_range(p,lo,hi)",
                     ";\n"});
        else {
            int count = type.right(1).to_int();
            for (int i = 0; i < count; ++i) {
                String component = String("xyzw").substr(i, 1);
                body += cat({"value.", component, "=nb_range(p,lo.", component, ",hi.", component, ");\n"});
            }
        }
        if (NBNativeValues::enum_name(arg("EvaluationType", "")) == "SpawnOnly") {
            if (!cache_slots.has(path)) {
                Dictionary slot;
                slot["index"] = cache_slots.size();
                slot["type"] = type;
                cache_slots[path] = slot;
            }
            int slot = Dictionary(cache_slots[path])["index"];
            if (slot >= cache_limit) {
                errors.append("GPU expression cache exceeds 16 SpawnOnly inputs.");
                return zero();
            }
            String suffix = type == "float" || type == "int" ? ".x"
                            : type == "vec2"                 ? ".xy"
                            : type == "vec3"                 ? ".xyz"
                                                             : "";
            String packed = type == "float"  ? "vec4(value,0,0,0)"
                            : type == "int"  ? "vec4(intBitsToFloat(value),0,0,0)"
                            : type == "vec2" ? "vec4(value,0,0)"
                            : type == "vec3" ? "vec4(value,0)"
                                             : "value";
            String cached = cat({"p.cache[", integer(slot), "]", suffix});
            if (type == "int")
                cached = cat({"floatBitsToInt(", cached, ")"});
            body =
                cat({"if((p.cache_mask & (1u<<", integer(slot), "u))!=0u) return ", cached, ";\n", body,
                     "p.cache[", integer(slot), "]=", packed, "; p.cache_mask|=1u<<", integer(slot), "u;\n"});
        }
        helpers.append(cat({type, " ", fn, "(inout Particle p,float dt,float time,bool spawning) { ", body,
                            "return value; }"}));
        return fn + "(p,dt,time,spawning)";
    }
    if (name == "ReturnNormalizedExecIndex") {
        String inclusive = expr("NormalizedIndexIncludesOne", true, "bool", "normalizedindexincludesone"),
               scale = expr("NormalizedIndexScale", 1.0, "float", "normalizedindexscale");
        return cat({"(p.execution.x/(max(p.execution.y,1.0)-((", inclusive,
                    " && p.execution.y>1.0)?1.0:0.0))*", scale, ")"});
    }
    if (name == "FloatFromCurve")
        return cat({"(", curve(source_curve(cat({path, "/FloatCurve"}), arg("FloatCurve", Dictionary()))),
                    "(", expr("CurveIndex", reference("Particles.NormalizedAge"), "float", "index"), ")*",
                    expr("ScaleCurve", 1.0, "float", "scale"), ")"});
    if (name == "ColorFromCurve")
        return cat({curve(source_curve(cat({path, "/ColorCurve"}), arg("ColorCurve", Dictionary())), 4), "(",
                    expr("CurveIndex", reference("Particles.NormalizedAge"), "float", "index"), ")"});
    if (name == "Vector2DFromCurve" || name == "VectorFromCurve") {
        bool vector2 = name == "Vector2DFromCurve";
        String key = vector2 ? "Vector2Curve" : "VectorCurve";
        Dictionary resolved = vector2 ? NBNativeValues::resolve_vector2_curve(arg(key), user_parameters)
                                      : NBNativeValues::resolve_vector3_curve(arg(key), user_parameters);
        return cat({"(", curve(source_curve(cat({path, "/", key}), resolved), vector2 ? 2 : 3), "(",
                    expr("CurveIndex", reference("Particles.NormalizedAge"), "float", "index"), ")*",
                    expr("ScaleCurve", vector2 ? Array::make(1, 1) : Array::make(1, 1, 1),
                         vector2 ? "vec2" : "vec3", "scale"),
                    ")"});
    }
    if (name == "VectorFromFloat")
        return cat({"vec3(", expr("Value", 1.0, "float", "value"), ")"});
    if (specs.has(name)) {
        Dictionary inputs = Dictionary(specs[name])["inputs"], expressions;
        Array keys = inputs.keys();
        for (int i = 0; i < keys.size(); ++i) {
            Array spec = inputs[keys[i]];
            expressions[keys[i]] = expression(arg(keys[i], spec[1]), spec[0],
                                              cat({path, "/", NBNativeDynamicMath::argument_path(keys[i])}));
        }
        if (name == "Lerp_Float")
            return cat({"mix(", expressions["A"], ",", expressions["B"], ",", expressions["Alpha"], ")"});
        if (name == "Subtract_Float" || name == "Divide_Float")
            return cat({"(", expressions["A"], name == "Subtract_Float" ? "-" : "/", expressions["B"], ")"});
        if (name == "Multiply_Vector2D_ByFloat")
            return cat({"(", expressions["Vector2D"], "*", expressions["Float"], ")"});
        if (name == "InvertBool")
            return cat({"(!", expressions["Boolean"], ")"});
    }
    if (name == "Vector2DFromFloat")
        return cat({"vec2(", expr("Value", 1.0, "float", "value"), ")"});
    if (name == "DistanceBetweenPositions") {
        const bool ab = arg("A").get_type() != Variant::NIL || arg("B").get_type() != Variant::NIL;
        return cat({"length((", expr(ab ? "A" : "Position1", Array::make(0, 0, 0), "vec3", ab ? "a" : "p1"), ")-(",
                    expr(ab ? "B" : "Position2", Array::make(0, 0, 0), "vec3", ab ? "b" : "p2"), "))"});
    }
    if (name == "MakeFloatFromLinearColor" || name == "MakeFloatFromLinearColor@1.0") {
        String channel = NBNativeValues::enum_name(arg("Channel", "R")).to_lower();
        if (channel != "r" && channel != "g" && channel != "b" && channel != "a")
            return unsupported("Unsupported linear color channel: " + channel);
        return cat({"(", expr("LinearColor", Color(1, 1, 1, 1), "vec4", "linearcolor"), ").", channel});
    }
    if (name == "MakeFloatFromVector") {
        String comp = NBNativeValues::enum_name(arg("Channel", "X")).to_lower();
        if (comp != "x" && comp != "y" && comp != "z")
            comp = "x";
        return cat({"(", expr("Vector", Array::make(0, 0, 0), "vec3", "vec"), ").", comp});
    }
    if (name == "Multiply_FloatByInt") {
        return cat({"((", expr("Float", arg("A", 1.0), "float", "a"), ")*float(",
                    expr("Integer", arg("B", 1), "int", "b"), "))"});
    }
    if (name == "Frac_Float")
        return cat({"fract(", expr("Float", 0.0, "float", "float"), ")"});
    if (name == "Lerp_Vector" || name == "LerpPosition")
        return cat({"mix(", expr("A", Array::make(0,0,0), "vec3", "a"), ",",
                    expr("B", Array::make(1,1,1), "vec3", "b"), ",",
                    expr("Alpha", 0.5, "float", "alpha"), ")"});
    if (name == "MakeCustomIntFromBool") {
        String value = cat({"(", expr("Bool", false, "bool", "bool"), "?",
                            expr("TrueINT", 1, "int", "trueint"), ":",
                            expr("FalseINT", 0, "int", "falseint"), ")"});
        return typed_read(value, "int", type);
    }
    if (name == "SelectFloatFromArray") {
        const Array values = nbstate::floats(arg("FloatSelectionArray"));
        if (values.is_empty())
            return "0.0";
        const String mode = NBNativeValues::enum_name(arg("ArraySamplingMode", "Random"));
        String index;
        if (mode == "Random")
            index = expression(nbstate::index_call(args, values.size()), "float", path);
        else if (mode == "SelectByIndex" || mode == "Index")
            index = expr("Index", 0, "int", "index");
        else
            return unsupported("Unsupported float array sampling mode: " + mode);
        return cat({nbstate::constant_array(values), "[clamp(int(", index, "),0,", integer(values.size()-1), ")]"});
    }
    if (name == "SelectLinearColorFromArray") {
        Variant raw_arr = arg("ColorSelectionArray");
        Array color_data;
        if (raw_arr.get_type() == Variant::STRING) {
            Variant parsed = JSON::parse_string(String(raw_arr));
            if (parsed.get_type() == Variant::DICTIONARY)
                color_data = Dictionary(parsed).get("ColorData", Array());
        } else if (raw_arr.get_type() == Variant::DICTIONARY) {
            color_data = Dictionary(raw_arr).get("ColorData", Array());
        } else if (raw_arr.get_type() == Variant::ARRAY) {
            color_data = raw_arr;
        }
        int n = int(color_data.size());
        if (n <= 0)
            return "vec4(1.0)";
        auto col_lit = [&](int idx) -> String {
            Variant item = color_data[idx];
            double r = 1.0, g = 1.0, b = 1.0, a = 1.0;
            if (item.get_type() == Variant::DICTIONARY) {
                Dictionary cd = item;
                r = double(cd.get("r", cd.get("R", 1.0)));
                g = double(cd.get("g", cd.get("G", 1.0)));
                b = double(cd.get("b", cd.get("B", 1.0)));
                a = double(cd.get("a", cd.get("A", 1.0)));
            } else if (item.get_type() == Variant::COLOR) {
                Color c = item;
                r = c.r; g = c.g; b = c.b; a = c.a;
            }
            return cat({"vec4(", number(r), ",", number(g), ",", number(b), ",", number(a), ")"});
        };
        if (n == 1)
            return col_lit(0);
        String sampling_mode = NBNativeValues::enum_name(arg("ArraySamplingMode", "Interpolate"));
        if (sampling_mode == "SelectByIndex" || sampling_mode == "Index" || sampling_mode == "Random") {
            String idx_expr = (sampling_mode == "Random")
                                  ? cat({"clamp(int(floor(nb_range(p,0.0,", number(double(n) - 1e-4), "))),0,", integer(n - 1), ")"})
                                  : cat({"clamp(", expr("Index", 0, "int", "index"), ",0,", integer(n - 1), ")"});
            if (sampling_mode == "Random" && !source_rng.is_empty())
                idx_expr = native_range(String(path) + "/index", {"0", integer(n - 1)}, "int");
            String res = col_lit(n - 1);
            for (int i = n - 2; i >= 0; --i)
                res = cat({"((", idx_expr, "==", integer(i), ")?", col_lit(i), ":", res, ")"});
            return res;
        }
        bool norm_interp = bool(arg("NormalizedInterpolation", true));
        String interp = expr("Interpolation", 0.0, "float", "interpolation");
        // The source scales by Length, then clamps each neighbor independently.
        String t_expr = norm_interp
                            ? cat({"(clamp(", interp, ",0.0,1.0)*", number(double(n)), ")"})
                            : cat({"clamp(", interp, ",0.0,", number(double(n - 1)), ")"});
        String res = cat({"mix(", col_lit(n - 2), ",", col_lit(n - 1), ",clamp((", t_expr, ")-", number(double(n - 2)), ",0.0,1.0))"});
        for (int i = n - 3; i >= 0; --i) {
            String seg = cat({"mix(", col_lit(i), ",", col_lit(i + 1), ",clamp((", t_expr, ")-", number(double(i)), ",0.0,1.0))"});
            res = cat({"((", t_expr, "<", number(double(i + 1)), ")?", seg, ":", res, ")"});
        }
        return res;
    }
    if (name == "Round_Float")
        return cat({"round(", expr("Float", 0.0, "float", "float"), ")"});
    if (name == "ClampFloat")
        return cat({"clamp(", expr("Float", 0.0, "float", "float"), ",",
                    expr("Min", 0.0, "float", "min"), ",", expr("Max", 1.0, "float", "max"), ")"});
    if (name == "MakeCustomFloatFromBool") {
        String bkey = args.has("Bool") ? "Bool" : "Boolean";
        String tkey = args.has("TrueFloat") ? "TrueFloat" : "TrueValue";
        String fkey = args.has("FalseFloat") ? "FalseFloat" : "FalseValue";
        return cat({"(", expr(bkey, false, "bool", bkey.to_lower()), "?",
                    expr(tkey, 1.0, "float", tkey.to_lower()), ":",
                    expr(fkey, 0.0, "float", fkey.to_lower()), ")"});
    }
    if (name == "LerpLinearColors") {
        String a = arg("StartColor").get_type() != Variant::NIL
                       ? expr("StartColor", Array::make(1, 1, 1, 1), "vec4", "startcolor")
                       : expr("A", Array::make(1, 1, 1, 1), "vec4", "a");
        String b = arg("EndColor").get_type() != Variant::NIL
                       ? expr("EndColor", Array::make(1, 1, 1, 1), "vec4", "endcolor")
                       : expr("B", Array::make(1, 1, 1, 1), "vec4", "b");
        String t = arg("LerpFactor").get_type() != Variant::NIL
                       ? expr("LerpFactor", 0.5, "float", "lerpfactor")
                       : expr("Alpha", 0.5, "float", "alpha");
        return cat({"mix(", a, ",", b, ",", t, ")"});
    }
    if (name == "HueShiftLinearColor" || name == "HueShiftLinearColor@1.0") {
        String col = arg("LinearColor").get_type() != Variant::NIL
                         ? expr("LinearColor", Array::make(1, 1, 1, 1), "vec4", "linearcolor")
                         : expr("Color", Array::make(1, 1, 1, 1), "vec4", "color");
        String shift = arg("Hue").get_type() != Variant::NIL
                           ? expr("Hue", 0.0, "float", "hue")
                           : expr("HueShift", 0.0, "float", "hueshift");
        String sat = expr("Saturation", 1.0, "float", "saturation");
        String val = expr("Value", 1.0, "float", "value");
        return cat({"nb_hue_shift(", col, ",", shift, ",", sat, ",", val, ")"});
    }
    if (name == "ModuloFloat") {
        String a = expr("A", 0., "float", "a"), b = expr("B", 1., "float", "b");
        return cat({"(abs(",b,")>1e-8?(",a,"-trunc(",a,"/",b,")*",b,"):0.0)"});
    }
    if (name == "Add_Float" || name == "Multiply_Float") {
        double fallback = name == "Multiply_Float" ? 1.0 : 0.0;
        return cat({"(", expr("A", fallback, "float", "a"), name == "Multiply_Float" ? "*" : "+",
                    expr("B", fallback, "float", "b"), ")"});
    }
    if (name == "Multiply_Vector" || name == "Add_Vector") {
        Array fallback = name == "Multiply_Vector" ? Array::make(1, 1, 1) : Array::make(0, 0, 0);
        return cat({"(", expr("A", fallback, "vec3", "a"), name == "Multiply_Vector" ? "*" : "+",
                    expr("B", fallback, "vec3", "b"), ")"});
    }
    if (name == "Multiply_VectorByFloat")
        return cat({"(", expr("Vector", Array::make(1, 1, 1), "vec3", "vector"), "*",
                    expr("Float", 1.0, "float", "float"), ")"});
    if (name == "AddVectorToPosition")
        return cat({"(", expr("Vector", Array::make(0, 0, 0), "vec3", "vector"), "+",
                    expr("Position", Array::make(0, 0, 0), "vec3", "position"), ")"});
    if (name == "TransformVector") {
        String from = NBNativeValues::enum_name(arg("SourceSpace", "Local")),
               to = NBNativeValues::enum_name(arg("DestinationSpace", "Simulation"));
        return cat({"nb_transform_between(", expr("Vector", Array::make(0, 0, 0), "vec3", "vector"), ",",
                    from == "Local"   ? "1"
                    : from == "World" ? "2"
                                      : "0",
                    ",",
                    to == "Local"   ? "1"
                    : to == "World" ? "2"
                                    : "0",
                    ",", bool(arg("ApplyScale", false)) ? "true" : "false", ",",
                    bool(arg("TransformVectorasPosition", false)) ? "true" : "false", ",p,spawning)"});
    }
    if (name == "MakeVector" || name == "MakeVector2D") {
        Array parts;
        for (const char *key : {"X", "Y", "Z"}) {
            if (String(key) == "Z" && name == "MakeVector2D")
                break;
            parts.append(expr(key, 0.0, "float", String(key).to_lower()));
        }
        return cat({name == "MakeVector2D" ? "vec2" : "vec3", "(", joined(parts, ","), ")"});
    }
    if (name == "MakeVector4") {
        Array parts;
        for (const char *key : {"X", "Y", "Z", "W"})
            parts.append(expr(key, 0.0, "float", String(key).to_lower()));
        return cat({"vec4(", joined(parts, ","), ")"});
    }
    if (name == "MakeLinearColor") {
        if (arg("RGB").get_type() != Variant::NIL) {
            return cat({"vec4(", expr("RGB", Array::make(1, 1, 1), "vec3", "rgb"), ",",
                        expr("A", 1.0, "float", "a"), ")"});
        }
        return cat({"vec4(", expr("R", 1.0, "float", "r"), ",", expr("G", 1.0, "float", "g"), ",",
                    expr("B", 1.0, "float", "b"), ",", expr("A", 1.0, "float", "a"), ")"});
    }
    if (name == "BreakComponent") {
        Variant val = arg("Value");
        if (val.get_type() == Variant::NIL)
            val = arg("Input");
        if (val.get_type() == Variant::NIL)
            val = arg("Vector");
        String ch = NBNativeValues::enum_name(arg("Channel", arg("Component", "X"))).to_lower();
        String swiz = "x";
        if (ch == "y" || ch == "g" || ch == "1") swiz = "y";
        else if (ch == "z" || ch == "b" || ch == "2") swiz = "z";
        else if (ch == "w" || ch == "a" || ch == "3") swiz = "w";
        String val_t = NBNativeAttributeValues::shader_type(
            NBNativeCompilerAttributes::value_type(val, attribute_types, builtins, specs));
        if (val_t.is_empty() || val_t == "float") {
            if (swiz == "w") val_t = "vec4";
            else if (swiz == "z") val_t = "vec3";
            else if (swiz == "y") val_t = "vec2";
            else val_t = "float";
        }
        if (val_t == "float")
            return expression(val, "float", cat({path, "/value"}));
        return cat({"(", expression(val, val_t, cat({path, "/value"})), ").", swiz});
    }
    if (name == "MakeFloatFromVector2d")
        return cat({"(", expr("Vector2D", Array::make(0, 0), "vec2", "vector"), ").",
                    NBNativeValues::enum_name(arg("Channel", "X")) == "Y" ? "y" : "x"});
    if (name == "MakeVectorFromLinearColorRGB")
        return cat({"(", expr("Color", Array::make(0, 0, 0, 1), "vec4", "color"), ").rgb"});
    if (name == "NormalizeDistanceRange") {
        String sp = expr("StartPosition", Array::make(0, 0, 0), "vec3", "startposition");
        String ep = expr("EndPosition", reference("Particles.Position"), "vec3", "endposition");
        String dist = expr("Distance", 100.0, "float", "distance");
        String norm = cat({"clamp(length((", ep, ")-(", sp, "))/max(", dist, ",0.0001),0.0,1.0)"});
        if (bool(arg("InvertNormalizedRange", false)))
            return cat({"(1.0-", norm, ")"});
        return norm;
    }
    // UE 5.8 names the vector pin InputPosition. Older graphs use Vector.
    if (name == "ConvertVectorToPosition" && arg("InputPosition").get_type() != Variant::NIL)
        return expr("InputPosition", Array::make(0, 0, 0), "vec3", "inputposition");
    if (name == "ConvertVectorToPosition")
        return expr("Vector", Array::make(0, 0, 0), "vec3", "vector");
    if (name == "ConvertPositionToVector" && arg("InputPosition").get_type() != Variant::NIL)
        return expr("InputPosition", Array::make(0, 0, 0), "vec3", "input_position");
    if (name == "ConvertPositionToVector")
        return expr("Position", Array::make(0, 0, 0), "vec3", "position");
    if (name == "Sine" || name == "Cosine") {
        String pin = arg("NormalizedAngle").get_type() != Variant::NIL ? "NormalizedAngle" :
                     arg("Input").get_type() != Variant::NIL ? String("Input") : name + "Input";
        String x = expr(pin, 0.0, "float", pin.to_lower());
        String period = expr("Period", 1.0, "float", "period");
        String scale = expr("Scale", 1.0, "float", "scale");
        String bias = expr("Bias", 0.0, "float", "bias");
        String phase = cat({"nb_wave_phase(", x, ",", period, ")"});
        return cat({"(", name == "Sine" ? "sin" : "cos", "(", phase, ")*(", scale, ")+(", bias, "))"});
    }
    if (name == "Multiply_Vector2D")
        return cat({"(", expr("A", Array::make(1, 1), "vec2", "a"), "*", expr("B", Array::make(1, 1), "vec2", "b"), ")"});
    if (name == "MakeIntFromFloat") {
        String fv = expr("Float", 0.0, "float", "float");
        String mode = NBNativeValues::enum_name(arg("ConversionMode", "Truncate"));
        String fn = mode == "Floor" ? "floor" : (mode == "Ceil" ? "ceil" : (mode == "Round" ? "round" : "trunc"));
        return cat({"int(", fn, "(", fv, "))"});
    }
    if (name == "MakeFloatFromInt") {
        String iv = arg("Int").get_type() != Variant::NIL
                        ? expr("Int", 0, "int", "int")
                        : expr("Integer", 0, "int", "integer");
        return cat({"float(", iv, ")"});
    }
    if (name == "Boolean_OrOperation" || name == "Boolean_AndOperation" || name == "Boolean_XorOperation") {
        String a = expr("A", false, "bool", "a");
        String b = expr("B", false, "bool", "b");
        String op = name == "Boolean_OrOperation" ? "||" : (name == "Boolean_AndOperation" ? "&&" : "!=");
        return cat({"((", a, ")", op, "(", b, "))"});
    }
    if (name == "Boolean_NotOperation") {
        if (arg("Bool").get_type() != Variant::NIL)
            return cat({"(!(", expr("Bool", false, "bool", "bool"), "))"});
        String a = arg("A").get_type() != Variant::NIL ? expr("A", false, "bool", "a")
                                                       : expr("Boolean", false, "bool", "boolean");
        return cat({"(!(", a, "))"});
    }
    if (name == "v2/SetBoolByFloatComparison" || name == "SetBoolByFloatComparison") {
        String a_key = arg("InputA").get_type() != Variant::NIL ? "InputA" : "A";
        String b_key = arg("InputB").get_type() != Variant::NIL ? "InputB" : "B";
        String a = expr(a_key, 0.0, "float", "a");
        String b = expr(b_key, 0.0, "float", "b");
        Variant cmp_arg = arg("ComparisonType");
        if (cmp_arg.get_type() == Variant::NIL)
            cmp_arg = arg("Comparison", "GreaterThan");
        String cmp = NBNativeValues::enum_name(cmp_arg).to_lower();
        String op = ">";
        if (cmp.contains("greater") && cmp.contains("equal")) op = ">=";
        else if (cmp.contains("less") && cmp.contains("equal")) op = "<=";
        else if (cmp.contains("less")) op = "<";
        else if (cmp.contains("not") && cmp.contains("equal")) op = "!=";
        else if (cmp.contains("equal")) op = "==";
        return cat({"((", a, ")", op, "(", b, "))"});
    }
    if (name == "MakeQuatFromAxisAngle") {
        String ax = expr("Axis", Array::make(0, 0, 1), "vec3", "axis");
        String ang = arg("Angle").get_type() != Variant::NIL ? expr("Angle", 0.0, "float", "angle")
                                                             : expr("AngleDegrees", 0.0, "float", "angle");
        String fn = "nb_qaa_" + integer(helpers.size());
        helpers.append(cat({"vec4 ", fn, "(vec3 ax,float deg){ float l=length(ax); vec3 n=l>1e-5?ax/l:vec3(0,0,1); "
                            "float hr=radians(deg)*0.5; return vec4(n*sin(hr),cos(hr)); }"}));
        return cat({fn, "(", ax, ",", ang, ")"});
    }
    if (name == "RandomRangeLinearColor") {
        String lo = arg("Minimum").get_type() != Variant::NIL
                        ? expr("Minimum", Array::make(0, 0, 0, 1), "vec4", "min")
                        : expr("Min", Array::make(0, 0, 0, 1), "vec4", "min");
        String hi = arg("Maximum").get_type() != Variant::NIL
                        ? expr("Maximum", Array::make(1, 1, 1, 1), "vec4", "max")
                        : expr("Max", Array::make(1, 1, 1, 1), "vec4", "max");
        String channel_mode = NBNativeValues::enum_name(arg("ColorChannelMode", "Independent"));
        String fn = "nb_rand_col_" + integer(helpers.size());
        String body = cat({"vec4 lo=", lo, "; vec4 hi=", hi, "; vec4 value;\n"});
        if (channel_mode == "LinkAll") {
            body += "float _t=nb_random(p); value=mix(lo,hi,vec4(_t));\n";
        } else if (channel_mode == "LinkRGB/LinkA" || channel_mode == "LinkRGB") {
            if (!source_rng.is_empty()) {
                String rgb = native_range(String(path) + "/rgb", {"0.0", "1.0"}, "float");
                String alpha = native_range(String(path) + "/alpha", {"lo.a", "hi.a"}, "float");
                body += cat({"value=vec4(mix(lo.rgb,hi.rgb,", rgb, "),", alpha, ");\n"});
            } else {
                body += "float _tr=nb_random(p); float _ta=nb_random(p); value=mix(lo,hi,vec4(_tr,_tr,_tr,_ta));\n";
            }
        } else {
            body += "value=mix(lo,hi,vec4(nb_random(p),nb_random(p),nb_random(p),nb_random(p)));\n";
        }
        if (NBNativeValues::enum_name(arg("EvaluationType", "")) == "SpawnOnly") {
            if (!cache_slots.has(path)) {
                Dictionary slot;
                slot["index"] = cache_slots.size();
                slot["type"] = "vec4";
                cache_slots[path] = slot;
            }
            int slot = Dictionary(cache_slots[path])["index"];
            if (slot >= cache_limit) {
                errors.append("GPU expression cache exceeds 16 SpawnOnly inputs.");
                return zero();
            }
            String cached = cat({"p.cache[", integer(slot), "]"});
            body = cat({"if((p.cache_mask & (1u<<", integer(slot), "u))!=0u) return ", cached, ";\n", body,
                        "p.cache[", integer(slot), "]=value; p.cache_mask|=1u<<", integer(slot), "u;\n"});
        }
        helpers.append(cat({"vec4 ", fn, "(inout Particle p,float dt,float time,bool spawning) { ", body,
                            "return value; }"}));
        return fn + "(p,dt,time,spawning)";
    }
    if (name == "SimulationPosition") {
        return "params.data[1].xyz";
    }
    if (name == "CrossProduct") {
        String a_key = arg("VectorA").get_type() != Variant::NIL ? "VectorA" : "A";
        String b_key = arg("VectorB").get_type() != Variant::NIL ? "VectorB" : "B";
        String a = expr(a_key, Array::make(1, 0, 0), "vec3", "a");
        String b = expr(b_key, Array::make(0, 0, 1), "vec3", "b");
        if (bool(arg("NormalizeIncomingVectors", false))) {
            a = cat({"nb_safe_direction(", a, ")"});
            b = cat({"nb_safe_direction(", b, ")"});
        }
        String res = cat({"cross(", a, ",", b, ")"});
        if (bool(arg("NormalizeOutput", false)))
            res = cat({"nb_safe_direction(", res, ")"});
        return res;
    }
    errors.append("Unsupported GPU dynamic call: " + name);
    return zero();
}
} // namespace godot::nbgpu
