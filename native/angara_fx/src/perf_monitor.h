#pragma once
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/variant/dictionary.hpp>

namespace godot {

class NBNativePerfMonitor : public RefCounted {
    GDCLASS(NBNativePerfMonitor, RefCounted)

protected:
    static void _bind_methods();

public:
    static Dictionary sample();
};

} // namespace godot
