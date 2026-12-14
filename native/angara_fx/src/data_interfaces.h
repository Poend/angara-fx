#pragma once
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>

namespace godot {

// Native Data Interfaces for Godot-first Niagara parity:
// - StaticMesh surface sampling (area-weighted triangle CDF + barycentric interpolation)
// - Spline / Curve3D / Path3D sampling (baked position, tangent, up vector)
// - SkeletalMesh sampling (MeshInstance3D + Skeleton3D CPU linear blend skinning)
class NBNativeDataInterfaces : public RefCounted {
    GDCLASS(NBNativeDataInterfaces, RefCounted)

  protected:
    static void _bind_methods();

  public:
    static int64_t mesh_triangle_count(const Ref<Mesh> &mesh);
    static Dictionary sample_mesh(const Ref<Mesh> &mesh, double u, double v, double tri_u);
    static PackedFloat32Array spline_packet(Object *host);
    static Dictionary sample_spline(Object *spline_obj, double u);
    static Dictionary sample_skeletal_mesh(Node *mesh_inst_node, double u, double v, double tri_u);
    static Dictionary sample_skeletal_triangle(Node *mesh_instance, int surface, int triangle, const Vector3 &barycentric);
    static Dictionary sample_skeletal_bone(Node *skeleton_node, int bone_index);
    static int get_bone_count(Node *skeleton_node);
    static int find_bone(Node *skeleton_node, const String &bone_name);
    static Dictionary sample_heightfield(const Ref<Image> &heightmap, const Vector3 &world_pos_ue,
                                         const Vector3 &origin_ue, const Vector3 &extents_ue);
    static PackedFloat32Array sample_audio_spectrum(Object *spectrum_instance, double freq_min,
                                                    double freq_max, int resolution);
    static Ref<Image> frame_texture_image(const Ref<Texture2D> &texture);
    static void clear_cache();
};

} // namespace godot
