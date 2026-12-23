#include "particle_step.h"
#include "effect_revision.h"
#include "vm_datasets.h"
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <chrono>

namespace godot {
// Check the complete dispatch list on the main thread. The worker only
// sees a prepared stream and never touches the receipt dictionaries.
static void bind_comparison_batches(NBEmitterPodStep &step, int64_t tick) {
    if (!step.emitter.has("_comparison_vm_dispatches"))
        return;
    const Dictionary table = step.emitter["_comparison_vm_dispatches"];
    const Dictionary records = table.get(tick + 1, Dictionary());
    int used = 0;
    auto bind = [&](NBVMPodJob &job, const String &slot) {
        if (!job.use_inline_random)
            return;
        ++used;
        if (!records.has(slot) || !NBNativeVMExecutor::bind_batch_state(job, records[slot]))
            step.ok = false;
    };
    if (step.has_update)
        bind(step.update_job, "update/0");
    int ordinal = 0;
    for (auto &job : step.spawn_jobs)
        bind(job, "spawn/" + String::num_int64(ordinal++));
    if (!step.ok || used != records.size()) {
        step.ok = false;
        step.error_msg = "CPU comparison batch count, chunk shape or random state differs.";
    }
}

void NBNativeVMParticleStep::_bind_methods() {
    ClassDB::bind_static_method(
        "NBNativeVMParticleStep",
        D_METHOD("run", "emitter", "current", "previous", "handlers", "readers", "events", "tick"),
        &NBNativeVMParticleStep::run);
}
Dictionary NBNativeVMParticleStep::run(const Dictionary &emitter, const Dictionary &frame,
                                       const Dictionary &previous, const Array &handlers,
                                       const Ref<NBNativeVMReaders> &readers,
                                       const Ref<NBNativeVMEvents> &events, int64_t tick) {
    Dictionary result;
    TypedArray<String> errors;
    Array particles;
    result["errors"] = errors;
    result["particles"] = particles;
    Dictionary timings;
    result["timings_usec"] = timings;
    const bool do_profile = bool(emitter.get("_profile_vm_step", false));
    const auto start_time = do_profile ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    auto phase_start = start_time;
    auto mark = [&](const char *phase) {
        if (!do_profile)
            return;
        const auto now = std::chrono::steady_clock::now();
        timings[phase] = std::chrono::duration<double, std::micro>(now - phase_start).count();
        phase_start = now;
    };
    auto fail = [&](const String &message) {
        errors.append(message);
        return result;
    };
    auto failed = [&](const Dictionary &execution) {
        Array problems = execution.get("errors", Array());
        for (int n = 0; n < problems.size(); ++n)
            errors.append(problems[n]);
        return !problems.is_empty();
    };
    if (emitter.has("_comparison_vm_dispatches"))
        return fail("Exact CPU replay requires a prepared particle dispatch.");
    if (readers.is_null() || events.is_null())
        return fail("Native particle step requires frame readers and events.");
    Dictionary adapters = emitter.get("native_vm", Dictionary()), plan = emitter.get("plan", Dictionary());
    Ref<Resource> source = plan.get("source", Variant());
    Ref<NBNativeVMIDs> ids = emitter.get("vm_ids", Variant());
    if (source.is_null() || ids.is_null())
        return fail("Invalid native emitter state.");
    String name = source->get("display_name");
    Ref<NBNativeVMParticles> update = adapters.get("ParticleUpdate", Variant()),
                             spawn = adapters.get("ParticleSpawn", Variant());
    Array input = emitter.get("particles", Array());
    Array authored_new;
    if (bool(plan.get("vm_authored_spawn", false)) || spawn.is_null()) {
        for (int n = 0; n < input.size(); ++n) {
            Dictionary p = input[n];
            if (bool(p.get("vm_authored_spawned", false))) {
                p.erase("vm_authored_spawned");
                authored_new.append(p);
            }
        }
    }
    const bool capture_update = update.is_valid() && update->get_capture_execution();
    const bool vm_births_only = bool(emitter.get("vm_births_only", false));
    Ref<NBNativeParticleBuffer> buffer = emitter.get("vm_buffer", Variant());
    if (buffer.is_null())
        buffer.instantiate();
    Array existing;
    int64_t existing_count = 0;
    if (capture_update) {
        if (vm_births_only) {
            Dictionary copy = emitter;
            TypedArray<String> mat_err = NBNativeParticleView::materialize(copy);
            if (!mat_err.is_empty()) {
                errors.append_array(mat_err);
                return result;
            }
            input = copy.get("particles", Array());
        }
        existing = NBNativeVMParticles::existing_particles(input);
        existing_count = existing.size();
    } else if (vm_births_only) {
        existing_count = buffer->get_count();
    } else {
        for (int n = 0; n < input.size(); ++n) {
            Dictionary p = input[n];
            if (!bool(p.get("vm_needs_spawn", false)) && !authored_new.has(p))
                ++existing_count;
        }
    }
    if (existing_count == 0)
        buffer.instantiate();
    else if (capture_update) {
        // Diagnostic traces explicitly accept edited raw input dictionaries.
        // Production playback keeps typed columns authoritative between ticks.
        Dictionary imported = update->import_buffer(existing);
        if (failed(imported))
            return result;
        buffer = imported["buffer"];
    } else if (buffer->get_count() != existing_count)
        return fail("Resident particle state differs from its snapshot; reinitialize the emitter.");
    Array batches = emitter.get("vm_spawn_batches", Array());
    int64_t fast_spawn_total = 0;
    for (int n = 0; n < batches.size(); ++n) {
        Dictionary b = batches[n];
        if (b.has("fast_count"))
            fast_spawn_total += int64_t(b["fast_count"]);
    }
    const int64_t total_input =
        ((vm_births_only && !capture_update) ? (existing_count + input.size()) : input.size()) + fast_spawn_total;
    if (existing_count == 0 && batches.is_empty() && authored_new.is_empty() && handlers.is_empty() && !capture_update) {
        ids->allocate(int(total_input), int(tick + 1));
        mark("prepare_state");
        bool include_raw_fields = readers->needs_raw_fields();
        Array stages = adapters.values();
        for (int n = 0; n < stages.size(); ++n) {
            Ref<NBNativeVMParticles> adapter = stages[n];
            include_raw_fields = include_raw_fields || (adapter.is_valid() && adapter->get_capture_execution());
        }
        bool deferred = bool(emitter.get("defer_particle_projection", false)) && !include_raw_fields;
        if (deferred)
            readers->publish_buffer(name, buffer, ids, 0);
        else
            readers->publish(name, particles, ids, 0);
        readers->set_phase("particles");
        result["particles"] = particles;
        result["buffer"] = buffer;
        result["particle_projection_pending"] = deferred;
        result["vm_births_only"] = deferred && bool(emitter.get("allow_vm_births_only", false));
        result["previous_parameters"] = frame;
        result["spawned_count"] = int64_t(0);
        mark("projection_and_readers");
        timings["total"] =
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start_time).count();
        return result;
    }
    if (existing_count > 0 && !capture_update)
        buffer->prepare_tick_metadata();
    ids->allocate(int(total_input), int(tick + 1));
    mark("prepare_state");
    Dictionary current = bool(emitter.get("frame_owned", false)) ? frame : frame.duplicate();
    Ref<NBNativeParticleBuffer> survivors;
    survivors.instantiate();
    Array pending;
    int64_t spawned_count = 0;
    auto publish = [&](const Dictionary &execution) {
        Dictionary ev = execution.get("events", Dictionary());
        if (ev.is_empty())
            return true;
        TypedArray<String> problems = events->publish(name, ev);
        for (int n = 0; n < problems.size(); ++n)
            errors.append(problems[n]);
        return problems.is_empty();
    };
    auto append = [&](const Ref<NBNativeParticleBuffer> &target, const Ref<NBNativeParticleBuffer> &other) {
        TypedArray<String> problems = target->append(other);
        for (int n = 0; n < problems.size(); ++n)
            errors.append(problems[n]);
        return problems.is_empty();
    };
    if (existing_count > 0) {
        if (update.is_valid()) {
            current["Engine.ExecutionCount"] = existing_count;
            Dictionary executed =
                update->run_buffer(buffer, current, previous, Ref<NBNativeVMRandom>(), Dictionary(), ids);
            if (failed(executed) || !publish(executed))
                return result;
            survivors = executed["buffer"];
        } else {
            survivors = buffer;
        }
    }
    int64_t offset = survivors->get_count();
    mark("update");
    if (!batches.is_empty() && spawn.is_valid()) {
        const String k_total("Engine.Emitter.TotalSpawnedParticles");
        const String k_exec("Engine.ExecutionCount");
        const String k_interval = name + String(".SpawnInterval");
        const String k_start = name + String(".InterpSpawnStartDt");
        const String k_group = name + String(".SpawnGroup");
        const bool had_total = current.has(k_total);
        const Variant prev_total = had_total ? current[k_total] : Variant();
        const bool had_exec = current.has(k_exec);
        const Variant prev_exec = had_exec ? current[k_exec] : Variant();
        const bool had_interval = current.has(k_interval);
        const Variant prev_interval = had_interval ? current[k_interval] : Variant();
        const bool had_start = current.has(k_start);
        const Variant prev_start = had_start ? current[k_start] : Variant();
        const bool had_group = current.has(k_group);
        const Variant prev_group = had_group ? current[k_group] : Variant();
        auto restore_spawn_keys = [&]() {
            if (had_total) current[k_total] = prev_total; else current.erase(k_total);
            if (had_exec) current[k_exec] = prev_exec; else current.erase(k_exec);
            if (had_interval) current[k_interval] = prev_interval; else current.erase(k_interval);
            if (had_start) current[k_start] = prev_start; else current.erase(k_start);
            if (had_group) current[k_group] = prev_group; else current.erase(k_group);
        };
        for (int n = 0; n < batches.size(); ++n) {
            Dictionary batch = batches[n];
            current[k_total] = batch.get("total", 0);
            current[k_interval] = batch.get("interval", 0.);
            current[k_start] = batch.get("start_dt", 0.);
            current[k_group] = batch.get("group", 0);
            Dictionary executed;
            if (batch.has("fast_count") && !spawn->get_capture_execution() && !spawn->has_dataset0_inputs()) {
                const int fast_count = int(int64_t(batch["fast_count"]));
                current[k_exec] = fast_count;
                Dictionary default_meta = emitter.get("_fast_spawn_meta", Dictionary());
                executed = spawn->run_fast_spawn(fast_count, default_meta, current, previous,
                                                 Ref<NBNativeVMRandom>(), Dictionary(), ids, int(offset));
            } else {
                Array templates = batch.get("particles", Array());
                current[k_exec] = templates.size();
                Dictionary imported = spawn->import_buffer(templates);
                if (failed(imported)) {
                    restore_spawn_keys();
                    return result;
                }
                executed = spawn->run_buffer(imported["buffer"], current, previous,
                                             Ref<NBNativeVMRandom>(), Dictionary(), ids, int(offset));
            }
            if (failed(executed) || !publish(executed)) {
                restore_spawn_keys();
                return result;
            }
            Ref<NBNativeParticleBuffer> born = executed["buffer"];
            offset += born->get_count();
            spawned_count += born->get_count();
            if (batch.has("handler")) {
                Dictionary item;
                item["batch"] = batch;
                item["buffer"] = born;
                pending.append(item);
            } else if (!append(survivors, born)) {
                restore_spawn_keys();
                return result;
            }
        }
        restore_spawn_keys();
    }
    if (!authored_new.is_empty() && update.is_valid()) {
        Dictionary imported = update->import_full_buffer(authored_new);
        if (failed(imported))
            return result;
        Ref<NBNativeParticleBuffer> born = imported["buffer"];
        offset += born->get_count();
        spawned_count += born->get_count();
        if (!append(survivors, born))
            return result;
    }
    // Readers need a projection only at actual cross-stage visibility boundaries.
    mark("spawn");
    bool include_raw_fields = readers->needs_raw_fields();
    Array stages = adapters.values();
    for (int n = 0; n < stages.size(); ++n) {
        Ref<NBNativeVMParticles> adapter = stages[n];
        include_raw_fields = include_raw_fields || (adapter.is_valid() && adapter->get_capture_execution());
    }
    auto projection = [&](const Ref<NBNativeParticleBuffer> &state) -> Array {
        if (!state->get_count())
            return Array();
        Dictionary projected = state->snapshot(include_raw_fields);
        failed(projected);
        return projected["particles"];
    };
    const bool deferred = bool(emitter.get("defer_particle_projection", false)) && !include_raw_fields;
    const bool lazy_events = deferred && !readers->has_readers() && !readers->has_meta("_nb_reader_probe");
    auto publish_event_state = [&](const Ref<NBNativeParticleBuffer> &state) {
        if (lazy_events)
            readers->publish_buffer(name, state, ids, int(spawned_count));
        else
            readers->publish(name, projection(state), ids, int(spawned_count));
    };
    // A burst can have one buffer per source event. Merge adjacent runs from
    // the same VM program before appending to the large survivor dataset.
    // Keep the original input buffers intact for their individual handlers.
    using Buffers = std::vector<Ref<NBNativeParticleBuffer>>;
    auto append_run = [&](const Ref<NBNativeParticleBuffer> &target, Buffers &parts) {
        for (size_t stride = 1; stride < parts.size(); stride *= 2) {
            for (size_t i = 0; i + stride < parts.size(); i += stride * 2) {
                if (stride == 1)
                    parts[i] = parts[i]->duplicate_buffer();
                if (!append(parts[i], parts[i + stride]))
                    return false;
            }
        }
        return parts.empty() || append(target, parts.front());
    };
    bool join_outputs = lazy_events && pending.size() > 1;
    if (!pending.is_empty() || !handlers.is_empty()) {
        Ref<NBNativeParticleBuffer> before = survivors->duplicate_buffer();
        Buffers inputs;
        Variant first_handler;
        for (int n = 0; n < pending.size(); ++n) {
            Dictionary item = pending[n];
            if (lazy_events) {
                Ref<NBNativeParticleBuffer> born = item["buffer"];
                inputs.push_back(born);
                Dictionary batch = item["batch"];
                if (n == 0)
                    first_handler = batch["handler"];
                else if (first_handler != batch["handler"])
                    join_outputs = false;
            } else if (!append(before, item["buffer"]))
                return result;
        }
        if (!append_run(before, inputs))
            return result;
        publish_event_state(before);
        if (!errors.is_empty())
            return result;
    }
    readers->set_phase("event");
    Buffers outputs;
    int64_t event_offset = survivors->get_count();
    for (int n = 0; n < pending.size(); ++n) {
        Dictionary item = pending[n], batch = item["batch"],
                   data = Dictionary(batch["event_input"]).duplicate();
        data["instance_offset"] = batch["event_index"];
        Ref<NBNativeParticleBuffer> born = item["buffer"];
        Ref<NBNativeVMParticles> handler = adapters.get(batch["handler"], Variant());
        if (handler.is_null())
            return fail("Missing native spawned-particle event executor.");
        current["Engine.ExecutionCount"] = born->get_count();
        Dictionary event_input;
        event_input[1] = data;
        Dictionary executed = handler->run_buffer(born, current, previous, Ref<NBNativeVMRandom>(),
                                                  event_input, ids, int(event_offset));
        if (failed(executed))
            return result;
        Ref<NBNativeParticleBuffer> received = executed["buffer"];
        if (join_outputs && received.is_valid())
            outputs.push_back(received);
        else if (!append(survivors, received))
            return result;
        // Event scripts can kill particles. Use the kept count for
        // persistent IDs in subsequent handlers.
        event_offset += received->get_count();
    }
    if (!append_run(survivors, outputs))
        return result;
    bool published = false;
    for (int n = 0; n < handlers.size(); ++n) {
        Dictionary handler = handlers[n], settings = handler["settings"];
        if (settings.get("execution_mode", "") != Variant("EveryParticle"))
            continue;
        if (!published) {
            publish_event_state(survivors);
            published = true;
        }
        if (!errors.is_empty())
            return result;
        Dictionary payload = events->read(name, settings);
        for (int i = 0; i < int64_t(payload.get("count", 0)); ++i) {
            if (!survivors->get_count())
                break;
            Dictionary data = Dictionary(payload["data"]).duplicate();
            data["instance_offset"] = i;
            ids->allocate(int(survivors->get_count()), int(tick + 1));
            current["Engine.ExecutionCount"] = survivors->get_count();
            Ref<NBNativeVMParticles> adapter = adapters.get(handler["stage"], Variant());
            if (adapter.is_null())
                return fail("Missing native every-particle event executor.");
            Dictionary event_input;
            event_input[1] = data;
            Dictionary executed =
                adapter->run_buffer(survivors, current, previous, Ref<NBNativeVMRandom>(), event_input, ids);
            if (failed(executed))
                return result;
            survivors = executed["buffer"];
            publish_event_state(survivors);
            if (!errors.is_empty())
                return result;
        }
    }
    mark("handlers");
    bool births_only_out = deferred && bool(emitter.get("allow_vm_births_only", false)) && handlers.is_empty();
    particles = births_only_out ? Array() : (deferred ? survivors->metadata_rows() : projection(survivors));
    if (!errors.is_empty())
        return result;
    if (!deferred)
        NBNativeVMParticles::clear_spawn_flags(particles);
    if (!bool(emitter.get("_defer_reader_publish", false))) {
        if (deferred)
            readers->publish_buffer(name, survivors, ids, int(spawned_count));
        else
            readers->publish(name, particles, ids, int(spawned_count));
        readers->set_phase("particles");
    }
    result["particles"] = particles;
    result["buffer"] = survivors;
    result["particle_projection_pending"] = deferred;
    result["vm_births_only"] = births_only_out;
    result["previous_parameters"] = current;
    result["spawned_count"] = spawned_count;
    mark("projection_and_readers");
    if (do_profile) {
        timings["total"] =
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start_time).count();
    }
    return result;
}

