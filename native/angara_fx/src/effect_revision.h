#pragma once
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <array>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace godot {
struct NBPlayerFastWords {
    float delta = 0.f, inv_delta = 0.f, world_delta = 0.f;
    float engine_time = 0.f, real_time = 0.f, lod_dist = 0.f;
    float sys_age = 0.f, sys_looped_age = 0.f, sys_norm_loop_age = 0.f;
    float sys_delay = 0.f, sys_duration = 0.f;
    int32_t quality = 0, tick = 0, owner_exec = 0;
    int32_t sys_loop_count = 0, sys_exec = 0, sys_exec_src = 0;
    Vector3 owner_pos, owner_vel, owner_scale, owner_x, owner_y, owner_z;
    Quaternion owner_rot;
    std::array<float, 16> l2w{}, w2l{}, l2w_ns{}, w2l_ns{};
    bool has_sys_looped = false, has_sys_norm = false, has_sys_loop_count = false;
    bool has_sys_delay = false, has_sys_duration = false, has_sys_exec = false, has_sys_exec_src = false;
    bool valid = false;
};
struct NBEmitterFastFrame {
    int64_t exec_count = 0;
    int64_t total_spawned = 0;
    int64_t instance_seed = 0;
    int64_t random_seed = 0;
    int64_t spawn_group = 0;
    double age = 0.0;
    double looped_age = 0.0;
    double norm_loop_age = 0.0;
    double spawn_interval = 0.0;
    double start_dt = 0.0;
    double lc_delay = 0.0;
    double lc_duration = 0.0;
    int32_t lc_loop_count = 0;
    int32_t lc_exec_state = 0;
    int32_t lc_exec_source = 0;
    Vector3 sim_pos;
    bool has_instance_seed = false;
    bool has_spawn_batch = false;
    bool valid = false;
};
struct NBShaderUniforms {
    String code;
    std::vector<Variant> names;
};

struct NBSavedRendererInputs {
    Variant sort_order_hint;
    Variant subimage_size;
    Variant subimage_blend;
    Variant pixel_coverage_mode;
    Variant pixel_coverage_blend;
    bool composite_ready = false;
    bool coverage_ready = false;
};

struct NBSavedProgramHashes {
    uint32_t header_hash = 0;
    uint32_t defaults_hash = 0;
};

struct NBSavedDefaultParam {
    StringName param_name;
    Variant key;
    Variant value;
};

struct NBSavedSortPolicy {
    // 0=None, 1=ViewDepth, 2=ViewDistance, 3=CustomAscending, 4=CustomDescending
    uint8_t mode = 0;
    // 0=normalized_age, 1=age, 2=lifetime, 3=id
    uint8_t custom_field = 0;
};

// Per-instance caches expire together when a saved effect is installed.
class NBNativeEffectRevision : public RefCounted {
    GDCLASS(NBNativeEffectRevision, RefCounted)
    std::optional<Dictionary> parameter_defaults;
    Dictionary parameter_types;
  protected:
    static void _bind_methods() {}
  public:
    static Dictionary parameters(Node *player, const Ref<Script> &compiler);
    // Owned by one player for the lifetime of one compiled, saved document.
    std::unordered_map<uint64_t,std::vector<uint32_t>> saved_graph_fields;
    std::unordered_map<uint64_t,int64_t> saved_validation_stamps;
    std::unordered_map<uint64_t,NBShaderUniforms> saved_uniform_names;
    std::unordered_map<uint64_t,String> saved_camera_offsets;
    std::unordered_map<uint64_t,String> saved_source_keys;
    std::unordered_map<uint64_t,NBSavedRendererInputs> saved_renderer_inputs;
    std::unordered_map<uint64_t,NBSavedProgramHashes> saved_program_hashes;
    std::unordered_map<uint64_t,std::vector<NBSavedDefaultParam>> saved_material_defaults;
    std::unordered_map<uint64_t,int64_t> saved_material_default_counts;
    std::unordered_map<uint64_t,Variant> frame_material_signatures;
    std::unordered_map<uint64_t,TypedArray<String>> frame_validated_materials;
    std::unordered_map<uint64_t,Dictionary> frame_live_values;
    std::unordered_map<uint64_t,Dictionary> frame_shader_params;
    std::unordered_map<uint64_t,Array> saved_vm_handlers;
    std::unordered_map<uint64_t,int64_t> saved_random_seeds;
    std::unordered_map<uint64_t,Array> saved_refraction_validation;
    std::unordered_map<uint64_t,bool> saved_has_refraction;
    std::unordered_map<uint64_t,NBSavedSortPolicy> saved_sort_policies;
    std::optional<uint32_t> saved_order_hash;
    std::optional<uint32_t> saved_coverage_policy_hash;
    std::optional<Dictionary> saved_refraction_policy;
    uint64_t last_curves_frame = UINT64_MAX;
    uint64_t last_params_frame = UINT64_MAX;
    uint64_t refraction_disabled_comp_id = UINT64_MAX;
    bool refraction_disabled_clean = false;
    bool particle_lights_clean = false;
    bool native_surface_clean = false;
    bool has_cached_user_lower = false;
    int64_t cached_user_lower_hash = 0;
    Dictionary cached_user_lower;
    bool has_curves_clean = false;
    int64_t curves_clean_hash = 0;
    bool has_inst_params_clean = false;
    int64_t inst_params_clean_hash = 0;
    bool all_lights_verified_empty = false;
    bool non_hidden_emitters_cached = false;
    std::vector<int> non_hidden_emitter_indices;
    bool composite_contexts_pod_checked = false;
    bool composite_contexts_pod_eligible = false;
    std::shared_ptr<void> cached_composite_ctxs;
    std::shared_ptr<void> cached_indiv_renderers;
    bool cached_stock_host_passes = false;
    Ref<Script> cached_refraction_pass_script;
    Ref<Script> cached_surface_pass_script;
    std::unordered_map<uint64_t, PackedFloat32Array> cached_mm_buffers;
    std::unordered_map<uint64_t, PackedByteArray> cached_attr_bytes;
    struct NBAppendMapPair {
        std::vector<int> f_map;
        std::vector<int> i_map;
    };
    struct NBHotSpawnBatch {
        int fc = 0;
        int64_t total = 0;
        int64_t group = 0;
        double interval = 0.0;
        double start_dt = 0.0;
    };
    struct CachedLCWords {
        bool valid = false;
        bool slots_ready = false;
        bool vars_sys_only_latched = false;
        bool meta_ready = false;
        bool sched_ready = false;
        bool pod_meta_ready = false;
        bool local_space = false;
        bool has_native_vm = false;
        bool fast_spawn_ok = false;
        bool has_lifecycle = false;
        bool event_handlers_empty = false;
        bool default_meta_has_attrs = false;
        bool update_pod_safe = false;
        bool spawn_pod_safe = false;
        bool update_has_rng = false;
        bool spawn_has_rng = false;
        // Hot per-emitter simulation state (avoids Dictionary lookups on hot path):
        bool hot_ready = false;
        bool hot_has_gpu = false;
        bool hot_has_instance_seed = false;
        bool hot_projection_pending = false;
        bool hot_vm_births_only = false;
        bool hot_profile_vm_step = false;
        bool hot_particle_count_valid = false;
        bool hot_emitted_valid = false;
        bool hot_has_ribbon = true;
        bool hot_bounds_post_tick = false;
        int64_t hot_particle_count = 0;
        int64_t hot_emitted = 0;
        int64_t hot_instance_seed = 0;
        double hot_source_particle_age = 0.0;
        Ref<RefCounted> hot_vm_buffer;
        Ref<RefCounted> hot_rng;
        Array hot_spawn_batches;
        std::vector<NBHotSpawnBatch> hot_pod_spawns;
        uint64_t source_id = 0;
        uint64_t append_rev = 0;
        double duration = 1.0;
        double last_step_dist_cm = -1.0;
        int64_t random_seed = 0;
        int64_t cached_max_particles = -1;
        int64_t cached_em_capacity = 0;
        String frame_prefix;
        String display_name;
        Dictionary default_meta;
        Array sys_aliases;
        Ref<RefCounted> update_adapter;
        Ref<RefCounted> spawn_adapter;
        Ref<RefCounted> vm_ids;
        std::shared_ptr<NBAppendMapPair> append_maps;
        std::vector<int32_t> spawn_slots;
        int32_t slots[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
        uint32_t words[8]{};
        bool has_word[8]{};
    };
    std::vector<CachedLCWords> cached_emitter_lc_words;
    bool cached_sys_lc_valid = false;
    uint32_t cached_sys_lc_words[8]{};
    bool cached_sys_lc_has[8]{};
    Dictionary cached_sys_values[2];
    bool cached_sys_values_ready[2] = {false, false};
    int64_t cached_sys_values_user_hash[2] = {0, 0};
    Transform3D cached_sys_values_owner_cur[2], cached_sys_values_owner_prev[2];
    double cached_sys_values_owner_delta[2] = {-1.0, -1.0};
    uint8_t sys_values_ping_pong = 0;
    bool has_cached_owner_pw = false;
    Transform3D cached_owner_cur, cached_owner_prev;
    double cached_owner_delta = -1.0;
    NBPlayerFastWords cached_owner_pw;
    NBPlayerFastWords prev_player_pw;
    bool has_prev_player_pw = false;
    int8_t primitive_bounds_needed = -1; // -1=unknown, 0=none, 1=needed
    uint64_t cached_refr_mat_id = 0;
    int64_t cached_refr_params_hash = 0;
    uint64_t cached_refr_attr_tex_id = 0;
    bool cached_refr_extras_ready = false;
    bool cached_refr_has_sim_time = false;
    bool cached_refr_has_emit_scale = false;
    Dictionary cached_refr_base_values;
    Dictionary cached_refr_textures;
    Variant cached_owner_weakref;
    struct CachedPrevEF {
        int64_t tick = -1;
        NBEmitterFastFrame frame;
    };
    struct CachedAppendMap {
        uint64_t rev = 0;
        std::shared_ptr<NBAppendMapPair> maps;
    };
    std::unordered_map<uint64_t, CachedPrevEF> cached_prev_ef;
    std::unordered_map<uint64_t, CachedAppendMap> cached_append_maps;
    int64_t last_synced_tick = -1;
    double last_synced_sim_time = -1.0;
    double last_synced_material_time = -1.0;
    int64_t last_synced_render_input_revision = 0;
    uint64_t last_synced_emitter_data_hash = 0;
    uint64_t last_synced_camera_id = 0;
    uint64_t last_synced_compositor_id = 0;
    Transform3D last_synced_camera_xform;
    Transform3D last_synced_player_xform;
    int64_t last_synced_user_params_hash = 0;
    bool last_synced_visible = false;
    bool has_synced_state = false;
    inline static thread_local NBNativeEffectRevision *current_revision = nullptr;
    class RevisionScope {
        NBNativeEffectRevision *previous;
      public:
        explicit RevisionScope(NBNativeEffectRevision *revision) : previous(current_revision) {
            current_revision = revision;
        }
        ~RevisionScope() { current_revision = previous; }
    };
};
} // namespace godot
