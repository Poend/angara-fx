#include "particle_buffer.h"
#include "vm_datasets.h"
#include "vm_columns.h"
#include <godot_cpp/core/class_db.hpp>
#include <cstring>
#include <unordered_map>

namespace godot {
namespace {
// The two programs may store the same attribute at different offsets.
struct ColumnLayout {
    struct Field {
        Variant name, type;
        int64_t start, count;
    };
    std::vector<Field> fields;
    Dictionary by_name;
    ColumnLayout(const Array &layout, const String &type) {
        const Variant start_key = type + String("_start"), count_key = type + String("_components");
        const Variant name_key = String("name"), type_key = String("type");
        fields.reserve(layout.size());
        for (int64_t i = 0; i < layout.size(); ++i) {
            Dictionary row = layout[i];
            Field field{row.get(name_key, ""), row.get(type_key, ""), row.get(start_key, 0), row.get(count_key, 0)};
            if (!by_name.has(field.name)) by_name[field.name] = i;
            fields.push_back(std::move(field));
        }
    }
    const Field *at(int index) const {
        for (const auto &field : fields)
            if (index >= field.start && index - field.start < field.count) return &field;
        return nullptr;
    }
    Variant column(const Array &columns, const Field &target, int component) const {
        const int64_t slot = by_name.get(target.name, -1);
        if (slot < 0) return Variant();
        const auto &source = fields[size_t(slot)];
        if (source.type != target.type || component >= source.count) return Variant();
        const int64_t index = source.start + component;
        return index >= 0 && index < columns.size() ? columns[index] : Variant();
    }
};
Array metadata_only(const Array &particles, const Array &variables, bool &out_has_attributes) {
    out_has_attributes = false;
    Array result;
    result.resize(particles.size());
    if (particles.is_empty())
        return result;
    std::vector<Variant> attribute_names;
    bool names_built = false;
    const Variant vm_fields_key = String("_vm_fields");
    const Variant attributes_key = String("attributes");
    for (int n = 0; n < particles.size(); ++n) {
        Dictionary src = particles[n];
        Dictionary particle;
        Array keys = src.keys();
        for (int k = 0; k < keys.size(); ++k) {
            const Variant &key = keys[k];
            if (key == vm_fields_key)
                continue;
            Variant val = src[key];
            if (key == attributes_key) {
                Dictionary attributes = val.get_type() == Variant::DICTIONARY ? Dictionary(val) : Dictionary();
                if (attributes.is_empty()) {
                    particle[key] = Dictionary();
                } else {
                    if (!names_built) {
                        attribute_names.reserve(variables.size());
                        for (int v = 0; v < variables.size(); ++v) {
                            Dictionary row = variables[v];
                            attribute_names.push_back(String("Particles.") + String(row["name"]));
                        }
                        names_built = true;
                    }
                    Dictionary clean = attributes.duplicate(true);
                    for (const Variant &name : attribute_names)
                        clean.erase(name);
                    if (!clean.is_empty())
                        out_has_attributes = true;
                    particle[key] = clean;
                }
                continue;
            }
            if (val.get_type() == Variant::DICTIONARY) {
                Dictionary d = val;
                particle[key] = d.is_empty() ? Dictionary() : d.duplicate(true);
            } else if (val.get_type() == Variant::ARRAY) {
                Array a = val;
                particle[key] = a.is_empty() ? Array() : a.duplicate(true);
            } else {
                particle[key] = val;
            }
        }
        if (!particle.has(attributes_key))
            particle[attributes_key] = Dictionary();
        result[n] = particle;
    }
    return result;
}
struct AppendColumnMapKey {
    uint64_t left_id = 0, left_rev = 0, right_id = 0, right_rev = 0;
    bool operator==(const AppendColumnMapKey &o) const {
        return left_id == o.left_id && left_rev == o.left_rev && right_id == o.right_id && right_rev == o.right_rev;
    }
};
struct AppendColumnMapHash {
    size_t operator()(const AppendColumnMapKey &k) const {
        size_t h = std::hash<uint64_t>()(k.left_id);
        h ^= std::hash<uint64_t>()(k.left_rev) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        h ^= std::hash<uint64_t>()(k.right_id) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        h ^= std::hash<uint64_t>()(k.right_rev) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        return h;
    }
};
struct AppendColumnMap {
    // -2 = unused slot in left (keep source[index]), -1 = incompatible/missing, >=0 = right column index
    std::vector<int> float_map, int_map;
};
} // namespace
void NBNativeParticleBuffer::_bind_methods() {
    ClassDB::bind_method(D_METHOD("snapshot", "include_raw_fields"), &NBNativeParticleBuffer::snapshot,
                         DEFVAL(true));
    ClassDB::bind_method(D_METHOD("metadata_rows"),&NBNativeParticleBuffer::metadata_rows);
    ClassDB::bind_method(D_METHOD("append", "other"), &NBNativeParticleBuffer::append);
    ClassDB::bind_method(D_METHOD("get_view"), &NBNativeParticleBuffer::get_view);
    ClassDB::bind_method(D_METHOD("duplicate_buffer"), &NBNativeParticleBuffer::duplicate_buffer);
    ClassDB::bind_method(D_METHOD("get_count"), &NBNativeParticleBuffer::get_count);
    ClassDB::bind_method(D_METHOD("get_statistics"), &NBNativeParticleBuffer::get_statistics);
    ClassDB::bind_method(D_METHOD("prepare_tick_metadata"), &NBNativeParticleBuffer::prepare_tick_metadata);
}
void NBNativeParticleBuffer::ensure_dataset_materialized() const {
    if (dataset_materialized)
        return;
    if (raw_columns) {
        dataset = NBNativeVMExecutor::build_pod_output_dataset(raw_columns->floats, raw_columns->ints);
    } else {
        dataset = Dictionary();
    }
    dataset_materialized = true;
}
void NBNativeParticleBuffer::initialize(const Ref<NBNativeVMParticles> &adapter, const Dictionary &data,
                                        const Array &metadata, bool import_metadata, bool metadata_has_attrs) {
    cached_view.unref();
    raw_columns.reset();
    projector = adapter;
    variables = adapter->source_layout();
    layout_revision = adapter->get_layout_revision();
    dataset = data;
    dataset_materialized = true;
    if (import_metadata) {
        bool has_attrs = false;
        templates = metadata_only(metadata, variables, has_attrs);
        has_metadata_attributes = has_attrs;
    } else {
        templates = metadata;
        has_metadata_attributes = metadata_has_attrs && !metadata.is_empty();
    }
    uniform_metadata = false;
    update_indices.clear();
    update_counts.clear();
}
void NBNativeParticleBuffer::initialize_pod(const Ref<NBNativeVMParticles> &adapter,
                                            std::vector<std::vector<uint32_t>> &&floats,
                                            std::vector<std::vector<uint32_t>> &&ints,
                                            const Array &metadata, bool metadata_has_attrs) {
    cached_view.unref();
    projector = adapter;
    variables = adapter->source_layout();
    layout_revision = adapter->get_layout_revision();
    auto cols = std::make_shared<NBRawPodColumns>();
    cols->floats = std::move(floats);
    cols->ints = std::move(ints);
    raw_columns = std::move(cols);
    dataset = Dictionary();
    dataset_materialized = false;
    templates = metadata;
    has_metadata_attributes = metadata_has_attrs && !metadata.is_empty();
    uniform_metadata = false;
    update_indices.clear();
    update_counts.clear();
}
void NBNativeParticleBuffer::prime_view(const Ref<NBNativeParticleView> &reusable_view) {
    if (reusable_view.is_null() || !raw_columns || projector.is_null() || !projector->get_ready() ||
        templates.is_empty()) {
        return;
    }
    cached_view = projector->create_view_compiled_raw(raw_columns, templates, update_indices, update_counts,
                                                      has_metadata_attributes, reusable_view);
}
bool NBNativeParticleBuffer::has_raw_pod_for(const Ref<NBNativeVMParticles> &adapter) const {
    return raw_columns != nullptr && projector == adapter && adapter.is_valid() &&
           layout_revision == adapter->get_layout_revision();
}
Dictionary NBNativeParticleBuffer::input_for(const Ref<NBNativeVMParticles> &adapter,
                                             const Array &bindings) const {
    ensure_dataset_materialized();
    Dictionary result, mapped;
    TypedArray<String> errors;
    result["errors"] = errors;
    if (projector == adapter && layout_revision == adapter->get_layout_revision()) {
        // A normal update consumes the same persisted schema it just wrote.
        // Retain columns directly; the executor still checks types and lengths.
        result["dataset"] = dataset;
        return result;
    }
    const Array &layout = adapter->source_layout();
    const ColumnLayout target_floats(layout, "float32"), target_ints(layout, "int32");
    const ColumnLayout source_floats(variables, "float32"), source_ints(variables, "int32");
    const Array float_columns = dataset.get("float32", Array()), int_columns = dataset.get("int32", Array());
    mapped["float32"] = Array();
    mapped["int32"] = Array();
    result["errors"] = errors;
    result["dataset"] = mapped;
    for (int n = 0; n < bindings.size(); ++n) {
        Dictionary binding = bindings[n];
        if (int64_t(binding.get("dataset", 0)) != 0)
            continue;
        String type = binding.get("type", "");
        int index = binding.get("component", -1);
        const bool integer = type == "int32";
        const ColumnLayout &target = integer ? target_ints : target_floats;
        const ColumnLayout &source = integer ? source_ints : source_floats;
        const auto *field = target.at(index);
        Variant column;
        if (field && (integer || type == "float32"))
            column = source.column(integer ? int_columns : float_columns, *field, index - int(field->start));
        nbvm::ColumnView view(column);
        if (!field || (!integer && type != "float32") || view.size != templates.size()) {
            errors.append("Resident particle buffer lacks compatible input: " +
                          (field ? String(field->name) : String("?")) + "/" + type);
            return result;
        }
        Array output = mapped[type];
        while (output.size() <= index)
            output.append(Array());
        output[index] = column;
    }
    return result;
}
Dictionary NBNativeParticleBuffer::snapshot(bool include_raw_fields) const {
    if (projector.is_null()) {
        Dictionary result;
        TypedArray<String> errors;
        if (!templates.is_empty())
            errors.append("Uninitialized resident particle buffer.");
        result["errors"] = errors;
        result["particles"] = Array();
        return result;
    }
    ensure_dataset_materialized();
    Array kept;
    kept.resize(templates.size());
    for (int i = 0; i < templates.size(); ++i)
        kept[i] = i;
    return NBNativeVMParticles::project_dataset(dataset, templates, kept, variables, include_raw_fields, true,
                                                update_indices, update_counts);
}
Ref<NBNativeParticleView> NBNativeParticleBuffer::get_view() const {
    if (cached_view.is_valid()) return cached_view;
    if (projector.is_valid() && projector->get_ready()) {
        if (raw_columns) {
            cached_view = projector->create_view_compiled_raw(raw_columns, templates, update_indices, update_counts,
                                                              has_metadata_attributes);
            if (cached_view.is_valid())
                return cached_view;
        }
        ensure_dataset_materialized();
        cached_view = projector->create_view_compiled(dataset, templates, update_indices, update_counts,
                                                      has_metadata_attributes);
        return cached_view;
    }
    ensure_dataset_materialized();
    cached_view = NBNativeVMParticles::create_view(dataset, templates, variables, update_indices, update_counts,
                                                   has_metadata_attributes);
    if (projector.is_null() && !templates.is_empty()) cached_view->add_error("Uninitialized resident particle buffer.");
    return cached_view;
}
Array NBNativeParticleBuffer::metadata_rows() const {
    Array result;result.resize(templates.size());
    auto view=get_view();int64_t id=view->field_handle("id");
    const Variant id_key=String("id");
    for(int64_t i=0;i<templates.size();++i) {
        Dictionary row;row[id_key]=view->read(id,i);result[i]=row;
    }
    return result;
}
void NBNativeParticleBuffer::prepare_tick_metadata() {
    cached_view.unref();
    int64_t count = templates.size();
    update_indices.resize(count);
    update_counts.resize(count);
    int32_t *indices = update_indices.ptrw(), *counts = update_counts.ptrw();
    for (int64_t i = 0; i < count; ++i) {
        indices[i] = int32_t(i);
        counts[i] = int32_t(count);
    }
}
void NBNativeParticleBuffer::inherit_tick_metadata(const Ref<NBNativeParticleBuffer> &source,
                                                   const Array &kept) {
    cached_view.unref();
    if (source->update_indices.is_empty())
        return;
    PackedInt32Array source_indices = source->update_indices, source_counts = source->update_counts;
    update_indices.resize(kept.size());
    update_counts.resize(kept.size());
    int32_t *indices = update_indices.ptrw(), *counts = update_counts.ptrw();
    for (int64_t i = 0; i < kept.size(); ++i) {
        int64_t original = kept[i];
        indices[i] = source_indices[original];
        counts[i] = source_counts[original];
    }
}
void NBNativeParticleBuffer::inherit_tick_metadata_native(const Ref<NBNativeParticleBuffer> &source,
                                                          const std::vector<int> &kept, int spawned_count) {
    cached_view.unref();
    if (source.is_null() || source->update_indices.is_empty())
        return;
    const int64_t kept_n = int64_t(kept.size());
    const int64_t total_n = kept_n + int64_t(spawned_count);
    const int32_t *src_idx = source->update_indices.ptr();
    const int32_t *src_cnt = source->update_counts.ptr();
    update_indices.resize(total_n);
    update_counts.resize(total_n);
    int32_t *dst_idx = update_indices.ptrw();
    int32_t *dst_cnt = update_counts.ptrw();
    for (int64_t i = 0; i < kept_n; ++i) {
        int original = kept[size_t(i)];
        dst_idx[i] = src_idx[original];
        dst_cnt[i] = src_cnt[original];
    }
    for (int64_t i = kept_n; i < total_n; ++i) {
        dst_idx[i] = -1;
        dst_cnt[i] = -1;
    }
}
void NBNativeParticleBuffer::set_tick_metadata_from_kept(int existing_count, const std::vector<int> &kept,
                                                         int spawned_count) {
    cached_view.unref();
    if (existing_count <= 0)
        return;
    const int64_t kept_n = int64_t(kept.size());
    const int64_t total_n = kept_n + int64_t(spawned_count);
    update_indices.resize(total_n);
    update_counts.resize(total_n);
    int32_t *dst_idx = update_indices.ptrw();
    int32_t *dst_cnt = update_counts.ptrw();
    for (int64_t i = 0; i < kept_n; ++i) {
        dst_idx[i] = int32_t(kept[size_t(i)]);
        dst_cnt[i] = int32_t(existing_count);
    }
    for (int64_t i = kept_n; i < total_n; ++i) {
        dst_idx[i] = -1;
        dst_cnt[i] = -1;
    }
}
void NBNativeParticleBuffer::clear_pod() {
    cached_view.unref();
    projector.unref();
    variables = Array();
    layout_revision = 0;
    raw_columns.reset();
    dataset = Dictionary();
    dataset_materialized = false;
    templates = Array();
    has_metadata_attributes = false;
    uniform_metadata = false;
    update_indices.clear();
    update_counts.clear();
}
bool NBNativeParticleBuffer::build_append_column_map(const Ref<NBNativeVMParticles> &left,
                                                     const Ref<NBNativeVMParticles> &right,
                                                     std::vector<int> &out_float_map,
                                                     std::vector<int> &out_int_map) {
    if (left.is_null() || right.is_null())
        return false;
    const Array &l_vars = left->source_layout();
    const Array &r_vars = right->source_layout();
    if (l_vars.size() != r_vars.size())
        return false;
    static thread_local std::unordered_map<AppendColumnMapKey, AppendColumnMap, AppendColumnMapHash> pod_map_cache;
    AppendColumnMapKey map_key{uint64_t(left->get_instance_id()), left->get_layout_revision(),
                               uint64_t(right->get_instance_id()), right->get_layout_revision()};
    auto it = pod_map_cache.find(map_key);
    if (it == pod_map_cache.end()) {
        if (pod_map_cache.size() >= 256)
            pod_map_cache.clear();
        AppendColumnMap built;
        auto build_type = [&](const String &type, std::vector<int> &out_map) {
            const ColumnLayout l_layout(l_vars, type), r_layout(r_vars, type);
            int max_l = 0;
            for (const auto &f : l_layout.fields)
                max_l = std::max<int>(max_l, int(f.start + f.count));
            out_map.resize(size_t(max_l), -2);
            for (int index = 0; index < max_l; ++index) {
                const auto *field = l_layout.at(index);
                if (!field) {
                    out_map[size_t(index)] = -2;
                    continue;
                }
                const int64_t slot = r_layout.by_name.get(field->name, -1);
                const int comp = index - int(field->start);
                if (slot < 0) {
                    out_map[size_t(index)] = -1;
                    continue;
                }
                const auto &rf = r_layout.fields[size_t(slot)];
                if (rf.type != field->type || comp >= rf.count) {
                    out_map[size_t(index)] = -1;
                    continue;
                }
                out_map[size_t(index)] = int(rf.start) + comp;
            }
        };
        build_type("float32", built.float_map);
        build_type("int32", built.int_map);
        it = pod_map_cache.insert_or_assign(map_key, std::move(built)).first;
    }
    out_float_map = it->second.float_map;
    out_int_map = it->second.int_map;
    for (int v : out_float_map)
        if (v == -1) return false;
    for (int v : out_int_map)
        if (v == -1) return false;
    return true;
}
Ref<NBNativeParticleBuffer> NBNativeParticleBuffer::duplicate_buffer() const {
    ensure_dataset_materialized();
    Ref<NBNativeParticleBuffer> result;
    result.instantiate();
    result->projector = projector;
    result->layout_revision = layout_revision;
    result->has_metadata_attributes = has_metadata_attributes;
    result->variables = variables;
    result->dataset = dataset.duplicate();
    result->dataset_materialized = true;
    result->templates = templates.duplicate();
    result->update_indices = update_indices;
    result->update_counts = update_counts;
    return result;
}
TypedArray<String> NBNativeParticleBuffer::append(const Ref<NBNativeParticleBuffer> &other) {
    TypedArray<String> errors;
    if (other.is_null() || other->projector.is_null()) {
        errors.append("Invalid resident particle buffer append.");
        return errors;
    }
    other->ensure_dataset_materialized();
    if (projector.is_null()) {
        cached_view.unref();
        raw_columns.reset();
        projector = other->projector;
        layout_revision = other->layout_revision;
        has_metadata_attributes = other->has_metadata_attributes;
        variables = other->variables;
        dataset = other->dataset.duplicate();
        dataset_materialized = true;
        templates = other->templates.duplicate();
        update_indices = other->update_indices;
        update_counts = other->update_counts;
        return errors;
    }
    ensure_dataset_materialized();
    raw_columns.reset();
    if (variables.size() != other->variables.size()) {
        errors.append("Resident particle append layout differs.");
        return errors;
    }
    static thread_local std::unordered_map<AppendColumnMapKey, AppendColumnMap, AppendColumnMapHash> append_map_cache;
    AppendColumnMapKey map_key{uint64_t(projector->get_instance_id()), layout_revision,
                               uint64_t(other->projector->get_instance_id()), other->layout_revision};
    auto map_it = append_map_cache.find(map_key);
    const Array left_floats = dataset.get("float32", Array()), left_ints = dataset.get("int32", Array());
    const Array right_floats = other->dataset.get("float32", Array()), right_ints = other->dataset.get("int32", Array());
    if (map_it == append_map_cache.end() ||
        int(map_it->second.float_map.size()) != left_floats.size() ||
        int(map_it->second.int_map.size()) != left_ints.size()) {
        if (append_map_cache.size() >= 256)
            append_map_cache.clear();
        AppendColumnMap built;
        auto build_type = [&](const String &type, const Array &l_cols, const Array &r_cols,
                              std::vector<int> &out_map) {
            const ColumnLayout left_layout(variables, type), right_layout(other->variables, type);
            out_map.resize(l_cols.size(), -2);
            for (int index = 0; index < l_cols.size(); ++index) {
                const auto *field = left_layout.at(index);
                if (!field) {
                    out_map[index] = -2;
                    continue;
                }
                const int64_t slot = right_layout.by_name.get(field->name, -1);
                const int comp = index - int(field->start);
                if (slot < 0) {
                    out_map[index] = -1;
                    continue;
                }
                const auto &r_field = right_layout.fields[size_t(slot)];
                if (r_field.type != field->type || comp >= r_field.count) {
                    out_map[index] = -1;
                    continue;
                }
                const int r_index = int(r_field.start) + comp;
                out_map[index] = (r_index >= 0 && r_index < r_cols.size()) ? r_index : -1;
            }
        };
        build_type("float32", left_floats, right_floats, built.float_map);
        build_type("int32", left_ints, right_ints, built.int_map);
        map_it = append_map_cache.insert_or_assign(map_key, std::move(built)).first;
    }
    const AppendColumnMap &cmap = map_it->second;
    Dictionary joined;
    for (int kind = 0; kind < 2; ++kind) {
        const bool is_float = (kind == 0);
        const Array &source = is_float ? left_floats : left_ints;
        const Array &right_columns = is_float ? right_floats : right_ints;
        const std::vector<int> &col_map = is_float ? cmap.float_map : cmap.int_map;
        Array output;
        output.resize(source.size());
        for (int index = 0; index < source.size(); ++index) {
            const int r_index = col_map[index];
            if (r_index == -2) {
                output[index] = source[index];
                continue;
            }
            nbvm::ColumnView left(source[index]);
            nbvm::ColumnView right(r_index >= 0 && r_index < right_columns.size() ? right_columns[r_index] : Variant());
            if (left.size != templates.size() || right.size != other->templates.size()) {
                const ColumnLayout err_layout(variables, is_float ? String("float32") : String("int32"));
                const auto *err_field = err_layout.at(index);
                errors.append("Resident particle append lacks compatible attribute: " +
                              (err_field ? String(err_field->name) : String("?")));
                return errors;
            }
            if (is_float) {
                PackedFloat32Array values;
                values.resize(left.size + right.size);
                float *out = values.ptrw();
                if (left.float_data)
                    std::memcpy(out, left.float_data, left.size * sizeof(float));
                else
                    for (int i = 0; i < left.size; ++i)
                        out[i] = float(double(left.at(i)));
                if (right.float_data)
                    std::memcpy(out + left.size, right.float_data, right.size * sizeof(float));
                else
                    for (int i = 0; i < right.size; ++i)
                        out[left.size + i] = float(double(right.at(i)));
                output[index] = values;
            } else {
                PackedInt32Array values;
                values.resize(left.size + right.size);
                int32_t *out = values.ptrw();
                if (left.int_data)
                    std::memcpy(out, left.int_data, left.size * sizeof(int32_t));
                else
                    for (int i = 0; i < left.size; ++i)
                        out[i] = int32_t(int64_t(left.at(i)));
                if (right.int_data)
                    std::memcpy(out + left.size, right.int_data, right.size * sizeof(int32_t));
                else
                    for (int i = 0; i < right.size; ++i)
                        out[left.size + i] = int32_t(int64_t(right.at(i)));
                output[index] = values;
            }
        }
        joined[is_float ? String("float32") : String("int32")] = output;
    }
    PackedInt32Array joined_indices, joined_counts;
    if (!update_indices.is_empty() || !other->update_indices.is_empty()) {
        int64_t left_count = templates.size(), right_count = other->templates.size();
        joined_indices.resize(left_count + right_count);
        joined_counts.resize(left_count + right_count);
        joined_indices.fill(-1);
        joined_counts.fill(-1);
        int32_t *indices = joined_indices.ptrw(), *counts = joined_counts.ptrw();
        if (!update_indices.is_empty()) {
            std::memcpy(indices, update_indices.ptr(), left_count * sizeof(int32_t));
            std::memcpy(counts, update_counts.ptr(), left_count * sizeof(int32_t));
        }
        if (!other->update_indices.is_empty()) {
            std::memcpy(indices + left_count, other->update_indices.ptr(), right_count * sizeof(int32_t));
            std::memcpy(counts + left_count, other->update_counts.ptr(), right_count * sizeof(int32_t));
        }
    }
    // Only publish after all columns validate. Packed arrays detach on write.
    cached_view.unref();
    dataset = joined;
    update_indices = joined_indices;
    update_counts = joined_counts;
    has_metadata_attributes = has_metadata_attributes || other->has_metadata_attributes;
    templates = templates.duplicate();
    templates.append_array(other->templates);
    return errors;
}
Dictionary NBNativeParticleBuffer::get_statistics() const {
    Dictionary result;
    result["native_resident"] = true;
    result["particles"] = templates.size();
    result["attributes"] = variables.size();
    int64_t bytes = 0;
    if (raw_columns && !dataset_materialized) {
        for (const auto &col : raw_columns->floats)
            bytes += int64_t(col.size()) * 4;
        for (const auto &col : raw_columns->ints)
            bytes += int64_t(col.size()) * 4;
    } else {
        for (String type : {String("float32"), String("int32")}) {
            Array columns = dataset.get(type, Array());
            for (int n = 0; n < columns.size(); ++n)
                bytes += nbvm::ColumnView(columns[n]).size * 4;
        }
    }
    result["column_bytes"] = bytes;
    result["tick_metadata_bytes"] = update_indices.size() * 8;
    return result;
}
} // namespace godot
