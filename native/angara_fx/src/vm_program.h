#pragma once
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/vector4.hpp>
#include <array>
#include <memory>
#include <vector>
#include <cstdint>
#include "effect_revision.h"
#include "vm_external.h"
#include "collision_world.h"
#include "vm_kernel.h"

namespace godot {
class NBNativeParticleBuffer;
class NBNativeVMRandom : public RefCounted {
    GDCLASS(NBNativeVMRandom, RefCounted)
    std::array<uint32_t, 20> words{};
    std::array<uint32_t, 4> counters{};
    bool ready = false;

  protected:
    static void _bind_methods();

  public:
    bool configure(const Array &initial, const Array &counts);
    bool initialize_from_entropy(const Array &cycles, int64_t second, int64_t nonce);
    bool initialize_runtime();
    static uint64_t next_runtime_nonce();
    static void initialize_runtime_pod_with_nonce(std::array<uint32_t, 20> &out_words,
                                                  std::array<uint32_t, 4> &out_counters, uint64_t nonce);
    static void initialize_runtime_pod(std::array<uint32_t, 20> &out_words, std::array<uint32_t, 4> &out_counters);
    static bool next_pod(std::array<uint32_t, 20> &words, std::array<uint32_t, 4> &counters,
                         std::array<uint32_t, 4> &result);
    PackedInt64Array next_uint4();
    Vector4 next_fraction4();
    bool next(std::array<uint32_t, 4> &result);
    Array get_words() const;
    Array get_counters() const;
};

class NBNativeVMIDs : public RefCounted {
    GDCLASS(NBNativeVMIDs, RefCounted)
    std::vector<int32_t> table, free_ids, spawned;
    int32_t acquire_tag = 0, max_used = -1;

  protected:
    static void _bind_methods();

  public:
    void allocate(int required, int tag, bool maintain = false);
    Dictionary acquire(int count);
    bool acquire_native(int count, uint32_t *out_ids, uint32_t *out_tags, String &error);
    TypedArray<String> update(const Array &ids, const Array &kept, int output_start);
    bool update_native(const uint32_t *ids, int count, const std::vector<int> &kept, int output_start,
                       String &error);
    Ref<NBNativeVMIDs> duplicate_ids() const;
    Dictionary snapshot() const;
    TypedArray<String> restore(const Dictionary &snapshot);
    int get_acquire_tag() const {
        return acquire_tag;
    }
    Array get_free() const {
        return snapshot()["free"];
    }
    Array get_table() const {
        return snapshot()["table"];
    }
    Array get_spawned() const {
        return snapshot()["spawned"];
    }
    int get_max_used() const {
        return max_used;
    }
};

class NBNativeVMProgram : public Resource {
    GDCLASS(NBNativeVMProgram, Resource)
    Dictionary definition;

  protected:
    static void _bind_methods();

  public:
    void set_definition(const Dictionary &value) {
        definition = value.duplicate(true);
        emit_changed();
    }
    Dictionary get_definition() const {
        return definition.duplicate(true);
    }
    TypedArray<String> validate() const;
};

class NBNativeVMReaders : public RefCounted {
    GDCLASS(NBNativeVMReaders, RefCounted)
    Dictionary current, previous;
    int64_t frame_generation = 0;
    String phase = "system";
    bool raw_fields_needed = false;
    bool any_readers_registered = false;

  protected:
    static void _bind_methods();

