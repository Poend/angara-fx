#include "editor_operations.h"
#include "effect_compiler.h"
#include "value_evaluator.h"
#include <godot_cpp/variant/utility_functions.hpp>
#include <cmath>
namespace godot {
using nbdocument::dict;
static Dictionary build_timeline_row(const Ref<Resource> &emitter, Variant plan_duration, Variant plan_loop,
                                     Variant plan_runnable) {
    Ref<Resource> state;
    Array stages = emitter->get("stages");
    for (int64_t s = 0; s < stages.size(); ++s) {
        Ref<Resource> stage = stages[s];
        if (stage.is_null() || stage->get("stage_name") != Variant("EmitterUpdate"))
            continue;
        Array operations = stage->get("operations");
        for (int64_t m = 0; m < operations.size(); ++m) {
            Ref<Resource> module = operations[m];
            if (module.is_valid() && bool(module->get("enabled")) &&
                module->get("module_name") == Variant("EmitterState"))
                state = module;
        }
    }
    String caption = state.is_null() ? "Infinite " + String::chr(0xb7) + " default"
                                     : String(bool(plan_loop) ? "Infinite" : "Once");
    Dictionary row = dict({{"emitter", emitter},
                           {"state", state.is_valid() ? Variant(state) : Variant()},
                           {"duration_input", Variant()},
                           {"duration", plan_duration},
                           {"loop", plan_loop},
                           {"enabled", emitter->get("enabled")},
                           {"runnable", plan_runnable},
                           {"known", true},
                           {"editable", state.is_valid()},
                           {"caption", caption}});
    if (state.is_valid()) {
        Array inputs = state->get("inputs");
        Variant duration = NBNativeValues::input_value(inputs, "LoopDuration", 1.0);
        String mode =
            NBNativeValues::enum_name(NBNativeValues::input_value(inputs, "LoopBehavior", "Infinite"));
        bool delayed = NBNativeValues::input_value(inputs, "UseLoopDelay", false);
        Variant delay_v = NBNativeValues::input_value(inputs, "LoopDelay", 0.0);
        Variant count_v = NBNativeValues::input_value(inputs, "LoopCount", 1);
        bool numeric = nbdocument::number(duration) && std::isfinite(double(duration));
        bool delay_ok = !delayed || (nbdocument::number(delay_v) && std::isfinite(double(delay_v)) && double(delay_v) >= 0.0);
        int64_t loop_count = (nbdocument::number(count_v) && std::isfinite(double(count_v))) ? int64_t(std::round(double(count_v))) : 1;
        bool mode_ok = (mode == "Once" || mode == "Infinite" || (mode == "Multiple" && loop_count >= 1));
        row["known"] = numeric && double(duration) > 0.0 && mode_ok && delay_ok;
        row["editable"] = numeric;
        row["delay"] = (delayed && delay_ok) ? double(delay_v) : 0.0;
        row["loop_count"] = (mode == "Multiple") ? loop_count : (mode == "Once" ? int64_t(1) : int64_t(0));
        if (numeric && double(duration) > 0.0 && double(plan_duration) <= 0.0)
            row["duration"] = double(duration);
        if (mode == "Multiple") {
            row["loop"] = false;
            caption = "Multiple " + String::chr(0xd7) + String::num_int64(loop_count);
        } else {
            caption = mode;
        }
        if (delayed) {
            caption += delay_ok ? (" " + String::chr(0xb7) + " delay " + String::num(double(delay_v), 2) + "s")
                                : (" " + String::chr(0xb7) + " delay unsupported");
        }
        if (!bool(row["known"]))
            caption = "Unresolved lifecycle " + String::chr(0xb7) + " " + caption;
        row["caption"] = caption;
        for (int64_t n = 0; n < inputs.size(); ++n) {
            Ref<Resource> entry = inputs[n];
            if (entry.is_valid() && entry->get("input_name") == Variant("LoopDuration")) {
                row["duration_input"] = entry;
                break;
            }
        }
    }
    return row;
}

TypedArray<Dictionary> NBNativeEditorOperations::timeline_from_compiled(const Ref<Resource> &effect,
                                                                        const Dictionary &compiled) {
    TypedArray<Dictionary> rows;
    if (effect.is_null())
        return rows;
    Array plans = compiled.get("emitters", Array());
    for (int64_t i = 0; i < plans.size(); ++i) {
        Dictionary plan = plans[i];
        Ref<Resource> emitter = plan["source"];
        if (emitter.is_null())
            continue;
        rows.append(build_timeline_row(emitter, plan.get("duration", 1.0), plan.get("loop", true),
                                       plan.get("runnable", true)));
    }
    return rows;
}

TypedArray<Dictionary> NBNativeEditorOperations::timeline_fast(const Ref<Resource> &effect) {
    TypedArray<Dictionary> rows;
    if (effect.is_null())
        return rows;
    Array emitters = effect->get("emitters");
    for (int64_t i = 0; i < emitters.size(); ++i) {
        Ref<Resource> emitter = emitters[i];
        if (emitter.is_null())
            continue;
        double dur = 1.0;
        bool loop = true;
        Array stages = emitter->get("stages");
        for (int64_t s = 0; s < stages.size(); ++s) {
            Ref<Resource> stage = stages[s];
            if (stage.is_null() || stage->get("stage_name") != Variant("EmitterUpdate"))
                continue;
            Array operations = stage->get("operations");
            for (int64_t m = 0; m < operations.size(); ++m) {
                Ref<Resource> module = operations[m];
                if (module.is_valid() && bool(module->get("enabled")) &&
                    module->get("module_name") == Variant("EmitterState")) {
                    Array inputs = module->get("inputs");
                    Variant d = NBNativeValues::input_value(inputs, "LoopDuration", 1.0);
                    if (nbdocument::number(d) && std::isfinite(double(d)) && double(d) > 0.0)
                        dur = double(d);
                    String mode = NBNativeValues::enum_name(
                        NBNativeValues::input_value(inputs, "LoopBehavior", "Infinite"));
                    loop = (mode == "Infinite");
                }
            }
        }
        rows.append(build_timeline_row(emitter, dur, loop, bool(emitter->get("enabled"))));
    }
    return rows;
}

TypedArray<Dictionary> NBNativeEditorOperations::timeline(const Ref<Resource> &effect,
                                                          const Dictionary &dependencies,
                                                          const Dictionary &contracts) {
    TypedArray<Dictionary> rows;
    if (effect.is_null())
        return rows;
    Array arguments;
    arguments.append(effect);
    arguments.append(Dictionary());
    arguments.append(Dictionary());
    Dictionary compiled =
        NBNativeEffectCompiler::invoke("compile_effect", arguments, dependencies, contracts);
    return timeline_from_compiled(effect, compiled);
}
Dictionary NBNativeEditorOperations::snapshot_bounds(const Array &snapshot) {
    AABB bounds;
    bool populated = false;
    for (int64_t i = 0; i < snapshot.size(); ++i) {
        Dictionary particle = snapshot[i];
        Variant world = particle.get("world_bounds", Variant());
        if (world.get_type() == Variant::AABB) {
            AABB mesh = world;
            if (mesh.position.is_finite() && mesh.get_end().is_finite()) {
                bounds = populated ? bounds.merge(mesh) : mesh;
                populated = true;
                continue;
            }
        }
        Vector3 position = particle.get("world_position", Vector3());
        Vector2 size = particle.get("size_cm", Vector2());
        if (!position.is_finite() || !size.is_finite())
            continue;
        double radius = MAX(double(size.length()) * .005, .002);
        Vector3 extent = Vector3(1, 1, 1) * radius;
        AABB box(position - extent, extent * 2.0);
        bounds = populated ? bounds.merge(box) : box;
        populated = true;
    }
    return dict({{"valid", populated}, {"bounds", bounds}});
}
Vector3 NBNativeEditorOperations::frame(Camera3D *camera, const AABB &bounds, const Vector2 &viewport_size) {
    Vector3 target = bounds.get_center();
    double aspect = MAX(double(viewport_size.x) / MAX(double(viewport_size.y), 1.0), .01),
           tangent = std::tan(UtilityFunctions::deg_to_rad(camera->get_fov()) * .5);
    bool keep_height = camera->get_keep_aspect_mode() == Camera3D::KEEP_HEIGHT;
    double horizontal = keep_height ? tangent * aspect : tangent,
           vertical = keep_height ? tangent : tangent / aspect;
    Basis basis = camera->get_global_basis().orthonormalized();
    double distance = .05;
    for (int index = 0; index < 8; ++index) {
        Vector3 corner = bounds.get_endpoint(index) - target;
        double x = corner.dot(basis.get_column(0)), y = corner.dot(basis.get_column(1)),
               z = corner.dot(basis.get_column(2));
        distance = MAX(distance, z + MAX(std::abs(x) / horizontal, std::abs(y) / vertical) * 1.15);
    }
    camera->set_global_position(target + basis.get_column(2) * distance);
    camera->look_at(target, basis.get_column(1));
    camera->set_near(MIN(.05, MAX(distance - bounds.size.length() * .5, .004) * .25));
    camera->set_far(MAX(100.0, distance + bounds.size.length() * 2.0));
    return target;
}
} // namespace godot
