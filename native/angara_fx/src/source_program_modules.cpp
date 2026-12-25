#include "source_program.h"
#include "authored_operation.h"
#include "effect_compiler.h"
#include "value_evaluator.h"

namespace godot::nbsource {
using nbcompiler::Compiler;
using nbcompiler::equal;
using nbcompiler::named;

String source_alias(const Ref<Resource> &operation) {
    const String alias = operation->get("alias_name");
    if (!alias.is_empty())
        return alias;
    // A lowered module executes the canonical implementation, but its emitted
    // fields and call scopes still belong to the original Niagara function.
    const String module = operation->get("module_name");
    const Variant metadata = operation->get_meta("niagara_custom_module_lowering", Dictionary());
    if (metadata.get_type() == Variant::DICTIONARY) {
        const Dictionary receipt = metadata;
        const Variant source = receipt.get("source_call", Variant());
        if (equal(receipt.get("canonical_module", Variant()), module) && source.get_type() == Variant::DICTIONARY) {
            const Dictionary call = source;
            const Variant name = call.get("function_name", Variant());
            if (name.get_type() == Variant::STRING && String(name).is_valid_identifier() &&
                equal(call.get("enabled", true), true))
                return name;
        }
    }
    return module.get_slice("@", 0).get_file();
}

// Niagara appends digits to repeated function aliases. Match the complete
// owner and pin, allowing the generated suffix only. The caller still
// requires a single site in the enclosing expression's signed data flow.
static bool instance_pin(const String &target, const String &owner, const String &pin) {
    if (!target.begins_with(owner) || !target.ends_with(pin))
        return false;
    const int end = target.length() - pin.length();
    if (end < owner.length())
        return false;
    for (int i = owner.length(); i < end; ++i)
        if (target[i] < '0' || target[i] > '9')
            return false;
    return true;
}

// Legacy RandomVectorInCone uses independent radius, distribution and polar
// angle samples. The three results all reach the same final velocity. Locate
// them inside a single helper invocation by the signed intermediate uses.
static bool bind_legacy_cone(const Array &calls, Array used, Dictionary bindings,
                             const String &id, const String &alias) {
    int sites[] = {-1, -1, -1};
    String helper;
    for (int i = 0; i < calls.size(); ++i) {
        const Dictionary call = calls[i];
        const Array stack = call.get("call_stack", Array());
        if (stack.size() != 4 || !equal(stack[0], String("SimulateMapSpawn")) ||
            !equal(stack[1], alias + String("_Emitter_Func")) ||
            !String(stack[2]).begins_with("RandomVectorInCone_") ||
            !String(stack[3]).begins_with("RandomRangeFloat_"))
            continue;
        const Array targets = call.get("semantic_targets", Array());
        if (used.has(i) || int64_t(call.get("components", 0)) != 1 ||
            !equal(call.get("primitive", ""), String("rand_float")) ||
            Array(call.get("legacy_helper_shapes", Array())).size() != 2 ||
            !targets.has("Local." + alias + ".ConeVector") ||
            !targets.has("Local." + alias + ".DotBetweenConeVectorAndAxis") ||
            !targets.has("Particles.Velocity"))
            return false;
        if (!helper.is_empty() && !equal(stack[2], helper))
            return false;
        helper = stack[2];
        bool radius = false, theta = false, direction = false, rotated = false;
        const Array uses = call.get("parameter_uses", Array());
        for (int u = 0; u < uses.size(); ++u) {
            const Dictionary use = uses[u];
            const String function = use.get("function", ""), pin = use.get("parameter", "");
            if (function.begins_with("PolarToCartesianCoordinates_")) {
                radius |= pin == "In_Radius";
                theta |= pin == "In_Theta";
            }
            direction |= function.begins_with("DirectionAndLengthSafe_") && pin == "In_V";
            rotated |= function.begins_with("MultiplyVectorWithQuaternion_") && pin == "In_VECTOR_VAR";
        }
        const int role = radius ? 0 : theta ? 2 : 1;
        if (!direction || !rotated || (radius && theta) || sites[role] >= 0)
            return false;
        sites[role] = i;
    }
    if (sites[0] < 0 || sites[1] != sites[0] + 1 || sites[2] != sites[1] + 1)
        return false;
    const char *keys[] = {"/$ConeRadius", "/$ConeDistribution", "/$ConeTheta"};
    for (int i = 0; i < 3; ++i) {
        used.append(sites[i]);
        bindings[id + String(keys[i])] = calls[sites[i]];
    }
    return true;
}

// Older imports attested the helper body and its unused circle output on the
// sphere call only. Keep the circle's ordinal: UE still advances the counter.
static bool restore_circle_marks(Array &calls, const Array &diagnostics) {
    if (diagnostics.is_empty()) return false;
    int matched = 0;
    for (int i = 1; i < calls.size(); ++i) {
        Dictionary circle = calls[i], sphere = calls[i - 1];
        if (!bool(sphere.get("unit_sphere_draw", false)) ||
            int64_t(sphere.get("components", 0)) != 2 ||
            !equal(sphere.get("random_mode", ""), String("unseeded")) ||
            !equal(circle.get("random_mode", ""), String("unseeded")) ||
            !equal(circle.get("primitive", ""), String("rand_float")) ||
            int64_t(circle.get("components", 0)) != 1 ||
            int64_t(circle.get("unseeded_draw_count", 0)) != 1 ||
            int64_t(sphere.get("unseeded_call_index", -2)) + 1 != int64_t(circle.get("unseeded_call_index", -1)) ||
            !Array(circle.get("semantic_targets", Array())).is_empty() ||
            !Array(circle.get("parameter_uses", Array())).is_empty()) continue;
        Array a = sphere.get("call_stack", Array()), b = circle.get("call_stack", Array());
        if (a.size() != 4 || b.size() != 4 || a[0] != b[0] || a[1] != b[1] || a[2] != b[2] ||
            !String(a[2]).begins_with("CalculateRandomUnitVector_") ||
            !String(a[3]).begins_with("CalculateRandomRange_") ||
            !String(b[3]).begins_with("CalculateRandomRangeFloat_")) continue;
        if (matched >= diagnostics.size()) return false;
        Dictionary diag = diagnostics[matched++];
        if (int64_t(diag.get("line", -1)) != int64_t(circle.get("line", -2)) ||
            !equal(diag.get("message", ""), String("RNG call has no traceable parameter-map destination."))) return false;
        circle["unused_circle_draw"] = true;
    }
    return matched == diagnostics.size();
}

// Earlier exports attested the legacy sphere and its caller only on the
// discarded circle. Require adjacent draws from that same verified invocation.
static bool legacy_sphere_pair(const Array &calls, int index) {
    if (index + 1 >= calls.size())
        return false;
    const Dictionary sphere = calls[index], circle = calls[index + 1];
    const Array a = sphere.get("call_stack", Array()), b = circle.get("call_stack", Array());
    const Array ranges = sphere.get("legacy_helper_shapes", Array()), other = circle.get("legacy_helper_shapes", Array());
    return bool(circle.get("unused_circle_draw", false)) &&
           int64_t(sphere.get("components", 0)) == 2 && int64_t(circle.get("components", 0)) == 1 &&
           equal(sphere.get("primitive", ""), String("rand_float")) &&
           equal(circle.get("primitive", ""), String("rand_float")) &&
           equal(sphere.get("random_mode", ""), String("seeded")) &&
           equal(circle.get("random_mode", ""), String("seeded")) &&
           int64_t(sphere.get("counter", -2)) + 1 == int64_t(circle.get("counter", -1)) &&
           Array(circle.get("semantic_targets", Array())).is_empty() &&
           Array(circle.get("parameter_uses", Array())).is_empty() &&
           ranges.size() == 2 && other.size() == 2 && ranges[1] == other[1] &&
           a.size() == 4 && b.size() == 4 && a[0] == b[0] && a[1] == b[1] && a[2] == b[2] &&
           String(a[1]).begins_with("RandomVector_") && String(a[2]).begins_with("RandomUnitVector_") &&
           String(a[3]).begins_with("RandomRangeFloat_") && String(b[3]).begins_with("RandomRangeFloat_");
}

Dictionary module_programs(const Dictionary &plan, const Dictionary &packet, Dictionary result) {
    Array errors = result["errors"];
    Dictionary error_conditions = result.get("error_conditions", Dictionary());
    auto emit_error = [&](const String &msg, const String &cond) {
        errors.append(msg);
        if (!cond.is_empty())
            error_conditions[msg] = cond;
    };
    Dictionary source_stages = plan["stages"], result_stages = result["stages"],
               result_math = result["cpu_math"], result_curves = result["curves"];
    Ref<Resource> emitter = plan["source"];
    String backend = plan["backend"];
    for (const char *stage_key : {"ParticleSpawn", "ParticleUpdate"}) {
        String stage_name = stage_key;
        Dictionary c = packet.get(stage_name, Dictionary());
        Array calls = Array(c.get("calls", Array())).duplicate(true), used;
        const Array diagnostics = c.get("diagnostics", Array());
        if (((!bool(c.get("complete", false)) || !diagnostics.is_empty()) &&
             !(backend == "gpu_compute" && restore_circle_marks(calls, diagnostics))) ||
            String(c.get("hlsl_sha256", "")).length() != 64) {
            emit_error("Incomplete/unpaired compiled RNG stage: " + stage_name +
                           (diagnostics.is_empty() ? String() : String(" ") + diagnostics[0].stringify()),
                       "compiled_rng_stage_unpaired");
            continue;
        }
        Dictionary bindings, math_bindings;
        if (backend == "gpu_compute" && stage_name == "ParticleSpawn") {
            int64_t count = result["gpu_spawn_unseeded_calls"];
            for (int i = 0; i < calls.size(); ++i) {
                Dictionary call = calls[i];
                if (equal(call.get("random_mode", "seeded"), String("unseeded")))
                    count += int64_t(call.get("unseeded_draw_count", 1));
            }
            result["gpu_spawn_unseeded_calls"] = int64_t(c.get("unseeded_draw_count", count));
        }
        Array operations = source_stages.get(stage_name, Array());
        for (int i = 0; i < operations.size(); ++i) {
            Ref<Resource> op = operations[i];
            if (!bool(op->get("enabled")))
                continue;
            String module = op->get("module_name"), alias = source_alias(op), id = op->get("stable_id");
            if (backend == "gpu_compute" && stage_name == "ParticleSpawn" &&
                named(module, {"GridLocation", "V2/GridLocation"}) &&
                Compiler::input(op, "GridXCount", Variant()).get_type() != Variant::NIL &&
                equal(Compiler::input(op, "JitterInsideGridCells", Variant()), false)) {
                for (int k = 0; k < calls.size(); ++k) {
                    const Dictionary call = calls[k];
                    const Array stack = call.get("call_stack", Array());
                    if (bool(call.get("unused_grid_jitter_draw", false)) && stack.size() >= 2 &&
                        equal(stack[0], String("SimulateMapSpawn")) &&
                        equal(stack[1], alias.get_slice("@", 0) + "_Emitter_Func") &&
                        Array(call.get("semantic_targets", Array())).is_empty() &&
                        Array(call.get("parameter_uses", Array())).is_empty())
                        used.append(k);
                }
            }
            if (backend == "gpu_compute" && stage_name == "ParticleUpdate" &&
                named(module, {"Collision", "Collision@1.0", "Collision@1.1", "Collision@2.0"}) &&
                equal(Compiler::input(op, "RandomizeCollisionNormalVector", Variant()), false)) {
                for (int k = 0; k < calls.size(); ++k) {
                    const Dictionary call = calls[k];
                    const Array stack = call.get("call_stack", Array());
                    if (bool(call.get("unused_collision_normal_draw", false)) && stack.size() == 5 &&
                        equal(stack[1], alias.get_slice("@", 0) + "_Emitter_Func"))
                        used.append(k);
                }
            }
            if (stage_name == "ParticleSpawn" && nbauthored::custom(module) && nbauthored::polar_shape(op)) {
                // Both authored selections evaluate their candidate, even in the fixed radius/turns modes.
                Array indices;
                for (int k = 0; k < calls.size(); ++k) {
                    const Dictionary call = calls[k];
                    const Array stack = call.get("call_stack", Array());
                    if (!used.has(k) && stack.size() == 3 && equal(stack[1], alias + "_Emitter_Func") &&
                        String(stack[2]).begins_with("CalculateRandomRangeFloat_") &&
                        int64_t(call.get("components", 0)) == 1 && equal(call.get("primitive", ""), String("rand_float")))
                        indices.append(k);
                }
                if (indices.size() == 2) {
                    bindings[id + "/$Radius"] = calls[int64_t(indices[0])];
                    bindings[id + "/$Turns"] = calls[int64_t(indices[1])];
                    used.append_array(indices);
                }
            }
            // The scratch module's distance is internal, with no exposed pin.
            // Only bind a draw proven to feed the spline DI's U argument.
            if (nbauthored::is_spline_module(module)) {
                for (int k = 0; k < calls.size(); ++k) {
                    Dictionary call = calls[k];
                    if (used.has(k) || int64_t(call.get("components", 0)) != 1)
                        continue;
                    Array uses = call.get("parameter_uses", Array());
                    for (int u = 0; u < uses.size(); ++u) {
                        Dictionary site = uses[u];
                        if (!String(site.get("function", "")).begins_with("SampleSplinePositionByUnitDistanceWS_") ||
                            !equal(site.get("parameter", ""), String("U")))
                            continue;
                        if (bindings.has(id + "/$SplineU"))
                            errors.append("Ambiguous spline distance binding.");
                        bindings[id + "/$SplineU"] = call;
                        used.append(k);
                        break;
                    }
                }
            }
            if (alias == "ScaleColor" && module.begins_with("ScaleColor")) {
                // Lowered color modules can retain the original alias in HLSL.
                String owner;
                bool ambiguous = false;
                for (int ci = 0; ci < calls.size(); ++ci) {
                    Array targets = Dictionary(calls[ci]).get("semantic_targets", Array());
                    for (int ti = 0; ti < targets.size(); ++ti) {
                        String target = targets[ti];
                        if (!target.ends_with(".ScaleRGB")) continue;
                        String candidate = target.trim_suffix(".ScaleRGB");
                        if (!owner.is_empty() && owner != candidate) ambiguous = true;
                        owner = candidate;
                    }
                }
                if (!ambiguous && !owner.is_empty()) alias = owner;
            }
            Dictionary reader = Dictionary(plan.get("gpu_readers", Dictionary())).get(id, Dictionary());
            if (!reader.is_empty()) alias = reader["alias"];
            if (backend == "cpu" && c.has("vm_math")) {
                Dictionary math = c["vm_math"];
                if (!bool(math.get("complete", false)) ||
                    !equal(math.get("hlsl_sha256", ""), c["hlsl_sha256"]) ||
                    String(math.get("vm_sha256", "")).length() != 64)
                    errors.append("Unverified native VM arithmetic scope.");
                else {
                    Dictionary scopes = math.get("scopes", Dictionary());
                    if (scopes.has(alias + "_Emitter_Func"))
                        math_bindings[id] = Dictionary(scopes[alias + "_Emitter_Func"]).duplicate(true);
                }
            }
            if (backend == "gpu_compute" && module.begins_with("V2/SubUVAnimation")) {
                const String playback = Compiler::mode(op, "SubUVAnimationMode", "Linear");
                if (playback == "Random")
                    bind(calls, used, bindings, id + "/$SubImage", "Particles.SubImageIndex", 1, errors);
                else if ((playback == "Linear" || (playback == "InfiniteLoop" &&
                          Compiler::mode(op, "PlaybackMode", "") == "LoopsPerSecond")) &&
                         bool(Compiler::input(op, "RandomStartFrame", false))) {
                    // The phase draw belongs to this module, even if other modules also write SubImageIndex.
                    const String path = id + "/$SubUVStart";
                    bind(calls, used, bindings, path, "Local." + alias + ".RandomNormalizedStartFrame", 1, errors);
                    if (bindings.has(path) && !equal(Dictionary(bindings[path]).get("primitive", ""), String("rand_int")))
                        errors.append("SubUV random start requires an integer RNG site.");
                }
            }
            if (backend == "gpu_compute" && stage_name == "ParticleSpawn" && module == "AddVelocityInCone" &&
                !bind_legacy_cone(calls, used, bindings, id, alias))
                emit_error("Unverified compiled velocity cone sequence: " + alias, "rng_expression_ambiguous");
            // Both a filled cylinder and a lateral surface draw a vector and a
            // scalar, even when neither the radius nor the endcap choice is used.
            if (backend == "gpu_compute" && module == "CylinderLocation" &&
                Compiler::mode(op, "CylinderDistribution", "Random") == "Random" &&
                Compiler::mode(op, "RotationMode", "AxisAngle") == "AxisAngle" &&
                Compiler::mode(op, "RotationAngleType", "NormalizedAngle") == "NormalizedAngle" &&
                Compiler::mode(op, "OffsetMode", "None") == "None" &&
                Compiler::mode(op, "ApplyToParticlePosition", "Apply") == "Apply" &&
                !(bool(Compiler::input(op, "SurfaceOnly", false)) &&
                  bool(Compiler::input(op, "UseEndcapsInSurfaceOnlyMode", false))) &&
                !bool(Compiler::input(op, "HemicircleX", false)) &&
                !bool(Compiler::input(op, "HemicircleY", false)) &&
                !bool(Compiler::input(op, "EnableLatheProfile", false))) {
                bind(calls, used, bindings, id + "/$CylinderPoint", "Local." + alias + ".RandomVector01", 3, errors);
                bind(calls, used, bindings, id + "/$CylinderChoice", "Local." + alias + ".RandomFloat01", 1, errors);
            }
            bool box_draw = Compiler::uses_box_point(op);
            if (module == "ShapeLocation") {
                String shape = Compiler::mode(op, "ShapePrimitive", "Sphere");
                if (shape == "Cylinder") {
                    // Direct cylinders read U and V. The input expressions can still have their own draws.
                    if (Compiler::mode(op, "CylinderDistribution", "Random") != "Direct") {
                        bind(calls, used, bindings, id + "/$CylinderPoint",
                             "Local." + alias + ".RandomVector01", 3, errors);
                        bind(calls, used, bindings, id + "/$CylinderBand",
                             "Local." + alias + ".Random0to1Float_01", 1, errors);
                        bind(calls, used, bindings, id + "/$CylinderTop", "Local." + alias + ".RandomBool",
                             1, errors);
                        bind(calls, used, bindings, id + "/$CylinderSurface",
                             "Local." + alias + ".Random0to2Float_01", 1, errors);
                    }
                } else if (shape == "Sphere")
                    bind_intrinsic(calls, used, bindings, id + "/$ShapeSphere", alias,
                                   "CalculateRandomPointInConeSphereIntersection_v1_1_", 1, 3, errors);
                else if (shape == "Ring/Disc" || shape == "Ring" || shape == "Disc") {
                    if (Compiler::mode(op, "Ring/DiscDistributionMode", Compiler::mode(op, "RingDistribution",
                        Compiler::input(op, "UPosition", Variant()).get_type() == Variant::NIL ? "Random" : "Direct")) == "Random") {
                        bind(calls, used, bindings, id + "/$ShapeRing/0", "Local." + alias + ".RandomRadius", 1, errors);
                        bind(calls, used, bindings, id + "/$ShapeRing/1", "Local." + alias + ".RandomU", 1, errors);
                    }
                } else if (!box_draw && shape != "Torus")
                    emit_error("Intrinsic geometric RNG mapping is not implemented for this ShapeLocation "
                               "primitive.",
                               "shape_location_rng_unimplemented");
            }
            if (box_draw) {
                if (bool(Compiler::input(op, "SurfaceOnly", false))) {
                    bind_intrinsic(calls, used, bindings, id + "/$BoxShellPoint", alias, "RandomPointInBox_", 4, 1, errors);
                    bind_intrinsic(calls, used, bindings, id + "/$BoxShellFace", alias, "RandomPointInBox_", 1, 1, errors);
                } else
                    bind_intrinsic(calls, used, bindings, id + "/$BoxPoint", alias, "RandomPointInBox_", 3, 1, errors);
            }
            if (module == "V2/SphereLocation")
                bind_intrinsic(calls, used, bindings, id + "/$Sphere", alias, "CalculateRandomPointInSphere_",
                               3, 1, errors);
            if ((module == "TorusLocation" || (module == "ShapeLocation" &&
                 Compiler::mode(op, "ShapePrimitive", "Sphere") == "Torus")) &&
                Compiler::mode(op, "TorusDistributionMode", "Random") == "Random")
                for (const char *field : {"Radius", "U", "V"})
                    bind(calls, used, bindings, id + "/$Torus" + field, "Local." + alias + ".Random" + field,
                         1, errors);
            if (module == "AerodynamicDrag") {
                for (const Variant &item : calls) {
                    Dictionary call = item;
                    if (Array(call.get("semantic_targets", Array())).has("Transient.DragLocalOffset") &&
                        Array(call.get("call_stack", Array())).has(alias + "_Emitter_Func")) {
                        bind(calls, used, bindings, id + "/$DragPivot/0", "Transient.DragLocalOffset", 3, errors);
                        break;
                    }
                }
            }
            if (backend == "gpu_compute" && stage_name == "ParticleSpawn" &&
                (module == "StaticMeshLocation" || module == "StaticMeshLocation@1.1") &&
                Compiler::mode(op, "MeshSamplingType", "Triangles") == "Triangles" &&
                Compiler::mode(op, "TriangleSamplingMode", "Random") == "Random") {
                const String target = "Local." + alias + ".RandomInfo.Seed3";
                for (int k = 0; k < calls.size(); ++k) {
                    const Dictionary call = calls[k];
                    if (!Array(call.get("semantic_targets", Array())).has(target))
                        continue;
                    const Array stack = call.get("call_stack", Array());
                    if (stack.size() != 3 || String(stack[1]) != alias + "_Emitter_Func" ||
                        !String(stack[2]).begins_with("CalculateRandomRangeInteger_") ||
                        !equal(call.get("primitive", ""), String("rand_int")) ||
                        !call.has("triangle_seed_offset") || !call.has("triangle_seed_counter") ||
                        !call.has("range_minimum") || !call.has("range_maximum"))
                        continue;
                    // An unbound mesh, a section-only sampler and an alias table
                    // advance the deterministic counter by different amounts.
                    for (int next = k + 1; next < calls.size(); ++next)
                        if (int64_t(Dictionary(calls[next]).get("counter", 0)) > 0)
                            errors.append("Later RNG draw depends on the runtime mesh sampler: " + alias);
                    bind(calls, used, bindings, id + "/$TriangleSeed", target, 1, errors);
                    break;
                }
            }
            if (module == "PointForce" && Compiler::input(op, "FallbackVector", Variant()).get_type() == Variant::NIL) {
                // The default input can be compiled inside the module with no exposed pin.
                const String target = alias + ".FallbackVector", key = id + "/$PointFallback";
                for (int k = 0; k < calls.size(); ++k) {
                    Dictionary call = calls[k];
                    if (!Array(call.get("semantic_targets", Array())).has(target))
                        continue;
                    bind(calls, used, bindings, key, target, 2, errors);
                    if (!bool(call.get("unit_sphere_draw", false)) && !legacy_sphere_pair(calls, k))
                        errors.append("Unverified point-force fallback direction: " + target);
                    break;
                }
            }
            if (module == "AddVelocityFromPoint" ||
                (module == "AddVelocity" && Compiler::mode(op, "VelocityMode", "Linear") == "FromPoint")) {
                bind_intrinsic(calls, used, bindings, id + "/$PointDirection", alias, "RandomUnitVector_", 2,
                               1, errors);
                bind_intrinsic(calls, used, bindings, id + "/$PointUnused", alias, "RandomUnitVector_", 1, 1,
                               errors);
            }
            if (module == "AddVelocity" && Compiler::mode(op, "VelocityMode", "Linear") == "InCone")
                bind_intrinsic(calls, used, bindings, id + "/$Cone", alias, "", 1, 4, errors);
            if (named(module, {"V2/CurlNoiseForce@1.0", "V2/CurlNoiseForce@1.1", "V2/CurlNoiseForce@1.2"}))
                bind_curl(calls, used, bindings, op, alias, result["seed"], errors);
            if (module == "V3/InitialMeshOrientation" &&
                Compiler::mode(op, "MeshOrientationMode", "Random") == "Random")
                bind_orientation(calls, used, bindings, op, alias, errors);
            if (module == "InitializeRibbon@1.0" &&
                Compiler::input(op, "MaterialRandom", Variant()).get_type() == Variant::NIL) {
                const Variant enabled = Compiler::input(op, "WriteMaterialRandom", true);
                if (enabled.get_type() != Variant::BOOL || bool(enabled))
                    bind(calls, used, bindings, id + "/$MaterialRandom", "Particles.MaterialRandom", 1, errors);
            }
            if (module == "V2/InitializeParticle") {
                Array required;
                if (Compiler::mode(op, "ColorMode", "DirectSet") == "RandomRange") {
                    required.append(Array::make("ColorRGB", 1, "Particles.Color.r"));
                    required.append(Array::make("ColorAlpha", 1, "Particles.Color.a"));
                }
                if (Compiler::mode(op, "ColorMode", "DirectSet") == "RandomHue/Saturation/Value")
                    for (const char *component : {"Hue", "Saturation", "Value", "Alpha"})
                        if (bool(Compiler::input(op, String("Adjust") + component,
                                                 String(component) == "Hue")))
                            bind_color(calls, used, bindings, id + "/$Color" + component, alias, component,
                                       errors);
                if (bool(Compiler::input(op, "WriteMaterialRandom", false)))
                    required.append(Array::make("MaterialRandom", 1, "Particles.MaterialRandom"));
                if (Compiler::mode(op, "LifetimeMode", "DirectSet") == "Random")
                    required.append(Array::make("Lifetime", 1, "Particles.Lifetime"));
                String size = Compiler::mode(op, "SpriteSizeMode", "Uniform");
                if (named(size, {"RandomUniform", "RandomNonUniform"}))
                    required.append(Array::make("SpriteSize", size == "RandomNonUniform" ? 2 : 1,
                                                "Particles.SpriteSize"));
                if (Compiler::mode(op, "MassMode", "Unset") == "Random")
                    required.append(Array::make("Mass", 1, "Particles.Mass"));
                String mesh = Compiler::mode(op, "MeshScaleMode", "Unset");
                if (named(mesh, {"RandomUniform", "RandomNonUniform"}))
                    required.append(
                        Array::make("MeshScale", mesh == "RandomNonUniform" ? 3 : 1, "Particles.Scale"));
                String uv = Compiler::mode(op, "SpriteUVMode", "Unset");
                if (named(uv, {"RandomX", "RandomX/Y"}))
                    required.append(Array::make("UVFlip", 1, "Particles.UVScale.x"));
                if (named(uv, {"RandomY", "RandomX/Y"}))
                    required.append(Array::make("UVFlipY", 1, "Particles.UVScale.y"));
                if (Compiler::mode(op, "SpriteRotationMode", "Unset") == "Random")
                    required.append(Array::make("SpriteRotation", 1, "Particles.SpriteRotation"));
                for (int r = 0; r < required.size(); ++r) {
                    Array row = required[r];
                    bind(calls, used, bindings, id + "/$" + String(row[0]), row[2], row[1], errors);
                }
            }
            Array inputs = op->get("inputs");
            Dictionary occurrences;
            for (int n = 0; n < inputs.size(); ++n) {
                Ref<Resource> input = inputs[n];
                String pin_name = input->get("input_name");
                int occurrence = occurrences.get(pin_name, 0);
                occurrences[pin_name] = occurrence + 1;
                Variant value = input->get("value");
                if (!reader.is_empty() && value.get_type() == Variant::DICTIONARY &&
                    Dictionary(value).get("name","") == Variant("V2/RandomVector")) {
                    String pin = input->get("input_name"), key = id + "/" + pin + "/0";
                    bind(calls, used, bindings, key, alias + "." + pin, 2, errors);
                    if (!bool(Dictionary(bindings.get(key,Dictionary())).get("unit_sphere_draw",false)))
                        errors.append("Unverified random unit-vector implementation: " + alias + "." + pin);
                    continue;
                }
                int64_t count = random_count(value);
                if (backend == "gpu_compute" && value.get_type() == Variant::DICTIONARY &&
                    equal(Dictionary(value).get("name", ""), String("MakeVectorFromLinearColorRGB"))) {
                    Variant color = NBNativeValues::input_value(Dictionary(value).get("arguments", Array()), "Color", Variant());
                    if (color.get_type() == Variant::DICTIONARY &&
                        equal(Dictionary(color).get("name", ""), String("SelectLinearColorFromArray")) &&
                        NBNativeValues::enum_name(NBNativeValues::input_value(
                            Dictionary(color).get("arguments", Array()), "ArraySamplingMode", "")) == "Random") {
                        String key = id + "/" + pin_name + "/" + String::num_int64(occurrence) + "/color/index";
                        bind(calls, used, bindings, key, "MakeVectorFromLinearColorRGB.Color", 1, errors);
                        continue;
                    }
                }
                if (count == 0)
                    continue;
                bool assignment = equal(op->get("operation_kind"), String("assignment"));
                String name = input->get("input_name"),
                       path = assignment ? id + "/assignment" : id + "/" + name + "/" + String::num_int64(occurrence);
                if (backend == "gpu_compute" && count == 1 &&
                    equal(Dictionary(value).get("name", ""), String("MakeVectorFromLinearColorRGB"))) {
                    Variant color = NBNativeValues::input_value(Dictionary(value).get("arguments", Array()), "Color", Variant());
                    if (color.get_type() == Variant::DICTIONARY &&
                        equal(Dictionary(color).get("name", ""), String("RandomRangeLinearColor"))) {
                        String mode = NBNativeValues::enum_name(NBNativeValues::input_value(
                            Dictionary(color).get("arguments", Array()), "ColorChannelMode", ""));
                        if (named(mode, {"LinkRGB/LinkA", "LinkRGB"})) {
                            // The alpha draw is present even when the consumer drops alpha.
                            bind(calls, used, bindings, path + "/color/rgb", "MakeVectorFromLinearColorRGB.Color.r", 1, errors);
                            bind(calls, used, bindings, path + "/color/alpha", "MakeVectorFromLinearColorRGB.Color.a", 1, errors);
                            continue;
                        }
                    }
                }
                Array leaves = random_leaves(value, path);
                String base_target = assignment ? module : alias + "." + name;
                if (assignment && backend == "gpu_compute" && colliding_particle_field(module, operations)) {
                    emit_error("Ambiguous authored particle fields after HLSL lowering: " + module,
                               "rng_expression_ambiguous");
                    continue;
                }
                if (count != leaves.size() || leaves.is_empty()) {
                    emit_error(
                        "Multiple composed RNG expressions require unambiguous compiled value mapping: " +
                            alias + "." + name,
                        "rng_expression_ambiguous");
                    continue;
                }
                if (leaves.size() == 1) {
                    Dictionary leaf = leaves[0];
                    const int components = leaf["components"];
                    // The compiled color assignment follows hue conversion, while the scalar
                    // draw feeds the dynamic input's Value pin before that conversion.
                    if (assignment && value.get_type() == Variant::DICTIONARY &&
                        String(Dictionary(value).get("name", "")).get_slice("@", 0) == "HueShiftLinearColor" &&
                        leaf["path"] == Variant(path + "/value"))
                        base_target = "HueShiftLinearColor.Value";
                    // Niagara may lower a versioned module path to its final namespace.
                    // Search the entire emitter-stage contract, including consumed sites.
                    if (backend == "gpu_compute" && !assignment && alias.contains("/") &&
                        base_target == alias + "." + name && !alias.get_file().is_empty()) {
                        const String lowered = alias.get_file() + "." + name;
                        bool exact = false;
                        int sites = 0;
                        for (int j = 0; j < calls.size(); ++j) {
                            const Dictionary site = calls[j];
                            const Array targets = site.get("semantic_targets", Array());
                            exact |= targets.has(base_target);
                            if (targets.has(lowered) && int64_t(site.get("components", 0)) == components)
                                ++sites;
                        }
                        if (!exact && sites > 0) {
                            int owners = 0;
                            for (int j = 0; j < operations.size(); ++j) {
                                Ref<Resource> other = operations[j];
                                if (!bool(other->get("enabled")))
                                    continue;
                                const String other_alias = source_alias(other);
                                if (other_alias.get_file() != alias.get_file())
                                    continue;
                                Array pins = other->get("inputs");
                                for (int k = 0; k < pins.size(); ++k) {
                                    Ref<Resource> pin = pins[k];
                                    if (String(pin->get("input_name")) == pin_name)
                                        ++owners;
                                }
                            }
                            if (sites != 1 || owners != 1) {
                                emit_error("Ambiguous lowered RNG alias: " + base_target, "rng_expression_ambiguous");
                                continue;
                            }
                            Dictionary aliases = result.get("resolved_rng_aliases", Dictionary());
                            aliases[stage_name + "/" + base_target] = lowered;
                            result["resolved_rng_aliases"] = aliases;
                            base_target = lowered;
                        }
                    }
                    bind(calls, used, bindings, leaf["path"], base_target, components, errors);
                } else {
                    String prefix = path + "/";
                    for (int l = 0; l < leaves.size(); ++l) {
                        Dictionary leaf = leaves[l];
                        String leaf_path = leaf["path"];
                        const int components = leaf["components"];
                        String rel = leaf_path.begins_with(prefix) ? leaf_path.trim_prefix(prefix) : String();
                        // Signed HLSL preserves the intermediate multiply and sine pins.
                        // Match the path into the parent expression, never its enumeration order.
                        String root = Dictionary(value).get("name", "");
                        if (root == "Multiply_VectorByFloat" || root == "Multiply_Float" || root == "Multiply_Vector") {
                            Array candidates;
                            for (int ci = 0; ci < calls.size(); ++ci) {
                                Dictionary call = calls[ci];
                                Array targets = call.get("semantic_targets", Array());
                                if (!targets.has(base_target) || int64_t(call["components"]) != components) continue;
                                bool match = root == "Multiply_VectorByFloat" &&
                                    ((rel.begins_with("vector/") && targets.has("Multiply_VectorByFloat.VECTOR_VAR")) ||
                                     (rel.begins_with("float/") && targets.has("Multiply_VectorByFloat.FLOAT_VAR")));
                                for (int ti = 0; ti < targets.size(); ++ti) {
                                    String t = targets[ti];
                                    if (root == "Multiply_Float") {
                                        if (rel == "a" && instance_pin(t, "Multiply_Float", ".A")) match = true;
                                        if (rel == "b" && instance_pin(t, "Multiply_Float", ".B")) match = true;
                                    }
                                    if (root == "Multiply_Float" && rel.contains("/scale/") &&
                                        instance_pin(t, "FloatFromCurve", ".ScaleCurve")) match = true;
                                    if (root == "Multiply_Vector" &&
                                        ((rel.ends_with("/period") && instance_pin(t, "Sine", ".Period")) ||
                                         (rel.ends_with("/scale") && instance_pin(t, "Sine", ".Scale")) ||
                                         (rel.ends_with("/value/a") && instance_pin(t, "Multiply_Float", ".A")))) match = true;
                                }
                                if (match) candidates.append(ci);
                            }
                            // A vector product can lose its component tags at the
                            // destination. Intersect the existing owner and pin
                            // candidates with the lane at the multiply input.
                            if (backend == "gpu_compute" && candidates.size() > 1 && components == 1 &&
                                root == "Multiply_VectorByFloat" && named(rel, {"vector/x", "vector/y", "vector/z"})) {
                                const String lane = "Multiply_VectorByFloat.VECTOR_VAR." + rel.get_slice("/", 1);
                                Array matches;
                                for (int k = 0; k < candidates.size(); ++k) {
                                    const Dictionary call = calls[int64_t(candidates[k])];
                                    if (Array(call.get("semantic_targets", Array())).has(lane))
                                        matches.append(candidates[k]);
                                }
                                candidates = matches;
                            }
                            if (candidates.size() == 1 && !used.has(candidates[0])) {
                                used.append(candidates[0]);
                                bindings[leaf_path] = calls[int64_t(candidates[0])];
                                continue;
                            }
                        }
                        String comp_target;
                        if (rel == "x" || rel == "y" || rel == "z" || rel == "w")
                            comp_target = base_target + "." + rel;
                        else if (rel == "r")
                            comp_target = base_target + ".x";
                        else if (rel == "g")
                            comp_target = base_target + ".y";
                        else if (rel == "b")
                            comp_target = base_target + ".z";
                        else if (rel == "a")
                            comp_target = base_target + ".w";
                        else if (rel.contains("/")) {
                            // A scalar expression under MakeVector.Y (for example
                            // Y/A in a multiply) still feeds the signed Y lane.
                            String first = rel.get_slice("/", 0);
                            String last = rel.get_slice("/", rel.get_slice_count("/") - 1);
                            if (root.begins_with("MakeVector") &&
                                (first == "x" || first == "y" || first == "z" || first == "w"))
                                comp_target = base_target + "." + first;
                            else if (last == "x" || last == "y" || last == "z" || last == "w")
                                comp_target = base_target + "." + last;
                        }
                        if (comp_target.is_empty()) {
                            emit_error(
                                "Multiple composed RNG expressions require unambiguous compiled value mapping: " +
                                    alias + "." + name,
                                "rng_expression_ambiguous");
                            continue;
                        }
                        Array leaf_errors;
                        bind(calls, used, bindings, leaf_path, comp_target, components, leaf_errors);
                        if (!leaf_errors.is_empty()) {
                            emit_error(
                                "Multiple composed RNG expressions require unambiguous compiled value mapping: " +
                                    alias + "." + name + " (" + comp_target + ")",
                                "rng_expression_ambiguous");
                        }
                    }
                }
            }
        }
        for (int i = 0; i < calls.size(); ++i) {
            Dictionary call = calls[i];
            // Unreal emits both seeded rand(range, -1, -1, -1) and unseeded rand(range) inside
            // RandomRange before selecting via if (UseDeterministicRandoms). When deterministic
            // randoms are statically false, the (-1, -1, -1) seeded call is dead (0 targets) and
            // stateless (does not advance the unseeded GPU RNG stream).
            bool dead_unused_seeded = equal(call.get("random_mode", "seeded"), String("seeded")) &&
                                      Array(call.get("semantic_targets", Array())).is_empty() &&
                                      equal(call.get("seed1_expression", ""), String("-1")) &&
                                      equal(call.get("seed2_expression", ""), String("-1")) &&
                                      equal(call.get("seed3_expression", ""), String("-1"));
            if (dead_unused_seeded)
                continue;
            if (!used.has(i) && !bool(call.get("unused_circle_draw",false)))
                emit_error("Unmapped compiled RNG call at line " + call.get("line", 0).stringify() +
                               " in " + stage_name,
                           "compiled_rng_call_unmapped");
            if (equal(call.get("random_mode", "seeded"), String("unseeded"))) {
                if (backend != "gpu_compute")
                    errors.append("Native unseeded CPU RNG requires VectorVM stream/batch execution: " +
                                  stage_name + "/" + call.get("line", 0).stringify());
                else if (call.get("unseeded_call_index", Variant()).get_type() != Variant::INT ||
                         int64_t(call["unseeded_call_index"]) < 1 || !call.has("counter") ||
                         int64_t(call["counter"]) != 0)
                    errors.append("Unseeded GPU call lacks an independent counter.");
                else
                    result["uses_unseeded_gpu"] = true;
                continue;
            }
            if (String(call.get("seed3_expression", "")).ends_with(".Engine.Emitter.InstanceSeed")) {
                call["verified_instance_seed"] = true;
                result["uses_instance_seed"] = true;
                int64_t seed_max = result["instance_seed_max"];
                if (seed_max < 1 || seed_max > 2147483647)
                    errors.append("InstanceSeed requires the original platform RAND_MAX export.");
            }
            if ((call.get("call_id", Variant()).get_type() != Variant::INT &&
                 !call.has("verified_seed2_constant") && !bool(call.get("verified_tick_seed", false))) ||
                int64_t(call.get("counter", 0)) <= 0 ||
                !named(call.get("primitive", ""), {"rand", "rand_float", "rand_int"}))
                errors.append("Unsupported compiled RNG primitive/CallID/counter.");
            if ((!String(call.get("seed1_expression", "")).ends_with(".Particles.UniqueID") &&
                 !call.has("verified_seed1_constant") && !bool(call.get("verified_seed1_emitter", false))) ||
                (!String(call.get("seed3_expression", "")).ends_with(".Emitter.RandomSeed") &&
                 !call.has("verified_seed3_constant") && !bool(call.get("verified_instance_seed", false))))
                errors.append("Compiled RNG seed assembly is outside Particle UniqueID / emitter seed or "
                              "verified intrinsic constant-seed support.");
        }
        result_stages[stage_name] = bindings;
        result_math[stage_name] = math_bindings;
        result_curves[stage_name] = bind_curves(operations, c, emitter->get("display_name"), errors);
    }
    if (backend == "cpu" &&
        !equal(plan.get("spawn_update_mode", "RunUpdateScript"), String("NoInterpolation"))) {
        Dictionary math = Dictionary(packet.get("ParticleSpawn", Dictionary())).get("vm_math", Dictionary()),
                   first;
        if (bool(math.get("complete", false))) {
            Array operations = source_stages.get("ParticleUpdate", Array());
            Dictionary scopes = math["scopes"];
            for (int i = 0; i < operations.size(); ++i) {
                Ref<Resource> op = operations[i];
                const String scope = source_alias(op) + String("_Emitter_Func");
                if (scopes.has(scope))
                    first[op->get("stable_id")] = Dictionary(scopes[scope]).duplicate(true);
            }
        }
        result_math["InterpolatedUpdate"] = first;
    }
    result["supported"] = errors.is_empty();
    return result;
}
} // namespace godot::nbsource
