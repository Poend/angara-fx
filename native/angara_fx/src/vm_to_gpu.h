#pragma once
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/string.hpp>

namespace godot {
class NBNativeVMToGPU : public RefCounted {
    GDCLASS(NBNativeVMToGPU, RefCounted)

  protected:
    static void _bind_methods();

  public:
    static Dictionary translate_programs(const Dictionary &spawn_program, const Dictionary &update_program,
                                       const Dictionary &dataset_layout, const Dictionary &parameters,
                                       const Dictionary &contracts);
    static bool is_opcode_supported(const String &opcode);
};
} // namespace godot