bool NBNativeVMParticleStep::prepare_pod_step(Node *player, Dictionary emitter, const Dictionary &current_in,
                                              const Dictionary &previous, const Ref<NBNativeVMReaders> &readers,
                                              int64_t tick, NBEmitterPodStep &out) {
    if (readers.is_null() || readers->needs_raw_fields())
        return false;
    if (!bool(emitter.get("vm_births_only", false)))
        return false;
    Array input = emitter.get("particles", Array());
    if (!input.is_empty())
        return false;
    Dictionary adapters = emitter.get("native_vm", Dictionary()), plan = emitter.get("plan", Dictionary());
    Ref<Resource> source = plan.get("source", Variant());
    Ref<NBNativeVMIDs> ids = emitter.get("vm_ids", Variant());
    if (source.is_null() || ids.is_null())
        return false;
    Ref<NBNativeVMParticles> update = adapters.get("ParticleUpdate", Variant());
    Ref<NBNativeVMParticles> spawn = adapters.get("ParticleSpawn", Variant());
    Ref<NBNativeParticleBuffer> buffer = emitter.get("vm_buffer", Variant());
    const int existing_count = buffer.is_valid() ? int(buffer->get_count()) : 0;
    Array batches = emitter.get("vm_spawn_batches", Array());
    if (existing_count == 0 && batches.is_empty())
        return false;
    if (existing_count > 0) {
        if (update.is_null() || !update->is_pod_parallel_safe())
            return false;
    }
    int fast_spawn_total = 0;
    if (!batches.is_empty()) {
        if (spawn.is_null() || !spawn->is_pod_parallel_safe() || spawn->has_dataset0_inputs())
            return false;
        for (int n = 0; n < batches.size(); ++n) {
            Dictionary b = batches[n];
            if (!b.has("fast_count") || b.has("handler"))
                return false;
            int fc = int(int64_t(b["fast_count"]));
            if (fc < 0)
                return false;
            fast_spawn_total += fc;
        }
    }
    std::vector<int> f_map, i_map;
    if (existing_count > 0 && !batches.is_empty()) {
        PackedInt32Array cf = emitter.get("_pod_append_f_map", PackedInt32Array());
        PackedInt32Array ci = emitter.get("_pod_append_i_map", PackedInt32Array());
        const uint64_t rev_key = update->get_layout_revision() ^ (spawn->get_layout_revision() << 1);
        if (int64_t(emitter.get("_pod_append_rev", 0)) == int64_t(rev_key) && (!cf.is_empty() || !ci.is_empty())) {
            f_map.assign(cf.ptr(), cf.ptr() + cf.size());
            i_map.assign(ci.ptr(), ci.ptr() + ci.size());
        } else {
            if (!NBNativeParticleBuffer::build_append_column_map(update, spawn, f_map, i_map))
                return false;
            cf.resize(int64_t(f_map.size()));
            for (size_t k = 0; k < f_map.size(); ++k) cf.set(int64_t(k), f_map[k]);
            ci.resize(int64_t(i_map.size()));
            for (size_t k = 0; k < i_map.size(); ++k) ci.set(int64_t(k), i_map[k]);
            emitter["_pod_append_f_map"] = cf;
            emitter["_pod_append_i_map"] = ci;
            emitter["_pod_append_rev"] = int64_t(rev_key);
        }
    }
    String name = source->get("display_name");
    Dictionary current = current_in;
    Dictionary params;
    params["current"] = current;
    params["previous"] = previous;

    NBVMPodJob upd_job;
    if (existing_count > 0) {
        current["Engine.ExecutionCount"] = existing_count;
        String err;
        if (buffer->has_raw_pod_for(update)) {
            Dictionary empty_ds;
            if (!update->get_executor()->prepare_pod_job(upd_job, params, empty_ds, existing_count, 0,
                                                         Ref<NBNativeVMRandom>(), ids.ptr(),
                                                         &update->get_external_defaults(), err,
                                                         &update->get_default_const_words(),
                                                         &update->get_has_default_const(), nullptr,
                                                         &buffer->get_raw_columns()))
                return false;
        } else {
            Dictionary input_res = buffer->input_for(update, update->get_executor()->source_program()["inputs"]);
            if (!Array(input_res["errors"]).is_empty())
                return false;
            if (!update->get_executor()->prepare_pod_job(upd_job, params, input_res["dataset"], existing_count, 0,
                                                         Ref<NBNativeVMRandom>(), ids.ptr(),
                                                         &update->get_external_defaults(), err,
                                                         &update->get_default_const_words(),
                                                         &update->get_has_default_const()))
                return false;
        }
    }

    std::vector<NBVMPodJob> sp_jobs;
    if (!batches.is_empty()) {
        sp_jobs.reserve(size_t(batches.size()));
        const String k_total("Engine.Emitter.TotalSpawnedParticles");
        const String k_exec("Engine.ExecutionCount");
        const String k_interval = name + String(".SpawnInterval");
        const String k_start = name + String(".InterpSpawnStartDt");
        const String k_group = name + String(".SpawnGroup");
        const bool had_total = current.has(k_total);
        const Variant prev_total = had_total ? current[k_total] : Variant();
        const bool had_exec = current.has(k_exec);
        const Variant prev_exec = had_exec ? current[k_exec] : Variant();
        const bool had_interval = current.has(k_interval);
        const Variant prev_interval = had_interval ? current[k_interval] : Variant();
        const bool had_start = current.has(k_start);
        const Variant prev_start = had_start ? current[k_start] : Variant();
        const bool had_group = current.has(k_group);
        const Variant prev_group = had_group ? current[k_group] : Variant();
        auto restore = [&]() {
            if (had_total) current[k_total] = prev_total; else current.erase(k_total);
            if (had_exec) current[k_exec] = prev_exec; else current.erase(k_exec);
            if (had_interval) current[k_interval] = prev_interval; else current.erase(k_interval);
            if (had_start) current[k_start] = prev_start; else current.erase(k_start);
            if (had_group) current[k_group] = prev_group; else current.erase(k_group);
        };
        Dictionary empty_ds;
        for (int n = 0; n < batches.size(); ++n) {
            Dictionary batch = batches[n];
            int fc = int(int64_t(batch["fast_count"]));
            current[k_total] = batch.get("total", 0);
            current[k_exec] = fc;
            current[k_interval] = batch.get("interval", 0.);
            current[k_start] = batch.get("start_dt", 0.);
            current[k_group] = batch.get("group", 0);
            NBVMPodJob sj;
            String err;
            if (!spawn->get_executor()->prepare_pod_job(sj, params, empty_ds, fc, 0, Ref<NBNativeVMRandom>(),
                                                        ids.ptr(), &spawn->get_external_defaults(), err,
                                                        &spawn->get_default_const_words(),
                                                        &spawn->get_has_default_const())) {
                restore();
                return false;
            }
            sp_jobs.push_back(std::move(sj));
        }
        restore();
    }

    // All validation passed — commit main-thread pre-run state.
    if (existing_count > 0)
        buffer->prepare_tick_metadata();
    ids->allocate(existing_count + fast_spawn_total, int(tick + 1));

    out.player = player;
    out.emitter = emitter;
    out.current_frame = current;
    out.default_meta = emitter.get("_fast_spawn_meta", Dictionary());
    out.emitter_name = name;
    out.update_adapter = update;
    out.spawn_adapter = spawn;
    out.existing_buffer = buffer;
    out.ids = ids;
    out.readers = readers;
    out.has_update = (existing_count > 0);
    out.existing_count = existing_count;
    out.has_meta_attrs =
        (buffer.is_valid() && buffer->metadata_has_attributes()) ||
        (out.default_meta.has("attributes") && !Dictionary(out.default_meta["attributes"]).is_empty());
    out.update_job = std::move(upd_job);
    out.spawn_jobs = std::move(sp_jobs);
    out.append_float_map = std::move(f_map);
    out.append_int_map = std::move(i_map);
    out.survivor_count = 0;
    out.spawned_count = 0;
    out.total_count = 0;
    out.ok = true;
    out.used_fast_frame = false;
    out.error_msg = nullptr;
    bind_comparison_batches(out, tick);
    return true;
}

