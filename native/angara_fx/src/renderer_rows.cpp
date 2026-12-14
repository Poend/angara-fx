#include "renderer_rows.h"
#include "attribute_values.h"
#include "effect_revision.h"
#include "renderer_filter.h"
#include "particle_context.h"
#include "value_evaluator.h"
#include <algorithm>
#include <godot_cpp/variant/utility_functions.hpp>
namespace godot {
Variant NBRendererRows::field(const NBRendererRow &row, int64_t handle, const Variant &fallback) const {
    if (handle>=0 && size_t(handle)<slots.size() && slots[size_t(handle)]>=0)
        return values[row.overlay_offset+size_t(slots[size_t(handle)])];
    return source->has_field(handle,row.lane) ? source->read(handle,row.lane) : fallback;
}
Variant NBRendererRows::attribute(const NBRendererRow &row, int64_t handle, const Variant &fallback) const {
    if (handle>=0 && size_t(handle)<slots.size() && slots[size_t(handle)]>=0)
        return values[row.overlay_offset+size_t(slots[size_t(handle)])];
    return source->attribute_or(handle,row.lane,fallback);
}
Variant NBRendererRows::special(const NBRendererRow &row,int64_t slot,const Variant &fallback) const {
    return slot>=0 ? values[row.overlay_offset+size_t(slot)] : fallback;
}
Dictionary NBRendererRows::overrides(const NBRendererRow &row) const {
    Dictionary result,attributes;
    for(size_t i=0;i<writes.size();++i) {
        const auto &write=writes[i];const auto &value=values[row.overlay_offset+i];
        if(write.attribute) {attributes[write.key]=value;result["attributes"]=attributes;}
        else result[write.key]=value;
    }
    return result;
}
NBRendererRows NBNativeRendererViews::resident_rows(Dictionary emitter, const Ref<Resource> &renderer,
                                                    const Dictionary &parameters, const Vector3 &global_position,
                                                    const Dictionary &frame, const Dictionary &builtins) {
    NBRendererRows result;
    result.source = NBNativeParticleView::for_emitter(emitter);
    if (result.source.is_null()) return result;
    // A completed emitter may own an uninitialized zero-lane buffer. No field
    // reads occur for it; retain the ordinary empty-view validation behavior.
    if(result.source->get_count()>0) result.errors.append_array(result.source->get_errors());
    Dictionary plan=emitter["plan"], filters=plan.get("renderer_filters",Dictionary()),
               layouts=plan.get("renderer_attributes",Dictionary()), config=filters.get(renderer,Dictionary()),
               attributes=layouts.get(renderer,Dictionary());
    if (bool(attributes.get("emitter_source",false))) { result.source.unref(); return result; }
    String enabled=config.get("enabled_name","None");
    const bool needs_host_filter = (!enabled.is_empty() && enabled != "None") || bool(config.get("host_tag", false)) || bool(config.get("static_disabled", false));
    const bool needs_host_attrs = bool(attributes.get("host_bound", false));
    if (result.source->get_count() == 0 && result.errors.is_empty() && !needs_host_filter)
        return result;
    Vector3 position=bool(plan["local_space"]) ? Vector3() : NBNativeValues::godot_to_unreal(global_position);
    Dictionary values;
    if (needs_host_filter || needs_host_attrs) {
        values = parameters.duplicate();
        values.merge(NBNativeParticleContext::for_emitter(emitter,0.,frame.get("simulation_time",0.),frame),true);
    } else {
        values = parameters;
    }
    if (needs_host_filter) {
        // Reuse host validation and rejection semantics without materializing lanes.
        Dictionary host=config.duplicate(); host["particle_tag"]=false;
        Dictionary filtered=NBNativeRendererFilter::apply(host,Array(),values);
        result.errors.append_array(filtered["errors"]);
        if (!result.errors.is_empty() || !bool(filtered["all_visible"])) return result;
    }
    bool tagged=config.get("particle_tag",false);
    String tag_name=config.get("tag_name","None");
    int64_t tag_handle=tagged ? result.source->attribute_handle(tag_name) : -1;
    // Filter all lanes before projection, matching error precedence.
    result.rows.reserve(size_t(result.source->get_count()));
    for (int64_t lane=0;lane<result.source->get_count();++lane) {
        if (tagged) {
            Variant value=result.source->read(tag_handle,lane);
            if (!NBNativeRendererFilter::int32(value)) {
                result.errors.append("Missing/invalid particle visibility value: "+tag_name);result.rows.clear();return result;
            }
            if (int64_t(value)!=int64_t(config.get("tag",0))) continue;
        }
        NBRendererRow row;row.lane=lane;result.rows.push_back(std::move(row));
    }
    Array fields=attributes.get("fields",Array());
    if (fields.is_empty()) return result;
    result.errors.append_array(attributes.get("errors",Array()));
    if (!result.errors.is_empty()) {result.rows.clear();return result;}
    if(result.rows.empty()) return result;
    struct Binding {
        String key,name,type;
        uint8_t kind_id=0; // 0=fallback, 1=particle, 2=host
        Variant fallback, precomputed_typed, precomputed_facing;
        bool has_precomputed=false;
        int64_t handle=-1,first=-1,second=-1,flag=-1,velocity=-1;
        bool velocity_flag=false;
        int64_t source_velocity=-1;
        bool uv=false,rotation=false,dynamic=false,facing=false;
    };
    std::vector<Binding> bindings;
    bindings.reserve(fields.size());
    Dictionary field_slots,attribute_slots;
    auto slot=[&](const Variant &key,bool attribute) {
        Dictionary &map=attribute ? attribute_slots : field_slots;
        if(map.has(key)) return int64_t(map[key]);
        int64_t index=int64_t(result.writes.size());map[key]=index;
        result.writes.push_back({key,attribute});
        int64_t handle=attribute ? result.source->attribute_handle(String(key)) : result.source->field_handle(String(key));
        if(size_t(handle)>=result.slots.size()) result.slots.resize(size_t(handle)+1,-1);
        result.slots[size_t(handle)]=index;
        return index;
    };
    for (int64_t i=0;i<fields.size();++i) {
        Dictionary field=fields[i];Binding binding;
        binding.key=field["key"];binding.name=field["name"];binding.type=field["type"];
        String canonical=field["canonical"];
        String kind_str=field.get("kind","");
        binding.kind_id = kind_str == "particle" ? 1 : (kind_str == "host" ? 2 : 0);
        binding.fallback=field.get("fallback",fallback(binding.key,position));
        if (binding.kind_id==1) binding.handle=result.source->binding_handle(binding.name,builtins);
        binding.uv=canonical=="Particles.UVScale";
        if(binding.uv) {binding.first=slot("uv_flip",false);binding.second=slot("uv_flip_y",false);}
        else if(builtins.has(canonical)) {
            binding.rotation=canonical=="Particles.SpriteRotation";
            binding.dynamic=canonical.begins_with("Particles.DynamicMaterialParameter");
            Array destination=builtins[canonical];
            if(destination.size()>1) binding.first=slot(destination[1],false);
        } else binding.first=slot(canonical,true);
        if(binding.key=="Velocity") {
            binding.velocity_flag=true;
            binding.velocity=field_slots.get("velocity",-1);
            if(binding.velocity<0) binding.source_velocity=result.source->field_handle("velocity");
            binding.flag=result.velocity_slot=slot("_renderer_velocity",false);
        } else if(binding.key=="SpriteFacing" || binding.key=="SpriteAlignment") {
            binding.facing=true;binding.flag=slot(String("_renderer_")+binding.key,false);
            if(binding.key=="SpriteFacing") result.facing_slot=binding.flag;
            else result.alignment_slot=binding.flag;
        }
        if (binding.kind_id != 1) {
            Variant value = binding.kind_id == 2 ? values.get(binding.name, binding.fallback) : binding.fallback;
            if (!valid(value, binding.type)) {
                result.errors.append("Missing/invalid renderer " + binding.key + " value: " + binding.name);
                result.rows.clear();
                return result;
            }
            Variant typed = NBNativeAttributeValues::coerce(value, binding.type);
            if (!binding.uv && binding.first >= 0) {
                if (binding.rotation) typed = Math::deg_to_rad(double(typed));
                if (binding.dynamic) typed = NBNativeAttributeValues::coerce(typed, "color");
            }
            binding.precomputed_typed = typed;
            if (binding.facing)
                binding.precomputed_facing = NBNativeAttributeValues::coerce(value, "vec3");
            binding.has_precomputed = true;
        }
        bindings.push_back(std::move(binding));
    }
    result.values.resize(result.rows.size()*result.writes.size());
    for(size_t i=0;i<result.rows.size();++i) {
        auto &row=result.rows[i];row.overlay_offset=i*result.writes.size();
        for (const auto &binding:bindings) {
            if (binding.has_precomputed) {
                if (binding.uv) {
                    Vector2 uv = binding.precomputed_typed;
                    result.values[row.overlay_offset + size_t(binding.first)] = uv.x;
                    result.values[row.overlay_offset + size_t(binding.second)] = uv.y;
                } else if (binding.first >= 0) {
                    result.values[row.overlay_offset + size_t(binding.first)] = binding.precomputed_typed;
                }
                if (binding.velocity_flag)
                    result.values[row.overlay_offset + size_t(binding.flag)] = binding.velocity >= 0
                        ? result.values[row.overlay_offset + size_t(binding.velocity)]
                        : result.source->read(binding.source_velocity, row.lane);
                else if (binding.facing)
                    result.values[row.overlay_offset + size_t(binding.flag)] = binding.precomputed_facing;
                continue;
            }
            Variant value=result.source->read(binding.handle,row.lane);
            if (!valid(value,binding.type)) {
                result.errors.append("Missing/invalid renderer "+binding.key+" value: "+binding.name);
                result.rows.clear();return result;
            }
            Variant typed=NBNativeAttributeValues::coerce(value,binding.type);
            if(binding.uv) {
                Vector2 uv=typed;result.values[row.overlay_offset+size_t(binding.first)]=uv.x;
                result.values[row.overlay_offset+size_t(binding.second)]=uv.y;
            } else if(binding.first>=0) {
                if(binding.rotation) typed=Math::deg_to_rad(double(typed));
                if(binding.dynamic) typed=NBNativeAttributeValues::coerce(typed,"color");
                result.values[row.overlay_offset+size_t(binding.first)]=typed;
            }
            if(binding.velocity_flag)
                result.values[row.overlay_offset+size_t(binding.flag)]=binding.velocity>=0
                    ? result.values[row.overlay_offset+size_t(binding.velocity)]
                    : result.source->read(binding.source_velocity,row.lane);
            else if(binding.facing)
                result.values[row.overlay_offset+size_t(binding.flag)]=NBNativeAttributeValues::coerce(value,"vec3");
        }
    }
    return result;
}
uint8_t NBRendererRows::resolve_sort_policy(const Ref<Resource> &renderer, uint8_t &out_custom_field) {
    NBSavedSortPolicy policy;
    bool has_policy = false;
    auto *revision = NBNativeEffectRevision::current_revision;
    uint64_t rid = (revision && renderer.is_valid()) ? renderer->get_instance_id() : 0;
    if (rid != 0) {
        auto it = revision->saved_sort_policies.find(rid);
        if (it != revision->saved_sort_policies.end()) {
            policy = it->second;
            has_policy = true;
        }
    }
    if (!has_policy) {
        String mode = NBNativeValues::enum_name(NBNativeRendererFilter::input(renderer, "SortMode", "None"));
        if (mode != "None") {
            bool skip = false;
            if (bool(NBNativeRendererFilter::input(renderer, "bSortOnlyWhenTranslucent", false))) {
                Variant translucent = NBNativeRendererFilter::input(renderer, "MaterialTranslucent", Variant());
                Ref<Resource> material = renderer->get("material");
                if (translucent == Variant(false) || (translucent.get_type() == Variant::NIL && material.is_valid() &&
                    material->is_class("BaseMaterial3D") && int64_t(material->get("transparency")) == 0))
                    skip = true;
            }
            if (!skip) {
                if (mode == "ViewDepth") policy.mode = 1;
                else if (mode == "ViewDistance") policy.mode = 2;
                else if (mode == "CustomAscending") policy.mode = 3;
                else policy.mode = 4;
                if (policy.mode >= 3) {
                    String attribute = "Particles.NormalizedAge";
                    Array bindings = renderer->get("bindings");
                    for (int64_t i = 0; i < bindings.size(); ++i) {
                        Dictionary b = bindings[i];
                        if (bool(b.get("enabled", true)) && b.get("name", "") == Variant("CustomSorting"))
                            attribute = NBNativeValues::enum_name(b.get("value", attribute));
                    }
                    if (attribute == "Particles.Age") policy.custom_field = 1;
                    else if (attribute == "Particles.Lifetime") policy.custom_field = 2;
                    else if (attribute == "Particles.ID") policy.custom_field = 3;
                    else policy.custom_field = 0;
                }
            }
        }
        if (rid != 0)
            revision->saved_sort_policies.emplace(rid, policy);
    }
    out_custom_field = policy.custom_field;
    return policy.mode;
}
void NBRendererRows::sort_pod(uint8_t mode, uint8_t custom_field, bool has_camera, const Vector3 &cam_pos,
                              const Vector3 &cam_fwd, const Transform3D &space, int64_t position_handle,
                              int64_t id_handle, int64_t custom_handle) {
    if (mode == 0 || rows.size() < 2)
        return;
    const bool spatial = (mode == 1 || mode == 2);
    if (spatial && !has_camera)
        return;
    struct Key { NBRendererRow row; double key; int64_t id; };
    std::vector<Key> keyed;
    keyed.reserve(rows.size());
    const bool by_dist = (mode == 2);
    for (auto &row : rows) {
        double key = 0.;
        if (spatial) {
            Vector3 p = space.xform(NBNativeValues::unreal_to_godot(field_native<Vector3>(row, position_handle)));
            key = by_dist ? p.distance_squared_to(cam_pos) : -cam_fwd.dot(p - cam_pos);
        } else {
            key = (custom_field == 3) ? double(source->read_int_or(custom_handle, row.lane, 0))
                                      : source->read_native_or<double>(custom_handle, row.lane, 0.);
        }
        keyed.push_back({std::move(row), key, source->read_int_or(id_handle, row.lane, 0)});
    }
    const bool ascending = (mode == 3);
    std::stable_sort(keyed.begin(), keyed.end(), [ascending](const Key &a, const Key &b) {
        if (Math::is_equal_approx(a.key, b.key)) return a.id < b.id;
        return ascending ? a.key < b.key : a.key > b.key;
    });
    rows.clear();
    rows.reserve(keyed.size());
    for (auto &key : keyed)
        rows.push_back(std::move(key.row));
}
void NBRendererRows::sort(const Ref<Resource> &renderer,Camera3D *camera,const Transform3D &space) {
    if (rows.size()<2) return;
    uint8_t custom_field = 0;
    uint8_t mode = resolve_sort_policy(renderer, custom_field);
    if (mode == 0) return;
    const bool spatial = (mode == 1 || mode == 2);
    if (spatial && !camera) return;
    static const String k_pos("position"), k_id("id"), k_norm_age("normalized_age"),
        k_age("age"), k_life("lifetime");
    const int64_t position = spatial ? source->field_handle(k_pos) : -1;
    const int64_t id = source->field_handle(k_id);
    const int64_t custom = spatial ? -1 : source->field_handle(
        custom_field == 1 ? k_age : (custom_field == 2 ? k_life : (custom_field == 3 ? k_id : k_norm_age)));
    const Vector3 cam_pos = spatial ? camera->get_global_position() : Vector3();
    const Vector3 cam_fwd = spatial ? camera->get_global_basis().get_column(2) : Vector3();
    sort_pod(mode, custom_field, camera != nullptr, cam_pos, cam_fwd, space, position, id, custom);
}
Dictionary NBNativeRendererViews::resident_projection(Dictionary emitter,const Ref<Resource> &renderer,
                                                       const Dictionary &parameters,const Vector3 &global_position,
                                                       const Dictionary &frame,const Dictionary &builtins,
                                                       Camera3D *camera,const Transform3D &space) {
    NBNativeParticleView::materialize(emitter);
    auto view=resident_rows(emitter,renderer,parameters,global_position,frame,builtins);
    Dictionary result;Array output,indices;result["particles"]=output;result["indices"]=indices;
    result["errors"]=view.errors;result["supported"]=view.source.is_valid();
    if(view.source.is_null() || !view.errors.is_empty()) return result;
    view.sort(renderer,camera,space);
    Dictionary layouts=Dictionary(emitter["plan"]).get("renderer_attributes",Dictionary());
    Array fields=Dictionary(layouts.get(renderer,Dictionary())).get("fields",Array());
    Array particles=emitter["particles"];
    for(const auto &row:view.rows) {
        Dictionary original=particles[row.lane];
        if(fields.is_empty()) output.append(original);
        else {
            Dictionary p=original.duplicate();p["_renderer_source"]=original;
            Dictionary attributes=Dictionary(original.get("attributes",Dictionary())).duplicate();
            Dictionary overlay=view.overrides(row);
            attributes.merge(overlay.get("attributes",Dictionary()),true);
            p.merge(overlay,true);p["attributes"]=attributes;output.append(p);
        }
        indices.append(row.lane);
    }
    return result;
}
} // namespace godot
