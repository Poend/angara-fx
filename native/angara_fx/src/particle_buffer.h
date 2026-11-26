#pragma once
#include "particle_view.h"
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <memory>
#include <vector>
#include <cstdint>

namespace godot {
class NBNativeVMParticles;
struct NBRawPodColumns {
    std::vector<std::vector<uint32_t>> floats;
    std::vector<std::vector<uint32_t>> ints;
};
// Explicit simulation state. Snapshots are projections, never authoritative inputs.
// Stored columns use the exported Niagara layout, including custom attributes.
class NBNativeParticleBuffer : public RefCounted {
    GDCLASS(NBNativeParticleBuffer, RefCounted)
    Array variables, templates;
    mutable Dictionary dataset;
    std::shared_ptr<NBRawPodColumns> raw_columns;
    mutable bool dataset_materialized = true;
    // Metadata dictionaries remain immutable between projections. Negative
    // sidecar entries retain the template's original keys during mixed appends.
    PackedInt32Array update_indices, update_counts;
    Ref<NBNativeVMParticles> projector;
    uint64_t layout_revision = 0;
    bool has_metadata_attributes = true;
    bool uniform_metadata = false;
    mutable Ref<NBNativeParticleView> cached_view;
    void ensure_dataset_materialized() const;

  protected:
    static void _bind_methods();

  public:
    void initialize(const Ref<NBNativeVMParticles> &adapter, const Dictionary &data, const Array &metadata,
                    bool import_metadata = false, bool metadata_has_attrs = true);
    void initialize_pod(const Ref<NBNativeVMParticles> &adapter, std::vector<std::vector<uint32_t>> &&floats,
                        std::vector<std::vector<uint32_t>> &&ints, const Array &metadata,
                        bool metadata_has_attrs = true);
    void prime_view(const Ref<NBNativeParticleView> &reusable_view);
    Ref<NBNativeParticleView> take_cached_view() {
        Ref<NBNativeParticleView> v = cached_view;
        cached_view.unref();
        return v;
    }
    bool has_raw_pod_for(const Ref<NBNativeVMParticles> &adapter) const;
    const std::shared_ptr<NBRawPodColumns> &get_raw_columns() const { return raw_columns; }
    bool metadata_has_attributes() const { return has_metadata_attributes; }
    bool is_uniform_metadata() const { return uniform_metadata; }
    void set_uniform_metadata(bool v) { uniform_metadata = v; }
    Dictionary input_for(const Ref<NBNativeVMParticles> &adapter, const Array &bindings) const;
    Dictionary snapshot(bool include_raw_fields = true) const;
    Array metadata_rows() const;
    Ref<NBNativeParticleView> get_view() const;
    TypedArray<String> append(const Ref<NBNativeParticleBuffer> &other);
    Ref<NBNativeParticleBuffer> duplicate_buffer() const;
    int64_t get_count() const {
        return templates.size();
    }
    const Array &metadata() const {
        return templates;
    }
    void prepare_tick_metadata();
    void inherit_tick_metadata(const Ref<NBNativeParticleBuffer> &source, const Array &kept);
    void inherit_tick_metadata_native(const Ref<NBNativeParticleBuffer> &source, const std::vector<int> &kept,
                                      int spawned_count);
    void set_tick_metadata_from_kept(int existing_count, const std::vector<int> &kept, int spawned_count);
    void clear_pod();
    static bool build_append_column_map(const Ref<NBNativeVMParticles> &left,
                                        const Ref<NBNativeVMParticles> &right,
                                        std::vector<int> &out_float_map, std::vector<int> &out_int_map);
    Dictionary get_statistics() const;
};
} // namespace godot
