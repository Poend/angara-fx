#include "composite_renderer.h"
#include <godot_cpp/classes/image_texture.hpp>
#include "player_runtime_state.h"
#include "renderer_geometry.h"
#include "renderer_filter.h"
#include "raster_buffers.h"
#include "material_exposure.h"
#include "component_bounds.h"
#include "gpu_backend.h"
#include "gpu_buffers.h"
#include "gpu_persistent.h"
#include "value_evaluator.h"
#include <godot_cpp/classes/multi_mesh_instance3d.hpp>
#include <godot_cpp/classes/multi_mesh.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/templates/hashfuncs.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace godot {
namespace {
bool equal(const Variant &a, const Variant &b) {
    Variant result;
    bool valid = false;
    Variant::evaluate(Variant::OP_EQUAL, a, b, result, valid);
    return valid && bool(result);
}
String identity(const Dictionary &record) {
    return UtilityFunctions::str(record.get("emitter_stable_id", "")) + "/" +
           UtilityFunctions::str(record.get("renderer_stable_id", ""));
}
String identity(const Ref<Resource> &emitter, const Ref<Resource> &renderer) {
    return String(emitter->get("stable_id")) + "/" + String(renderer->get("stable_id"));
}
Node3D *instance(const Dictionary &renderer) {
    return Object::cast_to<Node3D>(renderer["instance"].get_validated_object());
}
void warning(Node *host, const String &code, const String &message) {
    Array diagnostics = host->get("diagnostics");
    Dictionary row;
    row["severity"] = "warning";
    row["code"] = code;
    row["scope"] = "system";
    row["message"] = message;
    row["source_condition_type"] = code;
    Dictionary sc;
    sc["type"] = code;
    sc["detail"] = message;
    row["source_condition"] = sc;
    if (host->has_method("_stamp_player_diagnostic_id"))
        row = host->call("_stamp_player_diagnostic_id", row);
    diagnostics.append(row);
}
void sync_composite_material_uniforms(const Ref<ShaderMaterial> &comp_mat, const Array &composite_contexts,
                                      const Ref<ShaderMaterial> &override_src_mat = Ref<ShaderMaterial>()) {
    if (comp_mat.is_null() || !comp_mat->has_meta("angara_fx_system_program"))
        return;
    Dictionary prog = comp_mat->get_meta("angara_fx_system_program");
    Array sys_contexts = prog.get("contexts", Array());
    Array aliases = prog.get("aliases", Array());
    const int count = std::min(sys_contexts.size(), aliases.size());
    for (int slot = 0; slot < count; ++slot) {
        Ref<ShaderMaterial> src_mat = override_src_mat;
        if (src_mat.is_null()) {
            for (int c = 0; c < composite_contexts.size(); ++c) {
                Dictionary state = composite_contexts[c];
                if (int(state.get("context_slot", -1)) != slot)
                    continue;
                Dictionary ren = state.get("renderer", Dictionary());
                Array ren_mats = ren.get("materials", Array());
                int surface = int(state.get("surface", 0));
                if (surface >= 0 && surface < ren_mats.size())
                    src_mat = ren_mats[surface];
                break;
            }
        }
        if (src_mat.is_null()) {
            Dictionary ctx = sys_contexts[slot];
            src_mat = ctx.get("material", Variant());
        }
        if (src_mat.is_null())
            continue;
        Dictionary mapping = aliases[slot];
        Array comp_keys = mapping.keys();
        for (int i = 0; i < comp_keys.size(); ++i) {
            String comp_key = comp_keys[i];
            String orig_key = mapping[comp_key];
            if (orig_key.is_empty() || orig_key.begins_with("nb_") || orig_key == "simulation_time")
                continue;
            Variant live_val = src_mat->get_shader_parameter(orig_key);
            if (live_val.get_type() == Variant::NIL)
                continue;
            Variant current = comp_mat->get_shader_parameter(comp_key);
            if (current.get_type() == Variant::OBJECT) {
                Object *object = current.get_validated_object();
                if (object && object->has_meta("_nb_view_source") &&
                    equal(object->get_meta("_nb_view_source"), live_val))
                    continue;
            }
            if (!equal(current, live_val))
                comp_mat->set_shader_parameter(comp_key, live_val);
        }
    }
}
bool has_camera_raster_pass(Node3D *host, Camera3D *camera, const Ref<ShaderMaterial> &comp_mat) {
    Variant surface_ref = host->get("_native_surface_pass");
    if (Object *wr = surface_ref.get_validated_object()) {
        if (wr->call("get_ref").get_validated_object() != nullptr)
            return true;
    }
    if (!camera)
        return false;
    Ref<Resource> compositor = NBNativeRendererGeometry::scene_compositor(camera);
    if (compositor.is_null())
        return false;
    Array effects = compositor->get("compositor_effects");
    const bool has_refraction =
        comp_mat.is_valid() && comp_mat->get_shader_parameter("nb_deferred_refraction").get_type() != Variant::NIL;
    for (int64_t i = 0; i < effects.size(); ++i) {
        Object *eff = effects[i].get_validated_object();
        if (!eff || !bool(eff->get("enabled")))
            continue;
        Ref<Script> scr = eff->get_script();
        if (scr.is_null())
            continue;
        String path = scr->get_path();
        if (path.ends_with("native_surface_pass.gd"))
            return true;
        if (has_refraction && path.ends_with("refraction_pass.gd"))
            return true;
    }
    return false;
}
int facing_mode_int(NBFacingMode mode) {
    switch (mode) {
        case NBFacingMode::Camera: return 0;
        case NBFacingMode::Plane: return 1;
        case NBFacingMode::Custom: return 2;
        case NBFacingMode::Position: return 3;
        case NBFacingMode::DistanceBlend: return 4;
        default: return 0;
    }
}
int alignment_mode_int(NBAlignmentMode mode) {
    switch (mode) {
        case NBAlignmentMode::Unaligned: return 0;
        case NBAlignmentMode::Velocity: return 1;
        case NBAlignmentMode::Custom: return 2;
        default: return 0;
    }
}
void write_cpu_sprite_record(float *dst, const NBGeometryRecord &r) {
    auto write_c = [&](int slot, const Color &c) {
        float *p = dst + slot * 4;
        p[0] = c.r;
        p[1] = c.g;
        p[2] = c.b;
        p[3] = c.a;
    };
    write_c(0, r.attributes);
    write_c(1, r.dynamic1);
    write_c(2, r.dynamic2);
    write_c(3, r.dynamic3);
    write_c(4, r.color);
    for (int col = 0; col < 3; ++col) {
        Vector3 axis = r.transform.basis.get_column(col);
        float *p = dst + (5 + col) * 4;
        p[0] = float(axis.x);
        p[1] = float(axis.y);
        p[2] = float(axis.z);
        p[3] = 0.f;
    }
    float *p8 = dst + 8 * 4;
    p8[0] = float(r.transform.origin.x);
    p8[1] = float(r.transform.origin.y);
    p8[2] = float(r.transform.origin.z);
    p8[3] = 1.f;
    const float det_sign = r.transform.basis.determinant() < 0 ? -1.f : 1.f;
    float *p9 = dst + 9 * 4;
    p9[0] = float(r.relative_time);
    p9[1] = float(r.context_slot);
    p9[2] = det_sign;
    p9[3] = 0.f;
    write_c(10, r.dynamic);
}
PackedByteArray pack_cpu_sprites_for_gpu(const std::vector<NBGeometryRecord> &pre,
                                         const std::vector<NBGeometryRecord> &post) {
    const size_t total = pre.size() + post.size();
    PackedByteArray out;
    if (total == 0)
        return out;
    out.resize(int64_t(total * NBNativeGPUPersistent::ATTRIBUTE_STRIDE * 16));
    float *base = reinterpret_cast<float *>(out.ptrw());
    size_t idx = 0;
    for (const auto &r : pre)
        write_cpu_sprite_record(base + (idx++) * NBNativeGPUPersistent::ATTRIBUTE_STRIDE * 4, r);
    for (const auto &r : post)
        write_cpu_sprite_record(base + (idx++) * NBNativeGPUPersistent::ATTRIBUTE_STRIDE * 4, r);
    return out;
}
int gpu_sort_mode_int(const Ref<Resource> &source) {
    String mode = NBNativeValues::enum_name(NBNativeRendererFilter::input(source, "SortMode", "None"));
    if (mode == "None")
        return 0;
    if (mode == "ViewDepth")
        return 1;
    if (mode == "ViewDistance")
        return 2;
    if (mode == "CustomAscending" || mode == "CustomDescending") {
        bool desc = (mode == "CustomDescending");
        String attr = NBNativeRendererFilter::binding_reference(source, "CustomSorting", "CustomSortingBinding", "");
        if (attr == "Particles.Age")
            return desc ? 4 : 3;
        if (attr == "Particles.NormalizedAge")
            return desc ? 6 : 5;
        if (attr == "Particles.Lifetime")
            return desc ? 8 : 7;
        if (attr == "Particles.ID")
            return desc ? 10 : 9;
        return -1;
    }
    return -1;
}
} // namespace
void NBNativeRendererGeometry::dispose_composite(Node *host) {
    if (auto *rev = NBNativeEffectRevision::current_revision) {
        rev->primitive_bounds_needed = -1;
        rev->non_hidden_emitters_cached = false;
        rev->composite_contexts_pod_checked = false;
        rev->cached_composite_ctxs.reset();
        rev->cached_indiv_renderers.reset();
        rev->cached_emitter_lc_words.clear();
        rev->all_lights_verified_empty = false;
        rev->particle_lights_clean = false;
        rev->native_surface_clean = false;
        rev->has_cached_user_lower = false;
        rev->has_curves_clean = false;
        rev->has_inst_params_clean = false;
        rev->cached_refr_mat_id = 0;
        rev->cached_refr_extras_ready = false;
        rev->cached_refr_textures = Dictionary();
        rev->cached_mm_buffers.clear();
        rev->cached_attr_bytes.clear();
    }
    host->call("_release_native_surface");
    if (auto *pst = NBPlayerStateStore::find(host); pst && pst->has_hybrid_gpu_composites) {
        Array hybrid_list = pst->hybrid_gpu_composites;
        for (int i = 0; i < hybrid_list.size(); ++i) {
            Dictionary entry = hybrid_list[i];
            Ref<RefCounted> hcomp = entry.get("composite", Variant());
            if (hcomp.is_valid())
                hcomp->call("dispose");
        }
        pst->hybrid_gpu_composites = Array();
        pst->has_hybrid_gpu_composites = false;
    }
    Ref<RefCounted> composite = host->get("_composite");
    if (composite.is_valid())
        composite->call("dispose");
    host->set("_composite", Variant());
    Array contexts = host->get("_composite_contexts");
    contexts.clear();
    Array emitters = host->get("_emitters");
    for (int n = 0; n < emitters.size(); ++n) {
        Dictionary emitter = emitters[n];
        emitter.erase("gpu_persistent_eligible");
        Array renderers = emitter["renderers"];
        for (int slot = 0; slot < renderers.size(); ++slot) {
            Dictionary renderer = renderers[slot];
            renderer["scoped_hidden"] = false;
            Ref<Resource> source = renderer["source"];
            auto *node = instance(renderer);
            if (String(source->get("renderer_type")) == "MeshRenderer" && renderer.has("full_mesh") && node) {
                auto *multi = Object::cast_to<MultiMeshInstance3D>(node);
                multi->get_multimesh()->set_mesh(renderer["full_mesh"]);
                if (bool(renderer.get("_instanced_transparent_priority", false))) {
                    Array mats = renderer.get("materials", Array());
                    for (int m = 0; m < mats.size(); ++m) {
                        Ref<Material> mat = mats[m];
                        if (mat.is_valid())
                            mat->set_render_priority(0);
                    }
                    multi->set_sorting_offset(0.0);
                    renderer.erase("_instanced_transparent_priority");
                }
            }
        }
    }
}
Ref<Material> NBNativeRendererGeometry::composite_ribbon_material(Node *host, const Ref<Resource> &source) {
    Variant raw = NBNativeRendererFilter::input(source, "MaterialUserParamBinding", Dictionary());
    if (raw.get_type() == Variant::STRING)
        raw = JSON::parse_string(raw);
    Dictionary binding = raw.get_type() == Variant::DICTIONARY ? Dictionary(raw) : Dictionary();
    String name = UtilityFunctions::str(Dictionary(binding.get("parameter", Dictionary())).get("name", ""));
    Variant value = Dictionary(host->get("_instance_parameters")).get(name, Variant());
    if (value.get_type() == Variant::NIL || value.get_type() == Variant::STRING)
        return source->get("material");
    return value.get_type() == Variant::OBJECT
               ? Ref<Material>(Object::cast_to<Material>(value.get_validated_object()))
               : Ref<Material>();
}
int64_t NBNativeRendererGeometry::composite_signature(Node3D *host, const Ref<Script> &exposure) {
    Ref<Resource> effect = host->get("effect");
    if (effect.is_null())
        return Array::make(host->get("use_scoped_sprite_rendering"), Variant()).hash();
    // One read-only signature evaluation may reference a shared material many
    // times. Keep this memo local: every new evaluation reads live graph,
    // shader, metadata and uniform values again, including silent edits.
    NBMaterialSignatureMemo graph_memo;
    // Custom document getters may mutate shared graphs during traversal. Only
    // stock data resources permit reuse across distinct material identities.
    auto stock=[](const Ref<Resource> &resource,const char *path) {
        Ref<Script> script=resource.is_valid() ? Ref<Script>(resource->get_script()) : Ref<Script>();
        return script.is_valid() && script->get_path()==path;
    };
    Ref<Script> host_script=host->get_script();
    bool plain=host_script.is_valid() && host_script->get_path()=="res://addons/angara_fx/runtime/effect_player.gd" &&
               stock(effect,"res://addons/angara_fx/document/nb_effect.gd");
    auto *revision = NBNativeEffectRevision::current_revision;
    Array source_emitters=plain && !revision ? Array(effect->get("emitters")) : Array();
    for(int64_t i=0;i<source_emitters.size() && plain;++i) {
        Ref<Resource> emitter=source_emitters[i];plain=stock(emitter,"res://addons/angara_fx/document/nb_emitter.gd");
        if(!plain) break;
        Array renderers=emitter->get("renderers");
        for(int64_t n=0;n<renderers.size() && plain;++n) {
            Ref<Resource> renderer=renderers[n];plain=stock(renderer,"res://addons/angara_fx/document/nb_renderer.gd");
            if(!plain) break;
            Array inputs=renderer->get("properties");
            for(int64_t slot=0;slot<inputs.size() && plain;++slot) plain=stock(inputs[slot],"res://addons/angara_fx/document/nb_input.gd");
        }
    }
    Array runtime_emitters=plain && !revision ? Array(host->get("_emitters")) : Array();
    for(int64_t i=0;i<runtime_emitters.size() && plain;++i) {
        Array renderers=Dictionary(runtime_emitters[i])["renderers"];
        for(int64_t n=0;n<renderers.size() && plain;++n) {
            Ref<Resource> source=Dictionary(renderers[n])["source"];
            plain=stock(source,"res://addons/angara_fx/document/nb_renderer.gd");
            if(!plain) break;
            Array inputs=source->get("properties");
            for(int64_t slot=0;slot<inputs.size() && plain;++slot) plain=stock(inputs[slot],"res://addons/angara_fx/document/nb_input.gd");
        }
    }
    std::unordered_map<uint64_t, Variant> material_signatures;
    auto signature = [&](const Ref<Material> &material) -> Variant {
        uint64_t id = material.is_valid() ? uint64_t(material->get_instance_id()) : 0;
        auto found = material_signatures.find(id);
        if (found != material_signatures.end())
            return found->second;
        if(!plain) graph_memo.clear();
        Variant value = NBNativeRasterBuffers::material_signature_memoized(material,graph_memo);
        material_signatures.emplace(id, value);
        return value;
    };
    Dictionary view;
    if (exposure.is_valid() && exposure->get_path() == "res://addons/angara_fx/runtime/material_view_exposure.gd") {
        static const bool physical_light_units = bool(ProjectSettings::get_singleton()->get_setting_with_override("rendering/lights_and_shadows/use_physical_light_units"));
        view = NBNativeMaterialExposure::for_camera(NBNativeRendererGeometry::render_camera(host), physical_light_units);
    } else {
        view = exposure->call("for_camera", NBNativeRendererGeometry::render_camera(host));
    }
    Array parts = Array::make(host->get("use_scoped_sprite_rendering"), effect->get("source_hash"),
                              effect->get("source_renderer_order"), host->get("_render_filter_enabled"),
                              host->get("_render_emitter_filter"), view["supported"]);
    Array sources = effect->get("emitters");
    for (int n = 0; n < sources.size(); ++n) {
        Ref<Resource> emitter = sources[n];
        parts.append(Array::make(emitter->get("stable_id"), emitter->get("enabled")));
        Array renderers = emitter->get("renderers");
        for (int slot = 0; slot < renderers.size(); ++slot) {
            Ref<Resource> renderer = renderers[slot];
            Variant sort_hint, sub_size, sub_blend;
            if (revision && plain) {
                auto &entry = revision->saved_renderer_inputs[renderer->get_instance_id()];
                if (!entry.composite_ready) {
                    entry.sort_order_hint = NBNativeRendererFilter::input(renderer, "SortOrderHint", 0);
                    entry.subimage_size = NBNativeRendererFilter::input(renderer, "SubImageSize", Array::make(1, 1));
                    entry.subimage_blend = NBNativeRendererFilter::input(renderer, "bSubImageBlend", false);
                    entry.composite_ready = true;
                }
                sort_hint = entry.sort_order_hint;
                sub_size = entry.subimage_size;
                sub_blend = entry.subimage_blend;
            } else {
                sort_hint = renderer->call("get_input", "SortOrderHint", 0);
                sub_size = renderer->call("get_input", "SubImageSize", Array::make(1, 1));
                sub_blend = renderer->call("get_input", "bSubImageBlend", false);
            }
            parts.append(Array::make(
                renderer->get("stable_id"), renderer->get("enabled"), renderer->get("renderer_type"),
                sort_hint, sub_size, sub_blend, signature(renderer->get("material"))));
        }
    }
    Array emitters = host->get("_emitters");
    for (int n = 0; n < emitters.size(); ++n) {
        Array renderers = Dictionary(emitters[n])["renderers"];
        for (int slot = 0; slot < renderers.size(); ++slot) {
            Dictionary renderer = renderers[slot];
            Ref<Resource> source = renderer["source"];
            String kind = source->get("renderer_type");
            parts.append(renderer.get("dynamic_mask", 0));
            if (kind == "MeshRenderer") {
                Dictionary binding = renderer["mesh_binding"];
                parts.append(Array::make(binding["mesh"], renderer["resource_parameter_values"],
                                         renderer.get("binding_invalid", false)));
                Array materials = binding["materials"];
                for (int index = 0; index < materials.size(); ++index)
                    parts.append(signature(materials[index]));
            } else if (kind == "RibbonRenderer")
                parts.append(signature(composite_ribbon_material(host, source)));
        }
    }
    if (!revision)
        return parts.hash();
    // Keep the public Array hash exactly, including the live material uniforms.
    // Slot 2 contains the entire imported system ordering and bounds document.
    if (!revision->saved_order_hash)
        revision->saved_order_hash = parts[2].recursive_hash(1);
    uint32_t hash = hash_murmur3_one_32(Variant::ARRAY);
    for (int64_t i = 0; i < parts.size(); ++i)
        hash = hash_murmur3_one_32(i == 2 ? *revision->saved_order_hash : parts[i].recursive_hash(1), hash);
    return int64_t(hash_fmix32(hash));
}
String NBNativeRendererGeometry::material_pass(const Ref<Material> &material, const Ref<Script> &program) {
    if (material.is_valid() && material->is_class("BaseMaterial3D"))
        return int64_t(material->get("transparency")) == 0 ? "opaque" : "unsealed";
    Ref<ShaderMaterial> shader = material;
    if (shader.is_null() || !Array(program->call("validate", shader)).is_empty())
        return "unsealed";
    Dictionary metadata = shader->get_meta("angara_fx_material_program");
    Ref<Resource> graph = metadata["graph"];
    String blend =
        UtilityFunctions::str(Dictionary(graph->get("material_properties")).get("BlendMode", "BLEND_Opaque"));
    if (blend == "BLEND_Opaque" || blend == "BLEND_Masked")
        return "opaque";
    return blend == "BLEND_Additive" || blend == "BLEND_Translucent" || blend == "BLEND_AlphaComposite" ? "transparent" : "unsupported";
}
void NBNativeRendererGeometry::composite_unavailable(Node *host, const String &message) {
    Array contexts = host->get("_composite_contexts");
    contexts.clear();
    Dictionary status = host->get("_scoped_status");
    Array errors = status["errors"];
    errors.append(message);
    warning(host, "scoped_transparency_unavailable", message);
}
namespace {
struct CachedComposedMaterial {
    Ref<ShaderMaterial> material;
    Array source_blends;
    bool mixed_blending = false;
    bool mixed_lighting = false;
};
std::mutex g_comp_mat_cache_mutex;
std::unordered_map<uint64_t, CachedComposedMaterial> g_comp_mat_cache;

Dictionary collect_host_verified_residency(Node3D *host, const Ref<Resource> &effect) {
    Dictionary out;
    if (effect.is_valid()) {
        TypedArray<StringName> mlist = effect->get_meta_list();
        for (int64_t mi = 0; mi < mlist.size(); ++mi) {
            String mk = String(mlist[mi]);
            if (mk.ends_with("verified_residency")) {
                Variant evr = effect->get_meta(mlist[mi]);
                if (evr.get_type() == Variant::DICTIONARY)
                    out.merge(Dictionary(evr), true);
            }
        }
        Variant se = effect->get("source_execution");
        if (se.get_type() == Variant::DICTIONARY) {
            Variant svr = Dictionary(se).get("verified_residency", Variant());
            if (svr.get_type() == Variant::DICTIONARY)
                out.merge(Dictionary(svr), true);
        }
    }
    if (host) {
        for (const char *mk : {"_nb_verified_residency", "_nb_texture_residency"}) {
            if (host->has_meta(mk)) {
                Variant hvr = host->get_meta(mk);
                if (hvr.get_type() == Variant::DICTIONARY)
                    out.merge(Dictionary(hvr), true);
            }
        }
    }
    return out;
}

String residency_dict_sig(const Dictionary &d) {
    if (d.is_empty())
        return String();
    Array parts;
    if (d.has("first_resident_asset_mip") || d.has("resident_mips") || d.has("mode") || d.has("profile_sha256")) {
        parts.append(Array::make(
            d.get("mode", ""),
            d.get("tick", -1),
            d.get("profile_sha256", d.get("manifest_sha256", "")),
            d.get("source_package_sha256", ""),
            d.get("first_resident_asset_mip", -1),
            d.get("resident_mips", -1)));
    }
    Array ks = d.keys();
    ks.sort();
    for (int64_t i = 0; i < ks.size(); ++i) {
        String k = ks[i];
        Variant v = d[k];
        if (v.get_type() == Variant::DICTIONARY) {
            Dictionary sub = v;
            parts.append(Array::make(
                k,
                sub.get("mode", ""),
                sub.get("tick", -1),
                sub.get("profile_sha256", sub.get("manifest_sha256", "")),
                sub.get("source_package_sha256", ""),
                sub.get("first_resident_asset_mip", -1),
                sub.get("resident_mips", -1)));
        }
    }
    return Variant(parts).stringify();
}

// Masked and opaque draws bypass the composite material compiler. Bind the
// observed SRV range on the player-local duplicate, never on the imported asset.
void sync_instance_views(Node3D *host, const Dictionary &records) {
    Array emitters = host->get("_emitters");
    for (int e = 0; e < emitters.size(); ++e) {
        Array renderers = Dictionary(emitters[e]).get("renderers", Array());
        for (int r = 0; r < renderers.size(); ++r) {
            Array materials = Dictionary(renderers[r]).get("materials", Array());
            for (int m = 0; m < materials.size(); ++m) {
                Ref<ShaderMaterial> mat = materials[m];
                if (mat.is_null() || mat->get_shader().is_null())
                    continue;
                if (!mat->has_meta("angara_fx_material_program"))
                    continue;
                Dictionary program = mat->get_meta("angara_fx_material_program");
                Ref<Resource> graph = program.get("graph", Variant());
                if (graph.is_null())
                    continue;
                String blend = Dictionary(graph->get("material_properties")).get("BlendMode", "BLEND_Opaque");
                if (blend != "BLEND_Masked" && blend != "BLEND_Opaque")
                    continue;
                TypedArray<Dictionary> params = mat->get_shader()->get_shader_uniform_list();
                for (int i = 0; i < params.size(); ++i) {
                    Dictionary param = params[i];
                    if (int64_t(param.get("type", 0)) != Variant::OBJECT)
                        continue;
                    String name = param["name"];
                    Ref<Texture2D> texture = mat->get_shader_parameter(name);
                    if (texture.is_null())
                        continue;
                    Ref<Texture2D> original = texture;
                    if (texture->has_meta("_nb_view_source"))
                        original = texture->get_meta("_nb_view_source");
                    if (!original->has_meta("angara_fx_native_texture"))
                        continue;
                    Dictionary info = original->get_meta("angara_fx_native_texture");
                    Dictionary row = records.get(info.get("source_path", ""), Dictionary());
                    int level = int(row.get("first_resident_asset_mip", 0)) - int(info.get("first_source_mip", 0));
                    if (!bool(row.get("resource_state_valid", false)) ||
                        row.get("source_package_sha256", "") != info.get("package_sha256", Variant()) ||
                        int(row.get("resident_mips", 0)) + level != int(info.get("mip_count", -1)))
                        level = 0;
                    if (level <= 0) {
                        if (texture != original)
                            mat->set_shader_parameter(name, original);
                        continue;
                    }
                    if (level == int(texture->get_meta("_nb_view_level", 0)))
                        continue;
                    Ref<Image> image = original->get_image();
                    if (image.is_null() || level > image->get_mipmap_count())
                        continue;
                    Ref<Image> tail = Image::create_from_data(std::max(1, image->get_width() >> level),
                        std::max(1, image->get_height() >> level), level < image->get_mipmap_count(),
                        image->get_format(), image->get_data().slice(image->get_mipmap_offset(level)));
                    if (tail.is_null() || tail->is_empty())
                        continue;
                    Ref<ImageTexture> view = ImageTexture::create_from_image(tail);
                    view->set_meta("_nb_view_source", original);
                    view->set_meta("_nb_view_level", level);
                    mat->set_shader_parameter(name, view);
                }
            }
        }
    }
}

String residency_material_sig(const Dictionary &ctx_vr, const Ref<ShaderMaterial> &mat) {
    Array parts;
    String cs = residency_dict_sig(ctx_vr);
    if (!cs.is_empty())
        parts.append(cs);
    if (mat.is_valid()) {
        if (mat->has_meta("verified_residency") &&
            mat->get_meta("verified_residency").get_type() == Variant::DICTIONARY)
            parts.append(residency_dict_sig(mat->get_meta("verified_residency")));
        if (mat->get_shader().is_valid()) {
            TypedArray<Dictionary> ulist = mat->get_shader()->get_shader_uniform_list();
            for (int64_t i = 0; i < ulist.size(); ++i) {
                Dictionary u = ulist[i];
                if (int64_t(u.get("type", 0)) != Variant::OBJECT)
                    continue;
                String uname = u.get("name", "");
                Variant uv = mat->get_shader_parameter(uname);
                if (uv.get_type() != Variant::OBJECT)
                    continue;
                Ref<Resource> tres = uv;
                if (tres.is_null())
                    continue;
                Variant tvr = tres->has_meta("niagara_verified_residency")
                                  ? tres->get_meta("niagara_verified_residency")
                                  : (tres->has_meta("verified_residency") ? tres->get_meta("verified_residency") : Variant());
                if (tvr.get_type() == Variant::DICTIONARY && !Dictionary(tvr).is_empty())
                    parts.append(uname + "=" + residency_dict_sig(tvr));
            }
        }
    }
    return parts.is_empty() ? String() : Variant(parts).stringify();
}
} // namespace

