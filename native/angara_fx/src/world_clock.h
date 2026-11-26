#pragma once
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/variant/dictionary.hpp>
namespace godot {
// One clock per SceneTree. Pausing freezes game time; real time keeps advancing.
class NBNativeWorldClock : public Node {
    GDCLASS(NBNativeWorldClock, Node)
    double game_time = 0;
    uint64_t real_start = 0;

  protected:
    static void _bind_methods();

  public:
    NBNativeWorldClock();
    void _process(double delta) override;
    Dictionary snapshot() const;
    void read_snapshot(float &out_time, float &out_real_time) const;
    static Dictionary values(Node *host);
    static void read_times(Node *host, float &out_time, float &out_real_time);
};
} // namespace godot
