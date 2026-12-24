#pragma once
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <cstdint>
#include <unordered_map>

namespace godot {

// Per-player runtime state kept in C++ instead of Node::set_meta().
// Calling Node::set_meta() in the Godot editor emits editor_state_changed every call,
// causing SceneTreeEditor -> EditorNode::update_resource_count() -> resource_counter_changed
// -> EditorResourcePicker::_is_uniqueness_enabled(true) -> gather_resources() on the entire
// NBEffect resource every frame.
struct NBPlayerRuntimeState {
    uint64_t batched_frame = UINT64_MAX;
    bool has_batched_frame = false;
    bool single_vm_batch_eligible = false;

    double resolved_material_time = 0.0;
    bool has_resolved_material_time = false;
    double manual_step_time = -1.0;

    bool skip_render_sync = false;
    bool scoped_sig_locked = false;
    bool force_sync = false;
    int64_t render_input_revision = 0;
    double budget_accum_delta = 0.0;

    bool has_authored_events_cached = false;
    bool authored_events_cached_value = false;
    bool has_authored_events = false;
    Dictionary authored_events;

    Array hybrid_gpu_composites;
    bool has_hybrid_gpu_composites = false;

    Dictionary prev_shared_base;
    Array sys_src_keys;
    PackedInt32Array sys_src_map;
    PackedInt32Array sys_lc_slots;
};

class NBPlayerStateStore {
  public:
    static std::unordered_map<uint64_t, NBPlayerRuntimeState> &map() {
        static std::unordered_map<uint64_t, NBPlayerRuntimeState> store;
        return store;
    }

    static NBPlayerRuntimeState &get(const Object *player) {
        return map()[player ? uint64_t(player->get_instance_id()) : 0ULL];
    }

    static NBPlayerRuntimeState *find(const Object *player) {
        if (!player)
            return nullptr;
        auto &m = map();
        auto it = m.find(uint64_t(player->get_instance_id()));
        return it != m.end() ? &it->second : nullptr;
    }

    static void erase(const Object *player) {
        if (!player)
            return;
        map().erase(uint64_t(player->get_instance_id()));
    }

    static void clear() { map().clear(); }
};

} // namespace godot
