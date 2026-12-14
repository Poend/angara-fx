#pragma once
#include "particle_view.h"
#include "vm_program.h"
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <vector>

namespace godot {
class NBNativeParticleBuffer;
struct NBRawPodColumns;
class NBNativeVMDataset : public RefCounted {
    GDCLASS(NBNativeVMDataset, RefCounted)
    struct VariableSlot {
        String name;
        String type;
        Variant name_key;
        int float32_start = 0, float32_components = 0;
        int int32_start = 0, int32_components = 0;
    };
    Dictionary variables, columns;
    std::vector<VariableSlot> compiled_variables;
    HashMap<StringName, size_t> slot_by_name;
    TypedArray<String> errors;

  protected:
    static void _bind_methods();

  public:
    TypedArray<String> configure(const Variant &layout);
    Dictionary pack(const Dictionary &values, const Array &bindings, int dataset_index) const;
    Dictionary unpack(const Dictionary &dataset, int lane = 0) const;
    Dictionary unpack_flat(const Dictionary &dataset, int lane = 0) const;
    bool read_flat_value(const Dictionary &dataset, const String &name, Variant &out, int lane = 0) const;
    int32_t find_slot(const String &name) const;
    int32_t find_slot_sn(const StringName &name) const;
    bool read_flat_by_slot(const Array &floats, const Array &ints, int32_t slot_idx, Variant &out, int lane = 0) const;
    bool read_flat_by_slot_raw(const NBRawPodColumns &raw, int32_t slot_idx, Variant &out, int lane = 0) const;
    bool read_flat_word_by_slot(const Array &floats, const Array &ints, int32_t slot_idx, int component,
                                bool is_int, uint32_t &out_word, int lane = 0) const;
    bool read_flat_word_raw(const NBRawPodColumns &raw, int32_t slot_idx, int component, bool is_int,
                            uint32_t &out_word, int lane = 0) const;
    Array variable_names() const;
    bool read_spawn_event(const Dictionary &dataset, const String &name, Dictionary &event, int64_t order,
                          String &error, int lane = 0) const;
    bool read_spawn_event_pod(const Array &floats, const Array &ints, int32_t slot_idx, int &out_count,
                              double &out_start_dt, double &out_interval, int &out_group, String &error,
                              int lane = 0) const;
    bool read_spawn_event_raw(const NBRawPodColumns &raw, int32_t slot_idx, int &out_count,
                              double &out_start_dt, double &out_interval, int &out_group, String &error,
                              int lane = 0) const;
    bool write_spawn_event_raw(NBRawPodColumns &raw, int32_t slot_idx, int count, double start_dt,
                               double interval, int group, int lane = 0) const;
    bool write_spawn_event_pod(Array floats, Array ints, int32_t slot_idx, int count, double start_dt,
                               double interval, int group, int lane = 0) const;
    static Dictionary components(const Variant &value, const Dictionary &row);
    static Variant value(const Dictionary &raw);
    Dictionary get_variables() const {
        return variables;
    }
    Dictionary get_columns() const {
        return columns;
    }
    TypedArray<String> get_errors() const {
        return errors;
    }
};
class NBNativeVMParticles : public RefCounted {
    GDCLASS(NBNativeVMParticles, RefCounted)
    struct CompiledViewField {
        String name;
        String source_type;
        int width = 0;
        bool integer = false;
        int kind = 0; // 0=other, 1=bool, 2=color, 3=quat
        int f_start = 0, f_count = 0, i_start = 0, i_count = 0;
        Variant attr_var;
        StringName attr_key;
        Variant field_var;
        StringName field_key;
        bool has_field = false;
        uint8_t special = 0; // 1=UVScale, 2=SpriteRotation, 3=DynamicMaterialParameter*
    };
    Ref<NBNativeVMExecutor> executor;
    Array variables;
    Dictionary columns, event_layouts, external_defaults, last_execution;
    std::vector<int> dataset0_float_inputs, dataset0_int_inputs;
    std::vector<CompiledViewField> compiled_view_fields;
    std::vector<uint32_t> default_const_words;
    std::vector<uint8_t> has_default_const;
    bool ready = false, capture_execution = false;
    uint64_t layout_revision = 0;
    Dictionary execute_dataset(const Dictionary &dataset, const Array &templates, const Dictionary &current,
                               const Dictionary &previous, const Ref<NBNativeVMRandom> &random,
                               const Dictionary &event_inputs, const Ref<NBNativeVMIDs> &ids, int offset,
                               const Ref<NBNativeParticleBuffer> &resident);

  protected:
    static void _bind_methods();