bool NBNativeVMParticleStep::prepare_pod_step_fast(Node *player, Dictionary emitter, const NBPlayerFastFrame &pf,
                                                   const NBEmitterFastFrame &cur_ef_in, const String &emitter_prefix,
                                                   const Ref<NBNativeVMReaders> &readers, int64_t tick,
                                                   NBEmitterPodStep &out, void *lc_cache_ptr) {
    if (!player || readers.is_null() || readers->needs_raw_fields())
        return false;
    auto *rev = NBNativeEffectRevision::current_revision;
    auto *lc = static_cast<NBNativeEffectRevision::CachedLCWords *>(lc_cache_ptr);
    Ref<NBNativeVMParticles> update, spawn;
    Ref<NBNativeVMIDs> ids;
    uint64_t source_id = 0;
    String name;
    Dictionary default_meta;
    bool default_meta_has_attrs = false;
    Array sys_aliases;
    bool update_pod_safe = false, spawn_pod_safe = false;
    bool update_has_rng = false, spawn_has_rng = false;
    if (lc && lc->pod_meta_ready) {
        source_id = lc->source_id;
        name = lc->display_name;
        update = lc->update_adapter;
        spawn = lc->spawn_adapter;
        ids = lc->vm_ids;
        default_meta = lc->default_meta;
        default_meta_has_attrs = lc->default_meta_has_attrs;
        sys_aliases = lc->sys_aliases;
        update_pod_safe = lc->update_pod_safe;
        spawn_pod_safe = lc->spawn_pod_safe;
        update_has_rng = lc->update_has_rng;
        spawn_has_rng = lc->spawn_has_rng;
    } else {
        Dictionary plan = emitter["plan"], adapters = emitter["native_vm"];
        Ref<Resource> source = plan["source"];
        ids = emitter.get("vm_ids", Variant());
        if (source.is_null() || ids.is_null())
            return false;
        source_id = source->get_instance_id();
        update = adapters.get("ParticleUpdate", Variant());
        spawn = adapters.get("ParticleSpawn", Variant());
        sys_aliases = emitter.get("system_variable_aliases", Array());
        name = emitter.has("_cached_display_name") ? String(emitter["_cached_display_name"])
                                                   : String(source->get("display_name"));
        if (!emitter.has("_cached_display_name"))
            emitter["_cached_display_name"] = name;
        default_meta = emitter.get("_fast_spawn_meta", Dictionary());
        default_meta_has_attrs =
            default_meta.has("attributes") && !Dictionary(default_meta["attributes"]).is_empty();
        update_pod_safe = update.is_valid() && update->is_pod_parallel_safe();
        spawn_pod_safe = spawn.is_valid() && spawn->is_pod_parallel_safe() && !spawn->has_dataset0_inputs();
        update_has_rng = update.is_valid() && update->get_executor().is_valid() &&
                         update->get_executor()->has_random_instructions();
        spawn_has_rng = spawn.is_valid() && spawn->get_executor().is_valid() &&
                        spawn->get_executor()->has_random_instructions();
        if (lc) {
            lc->source_id = source_id;
            lc->display_name = name;
            lc->update_adapter = update;
            lc->spawn_adapter = spawn;
            lc->vm_ids = ids;
            lc->default_meta = default_meta;
            lc->default_meta_has_attrs = default_meta_has_attrs;
            lc->sys_aliases = sys_aliases;
            lc->update_pod_safe = update_pod_safe;
            lc->spawn_pod_safe = spawn_pod_safe;
            lc->update_has_rng = update_has_rng;
            lc->spawn_has_rng = spawn_has_rng;
            lc->pod_meta_ready = true;
        }
    }
    Ref<NBNativeParticleBuffer> buffer =
        (lc && lc->hot_ready) ? Ref<NBNativeParticleBuffer>(lc->hot_vm_buffer)
                              : Ref<NBNativeParticleBuffer>(emitter.get("vm_buffer", Variant()));
    const int existing_count = buffer.is_valid() ? int(buffer->get_count()) : 0;
    const bool use_hot_spawns = (lc && !lc->hot_pod_spawns.empty());
    Array batches = (lc && lc->hot_ready) ? lc->hot_spawn_batches : Array(emitter.get("vm_spawn_batches", Array()));
    const bool any_spawns = use_hot_spawns || !batches.is_empty();
    if (existing_count == 0 && !any_spawns)
        return false;
    if (existing_count > 0 && !update_pod_safe)
        return false;
    int fast_spawn_total = 0;
    if (any_spawns) {
        if (!spawn_pod_safe)
            return false;
        if (use_hot_spawns) {
            for (const auto &hs : lc->hot_pod_spawns)
                fast_spawn_total += hs.fc;
        } else {
            for (int n = 0; n < batches.size(); ++n) {
                Dictionary b = batches[n];
                if (!b.has("fast_count") || b.has("handler"))
                    return false;
                int fc = int(int64_t(b["fast_count"]));
                if (fc < 0)
                    return false;
                fast_spawn_total += fc;
            }
        }
    }
    std::shared_ptr<NBNativeEffectRevision::NBAppendMapPair> shared_maps;
    std::vector<int> f_map, i_map;
    if (existing_count > 0 && any_spawns) {
        const uint64_t rev_key = update->get_layout_revision() ^ (spawn->get_layout_revision() << 1);
        if (lc && lc->append_maps && lc->append_rev == rev_key) {
            shared_maps = lc->append_maps;
        } else if (rev) {
            auto &entry = rev->cached_append_maps[source_id];
            if (entry.rev == rev_key && entry.maps) {
                shared_maps = entry.maps;
            } else {
                auto built = std::make_shared<NBNativeEffectRevision::NBAppendMapPair>();
                if (!NBNativeParticleBuffer::build_append_column_map(update, spawn, built->f_map, built->i_map))
                    return false;
                entry.rev = rev_key;
                entry.maps = built;
                shared_maps = std::move(built);
            }
            if (lc) {
                lc->append_maps = shared_maps;
                lc->append_rev = rev_key;
            }
        } else {
            PackedInt32Array cf = emitter.get("_pod_append_f_map", PackedInt32Array());
            PackedInt32Array ci = emitter.get("_pod_append_i_map", PackedInt32Array());
            if (int64_t(emitter.get("_pod_append_rev", 0)) == int64_t(rev_key) && (!cf.is_empty() || !ci.is_empty())) {
                f_map.assign(cf.ptr(), cf.ptr() + cf.size());
                i_map.assign(ci.ptr(), ci.ptr() + ci.size());
            } else {
                if (!NBNativeParticleBuffer::build_append_column_map(update, spawn, f_map, i_map))
                    return false;
                cf.resize(int64_t(f_map.size()));
                for (size_t k = 0; k < f_map.size(); ++k) cf.set(int64_t(k), f_map[k]);
                ci.resize(int64_t(i_map.size()));
                for (size_t k = 0; k < i_map.size(); ++k) ci.set(int64_t(k), i_map[k]);
                emitter["_pod_append_f_map"] = cf;
                emitter["_pod_append_i_map"] = ci;
                emitter["_pod_append_rev"] = int64_t(rev_key);
            }
        }
    }

    NBEmitterFastFrame prev_ef;
    prev_ef.valid = false;
    if (tick > 0) {
        bool found_prev = false;
        if (rev) {
            auto pit = rev->cached_prev_ef.find(source_id);
            if (pit != rev->cached_prev_ef.end() && pit->second.tick >= 0 && pit->second.tick < tick) {
                prev_ef = pit->second.frame;
                found_prev = true;
            }
        }
        if (!found_prev && emitter.has("_pod_prev_ef")) {
            PackedByteArray prev_bytes = emitter["_pod_prev_ef"];
            if (prev_bytes.size() == int64_t(sizeof(NBEmitterFastFrame)))
                std::memcpy(&prev_ef, prev_bytes.ptr(), sizeof(NBEmitterFastFrame));
        }
    }
    NBEmitterFastFrame cur_ef = cur_ef_in;
    cur_ef.valid = true;

    const bool can_defer_worker =
        !emitter.has("_comparison_vm_dispatches") && pf.snapshot && pf.cur_sys_raw &&
        (existing_count == 0 ||
         (buffer->has_raw_pod_for(update) &&
          update->get_executor()->is_pure_pod_fast_plan(pf.cur_sys_layout_id, emitter_prefix, pf.user_params_hash))) &&
        (!any_spawns ||
         spawn->get_executor()->is_pure_pod_fast_plan(pf.cur_sys_layout_id, emitter_prefix, pf.user_params_hash));

    NBVMPodJob upd_job;
    std::vector<NBVMPodJob> sp_jobs;
    std::vector<NBEmitterPodStep::DeferredSpawnBatch> def_spawns;
    uint64_t upd_rng_nonce = UINT64_MAX;
    if (can_defer_worker) {
        if (existing_count > 0 && update_has_rng)
            upd_rng_nonce = NBNativeVMRandom::next_runtime_nonce();
        if (use_hot_spawns) {
            def_spawns.reserve(lc->hot_pod_spawns.size());
            for (const auto &hs : lc->hot_pod_spawns) {
                NBEmitterPodStep::DeferredSpawnBatch ds;
                ds.fc = hs.fc;
                ds.total = hs.total;
                ds.interval = hs.interval;
                ds.start_dt = hs.start_dt;
                ds.group = hs.group;
                if (ds.fc > 0 && spawn_has_rng)
                    ds.rng_nonce = NBNativeVMRandom::next_runtime_nonce();
                def_spawns.push_back(ds);
            }
        } else if (!batches.is_empty()) {
            def_spawns.reserve(size_t(batches.size()));
            for (int n = 0; n < batches.size(); ++n) {
                Dictionary batch = batches[n];
                NBEmitterPodStep::DeferredSpawnBatch ds;
                ds.fc = int(int64_t(batch["fast_count"]));
                ds.total = int64_t(batch.get("total", 0));
                ds.interval = double(batch.get("interval", 0.));
                ds.start_dt = double(batch.get("start_dt", 0.));
                ds.group = int64_t(batch.get("group", 0));
                if (ds.fc > 0 && spawn_has_rng)
                    ds.rng_nonce = NBNativeVMRandom::next_runtime_nonce();
                def_spawns.push_back(ds);
            }
        }
    } else {
        if (existing_count > 0) {
            cur_ef.exec_count = existing_count;
            cur_ef.has_spawn_batch = false;
            String err;
            if (buffer->has_raw_pod_for(update)) {
                Dictionary empty_ds;
                if (!update->get_executor()->prepare_pod_job_fast(
                        upd_job, pf, cur_ef, prev_ef, emitter_prefix, sys_aliases, empty_ds, existing_count, 0,
                        Ref<NBNativeVMRandom>(), ids.ptr(), &update->get_external_defaults(), err,
                        &update->get_default_const_words(), &update->get_has_default_const(),
                        &buffer->get_raw_columns()))
                    return false;
            } else {
                Dictionary input_res = buffer->input_for(update, update->get_executor()->source_program()["inputs"]);
                if (!Array(input_res["errors"]).is_empty())
                    return false;
                if (!update->get_executor()->prepare_pod_job_fast(
                        upd_job, pf, cur_ef, prev_ef, emitter_prefix, sys_aliases, input_res["dataset"], existing_count,
                        0, Ref<NBNativeVMRandom>(), ids.ptr(), &update->get_external_defaults(), err,
                        &update->get_default_const_words(), &update->get_has_default_const()))
                    return false;
            }
        }
        if (any_spawns) {
            Dictionary empty_ds;
            NBEmitterFastFrame sp_ef = cur_ef;
            sp_ef.has_spawn_batch = true;
            if (use_hot_spawns) {
                sp_jobs.reserve(lc->hot_pod_spawns.size());
                for (const auto &hs : lc->hot_pod_spawns) {
                    sp_ef.total_spawned = hs.total;
                    sp_ef.exec_count = hs.fc;
                    sp_ef.spawn_interval = hs.interval;
                    sp_ef.start_dt = hs.start_dt;
                    sp_ef.spawn_group = hs.group;
                    NBVMPodJob sj;
                    String err;
                    if (!spawn->get_executor()->prepare_pod_job_fast(
                            sj, pf, sp_ef, prev_ef, emitter_prefix, sys_aliases, empty_ds, hs.fc, 0,
                            Ref<NBNativeVMRandom>(), ids.ptr(), &spawn->get_external_defaults(), err,
                            &spawn->get_default_const_words(), &spawn->get_has_default_const()))
                        return false;
                    sp_jobs.push_back(std::move(sj));
                }
            } else {
                sp_jobs.reserve(size_t(batches.size()));
                for (int n = 0; n < batches.size(); ++n) {
                    Dictionary batch = batches[n];
                    int fc = int(int64_t(batch["fast_count"]));
                    sp_ef.total_spawned = int64_t(batch.get("total", 0));
                    sp_ef.exec_count = fc;
                    sp_ef.spawn_interval = double(batch.get("interval", 0.));
                    sp_ef.start_dt = double(batch.get("start_dt", 0.));
                    sp_ef.spawn_group = int64_t(batch.get("group", 0));
                    NBVMPodJob sj;
                    String err;
                    if (!spawn->get_executor()->prepare_pod_job_fast(
                            sj, pf, sp_ef, prev_ef, emitter_prefix, sys_aliases, empty_ds, fc, 0,
                            Ref<NBNativeVMRandom>(), ids.ptr(), &spawn->get_external_defaults(), err,
                            &spawn->get_default_const_words(), &spawn->get_has_default_const()))
                        return false;
                    sp_jobs.push_back(std::move(sj));
                }
            }
        }
        ids->allocate(existing_count + fast_spawn_total, int(tick + 1));
    }

    Ref<NBNativeParticleView> taken_view;
    if (existing_count > 0) {
        if (!readers->has_readers()) {
            Ref<NBNativeParticleView> v = buffer->take_cached_view();
            if (v.is_valid() && v->get_reference_count() == 1)
                taken_view = v;
        }
    }

    out.player = player;
    out.emitter = emitter;
    out.current_frame = Dictionary();
    out.default_meta = default_meta;
    out.emitter_name = name;
    out.update_adapter = update;
    out.spawn_adapter = spawn;
    out.existing_buffer = buffer;
    out.reusable_view = taken_view;
    out.ids = ids;
    out.readers = readers;
    out.has_update = (existing_count > 0);
    out.existing_count = existing_count;
    out.has_meta_attrs =
        (buffer.is_valid() && buffer->metadata_has_attributes()) || default_meta_has_attrs;
    out.update_job = std::move(upd_job);
    out.spawn_jobs = std::move(sp_jobs);
    if (shared_maps) {
        out.append_float_map.clear();
        out.append_int_map.clear();
        out.append_float_map_ptr = &shared_maps->f_map;
        out.append_int_map_ptr = &shared_maps->i_map;
        out.append_maps_keep = std::move(shared_maps);
    } else {
        out.append_float_map = std::move(f_map);
        out.append_int_map = std::move(i_map);
        out.append_float_map_ptr = nullptr;
        out.append_int_map_ptr = nullptr;
        out.append_maps_keep.reset();
    }
    out.survivor_count = 0;
    out.spawned_count = 0;
    out.total_count = 0;
    out.ok = true;
    out.used_fast_frame = true;
    out.deferred_pure_pod = can_defer_worker;
    out.revision = rev;
    out.lc_cache_ptr = lc_cache_ptr;
    out.source_id = source_id;
    out.step_tick = tick;
    out.fast_spawn_total = fast_spawn_total;
    if (can_defer_worker) {
        out.player_snap = pf.snapshot;
        out.update_raw_ds0 = existing_count > 0 ? buffer->get_raw_columns() : std::shared_ptr<NBRawPodColumns>();
        out.prev_ef = prev_ef;
        out.update_rng_nonce = upd_rng_nonce;
        out.deferred_spawns = std::move(def_spawns);
    } else {
        out.player_snap.reset();
        out.update_raw_ds0.reset();
        out.update_rng_nonce = UINT64_MAX;
        out.deferred_spawns.clear();
    }
    out.saved_fast_frame = cur_ef;
    out.saved_fast_frame.has_spawn_batch = false;
    out.error_msg = nullptr;
    bind_comparison_batches(out, tick);
    return true;
}

