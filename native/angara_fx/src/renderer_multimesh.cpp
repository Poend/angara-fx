#include "renderer_geometry.h"
#include "attribute_values.h"
#include "renderer_filter.h"
#include "value_evaluator.h"
#include <godot_cpp/classes/multi_mesh_instance3d.hpp>
#include <godot_cpp/classes/multi_mesh.hpp>
#include <algorithm>
#include <array>
#include <cstring>
namespace godot {
Dictionary NBNativeRendererGeometry::synchronize_resident(Dictionary renderer,Dictionary emitter,Camera3D *camera,
                                                           const Transform3D &owner,const Dictionary &frame,
                                                           const Dictionary &builtins,const Dictionary &parameters,
                                                           const String &offset_name,bool mesh) {
    Ref<Resource> source=renderer["source"];
    NBRendererRows rows=NBNativeRendererViews::resident_rows(emitter,source,parameters,owner.origin,frame,builtins);
    Dictionary result;result["supported"]=rows.source.is_valid();result["errors"]=rows.errors;
    result["particles"]=rows.rows.size();
    if(rows.source.is_null()) return result;
    Object *raw=renderer.get("instance",Variant());auto *instance=Object::cast_to<MultiMeshInstance3D>(raw);
    if(!instance || instance->get_multimesh().is_null()) return result;
    Ref<MultiMesh> multimesh=instance->get_multimesh();
    if(!rows.errors.is_empty()) {multimesh->set_visible_instance_count(0);return result;}
    Dictionary plan=emitter["plan"],binding=renderer.get("mesh_binding",Dictionary());
    bool local=plan["local_space"];Transform3D space=local ? owner : Transform3D();
    const int64_t requested_count=rows.rows.size();
    const auto &ch = rows.source->common_handles();
    int64_t mesh_index = mesh ? ch.mesh_index : -1;
    if(mesh) {
        const int64_t selected=binding.get("source_index",0);
        rows.rows.erase(std::remove_if(rows.rows.begin(),rows.rows.end(),[&](const NBRendererRow &row){
            return rows.source->read_int_or(mesh_index, row.lane, 0)!=selected;
        }),rows.rows.end());
    }
    rows.sort(source,camera,space);
    result["visible_particles"]=rows.rows.size();
    const int64_t count=rows.rows.size();
    if(requested_count>int64_t(renderer["capacity"])) {
        int64_t capacity=std::max(int64_t(16),requested_count*2);renderer["capacity"]=capacity;
        multimesh->set_instance_count(capacity);int64_t width=std::min(capacity*6,int64_t(1024)),height=(capacity*6+width-1)/width;
        Ref<Image> image=Image::create_empty(width,height,false,Image::FORMAT_RGBAF);renderer["attributes_image"]=image;
        Ref<ImageTexture> texture=renderer["attributes_texture"];texture->set_image(image);
        renderer.erase("_cached_multimesh_buffer");renderer.erase("_cached_multimesh_id");
        renderer.erase("_cached_attributes_bytes");renderer.erase("_cached_attributes_image_id");
    }
    if (multimesh->get_visible_instance_count() != count)
        multimesh->set_visible_instance_count(count);
    Ref<Image> image=renderer["attributes_image"];AABB bounds,mesh_bounds=renderer["mesh_aabb"];
    Ref<Resource> entry=binding.get("entry",Variant());Dictionary facing=binding.get("facing",Dictionary());
    if(mesh && entry.is_null()) {rows.errors.append("Mesh renderer has no valid compiled entry.");multimesh->set_visible_instance_count(0);return result;}
    int64_t handles[12]={ch.position,ch.velocity,ch.mesh_scale,ch.mesh_orientation,ch.color,ch.subimage,ch.random,ch.normalized_age,ch.dyn[0],ch.dyn[1],ch.dyn[2],ch.dyn[3]};
    if (mesh && source.is_valid()) {
        auto resolve_mesh_binding = [&](int slot_idx, const char *key, const char *prop, const char *fallback_name) {
            String ref = NBNativeRendererFilter::binding_reference(source, key, prop, fallback_name);
            if (!ref.is_empty() && ref != String(fallback_name)) {
                int64_t bh = rows.source->binding_handle(ref, builtins);
                if (bh >= 0 && size_t(bh) < rows.slots.size() && rows.slots[size_t(bh)] >= 0) {
                    handles[slot_idx] = bh;
                    return;
                }
            }
            int64_t cur = handles[slot_idx];
            if (cur >= 0 && size_t(cur) < rows.slots.size() && rows.slots[size_t(cur)] >= 0)
                return;
            if (!ref.is_empty()) {
                int64_t bh = rows.source->binding_handle(ref, builtins);
                if (bh >= 0)
                    handles[slot_idx] = bh;
            }
        };
        resolve_mesh_binding(0, "Position", "PositionBinding", "Particles.Position");
        resolve_mesh_binding(1, "Velocity", "VelocityBinding", "Particles.Velocity");
        resolve_mesh_binding(2, "Scale", "ScaleBinding", "Particles.Scale");
        resolve_mesh_binding(3, "MeshOrientation", "MeshOrientationBinding", "Particles.MeshOrientation");
        resolve_mesh_binding(4, "Color", "ColorBinding", "Particles.Color");
        resolve_mesh_binding(5, "SubImageIndex", "SubImageIndexBinding", "Particles.SubImageIndex");
    }
    bool fixed=!offset_name.begins_with("Particles.");
    double shared=(fixed && !offset_name.is_empty() && offset_name != "None") ? camera_offset(offset_name,Dictionary(),emitter,frame,builtins) : 0.;int64_t offset=-1;
    if(!fixed) {
        if(offset_name=="Particles.SpriteRotation") offset=rows.source->binding_handle(offset_name,builtins);
        else if(builtins.has(offset_name)) offset=rows.source->field_handle(Array(builtins[offset_name])[1]);
        else offset=rows.source->attribute_handle(offset_name);
    }
    NBMeshEntryPod mesh_entry_pod;
    const bool has_cam = (camera != nullptr);
    const Transform3D cam_xform = has_cam ? camera->get_global_transform() : Transform3D();
    if (mesh && count > 0) {
        mesh_entry_pod.local_transform = entry->get("local_transform");
        mesh_entry_pod.pivot_offset = entry->get("pivot_offset");
        String ps = entry->get("pivot_space");
        mesh_entry_pod.pivot_space = ps == "Mesh" ? 0 : (ps == "Local" ? 1 : (ps == "Simulation" ? 2 : 3));
        mesh_entry_pod.rotation = Quaternion(entry->get("rotation"));
        String fm = facing.get("mode", "Default");
        mesh_entry_pod.facing.mode = fm == "Velocity" ? 1 : (fm == "CameraPosition" ? 2 : (fm == "CameraPlane" ? 3 : 0));
        mesh_entry_pod.facing.locked = bool(facing.get("locked", false));
        mesh_entry_pod.facing.axis = facing.get("axis", Vector3(0, 0, 1));
        String fs = facing.get("space", "Simulation");
        mesh_entry_pod.facing.space = fs == "World" ? 1 : (fs == "Local" ? 2 : 0);
    }
    NBSpriteFrame sprite_frame;NBSpriteColumns sprite_columns_value;
    NBCoverageFrame coverage_frame;
    if(!mesh) {
        sprite_frame=prepare_sprite_frame(renderer,camera,space);
        sprite_columns_value=sprite_columns(sprite_frame,rows.source);
        coverage_frame=prepare_coverage(renderer.get("pixel_coverage",Dictionary()),camera);
    }
    // Godot's 3D MultiMesh ABI is three row-major vec4 transform rows,
    // followed by optional float32 color and custom-data vec4s. Retain the
    // existing tail: callers may lower visible_count without clearing slots.
    const bool bulk=multimesh->get_transform_format()==MultiMesh::TRANSFORM_3D;
    const bool colors=multimesh->is_using_colors(),custom=multimesh->is_using_custom_data();
    const int64_t stride=12+(colors ? 4 : 0)+(custom ? 4 : 0);
    auto *rev = NBNativeEffectRevision::current_revision;
    PackedFloat32Array local_instances;
    PackedFloat32Array *instances_ptr = &local_instances;
    float *instance_data=nullptr;
    const uint64_t mm_id=multimesh->get_instance_id();
    if(bulk && count) {
        const int64_t expected_floats=multimesh->get_instance_count()*stride;
        if (rev) {
            PackedFloat32Array &cached = rev->cached_mm_buffers[mm_id];
            if (cached.size() != expected_floats) {
                cached = multimesh->get_buffer();
                if (cached.size() != expected_floats) cached.resize(expected_floats);
            }
            instances_ptr = &cached;
        } else {
            Variant cached_mm=renderer.get("_cached_multimesh_buffer",Variant());
            if(int64_t(renderer.get("_cached_multimesh_id",0))==int64_t(mm_id) && cached_mm.get_type()==Variant::PACKED_FLOAT32_ARRAY &&
               PackedFloat32Array(cached_mm).size()==expected_floats) {
                local_instances=cached_mm;
            } else {
                local_instances=multimesh->get_buffer();
                if(local_instances.size()!=expected_floats) local_instances.resize(expected_floats);
            }
        }
        instance_data=instances_ptr->ptrw();
    }
    const bool bulk_image=image.is_valid() && image->get_format()==Image::FORMAT_RGBAF && !image->has_mipmaps();
    PackedByteArray local_pixels;
    PackedByteArray *pixels_ptr = &local_pixels;
    uint8_t *pixel_data=nullptr;
    const uint64_t img_id=image.is_valid() ? image->get_instance_id() : 0;
    if(bulk_image && count) {
        const int64_t expected_bytes=int64_t(image->get_width())*int64_t(image->get_height())*16;
        if (rev) {
            PackedByteArray &cached = rev->cached_attr_bytes[img_id];
            if (cached.size() != expected_bytes) {
                cached = image->get_data();
            }
            pixels_ptr = &cached;
        } else {
            Variant cached_px=renderer.get("_cached_attributes_bytes",Variant());
            if(int64_t(renderer.get("_cached_attributes_image_id",0))==int64_t(img_id) && cached_px.get_type()==Variant::PACKED_BYTE_ARRAY &&
               PackedByteArray(cached_px).size()==expected_bytes) {
                local_pixels=cached_px;
            } else {
                local_pixels=image->get_data();
            }
        }
        pixel_data=pixels_ptr->ptrw();
    }
    int64_t index=0;
    for(const auto &row:rows.rows) {
        double camera_offset_value=fixed ? shared : rows.source->read_native_or<double>(offset,row.lane,0.);
        Transform3D transform;Color color=rows.field_native<Color>(row,handles[4]),attributes;
        if(mesh) {
            NBMeshRow particle;
            particle.position=rows.field_native<Vector3>(row,handles[0]);
            particle.velocity=rows.field_native<Vector3>(row,handles[1]);
            particle.scale=rows.field_native<Vector3>(row,handles[2]);
            particle.orientation=rows.field_native<Quaternion>(row,handles[3]);
            transform=mesh_transform_pod(mesh_entry_pod,particle,local,owner,has_cam,cam_xform,camera_offset_value);
            attributes=Color(rows.field_native<double>(row,handles[5]),rows.field_native<double>(row,handles[6]),1,1);
        } else {
            const auto particle=sprite_renderer_row(sprite_frame,sprite_columns_value,rows,row);
            const auto footprint=coverage_prepared(coverage_frame,particle.size,space.xform(NBNativeValues::unreal_to_godot(particle.position)));
            transform=sprite_transform_row(sprite_frame,particle,camera_offset_value,footprint.size_ratio);color*=footprint.color_scale;
            attributes=Color(sprite_frame.atlas_coordinate(rows.field_native<double>(row,handles[5])),rows.field_native<double>(row,handles[6]),particle.uv_x*(particle.size.x<0 ? -1. : 1.),particle.uv_y*(particle.size.y<0 ? -1. : 1.));
        }
        Color dynamic=rows.field_native<Color>(row,handles[8]);
        if(instance_data) {
            float *out=instance_data+index*stride;
            for(int axis=0;axis<3;++axis) {
                for(int column=0;column<3;++column) out[axis*4+column]=float(transform.basis.rows[axis][column]);
                out[axis*4+3]=float(transform.origin[axis]);
            }
            int cursor=12;
            for(const auto &channel : {std::pair<bool,Color>(colors,color),std::pair<bool,Color>(custom,dynamic)}) {
                if(!channel.first) continue;
                for(int component=0;component<4;++component) out[cursor++]=float(channel.second[component]);
            }
        } else {
            multimesh->set_instance_transform(index, transform);
            if (colors) multimesh->set_instance_color(index, color);
            if (custom) multimesh->set_instance_custom_data(index, dynamic);
        }
        AABB current=transform.xform(mesh_bounds);bounds=index==0 ? current : bounds.merge(current);
        if(image.is_valid()) {
            Color values[]={attributes,rows.field_native<Color>(row,handles[9]),rows.field_native<Color>(row,handles[10]),rows.field_native<Color>(row,handles[11]),Color(rows.field_native<double>(row,handles[7]),0,0,0),color};
            int64_t width=image->get_width();
            for(int field=0;field<6;++field) {
                int64_t pixel=index*6+field;
                if(pixel_data && pixel*16+16<=pixels_ptr->size()) {
                    std::array<float,4> rgba;for(int component=0;component<4;++component) rgba[component]=float(values[field][component]);
                    std::memcpy(pixel_data+pixel*16,rgba.data(),16);
                } else image->set_pixel(pixel%width,pixel/width,values[field]);
            }
        }
        ++index;
    }
    if(instance_data) {
        if (!rev) {
            renderer["_cached_multimesh_id"]=int64_t(mm_id);
            renderer["_cached_multimesh_buffer"]=*instances_ptr;
        }
        multimesh->set_buffer(*instances_ptr);
    }
    if(pixel_data) {
        if (!rev) {
            renderer["_cached_attributes_image_id"]=int64_t(img_id);
            renderer["_cached_attributes_bytes"]=*pixels_ptr;
        }
        image->set_data(image->get_width(),image->get_height(),false,Image::FORMAT_RGBAF,*pixels_ptr);
    }
    multimesh->set_custom_aabb(bounds.grow(.01));
    if(count) {Ref<ImageTexture> texture=renderer["attributes_texture"];if(texture.is_valid()) texture->update(image);}
    return result;
}

bool NBNativeRendererGeometry::pack_shared_transforms(const Ref<MultiMesh> &dst, const Array &transforms) {
    if (dst.is_null())
        return false;
    const int64_t n = transforms.size();
    if (n <= 0) {
        dst->set_visible_instance_count(0);
        return false;
    }
    if (dst->get_transform_format() != MultiMesh::TRANSFORM_3D || dst->is_using_colors() || dst->is_using_custom_data()) {
        dst->set_instance_count(0);
        dst->set_transform_format(MultiMesh::TRANSFORM_3D);
        dst->set_use_colors(false);
        dst->set_use_custom_data(false);
    }
    int64_t cap = dst->get_instance_count();
    if (cap < n) {
        cap = std::max<int64_t>(16, n * 2);
        dst->set_instance_count(cap);
    }
    PackedFloat32Array buf;
    buf.resize(cap * 12);
    float *out = buf.ptrw();
    std::memset(out, 0, static_cast<size_t>(cap) * 12 * sizeof(float));
    for (int64_t i = 0; i < n; ++i) {
        const Transform3D xf = transforms[i];
        float *p = out + i * 12;
        for (int axis = 0; axis < 3; ++axis) {
            p[axis * 4 + 0] = float(xf.basis.rows[axis][0]);
            p[axis * 4 + 1] = float(xf.basis.rows[axis][1]);
            p[axis * 4 + 2] = float(xf.basis.rows[axis][2]);
            p[axis * 4 + 3] = float(xf.origin[axis]);
        }
    }
    dst->set_buffer(buf);
    dst->set_visible_instance_count(n);
    return true;
}

int64_t NBNativeRendererGeometry::pack_shared_multimesh(const Ref<MultiMesh> &dst, const Ref<MultiMesh> &src,
                                                        const Array &transforms) {
    if (dst.is_null() || src.is_null())
        return 0;
    const int64_t n = transforms.size();
    int64_t vcount = src->get_visible_instance_count();
    if (vcount < 0)
        vcount = src->get_instance_count();
    if (n <= 0 || vcount <= 0) {
        dst->set_visible_instance_count(0);
        return 0;
    }
    const bool colors = src->is_using_colors();
    const bool custom = src->is_using_custom_data();
    const int64_t stride = 12 + (colors ? 4 : 0) + (custom ? 4 : 0);
    const int64_t tail = stride - 12;
    PackedFloat32Array sbuf = src->get_buffer();
    if (sbuf.size() < vcount * stride) {
        dst->set_visible_instance_count(0);
        return 0;
    }
    if (dst->get_transform_format() != MultiMesh::TRANSFORM_3D || dst->is_using_colors() != colors ||
        dst->is_using_custom_data() != custom) {
        dst->set_instance_count(0);
        dst->set_transform_format(MultiMesh::TRANSFORM_3D);
        dst->set_use_colors(colors);
        dst->set_use_custom_data(custom);
    }
    const int64_t total = n * vcount;
    int64_t cap = dst->get_instance_count();
    if (cap < total) {
        cap = std::max<int64_t>(16, total * 2);
        dst->set_instance_count(cap);
    }
    std::vector<Transform3D> src_xfs;
    src_xfs.resize(static_cast<size_t>(vcount));
    const float *sp = sbuf.ptr();
    for (int64_t p = 0; p < vcount; ++p) {
        const float *row = sp + p * stride;
        Transform3D t;
        for (int axis = 0; axis < 3; ++axis) {
            t.basis.rows[axis][0] = row[axis * 4 + 0];
            t.basis.rows[axis][1] = row[axis * 4 + 1];
            t.basis.rows[axis][2] = row[axis * 4 + 2];
            t.origin[axis] = row[axis * 4 + 3];
        }
        src_xfs[static_cast<size_t>(p)] = t;
    }
    PackedFloat32Array out_buf;
    out_buf.resize(cap * stride);
    float *out = out_buf.ptrw();
    std::memset(out, 0, static_cast<size_t>(cap * stride) * sizeof(float));
    int64_t dst_idx = 0;
    for (int64_t f = 0; f < n; ++f) {
        const Transform3D fxf = transforms[f];
        for (int64_t p = 0; p < vcount; ++p) {
            const Transform3D xf = fxf * src_xfs[static_cast<size_t>(p)];
            float *d = out + dst_idx * stride;
            for (int axis = 0; axis < 3; ++axis) {
                d[axis * 4 + 0] = float(xf.basis.rows[axis][0]);
                d[axis * 4 + 1] = float(xf.basis.rows[axis][1]);
                d[axis * 4 + 2] = float(xf.basis.rows[axis][2]);
                d[axis * 4 + 3] = float(xf.origin[axis]);
            }
            if (tail > 0)
                std::memcpy(d + 12, sp + p * stride + 12, static_cast<size_t>(tail) * sizeof(float));
            ++dst_idx;
        }
    }
    dst->set_buffer(out_buf);
    dst->set_visible_instance_count(total);
    return vcount;
}

Ref<Image> NBNativeRendererGeometry::pack_shared_attributes(const Ref<ImageTexture> &dst_tex,
                                                            const Ref<Image> &dst_img_in, const Ref<Image> &src_img,
                                                            int64_t vcount, int64_t follower_count, int64_t stride) {
    if (dst_tex.is_null() || src_img.is_null() || vcount <= 0 || follower_count <= 0 || stride <= 0)
        return dst_img_in;
    const int64_t per_follower_pixels = vcount * stride;
    const int64_t per_follower_bytes = per_follower_pixels * 16;
    PackedByteArray src_bytes = src_img->get_data();
    if (src_bytes.size() < per_follower_bytes)
        return dst_img_in;
    const int64_t total_pixels = per_follower_pixels * follower_count;
    int64_t dst_w = 0;
    int64_t dst_h = 0;
    if (dst_img_in.is_valid() && dst_img_in->get_format() == Image::FORMAT_RGBAF &&
        int64_t(dst_img_in->get_width()) * int64_t(dst_img_in->get_height()) >= total_pixels) {
        dst_w = dst_img_in->get_width();
        dst_h = dst_img_in->get_height();
    } else {
        const int64_t cap_pixels = std::max<int64_t>(total_pixels, total_pixels * 2);
        dst_w = std::min<int64_t>(cap_pixels, 1024);
        dst_h = (cap_pixels + dst_w - 1) / dst_w;
    }
    const int64_t dst_byte_size = dst_w * dst_h * 16;

    PackedByteArray out_bytes;
    out_bytes.resize(dst_byte_size);
    uint8_t *dst_ptr = out_bytes.ptrw();
    const uint8_t *src_ptr = src_bytes.ptr();
    for (int64_t f = 0; f < follower_count; ++f) {
        std::memcpy(dst_ptr + f * per_follower_bytes, src_ptr, static_cast<size_t>(per_follower_bytes));
    }
    const int64_t written = follower_count * per_follower_bytes;
    if (dst_byte_size > written)
        std::memset(dst_ptr + written, 0, static_cast<size_t>(dst_byte_size - written));

    Ref<Image> dst_img = dst_img_in;
    const bool size_changed = dst_img.is_null() || dst_img->get_width() != dst_w || dst_img->get_height() != dst_h ||
                              dst_img->get_format() != Image::FORMAT_RGBAF;
    if (size_changed) {
        dst_img = Image::create_from_data(int(dst_w), int(dst_h), false, Image::FORMAT_RGBAF, out_bytes);
        dst_tex->set_image(dst_img);
    } else {
        dst_img->set_data(int(dst_w), int(dst_h), false, Image::FORMAT_RGBAF, out_bytes);
        dst_tex->update(dst_img);
    }
    return dst_img;
}
} // namespace godot
