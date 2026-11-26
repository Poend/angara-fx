#include "grid_flip.h"
#include "builtin_compute.h"
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_texture_view.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <algorithm>
#include <cmath>

namespace godot::nbflip {
namespace {
const char *raster_source=R"GLSL(#version 450
layout(local_size_x=64) in;
struct Particle { vec4 position, velocity; };
layout(set=0,binding=0,std430) readonly buffer Particles { Particle p[]; };
layout(set=0,binding=1,std430) buffer Raster { int packed[]; };
layout(push_constant,std430) uniform Params {
    vec4 lower, inverse_extent;
    ivec4 size_count;
    vec4 settings; // radius in cells, bandwidth in cells, cell size in cm, integer precision
    ivec4 clear_value;
} pc;
void main() {
    int i=int(gl_GlobalInvocationID.x);
    if(i>=pc.size_count.w) return;
    ivec3 size=pc.size_count.xyz;
    vec3 center=(p[i].position.xyz-pc.lower.xyz)*pc.inverse_extent.xyz*vec3(size)-0.5;
    float radius=pc.settings.x, limit=radius+pc.settings.y;
    if(any(lessThan(center+limit,vec3(0))) || any(greaterThan(center-limit,vec3(size-1)))) return;
    ivec3 start=max(ivec3(ceil(center-limit)),ivec3(0));
    ivec3 end=min(ivec3(floor(center+limit)),size-1);
    for(int z=start.z; z<=end.z; ++z) {
        float dz=float(z)-center.z;
        for(int y=start.y; y<=end.y; ++y) {
            vec2 delta=vec2(float(y)-center.y,dz);
            float yz=dot(delta,delta);
            if(yz>limit*limit) continue;
            float reach=sqrt(max(0.0,limit*limit-yz));
            int x0=max(start.x,int(ceil(center.x-reach)));
            int x1=min(end.x,int(floor(center.x+reach)));
            int base=size.x*(y+size.y*z);
            for(int x=x0;x<=x1;++x) {
                float dx=float(x)-center.x;
                float distance=sqrt(dx*dx+yz)-radius;
                if(abs(distance)>pc.settings.y) continue;
                int value=int(distance*pc.settings.z*pc.settings.w);
                // The zero-filled buffer represents the positive far distance.
                atomicMax(packed[base+x],pc.clear_value.x-value);
            }
        }
    }
}
)GLSL";

const char *smooth_source=R"GLSL(#version 450
layout(local_size_x=8,local_size_y=4,local_size_z=4) in;
layout(set=0,binding=0,std430) readonly buffer Raster { int packed[]; };
layout(set=0,binding=1,r16f) uniform readonly image3D previous_grid;
layout(set=0,binding=2,r16f) uniform writeonly image3D result_grid;
layout(set=0,binding=3,std430) readonly buffer Weights { float weight[]; };
layout(push_constant,std430) uniform Params {
    ivec4 size_radius, axis_first;
    int clear_value; float precision_scale; vec2 padding;
} pc;
// Match the D3D grid's round-toward-zero conversion at each intermediate store.
float half_store(float value) {
    uint bits=floatBitsToUint(value), mag=bits&0x7fffffffu;
    if(mag<0x38800000u) return trunc(value*16777216.0)/16777216.0;
    return uintBitsToFloat((bits&0x80000000u)|min(mag&0x7fffe000u,0x477fe000u));
}
void main() {
    ivec3 p=ivec3(gl_GlobalInvocationID), size=pc.size_radius.xyz;
    if(any(greaterThanEqual(p,size))) return;
    float value=0.0;
    for(int j=-pc.size_radius.w;j<=pc.size_radius.w;++j) {
        ivec3 q=clamp(p+pc.axis_first.xyz*j,ivec3(0),size-1);
        float sample_value=pc.axis_first.w!=0 ?
            float(pc.clear_value-packed[q.x+size.x*(q.y+size.y*q.z)])/pc.precision_scale : imageLoad(previous_grid,q).r;
        value+=sample_value*half_store(weight[abs(j)]);
    }
    imageStore(result_grid,p,vec4(half_store(value)));
}
)GLSL";