void NBNativeVMParticleStep::run_pod_step(NBEmitterPodStep &step) {
    if (!step.ok)
        return;
    if (step.deferred_pure_pod) {
        step.ids->allocate(step.existing_count + step.fast_spawn_total, int(step.step_tick + 1));
        if (step.has_update) {
            NBEmitterFastFrame uef = step.saved_fast_frame;
            uef.exec_count = step.existing_count;
            uef.has_spawn_batch = false;
            if (!step.update_adapter->get_executor()->prepare_pod_job_pure_worker(
                    step.update_job, *step.player_snap, uef, step.prev_ef, step.existing_count, step.ids.ptr(),
                    &step.update_adapter->get_default_const_words(), &step.update_adapter->get_has_default_const(),
                    &step.update_raw_ds0, step.update_rng_nonce)) {
                step.ok = false;
                step.error_msg = "Pure POD worker update prepare failed.";
                return;
            }
        }
        if (!step.deferred_spawns.empty()) {
            step.spawn_jobs.resize(step.deferred_spawns.size());
            NBEmitterFastFrame sef = step.saved_fast_frame;
            sef.has_spawn_batch = true;
            const auto *s_exec = step.spawn_adapter->get_executor().ptr();
            const auto *s_def_w = &step.spawn_adapter->get_default_const_words();
            const auto *s_def_h = &step.spawn_adapter->get_has_default_const();
            for (size_t si = 0; si < step.deferred_spawns.size(); ++si) {
                const auto &ds = step.deferred_spawns[si];
                sef.total_spawned = ds.total;
                sef.exec_count = ds.fc;
                sef.spawn_interval = ds.interval;
                sef.start_dt = ds.start_dt;
                sef.spawn_group = ds.group;
                if (!s_exec->prepare_pod_job_pure_worker(step.spawn_jobs[si], *step.player_snap, sef, step.prev_ef,
                                                         ds.fc, step.ids.ptr(), s_def_w, s_def_h, nullptr,
                                                         ds.rng_nonce)) {
                    step.ok = false;
                    step.error_msg = "Pure POD worker spawn prepare failed.";
                    return;
                }
            }
        }
    }
    if (step.has_update) {
        NBNativeVMExecutor::run_pod_job(step.update_job);
        if (!step.update_job.ok) {
            step.ok = false;
            step.error_msg = step.update_job.error_msg;
            return;
        }
        step.merged_floats = std::move(step.update_job.out_floats);
        step.merged_ints = std::move(step.update_job.out_ints);
        step.survivor_count = step.update_job.out_count;
        step.total_count = step.survivor_count;
    }
    for (auto &sjob : step.spawn_jobs) {
        sjob.ds0_offset = step.total_count;
        NBNativeVMExecutor::run_pod_job(sjob);
        if (!sjob.ok) {
            step.ok = false;
            step.error_msg = sjob.error_msg;
            return;
        }
        const int born_n = sjob.out_count;
        step.spawned_count += born_n;
        if (born_n == 0)
            continue;
        if (step.has_update) {
            const auto &afm = step.append_float_map_ptr ? *step.append_float_map_ptr : step.append_float_map;
            const auto &aim = step.append_int_map_ptr ? *step.append_int_map_ptr : step.append_int_map;
            for (size_t ci = 0; ci < afm.size(); ++ci) {
                int r_idx = afm[ci];
                if (r_idx < 0 || size_t(r_idx) >= sjob.out_floats.size())
                    continue;
                auto &dst = step.merged_floats[ci];
                const auto &src = sjob.out_floats[size_t(r_idx)];
                dst.insert(dst.end(), src.begin(), src.end());
            }
            for (size_t ci = 0; ci < aim.size(); ++ci) {
                int r_idx = aim[ci];
                if (r_idx < 0 || size_t(r_idx) >= sjob.out_ints.size())
                    continue;
                auto &dst = step.merged_ints[ci];
                const auto &src = sjob.out_ints[size_t(r_idx)];
                dst.insert(dst.end(), src.begin(), src.end());
            }
        } else if (step.total_count == 0) {
            step.merged_floats = std::move(sjob.out_floats);
            step.merged_ints = std::move(sjob.out_ints);
        } else {
            for (size_t ci = 0; ci < step.merged_floats.size() && ci < sjob.out_floats.size(); ++ci) {
                auto &dst = step.merged_floats[ci];
                const auto &src = sjob.out_floats[ci];
                dst.insert(dst.end(), src.begin(), src.end());
            }
            for (size_t ci = 0; ci < step.merged_ints.size() && ci < sjob.out_ints.size(); ++ci) {
                auto &dst = step.merged_ints[ci];
                const auto &src = sjob.out_ints[ci];
                dst.insert(dst.end(), src.begin(), src.end());
            }
        }
        step.total_count += born_n;
    }
}

