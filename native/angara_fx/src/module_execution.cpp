#include "module_execution.h"
#include "particle_state_ops.h"
#include "curve_evaluator.h"
#include "attribute_values.h"
#include "authored_operation.h"
#include "data_interfaces.h"
#include "distance_field_grid.h"
#include "distance_field_box.h"
#include "module_math.h"
#include "particle_forces.h"
#include "runtime_operation.h"
#include "value_evaluator.h"
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <algorithm>
#include <cmath>
namespace godot {
namespace {
Variant input(const Ref<Resource> &op, const String &name, const Variant &fallback, int occurrence = 0) {
    return NBNativeRuntimeOperations::fast_input(op, name, fallback, occurrence);
}
Variant value(const Ref<Resource> &op, const String &name, const Variant &fallback, const Dictionary &ctx,
              int occurrence = 0) {
    return NBNativeValues::evaluate(input(op, name, fallback, occurrence), ctx,
                                    NBNativeRuntimeOperations::fast_stable_id(op) + String("/") + name + String("/") +
                                        String::num_int64(occurrence));
}
Dictionary curve(const Ref<Resource> &op, const String &name, const Dictionary &ctx) {
    String key = NBNativeRuntimeOperations::fast_stable_id(op) + String("/") + name + String("/0");
    Dictionary curves = ctx.get("source_curves", Dictionary());
    if (curves.has(key))
        return curves[key];
    return NBNativeValues::resolve_curve(input(op, name, Dictionary()), ctx);
}
double number(const Dictionary &p, const char *key) {
    return double(p.get(key, 0.));
}
} // namespace
void NBNativeParticleModules::_bind_methods() {
    ClassDB::bind_static_method("NBNativeParticleModules",
                                D_METHOD("spawn", "emitter", "birth_time", "birth_transform",
                                         "execution_index", "execution_count", "frame", "schema"),
                                &NBNativeParticleModules::spawn);
    ClassDB::bind_static_method("NBNativeParticleModules",
                                D_METHOD("update", "emitter", "delta", "time", "frame", "schema"),
                                &NBNativeParticleModules::update);
    ClassDB::bind_static_method("NBNativeParticleModules",
                                D_METHOD("execute", "operation", "particle", "context", "delta", "builtins"),
                                &NBNativeParticleModules::execute);
}
bool NBNativeParticleModules::execute(const Ref<Resource> &op, Dictionary p, Dictionary ctx, double delta,
                                      const Dictionary &builtins) {
    if (op.is_null())
        return false;
    if (NBNativeRuntimeOperations::fast_operation_kind(op) == "assignment") {
        Array inputs = op->get("inputs");
        if (!inputs.is_empty()) {
            Ref<Resource> first = inputs[0];
            Variant v = NBNativeValues::evaluate(first->get("value"), ctx,
                                                 NBNativeRuntimeOperations::fast_stable_id(op) + String("/assignment"));
            String target_name = NBNativeRuntimeOperations::fast_module_name(op);
            NBNativeAttributeValues::write_particle(
                p, target_name,
                NBNativeAttributeValues::type_name(op->get("target_type")), v,
                builtins);
            if (target_name.begins_with("Transient."))
                ctx[target_name] = v;
        }
        return true;
    }
    String name = NBNativeRuntimeOperations::fast_module_name(op);
    if (name == "V2/CurlNoiseForce@1.0" || name == "V2/CurlNoiseForce@1.1" ||
        name == "V2/CurlNoiseForce@1.2") {
        p["force"] = Vector3(p.get("force", Vector3())) + NBNativeCurlNoise::force(op, ctx);
        return true;
    }
    if (name == "VortexForce" || name == "VortexForce@1.1") {
        Vector3 force = NBNativeAttractionForces::vortex(op, ctx);
        String alias = NBNativeRuntimeOperations::fast_alias_name(op);
        if (alias.is_empty())
            alias = "VortexForce";
        ctx[String("Output.") + alias + String(".VortexForce")] = force;
        if (bool(input(op, "WritetoIntrinsicParameters", true)))
            p["force"] = Vector3(p.get("force", Vector3())) + force;
        return true;
    }
    if (name == "LineAttractionForce" || name == "LineAttractionForce@1.0") {
        p["force"] = Vector3(p.get("force", Vector3())) + NBNativeAttractionForces::line(op, ctx);
        return true;
    }
    auto f = NBNativeCPUMath::f32;
    auto v = [&](const String &key, const Variant &fallback, int occurrence = 0) {
        return value(op, key, fallback, ctx, occurrence);
    };
    auto raw = [&](const String &key, const Variant &fallback) { return input(op, key, fallback); };
    if (name == "ParticleState" || name == "ParticleState@1.0" || name == "ParticleState@1.1") {
        bool first = number(p, "age") <= double(ctx.get("Engine.DeltaTime", 0.));
        p["first_frame"] = first;
        double lifetime = f(v("Lifetime", p.get("lifetime", 1.))), safe = f(std::max(lifetime, .00001));
        p["age"] = f(number(p, "age") + f(v("DeltaTime", delta)));
        double age = number(p, "age"), normalized = 0.;
        bool alive = p.get("alive", false);
        if (bool(raw("KillParticlesWhenLifetimeHasElapsed", true))) {
            if (name == "ParticleState@1.0") {
                alive = alive && age < f(safe - f(.0001));
                normalized = age / safe;
            } else {
                alive = alive && ((first && lifetime > .000001) || age < safe);
                normalized = std::clamp(age / safe, 0., 1.);
            }
        } else {
            bool die = bool(raw("LetInfinitelyLivedParticlesDieWhenEmitterDeactivates", false)) &&
                       (int64_t(ctx.get("Emitter.ExecutionState", 0)) != 0 ||
                        int64_t(ctx.get("System.ExecutionState", 0)) != 0);
            if (bool(raw("LoopParticlesLifetime", false)) && !die) {
                age = f(std::fmod(age, safe));
                p["age"] = age;
            }
            if (die && age > f(safe - f(.0001)))
                alive = false;
            normalized = age / safe;
        }
        p["alive"] = alive;
        p["normalized_age"] = f(normalized);
        return true;
    }
    if (name == "CameraOffset") {
        p["camera_offset"] = double(v("CameraOffsetAmount", 0.));
        return true;
    }
    if (name == "DoOnce" || name == "Timeline") {
        const String prefix = nbstate::prefix(op);
        Dictionary attrs = p.get("attributes", Dictionary());
        p["attributes"] = attrs;
        if (name == "DoOnce") {
            const bool reset = v("Reset", false), gate = v("TriggerCondition", false);
            const bool latched = !reset && bool(attrs.get(prefix + String("TriggeredOnce"), false));
            attrs[prefix + String("Execute")] = gate && !latched;
            attrs[prefix + String("TriggeredOnce")] = gate || latched;
            return true;
        }
        const double start = f(v("TimelineBeginning", 0.)), end = f(v("TimelineEnd", 1.));
        const double initial = f(v("InitialStartTime", 0.)), step_time = f(v("TimeIncrement", delta));
        const bool play = v("Play", true), forward_loop = v("LoopWhilePlaying", false),
                   reverse_loop = v("LoopWhileRewinding", false);
        double time = bool(p.get("first_frame", false)) ? initial : double(attrs.get(prefix + String("Time"), initial));
        if (play) {
            time = f(time + f(step_time * f(v("PlayRate", 1.))));
            if (forward_loop && time > end)
                time = start;
        } else {
            time = bool(v("InstantaneousRewind", false)) ? start : f(time - f(step_time * f(v("RewindRate", 1.))));
            if (reverse_loop && time < start)
                time = end;
        }
        time = std::min(std::max(time, start), end);
        const double u = end > start ? f(f(time - start) / f(end - start)) : 0.;
        attrs[prefix + String("Time")] = time;
        attrs[prefix + String("NormalizedTime")] = u;
        attrs[prefix + String("InverseNormalizedTime")] = f(1. - u);
        attrs[prefix + String("IsPlaying")] = play && (forward_loop || time != end);
        attrs[prefix + String("IsRewinding")] = !play && (reverse_loop || time != start);
        const Array values = nbstate::floats(raw("FloatArray", Variant()));
        if (!values.is_empty()) {
            const double x = f(u * values.size());
            const int last = values.size() - 1, i = std::min(int(x), last);
            const double a = values[i], b = values[std::min(i+1, last)];
            attrs[prefix + String("Float")] = bool(raw("InterpolateArrayOutput", true))
                                           ? f(a + f((b - a) * (x - std::floor(x)))) : a;
        }
        return true;
    }
    if (name == "KillParticles") {
        if (bool(v("KillParticles", true)))
            p["alive"] = false;
        return true;
    }
    if (name == "SpriteRotationRate") {
        double rate = f(v("RotationRate", 1.)), dt = f(v("DeltaTime", delta)),
               degrees = f(f(Math::rad_to_deg(number(p, "rotation"))) + f(rate * dt));
        p["rotation"] = Math::deg_to_rad(degrees);
        return true;
    }
    if (name == "SpringForce") {
        const Vector3 position = NBNativeValues::vector3(v("ParticlePosition", p.get("position", Vector3())));
        const Vector3 origin = NBNativeValues::vector3(v("ParticleEquilibriumPosition", raw("SpringTarget", Vector3())));
        const Vector3 velocity = NBNativeValues::vector3(v("ParticleVelocity", p.get("velocity", Vector3())));
        const Vector3 attachment = NBNativeValues::vector3(v("AttachmentPointVelocity", Vector3()));
        const Vector3 offset = position - origin;
        const float d2 = offset.length_squared();
        Vector3 stretch;
        if (d2 >= 1e-10f) {
            const float inv = 1.0f / std::sqrt(d2);
            stretch = offset * inv * (1.0f / inv - float(v("DesiredMinimumSeparationDistance", 0.0)));
        }
        const float k = v("SpringTightness", raw("SpringStrength", 10.0));
        const float damping = v("DampeningCoefficient", raw("SpringDamping", 1.0));
        const Vector3 force = (-stretch * k - (velocity - attachment) * damping) * float(v("ForceStrength", 1.0));
        const float energy = 0.5f * k * stretch.length_squared();
        String alias = NBNativeRuntimeOperations::fast_alias_name(op);
        if (alias.is_empty()) alias = name;
        ctx["Output." + alias + ".SpringForce"] = force;
        ctx["Output." + alias + ".PotentialEnergy"] = energy;
        if (bool(v("WritetoIntrinsicParameters", true))) {
            p["force"] = Vector3(p.get("force", Vector3())) + force;
            ctx["Transient.PhysicsPotentialEnergy"] = float(ctx.get("Transient.PhysicsPotentialEnergy", 0.0)) + energy;
        }
        return true;
    }
    if (name == "GravityForce" || name == "AccelerationForce") {
        const bool gravity = name == "GravityForce";
        Vector3 force = NBNativeValues::vector3(gravity ? v("Gravity", Vector3(0, 0, -980))
                                                       : v("Acceleration", Vector3()));
        force = NBNativeValues::transform_between(
            force, NBNativeValues::enum_name(raw("CoordinateSpace", "World")), "Simulation", ctx, false);
        p["force"] = Vector3(p.get("force", Vector3())) + (gravity ? force * number(p, "mass") : force);
        return true;
    }
    if (name == "Drag@1.0" || name == "Drag" || name == "Drag@1.1") {
        if (bool(raw("UseLinearDrag", true)))
            p["drag"] = number(p, "drag") + double(v("Drag", 0.));
        if (name != "Drag@1.0")
            p["drag_ignore_mass"] = bool(raw("IgnoreMass", true));
        if (bool(raw("UseRotationalDrag", false)))
            p["rotational_drag"] = number(p, "rotational_drag") + double(v("RotationalDrag", 1.)) * 100.;
        if (name != "Drag@1.0")
            p["rotational_drag"] = number(p, "rotational_drag") * .01;
        return true;
    }
    if (name == "V2/SubUVAnimation@1.0" || name == "V2/SubUVAnimation@1.1" || name == "V2/SubUVAnimation") {
        const Dictionary ends = ctx.get("_nb_subuv_end_frames", Dictionary());
        const Variant atlas_end = ends.get(op->get("stable_id"), 63.0);
        double first = bool(raw("UseStartFrame", false)) ? v("StartFrameRangeOverride", 0.) : v("StartFrame", 0.),
               last = bool(raw("UseEndFrame", false)) ? v("EndFrameRangeOverride", atlas_end) : v("EndFrame", atlas_end),
               index = v("SubUVLookupIndex", ctx.get("Particles.NormalizedAge", 0.)),
               loops = v("SubUVLoopCount", 1.);
        String sub_mode = NBNativeValues::enum_name(raw("SubUVAnimationMode", "Linear"));
        if (sub_mode == "Random") {
            double r = std::fmod(std::abs(double(p.get("material_random", 0.0)) + double(p.get("id", 0)) * 0.61803398875), 1.0);
            p["subimage_index"] = Math::lerp(first, last, r);
        } else if (sub_mode == "InfiniteLoop" && nbstate::has_loop_clock(op)) {
            const String prefix = nbstate::prefix(op);
            Dictionary attrs = p.get("attributes", Dictionary());
            p["attributes"] = attrs;
            const String accum = prefix + String("AccumulatedLoopTime"), once = prefix + String("DoOnce");
            double time = attrs.get(accum, 0.);
            if (!bool(attrs.get(once, false)))
                time = f(time + double(v("StartTimeOffset", 0.)));
            const double scale = bool(raw("UsePlayRateScale", false)) ? double(v("PlayRateScale", 1.)) : 1.;
            time = f(time + f(f(double(v("PlayRate", 1.)) * scale) * double(v("PlaybackTime", delta))));
            attrs[accum] = time;
            attrs[once] = true;
            const double span = std::abs(last - first);
            double offset = v("StartFrameOffset", 0.);
            if (bool(raw("RandomStartFrame", false))) {
                const double r = std::fmod(std::abs(double(p.get("material_random", 0.)) + double(p.get("id", 0)) * 0.61803398875), 1.);
                offset += std::floor(r * (std::floor(span) + 1.));
            }
            p["subimage_index"] = f(first + f((last - first) * f(time + f(offset / std::max(span, 1.)))));
        } else if (sub_mode == "InfiniteLoop") {
            double fps = double(v("FramesPerSecond", 24.0));
            double age = double(ctx.get("Particles.Age", 0.0));
            double span = std::max(last - first, 1.0);
            p["subimage_index"] = first + std::fmod(std::max(age * fps, 0.0), span);
        } else {
            p["subimage_index"] = Math::lerp(first, last, std::fmod(index * loops, 1.));
        }
        return true;
    }
    if (name == "SolveForcesAndVelocity") {
        double dt = f(v("DeltaTime", delta));
        Vector3 position = NBNativeValues::vector3(v("Position", p.get("position", Vector3()))),
                velocity = NBNativeValues::vector3(v("Velocity", p.get("velocity", Vector3()))),
                force = NBNativeValues::vector3(v("Force", p.get("force", Vector3())));
        double mass = f(std::max(double(v("Mass", p.get("mass", 1.))), .000001));
        Dictionary scopes = ctx.get("source_cpu_math", Dictionary());
        String id = NBNativeRuntimeOperations::fast_stable_id(op);
        bool folded = scopes.has(id) && !Dictionary(scopes[id]).has("rcp");
        double inverse = folded ? f(1. / mass) : NBNativeCPUMath::reciprocal(mass);
        if (bool(raw("WritetoPresolveProperties", true))) {
            p["presolve_position"] = position;
            p["presolve_velocity"] = velocity;
            p["presolve_force"] = force;
        }
        if (!bool(v("WritetoIntrinsicProperties", true))) {
            p["force"] = Vector3();
            p["drag"] = 0.;
            return true;
        }
        p["previous_velocity"] = velocity;
        Vector3 accel = force * inverse;
        if (bool(raw("LimitAcceleration", false))) {
            double max_acc = double(v("MaxAcceleration", 0.));
            if (max_acc > 0.0 && accel.length_squared() > max_acc * max_acc)
                accel = accel.normalized() * max_acc;
        }
        Vector3 after = velocity + accel * dt;
        double drag = std::max(bool(p.get("drag_ignore_mass", true)) ? number(p, "drag")
                                                                     : f(number(p, "drag") * inverse),
                               0.),
               denominator = f(1. + f(drag * dt));
        Vector3 advection = p.get("advection_velocity", Vector3());
        Vector3 solved = (after - advection) / denominator + advection;
        if (bool(raw("ClampVelocity", false))) {
            double max_vel = double(v("MaxVelocity", 0.));
            if (max_vel > 0.0 && solved.length_squared() > max_vel * max_vel)
                solved = solved.normalized() * max_vel;
        }
        p["velocity"] = solved;
        p["position"] = position + solved * dt;
        if (bool(p.get("mesh_torque_enabled", false))) {
            const Vector3 prior = p.get("rotational_velocity", Vector3());
            const Vector3 torque = p.get("rotational_force", Vector3());
            const float inertia = std::max(1e-5f, float(p.get("rotational_inertia", p.get("mass", 1.0))));
            const float drag = std::max(0.0f, float(p.get("rotational_drag", 0.0)));
            const Vector3 delta_rotation = prior * dt;
            if (delta_rotation.length_squared() >= 1e-10f) {
                const Quaternion step(delta_rotation.normalized(), delta_rotation.length());
                p["mesh_orientation"] = step * Quaternion(p.get("mesh_orientation", Quaternion()));
            }
            p["rotational_velocity"] = (prior + (torque / inertia) * dt) / (1.0 + drag * dt);
            p["rotational_force"] = Vector3();
            p["rotational_drag"] = 0.0;
        } else if (bool(raw("ManuallyEnableRotationalSolver", false))) {
            Vector3 ang_vel = NBNativeValues::vector3(v("AngularVelocity", p.get("angular_velocity", Vector3(0, 0, 180))));
            double rdrag = std::max(0.0, number(p, "rotational_drag"));
            ang_vel /= (1.0 + rdrag * dt);
            p["angular_velocity"] = ang_vel;
            double speed_deg = ang_vel.length();
            if (speed_deg > 1e-6) {
                Vector3 axis = ang_vel / speed_deg;
                double angle_rad = Math::deg_to_rad(speed_deg * dt);
                Quaternion dq(axis, angle_rad);
                Quaternion cur_q = p.get("mesh_orientation", Quaternion());
                p["mesh_orientation"] = (dq * cur_q).normalized();
                p["rotation"] = double(p.get("rotation", 0.0)) + angle_rad;
            }
            p["rotational_drag"] = 0.;
        }
        p["force"] = Vector3();
        p["drag"] = 0.;
        return true;
    }
    if (name == "Color") {
        Color color = NBNativeValues::color(v("Color", Color(1, 1, 1, 1)));
        Vector3 scale = NBNativeValues::vector3(v("ScaleColor", Vector3(1, 1, 1)), Vector3(1, 1, 1));
        double alpha = v("ScaleAlpha", 1.);
        p["color"] = Color(color.r * scale.x, color.g * scale.y, color.b * scale.z,
                           double(color.a) * alpha * double(ctx.get("Emitter.AlphaScale", 1.)));
        return true;
    }
    if (name == "ScaleColor@1.0") {
        Color color =
            NBNativeValues::color(v("ColorValueToScale", p.get("initial_color", Color(1, 1, 1, 1))));
        Variant rgb0 = raw("ScaleRGB", true);
        if (rgb0.get_type() == Variant::BOOL) {
            if (bool(rgb0)) {
                Vector3 rgb = NBNativeValues::vector3(v("ScaleRGB", Vector3(1, 1, 1), 1), Vector3(1, 1, 1));
                color.r *= rgb.x;
                color.g *= rgb.y;
                color.b *= rgb.z;
            }
        } else {
            Vector3 rgb = NBNativeValues::vector3(v("ScaleRGB", Vector3(1, 1, 1), 0), Vector3(1, 1, 1));
            color.r *= rgb.x;
            color.g *= rgb.y;
            color.b *= rgb.z;
        }
        if (bool(raw("ScaleA", true)))
            color.a *= double(v("ScaleAlpha", 1.));
        p["color"] = color;
        return true;
    }
    if (name == "ScaleSpriteSize" || name == "ScaleSpriteSize@1.0") {
        Vector2 size, factor = p.get("size_scale_factor", Vector2(1, 1));
        if (name == "ScaleSpriteSize") {
            size = NBNativeValues::vector2(v("InitialSpriteSize", p.get("initial_size", Vector2(1, 1))));
            String sm = NBNativeValues::enum_name(raw("ScaleSpriteSizeMode", "UniformCurve"));
            if (sm == "Uniform" || sm == "NewEnumerator0") {
                double u = double(v("UniformScaleFactor", 1.0));
                factor *= Vector2(u, u);
            } else if (sm == "NonUniform" || sm == "Non-Uniform" || sm == "NewEnumerator1") {
                factor *= NBNativeValues::vector2(v("ScaleFactor", Vector2(1, 1)), Vector2(1, 1));
            } else if ((sm == "NonUniformCurve" || sm == "Non-UniformCurve" || sm == "NewEnumerator3") &&
                       raw("Non-UniformCurveSpriteScale",Variant()).get_type() != Variant::NIL) {
                const Variant authored = raw("Non-UniformCurveSpriteScale",Variant());
                const String key = NBNativeRuntimeOperations::fast_stable_id(op) + String("/Non-UniformCurveSpriteScale/0");
                const Dictionary curves = ctx.get("source_curves",Dictionary());
                const Dictionary pair = curves.has(key) ? Dictionary(curves[key]) :
                    authored.get_type() == Variant::STRING ? Dictionary(NBNativeCurves::prepare(authored,"DI<Vector2DCurve>")) :
                    NBNativeValues::resolve_curve(authored,ctx);
                const double time = v("Non-UniformCurveIndex", ctx.get("Particles.NormalizedAge", 0.));
                factor *= NBNativeCurves::sample_vector2(pair,time) *
                          NBNativeValues::vector2(v("Non-UniformCurveScale",Vector2(1,1)),Vector2(1,1));
            } else if (sm == "NonUniformCurve" || sm == "Non-UniformCurve" || sm == "NewEnumerator3") {
                Dictionary cx = curve(op, "NonUniformCurveX", ctx);
                Dictionary cy = curve(op, "NonUniformCurveY", ctx);
                double time = v("NonUniformCurveIndex", ctx.get("Particles.NormalizedAge", 0.));
                Vector2 sc = NBNativeValues::vector2(v("NonUniformCurveScale", Vector2(1, 1)), Vector2(1, 1));
                factor *= Vector2(NBNativeValues::curve_sample(cx, time) * sc.x,
                                  NBNativeValues::curve_sample(cy, time) * sc.y);
            } else {
                Dictionary c = curve(op, "UniformCurveSpriteScale", ctx);
                double time = v("UniformCurveIndex", ctx.get("Particles.NormalizedAge", 0.)),
                       sample = NBNativeValues::curve_sample(c, time), scale = v("UniformCurveScale", 1.);
                factor *= sample * scale;
            }
        } else {
            factor *= NBNativeValues::vector2(v("ScaleFactor", Vector2(1, 1)));
            size = NBNativeValues::vector2(v("InitialSpriteSize", p.get("initial_size", Vector2(1, 1))));
        }
        p["size_scale_factor"] = factor;
        p["size"] = size * factor;
        return true;
    }
    if (name == "ScaleMeshSize") {
        Variant sf_raw = raw("ScaleFactor", Variant());
        Vector3 sf = sf_raw.get_type() != Variant::NIL
                         ? NBNativeValues::vector3(v("ScaleFactor", Vector3(1, 1, 1)), Vector3(1, 1, 1))
                         : Vector3(1, 1, 1) * double(v("UniformScaleFactor", 1.0));
        Vector3 factor = Vector3(p.get("mesh_scale_factor", Vector3(1, 1, 1))) * sf;
        p["mesh_scale_factor"] = factor;
        p["mesh_scale"] =
            NBNativeValues::vector3(v("InitialMeshScale", p.get("initial_mesh_scale", Vector3(1, 1, 1))),
                                    Vector3(1, 1, 1)) *
            factor;
        return true;
    }
    if (name == "SystemLocation" || name == "SystemLocation@1.0") {
        Vector3 offset = NBNativeValues::vector3(v("Offset", Vector3()));
        p["position"] = NBNativeValues::vector3(p.get("position", Vector3())) + offset;
        return true;
    }
    if (name == "WindForce" || name == "MoveToNearestDistanceFieldSurface_GPU" ||
        name == "MoveToNearestDistanceFieldSurface_GPU@1.0") {
        if (bool(v("Active", true))) {
            Vector3 pos = NBNativeValues::vector3(p.get("position", Vector3()));
            if (name == "WindForce")
                pos = NBNativeValues::vector3(v("Position", pos), pos);
            Dictionary attrs = p.get("attributes", Dictionary());
            bool df_valid = false;
            double signed_dist = 0.0;
            Vector3 nrm;
            bool used_spatial_query = false;

            // Optional world <-> simulation transform for local-space emitters (UE cm).
            Transform3D world_to_sim;
            Basis normal_world_to_sim;
            bool has_world_to_sim = false;
            if (ctx.has("User.DistanceFieldWorldToSim") &&
                ctx["User.DistanceFieldWorldToSim"].get_type() == Variant::TRANSFORM3D) {
                world_to_sim = Transform3D(ctx["User.DistanceFieldWorldToSim"]);
                // Transform surface normals via inverse-transpose so non-uniform scale preserves orthogonality.
                normal_world_to_sim = world_to_sim.basis.inverse().transposed();
                has_world_to_sim = true;
            }
            const Vector3 query_pos = has_world_to_sim ? world_to_sim.affine_inverse().xform(pos) : pos;
            String df_backend = "none";

            // Path 1: Real spatial DF query callback at the particle's world position.
            Variant qv = ctx.get("User.DistanceFieldQuery", ctx.get("_nb_df_query", Variant()));
            if (qv.get_type() == Variant::CALLABLE) {
                Callable qcb = qv;
                if (qcb.is_valid()) {
                    Variant qres = qcb.call(query_pos);
                    if (qres.get_type() == Variant::DICTIONARY) {
                        Dictionary qd = qres;
                        used_spatial_query = true;
                        df_backend = "spatial_query";
                        df_valid = bool(qd.get("valid", false));
                        if (df_valid) {
                            double unit_scale = (String(qd.get("units", "cm")).to_lower() == "m") ? 100.0 : 1.0;
                            signed_dist = double(qd.get("signed_distance", qd.get("distance", 0.0))) * unit_scale;
                            nrm = NBNativeValues::vector3(qd.get("normal", Vector3()));
                            if (has_world_to_sim)
                                nrm = normal_world_to_sim.xform(nrm);
                            if (nrm.length_squared() <= 1e-8)
                                df_valid = false;
                            else
                                nrm = nrm.normalized();
                        }
                    }
                }
            }
            Vector3 projected = query_pos;
            if (!used_spatial_query && ctx.has("User.DistanceFieldGrid")) {
                used_spatial_query = true;
                df_backend = "grid";
                const NBDistanceFieldGrid grid(ctx["User.DistanceFieldGrid"]);
                df_valid = bool(ctx.get("User.DistanceFieldValid", true)) &&
                           NBDistanceFieldGrid::project(grid, projected, signed_dist, nrm);
                if (df_valid && has_world_to_sim)
                    nrm = normal_world_to_sim.xform(nrm).normalized();
            }
            // Path 2: Explicit pre-sampled spatial DF result (valid + signed_distance + normal + units).
            if (!used_spatial_query && ctx.has("User.DistanceFieldSphereRadius")) {
                double radius = ctx["User.DistanceFieldSphereRadius"];
                Vector3 radial = query_pos - NBNativeValues::vector3(ctx.get("User.DistanceFieldSphereCenter", Vector3()));
                used_spatial_query = true;
                df_backend = "sphere";
                df_valid = bool(ctx.get("User.DistanceFieldValid", true)) && radius > 0. && radial.length_squared() > 1e-12;
                if (df_valid) {
                    signed_dist = radial.length() - radius;
                    nrm = radial.normalized();
                    if (has_world_to_sim)
                        nrm = normal_world_to_sim.xform(nrm).normalized();
                }
            }
            if (!used_spatial_query && ctx.has("User.DistanceFieldValid")) {
                used_spatial_query = true;
                df_backend = "explicit_sample";
                df_valid = bool(ctx["User.DistanceFieldValid"]);
                if (df_valid) {
                    double unit_scale =
                        (String(ctx.get("User.DistanceFieldUnits", "cm")).to_lower() == "m") ? 100.0 : 1.0;
                    nrm = NBNativeValues::vector3(ctx.get("User.DistanceFieldSurfaceNormal", Vector3()));
                    if (has_world_to_sim)
                        nrm = normal_world_to_sim.xform(nrm);
                    if (nrm.length_squared() <= 1e-8) {
                        df_valid = false;
                    } else {
                        nrm = nrm.normalized();
                        if (ctx.has("User.DistanceFieldSignedDistance")) {
                            signed_dist = double(ctx["User.DistanceFieldSignedDistance"]) * unit_scale;
                        } else {
                            double plane_off = double(ctx.get("User.DistanceFieldSurfaceOffset", 0.0)) * unit_scale;
                            signed_dist = query_pos.dot(NBNativeValues::vector3(ctx["User.DistanceFieldSurfaceNormal"]).normalized()) - plane_off;
                        }
                    }
                }
            }
            // Path 2.5: Godot Plane or Node3D/MeshInstance3D scene geometry plane fallback.
            if (!used_spatial_query && (ctx.has("User.DistanceFieldPlane") || ctx.has("User.ScenePlane") ||
                                        ctx.has("User.DistanceFieldMesh"))) {
                Variant pv = ctx.get("User.DistanceFieldPlane", ctx.get("User.ScenePlane", Variant()));
                if (pv.get_type() == Variant::PLANE) {
                    Plane pl = pv;
                    Vector3 n_ue = NBNativeValues::godot_to_unreal(pl.normal);
                    if (n_ue.length_squared() > 1e-8) {
                        nrm = n_ue.normalized();
                        if (has_world_to_sim)
                            nrm = normal_world_to_sim.xform(nrm).normalized();
                        double plane_off = double(pl.d) * 100.0;
                        signed_dist = query_pos.dot(n_ue.normalized()) - plane_off;
                        df_valid = true;
                        used_spatial_query = true;
                        df_backend = "scene_plane";
                    }
                } else if (ctx.has("User.DistanceFieldMesh") &&
                           ctx["User.DistanceFieldMesh"].get_type() == Variant::OBJECT) {
                    Node3D *n3 = Object::cast_to<Node3D>(ctx["User.DistanceFieldMesh"].get_validated_object());
                    if (n3) {
                        Transform3D xf = n3->is_inside_tree() ? n3->get_global_transform() : n3->get_transform();
                        Vector3 n_ue = NBNativeValues::godot_to_unreal(xf.basis.get_column(1));
                        Vector3 o_ue = NBNativeValues::godot_to_unreal(xf.origin);
                        if (n_ue.length_squared() > 1e-8) {
                            nrm = n_ue.normalized();
                            if (has_world_to_sim)
                                nrm = normal_world_to_sim.xform(nrm).normalized();
                            signed_dist = (query_pos - o_ue).dot(n_ue.normalized());
                            df_valid = true;
                            used_spatial_query = true;
                            df_backend = "scene_mesh_plane";
                        }
                    }
                }
            }
            // Path 3: Legacy plane fallback when neither spatial query nor explicit valid flag is provided.
            if (!used_spatial_query) {
                nrm = NBNativeValues::vector3(ctx.get("User.DistanceFieldSurfaceNormal", Vector3()));
                if (has_world_to_sim)
                    nrm = normal_world_to_sim.xform(nrm);
                if (nrm.length_squared() > 1e-6) {
                    nrm = nrm.normalized();
                    double unit_scale =
                        (String(ctx.get("User.DistanceFieldUnits", "cm")).to_lower() == "m") ? 100.0 : 1.0;
                    double plane_off = double(ctx.get("User.DistanceFieldSurfaceOffset", 0.0)) * unit_scale;
                    signed_dist = query_pos.dot(NBNativeValues::vector3(ctx["User.DistanceFieldSurfaceNormal"]).normalized()) - plane_off;
                    df_valid = true;
                    df_backend = "legacy_plane";
                }
            }

            if (!std::isfinite(signed_dist) || !nrm.is_finite())
                df_valid = false;
            const bool surface_plane = df_backend == "legacy_plane" ||
                (df_backend == "explicit_sample" && !ctx.has("User.DistanceFieldSignedDistance"));
            if (df_valid && surface_plane && ctx.has("User.DistanceFieldFaceCenter")) {
                const Vector3 rel = query_pos - NBNativeValues::vector3(ctx["User.DistanceFieldFaceCenter"]);
                // A rotated child of a scaled parent can have non-orthogonal half edges.
                const Vector3 u = NBNativeValues::vector3(ctx.get("User.DistanceFieldFaceU", Vector3()));
                const Vector3 v_edge = NBNativeValues::vector3(ctx.get("User.DistanceFieldFaceV", Vector3()));
                const Vector3 normal = NBNativeValues::vector3(ctx["User.DistanceFieldSurfaceNormal"]).normalized();
                const Vector3 side_u = normal.cross(v_edge), side_v = u.cross(normal);
                const float area = std::abs(u.dot(side_u));
                const NBDistanceFieldBox box(NBNativeValues::vector3(ctx["User.DistanceFieldFaceCenter"]),
                    u, v_edge, NBNativeValues::vector3(ctx.get("User.DistanceFieldBoxW", Vector3())),
                    float(ctx.get("User.DistanceFieldVoxelSizeCm", NBDistanceFieldBox::default_voxel_cm)));
                if (box.valid()) {
                    df_backend = "box";
                    df_valid = NBDistanceFieldGrid::project(box, projected, signed_dist, nrm);
                    if (df_valid && has_world_to_sim)
                        nrm = normal_world_to_sim.xform(nrm).normalized();
                } else {
                    df_valid = area > 0 && std::abs(rel.dot(side_u)) <= area && std::abs(rel.dot(side_v)) <= area;
                }
            }
            if (name == "WindForce") {
                // This module supplies the velocity of the air to the drag
                // solver. A missing receiver leaves the wind unobstructed.
                Vector3 flow = Vector3(p.get("advection_velocity", Vector3())) +
                               NBNativeValues::vector3(v("WindSpeed", Vector3())) * double(v("WindSpeedScale", 1.));
                if (df_valid && NBNativeValues::enum_name(raw("SurfaceAlignmentMode", "None")) == "SurfaceDistance" &&
                    flow.dot(nrm) < 0) {
                    const Vector2 range = NBNativeValues::vector2(v("AlignmentFalloffStart/End", Vector2(0, 100)));
                    const double blend = range.x == range.y ? double(signed_dist >= range.y) :
                        std::clamp((signed_dist - range.x) / (range.y - range.x), 0., 1.);
                    flow = nrm.cross(flow).cross(nrm).lerp(flow, blend);
                }
                if (df_valid && NBNativeValues::enum_name(raw("FrictionMode", "None")) == "SurfaceDistance" &&
                    signed_dist < double(v("FrictionDistanceLimit", 10.)) &&
                    flow.normalized().dot(nrm) <= double(v("NormalFrictionMask", 0.))) {
                    const double friction = std::clamp(double(v("Friction", 1.)), 0., 1.);
                    flow = flow.lerp((flow - nrm * flow.dot(nrm)) * (1. - friction), friction);
                }
                p["advection_velocity"] = flow;
                return true;
            }
            attrs["Particles.DistanceFieldBackend"] = df_backend;
            if (!df_valid) {
                attrs["Particles.DistanceFieldValid"] = false;
                p["attributes"] = attrs;
                if (bool(raw("bKillWhenInvalid", false)))
                    p["alive"] = false;
                return true;
            }
            double kill_dist = double(v("KillbyDistance", 9999999.0));
            double radius_off = 0.0;
            if (bool(raw("OffsetParticleByRadius", false))) {
                const double fallback = NBNativeValues::vector2(p.get("size", Vector2(0, 0))).x * 0.5;
                radius_off = double(v("Radius", fallback));
            }
            attrs["Particles.DistanceFieldValid"] = true;
            attrs["Particles.SignedDistanceToSurface"] = signed_dist;
            attrs["Particles.DistanceToSurface"] = std::abs(signed_dist - radius_off);
            attrs["Particles.SurfaceNormal"] = nrm;
            p["attributes"] = attrs;
            if (bool(raw("bKillByDistance", false)) && std::abs(signed_dist) > kill_dist) {
                p["alive"] = false;
            } else if (bool(raw("WritetoIntrinsicProperties", true))) {
                // Only the explicit scene plane interface constrains velocity.
                // Niagara moves the position here and handles velocity separately.
                const bool tangent = df_backend == "scene_plane" || df_backend == "scene_mesh_plane";
                const bool sampled_field = df_backend == "grid" || df_backend == "box";
                Vector3 vel = NBNativeValues::vector3(p.get("velocity", Vector3()));
                if (has_world_to_sim) {
                    const Vector3 world_normal = world_to_sim.basis.transposed().xform(nrm).normalized();
                    const Vector3 world_velocity = world_to_sim.basis.inverse().xform(vel);
                    const Vector3 hit = sampled_field ? projected : query_pos - world_normal * signed_dist;
                    p["position"] = world_to_sim.xform(hit + world_normal * radius_off);
                    if (tangent)
                        p["velocity"] = world_to_sim.basis.xform(world_velocity - world_normal * world_velocity.dot(world_normal));
                } else {
                    const Vector3 hit = sampled_field ? projected : pos - nrm * signed_dist;
                    p["position"] = hit + nrm * radius_off;
                    if (tangent)
                        p["velocity"] = vel - nrm * vel.dot(nrm);
                }
            }
        }
        return true;
    }
    if (nbauthored::is_color_scale_module(name)) {
        Color color = NBNativeValues::color(v("ColorValueToScale", p.get("initial_color", p.get("color", Color(1, 1, 1, 1)))));
        if (bool(raw("ScaleRGB", true))) {
            Variant rgb_v = v("ScaleRGB", Vector3(1, 1, 1), 1);
            Vector3 rgb = NBNativeValues::vector3(rgb_v, Vector3(1, 1, 1));
            color.r *= rgb.x;
            color.g *= rgb.y;
            color.b *= rgb.z;
        }
        if (bool(raw("ScaleA", true)))
            color.a *= double(v("ScaleAlpha", 1.0));
        p["color"] = color;
        return true;
    }
    if (nbauthored::is_infinite_deactivate_module(name)) {
        bool deactivated = (int64_t(ctx.get("Emitter.ExecutionState", 0)) != 0 ||
                            int64_t(ctx.get("System.ExecutionState", 0)) != 0);
        if (deactivated) {
            double fade_dur = std::max(0.001, double(v("FadeDuration", 0.3)));
            Color c = p.get("color", Color(1, 1, 1, 1));
            c.a = std::max(0.0, double(c.a) - delta / fade_dur);
            p["color"] = c;
            if (c.a <= 0.0001)
                p["alive"] = false;
        }
        return true;
    }
    if (nbauthored::is_global_velocity_module(name)) {
        double red = double(v("VeloticyReduction", v("VelocityReduction", 1.0)));
        double gvel = double(ctx.get("User.GlobalVelocity", 1.0));
        double mult = (std::abs(red) > 1e-5) ? (gvel / red) : gvel;
        p["velocity"] = NBNativeValues::vector3(p.get("velocity", Vector3())) * mult;
        return true;
    }
    if (nbauthored::is_global_scale_module(name)) {
        double gscale = double(ctx.get("User.GlobalScale", 1.0));
        if (std::abs(gscale - 1.0) > 1e-6) {
            p["size"] = NBNativeValues::vector2(p.get("size", Vector2(1, 1))) * gscale;
            p["mesh_scale"] = NBNativeValues::vector3(p.get("mesh_scale", Vector3(1, 1, 1))) * gscale;
        }
        return true;
    }
    if (nbauthored::is_vortex_velocity_module(name)) {
        Vector3 origin = NBNativeValues::vector3(v("VortexOrigin", ctx.get("Engine.Emitter.SimulationPosition", Vector3())));
        Vector3 axis = NBNativeValues::vector3(v("VortexAxis", Vector3(0, 0, 1)), Vector3(0, 0, 1));
        axis = axis.length_squared() > 1e-8 ? axis.normalized() : Vector3(0, 0, 1);
        Vector3 diff = NBNativeValues::vector3(p.get("position", Vector3())) - origin;
        Vector3 dir = diff.length_squared() > 1e-8 ? diff.normalized() : Vector3(1, 0, 0);
        double amt = double(v("VelocityAmount", v("VortexVelocityAmount", v("VortexForceAmount", 200.0))));
        double pull = double(v("OriginPullAmount", 0.0));
        Vector3 base_vel = NBNativeValues::vector3(p.get("initial_velocity", Vector3()));
        p["velocity"] = base_vel + (axis.cross(dir) * amt - dir * pull) * delta;
        return true;
    }
    if (nbauthored::custom(name) && nbauthored::polar_shape(op)) {
        const Dictionary calls = ctx.get("source_rng", Dictionary());
        auto draw = [&](const String &pin, float end) -> float {
            const String key = NBNativeRuntimeOperations::fast_stable_id(op) + String("/$") + pin;
            if (calls.has(key))
                return NBNativeSourceRandom::sample(calls[key], 0., end, ctx.get("source_unique_id", 0),
                                                     ctx.get("source_seed", 0), false, ctx);
            Object *random = ctx.get("rng", Variant());
            return random ? float(random->call("randf")) * end : 0.f;
        };
        const float radius = v("X(U)Radius", 0.);
        const float turns = float(v("Y(V)Thinkness", 0.)) * (bool(v("InvertDirestion", false)) ? -1.f : 1.f);
        const float height = v("Z(C)Height", 0.);
        const float r = bool(v("SpiralorLine", false)) ? draw("Radius", radius) : radius;
        const float u = bool(v("DirectionThincness", false)) ? draw("Turns", turns) : turns;
        const float phi = 6.283185307179586f * u;
        const float z = bool(v("HeightDirection", false)) ? height * u : (turns != 0.f ? (height / turns) * u : 0.f);
        const Vector3 shape(std::cos(phi) * r, std::sin(phi) * r, z);
        const Quaternion rotation = NBNativeValues::quaternion(v("Quaternion", Quaternion()));
        const Vector3 origin = NBNativeValues::enum_name(raw("ShapeOrigin", "")) == "StackContext.Position"
                                   ? Vector3(p.get("position", Vector3()))
                                   : NBNativeValues::vector3(v("ShapeOrigin", Vector3()));
        p["position"] = rotation.xform(shape) + origin;
        return true;
    }
    if (nbauthored::is_custom_shape_module(name)) {
        Vector3 offset = NBNativeValues::vector3(v("Offset", v("ShapeOffset", Vector3())));
        double rad = double(v("Radius", v("ShapeRadius", 0.0)));
        if (rad > 0.0) {
            double ang = double(p.get("material_random", 0.0)) * 6.283185307179586;
            offset += Vector3(std::cos(ang) * rad, std::sin(ang) * rad, 0.0);
        }
        p["position"] = NBNativeValues::vector3(p.get("position", Vector3())) + offset;
        return true;
    }
    if (nbauthored::is_spline_module(name)) {
        Variant obj_v = ctx.get("User.Spline", raw("Spline", Variant()));
        Object *spline_obj = obj_v.get_type() == Variant::OBJECT ? obj_v.get_validated_object() : nullptr;
        double speed = std::max(0.001, double(v("Speed", 1.0)));
        double u = std::fmod(std::max(0.0, double(p.get("normalized_age", 0.0)) * speed), 1.0);
        if (spline_obj) {
            Dictionary s = NBNativeDataInterfaces::sample_spline(spline_obj, u);
            if (bool(s.get("valid", false))) {
                p["position"] = s["position_ue"];
                if (s.has("tangent_ue"))
                    p["velocity"] = NBNativeValues::vector3(s["tangent_ue"]) * (speed * double(s.get("length_cm", 100.0)));
            }
        } else {
            p["position"] = Vector3();
            p["velocity"] = Vector3();
        }
        return true;
    }
    if (name == "SpriteFacingAndAlignment") {
        if (raw("SpriteAlignment", Variant()).get_type() != Variant::NIL)
            p["sprite_alignment"] = NBNativeValues::vector3(v("SpriteAlignment", Vector3(0, 0, 1)));
        if (raw("SpriteFacing", Variant()).get_type() != Variant::NIL) {
            Vector3 sf = NBNativeValues::vector3(v("SpriteFacing", Vector3(1, 0, 0)));
            p["sprite_facing"] = sf;
            Dictionary attrs = p.get("attributes", Dictionary());
            attrs["Particles.SpriteFacing"] = sf;
            p["attributes"] = attrs;
        }
        return true;
    }
    if (name == "Update/Velocity/ScaleVelocity") {
        Vector3 vel = NBNativeValues::vector3(p.get("velocity", Vector3()));
        Vector3 vscale = NBNativeValues::vector3(v("VelocityScale", Vector3(1, 1, 1)));
        double factor = double(v("ScaleFactor", 1.0));
        p["velocity"] = Vector3(vel.x * vscale.x, vel.y * vscale.y, vel.z * vscale.z) * factor;
        return true;
    }
    if (name == "SampleParticlesFromOtherEmitter" || name == "SampleParticlesFromOtherEmitter@1.0") {
        Variant reader_raw = raw("AttributeReader", Variant());
        if (reader_raw.get_type() == Variant::STRING) {
            String s = reader_raw;
            if (s.begins_with("{"))
                reader_raw = JSON::parse_string(s);
        }
        String src_emitter;
        if (reader_raw.get_type() == Variant::DICTIONARY) {
            Dictionary d = reader_raw;
            if (d.has("EmitterBinding") && d["EmitterBinding"].get_type() == Variant::DICTIONARY)
                src_emitter = String(Dictionary(d["EmitterBinding"]).get("emitterName", ""));
            else if (d.has("emitterName"))
                src_emitter = String(d.get("emitterName", ""));
        } else if (reader_raw.get_type() == Variant::STRING) {
            src_emitter = String(reader_raw);
        }
        Array src_particles;
        Dictionary readers = ctx.get("emitter_readers", ctx.get("_emitter_readers", Dictionary()));
        if (!src_emitter.is_empty() && readers.has(src_emitter)) {
            Variant rv = readers[src_emitter];
            if (rv.get_type() == Variant::ARRAY)
                src_particles = rv;
            else if (rv.get_type() == Variant::DICTIONARY && Dictionary(rv).has("particles"))
                src_particles = Dictionary(rv)["particles"];
        }
        if (src_particles.is_empty() && ctx.has("_all_emitters") && ctx["_all_emitters"].get_type() == Variant::DICTIONARY) {
            Dictionary all_e = ctx["_all_emitters"];
            if (!src_emitter.is_empty() && all_e.has(src_emitter)) {
                Variant ev = all_e[src_emitter];
                if (ev.get_type() == Variant::ARRAY)
                    src_particles = ev;
                else if (ev.get_type() == Variant::DICTIONARY && Dictionary(ev).has("particles"))
                    src_particles = Dictionary(ev)["particles"];
            }
        }
        String sample_mode = NBNativeValues::enum_name(raw("EmitterSamplingMode", "Random"));
        String pos_mode = NBNativeValues::enum_name(raw("PositionSampling", "ApplytoAttribute"));
        String vel_mode = NBNativeValues::enum_name(raw("VelocitySampling", "Disabled"));
        String vel_app = NBNativeValues::enum_name(raw("VelocityApplication", "Overwrite"));
        bool apply_pos = pos_mode != "Disabled" && pos_mode != "SampleOnly" && bool(raw("SamplePosition", true));
        bool apply_vel = (vel_mode != "Disabled" && vel_mode != "SampleOnly") || bool(raw("SampleVelocity", false));
        bool reject_invalid = bool(raw("RejectParticleIfSampledIndexIsInvalid", true));
        Vector3 pos_offset = NBNativeValues::vector3(v("AppliedPositionOffset", Vector3()));
        double vel_scale = double(v("AppliedVelocityScale", 1.0));
        String alias = op->get("alias_name");
        if (alias.is_empty())
            alias = "SampleParticlesFromOtherEmitter";
        bool valid = false;
        Vector3 sampled_pos = NBNativeValues::vector3(p.get("position", Vector3()));
        Vector3 sampled_vel = Vector3();
        Color sampled_col = Color(1, 1, 1, 1);
        Vector3 sampled_scale = Vector3(1, 1, 1);
        const int64_t n = src_particles.size();
        if (n > 0) {
            int64_t idx = 0;
            if (sample_mode == "Sequential") {
                idx = std::clamp<int64_t>(int64_t(p.get("id", 0)) % n, 0, n - 1);
            } else {
                uint64_t h = uint64_t(int64_t(p.get("id", 0))) * 2654435761ull ^ uint64_t(int64_t(ctx.get("tick", 0))) * 2246822519ull;
                idx = int64_t(h % uint64_t(n));
            }
            if (idx >= 0 && idx < n && src_particles[idx].get_type() == Variant::DICTIONARY) {
                Dictionary sp = src_particles[idx];
                valid = true;
                Vector3 cur_p = NBNativeValues::vector3(sp.get("position", Vector3()));
                Vector3 prev_p = sp.has("previous_position") ? NBNativeValues::vector3(sp["previous_position"]) : cur_p;
                double sp_age = double(sp.get("age", 0.0));
                double dt_s = std::max(delta, 1e-6);
                double sim_t = double(ctx.get("simulation_time", 0.0));
                double birth_t = double(p.get("birth_time", sim_t));
                double interp = std::clamp(1.0 - (sim_t - birth_t) / dt_s, 0.0, 1.0);
                sampled_pos = (sp.has("previous_position") && sp_age >= delta) ? prev_p.lerp(cur_p, float(interp)) : cur_p;
                sampled_vel = NBNativeValues::vector3(sp.get("velocity", Vector3()));
                if (sp.has("color"))
                    sampled_col = sp["color"];
                if (sp.has("mesh_scale"))
                    sampled_scale = NBNativeValues::vector3(sp["mesh_scale"]);
            }
        }
        ctx[String("Output.") + alias + String(".SampledPosition")] = sampled_pos;
        ctx[String("Output.") + alias + String(".SampledVelocity")] = sampled_vel;
        ctx[String("Output.") + alias + String(".SampledColor")] = sampled_col;
        ctx[String("Output.") + alias + String(".SampledScale")] = sampled_scale;
        ctx["Output.SampleParticlesFromOtherEmitter.SampledPosition"] = sampled_pos;
        ctx["Output.SampleParticlesFromOtherEmitter.SampledVelocity"] = sampled_vel;
        if (valid) {
            if (apply_pos)
                p["position"] = sampled_pos + pos_offset;
            if (apply_vel) {
                if (vel_app == "Add")
                    p["velocity"] = NBNativeValues::vector3(p.get("velocity", Vector3())) + sampled_vel * vel_scale;
                else
                    p["velocity"] = sampled_vel * vel_scale;
            }
        } else if (reject_invalid && !src_emitter.is_empty() && !readers.is_empty()) {
            p["alive"] = false;
        }
        return true;
    }
    if (nbauthored::is_random_color_module(name)) {
        double h = std::fmod(std::abs(double(p.get("material_random", 0.5))), 1.0);
        Variant mesh_v = raw("StaticMesh002", raw("StaticMesh", ctx.get("User.StaticMesh", Variant())));
        Ref<Mesh> sm;
        if (mesh_v.get_type() == Variant::OBJECT) {
            Object *mo = mesh_v.get_validated_object();
            if (Mesh *m = Object::cast_to<Mesh>(mo))
                sm = Ref<Mesh>(m);
            else if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(mo))
                sm = mi->get_mesh();
        }
        if (sm.is_valid()) {
            double u = std::fmod(std::abs(h * 1.61803398875), 1.0);
            double v_s = std::fmod(std::abs(h * 2.61803398875 + 0.37), 1.0);
            Dictionary sample = NBNativeDataInterfaces::sample_mesh(sm, u, v_s, h);
            if (bool(sample.get("valid", false))) {
                Vector2 uv = sample.has("uv") ? Vector2(sample["uv"]) : Vector2(float(u), float(v_s));
                if (sample.has("position_ue"))
                    p["position"] = sample["position_ue"];
                p["dynamic"] = Color(uv.x, uv.y, uv.y, uv.y);
                Dictionary attrs = p.get("attributes", Dictionary());
                attrs["Particles.SampledUV"] = uv;
                p["attributes"] = attrs;
                return true;
            }
        }
        p["dynamic"] = Color(0.0f, 0.0f, 0.0f, 0.0f);
        return true;
    }
    if (name == "TimeBasedStateMachine") {
        String alias = op->get("alias_name");
        if (alias.is_empty())
            alias = "TimeBasedStateMachine";
        double dur = std::max(0.001, double(v("ActiveDuration", 1.0)));
        double pct = std::clamp(double(p.get("normalized_age", 0.0)) / dur, 0.0, 1.0);
        ctx["Output." + alias + ".On Off Percentage"] = pct;
        return true;
    }
    if (name == "ScaleSpriteSizeBySpeed") {
        double threshold = std::max(double(v("VelocityThreshold", 1.)), .0001),
               speed = NBNativeValues::vector3(v("SourceVelocity", p.get("velocity", Vector3()))).length();
        if (speed <= .00001)
            speed = 0.;
        Vector2 minimum = NBNativeValues::vector2(v("MinScaleFactor", Vector2(1, 1))),
                maximum = NBNativeValues::vector2(v("MaxScaleFactor", Vector2(1, 1)));
        double alpha = std::min(std::max(speed, .0001), threshold) / threshold;
        if (bool(raw("SampleScaleFactorByCurve", false)))
            alpha = NBNativeValues::curve_sample(curve(op, "ScaleFactorCurve", ctx), alpha);
        Vector2 factor = Vector2(p.get("size_scale_factor", Vector2(1, 1))) *
                         minimum.lerp(maximum, std::clamp(alpha, 0., 1.));
        p["size_scale_factor"] = factor;
        p["size"] =
            NBNativeValues::vector2(v("InitialSpriteSize", p.get("initial_size", Vector2(1, 1)))) * factor;
        return true;
    }
    if (name == "DynamicMaterialParameters@1.0" || name == "DynamicMaterialParameters@1.1" ||
        name == "DynamicMaterialParameters@1.2") {
        for (int index = 0; index < 4; ++index) {
            String slot = String::num_int64(index);
            if (!bool(raw(String("WriteParameterIndex") + slot, index == 0)))
                continue;
            String suffix = index == 0 ? String() : slot,
                   source = index == 1 && name.ends_with("@1.0") ? String() : suffix;
            Color color = p.get(String("dynamic") + source, Color(0, 0, 0, 0));
            bool zero_based = raw(String("Index") + slot + String("Param0"), Variant()).get_type() != Variant::NIL;
            for (int component = 0; component < 4; ++component) {
                bool write_c = bool(raw(String("Index") + slot + String("Param") + String::num_int64(component) + String("Write"), true)) &&
                               bool(raw(String("Param") + String::num_int64(component) + String("WriteEnabled") + suffix, true));
                if (write_c)
                    color[component] = double(
                        v(String("Index") + slot + String("Param") + String::num_int64(zero_based ? component : component + 1), 0.));
            }
            p[String("dynamic") + suffix] = color;
        }
        return true;
    }
    if (name == "V2/MeshRotationForce" || name == "MeshRotationForce" || name == "V2/MeshRotationForce@1.0") {
        if (raw("Rotation", Variant()).get_type() != Variant::NIL) {
            const float lever_m = 0.01f * float(v("LeverRadius(cm)", 100.0));
            Vector3 torque = NBNativeValues::vector3(v("Rotation", Vector3())) * (lever_m * lever_m);
            torque = NBNativeValues::transform_between(
                torque, NBNativeValues::enum_name(raw("CoordinateSpace", "Simulation")), "Simulation", ctx, false);
            p["mesh_torque_enabled"] = true;
            p["rotational_force"] = Vector3(p.get("rotational_force", Vector3())) + torque;
            return true;
        }
        String rate_key = raw("RotationRate", Variant()).get_type() != Variant::NIL
                              ? "RotationRate"
                              : (raw("RotationForce", Variant()).get_type() != Variant::NIL ? "RotationForce" : "Torque");
        Vector3 rv = NBNativeValues::vector3(v(rate_key, Vector3())) * double(v("RotationRateScale", 1.0));
        double sp = rv.length();
        if (sp > 1e-5) {
            double ar = Math::deg_to_rad(sp * delta);
            Quaternion dq(rv / sp, ar);
            Quaternion cur = p.get("mesh_orientation", Quaternion());
            p["mesh_orientation"] = (dq * cur).normalized();
            p["rotation"] = double(p.get("rotation", 0.0)) + ar;
        }
        return true;
    }
    if (name == "LinearForce") {
        Vector3 lf = raw("LinearForce", Variant()).get_type() != Variant::NIL
                         ? NBNativeValues::vector3(v("LinearForce", Vector3()))
                         : NBNativeValues::vector3(v("Force", Vector3()));
        double scale = double(v("ForceScale", 1.0));
        p["force"] = NBNativeValues::vector3(p.get("force", Vector3())) + lf * scale;
        return true;
    }
    if (name == "PointForce") {
        Variant origin_raw = raw("ForceOrigin", Variant());
        Vector3 pt = origin_raw.get_type() != Variant::NIL
                         ? NBNativeValues::vector3(v("ForceOrigin", ctx.get("Engine.Emitter.SimulationPosition", Vector3())))
                         : (raw("PointPosition", Variant()).get_type() != Variant::NIL
                                ? NBNativeValues::vector3(v("PointPosition", Vector3()))
                                : NBNativeValues::vector3(ctx.get("Engine.Emitter.SimulationPosition", Vector3())));
        const Vector3 d = NBNativeValues::vector3(v("ParticlePosition", p.get("position", Vector3()))) - pt;
        const bool below = d.length_squared() < 1e-5f * 1e-5f;
        Vector3 direction;
        if (bool(v("UseLinearForce", false)))
            direction = NBNativeValues::vector3(v("LinearForceVector", Vector3(1, 0, 0)));
        else if (!below)
            direction = d.normalized();
        else {
            const Dictionary calls = ctx.get("source_rng", Dictionary());
            const String key = NBNativeRuntimeOperations::fast_stable_id(op) + String("/$PointFallback");
            if (calls.has(key)) {
                const Vector2 angles = NBNativeSourceRandom::sample(
                        calls[key], Vector2(0, -1), Vector2(6.28319f, 1), ctx.get("source_unique_id", 0),
                        ctx.get("source_seed", 0), false, ctx);
                const float radial = std::sqrt(1.0f - angles.y * angles.y);
                direction = Vector3(std::cos(angles.x) * radial, std::sin(angles.x) * radial, angles.y);
            } else
                direction = NBNativeValues::vector3(v("FallbackVector", Vector3()));
        }
        double strength = double(v("ForceStrength", 500.0));
        if (bool(v("UseFalloff", true))) {
            const double rad = raw("ForceFalloffDistance", Variant()).get_type() != Variant::NIL
                               ? double(v("ForceFalloffDistance", 500.0)) : double(v("FalloffDistance", 500.0));
            // The fallback direction keeps its magnitude, but contributes zero distance.
            const double t = std::min(below ? 0.0 : double(d.length()), rad) / std::max(rad, 0.0001);
            strength *= bool(v("InvertFalloff", false)) ? (1.0 - t) : t;
        }
        p["force"] = NBNativeValues::vector3(p.get("force", Vector3())) + direction * strength;
        return true;
    }
    if (name == "AerodynamicDrag") {
        bool use_lin = bool(raw("UseLinearDrag", true));
        bool use_rot = bool(raw("UseRotationalDrag", false));
        double drag_val = raw("AerodynamicDrag", Variant()).get_type() != Variant::NIL
                              ? double(v("AerodynamicDrag", 0.5))
                              : double(v("Drag", 0.5));
        if (use_lin) {
            Vector3 advection = p.get("advection_velocity", Vector3());
            Vector3 relative = NBNativeValues::vector3(p.get("velocity", Vector3())) - advection;
            double speed = relative.length();
            Vector3 travel = speed > 1e-6 ? relative / speed : Vector3(0, 1, 0);
            Quaternion orientation = p.get("mesh_orientation", Quaternion());
            Vector3 normal = orientation.xform(NBNativeValues::vector3(v("SurfaceNormalAxis", Vector3(1, 0, 0))));
            normal = normal.length() > 1e-5 ? normal.normalized() : Vector3(1, 0, 0);
            double facing = travel.dot(normal);
            double angle = std::clamp(1.0 - std::acos(std::clamp(std::abs(facing), 0.0, 1.0)) * 0.63662, 0.0, 1.0);
            auto coefficient = [&](const String &key) {
                return std::clamp(double(NBNativeValues::curve_sample(curve(op, key, ctx), angle)), 0.0, 1.0);
            };
            Vector3 lift = (normal - travel * facing) * ((facing < 0.0) - (facing > 0.0));
            lift = lift.length() > 1e-6 ? lift.normalized() : Vector3(0, 0, 1);
            double retained = speed * (1.0 - coefficient("DragShapeCurve"));
            Vector3 flow = travel * retained + lift * speed * coefficient("LiftShapeCurve") *
                           std::clamp(double(v("LiftContribution", 0.0)), 0.0, 1.0);
            p["advection_velocity"] = advection + (flow.length() > 1e-5 ? flow.normalized() : Vector3(0, 0, 1)) * retained;
            p["drag"] = double(p.get("drag", 0.0)) + drag_val * 100.0;
            p["drag_ignore_mass"] = v("IgnoreMass", true);
        }
        if (use_rot) {
            double rot_drag = double(v("AerodynamicRotationalDrag", 0.05));
            p["rotational_drag"] = (double(p.get("rotational_drag", 0.0)) + rot_drag * 100.0) * 0.01;
        }
        return true;
    }
    if (name == "AlignSpriteToMeshOrientation") {
        Variant oq_v = v("OrientationQuaternion", p.get("mesh_orientation", Quaternion()));
        Quaternion q = oq_v.get_type() == Variant::QUATERNION ? Quaternion(oq_v) : Quaternion(p.get("mesh_orientation", Quaternion()));
        q = q.length_squared() > 1e-6 ? q.normalized() : Quaternion();
        Dictionary attrs = p.get("attributes", Dictionary());
        for (const char *field : {"Facing", "Alignment"}) {
            if (!bool(v(String("Set") + field, true))) continue;
            String pin = String("MeshOrientationRelativeSprite") + field + "Vector";
            if (raw(pin, Variant()).get_type() == Variant::NIL) pin = String(field) + "Direction";
            Vector3 fallback = String(field) == "Facing" ? Vector3(0,0,1) : Vector3(0,1,0);
            Vector3 direction = q.xform(NBNativeValues::vector3(v(pin, fallback), fallback));
            String key = String(field).to_lower();
            p[key] = direction;
            p["sprite_" + key] = direction;
            attrs[String("Particles.Sprite") + field] = direction;
        }
        p["attributes"] = attrs;
        return true;
    }
    if (name == "/NiagaraFluids/Modules/Particles/SetFluidSourceAttributes@2.0" ||
        name == "/NiagaraFluids/Modules/Particles/SetFluidSourceAttributes@3.0" ||
        name == "/NiagaraFluids/Modules/Particles/SetFluidSourceAttributes") {
        return true;
    }
    return execute_advanced(op, p, ctx, delta);
}
} // namespace godot
