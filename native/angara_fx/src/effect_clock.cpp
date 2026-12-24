#include "effect_controller.h"
#include "effect_revision.h"
#include "player_runtime_state.h"
#include "collision_world.h"
#include "particle_view.h"
#include "vm_datasets.h"
#include "particle_step.h"
#include "renderer_geometry.h"
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/core/object.hpp>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <vector>
namespace godot {
namespace {
// Water solvers (3D FLIP, 2D FLIP, shallow water) may run up to this many fixed ticks per real frame.
constexpr int64_t kFluidRealtimeSubsteps = 16;
int64_t fluid_realtime_cap(Object *player) {
    Variant flip = player->get("_flip3d_solvers");
    if (flip.get_type() == Variant::ARRAY && !Array(flip).is_empty())
        return kFluidRealtimeSubsteps;
    Variant grids = player->get("_grid2d_fluid_solvers");
    if (grids.get_type() == Variant::ARRAY) {
        Array list = grids;
        for (int64_t n = 0; n < list.size(); ++n) {
            Variant entry = list[n];
            if (entry.get_type() != Variant::DICTIONARY)
                continue;
            Variant cfg = Dictionary(entry).get("cfg", Dictionary());
            if (cfg.get_type() != Variant::DICTIONARY)
                continue;
            String mode = Dictionary(cfg).get("mode", "gas");
            if (mode == "flip" || mode == "shallow_water")
                return kFluidRealtimeSubsteps;
        }
    }
    return 0;
}
// One real-time accumulator per player. Whole ticks beyond the per-frame budget are dropped and
// counted in _dropped_substeps; the fractional remainder is kept and nothing is queued.
int64_t take_accumulator_steps(Object *player, double seconds, double step_delta) {
    double accumulator = double(player->get("_accumulator")) + seconds;
    player->set("_accumulator", accumulator);
    double pending = std::floor((accumulator + 1e-8) / step_delta);
    int64_t fluid_cap = fluid_realtime_cap(player);
    int64_t cap = (seconds <= 0.25) ? (fluid_cap > 0 ? fluid_cap : ((seconds > 0.032) ? 1 : 2)) : 3600;
    if (pending <= double(cap))
        return int64_t(pending);
    if (seconds <= 0.25) {
        player->set("_dropped_substeps", int64_t(player->get("_dropped_substeps")) + (int64_t(pending) - cap));
        double fraction = std::max(0.0, accumulator - pending * step_delta);
        player->set("_accumulator", double(cap) * step_delta + fraction);
    }
    return cap;
}
} // namespace
void NBNativeEffectController::advance(Node3D *player, double seconds, const Ref<Script> &compiler) {
    if (!player || seconds <= 0. || !std::isfinite(seconds))
        return;
    const bool profile=bool(player->get_meta("angara_fx_profile_renderer",false));
    Dictionary phases;
    auto phase_start=profile ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    auto mark=[&](const char *name) {
        if(!profile) return;
        auto now=std::chrono::steady_clock::now();
        phases[name]=double(phases.get(name,0.))+std::chrono::duration<double,std::micro>(now-phase_start).count();
        phase_start=now;
    };
    Ref<NBNativeEffectRevision> revision = player->get("_saved_revision");
    NBNativeEffectRevision::RevisionScope revision_scope(revision.ptr());
    const bool stock_refresh_ops = NBNativeParticleView::stock_player_method(player, "_refresh_runtime_operations");
    bool needs_runtime_ops = !stock_refresh_ops;
    if (stock_refresh_ops) {
        Array emitters = player->get("_emitters");
        for (int n = 0; n < emitters.size(); ++n) {
            Dictionary emitter = emitters[n];
            Dictionary em_plan = emitter.get("plan", Dictionary());
            if ((!emitter.has("native_vm") && !emitter.has("gpu")) ||
                bool(em_plan.get("vm_authored_spawn", false)) ||
                bool(em_plan.get("vm_authored_update", false))) {
                needs_runtime_ops = true;
                break;
            }
        }
    }
    if (needs_runtime_ops)
        player->call("_refresh_runtime_operations");
    if (revision.is_null() || !NBNativeParticleView::stock_player_method(player, "_check_native_bounds_inputs"))
        player->call("_check_native_bounds_inputs");
    player->set("_instance_parameters", NBNativeEffectRevision::parameters(player, compiler));
    if (NBNativeParticleView::stock_player_method(player, "_refresh_curve_parameters") && compiler.is_valid())
        refresh_curves(player, compiler->get("GPUProgram"));
    else
        player->call("_refresh_curve_parameters");
    bool variable = player->get("_source_variable_tick");
    double step_delta = variable ? double(float(seconds)) : double(player->get("_run_step"));
    const double acc_before = double(player->get("_accumulator"));
    Object *clock = player->get("_source_clock");
    int64_t steps;
    if (clock)
        steps = clock->call("take_steps", seconds, fluid_realtime_cap(player));
    else if (variable)
        steps = 1;
    else {
        steps = take_accumulator_steps(player, seconds, step_delta);
    }
    mark("preparation");
    Transform3D target = player->is_inside_tree() ? player->get_global_transform() : player->get_transform(),
                source = player->get("_source_transform");
    const bool stock_step = NBNativeParticleView::stock_player_method(player, "_step");
    const bool stock_bounds = NBNativeParticleView::stock_player_method(player, "_advance_native_bounds");
    const bool manual = !bool(player->get("autoplay")) || !bool(player->get("playing"));
    for (int64_t index = 0; index < steps; ++index) {
        player->set("_step_source_start", source.interpolate_with(target, double(index) / double(steps)));
        player->set("_step_source_end", source.interpolate_with(target, double(index + 1) / double(steps)));
        if (!bool(player->get("_simulation_started"))) {
            Array emitters = player->get("_emitters");
            for (int n = 0; n < emitters.size(); ++n) {
                Dictionary emitter = emitters[n];
                player->call("_schedule_spawn", emitter, 0., true);
                if (emitter.has("gpu"))
                    player->call("_run_gpu", emitter, 0., 0.);
            }
            player->set("_simulation_started", true);
        }
        // A scrub or explicit advance can run several simulation steps in
        // one SceneTree frame. Supply the end of each step to the VM and
        // restore the previous scope for nested advances.
        double saved_time = -1.0;
        if (manual) {
            auto &state = NBPlayerStateStore::get(player);
            saved_time = state.manual_step_time;
            state.manual_step_time = double(player->get("simulation_time")) + step_delta;
        }
        mark("clock_before_step");
        if (stock_step)
            step(player, step_delta);
        else
            player->call("_step", step_delta);
        if (manual)
            NBPlayerStateStore::get(player).manual_step_time = saved_time;
        mark("simulation");
        if (stock_bounds)
            advance_bounds(player, seconds);
        else
            player->call("_advance_native_bounds", seconds);
        mark("bounds");
        int64_t tick = int64_t(player->get("_tick")) + 1;
        player->set("_tick", tick);
        Object *current_clock = player->get("_source_clock");
        if (current_clock) {
            current_clock->call("finish_step");
            player->set("simulation_time", current_clock->get("simulation_age"));
        } else if (bool(player->get("_source_variable_tick")))
            player->set("simulation_time",
                        double(float(double(player->get("simulation_time")) + step_delta)));
        else {
            player->set("simulation_time", double(tick) * step_delta);
            player->set("_accumulator", double(player->get("_accumulator")) - step_delta);
        }
    }
    if (steps > 0)
        player->set("_source_transform", target);
    mark("clock_after_step");
    // Invalidate cached material time and resolve the newly presented frame's world time
    // before renderer/composite sync (preserving _nb_material_time_override, pause, seek).
    double presented_time = double(player->get("simulation_time"));
    {
        Object *cur_clock = player->get("_source_clock");
        if (cur_clock)
            presented_time = std::max(presented_time, double(cur_clock->get("engine_age")));
        if (player->has_meta("_nb_material_time_override")) {
            Variant mt_ov = player->get_meta("_nb_material_time_override");
            if (mt_ov.get_type() == Variant::FLOAT || mt_ov.get_type() == Variant::INT)
                presented_time = double(mt_ov);
        }
        auto &pst_time = NBPlayerStateStore::get(player);
        pst_time.has_resolved_material_time = false;
        pst_time.resolved_material_time = presented_time;
        pst_time.has_resolved_material_time = true;
    }
    const auto *pstate_adv = NBPlayerStateStore::find(player);
    if (!pstate_adv || !pstate_adv->skip_render_sync) {
        player->call("_sync_renderers");
    } else if (revision.is_null() || revision->last_synced_material_time != presented_time) {
        // Even when early/render sync is skipped (e.g. stationary camera batching),
        // push the updated presented world time to existing composite & renderer materials
        // so WPO and fragment shaders evaluate at the exact presented frame time.
        Array ems = player->get("_emitters");
        for (int ei = 0; ei < ems.size(); ++ei) {
            Dictionary em = ems[ei];
            Array rds = em.get("renderers", Array());
            for (int ri = 0; ri < rds.size(); ++ri) {
                Dictionary rd = rds[ri];
                Array mats = rd.get("materials", Array());
                for (int mi = 0; mi < mats.size(); ++mi) {
                    Ref<ShaderMaterial> sm = mats[mi];
                    if (sm.is_valid() && sm->get_shader_parameter("simulation_time").get_type() != Variant::NIL)
                        sm->set_shader_parameter("simulation_time", presented_time);
                }
            }
        }
        if (revision.is_valid())
            revision->last_synced_material_time = presented_time;
    }
    mark("renderers");
    // Record clock & first spawn / submit / visible tick handoff telemetry for start-frame parity diagnostics.
    {
        const bool render_submitted = (!pstate_adv || !pstate_adv->skip_render_sync);
        int64_t live_particles = 0;
        int64_t visible_submitted_particles = 0;
        TypedArray<Dictionary> emitter_snapshots;
        Array ems_count = player->get("_emitters");
        for (int ei = 0; ei < ems_count.size(); ++ei) {
            if (ems_count[ei].get_type() == Variant::DICTIONARY) {
                Dictionary emd = ems_count[ei];
                const int64_t em_cnt = NBNativeParticleView::particle_count(emd);
                live_particles += em_cnt;
                Dictionary plan = emd.get("plan", Dictionary());
                Ref<Resource> esrc = plan.get("source", Variant());
                const bool enabled = esrc.is_null() || bool(esrc->get("enabled"));
                if (render_submitted && em_cnt > 0) {
                    Array rds = emd.get("renderers", Array());
                    if (enabled && !rds.is_empty())
                        visible_submitted_particles += em_cnt;
                }
                Dictionary snap;
                snap["emitter"] = esrc.is_valid() ? esrc->get("display_name") : Variant("");
                snap["count"] = em_cnt;
                if (em_cnt > 0) {
                    int64_t min_id = INT64_MAX, max_id = INT64_MIN;
                    double min_age = 1e30, max_age = -1e30;
                    bool has_id = false, has_age = false;
                    Ref<NBNativeParticleView> pv = NBNativeParticleView::for_emitter(emd);
                    if (pv.is_valid() && pv->get_errors().is_empty() && pv->get_count() > 0) {
                        const int64_t id_h = pv->field_handle("id");
                        const int64_t age_h = pv->field_handle("age");
                        const int64_t n = pv->get_count();
                        for (int64_t pi = 0; pi < n; ++pi) {
                            if (id_h >= 0) {
                                int64_t pid = int64_t(pv->read(id_h, pi));
                                min_id = std::min(min_id, pid);
                                max_id = std::max(max_id, pid);
                                has_id = true;
                            }
                            if (age_h >= 0) {
                                double pa = double(pv->read(age_h, pi));
                                min_age = std::min(min_age, pa);
                                max_age = std::max(max_age, pa);
                                has_age = true;
                            }
                        }
                    } else if (emd.has("particles") && emd["particles"].get_type() == Variant::ARRAY) {
                        Array pts = emd["particles"];
                        for (int64_t pi = 0; pi < pts.size(); ++pi) {
                            if (pts[pi].get_type() != Variant::DICTIONARY)
                                continue;
                            Dictionary pt = pts[pi];
                            if (pt.has("id")) {
                                int64_t pid = int64_t(pt["id"]);
                                min_id = std::min(min_id, pid);
                                max_id = std::max(max_id, pid);
                                has_id = true;
                            }
                            if (pt.has("age") || pt.has("normalized_age")) {
                                double pa = double(pt.get("age", pt.get("normalized_age", 0.0)));
                                min_age = std::min(min_age, pa);
                                max_age = std::max(max_age, pa);
                                has_age = true;
                            }
                        }
                    }
                    if (has_id) {
                        snap["min_id"] = min_id;
                        snap["max_id"] = max_id;
                    }
                    if (has_age) {
                        snap["min_age"] = min_age;
                        snap["max_age"] = max_age;
                    }
                }
                emitter_snapshots.append(snap);
            }
        }
        Dictionary ctrace = player->has_meta("_nb_clock_trace") ? Dictionary(player->get_meta("_nb_clock_trace")) : Dictionary();
        const int64_t cur_tick = int64_t(player->get("_tick"));
        const double cur_sim = double(player->get("simulation_time"));
        ctrace["last_delta"] = seconds;
        ctrace["step_delta"] = step_delta;
        ctrace["accumulator_before"] = acc_before;
        ctrace["accumulator_after"] = double(player->get("_accumulator"));
        ctrace["steps_executed"] = steps;
        ctrace["tick"] = cur_tick;
        ctrace["simulation_time"] = cur_sim;
        ctrace["presented_time"] = presented_time;
        ctrace["live_particles"] = live_particles;
        ctrace["render_submitted"] = render_submitted;
        ctrace["visible_submitted_particles"] = visible_submitted_particles;
        ctrace["emitter_snapshots"] = emitter_snapshots;
        if (live_particles > 0 && !ctrace.has("first_live_tick")) {
            ctrace["first_live_tick"] = cur_tick;
            ctrace["first_live_sim_time"] = cur_sim;
            ctrace["first_live_presented_time"] = presented_time;
        }
        if (live_particles > 0 && !ctrace.has("first_spawn_tick")) {
            ctrace["first_spawn_tick"] = cur_tick;
            ctrace["first_spawn_sim_time"] = cur_sim;
            ctrace["first_spawn_presented_time"] = presented_time;
        }
        if (render_submitted && live_particles > 0 && !ctrace.has("first_submit_tick")) {
            ctrace["first_submit_tick"] = cur_tick;
            ctrace["first_submit_sim_time"] = cur_sim;
            ctrace["first_submit_presented_time"] = presented_time;
        }
        if (render_submitted && visible_submitted_particles > 0 && !ctrace.has("first_visible_tick")) {
            ctrace["first_visible_tick"] = cur_tick;
            ctrace["first_visible_sim_time"] = cur_sim;
            ctrace["first_visible_presented_time"] = presented_time;
        }
        player->set_meta("_nb_clock_trace", ctrace);
    }
    if(profile) player->set_meta("angara_fx_advance_timings_usec",phases);
}
void NBNativeEffectController::seek(Node *player, double time) {
    if (!player || !std::isfinite(time))
        return;
    player->call("restart");
    double limit = std::min(60., double(player->get("_run_step")) * 3600.),
           target = std::clamp(time, 0., limit);
    if (time > limit) {
        Array diagnostics = player->get("diagnostics");
        Dictionary d;
        d["severity"] = "warning";
        d["message"] = "Synchronous seek is limited to 3600 steps / 60 seconds.";
        diagnostics.append(d);
    }
    Object *clock = player->get("_source_clock");
    if (clock || bool(player->get("_source_variable_tick"))) {
        double frame_delta = std::max(double(player->get("fixed_step")), .001);
        int64_t frames = std::min(int64_t(std::floor(target / frame_delta + 1e-8)), int64_t(3600));
        for (int64_t index = 0; index < frames; ++index)
            player->call("advance", frame_delta);
        double remainder = target - double(frames) * frame_delta;
        if (remainder > 1e-8)
            player->call("advance", remainder);
    } else
        player->call("advance", target);
}
void NBNativeEffectController::step(Node3D *player, double delta) {
    player->set("_context_epoch", int64_t(player->get("_context_epoch")) + 1);
    player->set("_context_batch_active", true);
    bool collision = player->get("_uses_collision");
    Ref<NBNativeCollisionWorld> world = player->get("_collision_world");
    if (collision && world.is_null()) {
        player->call("_collision_failure", Array::make("Native collision world is unavailable."));
        player->set("_context_batch_active", false);
        return;
    }
    if (collision && world.is_valid() && world->get_world() != player->get_world_3d()) {
        Array errors = world->configure(player->get_world_3d(), player->get("collision_settings"));
        if (!errors.is_empty()) {
            player->call("_collision_failure", errors);
            player->set("_context_batch_active", false);
            return;
        }
    }
    if (collision && world.is_valid() && !bool(world->get_statistics().get("frame_open", false))) {
        Array errors = world->begin_frame();
        if (!errors.is_empty()) {
            player->call("_collision_failure", errors);
            player->set("_context_batch_active", false);
            return;
        }
    }
    if (collision) {
        Array ems = player->get("_emitters");
        for (int ei = 0; ei < ems.size(); ++ei) {
            Dictionary em = ems[ei];
            if (em.has("collision_events") && em["collision_events"].get_type() == Variant::ARRAY)
                Array(em["collision_events"]).clear();
        }
    }
    if (NBNativeParticleView::stock_player_method(player, "_simulate_step"))
        simulate(player, delta);
    else
        player->call("_simulate_step", delta);
    if (bool(player->get("_uses_collision"))) {
        Ref<NBNativeCollisionWorld> current = player->get("_collision_world");
        if (current.is_valid()) {
            Array errors = current->end_frame();
            if (!errors.is_empty())
                player->call("_collision_failure", errors);
        }
    }
    player->set("_context_batch_active", false);
}

namespace {
std::vector<uint64_t> g_registered_players;
bool g_in_frame_batch = false;
double g_frame_budget_ms = 0.0;
double g_last_batch_ms = 0.0;
double g_budget_pressure = 0.0;
} // namespace

void NBNativeEffectController::set_frame_budget_ms(double budget_ms) {
    g_frame_budget_ms = (std::isfinite(budget_ms) && budget_ms > 0.0) ? budget_ms : 0.0;
    if (g_frame_budget_ms <= 0.0) {
        g_budget_pressure = 0.0;
        g_last_batch_ms = 0.0;
    }
}

double NBNativeEffectController::get_frame_budget_ms() {
    return g_frame_budget_ms;
}

void NBNativeEffectController::register_player(Node3D *player) {
    if (!player)
        return;
    const uint64_t id = player->get_instance_id();
    if (std::find(g_registered_players.begin(), g_registered_players.end(), id) == g_registered_players.end())
        g_registered_players.push_back(id);
}

void NBNativeEffectController::unregister_player(Node3D *player) {
    if (!player)
        return;
    const uint64_t id = player->get_instance_id();
    g_registered_players.erase(std::remove(g_registered_players.begin(), g_registered_players.end(), id),
                               g_registered_players.end());
}

void NBNativeEffectController::set_skip_render_sync(Node *player, bool skip) {
    if (!player)
        return;
    NBPlayerStateStore::get(player).skip_render_sync = skip;
}

void NBNativeEffectController::set_scoped_sig_locked(Node *player, bool locked) {
    if (!player)
        return;
    NBPlayerStateStore::get(player).scoped_sig_locked = locked;
}

void NBNativeEffectController::invalidate_render_cache(Node *player) {
    if (!player)
        return;
    auto &st = NBPlayerStateStore::get(player);
    st.render_input_revision += 1;
    st.scoped_sig_locked = false;
    st.force_sync = true;
}

void NBNativeEffectController::invalidate_authoring_caches(Node *player) {
    if (!player)
        return;
    auto &st = NBPlayerStateStore::get(player);
    st.has_authored_events_cached = false;
    st.scoped_sig_locked = false;
}

bool NBNativeEffectController::process_frame_batch(Node3D *trigger_player, double delta, const Ref<Script> &compiler) {
    if (!trigger_player || g_in_frame_batch)
        return false;
    Engine *eng = Engine::get_singleton();
    if (!eng)
        return false;
    const uint64_t cur_frame = eng->get_process_frames();
    const auto *trigger_state = NBPlayerStateStore::find(trigger_player);
    if (trigger_state && trigger_state->has_batched_frame && trigger_state->batched_frame == cur_frame)
        return true;
    const bool single_vm_eligible = trigger_state && trigger_state->single_vm_batch_eligible;
    if (g_registered_players.empty() || (g_registered_players.size() == 1 && !single_vm_eligible))
        return false;

    // Prune dead instances and collect all live stock candidates.
    std::vector<Node3D *> candidates;
    candidates.reserve(g_registered_players.size());
    size_t write_idx = 0;
    bool trigger_included = false;
    for (size_t i = 0; i < g_registered_players.size(); ++i) {
        Object *obj = ObjectDB::get_instance(g_registered_players[i]);
        auto *node = Object::cast_to<Node3D>(obj);
        if (!node)
            continue;
        g_registered_players[write_idx++] = g_registered_players[i];
        if (!node->is_inside_tree() || !node->is_processing() || !node->can_process())
            continue;
        if (auto *nst = NBPlayerStateStore::find(node)) {
            if (nst->has_batched_frame && nst->batched_frame == cur_frame)
                continue;
        }
        Ref<Script> scr = node->get_script();
        if (scr.is_null() || scr->get_path() != "res://addons/angara_fx/runtime/effect_player.gd")
            continue;
        if (!bool(node->get("autoplay")) || !bool(node->get("playing")) ||
            bool(node->get("_uses_collision")) || bool(node->get("_authoring_preview")))
            continue;
        if (bool(node->get("_fluid_needs_scene_step")) ||
            !Array(node->get("_attached_volume_sequences")).is_empty())
            continue;
        if (node == trigger_player)
            trigger_included = true;
        candidates.push_back(node);
    }
    g_registered_players.resize(write_idx);
    if (!trigger_included || (candidates.size() == 1 && !single_vm_eligible))
        return false;

    g_in_frame_batch = true;
    const auto batch_wall_t0 = (g_frame_budget_ms > 0.0) ? std::chrono::steady_clock::now()
                                                         : std::chrono::steady_clock::time_point();
    // Optional adaptive Frame-Budget Scheduler (staggered 30Hz / 15Hz throttling by camera distance):
    std::vector<uint8_t> budget_stride;
    if (g_frame_budget_ms > 0.0 && candidates.size() >= 8) {
        if (g_last_batch_ms > g_frame_budget_ms)
            g_budget_pressure = std::min(1.0, g_budget_pressure + 0.15);
        else if (g_last_batch_ms > 0.0 && g_last_batch_ms < g_frame_budget_ms * 0.85)
            g_budget_pressure = std::max(0.0, g_budget_pressure - 0.05);
        if (g_budget_pressure > 0.05) {
            Camera3D *bcam = NBNativeRendererGeometry::render_camera(trigger_player);
            const Vector3 cam_origin = bcam ? bcam->get_global_position() : Vector3();
            std::vector<std::pair<double, size_t>> ranked(candidates.size());
            for (size_t i = 0; i < candidates.size(); ++i)
                ranked[i] = {bcam ? double(candidates[i]->get_global_position().distance_squared_to(cam_origin))
                                  : double(i),
                             i};
            std::sort(ranked.begin(), ranked.end());
            budget_stride.assign(candidates.size(), 1u);
            const size_t n_total = candidates.size();
            const size_t full_n = std::max<size_t>(4, size_t(double(n_total) * (1.0 - 0.80 * g_budget_pressure)));
            const size_t half_n = std::min(n_total, full_n + (n_total - full_n) / 2);
            for (size_t r = full_n; r < half_n; ++r)
                budget_stride[ranked[r].second] = 2u;
            for (size_t r = half_n; r < n_total; ++r)
                budget_stride[ranked[r].second] = 4u;
        }
    }
    const bool profile_batch = bool(trigger_player->get_meta("angara_fx_profile_renderer", false));
    Dictionary batch_phases;
    auto b_start = profile_batch ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    auto bmark = [&](const char *name) {
        if (!profile_batch)
            return;
        auto now = std::chrono::steady_clock::now();
        batch_phases[name] = double(batch_phases.get(name, 0.)) +
                             std::chrono::duration<double, std::micro>(now - b_start).count();
        b_start = now;
    };
    struct BatchItem {
        Node3D *player = nullptr;
        Ref<NBNativeEffectRevision> revision;
        double eff_delta = 0.0;
        double step_delta = 0.0;
        int64_t steps = 0;
        Transform3D source, target;
        bool skip_render = false;
        bool sys_updated = false;
    };
    std::vector<BatchItem> items;
    items.reserve(candidates.size());
    const Ref<Script> gpu_program = compiler.is_valid() ? Ref<Script>(compiler->get("GPUProgram")) : Ref<Script>();
    int64_t max_steps = 0;

    for (size_t ci = 0; ci < candidates.size(); ++ci) {
        Node3D *p = candidates[ci];
        double local_delta = delta;
        if (!budget_stride.empty()) {
            const uint8_t stride = budget_stride[ci];
            auto &pst_b = NBPlayerStateStore::get(p);
            if (stride > 1u) {
                pst_b.budget_accum_delta += delta;
                if (((uint64_t(ci) + cur_frame) % uint64_t(stride)) != 0ULL) {
                    pst_b.batched_frame = cur_frame;
                    pst_b.has_batched_frame = true;
                    continue;
                }
                local_delta = std::min(pst_b.budget_accum_delta, 0.1);
                pst_b.budget_accum_delta = 0.0;
            } else if (pst_b.budget_accum_delta > 0.0) {
                local_delta = std::min(delta + pst_b.budget_accum_delta, 0.1);
                pst_b.budget_accum_delta = 0.0;
            }
        }
        double eff_delta = double(p->call("_prepare_batch_step", local_delta));
        if (eff_delta <= 0.0 || !std::isfinite(eff_delta)) {
            auto &pst = NBPlayerStateStore::get(p);
            pst.batched_frame = cur_frame;
            pst.has_batched_frame = true;
            continue;
        }
        BatchItem item;
        item.player = p;
        item.eff_delta = eff_delta;
        const auto *pst = NBPlayerStateStore::find(p);
        item.skip_render = pst && pst->skip_render_sync;
        item.revision = p->get("_saved_revision");
        {
            NBNativeEffectRevision::RevisionScope rev_scope(item.revision.ptr());
            Array emitters = p->get("_emitters");
            bool needs_ops = false;
            for (int n = 0; n < emitters.size(); ++n) {
                Dictionary em = emitters[n];
                Dictionary em_plan = em.get("plan", Dictionary());
                if ((!em.has("native_vm") && !em.has("gpu")) ||
                    bool(em_plan.get("vm_authored_spawn", false)) ||
                    bool(em_plan.get("vm_authored_update", false))) {
                    needs_ops = true;
                    break;
                }
            }
            if (needs_ops)
                p->call("_refresh_runtime_operations");
            if (item.revision.is_null())
                p->call("_check_native_bounds_inputs");
            const int64_t up_hash = item.revision.is_valid() ? Dictionary(p->get("user_parameters")).hash() : 0;
            if (!item.revision.is_valid() || !item.revision->has_inst_params_clean ||
                item.revision->inst_params_clean_hash != up_hash) {
                p->set("_instance_parameters", NBNativeEffectRevision::parameters(p, compiler));
                if (item.revision.is_valid()) {
                    item.revision->inst_params_clean_hash = up_hash;
                    item.revision->has_inst_params_clean = true;
                }
            }
            if (item.revision.is_valid())
                item.revision->last_params_frame = cur_frame;
            if (gpu_program.is_valid()) {
                if (!item.revision.is_valid() || !item.revision->has_curves_clean ||
                    item.revision->curves_clean_hash != up_hash) {
                    refresh_curves(p, gpu_program);
                }
                if (item.revision.is_valid())
                    item.revision->last_curves_frame = cur_frame;
            }
            bool variable = p->get("_source_variable_tick");
            item.step_delta = variable ? double(float(eff_delta)) : double(p->get("_run_step"));
            Object *clock = p->get("_source_clock");
            if (clock)
                item.steps = int64_t(clock->call("take_steps", eff_delta, fluid_realtime_cap(p)));
            else if (variable)
                item.steps = 1;
            else {
                item.steps = take_accumulator_steps(p, eff_delta, item.step_delta);
            }
            item.target = p->get_global_transform();
            item.source = p->get("_source_transform");
            if (item.steps > max_steps)
                max_steps = item.steps;
        }
        items.push_back(std::move(item));
    }
    bmark("p0_prepare");

    std::vector<NBSystemPodStep> sys_pods;
    sys_pods.reserve(items.size());
    std::vector<NBEmitterPodStep> all_pods;
    all_pods.reserve(items.size() * 16);
    for (int64_t s = 0; s < max_steps; ++s) {
        sys_pods.clear();
        all_pods.clear();
        // Phase 0.5 (Main Thread -> WorkerThreadPool -> Main Thread): parallel POD SystemUpdate across ALL players!
        for (auto &item : items) {
            item.sys_updated = false;
            if (s >= item.steps)
                continue;
            Node3D *p = item.player;
            NBNativeEffectRevision::RevisionScope rev_scope(item.revision.ptr());
            p->set("_step_source_start", item.source.interpolate_with(item.target, double(s) / double(item.steps)));
            p->set("_step_source_end", item.source.interpolate_with(item.target, double(s + 1) / double(item.steps)));
            if (!bool(p->get("_simulation_started"))) {
                Array emitters = p->get("_emitters");
                for (int n = 0; n < emitters.size(); ++n) {
                    Dictionary emitter = emitters[n];
                    p->call("_schedule_spawn", emitter, 0., true);
                    if (emitter.has("gpu"))
                        p->call("_run_gpu", emitter, 0., 0.);
                }
                p->set("_simulation_started", true);
            }
            p->set("_context_epoch", int64_t(p->get("_context_epoch")) + 1);
            p->set("_context_batch_active", true);
            Dictionary sys_st = p->get("_system_state");
            if (bool(p->get("_lifecycle_failed")) || int64_t(sys_st.get("ExecutionState", 0)) >= 3)
                continue;
            Object *readers = p->get("_particle_readers");
            if (!readers)
                continue;
            Ref<NBNativeVMSystem> nsys = p->get("_native_system");
            if (nsys.is_valid() && nsys->is_update_pod_safe()) {
                if (auto *rn = Object::cast_to<NBNativeVMReaders>(readers))
                    rn->begin_frame();
                else
                    readers->call("begin_frame");
                bool first = !bool(p->get("_system_updated"));
                p->set("_system_updated", true);
                int64_t update_mode = p->get("_system_update_on_spawn");
                double lc_delta = double(float(first && update_mode == 1 ? .0001 : item.step_delta));
                if (first && update_mode == 0)
                    lc_delta = -1.;
                p->set("_lifecycle_delta", lc_delta);
                if (lc_delta >= 0.) {
                    NBSystemPodStep sp;
                    if (prepare_system_update_pod(p, item.step_delta, sp)) {
                        sp.revision = item.revision.ptr();
                        sys_pods.push_back(std::move(sp));
                        item.sys_updated = true;
                    } else {
                        // Fall back cleanly inside simulate_collect_pods (reset _system_updated only if first).
                        if (first)
                            p->set("_system_updated", false);
                    }
                } else {
                    item.sys_updated = true;
                }
            }
        }
        bmark("p05a_sys_prepare");
        if (sys_pods.size() >= 2) {
            auto *pool = WorkerThreadPool::get_singleton();
            const bool parallel = pool && pool->get_caller_task_id() < 0 && pool->get_caller_group_id() < 0;
            if (parallel) {
                auto run_sys_one = [&](uint32_t idx) {
                    NBNativeVMExecutor::run_pod_job(sys_pods[size_t(idx)].job);
                };
                const uint32_t bg = uint32_t(sys_pods.size() - 1);
                const auto task = pool->add_native_group_task(
                    [](void *data, uint32_t i) { (*static_cast<decltype(run_sys_one) *>(data))(i + 1); },
                    &run_sys_one, int(bg), int(std::min<uint32_t>(bg, 16u)), true);
                run_sys_one(0);
                pool->wait_for_group_task_completion(task);
            } else {
                for (auto &sp : sys_pods)
                    NBNativeVMExecutor::run_pod_job(sp.job);
            }
        } else if (sys_pods.size() == 1) {
            NBNativeVMExecutor::run_pod_job(sys_pods[0].job);
        }
        bmark("p05b_sys_worker");
        for (auto &sp : sys_pods) {
            NBNativeEffectRevision::RevisionScope rev_scope(sp.revision);
            commit_system_update_pod(sp);
        }
        bmark("p05c_sys_commit");

        // Phase 1 (Main Thread): schedule_spawn + prepare POD emitter VM jobs across ALL players.
        for (auto &item : items) {
            if (s >= item.steps)
                continue;
            Node3D *p = item.player;
            NBNativeEffectRevision::RevisionScope rev_scope(item.revision.ptr());
            simulate_collect_pods(p, item.step_delta, all_pods, item.sys_updated);
        }
        bmark("p1_collect_pods");

        // Phase 2 (WorkerThreadPool): execute ALL ~280 POD emitter jobs across ALL CPU cores in ONE wave!
        if (all_pods.size() >= 2) {
            auto *pool = WorkerThreadPool::get_singleton();
            const bool parallel = pool && pool->get_caller_task_id() < 0 && pool->get_caller_group_id() < 0;
            if (parallel) {
                auto run_one = [&](uint32_t idx) {
                    NBNativeVMParticleStep::run_pod_step(all_pods[size_t(idx)]);
                };
                const uint32_t bg_count = uint32_t(all_pods.size() - 1);
                const auto task = pool->add_native_group_task(
                    [](void *data, uint32_t i) { (*static_cast<decltype(run_one) *>(data))(i + 1); },
                    &run_one, int(bg_count), int(std::min<uint32_t>(bg_count, 16u)), true);
                run_one(0);
                pool->wait_for_group_task_completion(task);
            } else {
                for (auto &ps : all_pods)
                    NBNativeVMParticleStep::run_pod_step(ps);
            }
        } else if (all_pods.size() == 1) {
            NBNativeVMParticleStep::run_pod_step(all_pods[0]);
        }
        bmark("p2_worker_pods");

        // Phase 3 (Main Thread): commit ALL POD outputs + finish tick/bounds/clock for all stepped players.
        for (auto &ps : all_pods) {
            TypedArray<String> errs;
            if (!NBNativeVMParticleStep::commit_pod_step(ps, errs)) {
                ps.player->call("_native_vm_failure", ps.emitter, errs);
                ps.emitter["bounds_post_tick_completed"] = false;
                if (auto *lc = static_cast<NBNativeEffectRevision::CachedLCWords *>(ps.lc_cache_ptr))
                    lc->hot_bounds_post_tick = false;
            } else {
                auto *lc = static_cast<NBNativeEffectRevision::CachedLCWords *>(ps.lc_cache_ptr);
                if (!lc || !lc->hot_ready || lc->hot_has_ribbon)
                    ribbon_history(ps.emitter);
            }
        }
        bmark("p3a_commit_pods");
        for (auto &item : items) {
            if (s >= item.steps)
                continue;
            Node3D *p = item.player;
            NBNativeEffectRevision::RevisionScope rev_scope(item.revision.ptr());
            finish_simulate_after_pods(p);
            p->set("_context_batch_active", false);
            advance_bounds(p, item.eff_delta);
            int64_t tick = int64_t(p->get("_tick")) + 1;
            p->set("_tick", tick);
            Object *current_clock = p->get("_source_clock");
            if (current_clock) {
                current_clock->call("finish_step");
                p->set("simulation_time", current_clock->get("simulation_age"));
            } else if (bool(p->get("_source_variable_tick"))) {
                p->set("simulation_time", double(float(double(p->get("simulation_time")) + item.step_delta)));
            } else {
                p->set("simulation_time", double(tick) * item.step_delta);
                p->set("_accumulator", double(p->get("_accumulator")) - item.step_delta);
            }
        }
        bmark("p3b_finish_step");
    }

    // Phase 4: Parallel Composite Geometry + Vertex/Attribute/Refraction Packing across ALL players!
    Dictionary builtins;
    if (Ref<Script> ep_scr = trigger_player->get_script(); ep_scr.is_valid()) {
        Ref<Script> attr_scr = ep_scr->get("Attributes");
        if (attr_scr.is_valid())
            builtins = attr_scr->get("BUILTINS");
    }
    std::vector<NBPlayerCompositeJob> comp_jobs;
    comp_jobs.reserve(items.size());
    std::vector<size_t> serial_render_indices;
    serial_render_indices.reserve(items.size());
    for (size_t idx = 0; idx < items.size(); ++idx) {
        auto &item = items[idx];
        Node3D *p = item.player;
        if (item.steps > 0)
            p->set("_source_transform", item.target);
        if (item.skip_render) {
            auto &pst = NBPlayerStateStore::get(p);
            pst.batched_frame = cur_frame;
            pst.has_batched_frame = true;
            continue;
        }
        Camera3D *cam = NBNativeRendererGeometry::render_camera(p);
        NBPlayerCompositeJob job;
        if (!builtins.is_empty() &&
            NBNativeRendererGeometry::prepare_player_composite_pod(p, cam, compiler, builtins, job)) {
            comp_jobs.push_back(std::move(job));
        } else if (job.already_handled) {
            auto &pst = NBPlayerStateStore::get(p);
            pst.batched_frame = cur_frame;
            pst.has_batched_frame = true;
        } else {
            serial_render_indices.push_back(idx);
        }
    }
    bmark("p4a_comp_prepare");

    if (comp_jobs.size() >= 2) {
        auto *pool = WorkerThreadPool::get_singleton();
        const bool parallel = pool && pool->get_caller_task_id() < 0 && pool->get_caller_group_id() < 0;
        if (parallel) {
            auto run_comp = [&](uint32_t j) {
                NBNativeRendererGeometry::run_player_composite_pod(comp_jobs[size_t(j)]);
            };
            const uint32_t bg = uint32_t(comp_jobs.size() - 1);
            const auto task = pool->add_native_group_task(
                [](void *data, uint32_t i) { (*static_cast<decltype(run_comp) *>(data))(i + 1); },
                &run_comp, int(bg), int(std::min<uint32_t>(bg, 16u)), true);
            run_comp(0);
            pool->wait_for_group_task_completion(task);
        } else {
            for (auto &job : comp_jobs)
                NBNativeRendererGeometry::run_player_composite_pod(job);
        }
    } else if (comp_jobs.size() == 1) {
        NBNativeRendererGeometry::run_player_composite_pod(comp_jobs[0]);
    }
    bmark("p4b_comp_worker");

    for (auto &job : comp_jobs) {
        Node3D *p = job.host;
        Camera3D *cam = NBNativeRendererGeometry::render_camera(p);
        NBNativeRendererGeometry::commit_player_composite_pod(job, cam, compiler, builtins);
        auto &pst = NBPlayerStateStore::get(p);
        pst.batched_frame = cur_frame;
        pst.has_batched_frame = true;
    }
    for (size_t idx : serial_render_indices) {
        auto &item = items[idx];
        Node3D *p = item.player;
        NBNativeEffectRevision::RevisionScope rev_scope(item.revision.ptr());
        p->call("_sync_renderers");
        auto &pst = NBPlayerStateStore::get(p);
        pst.batched_frame = cur_frame;
        pst.has_batched_frame = true;
    }
    bmark("p4c_comp_commit");
    if (profile_batch)
        trigger_player->set_meta("angara_fx_batch_timings_usec", batch_phases);
    if (g_frame_budget_ms > 0.0) {
        const double elapsed_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - batch_wall_t0).count();
        g_last_batch_ms = g_last_batch_ms > 0.0 ? (g_last_batch_ms * 0.7 + elapsed_ms * 0.3) : elapsed_ms;
    }

    g_in_frame_batch = false;
    return true;
}
} // namespace godot
