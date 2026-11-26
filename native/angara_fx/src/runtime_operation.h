#pragma once
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/script.hpp>
namespace godot {
struct NBCachedOp {
    const Resource *op = nullptr;
    Dictionary indexed;
    String stable_id;
    String module_name;
    String alias_name;
    String operation_kind;
    String target_type;
    bool has_indexed = false;
};

struct NBCachedOpScope {
    const NBCachedOp *prev = nullptr;
    explicit NBCachedOpScope(const NBCachedOp *cur);
    ~NBCachedOpScope();
};

class NBNativeRuntimeOperations : public RefCounted {
    GDCLASS(NBNativeRuntimeOperations, RefCounted)
    static void references_depth(const Variant &value, Dictionary output, int depth);
    static Variant prepare_depth(const Variant &value, const String &type, int depth);

  protected:
    static void _bind_methods();

  public:
    static void refresh_emitters(const Array &emitters, const Ref<Script> &runtime_script,
                                 const Ref<Script> &input_script, const Dictionary &writes);
    static void references(const Variant &value, Dictionary output);
    static int64_t signature(const Ref<Resource> &operation);
    static Ref<Resource> create(const Ref<Resource> &operation, const Ref<Script> &runtime_script,
                                const Ref<Script> &input_script);
    static Variant prepare_value(const Variant &value, const String &type = String());
    static Variant input_value(const Dictionary &indexed, const String &key,
                               const Variant &fallback = Variant(), int64_t occurrence = 0);
    static Variant fast_input(const Ref<Resource> &op, const String &key,
                              const Variant &fallback = Variant(), int64_t occurrence = 0);
    static String fast_stable_id(const Ref<Resource> &op);
    static String fast_module_name(const Ref<Resource> &op);
    static String fast_alias_name(const Ref<Resource> &op);
    static String fast_operation_kind(const Ref<Resource> &op);
    static PackedFloat32Array grid2d_step_stamp(const PackedFloat32Array &prev,
                                                const PackedFloat32Array &scratch, double alpha);
    static PackedFloat32Array grid2d_step_wave(const PackedFloat32Array &curr,
                                               const PackedFloat32Array &prev, int64_t w, int64_t h,
                                               double c2, double damp);
    static PackedFloat32Array grid2d_step_diffusion(const PackedFloat32Array &curr, int64_t w, int64_t h,
                                                    double diff, double damp);
    static PackedByteArray grid2d_pack_rgba(const PackedFloat32Array &curr, int64_t w, int64_t h);
};
} // namespace godot
