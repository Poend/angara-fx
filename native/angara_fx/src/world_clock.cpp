#include "world_clock.h"
#include <cstdlib>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/core/class_db.hpp>
namespace godot {
void NBNativeWorldClock::_bind_methods() {
    ClassDB::bind_method(D_METHOD("snapshot"), &NBNativeWorldClock::snapshot);
    ClassDB::bind_static_method("NBNativeWorldClock", D_METHOD("values", "host"),
                                &NBNativeWorldClock::values);
}
NBNativeWorldClock::NBNativeWorldClock() {
    set_process_mode(PROCESS_MODE_ALWAYS);
    set_process_priority(-1000000);
    set_process(true);
    real_start = Time::get_singleton()->get_ticks_usec();
}
void NBNativeWorldClock::_process(double delta) {
    if (get_tree() && !get_tree()->is_paused()) {
        if (const char *env = std::getenv("NB_DETERMINISTIC_TEST_SEED"); env && env[0] == '1')
            game_time += 1.0 / 60.0;
        else
            game_time += delta;
    }
}
void NBNativeWorldClock::read_snapshot(float &out_time, float &out_real_time) const {
    out_time = float(game_time);
    static const bool det = []() {
        const char *env = std::getenv("NB_DETERMINISTIC_TEST_SEED");
        return env && env[0] == '1';
    }();
    if (det)
        out_real_time = out_time;
    else
        out_real_time = float(double(Time::get_singleton()->get_ticks_usec() - real_start) / 1000000.);
}
Dictionary NBNativeWorldClock::snapshot() const {
    float gt = 0.f, rt = 0.f;
    read_snapshot(gt, rt);
    Dictionary result;
    result["Engine.Time"] = gt;
    result["Engine.RealTime"] = rt;
    return result;
}
void NBNativeWorldClock::read_times(Node *host, float &out_time, float &out_real_time) {
    if (!host || !host->is_inside_tree()) {
        out_time = 0.f;
        out_real_time = 0.f;
        return;
    }
    Window *root = host->get_tree()->get_root();
    static const StringName key("_niagara_bridge_world_clock");
    if (root->has_meta(key)) {
        auto *clock = Object::cast_to<NBNativeWorldClock>(root->get_meta(key));
        if (clock) {
            clock->read_snapshot(out_time, out_real_time);
            return;
        }
    }
    auto *clock = memnew(NBNativeWorldClock);
    clock->set_name("NiagaraBridgeWorldClock");
    root->call_deferred("add_child", clock);
    root->set_meta(key, clock);
    clock->read_snapshot(out_time, out_real_time);
}
Dictionary NBNativeWorldClock::values(Node *host) {
    if (!host || !host->is_inside_tree()) {
        Dictionary fallback;
        fallback["Engine.Time"] = float(0.0);
        fallback["Engine.RealTime"] = float(0.0);
        return fallback;
    }
    Window *root = host->get_tree()->get_root();
    const StringName key("_niagara_bridge_world_clock");
    if (root->has_meta(key)) {
        auto *clock = Object::cast_to<NBNativeWorldClock>(root->get_meta(key));
        if (clock)
            return clock->snapshot();
    }
    auto *clock = memnew(NBNativeWorldClock);
    clock->set_name("NiagaraBridgeWorldClock");
    // A player's first request may occur during the root's child-ready traversal.
    root->call_deferred("add_child", clock);
    root->set_meta(key, clock);
    return clock->snapshot();
}
} // namespace godot
