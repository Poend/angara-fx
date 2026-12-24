#include "value_evaluator.h"
#include "authored_operation.h"
#include "particle_state_ops.h"
#include "curve_evaluator.h"
#include "module_math.h"
#include "user_parameters.h"
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/random_number_generator.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <cmath>
namespace godot {
namespace {
uint32_t lcg32(uint32_t v) {
    return v * 1664525u + 1013904223u;
}
double component(const Variant &v, int n) {
    bool valid = false, out = false;
    Variant r = v.get_indexed(n, valid, out);
    return valid && !out ? double(r) : 0.;
}
bool numeric(const Variant &v) {
    return v.get_type() == Variant::FLOAT || v.get_type() == Variant::INT;
}
String name_of(const Dictionary &v) {
    return v.get("name", "");
}
double f(double v) {
    return double(float(v));
}
} // namespace
void NBNativeNiagaraRNG::_bind_methods() {
    ClassDB::bind_static_method("NBNativeNiagaraRNG", D_METHOD("_u32", "value"), &NBNativeNiagaraRNG::u32);
    ClassDB::bind_static_method("NBNativeNiagaraRNG", D_METHOD("_mul32", "a", "b"),
                                &NBNativeNiagaraRNG::mul32);
    ClassDB::bind_static_method("NBNativeNiagaraRNG", D_METHOD("_lcg", "value"), &NBNativeNiagaraRNG::lcg);
    ClassDB::bind_static_method("NBNativeNiagaraRNG", D_METHOD("rand3", "seed1", "seed2", "seed3", "counter"),
                                &NBNativeNiagaraRNG::rand3);
    ClassDB::bind_static_method("NBNativeNiagaraRNG", D_METHOD("rand4", "seed1", "seed2", "seed3", "counter"),
                                &NBNativeNiagaraRNG::rand4);
}
int64_t NBNativeNiagaraRNG::u32(int64_t v) {
    return uint32_t(v);
}
int64_t NBNativeNiagaraRNG::mul32(int64_t a, int64_t b) {
    return uint32_t(a) * uint32_t(b);
}
int64_t NBNativeNiagaraRNG::lcg(int64_t v) {
    return lcg32(uint32_t(v));
}
Vector3 NBNativeNiagaraRNG::rand3(int64_t a, int64_t b, int64_t c, int64_t counter) {
    uint32_t x = lcg32(uint32_t(a)), y = lcg32(uint32_t(b)),
             z = lcg32(uint32_t(counter) | (uint32_t(c) << 16));
    x += y * z;
    y += z * x;
    z += x * y;
    x += y * z;
    y += z * x;
    z += x * y;
    return Vector3(float((x >> 8) & 0xffffff), float((y >> 8) & 0xffffff), float((z >> 8) & 0xffffff)) /
           16777216.f;
}
Vector4 NBNativeNiagaraRNG::rand4(int64_t a, int64_t b, int64_t c, int64_t counter) {
    uint32_t x = lcg32(uint32_t(counter)), y = lcg32(uint32_t(a)), z = lcg32(uint32_t(b)),
             w = lcg32(uint32_t(c));
    x += y * w;
    y += z * x;
    z += x * y;
    w += y * z;
    x += y * w;
    y += z * x;
    z += x * y;
    w += y * z;
    return Vector4(float((x >> 8) & 0xffffff), float((y >> 8) & 0xffffff), float((z >> 8) & 0xffffff),
                   float((w >> 8) & 0xffffff)) /
           16777216.f;
}
void NBNativeSourceRandom::_bind_methods() {
    ClassDB::bind_static_method("NBNativeSourceRandom",
                                D_METHOD("sample", "call", "minimum", "maximum", "unique_id", "emitter_seed",
                                         "integer", "parameters"),
                                &NBNativeSourceRandom::sample, DEFVAL(false), DEFVAL(Dictionary()));
    ClassDB::bind_static_method("NBNativeSourceRandom", D_METHOD("_range", "minimum", "maximum", "r"),
                                &NBNativeSourceRandom::range);
    ClassDB::bind_static_method("NBNativeSourceRandom", D_METHOD("_f32", "value"),
                                &NBNativeSourceRandom::f32);
}
double NBNativeSourceRandom::f32(double v) {
    return f(v);
}
double NBNativeSourceRandom::range(double lo, double hi, double r) {
    return f(f(lo) + f(f(f(hi) - f(lo)) * r));
}
Variant NBNativeSourceRandom::sample(const Dictionary &call, const Variant &minimum, const Variant &maximum,
                                     int64_t unique, int64_t seed, bool integer,
                                     const Dictionary &parameters) {
    const int64_t emitter_seed = seed;
    if (bool(call.get("verified_seed1_emitter", false))) unique = seed;
    seed = call.get("verified_seed3_constant", seed);
    if (bool(call.get("verified_instance_seed", false)))
        seed = parameters.get("Engine.Emitter.InstanceSeed", 0);
    if (call.has("verified_seed3_parameter"))
        seed =
            parameters.get(String(call["verified_seed3_parameter"]), call.get("verified_seed3_default", 0));
    int components = call.get("components", 1);
    if (components < 1 || components > 4)
        return Variant();
    int64_t s1 = call.get("verified_seed1_constant", unique),
            s2 = call.get("verified_seed2_constant", call.get("call_id", Variant()).get_type() != Variant::NIL
                                                         ? call["call_id"]
                                                         : Variant(0));
    if (bool(call.get("verified_seed2_emitter", false)))
        s2 = emitter_seed;
    if (bool(call.get("verified_tick_seed", false)))
        s2 = parameters.get("Engine.System.TickCount", 0);
    return sample_seeded(minimum, maximum, Vector3i(int32_t(s1), int32_t(s2), int32_t(seed)),
                         call.get("counter", 0), components, integer);
}
Variant NBNativeSourceRandom::sample_seeded(const Variant &minimum, const Variant &maximum, const Vector3i &seeds,
                                            int64_t counter, int components, bool integer) {
    Vector4 r;
    if (components == 4)
        r = NBNativeNiagaraRNG::rand4(seeds.x, seeds.y, seeds.z, counter);
    else {
        Vector3 raw = NBNativeNiagaraRNG::rand3(seeds.x, seeds.y, seeds.z, counter);
        r = Vector4(raw.x, raw.y, raw.z, 0);
    }
    if (integer)
        return int64_t(minimum) + int64_t(f(r.x * double(int64_t(maximum) - int64_t(minimum) + 1)));
    if (components == 1)
        return range(minimum, maximum, r.x);
    Array values;
    for (int n = 0; n < components; ++n)
        values.append(range(component(minimum, n), component(maximum, n), r[n]));
    if (minimum.get_type() == Variant::VECTOR2)
        return Vector2(values[0], values[1]);
    if (minimum.get_type() == Variant::VECTOR3)
        return Vector3(values[0], values[1], values[2]);
    if (minimum.get_type() == Variant::VECTOR4)
        return Vector4(values[0], values[1], values[2], values[3]);
    return values;
}
void NBNativeDynamicMath::_bind_methods() {
    ClassDB::bind_static_method("NBNativeDynamicMath", D_METHOD("evaluate_cpu", "name", "values"),
                                &NBNativeDynamicMath::evaluate_cpu);
    ClassDB::bind_static_method("NBNativeDynamicMath", D_METHOD("argument_path", "name"),
                                &NBNativeDynamicMath::argument_path);
    ClassDB::bind_static_method("NBNativeDynamicMath", D_METHOD("f32", "value"), &NBNativeDynamicMath::f32);
}
double NBNativeDynamicMath::f32(double v) {
    return f(v);
}
String NBNativeDynamicMath::argument_path(const String &n) {
    return n == "Vector2D" ? String("vector") : n.to_lower();
}
Variant NBNativeDynamicMath::evaluate_cpu(const String &name, const Dictionary &v) {
    if (name == "Lerp_Float") {
        double alpha = f(v.get("Alpha", .5));
        return f(f(f(v.get("A", 0.)) * f(1 - alpha)) + f(f(v.get("B", 1.)) * alpha));
    }
    if (name == "Subtract_Float")
        return f(f(v.get("A", 0.)) - f(v.get("B", 0.)));
    if (name == "Divide_Float") {
        double b = f(v.get("B", 1.));
        return std::abs(b) > f(1e-8) ? f(f(v.get("A", 1.)) / b) : 0.;
    }
    if (name == "Multiply_Vector2D_ByFloat")
        return Vector2(v.get("Vector2D", Vector2(1, 1))) * f(v.get("Float", 1.));
    if (name == "InvertBool")
        return !bool(v.get("Boolean", false));
    return Variant();
}
void NBNativeValues::_bind_methods() {
    ClassDB::bind_static_method("NBNativeValues",
                                D_METHOD("input_value", "inputs", "input_name", "fallback", "occurrence"),
                                &NBNativeValues::input_value, DEFVAL(Variant()), DEFVAL(0));
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("enum_name", "value"), &NBNativeValues::enum_name);
    ClassDB::bind_static_method("NBNativeValues",
                                D_METHOD("indexed_argument", "expression", "arguments", "name", "fallback"),
                                &NBNativeValues::indexed_argument, DEFVAL(Variant()));
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("evaluate", "value", "context", "path"),
                                &NBNativeValues::evaluate, DEFVAL(String()));
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("_default_curve_index", "context"),
                                &NBNativeValues::default_curve_index);
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("resolve_curve", "value", "context"),
                                &NBNativeValues::resolve_curve);
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("resolve_vector2_curve", "value", "context"),
                                &NBNativeValues::resolve_vector2_curve);
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("resolve_vector3_curve", "value", "context"),
                                &NBNativeValues::resolve_vector3_curve);
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("curve_sample", "curve", "time"),
                                &NBNativeValues::curve_sample);
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("vector3", "value", "fallback"),
                                &NBNativeValues::vector3, DEFVAL(Vector3()));
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("vector2", "value", "fallback"),
                                &NBNativeValues::vector2, DEFVAL(Vector2(1, 1)));
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("color", "value", "fallback"),
                                &NBNativeValues::color, DEFVAL(Color(1, 1, 1, 1)));
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("quaternion", "value"),
                                &NBNativeValues::quaternion);
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("unreal_rotation_to_godot", "rotation"),
                                &NBNativeValues::unreal_rotation_to_godot);
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("unreal_to_godot", "value"),
                                &NBNativeValues::unreal_to_godot);
    ClassDB::bind_static_method("NBNativeValues", D_METHOD("godot_to_unreal", "value"),
                                &NBNativeValues::godot_to_unreal);
    ClassDB::bind_static_method("NBNativeValues",
                                D_METHOD("transform_between", "value", "source_space", "destination_space",
                                         "context", "apply_scale", "as_position"),
                                &NBNativeValues::transform_between, DEFVAL(false), DEFVAL(false));
}
Variant NBNativeValues::input_value(const Array &inputs, const String &name, const Variant &fallback,
                                    int64_t occurrence) {
    if (occurrence < 0)
        return fallback;
    for (int n = 0; n < inputs.size(); ++n) {
        const Variant item = inputs[n];
        String entry;
        Variant value;
        if (item.get_type() == Variant::DICTIONARY) {
            Dictionary d = item;
            entry = d.get("name", "");
            value = d.get("value", Variant());
        } else if (item.get_type() == Variant::OBJECT) {
            Object *o = item;
            if (!o)
                continue;
            entry = o->get("input_name");
            value = o->get("value");
        }
        if (entry == name && occurrence-- == 0)
            return value;
    }
    return fallback;
}
String NBNativeValues::enum_name(const Variant &value) {
    if (value.get_type() == Variant::DICTIONARY) {
        Dictionary d = value;
        if (d.get("kind", "") == Variant("reference"))
            return d.get("name", "");
    }
    return UtilityFunctions::str(value);
}
Variant NBNativeValues::indexed_argument(const Dictionary &expression, const Array &arguments,
                                         const String &name, const Variant &fallback) {
    if (expression.has("_indexed_arguments"))
        return Dictionary(expression["_indexed_arguments"]).get(name, fallback);
    return input_value(arguments, name, fallback);
}
double NBNativeValues::default_curve_index(const Dictionary &context) {
    return context.get("Particles.NormalizedAge",
                       context.get("Emitter.NormalizedLoopAge", context.get("System.Age", 0.)));
}
Dictionary NBNativeValues::resolve_curve(Variant value, const Dictionary &context) {
    if (value.get_type() == Variant::DICTIONARY) {
        Dictionary d = value;
        if (d.get("kind", "") == Variant("reference")) {
            Variant resolved;
            String ref_name = name_of(d);
            if (NBNativeUserParameters::lookup_user_parameter(context, ref_name, resolved))
                value = resolved;
            else if (context.has(ref_name))
                value = context[ref_name];
            else
                value = Variant();
        }
    }
    if (value.get_type() == Variant::STRING) {
        String s = String(value).strip_edges();
        if (s.begins_with("{")) {
            String di_type = (s.contains("RedCurve") || s.contains("GreenCurve") || s.contains("BlueCurve"))
                                 ? "DI<ColorCurve>"
                                 : "DI<Curve>";
            Variant prep = NBNativeCurves::prepare(s, di_type);
            if (prep.get_type() == Variant::DICTIONARY)
                return prep;
        }
        return Dictionary();
    }
    if (value.get_type() != Variant::DICTIONARY)
        return Dictionary();
    Dictionary d = value;
    if (d.get("kind", "") == Variant("curve"))
        return d.has("_prepared_curve") ? d["_prepared_curve"] : NBNativeCurves::prepare(d, "DI<Curve>");
    return d;
}
Dictionary NBNativeValues::resolve_vector2_curve(Variant value, const Dictionary &context) {
    if (value.get_type() == Variant::NIL)
        return NBNativeCurves::default_vector2_curve();
    if (value.get_type() == Variant::DICTIONARY) {
        Dictionary d = value;
        if (d.get("kind", "") == Variant("reference")) {
            Variant resolved;
            value = NBNativeUserParameters::lookup_user_parameter(context, name_of(d), resolved) ? resolved : Variant();
        }
    }
    return NBNativeCurves::prepare(value, "DI<Vector2DCurve>");
}
Dictionary NBNativeValues::resolve_vector3_curve(Variant value, const Dictionary &context) {
    if (value.get_type() == Variant::NIL)
        return NBNativeCurves::default_vector3_curve();
    if (value.get_type() == Variant::DICTIONARY) {
        Dictionary d = value;
        if (d.get("kind", "") == Variant("reference")) {
            Variant resolved;
            value = NBNativeUserParameters::lookup_user_parameter(context, name_of(d), resolved) ? resolved : Variant();
        }
    }
    return NBNativeCurves::prepare(value, "DI<VectorCurve>");
}
double NBNativeValues::curve_sample(const Dictionary &curve, double time) {
    return NBNativeCurves::sample(curve.get("_prepared_curve", curve), time);
}
Vector3 NBNativeValues::vector3(const Variant &v, const Vector3 &fallback) {
    if (v.get_type() == Variant::VECTOR3)
        return v;
    if (v.get_type() == Variant::ARRAY && Array(v).size() >= 3)
        return Vector3(component(v, 0), component(v, 1), component(v, 2));
    return fallback;
}
Vector2 NBNativeValues::vector2(const Variant &v, const Vector2 &fallback) {
    if (v.get_type() == Variant::VECTOR2)
        return v;
    if (v.get_type() == Variant::ARRAY && Array(v).size() >= 2)
        return Vector2(component(v, 0), component(v, 1));
    if (numeric(v))
        return Vector2(1, 1) * double(v);
    return fallback;
}
Color NBNativeValues::color(const Variant &v, const Color &fallback) {
    if (v.get_type() == Variant::COLOR)
        return v;
    if (v.get_type() == Variant::VECTOR4) {
        Vector4 channels = v;
        return Color(channels.x, channels.y, channels.z, channels.w);
    }
    if (v.get_type() == Variant::ARRAY && Array(v).size() >= 3)
        return Color(component(v, 0), component(v, 1), component(v, 2),
                     Array(v).size() >= 4 ? component(v, 3) : 1.);
    return fallback;
}
Quaternion NBNativeValues::quaternion(const Variant &v) {
    Quaternion q;
    if (v.get_type() == Variant::QUATERNION)
        q = v;
    else if (v.get_type() == Variant::ARRAY && Array(v).size() >= 4)
        q = Quaternion(component(v, 0), component(v, 1), component(v, 2), component(v, 3));
    return q.length_squared() > 1e-10 ? q.normalized() : Quaternion();
}
Basis NBNativeValues::unreal_rotation_to_godot(const Quaternion &q) {
    Basis c(Vector3(0, 0, -1), Vector3(1, 0, 0), Vector3(0, 1, 0));
    return c * Basis(q.normalized()) * c.inverse();
}
Vector3 NBNativeValues::unreal_to_godot(const Vector3 &v) {
    return Vector3(v.y, v.z, -v.x) * .01;
}
Vector3 NBNativeValues::godot_to_unreal(const Vector3 &v) {
    return Vector3(-v.z, v.x, v.y) * 100.;
}
Vector3 NBNativeValues::transform_between(const Vector3 &value, String source, String destination,
                                          const Dictionary &context, bool scale, bool position) {
    String simulation = bool(context.get("local_space", false)) ? "Local" : "World";
    if (source == "Simulation" || source == "SimulationSpace" || source == "Mesh")
        source = simulation;
    if (destination == "Simulation" || destination == "SimulationSpace" || destination == "Mesh")
        destination = simulation;
    if (source == destination)
        return value;
    Transform3D transform = context.get("source_transform", Transform3D());
    Basis basis = scale ? transform.basis : transform.basis.orthonormalized();
    Vector3 v = unreal_to_godot(value);
    if (source == "Local")
        v = basis.xform(v) + (position ? transform.origin : Vector3());
    else
        v = basis.inverse().xform(v - (position ? transform.origin : Vector3()));
    return godot_to_unreal(v);
}
Variant NBNativeValues::evaluate(const Variant &value, const Dictionary &context, const String &path) {
    return evaluate_depth(value, context, path, 0);
}
Variant NBNativeValues::evaluate_depth(const Variant &value, const Dictionary &context, const String &path,
                                       int depth) {
    if (value.get_type() != Variant::DICTIONARY)
        return value;
    if (depth > 256)
        return Variant();
    Dictionary expression = value;
    String kind = expression.get("kind", "");
    if (kind == "reference") {
        String name = name_of(expression);
        if (name.begins_with("StackContext.") && context.has(nbstate::particle_key(name)))
            return context[nbstate::particle_key(name)];
        Variant resolved;
        if (NBNativeUserParameters::lookup_user_parameter(context, name, resolved))
            return resolved;
        if (name == "Engine.System.Age" && context.has("System.Age"))
            return context["System.Age"];
        // An unwritten particle UV has a typed initial value in the parameter map.
        if (name == nbauthored::sampled_uv)
            return Vector2();
        if (name == "Particles.RotationalInertia")
            return 1.0;
        if (name == "Particles.RotationalVelocity" || name == "Transient.PhysicsRotationalForce")
            return Vector3();
        if (name == "Particles.ShapeLocation.ShapePosition" || name == "StackContext.ShapeLocation.ShapePosition")
            return context.get("Particles.Position", Vector3());
        if (name == "Particles.Initial.Velocity")
            return context.get("Particles.Velocity", Vector3());
        if (name == "Output.SampleParticlesFromOtherEmitter.SampledVelocity")
            return context.get(name, context.get("Particles.Velocity", Vector3()));
        return name;
    }
    if (kind == "curve")
        return curve_sample(expression, default_curve_index(context));
    if (kind != "call")
        return Variant();
    Array arguments = expression.get("arguments", Array());
    String name = name_of(expression);
    auto argument = [&](const String &key, const Variant &fallback = Variant()) {
        return indexed_argument(expression, arguments, key, fallback);
    };
    auto eval = [&](const String &key, const Variant &fallback, const String &suffix) {
        return evaluate_depth(argument(key, fallback), context, path + suffix, depth + 1);
    };
    if (name == "ReturnNormalizedExecIndex") {
        int64_t count = std::max(int64_t(1), int64_t(context.get("_execution_count", 1)));
        bool inclusive = eval("NormalizedIndexIncludesOne", true, "/normalizedindexincludesone");
        int64_t denominator = inclusive && count > 1 ? count - 1 : count;
        double scale = eval("NormalizedIndexScale", 1., "/normalizedindexscale"),
               index = f(context.get("_execution_index", 0));
        return f(f(index / f(double(denominator))) * f(scale));
    }
    if (name == "Lerp_Float" || name == "Subtract_Float" || name == "Divide_Float" ||
        name == "Multiply_Vector2D_ByFloat" || name == "InvertBool") {
        Dictionary v;
        if (name == "Multiply_Vector2D_ByFloat") {
            v["Vector2D"] = vector2(eval("Vector2D", Vector2(1, 1), "/vector"));
            v["Float"] = eval("Float", 1., "/float");
        } else if (name == "InvertBool")
            v["Boolean"] = eval("Boolean", false, "/boolean");
        else {
            double a = name == "Divide_Float" ? 1. : 0., b = name == "Subtract_Float" ? 0. : 1.;
            v["A"] = eval("A", a, "/a");
            v["B"] = eval("B", b, "/b");
            if (name == "Lerp_Float")
                v["Alpha"] = eval("Alpha", .5, "/alpha");
        }
        return NBNativeDynamicMath::evaluate_cpu(name, v);
    }
    if (name == "RandomRangeFloat" || name == "RandomRangeVector" || name == "RandomRangeVector2D" ||
        name == "RandomRangeInt") {
        Dictionary cache = context.get("cache", Dictionary());
        bool cached = enum_name(argument("EvaluationType", "")) == "SpawnOnly";
        if (cached && cache.has(path) && !context.has("source_rng"))
            return cache[path];
        const bool is_vector2 = name == "RandomRangeVector2D";
        Variant lo = eval("Minimum", is_vector2 ? Variant(Vector2()) : Variant(0.), "/minimum"),
                hi = eval("Maximum", is_vector2 ? Variant(Vector2(1, 1)) : Variant(1.), "/maximum");
        if (context.has("source_rng")) {
            Dictionary calls = context["source_rng"];
            return NBNativeSourceRandom::sample(
                calls.get(path, Dictionary()), lo, hi, context.get("source_unique_id", 0),
                context.get("source_seed", 0), name == "RandomRangeInt", context);
        }
        Object *object = context.get("rng", Variant());
        RandomNumberGenerator *rng = Object::cast_to<RandomNumberGenerator>(object);
        if (!rng)
            return Variant();
        Variant result;
        if (lo.get_type() == Variant::ARRAY && hi.get_type() == Variant::ARRAY) {
            Array components;
            for (int n = 0; n < std::min(Array(lo).size(), Array(hi).size()); ++n)
                components.append(rng->randf_range(component(lo, n), component(hi, n)));
            result = components;
        } else if (lo.get_type() == Variant::VECTOR3 || hi.get_type() == Variant::VECTOR3) {
            Vector3 a = vector3(lo), b = vector3(hi, Vector3(1, 1, 1));
            double x = rng->randf_range(a.x, b.x), y = rng->randf_range(a.y, b.y),
                   z = rng->randf_range(a.z, b.z);
            result = Vector3(x, y, z);
        } else if (lo.get_type() == Variant::VECTOR2 || hi.get_type() == Variant::VECTOR2) {
            Vector2 a = vector2(lo, Vector2()), b = vector2(hi);
            double x = rng->randf_range(a.x, b.x), y = rng->randf_range(a.y, b.y);
            result = Vector2(x, y);
        } else if (name == "RandomRangeInt")
            result = rng->randi_range(lo, hi);
        else
            result = rng->randf_range(lo, hi);
        if (cached)
            cache[path] = result;
        return result;
    }
    if (name == "FloatFromCurve" || name == "ColorFromCurve" || name == "Vector2DFromCurve" ||
        name == "VectorFromCurve") {
        String key = name == "FloatFromCurve"      ? "FloatCurve"
                     : name == "ColorFromCurve"    ? "ColorCurve"
                     : name == "Vector2DFromCurve" ? "Vector2Curve"
                                                   : "VectorCurve";
        Dictionary curve;
        if (name == "Vector2DFromCurve")
            curve = resolve_vector2_curve(argument(key), context);
        else if (name == "VectorFromCurve")
            curve = resolve_vector3_curve(argument(key), context);
        else
            curve = resolve_curve(argument(key, Dictionary()), context);
        Dictionary sources = context.get("source_curves", Dictionary());
        String capture = path + String("/") + key;
        if (sources.has(capture))
            curve = sources[capture];
        double time = eval("CurveIndex", default_curve_index(context), "/index");
        if (name == "ColorFromCurve")
            return NBNativeCurves::sample_color(curve, time);
        if (name == "FloatFromCurve")
            return curve_sample(curve, time) * double(eval("ScaleCurve", 1., "/scale"));
        if (name == "Vector2DFromCurve")
            return NBNativeCurves::sample_vector2(curve, time) *
                   vector2(eval("ScaleCurve", Vector2(1, 1), "/scale"));
        return NBNativeCurves::sample_vector3(curve, time) *
               vector3(eval("ScaleCurve", Vector3(1, 1, 1), "/scale"));
    }
    if (name == "Frac_Float") {
        const float input = float(double(eval("Float", 0., "/float")));
        return input - std::floor(input);
    }
    if (name == "Lerp_Vector" || name == "LerpPosition") {
        const Vector3 a = vector3(eval("A", Vector3(), "/a"));
        const Vector3 b = vector3(eval("B", Vector3(1,1,1), "/b"));
        return a.lerp(b, double(eval("Alpha", 0.5, "/alpha")));
    }
    if (name == "MakeFloatFromLinearColor" || name == "MakeFloatFromLinearColor@1.0") {
        const Color value = color(eval("LinearColor", Color(1, 1, 1, 1), "/linearcolor"));
        const String channel = enum_name(argument("Channel", "R"));
        if (channel == "G") return value.g;
        if (channel == "B") return value.b;
        if (channel == "A") return value.a;
        return value.r;
    }
    if (name == "MakeCustomIntFromBool") {
        const bool select = bool(eval("Bool", false, "/bool"));
        const int64_t yes = eval("TrueINT", 1, "/trueint");
        const int64_t no = eval("FalseINT", 0, "/falseint");
        return select ? yes : no;
    }
    if (name == "SelectFloatFromArray") {
        const Array values = nbstate::floats(argument("FloatSelectionArray"));
        if (values.is_empty())
            return 0.;
        const String mode = enum_name(argument("ArraySamplingMode", "Random"));
        int index;
        if (mode == "Random")
            index = int(evaluate_depth(nbstate::index_call(arguments, values.size()), context, path, depth + 1));
        else if (mode == "SelectByIndex" || mode == "Index")
            index = int(eval("Index", 0, "/index"));
        else
            return Variant();
        return double(values[std::clamp(index, 0, int(values.size())-1)]);
    }
    if (name == "SelectLinearColorFromArray") {
        Variant raw_arr = argument("ColorSelectionArray");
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
            return Color(1, 1, 1, 1);
        auto get_col = [&](int idx) -> Color {
            idx = std::clamp(idx, 0, n - 1);
            Variant item = color_data[idx];
            if (item.get_type() == Variant::DICTIONARY) {
                Dictionary cd = item;
                return Color(double(cd.get("r", cd.get("R", 1.0))),
                             double(cd.get("g", cd.get("G", 1.0))),
                             double(cd.get("b", cd.get("B", 1.0))),
                             double(cd.get("a", cd.get("A", 1.0))));
            }
            return color(item, Color(1, 1, 1, 1));
        };
        if (n == 1)
            return get_col(0);
        String sampling_mode = enum_name(argument("ArraySamplingMode", "Interpolate"));
        if (sampling_mode == "SelectByIndex" || sampling_mode == "Index")
            return get_col(int(eval("Index", 0, "/index")));
        bool norm_interp = bool(argument("NormalizedInterpolation", true));
        double interp = double(eval("Interpolation", 0.0, "/interpolation"));
        double t = norm_interp ? std::clamp(interp, 0.0, 1.0) * double(n)
                               : std::clamp(interp, 0.0, double(n - 1));
        int i0 = std::clamp(int(std::floor(t)), 0, n - 2);
        double frac = std::clamp(t - double(i0), 0.0, 1.0);
        Color c0 = get_col(i0), c1 = get_col(i0 + 1);
        return Color(c0.r + (c1.r - c0.r) * frac, c0.g + (c1.g - c0.g) * frac,
                     c0.b + (c1.b - c0.b) * frac, c0.a + (c1.a - c0.a) * frac);
    }
    if (name == "VectorFromFloat")
        return Vector3(1, 1, 1) * double(eval("Value", 1., "/value"));
    if (name == "Vector2DFromFloat")
        return Vector2(1, 1) * double(eval("Value", 1., "/value"));
    if (name == "ModuloFloat") {
        double a = eval("A", 0., "/a"), b = eval("B", 1., "/b");
        return std::abs(b) > 1e-8 ? std::fmod(a, b) : 0.;
    }
    if (name == "Add_Float" || name == "Multiply_Float") {
        double fallback = name == "Add_Float" ? 0. : 1., a = eval("A", fallback, "/a"),
               b = eval("B", fallback, "/b");
        return name == "Add_Float" ? a + b : a * b;
    }
    if (name == "Multiply_Vector" || name == "Add_Vector") {
        Vector3 fallback = name == "Multiply_Vector" ? Vector3(1, 1, 1) : Vector3(),
                a = vector3(eval("A", fallback, "/a"), fallback),
                b = vector3(eval("B", fallback, "/b"), fallback);
        return name == "Multiply_Vector" ? a * b : a + b;
    }
    if (name == "Multiply_VectorByFloat") {
        Vector3 a = vector3(eval("Vector", Vector3(1, 1, 1), "/vector"), Vector3(1, 1, 1));
        double b = eval("Float", 1., "/float");
        return a * b;
    }
    if (name == "AddVectorToPosition") {
        Vector3 a = vector3(eval("Vector", Vector3(), "/vector")),
                b = vector3(eval("Position", Vector3(), "/position"));
        return a + b;
    }
    if (name == "TransformVector") {
        Vector3 v = vector3(eval("Vector", Vector3(), "/vector"));
        return transform_between(v, enum_name(argument("SourceSpace", "Local")),
                                 enum_name(argument("DestinationSpace", "Simulation")), context,
                                 bool(argument("ApplyScale", false)),
                                 bool(argument("TransformVectorasPosition", false)));
    }
    if (name == "MakeVector" || name == "MakeVector2D") {
        double x = eval("X", 0., "/x"), y = eval("Y", 0., "/y");
        if (name == "MakeVector2D")
            return Vector2(x, y);
        return Vector3(x, y, eval("Z", 0., "/z"));
    }
    if (name == "MakeFloatFromVector") {
        const Vector3 value = vector3(eval("Vector", Vector3(), "/vec"));
        const String channel = enum_name(argument("Channel", "X"));
        return channel == "Z" ? value.z : channel == "Y" ? value.y : value.x;
    }
    if (name == "MakeFloatFromVector2d") {
        Vector2 v = vector2(eval("Vector2D", Vector2(), "/vector"), Vector2());
        return enum_name(argument("Channel", "X")) == "Y" ? v.y : v.x;
    }
    if (name == "DistanceBetweenPositions") {
        const bool ab = argument("A").get_type() != Variant::NIL || argument("B").get_type() != Variant::NIL;
        const Vector3 a = vector3(eval(ab ? "A" : "Position1", Vector3(), ab ? "/a" : "/p1"));
        const Vector3 b = vector3(eval(ab ? "B" : "Position2", Vector3(), ab ? "/b" : "/p2"));
        return double(a.distance_to(b));
    }
    if (name == "MakeVectorFromLinearColorRGB") {
        Color c = color(eval("Color", Color(0, 0, 0, 1), "/color"));
        return Vector3(c.r, c.g, c.b);
    }
    if (name == "Round_Float")
        return std::round(double(eval("Float", 0., "/float")));
    if (name == "ClampFloat") {
        double v = eval("Float", 0., "/float"), lo = eval("Min", 0., "/min"), hi = eval("Max", 1., "/max");
        return std::clamp(v, lo, hi);
    }
    if (name == "MakeCustomFloatFromBool") {
        bool has_bool = argument("Bool", Variant()).get_type() != Variant::NIL;
        bool has_true = argument("TrueFloat", Variant()).get_type() != Variant::NIL;
        bool has_false = argument("FalseFloat", Variant()).get_type() != Variant::NIL;
        bool cond = eval(has_bool ? "Bool" : "Boolean", false, has_bool ? "/bool" : "/boolean");
        return cond ? double(eval(has_true ? "TrueFloat" : "TrueValue", 1., has_true ? "/truefloat" : "/truevalue"))
                    : double(eval(has_false ? "FalseFloat" : "FalseValue", 0., has_false ? "/falsefloat" : "/falsevalue"));
    }
    if (name == "LerpLinearColors") {
        bool has_start = argument("StartColor", Variant()).get_type() != Variant::NIL;
        bool has_end = argument("EndColor", Variant()).get_type() != Variant::NIL;
        bool has_factor = argument("LerpFactor", Variant()).get_type() != Variant::NIL;
        Color a = color(eval(has_start ? "StartColor" : "A", Color(1, 1, 1, 1), has_start ? "/startcolor" : "/a"));
        Color b = color(eval(has_end ? "EndColor" : "B", Color(1, 1, 1, 1), has_end ? "/endcolor" : "/b"));
        double alpha = eval(has_factor ? "LerpFactor" : "Alpha", 0.5, has_factor ? "/lerpfactor" : "/alpha");
        return a.lerp(b, alpha);
    }
    if (name == "HueShiftLinearColor" || name == "HueShiftLinearColor@1.0") {
        bool has_lc = argument("LinearColor", Variant()).get_type() != Variant::NIL;
        bool has_hue = argument("Hue", Variant()).get_type() != Variant::NIL;
        Color c = color(eval(has_lc ? "LinearColor" : "Color", Color(1, 1, 1, 1), has_lc ? "/linearcolor" : "/color"));
        double hue = double(eval(has_hue ? "Hue" : "HueShift", 0., has_hue ? "/hue" : "/hueshift"));
        double sat = double(eval("Saturation", 1., "/saturation"));
        double val = double(eval("Value", 1., "/value"));
        return NBNativeLinearColor::hue_shift(c, hue, sat, val);
    }
    if (name == "NormalizeDistanceRange") {
        Vector3 start_p = vector3(eval("StartPosition", Vector3(), "/startposition"));
        Vector3 end_p = vector3(eval("EndPosition", context.get("Particles.Position", Vector3()), "/endposition"));
        double dist = std::max(double(eval("Distance", 100.0, "/distance")), 0.0001);
        double t = std::clamp((end_p - start_p).length() / dist, 0.0, 1.0);
        return bool(eval("InvertNormalizedRange", false, "/invertnormalizedrange")) ? (1.0 - t) : t;
    }
    // UE 5.8 names the vector pin InputPosition. Older graphs use Vector.
    if (name == "ConvertVectorToPosition" && argument("InputPosition").get_type() != Variant::NIL)
        return vector3(eval("InputPosition", Vector3(), "/inputposition"));
    if (name == "ConvertVectorToPosition")
        return vector3(eval("Vector", Vector3(), "/vector"));
    if (name == "ConvertPositionToVector" && argument("InputPosition").get_type() != Variant::NIL)
        return vector3(eval("InputPosition", Vector3(), "/input_position"));
    if (name == "ConvertPositionToVector")
        return vector3(eval("Position", Vector3(), "/position"));
    if (name == "Sine" || name == "Cosine") {
        String pin = argument("NormalizedAngle").get_type() != Variant::NIL ? "NormalizedAngle" :
                     argument("Input").get_type() != Variant::NIL ? String("Input") : name + "Input";
        double x = eval(pin, 0.0, "/" + pin.to_lower());
        double period = eval("Period", 1.0, "/period");
        double scale = eval("Scale", 1.0, "/scale");
        double bias = eval("Bias", 0.0, "/bias");
        double phase = std::abs(period) > 1e-6 ? x * (6.283185307179586 / period) : 0.0;
        return (name == "Sine" ? std::sin(phase) : std::cos(phase)) * scale + bias;
    }
    if (name == "Multiply_Vector2D") {
        Vector2 a = vector2(eval("A", Vector2(1, 1), "/a"), Vector2(1, 1));
        Vector2 b = vector2(eval("B", Vector2(1, 1), "/b"), Vector2(1, 1));
        return Vector2(a.x * b.x, a.y * b.y);
    }
    if (name == "MakeIntFromFloat") {
        double v = double(eval("Float", 0.0, "/float"));
        String mode = enum_name(argument("ConversionMode", "Truncate"));
        if (mode == "Floor") return int64_t(std::floor(v));
        if (mode == "Ceil") return int64_t(std::ceil(v));
        if (mode == "Round") return int64_t(std::round(v));
        return int64_t(std::trunc(v));
    }
    if (name == "MakeFloatFromInt") {
        bool has_int = argument("Int", Variant()).get_type() != Variant::NIL;
        return double(eval(has_int ? "Int" : "Integer", 0, has_int ? "/int" : "/integer"));
    }
    if (name == "Boolean_OrOperation")
        return bool(eval("A", false, "/a")) || bool(eval("B", false, "/b"));
    if (name == "Boolean_AndOperation")
        return bool(eval("A", false, "/a")) && bool(eval("B", false, "/b"));
    if (name == "Boolean_XorOperation")
        return bool(eval("A", false, "/a")) != bool(eval("B", false, "/b"));
    if (name == "Boolean_NotOperation") {
        if (argument("Bool").get_type() != Variant::NIL)
            return !bool(eval("Bool", false, "/bool"));
        bool has_a = argument("A", Variant()).get_type() != Variant::NIL;
        return !bool(eval(has_a ? "A" : "Boolean", false, has_a ? "/a" : "/boolean"));
    }
    if (name == "v2/SetBoolByFloatComparison" || name == "SetBoolByFloatComparison") {
        bool has_ia = argument("InputA", Variant()).get_type() != Variant::NIL;
        bool has_ib = argument("InputB", Variant()).get_type() != Variant::NIL;
        double a = double(eval(has_ia ? "InputA" : "A", 0.0, "/a"));
        double b = double(eval(has_ib ? "InputB" : "B", 0.0, "/b"));
        Variant cmp_arg = argument("ComparisonType", Variant());
        if (cmp_arg.get_type() == Variant::NIL)
            cmp_arg = argument("Comparison", "GreaterThan");
        String cmp = enum_name(cmp_arg).to_lower();
        if (cmp.contains("greater") && cmp.contains("equal")) return a >= b;
        if (cmp.contains("less") && cmp.contains("equal")) return a <= b;
        if (cmp.contains("less")) return a < b;
        if (cmp.contains("not") && cmp.contains("equal")) return a != b;
        if (cmp.contains("equal")) return a == b;
        return a > b;
    }
    if (name == "MakeQuatFromAxisAngle") {
        Vector3 ax = vector3(eval("Axis", Vector3(0, 0, 1), "/axis"));
        bool has_ang = argument("Angle", Variant()).get_type() != Variant::NIL;
        double deg = double(eval(has_ang ? "Angle" : "AngleDegrees", 0.0, "/angle"));
        Vector3 n = ax.length_squared() > 1e-10 ? ax.normalized() : Vector3(0, 0, 1);
        double hr = Math::deg_to_rad(deg) * 0.5;
        return Quaternion(n.x * std::sin(hr), n.y * std::sin(hr), n.z * std::sin(hr), std::cos(hr));
    }
    if (name == "RandomRangeLinearColor") {
        Dictionary cache = context.get("cache", Dictionary());
        bool cached = enum_name(argument("EvaluationType", "")) == "SpawnOnly";
        if (cached && cache.has(path) && !context.has("source_rng"))
            return cache[path];
        bool has_min = argument("Minimum", Variant()).get_type() != Variant::NIL;
        bool has_max = argument("Maximum", Variant()).get_type() != Variant::NIL;
        Color lo = color(eval(has_min ? "Minimum" : "Min", Color(0, 0, 0, 1), "/min"));
        Color hi = color(eval(has_max ? "Maximum" : "Max", Color(1, 1, 1, 1), "/max"));
        String channel_mode = enum_name(argument("ColorChannelMode", "Independent"));
        Object *obj = context.get("rng", Variant());
        RandomNumberGenerator *rng = Object::cast_to<RandomNumberGenerator>(obj);
        Color result;
        if (!rng) {
            result = lo.lerp(hi, 0.5f);
        } else if (channel_mode == "LinkAll") {
            float t = rng->randf();
            result = Color(Math::lerp(lo.r, hi.r, t), Math::lerp(lo.g, hi.g, t),
                           Math::lerp(lo.b, hi.b, t), Math::lerp(lo.a, hi.a, t));
        } else if (channel_mode == "LinkRGB/LinkA" || channel_mode == "LinkRGB") {
            float t_rgb = rng->randf();
            float t_a = rng->randf();
            result = Color(Math::lerp(lo.r, hi.r, t_rgb), Math::lerp(lo.g, hi.g, t_rgb),
                           Math::lerp(lo.b, hi.b, t_rgb), Math::lerp(lo.a, hi.a, t_a));
        } else {
            result = Color(rng->randf_range(lo.r, hi.r), rng->randf_range(lo.g, hi.g),
                           rng->randf_range(lo.b, hi.b), rng->randf_range(lo.a, hi.a));
        }
        if (cached)
            cache[path] = result;
        return result;
    }
    if (name == "SimulationPosition") {
        return vector3(context.get("Engine.Emitter.SimulationPosition", Vector3()));
    }
    if (name == "CrossProduct") {
        bool has_va = argument("VectorA", Variant()).get_type() != Variant::NIL;
        bool has_vb = argument("VectorB", Variant()).get_type() != Variant::NIL;
        Vector3 a = vector3(eval(has_va ? "VectorA" : "A", Vector3(1, 0, 0), "/a"));
        Vector3 b = vector3(eval(has_vb ? "VectorB" : "B", Vector3(0, 0, 1), "/b"));
        if (bool(eval("NormalizeIncomingVectors", false, "/norm_in"))) {
            if (a.length_squared() > 1e-10) a = a.normalized();
            if (b.length_squared() > 1e-10) b = b.normalized();
        }
        Vector3 c = a.cross(b);
        if (bool(eval("NormalizeOutput", false, "/norm_out")) && c.length_squared() > 1e-10)
            c = c.normalized();
        return c;
    }
    return Variant();
}
} // namespace godot
