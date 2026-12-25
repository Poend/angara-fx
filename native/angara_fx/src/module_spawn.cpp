#include "authored_operation.h"
#include "particle_state_ops.h"
#include "module_execution.h"
#include "attribute_values.h"
#include "collision_world.h"
#include "data_interfaces.h"
#include "mesh_orientation.h"
#include "module_math.h"
#include "runtime_operation.h"
#include "torus_geometry.h"
#include "value_evaluator.h"
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/random_number_generator.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <cmath>
#include <unordered_map>
namespace godot {
namespace {
constexpr double TAU = 6.28318530717958647692, PI = 3.14159265358979323846;
Variant raw(const Ref<Resource> &op, const String &key, const Variant &fallback) {
    return NBNativeRuntimeOperations::fast_input(op, key, fallback, 0);
}
Variant value(const Ref<Resource> &op, const String &key, const Variant &fallback, const Dictionary &ctx) {
    return NBNativeValues::evaluate(raw(op, key, fallback), ctx,
                                    NBNativeRuntimeOperations::fast_stable_id(op) + String("/") + key + String("/0"));
}
Variant random_range(const Ref<Resource> &op, const String &target, const Variant &lo, const Variant &hi,
                     const Dictionary &ctx, bool integer = false, const Vector3i *seeds = nullptr, int module_draw = 1) {
    if (ctx.has("source_rng")) {
        Dictionary bindings = ctx["source_rng"];
        String key = NBNativeRuntimeOperations::fast_stable_id(op) + String("/$") + target;
        return NBNativeSourceRandom::sample(bindings.get(key, Dictionary()), lo, hi,
                                            ctx.get("source_unique_id", 0), ctx.get("source_seed", 0),
                                            integer, ctx);
    }
    if (seeds) {
        int components = lo.get_type() == Variant::VECTOR4 ? 4 : lo.get_type() == Variant::VECTOR3 ? 3 : lo.get_type() == Variant::VECTOR2 ? 2 : 1;
        return NBNativeSourceRandom::sample_seeded(lo, hi, *seeds, module_draw, components, integer);
    }
    Ref<RandomNumberGenerator> rng = ctx.get("rng", Variant());
    if (rng.is_null())
        return lo;
    if (lo.get_type() == Variant::VECTOR2) {
        Vector2 a = lo, b = hi;
        double x = rng->randf_range(a.x, b.x), y = rng->randf_range(a.y, b.y);
        return Vector2(x, y);
    }
    if (lo.get_type() == Variant::VECTOR3) {
        Vector3 a = lo, b = hi;
        double x = rng->randf_range(a.x, b.x), y = rng->randf_range(a.y, b.y), z = rng->randf_range(a.z, b.z);
        return Vector3(x, y, z);
    }
    if (lo.get_type() == Variant::VECTOR4) {
        Vector4 a = lo, b = hi, sample;
        for (int i = 0; i < 4; ++i)
            sample[i] = rng->randf_range(a[i], b[i]);
        return sample;
    }
    return integer ? Variant(rng->randi_range(lo, hi)) : Variant(rng->randf_range(lo, hi));
}
Vector3 transform(const Vector3 &v, const String &space, const Dictionary &ctx, bool scale = true) {
    return NBNativeValues::transform_between(v, space, "Simulation", ctx, scale);
}
double dot32(const Vector3 &v) {
    auto f = NBNativeCPUMath::f32;
    return f(f(f(double(v.x) * v.x) + f(double(v.y) * v.y)) + f(double(v.z) * v.z));
}
Vector3 box_point(const Ref<Resource> &op, const Dictionary &p, const Dictionary &ctx, const Vector3 &midpoint) {
    auto v = [&](const String &key, const Variant &fallback) { return value(op, key, fallback, ctx); };
    Vector3i module_seed;
    const Vector3i *seeds = nullptr;
    bool override_mode = raw(op, "OverrideRandomness", false);
    bool fixed = raw(op, "FixedRandomSeed", false);
    if (!ctx.has("source_rng") && (override_mode || fixed)) {
        String selected = override_mode ? NBNativeValues::enum_name(raw(op, "RandomnessMode", "SimulationDefaults")) : String("SimulationDefaults");
        if (selected == "Deterministic" || selected == "Determinisitic" || selected == "NewEnumerator1" ||
            bool(ctx.get("Emitter.Determinism", false))) {
            int32_t seed = override_mode && bool(raw(op, "OverrideSeed", false)) ?
                int32_t(v("RandomSeed", 0)) : int32_t(ctx.get("Emitter.RandomSeed", 0));
            module_seed = fixed ? Vector3i(seed, 0, 0) :
                                  Vector3i(int32_t(p["id"]), int32_t(ctx.get("Engine.System.TickCount", 0)), seed);
            seeds = &module_seed;
        }
    }
    Vector3 size = NBNativeValues::vector3(v("BoxSize", Vector3(100, 100, 100)));
    if (!bool(raw(op, "SurfaceOnly", false)))
        return Vector3(random_range(op, "BoxPoint/0", Vector3(), size, ctx, false, seeds)) - size * midpoint;
    float thickness = value(op, "SurfaceOnlyBandThickness", 0.0, ctx);
    String expansion = NBNativeValues::enum_name(raw(op, "SurfaceExpansionMode", "Inside"));
    int steps = expansion == "Outside" ? 2 : expansion == "Centered" ? 1 : 0;
    size += Vector3(1, 1, 1) * (steps * thickness);
    // Niagara bounds the band by the longest expanded dimension, even on a flat box.
    float t = std::min(std::max(thickness, 0.0f), 0.5f * size[size.max_axis_index()]);
    Vector4 sample = random_range(op, "BoxShellPoint/0", Vector4(), Vector4(1, 1, 1, 1), ctx, false, seeds);
    float side = std::nearbyint(sample.x);
    float inner_z = size.z - 2 * t, inner_y = size.y - 2 * t;
    float top = size.x * size.y, top_and_sides = top + size.x * inner_z;
    float area = random_range(op, "BoxShellFace/0", 0.0, top_and_sides + inner_y * inner_z, ctx, false, seeds, 2);
    Vector3 origin, extent;
    if (area < top) {
        origin = Vector3(0, 0, side * (size.z - t));
        extent = Vector3(size.x, size.y, t);
    } else if (area < top_and_sides) {
        origin = Vector3(0, side * (size.y - t), t);
        extent = Vector3(size.x, t, inner_z);
    } else {
        origin = Vector3(side * (size.x - t), t, t);
        extent = Vector3(t, inner_y, inner_z);
    }
    return origin + extent * Vector3(sample.y, sample.z, sample.w) - size * midpoint;
}

bool inside_kill_volume(const Ref<Resource> &op, const Vector3 &relative, const Dictionary &ctx) {
    auto v = [&](const String &key, const Variant &fallback) { return value(op, key, fallback, ctx); };
    String shape = NBNativeValues::enum_name(raw(op, "KillShape", "Sphere"));
    if (shape == "Box") {
        Vector3 local = NBNativeValues::transform_between(relative, "Simulation", "Local", ctx, false).abs();
        Vector3 half = NBNativeValues::vector3(v("BoxSize", Vector3(100, 100, 100))).abs() * 0.5f;
        return local.x < half.x && local.y < half.y && local.z < half.z;
    }
    if (shape == "Plane")
        return relative.dot(NBNativeValues::vector3(v("PlaneNormal", Vector3(0, 0, 1)))) < 0;
    if (shape == "Slab") {
        Vector3 half = NBNativeValues::vector3(v("SlabAxis", Vector3(0, 0, 1))) * (0.5f * float(v("SlabWidth", 100.0)));
        return std::abs(relative.dot(half)) < half.length_squared();
    }
    float distance = relative.length();
    bool near_origin = distance < 1e-5f;
    if (shape == "Sphere")
        return (near_origin ? 1.0f : distance) < float(v("SphereRadius", 100.0));
    Vector3 axis = NBNativeValues::vector3(v("ConeAxis", Vector3(1, 0, 0))).normalized();
    // The source compares a direction toward the origin and a radial length.
    Vector3 direction = near_origin ? axis : -relative / distance;
    return (near_origin ? axis.length() : distance) < float(v("ConeLength", 200.0)) &&
           direction.dot(axis) > std::cos(float(v("ConeAngle", 45.0)) * float(PI / 360.0));
}
void initialize(const Ref<Resource> &op, Dictionary p, Dictionary ctx) {
    Ref<RandomNumberGenerator> rng = p.get("rng", Variant());
    if (rng.is_null())
        return;
    auto v = [&](const String &key, const Variant &fallback) { return value(op, key, fallback, ctx); };
    auto mode = [&](const String &key, const Variant &fallback) {
        return NBNativeValues::enum_name(raw(op, key, fallback));
    };
    if (mode("LifetimeMode", "DirectSet") == "Random") {
        double a = v("LifetimeMin", 1.), b = v("LifetimeMax", 1.);
        p["lifetime"] = random_range(op, "Lifetime", a, b, ctx);
    } else
        p["lifetime"] = double(v("Lifetime", 1.));
    if (mode("ColorMode", "DirectSet") == "DirectSet")
        p["color"] = NBNativeValues::color(v("Color", Color(1, 1, 1, 1)));
    else if (mode("ColorMode", "DirectSet") == "RandomRange") {
        Color lo = NBNativeValues::color(v("ColorMinimum", Color(0, 0, 0, 1)));
        Color hi = NBNativeValues::color(v("ColorMaximum", Color(1, 1, 1, 1)));
        Color color = lo.lerp(hi, random_range(op, "ColorRGB", 0., 1., ctx));
        color.a = random_range(op, "ColorAlpha", lo.a, hi.a, ctx);
        p["color"] = color;
    } else if (mode("ColorMode", "DirectSet") == "RandomHue/Saturation/Value") {
        Vector4 adjustments(0, 1, 1, 1);
        const char *components[] = {"Hue", "Saturation", "Value", "Alpha"};
        for (int n = 0; n < 4; ++n) {
            String component = components[n];
            if (!bool(raw(op, String("Adjust") + component, n == 0)))
                continue;
            String key = n == 0   ? String("HueShiftRange")
                         : n == 3 ? String("AlphaScaleRange")
                                  : component + String("Range");
            Vector2 range = NBNativeValues::vector2(v(key, n == 0 ? Vector2(-.1, .1) : Vector2(.8, 1)));
            adjustments[n] = double(random_range(op, String("Color") + component, range.x, range.y, ctx));
        }
        Color c = NBNativeLinearColor::hue_shift(NBNativeValues::color(v("Color", Color(1, 1, 1, 1))),
                                                 adjustments.x, adjustments.y, adjustments.z);
        c.a *= adjustments.w;
        p["color"] = c;
    }
    p["initial_color"] = p["color"];
    String size_mode = mode("SpriteSizeMode", "Uniform");
    if (size_mode == "RandomNonUniform") {
        Vector2 a = NBNativeValues::vector2(v("SpriteSizeMin", Vector2(1, 1))),
                b = NBNativeValues::vector2(v("SpriteSizeMax", Vector2(1, 1)));
        p["size"] = random_range(op, "SpriteSize", a, b, ctx);
    } else if (size_mode == "RandomUniform") {
        double a = v("UniformSpriteSizeMin", 1.), b = v("UniformSpriteSizeMax", 1.);
        p["size"] = Vector2(1, 1) * double(random_range(op, "SpriteSize", a, b, ctx));
    } else if (size_mode == "Uniform")
        p["size"] = Vector2(1, 1) * double(v("UniformSpriteSize", 1.));
    else if (size_mode != "Unset")
        p["size"] = NBNativeValues::vector2(v("SpriteSize", Vector2(1, 1)));
    p["initial_size"] = p["size"];
    String mesh_mode = mode("MeshScaleMode", "Unset");
    if (mode("MeshRendererArrayVisibilityMode", "Unset") == "DirectSet") {
        const int64_t index = v("MeshRendererMeshIndex", 0);
        const Dictionary counts = ctx.get("_nb_mesh_index_counts", Dictionary());
        const int64_t count = counts.get(NBNativeRuntimeOperations::fast_stable_id(op), 0);
        p["mesh_index"] = count > 0 ? std::abs(index) % count : index;
    }
    if (mesh_mode == "Uniform")
        p["mesh_scale"] = Vector3(1, 1, 1) * double(v("MeshUniformScale", 1.));
    else if (mesh_mode == "NonUniform")
        p["mesh_scale"] = NBNativeValues::vector3(v("MeshScale", Vector3(1, 1, 1)), Vector3(1, 1, 1));
    else if (mesh_mode == "RandomUniform") {
        double a = v("MeshUniformScaleMin", 1.), b = v("MeshUniformScaleMax", 2.);
        p["mesh_scale"] = Vector3(1, 1, 1) * double(random_range(op, "MeshScale", a, b, ctx));
    } else if (mesh_mode == "RandomNonUniform") {
        Vector3 a = NBNativeValues::vector3(v("MeshScaleMin", Vector3(1, 1, 1)), Vector3(1, 1, 1)),
                b = NBNativeValues::vector3(v("MeshScaleMax", Vector3(2, 2, 2)), Vector3(2, 2, 2));
        p["mesh_scale"] = random_range(op, "MeshScale", a, b, ctx);
    }
    String mass_mode = mode("MassMode", "NewEnumerator0");
    if (mass_mode == "Random") {
        double a = v("MassMin", .75), b = v("MassMax", 1.25);
        p["mass"] = random_range(op, "Mass", a, b, ctx);
    } else
        p["mass"] = mass_mode == "DirectSet" ? double(v("Mass", 1.)) : 1.;
    if (bool(raw(op, "UsePositionOffset", false)))
        p["position"] =
            Vector3(p["position"]) + transform(NBNativeValues::vector3(v("PositionOffset", Vector3())),
                                               mode("PositionOffsetCoordinateSpace", "Local"), ctx);
    String uv = mode("SpriteUVMode", "Unset");
    if (uv == "RandomX" || uv == "RandomX/Y")
        p["uv_flip"] = ctx.has("source_rng")
                           ? (int64_t(random_range(op, "UVFlip", 0, 1, ctx, true)) != 0 ? -1. : 1.)
                           : (rng->randf() < .5 ? -1. : 1.);
    if (uv == "RandomY" || uv == "RandomX/Y")
        p["uv_flip_y"] = ctx.has("source_rng")
                             ? (int64_t(random_range(op, "UVFlipY", 0, 1, ctx, true)) != 0 ? -1. : 1.)
                             : (rng->randf() < .5 ? -1. : 1.);
    if (uv == "RandomX")
        p["uv_flip_y"] = 1.;
    else if (uv == "RandomY")
        p["uv_flip"] = 1.;
    if (uv == "Custom") {
        Vector2 scale = NBNativeValues::vector2(v("SpriteUVScale", Vector2(1, 1)));
        p["uv_flip"] = scale.x;
        p["uv_flip_y"] = scale.y;
    }
    if (mode("SpriteRotationMode", "Unset") == "Random") {
        double a = v("SpriteRotationAngleMin", 0.), b = v("SpriteRotationAngleMax", 360.);
        p["rotation"] = Math::deg_to_rad(double(random_range(op, "SpriteRotation", a, b, ctx)));
    }
    if (bool(raw(op, "WriteMaterialRandom", false)))
        p["material_random"] = random_range(op, "MaterialRandom", 0., 1., ctx);
    if (mode("RibbonWidthMode", "Unset") == "DirectSet")
        p["ribbon_width"] = double(v("RibbonWidth", 5.));
    String ribbon_facing_mode = mode("RibbonFacingMode", "Unset");
    if (ribbon_facing_mode == "DirectSet" || ribbon_facing_mode == "Custom")
        p["ribbon_facing"] = NBNativeValues::vector3(v("RibbonFacing", Vector3(0, 0, 1)), Vector3(0, 0, 1));
}
Dictionary sample_torus(const Ref<Resource> &op, Dictionary p, Dictionary ctx);
Vector3 shape_position(const Ref<Resource> &op, const Ref<RandomNumberGenerator> &rng, Dictionary p, Dictionary ctx) {
    if (rng.is_null())
        return Vector3();
    auto f = NBNativeCPUMath::f32;
    auto v = [&](const String &key, const Variant &fallback) { return value(op, key, fallback, ctx); };
    String primitive = NBNativeValues::enum_name(raw(op, "ShapePrimitive", "Sphere"));
    if (primitive == "Torus")
        return sample_torus(op, p, ctx)["vector"];
    if (primitive == "Box/Plane" || primitive == "Box" || primitive == "Plane")
        return box_point(op, p, ctx, NBNativeValues::vector3(v("BoxMidpoint", Vector3(0.5, 0.5, 0.5))));
    if (primitive == "Ring/Disc" || primitive == "Ring" || primitive == "Disc") {
        const double radius = double(v("RingRadius", v("DiscRadius", v("LargeRadius", 100.))));
        const String mode = NBNativeValues::enum_name(raw(op, "Ring/DiscDistributionMode",
            raw(op, "RingDistribution", raw(op, "UPosition", Variant()).get_type() == Variant::NIL ? "Random" : "Direct")));
        double radial, turn;
        if (mode == "Direct") {
            const double inner = std::clamp(double(v("DiscInnerRadius", 0.)), 0., std::abs(radius));
            radial = Math::lerp(inner, std::abs(radius), std::clamp(double(v("RadiusPosition", 1.)), 0., 1.));
            turn = double(v("UPosition", 0.)) * std::clamp(double(v("DiscCoverage", 1.)), 0., 1.);
        } else {
            const double min_radius = std::clamp(1. - double(v("DiscCoverage", 1.)), 0., 999.);
            radial = radius * std::sqrt(double(random_range(op, "ShapeRing/0", min_radius, 1., ctx)));
            turn = random_range(op, "ShapeRing/1", std::clamp(double(v("UDistribution", 0.)), 0., 1.), 1., ctx);
        }
        return Vector3(std::cos(turn * TAU) * radial, std::sin(turn * TAU) * radial, 0.);
    }
    if (primitive == "Sphere") {
        double radius = std::max(std::abs(double(v("SphereRadius", 100.))), .00001),
               distribution = std::max(double(v("SphereSurfaceDistribution", 0.)), 0.);
        double radial = distribution == 1.
                            ? 1.
                            : UtilityFunctions::pow(rng->randf_range(distribution, 1.), .333333),
               cosine = rng->randf_range(-1., 1.), azimuth = rng->randf_range(0., TAU),
               sine = std::sqrt(std::max(1. - cosine * cosine, 0.));
        if (ctx.has("source_rng")) {
            double sample = random_range(op, "ShapeSphere/0", distribution, 1., ctx);
            radial = distribution == 1. ? 1. : UtilityFunctions::pow(std::max(sample, 0.), f(.333333));
            double theta = f(UtilityFunctions::acos(
                std::clamp(double(random_range(op, "ShapeSphere/1", -1., 1., ctx)), -1., 1.)));
            cosine = f(UtilityFunctions::cos(theta));
            sine = f(UtilityFunctions::sin(theta));
            azimuth = random_range(op, "ShapeSphere/2", 0., TAU, ctx);
        }
        return Vector3(UtilityFunctions::cos(azimuth) * sine, UtilityFunctions::sin(azimuth) * sine, cosine) *
               radius * radial;
    }
    double radius = v("CylinderRadius", 100.), height = v("CylinderHeight", 100.),
           midpoint = v("CylinderHeightMidpoint", .5);
    if (NBNativeValues::enum_name(raw(op, "CylinderDistribution", "Random")) == "Direct") {
        double u_pos = double(v("UPosition", 0.));
        // Niagara folds the absolute height and keeps whole turns on the top cap.
        const double height_input = std::abs(double(v("VPosition", 0.)));
        const double fraction = std::fmod(height_input, 1.0);
        const double v_pos = height_input >= 1.0 && fraction == 0.0 ? 1.0 : fraction;
        double ang = u_pos * TAU;
        return Vector3(UtilityFunctions::cos(ang) * radius, UtilityFunctions::sin(ang) * radius,
                       (v_pos - midpoint) * height);
    }
    double x = rng->randf(), y = rng->randf(), z = rng->randf();
    Vector3 sample(x, y, z);
    double band = rng->randf();
    bool top = rng->randf() < .5;
    double surface = rng->randf_range(0., 2.);
    if (ctx.has("source_rng")) {
        sample = NBNativeValues::vector3(random_range(op, "CylinderPoint", Vector3(), Vector3(1, 1, 1), ctx));
        band = random_range(op, "CylinderBand", 0., 1., ctx);
        top = int64_t(random_range(op, "CylinderTop", 0, 1, ctx, true)) != 0;
        surface = random_range(op, "CylinderSurface", 0., 2., ctx);
    }
    bool surface_only = bool(raw(op, "SurfaceOnly", true));
    bool endcap = false;
    if (surface_only && bool(raw(op, "UseEndcapsInSurfaceOnlyMode", true))) {
        Vector3 scale =
            NBNativeValues::vector3(v("NonUniformScale", Vector3(1, 1, 1)), Vector3(1, 1, 1)).abs();
        double lateral =
                   PI * std::max(radius, 0.) * (double(scale.x) + scale.y) * std::max(height, 0.) * scale.z,
               caps = TAU * std::max(radius, 0.) * std::max(radius, 0.) * scale.x * scale.y;
        endcap = lateral >= caps && lateral > 0. ? caps / lateral > surface
                 : caps > 0.                     ? lateral / caps < surface
                                                 : false;
    }
    double radial = (!surface_only || endcap) ? std::sqrt(double(sample.x)) : 1.,
           height_sample =
               endcap ? (top ? std::floor(double(sample.z)) : std::ceil(double(sample.z))) : double(sample.z);
    if (bool(raw(op, "EnableLatheProfile", false))) {
        double lathe_scale = double(v("LatheRadiusScale", 1.0));
        double profile = std::clamp(std::sin(height_sample * PI), 0.1, 1.0);
        radial *= std::max(lathe_scale, 0.0) * profile;
    }
    double az = double(sample.y) * TAU;
    bool hemi_x = bool(raw(op, "HemicircleX", false));
    bool hemi_y = bool(raw(op, "HemicircleY", false));
    if (hemi_x && hemi_y)
        az = double(sample.y) * (PI * 0.5);
    else if (hemi_x)
        az = (double(sample.y) - 0.5) * PI;
    else if (hemi_y)
        az = double(sample.y) * PI;
    Vector3 point(UtilityFunctions::cos(az) * radial,
                  UtilityFunctions::sin(az) * radial, height_sample);
    if (surface_only) {
        double shrink = 1. - band * std::clamp(double(v("SurfaceOnlyBandThickness", 0.)), 0., 1.);
        point = (point - Vector3(0, 0, .5)) * shrink + Vector3(0, 0, .5);
    }
    point.z -= midpoint;
    return point * Vector3(radius, radius, height);
}
Vector3 cone_velocity(const Ref<Resource> &op, const Dictionary &p, Dictionary ctx) {
    Ref<RandomNumberGenerator> rng = p.get("rng", Variant());
    if (rng.is_null())
        return Vector3();
    auto v = [&](const String &key, const Variant &fallback) { return value(op, key, fallback, ctx); };
    double angle = v("ConeAngle", 0.);
    if (bool(v("UseVelDistribution", false))) {
        const double distribution = std::clamp(double(v("DistributionAlongConeAxis", 0.)), 0., 1.);
        const double lower = 1. - 1.5 * distribution;
        const double draw = ctx.has("source_rng") ? random_range(op, "Cone/0", lower, 1., ctx)
                                                   : rng->randf_range(lower, 1.);
        angle *= std::clamp(draw, 0., 1.);
    }
    double outer = Math::deg_to_rad(angle * .5),
           inner = Math::deg_to_rad(double(v("InnerConeAngle", 0.)) * .5),
           cosine = rng->randf_range(UtilityFunctions::cos(outer), UtilityFunctions::cos(inner)),
           azimuth = rng->randf_range(0., TAU), sine = std::sqrt(std::max(1. - cosine * cosine, 0.));
    if (ctx.has("source_rng")) {
        double sample = random_range(
                   op, "Cone/2", UtilityFunctions::cos(outer),
                   UtilityFunctions::cos((1. - double(v("InnerConeAngle", 0.)) * .5 / 360.) * TAU), ctx),
               theta = UtilityFunctions::acos(std::clamp(sample, -1., 1.));
        cosine = UtilityFunctions::cos(theta);
        sine = UtilityFunctions::sin(theta);
        azimuth = random_range(op, "Cone/3", 0., TAU, ctx);
    }
    Vector3 direction(UtilityFunctions::cos(azimuth) * sine, UtilityFunctions::sin(azimuth) * sine, cosine),
        axis = NBNativeValues::vector3(v("ConeAxis", Vector3(0, 0, 1)), Vector3(0, 0, 1));
    if (axis.length_squared() <= 1e-10) {
        if (ctx.has("source_rng"))
            axis = Vector3(1, 0, 0);
        else
            return Vector3();
    }
    direction = Quaternion(Vector3(0, 0, 1), axis.normalized()).xform(direction);
    double speed = v("VelocitySpeed", 0.);
    if (bool(v("UseConeFalloff", false))) {
        const double amount = std::clamp(double(v("SpeedFalloffFromConeAxis", 0.)), 0., 1.);
        const double alignment = std::clamp(double(direction.dot(axis.normalized())), 0., 1.);
        if (amount > 0.)
            speed *= 1. + amount * (std::pow(alignment, 10. * amount) - 1.);
    }
    return direction * speed;
}
static bool nb_spawn_group_ok(const Ref<Resource> &op, const Dictionary &p, const Dictionary &ctx) {
    if (!bool(raw(op, "MaskSpawnGroup", false)))
        return true;
    int64_t mask = int64_t(value(op, "SpawnGroupMask", ctx.get("Emitter.SpawnGroup", 0), ctx));
    return mask == int64_t(p.get("spawn_group", 0));
}
static Ref<RandomNumberGenerator> nb_seeded_rng(const Ref<Resource> &op, const Dictionary &p, const Dictionary &ctx) {
    if (!bool(raw(op, "OverrideSeed", false)))
        return p.get("rng", Variant());
    int64_t base_seed = int64_t(value(op, "RandomSeed", 0, ctx));
    bool fixed = bool(raw(op, "FixedRandomSeed", false));
    uint64_t mixed = uint64_t(base_seed) * 2654435761ULL ^ 0x9E3779B97F4A7C15ULL;
    if (!fixed) {
        uint64_t pid = uint64_t(int64_t(p.get("id", 0)));
        uint64_t tick = uint64_t(int64_t(ctx.get("Engine.Emitter.Tick", 0)));
        mixed ^= (pid * 0xBF58476D1CE4E5B9ULL) ^ (tick * 0x94D049BB133111EBULL);
    }
    Ref<RandomNumberGenerator> rng;
    rng.instantiate();
    rng->set_seed(mixed);
    return rng;
}
Dictionary sample_torus(const Ref<Resource> &op, Dictionary p, Dictionary ctx) {
    auto v = [&](const String &key, const Variant &fallback) { return value(op, key, fallback, ctx); };
    double radius, u, w;
    if (NBNativeValues::enum_name(raw(op, "TorusDistributionMode", "Random")) == "Direct") {
        radius = v("RadiusPosition", 1.);
        u = v("UPosition", 0.);
        w = v("VPosition", 0.);
    } else if (bool(raw(op, "OverrideSeed", false))) {
        Ref<RandomNumberGenerator> seeded = nb_seeded_rng(op, p, ctx);
        radius = seeded->randf_range(std::clamp(double(v("SurfacePosition", 0.)), 0., 999.), 1.);
        u = seeded->randf_range(std::clamp(double(v("UDistribution", 0.)), 0., 1.), 1.);
        w = seeded->randf_range(std::clamp(double(v("VDistribution", 0.)), 0., 1.), 1.);
    } else {
        radius =
            random_range(op, "TorusRadius", std::clamp(double(v("SurfacePosition", 0.)), 0., 999.), 1., ctx);
        u = random_range(op, "TorusU", std::clamp(double(v("UDistribution", 0.)), 0., 1.), 1., ctx);
        w = random_range(op, "TorusV", std::clamp(double(v("VDistribution", 0.)), 0., 1.), 1., ctx);
    }
    double major = v("LargeRadius", 100.), minor = v("HandleRadius", 25.), q = v("KnotHelixLoops", 2),
           loops = v("KnotRingLoops", 5);
    bool tube = raw(op, "EnableTorusKnotRadius", false);
    double tube_radius = v("TorusKnotTubeRadius", 10.);
    return
        NBNativeTorusGeometry::sample(NBNativeValues::enum_name(raw(op, "TorusMode", "Torus")), radius, u, w,
                                      major, minor, q, loops, tube, tube_radius);
}
void torus_location(const Ref<Resource> &op, Dictionary p, Dictionary ctx) {
    auto v = [&](const String &key, const Variant &fallback) { return value(op, key, fallback, ctx); };
    Dictionary result = sample_torus(op, p, ctx);
    if (bool(raw(op, "EnableScale", false))) {
        Vector3 scale = NBNativeValues::vector3(v("NonUniformScale", Vector3(1, 1, 1)));
        result["vector"] = Vector3(result["vector"]) * scale;
        result["tangent"] = NBNativeTorusGeometry::normalize_native(Vector3(result["tangent"]) * scale);
        result["normal"] = NBNativeTorusGeometry::normalize_native(Vector3(result["normal"]) * scale);
    }
    if (bool(raw(op, "AlignTorusWithAxis", false))) {
        Vector3 axis = NBNativeValues::vector3(v("TorusAxis", Vector3(0, 0, 1)));
        double angle = v("NormalizedAngleAroundTorusAxis", 0.);
        NBNativeTorusGeometry::orient(result, axis, angle);
    }
    String space = NBNativeValues::enum_name(raw(op, "CoordinateSpace", "Local"));
    Vector3 vector = transform(result["vector"], space, ctx, true),
            tangent = transform(result["tangent"], space, ctx, false),
            normal = transform(result["normal"], space, ctx, false);
    if (!bool(raw(op, "MaskSpawnGroup", false)) ||
        int64_t(v("SpawnGroupMask", ctx.get("Emitter.SpawnGroup", 0))) ==
            int64_t(p.get("spawn_group", 0))) {
        Vector3 offset = NBNativeValues::vector3(v("Offset", Vector3())),
                origin = NBNativeValues::vector3(v("TorusOrigin", p["position"]));
        p["position"] = vector + (offset + origin);
    }
    String alias = op->get("alias_name");
    if (alias.is_empty())
        alias = String(op->get("module_name")).get_file();
    String prefix = String("Output.") + alias + String(".");
    ctx[prefix + String("TorusVector")] = vector;
    ctx[prefix + String("TorusTangent")] = tangent;
    ctx[prefix + String("TorusNormal")] = normal;
    ctx[prefix + String("TorusBitangent")] = normal.cross(tangent);
}
void update_mesh_facing(const Ref<Resource> &op, Dictionary p, Dictionary ctx) {
    auto v = [&](const String &key, const Variant &fallback) { return value(op, key, fallback, ctx); };
    Vector3 origin = NBNativeValues::vector3(v("FacingOrigin", Vector3())),
            target = NBNativeValues::vector3(v("FacingPosition", Vector3()));
    if (bool(raw(op, "TransformFacingOrigin", false)))
        origin = NBNativeValues::transform_between(
            origin, NBNativeValues::enum_name(raw(op, "FacingOriginCoordinateSpace", "Simulation")),
            "Simulation", ctx, false, true);
    if (bool(raw(op, "TransformFacingPosition", false)))
        target = NBNativeValues::transform_between(
            target, NBNativeValues::enum_name(raw(op, "FacingPositionCoordinateSpace", "Simulation")),
            "Simulation", ctx, false, true);
    Vector3 difference = target - origin, facing = NBNativeMeshOrientation::safe_direction(difference);
    String state_key = String(op->get("stable_id")) + String("/$mesh_facing");
    Dictionary cache = p.get("cache", Dictionary()), initial;
    initial["previous"] = Quaternion();
    initial["average"] = Vector3();
    Dictionary state = cache.get(state_key, initial);
    if (bool(raw(op, "FacingInterpolation", false))) {
        if (bool(v("FirstFrame", ctx.get("Transient.FirstFrame", false))))
            state["average"] = facing;
        double rate = v("FacingInterpolationRate", 1.);
        state["average"] =
            Vector3(state["average"])
                .lerp(facing, std::clamp(rate * double(ctx.get("Engine.DeltaTime", 0.)), 0., 1.));
        facing = state["average"];
    }
    Vector3 side = NBNativeValues::vector3(v("SideDirection", Vector3(0, 1, 0))),
            up = NBNativeValues::vector3(v("UpDirection", Vector3(0, 0, 1)));
    if (bool(raw(op, "TransformSide", false)))
        side = transform(side, NBNativeValues::enum_name(raw(op, "SideCoordinateSpace", "Simulation")), ctx,
                         false);
    if (bool(raw(op, "TransformUp", false)))
        up = transform(up, NBNativeValues::enum_name(raw(op, "UpCoordinateSpace", "Simulation")), ctx, false);
    Quaternion pre =
        difference.length_squared() < 1e-10
            ? Quaternion()
            : NBNativeMeshOrientation::stabilize(
                  facing, side, up, NBNativeValues::enum_name(raw(op, "StabilizationMode", "Facing")),
                  NBNativeValues::vector3(v("ReferenceAxisVector", Vector3(1, 0, 0))));
    Quaternion incoming = p.get("mesh_orientation", Quaternion());
    if (bool(raw(op, "OverrideQuat", false))) {
        Variant source = v("OverrideQuaternion", Quaternion());
        Quaternion override_value = NBNativeAttributeValues::coerce(source, "quat");
        double alpha = v("OverrideIncomingOrientation", 0.);
        incoming = NBNativeMeshOrientation::override_orientation(incoming, override_value, alpha);
    }
    Quaternion previous = state["previous"];
    p["mesh_orientation"] =
        (pre * (Quaternion(previous.x, previous.y, previous.z, -previous.w) * incoming)).normalized();
    state["previous"] = pre;
    cache[state_key] = state;
    p["cache"] = cache;
}
} // namespace
// Remaining module routing is below; helpers are shared by every effect.
bool NBNativeParticleModules::execute_advanced(const Ref<Resource> &op, Dictionary p, Dictionary ctx,
                                               double delta) {
    String name = NBNativeRuntimeOperations::fast_module_name(op);
    if (nbauthored::custom(name)) {
        nbauthored::Scale scale;
        if (!nbauthored::parse_scale(op, scale)) return false;
        if (scale.field == "color") p["color"] = Color(p.get("color", Color(1,1,1,1))) * scale.factor;
        else p[scale.field] = Vector3(p.get(scale.field, Vector3())) * scale.factor;
        return true;
    }
    if (name.contains("GetOwnerSpeed"))
        return false;
    if (name == "V2/InitializeParticle") {
        initialize(op, p, ctx);
        return true;
    }
    if (name == "InitializeRibbon@1.0") {
        // The legacy graph selects each output independently. A disabled
        // write must preserve the value supplied by the previous module.
        auto v = [&](const String &key, const Variant &fallback) { return value(op, key, fallback, ctx); };
        if (bool(v("WriteLifetime", true)))
            p["lifetime"] = double(v("Lifetime", 1.));
        if (bool(v("WriteColor", true))) {
            p["color"] = NBNativeValues::color(v("Color", Color(1, 1, 1, 1)));
            p["initial_color"] = p["color"];
        }
        if (bool(v("WriteMass", true)))
            p["mass"] = double(v("Mass", 1.));
        if (bool(v("WriteRibbonWidth", true)))
            p["ribbon_width"] = double(v("RibbonWidth", 5.));
        if (bool(v("WriteRibbonTwist", false))) {
            Dictionary attrs = p.get("attributes", Dictionary());
            attrs["Particles.RibbonTwist"] = double(v("RibbonTwist", 0.));
            p["attributes"] = attrs;
        }
        if (bool(v("WritePosition", false)))
            p["position"] = NBNativeValues::vector3(v("Position", ctx.get("Engine.Emitter.SimulationPosition", Vector3())));
        if (bool(v("WriteMaterialRandom", true))) {
            p["material_random"] = raw(op, "MaterialRandom", Variant()).get_type() == Variant::NIL
                                       ? random_range(op, "MaterialRandom", 0., 1., ctx)
                                       : v("MaterialRandom", 0.);
        }
        return true;
    }
    if (name == "TorusLocation") {
        torus_location(op, p, ctx);
        return true;
    }
    if (name == "ShapeLocation") {
        if (!nb_spawn_group_ok(op, p, ctx))
            return true;
        Vector3 origin = NBNativeValues::vector3(value(op, "ShapeOrigin", p["position"], ctx));
        Ref<RandomNumberGenerator> rng = nb_seeded_rng(op, p, ctx);
        Vector3 vector = shape_position(op, rng, p, ctx);
        vector *=
            NBNativeValues::vector3(value(op, "NonUniformScale", Vector3(1, 1, 1), ctx), Vector3(1, 1, 1));
        String rotation_mode = NBNativeValues::enum_name(raw(op, "RotationMode", "None"));
        if (rotation_mode == "Axis Angle" || rotation_mode == "AxisAngle") {
            Vector3 up(0, 0, 1);
            Vector3 axis = NBNativeValues::vector3(value(op, "RotationAxis", up, ctx));
            axis = axis.length() > 1e-5 ? axis.normalized() : up;
            String units = NBNativeValues::enum_name(raw(op, "RotationAngleType", "NormalizedAngle"));
            double angle = double(value(op, "RotationAngle", 0.0, ctx));
            angle *= units == "Radians" ? 1.0 : units == "Degrees" ? 0.017453292519943295 : 6.283185307179586;
            vector = (Quaternion(up, axis) * Quaternion(up, angle)).xform(vector);
        }
        Vector3 shape_vector = transform(vector, "Local", ctx, true);
        if (NBNativeValues::enum_name(raw(op, "OffsetMode", "Default")) == "Default")
            shape_vector += transform(NBNativeValues::vector3(value(op, "Offset", Vector3(), ctx)),
                                      NBNativeValues::enum_name(raw(op, "OffsetCoordinateSpace", "Local")), ctx, false);
        const String vector_key = nbstate::prefix(op) + String("ShapeVector");
        Dictionary attrs = p.get("attributes", Dictionary());
        attrs[vector_key] = ctx[vector_key] = shape_vector;
        p["attributes"] = attrs;
        p["position"] = origin + shape_vector;
        return true;
    }
    if (name == "AddVelocity@1.0") {
        Vector3 velocity = NBNativeValues::vector3(value(op, "Velocity", Vector3(), ctx));
        Vector3 scale = NBNativeValues::vector3(value(op, "ScaleAddedVelocity", Vector3(1, 1, 1), ctx));
        velocity *= scale;
        p["velocity"] =
            Vector3(p["velocity"]) +
            transform(velocity, NBNativeValues::enum_name(raw(op, "CoordinateSpace", "Local")), ctx, false);
        return true;
    }
    if (name == "AddVelocity") {
        String vmode = NBNativeValues::enum_name(raw(op, "VelocityMode", "Linear"));
        String rmode = NBNativeValues::enum_name(raw(op, "RotationMode", "Default"));
        Vector3 velocity;
        bool already_sim_space = false;
        if (vmode == "InCone" || vmode == "NewEnumerator1") {
            velocity = cone_velocity(op, p, ctx);
        } else if (vmode == "FromPoint" || vmode == "NewEnumerator2") {
            Vector3 origin = NBNativeValues::vector3(
                value(op, "VelocityOrigin", ctx.get("Engine.Emitter.SimulationPosition", Vector3()), ctx));
            Vector3 offset = transform(
                NBNativeValues::vector3(value(op, "OriginOffset", Vector3(), ctx)),
                NBNativeValues::enum_name(raw(op, "OriginOffsetCoordinateSpace", "Local")), ctx, false);
            Vector3 pos = NBNativeValues::vector3(value(op, "DefaultPosition", p["position"], ctx));
            Vector3 dp = pos - (origin + offset);
            double dist = dp.length();
            Vector3 dir = dist > 1e-6 ? dp / dist : Vector3(0, 0, 1);
            double speed = double(value(op, "VelocitySpeed", value(op, "VelocityStrength", 100., ctx), ctx));
            double falloff = 1.0;
            if (bool(value(op, "UseFalloffDistance", false, ctx))) {
                double fdist = std::max(1e-4, double(value(op, "VelocityFalloffDistance", 100., ctx)));
                double norm = std::clamp(dist / fdist, 0.0, 1.0);
                falloff = bool(value(op, "InvertVelocityFalloff", true, ctx)) ? (1.0 - norm) : norm;
            }
            velocity = dir * (speed * falloff);
            already_sim_space = true;
        } else {
            velocity = NBNativeValues::vector3(value(op, "Velocity", Vector3(), ctx));
            double scale = value(op, "VelocitySpeedScale", 1., ctx);
            velocity *= scale;
        }
        if (rmode == "AxisAngle" || rmode == "Axis Angle") {
            Vector3 axis = NBNativeValues::vector3(value(op, "RotationAxis", Vector3(0, 0, 1), ctx)).normalized();
            double angle = double(value(op, "RotationAngle", 0., ctx)) * (3.14159265358979323846 / 180.0);
            if (!axis.is_zero_approx())
                velocity = Basis(axis, angle).xform(velocity);
        } else if (rmode == "YawPitchRoll" || rmode == "Yaw/Pitch/Roll" || rmode == "Yaw / Pitch / Roll" || rmode == "EulerAngles") {
            Vector3 ypr = NBNativeValues::vector3(value(op, "RotationYawPitchRoll", value(op, "Rotation", Vector3(), ctx), ctx));
            Basis rot = Basis::from_euler(Vector3(ypr.y, ypr.z, ypr.x) * (3.14159265358979323846 / 180.0));
            velocity = rot.xform(velocity);
        } else if (rmode == "Quaternion" && raw(op, "RotationQuaternion", Variant()).get_type() != Variant::NIL) {
            // Match the quaternion transform stack used by the GPU path.
            const Quaternion q = NBNativeAttributeValues::coerce(value(op, "RotationQuaternion", Quaternion(), ctx), "quat");
            const Vector3 xyz(q.x, q.y, q.z);
            const real_t w = bool(value(op, "InvertRotationQuaternion", false, ctx)) ? -q.w : q.w;
            velocity = xyz * (2 * xyz.dot(velocity)) + velocity * (w * w - xyz.dot(xyz)) +
                       xyz.cross(velocity) * (2 * w);
            already_sim_space = true;
        } else if (rmode == "Quaternion" || rmode == "DirectSet") {
            Variant qv = value(op, "RotationQuaternion", value(op, "Quaternion", Quaternion(), ctx), ctx);
            if (qv.get_type() == Variant::QUATERNION)
                velocity = Quaternion(qv).xform(velocity);
        }
        p["velocity"] =
            Vector3(p["velocity"]) +
            (already_sim_space ? velocity
                               : transform(velocity,
                                           NBNativeValues::enum_name(raw(op, "RotationCoordinateSpace", "Local")),
                                           ctx, false));
        return true;
    }
    auto v = [&](const String &key, const Variant &fallback) { return value(op, key, fallback, ctx); };
    auto mode = [&](const String &key, const Variant &fallback) {
        return NBNativeValues::enum_name(raw(op, key, fallback));
    };
    auto f = NBNativeCPUMath::f32;
    if (name == "BoxLocation") {
        Vector3 point = box_point(op, p, ctx, Vector3(0.5, 0.5, 0.5));
        Vector3 a = point.abs(), normal = point;
        if (a.x > a.y && a.x > a.z) normal = Vector3(point.x, 0, 0);
        if (a.y > a.x && a.y > a.z) normal = Vector3(0, point.y, 0);
        if (a.z > a.x && a.z > a.y) normal = Vector3(0, 0, point.z);
        normal.normalize();
        if (bool(raw(op, "RotateBox", false))) {
            Vector3 axis = NBNativeValues::vector3(v("RotateBoxOnAxis", Vector3(0, 0, 1))).normalized();
            if (!axis.is_zero_approx()) {
                Basis rotation(axis, double(v("NormalizedBoxRotationAngle", 0.0)) * TAU);
                point = rotation.xform(point);
                normal = rotation.xform(normal);
            }
        }
        String space = mode("CoordinateSpace", "Local");
        Vector3 offset = NBNativeValues::vector3(v("BoxOffset", Vector3()));
        Vector3 vector = transform(point + offset, space, ctx, true);
        String alias = op->get("alias_name");
        String prefix = "Output." + (alias.is_empty() ? name : alias) + ".";
        ctx[prefix + "BoxVector"] = vector;
        ctx[prefix + "BoxNormal"] = transform(normal, space, ctx, false);
        if (!bool(raw(op, "MaskSpawnGroup", false)) ||
            int64_t(v("SpawnGroupMask", 0)) == int64_t(p.get("spawn_group", 0)))
            p["position"] = NBNativeValues::vector3(v("BoxOrigin", p["position"])) + vector;
        return true;
    }
    if (name == "KillParticlesInVolume") {
        if (!bool(v("KillVolumeEnabled", true))) return true;
        Vector3 origin = NBNativeValues::vector3(v("VolumeOrigin", ctx.get("Engine.Emitter.SimulationPosition", Vector3())));
        origin += transform(NBNativeValues::vector3(v("OriginOffset", Vector3())), "Local", ctx, false);
        Vector3 relative = NBNativeValues::vector3(v("Position", p["position"])) - origin;
        bool inside = inside_kill_volume(op, relative, ctx);
        if (inside != bool(v("InvertVolume", false))) p["alive"] = false;
        return true;
    }
    if (name == "WindForce@1.0") {
        Vector3 wind = NBNativeValues::vector3(v("WindSpeed", Vector3(100, 0, 0))) * double(v("WindSpeedScale", 1.0));
        Vector3 velocity = p["velocity"];
        // The source's safe direction helper substitutes both a direction and a length.
        auto direction = [](const Vector3 &x) { return x.length_squared() < 1e-10f ? Vector3(0, 0, 1e-6f) : x.normalized(); };
        auto length = [](const Vector3 &x) { return x.length_squared() < 1e-10f ? 1e-6f : x.length(); };
        bool affected = length(wind) > direction(wind).dot(direction(velocity)) * length(velocity);
        String alias = op->get("alias_name");
        ctx["Output." + (alias.is_empty() ? String("WindForce") : alias) + ".IsAffectedByWind"] = affected;
        if (affected)
            p["force"] = Vector3(p["force"]) + wind * std::clamp(1.0 - double(v("AirResistance", 0.2)), 0.0, 1.0);
        return true;
    }
    if (name == "AddVelocityFromPoint") {
        Vector3 origin = NBNativeValues::vector3(
            v("VelocityOrigin", ctx.get("Engine.Emitter.SimulationPosition", Vector3())));
        Vector3 offset = NBNativeValues::vector3(v("OriginOffset", Vector3()));
        origin += transform(offset, mode("OriginOffsetCoordinateSpace", "Local"), ctx, false);
        Vector3 vector = NBNativeValues::vector3(v("DefaultPosition", p["position"])) - origin;
        Vector2 sample = random_range(op, "PointDirection/0", Vector2(0, -1), Vector2(6.28319, 1), ctx);
        Ref<RandomNumberGenerator> rng = p.get("rng", Variant());
        if (!ctx.has("source_rng") && rng.is_valid())
            rng->randf();
        double distance = 0., squared = dot32(vector);
        if (squared < 1e-10) {
            double sine_squared = f(1. - f(double(sample.y) * sample.y)),
                   sine = sine_squared > 1e-8 ? f(std::sqrt(sine_squared)) : 0.;
            vector = Vector3(NBNativeCPUMath::cos_turn(sample.x) * sine,
                             NBNativeCPUMath::sin_turn(sample.x) * sine, sample.y);
        } else {
            Dictionary scopes = ctx.get("source_cpu_math", Dictionary());
            String id = op->get("stable_id");
            bool folded_rsq = scopes.has(id) && !Dictionary(scopes[id]).has("rsq");
            double inverse =
                folded_rsq ? f(1. / f(std::sqrt(squared))) : NBNativeCPUMath::reciprocal_sqrt(squared);
            vector *= inverse;
            bool folded_rcp = scopes.has(id) && !Dictionary(scopes[id]).has("rcp");
            distance = folded_rcp && inverse != 0. ? f(1. / inverse) : NBNativeCPUMath::reciprocal(inverse);
        }
        double falloff = v("VelocityFalloffDistance", 100.),
               normalized = f(std::min(distance, falloff) / std::max(falloff, f(.0001)));
        if (bool(v("InvertVelocityFalloff", true)))
            normalized = f(1. - normalized);
        double strength = v("VelocityStrength", 100.);
        if (bool(v("UseFalloffDistance", false)))
            strength = f(strength * normalized);
        p["velocity"] = Vector3(p["velocity"]) + vector * strength;
        return true;
    }
    if (name == "V2/SphereLocation") {
        if (!nb_spawn_group_ok(op, p, ctx))
            return true;
        Vector3 origin = NBNativeValues::vector3(v("SphereOrigin", p["position"]));
        double radius = v("SphereRadius", 100.), inner = 0., outer = 1.;
        if (bool(raw(op, "SurfaceOnly", true))) {
            double thickness = v("SurfaceOnlyBandThickness", 0.);
            if (!bool(v("NormalizeThickness", true)))
                thickness = std::abs(radius) > 1e-8 ? thickness / radius : 0.;
            double expansion = mode("SurfaceExpansionMode", "Inside") == "Outside" ? 2. : 0.,
                   raw_inner = f(f(1. - thickness) + f(f(thickness * .5) * expansion));
            inner = std::max(raw_inner, 0.);
            outer = f(raw_inner + thickness);
        }
        double lower = NBNativeCPUMath::positive_pow(std::max(inner, 0.), 3.),
               upper = NBNativeCPUMath::positive_pow(std::max(outer, 0.), 3.);
        Ref<RandomNumberGenerator> rng = nb_seeded_rng(op, p, ctx);
        if (rng.is_null())
            return false;
        double azimuth = rng->randf_range(0., TAU), cosine = rng->randf_range(-1., 1.),
               radial = NBNativeCPUMath::positive_pow(std::max(double(rng->randf_range(lower, upper)), 0.),
                                                      .333333);
        if (ctx.has("source_rng")) {
            Vector3 sample = random_range(op, "Sphere/0", Vector3(0, -1, lower), Vector3(TAU, 1, upper), ctx);
            azimuth = sample.x;
            cosine = sample.y;
            radial = NBNativeCPUMath::positive_pow(std::max(0., double(sample.z)), .333333);
        }
        double sine_squared = f(1. - f(cosine * cosine)),
               sine = sine_squared > 1e-8 ? f(std::sqrt(sine_squared)) : 0.;
        Vector3 vector = Vector3(NBNativeCPUMath::cos_turn(azimuth) * sine,
                                 NBNativeCPUMath::sin_turn(azimuth) * sine, cosine) *
                         radial;
        const char *axes[] = {"HemisphereX", "HemisphereY", "HemisphereZ"};
        for (int axis = 0; axis < 3; ++axis)
            if (bool(raw(op, axes[axis], false)))
                vector[axis] = std::abs(vector[axis]);
        vector *= radius;
        if (bool(raw(op, "UseNonUniformScale", false)))
            vector *= NBNativeValues::vector3(v("NonUniformScale", Vector3(1, 1, 1)), Vector3(1, 1, 1));
        vector = transform(vector, mode("SphereCoordinateSpace", "Local"), ctx, true);
        Vector3 offset;
        if (bool(raw(op, "UseOffset", false)))
            offset = transform(NBNativeValues::vector3(v("Offset", Vector3())),
                               mode("OffsetCoordinateSpace", "Local"), ctx, true);
        p["position"] = origin + offset + vector;
        return true;
    }
    if (name == "V3/InitialMeshOrientation@1.0") {
        String space = mode("RotationCoordinateSpace", "Mesh");
        bool mesh = space == "Mesh";
        Quaternion prior = p.get("mesh_orientation", Quaternion()), rotation = prior;
        if (bool(raw(op, "UseRotationVector", false))) {
            Vector3 vector = transform(NBNativeValues::vector3(v("Rotation", Vector3())), space, ctx, false);
            bool literal = NBNativeMeshOrientation::input_is_literal(op, "Rotation", Vector3()) &&
                           NBNativeMeshOrientation::space_is_simulation(space, ctx);
            rotation = NBNativeMeshOrientation::apply_legacy_rotation_vector(
                vector, 1., mesh ? prior : Quaternion(),
                NBNativeMeshOrientation::rotation_is_folded(op, ctx, literal));
        }
        if (bool(raw(op, "UseOrientationVector", true))) {
            String orientation_space = mode("OrientationCoordinateSpace", "Simulation");
            bool literal_axis =
                NBNativeMeshOrientation::input_is_literal(op, "OrientationAxis", Vector3(1, 0, 0));
            Vector3 axis = transform(NBNativeMeshOrientation::safe_direction(
                                         NBNativeValues::vector3(v("OrientationAxis", Vector3(1, 0, 0))),
                                         Vector3(1, 0, 0), literal_axis),
                                     orientation_space, ctx, false);
            Vector3 direction = transform(NBNativeValues::vector3(v("OrientationVector", Vector3(1, 0, 0))),
                                          orientation_space, ctx, false);
            bool literal =
                NBNativeMeshOrientation::input_is_literal(op, "OrientationVector", Vector3(1, 0, 0)) &&
                NBNativeMeshOrientation::space_is_simulation(orientation_space, ctx);
            direction = NBNativeMeshOrientation::safe_direction(direction, axis, literal);
            Quaternion orientation = NBNativeMeshOrientation::find_between_raw(axis, direction);
            rotation = mesh ? orientation * rotation : rotation * orientation;
        }
        p["mesh_orientation"] = rotation;
        p["initial_rotation"] = rotation;
        return true;
    }
    if (name == "V3/InitialMeshOrientation") {
        String space = mode("RotationCoordinateSpace", "Mesh");
        bool mesh = space == "Mesh";
        Quaternion prior = p.get("mesh_orientation", Quaternion()), rotation = prior;
        if (bool(raw(op, "UseRotationVector", false))) {
            Vector3 vector = transform(NBNativeValues::vector3(v("Rotation", Vector3())), space, ctx, false);
            rotation =
                NBNativeMeshOrientation::apply_rotation_vector(vector, 1., mesh ? prior : Quaternion());
        }
        String selection = mode("MeshOrientationMode", "Random");
        if (selection != "None") {
            Quaternion orientation;
            if (selection == "Random")
                orientation = NBNativeMeshOrientation::random_quaternion(
                    random_range(op, "Orientation", Vector3(), Vector3(1, 1, 1), ctx));
            else if (selection == "OrienttoVector") {
                Vector3 axis = NBNativeValues::vector3(v("MeshAxisToOrient", Vector3(1, 0, 0))),
                        direction = transform(NBNativeMeshOrientation::safe_direction(NBNativeValues::vector3(
                                                  v("OrientationVector", Vector3(1, 0, 0)))),
                                              mode("OrientationCoordinateSpace", "Simulation"), ctx, false);
                orientation = NBNativeMeshOrientation::find_between(axis, direction);
            }
            rotation = mesh ? orientation * rotation : rotation * orientation;
        }
        p["mesh_orientation"] = rotation;
        p["initial_rotation"] = rotation;
        return true;
    }
    if (name == "V3/UpdateMeshOrientation" || name == "V3/UpdateMeshOrientation@1.0") {
        if (name == "V3/UpdateMeshOrientation") {
            String om = mode("OrientationMethod", "RotationRate");
            if (om == "OrienttoPosition") {
                update_mesh_facing(op, p, ctx);
                return true;
            }
            if (om == "FlightOrientation" || om == "AlignToVelocity") {
                Vector3 vel = NBNativeValues::vector3(p.get("velocity", Vector3()));
                if (vel.length_squared() > 1e-8) {
                    p["mesh_orientation"] =
                        NBNativeMeshOrientation::find_between_raw(Vector3(1, 0, 0), vel.normalized());
                }
                return true;
            }
        }
        String space = mode("RotationCoordinateSpace", "Mesh");
        bool mesh = space == "Mesh";
        Vector3 rate = NBNativeValues::vector3(v("RotationVector", Vector3(1, 0, 0)));
        double scale = v("RotationRate", 1.);
        rate *= scale;
        rate = transform(rate, space, ctx, false);
        double dt = v("DeltaTime", delta);
        Quaternion prior = p.get("mesh_orientation", Quaternion()), rotation;
        bool legacy = name.ends_with("@1.0");
        if (legacy) {
            bool literal =
                NBNativeMeshOrientation::input_is_literal(op, "RotationVector", Vector3(1, 0, 0)) &&
                NBNativeMeshOrientation::input_is_literal(op, "RotationRate", 1.) &&
                NBNativeMeshOrientation::input_is_literal(op, "DeltaTime", "Engine.DeltaTime") &&
                NBNativeMeshOrientation::space_is_simulation(space, ctx);
            rotation = NBNativeMeshOrientation::apply_legacy_rotation_vector(
                rate, dt, mesh ? Quaternion() : prior,
                NBNativeMeshOrientation::rotation_is_folded(op, ctx, literal));
        } else
            rotation = NBNativeMeshOrientation::apply_rotation_vector(rate, dt, mesh ? Quaternion() : prior);
        Quaternion result = mesh ? prior * rotation : rotation;
        p["mesh_orientation"] = legacy ? result : result.normalized();
        return true;
    }
    if (name == "PointAttractionForce") {
        if (!nb_spawn_group_ok(op, p, ctx))
            return true;
        String space = mode("CoordinateSpace", "Local");
        Vector3 attr_pos = transform(NBNativeValues::vector3(v("AttractionPosition", Vector3())), space, ctx, true);
        if (space == "Local" && !bool(ctx.get("local_space", true))) {
            Transform3D sx = ctx.get("source_transform", Transform3D());
            attr_pos = NBNativeValues::godot_to_unreal(sx.xform(NBNativeValues::unreal_to_godot(
                NBNativeValues::vector3(v("AttractionPosition", Vector3())))));
        }
        Vector3 pos = NBNativeValues::vector3(p.get("position", Vector3()));
        Vector3 to_center = attr_pos - pos;
        double dist = to_center.length();
        double kill_r = double(v("KillRadius", 0.));
        if (kill_r > 0. && dist <= kill_r) {
            p["alive"] = false;
            return true;
        }
        double radius = double(v("AttractionRadius", 500.));
        double strength = double(v("AttractionStrength", 500.));
        double falloff_exp = std::max(0., double(v("FalloffExponent", 1.)));
        if (dist > 1e-5 && (radius <= 0. || dist < radius)) {
            double falloff = (radius > 0.) ? std::pow(std::clamp(1. - dist / radius, 0., 1.), falloff_exp) : 1.;
            Vector3 force = Vector3(p.get("force", Vector3())) + (to_center / dist) * (strength * falloff);
            p["force"] = force;
        }
        return true;
    }
    if (name == "AddVelocityInCone") {
        String space = mode("CoordinateSpace", "Local");
        Vector3 axis = NBNativeValues::vector3(v("ConeAxis", Vector3(0, 0, 1)), Vector3(0, 0, 1));
        axis = transform(axis, space, ctx, false);
        if (axis.length_squared() < 1e-8)
            axis = Vector3(0, 0, 1);
        else
            axis.normalize();
        double half_angle = Math::deg_to_rad(std::clamp(double(v("ConeAngle", 45.)), 0., 360.) * 0.5);
        double cos_max = std::cos(half_angle);
        double u1 = double(random_range(op, "ConeU", 0., 1., ctx));
        double u2 = double(random_range(op, "ConeV", 0., 1., ctx));
        double cos_theta = Math::lerp(1., cos_max, u1);
        double sin_theta = std::sqrt(std::max(0., 1. - cos_theta * cos_theta));
        double phi = u2 * TAU;
        Vector3 ref_up = std::abs(axis.z) < 0.99 ? Vector3(0, 0, 1) : Vector3(1, 0, 0);
        Vector3 tangent = axis.cross(ref_up).normalized();
        Vector3 bitangent = axis.cross(tangent);
        Vector3 dir = (tangent * (std::cos(phi) * sin_theta) + bitangent * (std::sin(phi) * sin_theta) + axis * cos_theta).normalized();
        double strength = double(v("VelocityStrength", 200.));
        double falloff = std::clamp(double(v("VelocityFalloffFromConeAxis", 0.)), 0., 1.);
        if (falloff > 0. && half_angle > 1e-5) {
            double frac = std::acos(std::clamp(cos_theta, -1., 1.)) / half_angle;
            strength *= Math::lerp(1., 1. - falloff, std::clamp(frac, 0., 1.));
        }
        p["velocity"] = Vector3(p.get("velocity", Vector3())) + dir * strength;
        return true;
    }
    if (name == "CylinderLocation") {
        if (!nb_spawn_group_ok(op, p, ctx))
            return true;
        double height = double(v("CylinderHeight", 200.));
        double radius = std::max(0., double(v("CylinderRadius", 100.)));
        bool surface_only = bool(raw(op, "SurfaceOnly", false));
        Ref<RandomNumberGenerator> seeded = bool(raw(op, "OverrideSeed", false)) ? nb_seeded_rng(op, p, ctx) : Ref<RandomNumberGenerator>();
        double angle = seeded.is_valid() ? seeded->randf_range(0., TAU) : double(random_range(op, "CylAngle", 0., TAU, ctx));
        double r_u = seeded.is_valid() ? seeded->randf_range(0., 1.) : double(random_range(op, "CylRadius", 0., 1., ctx));
        double h_u = seeded.is_valid() ? seeded->randf_range(0., 1.) : double(random_range(op, "CylHeight", 0., 1., ctx));
        double r = surface_only ? radius : radius * std::sqrt(std::max(0., r_u));
        double z = (h_u - double(v("CylinderHeightMidpoint", 0.5))) * height;
        Vector3 normal(std::cos(angle), std::sin(angle), 0);
        Vector3 delta_pos(normal.x * r, normal.y * r, z);
        String space = mode("CoordinateSpace", "Local");
        if (mode("RotationMode", "AxisAngle") == "AxisAngle" &&
            raw(op, "CylinderAxis", Variant()).get_type() != Variant::NIL) {
            const Vector3 up(0, 0, 1), one(1, 1, 1);
            delta_pos *= NBNativeValues::vector3(v("NonUniformScale", one), one);
            if (bool(v("UseOwnerScale", false)))
                delta_pos *= NBNativeValues::vector3(v("ApplyOwnerScale", ctx.get("Engine.Owner.Scale", one)), one);
            Vector3 axis = transform(NBNativeValues::vector3(v("CylinderAxis", up)),
                                     mode("RotationCoordinateSpace", "Local"), ctx, false);
            const String units = mode("RotationAngleType", "NormalizedAngle");
            const double radians = units == "Radians" ? 1.0 : units == "Degrees" ? 0.017453292519943295 : TAU;
            const Quaternion rotation =
                NBNativeMeshOrientation::find_between(up, axis.length_squared() < 1.e-10 ? up : axis) *
                Quaternion(up, double(v("RotationAngle", 0.0)) * radians);
            delta_pos = rotation.xform(delta_pos);
            normal = rotation.xform(normal);
        } else {
            delta_pos = transform(delta_pos, space, ctx, true);
            normal = transform(normal, space, ctx, false);
        }
        delta_pos += transform(NBNativeValues::vector3(v("CylinderOffset", Vector3())), space, ctx, true);
        const Vector3 position = NBNativeValues::vector3(v("CylinderOrigin", p.get("position", Vector3()))) + delta_pos;
        const String domain = nbstate::prefix(op);
        Dictionary attrs = p.get("attributes", Dictionary());
        attrs[domain + String("CylinderNormal")] = ctx[domain + String("CylinderNormal")] = normal;
        attrs[domain + String("CylinderVector")] = ctx[domain + String("CylinderVector")] = delta_pos;
        attrs[domain + String("CylinderPosition")] = ctx[domain + String("CylinderPosition")] = position;
        p["attributes"] = attrs;
        if (mode("ApplyToParticlePosition", "Apply") == "Apply")
            p["position"] = position;
        return true;
    }
    if ((name == "GridLocation" || name == "V2/GridLocation") && raw(op, "GridXCount", Variant()).get_type() != Variant::NIL) {
        const int64_t nx = std::max<int64_t>(1, int64_t(v("GridXCount", 1)));
        const int64_t ny = std::max<int64_t>(1, int64_t(v("GridYCount", 1)));
        const int64_t nz = std::max<int64_t>(1, int64_t(v("GridZCount", 1)));
        int64_t i = ctx.get("_execution_index", p.get("spawn_execution_index", 0));
        const Vector3 cell(i % nx, (i / nx) % ny, i / nx / ny), dims(nx, ny, nz);
        const Vector3 spacing = NBNativeValues::vector3(v("XYZDimensions", Vector3(1,1,1)));
        Vector3 offset = NBNativeValues::vector3(v("Offset", Vector3()));
        if (bool(raw(op, "NormalizeOffsets", true))) offset *= spacing;
        const Vector3 local = (cell - dims * 0.5) * spacing + offset;
        p["position"] = NBNativeValues::vector3(v("GridOrigin", p["position"])) +
                        transform(local, mode("CoordinateSpace", "Local"), ctx, true);
        String alias = op->get("alias_name");
        String prefix = "Output." + (alias.is_empty() ? String("GridLocation") : alias) + ".";
        ctx[prefix + "GridCellCoordinate"] = cell;
        ctx[prefix + "XYZCountAsVector"] = dims;
        for (const char *key : {"GridUVW", "NormalizedArraylocation", "GridSpacing"})
            ctx[prefix + String(key)] = cell / dims;
        ctx[prefix + "XYZSpacing"] = spacing;
        return true;
    }
    if (name == "GridLocation") {
        Vector3 dims_v = NBNativeValues::vector3(v("GridDimension", Vector3(4, 4, 1)), Vector3(4, 4, 1));
        int64_t nx = std::max<int64_t>(1, int64_t(std::round(dims_v.x)));
        int64_t ny = std::max<int64_t>(1, int64_t(std::round(dims_v.y)));
        int64_t nz = std::max<int64_t>(1, int64_t(std::round(dims_v.z)));
        int64_t total = std::max<int64_t>(1, nx * ny * nz);
        int64_t idx = int64_t(ctx.get("_execution_index", p.get("spawn_execution_index", 0))) % total;
        if (idx < 0) idx += total;
        int64_t gx = idx % nx;
        int64_t gy = (idx / nx) % ny;
        int64_t gz = idx / (nx * ny);
        Vector3 spacing = NBNativeValues::vector3(v("GridSpacing", Vector3(25, 25, 25)), Vector3(25, 25, 25));
        Vector3 local_pt((double(gx) - 0.5 * double(nx - 1)) * spacing.x,
                         (double(gy) - 0.5 * double(ny - 1)) * spacing.y,
                         (double(gz) - 0.5 * double(nz - 1)) * spacing.z);
        local_pt += NBNativeValues::vector3(v("GridOffset", Vector3()));
        String space = mode("CoordinateSpace", "Local");
        p["position"] = NBNativeValues::vector3(p.get("position", Vector3())) + transform(local_pt, space, ctx, true);
        return true;
    }
    if (name == "NeighborGrid3D") {
        if (!nb_spawn_group_ok(op, p, ctx))
            return true;
        Array all_particles = ctx.get("_emitter_particles", Array());
        if (all_particles.size() <= 1)
            return true;
        double search_r = std::max(1.0, double(v("SearchRadius", 60.0)));
        double search_r2 = search_r * search_r;
        double sep_str = double(v("SeparationStrength", 120.0));
        double coh_str = double(v("CohesionStrength", 40.0));
        double ali_str = double(v("AlignmentStrength", 30.0));
        int64_t max_nb = std::max<int64_t>(1, int64_t(v("MaxNeighbors", 16)));
        Vector3 my_pos = NBNativeValues::vector3(p.get("position", Vector3()));
        Vector3 my_vel = NBNativeValues::vector3(p.get("velocity", Vector3()));
        int64_t my_id = int64_t(p.get("id", -1));
        Vector3 sep_acc(0, 0, 0), coh_acc(0, 0, 0), ali_acc(0, 0, 0);
        int64_t count = 0;
        const int64_t total = all_particles.size();
        const int64_t step = total > 256 ? (total / 256) : 1;
        for (int64_t i = 0; i < total && count < max_nb; i += step) {
            Dictionary other = all_particles[i];
            if (int64_t(other.get("id", -2)) == my_id)
                continue;
            if (!bool(other.get("alive", true)))
                continue;
            Vector3 opos = NBNativeValues::vector3(other.get("position", Vector3()));
            Vector3 diff = my_pos - opos;
            double d2 = diff.length_squared();
            if (d2 > 1e-6 && d2 < search_r2) {
                double d = std::sqrt(d2);
                double w = 1.0 - (d / search_r);
                sep_acc += (diff / d) * w;
                coh_acc += opos;
                ali_acc += NBNativeValues::vector3(other.get("velocity", Vector3()));
                ++count;
            }
        }
        if (count > 0) {
            double inv_c = 1.0 / double(count);
            Vector3 force = sep_acc * (sep_str * inv_c);
            Vector3 center = coh_acc * inv_c;
            Vector3 to_center = center - my_pos;
            if (to_center.length_squared() > 1e-6)
                force += to_center.normalized() * coh_str;
            Vector3 avg_vel = ali_acc * inv_c;
            force += (avg_vel - my_vel) * (ali_str * 0.01);
            p["force"] = NBNativeValues::vector3(p.get("force", Vector3())) + force;
        }
        return true;
    }
    if (name == "ScaleVelocity") {
        Vector3 vscale = NBNativeValues::vector3(v("VelocityScale", Vector3(1, 1, 1)), Vector3(1, 1, 1));
        const Variant factor = v("ScaleFactor", 1.);
        // Older Bridge imports broadcast the scalar pin with VectorFromFloat.
        vscale *= factor.get_type() == Variant::VECTOR3 ? Vector3(factor) : Vector3(1, 1, 1) * double(factor);
        Vector3 vel = NBNativeValues::vector3(p.get("velocity", Vector3()));
        p["velocity"] = vel * vscale;
        return true;
    }
    if ((name == "RotateAroundPoint" || name == "Location/RotateAroundPoint") &&
        raw(op, "RotationPhase", Variant()).get_type() != Variant::NIL) {
        Dictionary attributes = p.get("attributes", Dictionary());
        const String domain = nbstate::prefix(op);
        const String counter = domain + String("IncrementingCounter"), previous = domain + String("VectorFromCenter");
        const Variant tick = raw(op, "DeltaTime", Variant());
        double step = v("DeltaTime", delta);
        if (ctx.has("_spawn_frame_delta") && (tick.get_type() == Variant::NIL ||
            (tick.get_type() == Variant::DICTIONARY && String(Dictionary(tick).get("name","")) == "Engine.DeltaTime")))
            step = ctx["_spawn_frame_delta"];
        const float turns = float(double(attributes.get(counter,0.)) + step * double(v("RotationRate",0.)));
        const float theta = (turns + float(double(v("RotationPhase",0.)))) * float(TAU);
        Vector3 radial = NBNativeValues::vector3(v("XAxis",Vector3(1,0,0))) * std::cos(theta) +
                         NBNativeValues::vector3(v("YAxis",Vector3(0,1,0))) * std::sin(theta);
        radial = radial.length() < 1e-5 ? Vector3(0,0,1) : radial.normalized();
        Vector3 forward = Vector3(attributes.get(previous,Vector3())) - radial;
        const Vector3 position = NBNativeValues::vector3(v("RotationCenter",Vector3())) + radial * double(v("Radius",100.));
        attributes[counter] = ctx[counter] = turns;
        attributes[previous] = ctx[previous] = radial;
        p["attributes"] = attributes;
        String alias = op->get("alias_name");
        if (alias.is_empty()) alias = "RotateAroundPoint";
        ctx["Output." + alias + ".LocalForwardVector"] = forward.length()<1e-5 ? Vector3(0,0,1) : forward.normalized();
        ctx["Output." + alias + ".OutputPosition"] = position;
        if (bool(v("SetParticlePosition", true))) p["position"] = position;
        return true;
    }
    if (name == "RotateAroundPoint") {
        String space = mode("CoordinateSpace", "Local");
        Vector3 center = transform(NBNativeValues::vector3(v("Center", Vector3())), space, ctx, true);
        if (space == "Local" && !bool(ctx.get("local_space", true))) {
            Transform3D sx = ctx.get("source_transform", Transform3D());
            center = NBNativeValues::godot_to_unreal(sx.xform(NBNativeValues::unreal_to_godot(
                NBNativeValues::vector3(v("Center", Vector3())))));
        }
        Vector3 axis = transform(NBNativeValues::vector3(v("RotationAxis", Vector3(0, 0, 1)), Vector3(0, 0, 1)), space, ctx, false);
        if (axis.length_squared() < 1e-8)
            axis = Vector3(0, 0, 1);
        else
            axis.normalize();
        double rate_turns = double(v("RotationRate", 1.));
        double angle = rate_turns * TAU * delta;
        Vector3 pos = NBNativeValues::vector3(p.get("position", Vector3()));
        Vector3 offset = pos - center;
        double target_r = double(v("Radius", 0.));
        if (target_r > 0.) {
            Vector3 radial = offset - axis * offset.dot(axis);
            if (radial.length_squared() > 1e-8)
                offset = axis * offset.dot(axis) + radial.normalized() * target_r;
        }
        Quaternion rot(axis, angle);
        p["position"] = center + rot.xform(offset);
        return true;
    }
    if (name == "ScaleRibbonWidth") {
        double init_w = double(v("InitialRibbonWidth", p.get("ribbon_width", 10.)));
        double scale = double(v("WidthScale", 1.));
        p["ribbon_width"] = std::max(0., init_w * scale);
        return true;
    }
    if (name == "Collision") {
        p["collided_this_frame"] = false;
        Ref<NBNativeCollisionWorld> world = ctx.get("collision_world", Variant());
        if (world.is_null())
            return true;
        bool local_space = bool(ctx.get("local_space", true));
        Transform3D sx = ctx.get("source_transform", Transform3D());
        Vector3 pos_sim = NBNativeValues::vector3(p.get("position", Vector3()));
        Vector3 vel_sim = NBNativeValues::vector3(p.get("velocity", Vector3()));
        Vector3 prev_sim = p.has("presolve_position")
                               ? NBNativeValues::vector3(p["presolve_position"])
                               : (pos_sim - vel_sim * delta);
        Vector3 start_w = local_space
                              ? NBNativeValues::godot_to_unreal(sx.xform(NBNativeValues::unreal_to_godot(prev_sim)))
                              : prev_sim;
        Vector3 end_w = local_space
                            ? NBNativeValues::godot_to_unreal(sx.xform(NBNativeValues::unreal_to_godot(pos_sim)))
                            : pos_sim;
        double radius = std::max(0., double(v("CollisionRadius", 2.)));
        Vector3 move_w = end_w - start_w;
        double move_len = move_w.length();
        if (move_len < 1e-5)
            return true;
        Vector3 dir_w = move_w / move_len;
        int channel = int(int64_t(v("TraceChannel", 0)));
        NBNativeCollisionWorld::Hit hit;
        if (world->trace(start_w, end_w + dir_w * radius, channel, false, false, hit) && hit.valid) {
            int64_t col_count = int64_t(p.get("collision_count", 0)) + 1;
            p["collision_count"] = col_count;
            p["has_collided"] = true;
            p["collided_this_frame"] = true;
            bool kill = bool(v("KillOnCollision", false));
            int64_t max_cols = int64_t(v("MaxCollisions", 0));
            if (kill || (max_cols > 0 && col_count >= max_cols)) {
                p["alive"] = false;
                return true;
            }
            Vector3 nrm_w = hit.normal.length_squared() > 1e-8 ? hit.normal.normalized() : -dir_w;
            Vector3 new_pos_w = hit.position + nrm_w * radius;
            Vector3 vel_w = local_space
                                ? NBNativeValues::godot_to_unreal(sx.basis.xform(NBNativeValues::unreal_to_godot(vel_sim)))
                                : vel_sim;
            double mod_rest = std::clamp(double(v("Restitution", 0.5)), 0., 1.);
            double mod_fric = std::clamp(double(v("Friction", 0.2)), 0., 1.);
            bool use_phys_mat = bool(v("UsePhysicalMaterial", false));
            double restitution = mod_rest;
            double friction = mod_fric;
            if (use_phys_mat) {
                String rest_mode = String(raw(op, "RestitutionCombineMode", "surface")).to_lower();
                String fric_mode = String(raw(op, "FrictionCombineMode", "surface")).to_lower();
                double sr = std::clamp(double(hit.restitution), 0., 1.);
                double sf = std::clamp(double(hit.friction), 0., 1.);
                if (rest_mode == "multiply") restitution = mod_rest * sr;
                else if (rest_mode == "average") restitution = 0.5 * (mod_rest + sr);
                else if (rest_mode == "min") restitution = std::min(mod_rest, sr);
                else if (rest_mode == "max") restitution = std::max(mod_rest, sr);
                else restitution = sr;
                if (fric_mode == "multiply") friction = mod_fric * sf;
                else if (fric_mode == "average") friction = 0.5 * (mod_fric + sf);
                else if (fric_mode == "min") friction = std::min(mod_fric, sf);
                else if (fric_mode == "max") friction = std::max(mod_fric, sf);
                else friction = sf;
            }
            double vn = vel_w.dot(nrm_w);
            if (vn < 0.) {
                Vector3 v_normal = nrm_w * vn;
                Vector3 v_tangent = vel_w - v_normal;
                vel_w = v_tangent * (1. - friction) - v_normal * restitution;
            }
            double rest_thresh = double(v("RestVelocityThreshold", 5.));
            if (rest_thresh > 0. && vel_w.length() < rest_thresh)
                vel_w = Vector3();
            Vector3 out_pos = new_pos_w;
            Vector3 out_vel = vel_w;
            Vector3 out_nrm = nrm_w;
            if (local_space) {
                Transform3D inv_sx = sx.affine_inverse();
                out_pos = NBNativeValues::godot_to_unreal(inv_sx.xform(NBNativeValues::unreal_to_godot(new_pos_w)));
                out_vel = NBNativeValues::godot_to_unreal(inv_sx.basis.xform(NBNativeValues::unreal_to_godot(vel_w)));
                out_nrm = NBNativeValues::godot_to_unreal(inv_sx.basis.xform(NBNativeValues::unreal_to_godot(nrm_w))).normalized();
            }
            p["position"] = out_pos;
            p["velocity"] = out_vel;
            p["collision_position"] = out_pos;
            p["collision_normal"] = out_nrm;
            p["collision_friction"] = double(hit.friction);
            p["collision_restitution"] = double(hit.restitution);
            p["collision_surface_type"] = int64_t(hit.surface);
            if (p.has("attributes") && p["attributes"].get_type() == Variant::DICTIONARY) {
                Dictionary attrs = p["attributes"];
                attrs["Particles.HasCollided"] = true;
                attrs["Particles.CollisionCount"] = col_count;
                attrs["Particles.CollisionPosition"] = out_pos;
                attrs["Particles.CollisionNormal"] = out_nrm;
            }
            if (bool(v("GenerateCollisionEvent", true)) && ctx.has("collision_events") &&
                ctx["collision_events"].get_type() == Variant::ARRAY) {
                Array evs = ctx["collision_events"];
                Dictionary ev;
                ev["particle_id"] = p.get("id", 0);
                ev["position_cm"] = hit.position;
                ev["normal"] = nrm_w;
                ev["velocity_cm"] = vel_w;
                ev["friction"] = double(hit.friction);
                ev["restitution"] = double(hit.restitution);
                ev["surface_type"] = int64_t(hit.surface);
                evs.append(ev);
            }
        }
        return true;
    }
    if (name == "StaticMeshLocation" || name == "StaticMeshLocation@1.1") {
        Variant skel_v = ctx.get("User.SkeletalMesh", Variant());
        Node *skel_mi = skel_v.get_type() == Variant::OBJECT ? Object::cast_to<Node>(skel_v.get_validated_object()) : nullptr;
        if (skel_mi) {
            double u = double(random_range(op, "MeshU", 0., 1., ctx));
            double v_r = double(random_range(op, "MeshV", 0., 1., ctx));
            double tu = double(random_range(op, "MeshTri", 0., 1., ctx));
            Dictionary s = NBNativeDataInterfaces::sample_skeletal_mesh(skel_mi, u, v_r, tu);
            if (bool(s.get("valid", false))) {
                Vector3 pos_ue = Vector3(s["position_ue"]) + NBNativeValues::vector3(v("Offset", Vector3()));
                Vector3 nrm_ue = Vector3(s["normal_ue"]);
                if (bool(ctx.get("local_space", true))) {
                    Transform3D inv_sx = Transform3D(ctx.get("source_transform", Transform3D())).affine_inverse();
                    pos_ue = NBNativeValues::godot_to_unreal(inv_sx.xform(NBNativeValues::unreal_to_godot(pos_ue)));
                    nrm_ue = NBNativeValues::godot_to_unreal(inv_sx.basis.xform(NBNativeValues::unreal_to_godot(nrm_ue))).normalized();
                }
                p["position"] = pos_ue;
                Dictionary attrs = p.get("attributes", Dictionary());
                attrs[nbauthored::sampled_uv] = Vector2(s.get("uv", Vector2(0.5, 0.5)));
                attrs[nbauthored::sampled_normal] = nrm_ue;
                p["attributes"] = attrs;
                if (bool(raw(op, "WriteNormalToVelocity", false))) {
                    double nstr = double(v("NormalVelocityStrength", 100.));
                    p["velocity"] = Vector3(p.get("velocity", Vector3())) + nrm_ue * nstr;
                }
            }
            return true;
        }
        String param_name = String(raw(op, "MeshParameter", "User.StaticMesh"));
        Variant obj_v = ctx.get(param_name, raw(op, "Mesh", Variant()));
        if (obj_v.get_type() != Variant::OBJECT)
            obj_v = ctx.get("User.StaticMesh", Variant());
        Ref<Mesh> mesh = obj_v.get_type() == Variant::OBJECT ? Ref<Mesh>(Object::cast_to<Mesh>(obj_v.get_validated_object())) : Ref<Mesh>();
        if (mesh.is_valid()) {
            double u = double(random_range(op, "MeshU", 0., 1., ctx));
            double v_r = double(random_range(op, "MeshV", 0., 1., ctx));
            double tu = double(random_range(op, "MeshTri", 0., 1., ctx));
            Dictionary s = NBNativeDataInterfaces::sample_mesh(mesh, u, v_r, tu);
            if (bool(s.get("valid", false))) {
                Vector3 sc = NBNativeValues::vector3(v("Scale", Vector3(1, 1, 1)), Vector3(1, 1, 1));
                Vector3 off = NBNativeValues::vector3(v("Offset", Vector3()));
                Vector3 pt = Vector3(s["position_ue"]) * sc + off;
                String space = mode("CoordinateSpace", "Local");
                Vector3 nrm = transform(Vector3(s["normal_ue"]), space, ctx, false).normalized();
                p["position"] = NBNativeValues::vector3(p.get("position", Vector3())) + transform(pt, space, ctx, true);
                Dictionary attrs = p.get("attributes", Dictionary());
                attrs[nbauthored::sampled_uv] = Vector2(s.get("uv", Vector2(0.5, 0.5)));
                attrs[nbauthored::sampled_normal] = nrm;
                p["attributes"] = attrs;
                if (bool(raw(op, "WriteNormalToVelocity", false))) {
                    double nstr = double(v("NormalVelocityStrength", 100.));
                    p["velocity"] = Vector3(p.get("velocity", Vector3())) + nrm * nstr;
                }
            }
        }
        return true;
    }
    if (name == "SplineLocation") {
        String param_name = String(raw(op, "SplineParameter", "User.Spline"));
        Variant obj_v = ctx.get(param_name, raw(op, "Spline", Variant()));
        Object *spline_obj = obj_v.get_type() == Variant::OBJECT ? obj_v.get_validated_object() : nullptr;
        if (spline_obj) {
            String smode = mode("Mode", "Random");
            double u = 0.;
            if (smode == "FollowByNormalizedAge") {
                u = std::clamp(double(p.get("normalized_age", 0.)), 0., 1.);
            } else if (smode == "UniformByIndex") {
                int64_t idx = int64_t(ctx.get("_execution_index", p.get("spawn_execution_index", 0)));
                int64_t cnt = std::max<int64_t>(1, int64_t(ctx.get("_execution_count", p.get("spawn_execution_count", 1))));
                u = cnt > 1 ? double(idx) / double(cnt - 1) : 0.5;
            } else {
                u = double(random_range(op, "SplineU", 0., 1., ctx));
            }
            Dictionary s = NBNativeDataInterfaces::sample_spline(spline_obj, u);
            if (bool(s.get("valid", false))) {
                Vector3 pos_ue = s["position_ue"];
                Vector3 tan_ue = s["tangent_ue"];
                double rad = std::max(0., double(v("Radius", 0.)));
                if (rad > 0.) {
                    Vector3 up_ue = s["up_ue"];
                    Vector3 side = tan_ue.cross(up_ue).normalized();
                    double ang = double(random_range(op, "SplineAng", 0., TAU, ctx));
                    double rr = rad * std::sqrt(double(random_range(op, "SplineRad", 0., 1., ctx)));
                    pos_ue += (side * std::cos(ang) + up_ue * std::sin(ang)) * rr;
                }
                String space = mode("CoordinateSpace", "World");
                if (space == "World" && bool(ctx.get("local_space", true))) {
                    Transform3D inv_sx = Transform3D(ctx.get("source_transform", Transform3D())).affine_inverse();
                    pos_ue = NBNativeValues::godot_to_unreal(inv_sx.xform(NBNativeValues::unreal_to_godot(pos_ue)));
                    tan_ue = NBNativeValues::godot_to_unreal(inv_sx.basis.xform(NBNativeValues::unreal_to_godot(tan_ue))).normalized();
                }
                p["position"] = pos_ue;
                double tvel = double(v("TangentVelocityStrength", 0.));
                if (std::abs(tvel) > 1e-6)
                    p["velocity"] = Vector3(p.get("velocity", Vector3())) + tan_ue * tvel;
            }
        }
        return true;
    }
    if (name == "SkeletalMeshLocation") {
        String param_name = String(raw(op, "SkeletalMeshParameter", "User.SkeletalMesh"));
        Variant obj_v = ctx.get(param_name, raw(op, "SkeletalMesh", Variant()));
        Node *mi_node = obj_v.get_type() == Variant::OBJECT ? Object::cast_to<Node>(obj_v.get_validated_object()) : nullptr;
        if (mi_node) {
            double u = double(random_range(op, "SkelU", 0., 1., ctx));
            double v_r = double(random_range(op, "SkelV", 0., 1., ctx));
            double tu = double(random_range(op, "SkelTri", 0., 1., ctx));
            Dictionary s = NBNativeDataInterfaces::sample_skeletal_mesh(mi_node, u, v_r, tu);
            if (bool(s.get("valid", false))) {
                Vector3 pos_ue = Vector3(s["position_ue"]) + NBNativeValues::vector3(v("Offset", Vector3()));
                Vector3 nrm_ue = Vector3(s["normal_ue"]);
                if (bool(ctx.get("local_space", true))) {
                    Transform3D inv_sx = Transform3D(ctx.get("source_transform", Transform3D())).affine_inverse();
                    pos_ue = NBNativeValues::godot_to_unreal(inv_sx.xform(NBNativeValues::unreal_to_godot(pos_ue)));
                    nrm_ue = NBNativeValues::godot_to_unreal(inv_sx.basis.xform(NBNativeValues::unreal_to_godot(nrm_ue))).normalized();
                }
                p["position"] = pos_ue;
                Dictionary attrs = p.get("attributes", Dictionary());
                attrs[nbauthored::sampled_uv] = Vector2(s.get("uv", Vector2(0.5, 0.5)));
                p["attributes"] = attrs;
                if (bool(raw(op, "WriteNormalToVelocity", false))) {
                    double nstr = double(v("NormalVelocityStrength", 100.));
                    p["velocity"] = Vector3(p.get("velocity", Vector3())) + nrm_ue * nstr;
                }
            }
        }
        return true;
    }
    if (name == "BeamSetup") {
        int64_t idx = int64_t(ctx.get("_execution_index", p.get("spawn_execution_index", 0)));
        int64_t cnt = std::max<int64_t>(1, int64_t(ctx.get("_execution_count", p.get("spawn_execution_count", 1))));
        double t = cnt > 1 ? double(idx) / double(cnt - 1) : 0.0;
        String space = mode("CoordinateSpace", "Local");
        Vector3 p0 = transform(NBNativeValues::vector3(v("BeamStart", Vector3())), space, ctx, true);
        Vector3 p1 = transform(NBNativeValues::vector3(v("BeamEnd", Vector3(500, 0, 0)), Vector3(500, 0, 0)), space, ctx, true);
        Vector3 m0 = transform(NBNativeValues::vector3(v("BeamTangentStart", Vector3())), space, ctx, false);
        Vector3 m1 = transform(NBNativeValues::vector3(v("BeamTangentEnd", Vector3())), space, ctx, false);
        double t2 = t * t, t3 = t2 * t;
        Vector3 pos = p0 * (2. * t3 - 3. * t2 + 1.) + m0 * (t3 - 2. * t2 + t) +
                      p1 * (-2. * t3 + 3. * t2) + m1 * (t3 - t2);
        double noise_amp = double(v("BeamNoiseAmplitude", 0.));
        if (noise_amp > 0. && t > 1e-5 && t < 1. - 1e-5) {
            double freq = double(v("BeamNoiseFrequency", 3.));
            double sim_t = double(ctx.get("Engine.Time", 0.));
            double env = std::sin(t * PI);
            Vector3 dir = (p1 - p0).length_squared() > 1e-8 ? (p1 - p0).normalized() : Vector3(1, 0, 0);
            Vector3 ref_up = std::abs(dir.z) < 0.99 ? Vector3(0, 0, 1) : Vector3(0, 1, 0);
            Vector3 side = dir.cross(ref_up).normalized();
            Vector3 up = dir.cross(side);
            double n1 = std::sin(t * freq * TAU + sim_t * 17.0);
            double n2 = std::cos(t * freq * TAU * 1.37 - sim_t * 13.0);
            pos += (side * n1 + up * n2) * (noise_amp * env);
        }
        p["position"] = pos;
        return true;
    }
    if (name == "ScaleMeshSizeBySpeed") {
        double threshold = std::max(double(v("VelocityThreshold", 1000.)), 1e-4);
        double speed = NBNativeValues::vector3(p.get("velocity", Vector3())).length();
        Vector3 min_s = NBNativeValues::vector3(v("MinScaleFactor", Vector3(1, 1, 1)), Vector3(1, 1, 1));
        Vector3 max_s = NBNativeValues::vector3(v("MaxScaleFactor", Vector3(1, 1, 3)), Vector3(1, 1, 3));
        double alpha = std::clamp(speed / threshold, 0., 1.);
        Vector3 factor = Vector3(p.get("mesh_scale_factor", Vector3(1, 1, 1))) * min_s.lerp(max_s, alpha);
        p["mesh_scale_factor"] = factor;
        p["mesh_scale"] = NBNativeValues::vector3(p.get("initial_mesh_scale", Vector3(1, 1, 1)), Vector3(1, 1, 1)) * factor;
        return true;
    }
    if (name == "SetRibbonID") {
        String rmode = mode("RibbonIDMode", "ModuloExecutionIndex");
        int64_t rid = 0;
        if (rmode == "Constant") {
            rid = int64_t(v("RibbonID", 0));
        } else if (rmode == "SpawnGroup") {
            rid = int64_t(p.get("spawn_group", 0));
        } else {
            int64_t cnt = std::max<int64_t>(1, int64_t(v("RibbonCount", 4)));
            int64_t idx = int64_t(p.get("id", ctx.get("_execution_index", 0)));
            rid = ((idx % cnt) + cnt) % cnt;
        }
        p["ribbon_id"] = rid;
        Dictionary attrs = p.get("attributes", Dictionary());
        attrs["Particles.RibbonID"] = rid;
        p["attributes"] = attrs;
        return true;
    }
    if (name == "SampleTexture") {
        Ref<Texture2D> tex = nbauthored::texture(op, ctx);
        if (tex.is_null()) return false;
        Ref<Image> img = NBNativeDataInterfaces::frame_texture_image(tex);
        if (img.is_null()) return false;
        Vector2 uv = NBNativeValues::vector2(v("UV", Vector2(.5,.5)), Vector2(.5,.5));
        double x = std::clamp(double(uv.x) * img->get_width() - .5, 0., double(img->get_width()-1));
        double y = std::clamp(double(uv.y) * img->get_height() - .5, 0., double(img->get_height()-1));
        int x0 = int(x), y0 = int(y), x1 = std::min(x0+1,img->get_width()-1), y1 = std::min(y0+1,img->get_height()-1);
        Color a = img->get_pixel(x0,y0).lerp(img->get_pixel(x1,y0),x-x0);
        Color b = img->get_pixel(x0,y1).lerp(img->get_pixel(x1,y1),x-x0);
        Dictionary attrs = p.get("attributes", Dictionary());
        attrs[nbauthored::sampled_color] = a.lerp(b,y-y0);
        p["attributes"] = attrs;
        return true;
    }
    if (name == "DissolveMask") {
        Ref<Texture2D> tex = nbauthored::texture(op, ctx);
        if (tex.is_null()) {
            Variant tv = ctx.get("User.Texture Sample", ctx.get("User.DissolveTexture", Variant()));
            if (tv.get_type() == Variant::OBJECT)
                tex = Ref<Texture2D>(Object::cast_to<Texture2D>(tv.get_validated_object()));
        }
        if (tex.is_valid()) {
            Ref<Image> img = NBNativeDataInterfaces::frame_texture_image(tex);
            if (img.is_valid() && img->get_width() > 0 && img->get_height() > 0) {
                Dictionary attrs = p.get("attributes", Dictionary());
                Vector2 def_uv = attrs.has(nbauthored::sampled_uv) ? Vector2(attrs[nbauthored::sampled_uv]) : Vector2(0.5, 0.5);
                Vector2 uv = NBNativeValues::vector2(v("UV", def_uv), def_uv);
                double u_wrap = uv.x - std::floor(uv.x);
                double v_wrap = uv.y - std::floor(uv.y);
                int w = img->get_width(), h = img->get_height();
                double x = u_wrap * double(w) - 0.5;
                double y = v_wrap * double(h) - 0.5;
                int x0 = (int(std::floor(x)) % w + w) % w;
                int y0 = (int(std::floor(y)) % h + h) % h;
                int x1 = (x0 + 1) % w;
                int y1 = (y0 + 1) % h;
                double fx = x - std::floor(x);
                double fy = y - std::floor(y);
                Color c0 = img->get_pixel(x0, y0).lerp(img->get_pixel(x1, y0), fx);
                Color c1 = img->get_pixel(x0, y1).lerp(img->get_pixel(x1, y1), fx);
                double tex_r = c0.lerp(c1, fy).r;
                double alpha = double(v("Alpha", ctx.get("User.Alpha", 0.5)));
                double inner_edge = double(v("innerEdge", 0.3));
                double outer_edge = double(v("outerEdge", 0.4));
                double mask = std::clamp(tex_r - (alpha * 2.0 - 1.0), 0.0, 1.0);
                if (!(mask > inner_edge && mask < outer_edge)) {
                    p["alive"] = false;
                }
            }
        }
        return true;
    }
    if (name == "SampleTexture2D") {
        String param = String(raw(op, "TextureParameter", "User.SampleTexture"));
        Variant tex_v = ctx.get(param, ctx.get("User.SampleTexture", Variant()));
        Ref<Texture2D> tex = tex_v;
        if (tex.is_null())
            return true;
        static std::unordered_map<uint64_t, Ref<Image>> tex_img_cache;
        uint64_t tid = uint64_t(tex->get_instance_id());
        Ref<Image> img;
        auto it = tex_img_cache.find(tid);
        if (it != tex_img_cache.end() && it->second.is_valid()) {
            img = it->second;
        } else {
            img = tex->get_image();
            if (img.is_valid()) {
                if (img->is_compressed())
                    img->decompress();
                if (tex_img_cache.size() >= 64)
                    tex_img_cache.clear();
                tex_img_cache[tid] = img;
            }
        }
        if (img.is_null() || img->get_width() <= 0 || img->get_height() <= 0)
            return true;
        String uv_mode = mode("UVMode", "NormalizedBox");
        Vector2 uv(0.5, 0.5);
        if (uv_mode == "Random") {
            Ref<RandomNumberGenerator> rng = nb_seeded_rng(op, p, ctx);
            if (rng.is_valid()) {
                uv = Vector2(rng->randf(), rng->randf());
                Vector2 box = NBNativeValues::vector2(v("WorldBoxSize", Vector2(200, 200)), Vector2(200, 200));
                if (bool(raw(op, "WritePositionFromUV", false))) {
                    Vector3 cur = NBNativeValues::vector3(p.get("position", Vector3()));
                    p["position"] = Vector3((uv.x - 0.5) * box.x, (uv.y - 0.5) * box.y, cur.z);
                }
            }
        } else if (uv_mode == "ParticleAge") {
            double na = std::clamp(double(p.get("normalized_age", 0.0)), 0.0, 1.0);
            uv = Vector2(na, 0.5);
        } else {
            Vector3 pos = NBNativeValues::vector3(p.get("position", Vector3()));
            Vector2 box = NBNativeValues::vector2(v("WorldBoxSize", Vector2(200, 200)), Vector2(200, 200));
            uv = Vector2(std::clamp(double(pos.x) / std::max(double(box.x), 1.0) + 0.5, 0.0, 1.0),
                         std::clamp(double(pos.y) / std::max(double(box.y), 1.0) + 0.5, 0.0, 1.0));
        }
        int px = std::clamp(int(uv.x * double(img->get_width() - 1)), 0, img->get_width() - 1);
        int py = std::clamp(int(uv.y * double(img->get_height() - 1)), 0, img->get_height() - 1);
        Color sampled = img->get_pixel(px, py);
        if (bool(raw(op, "KillBelowAlpha", false))) {
            double thr = double(v("AlphaThreshold", 0.1));
            if (double(sampled.a) < thr) {
                p["alive"] = false;
                return true;
            }
        }
        if (bool(raw(op, "WriteColor", true)))
            p["color"] = sampled;
        double hscale = double(v("HeightScale", 0.0));
        if (std::abs(hscale) > 1e-6) {
            Vector3 pos = NBNativeValues::vector3(p.get("position", Vector3()));
            double lum = 0.299 * double(sampled.r) + 0.587 * double(sampled.g) + 0.114 * double(sampled.b);
            pos.z += lum * hscale;
            p["position"] = pos;
        }
        return true;
    }
    if (name == "ExportParticleData") {
        if (!ctx.has("_exported_data"))
            return true;
        Array out = ctx["_exported_data"];
        int64_t max_n = std::max<int64_t>(1, int64_t(v("MaxPerTick", 64)));
        if (out.size() >= max_n)
            return true;
        String cond = mode("ExportCondition", "Always");
        bool fire = (cond == "Always") ||
                    (cond == "OnCollision" && bool(p.get("collided_this_frame", false))) ||
                    (cond == "OnDeath" && !bool(p.get("alive", true))) ||
                    (cond == "AgeThreshold" && double(p.get("normalized_age", 0.0)) >= double(v("AgeThreshold", 0.5)));
        if (fire) {
            Dictionary rec;
            rec["id"] = p.get("id", 0);
            Vector3 upos = NBNativeValues::vector3(p.get("position", Vector3()));
            Vector3 uvel = NBNativeValues::vector3(p.get("velocity", Vector3()));
            Transform3D sx = ctx.get("source_transform", Transform3D());
            bool local = bool(ctx.get("local_space", true));
            Vector3 gpos = NBNativeValues::unreal_to_godot(upos);
            Vector3 gvel = NBNativeValues::unreal_to_godot(uvel);
            if (local) {
                gpos = sx.xform(gpos);
                gvel = sx.basis.xform(gvel);
            }
            rec["position"] = gpos;
            rec["velocity"] = gvel;
            rec["color"] = p.get("color", Color(1, 1, 1, 1));
            rec["size"] = p.get("size", Vector2(10, 10));
            rec["age"] = p.get("age", 0.0);
            rec["normalized_age"] = p.get("normalized_age", 0.0);
            rec["spawn_group"] = p.get("spawn_group", 0);
            out.append(rec);
        }
        return true;
    }
    if (name == "CameraQuery") {
        if (!ctx.has("Engine.Camera.Position"))
            return true;
        Vector3 cam_pos_g = NBNativeValues::vector3(ctx["Engine.Camera.Position"]);
        Vector3 cam_fwd_g = NBNativeValues::vector3(ctx.get("Engine.Camera.Forward", Vector3(0, 0, -1)));
        Transform3D sx = ctx.get("source_transform", Transform3D());
        bool local = bool(ctx.get("local_space", true));
        Vector3 ppos_g = NBNativeValues::unreal_to_godot(NBNativeValues::vector3(p.get("position", Vector3())));
        if (local)
            ppos_g = sx.xform(ppos_g);
        Vector3 to_p = ppos_g - cam_pos_g;
        double dist_cm = to_p.length() * 100.0;
        Dictionary attrs = p.get("attributes", Dictionary());
        attrs["Particles.CameraDistance"] = dist_cm;
        p["attributes"] = attrs;
        double kill_near = double(v("KillNearDistance", 0.0));
        if (kill_near > 0.0 && dist_cm < kill_near) {
            p["alive"] = false;
            return true;
        }
        double fade_near = double(v("FadeNearDistance", 0.0));
        if (fade_near > kill_near) {
            double alpha_scale = std::clamp((dist_cm - kill_near) / (fade_near - kill_near), 0.0, 1.0);
            Color c = NBNativeValues::color(p.get("color", Color(1, 1, 1, 1)));
            c.a *= float(alpha_scale);
            p["color"] = c;
        }
        if (bool(raw(op, "KillOutsideFrustum", false)) && to_p.length_squared() > 1e-6) {
            double fov_deg = double(ctx.get("Engine.Camera.FOV", 75.0));
            double cos_half = std::cos(Math::deg_to_rad(fov_deg * 0.65));
            if (to_p.normalized().dot(cam_fwd_g.normalized()) < cos_half)
                p["alive"] = false;
        }
        return true;
    }
    if (name == "AudioSpectrum") {
        Variant spec_v = ctx.get("User.AudioSpectrum", Variant());
        double amp = 0.0;
        if (spec_v.get_type() == Variant::PACKED_FLOAT32_ARRAY) {
            PackedFloat32Array bands = spec_v;
            if (!bands.is_empty()) {
                int64_t band_idx = int64_t(v("FreqBand", -1));
                if (band_idx < 0)
                    band_idx = std::abs(int64_t(p.get("id", 0))) % bands.size();
                else
                    band_idx = std::clamp<int64_t>(band_idx, 0, bands.size() - 1);
                amp = double(bands[band_idx]);
            }
        } else if (ctx.has("User.AudioAmplitude")) {
            amp = double(ctx["User.AudioAmplitude"]);
        }
        amp *= double(v("AmplitudeScale", 1.0));
        double force_up = double(v("ForceUpAmount", 0.0));
        if (std::abs(force_up) > 1e-6) {
            Vector3 fvec = NBNativeValues::vector3(p.get("force", Vector3()));
            fvec.z += amp * force_up;
            p["force"] = fvec;
        }
        double size_amt = double(v("ScaleSizeAmount", 0.0));
        if (std::abs(size_amt) > 1e-6) {
            Vector2 init_sz = NBNativeValues::vector2(p.get("initial_size", p.get("size", Vector2(10, 10))));
            p["size"] = init_sz * float(std::max(0.05, 1.0 + amp * size_amt));
        }
        double col_amt = double(v("ColorIntensityAmount", 0.0));
        if (std::abs(col_amt) > 1e-6) {
            Color ic = NBNativeValues::color(p.get("initial_color", p.get("color", Color(1, 1, 1, 1))));
            float mult = float(std::max(0.0, 1.0 + amp * col_amt));
            p["color"] = Color(ic.r * mult, ic.g * mult, ic.b * mult, ic.a);
        }
        return true;
    }
    if (name == "Grid2DWrite") {
        if (!ctx.has("_grid2d_splats"))
            return true;
        Array splats = ctx["_grid2d_splats"];
        if (splats.size() < 256) {
            Transform3D sx = ctx.get("source_transform", Transform3D());
            bool local = bool(ctx.get("local_space", true));
            Vector3 gpos = NBNativeValues::unreal_to_godot(NBNativeValues::vector3(p.get("position", Vector3())));
            if (local)
                gpos = sx.xform(gpos);
            Dictionary sp;
            sp["grid_name"] = String(raw(op, "GridName", "default"));
            sp["position"] = gpos;
            sp["radius"] = std::max(0.01, double(v("SplatRadius", 15.0)) * 0.01);
            sp["strength"] = double(v("SplatStrength", 0.5));
            splats.append(sp);
        }
        return true;
    }
    if (name == "GenerateLocationEvent" || name == "GenerateDeathEvent" || name == "GenerateCollisionEvent") {
        Dictionary authored = ctx.get("_authored_events", Dictionary());
        String em_name = String(ctx.get("_emitter_name", ""));
        if (em_name.is_empty())
            return true;
        bool fire = false;
        if (name == "GenerateLocationEvent") {
            double rate = double(v("SendRate", 0.));
            if (rate <= 0.) {
                fire = true;
            } else {
                double interval = 1. / rate;
                double accum = double(p.get("_loc_ev_accum", 0.)) + delta;
                if (accum >= interval) {
                    accum = std::fmod(accum, interval);
                    fire = true;
                }
                p["_loc_ev_accum"] = accum;
            }
        } else if (name == "GenerateDeathEvent") {
            fire = !bool(p.get("alive", true));
        } else if (name == "GenerateCollisionEvent") {
            fire = bool(p.get("collided_this_frame", false));
        }
        if (fire) {
            String ev_name = String(raw(op, "EventName",
                                        name == "GenerateDeathEvent" ? "Death"
                                        : name == "GenerateCollisionEvent" ? "Collision" : "Location"));
            String key = em_name + ":" + ev_name;
            Array list = authored.has(key) ? Array(authored[key]) : Array();
            Dictionary ev;
            ev["position"] = p.get("position", Vector3());
            ev["velocity"] = p.get("velocity", Vector3());
            ev["color"] = p.get("color", Color(1, 1, 1, 1));
            ev["id"] = p.get("id", 0);
            list.append(ev);
            authored[key] = list;
        }
        return true;
    }
    return false;
}
} // namespace godot
