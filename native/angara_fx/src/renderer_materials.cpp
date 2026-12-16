#include "renderer_geometry.h"
#include "renderer_filter.h"
#include "effect_revision.h"
#include "curve_evaluator.h"
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <cmath>
namespace godot {
namespace {
Ref<ImageTexture> bake_curve_lut(const Variant &curve_def, bool is_color) {
    Dictionary curve;
    if (curve_def.get_type() == Variant::STRING) {
        Variant parsed = JSON::parse_string(String(curve_def));
        if (parsed.get_type() == Variant::DICTIONARY)
            curve = parsed;
    } else if (curve_def.get_type() == Variant::DICTIONARY) {
        curve = curve_def;
    }
    const int W = 256;
    PackedByteArray bytes;
    bytes.resize(W * 4 * 4); // RGBAF
    float *dst = reinterpret_cast<float *>(bytes.ptrw());
    auto sample_channel = [](const Dictionary &ch, float t, float def_val) -> float {
        Array keys = ch.get("keys", Array());
        if (keys.is_empty())
            return def_val;
        int n = keys.size();
        if (n == 1)
            return float(double(Dictionary(keys[0]).get("value", def_val)));
        float t0 = float(double(Dictionary(keys[0]).get("time", 0.0)));
        if (t <= t0)
            return float(double(Dictionary(keys[0]).get("value", def_val)));
        float tn = float(double(Dictionary(keys[n - 1]).get("time", 1.0)));
        if (t >= tn)
            return float(double(Dictionary(keys[n - 1]).get("value", def_val)));
        for (int i = 0; i < n - 1; ++i) {
            Dictionary k0 = keys[i], k1 = keys[i + 1];
            float a = float(double(k0.get("time", 0.0)));
            float b = float(double(k1.get("time", 1.0)));
            if (t >= a && t <= b) {
                float u = (b - a) > 1e-6f ? (t - a) / (b - a) : 0.0f;
                float v0 = float(double(k0.get("value", def_val)));
                float v1 = float(double(k1.get("value", def_val)));
                return v0 + (v1 - v0) * u;
            }
        }
        return def_val;
    };
    for (int x = 0; x < W; ++x) {
        float t = float(x) / float(W - 1);
        if (is_color) {
            dst[x * 4 + 0] = sample_channel(curve.get("RedCurve", Dictionary()), t, t);
            dst[x * 4 + 1] = sample_channel(curve.get("GreenCurve", Dictionary()), t, t);
            dst[x * 4 + 2] = sample_channel(curve.get("BlueCurve", Dictionary()), t, t);
            dst[x * 4 + 3] = sample_channel(curve.get("AlphaCurve", Dictionary()), t, t);
        } else {
            float v = sample_channel(curve.get("FloatCurve", curve), t, t);
            dst[x * 4 + 0] = v;
            dst[x * 4 + 1] = v;
            dst[x * 4 + 2] = v;
            dst[x * 4 + 3] = v;
        }
    }
    Ref<Image> img = Image::create_from_data(W, 1, false, Image::FORMAT_RGBAF, bytes);
    return ImageTexture::create_from_image(img);
}
} // namespace
Ref<Material> NBNativeRendererGeometry::volume_material(const Ref<Material> &source, const Dictionary &volumes, bool copy) {
    Ref<ShaderMaterial> material = source;
    if (material.is_null() || volumes.is_empty())
        return source;
    Dictionary program = material->get_meta("angara_fx_material_program", Dictionary());
    Array bindings = program.get("bindings", Array());
    bool bound_any = false;
    for (int b = 0; b < bindings.size(); ++b) {
        Dictionary binding = bindings[b];
        String parameter = binding.get("parameter", "");
        if (String(binding.get("kind", "")) != "volume_texture" || !volumes.has(parameter))
            continue;
        if (copy && material.ptr() == source.ptr())
            material = source->duplicate();
        material->set_shader_parameter(binding["uniform"], volumes[parameter]);
        bound_any = true;
    }
    // Also support standalone Godot ShaderMaterials with sampler3D uniforms (no Unreal metadata required).
    Ref<Shader> shader = material->get_shader();
    if (shader.is_valid()) {
        Array uniforms = shader->get_shader_uniform_list();
        Array vol_keys = volumes.keys();
        Variant first_vol = vol_keys.is_empty() ? Variant() : volumes[vol_keys[0]];
        for (int u = 0; u < uniforms.size(); ++u) {
            Dictionary uni = uniforms[u];
            String uname = uni.get("name", "");
            String hint_str = uni.get("hint_string", "");
            if (uname.is_empty())
                continue;
            bool is_tex3d = hint_str.contains("Texture3D") ||
                            uname.to_lower().contains("volume") ||
                            uname.to_lower().contains("grid3d") ||
                            uname.to_lower() == "sim_rt";
            if (!is_tex3d)
                continue;
            Variant chosen;
            String uname_l = uname.to_lower();
            for (int k = 0; k < vol_keys.size(); ++k) {
                String vk = String(vol_keys[k]);
                String vk_l = vk.to_lower();
                String vk_short = vk_l.get_slice(".", vk_l.get_slice_count(".") - 1);
                if (vk_l == uname_l || vk_short == uname_l) {
                    chosen = volumes[vk];
                    break;
                }
            }
            if (chosen.get_type() == Variant::NIL &&
                (uname_l == "grid3d_volume" || uname_l == "volume_texture" ||
                 uname_l == "density_volume" || uname_l == "sim_rt" || uname_l == "fluid_volume")) {
                chosen = first_vol;
            }
            if (chosen.get_type() != Variant::NIL) {
                if (copy && material.ptr() == source.ptr())
                    material = source->duplicate();
                material->set_shader_parameter(uname, chosen);
                bound_any = true;
            }
        }
    }
    (void)bound_any;
    return material;
}

void NBNativeRendererGeometry::bind_renderer_volumes(Dictionary renderer, const Dictionary &targets) {
    // Live transient object paths are process-local. Resolve the signed
    // Niagara variable against the current publication, never by texture order.
    for (const Variant &raw_mat : Array(renderer.get("materials", Array()))) {
        Ref<ShaderMaterial> mat = raw_mat;
        if (mat.is_null() || !mat->has_meta("_nb_live_volume_sites")) continue;
        const Dictionary sites = mat->get_meta("_nb_live_volume_sites");
        Dictionary live;
        for (const Variant &name : sites.keys()) {
            const Dictionary site = sites[name];
            const String resolved = site.get("resolved", "");
            const String variable = site.get("variable", "");
            live[name] = targets.get(resolved, targets.get(variable, Variant()));
        }
        renderer["grid_volume_targets"] = targets;
        renderer["grid_volume_parameters"] = live;
        volume_material(mat, live, false);
        return;
    }
    if (targets.is_empty())
        return;
    Dictionary volumes;
    Variant raw = NBNativeRendererFilter::input(renderer["source"], "MaterialParameters");
    if (raw.get_type() == Variant::STRING)
        raw = JSON::parse_string(raw);
    if (raw.get_type() == Variant::DICTIONARY) {
        Array attrs = Dictionary(raw).get("attributeBindings", Array());
        for (int a = 0; a < attrs.size(); ++a) {
            Dictionary attr = attrs[a], variable = attr.get("niagaraVariable", Dictionary()),
                       child = attr.get("niagaraChildVariable", Dictionary());
            String key = variable.get("name", ""), child_name = child.get("name", "None");
            String parameter = attr.get("materialParameterName", "");
            if (targets.has(key) && targets[key].get_type() != Variant::NIL &&
                (child_name == "None" || child_name == "RenderTarget") && !parameter.is_empty())
                volumes[parameter] = targets[key];
        }
    }
    // Standalone Godot fallback: expose all Grid3D Texture3DRD outputs directly by key & short name.
    if (volumes.is_empty()) {
        Array tkeys = targets.keys();
        for (int i = 0; i < tkeys.size(); ++i) {
            String k = String(tkeys[i]);
            if (targets[k].get_type() == Variant::NIL)
                continue;
            volumes[k] = targets[k];
            String short_k = k.get_slice(".", k.get_slice_count(".") - 1);
            if (!short_k.is_empty() && !volumes.has(short_k))
                volumes[short_k] = targets[k];
        }
    }
    if (volumes.is_empty())
        return;
    renderer["grid_volume_targets"] = targets;
    renderer["grid_volume_parameters"] = volumes;
    Array materials = renderer["materials"];
    for (int m = 0; m < materials.size(); ++m)
        volume_material(materials[m], volumes, false);
}

void NBNativeRendererGeometry::bind_renderer_material_parameters(Dictionary renderer, const Dictionary &values) {
    // Cache parsed MaterialParameters -> (niagara_key, material_index, uniform_name, kind_code) once per renderer!
    // kind_code: 0 = scalar/vector, 1 = color_curve_lut, 2 = float_curve_lut
    Array cached;
    if (renderer.has("_cached_mat_param_bindings")) {
        cached = renderer["_cached_mat_param_bindings"];
    } else {
        Variant raw = NBNativeRendererFilter::input(renderer["source"], "MaterialParameters");
        if (raw.get_type() == Variant::STRING)
            raw = JSON::parse_string(raw);
        if (raw.get_type() == Variant::DICTIONARY) {
            Array attrs = Dictionary(raw).get("attributeBindings", Array());
            Dictionary param_to_key;
            Dictionary param_to_resolved;
            Dictionary param_to_curve_kind;
            for (int a = 0; a < attrs.size(); ++a) {
                Dictionary attr = attrs[a], variable = attr.get("niagaraVariable", Dictionary()),
                           resolved = attr.get("resolvedNiagaraVariable", Dictionary()),
                           child = attr.get("niagaraChildVariable", Dictionary());
                String key = variable.get("name", ""), res_key = resolved.get("name", ""),
                       child_name = child.get("name", "None");
                String parameter = attr.get("materialParameterName", "");
                if (parameter.is_empty())
                    continue;
                if (child_name == "Color Curve") {
                    param_to_key[parameter] = key;
                    param_to_resolved[parameter] = res_key;
                    param_to_curve_kind[parameter] = 1;
                } else if (child_name == "Float Curve") {
                    param_to_key[parameter] = key;
                    param_to_resolved[parameter] = res_key;
                    param_to_curve_kind[parameter] = 2;
                } else if (child_name == "None") {
                    param_to_key[parameter] = key;
                    param_to_resolved[parameter] = res_key;
                    param_to_curve_kind[parameter] = 0;
                }
            }
            Array materials = renderer["materials"];
            for (int m = 0; m < materials.size(); ++m) {
                Ref<ShaderMaterial> mat = materials[m];
                if (mat.is_null())
                    continue;
                Dictionary program = mat->get_meta("angara_fx_material_program", Dictionary());
                Array bindings = program.get("bindings", Array());
                for (int b = 0; b < bindings.size(); ++b) {
                    Dictionary binding = bindings[b];
                    String kind = binding.get("kind", "");
                    String pname = binding.get("parameter", "");
                    String uniform_name = binding.get("uniform", "");
                    if (kind == "volume_texture" || uniform_name.is_empty() || !param_to_key.has(pname))
                        continue;
                    int ck = int(param_to_curve_kind[pname]);
                    if ((ck > 0) != (kind == "texture"))
                        continue;
                    Dictionary entry;
                    entry["key"] = param_to_key[pname];
                    entry["resolved_key"] = param_to_resolved.get(pname, "");
                    entry["mat_idx"] = m;
                    entry["uniform"] = uniform_name;
                    entry["ck"] = ck;
                    entry["param"] = pname;
                    entry["scalar"] = kind == "scalar";
                    cached.append(entry);
                }
            }
        }
        renderer["_cached_mat_param_bindings"] = cached;
    }
    if (cached.is_empty())
        return;
    Array materials = renderer["materials"];
    Dictionary curve_luts = renderer.get("_baked_curve_luts", Dictionary());
    bool luts_dirty = false;
    Array trace;
    for (int i = 0; i < cached.size(); ++i) {
        Dictionary entry = cached[i];
        int m = int(entry["mat_idx"]);
        if (m < 0 || m >= materials.size())
            continue;
        Ref<ShaderMaterial> mat = materials[m];
        if (mat.is_null())
            continue;
        String key = entry["key"];
        String resolved_key = entry.get("resolved_key", "");
        String uniform_name = entry["uniform"];
        String pname = entry.get("param", "");
        int ck = int(entry["ck"]);
        String active_key;
        if (!key.is_empty() && values.has(key)) {
            active_key = key;
        } else if (!resolved_key.is_empty() && values.has(resolved_key)) {
            active_key = resolved_key;
        } else {
            // Normalize Emitter.<Name> <-> <EmitterName>.<Name> / User.<Name> fallback
            String suffix;
            int dot = key.find(".");
            if (dot >= 0)
                suffix = key.substr(dot + 1);
            else if (!resolved_key.is_empty() && resolved_key.find(".") >= 0)
                suffix = resolved_key.substr(resolved_key.find(".") + 1);
            if (!suffix.is_empty()) {
                String em_candidate = "Emitter." + suffix;
                String user_candidate = "User." + suffix;
                if (values.has(em_candidate))
                    active_key = em_candidate;
                else if (values.has(user_candidate))
                    active_key = user_candidate;
            }
        }
        Dictionary trace_row;
        trace_row["parameter"] = pname;
        trace_row["authored_key"] = key;
        trace_row["resolved_key"] = resolved_key;
        trace_row["matched_key"] = active_key;
        trace_row["uniform"] = uniform_name;
        trace_row["material_index"] = m;
        if (ck > 0) {
            if (!curve_luts.has(pname)) {
                curve_luts[pname] = bake_curve_lut(active_key.is_empty() ? Variant() : values.get(active_key, Variant()), ck == 1);
                luts_dirty = true;
                mat->set_shader_parameter(uniform_name, curve_luts[pname]);
            }
            trace_row["source"] = active_key.is_empty() ? "curve_default" : "curve_override";
            trace.append(trace_row);
            continue;
        }
        // Niagara allocates a renderer-store slot even when the system no
        // longer exposes its User float. The zeroed slot overrides the MIC
        // default. Keep unbound material parameters and DI children intact.
        if (active_key.is_empty() && bool(entry.get("scalar", false)) &&
            key.begins_with("User.") && key.length() > 5 && resolved_key == key) {
            mat->set_shader_parameter(uniform_name, 0.0);
            trace_row["source"] = "renderer_store_zero";
            trace_row["uniform_value"] = 0.0;
            trace.append(trace_row);
            continue;
        }
        if (active_key.is_empty()) {
            trace_row["source"] = "material_default";
            trace_row["uniform_value"] = mat->get_shader_parameter(uniform_name);
            trace.append(trace_row);
            continue;
        }
        Variant val = values[active_key];
        Variant applied;
        if (val.get_type() == Variant::ARRAY) {
            Array a = val;
            if (a.size() >= 4)
                applied = Vector4(float(double(a[0])), float(double(a[1])), float(double(a[2])), float(double(a[3])));
            else if (a.size() == 3)
                applied = Vector4(float(double(a[0])), float(double(a[1])), float(double(a[2])), 0.0f);
            else if (a.size() == 2)
                applied = Vector2(float(double(a[0])), float(double(a[1])));
        } else if (val.get_type() == Variant::VECTOR3) {
            Vector3 v = val;
            applied = Vector4(v.x, v.y, v.z, 0.0f);
        } else if (val.get_type() == Variant::VECTOR4) {
            applied = val;
        } else if (val.get_type() == Variant::COLOR) {
            Color c = val;
            applied = Vector4(c.r, c.g, c.b, c.a);
        } else if (val.get_type() == Variant::FLOAT || val.get_type() == Variant::INT) {
            applied = val;
        } else if (val.get_type() == Variant::BOOL) {
            applied = bool(val) ? 1.0f : 0.0f;
        }
        if (applied.get_type() != Variant::NIL) {
            mat->set_shader_parameter(uniform_name, applied);
            trace_row["source"] = "runtime_override";
            trace_row["uniform_value"] = applied;
        } else {
            trace_row["source"] = "material_default";
            trace_row["uniform_value"] = mat->get_shader_parameter(uniform_name);
        }
        trace.append(trace_row);
    }
    renderer["_mat_param_trace"] = trace;
    if (luts_dirty)
        renderer["_baked_curve_luts"] = curve_luts;
}

Ref<ArrayMesh> NBNativeRendererGeometry::opaque_sections(const Dictionary &renderer, const Array &sections) {
    Ref<Mesh> original = renderer["full_mesh"];
    Array materials = renderer.get("materials", Array());
    if (materials.is_empty() && renderer.has("mesh_binding") &&
        renderer["mesh_binding"].get_type() == Variant::DICTIONARY) {
        materials = Dictionary(renderer["mesh_binding"]).get("materials", Array());
    }
    Ref<Resource> src = renderer.get("source", Variant());
    String renderer_id = src.is_valid() ? String(src->get("stable_id")) : String(renderer.get("renderer_id", ""));
    if (renderer_id.is_empty())
        renderer_id = String("renderer_slot_") + String::num_int64(int64_t(renderer.get("index", 0)));
    String emitter_guid = String(renderer.get("emitter_guid", renderer.get("emitter_stable_id", "")));
    int64_t lod = int64_t(renderer.get("lod", (original.is_valid() && original->has_meta("angara_fx_lod"))
                                                  ? int64_t(original->get_meta("angara_fx_lod"))
                                                  : 0));
    Array material_slots = renderer.get("material_slots", Array());
    if (material_slots.is_empty() && original.is_valid() && original->has_meta("angara_fx_material_slots"))
        material_slots = original->get_meta("angara_fx_material_slots");

    auto make_section_key = [&](int64_t orig_section, int64_t remapped_section, const Ref<Material> &mat) -> Dictionary {
        int64_t mat_slot = orig_section;
        if (orig_section >= 0 && orig_section < material_slots.size())
            mat_slot = int64_t(material_slots[orig_section]);
        Dictionary key;
        key["emitter_guid"] = emitter_guid;
        key["renderer_id"] = renderer_id;
        key["lod"] = lod;
        key["section"] = orig_section;
        key["material_slot"] = mat_slot;
        key["original_surface_index"] = orig_section;
        key["remapped_surface_index"] = remapped_section;
        if (mat.is_valid()) {
            key["material_name"] = mat->get_name();
            if (mat->has_meta("angara_fx_material_program")) {
                Dictionary mp = mat->get_meta("angara_fx_material_program");
                if (mp.has("shader_sha256"))
                    key["shader_sha256"] = mp["shader_sha256"];
                Ref<Resource> g = mp.get("graph", Variant());
                if (g.is_valid()) {
                    Dictionary mprops = g->get("material_properties");
                    key["blend_mode"] = mprops.get("BlendMode", "BLEND_Opaque");
                }
            }
        }
        return key;
    };

    auto attach_section_key = [](const Ref<Material> &mat, const Dictionary &skey) {
        if (mat.is_null())
            return;
        // Preserve per-section keys even when two sections share the exact same Material instance.
        TypedArray<Dictionary> existing = mat->has_meta("angara_fx_section_keys")
                                              ? TypedArray<Dictionary>(mat->get_meta("angara_fx_section_keys"))
                                              : TypedArray<Dictionary>();
        bool dup = false;
        for (int i = 0; i < existing.size(); ++i) {
            Dictionary e = existing[i];
            if (int64_t(e.get("original_surface_index", -1)) == int64_t(skey.get("original_surface_index", -2)) &&
                String(e.get("renderer_id", "")) == String(skey.get("renderer_id", ""))) {
                dup = true;
                break;
            }
        }
        if (!dup)
            existing.append(skey);
        mat->set_meta("angara_fx_section_keys", existing);
        if (!mat->has_meta("angara_fx_section_key"))
            mat->set_meta("angara_fx_section_key", skey);
    };

    const int orig_surface_count = original.is_valid() ? original->get_surface_count() : 0;
    Array valid_sections;
    bool strictly_increasing = true;
    int64_t prev_sec = -1;
    for (int n = 0; n < sections.size(); ++n) {
        int64_t s = int64_t(sections[n]);
        if (s < 0 || s >= orig_surface_count)
            continue;
        if (s <= prev_sec)
            strictly_increasing = false;
        prev_sec = s;
        valid_sections.append(s);
    }

    Ref<ArrayMesh> source = original;
    Ref<ArrayMesh> result;
    PackedInt32Array kept_indices;
    TypedArray<Dictionary> section_keys;

    if (source.is_valid() && strictly_increasing) {
        result = source->duplicate();
        for (int section = result->get_surface_count() - 1; section >= 0; --section)
            if (!valid_sections.has(int64_t(section)))
                result->surface_remove(section);
        for (int n = 0; n < valid_sections.size() && n < result->get_surface_count(); ++n) {
            int orig_section = int(int64_t(valid_sections[n]));
            Ref<Material> mat;
            if (orig_section >= 0 && orig_section < materials.size())
                mat = materials[orig_section];
            else
                mat = result->surface_get_material(n);
            Dictionary skey = make_section_key(orig_section, n, mat);
            if (mat.is_valid()) {
                attach_section_key(mat, skey);
                result->surface_set_material(n, mat);
            }
            kept_indices.append(orig_section);
            section_keys.append(skey);
        }
    } else {
        result.instantiate();
        for (int n = 0; n < valid_sections.size(); ++n) {
            int orig_section = int(int64_t(valid_sections[n]));
            // Mesh exposes these as virtuals; concrete primitives do not have
            // ArrayMesh's public surface_get_format/primitive_type methods.
            Dictionary surface = RenderingServer::get_singleton()->mesh_get_surface(original->get_rid(), orig_section);
            uint64_t flags = 0, format = surface.get("format", 0);
            for (int shift : {Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT, Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT,
                              Mesh::ARRAY_FORMAT_CUSTOM2_SHIFT, Mesh::ARRAY_FORMAT_CUSTOM3_SHIFT})
                flags |= format & (uint64_t(Mesh::ARRAY_FORMAT_CUSTOM_MASK) << shift);
            result->add_surface_from_arrays(
                Mesh::PrimitiveType(int64_t(surface.get("primitive", Mesh::PRIMITIVE_TRIANGLES))),
                original->surface_get_arrays(orig_section), Array(), Dictionary(), flags);
            int remapped = result->get_surface_count() - 1;
            Ref<Material> mat;
            if (orig_section >= 0 && orig_section < materials.size())
                mat = materials[orig_section];
            else if (original.is_valid())
                mat = original->surface_get_material(orig_section);
            Dictionary skey = make_section_key(orig_section, remapped, mat);
            if (mat.is_valid()) {
                attach_section_key(mat, skey);
                result->surface_set_material(remapped, mat);
            }
            kept_indices.append(orig_section);
            section_keys.append(skey);
        }
    }
    PackedInt32Array kept_slots;
    for (int i = 0; i < section_keys.size(); ++i) {
        Dictionary sk = section_keys[i];
        kept_slots.append(int(int64_t(sk.get("material_slot", i))));
        result->set_meta("angara_fx_surface_slot_" + String::num_int64(i), sk);
    }
    result->set_meta("angara_fx_lod", lod);
    result->set_meta("angara_fx_original_surface_indices", kept_indices);
    result->set_meta("angara_fx_material_slots", kept_slots);
    result->set_meta("angara_fx_section_keys", section_keys);
    return result;
}
Array NBNativeRendererGeometry::primitive_bounds(Dictionary renderer, const Dictionary &bounds) {
    Array diagnostics, selected, materials = renderer["materials"];
    for (int n = 0; n < materials.size(); ++n) {
        Ref<ShaderMaterial> material = materials[n];
        if (material.is_valid() &&
            (material->get_shader_parameter("nb_mesh_bounds_min").get_type() != Variant::NIL ||
             material->get_shader_parameter("nb_object_world_center").get_type() != Variant::NIL))
            selected.append(material);
    }
    if (selected.is_empty())
        return diagnostics;
    if (NBNativeEffectRevision::current_revision) {
        NBNativeEffectRevision::current_revision->frame_material_signatures.clear();
        NBNativeEffectRevision::current_revision->frame_live_values.clear();
        NBNativeEffectRevision::current_revision->frame_shader_params.clear();
    }
    bool verified = bounds.get("verified", false);
    Variant reasons = bounds.get("diagnostics", Array());
    int64_t status = Array::make(verified, reasons).hash();
    Variant previous = renderer.get("primitive_bounds_status", Variant());
    if (previous.get_type() != Variant::INT || int64_t(previous) != status) {
        renderer["primitive_bounds_status"] = status;
        if (!verified) {
            Ref<Resource> src = renderer.get("source", Variant());
            String renderer_id = src.is_valid() ? String(src->get("stable_id")) : String(renderer.get("renderer_id", ""));
            String renderer_type = src.is_valid() ? String(src->get("renderer_type")) : String(renderer.get("renderer_type", ""));
            if (renderer_id.is_empty())
                renderer_id = src.is_null() ? String("composite") : String("renderer_slot_") + String::num_int64(int64_t(renderer.get("index", 0)));
            if (renderer_type.is_empty() && src.is_null())
                renderer_type = "CompositeRenderer";
            int64_t slot_index = renderer.get("index", 0);
            if (slot_index < 0)
                slot_index = 0;
            Dictionary diagnostic;
            diagnostic["severity"] = "warning";
            diagnostic["code"] = "primitive_material_bounds_unverified";
            diagnostic["scope"] = "renderer";
            diagnostic["source_bounds_unverified"] = true;
            diagnostic["renderer_slot"] = slot_index;
            if (!renderer_id.is_empty())
                diagnostic["renderer_id"] = renderer_id;
            if (!renderer_type.is_empty())
                diagnostic["renderer_type"] = renderer_type;
            diagnostic["material_count"] = selected.size();
            String slot_tag =
                renderer_id.is_empty()
                    ? String("slot=") + String::num_int64(slot_index)
                    : String("slot=") + String::num_int64(slot_index) + String(" renderer=") + renderer_id;
            diagnostic["message"] = "Material component bounds are unverified (" + slot_tag +
                                    String("): ") + UtilityFunctions::str(reasons);
            diagnostic["source_condition_type"] = "primitive_material_bounds_unverified";
            Dictionary sc;
            sc["type"] = "primitive_material_bounds_unverified";
            sc["detail"] = diagnostic["message"];
            sc["slot"] = slot_index;
            diagnostic["source_condition"] = sc;
            diagnostics.append(diagnostic);
        }
    }
    Dictionary box = bounds.get("primitive_local_bounds_cm", Dictionary());
    Variant world = bounds.get("world_bounds_godot",Variant());
    if(world.get_type()==Variant::AABB) {
        for(int i=0;i<selected.size();++i) {
            Ref<ShaderMaterial> material=selected[i];
            if(material->get_shader_parameter("nb_object_world_center").get_type()!=Variant::NIL)
                material->set_shader_parameter("nb_object_world_center",AABB(world).get_center());
        }
    }
    if (!bool(box.get("valid", false)))
        return diagnostics;
    Array minimum = box["min_cm"], maximum = box["max_cm"];
    Vector3 lo = Vector3(minimum[1], minimum[2], -double(maximum[0])) * .01;
    Vector3 size = Vector3(double(maximum[1]) - double(minimum[1]), double(maximum[2]) - double(minimum[2]),
                           double(maximum[0]) - double(minimum[0])) *
                   .01;
    for (int n = 0; n < selected.size(); ++n) {
        Ref<ShaderMaterial> material = selected[n];
        if(material->get_shader_parameter("nb_mesh_bounds_min").get_type()==Variant::NIL) continue;
        material->set_shader_parameter("nb_mesh_bounds_min", lo);
        material->set_shader_parameter("nb_mesh_bounds_size", size);
    }
    return diagnostics;
}
void NBNativeRendererGeometry::ribbon_relative_times(Dictionary renderer, const PackedFloat32Array &times) {
    if (times.size() > int64_t(renderer.get("relative_time_capacity", 0))) {
        int64_t capacity = std::max(int64_t(16), times.size() * 2),
                width = std::min(capacity * 6, int64_t(1024)),
                height = int64_t(std::ceil(double(capacity * 6) / double(width)));
        renderer["relative_time_capacity"] = capacity;
        Ref<Image> image = Image::create_empty(width, height, false, Image::FORMAT_RGBAF);
        renderer["relative_time_image"] = image;
        Ref<ImageTexture> texture = renderer.get("relative_time_texture", Variant());
        if (texture.is_valid())
            texture->set_image(image);
        else
            renderer["relative_time_texture"] = ImageTexture::create_from_image(image);
    }
    Ref<Image> image = renderer.get("relative_time_image", Variant());
    Ref<ImageTexture> texture = renderer.get("relative_time_texture", Variant());
    if (image.is_null() || texture.is_null())
        return;
    for (int64_t index = 0; index < times.size(); ++index) {
        int64_t offset = index * 6;
        image->set_pixel(offset % image->get_width(), offset / image->get_width(), Color(0, 0, 1, 1));
        offset += 4;
        image->set_pixel(offset % image->get_width(), offset / image->get_width(),
                         Color(times[index], 0, 0, 0));
    }
    texture->update(image);
    Array materials = renderer["materials"];
    for (int n = 0; n < materials.size(); ++n) {
        Ref<ShaderMaterial> material = materials[n];
        if (material.is_null())
            continue;
        material->set_shader_parameter("nb_particle_attributes", texture);
        material->set_shader_parameter("nb_particle_attributes_enabled", true);
        material->set_shader_parameter("nb_particle_attribute_stride", 6);
    }
}
} // namespace godot