bool NBNativeVMParticleStep::commit_pod_step(NBEmitterPodStep &step, TypedArray<String> &out_errors) {
    if (!step.ok) {
        out_errors.append(step.error_msg ? String(step.error_msg) : String("Native POD particle step failed."));
        return false;
    }
    auto *lc = static_cast<NBNativeEffectRevision::CachedLCWords *>(step.lc_cache_ptr);
    Ref<NBNativeVMParticles> projector = step.has_update ? step.update_adapter : step.spawn_adapter;
    const int expected_refs = (lc && lc->hot_vm_buffer == step.existing_buffer) ? 3 : 2;
    const bool can_reuse_buf =
        step.existing_buffer.is_valid() && step.existing_buffer->get_reference_count() == expected_refs &&
        (!step.readers.is_valid() || !step.readers->has_readers());
    Ref<NBNativeParticleBuffer> out_buf;
    if (can_reuse_buf) {
        out_buf = step.existing_buffer;
    } else {
        out_buf.instantiate();
    }
    if (step.total_count > 0 && projector.is_valid()) {
        Array metadata;
        bool is_uniform = false;
        if (!step.has_meta_attrs && step.has_update && step.existing_buffer.is_valid() &&
            step.existing_buffer->is_uniform_metadata()) {
            // O(1) uniform metadata reuse: all particles share identical default_meta (no per-particle attrs).
            metadata = step.existing_buffer->metadata();
            const int64_t old_sz = metadata.size();
            if (old_sz != step.total_count) {
                metadata.resize(step.total_count);
                for (int64_t i = old_sz; i < step.total_count; ++i)
                    metadata[i] = step.default_meta;
            }
            is_uniform = true;
        } else if (step.has_update) {
            const Array prev_meta = step.existing_buffer->metadata();
            const auto &kept = step.update_job.out_indices;
            bool is_identity = (step.spawned_count == 0 && int(kept.size()) == prev_meta.size());
            if (is_identity) {
                for (size_t i = 0; i < kept.size(); ++i) {
                    if (kept[i] != int(i)) {
                        is_identity = false;
                        break;
                    }
                }
            }
            if (is_identity) {
                metadata = prev_meta;
            } else {
                metadata.resize(step.total_count);
                for (int i = 0; i < step.survivor_count; ++i)
                    metadata[i] = prev_meta[kept[size_t(i)]];
                for (int i = step.survivor_count; i < step.total_count; ++i)
                    metadata[i] = step.default_meta;
            }
        } else {
            metadata.resize(step.total_count);
            metadata.fill(step.default_meta);
            is_uniform = !step.has_meta_attrs;
        }
        Ref<NBNativeParticleView> prev_view = step.reusable_view;
        step.reusable_view.unref();
        if (prev_view.is_null() && step.existing_buffer.is_valid() && (!step.readers.is_valid() || !step.readers->has_readers())) {
            Ref<NBNativeParticleView> taken = step.existing_buffer->take_cached_view();
            if (taken.is_valid() && taken->get_reference_count() == 1) {
                prev_view = taken;
            }
        }
        out_buf->initialize_pod(projector, std::move(step.merged_floats), std::move(step.merged_ints), metadata,
                                step.has_meta_attrs);
        if (is_uniform)
            out_buf->set_uniform_metadata(true);
        if (step.has_update) {
            out_buf->set_tick_metadata_from_kept(step.existing_count, step.update_job.out_indices,
                                                 step.spawned_count);
        }
        if (prev_view.is_valid()) {
            out_buf->prime_view(prev_view);
        }
    } else if (can_reuse_buf) {
        out_buf->clear_pod();
    }
    if (step.readers.is_valid() && step.readers->has_readers()) {
        step.readers->publish_buffer(step.emitter_name, out_buf, step.ids, step.spawned_count);
        step.readers->set_phase("particles");
    }
    if (!lc || !lc->hot_projection_pending) {
        if (!Array(step.emitter.get("particles", Array())).is_empty())
            step.emitter["particles"] = Array();
    }
    if (!can_reuse_buf)
        step.emitter["vm_buffer"] = out_buf;
    if (lc) {
        if (!can_reuse_buf || lc->hot_vm_buffer != out_buf)
            lc->hot_vm_buffer = out_buf;
        lc->hot_particle_count = step.total_count;
        lc->hot_particle_count_valid = true;
        if (!lc->hot_projection_pending) {
            step.emitter["particle_projection_pending"] = true;
            lc->hot_projection_pending = true;
        }
        if (!lc->hot_vm_births_only) {
            step.emitter["vm_births_only"] = true;
            lc->hot_vm_births_only = true;
        }
        lc->hot_pod_spawns.clear();
    } else {
        step.emitter["particle_projection_pending"] = true;
        step.emitter["vm_births_only"] = true;
    }
    if (step.used_fast_frame) {
        if (step.revision && step.source_id != 0) {
            auto &slot = step.revision->cached_prev_ef[step.source_id];
            slot.tick = step.step_tick;
            slot.frame = step.saved_fast_frame;
        } else {
            PackedByteArray prev_bytes = step.emitter.get("_pod_prev_ef", PackedByteArray());
            if (prev_bytes.size() != int64_t(sizeof(NBEmitterFastFrame))) {
                prev_bytes.resize(int64_t(sizeof(NBEmitterFastFrame)));
            }
            std::memcpy(prev_bytes.ptrw(), &step.saved_fast_frame, sizeof(NBEmitterFastFrame));
            step.emitter["_pod_prev_ef"] = prev_bytes; // ptrw() may detach the array.
        }
    } else {
        step.emitter["vm_previous_parameters"] = step.current_frame;
    }
    if (!lc || !lc->hot_ready) {
        Array batches = step.emitter["vm_spawn_batches"];
        if (!batches.is_empty())
            batches.clear();
    } else if (!lc->hot_spawn_batches.is_empty()) {
        lc->hot_spawn_batches.clear();
    }
    if (!lc || !lc->hot_bounds_post_tick) {
        step.emitter["bounds_post_tick_completed"] = true;
        if (lc)
            lc->hot_bounds_post_tick = true;
    }
    return true;
}
} // namespace godot
