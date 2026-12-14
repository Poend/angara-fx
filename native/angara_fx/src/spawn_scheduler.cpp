#include "particle_view.h"
#include "spawn_scheduler.h"
#include "runtime_control.h"
#include "value_evaluator.h"
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/random_number_generator.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <algorithm>
#include <cmath>
#include <vector>
namespace godot {
namespace {
double f32(double v) {
    return double(float(v));
}
int64_t sibling_emitter_count(const Dictionary &emitter, const Variant &reader_raw) {
    Dictionary counts = emitter.get("_sibling_emitter_counts", Dictionary());
    if (counts.is_empty())
        return 0;
    Variant parsed = reader_raw;
    if (parsed.get_type() == Variant::STRING) {
        String s = parsed;
        if (s.begins_with("{"))
            parsed = JSON::parse_string(s);
    }
    String target;
    if (parsed.get_type() == Variant::DICTIONARY) {
        Dictionary d = parsed;
        if (d.has("EmitterBinding") && d["EmitterBinding"].get_type() == Variant::DICTIONARY)
            target = Dictionary(d["EmitterBinding"]).get("emitterName", "");
        else if (d.has("emitterName"))
            target = d.get("emitterName", "");
    } else if (parsed.get_type() == Variant::STRING) {
        target = parsed;
    }
    if (target.is_empty())
        return 0;
    if (counts.has(target))
        return int64_t(counts[target]);
    String lower = target.to_lower();
    Array keys = counts.keys();
    for (int i = 0; i < keys.size(); ++i)
        if (String(keys[i]).to_lower() == lower)
            return int64_t(counts[keys[i]]);
    return 0;
}
struct Birth {
    double time;
    int64_t order, index, count, group;
    Dictionary event_payload;
};
Variant input(const Ref<Resource> &operation, const String &name, const Variant &fallback) {
    return NBNativeDocument::input_value(operation->get("inputs"), name, fallback);
}
} // namespace
void NBNativeSpawnScheduler::_bind_methods() {
    ClassDB::bind_static_method(
        "NBNativeSpawnScheduler",
        D_METHOD("append_legacy", "emitter", "births", "delta", "frame", "schema", "start", "end"),
        &NBNativeSpawnScheduler::append_legacy);
    ClassDB::bind_static_method(
        "NBNativeSpawnScheduler",
        D_METHOD("append_events", "emitter", "events", "delta", "maximum", "frame", "schema", "start", "end"),
        &NBNativeSpawnScheduler::append_events);
    ClassDB::bind_static_method(
        "NBNativeSpawnScheduler",
        D_METHOD("source", "emitter", "system", "time", "delta", "lifecycle_delta", "context", "assignment"),
        &NBNativeSpawnScheduler::source);
    ClassDB::bind_static_method("NBNativeSpawnScheduler", D_METHOD("burst_10", "operation", "age", "delta"),
                                &NBNativeSpawnScheduler::burst_10);
    ClassDB::bind_static_method(
        "NBNativeSpawnScheduler",
        D_METHOD("legacy", "emitter", "time", "delta", "maximum", "include_initial", "context", "assignment"),
        &NBNativeSpawnScheduler::legacy);
}
Dictionary NBNativeSpawnScheduler::source(Dictionary emitter, const Dictionary &system, double time,
                                          double delta, double lifecycle_delta, const Callable &context,
                                          const Callable &assignment) {
    Dictionary result;
    Array events, errors;
    result["events"] = events;
    result["errors"] = errors;
    result["lifecycle_error"] = String();
    if (lifecycle_delta < 0.)
        return result;
    Dictionary plan = emitter["plan"], stages = plan.get("stages", Dictionary());
    Array operations = stages.get("EmitterUpdate", Array());
    std::vector<Dictionary> pending;
    for (int index = 0; index < operations.size(); ++index) {
        Ref<Resource> op = operations[index];
        if (op.is_null() || !bool(op->get("enabled")))
            continue;
        String name = op->get("module_name");
        Dictionary state = emitter["lifecycle"];
        Array particles = emitter["particles"];
        if (name == "EmitterState") {
            if (bool(emitter.get("_skip_emitter_state_tick", false)))
                continue;
            String error = NBNativeLifecycle::emitter_tick(
                state, plan["lifecycle"], system, NBNativeParticleView::particle_count(emitter), lifecycle_delta,
                context.call(emitter, lifecycle_delta, time + delta));
            if (!error.is_empty()) {
                result["lifecycle_error"] = error;
                return result;
            }
            emitter["source_emitter_age"] = state["Age"];
            emitter["source_looped_age"] = state["LoopedAge"];
            if (int64_t(state["ExecutionState"]) >= 3) {
                NBNativeParticleView::clear_particles(emitter);
                return result;
            }
            continue;
        }
        if (String(op->get("operation_kind")) == "assignment") {
            assignment.call(op, emitter, lifecycle_delta, time + delta);
            continue;
        }
        if (int64_t(state["ExecutionState"]) != 0)
            continue;
        double age = state["LoopedAge"], interval = 0., start = 0.;
        int64_t count = 0;
        auto eval_scalar = [&](const Variant &raw, const Dictionary &ctx, double fallback) -> double {
            Variant r = (raw.get_type() == Variant::DICTIONARY) ? NBNativeValues::evaluate(raw, ctx) : raw;
            if ((r.get_type() == Variant::FLOAT || r.get_type() == Variant::INT) && std::isfinite(double(r)))
                return double(r);
            return fallback;
        };
        auto check_spawn_gates = [&](const Dictionary &ctx) -> bool {
            if (bool(input(op, "UseLoopCountLimit", false))) {
                int64_t limit = int64_t(std::floor(eval_scalar(input(op, "LoopCountLimit", 1), ctx, 1.0)));
                int64_t loops = int64_t(state.get("LoopCount", 0));
                if (limit <= 0 || loops >= limit)
                    return false;
            }
            if (bool(input(op, "UseSpawnProbability", false))) {
                double prob = eval_scalar(input(op, "SpawnProbability", 1.0), ctx, 1.0);
                if (prob <= 0.0)
                    return false;
                if (prob < 1.0) {
                    Ref<RandomNumberGenerator> rng = emitter.get("rng", Variant());
                    double draw = rng.is_valid() ? double(rng->randf()) : 0.0;
                    if (draw >= prob)
                        return false;
                }
            }
            return true;
        };
        if (name == "SpawnBurst_Instantaneous@1.0") {
            Dictionary ctx = context.call(emitter, lifecycle_delta, time + delta);
            if (!check_spawn_gates(ctx))
                continue;
            double spawn = f32(eval_scalar(input(op, "SpawnTime", 0.), ctx, 0.0));
            start = f32(spawn - f32(age - lifecycle_delta));
            if (start >= 0. && f32(spawn - age) < 0.)
                count = std::max(int64_t(std::floor(eval_scalar(input(op, "SpawnCount", 0), ctx, 0.0))), int64_t(0));
        } else if (name == "SpawnBurst_Instantaneous") {
            Dictionary ctx = context.call(emitter, lifecycle_delta, time + delta);
            if (!check_spawn_gates(ctx))
                continue;
            double spawn = f32(eval_scalar(input(op, "SpawnTime", 0.), ctx, 0.0));
            start = f32(spawn - f32(age - lifecycle_delta));
            if (start >= 0. && f32(spawn - age) < 0.)
                count = std::max(int64_t(std::floor(eval_scalar(input(op, "SpawnCount", 1), ctx, 0.0))), int64_t(0));
        } else if (name == "SpawnRate") {
            if (age < 0.)
                continue;
            Dictionary ctx = context.call(emitter, lifecycle_delta, time + delta);
            if (!check_spawn_gates(ctx))
                continue;
            Variant resolved = NBNativeValues::evaluate(input(op, "SpawnRate", 0.), ctx);
            if ((resolved.get_type() != Variant::FLOAT && resolved.get_type() != Variant::INT) ||
                !std::isfinite(double(resolved)) || double(resolved) <= 0.)
                continue;
            double rate = f32(resolved);
            Dictionary carry = emitter["rate_carry"];
            String id = op->get("stable_id");
            double previous = carry.get(id, 0.), total = f32(f32(rate * lifecycle_delta) + previous);
            if (!std::isfinite(total) || total >= double(INT64_MAX)) {
                errors.append("SpawnRate exceeds the supported integer population range.");
                return result;
            }
            interval = f32(1. / rate);
            start = f32(interval * f32(1. - previous));
            count = int64_t(std::floor(total));
            carry[id] = f32(total - double(count));
        } else if (name == "SpawnPerUnit") {
            if (age < 0.)
                continue;
            Dictionary ctx = context.call(emitter, lifecycle_delta, time + delta);
            double dist_cm = double(emitter.get("_step_distance_cm", 0.));
            double tol = std::max(0., double(NBNativeValues::evaluate(input(op, "MovementTolerance", 0.1), ctx)));
            if (dist_cm <= tol)
                continue;
            double per_unit = std::max(0., double(NBNativeValues::evaluate(input(op, "SpawnPerUnit", 1.0), ctx)));
            double spacing = std::max(1e-4, double(NBNativeValues::evaluate(input(op, "SpawnSpacing", 10.0), ctx)));
            int64_t max_frame = std::max<int64_t>(1, int64_t(NBNativeValues::evaluate(input(op, "MaxFrameSpawnCount", 500), ctx)));
            Dictionary carry = emitter["rate_carry"];
            String id = op->get("stable_id");
            double previous = carry.get(id, 0.);
            double total = previous + (dist_cm / spacing) * per_unit;
            if (!std::isfinite(total) || total <= 0.)
                continue;
            count = std::min<int64_t>(max_frame, int64_t(std::floor(total)));
            carry[id] = total - double(std::floor(total));
            if (count > 0) {
                interval = f32(lifecycle_delta / double(count));
                start = f32(interval * 0.5);
            }
        } else if (name == "SpawnParticlesFromOtherEmitter") {
            if (age < 0.)
                continue;
            Dictionary ctx = context.call(emitter, lifecycle_delta, time + delta);
            if (!check_spawn_gates(ctx))
                continue;
            const bool enabled = bool(NBNativeValues::evaluate(input(op, "SpawningEnabled", true), ctx));
            int64_t src_count = sibling_emitter_count(emitter, input(op, "AttributeReader", Variant()));
            // Niagara accumulates the fractional rate once per source, even
            // while the reader is empty. Only the integer count is replicated.
            const bool per_particle = bool(input(op, "CalculateSpawnRatePerParticle", true));
            const int64_t copies = per_particle ? src_count : 1;
            double rate = eval_scalar(input(op, "SpawnRate", 0.), ctx, 0.);
            if (rate <= 0.)
                continue;
            if (per_particle) {
                double cap = eval_scalar(input(op, "SpawnRatePerParticleCap", 10000.), ctx, 10000.);
                if (cap > 0.)
                    rate = std::min(rate, cap);
            }
            rate = f32(rate);
            Dictionary carry = emitter["rate_carry"];
            String id = op->get("stable_id");
            double previous = carry.get(id, 0.), total = f32(f32(rate * lifecycle_delta) + previous);
            if (!std::isfinite(total) || total <= 0.)
                continue;
            if (total >= double(INT64_MAX)) {
                errors.append("SpawnParticlesFromOtherEmitter exceeds the supported integer population range.");
                return result;
            }
            const int64_t per_source = int64_t(std::floor(total));
            carry[id] = f32(total - double(per_source));
            if (!enabled || src_count <= 0)
                continue;
            if (per_source > INT64_MAX / copies) {
                errors.append("SpawnParticlesFromOtherEmitter exceeds the supported integer population range.");
                return result;
            }
            const double step = f32(1. / rate);
            interval = f32(step / copies);
            start = f32(f32(step * f32(1. - previous)) / copies);
            count = per_source * copies;
        } else
            continue;
        Variant group = NBNativeValues::evaluate(input(op, "SpawnGroup", 0),
                                                 context.call(emitter, lifecycle_delta, time + delta));
        if ((group.get_type() != Variant::FLOAT && group.get_type() != Variant::INT) ||
            !std::isfinite(double(group)) || double(group) != std::floor(double(group))) {
            errors.append("SpawnGroup must resolve to an integer.");
            return result;
        }
        Dictionary order = plan.get("spawn_info_order", Dictionary()), event;
        event["count"] = count;
        event["interval"] = interval;
        event["start_dt"] = start;
        event["group"] = int64_t(group);
        event["order"] = order.get(op->get("stable_id"), int64_t(pending.size()));
        pending.push_back(event);
    }
    std::stable_sort(pending.begin(), pending.end(), [](const Dictionary &a, const Dictionary &b) {
        return int64_t(a["order"]) < int64_t(b["order"]);
    });
    for (auto &event : pending)
        events.append(event);
    return result;
}
Dictionary NBNativeSpawnScheduler::burst_10(const Ref<Resource> &operation, double age, double delta) {
    Dictionary result;
    result["count"] = 0;
    result["start_dt"] = 0.;
    if (operation.is_null())
        return result;
    double current = f32(age), spawn = f32(input(operation, "SpawnTime", 0.)),
           previous = f32(current - f32(delta)), start = f32(spawn - previous);
    result["start_dt"] = start;
    result["count"] =
        start >= 0 && f32(spawn - current) < 0 ? int64_t(input(operation, "SpawnCount", 0)) : int64_t(0);
    return result;
}
Dictionary NBNativeSpawnScheduler::legacy(Dictionary emitter, double time, double delta, int64_t maximum,
                                          bool initial, const Callable &context, const Callable &assignment) {
    Dictionary result;
    Array births, diagnostics;
    result["births"] = births;
    result["diagnostics"] = diagnostics;
    result["capacity_reached"] = false;
    Dictionary plan = emitter.get("plan", Dictionary());
    double duration = plan.get("duration", 0.);
    bool loop = plan.get("loop", false);
    if (!std::isfinite(time) || !std::isfinite(delta) || delta < 0 || !std::isfinite(duration) ||
        duration <= 0 || maximum < 0 || maximum > 1000000) {
        Dictionary error;
        error["severity"] = "error";
        error["message"] = "Invalid spawn scheduling time, duration or capacity.";
        diagnostics.append(error);
        return result;
    }
    if (!loop && time >= duration)
        return result;
    double finish = loop ? time + delta : std::min(time + delta, duration);
    Dictionary stages = plan.get("stages", Dictionary());
    Array operations = stages.get("EmitterUpdate", Array());
    std::vector<Birth> pending;
    int64_t group = 0;
    auto append = [&](double when, int64_t index, int64_t count) {
        if (int64_t(pending.size()) <= maximum)
            pending.push_back({when, int64_t(pending.size()), index, count, group});
    };
    for (int n = 0; n < operations.size(); ++n) {
        Ref<Resource> operation = operations[n];
        if (operation.is_null() || !bool(operation->get("enabled")))
            continue;
        if (String(operation->get("operation_kind")) == "assignment") {
            if (assignment.is_valid())
                assignment.call(operation, emitter, delta, finish);
            continue;
        }
        String name = operation->get("module_name");
        Variant group_input = input(operation, "SpawnGroup", 0);
        if (group_input.get_type() == Variant::DICTIONARY)
            group_input = NBNativeValues::evaluate(group_input, context.is_valid() ? Dictionary(context.call(emitter, delta, finish)) : Dictionary());
        group = int64_t(group_input);
        if (name == "SpawnBurst_Instantaneous@1.0") {
            Dictionary event = burst_10(operation, loop ? std::fmod(finish, duration) : finish, delta);
            int64_t count = event["count"];
            for (int64_t index = 0; index < std::min(count, maximum + 1); ++index)
                append(time + double(event["start_dt"]), index, count);
        } else if (name == "SpawnBurst_Instantaneous") {
            Dictionary ctx =
                context.is_valid() ? Dictionary(context.call(emitter, delta, finish)) : Dictionary();
            Variant raw_spawn = input(operation, "SpawnTime", 0.);
            Variant raw_count = input(operation, "SpawnCount", 1);
            if (raw_spawn.get_type() == Variant::DICTIONARY)
                raw_spawn = NBNativeValues::evaluate(raw_spawn, ctx);
            if (raw_count.get_type() == Variant::DICTIONARY)
                raw_count = NBNativeValues::evaluate(raw_count, ctx);
            double spawn = (raw_spawn.get_type() == Variant::FLOAT || raw_spawn.get_type() == Variant::INT) ? double(raw_spawn) : 0.0;
            int64_t count = (raw_count.get_type() == Variant::FLOAT || raw_count.get_type() == Variant::INT)
                                ? std::max(int64_t(0), int64_t(std::floor(double(raw_count))))
                                : int64_t(0);
            if (bool(input(operation, "UseSpawnProbability", false))) {
                Variant raw_p = input(operation, "SpawnProbability", 1.0);
                if (raw_p.get_type() == Variant::DICTIONARY)
                    raw_p = NBNativeValues::evaluate(raw_p, ctx);
                double prob = (raw_p.get_type() == Variant::FLOAT || raw_p.get_type() == Variant::INT) ? double(raw_p) : 1.0;
                if (prob <= 0.0)
                    count = 0;
                else if (prob < 1.0) {
                    Ref<RandomNumberGenerator> rng = emitter.get("rng", Variant());
                    if (rng.is_valid() && double(rng->randf()) >= prob)
                        count = 0;
                }
            }
            if (!count)
                continue;
            double first_cycle = loop ? std::max(0., std::floor((time - spawn) / duration)) : 0.,
                   last_cycle = loop ? std::floor((finish - spawn + 1e-9) / duration) : 0.;
            if (!std::isfinite(first_cycle) || !std::isfinite(last_cycle) || std::abs(first_cycle) > 9e15 ||
                std::abs(last_cycle) > 9e15)
                continue;
            for (int64_t cycle = int64_t(first_cycle);
                 cycle <= int64_t(last_cycle) && int64_t(pending.size()) <= maximum; ++cycle) {
                double when = spawn + double(cycle) * duration;
                if ((when > time + 1e-9 || (initial && Math::is_zero_approx(when))) &&
                    when <= finish + 1e-9) {
                    for (int64_t index = 0; index < std::min(count, maximum + 1); ++index)
                        append(when, index, count);
                }
            }
        } else if (name == "SpawnRate") {
            Dictionary ctx =
                context.is_valid() ? Dictionary(context.call(emitter, delta, finish)) : Dictionary();
            Variant resolved = NBNativeValues::evaluate(input(operation, "SpawnRate", 0.), ctx);
            double rate = resolved.get_type() == Variant::FLOAT || resolved.get_type() == Variant::INT
                              ? double(resolved)
                              : -1.;
            Dictionary carry = emitter.get("rate_carry", Dictionary());
            String id = operation->get("stable_id");
            double previous = carry.get(id, 0.), total = previous + rate * (finish - time);
            if (!std::isfinite(rate) || rate < 0 || !std::isfinite(total) || total >= double(INT64_MAX)) {
                Dictionary invalid = emitter.get("invalid_spawn_rates", Dictionary());
                uint32_t signature = resolved.hash();
                if (!invalid.has(id) || int64_t(invalid[id]) != signature) {
                    Dictionary error;
                    error["severity"] = "error";
                    error["message"] = "SpawnRate requires a finite nonnegative scalar; invalid live rate "
                                       "does not spawn particles.";
                    Ref<Resource> source = plan.get("source", Variant());
                    if (source.is_valid())
                        error["emitter"] = source->get("display_name");
                    diagnostics.append(error);
                    invalid[id] = int64_t(signature);
                }
                emitter["invalid_spawn_rates"] = invalid;
                continue;
            }
            int64_t count = int64_t(std::floor(total + 1e-9));
            carry[id] = total - double(count);
            emitter["rate_carry"] = carry;
            if (rate > 0)
                for (int64_t index = 0; index < std::min(count, maximum + 1); ++index)
                    append(std::min(finish, time + (double(index + 1) - previous) / rate), index, count);
        } else if (name == "SpawnPerUnit") {
            Dictionary ctx =
                context.is_valid() ? Dictionary(context.call(emitter, delta, finish)) : Dictionary();
            double dist_cm = double(emitter.get("_step_distance_cm", 0.));
            double tol = std::max(0., double(NBNativeValues::evaluate(input(operation, "MovementTolerance", 0.1), ctx)));
            if (dist_cm <= tol)
                continue;
            double per_unit = std::max(0., double(NBNativeValues::evaluate(input(operation, "SpawnPerUnit", 1.0), ctx)));
            double spacing = std::max(1e-4, double(NBNativeValues::evaluate(input(operation, "SpawnSpacing", 10.0), ctx)));
            int64_t max_frame = std::max<int64_t>(1, int64_t(NBNativeValues::evaluate(input(operation, "MaxFrameSpawnCount", 500), ctx)));
            Dictionary carry = emitter.get("rate_carry", Dictionary());
            String id = operation->get("stable_id");
            double previous = carry.get(id, 0.);
            double total = previous + (dist_cm / spacing) * per_unit;
            if (!std::isfinite(total) || total <= 0.)
                continue;
            int64_t raw_count = int64_t(std::floor(total + 1e-9));
            carry[id] = total - double(raw_count);
            emitter["rate_carry"] = carry;
            int64_t count = std::min<int64_t>(max_frame, raw_count);
            if (count > 0) {
                double span = std::max(0., finish - time);
                for (int64_t index = 0; index < std::min(count, maximum + 1); ++index) {
                    double frac = (double(index) + 0.5) / double(count);
                    append(time + span * frac, index, count);
                }
            }
        } else if (name == "SpawnParticlesFromOtherEmitter") {
            Dictionary ctx =
                context.is_valid() ? Dictionary(context.call(emitter, delta, finish)) : Dictionary();
            const bool enabled = bool(NBNativeValues::evaluate(input(operation, "SpawningEnabled", true), ctx));
            int64_t src_count = sibling_emitter_count(emitter, input(operation, "AttributeReader", Variant()));
            const bool per_particle = bool(input(operation, "CalculateSpawnRatePerParticle", true));
            const int64_t copies = per_particle ? src_count : 1;
            Variant resolved = NBNativeValues::evaluate(input(operation, "SpawnRate", 0.), ctx);
            double rate = (resolved.get_type() == Variant::FLOAT || resolved.get_type() == Variant::INT)
                              ? double(resolved)
                              : 0.;
            if (!std::isfinite(rate) || rate <= 0.)
                continue;
            if (per_particle) {
                Variant cap_v = NBNativeValues::evaluate(input(operation, "SpawnRatePerParticleCap", 10000.), ctx);
                double cap = (cap_v.get_type() == Variant::FLOAT || cap_v.get_type() == Variant::INT)
                                 ? double(cap_v)
                                 : 10000.;
                if (std::isfinite(cap) && cap > 0.)
                    rate = std::min(rate, cap);
            }
            Dictionary carry = emitter.get("rate_carry", Dictionary());
            String id = operation->get("stable_id");
            double previous = carry.get(id, 0.), total = f32(previous + f32(f32(rate) * f32(finish - time)));
            if (!std::isfinite(total) || total <= 0. || total >= double(INT64_MAX))
                continue;
            const int64_t per_source = int64_t(std::floor(total));
            carry[id] = f32(total - double(per_source));
            emitter["rate_carry"] = carry;
            if (!enabled || src_count <= 0 || per_source > INT64_MAX / copies)
                continue;
            const int64_t count = per_source * copies;
            const double step = f32(1. / f32(rate));
            const double start = f32(f32(step * f32(1. - previous)) / copies);
            const double interval = f32(step / copies);
            for (int64_t index = 0; index < std::min(count, maximum + 1); ++index)
                append(std::min(finish, time + start + double(index) * interval), index, count);
        } else if (name == "ReceiveEvent") {
            Dictionary authored = emitter.get("_authored_events", Dictionary());
            if (authored.is_empty())
                continue;
            Dictionary ctx =
                context.is_valid() ? Dictionary(context.call(emitter, delta, finish)) : Dictionary();
            String src_em = String(input(operation, "SourceEmitter", ""));
            String ev_name = String(input(operation, "EventName", "Location"));
            String key = src_em + ":" + ev_name;
            if (!authored.has(key))
                continue;
            Array ev_list = authored[key];
            if (ev_list.is_empty())
                continue;
            int64_t spawn_num = std::max<int64_t>(0, int64_t(NBNativeValues::evaluate(input(operation, "SpawnNumber", 1), ctx)));
            double vel_scale = double(NBNativeValues::evaluate(input(operation, "VelocityInheritScale", 0.5), ctx));
            bool inherit_color = bool(input(operation, "InheritColor", true));
            int64_t total_ev_spawns = ev_list.size() * spawn_num;
            int64_t idx_counter = 0;
            for (int e = 0; e < ev_list.size() && int64_t(pending.size()) <= maximum; ++e) {
                Dictionary ev = ev_list[e];
                Dictionary payload;
                payload["position"] = ev.get("position", Vector3());
                payload["velocity"] = ev.get("velocity", Vector3());
                payload["velocity_scale"] = vel_scale;
                payload["color"] = ev.get("color", Color(1, 1, 1, 1));
                payload["inherit_color"] = inherit_color;
                for (int64_t s = 0; s < spawn_num && int64_t(pending.size()) <= maximum; ++s) {
                    Birth b;
                    b.time = finish;
                    b.order = int64_t(pending.size());
                    b.index = idx_counter++;
                    b.count = total_ev_spawns;
                    b.group = group;
                    b.event_payload = payload;
                    pending.push_back(b);
                }
            }
            authored.erase(key);
        }
    }
    std::stable_sort(pending.begin(), pending.end(), [](const Birth &a, const Birth &b) {
        return Math::is_equal_approx(a.time, b.time) ? a.order < b.order : a.time < b.time;
    });
    Array particles = emitter.get("particles", Array());
    int64_t available = std::max(int64_t(0), maximum - NBNativeParticleView::particle_count(emitter));
    result["capacity_reached"] = int64_t(pending.size()) > available;
    for (int64_t n = 0; n < std::min(int64_t(pending.size()), available); ++n) {
        auto b = pending[n];
        Dictionary row;
        row["time"] = b.time;
        row["order"] = b.order;
        row["group"] = b.group;
        row["execution_index"] = b.index;
        row["execution_count"] = b.count;
        if (!b.event_payload.is_empty())
            row["event_payload"] = b.event_payload;
        births.append(row);
    }
    return result;
}
} // namespace godot
