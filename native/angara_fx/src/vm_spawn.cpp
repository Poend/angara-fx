#include "vm_datasets.h"
#include <godot_cpp/classes/random_number_generator.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/quaternion.hpp>
#include <algorithm>
using namespace godot;
namespace {
Variant zero(const String &type) {
    if (type == "bool")
        return false;
    if (type == "int")
        return 0;
    if (type == "float")
        return 0.;
    if (type == "vec2")
        return Vector2();
    if (type == "vec3" || type == "position")
        return Vector3();
    if (type == "color")
        return Color(0, 0, 0, 0);
    if (type == "quat")
        return Quaternion(0, 0, 0, 0);
    if (type == "vec4")
        return Vector4();
    return Variant();
}
} // namespace
Dictionary NBNativeVMParticles::append_spawn_templates(Dictionary emitter, int count, double time,
                                                       double delta, double start_dt, double interval,
                                                       const Transform3D &source_start,
                                                       const Transform3D &source_end) {
    Dictionary result;
    TypedArray<String> errors;
    Array created;
    result["errors"] = errors;
    result["particles"] = created;
    if (count < 0 || count > 1000000) {
        errors.append("Invalid native spawn template count.");
        return result;
    }
    Ref<RandomNumberGenerator> stream = emitter.get("rng", Variant());
    if (stream.is_null()) {
        errors.append("Native spawn templates require the emitter RNG.");
        return result;
    }
    Dictionary plan = emitter.get("plan", Dictionary()), layout = plan.get("attribute_layout", Dictionary());
    Array attributes = layout.get("particle", Array());
    bool interpolated = bool(plan.get("interpolated_spawn", false)),
         local = bool(plan.get("local_space", false));
    String mode = plan.get("spawn_update_mode", "RunUpdateScript");
    Vector3 mesh_scale = plan.get("mesh_scale_default", Vector3(1, 1, 1));
    int64_t first = emitter.get("emitted", 0);
    if (count > 0) {
        Dictionary base;
        base["age"] = 0.;
        base["normalized_age"] = 0.;
        base["lifetime"] = 1.;
        base["alive"] = true;
        base["first_frame"] = true;
        base["newborn"] = true;
        base["spawn_execution_count"] = count;
        base["update_execution_index"] = 0;
        base["update_execution_count"] = 1;
        for (const char *name :
             {"velocity", "previous_velocity", "initial_position", "force", "advection_velocity",
              "presolve_position", "presolve_velocity", "presolve_force"})
            base[name] = Vector3();
        base["alignment"] = Vector3(0, 1, 0);
        base["size"] = Vector2(1, 1);
        base["initial_size"] = Vector2(1, 1);
        base["size_scale_factor"] = Vector2(1, 1);
        base["mesh_scale"] = mesh_scale;
        base["initial_mesh_scale"] = mesh_scale;
        base["mesh_scale_factor"] = Vector3(1, 1, 1);
        for (const char *name : {"mesh_orientation", "initial_mesh_orientation", "initial_rotation"})
            base[name] = Quaternion();
        base["mesh_index"] = 0;
        base["ribbon_width"] = 1.;
        base["color"] = Color(1, 1, 1, 1);
        base["initial_color"] = Color(1, 1, 1, 1);
        base["dynamic"] = Color(0, 0, 0, 0);
        base["dynamic1"] = Color(1, 1, 1, 1);
        base["dynamic2"] = Color(0, 0, 0, 0);
        base["dynamic3"] = Color(0, 0, 0, 0);
        base["mass"] = 1.;
        for (const char *name :
             {"drag", "rotation", "rotational_drag", "subimage_index", "material_random", "camera_offset"})
            base[name] = 0.;
        base["drag_ignore_mass"] = true;
        base["uv_flip"] = 1.;
        base["uv_flip_y"] = 1.;
        base["vm_needs_spawn"] = true;
        Dictionary attr_base;
        for (int n = 0; n < attributes.size(); n++) {
            Dictionary row = attributes[n];
            attr_base[row.get("name", "")] = zero(row.get("type", ""));
        }
        const Variant k_id = String("id"), k_birth = String("birth_time"),
                      k_spawn_idx = String("spawn_execution_index"), k_pos = String("position"),
                      k_cache = String("cache"), k_rng = String("rng"), k_attrs = String("attributes");
        const Vector3 fixed_pos =
            local ? Vector3() : Vector3(-source_end.origin.z, source_end.origin.x, source_end.origin.y) * 100.f;
        created.resize(count);
        for (int index = 0; index < count; index++) {
            float offset = float(start_dt + float(interval * index));
            double birth = interpolated ? time + offset : time;
            if (mode == "RunUpdateScript")
                birth = time + delta - float(float(delta) - float(float(delta) - start_dt));
            Vector3 pos = fixed_pos;
            if (!local && interpolated) {
                float weight = delta > 0 ? float(std::clamp(double(offset) / delta, 0., 1.)) : 1.f;
                Transform3D transform = source_start.interpolate_with(source_end, weight);
                pos = Vector3(-transform.origin.z, transform.origin.x, transform.origin.y) * 100.f;
            }
            Ref<RandomNumberGenerator> rng;
            rng.instantiate();
            rng->set_seed(stream->randi());
            Dictionary p = base.duplicate();
            p[k_id] = first + index;
            p[k_birth] = birth;
            p[k_spawn_idx] = index;
            p[k_pos] = pos;
            p[k_cache] = Dictionary();
            p[k_rng] = rng;
            p[k_attrs] = attr_base.is_empty() ? Dictionary() : attr_base.duplicate();
            created[index] = p;
        }
    }
    Array particles = emitter.get("particles", Array());
    particles.append_array(created);
    emitter["particles"] = particles;
    emitter["emitted"] = first + count;
    return result;
}
Dictionary NBNativeVMParticles::build_fast_spawn_meta(const Dictionary &emitter,
                                                      const Ref<NBNativeVMParticles> &adapter) {
    Dictionary plan = emitter.get("plan", Dictionary()), layout = plan.get("attribute_layout", Dictionary());
    Array attributes = layout.get("particle", Array());
    Vector3 mesh_scale = plan.get("mesh_scale_default", Vector3(1, 1, 1));
    Dictionary base;
    base["age"] = 0.;
    base["normalized_age"] = 0.;
    base["lifetime"] = 1.;
    base["alive"] = true;
    base["first_frame"] = true;
    base["newborn"] = true;
    base["spawn_execution_count"] = 1;
    base["spawn_execution_index"] = 0;
    base["update_execution_index"] = 0;
    base["update_execution_count"] = 1;
    base["birth_time"] = 0.;
    base["id"] = 0;
    for (const char *name :
         {"position", "velocity", "previous_velocity", "initial_position", "force", "advection_velocity",
          "presolve_position", "presolve_velocity", "presolve_force"})
        base[name] = Vector3();
    base["alignment"] = Vector3(0, 1, 0);
    base["size"] = Vector2(1, 1);
    base["initial_size"] = Vector2(1, 1);
    base["size_scale_factor"] = Vector2(1, 1);
    base["mesh_scale"] = mesh_scale;
    base["initial_mesh_scale"] = mesh_scale;
    base["mesh_scale_factor"] = Vector3(1, 1, 1);
    for (const char *name : {"mesh_orientation", "initial_mesh_orientation", "initial_rotation"})
        base[name] = Quaternion();
    base["mesh_index"] = 0;
    base["ribbon_width"] = 1.;
    base["color"] = Color(1, 1, 1, 1);
    base["initial_color"] = Color(1, 1, 1, 1);
    base["dynamic"] = Color(0, 0, 0, 0);
    base["dynamic1"] = Color(1, 1, 1, 1);
    base["dynamic2"] = Color(0, 0, 0, 0);
    base["dynamic3"] = Color(0, 0, 0, 0);
    base["mass"] = 1.;
    for (const char *name :
         {"drag", "rotation", "rotational_drag", "subimage_index", "material_random", "camera_offset"})
        base[name] = 0.;
    base["drag_ignore_mass"] = true;
    base["uv_flip"] = 1.;
    base["uv_flip_y"] = 1.;
    base["vm_needs_spawn"] = true;
    base["cache"] = Dictionary();
    Dictionary attr_base;
    for (int n = 0; n < attributes.size(); n++) {
        Dictionary row = attributes[n];
        attr_base[row.get("name", "")] = zero(row.get("type", ""));
    }
    if (adapter.is_valid()) {
        const Array &vars = adapter->source_layout();
        for (int v = 0; v < vars.size(); ++v) {
            Dictionary row = vars[v];
            attr_base.erase(String("Particles.") + String(row["name"]));
        }
    }
    base["attributes"] = attr_base;
    return base;
}
