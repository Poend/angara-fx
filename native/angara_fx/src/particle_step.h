#pragma once
#include "particle_buffer.h"
#include "vm_datasets.h"
#include "vm_events.h"
#include "vm_program.h"
#include <vector>
namespace godot {
class NBNativeVMParticles;
class NBNativeEffectRevision;
struct NBSystemPodStep {
    Node *player = nullptr;
    NBNativeEffectRevision *revision = nullptr;
    Ref<NBNativeVMSystem> system;
    Dictionary parameters;
    Array emitters;
    NBVMPodJob job;
    bool active = false;
};

struct NBEmitterPodStep {
    Node *player = nullptr;
    Dictionary emitter;
    Dictionary current_frame;
    Dictionary default_meta;
    String emitter_name;
    Ref<NBNativeVMParticles> update_adapter;
    Ref<NBNativeVMParticles> spawn_adapter;
    Ref<NBNativeParticleBuffer> existing_buffer;
    Ref<NBNativeParticleView> reusable_view;
    Ref<NBNativeVMIDs> ids;
    Ref<NBNativeVMReaders> readers;
    bool has_update = false;
    bool has_meta_attrs = false;
    int existing_count = 0;
    NBVMPodJob update_job;
    std::vector<NBVMPodJob> spawn_jobs;
    std::vector<int> append_float_map;
    std::vector<int> append_int_map;
    const std::vector<int> *append_float_map_ptr = nullptr;
    const std::vector<int> *append_int_map_ptr = nullptr;
    std::shared_ptr<void> append_maps_keep;
    // Pure C++ POD merged output (written exclusively by worker thread):
    std::vector<std::vector<uint32_t>> merged_floats;
    std::vector<std::vector<uint32_t>> merged_ints;
    int survivor_count = 0;
    int spawned_count = 0;
    int total_count = 0;
    bool ok = true;
    bool used_fast_frame = false;
    bool deferred_pure_pod = false;
    NBNativeEffectRevision *revision = nullptr;
    void *lc_cache_ptr = nullptr;
    uint64_t source_id = 0;
    int64_t step_tick = -1;
    int fast_spawn_total = 0;
    std::shared_ptr<NBPlayerFastSnapshot> player_snap;
    std::shared_ptr<NBRawPodColumns> update_raw_ds0;
    NBEmitterFastFrame prev_ef;
    struct DeferredSpawnBatch {
        int fc = 0;
        int64_t total = 0;
        int64_t group = 0;
        double interval = 0.0;
        double start_dt = 0.0;
        uint64_t rng_nonce = UINT64_MAX;
    };
    uint64_t update_rng_nonce = UINT64_MAX;
    std::vector<DeferredSpawnBatch> deferred_spawns;
    NBEmitterFastFrame saved_fast_frame;
    const char *error_msg = nullptr;
};
class NBNativeVMParticleStep : public RefCounted {
    GDCLASS(NBNativeVMParticleStep, RefCounted)
  protected:
    static void _bind_methods();

  public:
    static Dictionary run(const Dictionary &emitter, const Dictionary &current, const Dictionary &previous,
                          const Array &handlers, const Ref<NBNativeVMReaders> &readers,
                          const Ref<NBNativeVMEvents> &events, int64_t tick);
    static bool prepare_pod_step(Node *player, Dictionary emitter, const Dictionary &current,
                                 const Dictionary &previous, const Ref<NBNativeVMReaders> &readers,
                                 int64_t tick, NBEmitterPodStep &out);
    static bool prepare_pod_step_fast(Node *player, Dictionary emitter, const NBPlayerFastFrame &pf,
                                      const NBEmitterFastFrame &cur_ef, const String &emitter_prefix,
                                      const Ref<NBNativeVMReaders> &readers, int64_t tick,
                                      NBEmitterPodStep &out, void *lc_cache_ptr = nullptr);
    static void run_pod_step(NBEmitterPodStep &step);
    static bool commit_pod_step(NBEmitterPodStep &step, TypedArray<String> &out_errors);
};
} // namespace godot
