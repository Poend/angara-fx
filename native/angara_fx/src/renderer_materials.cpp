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
    Dictionary program = material->get_meta("niagara_bridge_material_program", Dictionary());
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
    if (values.is_empty())
        return;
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
            Dictionary param_to_curve_kind;
            for (int a = 0; a < attrs.size(); ++a) {
                Dictionary attr = attrs[a], variable = attr.get("niagaraVariable", Dictionary()),
                           child = attr.get("niagaraChildVariable", Dictionary());
                String key = variable.get("name", ""), child_name = child.get("name", "None");
                String parameter = attr.get("materialParameterName", "");
                if (parameter.is_empty())
                    continue;
                if (child_name == "Color Curve") {
                    param_to_key[parameter] = key;
                    param_to_curve_kind[parameter] = 1;
                } else if (child_name == "Float Curve") {
                    param_to_key[parameter] = key;
                    param_to_curve_kind[parameter] = 2;
                } else if (child_name == "None") {
                    param_to_key[parameter] = key;
                    param_to_curve_kind[parameter] = 0;
                }
            }
            Array materials = renderer["materials"];
            for (int m = 0; m < materials.size(); ++m) {
                Ref<ShaderMaterial> mat = materials[m];
                if (mat.is_null())
                    continue;
                Dictionary program = mat->get_meta("niagara_bridge_material_program", Dictionary());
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
                    entry["mat_idx"] = m;
                    entry["uniform"] = uniform_name;
                    entry["ck"] = ck;
                    entry["param"] = pname;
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
    for (int i = 0; i < cached.size(); ++i) {
        Dictionary entry = cached[i];
        int m = int(entry["mat_idx"]);
        if (m < 0 || m >= materials.size())
            continue;
        Ref<ShaderMaterial> mat = materials[m];
        if (mat.is_null())
            continue;
        String key = entry["key"];
        String uniform_name = entry["uniform"];
        int ck = int(entry["ck"]);
        if (ck > 0) {
            String pname = entry["param"];
            if (!curve_luts.has(pname)) {
                curve_luts[pname] = bake_curve_lut(values.get(key, Variant()), ck == 1);
                luts_dirty = true;
                mat->set_shader_parameter(uniform_name, curve_luts[pname]);
            }
            continue;
        }
        if (!values.has(key))
            continue;
        Variant val = values[key];
        if (val.get_type() == Variant::ARRAY) {
            Array a = val;
            if (a.size() >= 4)
                mat->set_shader_parameter(uniform_name,
                    Vector4(float(double(a[0])), float(double(a[1])), float(double(a[2])), float(double(a[3]))));
            else if (a.size() == 3)
                mat->set_shader_parameter(uniform_name,
                    Vector4(float(double(a[0])), float(double(a[1])), float(double(a[2])), 0.0f));
            else if (a.size() == 2)
                mat->set_shader_parameter(uniform_name,
                    Vector2(float(double(a[0])), float(double(a[1]))));
        } else if (val.get_type() == Variant::VECTOR3) {
            Vector3 v = val;
            mat->set_shader_parameter(uniform_name, Vector4(v.x, v.y, v.z, 0.0f));
        } else if (val.get_type() == Variant::VECTOR4) {
            mat->set_shader_parameter(uniform_name, val);
        } else if (val.get_type() == Variant::COLOR) {
            Color c = val;
            mat->set_shader_parameter(uniform_name, Vector4(c.r, c.g, c.b, c.a));
        } else if (val.get_type() == Variant::FLOAT || val.get_type() == Variant::INT) {
            mat->set_shader_parameter(uniform_name, val);
        } else if (val.get_type() == Variant::BOOL) {
            mat->set_shader_parameter(uniform_name, bool(val) ? 1.0f : 0.0f);
        }
    }
    if (luts_dirty)
        renderer["_baked_curve_luts"] = curve_luts;
}

Ref<ArrayMesh> NBNativeRendererGeometry::opaque_sections(const Dictionary &renderer, const Array &sections) {
    Ref<Mesh> original = renderer["full_mesh"];
    Ref<ArrayMesh> source = original;
    if (source.is_valid()) {
        Ref<ArrayMesh> retained = source->duplicate();
        for (int section = retained->get_surface_count() - 1; section >= 0; --section)
            if (!sections.has(section))
                retained->surface_remove(section);
        return retained;
    }
    Ref<ArrayMesh> result;
    result.instantiate();
    Array materials = renderer["materials"];
    for (int n = 0; n < sections.size(); ++n) {
        int section = sections[n];
        // Mesh exposes these as virtuals; concrete primitives do not have
        // ArrayMesh's public surface_get_format/primitive_type methods.
        Dictionary surface = RenderingServer::get_singleton()->mesh_get_surface(original->get_rid(), section);
        uint64_t flags = 0, format = surface.get("format", 0);
        for (int shift : {Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT, Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT,
                          Mesh::ARRAY_FORMAT_CUSTOM2_SHIFT, Mesh::ARRAY_FORMAT_CUSTOM3_SHIFT})
            flags |= format & (uint64_t(Mesh::ARRAY_FORMAT_CUSTOM_MASK) << shift);
        result->add_surface_from_arrays(
            Mesh::PrimitiveType(int64_t(surface.get("primitive", Mesh::PRIMITIVE_TRIANGLES))),
            original->surface_get_arrays(section), Array(), Dictionary(), flags);
        result->surface_set_material(result->get_surface_count() - 1, materials[section]);
    }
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
            Dictionary diagnostic;
            diagnostic["severity"] = "warning";
            diagnostic["code"] = "primitive_material_bounds_unverified";
            diagnostic["message"] =
                "Material component bounds are unverified: " + UtilityFunctions::str(reasons);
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
                width = std::min(capacity * 5, int64_t(1024)),
                height = int64_t(std::ceil(double(capacity * 5) / double(width)));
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
        int64_t offset = index * 5;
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
        material->set_shader_parameter("nb_particle_attribute_stride", 5);
    }
}
} // namespace godot
