#include "particle_view.h"
#include "effect_controller.h"
#include "gpu_backend.h"
#include "gpu_particle_reader.h"
#include "effect_revision.h"
#include "player_runtime_state.h"
#include "runtime_control.h"
#include "vm_program.h"
#include "vm_datasets.h"
#include "particle_step.h"
#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <algorithm>
#include <vector>
#include <chrono>
namespace godot {
Transform3D NBNativeEffectController::velocity_start(Node *player) {
    // TickInstanceParameters_GameThread can suppress initial velocity without
    // changing either transform used for interpolated particle positions.
    if (int64_t(player->get("_tick")) == 0) {
        Ref<Resource> effect = player->get("effect");
        if (effect.is_valid()) {
            const Dictionary execution = effect->get("source_execution");
            const Variant initial = execution.get("source_initial_owner_velocity_from_actor", Variant());
            if (initial.get_type() == Variant::BOOL && !bool(initial))
                return player->get("_step_source_end");
        }
    }
    return player->get("_step_source_start");
}

// FNiagaraEmitterInstanceImpl::HandleCompletion / Tick reset the data set,
// including its unprojected rows. InactiveClear (2) is a one-shot state.
// Keep the lifetime spawn counter and layout configuration across the clear.
// ShouldTick skips an empty source that has just become Complete. Its
// last event data stays visible to other emitters until HandleCompletion
// runs after their ticks. A burst may go straight from Active to Complete.
static void handle_event_transition(Object *events, Dictionary emitter, int64_t state) {
    auto *buffers = Object::cast_to<NBNativeVMEvents>(events);
    if (!buffers)
        return;
    const int64_t prior = emitter.get("event_source_state", 3);
    emitter["event_source_state"] = state;
    if ((prior == 0 || prior == 1) && state == 3 && NBNativeParticleView::particle_count(emitter) == 0) {
        Ref<Resource> source = Dictionary(emitter["plan"])["source"];
        buffers->retain_inactive(source->get("display_name"));
    }
}
static void reset_emitter_dataset(Dictionary emitter, int64_t state = 3,
                                  NBNativeEffectRevision::CachedLCWords *lc = nullptr) {
    NBNativeParticleView::clear_particles(emitter);
    emitter.erase("vm_buffer");
    if (emitter.has("gpu_buffer")) {
        Ref<NBNativeGPUBackend> backend = emitter.get("gpu", Variant());
        if (backend.is_valid()) backend->reset_persistent();
        emitter.erase("gpu_buffer");
    }
    emitter["particle_projection_pending"] = false;
    emitter["bounds_post_tick_completed"] = false;
    emitter.erase("gpu_last_looped_age");
    emitter.erase("gpu_last_normalized_loop_age");
    emitter.erase("_reader_spawn_history");
    emitter.erase("_reader_spawn_count");
    emitter.erase("_reader_previous_positions");
    if (state == 2) {
        Dictionary lifecycle = emitter["lifecycle"];
        lifecycle["ExecutionState"] = 1;
        if (lc && lc->valid && lc->has_word[6]) lc->words[6] = 1;
    }
    if (lc) {
        lc->hot_vm_buffer.unref();
        lc->hot_projection_pending = false;
        lc->hot_vm_births_only = false;
        lc->hot_bounds_post_tick = false;
        lc->hot_particle_count = 0;
        lc->hot_particle_count_valid = true;
        lc->hot_pod_spawns.clear();
        lc->hot_spawn_batches.clear();
    }
}

void NBNativeEffectController::_bind_methods() {
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("bake_fluid_mesh", "faces"), &NBNativeEffectController::bake_fluid_mesh);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("stationary_fluid_shapes_match", "previous", "to_player"),
                                &NBNativeEffectController::stationary_fluid_shapes_match);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("collect_curve_parameters", "player", "value", "result"), &NBNativeEffectController::collect_curve_parameters);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("curve_parameters", "player", "plan"), &NBNativeEffectController::curve_parameters);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("refresh_curves", "player", "gpu_program"), &NBNativeEffectController::refresh_curves);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("schedule_spawn", "player", "emitter", "delta", "include_initial"), &NBNativeEffectController::schedule_spawn);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("schedule_source", "player", "emitter", "delta"), &NBNativeEffectController::schedule_source);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("spawn_events", "player", "emitter", "events", "delta"), &NBNativeEffectController::spawn_events);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("bounds_signature", "player"), &NBNativeEffectController::bounds_signature);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("prepare_bounds", "player"), &NBNativeEffectController::prepare_bounds);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("check_bounds", "player"), &NBNativeEffectController::check_bounds);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("advance_bounds", "player", "delta"), &NBNativeEffectController::advance_bounds);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("mark_partial_bounds", "player"), &NBNativeEffectController::mark_partial_bounds);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("sync_primitive_bounds", "player"), &NBNativeEffectController::sync_primitive_bounds);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("release", "player"), &NBNativeEffectController::release);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("bind_world", "player", "executor", "scope"), &NBNativeEffectController::bind_world);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("collision_failure", "player", "errors"), &NBNativeEffectController::collision_failure);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("ribbon_history", "emitter"), &NBNativeEffectController::ribbon_history);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("restart", "player", "compiler", "lifecycle_module", "prepared"),
                                &NBNativeEffectController::restart, DEFVAL(Dictionary()));
    ClassDB::bind_static_method("NBNativeEffectController",
                                D_METHOD("advance", "player", "seconds", "compiler"),
                                &NBNativeEffectController::advance);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("register_player", "player"),
                                &NBNativeEffectController::register_player);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("unregister_player", "player"),
                                &NBNativeEffectController::unregister_player);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("set_skip_render_sync", "player", "skip"),
                                &NBNativeEffectController::set_skip_render_sync);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("set_scoped_sig_locked", "player", "locked"),
                                &NBNativeEffectController::set_scoped_sig_locked);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("invalidate_render_cache", "player"),
                                &NBNativeEffectController::invalidate_render_cache);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("invalidate_authoring_caches", "player"),
                                &NBNativeEffectController::invalidate_authoring_caches);
    ClassDB::bind_static_method("NBNativeEffectController",
                                D_METHOD("process_frame_batch", "player", "delta", "compiler"),
                                &NBNativeEffectController::process_frame_batch);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("set_frame_budget_ms", "ms"),
                                &NBNativeEffectController::set_frame_budget_ms);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("get_frame_budget_ms"),
                                &NBNativeEffectController::get_frame_budget_ms);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("seek", "player", "time"),
                                &NBNativeEffectController::seek);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("step", "player", "delta"),
                                &NBNativeEffectController::step);
    ClassDB::bind_static_method("NBNativeEffectController",
                                D_METHOD("frame", "player", "emitter", "delta", "time"),
                                &NBNativeEffectController::frame);
    ClassDB::bind_static_method("NBNativeEffectController",
                                D_METHOD("run_system", "player", "stage", "delta"),
                                &NBNativeEffectController::run_system);
    ClassDB::bind_static_method("NBNativeEffectController",
                                D_METHOD("run_vm", "player", "emitter", "delta", "time"),
                                &NBNativeEffectController::run_vm);
    ClassDB::bind_static_method("NBNativeEffectController",
                                D_METHOD("run_gpu", "player", "emitter", "delta", "time"),
                                &NBNativeEffectController::run_gpu);
    ClassDB::bind_static_method("NBNativeEffectController",
                                D_METHOD("vm_failure", "player", "emitter", "errors"),
                                &NBNativeEffectController::vm_failure);
    ClassDB::bind_static_method("NBNativeEffectController",
                                D_METHOD("publish_events", "player", "emitter", "events"),
                                &NBNativeEffectController::publish_events);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("handlers", "plan"),
                                &NBNativeEffectController::handlers);
    ClassDB::bind_static_method("NBNativeEffectController", D_METHOD("simulate", "player", "delta"),
                                &NBNativeEffectController::simulate);
}
void NBNativeEffectController::simulate(Node *player, double delta) {
    if (!player)
        return;
    Variant rev_v = player->get("_saved_revision");
    Ref<NBNativeEffectRevision> revision = rev_v.get_type() == Variant::OBJECT ? Ref<NBNativeEffectRevision>(rev_v) : Ref<NBNativeEffectRevision>();
    NBNativeEffectRevision::RevisionScope revision_scope(revision.ptr());
    if (delta > 0 && player->has_meta("_nb_host_step")) {
        const Dictionary profile = player->get_meta("_nb_execution_profile", Dictionary());
        const Array samples = profile.get("host_step_parameters", Array());
        const int64_t tick = player->get_meta("_nb_host_step");
        if (tick >= 0 && tick < samples.size()) {
            Dictionary inputs = player->get("user_parameters");
            inputs.merge(samples[tick], true);
            Dictionary restore = player->get_meta("_nb_host_restore", Dictionary());
            restore["applied"] = samples[tick];
            player->set_meta("_nb_host_step", tick + 1);
        }
    }
    StepCacheScope step_cache(player, delta);
    const bool profile=bool(player->get_meta("angara_fx_profile_renderer",false));
    Dictionary phases;
    auto phase_start=profile ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    auto mark=[&](const char *name) {
        if(!profile) return;
        auto now=std::chrono::steady_clock::now();
        phases[name]=double(phases.get(name,0.))+std::chrono::duration<double,std::micro>(now-phase_start).count();phase_start=now;
    };
    constexpr int64_t ACTIVE = 0, COMPLETE = 3, COMPLETION = 3;
    Dictionary system = player->get("_system_state");
    if (bool(player->get("_lifecycle_failed")) || int64_t(system.get("ExecutionState", ACTIVE)) >= COMPLETE)
        return;
    Object *readers = player->get("_particle_readers");
    if (!readers)
        return;
    readers->call("begin_frame");
    bool first = !bool(player->get("_system_updated"));
    player->set("_system_updated", true);
    int64_t update_mode = player->get("_system_update_on_spawn");
    double lifecycle_delta = double(float(first && update_mode == 1 ? .0001 : delta));
    if (first && update_mode == 0)
        lifecycle_delta = -1.;
    player->set("_lifecycle_delta", lifecycle_delta);
    Object *native_system = player->get("_native_system");
    Array emitters = player->get("_emitters");
    const bool stock_run_system = NBNativeParticleView::stock_player_method(player, "_run_native_system");
    const bool stock_schedule = NBNativeParticleView::stock_player_method(player, "_schedule_spawn");
    const bool stock_run_gpu = NBNativeParticleView::stock_player_method(player, "_run_gpu");
    const bool stock_run_vm = NBNativeParticleView::stock_player_method(player, "_run_native_vm");
    const bool stock_ribbon = NBNativeParticleView::stock_player_method(player, "_update_ribbon_history");
    if (lifecycle_delta >= 0. && native_system) {
        bool sys_ok = stock_run_system
                          ? NBNativeEffectController::run_system(player, "SystemUpdate", delta)
                          : bool(player->call("_run_native_system", "SystemUpdate", delta));
        if (!sys_ok)
            return;
        system = player->get("_system_state");
        if (int64_t(system["ExecutionState"]) >= COMPLETE) {
            for (int n = 0; n < emitters.size(); ++n) {
                Dictionary emitter = emitters[n];
                Array particles = emitter["particles"];
                reset_emitter_dataset(emitter);
            }
            return;
        }
    } else if (lifecycle_delta >= 0.) {
        Dictionary values = Dictionary(player->get("_instance_parameters")).duplicate(),
                   config = player->get("_system_lifecycle");
        values.merge(NBNativeLifecycle::context(system, "System"), true);
        values["Engine.DeltaTime"] = lifecycle_delta;
        String error = NBNativeLifecycle::tick(system, config, lifecycle_delta, values);
        if (!error.is_empty()) {
            player->set("_lifecycle_failed", true);
            Array diagnostics = player->get("diagnostics");
            Dictionary diagnostic;
            diagnostic["severity"] = "error";
            diagnostic["message"] = error;
            diagnostics.append(diagnostic);
            return;
        }
        NBNativeLifecycle::system_response(system, config, player->get("_owner_execution_state"));
        if (int64_t(system["ExecutionState"]) >= COMPLETE) {
            for (int n = 0; n < emitters.size(); ++n) {
                Dictionary emitter = emitters[n];
                NBNativeLifecycle::change(emitter["lifecycle"], COMPLETE, COMPLETION);
                Array particles = emitter["particles"];
                reset_emitter_dataset(emitter);
            }
            return;
        }
    }
    Object *events = player->get("_native_events");
    if (!events)
        return;
    nbreader::snapshot_spawn_counts(emitters);
    events->call("begin_frame");
    readers->set("phase", "particles");
    Array order = player->get("_event_execution_order");
    std::vector<Dictionary> execution;
    for (int n = 0; n < emitters.size(); ++n)
        execution.push_back(emitters[n]);
    auto rank = [&](const Dictionary &emitter) {
        Dictionary plan = emitter["plan"];
        Ref<Resource> source = plan["source"];
        return order.find(source->get("display_name"));
    };
    std::stable_sort(execution.begin(), execution.end(),
                     [&](const Dictionary &a, const Dictionary &b) { return rank(a) < rank(b); });
    double time = player->get("simulation_time");
    Dictionary authored_events;
    bool has_authored_events = false;
    auto &pstate = NBPlayerStateStore::get(player);
    if (pstate.has_authored_events_cached && !bool(player->get("_authoring_preview"))) {
        has_authored_events = pstate.authored_events_cached_value;
    } else {
        for (auto &em : execution) {
            Dictionary stages = Dictionary(em["plan"]).get("stages", Dictionary());
            for (const char *sname : {"EmitterUpdate", "ParticleUpdate"}) {
                Array ops = stages.get(sname, Array());
                for (int k = 0; k < ops.size(); ++k) {
                    Ref<Resource> op = ops[k];
                    if (op.is_valid()) {
                        String mn = op->get("module_name");
                        if (mn == "GenerateLocationEvent" || mn == "GenerateDeathEvent" ||
                            mn == "GenerateCollisionEvent" || mn == "ReceiveEvent") {
                            has_authored_events = true;
                            break;
                        }
                    }
                }
                if (has_authored_events) break;
            }
            if (has_authored_events) break;
        }
        pstate.has_authored_events_cached = true;
        pstate.authored_events_cached_value = has_authored_events;
    }
    if (has_authored_events) {
        if (!pstate.has_authored_events) {
            pstate.authored_events = Dictionary();
            pstate.has_authored_events = true;
        }
        authored_events = pstate.authored_events;
        for (auto &em : execution)
            em["_authored_events"] = authored_events;
    }
    mark("system_setup");
    std::vector<NBEmitterPodStep> pending_pods;
    pending_pods.reserve(execution.size());
    auto flush_pending_pods = [&]() {
        if (pending_pods.empty())
            return;
        auto *pool = pending_pods.size() >= 2 ? WorkerThreadPool::get_singleton() : nullptr;
        const bool parallel = pool && pool->get_caller_task_id() < 0 && pool->get_caller_group_id() < 0;
        if (parallel) {
            auto run_one = [&](uint32_t idx) {
                NBNativeVMParticleStep::run_pod_step(pending_pods[size_t(idx)]);
            };
            const uint32_t bg_count = uint32_t(pending_pods.size() - 1);
            const auto task = pool->add_native_group_task(
                [](void *data, uint32_t i) { (*static_cast<decltype(run_one) *>(data))(i + 1); },
                &run_one, int(bg_count), int(std::min<uint32_t>(bg_count, 8u)), true);
            run_one(0);
            pool->wait_for_group_task_completion(task);
        } else {
            for (auto &ps : pending_pods)
                NBNativeVMParticleStep::run_pod_step(ps);
        }
        for (auto &ps : pending_pods) {
            TypedArray<String> errs;
            if (!NBNativeVMParticleStep::commit_pod_step(ps, errs)) {
                player->call("_native_vm_failure", ps.emitter, errs);
                ps.emitter["bounds_post_tick_completed"] = false;
            } else {
                if (stock_ribbon)
                    NBNativeEffectController::ribbon_history(ps.emitter);
                else
                    player->call("_update_ribbon_history", ps.emitter);
            }
        }
        pending_pods.clear();
        mark("vm_controller");
    };
    for (auto &emitter : execution) {
        emitter["bounds_post_tick_completed"] = false;
        if (bool(emitter.get("gpu_failed", false)) || bool(emitter.get("vm_failed", false)) ||
            bool(emitter.get("curve_parameters_invalid", false)))
            continue;
        if (!order.is_empty())
            handle_event_transition(events, emitter, Dictionary(emitter["lifecycle"])["ExecutionState"]);
        Object *current_native_system = player->get("_native_system");
        if (current_native_system &&
            int64_t(Dictionary(emitter["lifecycle"])["ExecutionState"]) >= 2) {
            reset_emitter_dataset(emitter, int64_t(Dictionary(emitter["lifecycle"])["ExecutionState"]));
            continue;
        }
        Dictionary plan = emitter["plan"];
        if (plan.has("lifecycle")) {
            double previous = emitter.get("source_particle_age", 0.);
            emitter["source_previous_particle_age"] = previous;
            emitter["source_particle_age"] = double(float(previous + double(float(delta))));
            emitter["source_particle_delta"] = double(float(delta));
        }
        Array particles = emitter["particles"];
        int64_t count = particles.size();
        for (int64_t index = 0; index < count && !bool(emitter.get("particle_projection_pending",false)); ++index) {
            Dictionary p = particles[index];
            p["update_execution_index"] = index;
            p["update_execution_count"] = count;
        }
        mark("emitter_setup");
        if (stock_schedule)
            NBNativeEffectController::schedule_spawn(player, emitter, delta, false);
        else
            player->call("_schedule_spawn", emitter, delta);
        mark("spawn_schedule");
        if (int64_t(Dictionary(emitter["lifecycle"])["ExecutionState"]) >= 2) {
            reset_emitter_dataset(emitter, int64_t(Dictionary(emitter["lifecycle"])["ExecutionState"]));
            continue;
        }
        if (emitter.has("gpu")) {
            flush_pending_pods();
            if (stock_run_gpu)
                NBNativeEffectController::run_gpu(player, emitter, delta, time + delta);
            else
                player->call("_run_gpu", emitter, delta, time + delta);
            mark("gpu_controller");
            emitter["bounds_post_tick_completed"] = !bool(emitter.get("gpu_failed", false));
            if (has_authored_events && !bool(emitter.get("gpu_failed", false))) {
                Dictionary stgs = Dictionary(plan).get("stages", Dictionary());
                Array uops = stgs.get("ParticleUpdate", Array());
                Ref<Resource> em_src = plan.get("source", Variant());
                String em_name = em_src.is_valid() ? String(em_src->get("display_name")) : String();
                for (int u = 0; u < uops.size() && !em_name.is_empty(); ++u) {
                    Ref<Resource> uop = uops[u];
                    if (uop.is_null() || !bool(uop->get("enabled")))
                        continue;
                    String mn = uop->get("module_name");
                    if (mn != "GenerateLocationEvent" && mn != "GenerateCollisionEvent" && mn != "GenerateDeathEvent")
                        continue;
                    double send_rate = double(uop->call("get_input", "SendRate", 15.0));
                    if (mn == "GenerateLocationEvent") {
                        double rate = send_rate > 0.0 ? send_rate : 15.0;
                        double acc = double(emitter.get("_gpu_ev_accum", 1.0)) + delta;
                        double interval = 1.0 / rate;
                        if (acc < interval) {
                            emitter["_gpu_ev_accum"] = acc;
                            continue;
                        }
                        emitter["_gpu_ev_accum"] = std::fmod(acc, interval);
                    }
                    String ev_name = String(uop->call("get_input", "EventName",
                                                      mn == "GenerateDeathEvent" ? "Death"
                                                      : mn == "GenerateCollisionEvent" ? "Collision" : "Location"));
                    String key = em_name + ":" + ev_name;
                    Array list;
                    Ref<NBNativeGPUBackend> gpu_ref = emitter.get("gpu", Variant());
                    PackedByteArray rb_bytes;
                    int64_t rb_count = 0;
                    if (gpu_ref.is_valid() && gpu_ref->readback_persistent(rb_bytes, rb_count) && rb_count > 0) {
                        const int64_t stride_floats = rb_bytes.size() / (int64_t(sizeof(float)) * rb_count);
                        const float *fp = reinterpret_cast<const float *>(rb_bytes.ptr());
                        const int64_t cap = std::min<int64_t>(rb_count, 64);
                        for (int64_t gi = 0; gi < cap && stride_floats >= 48; ++gi) {
                            const float *b = fp + gi * stride_floats;
                            const bool alive = b[9 * 4 + 3] > 0.5f;
                            const bool emit_ev = (mn == "GenerateLocationEvent" && alive) ||
                                                 (mn == "GenerateDeathEvent" && !alive) ||
                                                 (mn == "GenerateCollisionEvent" && alive);
                            if (emit_ev) {
                                Dictionary ev;
                                ev["position"] = Vector3(b[0], b[1], b[2]);
                                ev["velocity"] = Vector3(b[4], b[5], b[6]);
                                ev["color"] = Color(b[16], b[17], b[18], b[19]);
                                ev["id"] = int64_t(b[11 * 4 + 3]);
                                list.append(ev);
                            }
                        }
                    }
                    if (!list.is_empty())
                        authored_events[key] = list;
                }
            }
            continue;
        }
        if (emitter.has("native_vm")) {
            if (stock_run_vm) {
                NBEmitterPodStep pod_step;
                if (NBNativeEffectController::try_prepare_vm_pod(player, emitter, delta, time + delta, pod_step)) {
                    pending_pods.push_back(std::move(pod_step));
                    mark("vm_prepare");
                    continue;
                }
                flush_pending_pods();
                NBNativeEffectController::run_vm(player, emitter, delta, time + delta);
            } else {
                flush_pending_pods();
                player->call("_run_native_vm", emitter, delta, time + delta);
            }
            mark("vm_controller");
            emitter["bounds_post_tick_completed"] = !bool(emitter.get("vm_failed", false));
            if (stock_ribbon)
                NBNativeEffectController::ribbon_history(emitter);
            else
                player->call("_update_ribbon_history", emitter);
            continue;
        }
        flush_pending_pods();
        if (!authored_events.is_empty()) {
            Ref<Resource> em_src = plan.get("source", Variant());
            if (em_src.is_valid()) {
                String prefix = String(em_src->get("display_name")) + ":";
                Array akeys = authored_events.keys();
                for (int k = 0; k < akeys.size(); ++k) {
                    String key = akeys[k];
                    if (key.begins_with(prefix))
                        authored_events.erase(key);
                }
            }
        }
        player->call("_update_curated", emitter, delta);
        emitter["bounds_post_tick_completed"] = true;
        if (stock_ribbon)
            NBNativeEffectController::ribbon_history(emitter);
        else
            player->call("_update_ribbon_history", emitter);
    }
    flush_pending_pods();
    mark("emitter_tail");
    finish_simulate_after_pods(player);
    if(profile) player->set_meta("angara_fx_simulation_timings_usec",phases);
}

