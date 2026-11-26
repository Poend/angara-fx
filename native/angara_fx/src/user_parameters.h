#pragma once
#include <godot_cpp/classes/resource.hpp>

namespace godot {
class NBNativeUserParameters : public RefCounted {
    GDCLASS(NBNativeUserParameters, RefCounted)

  protected:
    static void _bind_methods();

  public:
    static String qualified_name(const String &name);
    static Ref<Resource> declaration(const Ref<Resource> &effect, const String &name);
    static Variant typed_value(const String &declared_type, const Variant &value);
    // Unreal Engine FName identifiers are case-insensitive (e.g., User._Size vs User._size).
    // Fast-path exact match first, falling back to case-insensitive match for User.* keys.
    static bool lookup_user_parameter(const Dictionary &dict, const String &name, Variant &out);
    static void merge_user_parameters(Dictionary &dst, const Dictionary &src);
};
}
