#include "gpu_program.h"
#include "effect_compiler.h"
#include "particle_forces.h"
#include <charconv>
#include <cmath>

namespace godot::nbgpu {
using nbcompiler::reference;
String Builder::intrinsic(const String &target, std::initializer_list<String> bounds, const String &type, int module_draw) {
    auto it = bounds.begin();
    String minimum = *it++, maximum = *it;
    if (!source_rng.is_empty())
        return native_range(cat({operation->get("stable_id"), "/$", target}), {minimum, maximum}, type);
    if (module_draw) {
        bool override_mode = flag("OverrideRandomness", false), fixed = flag("FixedRandomSeed", false);
        String selected = override_mode ? mode("RandomnessMode", "SimulationDefaults") : String("SimulationDefaults");
        if ((override_mode || fixed) && (emitter_deterministic ||
            nbcompiler::named(selected, {"Deterministic", "Determinisitic", "NewEnumerator1"}))) {
            String seed = override_mode && flag("OverrideSeed", false) ? input("RandomSeed", 0, "int") : integer(emitter_seed);
            seed = cat({"uint(", seed, ")"});
            String random = cat({type == "vec4" ? "nb_ue_rand4(" : "nb_ue_rand3(",
                fixed ? seed : String("uint(p.id)"), ",", fixed ? String("0u") : int_parameter("Engine.System.TickCount"),
                ",", fixed ? String("0u") : seed, ",", integer(module_draw), "u)", type == "float" ? ".x" : ""});
            return cat({"(", minimum, "+(", maximum, "-", minimum, ")*", random, ")"});
        }
    }
    if (type == "float")
        return cat({"nb_range(p,", minimum, ",", maximum, ")"});
    String name = "nb_range_" + integer(helpers.size()),
           body = cat({type, " lo=", minimum, "; ", type, " hi=", maximum, "; ", type, " value;"});
    for (int i = 0; i < type.right(1).to_int(); ++i) {
        String c = String("xyzw").substr(i, 1);
        body += cat({"value.", c, "=nb_range(p,lo.", c, ",hi.", c, ");"});
    }
    helpers.append(cat(
        {type, " ", name, "(inout Particle p,float dt,float time,bool spawning){", body, "return value;}"}));
    return name + "(p,dt,time,spawning)";
}
String Builder::int_parameter(const String &name) {
    int slot = -1;
    for (int i = 0; i < parameters.size(); ++i)
        if (nbcompiler::equal(Dictionary(parameters[i])["name"], name))
            slot = i;
    if (slot < 0) {
        slot = parameters.size();
        Dictionary parameter;
        parameter["name"] = name;
        parameter["type"] = "int";
        parameters.append(parameter);
    }
    return cat({"floatBitsToUint(params.data[", integer(8 + slot), "].x)"});
}
String Builder::native_range(const String &path, std::initializer_list<String> bounds, const String &type,
                             bool as_integer) {
    auto it = bounds.begin();
    String minimum = cat({"(", *it++, ")"}), maximum = cat({"(", *it, ")"});
    Dictionary bindings = Dictionary(source_rng.get("stages", Dictionary())).get(stage_name, Dictionary());
    if (!bindings.has(path)) {
        errors.append(cat({"GPU native RNG input has no compiled binding: ", path}));
        return cat({type, "(0.0)"});
    }
    Dictionary call = bindings[path];
    int components = call["components"];
    String random;
    if (nbcompiler::equal(call.get("random_mode", "seeded"), String("unseeded"))) {
        String counter = integer(uint32_t(-1 - int64_t(call["unseeded_call_index"]))) + "u";
        if (stage_name == "ParticleUpdate")
            counter = cat({"(", counter, "-(p.spawned_this_dispatch?",
                           integer(source_rng["gpu_spawn_unseeded_calls"]), "u:0u))"});
        random = cat({"nb_ue_rand4(gl_GlobalInvocationID.x,", int_parameter("_NB.GPU.DispatchCounter"),
                      ",gl_GlobalInvocationID.x,", counter, ")"});
        if (nbcompiler::equal(call.get("primitive", "rand"), String("rand_float")) && components > 1) {
            Array pieces;
            for (int i = 0; i < components; ++i)
                pieces.append(
                    cat({"nb_ue_rand4(gl_GlobalInvocationID.x,", int_parameter("_NB.GPU.DispatchCounter"),
                         ",gl_GlobalInvocationID.x,(", counter, "-", integer(i), "u)).x"}));
            random = cat({"vec", integer(components), "(", joined(pieces, ","), ")"});
        }
    } else {
        String seed3 =
            call.has("verified_seed3_constant") ? integer(uint32_t(int64_t(call["verified_seed3_constant"]))) + "u"
                                               : int_parameter("Emitter.RandomSeed");
        if (bool(call.get("verified_instance_seed", false)))
            seed3 = int_parameter("Engine.Emitter.InstanceSeed");
        String seed1 = call.has("verified_seed1_constant")
                           ? integer(uint32_t(int64_t(call["verified_seed1_constant"]))) + "u"
                           : String("uint(p.id)");
        if (bool(call.get("verified_seed1_emitter", false)))
            seed1 = int_parameter("Emitter.RandomSeed");
        Variant id = call.get("call_id", Variant());
        int64_t seed2 = call.get("verified_seed2_constant", id.get_type() == Variant::NIL ? Variant(0) : id);
        String second = integer(uint32_t(seed2)) + "u";
        if (bool(call.get("verified_seed2_emitter", false)))
            second = int_parameter("Emitter.RandomSeed");
        if (bool(call.get("verified_tick_seed", false)))
            second = int_parameter("Engine.System.TickCount");
        random = cat({components == 4 ? "nb_ue_rand4" : "nb_ue_rand3", "(", seed1, ",", second, ",", seed3,
                      ",", integer(call["counter"]), "u)"});
    }
    random += type == "float" || type == "int" ? ".x" : type == "vec2" ? ".xy" : type == "vec3" ? ".xyz" : "";
    if (type == "int")
        return cat({"(", minimum, "+int(float(", maximum, "-", minimum, "+1)*", random, "))"});
    if (as_integer)
        return cat({"(", minimum, "+float(int((", maximum, "-", minimum, "+1.0)*", random, ")))"});
    // DXIL contracts the random range even when a downstream normalization
    // requires precise intermediates. Preserve that rounding explicitly.
    return cat({"fma(", type, "(", maximum, "-", minimum, "),", type, "(", random, "),",
                type, "(", minimum, "))"});
}
// Differentiate the compact cubic weight and the corner gradient together.
// The antisymmetric part of the resulting Jacobian gives the curl.
static const char *evaluated_curl_shader = R"GLSL(
vec3 nb_curl_corner(vec3 point, vec3 corner) {
    vec3 d = point - corner;
    float w = max(0.0, 1.0 - 2.0 * dot(d, d));
    uvec3 cell = uvec3(ivec3(floor(corner * 6.0 + 0.5)));
    uvec3 h = cell * 1664525u + 1013904223u;
    for (int i = 0; i < 2; ++i) {
        h.x += h.y * h.z;
        h.y += h.z * h.x;
        h.z += h.x * h.y;
    }
    mat3 deriv;
    for (int axis = 0; axis < 3; ++axis) {
        vec3 g = vec3((uvec3(h[axis]) >> uvec3(31,30,29)) & 1u) * 2.0 - 1.0;
        deriv[axis] = (g * w - d * (12.0 * dot(g, d))) * ((1024.0 / 375.0) * w * w);
    }
    return vec3(deriv[1].z - deriv[2].y, deriv[2].x - deriv[0].z, deriv[0].y - deriv[1].x);
}
vec3 nb_evaluated_curl(vec3 point) {
    vec3 cell = floor(point + dot(point, vec3(1.0/3.0)));
    vec3 base = cell - dot(cell, vec3(1.0/6.0));
    vec3 f = point - base;
    vec3 ge = step(f.yzx, f), rev = 1.0 - ge.zxy;
    vec3 curl = nb_curl_corner(point, base)
        + nb_curl_corner(point, base + (min(ge, rev) - 1.0/6.0))
        + nb_curl_corner(point, base + (max(ge, rev) - 1.0/3.0))
        + nb_curl_corner(point, base + 0.5);
    return curl / max(1.0, length(curl));
}
)GLSL";
String Builder::curl() {
    Array fields = contracts["curl_fields"];
    const bool evaluated = mode("NoiseQuality/Cost", "") == "Evaluated";
    int quality = NBNativeCurlNoise::quality(operation);
    if (quality < 0)
        quality = std::max(0, int(fields.size()) - 1);
    if (!NBNativeCurlNoise::valid_seed(operation->call("get_input", "RandomSeed", 11)))
        return unsupported("Curl Noise requires a constant signed32 RandomSeed.");
    String name = "nb_curl_field_" + integer(quality);
    bool exists = false;
    for (int i = 0; i < vector_fields.size(); ++i)
        if (nbcompiler::equal(Dictionary(vector_fields[i])["name"], name))
            exists = true;
    if (evaluated) {
        if (!helpers.has(String(evaluated_curl_shader)))
            helpers.append(String(evaluated_curl_shader));
    } else if (!exists) {
        if (!helpers.has(contracts["vector_sample"]))
            helpers.append(contracts["vector_sample"]);
        int binding = 3 + vector_fields.size();
        Dictionary field;
        field["name"] = name;
        field["binding"] = binding;
        field["resource"] = fields[quality];
        field["tiling"] = Vector3i(1, 1, 1);
        vector_fields.append(field);
        helpers.append(cat({"layout(set=0,binding=", integer(binding), ") uniform sampler3D ", name, ";"}));
    }
    String phase =
        source_rng.is_empty()
            ? literal(NBNativeCurlNoise::ordinary_phase(operation, emitter_seed), "float")
            : native_range(cat({operation->get("stable_id"), "/$CurlOffset"}), {"0.0", "4096.0"}, "float");
    String direction = input("RandomizationVector", Array::make(.65, .125, .37), "vec3");
    String code =
        cat({"vec3 curl_position=", input("SamplePosition", reference("Particles.Position"), "vec3"),
             ";\n"});
    if (nbcompiler::equal(operation->get("module_name"), String("V2/CurlNoiseForce@1.2"))) {
        code += cat({"curl_position=nb_transform_between(curl_position,2,", space("CoordinateSpace", "World"),
                     ",false,true,p,spawning);\n"});
        code += "if(params.data[7].x>0.5) "
                "curl_position=nb_transform_between(curl_position,1,2,true,true,p,spawning);\n";
    }
    if (flag("ScaleCurlLookupByEngineOwnerScale", true))
        code += "curl_position/=nb_owner_scale(p,spawning);\n";
    // UE's HLSL translator writes float constants with %g (six significant
    // digits), then divides the frequency by 1000 in the curl module. Keep
    // live parameter reads and independently authored programs unrounded.
    String frequency = input("NoiseFrequency", 10.0) + "*0.001";
    const Variant authored = operation->call("get_input", "NoiseFrequency", 10.0);
    if (!source_rng.is_empty() && nbcompiler::number(authored) && std::isfinite(float(authored))) {
        char digits[32];
        const auto formatted = std::to_chars(digits, digits + sizeof(digits), float(authored),
                                             std::chars_format::general, 6);
        if (formatted.ec != std::errc())
            return unsupported("Unable to translate the GPU curl frequency.");
        String value = String::utf8(digits, formatted.ptr - digits);
        if (!value.contains(".") && !value.contains("e"))
            value += ".0";
        frequency = value + "/1000.0";
    }
    // Match the DXIL contraction at the offset and the field bounds. At large
    // tiled coordinates one lost mantissa bit can cross a filter weight step.
    code += cat({"vec3 curl_origin=fma(", direction, ",vec3(", phase, "),curl_position);",
                 "precise float curl_frequency=", frequency, ";\n"});
    if (flag("PanNoise", false))
        code += cat({"curl_origin=curl_origin*curl_frequency-", input("PanNoiseField", Array::make(.2, .5, .9), "vec3"), "*",
                     expression(reference("Emitter.Age"), "float", "curl_age"), ";curl_frequency=1.0;\n"});
    curl_pending = flag("WritetoIntrinsicParameters", true);
    String sample;
    if (evaluated) {
        const Vector3 offset = NBNativeCurlNoise::simplex_offset(operation);
        sample = cat({"nb_evaluated_curl(curl_origin*curl_frequency+",
                      literal(Array::make(offset.x, offset.y, offset.z), "vec3"), ")"});
    } else {
        const Ref<Resource> field = fields[quality];
        sample = cat({"nb_sample_vector_field(", name, ",curl_origin,curl_frequency*125.0,",
                      literal(Array(field->get("bounds_min")), "vec3"), ",",
                      literal(Array(field->get("bounds_max")), "vec3"), ")"});
    }
    code += cat({curl_pending ? "" : "vec3 ", "nb_curl_sample=", sample, ";", curl_pending ? "" : "float ",
                "nb_curl_strength=", input("NoiseStrength", 10.0), ";vec3 nb_curl_force=nb_curl_sample*nb_curl_strength;"});
    String output = module_outputs.get("Output.CurlNoiseForce.CurlNoiseForce", "");
    if (!output.is_empty())
        code += output + "=nb_curl_force;";
    if (curl_pending)
        code += "nb_other_force=p.force;p.force+=nb_curl_force;";
    return code;
}
} // namespace godot::nbgpu
