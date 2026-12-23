#include "vm_skeletal.h"

#include "value_evaluator.h"
#include "vm_scalar.h"
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <algorithm>

using namespace godot;

namespace nbvm {
namespace {
Variant field(const Dictionary &d, const String &key, const Variant &fallback = Variant()) {
    if (d.has(key))
        return d[key];
    return Dictionary(d.get("_nb_shared_base", Dictionary())).get(key, fallback);
}
Variant property(const Dictionary &info, const String &key) {
    const Dictionary props = info.get("instance_properties", Dictionary());
    const Variant value = props.get(key, Variant());
    return value.get_type() == Variant::DICTIONARY ? Dictionary(value).get("value", Variant()) : value;
}
} // namespace

Dictionary skeleton_frame(const Variant &host) {
    Dictionary out;
    auto *skeleton = host.get_type() == Variant::OBJECT
                         ? Object::cast_to<Node3D>(host.get_validated_object()) : nullptr;
    if (!skeleton || !skeleton->is_class("Skeleton3D"))
        return out;
    const Basis axes(Vector3(0, 0, -1), Vector3(1, 0, 0), Vector3(0, 1, 0));
    auto convert = [&](const Transform3D &x) {
        return Transform3D(axes.transposed() * x.basis * axes, NBNativeValues::godot_to_unreal(x.origin));
    };
    out["host"] = int64_t(skeleton->get_instance_id());
    out["component"] = convert(skeleton->is_inside_tree() ? skeleton->get_global_transform() : skeleton->get_transform());
    Array poses;
    Dictionary indices;
    const int count = skeleton->call("get_bone_count");
    for (int i = 0; i < count; ++i) {
        indices[String(skeleton->call("get_bone_name", i)).to_lower()] = i;
        poses.append(convert(skeleton->call("get_bone_global_pose", i)));
    }
    out["bones"] = poses;
    out["indices"] = indices;
    return out;
}

bool SkeletalQuery::bind(ExternalBinding &binding, const Dictionary &info, const Dictionary &parameters,
                         int inputs, TypedArray<String> &errors) {
    const String fn = binding.function;
    const int width = binding.width;
    const bool random = fn == "RandomFilteredBone" || fn == "RandomBone";
    const bool count = fn == "GetFilteredBoneCount" || fn == "GetBoneCount" || fn == "GetNumBones";
    const bool at = fn == "GetFilteredBoneAt";
    const bool pose = fn == "GetSkinnedBoneData" || fn == "GetSkinnedBoneDataWS" ||
                      fn == "GetSkinnedBoneDataInterpolated" || fn == "GetSkinnedBoneDataWSInterpolated";
    if (!random && !count && !at && !pose) {
        errors.append("Unsupported native SkeletalMesh function: " + fn + ". A bone transform cannot implement a surface query.");
        return false;
    }
    const int expected = random ? 4 : count ? 1 : fn.ends_with("Interpolated") ? 3 : 2;
    if (inputs != expected || (pose ? (width != 13 && width != 7 && width != 3) : width != 1)) {
        errors.append("Invalid native SkeletalMesh signature: " + fn);
        return false;
    }
    Variant names = property(info, "FilteredBones");
    if (names.get_type() == Variant::STRING) {
        String s = String(names).strip_edges();
        if (s.begins_with("(") && s.ends_with(")"))
            s = "[" + s.substr(1, s.length() - 2) + "]";
        names = s.is_empty() ? Variant(Array()) : JSON::parse_string(s);
        if (names.get_type() != Variant::ARRAY) {
            errors.append("Malformed SkeletalMesh filtered bone list.");
            return false;
        }
    }
    binding.kind = ExternalBinding::SkeletalQuery;
    Dictionary &data = binding.metadata;
    data["skeleton"] = parameters.get("__angara_skeleton_override", Variant());
    data["filter"] = names.get_type() == Variant::ARRAY ? Array(names) : Array();
    const Variant exclude = property(info, "bExcludeBone");
    if (exclude.stringify().to_lower() == "true" || exclude.stringify() == "1")
        data["exclude"] = property(info, "ExcludeBoneName").stringify().to_lower();
    Array types;
    for (int i = 0; i < width; ++i) {
        binding.integer_outputs[i] = !pose;
        types.append(pose ? "float32" : "int32");
    }
    data["output_types"] = types;
    return true;
}

void SkeletalQuery::prepare(const ExternalBinding &binding, const Dictionary &now, const Dictionary &prev) {
    const String fn = binding.function;
    const Dictionary &meta = binding.metadata;
    op = fn == "RandomFilteredBone" ? RandomFiltered :
         fn == "RandomBone" ? Random :
         fn == "GetFilteredBoneAt" ? FilteredAt :
         fn == "GetFilteredBoneCount" ? FilteredCount :
         fn.begins_with("GetSkinnedBoneData") ? Transform : Count;
    world = fn.contains("WS");
    interpolated = fn.ends_with("Interpolated");
    const float dt = field(now, "Engine.WorldDeltaTime", field(now, "Engine.DeltaTime", 0.));
    inv_delta = dt > 0.f ? 1.f / dt : 0.f;
    const Variant live = field(now, "@nb_skeleton_frame");
    const Dictionary data = live.get_type() == Variant::DICTIONARY
                                ? Dictionary(live) : skeleton_frame(meta.get("skeleton", Variant()));
    const Dictionary old = field(prev, "@nb_skeleton_frame", Dictionary());
    if (data.is_empty()) {
        // The game instance has no preview mesh. WS queries use the system transform.
        current.component.origin = field(now, "Engine.Owner.Position", Vector3());
        previous.component.origin = field(prev, "Engine.Owner.Position", current.component.origin);
        return;
    }
    current.component = data["component"];
    current.bones = data["bones"];
    const Dictionary names = data["indices"];
    if (old.get("host", Variant()) == data["host"] && old.get("indices", Variant()) == data["indices"]) {
        previous.component = old["component"];
        previous.bones = old["bones"];
    } else {
        previous = current;
    }
    excluded = names.get(meta.get("exclude", ""), -1);
    const Array filter = meta["filter"];
    for (int i = 0; i < filter.size(); ++i) {
        const int bone = names.get(String(filter[i]).to_lower(), -1);
        if (bone >= 0)
            filtered.push_back(bone);
    }
}

SkeletalQuery::Pose SkeletalQuery::Frame::pose(int index, bool world) const {
    Pose out;
    if (index < 0 || index >= bones.size()) {
        if (world)
            out.position = component.origin;
        return out;
    }
    const Transform3D local = bones[index];
    out.position = local.origin;
    out.rotation = local.basis.get_rotation_quaternion();
    out.scale = local.basis.get_scale();
    if (world) {
        out.position = component.xform(out.position);
        out.rotation = component.basis.get_rotation_quaternion() * out.rotation;
        out.scale = component.basis.xform(out.scale);
    }
    return out;
}

void SkeletalQuery::sample(const ExternalInputs &in, ExternalOutputs &out, uint32_t &counter,
                           uint32_t &random_state) const {
    const int count = current.bones.size(), size = int(filtered.size());
    if (op == Count || op == FilteredCount) {
        out[0] = uint32_t(op == Count ? count : size);
        return;
    }
    const int bone = signed_word(in[1]);
    if (op == FilteredAt) {
        out[0] = uint32_t(size ? filtered[std::clamp(bone, 0, size - 1)] : -1);
        return;
    }
    if (op == RandomFiltered || op == Random) {
        const int range = op == RandomFiltered ? size : (count ? count - int(excluded >= 0) : 1);
        if (range <= 0) {
            out[0] = uint32_t(-1);
            return;
        }
        float draw;
        if (signed_word(in[3]) != -1) {
            draw = NBNativeNiagaraRNG::rand3(in[1], in[2], in[3], counter++).x;
        } else {
            random_state = random_state * 196314165u + 907633515u;
            draw = float(random_state >> 9) / 8388608.f;
        }
        const int pick = int(draw * range);
        out[0] = uint32_t(op == RandomFiltered ? filtered[pick] : pick + int(pick == excluded));
        return;
    }
    const float alpha = interpolated ? number(in[2]) : 1.f;
    const Pose a = previous.pose(bone, world), b = current.pose(bone, world);
    const Vector3 position = a.position.lerp(b.position, alpha);
    const Quaternion rotation = interpolated ? a.rotation.slerp(b.rotation, alpha) : b.rotation;
    const Vector3 scale = a.scale.lerp(b.scale, alpha);
    const Vector3 velocity = (position - a.position) * inv_delta;
    for (int i = 0; i < 3; ++i) {
        out[i] = bits(position[i]);
        out[7 + i] = bits(scale[i]);
        out[10 + i] = bits(velocity[i]);
    }
    for (int i = 0; i < 4; ++i)
        out[3 + i] = bits(rotation[i]);
}
} // namespace nbvm
