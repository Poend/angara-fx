#pragma once
#include <godot_cpp/classes/rd_shader_spirv.hpp>
namespace godot {
PackedStringArray persistent_kernel_sources();
namespace nbgrid { PackedStringArray gas_kernel_sources(); }
namespace nbflip { PackedStringArray flip_kernel_sources(); PackedStringArray surface_kernel_sources(); }
Ref<RDShaderSPIRV> packaged_kernel(const String &source, const Dictionary &effect_library = Dictionary());
}