  public:
    static Ref<NBNativeParticleView> create_view(const Dictionary &dataset, const Array &metadata,
                                                 const Array &layout, const PackedInt32Array &indices,
                                                 const PackedInt32Array &counts,
                                                 bool metadata_has_attributes = true);
    Ref<NBNativeParticleView> create_view_compiled(const Dictionary &dataset, const Array &metadata,
                                                   const PackedInt32Array &indices,
                                                   const PackedInt32Array &counts,
                                                   bool metadata_has_attributes = true) const;
    Ref<NBNativeParticleView> create_view_compiled_raw(const std::shared_ptr<NBRawPodColumns> &raw_cols,
                                                       const Array &metadata,
                                                       const PackedInt32Array &indices,
                                                       const PackedInt32Array &counts,
                                                       bool metadata_has_attributes = true,
                                                       const Ref<NBNativeParticleView> &reuse = Ref<NBNativeParticleView>()) const;
    NBNativeVMParticles();
    uint64_t get_layout_revision() const {
        return layout_revision;
    }
    const Array &source_layout() const {
        return variables;
    }
    TypedArray<String> configure(const Dictionary &program, const Array &interfaces = Array(),
                                 const Dictionary &parameters = Dictionary(),
                                 const Dictionary &contract = Dictionary());
    Dictionary pack(const Array &particles, bool packed_columns = false) const;
    Dictionary import_buffer(const Array &particles);
    Dictionary import_full_buffer(const Array &particles);
    Dictionary run_buffer(const Ref<NBNativeParticleBuffer> &buffer, const Dictionary &current,
                          const Dictionary &previous,
                          const Ref<NBNativeVMRandom> &random = Ref<NBNativeVMRandom>(),
                          const Dictionary &event_inputs = Dictionary(),
                          const Ref<NBNativeVMIDs> &ids = Ref<NBNativeVMIDs>(), int offset = 0);
    Dictionary run_fast_spawn(int count, const Dictionary &default_meta, const Dictionary &current,
                              const Dictionary &previous,
                              const Ref<NBNativeVMRandom> &random = Ref<NBNativeVMRandom>(),
                              const Dictionary &event_inputs = Dictionary(),
                              const Ref<NBNativeVMIDs> &ids = Ref<NBNativeVMIDs>(), int offset = 0);
    static Dictionary build_fast_spawn_meta(const Dictionary &emitter, const Ref<NBNativeVMParticles> &adapter);
    bool has_dataset0_inputs() const {
        return !dataset0_float_inputs.empty() || !dataset0_int_inputs.empty();
    }
    bool has_variable_named(const String &name) const {
        for (const auto &cf : compiled_view_fields)
            if (cf.name == name)
                return true;
        return false;
    }
    Dictionary unpack(const Dictionary &dataset, const Array &templates, const Array &kept,
                      bool include_raw_fields = true) const;
    static Dictionary project_dataset(const Dictionary &dataset, const Array &templates, const Array &kept,
                                      const Array &layout, bool include_raw_fields,
                                      bool deep_metadata = false,
                                      const PackedInt32Array &update_indices = PackedInt32Array(),
                                      const PackedInt32Array &update_counts = PackedInt32Array());
    Dictionary run(const Array &particles, const Dictionary &current, const Dictionary &previous,
                   const Ref<NBNativeVMRandom> &random = Ref<NBNativeVMRandom>(),
                   const Dictionary &event_inputs = Dictionary(),
                   const Ref<NBNativeVMIDs> &ids = Ref<NBNativeVMIDs>(), int offset = 0);
    static Dictionary parameter_values(const Dictionary &values);
    static Dictionary type_table();
    static Array existing_particles(const Array &particles);
    static void clear_spawn_flags(const Array &particles);
    static Dictionary append_spawn_templates(Dictionary emitter, int count, double time, double delta,
                                             double start_dt, double interval,
                                             const Transform3D &source_start, const Transform3D &source_end);
    static void project_field(Dictionary particle, const Dictionary &row, const Dictionary &raw);
    Ref<NBNativeVMExecutor> get_executor() const {
        return executor;
    }
    Array get_variables() const {
        return variables;
    }
    Dictionary get_columns() const {
        return columns;
    }
    Dictionary get_event_layouts() const {
        return event_layouts;
    }
    bool get_ready() const {
        return ready;
    }
    void set_capture_execution(bool v) {
        capture_execution = v;
    }
    bool get_capture_execution() const {
        return capture_execution;
    }
    bool is_parallel_safe() const {
        if (!ready || capture_execution || executor.is_null() || !executor->is_parallel_safe())
            return false;
        Dictionary ins = event_layouts.get("inputs", Dictionary());
        Dictionary outs = event_layouts.get("outputs", Dictionary());
        return ins.is_empty() && outs.is_empty();
    }
    bool is_pod_parallel_safe() const {
        if (!ready || capture_execution || executor.is_null() || !executor->is_pod_parallel_safe())
            return false;
        Dictionary ins = event_layouts.get("inputs", Dictionary());
        Dictionary outs = event_layouts.get("outputs", Dictionary());
        return ins.is_empty() && outs.is_empty();
    }
    const Dictionary &get_external_defaults() const {
        return external_defaults;
    }
    const std::vector<uint32_t> &get_default_const_words() const {
        return default_const_words;
    }
    const std::vector<uint8_t> &get_has_default_const() const {
        return has_default_const;
    }
    Dictionary get_last_execution() const {
        return last_execution;
    }
};
class NBNativeVMSystem : public RefCounted {
    GDCLASS(NBNativeVMSystem, RefCounted)
    struct DS1PlanEntry {
        String name;
        bool is_user = false;
        bool integer = false;
        int var_comp = 0;
        int expected_comps = 0;
        int input_index = 0;
        uint32_t base_word = 0;
        bool has_base = false;
    };
    Dictionary stages, previous_parameters, last_execution, interface_state;
    mutable Dictionary state, packed_state, cached_flat_values;
    std::shared_ptr<NBRawPodColumns> raw_state, prev_raw_state;
    mutable bool packed_state_dirty = false;
    mutable uint64_t flat_cache_epoch = 0;
    uint64_t step_epoch = 0;
    mutable bool state_dirty = false;
    bool ready = false, capture_execution = false;
    Ref<NBNativeVMExecutor> update_executor;
    Dictionary update_defaults;
    std::vector<uint32_t> update_default_const_words;
    std::vector<uint8_t> update_has_default_const;
    std::vector<DS1PlanEntry> update_ds1_plan;
    bool update_pod_ready = false;
    void ensure_packed_state() const;
    void ensure_state_unpacked() const;