Ref<RDUniform> bind_resource(int binding, RenderingDevice::UniformType type, RID id) {
    Ref<RDUniform> u;
    u.instantiate(); u->set_binding(binding); u->set_uniform_type(type); u->add_id(id);
    return u;
}
}

PackedStringArray surface_kernel_sources() {
    PackedStringArray out;
    out.append(raster_source); out.append(smooth_source);
    return out;
}

String Execution::initialize_sdf(RenderingDevice *rd, const Dictionary &config) {
    sdf_size=config.get("size",grid_size);
    for(int i=0;i<3;++i) if(sdf_size[i]<1 || sdf_size[i]>512) return "FLIP surface grid size must be in [1,512].";
    Vector3 extent=bounds_max-bounds_min;
    if(!extent.is_finite() || !bounds_min.is_finite() || extent.x<=0 || extent.y<=0 || extent.z<=0)
        return "Invalid FLIP surface domain.";
    const int radius=config.get("smoothing_radius",1);
    const int band=config.get("half_bandwidth",2);
    const float scale=double(config.get("particle_size_multiplier",1.));
    const float precision=double(config.get("raster_precision",1000.));
    const int longest=extent.max_axis_index();
    const float cell_cm=100.f*extent[longest]/sdf_size[longest], sim_cm=100.f*extent[longest]/grid_size[longest];
    const float particle_radius=std::max(.5f,.5f*sim_cm*scale*scale/cell_cm);
    if(radius<0 || radius>64 || band<0 || band>64 || !std::isfinite(precision) || precision<=0 ||
       !std::isfinite(particle_radius) || !std::isfinite(scale) || scale<0 ||
       (2.*band+1)*cell_cm*precision>=2147483647. || particle_radius>512.)
        return "Invalid FLIP surface raster or smoothing settings.";
    const int reset=int((band+1)*cell_cm*precision);
    const Vector3i axes=config.get("axis_order",Vector3i(2,0,1)); // Niagara XYZ in Godot.
    if (axes.x<0 || axes.x>2 || axes.y<0 || axes.y>2 || axes.z<0 || axes.z>2 ||
        axes.x==axes.y || axes.x==axes.z || axes.y==axes.z) return "Invalid FLIP convolution axis order.";
    sdf_raster_constants.resize(80); sdf_raster_constants.fill(0);
    for(int i=0;i<3;++i) {
        sdf_raster_constants.encode_float(4*i,bounds_min[i]);
        sdf_raster_constants.encode_float(16+4*i,1.f/extent[i]);
        sdf_raster_constants.encode_s32(32+4*i,sdf_size[i]);
    }
    sdf_raster_constants.encode_s32(44,particle_count);
    sdf_raster_constants.encode_float(48,particle_radius);
    sdf_raster_constants.encode_float(52,float(band));
    sdf_raster_constants.encode_float(56,cell_cm);
    sdf_raster_constants.encode_float(60,precision);
    sdf_raster_constants.encode_s32(64,reset);
    for(int pass=0;pass<3;++pass) {
        auto &constants=sdf_smooth_constants[pass];
        constants.resize(48); constants.fill(0);
        for(int i=0;i<3;++i) constants.encode_s32(4*i,sdf_size[i]);
        constants.encode_s32(12,radius);
        constants.encode_s32(16+4*axes[pass],1);
        constants.encode_s32(28,pass==0);
        constants.encode_s32(32,reset); constants.encode_float(36,precision);
    }
    PackedFloat32Array weights;
    weights.resize(radius+1);
    double sum=0.;
    for(int i=0;i<=radius;++i) {
        weights.set(i,radius ? float(std::exp(-.5*i*i/(radius*radius))) : 1.f);
        sum+=weights[i]*(i==0 ? 1 : 2);
    }
    for(int i=0;i<=radius;++i) weights.set(i,float(weights[i]/sum));
    sdf_weights=rd->storage_buffer_create(weights.size()*4,weights.to_byte_array());
    sdf_accum=rd->storage_buffer_create(4*sdf_size.x*sdf_size.y*sdf_size.z);
    Ref<RDTextureFormat> format; format.instantiate();
    format->set_texture_type(RenderingDevice::TEXTURE_TYPE_3D);
    format->set_format(RenderingDevice::DATA_FORMAT_R16_SFLOAT);
    format->set_width(sdf_size.x); format->set_height(sdf_size.y); format->set_depth(sdf_size.z);
    format->set_usage_bits(RenderingDevice::TEXTURE_USAGE_STORAGE_BIT|RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT|RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT);
    Ref<RDTextureView> view; view.instantiate();
    for(RID &img : sdf_images) img=rd->texture_create(format,view);
    if(!sdf_weights.is_valid() || !sdf_accum.is_valid() || !sdf_images[0].is_valid() || !sdf_images[1].is_valid())
        return "Could not allocate FLIP surface storage.";
    String err=build_pass(rd,p_sdf_raster,raster_source);
    if(!err.is_empty()) return err;
    err=build_pass(rd,p_sdf_smooth,smooth_source);
    if(!err.is_empty()) return err;
    const auto buffer=RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, image=RenderingDevice::UNIFORM_TYPE_IMAGE;
    TypedArray<RDUniform> u;
    u.append(bind_resource(0,buffer,particle_buf)); u.append(bind_resource(1,buffer,sdf_accum));
    p_sdf_raster.sets[0]=rd->uniform_set_create(u,p_sdf_raster.shader,0);
    for(int i=0;i<2;++i) {
        u.clear();
        u.append(bind_resource(0,buffer,sdf_accum)); u.append(bind_resource(1,image,sdf_images[1-i]));
        u.append(bind_resource(2,image,sdf_images[i])); u.append(bind_resource(3,buffer,sdf_weights));
        p_sdf_smooth.sets[i]=rd->uniform_set_create(u,p_sdf_smooth.shader,0);
    }
    if(!p_sdf_raster.sets[0].is_valid() || !p_sdf_smooth.sets[0].is_valid() || !p_sdf_smooth.sets[1].is_valid())
        return "Could not bind FLIP surface storage.";
    clear_sdf_raster(rd);
    int64_t list=rd->compute_list_begin();
    draw_sdf(rd,list);
    rd->compute_list_end();
    if(rd==RenderingServer::get_singleton()->get_rendering_device()) {
        sdf_texture.instantiate(); sdf_texture->set_texture_rd_rid(sdf_images[0]);
    } else { rd->submit(); rd->sync(); }
    return "";
}

