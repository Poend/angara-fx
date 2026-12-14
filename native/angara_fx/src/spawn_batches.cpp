#include "particle_view.h"
#include "spawn_scheduler.h"
#include "module_execution.h"
#include "vm_datasets.h"
#include <godot_cpp/classes/random_number_generator.hpp>
#include <algorithm>
namespace godot {
void NBNativeSpawnScheduler::append_legacy(Dictionary emitter, const Array &births, double delta,
                                           const Dictionary &frame, const Dictionary &schema,
                                           const Transform3D &start, const Transform3D &end) {
    Dictionary plan = emitter["plan"], gpu_defaults;
    double time = frame.get("simulation_time", 0.);
    Dictionary birth_frame = frame.duplicate();
    for (int n = 0; n < births.size(); ++n) {
        Dictionary birth = births[n];
        double when = birth["time"];
        birth_frame["spawn_group"] = birth.get("group", 0);
        double weight = delta > 0. ? std::clamp((when - time) / delta, 0., 1.) : 1.;
        Transform3D transform = bool(plan["interpolated_spawn"]) ? start.interpolate_with(end, weight) : end;
        if (!bool(emitter.get("host_volume_carrier", false)) && emitter.has("gpu") && !emitter.has("native_vm"))
            NBNativeParticleModules::spawn_with_defaults(emitter, when, transform, birth["execution_index"],
                                                        birth["execution_count"], birth_frame, schema, gpu_defaults);
        else
            NBNativeParticleModules::spawn(emitter, when, transform, birth["execution_index"],
                                           birth["execution_count"], birth_frame, schema);
        if (birth.has("event_payload")) {
            Array pts = emitter["particles"];
            if (!pts.is_empty()) {
                Dictionary p = pts[pts.size() - 1];
                Dictionary payload = birth["event_payload"];
                p["position"] = payload.get("position", p.get("position", Vector3()));
                p["initial_position"] = p["position"];
                double vscale = double(payload.get("velocity_scale", 0.5));
                p["velocity"] = Vector3(p.get("velocity", Vector3())) +
                                Vector3(payload.get("velocity", Vector3())) * vscale;
                if (bool(payload.get("inherit_color", true))) {
                    p["color"] = payload.get("color", p.get("color", Color(1, 1, 1, 1)));
                    p["initial_color"] = p["color"];
                }
            }
        }
    }
}
Dictionary NBNativeSpawnScheduler::append_events(Dictionary emitter, const Array &events, double delta,
                                                 int64_t maximum, const Dictionary &frame,
                                                 const Dictionary &schema, const Transform3D &start,
                                                 const Transform3D &end) {
    Dictionary result;
    TypedArray<String> errors;
    result["errors"] = errors;
    result["capacity_reached"] = false;
    double time = frame.get("simulation_time", 0.);
    Dictionary plan = emitter["plan"], gpu_defaults;
    const bool has_vm_spawn = emitter.has("native_vm") && Dictionary(emitter["native_vm"]).has("ParticleSpawn");
    const bool vm_authored_spawn = bool(plan.get("vm_authored_spawn", false)) || (emitter.has("native_vm") && !has_vm_spawn);
    bool native = has_vm_spawn && !vm_authored_spawn;
    Ref<NBNativeVMParticles> fast_spawn_adapter;
    bool fast_spawn_ready = false;
    if (native && bool(emitter.get("vm_births_only", false))) {
        Dictionary adapters = emitter.get("native_vm", Dictionary());
        fast_spawn_adapter = adapters.get("ParticleSpawn", Variant());
        if (fast_spawn_adapter.is_valid() && fast_spawn_adapter->get_ready() &&
            !fast_spawn_adapter->get_capture_execution() && !fast_spawn_adapter->has_dataset0_inputs() &&
            fast_spawn_adapter->has_variable_named("Position") &&
            fast_spawn_adapter->has_variable_named("UniqueID")) {
            fast_spawn_ready = true;
        }
    }
    int64_t pending_fast_births = 0;
    for (int n = 0; n < events.size(); ++n) {
        Dictionary event = events[n];
        int64_t count = event["count"];
        double interval = event["interval"], start_dt = event["start_dt"];
        Array particles = emitter["particles"];
        int64_t available =
                    std::max(int64_t(0), maximum - NBNativeParticleView::particle_count(emitter) - pending_fast_births),
                created_count = std::min(count, available);
        if (count > available)
            result["capacity_reached"] = true;
        Dictionary batch;
        batch["particles"] = Array();
        batch["total"] = emitter["emitted"];
        batch["interval"] = interval;
        batch["start_dt"] = start_dt;
        batch["group"] = event["group"];
        for (const char *field : {"handler", "event_input", "event_index"})
            if (event.has(field))
                batch[field] = event[field];
        if (native) {
            if (created_count < 0 || created_count > 1000000) {
                errors.append("Invalid native spawn template count.");
                return result;
            }
            if (fast_spawn_ready && !event.has("handler")) {
                if (created_count > 0) {
                    Ref<RandomNumberGenerator> stream = emitter.get("rng", Variant());
                    if (stream.is_null()) {
                        errors.append("Native spawn templates require the emitter RNG.");
                        return result;
                    }
                    for (int64_t i = 0; i < created_count; ++i)
                        stream->randi();
                    if (!emitter.has("_fast_spawn_meta"))
                        emitter["_fast_spawn_meta"] =
                            NBNativeVMParticles::build_fast_spawn_meta(emitter, fast_spawn_adapter);
                    int64_t first = emitter.get("emitted", 0);
                    emitter["emitted"] = first + created_count;
                    pending_fast_births += created_count;
                    batch["fast_count"] = created_count;
                    Array batches = emitter["vm_spawn_batches"];
                    batches.append(batch);
                }
                continue;
            }
            Dictionary created = NBNativeVMParticles::append_spawn_templates(
                emitter, created_count, time, delta, start_dt, interval, start, end);
            Array failure = created["errors"];
            if (!failure.is_empty()) {
                errors.append_array(failure);
                return result;
            }
            Array rows = created["particles"];
            batch["particles"] = rows;
            if (!rows.is_empty()) {
                Array batches = emitter["vm_spawn_batches"];
                batches.append(batch);
            }
            continue;
        }
        Dictionary birth_frame = frame.duplicate();
        birth_frame["spawn_group"] = event["group"];
        // Preserve the original SpawnInfo operands. Subtracting absolute
        // single-precision timestamps loses sub-frame precision on the GPU.
        if (emitter.has("gpu") && bool(plan["interpolated_spawn"]) &&
            String(plan.get("spawn_update_mode", "RunUpdateScript")) != "RunUpdateScript") {
            birth_frame["gpu_spawn_start"] = start_dt;
            birth_frame["gpu_spawn_interval"] = interval;
        }
        auto f32 = [](double value) { return double(float(value)); };
        for (int64_t index = 0; index < created_count; ++index) {
            double offset = f32(start_dt + f32(interval * double(index))),
                   birth = bool(plan["interpolated_spawn"]) ? time + offset : time;
            if (String(plan.get("spawn_update_mode", "RunUpdateScript")) == "RunUpdateScript")
                birth = time + delta - f32(f32(delta) - f32(f32(delta) - start_dt));
            double weight = delta > 0. ? std::clamp(offset / delta, 0., 1.) : 1.;
            Transform3D transform =
                bool(plan["interpolated_spawn"]) ? start.interpolate_with(end, weight) : end;
            if (!bool(emitter.get("host_volume_carrier", false)) && emitter.has("gpu"))
                NBNativeParticleModules::spawn_with_defaults(emitter, birth, transform, index, created_count,
                                                            birth_frame, schema, gpu_defaults);
            else {
                NBNativeParticleModules::spawn(emitter, birth, transform, index, created_count, birth_frame, schema);
                if (vm_authored_spawn && emitter.has("native_vm")) {
                    Array pts = emitter["particles"];
                    if (!pts.is_empty()) {
                        Dictionary spawned_p = pts[pts.size() - 1];
                        spawned_p["vm_authored_spawned"] = true;
                    }
                }
            }
        }
    }
    return result;
}
} // namespace godot
