#include "effect_compiler.h"
#include "authored_operation.h"
#include "effect_revision.h"
#include "attribute_values.h"
#include "particle_forces.h"
#include "value_evaluator.h"
#include "renderer_filter.h"
#include <cmath>

namespace godot::nbcompiler {
TypedArray<String> Compiler::orientation_errors(const Ref<Resource> &op, const Dictionary &types) const {
    TypedArray<String> errors;
    if (!named(mode(op, "RotationCoordinateSpace", "Mesh"),
               {"Mesh", "Local", "World", "Simulation", "SimulationSpace"}))
        errors.append("Unsupported legacy mesh rotation coordinate space.");
    bool initial = equal(op->get("module_name"), String("V3/InitialMeshOrientation@1.0"));
    if (initial) {
        if (!named(mode(op, "OrientationCoordinateSpace", "Simulation"),
                   {"Local", "World", "Simulation", "SimulationSpace"}))
            errors.append("Unsupported legacy mesh orientation coordinate space.");
        for (const char *key : {"UseOrientationVector", "UseRotationVector"})
            if (input(op, key, String(key) == "UseOrientationVector").get_type() != Variant::BOOL)
                errors.append(String("Legacy orientation switch requires a constant boolean: ") + key);
    }
    Array vectors = initial ? Array::make("Rotation", "OrientationVector", "OrientationAxis")
                            : Array::make("RotationVector");
    for (int i = 0; i < vectors.size(); ++i) {
        String key = vectors[i];
        if (type(input(op, key, key == "Rotation" ? Array::make(0, 0, 0) : Array::make(1, 0, 0)), types) !=
            "vec3")
            errors.append("Legacy mesh orientation requires a vector input: " + key);
    }
    if (!initial)
        for (const char *key : {"RotationRate", "DeltaTime"})
            if (!named(type(input(op, key,
                                  String(key) == "RotationRate" ? Variant(1.0)
                                                                : Variant(reference("Engine.DeltaTime"))),
                            types),
                       {"float", "int"}))
                errors.append(String("Legacy mesh orientation requires a scalar input: ") + key);
    return errors;
}
TypedArray<String> Compiler::torus_errors(const Ref<Resource> &op, const Dictionary &types) const {
    TypedArray<String> errors;
    if (!named(mode(op, "TorusMode", "Torus"), {"Torus", "Ring", "TorusKnot"}))
        errors.append("Unsupported TorusLocation branch: TorusMode");
    if (!named(mode(op, "TorusDistributionMode", "Random"), {"Random", "Direct"}))
        errors.append("Unsupported TorusLocation branch: TorusDistributionMode");
    if (!named(mode(op, "CoordinateSpace", "Local"), {"Local", "World", "Simulation", "SimulationSpace"}))
        errors.append("Unsupported TorusLocation branch: CoordinateSpace");
    for (const char *key : {"AlignTorusWithAxis", "EnableTorusKnotRadius", "EnableScale", "MaskSpawnGroup",
                            "OverrideRandomness", "OverrideSeed", "FixedRandomSeed"})
        if (input(op, key, false).get_type() != Variant::BOOL)
            errors.append(String("TorusLocation switch requires a constant boolean: ") + key);
    if (bool(input(op, "OverrideRandomness", false)) &&
        !named(mode(op, "RandomnessMode", "SimulationDefaults"),
               {"SimulationDefaults", "NewEnumerator0", "Deterministic", "Determinisitic", "NewEnumerator1"}))
        errors.append("Unsupported TorusLocation randomness mode.");
    Dictionary defaults;
    defaults["RadiusPosition"] = 1.0;
    defaults["UPosition"] = 0.0;
    defaults["VPosition"] = 0.0;
    defaults["SurfacePosition"] = 0.0;
    defaults["UDistribution"] = 0.0;
    defaults["VDistribution"] = 0.0;
    defaults["LargeRadius"] = 100.0;
    defaults["HandleRadius"] = 25.0;
    defaults["KnotHelixLoops"] = 2;
    defaults["KnotRingLoops"] = 5;
    defaults["TorusKnotTubeRadius"] = 10.0;
    defaults["NormalizedAngleAroundTorusAxis"] = 0.0;
    defaults["SpawnGroupMask"] = 0;
    defaults["TorusAxis"] = Array::make(0, 0, 1);
    defaults["NonUniformScale"] = Array::make(1, 1, 1);
    defaults["Offset"] = Array::make(0, 0, 0);
    defaults["TorusOrigin"] = reference("Particles.Position");
    Array keys = defaults.keys();
    for (int i = 0; i < keys.size(); ++i) {
        String key = keys[i], actual = type(input(op, key, defaults[key]), types);
        Variant v = defaults[key];
        bool valid = v.get_type() == Variant::ARRAY || v.get_type() == Variant::DICTIONARY
                         ? named(actual, {"vec3", "position"})
                     : named(key, {"KnotHelixLoops", "KnotRingLoops", "SpawnGroupMask"})
                         ? actual == "int"
                         : named(actual, {"float", "int"});
        if (!valid)
            errors.append("TorusLocation input has an unsupported type: " + key);
    }
    return errors;
}
bool Compiler::uses_box_point(const Ref<Resource> &op) {
    String name = op->get("module_name");
    return name == "BoxLocation" ||
           (name == "ShapeLocation" && named(mode(op, "ShapePrimitive", "Sphere"), {"Box/Plane", "Box", "Plane"}));
}
TypedArray<String> Compiler::shape_errors(const Ref<Resource> &op, const Dictionary &p) {
    TypedArray<String> errors;
    Dictionary defaults;
    defaults["ApplyToParticlePosition"] = "Apply";
    defaults["TransformMethod"] = "Default";
    if (!uses_box_point(op))
        defaults["RandomnessMode"] = "SimulationDefaults";
    String smode = mode(op, "ScaleMode", "Default");
    if (!named(smode, {"Default", "None", "Uniform", "NonUniform"}))
        errors.append("ShapeLocation supports the documented Default/Local transform branch only: ScaleMode");
    String torder = mode(op, "TransformOrder", "Scale/Rotate/Offset");
    if (!named(torder, {"Scale/Rotate/Offset", "Scale / Rotate / Offset", "Scale/Offset/Rotate", "Scale / Offset / Rotate"}))
        errors.append("ShapeLocation supports Scale/Rotate/Offset or Scale/Offset/Rotate transform order: " + torder);
    String rmode = mode(op, "RotationMode", "Default");
    if (!named(rmode, {"Default", "None", "AxisAngle", "Axis Angle", "YawPitchRoll", "Yaw/Pitch/Roll", "Yaw / Pitch / Roll", "EulerAngles", "Quaternion", "DirectSet"}))
        errors.append("Unsupported ShapeLocation RotationMode: " + rmode);
    String rspace = mode(op, "RotationCoordinateSpace", "Local");
    if (!named(rspace, {"Local", "World", "Simulation", "SimulationSpace"}))
        errors.append("Unsupported ShapeLocation RotationCoordinateSpace: " + rspace);
    Array keys = defaults.keys();
    String offset_mode = mode(op, "OffsetMode", "Default");
    if (!named(offset_mode, {"Default", "None"}) ||
        (offset_mode == "Default" && !named(mode(op, "OffsetCoordinateSpace", "Local"),
                                            {"Local", "World", "Simulation", "SimulationSpace"})))
        errors.append("Unsupported ShapeLocation offset mode or coordinate space.");
    for (int i = 0; i < keys.size(); ++i)
        if (!equal(mode(op, keys[i], defaults[keys[i]]), defaults[keys[i]]))
            errors.append("ShapeLocation supports the documented Default/Local transform branch only: " +
                          String(keys[i]));
    if (!bool(input(op, "UseOwnerScale", true)) ||
        mode(op, "ApplyOwnerScale", "Engine.Owner.Scale") != "Engine.Owner.Scale")
        errors.append("ShapeLocation requires owner scale.");
    String shape = mode(op, "ShapePrimitive", "Sphere");
    if (shape == "Sphere") {
        if (mode(op, "SphereDistribution", "Random") != "Random" ||
            mode(op, "HemisphereAngleType", "NormalizedAngle") != "NormalizedAngle" ||
            NBNativeValues::vector2(input(op, "HemisphereDistribution", Array::make(1, 1))) != Vector2(1, 1))
            errors.append("ShapeLocation Sphere supports random full-sphere distribution only.");
    } else if (shape == "Ring/Disc" || shape == "Ring" || shape == "Disc" || shape == "Box/Plane" || shape == "Box" || shape == "Plane") {
        // Supported in CPU and GPU builders.
    } else if (shape == "Cylinder") {
        if (!named(mode(op, "CylinderDistribution", "Random"), {"Random", "Direct", "Uniform", "NonUniform"}))
            errors.append("ShapeLocation Cylinder supports random distribution.");
        for (const char *key : {"CylinderRadius", "CylinderHeight"}) {
            Variant v = NBNativeValues::evaluate(input(op, key, 100.0), p);
            if (!number(v) || !std::isfinite(double(v)) || double(v) <= 0.0)
                errors.append(String("ShapeLocation Cylinder requires a positive finite constant/User ") +
                              key + "; degenerate surface-area divisions are unsupported.");
        }
    } else if (shape == "Torus") {
        // Torus primitive supported on GPU/CPU
    } else
        errors.append("ShapeLocation primitive is not implemented: " + shape);
    return errors;
}
TypedArray<String> Compiler::curl_errors(const Ref<Resource> &op, const Dictionary &types) const {
    TypedArray<String> errors;
    if (!NBNativeCurlNoise::valid_seed(input(op, "RandomSeed", 11)))
        errors.append("Curl Noise requires a constant signed32 RandomSeed.");
    for (const char *key : {"WritetoIntrinsicParameters", "RandomizeNoiseSample",
                            "ScaleCurlLookupByEngineOwnerScale", "MaskCurlNoise", "PanNoise"})
        if (input(op, key, false).get_type() != Variant::BOOL)
            errors.append(String("Curl Noise switch requires a constant Boolean: ") + key);
    if (!bool(input(op, "WritetoIntrinsicParameters", true)) || bool(input(op, "MaskCurlNoise", false)))
        errors.append("Curl Noise cone mask and output-only branches are not implemented yet.");
    if (!named(mode(op, "CoordinateSpace", "World"), {"World", "Local", "Simulation", "SimulationSpace"}))
        errors.append("Unsupported Curl Noise coordinate space.");
    for (const char *key : {"NoiseStrength", "NoiseFrequency"})
        if (!named(type(input(op, key, 10.0), types), {"float", "int"}))
            errors.append(String("Curl Noise requires a scalar input: ") + key);
    for (const char *key : {"RandomizationVector", "SamplePosition", "PanNoiseField"})
        if (!NBNativeAttributeValues::compatible(
                type(input(op, key,
                           String(key) == "SamplePosition" ? Variant(reference("Particles.Position"))
                                                           : Variant(Array::make(0.0, 0.0, 0.0))),
                     types),
                "vec3"))
            errors.append(String("Curl Noise requires a vector/position input: ") + key);
    return errors;
}
String Compiler::camera_offset(const Ref<Resource> &renderer) {
    auto *revision = NBNativeEffectRevision::current_revision;
    uint64_t id = renderer->get_instance_id();
    if (revision) {
        auto cached = revision->saved_camera_offsets.find(id);
        if (cached != revision->saved_camera_offsets.end())
            return cached->second;
    }
    String reference = "Particles.CameraOffset";
    Array bindings = renderer->get("bindings");
    for (int i = 0; i < bindings.size(); ++i) {
        Dictionary b = bindings[i];
        if (equal(b.get("name", ""), String("CameraOffset"))) {
            reference = bool(b.get("enabled", true)) ? NBNativeValues::enum_name(b.get("value", "None")) : String("None");
            break;
        }
    }
    if (revision) {
        Ref<Script> script = renderer->get_script();
        if (script.is_valid() && script->get_path() == "res://addons/angara_fx/document/nb_renderer.gd")
            revision->saved_camera_offsets.emplace(id, reference);
    }
    return reference;
}
TypedArray<String> Compiler::camera_errors(const Ref<Resource> &renderer, const Dictionary &types,
                                           const Dictionary &p, const Dictionary &layout) const {
    TypedArray<String> errors;
    if (!named(renderer->get("renderer_type"), {"SpriteRenderer", "MeshRenderer"}) ||
        mode(renderer, "SourceMode", "Particles") == "Emitter")
        return errors;
    String name = camera_offset(renderer);
    if (named(name, {"None", "", "Particles.CameraOffset"}))
        return errors;
    String actual = builtins.has(name) ? String(Array(builtins[name])[0]) : String(types.get(name, ""));
    if (actual != "float" ||
        !(name.begins_with("Particles.") || name.begins_with("Emitter.") || name.begins_with("User.")))
        errors.append("CameraOffset binding requires a supported declared float attribute: " + name);
    else if (name.begins_with("Emitter.") && !Dictionary(layout.get("declarations", Dictionary())).has(name))
        errors.append("CameraOffset emitter binding requires an explicitly authored float variable: " + name);
    else if (name.begins_with("User.") &&
             (!p.has(name) || !number(p[name]) || !std::isfinite(double(p[name]))))
        errors.append("CameraOffset user binding requires a supplied finite float value: " + name);
    return errors;
}
TypedArray<String> Compiler::written_errors(const Ref<Resource> &renderer, const Dictionary &layout) const {
    TypedArray<String> errors;
    Array unsupported;
    if (equal(renderer->get("renderer_type"), String("RibbonRenderer"))) {
        unsupported =
            Array::make("Particles.VisibilityTag", "Particles.RendererVisibilityTag");
    }
    Dictionary declarations = layout["declarations"];
    for (int i = 0; i < unsupported.size(); ++i)
        if (declarations.has(unsupported[i]))
            errors.append("A written attribute requires unsupported renderer consumption: " +
                          String(unsupported[i]));
    return errors;
}
Dictionary Compiler::spawn_order(const Ref<Resource> &emitter) {
    Dictionary result, order, all_slots, by_alias;
    Array errors, extra_ops;
    result["order"] = order;
    result["all_slots"] = all_slots;
    result["by_alias"] = by_alias;
    result["extra_ops"] = extra_ops;
    result["errors"] = errors;
    Dictionary lineage = emitter->get("source_lineage");
    if (!bool(lineage.get("compiled_spawn_order_available", false)))
        return result;
    Variant raw = lineage.get("compiled_spawn_attributes", Variant());
    if (raw.get_type() != Variant::ARRAY || !bool(lineage.get("verified", false))) {
        errors.append("Compiled SpawnInfo order requires verified source lineage.");
        return result;
    }
    Ref<Resource> stage = emitter->call("get_stage", "EmitterUpdate");
    if (stage.is_null())
        return result;
    Array rows = raw, used, ops = stage->get("operations");
    String prefix = String(lineage.get("native_unique_name", "")) + ".";
    for (int r = 0; r < rows.size(); ++r) {
        if (rows[r].get_type() != Variant::STRING)
            continue;
        String attr = rows[r];
        if (!attr.begins_with(prefix))
            continue;
        String rest = attr.substr(prefix.length());
        int dot = rest.find(".");
        if (dot > 0) {
            String alias_key = rest.substr(0, dot);
            if (!by_alias.has(alias_key))
                by_alias[alias_key] = r;
        }
    }
    for (int i = 0; i < ops.size(); ++i) {
        Ref<Resource> op = ops[i];
        String name = op->get("module_name");
        if (!named(name, {"SpawnRate", "SpawnBurst_Instantaneous", "SpawnBurst_Instantaneous@1.0"}))
            continue;
        String alias = op->get("alias_name");
        if (alias.is_empty())
            alias = name.get_slice("@", 0).get_file();
        Array matches;
        for (int r = 0; r < rows.size(); ++r)
            if (rows[r].get_type() == Variant::STRING && String(rows[r]).begins_with(prefix + alias + "."))
                matches.append(r);
        if (matches.size() == 1 && !used.has(matches[0])) {
            used.append(matches[0]);
            all_slots[op->get("stable_id")] = matches[0];
            if (bool(op->get("enabled")))
                order[op->get("stable_id")] = matches[0];
        } else if (matches.size() > 1) {
            if (bool(op->get("enabled")))
                errors.append("Ambiguous native SpawnInfo binding for " + alias);
        } else if (bool(op->get("enabled"))) {
            extra_ops.append(op);
        }
    }
    return result;
}
namespace {
bool baseline_value_equal(const Variant &a, const Variant &b, int depth = 0) {
    if (depth > 64)
        return a == b;
    if ((a.get_type() == Variant::INT || a.get_type() == Variant::FLOAT) &&
        (b.get_type() == Variant::INT || b.get_type() == Variant::FLOAT)) {
        double da = double(a), db = double(b);
        if (std::isnan(da) && std::isnan(db))
            return true;
        return std::abs(da - db) <= 1e-6 * std::max(1.0, std::max(std::abs(da), std::abs(db)));
    }
    if (a.get_type() == Variant::COLOR && b.get_type() == Variant::ARRAY) {
        Color ca = a;
        Array ab = b;
        if (ab.size() != 4)
            return false;
        return baseline_value_equal(ca.r, ab[0], depth + 1) && baseline_value_equal(ca.g, ab[1], depth + 1) &&
               baseline_value_equal(ca.b, ab[2], depth + 1) && baseline_value_equal(ca.a, ab[3], depth + 1);
    }
    if (b.get_type() == Variant::COLOR && a.get_type() == Variant::ARRAY)
        return baseline_value_equal(b, a, depth + 1);
    if (a.get_type() == Variant::VECTOR2 && b.get_type() == Variant::VECTOR2) {
        Vector2 va = a, vb = b;
        return baseline_value_equal(va.x, vb.x, depth + 1) && baseline_value_equal(va.y, vb.y, depth + 1);
    }
    if (a.get_type() == Variant::VECTOR3 && b.get_type() == Variant::VECTOR3) {
        Vector3 va = a, vb = b;
        return baseline_value_equal(va.x, vb.x, depth + 1) && baseline_value_equal(va.y, vb.y, depth + 1) &&
               baseline_value_equal(va.z, vb.z, depth + 1);
    }
    if (a.get_type() == Variant::VECTOR4 && b.get_type() == Variant::VECTOR4) {
        Vector4 va = a, vb = b;
        return baseline_value_equal(va.x, vb.x, depth + 1) && baseline_value_equal(va.y, vb.y, depth + 1) &&
               baseline_value_equal(va.z, vb.z, depth + 1) && baseline_value_equal(va.w, vb.w, depth + 1);
    }
    if (a.get_type() == Variant::COLOR && b.get_type() == Variant::COLOR) {
        Color ca = a, cb = b;
        return baseline_value_equal(ca.r, cb.r, depth + 1) && baseline_value_equal(ca.g, cb.g, depth + 1) &&
               baseline_value_equal(ca.b, cb.b, depth + 1) && baseline_value_equal(ca.a, cb.a, depth + 1);
    }
    if (a.get_type() == Variant::ARRAY && b.get_type() == Variant::ARRAY) {
        Array aa = a, ab = b;
        if (aa.size() != ab.size())
            return false;
        for (int i = 0; i < aa.size(); ++i)
            if (!baseline_value_equal(aa[i], ab[i], depth + 1))
                return false;
        return true;
    }
    if (a.get_type() == Variant::DICTIONARY && b.get_type() == Variant::DICTIONARY) {
        Dictionary da = a, db = b;
        auto is_meta_key = [](const Variant &k) -> bool {
            if (k.get_type() != Variant::STRING && k.get_type() != Variant::STRING_NAME)
                return false;
            String s = k;
            return s == "line" || s == "column";
        };
        Array keys_a = da.keys();
        for (int i = 0; i < keys_a.size(); ++i) {
            if (is_meta_key(keys_a[i]))
                continue;
            if (!db.has(keys_a[i]) || !baseline_value_equal(da[keys_a[i]], db[keys_a[i]], depth + 1))
                return false;
        }
        Array keys_b = db.keys();
        for (int i = 0; i < keys_b.size(); ++i) {
            if (is_meta_key(keys_b[i]))
                continue;
            if (!da.has(keys_b[i]))
                return false;
        }
        return true;
    }
    if (a.get_type() == Variant::OBJECT && b.get_type() == Variant::DICTIONARY) {
        Ref<Resource> ra = a;
        Dictionary db = b;
        if (ra.is_valid() && db.has("resource_path"))
            return ra->get_path() == String(db["resource_path"]);
    }
    if (b.get_type() == Variant::OBJECT && a.get_type() == Variant::DICTIONARY)
        return baseline_value_equal(b, a, depth + 1);
    return a == b;
}
} // namespace
Dictionary Compiler::baseline_diff(const Ref<Resource> &effect, const Ref<Resource> &emitter) {
    Dictionary result, dirty_stages, edited_ops, removed_ops;
    result["has_baseline"] = false;
    result["any_dirty"] = false;
    result["dirty_stages"] = dirty_stages;
    result["edited_ops"] = edited_ops;
    result["removed_ops"] = removed_ops;
    if (effect.is_null() || emitter.is_null())
        return result;
    Dictionary baseline = effect->get("source_baseline");
    if (baseline.is_empty() || baseline.get("entities", Variant()).get_type() != Variant::DICTIONARY)
        return result;
    Dictionary entities = baseline["entities"];
    String em_stable = emitter->get("stable_id");
    String em_key = "emitter:" + em_stable;
    if (!entities.has(em_key))
        return result;
    result["has_baseline"] = true;
    Dictionary em_entity = entities[em_key];
    Dictionary em_children = em_entity.get("children", Dictionary());
    Array base_stage_keys = em_children.get("stages", Array());
    Dictionary base_stages_by_name;
    for (int i = 0; i < base_stage_keys.size(); ++i) {
        String sk = base_stage_keys[i];
        if (!entities.has(sk))
            continue;
        Dictionary se = entities[sk];
        Dictionary sf = se.get("fields", Dictionary());
        String sname = sf.get("stage_name", "");
        if (!sname.is_empty())
            base_stages_by_name[sname] = se;
    }
    Array live_stages = emitter->get("stages");
    for (int s = 0; s < live_stages.size(); ++s) {
        Ref<Resource> stage = live_stages[s];
        if (stage.is_null())
            continue;
        String stage_name = stage->get("stage_name");
        Array live_ops = stage->get("operations");
        Array stage_edited, stage_removed;
        bool stage_dirty = false;
        if (!base_stages_by_name.has(stage_name)) {
            if (!live_ops.is_empty()) {
                stage_dirty = true;
                for (int o = 0; o < live_ops.size(); ++o)
                    stage_edited.append(live_ops[o]);
            }
        } else {
            Dictionary base_stage = base_stages_by_name[stage_name];
            Array base_op_keys = Dictionary(base_stage.get("children", Dictionary())).get("operations", Array());
            Dictionary base_ops_by_id;
            Array base_op_ids;
            for (int i = 0; i < base_op_keys.size(); ++i) {
                String ok = base_op_keys[i];
                if (!entities.has(ok))
                    continue;
                Dictionary oe = entities[ok];
                Dictionary of = oe.get("fields", Dictionary());
                String oid = of.get("stable_id", "");
                if (oid.is_empty() && ok.contains(":"))
                    oid = ok.get_slice(":", 1);
                if (!oid.is_empty()) {
                    base_ops_by_id[oid] = oe;
                    base_op_ids.append(oid);
                }
            }
            Dictionary seen_ids;
            Array live_op_ids;
            for (int o = 0; o < live_ops.size(); ++o) {
                Ref<Resource> op = live_ops[o];
                if (op.is_null())
                    continue;
                String oid = op->get("stable_id");
                live_op_ids.append(oid);
                seen_ids[oid] = true;
                if (!base_ops_by_id.has(oid)) {
                    stage_dirty = true;
                    stage_edited.append(op);
                    continue;
                }
                Dictionary base_op = base_ops_by_id[oid];
                Dictionary bf = base_op.get("fields", Dictionary());
                bool op_changed = false;
                for (const char *field : {"module_name", "alias_name", "enabled", "operation_kind", "target_type"}) {
                    if (bf.has(field) && !baseline_value_equal(op->get(field), bf[field])) {
                        op_changed = true;
                        break;
                    }
                }
                if (!op_changed) {
                    Array base_in_keys = Dictionary(base_op.get("children", Dictionary())).get("inputs", Array());
                    Array live_inputs = op->get("inputs");
                    if (base_in_keys.size() != live_inputs.size()) {
                        op_changed = true;
                    } else {
                        for (int k = 0; k < live_inputs.size(); ++k) {
                            Ref<Resource> inp = live_inputs[k];
                            String ik = base_in_keys[k];
                            if (inp.is_null() || !entities.has(ik)) {
                                op_changed = true;
                                break;
                            }
                            Dictionary inf = Dictionary(entities[ik]).get("fields", Dictionary());
                            if (!baseline_value_equal(inp->get("input_name"), inf.get("input_name", Variant())) ||
                                !baseline_value_equal(inp->get("target_type"), inf.get("target_type", Variant())) ||
                                !baseline_value_equal(inp->get("value"), inf.get("value", Variant()))) {
                                op_changed = true;
                                break;
                            }
                        }
                    }
                }
                if (op_changed) {
                    stage_dirty = true;
                    stage_edited.append(op);
                }
            }
            if (live_op_ids.size() != base_op_ids.size()) {
                stage_dirty = true;
            } else {
                for (int i = 0; i < live_op_ids.size(); ++i) {
                    if (live_op_ids[i] != base_op_ids[i]) {
                        stage_dirty = true;
                        break;
                    }
                }
            }
            for (int i = 0; i < base_op_ids.size(); ++i) {
                String oid = base_op_ids[i];
                if (!seen_ids.has(oid)) {
                    stage_dirty = true;
                    Dictionary oe = base_ops_by_id[oid];
                    stage_removed.append(oe.get("fields", Dictionary()));
                }
            }
        }
        if (stage_dirty) {
            dirty_stages[stage_name] = true;
            edited_ops[stage_name] = stage_edited;
            removed_ops[stage_name] = stage_removed;
        }
    }
    result["any_dirty"] = !dirty_stages.is_empty();
    return result;
}
Vector3 Compiler::mesh_scale(const Ref<Resource> &emitter) {
    Array stages = emitter->get("stages");
    for (int i = 0; i < stages.size(); ++i) {
        Ref<Resource> stage = stages[i];
        if (!named(stage->get("stage_name"), {"ParticleSpawn", "ParticleUpdate"}))
            continue;
        Array ops = stage->get("operations");
        for (int o = 0; o < ops.size(); ++o) {
            Ref<Resource> op = ops[o];
            if (!bool(op->get("enabled")))
                continue;
            if (named(op->get("module_name"), {"Particles.Scale", "ScaleMeshSize"}) ||
                (equal(op->get("module_name"), String("V2/InitializeParticle")) &&
                 mode(op, "MeshScaleMode", "Unset") != "Unset"))
                return Vector3();
        }
    }
    return Vector3(1, 1, 1);
}
int64_t Compiler::dynamic_mask(const Dictionary &plan, const Ref<Resource> &renderer) const {
    int64_t mask = 0;
    for (int index = 0; index < 4; ++index) {
        String suffix = index == 0 ? String() : String::num_int64(index), key = "DynamicMaterial" + suffix,
               expected = "Particles.DynamicMaterialParameter" + suffix;
        String name = NBNativeRendererFilter::binding_reference(renderer, key, key + "Binding", expected);
        bool emitter_mode = mode(renderer, "SourceMode", "Particles") == "Emitter";
        if (named(renderer->get("renderer_type"), {"SpriteRenderer", "MeshRenderer"}) &&
            (emitter_mode || name != expected)) {
            if (!named(name, {"", "None"})) {
                bool host = NBNativeRendererFilter::host_binding(renderer, key, key + "Binding", name),
                     particle = name.begins_with("Particles.") && !emitter_mode;
                Variant raw = input(renderer, key + "Binding");
                Dictionary types =
                    plan.get("renderer_parameter_types", plan.get("attribute_types", Dictionary()));
                if ((host || particle) &&
                    (types.has(name) ||
                     (raw.get_type() == Variant::DICTIONARY &&
                      equal(Dictionary(raw).get("bBindingExistsOnSource", Variant()), true))))
                    mask |= int64_t(15) << (index * 4);
            }
            continue;
        }
        bool enabled = true;
        Array bindings = renderer->get("bindings");
        for (int i = 0; i < bindings.size(); ++i) {
            Dictionary b = bindings[i];
            if (equal(b.get("name", ""), key))
                enabled =
                    bool(b.get("enabled", true)) && NBNativeValues::enum_name(b.get("value", "")) != "None";
        }
        if (!enabled)
            continue;
        if (bool(plan.get("native_vm_requested", false)) &&
            Dictionary(Dictionary(plan["attribute_layout"])["declarations"]).has(expected)) {
            mask |= int64_t(15) << (index * 4);
            continue;
        }
        Dictionary stages = plan["stages"];
        for (const char *stage : {"ParticleSpawn", "ParticleUpdate"}) {
            Array ops = stages.get(stage, Array());
            for (int i = 0; i < ops.size(); ++i) {
                Ref<Resource> op = ops[i];
                if (!bool(op->get("enabled")))
                    continue;
                if (equal(op->get("operation_kind"), String("assignment")) &&
                    equal(op->get("module_name"), expected))
                    mask |= int64_t(15) << (index * 4);
                if (named(op->get("module_name"),
                          {"DynamicMaterialParameters@1.0", "DynamicMaterialParameters@1.1", "DynamicMaterialParameters@1.2"}) &&
                    bool(input(op, "WriteParameterIndex" + String::num_int64(index), index == 0)))
                    mask |= int64_t(15) << (index * 4);
                if (index == 0 && nbauthored::is_random_color_module(String(op->get("module_name"))))
                    mask |= int64_t(15);
            }
        }
    }
    return mask;
}
} // namespace godot::nbcompiler