void clear_composite_material_cache() {
    std::lock_guard<std::mutex> lk(g_comp_mat_cache_mutex);
    g_comp_mat_cache.clear();
}

void NBNativeRendererGeometry::prepare_composite(Node3D *host, const Ref<Script> &composer,
                                                 const Ref<Script> &program,
                                                 const Ref<Script> &composite_type) {
    host->call("_dispose_composite");
    Dictionary status;
    status["mode"] = "separate_renderers";
    status["source_order_verified"] = false;
    status["shared_depth_verified"] = false;
    status["errors"] = Array();
    status["limitations"] = Array();
    host->set("_scoped_status", status);
    Ref<Resource> effect = host->get("effect");
    if (effect.is_null())
        return;
    auto fail = [&](const String &message) { host->call("_scoped_unavailable", message); };
    if (!bool(host->get("use_scoped_sprite_rendering"))) {
        fail("Scoped sprite rendering is disabled; separate transparent renderers do not reproduce native "
             "component-scoped ordering.");
        return;
    }
    Dictionary order = effect->get("source_renderer_order");
    String source_hash = effect->get("source_hash");
    if (!equal(order.get("schema_version", Variant()), 1) || !equal(order.get("verified", Variant()), true) ||
        !equal(order.get("source_dfs_sha256", ""), source_hash) || source_hash.is_empty()) {
        fail("Missing or stale verified native renderer order; separate transparent renderers use Godot "
             "bounds ordering.");
        return;
    }
    Variant priority = order.get("component_priority", Variant());
    if ((priority.get_type() != Variant::INT && priority.get_type() != Variant::FLOAT) ||
        !std::isfinite(double(priority)) || double(priority) != std::floor(double(priority)) ||
        double(priority) < -128. || double(priority) > 127.) {
        fail("Native component priority cannot be represented by Godot's [-128,127] material priority; no "
             "clamping is applied.");
        return;
    }
    Variant offset = order.get("component_distance_offset_cm", Variant());
    if ((offset.get_type() != Variant::INT && offset.get_type() != Variant::FLOAT) ||
        !std::isfinite(double(offset))) {
        fail("Native component sort distance offset must be finite.");
        return;
    }
    Variant raw_records = order.get("draw_order", Variant());
    if (raw_records.get_type() != Variant::ARRAY) {
        fail("Native renderer order is not an array.");
        return;
    }
    Array records = raw_records;
    Dictionary cached;
    for (int rank = 0; rank < records.size(); ++rank) {
        if (records[rank].get_type() != Variant::DICTIONARY ||
            !equal(Dictionary(records[rank]).get("draw_rank", Variant()), rank)) {
            fail("Native renderer order has a missing or noncontiguous rank.");
            return;
        }
        Dictionary record = records[rank];
        String key = identity(record);
        if (UtilityFunctions::str(record.get("emitter_stable_id", "")).is_empty() ||
            UtilityFunctions::str(record.get("renderer_stable_id", "")).is_empty() || cached.has(key)) {
            fail("Native renderer order has an empty or duplicate stable identity.");
            return;
        }
        cached[key] = record;
    }
    Dictionary active;
    Dictionary volume_renderers;
    Array emitters = host->get("_emitters");
    for (int n = 0; n < emitters.size(); ++n) {
        Ref<Resource> source = Dictionary(Dictionary(emitters[n])["plan"])["source"];
        if (source->has_meta("volume_renderer_id"))
            volume_renderers[source->get("stable_id")] = source->get_meta("volume_renderer_id");
    }
    PackedStringArray filter = host->get("_render_emitter_filter");
    Array sources = effect->get("emitters");
    for (int n = 0; n < sources.size(); ++n) {
        Ref<Resource> emitter = sources[n];
        if (!bool(emitter->get("enabled")))
            continue;
        Array renderers = emitter->get("renderers");
        for (int slot = 0; slot < renderers.size(); ++slot) {
            Ref<Resource> renderer = renderers[slot];
            if (!bool(renderer->get("enabled")))
                continue;
            String key = identity(emitter, renderer);
            if (active.has(key) || !cached.has(key)) {
                fail("An enabled renderer is new or has ambiguous identity outside the verified native "
                     "order.");
                return;
            }
            Dictionary record = cached[key];
            if (!equal(renderer->call("get_input", "SortOrderHint", 0),
                       record.get("sort_order_hint", Variant()))) {
                fail("An authored SortOrderHint differs from the cached source order; regenerate source "
                     "ordering evidence.");
                return;
            }
            // Retain the source-order check above, but never seal a material
            // that the source compiler removed. Dynamic bindings still draw.
            if (NBNativeRendererFilter::static_disabled(renderer))
                continue;
            if (bool(host->get("_authoring_preview")) && host->has_meta("_nb_preview_renderers") &&
                !Array(host->get_meta("_nb_preview_renderers")).has(renderer))
                continue;
            if (bool(host->get("_render_filter_enabled")) &&
                !filter.has(String(emitter->get("display_name"))))
                continue;
            String kind = renderer->get("renderer_type");
            const Variant volume_id = volume_renderers.get(emitter->get("stable_id"), Variant());
            const bool volume = volume_id.get_type() != Variant::NIL && volume_id == renderer->get("stable_id");
            if (volume_id.get_type() != Variant::NIL && !volume && kind == "MeshRenderer")
                continue; // The stock gas adapter validated this as its disabled debug slice.
            if (kind == "LightRenderer" || kind == "DecalRenderer" || kind == "ComponentRenderer")
                continue;
            String expected = kind == "SpriteRenderer"   ? "NiagaraSpriteRendererProperties"
                              : kind == "MeshRenderer"   ? "NiagaraMeshRendererProperties"
                              : kind == "RibbonRenderer" ? "NiagaraRibbonRendererProperties"
                              : kind == "VolumeRenderer" ? "NiagaraVolumeRendererProperties"
                                                         : "";
            if (expected.is_empty() || !equal(record.get("renderer_class", Variant()), expected)) {
                fail("The visible composite group requires verified sprite, mesh or ribbon renderer "
                     "geometry.");
                return;
            }
            Dictionary state;
            state["source"] = renderer;
            state["volume_proxy"] = volume;
            active[key] = state;
        }
    }
    Array composite_contexts = host->get("_composite_contexts");
    for (int n = 0; n < emitters.size(); ++n) {
        Dictionary emitter = emitters[n], plan = emitter["plan"];
        Array renderers = emitter["renderers"];
        for (int slot = 0; slot < renderers.size(); ++slot) {
            Dictionary renderer = renderers[slot];
            String key = identity(plan["source"], renderer["source"]);
            if (!active.has(key))
                continue;
            Dictionary state = active[key];
            if (!state.has("draws"))
                state["draws"] = Array();
            Array draws = state["draws"];
            Dictionary draw;
            draw["emitter"] = emitter;
            draw["renderer"] = renderer;
            draws.append(draw);
        }
    }
    TypedArray<Dictionary> contexts, partitions;
    struct InstancedTransparentSurface {
        Dictionary renderer;
        int64_t surface = 0;
        int64_t draw_rank = 0;
    };
    std::vector<InstancedTransparentSurface> instanced_transparent;
    const bool has_custom_surface_pass =
        has_camera_raster_pass(host, NBNativeRendererGeometry::render_camera(host),
                               Ref<ShaderMaterial>());
    for (int n = 0; n < records.size(); ++n) {
        Dictionary record = records[n];
        String key = identity(record);
        if (!active.has(key))
            continue;
        Dictionary source_state = active[key];
        if (!source_state.has("draws")) {
            fail("An enabled source renderer has a blocked simulation plan; the full composite group is "
                 "unavailable.");
            return;
        }
        Array draws = source_state["draws"];
        for (int slot = 0; slot < draws.size(); ++slot) {
            Dictionary draw = draws[slot], renderer = draw["renderer"];
            if (bool(renderer.get("binding_invalid", false))) {
                fail("An enabled mesh renderer has an invalid resource parameter binding; stale geometry is "
                     "not composed.");
                return;
            }
            Ref<Resource> source = renderer["source"];
            String type = source->get("renderer_type");
            if (type == "VolumeRenderer") {
                // Retain the validated record and its independent raymarch
                // mesh. Treating a volume as a sprite emits an empty pass.
                const Array materials = renderer.get("materials", Array());
                Ref<ShaderMaterial> integrated;
                if (!materials.is_empty()) integrated = materials[0];
                if (integrated.is_null() || !integrated->has_meta("_nb_grid_box")) {
                    fail("The active volume has no integrated material.");
                    return;
                }
                if (bool(integrated->get_meta("_nb_volume_after_translucency", false))) {
                    Array proxies = status.get("late_volume_instances", Array());
                    proxies.append(instance(renderer)->get_instance_id());
                    status["late_volume_instances"] = proxies;
                }
                continue;
            }
            int kind = type == "MeshRenderer" ? 3 : type == "RibbonRenderer" ? 2 : 1;
            Array selected = kind == 3
                                 ? Array(Dictionary(renderer["mesh_binding"])["materials"])
                                 : Array::make(kind == 2 ? Variant(composite_ribbon_material(host, source))
                                                         : source->get("material"));
            if (renderer.has("grid_volume_parameters")) {
                selected = selected.duplicate();
                for (int surface = 0; surface < selected.size(); ++surface)
                    selected[surface] = volume_material(selected[surface], renderer["grid_volume_parameters"], true);
            }
            bool mesh_instancing_eligible = false;
            if (kind == 3 && !has_custom_surface_pass && bool(renderer.get("attributes_supported", false))) {
                Dictionary em_dict = draw["emitter"];
                Dictionary em_plan = em_dict.get("plan", Dictionary());
                Dictionary layouts = em_plan.get("renderer_attributes", Dictionary());
                Dictionary layout = layouts.get(source, Dictionary());
                auto *multi = Object::cast_to<MultiMeshInstance3D>(instance(renderer));
                if (!bool(layout.get("emitter_source", false)) && multi && multi->get_multimesh().is_valid())
                    mesh_instancing_eligible = true;
            }
            TypedArray<int64_t> opaque, transparent, instanced;
            TypedArray<Dictionary> selected_surface_trace;
            for (int surface = 0; surface < selected.size(); ++surface) {
                if (bool(source_state.get("volume_proxy", false)) && kind == 3) {
                    instanced.append(surface);
                    instanced_transparent.push_back({renderer, surface, int64_t(record["draw_rank"])});
                    continue;
                }
                String pass = material_pass(selected[surface], program);
                {
                    Dictionary sinfo;
                    sinfo["original_surface_index"] = surface;
                    sinfo["pass"] = pass;
                    Ref<Material> smat = selected[surface];
                    if (smat.is_valid()) {
                        sinfo["material_name"] = smat->get_name();
                        if (smat->has_meta("angara_fx_material_program")) {
                            Dictionary mp = smat->get_meta("angara_fx_material_program");
                            if (mp.has("shader_sha256"))
                                sinfo["shader_sha256"] = mp["shader_sha256"];
                            Ref<Resource> g = mp.get("graph", Variant());
                            if (g.is_valid()) {
                                Dictionary mprops = g->get("material_properties");
                                String bmode = UtilityFunctions::str(mprops.get("BlendMode", "BLEND_Opaque"));
                                sinfo["blend_mode"] = bmode;
                                sinfo["has_opacity_mask"] = (bmode == "BLEND_Masked");
                            }
                        }
                    }
                    selected_surface_trace.append(sinfo);
                }
                if (pass == "opaque") {
                    opaque.append(surface);
                    continue;
                }
                if (pass != "transparent") {
                    fail(
                        "Composite geometry requires compatible compiled ShaderMaterials for every surface.");
                    return;
                }
                Array arrays;
                if (kind == 3) {
                    Ref<Mesh> mesh = Dictionary(renderer["mesh_binding"])["mesh"];
                    Dictionary metadata =
                        RenderingServer::get_singleton()->mesh_get_surface(mesh->get_rid(), surface);
                    if (int64_t(metadata.get("primitive", -1)) != Mesh::PRIMITIVE_TRIANGLES) {
                        fail("Composite mesh geometry requires triangle surfaces.");
                        return;
                    }
                    arrays = mesh->surface_get_arrays(surface);
                    if (mesh_instancing_eligible) {
                        const int64_t vcount =
                            arrays.size() > Mesh::ARRAY_VERTEX &&
                                    arrays[Mesh::ARRAY_VERTEX].get_type() == Variant::PACKED_VECTOR3_ARRAY
                                ? PackedVector3Array(arrays[Mesh::ARRAY_VERTEX]).size()
                                : 0;
                        Ref<ShaderMaterial> sel_mat = selected[surface];
                        Array ren_mats = renderer.get("materials", Array());
                        Ref<ShaderMaterial> ren_mat =
                            surface < ren_mats.size() ? Ref<ShaderMaterial>(ren_mats[surface]) : Ref<ShaderMaterial>();
                        const bool is_refractive =
                            sel_mat.is_valid() &&
                            sel_mat->get_shader_parameter("nb_deferred_refraction").get_type() != Variant::NIL;
                        if (vcount >= 512 && !is_refractive && ren_mat.is_valid()) {
                            instanced.append(surface);
                            instanced_transparent.push_back(
                                {renderer, surface, int64_t(record["draw_rank"])});
                            continue;
                        }
                    }
                }
                transparent.append(surface);
                Dictionary context;
                context["renderer"] = source;
                context["material"] = selected[surface];
                context["renderer_kind"] = kind;
                if (kind == 2) {
                    const bool accurate = String(source->call("get_input", "Shape", "Plane")).contains("MultiPlane") &&
                                          bool(source->call("get_input", "bEnableAccurateGeometry", false));
                    context["disable_ribbon_culling"] = !accurate &&
                        !bool(source->call("get_input", "bUseMaterialBackfaceCulling", false));
                }
                context["subimage_size"] =
                    NBNativeValues::vector2(source->call("get_input", "SubImageSize", Array::make(1, 1)));
                context["subimage_blend"] = bool(source->call("get_input", "bSubImageBlend", false));
                context["dynamic_mask"] = renderer["dynamic_mask"];
                Dictionary host_vr = collect_host_verified_residency(host, effect);
                if (!host_vr.is_empty())
                    context["verified_residency"] = host_vr;
                contexts.append(context);
                Dictionary submitted;
                submitted["emitter"] = draw["emitter"];
                submitted["renderer"] = renderer;
                submitted["source_rank"] = record["draw_rank"];
                submitted["context_slot"] = contexts.size() - 1;
                submitted["kind"] = kind;
                submitted["arrays"] = arrays;
                submitted["surface"] = surface;
                composite_contexts.append(submitted);
            }
            Dictionary partition;
            partition["renderer"] = renderer;
            partition["kind"] = kind;
            partition["opaque"] = opaque;
            partition["instanced"] = instanced;
            partition["transparent"] = transparent;
            renderer["_selected_surface_materials"] = selected_surface_trace;
            partitions.append(partition);
        }
    }
    auto apply_instanced_priorities = [&]() {
        if (instanced_transparent.empty())
            return;
        int64_t min_comp_rank = INT64_MAX, max_comp_rank = INT64_MIN;
        for (int n = 0; n < composite_contexts.size(); ++n) {
            int64_t r = int64_t(Dictionary(composite_contexts[n])["source_rank"]);
            if (r < min_comp_rank) min_comp_rank = r;
            if (r > max_comp_rank) max_comp_rank = r;
        }
        const int64_t base_prio = int64_t(priority);
        const double sort_off = -double(offset) * 0.01;
        for (const auto &item : instanced_transparent) {
            int64_t prio = base_prio;
            if (!composite_contexts.is_empty()) {
                if (item.draw_rank > max_comp_rank)
                    prio = std::min<int64_t>(127, base_prio + 1);
                else if (item.draw_rank < min_comp_rank)
                    prio = std::max<int64_t>(-128, base_prio - 1);
                else
                    prio = (item.draw_rank - min_comp_rank <= max_comp_rank - item.draw_rank)
                               ? std::max<int64_t>(-128, base_prio - 1)
                               : std::min<int64_t>(127, base_prio + 1);
            }
            Array mats = item.renderer.get("materials", Array());
            if (item.surface >= 0 && item.surface < mats.size()) {
                Ref<Material> mat = mats[item.surface];
                if (mat.is_valid())
                    mat->set_render_priority(int(prio));
            }
            if (auto *multi = Object::cast_to<MultiMeshInstance3D>(instance(item.renderer))) {
                multi->set_sorting_use_aabb_center(true);
                multi->set_sorting_offset(sort_off);
            }
            Dictionary rdict = item.renderer;
            rdict["_instanced_transparent_priority"] = true;
        }
    };
    if (contexts.is_empty()) {
        apply_instanced_priorities();
        status["mode"] = partitions.is_empty()
                             ? "no_enabled_renderers"
                             : (instanced_transparent.empty() ? "opaque_renderers" : "instanced_mesh_renderers");
        return;
    }
    // Check eligibility for persistent GPU-resident sprite rendering (zero per-frame
    // GPU->CPU readback and zero CPU vertex rebuild for 1 or more GPU sprite emitters).
    std::vector<Dictionary> gpu_quad_emitters;
    struct HybridGpuItem {
        Dictionary state;
        Dictionary context;
        Ref<ShaderMaterial> material;
        int64_t draw_rank = 0;
    };
    std::vector<HybridGpuItem> hybrid_gpu_items;
    {
        Ref<Script> host_script = host->get_script();
        const bool stock_host =
            host_script.is_valid() && host_script->get_path() == "res://addons/angara_fx/runtime/effect_player.gd";
        const bool gpu_env_ok = stock_host && host->is_inside_tree() &&
                                RenderingServer::get_singleton() != nullptr &&
                                RenderingServer::get_singleton()->get_rendering_device() != nullptr &&
                                !composite_contexts.is_empty();

        auto check_gpu_emitter_eligible = [&](const Dictionary &state, const Dictionary &ctx) -> bool {
            if (int64_t(state["kind"]) != 1)
                return false;
            Ref<ShaderMaterial> mat = ctx.get("material", Variant());
            if (mat.is_valid() && mat->get_shader_parameter("nb_deferred_refraction").get_type() != Variant::NIL)
                return false;
            Dictionary em = state["emitter"], plan = em["plan"], renderer = state["renderer"];
            if (String(plan.get("backend", "")) != "gpu_compute")
                return false;
            Ref<Resource> source = renderer["source"];
            auto *gpu = Object::cast_to<NBNativeGPUBackend>(static_cast<Object *>(em.get("gpu", Variant())));
            if (!gpu || plan.has("grid_stages") || !gpu->get_particle_reader_columns().is_empty() ||
                !Array(em.get("lights", Array())).is_empty())
                return false;
            // Ensure no other emitter reads this GPU emitter via ParticleReader.
            String gpu_name = Ref<Resource>(plan["source"])->get("display_name");
            for (int i = 0; i < emitters.size(); ++i) {
                Dictionary other = emitters[i];
                if (auto *ogpu = Object::cast_to<NBNativeGPUBackend>(static_cast<Object *>(other.get("gpu", Variant())))) {
                    Array cols = ogpu->get_particle_reader_columns();
                    for (int c = 0; c < cols.size(); ++c) {
                        if (String(Dictionary(cols[c]).get("emitter", "")) == gpu_name)
                            return false;
                    }
                }
            }
            if (gpu_sort_mode_int(source) < 0)
                return false;
            Dictionary fcfg = NBNativeRendererFilter::configuration(source, plan.get("attribute_types", Dictionary()));
            if (bool(fcfg.get("particle_tag", false)) || bool(fcfg.get("host_tag", false)) ||
                String(fcfg.get("enabled_name", "None")) != "None")
                return false;
            Dictionary layouts = plan.get("renderer_attributes", Dictionary());
            Dictionary layout = layouts.get(source, Dictionary());
            if (bool(layout.get("emitter_source", false)) || !Array(layout.get("fields", Array())).is_empty())
                return false;
            Dictionary smodes = renderer.get("sprite_modes", Dictionary());
            if (smodes.is_empty())
                smodes = NBNativeSpriteFacing::configuration(source, Dictionary());
            String facing = smodes.get("facing", "FaceCamera");
            String alignment = smodes.get("alignment", "Unaligned");
            if (!Array(smodes.get("errors", Array())).is_empty() || facing == "CustomFacingVector")
                return false;
            if (alignment == "VelocityAligned" &&
                String(smodes.get("velocity_attribute", "Particles.Velocity")) != "Particles.Velocity")
                return false;
            if (alignment == "CustomAlignment" &&
                String(smodes.get("alignment_attribute", "Particles.SpriteAlignment")) != "Particles.SpriteAlignment")
                return false;
            Array attr_layout = Dictionary(gpu->get_program()).get("attribute_layout", Array());
            for (int a = 0; a < attr_layout.size(); ++a) {
                String aname = Dictionary(attr_layout[a]).get("name", "");
                if (aname == "Particles.PivotOffset" || aname == "Particles.SpriteFacing" ||
                    aname == "Particles.SpriteAlignment" || aname == "Particles.Velocity")
                    return false;
            }
            String offset_ref = NBNativeRendererFilter::binding_reference(
                source, "CameraOffset", "CameraOffsetBinding", "Particles.CameraOffset");
            if (offset_ref.begins_with("Particles.") && offset_ref != "Particles.CameraOffset")
                return false;
            return true;
        };

        bool whole_eligible = gpu_env_ok;
        std::vector<int> gpu_ctx_indices;
        for (int n = 0; n < composite_contexts.size() && whole_eligible; ++n) {
            Dictionary state = composite_contexts[n];
            if (int64_t(state["kind"]) != 1) {
                whole_eligible = false;
                break;
            }
            Dictionary ctx = contexts[n];
            Ref<ShaderMaterial> mat = ctx.get("material", Variant());
            if (mat.is_valid() && mat->get_shader_parameter("nb_deferred_refraction").get_type() != Variant::NIL) {
                whole_eligible = false;
                break;
            }
            Dictionary em = state["emitter"], plan = em["plan"];
            if (String(plan.get("backend", "")) == "gpu_compute") {
                gpu_ctx_indices.push_back(n);
            }
        }
        if (whole_eligible && !gpu_ctx_indices.empty()) {
            for (int g_ctx : gpu_ctx_indices) {
                if (!check_gpu_emitter_eligible(composite_contexts[g_ctx], contexts[g_ctx])) {
                    whole_eligible = false;
                    break;
                }
            }
            if (whole_eligible) {
                for (int g_ctx : gpu_ctx_indices) {
                    Dictionary state = composite_contexts[g_ctx];
                    Dictionary em = state["emitter"];
                    em["gpu_persistent_eligible"] = true;
                    gpu_quad_emitters.push_back(em);
                }
                Dictionary first_ctx = contexts[0];
                first_ctx["gpu_quad_mode"] = true;
            }
        } else if (gpu_env_ok && !has_custom_surface_pass) {
            // Hybrid GPU-Persistent Sprite path for mixed effects (e.g. MeshRenderer/RibbonRenderer/Refraction
            // alongside eligible gpu_compute SpriteRenderer emitters). Each eligible GPU sprite emitter gets its
            // own zero-readback GPU quad composite with render_priority ordered against the CPU composite.
            std::vector<int> hybrid_indices;
            for (int n = 0; n < composite_contexts.size(); ++n) {
                Dictionary state = composite_contexts[n];
                Dictionary ctx = contexts[n];
                if (!check_gpu_emitter_eligible(state, ctx))
                    continue;
                // Only extract if this GPU emitter has no sibling enabled renderers that require CPU readback.
                Dictionary em = state["emitter"];
                Array em_rens = em.get("renderers", Array());
                int active_geom_renderers = 0;
                for (int r = 0; r < em_rens.size(); ++r) {
                    Ref<Resource> rsrc = Dictionary(em_rens[r]).get("source", Variant());
                    if (rsrc.is_valid() && bool(rsrc->get("enabled"))) {
                        String rt = rsrc->get("renderer_type");
                        if (rt != "LightRenderer" && rt != "DecalRenderer" && rt != "ComponentRenderer")
                            active_geom_renderers++;
                    }
                }
                if (active_geom_renderers == 1)
                    hybrid_indices.push_back(n);
            }
            // Only extract when at least 1 non-hybrid context remains (otherwise whole-composite handles it).
            if (!hybrid_indices.empty() && int(hybrid_indices.size()) < composite_contexts.size()) {
                std::vector<bool> extracted(size_t(composite_contexts.size()), false);
                for (int idx : hybrid_indices) {
                    Dictionary state = composite_contexts[idx];
                    Dictionary h_ctx = Dictionary(contexts[idx]).duplicate(false);
                    h_ctx["gpu_quad_mode"] = true;
                    TypedArray<Dictionary> single_ctxs;
                    single_ctxs.append(h_ctx);
                    Dictionary h_comp_res = composer->call("build", single_ctxs);
                    Variant h_cand = h_comp_res.get("material", Variant());
                    Ref<ShaderMaterial> h_mat =
                        h_cand.get_type() == Variant::OBJECT ? Ref<ShaderMaterial>(h_cand) : Ref<ShaderMaterial>();
                    if (bool(h_comp_res.get("supported", false)) &&
                        equal(h_comp_res.get("protocol_version", Variant()), 1) && h_mat.is_valid() &&
                        h_mat->has_meta("angara_fx_gpu_quad_mode")) {
                        HybridGpuItem item;
                        item.state = state;
                        item.context = h_ctx;
                        item.material = h_mat;
                        item.draw_rank = int64_t(state["source_rank"]);
                        hybrid_gpu_items.push_back(std::move(item));
                        extracted[size_t(idx)] = true;
                    }
                }
                if (!hybrid_gpu_items.empty()) {
                    TypedArray<Dictionary> kept_contexts;
                    Array kept_submitted;
                    for (int n = 0; n < composite_contexts.size(); ++n) {
                        if (extracted[size_t(n)])
                            continue;
                        Dictionary st = composite_contexts[n];
                        st["context_slot"] = kept_contexts.size();
                        kept_contexts.append(contexts[n]);
                        kept_submitted.append(st);
                    }
                    contexts = kept_contexts;
                    composite_contexts.clear();
                    for (int n = 0; n < kept_submitted.size(); ++n)
                        composite_contexts.append(kept_submitted[n]);
                    for (auto &hi : hybrid_gpu_items) {
                        Dictionary em = hi.state["emitter"];
                        em["gpu_persistent_eligible"] = true;
                        gpu_quad_emitters.push_back(em);
                    }
                }
            }
        }
    }
    auto build_composed_cached = [&](const TypedArray<Dictionary> &ctxs) -> Dictionary {
        const bool stock_composer =
            composer.is_valid() &&
            composer->get_path() == "res://addons/angara_fx/materials/conversion/system_material_composer.gd";
        if (!stock_composer)
            return composer->call("build", ctxs);
        Array key_parts;
        key_parts.append(int64_t(ctxs.size()));
        for (int i = 0; i < ctxs.size(); ++i) {
            Dictionary c = ctxs[i];
            Ref<ShaderMaterial> m = c.get("material", Variant());
            String res_sig = residency_material_sig(c.get("verified_residency", Dictionary()), m);
            Variant sc_v = c.has("section_contract")
                               ? c["section_contract"]
                               : (m.is_valid() && m->has_meta("section_contract") ? m->get_meta("section_contract")
                                                                                  : Variant());
            String sec_sig = sc_v.get_type() == Variant::DICTIONARY ? Variant(sc_v).stringify() : String();
            Variant dse = c.has("direct_specular_enabled")
                              ? c["direct_specular_enabled"]
                              : (m.is_valid() && m->has_meta("direct_specular_enabled")
                                     ? m->get_meta("direct_specular_enabled")
                                     : Variant());
            Variant dsp = c.has("direct_specular_participation")
                              ? c["direct_specular_participation"]
                              : (m.is_valid() && m->has_meta("direct_specular_participation")
                                     ? m->get_meta("direct_specular_participation")
                                     : Variant());
            String lm = String(c.get("lighting_model",
                                     (m.is_valid() && m->has_meta("lighting_model"))
                                         ? m->get_meta("lighting_model")
                                         : Variant("")));
            key_parts.append(Array::make(
                m.is_valid() ? int64_t(m->get_instance_id()) : int64_t(0),
                (m.is_valid() && m->get_shader().is_valid()) ? int64_t(m->get_shader()->get_instance_id()) : int64_t(0),
                int64_t(c.get("material_slot", i)),
                c.get("renderer_kind", 0),
                c.get("subimage_size", Vector2(1, 1)),
                c.get("subimage_blend", false),
                c.get("dynamic_mask", 0),
                c.get("gpu_quad_mode", false),
                c.get("disable_direct_specular",
                      m.is_valid() && m->has_meta("disable_direct_specular") &&
                          bool(m->get_meta("disable_direct_specular"))),
                dse, dsp, lm, sec_sig, res_sig));
        }
        const uint64_t ckey = uint64_t(key_parts.hash()) ^ (uint64_t(ctxs.size()) * 0x9e3779b97f4a7c15ULL);
        {
            std::lock_guard<std::mutex> lk(g_comp_mat_cache_mutex);
            auto it = g_comp_mat_cache.find(ckey);
            if (it != g_comp_mat_cache.end() && it->second.material.is_valid() &&
                it->second.material->get_shader().is_valid()) {
                Ref<ShaderMaterial> dup = it->second.material->duplicate(false);
                if (dup.is_valid()) {
                    Dictionary res;
                    res["supported"] = true;
                    res["protocol_version"] = 1;
                    res["material"] = dup;
                    res["source_blends"] = it->second.source_blends.duplicate();
                    res["mixed_blending"] = it->second.mixed_blending;
                    res["mixed_lighting"] = it->second.mixed_lighting;
                    return res;
                }
            }
        }
        Dictionary built = composer->call("build", ctxs);
        Variant cand = built.get("material", Variant());
        if (bool(built.get("supported", false)) && equal(built.get("protocol_version", Variant()), 1) &&
            cand.get_type() == Variant::OBJECT) {
            Ref<ShaderMaterial> sm = cand;
            if (sm.is_valid() && sm->get_shader().is_valid()) {
                CachedComposedMaterial entry;
                entry.material = sm->duplicate(false);
                entry.source_blends = Array(built.get("source_blends", Array())).duplicate();
                entry.mixed_blending = bool(built.get("mixed_blending", false));
                entry.mixed_lighting = bool(built.get("mixed_lighting", false));
                std::lock_guard<std::mutex> lk(g_comp_mat_cache_mutex);
                g_comp_mat_cache[ckey] = std::move(entry);
            }
        }
        return built;
    };
    Dictionary composed = build_composed_cached(contexts);
    Ref<ShaderMaterial> material;
    Variant candidate = composed.get("material", Variant());
    if (candidate.get_type() == Variant::OBJECT)
        material = candidate;
    if (!bool(composed.get("supported", false)) || !equal(composed.get("protocol_version", Variant()), 1) ||
        material.is_null()) {
        for (auto &em : gpu_quad_emitters)
            em.erase("gpu_persistent_eligible");
        Array errors = composed.get("errors", Array::make("unsupported protocol/material"));
        PackedStringArray messages;
        for (int n = 0; n < errors.size(); ++n)
            messages.append(UtilityFunctions::str(errors[n]));
        // Preserve monotonic SortOrderHint / source_renderer_order via render_priority in separate_renderers fallback.
        for (int n = 0; n < composite_contexts.size(); ++n) {
            Dictionary state = composite_contexts[n], ren = state["renderer"];
            int prio = std::clamp<int>(int(int64_t(state.get("source_rank", n))), -128, 127);
            Array mats = ren.get("materials", Array());
            for (int m = 0; m < mats.size(); ++m) {
                Ref<Material> mat = mats[m];
                if (mat.is_valid())
                    mat->set_render_priority(prio);
            }
        }
        fail("Composite material rejected: " + String("; ").join(messages));
        return;
    }
    Ref<RefCounted> composite = composite_type->call("new");
    host->set("_composite", composite);
    composite->call("configure", host, material, int64_t(priority), -double(offset) * .01);
    if (auto *native_comp = Object::cast_to<NBNativeCompositeRenderer>(composite.ptr())) {
        uint64_t refr_mask = 0;
        static const StringName sn_refr("nb_deferred_refraction");
        int n_ctx = std::min<int>(composite_contexts.size(), 64);
        for (int n = 0; n < n_ctx; ++n) {
            Dictionary state = composite_contexts[n], ren = state["renderer"];
            Array mats = ren.get("materials", Array());
            for (int m = 0; m < mats.size(); ++m) {
                Ref<ShaderMaterial> sm = mats[m];
                if (sm.is_valid() && sm->get_shader().is_valid() &&
                    sm->get_shader_parameter(sn_refr).get_type() != Variant::NIL) {
                    refr_mask |= (uint64_t(1) << n);
                    break;
                }
            }
        }
        native_comp->set_refractive_slot_mask(refr_mask);
    }
    Dictionary view = composite->call("update_view", NBNativeRendererGeometry::render_camera(host));
    if (!bool(view["supported"])) {
        host->call("_dispose_composite");
        fail(view["error"]);
        return;
    }
    host->call("_sync_renderer_primitive_bounds", composite->get("bounds_context"));
    for (int n = 0; n < emitters.size(); ++n) {
        Array renderers = Dictionary(emitters[n])["renderers"];
        for (int slot = 0; slot < renderers.size(); ++slot) {
            Ref<Resource> src = Dictionary(renderers[slot])["source"];
            String rtype = src.is_valid() ? String(src->get("renderer_type")) : String();
            if (rtype == "LightRenderer" || rtype == "DecalRenderer" || rtype == "ComponentRenderer" ||
                rtype == "VolumeRenderer")
                continue;
            instance(renderers[slot])->set_visible(false);
        }
    }
    bool non_sprite = false;
    for (int n = 0; n < composite_contexts.size(); ++n) {
        Dictionary state = composite_contexts[n], renderer = state["renderer"];
        instance(renderer)->set_visible(false);
        renderer["attributes_supported"] = true;
        non_sprite |= int64_t(state["kind"]) != 1;
    }
    int64_t opaque_count = 0;
    for (int n = 0; n < partitions.size(); ++n) {
        Dictionary partition = partitions[n], renderer = partition["renderer"];
        Array opaque = partition["opaque"], instanced = partition["instanced"],
              transparent = partition["transparent"];
        Array resident;
        resident.append_array(opaque);
        resident.append_array(instanced);
        renderer["scoped_hidden"] = resident.is_empty();
        opaque_count += opaque.size();
        if (int64_t(partition["kind"]) == 3 && !resident.is_empty() && !transparent.is_empty()) {
            if (partition.has("emitter") && partition["emitter"].get_type() == Variant::DICTIONARY) {
                Dictionary pem = partition["emitter"];
                Dictionary pplan = pem.get("plan", Dictionary());
                Ref<Resource> psrc = pplan.get("source", Variant());
                if (psrc.is_valid()) {
                    Dictionary plin = psrc->get("source_lineage");
                    Dictionary pcon = psrc->get("source_rng_contracts");
                    String eguid = String(pcon.get("source_emitter_guid",
                                                   plin.get("emitter_handle_guid",
                                                            plin.get("handle_guid", ""))));
                    if (!eguid.is_empty())
                        renderer["emitter_guid"] = eguid;
                    renderer["emitter_stable_id"] = psrc->get("stable_id");
                }
            }
            Object::cast_to<MultiMeshInstance3D>(instance(renderer))
                ->get_multimesh()
                ->set_mesh(opaque_sections(renderer, resident));
        }
    }
    apply_instanced_priorities();
    if (!hybrid_gpu_items.empty()) {
        int64_t min_comp_rank = INT64_MAX, max_comp_rank = INT64_MIN;
        for (int n = 0; n < composite_contexts.size(); ++n) {
            int64_t r = int64_t(Dictionary(composite_contexts[n])["source_rank"]);
            if (r < min_comp_rank) min_comp_rank = r;
            if (r > max_comp_rank) max_comp_rank = r;
        }
        const int64_t base_prio = int64_t(priority);
        const double sort_off = -double(offset) * 0.01;
        Camera3D *cam = NBNativeRendererGeometry::render_camera(host);
        Array hybrid_entries;
        for (auto &hi : hybrid_gpu_items) {
            int64_t prio = base_prio;
            if (!composite_contexts.is_empty()) {
                if (hi.draw_rank > max_comp_rank)
                    prio = std::min<int64_t>(127, base_prio + 1);
                else if (hi.draw_rank < min_comp_rank)
                    prio = std::max<int64_t>(-128, base_prio - 1);
                else
                    prio = (hi.draw_rank - min_comp_rank <= max_comp_rank - hi.draw_rank)
                               ? std::max<int64_t>(-128, base_prio - 1)
                               : std::min<int64_t>(127, base_prio + 1);
            }
            Ref<RefCounted> h_comp = composite_type->call("new");
            h_comp->call("configure", host, hi.material, prio, sort_off);
            h_comp->call("update_view", cam);
            Dictionary ren = hi.state["renderer"];
            ren["scoped_hidden"] = true;
            ren["attributes_supported"] = true;
            if (auto *inst = instance(ren))
                inst->set_visible(false);
            Dictionary entry;
            entry["composite"] = h_comp;
            entry["emitter"] = hi.state["emitter"];
            entry["renderer"] = ren;
            entry["source_rank"] = hi.draw_rank;
            hybrid_entries.append(entry);
        }
        auto &pst = NBPlayerStateStore::get(host);
        pst.hybrid_gpu_composites = hybrid_entries;
        pst.has_hybrid_gpu_composites = true;
    }
    Array limitations =
        Array::make("One transparent surface preserves renderer ranks within this component. Exact shared "
                    "depth still requires verified native bounds history and camera sort policy; "
                    "geometry-union fallback bounds are not native Niagara bounds.",
                    "Separate components at exactly equal sort depth retain engine-specific tie behavior.",
                    "CPU world-space geometry rebuild and upload cover every submitted sprite, mesh vertex "
                    "and ribbon vertex; no GPU-only batching performance claim.");
    status["mode"] = non_sprite ? "scoped_particle_surface" : "scoped_sprite_surface";
    status["source_order_verified"] = true;
    status["renderers"] = contexts.size() + int64_t(hybrid_gpu_items.size());
    status["hybrid_gpu_renderers"] = int64_t(hybrid_gpu_items.size());
    status["component_priority"] = int64_t(priority);
    status["component_distance_offset_cm"] = double(offset);
    status["bounds_mode"] = "current_geometry_union";
    status["limitations"] = limitations;
    status["opaque_surfaces"] = opaque_count;
    status["mixed_transparency_blending"] = composed.get("mixed_blending", false);
    status["mixed_lighting"] = composed.get("mixed_lighting", false);
    Array composed_blends = composed.get("source_blends", Array());
    Dictionary composed_parts = composed.get("parts", Dictionary());
    Array composed_modes = composed_parts.get("render_modes", Array());
    String actual_blend_mode = "blend_mix";
    if (composed_modes.has("blend_premul_alpha"))
        actual_blend_mode = "blend_premul_alpha";
    else if (composed_modes.has("blend_add"))
        actual_blend_mode = "blend_add";
    Ref<ShaderMaterial> composed_mat = composed.get("material", Variant());
    int64_t composed_mat_rid = composed_mat.is_valid() ? int64_t(composed_mat->get_rid().get_id()) : int64_t(0);
    TypedArray<Dictionary> ranks;
    for (int n = 0; n < composite_contexts.size(); ++n) {
        Dictionary state = composite_contexts[n], emitter = state["emitter"], plan = emitter["plan"],
                   renderer = state["renderer"];
        Ref<Resource> emitter_source = plan["source"], renderer_source = renderer["source"];
        String sblend = (n < composed_blends.size()) ? String(composed_blends[n]) : String();
        bool depth_test_disabled = false;
        int64_t src_mat_rid = 0;
        if (n < contexts.size()) {
            Ref<ShaderMaterial> cm = Dictionary(contexts[n]).get("material", Variant());
            if (cm.is_valid()) {
                src_mat_rid = int64_t(cm->get_rid().get_id());
                if (cm->has_meta("angara_fx_material_program")) {
                    Dictionary pm = cm->get_meta("angara_fx_material_program");
                    Ref<Resource> g = pm.get("graph", Variant());
                    if (g.is_valid())
                        depth_test_disabled = bool(Dictionary(g->get("material_properties")).get("bDisableDepthTest", false));
                }
            }
        }
        Dictionary row;
        row["pass_index"] = n;
        row["emitter"] = emitter_source->get("display_name");
        row["emitter_stable_id"] = emitter_source->get("stable_id");
        row["renderer_stable_id"] = renderer_source->get("stable_id");
        row["source_rank"] = state["source_rank"];
        row["context_slot"] = state["context_slot"];
        row["material_slot"] = int64_t(state.get("material_slot", 0));
        row["render_priority"] = int64_t(priority);
        row["actual_blend_mode"] = actual_blend_mode;
        row["composite_material_rid"] = composed_mat_rid;
        row["source_material_rid"] = src_mat_rid;
        if (!sblend.is_empty()) {
            row["source_blend"] = sblend;
            row["blend_src_rgb"] = (sblend == "BLEND_AlphaComposite" || actual_blend_mode == "blend_premul_alpha")
                                       ? "one"
                                       : "src_alpha";
            row["blend_dst_rgb"] = (sblend == "BLEND_Additive" && actual_blend_mode != "blend_premul_alpha")
                                       ? "one"
                                       : "one_minus_src_alpha";
            row["blend_src_alpha"] = (sblend == "BLEND_Additive") ? "zero" : "one";
            row["blend_dst_alpha"] = (sblend == "BLEND_Additive") ? "one" : "one_minus_src_alpha";
        }
        row["depth_write"] = false;
        row["depth_test"] = !depth_test_disabled;
        ranks.append(row);
    }
    status["draw_order"] = ranks;
    host->set_meta("_nb_active_residency_sig", residency_dict_sig(collect_host_verified_residency(host, effect)));
    if (!bool(Dictionary(host->get("_native_bounds_result")).get("verified", false)))
        warning(host, "scoped_transparency_bounds", limitations[0]);
}
void NBNativeRendererGeometry::sync_material_views(Node3D *host) {
    if (host && (host->has_meta("_nb_verified_residency") || host->has_meta("_nb_texture_residency") ||
                 host->has_meta("_nb_instance_view_sig"))) {
        Dictionary rows = collect_host_verified_residency(host, host->get("effect"));
        String sig = residency_dict_sig(rows);
        if (sig != String(host->get_meta("_nb_instance_view_sig", ""))) {
            sync_instance_views(host, rows);
            host->set_meta("_nb_instance_view_sig", sig);
        }
    }
}
void NBNativeRendererGeometry::synchronize_composite(Node3D *host, Camera3D *camera,
                                                     const Ref<Script> &compiler,
                                                     const Dictionary &builtins) {
    if (host && host->has_meta("_nb_active_residency_sig")) {
        Ref<Resource> eff = host->get("effect");
        const String cur_sig = residency_dict_sig(collect_host_verified_residency(host, eff));
        if (cur_sig != String(host->get_meta("_nb_active_residency_sig", "")))
            host->call("_prepare_composite");
    }
    Array contexts = host->get("_composite_contexts");
    // Only bypass the stock script adapter. Derived user implementations remain
    // observable even when a compatible resident particle buffer is available.
    const bool stock_view = NBNativeParticleView::stock_player_method(host, "_renderer_particle_view");
    const bool stock_visible = NBNativeParticleView::stock_player_method(host, "_render_emitter_visible");
    const bool stock_ctx_frame = NBNativeParticleView::stock_player_method(host, "_context_frame");
    const bool filter_enabled = stock_visible && bool(host->get("_render_filter_enabled"));
    const PackedStringArray emitter_filter = filter_enabled ? PackedStringArray(host->get("_render_emitter_filter")) : PackedStringArray();
    const Dictionary instance_params = host->get("_instance_parameters");
    auto *revision = NBNativeEffectRevision::current_revision;
    const bool stock_compiler = compiler.is_valid() && compiler->get_path() == "res://addons/angara_fx/compiler/effect_compiler.gd";
    const Transform3D global_xform = host->get_global_transform();

    auto resolve_offset_name = [&](const Ref<Resource> &renderer_source) -> String {
        if (revision && stock_compiler && renderer_source.is_valid()) {
            uint64_t rid = renderer_source->get_instance_id();
            auto found = revision->saved_camera_offsets.find(rid);
            if (found != revision->saved_camera_offsets.end())
                return found->second;
            String offset_ref = compiler->call("renderer_camera_offset_reference", renderer_source);
            revision->saved_camera_offsets.emplace(rid, offset_ref);
            return offset_ref;
        }
        return compiler->call("renderer_camera_offset_reference", renderer_source);
    };

    auto emitter_visible = [&](const Dictionary &emitter, const Dictionary &plan) -> bool {
        if (stock_visible) {
            Ref<Resource> emitter_source = plan["source"];
            return bool(emitter_source->get("enabled")) &&
                   (!filter_enabled || emitter_filter.has(String(emitter_source->get("display_name"))));
        }
        return bool(host->call("_render_emitter_visible", emitter));
    };

    auto build_input = [&](int n, std::vector<NBCompositeInput> &out_inputs) {
        Dictionary state = contexts[n], emitter = state["emitter"], renderer = state["renderer"];
        if (bool(emitter.get("curve_parameters_invalid", false)))
            return;
        Dictionary plan = emitter["plan"];
        Dictionary layouts = plan.get("renderer_attributes", Dictionary());
        Ref<Resource> renderer_source = renderer["source"];
        Dictionary layout = layouts.get(renderer_source, Dictionary());
        bool resident = stock_view && !bool(layout.get("emitter_source", false)) &&
                        NBNativeParticleView::for_emitter(emitter).is_valid();
        NBCompositeInput in;
        in.state = state;
        if (resident) {
            in.resident_rows = true;
        } else {
            Dictionary view = host->call("_renderer_particle_view", emitter, renderer_source);
            in.particles = view["particles"];
        }
        in.visible = emitter_visible(emitter, plan);
        in.offset_name = resolve_offset_name(renderer_source);
        out_inputs.push_back(std::move(in));
    };

    auto build_packet = [&](int n, Array &out_packets) {
        Dictionary state = contexts[n], emitter = state["emitter"], renderer = state["renderer"];
        if (bool(emitter.get("curve_parameters_invalid", false)))
            return;
        Dictionary packet;
        Dictionary plan = emitter["plan"];
        Dictionary layouts = plan.get("renderer_attributes", Dictionary());
        Ref<Resource> renderer_source = renderer["source"];
        Dictionary layout = layouts.get(renderer_source, Dictionary());
        bool resident = stock_view && !bool(layout.get("emitter_source", false)) &&
                        NBNativeParticleView::for_emitter(emitter).is_valid();
        Dictionary view;
        if (resident) {
            view["particles"] = Array();
            packet["resident_rows"] = true;
            packet["parameters"] = instance_params;
            packet["host"] = host;
        } else {
            view = host->call("_renderer_particle_view", emitter, renderer_source);
        }
        packet["state"] = state;
        packet["particles"] = view["particles"];
        packet["visible"] = emitter_visible(emitter, plan);
        packet["offset_name"] = resolve_offset_name(renderer_source);
        out_packets.append(packet);
    };

    Dictionary cached_ctx_frame;
    bool ctx_frame_ready = false;
    auto get_ctx_frame = [&]() -> Dictionary {
        if (!ctx_frame_ready) {
            if (stock_ctx_frame) {
                cached_ctx_frame["system"] = host->get("_system_state");
                cached_ctx_frame["parameters"] = instance_params;
                cached_ctx_frame["tick"] = host->get("_tick");
                cached_ctx_frame["batch"] = host->get("_context_batch_active");
                cached_ctx_frame["epoch"] = host->get("_context_epoch");
                cached_ctx_frame["simulation_time"] = host->get("simulation_time");
                cached_ctx_frame["source_transform"] = host->get("_step_source_end");
                cached_ctx_frame["spawning"] = false;
                cached_ctx_frame["spawn_execution"] = false;
            } else {
                cached_ctx_frame = host->call("_context_frame");
            }
            ctx_frame_ready = true;
        }
        return cached_ctx_frame;
    };

    Ref<RefCounted> native_bounds = host->get("_native_bounds");
    if (native_bounds.is_valid()) {
        Ref<NBNativeComponentBounds> native_cb = native_bounds;
        Dictionary stepped = (native_cb.is_valid() && native_cb->get_script().get_validated_object() == nullptr)
                                 ? native_cb->step(Array(), global_xform, 0., false, false)
                                 : Dictionary(native_bounds->call("step", Array(), global_xform, 0., false, false));
        host->set("_native_bounds_result", stepped);
        if (!Array(host->get("_native_bounds_omitted")).is_empty() && bool(stepped.get("verified", false)))
            host->call("_mark_partial_bounds");
    }
    Dictionary bounds_result = host->get("_native_bounds_result"), status = host->get("_scoped_status");
    status["native_bounds"] = bounds_result;
    const bool bounds_verified = bounds_result.get("verified", false);
    status["bounds_history_verified"] = bounds_verified;
    status["bounds_mode"] = bounds_verified ? "native_component_history" : "current_geometry_union";
    status["camera_view_vertices_separated"] = true;
    {
        Dictionary cam_sync;
        cam_sync["tick"] = host->get("_tick");
        cam_sync["has_camera"] = (camera != nullptr);
        if (camera != nullptr) {
            cam_sync["camera_id"] = int64_t(camera->get_instance_id());
            cam_sync["camera_origin"] = camera->get_global_position();
        }
        status["last_camera_sync"] = cam_sync;
    }

    auto make_gpu_pack_params_from = [&](const Dictionary &ge, const Dictionary &gr, int ctx_slot) -> NBGPUSpritePackParams {
        Dictionary gp = ge["plan"];
        Ref<Resource> gsrc = gr["source"];
        String off = resolve_offset_name(gsrc);
        const bool local = bool(gp["local_space"]);
        const Transform3D space = local ? global_xform : Transform3D();
        const NBSpriteFrame sf = prepare_sprite_frame(gr, camera, space);
        const NBCoverageFrame cf = prepare_coverage(gr.get("pixel_coverage", Dictionary()), camera);
        NBGPUSpritePackParams pack;
        pack.space_xform = sf.space;
        pack.vector_xform = sf.vector_transform;
        pack.camera_position = sf.camera_position;
        pack.has_camera = sf.has_camera;
        pack.view_right = sf.view_right;
        pack.view_up = sf.view_up;
        pack.view_forward = sf.view_forward;
        pack.view_col2 = sf.view.get_column(2);
        pack.facing_mode = facing_mode_int(sf.facing_mode);
        pack.alignment_mode = alignment_mode_int(sf.alignment_mode);
        pack.min_blend_cm = sf.min_blend_cm;
        pack.max_blend_cm = sf.max_blend_cm;
        pack.pivot = sf.pivot;
        pack.use_particle_camera_offset = (off == "Particles.CameraOffset");
        pack.shared_camera_offset =
            !off.begins_with("Particles.")
                ? camera_offset(off, Dictionary(), ge, get_ctx_frame(), builtins)
                : 0.;
        pack.coverage_enabled = cf.enabled;
        pack.coverage_forward = cf.forward;
        pack.coverage_blend = cf.blend;
        pack.coverage_width = cf.width;
        pack.coverage_scale = cf.scale;
        pack.context_slot = ctx_slot;
        pack.gpu_visible = emitter_visible(ge, gp);
        pack.sort_mode = gpu_sort_mode_int(gsrc);
        return pack;
    };

    const auto *pst_sync = NBPlayerStateStore::find(host);
    double mat_time = (pst_sync && pst_sync->has_resolved_material_time)
                          ? pst_sync->resolved_material_time
                          : double(host->get("simulation_time"));
    if (!pst_sync || !pst_sync->has_resolved_material_time) {
        Ref<RefCounted> sc = host->get("_source_clock");
        if (sc.is_valid())
            mat_time = std::max(mat_time, double(sc->get("engine_age")));
        if (host->has_meta("_nb_material_time_override")) {
            Variant mt_ov = host->get_meta("_nb_material_time_override");
            if (mt_ov.get_type() == Variant::FLOAT || mt_ov.get_type() == Variant::INT)
                mat_time = double(mt_ov);
        }
    }

    // Sync any Hybrid GPU-Persistent Sprite composites attached to this mixed effect.
    if (pst_sync && pst_sync->has_hybrid_gpu_composites) {
        Array hybrid_list = pst_sync->hybrid_gpu_composites;
        Variant h_bounds = bounds_verified
                               ? bounds_result["world_bounds_godot"]
                               : Variant(AABB(global_xform.origin - Vector3(25.f, 25.f, 25.f), Vector3(50.f, 50.f, 50.f)));
        for (int i = 0; i < hybrid_list.size(); ++i) {
            Dictionary entry = hybrid_list[i];
            Ref<RefCounted> h_comp_rc = entry.get("composite", Variant());
            Ref<NBNativeCompositeRenderer> h_comp = h_comp_rc;
            if (h_comp.is_null())
                continue;
            h_comp_rc->call("update_view", camera);
            Dictionary ge = entry["emitter"], gr = entry["renderer"];
            auto *gpu = Object::cast_to<NBNativeGPUBackend>(static_cast<Object *>(ge.get("gpu", Variant())));
            Ref<Resource> gsrc = gr["source"];
            bool ready = gpu && bool(ge.get("gpu_persistent_eligible", false)) &&
                         !bool(ge.get("gpu_failed", false)) &&
                         !bool(ge.get("curve_parameters_invalid", false)) &&
                         gpu_sort_mode_int(gsrc) >= 0;
            if (ready && !gpu->has_persistent_active()) {
                Ref<NBNativeGPUParticleBuffer> buf = ge.get("gpu_buffer", Variant());
                ready = (buf.is_null() || buf->get_count() == 0) &&
                        Array(ge["particles"]).is_empty() && gpu->ensure_persistent();
            }
            if (!ready || !gpu->get_persistent_render_texture().is_valid()) {
                if (MeshInstance3D *mi = h_comp->get_instance())
                    mi->set_visible(false);
                continue;
            }
            NBGPUSpritePackParams pack = make_gpu_pack_params_from(ge, gr, 0);
            gpu->pack_sprites_persistent(pack, PackedByteArray(), 0, 0);
            const int64_t quad_cap = gpu->get_persistent()->get_packed_quad_limit();
            Array h_mats = gr.get("materials", Array());
            Ref<ShaderMaterial> h_src_mat = !h_mats.is_empty() ? Ref<ShaderMaterial>(h_mats[0]) : Ref<ShaderMaterial>();
            sync_composite_material_uniforms(h_comp->get_material(), Array(), h_src_mat);
            h_comp->update_gpu_quad_mode(gpu->get_persistent_render_texture(), quad_cap, mat_time, h_bounds);
        }
    }

    Ref<RefCounted> composite = host->get("_composite");
    Ref<NBNativeCompositeRenderer> native_composite = composite;
    if (composite.is_valid() && camera != nullptr)
        composite->call("update_view", camera);
    if (native_composite.is_valid())
        sync_composite_material_uniforms(native_composite->get_material(), contexts);
    Ref<Script> script = composite->get_script();
    const bool script_update = script.is_valid() && script->has_script_method("update");

    // Wave B / B.2 fast path: GPU-persistent zero-readback sprite quad rendering (1 or K GPU emitters + GPU sort).
    if (native_composite.is_valid() && !script_update && stock_view && stock_visible && stock_ctx_frame &&
        bounds_verified) {
        Ref<ShaderMaterial> comp_mat = native_composite->get_material();
        if (comp_mat.is_valid() && comp_mat->has_meta("angara_fx_gpu_quad_mode") &&
            !has_camera_raster_pass(host, camera, comp_mat)) {
            std::vector<int> gpu_indices;
            bool ok = true;
            for (int n = 0; n < contexts.size(); ++n) {
                Dictionary state = contexts[n], em = state["emitter"], plan = em["plan"];
                if (int64_t(state["kind"]) != 1) {
                    ok = false;
                    break;
                }
                if (String(plan.get("backend", "")) == "gpu_compute") {
                    gpu_indices.push_back(n);
                }
            }
            if (ok && !gpu_indices.empty()) {
                auto check_gpu_ready = [&](int idx) -> NBNativeGPUBackend * {
                    Dictionary gs = contexts[idx];
                    Dictionary ge = gs["emitter"], gr = gs["renderer"];
                    auto *gpu = Object::cast_to<NBNativeGPUBackend>(static_cast<Object *>(ge.get("gpu", Variant())));
                    Ref<Resource> gsrc = gr["source"];
                    String off = resolve_offset_name(gsrc);
                    if (!gpu || !bool(ge.get("gpu_persistent_eligible", false)) ||
                        bool(ge.get("gpu_failed", false)) ||
                        bool(ge.get("curve_parameters_invalid", false)) ||
                        gpu_sort_mode_int(gsrc) < 0 ||
                        (off.begins_with("Particles.") && off != "Particles.CameraOffset"))
                        return nullptr;
                    if (!gpu->has_persistent_active()) {
                        Ref<NBNativeGPUParticleBuffer> buf = ge.get("gpu_buffer", Variant());
                        if (!((buf.is_null() || buf->get_count() == 0) &&
                              Array(ge["particles"]).is_empty() && gpu->ensure_persistent()))
                            return nullptr;
                    }
                    return gpu->get_persistent_render_texture().is_valid() ? gpu : nullptr;
                };

                auto make_gpu_pack_params = [&](int idx) -> NBGPUSpritePackParams {
                    Dictionary gs = contexts[idx];
                    return make_gpu_pack_params_from(gs["emitter"], gs["renderer"], int(int64_t(gs["context_slot"])));
                };

                std::vector<NBNativeGPUBackend *> ready_gpus;
                ready_gpus.reserve(gpu_indices.size());
                bool all_ready = true;
                for (int idx : gpu_indices) {
                    NBNativeGPUBackend *g = check_gpu_ready(idx);
                    if (!g) {
                        all_ready = false;
                        break;
                    }
                    ready_gpus.push_back(g);
                }

                if (all_ready && gpu_indices.size() == 1) {
                    int gpu_idx = gpu_indices[0];
                    NBNativeGPUBackend *gpu = ready_gpus[0];
                    Dictionary gpu_renderer = Dictionary(contexts[gpu_idx])["renderer"];
                    if (bool(gpu_renderer.get("scoped_hidden", false))) {
                        if (auto *inst = instance(gpu_renderer))
                            inst->set_visible(false);
                    }
                    Array pre_packets, post_packets;
                    for (int n = 0; n < gpu_idx; ++n)
                        build_packet(n, pre_packets);
                    for (int n = gpu_idx + 1; n < contexts.size(); ++n)
                        build_packet(n, post_packets);
                    NBGeometryPacket pre_geo, post_geo;
                    const int64_t tick = host->get("_tick");
                    if (!pre_packets.is_empty())
                        pre_geo = composite_packet(pre_packets, camera, global_xform, get_ctx_frame(), builtins, tick);
                    if (!post_packets.is_empty())
                        post_geo = composite_packet(post_packets, camera, global_xform, get_ctx_frame(), builtins, tick);
                    if (!pre_geo.diagnostics.is_empty() || !post_geo.diagnostics.is_empty()) {
                        Array diagnostics = host->get("diagnostics");
                        if (!pre_geo.diagnostics.is_empty())
                            diagnostics.append_array(pre_geo.diagnostics);
                        if (!post_geo.diagnostics.is_empty())
                            diagnostics.append_array(post_geo.diagnostics);
                    }
                    PackedByteArray cpu_bytes = pack_cpu_sprites_for_gpu(pre_geo.records, post_geo.records);
                    NBGPUSpritePackParams pack = make_gpu_pack_params(gpu_idx);
                    gpu->pack_sprites_persistent(pack, cpu_bytes, int64_t(pre_geo.records.size()),
                                                 int64_t(post_geo.records.size()));
                    const int64_t quad_cap = gpu->get_persistent()->get_packed_quad_limit();
                    native_composite->update_gpu_quad_mode(gpu->get_persistent_render_texture(), quad_cap,
                                                           mat_time,
                                                           bounds_result["world_bounds_godot"]);
                    return;
                } else if (all_ready && gpu_indices.size() > 1) {
                    NBNativeGPUBackend *primary = ready_gpus[0];
                    const int64_t tick = host->get("_tick");
                    std::vector<NBGPUMultiPackSegment> segments;
                    Array pending_cpu_packets;
                    auto flush_cpu = [&]() {
                        if (pending_cpu_packets.is_empty())
                            return;
                        NBGeometryPacket geo = composite_packet(pending_cpu_packets, camera, global_xform,
                                                                get_ctx_frame(), builtins, tick);
                        pending_cpu_packets.clear();
                        if (!geo.diagnostics.is_empty()) {
                            Array diagnostics = host->get("diagnostics");
                            diagnostics.append_array(geo.diagnostics);
                        }
                        if (!geo.records.empty()) {
                            NBGPUMultiPackSegment seg;
                            seg.is_gpu = false;
                            seg.cpu_count = int64_t(geo.records.size());
                            seg.cpu_sprites_bytes = pack_cpu_sprites_for_gpu(geo.records, {});
                            segments.push_back(std::move(seg));
                        }
                    };
                    size_t g_pos = 0;
                    for (int n = 0; n < contexts.size(); ++n) {
                        if (g_pos < gpu_indices.size() && gpu_indices[g_pos] == n) {
                            flush_cpu();
                            NBNativeGPUBackend *g = ready_gpus[g_pos++];
                            Dictionary gpu_renderer = Dictionary(contexts[n])["renderer"];
                            if (bool(gpu_renderer.get("scoped_hidden", false))) {
                                if (auto *inst = instance(gpu_renderer))
                                    inst->set_visible(false);
                            }
                            NBGPUMultiPackSegment seg;
                            seg.is_gpu = true;
                            seg.gpu = g->get_persistent();
                            seg.gpu_params = make_gpu_pack_params(n);
                            segments.push_back(std::move(seg));
                        } else {
                            build_packet(n, pending_cpu_packets);
                        }
                    }
                    flush_cpu();
                    NBNativeGPUPersistent::pack_multi_sprites(primary->get_persistent(), segments);
                    const int64_t quad_cap = primary->get_persistent()->get_packed_quad_limit();
                    native_composite->update_gpu_quad_mode(primary->get_persistent_render_texture(), quad_cap,
                                                           mat_time,
                                                           bounds_result["world_bounds_godot"]);
                    return;
                }
            }
        }
    }

    std::vector<NBCompositeInput> inputs;
    inputs.reserve(size_t(contexts.size()));
    for (int n = 0; n < contexts.size(); ++n)
        build_input(n, inputs);
    NBGeometryPacket submitted = composite_packet_native(
        inputs, host, instance_params, camera, global_xform, get_ctx_frame(), builtins, host->get("_tick"));
    if (!submitted.diagnostics.is_empty()) {
        Array diagnostics = host->get("diagnostics");
        diagnostics.append_array(submitted.diagnostics);
    }
    Variant bounds = bounds_verified ? bounds_result["world_bounds_godot"] : submitted.bounds;
    if (native_composite.is_valid() && !script_update)
        native_composite->update_packet(submitted.records, mat_time, bounds);
    else
        composite->call("update", packet_records(submitted.records), mat_time, bounds);
}
} // namespace godot