void NBNativeEffectController::finish_simulate_after_pods(Node *player) {
    constexpr int64_t COMPLETE = 3, COMPLETION = 3;
    Array emitters = player->get("_emitters");
    bool complete = !emitters.is_empty();
    for (int n = 0; n < emitters.size(); ++n) {
        Dictionary emitter = emitters[n];
        // Particle readers run after their producers in Niagara's GPU dispatch groups.
        // Account for the fused grid after the particle dispatches of this step.
        if (emitter.has("pending_grid_dispatches")) {
            Ref<NBNativeGPUBackend> gpu = emitter["gpu"];
            if (gpu.is_valid())
                gpu->reserve_source_dispatches(uint32_t(int64_t(emitter["pending_grid_dispatches"])));
            emitter.erase("pending_grid_dispatches");
        }
        complete = complete && int64_t(Dictionary(emitter["lifecycle"])["ExecutionState"]) >= COMPLETE;
    }
    if (complete)
        NBNativeLifecycle::change(player->get("_system_state"), COMPLETE, COMPLETION, true);
}

void NBNativeEffectController::simulate_collect_pods(Node *player, double delta,
                                                     std::vector<NBEmitterPodStep> &out_pods,
                                                     bool system_already_updated) {
    if (!player)
        return;
    constexpr int64_t ACTIVE = 0, COMPLETE = 3, COMPLETION = 3;
    StepCacheScope step_cache(player, delta);
    Dictionary system = player->get("_system_state");
    if (bool(player->get("_lifecycle_failed")) || int64_t(system.get("ExecutionState", ACTIVE)) >= COMPLETE)
        return;
    Object *readers = player->get("_particle_readers");
    if (!readers)
        return;
    Object *native_system = player->get("_native_system");
    Array emitters = player->get("_emitters");
    if (system_already_updated) {
        seed_step_cache_system(player);
        if (int64_t(system.get("ExecutionState", ACTIVE)) >= COMPLETE) {
            for (int n = 0; n < emitters.size(); ++n)
                reset_emitter_dataset(emitters[n]);
            return;
        }
    } else {
        readers->call("begin_frame");
        bool first = !bool(player->get("_system_updated"));
        player->set("_system_updated", true);
        int64_t update_mode = player->get("_system_update_on_spawn");
        double lifecycle_delta = double(float(first && update_mode == 1 ? .0001 : delta));
        if (first && update_mode == 0)
            lifecycle_delta = -1.;
        player->set("_lifecycle_delta", lifecycle_delta);
        if (lifecycle_delta >= 0. && native_system) {
            if (!NBNativeEffectController::run_system(player, "SystemUpdate", delta))
                return;
            system = player->get("_system_state");
            if (int64_t(system["ExecutionState"]) >= COMPLETE) {
                for (int n = 0; n < emitters.size(); ++n)
                    reset_emitter_dataset(emitters[n]);
                return;
            }
        } else if (lifecycle_delta >= 0.) {
            Dictionary values = Dictionary(player->get("_instance_parameters")).duplicate(),
                       config = player->get("_system_lifecycle");
            values.merge(NBNativeLifecycle::context(system, "System"), true);
            values["Engine.DeltaTime"] = lifecycle_delta;
            String error = NBNativeLifecycle::tick(system, config, lifecycle_delta, values);
            if (!error.is_empty()) {
                player->set("_lifecycle_failed", true);
                Array diagnostics = player->get("diagnostics");
                Dictionary diagnostic;
                diagnostic["severity"] = "error";
                diagnostic["message"] = error;
                diagnostics.append(diagnostic);
                return;
            }
            NBNativeLifecycle::system_response(system, config, player->get("_owner_execution_state"));
            if (int64_t(system["ExecutionState"]) >= COMPLETE) {
                for (int n = 0; n < emitters.size(); ++n) {
                    Dictionary emitter = emitters[n];
                    NBNativeLifecycle::change(emitter["lifecycle"], COMPLETE, COMPLETION);
                    reset_emitter_dataset(emitter);
                }
                return;
            }
        }
    }
    Object *events = player->get("_native_events");
    if (!events)
        return;
    nbreader::snapshot_spawn_counts(emitters);
    if (auto *ev_native = Object::cast_to<NBNativeVMEvents>(events))
        ev_native->begin_frame();
    else
        events->call("begin_frame");
    auto *readers_native = Object::cast_to<NBNativeVMReaders>(readers);
    if (readers_native)
        readers_native->set_phase("particles");
    else
        readers->set("phase", "particles");
    Array order = player->get("_event_execution_order");
    const bool has_event_order = !order.is_empty();
    std::vector<int> exec_order;
    if (has_event_order) {
        exec_order.resize(size_t(emitters.size()));
        for (int n = 0; n < emitters.size(); ++n)
            exec_order[size_t(n)] = n;
        auto rank = [&](int idx) {
            Ref<Resource> source = Dictionary(Dictionary(emitters[idx])["plan"])["source"];
            return order.find(source->get("display_name"));
        };
        std::stable_sort(exec_order.begin(), exec_order.end(),
                         [&](int a, int b) { return rank(a) < rank(b); });
    }
    double time = player->get("simulation_time");
    const bool has_readers = readers_native ? readers_native->has_readers() : false;
    const size_t player_pod_start = out_pods.size();
    auto flush_local_pods = [&]() {
        if (out_pods.size() <= player_pod_start)
            return;
        for (size_t i = player_pod_start; i < out_pods.size(); ++i) {
            NBNativeVMParticleStep::run_pod_step(out_pods[i]);
            TypedArray<String> errs;
            if (!NBNativeVMParticleStep::commit_pod_step(out_pods[i], errs)) {
                player->call("_native_vm_failure", out_pods[i].emitter, errs);
                out_pods[i].emitter["bounds_post_tick_completed"] = false;
            } else {
                NBNativeEffectController::ribbon_history(out_pods[i].emitter);
            }
        }
        out_pods.resize(player_pod_start);
    };
    const bool profile_p1 = bool(player->get_meta("angara_fx_profile_renderer", false));
    double t_setup = 0., t_sched = 0., t_prep = 0., t_fallback = 0.;
    int n_pod = 0, n_skip = 0, n_fb = 0;
    auto p1_now = [&]() { return profile_p1 ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point(); };
    auto p1_dt = [&](const std::chrono::steady_clock::time_point &a, const std::chrono::steady_clock::time_point &b) {
        return profile_p1 ? std::chrono::duration<double, std::micro>(b - a).count() : 0.;
    };
    const Transform3D step_start = velocity_start(player);
    const Transform3D step_end = player->get("_step_source_end");
    const double step_dist_cm = double(step_start.origin.distance_to(step_end.origin)) * 100.0;
    const double lc_delta_cached = double(player->get("_lifecycle_delta"));
    const int64_t sys_exec_cached = int64_t(system.get("ExecutionState", 0));
    const int64_t max_particles_cached = int64_t(player->get("max_particles_per_emitter"));
    auto *native_sys_ptr = Object::cast_to<NBNativeVMSystem>(native_system);
    Ref<NBNativeVMDataset> sys_layout_ref = native_sys_ptr ? native_sys_ptr->get_update_layout() : Ref<NBNativeVMDataset>();
    const std::shared_ptr<NBRawPodColumns> sys_raw_ref = native_sys_ptr ? native_sys_ptr->get_raw_state() : std::shared_ptr<NBRawPodColumns>();
    auto *rev = NBNativeEffectRevision::current_revision;
    auto t0 = p1_now();
    const int em_n = emitters.size();
    for (int ei = 0; ei < em_n; ++ei) {
        const int orig_idx = has_event_order ? exec_order[size_t(ei)] : ei;
        Dictionary emitter = emitters[orig_idx];
        auto ts0 = p1_now();
        NBNativeEffectRevision::CachedLCWords *lc =
            (rev && orig_idx >= 0 && size_t(orig_idx) < rev->cached_emitter_lc_words.size())
                ? &rev->cached_emitter_lc_words[size_t(orig_idx)]
                : nullptr;
        const bool hot_vm_fast = (lc && lc->hot_ready && lc->pod_meta_ready && lc->has_native_vm && !lc->hot_has_gpu);
        if (!hot_vm_fast)
            emitter["bounds_post_tick_completed"] = false;
        if (bool(emitter.get("gpu_failed", false)) || bool(emitter.get("vm_failed", false)) ||
            bool(emitter.get("curve_parameters_invalid", false)))
            continue;
        if (has_event_order)
            handle_event_transition(events, emitter,
                (lc && lc->valid && lc->has_word[6]) ? int64_t(int32_t(lc->words[6]))
                    : int64_t(Dictionary(emitter["lifecycle"])["ExecutionState"]));
        if (native_system) {
            const int64_t exec_st =
                (lc && lc->valid && lc->has_word[6]) ? int64_t(int32_t(lc->words[6]))
                                                     : int64_t(Dictionary(emitter["lifecycle"])["ExecutionState"]);
            if (exec_st >= 2) {
                reset_emitter_dataset(emitter, exec_st, lc);
                continue;
            }
        }
        bool has_lifecycle = false;
        if (hot_vm_fast) {
            has_lifecycle = lc->has_lifecycle;
            if (has_lifecycle)
                lc->hot_source_particle_age = double(float(lc->hot_source_particle_age + double(float(delta))));
        } else {
            Dictionary plan = emitter["plan"];
            has_lifecycle = plan.has("lifecycle");
            if (has_lifecycle) {
                double previous = emitter.get("source_particle_age", 0.);
                const double next_age = double(float(previous + double(float(delta))));
                emitter["source_previous_particle_age"] = previous;
                emitter["source_particle_age"] = next_age;
                emitter["source_particle_delta"] = double(float(delta));
                if (lc)
                    lc->hot_source_particle_age = next_age;
            }
            if (lc && !lc->hot_ready) {
                lc->hot_has_gpu = emitter.has("gpu");
                lc->has_native_vm = emitter.has("native_vm");
                lc->hot_has_instance_seed = emitter.has("source_instance_seed");
                if (lc->hot_has_instance_seed)
                    lc->hot_instance_seed = int64_t(emitter["source_instance_seed"]);
                lc->hot_projection_pending = bool(emitter.get("particle_projection_pending", false));
                lc->hot_vm_births_only = bool(emitter.get("vm_births_only", false));
                lc->hot_profile_vm_step = bool(emitter.get("_profile_vm_step", false));
                lc->hot_vm_buffer = emitter.get("vm_buffer", Variant());
                lc->hot_rng = emitter.get("rng", Variant());
                lc->hot_emitted = int64_t(emitter.get("emitted", 0));
                lc->hot_emitted_valid = true;
                lc->hot_spawn_batches = emitter.get("vm_spawn_batches", Array());
                bool any_ribbon = false;
                Array rlist = emitter.get("renderers", Array());
                for (int ri = 0; ri < rlist.size(); ++ri) {
                    Ref<Resource> rsrc = Dictionary(rlist[ri]).get("source", Variant());
                    if (rsrc.is_valid() && String(rsrc->get("renderer_type")) == "RibbonRenderer") {
                        any_ribbon = true;
                        break;
                    }
                }
                lc->hot_has_ribbon = any_ribbon;
                lc->hot_ready = true;
            }
        }
        int64_t count = 0;
        if (!hot_vm_fast || !lc->hot_projection_pending) {
            Array particles = emitter["particles"];
            count = particles.size();
            for (int64_t index = 0; index < count && !bool(emitter.get("particle_projection_pending", false)); ++index) {
                Dictionary p = particles[index];
                p["update_execution_index"] = index;
                p["update_execution_count"] = count;
            }
        }
        auto ts1 = p1_now();
        t_setup += p1_dt(ts0, ts1);
        if (has_lifecycle) {
            NBNativeEffectController::schedule_source_stock(
                player, emitter, delta, step_dist_cm, lc_delta_cached, native_sys_ptr,
                sys_layout_ref.ptr(), sys_raw_ref.get(), sys_exec_cached, max_particles_cached, orig_idx);
        } else {
            NBNativeEffectController::schedule_spawn(player, emitter, delta, false);
        }
        auto ts2 = p1_now();
        t_sched += p1_dt(ts1, ts2);
        {
            const int64_t exec_st =
                (lc && lc->valid && lc->has_word[6]) ? int64_t(int32_t(lc->words[6]))
                                                     : int64_t(Dictionary(emitter["lifecycle"])["ExecutionState"]);
            if (exec_st >= 2) {
                reset_emitter_dataset(emitter, exec_st, lc);
                continue;
            }
            if (exec_st == 1 && has_event_order && count == 0 &&
                NBNativeParticleView::particle_count(emitter) == 0) {
                if (auto *buffers = Object::cast_to<NBNativeVMEvents>(events)) {
                    Ref<Resource> source = Dictionary(emitter["plan"])["source"];
                    buffers->retain_inactive(source->get("display_name"));
                }
            }
        }
        if (hot_vm_fast) {
            Ref<NBNativeParticleBuffer> vbuf = lc->hot_vm_buffer;
            const int64_t existing_n = vbuf.is_valid() ? vbuf->get_count() : 0;
            NBEmitterPodStep pod_step;
            auto tp0 = p1_now();
            if (NBNativeEffectController::try_prepare_vm_pod(player, emitter, delta, time + delta, pod_step, orig_idx)) {
                out_pods.push_back(std::move(pod_step));
                t_prep += p1_dt(tp0, p1_now());
                ++n_pod;
                continue;
            }
            if (existing_n == 0 && lc->hot_pod_spawns.empty() && lc->hot_spawn_batches.is_empty() && !has_readers &&
                count == 0 && Array(emitter.get("particles", Array())).is_empty()) {
                lc->hot_particle_count = 0;
                lc->hot_particle_count_valid = true;
                ++n_skip;
                continue;
            }
            // Fallback path: materialize hot_pod_spawns back into emitter["vm_spawn_batches"] if needed.
            if (!lc->hot_pod_spawns.empty()) {
                for (const auto &hs : lc->hot_pod_spawns) {
                    Dictionary b;
                    b["total"] = hs.total;
                    b["interval"] = hs.interval;
                    b["start_dt"] = hs.start_dt;
                    b["group"] = hs.group;
                    b["fast_count"] = int64_t(hs.fc);
                    lc->hot_spawn_batches.append(b);
                }
                lc->hot_pod_spawns.clear();
                emitter["emitted"] = lc->hot_emitted;
            }
            auto tf0 = p1_now();
            t_prep += p1_dt(tp0, tf0);
            if (has_readers || has_event_order)
                flush_local_pods();
            NBNativeEffectController::run_vm(player, emitter, delta, time + delta);
            emitter["bounds_post_tick_completed"] = !bool(emitter.get("vm_failed", false));
            NBNativeEffectController::ribbon_history(emitter);
            t_fallback += p1_dt(tf0, p1_now());
            ++n_fb;
            continue;
        }
        if (emitter.has("gpu")) {
            if (has_readers || has_event_order)
                flush_local_pods();
            NBNativeEffectController::run_gpu(player, emitter, delta, time + delta);
            emitter["bounds_post_tick_completed"] = !bool(emitter.get("gpu_failed", false));
            if (!bool(emitter.get("gpu_failed", false))) {
                Dictionary plan = emitter["plan"];
                Dictionary stgs = plan.get("stages", Dictionary());
                Array uops = stgs.get("ParticleUpdate", Array());
                Ref<Resource> em_src = plan.get("source", Variant());
                String em_name = em_src.is_valid() ? String(em_src->get("display_name")) : String();
                auto &pstate = NBPlayerStateStore::get(player);
                for (int u = 0; u < uops.size() && !em_name.is_empty(); ++u) {
                    Ref<Resource> uop = uops[u];
                    if (uop.is_null() || !bool(uop->get("enabled")))
                        continue;
                    String mn = uop->get("module_name");
                    if (mn != "GenerateLocationEvent" && mn != "GenerateCollisionEvent" && mn != "GenerateDeathEvent")
                        continue;
                    if (!pstate.has_authored_events) {
                        pstate.authored_events = Dictionary();
                        pstate.has_authored_events = true;
                    }
                    Dictionary authored = pstate.authored_events;
                    for (int ei = 0; ei < emitters.size(); ++ei) {
                        Dictionary em_item = emitters[ei];
                        em_item["_authored_events"] = authored;
                    }
                    double send_rate = double(uop->call("get_input", "SendRate", 15.0));
                    if (mn == "GenerateLocationEvent") {
                        double rate = send_rate > 0.0 ? send_rate : 15.0;
                        double acc = double(emitter.get("_gpu_ev_accum", 1.0)) + delta;
                        double interval = 1.0 / rate;
                        if (acc < interval) {
                            emitter["_gpu_ev_accum"] = acc;
                            continue;
                        }
                        emitter["_gpu_ev_accum"] = std::fmod(acc, interval);
                    }
                    String ev_name = String(uop->call("get_input", "EventName",
                                                      mn == "GenerateDeathEvent" ? "Death"
                                                      : mn == "GenerateCollisionEvent" ? "Collision" : "Location"));
                    String key = em_name + ":" + ev_name;
                    Array list;
                    Ref<NBNativeGPUBackend> gpu_ref = emitter.get("gpu", Variant());
                    PackedByteArray rb_bytes;
                    int64_t rb_count = 0;
                    if (gpu_ref.is_valid() && gpu_ref->readback_persistent(rb_bytes, rb_count) && rb_count > 0) {
                        const int64_t stride_floats = rb_bytes.size() / (int64_t(sizeof(float)) * rb_count);
                        const float *fp = reinterpret_cast<const float *>(rb_bytes.ptr());
                        const int64_t cap = std::min<int64_t>(rb_count, 64);
                        for (int64_t gi = 0; gi < cap && stride_floats >= 48; ++gi) {
                            const float *b = fp + gi * stride_floats;
                            const bool alive = b[9 * 4 + 3] > 0.5f;
                            const bool emit_ev = (mn == "GenerateLocationEvent" && alive) ||
                                                 (mn == "GenerateDeathEvent" && !alive) ||
                                                 (mn == "GenerateCollisionEvent" && alive);
                            if (emit_ev) {
                                Dictionary ev;
                                ev["position"] = Vector3(b[0], b[1], b[2]);
                                ev["velocity"] = Vector3(b[4], b[5], b[6]);
                                ev["color"] = Color(b[16], b[17], b[18], b[19]);
                                ev["id"] = int64_t(b[11 * 4 + 3]);
                                list.append(ev);
                            }
                        }
                    }
                    if (!list.is_empty())
                        authored[key] = list;
                }
            }
            continue;
        }
        if (emitter.has("native_vm")) {
            Ref<NBNativeParticleBuffer> vbuf = emitter.get("vm_buffer", Variant());
            const int64_t existing_n = vbuf.is_valid() ? vbuf->get_count() : 0;
            Array batches = emitter.get("vm_spawn_batches", Array());
            NBEmitterPodStep pod_step;
            auto tp0 = p1_now();
            if (NBNativeEffectController::try_prepare_vm_pod(player, emitter, delta, time + delta, pod_step, orig_idx)) {
                out_pods.push_back(std::move(pod_step));
                t_prep += p1_dt(tp0, p1_now());
                ++n_pod;
                continue;
            }
            if (existing_n == 0 && batches.is_empty() && !has_readers && count == 0) {
                emitter["bounds_post_tick_completed"] = true;
                if (lc) {
                    lc->hot_particle_count = 0;
                    lc->hot_particle_count_valid = true;
                }
                ++n_skip;
                continue;
            }
            auto tf0 = p1_now();
            t_prep += p1_dt(tp0, tf0);
            if (has_readers || has_event_order)
                flush_local_pods();
            NBNativeEffectController::run_vm(player, emitter, delta, time + delta);
            emitter["bounds_post_tick_completed"] = !bool(emitter.get("vm_failed", false));
            NBNativeEffectController::ribbon_history(emitter);
            t_fallback += p1_dt(tf0, p1_now());
            ++n_fb;
            continue;
        }
        if (has_readers || has_event_order)
            flush_local_pods();
        player->call("_update_curated", emitter, delta);
        emitter["bounds_post_tick_completed"] = true;
        NBNativeEffectController::ribbon_history(emitter);
    }
    if (profile_p1) {
        Dictionary d;
        d["setup"] = t_setup;
        d["schedule"] = t_sched;
        d["prepare"] = t_prep;
        d["fallback"] = t_fallback;
        d["total_loop"] = p1_dt(t0, p1_now());
        d["n_pod"] = n_pod;
        d["n_skip"] = n_skip;
        d["n_fb"] = n_fb;
        player->set_meta("angara_fx_p1_timings_usec", d);
    }
}
} // namespace godot
