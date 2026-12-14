#include "renderer_geometry.h"
#include "renderer_filter.h"
#include "ribbon_geometry.h"
#include "value_evaluator.h"
#include "attribute_values.h"
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <chrono>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <algorithm>
namespace godot {
NBGeometryPacket NBNativeRendererGeometry::composite_packet(const Array &states, Camera3D *camera,
                                                       const Transform3D &owner, const Dictionary &frame,
                                                       const Dictionary &builtins, int64_t tick) {
    std::vector<NBCompositeInput> inputs;
    inputs.reserve(size_t(states.size()));
    Node3D *host = nullptr;
    Dictionary parameters;
    for (int n = 0; n < states.size(); ++n) {
        Dictionary packet = states[n];
        if (!host)
            host = Object::cast_to<Node3D>(packet.get("host", Variant()).get_validated_object());
        if (parameters.is_empty() && packet.has("parameters"))
            parameters = packet["parameters"];
        NBCompositeInput in;
        in.state = packet["state"];
        in.particles = packet["particles"];
        in.offset_name = packet["offset_name"];
        in.visible = bool(packet["visible"]);
        in.resident_rows = bool(packet.get("resident_rows", false));
        inputs.push_back(std::move(in));
    }
    return composite_packet_native(inputs, host, parameters, camera, owner, frame, builtins, tick);
}
NBGeometryPacket NBNativeRendererGeometry::composite_packet_native(
    const std::vector<NBCompositeInput> &inputs, Node3D *host, const Dictionary &parameters,
    Camera3D *camera, const Transform3D &owner, const Dictionary &frame,
    const Dictionary &builtins, int64_t tick) {
    NBGeometryPacket result;
    Node3D *profile_host =
        (host && bool(host->get_meta("angara_fx_profile_renderer", false))) ? host : nullptr;
    Dictionary phases;
    auto phase_start=profile_host ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    auto mark=[&](const char *name) {
        if(!profile_host) return;
        auto now=std::chrono::steady_clock::now();
        phases[name]=double(phases.get(name,0.))+std::chrono::duration<double,std::micro>(now-phase_start).count();phase_start=now;
    };
    auto &records = result.records;
    auto &diagnostics = result.diagnostics;
    std::optional<AABB> bounds;
    auto merge = [&](const AABB &current) {
        bounds = bounds ? bounds->merge(current) : current;
    };
    for (size_t n = 0; n < inputs.size(); ++n) {
        const NBCompositeInput &packet = inputs[n];
        const Dictionary &state = packet.state;
        Dictionary emitter = state["emitter"], renderer = state["renderer"], plan = emitter["plan"];
        Object *object = renderer.get("instance", Variant());
        auto *instance = Object::cast_to<Node3D>(object);
        if (bool(renderer.get("scoped_hidden", false)) && instance && instance->is_visible())
            instance->set_visible(false);
        if (bool(emitter.get("curve_parameters_invalid", false)))
            continue;
        Ref<Resource> source = renderer["source"];
        bool visible = packet.visible, local = plan["local_space"];
        Transform3D space = local ? owner : Transform3D();
        const Array &filtered = packet.particles;
        Array particles;
        int64_t kind = state["kind"];
        if (kind != 2 && packet.resident_rows) {
            mark("packet_setup");
            NBRendererRows rows = NBNativeRendererViews::resident_rows(emitter, source, parameters,
                                                                       owner.origin, frame, builtins);
            mark("resident_bindings");
            if (rows.source.is_valid()) {
                if (host) renderer_view_errors(host, emitter, source, rows.errors);
                if (!rows.errors.is_empty()) continue;
                rows.sort(source,camera,space);
                mark("resident_sort");
                NBSpriteFrame sprite_frame;NBSpriteColumns columns;
                if(kind!=3) {sprite_frame=prepare_sprite_frame(renderer,camera,space);columns=sprite_columns(sprite_frame,rows.source);}
                Dictionary binding=renderer.get("mesh_binding",Dictionary());Ref<Resource> entry=binding.get("entry",Variant());
                if(kind==3 && entry.is_null()) {
                    Dictionary diagnostic;diagnostic["severity"]="error";Ref<Resource> emitter_source=plan["source"];
                    diagnostic["emitter"]=emitter_source->get("display_name");diagnostic["message"]="Mesh renderer has no valid compiled entry.";
                    diagnostics.append(diagnostic);continue;
                }
                static const String k_mesh_index("mesh_index"), k_position("position"), k_velocity("velocity"),
                    k_mesh_scale("mesh_scale"), k_mesh_orientation("mesh_orientation"), k_color("color"),
                    k_subimage_index("subimage_index"), k_material_random("material_random"),
                    k_normalized_age("normalized_age"), k_dynamic("dynamic"), k_dynamic1("dynamic1"),
                    k_dynamic2("dynamic2"), k_dynamic3("dynamic3");
                int64_t mesh_index = kind == 3 ? rows.source->field_handle(k_mesh_index) : -1,
                        position = kind == 3 ? rows.source->field_handle(k_position) : -1,
                        velocity = kind == 3 ? rows.source->field_handle(k_velocity) : -1,
                        scale = kind == 3 ? rows.source->field_handle(k_mesh_scale) : -1,
                        orientation = kind == 3 ? rows.source->field_handle(k_mesh_orientation) : -1;
                int64_t color = rows.source->field_handle(k_color),
                        subimage = rows.source->field_handle(k_subimage_index),
                        random = rows.source->field_handle(k_material_random),
                        age = rows.source->field_handle(k_normalized_age);
                if (kind == 3 && source.is_valid()) {
                    auto resolve_comp_mesh = [&](int64_t &dst_handle, const char *key, const char *prop, const char *fallback_name) {
                        String ref = NBNativeRendererFilter::binding_reference(source, key, prop, fallback_name);
                        if (!ref.is_empty() && ref != String(fallback_name)) {
                            int64_t bh = rows.source->binding_handle(ref, builtins);
                            if (bh >= 0)
                                dst_handle = bh;
                        }
                    };
                    resolve_comp_mesh(position, "Position", "PositionBinding", "Particles.Position");
                    resolve_comp_mesh(velocity, "Velocity", "VelocityBinding", "Particles.Velocity");
                    resolve_comp_mesh(scale, "Scale", "ScaleBinding", "Particles.Scale");
                    resolve_comp_mesh(orientation, "MeshOrientation", "MeshOrientationBinding", "Particles.MeshOrientation");
                    resolve_comp_mesh(color, "Color", "ColorBinding", "Particles.Color");
                    resolve_comp_mesh(subimage, "SubImageIndex", "SubImageIndexBinding", "Particles.SubImageIndex");
                }
                int64_t dynamic[4] = {
                    rows.source->field_handle(k_dynamic),
                    rows.source->field_handle(k_dynamic1),
                    rows.source->field_handle(k_dynamic2),
                    rows.source->field_handle(k_dynamic3),
                };
                const String &offset_name = packet.offset_name;
                bool fixed=!offset_name.begins_with("Particles.");
                double shared=fixed ? camera_offset(offset_name,Dictionary(),emitter,frame,builtins) : 0.;
                int64_t offset_handle=-1;
                if(!fixed) {
                    if(offset_name=="Particles.SpriteRotation") offset_handle=rows.source->binding_handle(offset_name,builtins);
                    else if(builtins.has(offset_name)) offset_handle=rows.source->field_handle(Array(builtins[offset_name])[1]);
                    else offset_handle=rows.source->attribute_handle(offset_name);
                }
                const auto coverage_frame=prepare_coverage(renderer.get("pixel_coverage",Dictionary()),camera);
                AABB mesh_bounds=renderer["mesh_aabb"];
                const int64_t context_slot = state["context_slot"];
                if (visible) records.reserve(records.size() + rows.rows.size());
                mark("geometry_setup");
                const size_t first_record = records.size();
                const size_t chunk_size = std::clamp<size_t>((rows.rows.size() + 3) / 4, 32, 256);
                // Mesh facing can consult scene resources. Sprite inputs are already
                // retained, and the camera, mappings and sort order are finalized.
                auto *pool = kind != 3 && rows.rows.size() >= 256 ? WorkerThreadPool::get_singleton() : nullptr;
                const bool parallel = pool && pool->get_caller_task_id() < 0 && pool->get_caller_group_id() < 0;
                std::vector<AABB> row_bounds;
                if (parallel) {
                    row_bounds.resize(rows.rows.size());
                    if (visible) records.resize(first_record + rows.rows.size());
                }
                const bool detail = profile_host && !parallel;
                auto emit_row = [&](size_t index) {
                    const auto &row = rows.rows[index];
                    if(kind==3 && int64_t(rows.field(row,mesh_index))!=int64_t(binding.get("source_index",0))) return;
                    const double offset_value = fixed ? shared : rows.source->read_native_or<double>(offset_handle, row.lane, 0.);
                    auto row_start=detail ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
                    Transform3D transform;Color color_value=rows.field_native<Color>(row,color),attributes_value;
                    if(kind==3) {
                        NBMeshRow particle;particle.position=rows.field_native<Vector3>(row,position);particle.velocity=rows.field_native<Vector3>(row,velocity);
                        particle.scale=rows.field_native<Vector3>(row,scale);particle.orientation=rows.field_native<Quaternion>(row,orientation);
                        transform=mesh_transform_row(entry,particle,local,owner,camera,offset_value,binding.get("facing",Dictionary()));
                        attributes_value=Color(rows.field_native<double>(row,subimage),rows.field_native<double>(row,random),1,1);
                    } else {
                        const auto sprite=sprite_renderer_row(sprite_frame,columns,rows,row);
                        if(detail) {auto now=std::chrono::steady_clock::now();phases["detail_sprite_reads"]=double(phases.get("detail_sprite_reads",0.))+std::chrono::duration<double,std::micro>(now-row_start).count();row_start=now;}
                        const auto footprint=coverage_prepared(coverage_frame,sprite.size,space.xform(NBNativeValues::unreal_to_godot(sprite.position)));
                        if(detail) {auto now=std::chrono::steady_clock::now();phases["detail_coverage"]=double(phases.get("detail_coverage",0.))+std::chrono::duration<double,std::micro>(now-row_start).count();row_start=now;}
                        transform=sprite_transform_row(sprite_frame,sprite,offset_value,footprint.size_ratio);color_value*=footprint.color_scale;
                        attributes_value=Color(rows.field_native<double>(row,subimage),rows.field_native<double>(row,random),sprite.uv_x*(sprite.size.x<0 ? -1. : 1.),sprite.uv_y*(sprite.size.y<0 ? -1. : 1.));
                    }
                    if(detail) {auto now=std::chrono::steady_clock::now();phases["detail_transform"]=double(phases.get("detail_transform",0.))+std::chrono::duration<double,std::micro>(now-row_start).count();row_start=now;}
                    AABB box = transform.xform(mesh_bounds);
                    if (parallel) row_bounds[index] = box;
                    else merge(box);
                    if (!visible) return;
                    NBGeometryRecord &record = parallel ? records[first_record + index] : records.emplace_back();
                    record.transform=transform;
                    record.color=color_value;
                    record.dynamic=rows.field_native<Color>(row,dynamic[0]);record.dynamic1=rows.field_native<Color>(row,dynamic[1]);
                    record.dynamic2=rows.field_native<Color>(row,dynamic[2]);record.dynamic3=rows.field_native<Color>(row,dynamic[3]);
                    record.attributes=attributes_value;
                    if(kind==3) {record.arrays=Array(state["arrays"]);record.geometry_colors=true;}
                    record.context_slot=context_slot;record.relative_time=rows.field_native<double>(row,age);
                    if(detail) {auto now=std::chrono::steady_clock::now();phases["detail_record"]=double(phases.get("detail_record",0.))+std::chrono::duration<double,std::micro>(now-row_start).count();}
                };
                if (parallel) {
                    const uint32_t chunks = uint32_t((rows.rows.size() + chunk_size - 1) / chunk_size);
                    auto emit_chunk = [&](uint32_t chunk) {
                        size_t end = std::min(rows.rows.size(), (size_t(chunk) + 1) * chunk_size);
                        for (size_t i = size_t(chunk) * chunk_size; i < end; ++i) emit_row(i);
                    };
                    const auto task = pool->add_native_group_task([](void *data, uint32_t i) {
                        (*static_cast<decltype(emit_chunk) *>(data))(i + 1);
                    }, &emit_chunk, chunks - 1, std::min(3u, chunks - 1), true);
                    emit_chunk(0);
                    pool->wait_for_group_task_completion(task);
                    for (const AABB &box : row_bounds) merge(box);
                } else {
                    for (size_t i = 0; i < rows.rows.size(); ++i) emit_row(i);
                }
                mark("resident_geometry");
                continue;
            }
        }
        if (kind == 2) {
            mark("packet_setup");
            Dictionary geometry;
            if (packet.resident_rows) {
                NBRendererRows rows = NBNativeRendererViews::resident_rows(emitter, source, parameters,
                                                                          owner.origin, frame, builtins);
                if (host)
                    renderer_view_errors(host, emitter, source, rows.errors);
                if (rows.source.is_null() || !rows.errors.is_empty())
                    continue;
                geometry = NBNativeRibbonGeometry::build_resident(rows, source, space, camera,
                                                                  renderer["history"], false);
            } else {
                geometry = NBNativeRibbonGeometry::build(filtered, source, space, camera,
                                                         renderer["history"], false);
            }
            Dictionary statistics;
            renderer["last_tick"] = tick;
            for (const char *key : {"points", "segments", "subdivisions"})
                statistics[key] = geometry[key];
            statistics["float_vertex_colors"] = true;
            renderer["geometry_statistics"] = statistics;
            if (geometry.has("error") && geometry["error"] != renderer.get("geometry_error", "")) {
                Dictionary diagnostic;
                Ref<Resource> source_emitter = plan["source"];
                diagnostic["severity"] = "error";
                diagnostic["emitter"] = source_emitter->get("display_name");
                diagnostic["message"] = geometry["error"];
                diagnostics.append(diagnostic);
            }
            renderer["geometry_error"] = geometry.get("error", "");
            Array arrays = geometry["arrays"];
            if (arrays.is_empty()) {
                mark("ribbon_geometry");
                continue;
            }
            PackedVector3Array positions = arrays[Mesh::ARRAY_VERTEX];
            for (int64_t index = 0; index < positions.size(); ++index)
                bounds = bounds ? bounds->expand(positions[index]) : AABB(positions[index], Vector3());
            if (visible) {
                NBGeometryRecord record;
                record.arrays = arrays;

                record.per_vertex = true;
                record.geometry_colors = true;
                record.context_slot = state["context_slot"];
                record.relative_times = geometry["relative_times"];
                record.material_randoms = geometry["material_randoms"];
                records.push_back(std::move(record));
            }
            mark("ribbon_geometry");
            continue;
        }
        particles=sorted_particles(filtered,source,camera,space);
        const String &offset_name = packet.offset_name;
        bool fixed_offset = !offset_name.begins_with("Particles.");
        double shared_offset =
            fixed_offset ? camera_offset(offset_name, Dictionary(), emitter, frame, builtins) : 0.;
        Dictionary binding = renderer.get("mesh_binding", Dictionary());
        Ref<Resource> entry = binding.get("entry", Variant());
        if (kind == 3 && entry.is_null()) {
            Dictionary diagnostic;
            diagnostic["severity"] = "error";
            Ref<Resource> emitter_source = plan["source"];
            diagnostic["emitter"] = emitter_source->get("display_name");
            diagnostic["message"] = "Mesh renderer has no valid compiled entry.";
            diagnostics.append(diagnostic);
            continue;
        }
        NBSpriteFrame sprite_frame;
        if (kind != 3) sprite_frame = prepare_sprite_frame(renderer, camera, space);
        String custom_color_ref, custom_scale_ref, custom_orient_ref;
        if (kind == 3 && source.is_valid()) {
            String cr = NBNativeRendererFilter::binding_reference(source, "Color", "ColorBinding", "Particles.Color");
            if (!cr.is_empty() && cr != "Particles.Color") custom_color_ref = cr;
            String sr = NBNativeRendererFilter::binding_reference(source, "Scale", "ScaleBinding", "Particles.Scale");
            if (!sr.is_empty() && sr != "Particles.Scale") custom_scale_ref = sr;
            String orr = NBNativeRendererFilter::binding_reference(source, "MeshOrientation", "MeshOrientationBinding", "Particles.MeshOrientation");
            if (!orr.is_empty() && orr != "Particles.MeshOrientation") custom_orient_ref = orr;
        }
        for (int index = 0; index < particles.size(); ++index) {
            Dictionary p = particles[index];
            if (kind == 3 && !mesh_selected(renderer, p))
                continue;
            double offset = fixed_offset && !bool(p.get("_emitter_source", false))
                                ? shared_offset
                                : camera_offset(offset_name, p, emitter, frame, builtins);
            Transform3D transform;
            Color color = p["color"], attributes;
            if (kind == 3) {
                Dictionary attrs = p.get("attributes", Dictionary());
                if (!custom_color_ref.is_empty() && attrs.has(custom_color_ref))
                    color = NBNativeValues::color(attrs[custom_color_ref], color);
                Dictionary pm = p;
                if ((!custom_scale_ref.is_empty() && attrs.has(custom_scale_ref)) ||
                    (!custom_orient_ref.is_empty() && attrs.has(custom_orient_ref))) {
                    pm = p.duplicate(false);
                    if (!custom_scale_ref.is_empty() && attrs.has(custom_scale_ref))
                        pm["mesh_scale"] = NBNativeValues::vector3(attrs[custom_scale_ref], Vector3(1, 1, 1));
                    if (!custom_orient_ref.is_empty() && attrs.has(custom_orient_ref))
                        pm["mesh_orientation"] = attrs[custom_orient_ref];
                }
                transform = mesh_transform(entry, pm, local, owner, camera, offset,
                                           binding.get("facing", Dictionary()));
                attributes = Color(p["subimage_index"], p["material_random"], 1, 1);
            } else {
                const NBSpriteRow row = sprite_row(sprite_frame, p);
                const auto footprint =
                    coverage_sample(renderer.get("pixel_coverage", Dictionary()), row.size,
                             space.xform(NBNativeValues::unreal_to_godot(row.position)), camera);
                transform = sprite_transform_row(sprite_frame, row, offset, footprint.size_ratio);
                color *= footprint.color_scale;
                Vector2 size = row.size;
                attributes = Color(p["subimage_index"], p["material_random"],
                                   row.uv_x * (size.x < 0 ? -1. : 1.),
                                   row.uv_y * (size.y < 0 ? -1. : 1.));
            }
            merge(transform.xform(AABB(renderer["mesh_aabb"])));
            if (!visible)
                continue;
            NBGeometryRecord record;
            record.transform = transform;
            record.color = color;
            record.dynamic = p["dynamic"];
            record.dynamic1 = p["dynamic1"];
            record.dynamic2 = p["dynamic2"];
            record.dynamic3 = p["dynamic3"];
            record.context_slot = state["context_slot"];
            record.attributes = attributes;
            record.relative_time = p["normalized_age"];
            if (kind == 3) {
                record.arrays = Array(state["arrays"]);

                record.geometry_colors = true;
            }
            records.push_back(std::move(record));
        }
    }
    if (bounds) result.bounds = *bounds;
    mark("fallback_tail");
    if(profile_host) profile_host->set_meta("angara_fx_geometry_timings_usec",phases);
    return result;
}
Array NBNativeRendererGeometry::packet_records(const std::vector<NBGeometryRecord> &records) {
    TypedArray<Dictionary> result;
    for (const auto &record : records) {
        Dictionary row;
        // Preserve the public adapter's historical field presence/key order.
        if (record.per_vertex) {
            row["arrays"] = *record.arrays;
            row["per_vertex_attributes"] = true;
            row["geometry_colors"] = record.geometry_colors;
            row["transform"] = record.transform;
            row["context_slot"] = record.context_slot;
            row["attributes"] = record.attributes;
            row["color"] = record.color;
            row["relative_times"] = record.relative_times;
            row["material_randoms"] = record.material_randoms;
        } else {
            row["transform"] = record.transform;
            row["color"] = record.color;
            row["dynamic"] = record.dynamic;
            row["dynamic1"] = record.dynamic1;
            row["dynamic2"] = record.dynamic2;
            row["dynamic3"] = record.dynamic3;
            row["context_slot"] = record.context_slot;
            row["attributes"] = record.attributes;
            row["relative_time"] = record.relative_time;
            if (record.arrays) {
                row["arrays"] = *record.arrays;
                row["geometry_colors"] = record.geometry_colors;
            }
        }
        result.append(row);
    }
    return result;
}
Dictionary NBNativeRendererGeometry::composite_records(const Array &states, Camera3D *camera,
                                                        const Transform3D &owner, const Dictionary &frame,
                                                        const Dictionary &builtins, int64_t tick) {
    NBGeometryPacket packet = composite_packet(states, camera, owner, frame, builtins, tick);
    Dictionary result;
    result["records"] = packet_records(packet.records);
    result["bounds"] = packet.bounds;
    result["diagnostics"] = packet.diagnostics;
    return result;
}
} // namespace godot
