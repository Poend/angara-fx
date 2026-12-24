#pragma once
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/script.hpp>
#include <vector>
namespace godot {
class NBNativeVMExecutor;
class NBNativeVMSystem;
class NBNativeVMDataset;
struct NBRawPodColumns;
struct NBEmitterPodStep;
struct NBVMPodJob;
struct NBSystemPodStep;
class NBNativeEffectController : public RefCounted {
    GDCLASS(NBNativeEffectController, RefCounted)
  protected:
    static void _bind_methods();

  public:
    class StepCacheScope {
        void *previous = nullptr;
      public:
        explicit StepCacheScope(Node *player, double delta);
        ~StepCacheScope();
    };
    static void restart(Node3D *player, const Ref<Script> &compiler, const Ref<Script> &lifecycle_module,
                        const Dictionary &prepared = Dictionary());
    static void release(Node *player);
    static TypedArray<String> bind_world(Node3D *player, const Ref<NBNativeVMExecutor> &executor,
                                         const String &scope);
    static void collision_failure(Node *player, const Array &errors);
    static bool stationary_fluid_shapes_match(const Dictionary &previous, const Transform3D &to_player);
    static Dictionary bake_fluid_mesh(const PackedVector3Array &faces);
    static void ribbon_history(Dictionary emitter);
    static void collect_curve_parameters(Node *player, const Variant &value, Dictionary result);
    static Dictionary curve_parameters(Node *player, const Dictionary &plan);
    static void refresh_curves(Node *player, const Ref<Script> &gpu_program);
    static Transform3D velocity_start(Node *player);
    static void schedule_spawn(Node *player, Dictionary emitter, double delta, bool include_initial);
    static void schedule_source(Node *player, Dictionary emitter, double delta);
    static void schedule_source_stock(Node *player, Dictionary emitter, double delta, double step_distance_cm,
                                      double lifecycle_delta, NBNativeVMSystem *native_sys,
                                      NBNativeVMDataset *sys_layout, const NBRawPodColumns *sys_raw,
                                      int64_t system_exec, int64_t max_particles, int emitter_index = -1);
    static void spawn_events(Node *player, Dictionary emitter, const Array &events, double delta);
    static int64_t bounds_signature(Node *player);
    static void prepare_bounds(Node3D *player);
    static void check_bounds(Node *player);
    static void advance_bounds(Node *player, double delta);
    static void mark_partial_bounds(Node *player);
    static void sync_primitive_bounds(Node *player);
    static void advance(Node3D *player, double seconds, const Ref<Script> &compiler);
    static void register_player(Node3D *player);
    static void unregister_player(Node3D *player);
    static void set_skip_render_sync(Node *player, bool skip);
    static void set_scoped_sig_locked(Node *player, bool locked);
    static void invalidate_render_cache(Node *player);
    static void invalidate_authoring_caches(Node *player);
    static bool process_frame_batch(Node3D *trigger_player, double delta, const Ref<Script> &compiler);
    static void seek(Node *player, double time);
    static void step(Node3D *player, double delta);
    static void simulate(Node *player, double delta);
    static void simulate_collect_pods(Node *player, double delta, std::vector<NBEmitterPodStep> &out_pods,
                                      bool system_already_updated = false);
    static void finish_simulate_after_pods(Node *player);
    static Dictionary frame(Node *player, Dictionary emitter, double delta, double time);
    static bool run_system(Node *player, const String &stage, double delta);
    static bool prepare_system_update_pod(Node *player, double delta, NBSystemPodStep &out_step);
    static bool commit_system_update_pod(NBSystemPodStep &step);
    static void seed_step_cache_system(Node *player);
    static void run_vm(Node *player, Dictionary emitter, double delta, double time);
    static bool try_prepare_vm_pod(Node *player, Dictionary emitter, double delta, double time,
                                   NBEmitterPodStep &out_step, int emitter_index = -1);
    static void run_gpu(Node *player, Dictionary emitter, double delta, double time);
    static void vm_failure(Node *player, Dictionary emitter, const Array &errors);
    static bool publish_events(Node *player, Dictionary emitter, const Dictionary &events);
    static Array handlers(const Dictionary &plan);
    static void clear_cache();
    static void set_frame_budget_ms(double ms);
    static double get_frame_budget_ms();
};
} // namespace godot