  public:
    void begin_frame();
    void require_raw_fields() {
        raw_fields_needed = true;
        any_readers_registered = true;
    }
    bool needs_raw_fields() const {
        return raw_fields_needed;
    }
    bool has_readers() const {
        return any_readers_registered;
    }
    void publish_gpu(const String &name, const Array &particles, Dictionary emitter);
    void publish(const String &name, const Array &particles, const Ref<NBNativeVMIDs> &ids,
                 int spawned_count);
    void publish_buffer(const String &name, const Ref<NBNativeParticleBuffer> &buffer,
                         const Ref<NBNativeVMIDs> &ids, int spawned_count);
    Dictionary source(const Dictionary &binding, const String &scope) const;
    Dictionary capture(const Dictionary &bindings, const String &scope) const;
    static Dictionary bind(const Dictionary &info, const Dictionary &function);
    static Array sample(const Dictionary &binding, const Array &inputs, const Dictionary &data);
    static int index_for_id(const Dictionary &data, int id, int tag);
    Dictionary get_current() const;
    Dictionary get_previous() const;
    void set_phase(const String &value) {
        phase = value;
    }
    String get_phase() const {
        return phase;
    }
};

class NBNativeVMExecutor;
class NBNativeVMDataset;
struct NBRawPodColumns;

struct NBPlayerFastSnapshot {
    NBPlayerFastWords cur_pw;
    NBPlayerFastWords prev_pw;
    Ref<RefCounted> cur_sys_layout_keep;
    const NBNativeVMDataset *cur_sys_layout = nullptr;
    std::shared_ptr<NBRawPodColumns> cur_sys_raw;
    std::shared_ptr<NBRawPodColumns> prev_sys_raw;
    bool has_camera_props = false;
    std::array<float, 15> camera_props{};
};

struct NBPlayerFastFrame {
    const Dictionary *shared_base = nullptr;
    const Dictionary *prev_shared_base = nullptr;
    const Dictionary *inst_params = nullptr;
    const Dictionary *cur_user_lower = nullptr;
    const Dictionary *prev_user_lower = nullptr;
    const NBPlayerFastWords *cur_pw = nullptr;
    const NBPlayerFastWords *prev_pw = nullptr;
    const NBNativeVMDataset *cur_sys_layout = nullptr;
    const Array *cur_sys_floats = nullptr;
    const Array *cur_sys_ints = nullptr;
    const NBRawPodColumns *cur_sys_raw = nullptr;
    const NBNativeVMDataset *prev_sys_layout = nullptr;
    const Array *prev_sys_floats = nullptr;
    const Array *prev_sys_ints = nullptr;
    const NBRawPodColumns *prev_sys_raw = nullptr;
    uint64_t cur_sys_layout_id = 0;
    uint64_t prev_sys_layout_id = 0;
    int64_t user_params_hash = 0;
    bool has_camera_props = false;
    std::array<float, 15> camera_props{};
    std::shared_ptr<NBPlayerFastSnapshot> snapshot;
};

struct NBVMPodJob {
    const NBNativeVMExecutor *executor = nullptr;
    NBNativeVMIDs *ids = nullptr;
    NBNativeVMRandom *random = nullptr;
    Ref<NBNativeVMRandom> retained_random;
    bool use_inline_random = false;
    std::array<uint32_t, 20> inline_rand_words{};
    std::array<uint32_t, 4> inline_rand_counters{};
    Dictionary retained_input_ds;
    std::shared_ptr<const void> retained_raw_ds0;
    int count = 0;
    int temporary_count = 0;
    int register_count = 0;
    int capacity = 0;
    int ds0_offset = 0;
    bool has_camera_props = false;
    std::array<float, 15> camera_props{};
    std::vector<uint32_t> const_words;
    std::vector<uint32_t> inline_ds1_words;
    std::vector<int> in_inline_idx;
    std::vector<const uint32_t *> in_ptrs;
    std::vector<size_t> in_sizes;
    // Pure C++ POD outputs (written exclusively by worker thread):
    std::vector<std::vector<uint32_t>> out_floats;
    std::vector<std::vector<uint32_t>> out_ints;
    std::vector<int> out_indices;
    int out_count = 0;
    bool ok = true;
    const char *error_msg = nullptr;
};

class NBNativeVMExecutor : public RefCounted {
    GDCLASS(NBNativeVMExecutor, RefCounted)
    struct Instruction {
        int kind = 0, primitive = 0, dataset = 0, function = 0;
        nbvm::ScalarKernel kernel = nullptr;
        std::vector<int> inputs, outputs;
    };
    struct Binding {
        int reg = 0, base = 0, dataset = 0, component = 0;
        bool integer = false, broadcast = false;
        Variant name, type;
        String name_str, lower_name;
        StringName name_sn;
        uint8_t prefix_kind = 4; // 0=User., 1=Engine(base), 2=Emitter., 3=System., 4=Other
        bool is_user = false;
        bool literal = false, previous = false;
        uint32_t literal_word = 0;
    };
    Dictionary execute_frame(const Dictionary &parameters, const Array &datasets, int count,
                             const Ref<NBNativeVMRandom> &random, const Dictionary &id_states,
                             bool packed_output, const Dictionary *particle_defaults);
    friend class NBNativeVMParticles;
    friend class NBNativeVMSystem;
    Dictionary program, curves;
    Array interfaces;
    TypedArray<String> errors;
    std::vector<Instruction> code;
    std::vector<Binding> constants, inputs, outputs;
    std::vector<nbvm::ExternalBinding> external;
    std::vector<uint32_t> word_pool;
    Ref<RefCounted> particle_context;
    uint64_t player_reader_id = 0;
    Ref<NBNativeCollisionWorld> collision_context;
    String reader_scope;
    Dictionary system_interfaces;
    bool allow_system_interfaces = false, uses_system_interfaces = false,
         has_parameter_dependent_externals = false, registers_verified = false;
    int cached_set_count = 0, cached_temp_count = 0, cached_reg_count = 0;
    int64_t cached_batch_available = 0, cached_batch_loop_bytes = 0;
    bool cached_has_random = false, cached_uses_ids = false, cached_pod_safe = false;
    int chunk_capacity_fast(int count) const {
        if (count < 0 || cached_batch_available <= 0)
            return 0;
        int64_t loops = std::max<int64_t>((int64_t(count) + 3) >> 2, 1);
        int64_t total = ((loops + 3) & ~int64_t(3)) * cached_batch_loop_bytes;
        int64_t chunks = cached_batch_available < total
                             ? (total + cached_batch_available - 1) / cached_batch_available
                             : 1;
        return int(((loops + chunks - 1) / chunks) * 4);
    }
    uint64_t cached_sys_layout_id = 0;
    std::vector<int32_t> cached_sys_slots;
    struct FastConstSlot {
        enum Kind : uint8_t {
            Literal = 0,
            EmitterField = 1,
            SysSlot = 2,
            SharedBase = 3,
            UserParam = 4,
            BakedDefault = 5,
            PlayerWord = 6,
        };
        Kind kind = SharedBase;
        uint8_t field_id = 0;
        int32_t sys_slot = -1;
    };
    uint64_t fast_plan_sys_id = 0;
    String fast_plan_prefix;
    std::vector<FastConstSlot> fast_const_plan;
    bool fast_plan_built = false;
    bool fast_plan_pure_pod = false;
    bool fast_plan_has_user_slots = false;
    bool fast_plan_user_valid = false;
    int64_t fast_plan_user_hash = 0;
    std::vector<uint32_t> fast_plan_user_words;
    double last_execute_usec = 0;
    int64_t executions = 0;
    bool last_output_packed = false;
    bool bind_external(const Dictionary &parameters);

