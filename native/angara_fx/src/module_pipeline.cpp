#include "module_execution.h"
#include "attribute_values.h"
#include "curve_evaluator.h"
#include "module_math.h"
#include "particle_context.h"
#include "particle_forces.h"
#include "runtime_operation.h"
#include "value_evaluator.h"
#include <godot_cpp/classes/random_number_generator.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
namespace godot {
namespace {
Dictionary particle_defaults(const Dictionary &plan) {
    Dictionary particle;
    particle["id"] = 0;
    particle["birth_time"] = 0.;
    for (const char *key : {"age", "normalized_age", "drag", "rotation", "rotational_drag", "subimage_index",
                            "material_random", "camera_offset"})
        particle[key] = 0.;
    particle["lifetime"] = 1.;
    particle["mass"] = 1.;
    particle["ribbon_width"] = 1.;
    for (const char *key : {"alive", "first_frame", "newborn", "drag_ignore_mass"})
        particle[key] = true;
    particle["spawn_execution_index"] = 0;
    particle["spawn_execution_count"] = 1;
    particle["update_execution_index"] = 0;
    particle["update_execution_count"] = 1;
    particle["position"] = Vector3();
    for (const char *key : {"velocity", "previous_velocity", "initial_position", "force",
                            "advection_velocity", "presolve_position", "presolve_velocity", "presolve_force"})
        particle[key] = Vector3();
    particle["alignment"] = Vector3(0, 1, 0);
    for (const char *key : {"size", "initial_size", "size_scale_factor"})
        particle[key] = Vector2(1, 1);
    particle["mesh_scale"] = plan["mesh_scale_default"];
    particle["initial_mesh_scale"] = plan["mesh_scale_default"];
    particle["mesh_scale_factor"] = Vector3(1, 1, 1);
    for (const char *key : {"mesh_orientation", "initial_mesh_orientation", "initial_rotation"})
        particle[key] = Quaternion();
    particle["mesh_index"] = 0;
    for (const char *key : {"color", "initial_color", "dynamic1"})
        particle[key] = Color(1, 1, 1, 1);
    for (const char *key : {"dynamic", "dynamic2", "dynamic3"})
        particle[key] = Color(0, 0, 0, 0);
    particle["uv_flip"] = 1.;
    particle["uv_flip_y"] = 1.;
    particle["cache"] = Dictionary();
    particle["rng"] = Variant();
    Dictionary layout = plan.get("attribute_layout", Dictionary()), attributes;
    Array fields = layout.get("particle", Array());
    for (int n = 0; n < fields.size(); ++n) {
        Dictionary field = fields[n];
        attributes[field["name"]] = NBNativeAttributeValues::zero(field["type"]);
    }
    particle["attributes"] = attributes;
    return particle;
}
} // namespace
void NBNativeParticleModules::spawn(Dictionary emitter, double birth_time, const Transform3D &birth_transform,
                                    int64_t execution_index, int64_t execution_count, const Dictionary &frame,
                                    const Dictionary &schema) {
    spawn_initialized(emitter, birth_time, birth_transform, execution_index, execution_count, frame, schema,
                      particle_defaults(emitter["plan"]));
}
void NBNativeParticleModules::spawn_with_defaults(Dictionary emitter, double birth_time, const Transform3D &birth_transform,
                                    int64_t execution_index, int64_t execution_count, const Dictionary &frame,
                                    const Dictionary &schema, Dictionary &batch_defaults) {
    if (batch_defaults.is_empty())
        batch_defaults = particle_defaults(emitter["plan"]);
    spawn_initialized(emitter, birth_time, birth_transform, execution_index, execution_count, frame, schema,
                      batch_defaults.duplicate(true));
}
void NBNativeParticleModules::spawn_initialized(Dictionary emitter, double birth_time, const Transform3D &birth_transform,
                                    int64_t execution_index, int64_t execution_count, const Dictionary &frame,
                                    const Dictionary &schema, Dictionary particle) {
    Dictionary plan = emitter["plan"];
    Ref<RandomNumberGenerator> rng, stream = emitter["rng"];
    rng.instantiate();
    rng->set_seed(stream->randi());
    particle["id"] = emitter["emitted"];
    particle["spawn_group"] = frame.get("spawn_group", 0);
    particle["birth_time"] = birth_time;
    particle["spawn_execution_index"] = execution_index;
    particle["spawn_execution_count"] = execution_count;
    particle["position"] = bool(plan["local_space"]) ? Vector3() : NBNativeValues::godot_to_unreal(birth_transform.origin);
    particle["rng"] = rng;
    if (emitter.has("native_vm") && Dictionary(emitter["native_vm"]).has("ParticleSpawn") &&
        !bool(plan.get("vm_authored_spawn", false)))
        particle["vm_needs_spawn"] = true;
    else if (emitter.has("gpu") && !bool(emitter.get("host_volume_carrier", false))) {
        particle["gpu_needs_spawn"] = true;
        particle["gpu_seed"] = rng->get_seed();
        particle["gpu_birth_transform"] = birth_transform;
        if (frame.has("gpu_spawn_start")) {
            particle["gpu_spawn_start"] = frame["gpu_spawn_start"];
            particle["gpu_spawn_interval"] = frame["gpu_spawn_interval"];
        }
    } else {
        Dictionary layout = plan.get("attribute_layout", Dictionary()), attributes = particle["attributes"];
        Dictionary spawn_frame = frame.duplicate();
        spawn_frame["spawning"] = true;
        Dictionary ctx =
            NBNativeParticleContext::for_particle(particle, emitter, 0., birth_time, birth_transform,
                                                  spawn_frame, schema["builtins"], schema["extra"]);
        if (plan.has("source_rng")) {
            Dictionary source = plan["source_rng"], stages = source["stages"], curves = source["curves"],
                       math = source.get("cpu_math", Dictionary());
            ctx["source_rng"] = stages["ParticleSpawn"];
            ctx["source_curves"] = curves["ParticleSpawn"];
            ctx["source_cpu_math"] = math.get("ParticleSpawn", Dictionary());
        }
        Dictionary stages = plan["stages"];
        Array operations = stages.get("ParticleSpawn", Array());
        for (int n = 0; n < operations.size(); ++n) {
            Ref<Resource> operation = operations[n];
            if (operation.is_valid() && bool(operation->get("enabled"))) {
                execute(operation, particle, ctx, 0., schema["builtins"]);
                NBNativeParticleContext::refresh_operation(operation, ctx, particle, schema["writes"],
                                                           schema["builtins"], schema["extra"]);
            }
        }
        for (const char *key : {"mesh_scale", "mesh_orientation", "position", "color", "size"})
            particle[String("initial_") + key] = particle[key];
        Dictionary initial = layout.get("initial", Dictionary());
        Array keys = initial.keys();
        for (int n = 0; n < keys.size(); ++n)
            attributes[keys[n]] = attributes[initial[keys[n]]];
    }
    Array particles = emitter["particles"];
    particles.append(particle);
    emitter["emitted"] = int64_t(emitter["emitted"]) + 1;
}
void NBNativeParticleModules::update(Dictionary emitter, double delta, double time, const Dictionary &frame,
                                     const Dictionary &schema) {
    Dictionary plan = emitter["plan"], stages = plan["stages"];
    Array operations = stages.get("ParticleUpdate", Array()), particles = emitter["particles"];
    const int pcount = particles.size();
    if (pcount == 0)
        return;

    // Pre-cache enabled operations and their indexed inputs ONCE per emitter per frame.
    struct ActiveOp {
        Ref<Resource> ref;
        NBCachedOp meta;
    };
    std::vector<ActiveOp> active_ops;
    active_ops.reserve(size_t(operations.size()));
    for (int index = 0; index < operations.size(); ++index) {
        Ref<Resource> operation = operations[index];
        if (operation.is_null() || !bool(operation->get("enabled")))
            continue;
        ActiveOp ao;
        ao.ref = operation;
        ao.meta.op = operation.ptr();
        ao.meta.stable_id = operation->get("stable_id");
        ao.meta.module_name = operation->get("module_name");
        ao.meta.alias_name = operation->get("alias_name");
        ao.meta.operation_kind = operation->get("operation_kind");
        ao.meta.target_type = operation->get("target_type");
        Variant idx_v = operation->get("indexed");
        if (idx_v.get_type() == Variant::DICTIONARY) {
            ao.meta.indexed = idx_v;
            ao.meta.has_indexed = true;
        }
        active_ops.push_back(std::move(ao));
    }

    TypedArray<Dictionary> survivors;
    Transform3D transform = frame.get("source_transform", Transform3D());
    const bool no_interp = String(plan.get("spawn_update_mode", "RunUpdateScript")) == "NoInterpolation";
    const bool has_source_rng = plan.has("source_rng");
    Dictionary source_cpu_math_interp, source_cpu_math_update;
    if (has_source_rng) {
        Dictionary source = plan["source_rng"], math = source.get("cpu_math", Dictionary());
        source_cpu_math_update = math.get("ParticleUpdate", Dictionary());
        source_cpu_math_interp = math.get("InterpolatedUpdate", source_cpu_math_update);
    }

    Dictionary builtins = schema["builtins"];
    Dictionary extra = schema["extra"];
    Dictionary writes = schema["writes"];

    // Fast C++ POD update path: compiles standard ParticleUpdate modules ONCE per emitter per frame
    // into pure C++ structs + 65-sample curve LUTs, eliminating ~600 GDExtension FFI calls per particle.
    if (!has_source_rng && !active_ops.empty()) {
        constexpr int LUT_N = 65;
        enum PodKind {
            POD_STATE,
            POD_VECTOR_FORCE,
            POD_DRAG,
            POD_CURL,
            POD_VORTEX,
            POD_SCALE_COLOR,
            POD_SCALE_SPRITE,
            POD_SCALE_MESH,
            POD_SUBUV,
            POD_CAM_OFFSET,
            POD_ROT_RATE,
            POD_DYN_PARAM,
            POD_SOLVE,
        };
        struct PodScalar {
            bool is_curve = false;
            double c = 0.0;
            std::array<float, LUT_N> lut{};
            inline double eval(double t) const {
                if (!is_curve)
                    return c;
                double u = std::clamp(t, 0.0, 1.0) * double(LUT_N - 1);
                int i0 = int(u);
                int i1 = i0 + 1 < LUT_N ? i0 + 1 : LUT_N - 1;
                double frac = u - double(i0);
                return double(lut[i0]) + (double(lut[i1]) - double(lut[i0])) * frac;
            }
        };
        struct PodVec3 {
            bool is_curve = false;
            Vector3 c;
            std::array<Vector3, LUT_N> lut{};
            inline Vector3 eval(double t) const {
                if (!is_curve)
                    return c;
                double u = std::clamp(t, 0.0, 1.0) * double(LUT_N - 1);
                int i0 = int(u);
                int i1 = i0 + 1 < LUT_N ? i0 + 1 : LUT_N - 1;
                double frac = u - double(i0);
                return lut[i0].lerp(lut[i1], float(frac));
            }
        };
        struct PodVec2 {
            bool is_curve = false;
            Vector2 c = Vector2(1, 1);
            std::array<Vector2, LUT_N> lut{};
            inline Vector2 eval(double t) const {
                if (!is_curve)
                    return c;
                double u = std::clamp(t, 0.0, 1.0) * double(LUT_N - 1);
                int i0 = int(u);
                int i1 = i0 + 1 < LUT_N ? i0 + 1 : LUT_N - 1;
                double frac = u - double(i0);
                return lut[i0].lerp(lut[i1], float(frac));
            }
        };
        struct PodOp {
            PodKind kind = POD_STATE;
            bool b0 = false, b1 = false, b2 = false, b3 = false;
            int i0 = 0, i1 = 0;
            double d0 = 0.0, d1 = 0.0, d2 = 0.0, d3 = 0.0;
            Vector3 v0, v1, v2;
            PodScalar s0, s1;
            PodVec2 v2_0;
            PodVec3 v3_0;
            // For DynamicMaterialParameters (up to 4 slots x 4 components)
            uint8_t dyn_slot_mask = 0;
            uint8_t dyn_comp_mask[4] = {0, 0, 0, 0};
            PodScalar dyn_vals[4][4];
        };

        auto is_default_age_index = [](const Variant &idx_v) -> bool {
            if (idx_v.get_type() == Variant::NIL)
                return true;
            if (idx_v.get_type() == Variant::DICTIONARY) {
                Dictionary d = idx_v;
                if (String(d.get("kind", "")) == "reference") {
                    String rn = String(d.get("name", ""));
                    return rn == "Particles.NormalizedAge" || rn.is_empty();
                }
            }
            return false;
        };

        auto compile_scalar = [&](const Variant &raw_v, double fallback, const Dictionary &em_ctx,
                                  PodScalar &out) -> bool {
            if (raw_v.get_type() == Variant::NIL) {
                out.is_curve = false;
                out.c = fallback;
                return true;
            }
            if (raw_v.get_type() == Variant::FLOAT || raw_v.get_type() == Variant::INT ||
                raw_v.get_type() == Variant::BOOL) {
                out.is_curve = false;
                out.c = double(raw_v);
                return true;
            }
            if (raw_v.get_type() == Variant::DICTIONARY) {
                Dictionary d = raw_v;
                String k = d.get("kind", "");
                if (k == "curve") {
                    Dictionary c = NBNativeValues::resolve_curve(d, em_ctx);
                    out.is_curve = true;
                    for (int i = 0; i < LUT_N; ++i)
                        out.lut[i] = float(NBNativeValues::curve_sample(c, double(i) / double(LUT_N - 1)));
                    return true;
                }
                if (k == "call" && String(d.get("name", "")) == "FloatFromCurve") {
                    Array args = d.get("arguments", Array());
                    Variant idx_v = NBNativeValues::indexed_argument(d, args, "CurveIndex", Variant());
                    if (!is_default_age_index(idx_v))
                        return false;
                    Variant sc_v = NBNativeValues::indexed_argument(d, args, "ScaleCurve", 1.0);
                    if (sc_v.get_type() == Variant::DICTIONARY)
                        return false;
                    double sc = double(sc_v);
                    Dictionary c = NBNativeValues::resolve_curve(
                        NBNativeValues::indexed_argument(d, args, "FloatCurve", Dictionary()), em_ctx);
                    out.is_curve = true;
                    for (int i = 0; i < LUT_N; ++i)
                        out.lut[i] = float(NBNativeValues::curve_sample(c, double(i) / double(LUT_N - 1)) * sc);
                    return true;
                }
                if (k == "reference") {
                    String rn = d.get("name", "");
                    if (rn.begins_with("Particles.") || rn.begins_with("StackContext.") ||
                        rn.begins_with("Transient.") || rn.begins_with("Output."))
                        return false;
                    Variant ev = NBNativeValues::evaluate(raw_v, em_ctx, String());
                    if (ev.get_type() == Variant::FLOAT || ev.get_type() == Variant::INT ||
                        ev.get_type() == Variant::BOOL) {
                        out.is_curve = false;
                        out.c = double(ev);
                        return true;
                    }
                }
                return false;
            }
            return false;
        };

        auto compile_vec3 = [&](const Variant &raw_v, const Vector3 &fallback, const Dictionary &em_ctx,
                                PodVec3 &out) -> bool {
            if (raw_v.get_type() == Variant::NIL) {
                out.is_curve = false;
                out.c = fallback;
                return true;
            }
            if (raw_v.get_type() == Variant::VECTOR3 || raw_v.get_type() == Variant::ARRAY) {
                out.is_curve = false;
                out.c = NBNativeValues::vector3(raw_v, fallback);
                return true;
            }
            if (raw_v.get_type() == Variant::DICTIONARY) {
                Dictionary d = raw_v;
                String k = d.get("kind", "");
                if (k == "call" && String(d.get("name", "")) == "VectorFromCurve") {
                    Array args = d.get("arguments", Array());
                    Variant idx_v = NBNativeValues::indexed_argument(d, args, "CurveIndex", Variant());
                    if (!is_default_age_index(idx_v))
                        return false;
                    Variant sc_v = NBNativeValues::indexed_argument(d, args, "ScaleCurve", Vector3(1, 1, 1));
                    if (sc_v.get_type() == Variant::DICTIONARY)
                        return false;
                    Vector3 sc = NBNativeValues::vector3(sc_v, Vector3(1, 1, 1));
                    Dictionary c = NBNativeValues::resolve_vector3_curve(
                        NBNativeValues::indexed_argument(d, args, "VectorCurve", Variant()), em_ctx);
                    out.is_curve = true;
                    for (int i = 0; i < LUT_N; ++i)
                        out.lut[i] = NBNativeCurves::sample_vector3(c, double(i) / double(LUT_N - 1)) * sc;
                    return true;
                }
                if (k == "call" && String(d.get("name", "")) == "VectorFromFloat") {
                    Array args = d.get("arguments", Array());
                    PodScalar ps;
                    if (!compile_scalar(NBNativeValues::indexed_argument(d, args, "Value", 1.0), 1.0, em_ctx, ps))
                        return false;
                    out.is_curve = ps.is_curve;
                    if (!ps.is_curve) {
                        out.c = Vector3(float(ps.c), float(ps.c), float(ps.c));
                    } else {
                        for (int i = 0; i < LUT_N; ++i)
                            out.lut[i] = Vector3(ps.lut[i], ps.lut[i], ps.lut[i]);
                    }
                    return true;
                }
                if (k == "reference") {
                    String rn = d.get("name", "");
                    if (rn.begins_with("Particles.") || rn.begins_with("StackContext.") ||
                        rn.begins_with("Transient.") || rn.begins_with("Output."))
                        return false;
                    Variant ev = NBNativeValues::evaluate(raw_v, em_ctx, String());
                    if (ev.get_type() == Variant::VECTOR3 || ev.get_type() == Variant::ARRAY) {
                        out.is_curve = false;
                        out.c = NBNativeValues::vector3(ev, fallback);
                        return true;
                    }
                }
                return false;
            }
            return false;
        };

        auto compile_vec2 = [&](const Variant &raw_v, const Vector2 &fallback, const Dictionary &em_ctx,
                                PodVec2 &out) -> bool {
            if (raw_v.get_type() == Variant::NIL) {
                out.is_curve = false;
                out.c = fallback;
                return true;
            }
            if (raw_v.get_type() == Variant::VECTOR2 || raw_v.get_type() == Variant::FLOAT ||
                raw_v.get_type() == Variant::INT || raw_v.get_type() == Variant::ARRAY) {
                out.is_curve = false;
                out.c = NBNativeValues::vector2(raw_v, fallback);
                return true;
            }
            if (raw_v.get_type() == Variant::DICTIONARY) {
                Dictionary d = raw_v;
                String k = d.get("kind", "");
                if (k == "call" && String(d.get("name", "")) == "Vector2DFromCurve") {
                    Array args = d.get("arguments", Array());
                    Variant idx_v = NBNativeValues::indexed_argument(d, args, "CurveIndex", Variant());
                    if (!is_default_age_index(idx_v))
                        return false;
                    Variant sc_v = NBNativeValues::indexed_argument(d, args, "ScaleCurve", Vector2(1, 1));
                    if (sc_v.get_type() == Variant::DICTIONARY)
                        return false;
                    Vector2 sc = NBNativeValues::vector2(sc_v, Vector2(1, 1));
                    Dictionary c = NBNativeValues::resolve_vector2_curve(
                        NBNativeValues::indexed_argument(d, args, "Vector2Curve", Variant()), em_ctx);
                    out.is_curve = true;
                    for (int i = 0; i < LUT_N; ++i)
                        out.lut[i] = NBNativeCurves::sample_vector2(c, double(i) / double(LUT_N - 1)) * sc;
                    return true;
                }
                if (k == "call" && String(d.get("name", "")) == "Vector2DFromFloat") {
                    Array args = d.get("arguments", Array());
                    PodScalar ps;
                    if (!compile_scalar(NBNativeValues::indexed_argument(d, args, "Value", 1.0), 1.0, em_ctx, ps))
                        return false;
                    out.is_curve = ps.is_curve;
                    if (!ps.is_curve) {
                        out.c = Vector2(float(ps.c), float(ps.c));
                    } else {
                        for (int i = 0; i < LUT_N; ++i)
                            out.lut[i] = Vector2(ps.lut[i], ps.lut[i]);
                    }
                    return true;
                }
                return false;
            }
            return false;
        };

        // Light emitter-level context for resolving Space transforms & User.* parameters ONCE.
        Dictionary em_ctx;
        em_ctx["local_space"] = plan["local_space"];
        em_ctx["source_transform"] = transform;
        em_ctx["Emitter.Age"] = time;
        em_ctx["System.Age"] = time;
        Vector3 owner_scale = transform.basis.get_scale();
        Vector3 ue_owner_scale(owner_scale.z, owner_scale.x, owner_scale.y);
        em_ctx["Engine.Owner.Scale"] = ue_owner_scale;
        bool local_space = bool(plan["local_space"]);
        Vector3 sim_pos = local_space ? Vector3() : NBNativeValues::godot_to_unreal(transform.origin);
        em_ctx["Engine.Emitter.SimulationPosition"] = sim_pos;
        if (frame.has("parameters"))
            em_ctx.merge(Dictionary(frame["parameters"]), false);

        std::vector<PodOp> pod_ops;
        pod_ops.reserve(active_ops.size());
        bool can_pod = true;
        uint32_t read_mask = 0;
        uint32_t write_mask = 0;
        enum FieldBit : uint32_t {
            FB_POS = 1u << 0,
            FB_VEL = 1u << 1,
            FB_MASS = 1u << 2,
            FB_COLOR = 1u << 3,
            FB_INIT_COLOR = 1u << 4,
            FB_SIZE = 1u << 5,
            FB_INIT_SIZE = 1u << 6,
            FB_MESH_SCALE = 1u << 7,
            FB_INIT_MESH_SCALE = 1u << 8,
            FB_ROT = 1u << 9,
            FB_ANG_VEL = 1u << 10,
            FB_MESH_ORI = 1u << 11,
            FB_SUBIMAGE = 1u << 12,
            FB_CAM_OFF = 1u << 13,
            FB_DYN0 = 1u << 14,
            FB_DYN1 = 1u << 15,
            FB_DYN2 = 1u << 16,
            FB_DYN3 = 1u << 17,
            FB_PRESOLVE = 1u << 18,
            FB_MAT_RAND = 1u << 19,
        };

        auto op_in = [](const NBCachedOp &m, const String &k, const Variant &fb, int occ = 0) -> Variant {
            return m.has_indexed ? NBNativeRuntimeOperations::input_value(m.indexed, k, fb, occ) : fb;
        };

        for (size_t oi = 0; oi < active_ops.size() && can_pod; ++oi) {
            const ActiveOp &ao = active_ops[oi];
            const NBCachedOp &m = ao.meta;
            if (!m.has_indexed || m.operation_kind == "assignment") {
                can_pod = false;
                break;
            }
            const String &nm = m.module_name;
            PodOp po;
            if (nm == "ParticleState" || nm == "ParticleState@1.0" || nm == "ParticleState@1.1") {
                if (!bool(op_in(m, "KillParticlesWhenLifetimeHasElapsed", true))) {
                    can_pod = false;
                    break;
                }
                if (op_in(m, "Lifetime", Variant()).get_type() != Variant::NIL ||
                    op_in(m, "DeltaTime", Variant()).get_type() != Variant::NIL) {
                    can_pod = false;
                    break;
                }
                po.kind = POD_STATE;
                po.b0 = (nm == "ParticleState@1.0");
            } else if (nm == "GravityForce" || nm == "AccelerationForce") {
                const bool gravity = nm == "GravityForce";
                const Vector3 fallback = gravity ? Vector3(0, 0, -980) : Vector3();
                PodVec3 gv;
                if (!compile_vec3(op_in(m, gravity ? "Gravity" : "Acceleration", fallback), fallback, em_ctx, gv) ||
                    gv.is_curve) {
                    can_pod = false;
                    break;
                }
                String space = NBNativeValues::enum_name(op_in(m, "CoordinateSpace", "World"));
                po.kind = POD_VECTOR_FORCE;
                po.b0 = gravity;
                po.v0 = NBNativeValues::transform_between(gv.c, space, "Simulation", em_ctx, false);
                if (gravity)
                    read_mask |= FB_MASS;
            } else if (nm == "Drag" || nm == "Drag@1.0" || nm == "Drag@1.1") {
                po.kind = POD_DRAG;
                po.b0 = bool(op_in(m, "UseLinearDrag", true));
                po.b1 = (nm == "Drag@1.0");
                po.b2 = bool(op_in(m, "IgnoreMass", true));
                po.b3 = bool(op_in(m, "UseRotationalDrag", false));
                if (po.b0) {
                    if (!compile_scalar(op_in(m, "Drag", 0.0), 0.0, em_ctx, po.s0)) {
                        can_pod = false;
                        break;
                    }
                }
                if (po.b3) {
                    if (!compile_scalar(op_in(m, "RotationalDrag", 1.0), 1.0, em_ctx, po.s1)) {
                        can_pod = false;
                        break;
                    }
                }
            } else if (nm == "V2/CurlNoiseForce@1.0" || nm == "V2/CurlNoiseForce@1.1" || nm == "V2/CurlNoiseForce@1.2") {
                Variant sp_in = op_in(m, "SamplePosition", Variant());
                if (sp_in.get_type() != Variant::NIL) {
                    if (sp_in.get_type() != Variant::DICTIONARY ||
                        String(Dictionary(sp_in).get("kind", "")) != "reference" ||
                        String(Dictionary(sp_in).get("name", "")) != "Particles.Position") {
                        can_pod = false;
                        break;
                    }
                }
                PodVec3 rv, pv;
                PodScalar fr, st;
                if (!compile_vec3(op_in(m, "RandomizationVector", Vector3(.65, .125, .37)), Vector3(.65, .125, .37), em_ctx, rv) ||
                    rv.is_curve ||
                    !compile_scalar(op_in(m, "NoiseFrequency", 10.0), 10.0, em_ctx, fr) || fr.is_curve ||
                    !compile_scalar(op_in(m, "NoiseStrength", 10.0), 10.0, em_ctx, st)) {
                    can_pod = false;
                    break;
                }
                bool pan = bool(op_in(m, "PanNoise", false));
                if (pan) {
                    if (!compile_vec3(op_in(m, "PanNoiseField", Vector3(.2, .5, .9)), Vector3(.2, .5, .9), em_ctx, pv) ||
                        pv.is_curve) {
                        can_pod = false;
                        break;
                    }
                }
                String qn = NBNativeValues::enum_name(op_in(m, "NoiseQuality/Cost", "NewEnumerator1"));
                int q = (qn == "Baked" || qn == "NewEnumerator0") ? 0 : (qn == "NewEnumerator1" ? 1 : (qn == "NewEnumerator2" ? 2 : -1));
                if (q < 0) {
                    can_pod = false;
                    break;
                }
                if (!emitter.has("curl_phases"))
                    emitter["curl_phases"] = Dictionary();
                Dictionary phases = emitter["curl_phases"];
                if (!phases.has(m.stable_id)) {
                    NBCachedOpScope sc(&m);
                    Ref<Resource> src_em = plan.get("source", Variant());
                    int64_t rseed = src_em.is_valid() ? int64_t(NBNativeValues::input_value(src_em->get("settings"), "RandomSeed", 0)) : 0;
                    phases[m.stable_id] = NBNativeCurlNoise::ordinary_phase(ao.ref, rseed);
                }
                double rand_phase = double(phases[m.stable_id]);
                po.kind = POD_CURL;
                po.i0 = q;
                po.b0 = (nm == "V2/CurlNoiseForce@1.2");
                po.b1 = bool(op_in(m, "ScaleCurlLookupByEngineOwnerScale", true));
                po.b2 = pan;
                po.b3 = (NBNativeValues::enum_name(op_in(m, "CoordinateSpace", "World")) == "Local");
                po.v0 = rv.c * float(rand_phase);
                po.v1 = pan ? (pv.c * float(time)) : Vector3();
                po.v2 = Vector3(std::abs(ue_owner_scale.x) > 1e-8 ? float(1.0 / ue_owner_scale.x) : 0.f,
                                std::abs(ue_owner_scale.y) > 1e-8 ? float(1.0 / ue_owner_scale.y) : 0.f,
                                std::abs(ue_owner_scale.z) > 1e-8 ? float(1.0 / ue_owner_scale.z) : 0.f);
                po.d0 = NBNativeCPUMath::f32(NBNativeCPUMath::f32(fr.c) / 1000.0);
                po.s0 = st;
                read_mask |= FB_POS;
            } else if (nm == "VortexForce" || nm == "VortexForce@1.1") {
                if (!bool(op_in(m, "WritetoIntrinsicParameters", true))) {
                    can_pod = false;
                    break;
                }
                Variant inf_pos = op_in(m, "VortexInfluencePosition", Variant());
                if (inf_pos.get_type() != Variant::NIL) {
                    if (inf_pos.get_type() != Variant::DICTIONARY ||
                        String(Dictionary(inf_pos).get("name", "")) != "Particles.Position") {
                        can_pod = false;
                        break;
                    }
                }
                PodVec3 vo, voff, vax;
                PodScalar vamt, vpull, vrad, vexp;
                if (!compile_vec3(op_in(m, "VortexOrigin", sim_pos), sim_pos, em_ctx, vo) || vo.is_curve ||
                    !compile_vec3(op_in(m, "VortexAxis", Vector3(0, 0, 1)), Vector3(0, 0, 1), em_ctx, vax) || vax.is_curve ||
                    !compile_scalar(op_in(m, "VortexForceAmount", 200.0), 200.0, em_ctx, vamt) ||
                    !compile_scalar(op_in(m, "OriginPullAmount", 0.0), 0.0, em_ctx, vpull)) {
                    can_pod = false;
                    break;
                }
                Vector3 origin = vo.c;
                if (bool(op_in(m, "UseOriginOffset", false))) {
                    if (!compile_vec3(op_in(m, "VortexOriginOffset", Vector3()), Vector3(), em_ctx, voff) || voff.is_curve) {
                        can_pod = false;
                        break;
                    }
                    origin += NBNativeValues::transform_between(
                        voff.c, NBNativeValues::enum_name(op_in(m, "VortexOriginOffsetCoordinateSpace", "Simulation")),
                        "Simulation", em_ctx, false);
                }
                Vector3 axis = vax.c.length_squared() < 1e-10 ? Vector3(0, 0, 1) : vax.c.normalized();
                axis = NBNativeValues::transform_between(
                    axis, NBNativeValues::enum_name(op_in(m, "VortexAxisCoordinateSpace", "Simulation")),
                    "Simulation", em_ctx, false);
                bool use_fo = bool(op_in(m, "UseInfluenceFalloff", false));
                double fo_rad = 100.0, fo_exp = 1.0;
                bool fo_inv = true;
                if (use_fo) {
                    if (!compile_scalar(op_in(m, "InfluenceFalloffRadius", 100.0), 100.0, em_ctx, vrad) || vrad.is_curve ||
                        !compile_scalar(op_in(m, "InfluenceFalloffExponent", 1.0), 1.0, em_ctx, vexp) || vexp.is_curve) {
                        can_pod = false;
                        break;
                    }
                    fo_rad = std::max(vrad.c, 0.0001);
                    fo_exp = vexp.c;
                    fo_inv = bool(op_in(m, "InvertInfluenceFalloff", true));
                }
                po.kind = POD_VORTEX;
                po.v0 = origin;
                po.v1 = axis;
                po.s0 = vamt;
                po.s1 = vpull;
                po.b0 = use_fo;
                po.b1 = fo_inv;
                po.b2 = bool(op_in(m, "OriginPullOnlyOnVortexAxis", true));
                po.d0 = fo_rad;
                po.d1 = fo_exp;
                read_mask |= FB_POS;
            } else if (nm == "ScaleColor@1.0") {
                if (op_in(m, "ColorValueToScale", Variant()).get_type() != Variant::NIL) {
                    can_pod = false;
                    break;
                }
                po.kind = POD_SCALE_COLOR;
                Variant rgb0 = op_in(m, "ScaleRGB", true);
                bool has_rgb_flag = rgb0.get_type() == Variant::BOOL;
                po.b0 = has_rgb_flag ? bool(rgb0) : true;
                po.b1 = bool(op_in(m, "ScaleA", true));
                if (po.b0) {
                    if (!compile_vec3(op_in(m, "ScaleRGB", Vector3(1, 1, 1), has_rgb_flag ? 1 : 0),
                                      Vector3(1, 1, 1), em_ctx, po.v3_0)) {
                        can_pod = false;
                        break;
                    }
                }
                if (po.b1) {
                    if (!compile_scalar(op_in(m, "ScaleAlpha", 1.0), 1.0, em_ctx, po.s0)) {
                        can_pod = false;
                        break;
                    }
                }
                read_mask |= FB_INIT_COLOR;
                write_mask |= FB_COLOR;
            } else if (nm == "ScaleSpriteSize" || nm == "ScaleSpriteSize@1.0") {
                if (op_in(m, "InitialSpriteSize", Variant()).get_type() != Variant::NIL) {
                    can_pod = false;
                    break;
                }
                po.kind = POD_SCALE_SPRITE;
                po.b0 = (nm == "ScaleSpriteSize");
                if (po.b0) {
                    String sm = NBNativeValues::enum_name(op_in(m, "ScaleSpriteSizeMode", "UniformCurve"));
                    if (sm != "UniformCurve" && sm != "NewEnumerator2") {
                        can_pod = false;
                        break;
                    }
                    if (!is_default_age_index(op_in(m, "UniformCurveIndex", Variant()))) {
                        can_pod = false;
                        break;
                    }
                    Dictionary c = NBNativeValues::resolve_curve(op_in(m, "UniformCurveSpriteScale", Dictionary()), em_ctx);
                    PodScalar sc;
                    if (!compile_scalar(op_in(m, "UniformCurveScale", 1.0), 1.0, em_ctx, sc) || sc.is_curve) {
                        can_pod = false;
                        break;
                    }
                    po.s0.is_curve = true;
                    for (int i = 0; i < LUT_N; ++i)
                        po.s0.lut[i] = float(NBNativeValues::curve_sample(c, double(i) / double(LUT_N - 1)) * sc.c);
                } else {
                    if (!compile_vec2(op_in(m, "ScaleFactor", Vector2(1, 1)), Vector2(1, 1), em_ctx, po.v2_0)) {
                        can_pod = false;
                        break;
                    }
                }
                read_mask |= FB_INIT_SIZE;
                write_mask |= FB_SIZE;
            } else if (nm == "ScaleMeshSize") {
                if (op_in(m, "InitialMeshScale", Variant()).get_type() != Variant::NIL) {
                    can_pod = false;
                    break;
                }
                po.kind = POD_SCALE_MESH;
                if (!compile_vec3(op_in(m, "ScaleFactor", Vector3(1, 1, 1)), Vector3(1, 1, 1), em_ctx, po.v3_0)) {
                    can_pod = false;
                    break;
                }
                read_mask |= FB_INIT_MESH_SCALE;
                write_mask |= FB_MESH_SCALE;
            } else if (nm == "V2/SubUVAnimation@1.0" || nm == "V2/SubUVAnimation@1.1" || nm == "V2/SubUVAnimation") {
                if (NBNativeValues::enum_name(op_in(m, "PlaybackMode", "")) == "LoopsPerSecond" ||
                    NBNativeValues::enum_name(op_in(m, "DefineSubUVSetupManually", "")) == "Automatic" ||
                    bool(op_in(m, "UseStartFrame", false)) || bool(op_in(m, "UseEndFrame", false))) {
                    can_pod = false;
                    break;
                }
                if (!is_default_age_index(op_in(m, "SubUVLookupIndex", Variant()))) {
                    can_pod = false;
                    break;
                }
                PodScalar s_first, s_last, s_loops, s_fps;
                if (!compile_scalar(op_in(m, "StartFrame", 0.0), 0.0, em_ctx, s_first) || s_first.is_curve ||
                    !compile_scalar(op_in(m, "EndFrame", 63.0), 63.0, em_ctx, s_last) || s_last.is_curve ||
                    !compile_scalar(op_in(m, "SubUVLoopCount", 1.0), 1.0, em_ctx, s_loops) || s_loops.is_curve) {
                    can_pod = false;
                    break;
                }
                String sm = NBNativeValues::enum_name(op_in(m, "SubUVAnimationMode", "Linear"));
                po.kind = POD_SUBUV;
                po.i0 = (sm == "Random") ? 1 : (sm == "InfiniteLoop" ? 2 : 0);
                po.d0 = s_first.c;
                po.d1 = s_last.c;
                po.d2 = s_loops.c;
                if (po.i0 == 2) {
                    if (!compile_scalar(op_in(m, "FramesPerSecond", 24.0), 24.0, em_ctx, s_fps) || s_fps.is_curve) {
                        can_pod = false;
                        break;
                    }
                    po.d3 = s_fps.c;
                }
                if (po.i0 == 1)
                    read_mask |= FB_MAT_RAND;
                write_mask |= FB_SUBIMAGE;
            } else if (nm == "CameraOffset") {
                PodScalar co;
                if (!compile_scalar(op_in(m, "CameraOffsetAmount", 0.0), 0.0, em_ctx, co)) {
                    can_pod = false;
                    break;
                }
                po.kind = POD_CAM_OFFSET;
                po.s0 = co;
                write_mask |= FB_CAM_OFF;
            } else if (nm == "SpriteRotationRate") {
                if (op_in(m, "DeltaTime", Variant()).get_type() != Variant::NIL) {
                    can_pod = false;
                    break;
                }
                PodScalar rr;
                if (!compile_scalar(op_in(m, "RotationRate", 1.0), 1.0, em_ctx, rr)) {
                    can_pod = false;
                    break;
                }
                po.kind = POD_ROT_RATE;
                po.s0 = rr;
                read_mask |= FB_ROT;
                write_mask |= FB_ROT;
            } else if (nm == "DynamicMaterialParameters@1.0" || nm == "DynamicMaterialParameters@1.1" ||
                       nm == "DynamicMaterialParameters@1.2") {
                po.kind = POD_DYN_PARAM;
                po.b0 = nm.ends_with("@1.0");
                for (int slot = 0; slot < 4 && can_pod; ++slot) {
                    String ss = String::num_int64(slot);
                    if (!bool(op_in(m, String("WriteParameterIndex") + ss, slot == 0)))
                        continue;
                    po.dyn_slot_mask |= uint8_t(1u << slot);
                    String suffix = slot == 0 ? String() : ss;
                    uint32_t fb = (slot == 0 ? FB_DYN0 : slot == 1 ? FB_DYN1 : slot == 2 ? FB_DYN2 : FB_DYN3);
                    read_mask |= fb;
                    write_mask |= fb;
                    for (int comp = 0; comp < 4; ++comp) {
                        if (!bool(op_in(m, String("Param") + String::num_int64(comp) + String("WriteEnabled") + suffix, true)))
                            continue;
                        po.dyn_comp_mask[slot] |= uint8_t(1u << comp);
                        if (!compile_scalar(op_in(m, String("Index") + ss + String("Param") + String::num_int64(comp + 1), 0.0),
                                            0.0, em_ctx, po.dyn_vals[slot][comp])) {
                            can_pod = false;
                            break;
                        }
                    }
                }
            } else if (nm == "SolveForcesAndVelocity") {
                if (op_in(m, "WritetoIntrinsicProperties", true) != Variant(true) ||
                    op_in(m, "DeltaTime", Variant()).get_type() != Variant::NIL ||
                    op_in(m, "Position", Variant()).get_type() != Variant::NIL ||
                    op_in(m, "Velocity", Variant()).get_type() != Variant::NIL ||
                    op_in(m, "Force", Variant()).get_type() != Variant::NIL ||
                    op_in(m, "Mass", Variant()).get_type() != Variant::NIL) {
                    can_pod = false;
                    break;
                }
                po.kind = POD_SOLVE;
                po.b0 = bool(op_in(m, "WritetoPresolveProperties", true));
                po.b1 = bool(op_in(m, "LimitAcceleration", false));
                po.b2 = bool(op_in(m, "ClampVelocity", false));
                po.b3 = bool(op_in(m, "ManuallyEnableRotationalSolver", false));
                if (po.b1) {
                    PodScalar ma;
                    if (!compile_scalar(op_in(m, "MaxAcceleration", 0.0), 0.0, em_ctx, ma) || ma.is_curve) {
                        can_pod = false;
                        break;
                    }
                    po.d0 = ma.c;
                }
                if (po.b2) {
                    PodScalar mv;
                    if (!compile_scalar(op_in(m, "MaxVelocity", 0.0), 0.0, em_ctx, mv) || mv.is_curve) {
                        can_pod = false;
                        break;
                    }
                    po.d1 = mv.c;
                }
                read_mask |= FB_POS | FB_VEL | FB_MASS;
                write_mask |= FB_POS | FB_VEL;
                if (po.b0)
                    write_mask |= FB_PRESOLVE;
                if (po.b3) {
                    read_mask |= FB_ANG_VEL | FB_MESH_ORI | FB_ROT;
                    write_mask |= FB_ANG_VEL | FB_MESH_ORI | FB_ROT;
                }
            } else {
                can_pod = false;
                break;
            }
            pod_ops.push_back(std::move(po));
        }

        if (can_pod) {
            // Pre-allocate all Dictionary Variant keys ONCE on the stack (zero String allocs in loop!).
            const Variant k_newborn("newborn"), k_alive("alive"), k_birth_time("birth_time");
            const Variant k_age("age"), k_norm_age("normalized_age"), k_lifetime("lifetime"), k_first_frame("first_frame");
            const Variant k_pos("position"), k_vel("velocity"), k_prev_vel("previous_velocity"), k_mass("mass");
            const Variant k_force("force"), k_drag("drag"), k_rdrag("rotational_drag"), k_dim("drag_ignore_mass");
            const Variant k_color("color"), k_init_color("initial_color");
            const Variant k_size("size"), k_init_size("initial_size"), k_size_fac("size_scale_factor");
            const Variant k_mscale("mesh_scale"), k_init_mscale("initial_mesh_scale"), k_mscale_fac("mesh_scale_factor");
            const Variant k_rot("rotation"), k_ang_vel("angular_velocity"), k_mori("mesh_orientation");
            const Variant k_subimg("subimage_index"), k_cam_off("camera_offset");
            const Variant k_mat_rand("material_random"), k_id("id");
            const Variant k_dyn0("dynamic"), k_dyn1("dynamic1"), k_dyn2("dynamic2"), k_dyn3("dynamic3");
            const Variant k_pre_pos("presolve_position"), k_pre_vel("presolve_velocity"), k_pre_force("presolve_force");

            auto f32 = NBNativeCPUMath::f32;
            for (int n = 0; n < pcount; ++n) {
                Dictionary particle = particles[n];
                bool first = bool(particle[k_newborn]);
                if (first) {
                    particle[k_newborn] = false;
                    if (no_interp) {
                        if (bool(particle[k_alive]))
                            survivors.append(particle);
                        continue;
                    }
                }
                double effective = std::clamp(time - double(particle[k_birth_time]), 0.0, delta);
                bool alive = bool(particle[k_alive]);
                double age = double(particle[k_age]);
                double lifetime = double(particle[k_lifetime]);
                double norm = double(particle[k_norm_age]);
                bool first_frame = age <= effective;

                Vector3 pos = (read_mask & FB_POS) ? Vector3(particle[k_pos]) : Vector3();
                Vector3 vel = (read_mask & FB_VEL) ? Vector3(particle[k_vel]) : Vector3();
                double mass = (read_mask & FB_MASS) ? double(particle[k_mass]) : 1.0;
                Vector3 force;
                double drag = 0.0;
                double rot_drag = 0.0;
                bool drag_ignore_mass = true;
                Color color = (read_mask & FB_COLOR) ? Color(particle[k_color]) : Color(1, 1, 1, 1);
                Color init_color = (read_mask & FB_INIT_COLOR) ? Color(particle[k_init_color]) : Color(1, 1, 1, 1);
                Vector2 size;
                Vector2 init_size = (read_mask & FB_INIT_SIZE) ? Vector2(particle[k_init_size]) : Vector2(1, 1);
                Vector2 size_fac(1, 1);
                Vector3 mesh_scale;
                Vector3 init_mesh_scale = (read_mask & FB_INIT_MESH_SCALE) ? Vector3(particle[k_init_mscale]) : Vector3(1, 1, 1);
                Vector3 mesh_scale_fac(1, 1, 1);
                double rot = (read_mask & FB_ROT) ? double(particle[k_rot]) : 0.0;
                Vector3 ang_vel = (read_mask & FB_ANG_VEL) ? Vector3(particle.get(k_ang_vel, Vector3(0, 0, 180))) : Vector3(0, 0, 180);
                Quaternion mori = (read_mask & FB_MESH_ORI) ? Quaternion(particle[k_mori]) : Quaternion();
                double subimg = 0.0;
                double cam_off = 0.0;
                double mat_rand = (read_mask & FB_MAT_RAND) ? double(particle[k_mat_rand]) : 0.0;
                int64_t pid = (read_mask & FB_MAT_RAND) ? int64_t(particle[k_id]) : 0;
                Color dyn[4];
                if (read_mask & FB_DYN0) dyn[0] = particle.get(k_dyn0, Color(0, 0, 0, 0));
                if (read_mask & FB_DYN1) dyn[1] = particle.get(k_dyn1, Color(0, 0, 0, 0));
                if (read_mask & FB_DYN2) dyn[2] = particle.get(k_dyn2, Color(0, 0, 0, 0));
                if (read_mask & FB_DYN3) dyn[3] = particle.get(k_dyn3, Color(0, 0, 0, 0));
                Vector3 pre_pos, pre_vel, pre_force, prev_vel;

                for (size_t oi = 0; oi < pod_ops.size(); ++oi) {
                    const PodOp &po = pod_ops[oi];
                    switch (po.kind) {
                        case POD_STATE: {
                            first_frame = age <= effective;
                            double safe = f32(std::max(lifetime, 0.00001));
                            age = f32(age + f32(effective));
                            if (po.b0) {
                                alive = alive && age < f32(safe - f32(0.0001));
                                norm = f32(age / safe);
                            } else {
                                alive = alive && ((first_frame && lifetime > 0.000001) || age < safe);
                                norm = f32(std::clamp(age / safe, 0.0, 1.0));
                            }
                            break;
                        }
                        case POD_VECTOR_FORCE: {
                            force += po.b0 ? po.v0 * float(mass) : po.v0;
                            break;
                        }
                        case POD_DRAG: {
                            if (po.b0)
                                drag += po.s0.eval(norm);
                            if (!po.b1)
                                drag_ignore_mass = po.b2;
                            if (po.b3)
                                rot_drag += po.s1.eval(norm) * (po.b1 ? 100.0 : 1.0);
                            break;
                        }
                        case POD_CURL: {
                            Vector3 p_sample = pos;
                            if (po.b0) {
                                if (po.b3)
                                    p_sample = NBNativeValues::transform_between(p_sample, "World", "Local", em_ctx, false, true);
                                if (local_space)
                                    p_sample = NBNativeValues::transform_between(p_sample, "Local", "World", em_ctx, true, true);
                            }
                            if (po.b1)
                                p_sample = Vector3(p_sample.x * po.v2.x, p_sample.y * po.v2.y, p_sample.z * po.v2.z);
                            Vector3 pt = (po.v0 + p_sample) * float(po.d0);
                            if (po.b2)
                                pt -= po.v1;
                            pt *= 125.0f;
                            force += NBNativeCurlNoise::sample_cached_quality(po.i0, pt) *
                                     float(f32(po.s0.eval(norm)));
                            break;
                        }
                        case POD_VORTEX: {
                            Vector3 dv = po.v0 - pos;
                            double d2 = dv.length_squared();
                            double dist = d2 < 1e-10 ? 0.0 : std::sqrt(d2);
                            Vector3 dir = d2 < 1e-10 ? Vector3(0, 0, 1) : (dv / float(dist));
                            double infl = 1.0;
                            if (po.b0) {
                                double rng = std::min(dist, po.d0) / po.d0;
                                if (po.b1)
                                    rng = 1.0 - rng;
                                infl = std::pow(rng, po.d1);
                            }
                            Vector3 pull = dir;
                            if (po.b2)
                                pull -= po.v1 * dir.dot(po.v1);
                            double amt = po.s0.eval(norm);
                            double p_amt = po.s1.eval(norm);
                            force += (dir.cross(po.v1) * float(amt) + pull * float(p_amt)) * float(infl);
                            break;
                        }
                        case POD_SCALE_COLOR: {
                            color = init_color;
                            if (po.b0) {
                                Vector3 rgb = po.v3_0.eval(norm);
                                color.r *= rgb.x;
                                color.g *= rgb.y;
                                color.b *= rgb.z;
                            }
                            if (po.b1)
                                color.a *= float(po.s0.eval(norm));
                            break;
                        }
                        case POD_SCALE_SPRITE: {
                            if (po.b0) {
                                float sc = float(po.s0.eval(norm));
                                size_fac *= sc;
                            } else {
                                size_fac *= po.v2_0.eval(norm);
                            }
                            size = init_size * size_fac;
                            break;
                        }
                        case POD_SCALE_MESH: {
                            mesh_scale_fac *= po.v3_0.eval(norm);
                            mesh_scale = init_mesh_scale * mesh_scale_fac;
                            break;
                        }
                        case POD_SUBUV: {
                            if (po.i0 == 1) {
                                double r = std::fmod(std::abs(mat_rand + double(pid) * 0.61803398875), 1.0);
                                subimg = Math::lerp(po.d0, po.d1, r);
                            } else if (po.i0 == 2) {
                                double span = std::max(po.d1 - po.d0, 1.0);
                                subimg = po.d0 + std::fmod(std::max(age * po.d3, 0.0), span);
                            } else {
                                subimg = Math::lerp(po.d0, po.d1, std::fmod(norm * po.d2, 1.0));
                            }
                            break;
                        }
                        case POD_CAM_OFFSET: {
                            cam_off = po.s0.eval(norm);
                            break;
                        }
                        case POD_ROT_RATE: {
                            double deg = f32(f32(Math::rad_to_deg(rot)) + f32(f32(po.s0.eval(norm)) * f32(effective)));
                            rot = Math::deg_to_rad(deg);
                            break;
                        }
                        case POD_DYN_PARAM: {
                            for (int slot = 0; slot < 4; ++slot) {
                                if (!(po.dyn_slot_mask & (1u << slot)))
                                    continue;
                                int src_slot = (slot == 1 && po.b0) ? 0 : slot;
                                Color c = dyn[src_slot];
                                uint8_t cm = po.dyn_comp_mask[slot];
                                for (int comp = 0; comp < 4; ++comp) {
                                    if (cm & (1u << comp))
                                        c[comp] = float(po.dyn_vals[slot][comp].eval(norm));
                                }
                                dyn[slot] = c;
                            }
                            break;
                        }
                        case POD_SOLVE: {
                            double dt = f32(effective);
                            double m_safe = f32(std::max(mass, 0.000001));
                            double inv_m = NBNativeCPUMath::reciprocal(m_safe);
                            if (po.b0) {
                                pre_pos = pos;
                                pre_vel = vel;
                                pre_force = force;
                            }
                            prev_vel = vel;
                            Vector3 accel = force * float(inv_m);
                            if (po.b1 && po.d0 > 0.0 && accel.length_squared() > po.d0 * po.d0)
                                accel = accel.normalized() * float(po.d0);
                            Vector3 after = vel + accel * float(dt);
                            double d_eff = std::max(drag_ignore_mass ? drag : f32(drag * inv_m), 0.0);
                            double denom = f32(1.0 + f32(d_eff * dt));
                            Vector3 solved = after / float(denom);
                            if (po.b2 && po.d1 > 0.0 && solved.length_squared() > po.d1 * po.d1)
                                solved = solved.normalized() * float(po.d1);
                            vel = solved;
                            pos += solved * float(dt);
                            if (po.b3) {
                                double rd = std::max(0.0, rot_drag);
                                ang_vel /= float(1.0 + rd * dt);
                                double spd_deg = ang_vel.length();
                                if (spd_deg > 1e-6) {
                                    Vector3 axis = ang_vel / float(spd_deg);
                                    double ang_rad = Math::deg_to_rad(spd_deg * dt);
                                    Quaternion dq(axis, float(ang_rad));
                                    mori = (dq * mori).normalized();
                                    rot += ang_rad;
                                }
                                rot_drag = 0.0;
                            }
                            force = Vector3();
                            drag = 0.0;
                            break;
                        }
                    }
                }

                particle[k_alive] = alive;
                if (!alive)
                    continue;
                particle[k_first_frame] = first_frame;
                particle[k_age] = age;
                particle[k_norm_age] = norm;
                if (write_mask & FB_POS) particle[k_pos] = pos;
                if (write_mask & FB_VEL) {
                    particle[k_vel] = vel;
                    particle[k_prev_vel] = prev_vel;
                }
                if (write_mask & FB_PRESOLVE) {
                    particle[k_pre_pos] = pre_pos;
                    particle[k_pre_vel] = pre_vel;
                    particle[k_pre_force] = pre_force;
                }
                if (write_mask & FB_COLOR) particle[k_color] = color;
                if (write_mask & FB_SIZE) {
                    particle[k_size] = size;
                    particle[k_size_fac] = size_fac;
                }
                if (write_mask & FB_MESH_SCALE) {
                    particle[k_mscale] = mesh_scale;
                    particle[k_mscale_fac] = mesh_scale_fac;
                }
                if (write_mask & FB_ROT) particle[k_rot] = rot;
                if (write_mask & FB_ANG_VEL) particle[k_ang_vel] = ang_vel;
                if (write_mask & FB_MESH_ORI) particle[k_mori] = mori;
                if (write_mask & FB_SUBIMAGE) particle[k_subimg] = subimg;
                if (write_mask & FB_CAM_OFF) particle[k_cam_off] = cam_off;
                if (write_mask & FB_DYN0) particle[k_dyn0] = dyn[0];
                if (write_mask & FB_DYN1) particle[k_dyn1] = dyn[1];
                if (write_mask & FB_DYN2) particle[k_dyn2] = dyn[2];
                if (write_mask & FB_DYN3) particle[k_dyn3] = dyn[3];
                survivors.append(particle);
            }
            emitter["particles"] = survivors;
            return;
        }
    }

    Dictionary update_frame = frame.duplicate();
    update_frame["spawning"] = false;

    // Build reusable context ONCE for the emitter and update only per-particle fields in-place.
    Dictionary ctx;
    bool ctx_initialized = false;
    bool ctx_has_uid = false;
    bool ctx_has_reads = false;
    Array ctx_read_names;

    for (int n = 0; n < pcount; ++n) {
        Dictionary particle = particles[n];
        bool first = particle.get("newborn", false);
        if (first) {
            particle["newborn"] = false;
            if (no_interp) {
                if (bool(particle["alive"]))
                    survivors.append(particle);
                continue;
            }
        }
        double effective = std::clamp(time - double(particle["birth_time"]), 0., delta);
        if (has_source_rng)
            effective = double(float(effective));
        particle["force"] = Vector3();
        particle["drag"] = 0.;
        particle["rotational_drag"] = 0.;
        particle["drag_ignore_mass"] = true;
        particle["advection_velocity"] = Vector3();
        particle["size_scale_factor"] = Vector2(1, 1);
        particle["mesh_scale_factor"] = Vector3(1, 1, 1);

        if (!ctx_initialized) {
            update_frame["spawn_execution"] = first;
            ctx = NBNativeParticleContext::for_particle(
                particle, emitter, effective, time, transform, update_frame, builtins, extra);
            ctx_initialized = true;
            ctx_has_uid = ctx.has("source_unique_id");
            ctx_has_reads = ctx.has("_context_reads");
            if (ctx_has_reads)
                ctx_read_names = Dictionary(ctx["_context_reads"]).keys();
        } else {
            ctx["rng"] = particle["rng"];
            ctx["cache"] = particle["cache"];
            ctx["Engine.DeltaTime"] = effective;
            ctx["_execution_index"] = particle.get(first ? "spawn_execution_index" : "update_execution_index", 0);
            ctx["_execution_count"] = particle.get(first ? "spawn_execution_count" : "update_execution_count", 1);
            if (ctx_has_uid)
                ctx["source_unique_id"] = particle["id"];
            NBNativeParticleContext::refresh_with_keys(ctx, particle, ctx_read_names, ctx_has_reads, builtins, extra);
        }
        if (has_source_rng)
            ctx["source_cpu_math"] = first ? source_cpu_math_interp : source_cpu_math_update;

        for (size_t index = 0; index < active_ops.size(); ++index) {
            const ActiveOp &ao = active_ops[index];
            NBCachedOpScope op_scope(&ao.meta);
            execute(ao.ref, particle, ctx, effective, builtins);
            NBNativeParticleContext::refresh_operation(ao.ref, ctx, particle, writes, builtins, extra);
        }
        if (bool(particle["alive"]))
            survivors.append(particle);
    }
    emitter["particles"] = survivors;
}
} // namespace godot