  protected:
    static void _bind_methods();

  public:
    TypedArray<String> configure(const Dictionary &contracts, const Dictionary &parameters = Dictionary());
    void reset_state();
    Dictionary run(const String &stage, const Dictionary &parameters, const Dictionary &instance_inputs);
    Dictionary run_for_step(const String &stage, const Dictionary &parameters, const Dictionary &instance_inputs,
                            bool copy_state = false);
    bool is_update_pod_safe() const {
        return update_pod_ready && !capture_execution && (raw_state != nullptr || !packed_state.is_empty()) &&
               update_executor.is_valid();
    }
    bool prepare_update_pod(NBVMPodJob &out_job, const Dictionary &parameters, String &out_error);
    bool commit_update_pod(NBVMPodJob &job, const Dictionary &parameters, TypedArray<String> &out_errors);
    Dictionary flat_values() const;
    Dictionary flat_values_cached() const;
    bool read_packed_value(const String &name, Variant &out) const;
    Dictionary get_packed_state() const {
        ensure_packed_state();
        return packed_state;
    }
    const std::shared_ptr<NBRawPodColumns> &get_raw_state() const { return raw_state; }
    const std::shared_ptr<NBRawPodColumns> &get_prev_raw_state() const { return prev_raw_state; }
    Ref<NBNativeVMDataset> get_update_layout() const;
    Array variable_names() const;
    Dictionary spawn_events(const Array &names) const;
    Dictionary get_stages() const {
        return stages;
    }
    Dictionary get_state() const {
        ensure_state_unpacked();
        // Scripts can edit the returned dictionary before the next tick.
        packed_state = Dictionary();
        const_cast<NBNativeVMSystem *>(this)->raw_state.reset();
        const_cast<NBNativeVMSystem *>(this)->prev_raw_state.reset();
        packed_state_dirty = false;
        return state;
    }
    Dictionary get_interface_state() const { return interface_state.duplicate(true); }
    Variant interface_value(const String &key) const { return interface_state.get(key, Variant()); }
    bool get_ready() const {
        return ready;
    }
    void set_capture_execution(bool v) {
        capture_execution = v;
    }
    bool get_capture_execution() const {
        return capture_execution;
    }
    Dictionary get_last_execution() const {
        return last_execution;
    }
};
class NBNativeVMParameters : public RefCounted {
    GDCLASS(NBNativeVMParameters, RefCounted)
  protected:
    static void _bind_methods();

  public:
    struct OwnerValues {
        Transform3D owner, previous_owner;
        double delta = 0.;
        std::vector<std::pair<Variant, Variant>> fields;
        bool valid = false;
    };
    static OwnerValues owner_frame(const Transform3D &owner, const Transform3D &previous_owner, double delta);
    static void apply_owner_frame(Dictionary &target, const OwnerValues &owner_values, int total_spawned);
    static Array matrix(const Transform3D &value);
    static Dictionary frame(const Dictionary &context, const Transform3D &owner,
                            const Transform3D &previous_owner, double delta, int total_spawned);
    static Dictionary spawn(const Dictionary &frame, const String &emitter_name, int total, int count,
                            double interval, double start, int group);
};
} // namespace godot