  protected:
    static void _bind_methods();

  public:
    void set_system_interfaces(const Dictionary &state) {
        allow_system_interfaces = true;
        system_interfaces = state;
    }
    bool has_system_interfaces() const { return uses_system_interfaces; }
    static TypedArray<String> validate_program(const Dictionary &source);
    static int chunk_capacity(const Dictionary &source, int count);
    static Variant parameter_component(const Dictionary &row, const Dictionary &parameters);
    static Dictionary curve_table(const Dictionary &source, const Array &interfaces,
                                  const Dictionary &parameters = Dictionary());
    static Array sample_curve(const Dictionary &curve, double time);
    static TypedArray<String> curve_parameter_names(const Dictionary &info, const String &owner = "");
    TypedArray<String> configure(const Dictionary &source, const Array &data_interfaces = Array(),
                                 const Dictionary &parameters = Dictionary());
    TypedArray<String> update_user_curves(const Dictionary &parameters);
    Dictionary execute(const Dictionary &parameters, const Array &datasets, int count,
                       const Ref<NBNativeVMRandom> &random = Ref<NBNativeVMRandom>(),
                       const Dictionary &id_states = Dictionary(), bool packed_output = false);
    Dictionary get_program() const {
        return program.duplicate(true);
    }
    const Dictionary &source_program() const {
        return program;
    }
    Dictionary get_curves() const {
        return curves.duplicate(true);
    }
    Array get_interfaces() const {
        return interfaces.duplicate(true);
    }
    TypedArray<String> get_errors() const {
        return errors.duplicate();
    }
    void register_reader_fields(const Ref<RefCounted> &value) const {
        Ref<NBNativeVMReaders> readers = value;
        if (readers.is_valid())
            for (const auto &binding : external)
                if (binding.kind == nbvm::ExternalBinding::Reader)
                    readers->require_raw_fields();
    }
    bool is_parallel_safe() const {
        for (const auto &binding : external) {
            if (binding.kind == nbvm::ExternalBinding::Reader ||
                binding.kind == nbvm::ExternalBinding::Collision ||
                binding.writes_system_state())
                return false;
        }
        return true;
    }
    bool is_pod_parallel_safe() const {
        return cached_pod_safe && !program.is_empty() && errors.is_empty();
    }
    void bake_default_constants(const Dictionary &defaults, std::vector<uint32_t> &out_words,
                                std::vector<uint8_t> &out_has) const;
    bool prepare_pod_job(NBVMPodJob &job, const Dictionary &parameters, const Dictionary &ds0, int count,
                         int ds0_offset, const Ref<NBNativeVMRandom> &random, NBNativeVMIDs *ids_ptr,
                         const Dictionary *particle_defaults, String &out_error,
                         const std::vector<uint32_t> *baked_default_words = nullptr,
                         const std::vector<uint8_t> *baked_has_default = nullptr,
                         const std::vector<uint32_t> *ds1_inline_words = nullptr,
                         const std::shared_ptr<NBRawPodColumns> *raw_ds0 = nullptr);
    bool prepare_pod_job_fast(NBVMPodJob &job, const NBPlayerFastFrame &pf, const NBEmitterFastFrame &cur_ef,
                              const NBEmitterFastFrame &prev_ef, const String &emitter_prefix,
                              const Array &sys_aliases, const Dictionary &ds0, int count, int ds0_offset,
                              const Ref<NBNativeVMRandom> &random, NBNativeVMIDs *ids_ptr,
                              const Dictionary *particle_defaults, String &out_error,
                              const std::vector<uint32_t> *baked_default_words,
                              const std::vector<uint8_t> *baked_has_default,
                              const std::shared_ptr<NBRawPodColumns> *raw_ds0 = nullptr);
    bool is_pure_pod_fast_plan(uint64_t sys_layout_id, const String &prefix, int64_t user_hash) const {
        return fast_plan_built && fast_plan_pure_pod && fast_const_plan.size() == constants.size() &&
               fast_plan_sys_id == sys_layout_id && fast_plan_prefix == prefix &&
               (!fast_plan_has_user_slots || (fast_plan_user_valid && fast_plan_user_hash == user_hash));
    }
    bool has_random_instructions() const { return cached_has_random; }
    bool prepare_pod_job_pure_worker(NBVMPodJob &job, const NBPlayerFastSnapshot &snap,
                                     const NBEmitterFastFrame &cur_ef, const NBEmitterFastFrame &prev_ef, int count,
                                     NBNativeVMIDs *ids_ptr, const std::vector<uint32_t> *baked_default_words,
                                     const std::vector<uint8_t> *baked_has_default,
                                     const std::shared_ptr<NBRawPodColumns> *raw_ds0 = nullptr,
                                     uint64_t pre_rng_nonce = UINT64_MAX) const;
    static bool bind_batch_state(NBVMPodJob &job, const Dictionary &record);
    static void run_pod_job(NBVMPodJob &job);
    static Dictionary build_pod_output_dataset(const std::vector<std::vector<uint32_t>> &floats,
                                               const std::vector<std::vector<uint32_t>> &ints);
    void set_particle_context(const Ref<RefCounted> &value) {
        player_reader_id = 0;
        particle_context = value;
        register_reader_fields(value);
    }
    void bind_player_readers(const Ref<NBNativeVMReaders> &readers) {
        // The player owns its readers. A published buffer retains its projector
        // and executor, so retaining the readers here would close a cycle.
        particle_context.unref();
        player_reader_id = readers.is_valid() ? readers->get_instance_id() : 0;
        register_reader_fields(readers);
    }
    Ref<RefCounted> get_particle_context() const {
        if (player_reader_id)
            return Ref<RefCounted>(Object::cast_to<NBNativeVMReaders>(ObjectDB::get_instance(player_reader_id)));
        return particle_context;
    }
    void set_collision_context(const Ref<NBNativeCollisionWorld> &value) {
        collision_context = value;
    }
    Ref<NBNativeCollisionWorld> get_collision_context() const {
        return collision_context;
    }
    void set_reader_scope(const String &value) {
        reader_scope = value;
    }
    String get_reader_scope() const {
        return reader_scope;
    }
    Dictionary get_statistics() const;
    static void clear_cache();
};
} // namespace godot