void Execution::clear_sdf_raster(RenderingDevice *rd) {
    if(sdf_accum.is_valid()) rd->buffer_clear(sdf_accum,0,4*sdf_size.x*sdf_size.y*sdf_size.z);
}

void Execution::draw_sdf(RenderingDevice *rd,int64_t list) {
    if(!p_sdf_raster.pipeline.is_valid()) return;
    sdf_raster_constants.encode_s32(44, particle_count);
    if (particle_count > 0) {
        rd->compute_list_bind_compute_pipeline(list,p_sdf_raster.pipeline);
        rd->compute_list_bind_uniform_set(list,p_sdf_raster.sets[0],0);
        rd->compute_list_set_push_constant(list,sdf_raster_constants,sdf_raster_constants.size());
        rd->compute_list_dispatch(list,(particle_count+63)/64,1,1);
    }
    for(int pass=0;pass<3;++pass) {
        if (particle_count > 0 || pass > 0)
            rd->compute_list_add_barrier(list);
        rd->compute_list_bind_compute_pipeline(list,p_sdf_smooth.pipeline);
        rd->compute_list_bind_uniform_set(list,p_sdf_smooth.sets[pass%2],0);
        const auto &constants=sdf_smooth_constants[pass];
        rd->compute_list_set_push_constant(list,constants,constants.size());
        rd->compute_list_dispatch(list,(sdf_size.x+7)/8,(sdf_size.y+3)/4,(sdf_size.z+3)/4);
    }
}

void Execution::release_sdf(RenderingDevice *rd) {
    free_pass(rd,p_sdf_raster); free_pass(rd,p_sdf_smooth);
    if(sdf_texture.is_valid()) {sdf_texture->set_texture_rd_rid(RID()); sdf_texture.unref();}
    for(RID *rid : {&sdf_images[0],&sdf_images[1],&sdf_accum,&sdf_weights}) {
        if(rid->is_valid()) {rd->free_rid(*rid); *rid=RID();}
    }
}
}
