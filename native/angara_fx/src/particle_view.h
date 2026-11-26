#pragma once
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>
#include <type_traits>
namespace godot {
// Retained numerical read view. Compile handles on the owner thread, then read
// without projecting whole particles. Factories retain immutable schema/columns
// or COW bytes. No buffer owns a callback that retains that same buffer/view.
class NBNativeParticleView : public RefCounted {
    GDCLASS(NBNativeParticleView, RefCounted)
    enum class FastKind : uint8_t { None = 0, FloatCol = 1, GpuBytes = 2, IntCol = 3, FloatVec4Col = 4 };
    struct Reader {
        Variant key; std::function<Variant(int64_t)> value; bool metadata_fallback = false, attribute_column = false;
        int native_kind = 0; std::function<void(int64_t,void *)> native;
        FastKind fast_kind = FastKind::None;
        const float *f_ptrs[4] = {nullptr, nullptr, nullptr, nullptr};
        double f_scale = 1.;
        const int32_t *i_ptr = nullptr;
        bool i_bool = false;
        const uint8_t *gpu_base = nullptr;
        int64_t gpu_stride = 0;
        int gpu_offset = 0;
    };
    template<class T> static constexpr int native_kind() {
        if constexpr(std::is_same_v<T,double>) return 1;
        else if constexpr(std::is_same_v<T,Vector2>) return 2;
        else if constexpr(std::is_same_v<T,Vector3>) return 3;
        else if constexpr(std::is_same_v<T,Color>) return 4;
        else if constexpr(std::is_same_v<T,Quaternion>) return 5;
        else return 0;
    }
    Array metadata;
    Array retained_storage;
    std::shared_ptr<const void> retained_native_storage;
    Variant attributes_key = String("attributes");
    HashMap<StringName, int64_t> fields, attributes, bindings;
    std::vector<Reader> readers;
    std::vector<int64_t> attribute_readers;
    TypedArray<String> errors;
    int64_t count = 0;
    bool valid = true;
    bool any_metadata_attributes = true;
    Variant metadata_value(int64_t lane, const Variant &key, bool attribute) const;
    Dictionary attribute_map(int64_t lane) const;
  protected:
    static void _bind_methods();
  public:
    void initialize(const Array &values, bool metadata_has_attributes = true);
    void retain_storage(const Variant &value) { retained_storage.append(value); }
    void retain_native_storage(std::shared_ptr<const void> owner) { retained_native_storage = std::move(owner); }
    void reset_for_rebind(const Array &values, bool metadata_has_attributes, std::shared_ptr<const void> owner) {
        metadata = values;
        count = values.size();
        valid = true;
        any_metadata_attributes = metadata_has_attributes;
        retained_storage.clear();
        retained_native_storage = std::move(owner);
        errors.clear();
    }
    void rebind_reader_int(size_t idx, const int32_t *ptr) {
        readers[idx].i_ptr = ptr;
    }
    void rebind_reader_float(size_t idx, const float *p0, const float *p1, const float *p2, const float *p3) {
        auto &r = readers[idx];
        r.f_ptrs[0] = p0;
        r.f_ptrs[1] = p1;
        r.f_ptrs[2] = p2;
        r.f_ptrs[3] = p3;
    }
    void rebind_tick_lambdas(size_t idx_start, const PackedInt32Array &indices, const PackedInt32Array &counts,
                             const Array &meta) {
        readers[idx_start].value = [indices, meta](int64_t lane) -> Variant {
            return indices[lane] >= 0 ? Variant(int64_t(indices[lane]))
                                      : Dictionary(meta[lane]).get("update_execution_index", Variant());
        };
        readers[idx_start + 1].value = [indices, counts, meta](int64_t lane) -> Variant {
            return indices[lane] >= 0 ? Variant(int64_t(counts[lane]))
                                      : Dictionary(meta[lane]).get("update_execution_count", Variant());
        };
    }
    size_t reader_count() const { return readers.size(); }
    uint64_t compiled_schema_id = 0;
    uint64_t compiled_schema_rev = 0;
    size_t compiled_tick_reader_start = 0;
    bool compiled_has_tick_readers = false;
    struct CommonHandles {
        bool ready = false;
        int64_t position = -1, velocity = -1, size = -1, pivot = -1, alignment = -1, rotation = -1;
        int64_t uv_x = -1, uv_y = -1, color = -1, subimage = -1, random = -1, normalized_age = -1;
        int64_t id = -1, age = -1, lifetime = -1;
        int64_t mesh_index = -1, mesh_scale = -1, mesh_orientation = -1;
        int64_t dyn[4] = {-1, -1, -1, -1};
    } cached_common_handles;
    const CommonHandles &common_handles() {
        if (!cached_common_handles.ready) {
            static const String k_position("position"), k_velocity("velocity"), k_size("size"),
                k_pivot("pivot_offset"), k_alignment("alignment"), k_rotation("rotation"),
                k_uv_x("uv_flip"), k_uv_y("uv_flip_y"), k_color("color"), k_subimage("subimage_index"),
                k_random("material_random"), k_norm_age("normalized_age"), k_id("id"), k_age("age"),
                k_lifetime("lifetime"), k_mesh_index("mesh_index"), k_mesh_scale("mesh_scale"),
                k_mesh_orient("mesh_orientation"), k_dyn("dynamic"), k_dyn1("dynamic1"),
                k_dyn2("dynamic2"), k_dyn3("dynamic3");
            cached_common_handles.position = field_handle(k_position);
            cached_common_handles.velocity = field_handle(k_velocity);
            cached_common_handles.size = field_handle(k_size);
            cached_common_handles.pivot = field_handle(k_pivot);
            cached_common_handles.alignment = field_handle(k_alignment);
            cached_common_handles.rotation = field_handle(k_rotation);
            cached_common_handles.uv_x = field_handle(k_uv_x);
            cached_common_handles.uv_y = field_handle(k_uv_y);
            cached_common_handles.color = field_handle(k_color);
            cached_common_handles.subimage = field_handle(k_subimage);
            cached_common_handles.random = field_handle(k_random);
            cached_common_handles.normalized_age = field_handle(k_norm_age);
            cached_common_handles.id = field_handle(k_id);
            cached_common_handles.age = field_handle(k_age);
            cached_common_handles.lifetime = field_handle(k_lifetime);
            cached_common_handles.mesh_index = field_handle(k_mesh_index);
            cached_common_handles.mesh_scale = field_handle(k_mesh_scale);
            cached_common_handles.mesh_orientation = field_handle(k_mesh_orient);
            cached_common_handles.dyn[0] = field_handle(k_dyn);
            cached_common_handles.dyn[1] = field_handle(k_dyn1);
            cached_common_handles.dyn[2] = field_handle(k_dyn2);
            cached_common_handles.dyn[3] = field_handle(k_dyn3);
            cached_common_handles.ready = true;
        }
        return cached_common_handles;
    }
    void reserve_readers(size_t n) { readers.reserve(n); }
    void add_field(const String &name, std::function<Variant(int64_t)> read);
    void add_attribute(const Variant &name, std::function<Variant(int64_t)> read);
    void add_fast_float_field(const StringName &key, const Variant &name, int kind_tag,
                              const float *p0, const float *p1 = nullptr, const float *p2 = nullptr,
                              const float *p3 = nullptr, double scale = 1., bool vec4 = false);
    void add_fast_float_attribute(const StringName &key, const Variant &name, int kind_tag,
                                  const float *p0, const float *p1 = nullptr, const float *p2 = nullptr,
                                  const float *p3 = nullptr, bool vec4 = false);
    void add_fast_int_field(const StringName &key, const Variant &name, const int32_t *ptr, bool is_bool);
    void add_fast_int_attribute(const StringName &key, const Variant &name, const int32_t *ptr, bool is_bool);
    void add_error(const String &error) { errors.append(error); valid = false; }
    // Internal typed readers share the same retained data/public projection.
    // No Variant construction occurs when the requested native type matches.
    template<class T,class F> void add_native_field(const String &name,F read) {
        static_assert(native_kind<T>()!=0);
        add_field(name,[read](int64_t lane)->Variant {return read(lane);});
        auto &reader=readers[size_t(field_handle(name))];reader.native_kind=native_kind<T>();
        reader.native=[read](int64_t lane,void *out){*static_cast<T *>(out)=read(lane);};
    }
    template<class T> void set_fast_float_columns(const String &name, const float *p0, const float *p1 = nullptr,
                                                  const float *p2 = nullptr, const float *p3 = nullptr,
                                                  double scale = 1.) {
        static_assert(native_kind<T>() != 0);
        if (auto *handle = fields.getptr(StringName(name))) {
            auto &reader = readers[size_t(*handle)];
            reader.native_kind = native_kind<T>();
            reader.fast_kind = FastKind::FloatCol;
            reader.f_ptrs[0] = p0;
            reader.f_ptrs[1] = p1;
            reader.f_ptrs[2] = p2;
            reader.f_ptrs[3] = p3;
            reader.f_scale = scale;
        }
    }
    template<class T> void set_fast_gpu_column(const String &name, const uint8_t *base, int64_t stride_bytes,
                                               int word_offset) {
        static_assert(native_kind<T>() != 0);
        if (auto *handle = fields.getptr(StringName(name))) {
            auto &reader = readers[size_t(*handle)];
            reader.native_kind = native_kind<T>();
            reader.fast_kind = FastKind::GpuBytes;
            reader.gpu_base = base;
            reader.gpu_stride = stride_bytes;
            reader.gpu_offset = word_offset * 4;
        }
    }
    template<class T> bool has_typed_field(int64_t handle) const {
        static_assert(native_kind<T>() != 0);
        return valid && handle >= 0 && size_t(handle) < readers.size() &&
               !readers[size_t(handle)].metadata_fallback &&
               readers[size_t(handle)].native_kind == native_kind<T>();
    }
    template<class T> T read_native_or(int64_t handle, int64_t lane, const T &fallback = T()) const {
        static_assert(native_kind<T>() != 0);
        if (!valid || lane < 0 || lane >= count || handle < 0 || size_t(handle) >= readers.size())
            return fallback;
        const auto &reader = readers[size_t(handle)];
        if (reader.native_kind == native_kind<T>()) {
            if (reader.fast_kind == FastKind::FloatCol) {
                if constexpr (std::is_same_v<T, double>)
                    return double(reader.f_ptrs[0][lane]) * reader.f_scale;
                else if constexpr (std::is_same_v<T, Vector2>)
                    return Vector2(reader.f_ptrs[0][lane], reader.f_ptrs[1][lane]);
                else if constexpr (std::is_same_v<T, Vector3>)
                    return Vector3(reader.f_ptrs[0][lane], reader.f_ptrs[1][lane], reader.f_ptrs[2][lane]);
                else if constexpr (std::is_same_v<T, Color>)
                    return Color(reader.f_ptrs[0][lane], reader.f_ptrs[1][lane], reader.f_ptrs[2][lane], reader.f_ptrs[3][lane]);
                else if constexpr (std::is_same_v<T, Quaternion>)
                    return Quaternion(reader.f_ptrs[0][lane], reader.f_ptrs[1][lane], reader.f_ptrs[2][lane], reader.f_ptrs[3][lane]);
            }
            if (reader.fast_kind == FastKind::GpuBytes) {
                const uint8_t *p = reader.gpu_base + lane * reader.gpu_stride + reader.gpu_offset;
                if constexpr (std::is_same_v<T, double>) {
                    float v; std::memcpy(&v, p, 4); return double(v);
                } else if constexpr (std::is_same_v<T, Vector2>) {
                    float v[2]; std::memcpy(v, p, 8); return Vector2(v[0], v[1]);
                } else if constexpr (std::is_same_v<T, Vector3>) {
                    float v[3]; std::memcpy(v, p, 12); return Vector3(v[0], v[1], v[2]);
                } else if constexpr (std::is_same_v<T, Color>) {
                    float v[4]; std::memcpy(v, p, 16); return Color(v[0], v[1], v[2], v[3]);
                } else if constexpr (std::is_same_v<T, Quaternion>) {
                    float v[4]; std::memcpy(v, p, 16); return Quaternion(v[0], v[1], v[2], v[3]);
                }
            }
            T result;
            reader.native(lane, &result);
            return result;
        }
        if (reader.metadata_fallback)
            return T(Dictionary(metadata[lane]).get(reader.key, fallback));
        return T(read(handle, lane));
    }
    template<class T> T read_native(int64_t handle,int64_t lane) const {
        return read_native_or<T>(handle, lane, T());
    }
    int64_t read_int_or(int64_t handle, int64_t lane, int64_t fallback = 0) const {
        if (!valid || lane < 0 || lane >= count || handle < 0 || size_t(handle) >= readers.size())
            return fallback;
        const auto &reader = readers[size_t(handle)];
        if (reader.fast_kind == FastKind::IntCol && reader.i_ptr)
            return reader.i_bool ? (reader.i_ptr[lane] != 0 ? 1 : 0) : int64_t(reader.i_ptr[lane]);
        return int64_t(read(handle, lane));
    }
    int64_t field_handle(const String &name);
    int64_t attribute_handle(const String &name);
    int64_t binding_handle(const String &name, const Dictionary &builtins);
    Variant read(int64_t handle, int64_t lane) const;
    bool has_field(int64_t handle, int64_t lane) const;
    bool has_attribute(int64_t handle, int64_t lane) const;
    Variant attribute_or(int64_t handle,int64_t lane,const Variant &fallback) const;
    int64_t get_count() const { return count; }
    TypedArray<String> get_errors() const { return errors.duplicate(); }
    static Ref<NBNativeParticleView> for_emitter(const Dictionary &emitter);
    static bool stock_player_method(Node *player, const String &method);
    static TypedArray<String> materialize(Dictionary emitter);
    static int64_t particle_count(const Dictionary &emitter);
    static int64_t emitter_capacity(const Dictionary &plan, int64_t player_limit);
    static void clear_particles(Dictionary emitter);
};
} // namespace godot
