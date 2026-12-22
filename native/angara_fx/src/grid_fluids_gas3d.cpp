#include "builtin_compute.h"
#include "grid_fluids_gas3d.h"
#include "grid_fluids_kernels.h"
#include "gpu_persistent.h"
#include "particle_view.h"
#include "vm_scalar.h"
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/rd_sampler_state.hpp>
#include <godot_cpp/classes/rd_shader_source.hpp>
#include <godot_cpp/classes/rd_shader_spirv.hpp>
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_texture_view.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace godot::nbgrid {

namespace {
bool has_gas3d_marker(const String &mod) {
    return mod.begins_with("/NiagaraFluids/Modules/Grid3D/Grid3D_GAS_CONTROLS") ||
           mod == "/NiagaraFluids/Modules/Grid3D/Grid3D_Turbulence@2.0" ||
           mod == "/NiagaraFluids/Modules/Grid3D/Grid3D_ComputeCurl" ||
           mod == "/NiagaraFluids/Modules/Grid3D/Grid3D_Gas_Buoyancy" ||
           mod == "/NiagaraFluids/Modules/Grid3D/Grid3D_AdvectVector@1.0" ||
           mod == "/NiagaraFluids/Modules/Grid3D/Grid3D_SetRTValues@1.0" ||
           mod == "/NiagaraFluids/Modules/Grid3D/Grid3D_BakeDirectionalLight@1.0" ||
           mod == "/NiagaraFluids/Modules/Grid3D/Grid3D_ProjectPressure@2.0" ||
           mod.contains("ClearRasterizationScalarGrids_0") ||
           mod.contains("ClearRasterizationSimGrids_0");
}

RID create_img3d(RenderingDevice *rd, Vector3i sz, RenderingDevice::DataFormat fmt, const Color &clear_col) {
    Ref<RDTextureFormat> tf;
    tf.instantiate();
    tf->set_texture_type(RenderingDevice::TEXTURE_TYPE_3D);
    tf->set_format(fmt);
    tf->set_width(sz.x);
    tf->set_height(sz.y);
    tf->set_depth(sz.z);
    tf->set_usage_bits(RenderingDevice::TEXTURE_USAGE_STORAGE_BIT |
                       RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
                       RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT |
                       RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT);
    Ref<RDTextureView> view;
    view.instantiate();
    RID tex = rd->texture_create(tf, view);
    if (tex.is_valid() && rd->texture_clear(tex, clear_col, 0, 1, 0, 1) != OK) {
        rd->free_rid(tex);
        return RID();
    }
    return tex;
}

RID create_tex2d(RenderingDevice *rd, const Ref<Texture2D> &texture) {
    if (!rd || texture.is_null())
        return RID();
    Ref<Image> image = texture->get_image();
    if (image.is_null() || image->is_empty())
        return RID();
    if (image->is_compressed() && image->decompress() != OK)
        return RID();
    if (image->has_mipmaps())
        image->clear_mipmaps();
    if (image->get_format() != Image::FORMAT_RGBA8 && image->get_format() != Image::FORMAT_RGBAF &&
        image->get_format() != Image::FORMAT_RGBAH) {
        image = image->duplicate();
        image->convert(Image::FORMAT_RGBA8);
    }
    auto rd_format = RenderingDevice::DATA_FORMAT_R8G8B8A8_UNORM;
    if (image->get_format() == Image::FORMAT_RGBAH) rd_format = RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT;
    else if (image->get_format() == Image::FORMAT_RGBAF) rd_format = RenderingDevice::DATA_FORMAT_R32G32B32A32_SFLOAT;
    Ref<RDTextureFormat> tf;
    tf.instantiate();
    tf->set_texture_type(RenderingDevice::TEXTURE_TYPE_2D);
    tf->set_format(rd_format);
    tf->set_width(image->get_width());
    tf->set_height(image->get_height());
    tf->set_usage_bits(RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT);
    Ref<RDTextureView> view;
    view.instantiate();
    TypedArray<PackedByteArray> data;
    data.append(image->get_data());
    return rd->texture_create(tf, view, data);
}

// Match the UE system gradient volume. Sample directions repeat every 15
// lattice points, but the border plane distance uses the unwrapped coordinate.
RID create_gradient_volume(RenderingDevice *rd) {
    uint32_t seed = 0x1234;
    uint8_t ids[15*15*15];
    for (uint8_t &id : ids) {
        seed = seed * 196314165u + 907633515u;
        id = uint8_t(((seed >> 9) * 12u) >> 23);
    }
    PackedByteArray data;
    data.resize(16*16*16*4);
    uint8_t *dst = data.ptrw();
    for (int z=0; z<16; ++z) for (int y=0; y<16; ++y) for (int x=0; x<16; ++x) {
        const int id = ids[(z%15*15+y%15)*15+x%15];
        int n[3]{};
        const int zero = id%3;
        n[zero == 0 ? 1 : 0] = id >= 6 ? -1 : 1;
        n[zero == 2 ? 1 : 2] = (id/3)%2 ? -1 : 1;
        for (int c : n) *dst++ = uint8_t(127*(c+1));
        *dst++ = uint8_t(127+x*n[0]+y*n[1]+z*n[2]);
    }
    Ref<RDTextureFormat> format;
    format.instantiate();
    format->set_texture_type(RenderingDevice::TEXTURE_TYPE_3D);
    format->set_format(RenderingDevice::DATA_FORMAT_R8G8B8A8_UNORM);
    format->set_width(16); format->set_height(16); format->set_depth(16);
    format->set_usage_bits(RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT);
    Ref<RDTextureView> view;
    view.instantiate();
    TypedArray<PackedByteArray> layers;
    layers.append(data);
    return rd->texture_create(format, view, layers);
}

RID create_white_tex2d(RenderingDevice *rd) {
    Ref<RDTextureFormat> tf;
    tf.instantiate();
    tf->set_texture_type(RenderingDevice::TEXTURE_TYPE_2D);
    tf->set_format(RenderingDevice::DATA_FORMAT_R8G8B8A8_UNORM);
    tf->set_width(1);
    tf->set_height(1);
    tf->set_usage_bits(RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT);
    Ref<RDTextureView> view;
    view.instantiate();
    PackedByteArray px;
    px.resize(4);
    uint8_t *pw = px.ptrw(); pw[0] = 255; pw[1] = 255; pw[2] = 255; pw[3] = 255;
    TypedArray<PackedByteArray> data;
    data.append(px);
    return rd->texture_create(tf, view, data);
}

Ref<RDUniform> u_img(int binding, RID rid) {
    Ref<RDUniform> u;
    u.instantiate();
    u->set_uniform_type(RenderingDevice::UNIFORM_TYPE_IMAGE);
    u->set_binding(binding);
    u->add_id(rid);
    return u;
}

Ref<RDUniform> u_samp(int binding, RID sampler, RID rid) {
    Ref<RDUniform> u;
    u.instantiate();
    u->set_uniform_type(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE);
    u->set_binding(binding);
    u->add_id(sampler);
    u->add_id(rid);
    return u;
}

Ref<RDUniform> u_ssbo(int binding, RID rid) {
    Ref<RDUniform> u;
    u.instantiate();
    u->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
    u->set_binding(binding);
    u->add_id(rid);
    return u;
}

Ref<RDUniform> u_ubo(int binding, RID rid) {
    Ref<RDUniform> u;
    u.instantiate();
    u->set_uniform_type(RenderingDevice::UNIFORM_TYPE_UNIFORM_BUFFER);
    u->set_binding(binding);
    u->add_id(rid);
    return u;
}

// Keep the CPU and GLSL frame blocks in the same std140 order.
struct Gas3DFrameUBO {
    float dt, dx, dx_scalars, time_sec;                         // [0]
    float g_x, g_y, g_z, vorticity;                             // [1]
    float buoy_dens, buoy_temp, vel_diss, dens_diss;            // [2]
    float temp_diss, relaxation, open_flags, use_solid_vel;     // [3] open_flags bitmask: 0:L,1:R,2:B,3:F,4:D,5:U
    float w2l0[4];                                              // [4]
    float w2l1[4];                                              // [5]
    float w2l2[4];                                              // [6]
    float w2l3[4];                                              // [7]
    float extents[4];                                           // [8] xyz=WorldGridExtents, w=use_turb1
    float turb1_params[4];                                      // [9] x=d_gain, y=t_gain, z=freq, w=speed
    float turb1_bands[4];                                       // [10] xy=d_band, zw=t_band
    float turb1_bias[4];                                        // [11] xyz=bias, w=use_turb2
    float turb2_params[4];                                      // [12] x=d_gain, y=t_gain, z=freq, w=speed
    float turb2_bands[4];                                       // [13] xy=d_band, zw=t_band
    float turb2_bias[4];                                        // [14] xyz=bias, w=enable_lighting
    float lgt1_dir[4];                                          // [15] xyz=dir, w=intensity
    float lgt1_shadow[4];                                       // [16] x=shadow_dens, y=dens_offset, z=dens_range, w=shadow_qual
    float lgt2_dir[4];                                          // [17] xyz=dir, w=intensity
    float lgt2_shadow[4];                                       // [18] x=shadow_dens, y=max_steps, z=particle_count, w=scale_by_dt
    float scatter_mults[4];                                     // [19] x=dens_mult, y=temp_mult, z=vel_mult, w=use_falloff
    float scatter_splats[4];                                    // [20] x=splat_d, y=splat_t, z=splat_v, w=vel_vec4
    int32_t scalar_sz[4];                                       // [21]
    int32_t sim_sz[4];                                          // [22]
    int32_t light_sz[4];                                        // [23]
    int32_t collider_meta[4];                                   // [24] primitive count, BVH node count
    float col_pos_rad[8][4];                                    // [25..32] xyz=local pos, w=radius
    float col_ext_type[8][4];                                   // [33..40] xyz=half extents, w=0(sphere)/1(box)
    float col_vel[8][4];                                        // [41..48] xyz=solid velocity
    float wind_mc[4];                                           // [49] xyz=Wind(cm/s), w=WindDrag
    float pt_lgt_pos[4];                                        // [50] xyz=PointLightLocalPos(cm), w=PointLightIntensity
    float pt_lgt_cfg[4];                                        // radius, shadow density, MacCormack strength, render density threshold
    float source_wind[4]; // xyz = acceleration (cm/s^2), w = modern raster source
    int32_t source_modes[4]; // max density, max velocity, cubic scalar, cubic velocity
    int32_t gpu_src_meta[4];                                    // x=stride_vec4, y=rad_vec4, z=dens_vec4, w=temp_vec4
    float source_unit_scale[4];
    float source_unit_offset[4];
    float source_matrix0[4], source_matrix1[4], source_matrix2[4];
    int32_t source_color[4]; // attribute slot, first scratch word, affine flag, float bits of ColorRadiusScale
    float collider_min[4], collider_max[4];
    float collider_to_shape[8][3][4];
    float collider_velocity_gradient[8][3][4];
    int32_t scene_light_meta[4];   // [107] x=light_count(0..4), y=proj_light_idx(-1 if none)
    float scene_ambient[4];        // [108] rgb=ambient linear fill, w=render_density_gain
    float scene_light_pos[4][4];   // [109..112] xyz=local pos (m), w=type(0=dir,1=spot,2=omni)
    float scene_light_dir[4][4];   // [113..116] xyz=local fwd dir, w=range_m
    float scene_light_col[4][4];   // [117..120] rgb=linear_color*energy*0.25, w=cast_vol_shadow
    float scene_light_spot[4][4];  // [121..124] x=cos(half_ang), y=atten_decay, z=angle_atten, w=tan(half_ang) or -1
    float spot_proj_right[4];      // [125] xyz=local projector right
    float spot_proj_up[4];         // [126] xyz=local projector up
    float sphere_src_pos_rad[4];   // [127] xyz=local pos (cm), w=radius (cm), <=0 off
    float sphere_src_vel_dens[4];  // [128] xyz=vel (cm/s), w=density rate
    float noise_settings[4];
    float sphere_src_temp_shift[4];// x=temp rate, yzw=grid_shift_uvw
    // The lighting domain can change after the simulation, when the owner
    // finishes collecting bounds from every emitter in the component.
    float cache_domain[6][4];
};
static_assert(sizeof(Gas3DFrameUBO) == 141 * 16, "UBO size mismatch");

const char *kUBOHeader = R"GLSL(
layout(set=0,binding=6,std140) uniform Frame {
    vec4 dt_dx_dxs_t;
    vec4 g_vort;
    vec4 buoy_diss;
    vec4 tdiss_rel_open_sv;
    vec4 w2l0;
    vec4 w2l1;
    vec4 w2l2;
    vec4 w2l3;
    vec4 extents_t1;
    vec4 turb1_params;
    vec4 turb1_bands;
    vec4 turb1_bias_t2;
    vec4 turb2_params;
    vec4 turb2_bands;
    vec4 turb2_bias_lgt;
    vec4 lgt1_dir_int;
    vec4 lgt1_sh_off_rng_q;
    vec4 lgt2_dir_int;
    vec4 lgt2_sh_ms_pc_sdt;
    vec4 scatter_mults;
    vec4 scatter_splats;
    ivec4 scalar_sz;
    ivec4 sim_sz;
    ivec4 light_sz;
    ivec4 collider_meta;
    vec4 col_pos_rad[8];
    vec4 col_ext_type[8];
    vec4 col_vel[8];
    vec4 wind_mc;
    vec4 pt_lgt_pos;
    vec4 pt_lgt_cfg;
    vec4 source_wind;
    ivec4 source_modes;
    ivec4 gpu_src_meta;
    vec4 source_unit_scale;
    vec4 source_unit_offset;
    vec4 source_matrix0, source_matrix1, source_matrix2;
    ivec4 source_color;
    vec4 collider_min, collider_max;
    vec4 collider_to_shape[8][3];
    vec4 collider_velocity_gradient[8][3];
    ivec4 scene_light_meta;
    vec4 scene_ambient;
    vec4 scene_light_pos[4];
    vec4 scene_light_dir[4];
    vec4 scene_light_col[4];
    vec4 scene_light_spot[4];
    vec4 spot_proj_right;
    vec4 spot_proj_up;
    vec4 sphere_src_pos_rad;
    vec4 sphere_src_vel_dens;
    vec4 noise_settings;
    vec4 sphere_src_temp_shift;
    vec4 cache_size, cache_center, cache_x, cache_y, cache_z, cache_offset;
} F;
bool near_colliders(vec3 position,float margin) {
    return F.collider_meta.x>0 && all(greaterThanEqual(position,F.collider_min.xyz-vec3(margin))) &&
           all(lessThanEqual(position,F.collider_max.xyz+vec3(margin)));
}
// Match the binary16 UAV writes between Niagara stages on the reference D3D12 path.
// A pack/unpack round trip can be folded away before the velocity comparison.
float grid_half_store(float v) {
    uint bits = floatBitsToUint(v);
    uint magnitude = bits & 0x7fffffffu;
    if (magnitude < 0x38800000u) // Below the smallest normal binary16 value.
        return trunc(v * 16777216.0) / 16777216.0;
    if (magnitude >= 0x7f800000u) return v;
    // Binary16 has ten fractional bits. Round finite overflows toward zero.
    uint truncated = min(magnitude & 0x7fffe000u, 0x477fe000u);
    return uintBitsToFloat((bits & 0x80000000u) | truncated);
}
vec3 grid_half_store(vec3 v) {
    return vec3(grid_half_store(v.x), grid_half_store(v.y), grid_half_store(v.z));
}
// Both raster-grid source variants use a two-cell boundary in ComputeBoundary.
int domain_border_width() { return abs(F.source_wind.w) > 0.5 ? 2 : 1; }
int scalar_cells() { return F.scalar_sz.x * F.scalar_sz.y * F.scalar_sz.z; }
int velocity_owner(int cell) { return scalar_cells() + cell; }
int velocity_value(int cell) { return scalar_cells() + F.sim_sz.x*F.sim_sz.y*F.sim_sz.z + 3*cell; }
)GLSL";

const char *kCubicAdvection = R"GLSL(
// Cache the 4x4x4 stencils used by adjacent cells. A large displacement
// can leave the tile and still uses the same interpolation and limiter.
const ivec3 tile_size = ivec3(gl_WorkGroupSize) + ivec3(4);
const int tile_cells = tile_size.x * tile_size.y * tile_size.z;
#ifdef DENSITY_STENCIL
shared float tile[tile_cells];
#define FIELD_VALUE(v) ((v).x)
#define TILE_VALUE(i) vec4(tile[i],0.0,0.0,1.0)
#else
shared vec4 tile[tile_cells];
#define FIELD_VALUE(v) (v)
#define TILE_VALUE(i) tile[i]
#endif
shared uint mixed_tile;
ivec3 tile_origin() { return ivec3(gl_WorkGroupID * gl_WorkGroupSize) - 2; }
int tile_index(ivec3 p) { return p.x + tile_size.x * (p.y + tile_size.y * p.z); }
void cache_stencil(sampler3D field, ivec3 dims) {
    int lane = int(gl_LocalInvocationIndex);
    if (lane == 0) mixed_tile = 0u;
    barrier();
    vec4 first = texelFetch(field, clamp(tile_origin(), ivec3(0), dims - 1), 0);
    bool mixed = false;
    for (int i = lane; i < tile_cells; i += int(gl_WorkGroupSize.x * gl_WorkGroupSize.y * gl_WorkGroupSize.z)) {
        ivec3 cell = ivec3(i % tile_size.x, (i / tile_size.x) % tile_size.y, i / (tile_size.x * tile_size.y));
        vec4 v = texelFetch(field, clamp(tile_origin() + cell, ivec3(0), dims - 1), 0);
        tile[i] = FIELD_VALUE(v);
        mixed = mixed || any(notEqual(v, first));
    }
    if (mixed) atomicOr(mixed_tile, 1u);
    barrier();
}
vec4 lagrange_weights(float f) {
    return vec4(-f*(f-1.0)*(f-2.0), 3.0*(f+1.0)*(f-1.0)*(f-2.0),
                -3.0*(f+1.0)*f*(f-2.0), (f+1.0)*f*(f-1.0)) / 6.0;
}
#ifdef VELOCITY_STENCIL
// Keep the generated SimGrid polynomial order through all three axes.
// Accumulating precomputed weights rounds differently near a local extremum.
vec4 velocity_axis(vec4 a, vec4 b, vec4 c, vec4 d, float t) {
    vec4 c0 = 6.0*a;
    vec4 c1 = -11.0*a + 18.0*b - 9.0*c + 2.0*d;
    vec4 c2 = 6.0*a - 15.0*b + 12.0*c - 3.0*d;
    vec4 c3 = -a + 3.0*b - 3.0*c + d;
    return (1.0/6.0)*(c0+t*(c1+t*(c2+t*c3)));
}
#endif
vec4 advect_sample(sampler3D field, vec3 uvw, ivec3 dims, bool cubic) {
    vec3 grid_pos = uvw * vec3(dims) - 0.5;
    ivec3 base = ivec3(floor(grid_pos));
    if (!cubic || any(lessThanEqual(base, ivec3(1))) || any(greaterThanEqual(base, dims - 2)))
        return textureLod(field, uvw, 0.0);
    ivec3 local_base = base - tile_origin();
    bool cached = all(greaterThanEqual(local_base, ivec3(1))) && all(lessThan(local_base + 2, tile_size));
    if (cached && mixed_tile == 0u) return TILE_VALUE(0);
    vec3 f = fract(grid_pos);
#ifdef VELOCITY_STENCIL
    vec4 planes[4], rows[4], vals[4];
    vec4 lo = vec4(65504.0), hi = -lo;
    for (int z=0; z<4; ++z) {
        for (int y=0; y<4; ++y) {
            for (int x=0; x<4; ++x) {
                ivec3 offset = ivec3(x,y,z) - 1;
                vec4 value = cached ? TILE_VALUE(tile_index(local_base + offset)) : texelFetch(field, base + offset, 0);
                vals[x] = value;
                lo = min(lo,value);
                hi = max(hi,value);
            }
            rows[y] = velocity_axis(vals[0],vals[1],vals[2],vals[3],1.0+f.x);
        }
        planes[z] = velocity_axis(rows[0],rows[1],rows[2],rows[3],1.0+f.y);
    }
    vec4 result = velocity_axis(planes[0],planes[1],planes[2],planes[3],1.0+f.z);
    if (F.collider_meta.w == 5) return result;
#else
    vec4 wx = lagrange_weights(f.x), wy = lagrange_weights(f.y), wz = lagrange_weights(f.z);
    vec4 lo = vec4(65504.0), hi = -lo, result = vec4(0.0);
    for (int z = 0; z < 4; ++z) {
        vec4 plane = vec4(0.0);
        for (int y = 0; y < 4; ++y) {
            vec4 row = vec4(0.0);
            for (int x = 0; x < 4; ++x) {
                ivec3 offset = ivec3(x,y,z) - 1;
                vec4 value = cached ? TILE_VALUE(tile_index(local_base + offset)) : texelFetch(field, base + offset, 0);
                row += wx[x] * value;
                lo = min(lo, value);
                hi = max(hi, value);
            }
            plane += wy[y] * row;
        }
        result += wz[z] * plane;
    }
#endif
    return clamp(result, lo, hi);
}
)GLSL";

// The Niagara splat traverses X, then Y, then Z and replaces overlapping
// samples, including zeroes on the falloff rim. All velocity components must
// belong to the same writer, so resolve its index before publishing the vector.
const char *kRasterSource = R"GLSL(
vec3 source_grid_unit(vec3 position) {
    if (F.source_color.z != 0)
        return position.x * F.source_matrix0.xyz + position.y * F.source_matrix1.xyz +
               position.z * F.source_matrix2.xyz + F.source_unit_offset.xyz;
    vec3 local = position.x * F.w2l0.xyz + position.y * F.w2l1.xyz + position.z * F.w2l2.xyz;
    return local * F.source_unit_scale.xyz + F.source_unit_offset.xyz;
}
void splat_source(int owner, vec3 uvw, float radius_cm, float density, float temperature, vec3 velocity, bool vector_field, vec4 particle_color) {
    if (publish_source && !vector_field && F.source_color.x < 0) return;
    ivec3 dims = vector_field ? F.sim_sz.xyz : F.scalar_sz.xyz;
    float spacing = vector_field ? F.dt_dx_dxs_t.y : F.dt_dx_dxs_t.z;
    float scale = vector_field ? F.scatter_splats.z : F.scatter_splats.x;
    float r = max(0.0, radius_cm * scale / spacing);
    // Color and density have independent footprints even though both use the scalar grid.
    bool color_enabled = !vector_field && F.source_color.x >= 0;
    float color_radius = color_enabled ? max(0.0, (radius_cm / spacing) * intBitsToFloat(F.source_color.w)) : 0.0;
    float extent = max(r, color_radius);
    vec3 index = uvw * vec3(dims) - 0.5;
    if (any(lessThan(index + extent, vec3(-1))) || any(greaterThanEqual(index - extent, vec3(dims)))) return;
    // Niagara adds each integer offset before truncation. At the lower face
    // fractional negative coordinates can still address cell zero.
    ivec3 radius = ivec3(ceil(extent));
    ivec3 lo = max(-radius, ivec3(floor(-1.0 - index)) + 1);
    ivec3 hi = min(radius, ivec3(ceil(vec3(dims) - index)) - 1);
    for (int x = lo.x; x <= hi.x; ++x)
    for (int y = lo.y; y <= hi.y; ++y)
    for (int z = lo.z; z <= hi.z; ++z) {
        vec3 offset = vec3(x,y,z);
        float distance_sq = dot(offset,offset);
        bool in_color = color_enabled && sqrt(distance_sq) <= color_radius;
        bool in_field = distance_sq <= r*r;
        if (!in_color && !in_field) continue;
        ivec3 p = ivec3(index + offset);
        if (any(lessThan(p,ivec3(0))) || any(greaterThanEqual(p,dims))) continue;
        int cell = p.x + dims.x * (p.y + dims.y * p.z);
        if (!vector_field) {
            // A color splat is a separate unattenuated write in the Niagara
            // raster grid. Resolve one owner before publishing both half pairs.
            if (in_color) {
                int address = F.source_color.y + 3*cell;
                if (!publish_source) atomicExchange(raster.v[address], owner);
                else if (raster.v[address] == owner) {
                    raster.v[address+1] = int(packHalf2x16(particle_color.rg));
                    raster.v[address+2] = int(packHalf2x16(particle_color.ba));
                }
            }
            if (publish_source || !in_field) continue;
            float weight = 1.0;
            if (F.scatter_mults.w > 0.5 && r > 0.0)
                weight -= smoothstep(max(0.0,r-2.41421),r,length(index-vec3(p)));
            float value = grid_half_store(density * weight);
            // The scalar texture's RG channels must share a single writer.
            int word = F.source_wind.w < -0.5 ? int(packHalf2x16(vec2(value,temperature * weight))) : floatBitsToInt(value);
            atomicExchange(raster.v[cell], word);
            continue;
        }
        int base = velocity_owner(cell);
        if (!publish_source) {
            atomicExchange(raster.v[base], owner);
        } else if (raster.v[base] == owner) {
            ivec3 bits = floatBitsToInt(grid_half_store(velocity));
            int value = velocity_value(cell);
            raster.v[value] = bits.x;
            raster.v[value+1] = bits.y;
            raster.v[value+2] = bits.z;
        }
    }
}
)GLSL";

// Particle scatter from the CPU transfer buffer.
String make_scatter_glsl(bool publish = false, bool has_color = false) {
    return String("#version 450\n") + (has_color ? "#define HAS_COLOR\n" : "") +
           String("layout(local_size_x=64,local_size_y=1,local_size_z=1) in;\n"
                  "struct Particle { vec4 pos_rad; vec4 vel_dens; vec4 temp_pad; vec4 source_rgba; };\n"
                  "layout(set=0,binding=0,std430) buffer Raster { int v[]; } raster;\n"
                  "layout(set=1,binding=0,std430) readonly buffer Parts { Particle p[]; } parts;\n") +
           kUBOHeader + (publish ? "const bool publish_source = true;\n" : "const bool publish_source = false;\n") + kRasterSource +
           R"GLSL(
void main() {
    uint idx = gl_GlobalInvocationID.x;
    uint count = uint(F.lgt2_sh_ms_pc_sdt.z);
    if (idx >= count) return;
    Particle pt = parts.p[idx];
    vec3 wpos = pt.pos_rad.xyz;
    float radius = max(pt.pos_rad.w, 0.0);
    vec3 vel = pt.vel_dens.xyz;
    float dens = pt.vel_dens.w;
    float temp = pt.temp_pad.x;
    if (F.source_color.x < 0 && abs(dens) < 1e-7 && abs(temp) < 1e-7 && dot(vel, vel) < 1e-7) return;

    // UE WorldToLocal row-major multiplication: mul(float4(wpos, 1), WorldToLocal)
    vec3 lpos = vec3(
        dot(vec4(wpos, 1.0), vec4(F.w2l0.x, F.w2l1.x, F.w2l2.x, F.w2l3.x)),
        dot(vec4(wpos, 1.0), vec4(F.w2l0.y, F.w2l1.y, F.w2l2.y, F.w2l3.y)),
        dot(vec4(wpos, 1.0), vec4(F.w2l0.z, F.w2l1.z, F.w2l2.z, F.w2l3.z))
    );
    vec3 ext = max(F.extents_t1.xyz, vec3(1e-3));
    vec3 unit_p = (lpos / ext) + 0.5;
    if (abs(F.source_wind.w) > 0.5) {
        vec4 source_rgba = pt.source_rgba;
        unit_p = source_grid_unit(wpos);
        splat_source(int(idx)+1, unit_p, radius, dens*F.scatter_mults.x, temp*F.scatter_mults.y, vel*F.scatter_mults.z, false, source_rgba);
        splat_source(int(idx)+1, unit_p, radius, dens*F.scatter_mults.x, temp*F.scatter_mults.y, vel*F.scatter_mults.z, true, source_rgba);
        return;
    }
    if (any(lessThan(unit_p, vec3(-0.05))) || any(greaterThan(unit_p, vec3(1.05)))) return;

    ivec3 sz = F.scalar_sz.xyz;
    vec3 cell_f = unit_p * vec3(sz);
    ivec3 center = ivec3(floor(cell_f));
    float dxs = max(F.dt_dx_dxs_t.z, 1e-4);
    float dt_scale = F.lgt2_sh_ms_pc_sdt.w > 0.5 ? F.dt_dx_dxs_t.x : 1.0;
    float d_val = dens * F.scatter_mults.x * dt_scale;
    float t_val = temp * F.scatter_mults.y * dt_scale;
    // UE5 Grid3D_Gas_ParticleScatterSource: Velocity is NOT scaled by dt!
    vec3 v_val = vel * F.scatter_mults.z;
    // UE5 Grid3D_Gas_ParticleScatterSource: SplatSize* multiplies particle radius (or dxs if radius == 0)
    float base_r = radius > 1e-4 ? radius : dxs;
    float r_d = base_r * max(1.0, F.scatter_splats.x);
    float r_t = base_r * max(1.0, F.scatter_splats.y);
    float r_v = base_r * max(1.0, F.scatter_splats.z);
    float r_max = max(r_d, max(r_t, r_v));
    int splat_r = clamp(int(ceil(r_max / dxs)), 1, 8);
    bool falloff = F.scatter_mults.w > 0.5;
    const float FIX = 256.0;

    ivec3 lo = max(center - ivec3(splat_r), ivec3(0));
    ivec3 hi = min(center + ivec3(splat_r), sz - ivec3(1));
    for (int z = lo.z; z <= hi.z; ++z) {
        for (int y = lo.y; y <= hi.y; ++y) {
            for (int x = lo.x; x <= hi.x; ++x) {
                vec3 diff = (vec3(x, y, z) + 0.5 - cell_f) * dxs;
                float dist = length(diff);
                if (dist > r_max) continue;
#ifdef HAS_COLOR
                int base = (x + sz.x * (y + sz.y * z)) * 9;
#else
                int base = (x + sz.x * (y + sz.y * z)) * 6;
#endif
                if (dist <= r_d && abs(d_val) > 1e-6) {
                    float wd = falloff ? 1.0 - smoothstep(F.source_wind.w > 0.5 ? max(0.0, r_d - 2.41421 * dxs) : 0.0, r_d, dist) : 1.0;
                    if (F.source_wind.w > 0.5)
                        atomicExchange(raster.v[base], floatBitsToInt(d_val * wd));
                    else {
                        atomicAdd(raster.v[base], int(round(clamp(d_val * wd, -2000.0, 2000.0) * FIX)));
#ifdef HAS_COLOR
                        float cw = clamp(d_val * wd, 0.0, 2000.0);
                        vec3 pc = max(pt.temp_pad.yzw, vec3(0.0));
                        atomicAdd(raster.v[base + 6], int(round(cw * pc.r * FIX)));
                        atomicAdd(raster.v[base + 7], int(round(cw * pc.g * FIX)));
                        atomicAdd(raster.v[base + 8], int(round(cw * pc.b * FIX)));
#endif
                    }
                }
                if (dist <= r_t && abs(t_val) > 1e-6) {
                    float wt = falloff ? 1.0 - smoothstep(F.source_wind.w > 0.5 ? max(0.0, r_t - 2.41421 * dxs) : 0.0, r_t, dist) : 1.0;
                    atomicAdd(raster.v[base + 1], int(round(clamp(t_val * wt, -2000.0, 2000.0) * FIX)));
                }
                if (dist <= r_v && dot(v_val, v_val) > 1e-6) {
                    float wv = falloff ? 1.0 - smoothstep(F.source_wind.w > 0.5 ? max(0.0, r_v - 2.41421 * dxs) : 0.0, r_v, dist) : 1.0;
                    int iwv = int(round(wv * FIX));
                    if (iwv > 0) {
                        atomicAdd(raster.v[base + 2], int(round(clamp(v_val.x * wv, -5000.0, 5000.0) * FIX)));
                        atomicAdd(raster.v[base + 3], int(round(clamp(v_val.y * wv, -5000.0, 5000.0) * FIX)));
                        atomicAdd(raster.v[base + 4], int(round(clamp(v_val.z * wv, -5000.0, 5000.0) * FIX)));
                        atomicAdd(raster.v[base + 5], F.source_wind.w > 0.5 ? int(FIX) : iwv);
                    }
                }
            }
        }
    }
}
)GLSL";
}

// 1b. Zero-Readback GPU-to-GPU Scatter (reads NBNativeGPUPersistent SSBO + state.prev_alive directly on GPU!)
String make_scatter_gpu_glsl(bool publish = false, bool has_color = false) {
    return String("#version 450\n") + (has_color ? "#define HAS_COLOR\n" : "") +
           String("layout(local_size_x=64,local_size_y=1,local_size_z=1) in;\n"
                  "layout(set=0,binding=0,std430) buffer Raster { int v[]; } raster;\n"
                  "layout(set=1,binding=0,std430) readonly buffer SrcParticles { vec4 data[]; } src;\n"
                  "layout(set=1,binding=1,std430) readonly buffer GpuState { uint prev_alive; uint birth_count; uint total_count; uint stride_vec4; } gstate;\n") +
           kUBOHeader + (publish ? "const bool publish_source = true;\n" : "const bool publish_source = false;\n") + kRasterSource +
           R"GLSL(
void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= gstate.prev_alive) return;
    uint stride = uint(max(F.gpu_src_meta.x, 48));
    uint pbase = idx * stride;
    vec3 wpos = src.data[pbase + 0u].xyz;
    float radius = F.gpu_src_meta.y >= 0 ? max(src.data[pbase + uint(F.gpu_src_meta.y)].x, 0.0) : 0.0;
    float dens = F.gpu_src_meta.z >= 0 ? src.data[pbase + uint(F.gpu_src_meta.z)].x : 0.0;
    float temp = F.gpu_src_meta.w >= 0 ? src.data[pbase + uint(F.gpu_src_meta.w)].x : 0.0;
    int vel_slot = int(round(F.scatter_splats.w));
    vec3 vel = vel_slot >= 0 ? src.data[pbase + uint(vel_slot)].xyz : src.data[pbase + 1u].xyz;
    if (F.source_color.x < 0 && abs(dens) < 1e-7 && abs(temp) < 1e-7 && dot(vel, vel) < 1e-7) return;

    vec3 lpos = vec3(
        dot(vec4(wpos, 1.0), vec4(F.w2l0.x, F.w2l1.x, F.w2l2.x, F.w2l3.x)),
        dot(vec4(wpos, 1.0), vec4(F.w2l0.y, F.w2l1.y, F.w2l2.y, F.w2l3.y)),
        dot(vec4(wpos, 1.0), vec4(F.w2l0.z, F.w2l1.z, F.w2l2.z, F.w2l3.z))
    );
    vec3 ext = max(F.extents_t1.xyz, vec3(1e-3));
    vec3 unit_p = (lpos / ext) + 0.5;
    if (abs(F.source_wind.w) > 0.5) {
        vec4 source_rgba = F.source_color.x > 0 ? src.data[pbase + uint(F.source_color.x)] : vec4(1);
        unit_p = source_grid_unit(wpos);
        splat_source(int(idx)+1, unit_p, radius, dens*F.scatter_mults.x, temp*F.scatter_mults.y, vel*F.scatter_mults.z, false, source_rgba);
        splat_source(int(idx)+1, unit_p, radius, dens*F.scatter_mults.x, temp*F.scatter_mults.y, vel*F.scatter_mults.z, true, source_rgba);
        return;
    }
    if (any(lessThan(unit_p, vec3(-0.05))) || any(greaterThan(unit_p, vec3(1.05)))) return;

    ivec3 sz = F.scalar_sz.xyz;
    vec3 cell_f = unit_p * vec3(sz);
    ivec3 center = ivec3(floor(cell_f));
    float dxs = max(F.dt_dx_dxs_t.z, 1e-4);
    float dt_scale = F.lgt2_sh_ms_pc_sdt.w > 0.5 ? F.dt_dx_dxs_t.x : 1.0;
    float d_val = dens * F.scatter_mults.x * dt_scale;
    float t_val = temp * F.scatter_mults.y * dt_scale;
    vec3 v_val = vel * F.scatter_mults.z;
    float base_r = radius > 1e-4 ? radius : dxs;
    float r_d = base_r * max(1.0, F.scatter_splats.x);
    float r_t = base_r * max(1.0, F.scatter_splats.y);
    float r_v = base_r * max(1.0, F.scatter_splats.z);
    float r_max = max(r_d, max(r_t, r_v));
    int splat_r = clamp(int(ceil(r_max / dxs)), 1, 8);
    bool falloff = F.scatter_mults.w > 0.5;
    const float FIX = 256.0;

    ivec3 lo = max(center - ivec3(splat_r), ivec3(0));
    ivec3 hi = min(center + ivec3(splat_r), sz - ivec3(1));
    for (int z = lo.z; z <= hi.z; ++z) {
        for (int y = lo.y; y <= hi.y; ++y) {
            for (int x = lo.x; x <= hi.x; ++x) {
                vec3 diff = (vec3(x, y, z) + 0.5 - cell_f) * dxs;
                float dist = length(diff);
                if (dist > r_max) continue;
#ifdef HAS_COLOR
                int base = (x + sz.x * (y + sz.y * z)) * 9;
#else
                int base = (x + sz.x * (y + sz.y * z)) * 6;
#endif
                if (dist <= r_d && abs(d_val) > 1e-6) {
                    float wd = falloff ? 1.0 - smoothstep(F.source_wind.w > 0.5 ? max(0.0, r_d - 2.41421 * dxs) : 0.0, r_d, dist) : 1.0;
                    if (F.source_wind.w > 0.5)
                        atomicExchange(raster.v[base], floatBitsToInt(d_val * wd));
                    else {
                        atomicAdd(raster.v[base], int(round(clamp(d_val * wd, -2000.0, 2000.0) * FIX)));
#ifdef HAS_COLOR
                        float cw = clamp(d_val * wd, 0.0, 2000.0);
                        vec3 pc = max(src.data[pbase + 4u].rgb, vec3(0.0));
                        atomicAdd(raster.v[base + 6], int(round(cw * pc.r * FIX)));
                        atomicAdd(raster.v[base + 7], int(round(cw * pc.g * FIX)));
                        atomicAdd(raster.v[base + 8], int(round(cw * pc.b * FIX)));
#endif
                    }
                }
                if (dist <= r_t && abs(t_val) > 1e-6) {
                    float wt = falloff ? 1.0 - smoothstep(F.source_wind.w > 0.5 ? max(0.0, r_t - 2.41421 * dxs) : 0.0, r_t, dist) : 1.0;
                    atomicAdd(raster.v[base + 1], int(round(clamp(t_val * wt, -2000.0, 2000.0) * FIX)));
                }
                if (dist <= r_v && dot(v_val, v_val) > 1e-6) {
                    float wv = falloff ? 1.0 - smoothstep(F.source_wind.w > 0.5 ? max(0.0, r_v - 2.41421 * dxs) : 0.0, r_v, dist) : 1.0;
                    int iwv = int(round(wv * FIX));
                    if (iwv > 0) {
                        atomicAdd(raster.v[base + 2], int(round(clamp(v_val.x * wv, -5000.0, 5000.0) * FIX)));
                        atomicAdd(raster.v[base + 3], int(round(clamp(v_val.y * wv, -5000.0, 5000.0) * FIX)));
                        atomicAdd(raster.v[base + 4], int(round(clamp(v_val.z * wv, -5000.0, 5000.0) * FIX)));
                        atomicAdd(raster.v[base + 5], F.source_wind.w > 0.5 ? int(FIX) : iwv);
                    }
                }
            }
        }
    }
}
)GLSL";
}

// 2. Fused Pre-Sim Velocity (Boundary + Buoyancy + Curl/Vorticity + Dual Turbulence + Force Integration + Raster Velocity Sourcing)
const char *kApplyDensity = R"GLSL(
void apply_density(ivec3 p, bool wall) {
    int base = p.x + F.scalar_sz.x * (p.y + F.scalar_sz.y * p.z);
    if (wall) {
        imageStore(scalar,p,vec4(0.0));
        raster.v[base] = 0;
    } else if (raster.v[base] != 0) {
        if (F.source_wind.w < -0.5) {
            vec2 pair = unpackHalf2x16(uint(raster.v[base]));
            vec4 previous = imageLoad(scalar,p);
            previous.xy = F.source_modes.x != 0 ? max(previous.xy,pair) : previous.xy + F.dt_dx_dxs_t.x * pair;
            imageStore(scalar,p,previous);
            raster.v[base] = 0;
            return;
        }
        float value = intBitsToFloat(raster.v[base]);
        float previous = imageLoad(scalar,p).x;
        float result = F.source_modes.x != 0 ? max(previous,value) : previous + F.dt_dx_dxs_t.x * value;
        imageStore(scalar,p,vec4(result,0.0,0.0,0.0));
        raster.v[base] = 0;
    }
}
)GLSL";

String make_pre_sim_glsl(bool matched = false, bool indexed = false) {
    return String("#version 450\n") +
           (indexed ? "#define INDEXED_COLLIDERS\n" : "") +
           (matched ? "layout(local_size_x=8,local_size_y=4,local_size_z=4) in;\n" :
                      "layout(local_size_x=8,local_size_y=4,local_size_z=2) in;\n") +
                  "layout(set=0,binding=0,rgba16f) uniform readonly image3D vel_in;\n"
                  "layout(set=0,binding=1,rgba16f) uniform writeonly image3D vel_out;\n"
                  "layout(set=0,binding=3,std430) buffer Raster { int v[]; } raster;\n" +
           (matched ? "#define MATCHED_DENSITY\nlayout(set=0,binding=2,r16f) uniform image3D scalar;\n" :
                      "layout(set=0,binding=2) uniform sampler3D scalar_samp;\n") +
           kUBOHeader + (matched ? kApplyDensity : "") + turbulence_kernel + boundary_kernel +
           R"GLSL(
layout(set=0,binding=4) uniform sampler3D noise_lattice;
float gradient_noise(vec3 pos) {
    vec3 q = fract(pos / 15.0) * 15.0;
    vec3 a = fract(q);
    vec3 ramp = a*a*a*(a*(a*6.0-15.0)+10.0);
    vec4 grad = textureLod(noise_lattice, (floor(q)+ramp+0.5)/16.0, 0.0);
    return dot(q,grad.xyz*(255.0/127.0)-1.0)-(grad.w*255.0-127.0);
}
vec3 temperature_force(vec3 uvw, float temp, vec3 velocity, float dx) {
    float mask = clamp((temp-0.1)/0.05,0.0,1.0);
    if (mask == 0.0) return vec3(0.0);
    mat3 domain = mat3(F.source_matrix0.xyz,F.source_matrix1.xyz,F.source_matrix2.xyz);
    vec3 world = inverse(domain)*(uvw-F.source_unit_offset.xyz);
    float freq = min(F.noise_settings.y,1.0/dx);
    float phase = F.dt_dx_dxs_t.w * 0.5;
    vec3 noise;
    noise.x = gradient_noise(world*freq+phase);
    world += vec3(123.45,234.56,345.67);
    noise.y = gradient_noise(world*freq+phase);
    world -= vec3(987.65,876.54,765.43);
    noise.z = gradient_noise(world*freq+phase);
    noise *= mask;
    float speed = length(velocity);
    vec3 direction = length(noise)>1e-5 ? normalize(noise) : vec3(0,0,1);
    vec3 motion = speed>1e-5 ? velocity/speed : vec3(0,0,1);
    float limit = speed*(1.0-clamp(dot(direction,motion),0.0,1.0));
    vec3 f = F.noise_settings.x*sqrt(3.0)>limit ? noise*F.noise_settings.x : direction*limit;
    return mat3(F.w2l0.xyz,F.w2l1.xyz,F.w2l2.xyz)*f;
}
#ifdef INDEXED_COLLIDERS
layout(set=1,binding=0,std430) readonly buffer ColliderIndex { vec4 rows[]; } C;
#define COL_POS(i) C.rows[F.collider_meta.y*2+9*(i)]
#define COL_EXT(i) C.rows[F.collider_meta.y*2+9*(i)+1]
#define COL_VEL(i) C.rows[F.collider_meta.y*2+9*(i)+2]
#define COL_ROW(i,j) C.rows[F.collider_meta.y*2+9*(i)+3+(j)]
#define COL_GRAD(i,j) C.rows[F.collider_meta.y*2+9*(i)+6+(j)]
#else
#define COL_POS(i) F.col_pos_rad[i]
#define COL_EXT(i) F.col_ext_type[i]
#define COL_VEL(i) F.col_vel[i]
#define COL_ROW(i,j) F.collider_to_shape[i][j]
#define COL_GRAD(i,j) F.collider_velocity_gradient[i][j]
#endif
vec3 rdv(ivec3 q, ivec3 sz) { return imageLoad(vel_in, clamp(q, ivec3(0), sz - 1)).xyz; }
vec3 compute_curl(ivec3 p, ivec3 sz, float inv2dx) {
    vec3 vxp = rdv(p + ivec3(1,0,0), sz), vxm = rdv(p - ivec3(1,0,0), sz);
    vec3 vyp = rdv(p + ivec3(0,1,0), sz), vym = rdv(p - ivec3(0,1,0), sz);
    vec3 vzp = rdv(p + ivec3(0,0,1), sz), vzm = rdv(p - ivec3(0,0,1), sz);
    return vec3((vyp.z - vym.z) - (vzp.y - vzm.y),
                (vzp.x - vzm.x) - (vxp.z - vxm.z),
                (vxp.y - vxm.y) - (vyp.x - vym.x)) * inv2dx;
}
// Niagara stores the magnitude in the FP16 TemporaryGrid before taking its gradient.
// Keep the workgroup interior on chip and compute only the halo from velocity.
#ifdef MATCHED_DENSITY
shared float tile_curl[gl_WorkGroupSize.x*gl_WorkGroupSize.y*gl_WorkGroupSize.z];
#endif
float curl_magnitude(ivec3 p, ivec3 sz, float inv2dx) {
#ifdef MATCHED_DENSITY
    ivec3 q = p - ivec3(gl_WorkGroupID * gl_WorkGroupSize);
    ivec3 tile = ivec3(gl_WorkGroupSize);
    if (all(greaterThanEqual(q,ivec3(0))) && all(lessThan(q,tile)))
        return tile_curl[q.x + tile.x*(q.y+tile.y*q.z)];
#endif
    float result = length(compute_curl(p,sz,inv2dx));
    return abs(F.source_wind.w) > 0.5 ? grid_half_store(result) : result;
}
void main() {
    ivec3 sz = F.sim_sz.xyz;
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    float inv2dx = 0.5 / max(F.dt_dx_dxs_t.y, 1e-4);
#ifdef MATCHED_DENSITY
    vec3 center_curl = vec3(0.0);
    if (F.g_vort.w != 0.0) {
        center_curl = compute_curl(p,sz,inv2dx);
        tile_curl[gl_LocalInvocationIndex] = grid_half_store(length(center_curl));
        barrier();
    }
#endif
    if (any(greaterThanEqual(p, sz))) return;
    vec3 uvw = (vec3(p) + 0.5) / vec3(sz);
    float dt = F.dt_dx_dxs_t.x;
    float dx = max(F.dt_dx_dxs_t.y, 1e-4);

    int oflags = int(F.tdiss_rel_open_sv.z);
    float boundary = nb_compute_box_boundary(p, sz, oflags, domain_border_width());

    vec4 prior_velocity = imageLoad(vel_in, p);
    vec3 vel = prior_velocity.xyz;
    if (F.collider_meta.z != 0) boundary = roundEven(prior_velocity.w);
#ifdef MATCHED_DENSITY
    vec2 sc = vec2(imageLoad(scalar,p).x,0.0);
#else
    vec2 sc = textureLod(scalar_samp, uvw, 0.0).xy;
#endif
    float density = sc.x;
    float temp = sc.y;

    vec3 force = F.source_wind.xyz;
    float temperature_dz = -F.buoy_diss.y * temp * F.g_vort.z * dt;
    // Buoyancy + Wind drag (apply to smoke/heated plume; avoids accelerating millions of empty air cells)
    force += (F.buoy_diss.x * density - F.buoy_diss.y * temp) * F.g_vort.xyz;
    if (F.wind_mc.w > 1e-5 && (density > 5e-4 || temp > 1e-3)) {
        force += (F.wind_mc.xyz - vel) * F.wind_mc.w;
    }

    float before_curl = force.z;
    // The modern stage confines velocity even in transparent air around the plume.
#ifndef MATCHED_DENSITY
    bool moving = abs(F.source_wind.w) > 0.5 || ((density > 8e-4 || temp > 1e-3) && dot(vel,vel) > 1e-2);
    vec3 center_curl = moving && F.g_vort.w != 0.0 ? compute_curl(p,sz,inv2dx) : vec3(0.0);
#endif
    if (any(notEqual(center_curl,vec3(0)))) {
        float cL = curl_magnitude(p - ivec3(1,0,0), sz, inv2dx);
        float cR = curl_magnitude(p + ivec3(1,0,0), sz, inv2dx);
        float cD = curl_magnitude(p - ivec3(0,1,0), sz, inv2dx);
        float cU = curl_magnitude(p + ivec3(0,1,0), sz, inv2dx);
        float cB = curl_magnitude(p - ivec3(0,0,1), sz, inv2dx);
        float cF = curl_magnitude(p + ivec3(0,0,1), sz, inv2dx);
        vec3 grad = vec3(cR - cL, cU - cD, cF - cB) * inv2dx;
        float glen = length(grad);
        if (glen > 1e-5) {
            force += cross(grad / glen, center_curl) * dx * F.g_vort.w;
        }
    }

    float curl_dz = (force.z - before_curl) * dt;
    // Turbulence 1 & 2
    vec3 local_pos = (uvw - 0.5) * F.extents_t1.xyz;
    float pre_noise = force.z;
    if (F.noise_settings.x > 0.0) {
        force += temperature_force(uvw,temp,vel,dx);
    } else if (F.extents_t1.w > 0.5) {
        force += nb_grid3d_turbulence(local_pos, F.turb1_params.z, F.turb1_params.w, F.dt_dx_dxs_t.w,
                                      F.turb1_bias_t2.xyz, density, F.turb1_bands.xy, F.turb1_params.x,
                                      temp, F.turb1_bands.zw, F.turb1_params.y);
    }
    if (F.turb1_bias_t2.w > 0.5) {
        force += nb_grid3d_turbulence(local_pos, F.turb2_params.z, F.turb2_params.w, F.dt_dx_dxs_t.w,
                                      F.turb2_bias_lgt.xyz, density, F.turb2_bands.xy, F.turb2_params.x,
                                      temp, F.turb2_bands.zw, F.turb2_params.y);
    }

    if (F.sphere_src_pos_rad.w > 0.0) {
        float sdist = length(local_pos - F.sphere_src_pos_rad.xyz);
        if (sdist < F.sphere_src_pos_rad.w) {
            float sfall = 1.0 - sdist / F.sphere_src_pos_rad.w;
            vel = mix(vel, F.sphere_src_vel_dens.xyz, clamp(sfall * dt * 8.0, 0.0, 1.0));
        }
    }

    vel += force * dt;
    float before_source = vel.z;

    // Transfer rasterized particle velocity (weighted average + UE5 Velocity Comp Mode = Max coupling,
    // box-filtered over fine scalar_sz subcells to eliminate downsample aliasing & velocity explosion)
    if (abs(F.source_wind.w) > 0.5) {
        int cell = p.x+sz.x*(p.y+sz.y*p.z);
        int base = velocity_owner(cell);
        if (raster.v[base] != 0) {
            // PreSimVelocity writes the half-float SimGrid before Sourcing
            // compares vector lengths. Preserve this intermediate rounding.
            vel = grid_half_store(vel);
            int value = velocity_value(cell);
            vec3 incoming = intBitsToFloat(ivec3(raster.v[value],raster.v[value+1],raster.v[value+2]));
            if (F.source_modes.y == 0) vel += incoming * dt;
            else if (dot(incoming,incoming) > dot(vel,vel)) vel = incoming;
            if (F.collider_meta.w == 0) raster.v[base] = 0;
        }
    } else if (F.lgt2_sh_ms_pc_sdt.z > 0.5) {
        ivec3 rsz = F.scalar_sz.xyz;
        ivec3 rp0 = clamp(ivec3(floor(vec3(p) / vec3(sz) * vec3(rsz))), ivec3(0), rsz - 1);
        ivec3 rp1 = clamp(ivec3(floor((vec3(p) + vec3(0.999)) / vec3(sz) * vec3(rsz))), rp0, min(rp0 + ivec3(1), rsz - 1));
        vec3 v_sum = vec3(0.0);
        float w_sum = 0.0;
        float max_w = 0.0;
        for (int rz = rp0.z; rz <= rp1.z; ++rz) {
            for (int ry = rp0.y; ry <= rp1.y; ++ry) {
                for (int rx = rp0.x; rx <= rp1.x; ++rx) {
                    int rbase = (rx + rsz.x * (ry + rsz.y * rz)) * 6;
                    int rw = raster.v[rbase + 5];
                    if (rw > 0) {
                        v_sum += vec3(float(raster.v[rbase + 2]), float(raster.v[rbase + 3]), float(raster.v[rbase + 4]));
                        float fw = float(rw);
                        w_sum += fw;
                        max_w = max(max_w, fw / 256.0);
                    }
                }
            }
        }
        if (w_sum > 0.0) {
            vec3 pvel = v_sum / w_sum;
            float cov = clamp(max_w, 0.0, 1.0);
            float rate = clamp(1.0 - exp(-14.0 * dt), 0.0, 1.0) * cov;
            vel = mix(vel, pvel, dot(pvel, pvel) > dot(vel, vel) ? rate : rate * 0.40);
        }
    }

    if (F.collider_meta.w != 0) {
        vec4 terms = F.collider_meta.w == 2 ? vec4(temp,boundary,(force.z-pre_noise)*dt,vel.z)
            : vec4(temperature_dz, curl_dz, vel.z - before_source, before_source);
        imageStore(vel_out, p, terms);
        return;
    }
    // Scene Colliders (Sphere / Box SDF obstacles + solid velocity)
    vec3 solid_vel = vec3(0.0);
    bool has_solid_vel = false;
    #ifdef INDEXED_COLLIDERS
    int cursor = 0, winner = -1;
    int nodes = near_colliders(local_pos,0.0) ? F.collider_meta.y : 0;
    while (cursor < nodes) {
        vec4 low = C.rows[2*cursor], high = C.rows[2*cursor+1];
        if (any(lessThan(local_pos,low.xyz)) || any(greaterThan(local_pos,high.xyz))) {
            cursor = floatBitsToInt(low.w);
            continue;
        }
        ++cursor;
        int ci = floatBitsToInt(high.w);
        if (ci <= winner) continue;
    #else
    int ncol = F.collider_meta.z == 0 && near_colliders(local_pos,0.0) ? F.collider_meta.x : 0;
    for (int ci = 0; ci < ncol; ++ci) {
    #endif
        vec4 geometry = COL_EXT(ci), origin = COL_POS(ci);
        vec3 d = local_pos - origin.xyz;
        int kind = int(geometry.w);
        if (kind == 0) {
            if (length(d) > origin.w) continue;
        } else if (kind == 1) {
            if (any(greaterThan(abs(d),geometry.xyz))) continue;
        } else {
            vec3 q = vec3(dot(d,COL_ROW(ci,0).xyz),dot(d,COL_ROW(ci,1).xyz),dot(d,COL_ROW(ci,2).xyz));
            if (kind == 4) q.y -= clamp(q.y,-geometry.y,geometry.y);
            bool inside = kind == 3 ? all(lessThanEqual(abs(q),geometry.xyz)) : dot(q,q)<=origin.w*origin.w;
#ifdef INDEXED_COLLIDERS
            if (kind == 5) {
                if (any(greaterThan(abs(q),geometry.xyz))) continue;
                ivec3 dims=ivec3(COL_ROW(ci,0).w,COL_ROW(ci,1).w,COL_ROW(ci,2).w);
                ivec3 cell=clamp(ivec3((q/(2.0*geometry.xyz)+0.5)*vec3(dims)),ivec3(0),dims-1);
                uint bit=uint(cell.x+dims.x*(cell.y+dims.y*cell.z));
                uint word=uint(8*F.collider_meta.y+36*F.collider_meta.x)+floatBitsToUint(COL_VEL(ci).w)+(bit>>5u);
                inside=(floatBitsToUint(C.rows[word>>2u][word&3u]) & (1u<<(bit&31u)))!=0u;
            }
#endif
            if (!inside) continue;
        }
        solid_vel = COL_VEL(ci).xyz;
        if (kind >= 2)
            solid_vel += vec3(dot(d,COL_GRAD(ci,0).xyz),dot(d,COL_GRAD(ci,1).xyz),dot(d,COL_GRAD(ci,2).xyz));
        has_solid_vel = true;
        boundary = 1.0;
        #ifdef INDEXED_COLLIDERS
        winner = ci;
        #endif
    }

    if (boundary == 1.0 || (abs(F.source_wind.w) > 0.5 && boundary != 0.0))
        vel = has_solid_vel ? solid_vel : vec3(0.0);
    imageStore(vel_out, p, vec4(vel, boundary));
#ifdef MATCHED_DENSITY
    apply_density(p,boundary != 0.0);
#endif
}
)GLSL";
}

String make_source_scalar_glsl(bool color = false) {
    return String("#version 450\n"
                  "layout(local_size_x=8,local_size_y=4,local_size_z=2) in;\n"
                  "layout(set=0,binding=0,rgba16f) uniform image3D scalar;\n"
                  "layout(set=0,binding=1,std430) buffer Raster { int v[]; } raster;\n"
                  "layout(set=0,binding=2) uniform sampler3D velocity_boundary;\n") + (color ? String("#define PAIRED_COLOR\nlayout(set=0,binding=3,rgba16f) uniform image3D color_grid;\n") : String()) + kUBOHeader + kApplyDensity + R"GLSL(
void main() {
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz), sz = F.scalar_sz.xyz;
    if (any(greaterThanEqual(p, sz))) return;
    vec3 uvw = (vec3(p)+0.5)/vec3(sz);
    vec3 edge = min(uvw,1.0-uvw)*vec3(F.sim_sz.xyz);
    bool near_wall = min(edge.x,min(edge.y,edge.z)) < float(domain_border_width()) + 0.5 || F.collider_meta.x > 0;
#ifdef PAIRED_COLOR
    int address = F.source_color.y + 3*(p.x + sz.x*(p.y + sz.y*p.z));
    if (raster.v[address] != 0) {
        vec4 rgba = vec4(unpackHalf2x16(uint(raster.v[address+1])), unpackHalf2x16(uint(raster.v[address+2])));
        imageStore(color_grid, p, mix(imageLoad(color_grid,p), rgba, rgba.a));
        raster.v[address] = 0;
    }
#endif
    apply_density(p,near_wall && textureLod(velocity_boundary,uvw,0.0).w > 1e-5);
}
)GLSL";
}

// 3. Semi-Lagrangian velocity advection
String advection_header(int height) {
    return "#version 450\nlayout(local_size_x=8,local_size_y=" + String::num_int64(height) + ",local_size_z=4) in;\n";
}

String make_advect_vel_glsl(int height = 4) {
    return advection_header(height) +
                  "layout(set=0,binding=0) uniform sampler3D vel_samp;\n"
                  "layout(set=0,binding=1,rgba16f) uniform writeonly image3D vel_out;\n" +
           kUBOHeader + "\n#define VELOCITY_STENCIL\n" + kCubicAdvection +
           R"GLSL(
void main() {
    ivec3 sz = F.sim_sz.xyz;
    if (F.source_modes.w != 0) cache_stencil(vel_samp, sz);
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz))) return;
    vec3 uvw = (vec3(p) + 0.5) / vec3(sz);
    vec4 cur = textureLod(vel_samp, uvw, 0.0);
    vec3 cur_v = cur.xyz;
    float dt = F.dt_dx_dxs_t.x;
    float dx = max(F.dt_dx_dxs_t.y, 1e-4);
    vec3 step_cells = (dt / dx) * cur_v;
    if (abs(F.source_wind.w) < 0.5) step_cells = clamp(step_cells, vec3(-16.0), vec3(16.0));
    vec3 prev = (vec3(p) - step_cells + 0.5) / vec3(sz) - F.sphere_src_temp_shift.yzw;
    bool moved_out = any(lessThan(prev, vec3(0.0))) || any(greaterThan(prev, vec3(1.0)));
    if (F.collider_meta.w == 3) {
        imageStore(vel_out,p,vec4(prev,moved_out ? 1.0 : 0.0));
        return;
    }
    if (F.collider_meta.w == 4) {
        vec3 linear_v = textureLod(vel_samp, prev, 0.0).xyz;
        vec3 cubic_v = advect_sample(vel_samp, prev, sz, true).xyz;
        imageStore(vel_out,p,vec4(moved_out ? vec3(0.0) : cubic_v - linear_v, 0.0));
        return;
    }
    vec3 adv = moved_out ? vec3(0.0)
                         : ((all(equal(step_cells, vec3(0.0))) && all(equal(F.sphere_src_temp_shift.yzw, vec3(0.0))))
                                ? cur_v
                                : advect_sample(vel_samp, prev, sz, F.source_modes.w != 0).xyz);
    imageStore(vel_out, p, vec4(adv, cur.w));
}
)GLSL";
}

const char *kPressureWeight = R"GLSL(
float pressure_weight() {
    return min(abs(F.source_wind.w) > 0.5 ? 1.99999 : 1.93, 1.0 + clamp(F.tdiss_rel_open_sv.y,0.0,1.0));
}
)GLSL";

// Adjacent invocations in a pressure sweep update every other voxel. Store
// the two colors contiguously to coalesce the six stencil reads for FP32 grids.
const char *kPressureAddress = R"GLSL(
ivec3 pressure_address(ivec3 p) {
#ifdef PACK_PRESSURE_COLORS
    int parity = (p.x+p.y+p.z)&1;
    p.x = (p.x>>1) + parity*((F.sim_sz.x+1)>>1);
#endif
    return p;
}
)GLSL";

// Build the right-hand side once. The first red iteration sees zero pressure
// in all black cells and can be evaluated in the same dispatch.
String make_divergence_glsl() {
    return String("#version 450\n"
                  "layout(local_size_x=8,local_size_y=4,local_size_z=2) in;\n"
                  "layout(set=0,binding=0,rgba16f) uniform readonly image3D vel_in;\n"
                  "layout(set=0,binding=1,r16f) uniform writeonly image3D press_out;\n"
                  "#ifdef PACK_DIVERGENCE\nlayout(set=0,binding=2,r32ui) uniform writeonly uimage3D rhs_out;\n"
                  "#else\nlayout(set=0,binding=2,rg16f) uniform writeonly image3D rhs_out;\n#endif\n") +
           kUBOHeader + kPressureWeight + kPressureAddress +
           R"GLSL(
void main() {
    ivec3 sz = F.sim_sz.xyz;
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz))) return;
    vec4 center = imageLoad(vel_in,p);
    float dx = max(F.dt_dx_dxs_t.y,1e-4);
    float dt = max(F.dt_dx_dxs_t.x,1e-5);
    float sum = 0.0, wall_flux = 0.0, divisor = 0.0;
    if (center.w < 0.5) {
        divisor = 6.0;
        for (int axis=0; axis<3; ++axis) {
            ivec3 dir = ivec3(0);
            dir[axis] = 1;
            vec4 high = imageLoad(vel_in,p+dir);
            vec4 low = imageLoad(vel_in,p-dir);
            sum += high[axis]-low[axis];
            if (high.w == 1.0) { divisor -= 1.0; wall_flux += center[axis]-high[axis]; }
            if (low.w == 1.0) { divisor -= 1.0; wall_flux -= center[axis]-low[axis]; }
        }
    }
    // Niagara publishes divergence in its half-float temporary grid, then
    // applies solid-face flux while solving pressure in full precision.
    float effective_div;
    if (abs(F.source_wind.w) > 0.5)
        effective_div = grid_half_store(0.5 * sum / dx) - wall_flux / dx;
    else
        effective_div = unpackHalf2x16(packHalf2x16(vec2((0.5 * sum - wall_flux) / dx, 0.0))).x;
    ivec3 dest = pressure_address(p);
#ifdef PACK_DIVERGENCE
    // The original divergence is FP16. Encode its neighbor count in the
    // unused high bits. A non-representable wall correction keeps all 32 bits.
    uint half_div = packHalf2x16(vec2(effective_div,0.0)) & 0xffffu;
    uint rhs = wall_flux == 0.0 || unpackHalf2x16(half_div).x == effective_div ?
               0x7fc00000u | (uint(divisor)<<16) | half_div : floatBitsToUint(effective_div);
    imageStore(rhs_out,dest,uvec4(rhs));
#else
    imageStore(rhs_out,dest,vec4(effective_div,divisor,0.0,0.0));
#endif
    float pressure = 0.0;
    if (((p.x+p.y+p.z)&1)==0 && divisor > 0.0)
        pressure = pressure_weight() * (-dx*dx*effective_div/dt) / divisor;
    imageStore(press_out,dest,vec4(pressure));
}
)GLSL";
}

// 5. In-Place Red-Black SOR Pressure Iteration (half-width X dispatch: 0% warp divergence, 2x fewer threads!)
String make_pressure_glsl(int parity) {
    return String("#version 450\n"
                  "layout(local_size_x=8,local_size_y=4,local_size_z=2) in;\n"
                  "#ifdef PACK_DIVERGENCE\nlayout(set=0,binding=0,r32ui) uniform readonly uimage3D rhs_in;\n"
                  "layout(set=0,binding=2,rgba16f) uniform readonly image3D vel_in;\n"
                  "#else\nlayout(set=0,binding=0,rg16f) uniform readonly image3D rhs_in;\n#endif\n"
                  "layout(set=0,binding=1,r16f) uniform image3D press_io;\n") +
           kUBOHeader + kPressureWeight + kPressureAddress +
           R"GLSL(
void main() {
    ivec3 sz = F.sim_sz.xyz;
    int y = int(gl_GlobalInvocationID.y);
    int z = int(gl_GlobalInvocationID.z);
    int x = int(gl_GlobalInvocationID.x) * 2 + ((y + z + )GLSL" +
           String::num_int64(parity) +
           R"GLSL() & 1);
    ivec3 pos = ivec3(x, y, z);
    if (any(greaterThanEqual(pos, sz))) return;
    ivec3 dest = pressure_address(pos);
#ifdef PACK_DIVERGENCE
    uint data = imageLoad(rhs_in,dest).x;
    vec2 rhs;
    if ((data & 0xfff80000u) == 0x7fc00000u) {
        rhs = vec2(unpackHalf2x16(data).x,float((data>>16)&7u));
    } else {
        rhs = vec2(uintBitsToFloat(data),6.0);
        for (int axis=0; axis<3; ++axis) {
            ivec3 dir = ivec3(0);
            dir[axis] = 1;
            rhs.y -= float(imageLoad(vel_in,pos+dir).w == 1.0) + float(imageLoad(vel_in,pos-dir).w == 1.0);
        }
    }
#else
    vec2 rhs = imageLoad(rhs_in,dest).xy;
#endif
    if (rhs.y == 0.0) return;
    float old = imageLoad(press_io,dest).x;
    float neighbors = imageLoad(press_io,pressure_address(pos+ivec3(1,0,0))).x + imageLoad(press_io,pressure_address(pos-ivec3(1,0,0))).x
                    + imageLoad(press_io,pressure_address(pos+ivec3(0,1,0))).x + imageLoad(press_io,pressure_address(pos-ivec3(0,1,0))).x
                    + imageLoad(press_io,pressure_address(pos+ivec3(0,0,1))).x + imageLoad(press_io,pressure_address(pos-ivec3(0,0,1))).x;
    float dx = max(F.dt_dx_dxs_t.y, 1e-4);
    float dt = max(F.dt_dx_dxs_t.x, 1e-5);
    float next_p = (neighbors - dx*dx*rhs.x/dt) / rhs.y;
    float w = pressure_weight();
    imageStore(press_io,dest,vec4((1.0-w)*old+w*next_p));
}
)GLSL";
}

// 6. Project Pressure + Velocity Dissipation (Neumann solid wall BC + no-penetration on closed boundaries)
String make_project_glsl() {
    return String("#version 450\n"
                  "layout(local_size_x=8,local_size_y=4,local_size_z=2) in;\n"
                  "layout(set=0,binding=0,rgba16f) uniform readonly image3D vel_in;\n"
                  "layout(set=0,binding=1,r16f) uniform readonly image3D press_in;\n"
                  "layout(set=0,binding=2,rgba16f) uniform writeonly image3D vel_out;\n") +
           kUBOHeader + kPressureAddress + dissipate_kernel +
           R"GLSL(
float rdp_neighbor(ivec3 q, ivec3 sz, float center_p) {
    if (any(lessThan(q, ivec3(0))) || any(greaterThanEqual(q, sz))) return 0.0;
    int ctype = int(roundEven(imageLoad(vel_in, q).w));
    if (ctype == 1) return center_p; // Neumann solid wall: dp/dn = 0!
    if (ctype == 2) return 0.0;      // Dirichlet open boundary: p = 0
    return imageLoad(press_in, q).x;
}
void main() {
    ivec3 sz = F.sim_sz.xyz;
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz))) return;
    vec4 v = imageLoad(vel_in, p);
    if (abs(F.source_wind.w) > 0.5 && v.w != 1.0) {
        float scale = 0.5 * F.dt_dx_dxs_t.x / F.dt_dx_dxs_t.y;
        ivec3 width = ivec3(domain_border_width());
        bool near_wall = any(lessThanEqual(p,width)) || any(greaterThanEqual(p,sz-width-1));
        if (F.collider_meta.x > 0) near_wall = near_wall || near_colliders(((vec3(p)+0.5)/vec3(sz)-0.5)*F.extents_t1.xyz,F.dt_dx_dxs_t.y);
        for (int axis=0; axis<3; ++axis) {
            ivec3 lo=p, hi=p;
            lo[axis] = max(0,lo[axis]-1);
            hi[axis] = min(sz[axis]-1,hi[axis]+1);
            v[axis] -= scale * (imageLoad(press_in,pressure_address(hi)).x-imageLoad(press_in,pressure_address(lo)).x);
            if (near_wall) {
                vec4 a=imageLoad(vel_in,lo), b=imageLoad(vel_in,hi);
                if (b.w==1.0) v[axis]=b[axis];
                if (a.w==1.0 && (axis==2 || b.w!=1.0)) v[axis]=a[axis];
            }
        }
    } else if (int(roundEven(v.w)) == 0) {
        float cp = imageLoad(press_in, p).x;
        float inv2dx = 0.5 / max(F.dt_dx_dxs_t.y, 1e-4);
        vec3 grad_p = vec3(rdp_neighbor(p + ivec3(1,0,0), sz, cp) - rdp_neighbor(p - ivec3(1,0,0), sz, cp),
                           rdp_neighbor(p + ivec3(0,1,0), sz, cp) - rdp_neighbor(p - ivec3(0,1,0), sz, cp),
                           rdp_neighbor(p + ivec3(0,0,1), sz, cp) - rdp_neighbor(p - ivec3(0,0,1), sz, cp)) * inv2dx;
        v.xyz -= F.dt_dx_dxs_t.x * grad_p;
        int oflags = int(F.tdiss_rel_open_sv.z);
        if (p.x == 1 && (oflags & 1) == 0) v.x = max(v.x, 0.0);
        if (p.x == sz.x - 2 && (oflags & 2) == 0) v.x = min(v.x, 0.0);
        if (p.y == 1 && (oflags & 4) == 0) v.y = max(v.y, 0.0);
        if (p.y == sz.y - 2 && (oflags & 8) == 0) v.y = min(v.y, 0.0);
        if (p.z == 1 && (oflags & 16) == 0) v.z = max(v.z, 0.0);
        if (p.z == sz.z - 2 && (oflags & 32) == 0) v.z = min(v.z, 0.0);
    } else if (F.source_wind.w < 0.5 && int(roundEven(v.w)) == 1) {
        v.xyz = vec3(0.0);
    }
    v.xyz = nb_dissipate_vec3(v.xyz, F.buoy_diss.z, F.dt_dx_dxs_t.x);
    imageStore(vel_out, p, v);
}
)GLSL";
}

// 7. Bake Dual Directional Lights (Half-Res, Hardware Trilinear, Early Air & Transmittance Exit)
String make_lighting_glsl() {
    return String("#version 450\n"
                  "layout(local_size_x=8,local_size_y=4,local_size_z=2) in;\n"
                  "layout(set=0,binding=0) uniform sampler3D scalar_samp;\n"
                  "layout(set=0,binding=1,rgba16f) uniform writeonly image3D light_out;\n") +
           kUBOHeader +
           R"GLSL(
float march_light(vec3 uvw, vec3 light_dir, float intensity, float shadow_dens) {
    if (intensity <= 1e-5) return 0.0;
    vec3 dir = normalize(-light_dir);
    // Transform light direction into local grid space
    vec3 ldir = vec3(
        dot(dir, vec3(F.w2l0.x, F.w2l1.x, F.w2l2.x)),
        dot(dir, vec3(F.w2l0.y, F.w2l1.y, F.w2l2.y)),
        dot(dir, vec3(F.w2l0.z, F.w2l1.z, F.w2l2.z))
    );
    vec3 ext = max(F.extents_t1.xyz, vec3(1e-3));
    float qual = clamp(F.lgt1_sh_off_rng_q.w, 0.1, 2.0);
    float dxs = max(F.dt_dx_dxs_t.z, 1e-4);
    float step_cm = dxs / qual;
    // Exact UVW step per world step_cm along unit local light direction
    vec3 step_uvw = (ldir / max(length(ldir), 1e-6)) * (step_cm / ext);
    int max_steps = clamp(int(F.lgt2_sh_ms_pc_sdt.y), 8, 96);

    float dens_off = F.lgt1_sh_off_rng_q.y;
    float dens_rng = max(F.lgt1_sh_off_rng_q.z, 1e-5);
    float trans = 1.0;
    vec3 pos = uvw;
    for (int s = 0; s < max_steps; ++s) {
        if (any(lessThan(pos, vec3(0.0))) || any(greaterThan(pos, vec3(1.0)))) break;
        float d = textureLod(scalar_samp, pos, 0.0).x;
        float rd = clamp((d - dens_off) / dens_rng, 0.0, 1.0);
        if (rd > 1e-5) {
            trans *= exp(-rd * shadow_dens * step_cm);
            if (trans < 0.003) { trans = 0.0; break; }
        }
        pos += step_uvw;
    }
    return trans * intensity;
}
float march_point_light(vec3 uvw, vec3 pt_local_cm, float intensity, float radius_cm, float shadow_dens) {
    if (intensity <= 1e-5) return 0.0;
    vec3 ext = max(F.extents_t1.xyz, vec3(1e-3));
    vec3 voxel_cm = (uvw - 0.5) * ext;
    vec3 to_light_cm = pt_local_cm - voxel_cm;
    float dist_cm = length(to_light_cm);
    float r_cm = max(radius_cm, 1.0);
    float atten = intensity / (1.0 + (dist_cm * dist_cm) / (r_cm * r_cm));
    if (atten < 0.002 || dist_cm < 1e-3) return atten;

    int steps = 20;
    vec3 pt_uvw = (pt_local_cm / ext) + 0.5;
    vec3 step_uvw = (pt_uvw - uvw) / float(steps);
    float step_cm = dist_cm / float(steps);
    float dens_off = F.lgt1_sh_off_rng_q.y;
    float dens_rng = max(F.lgt1_sh_off_rng_q.z, 1e-5);
    float trans = 1.0;
    vec3 pos = uvw + step_uvw * 0.5;
    for (int s = 0; s < steps; ++s) {
        if (any(lessThan(pos, vec3(0.0))) || any(greaterThan(pos, vec3(1.0)))) break;
        float d = textureLod(scalar_samp, pos, 0.0).x;
        float rd = clamp((d - dens_off) / dens_rng, 0.0, 1.0);
        if (rd > 1e-5) {
            trans *= exp(-rd * shadow_dens * step_cm);
            if (trans < 0.004) { trans = 0.0; break; }
        }
        pos += step_uvw;
    }
    return trans * atten;
}
void main() {
    ivec3 sz = F.light_sz.xyz;
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz))) return;
    if (F.turb2_bias_lgt.w < 0.5) {
        imageStore(light_out, p, vec4(0.0, 0.0, 0.0, 0.0));
        return;
    }
    vec3 uvw = (vec3(p) + 0.5) / vec3(sz);
    // Early-skip empty & sub-threshold air cells (prevents steady-state advection trace from marching 1M+ empty cells!)
    float air_skip = max(2e-4, F.lgt1_sh_off_rng_q.y * 0.45);
    if (textureLod(scalar_samp, uvw, 0.0).x <= air_skip) {
        float lp_air = 0.0;
        if (F.pt_lgt_pos.w > 1e-5) {
            vec3 ext = max(F.extents_t1.xyz, vec3(1e-3));
            vec3 to_l = F.pt_lgt_pos.xyz - (uvw - 0.5) * ext;
            float r_c = max(F.pt_lgt_cfg.x, 1.0);
            lp_air = F.pt_lgt_pos.w / (1.0 + dot(to_l, to_l) / (r_c * r_c));
        }
        imageStore(light_out, p, vec4(F.lgt1_dir_int.w, F.lgt2_dir_int.w, lp_air, 0.0));
        return;
    }
    float l0 = march_light(uvw, F.lgt1_dir_int.xyz, F.lgt1_dir_int.w, F.lgt1_sh_off_rng_q.x);
    float l1 = march_light(uvw, F.lgt2_dir_int.xyz, F.lgt2_dir_int.w, F.lgt2_sh_ms_pc_sdt.x);
    float lp = march_point_light(uvw, F.pt_lgt_pos.xyz, F.pt_lgt_pos.w, F.pt_lgt_cfg.x, F.pt_lgt_cfg.y);
    imageStore(light_out, p, vec4(l0, l1, lp, 0.0));
}
)GLSL";
}

// Scene-lit InscatteringVolume compute pass for density_only raymarching (Half-Res, brick-skipped).
String make_density_lighting_glsl() {
    return String("#version 450\n"
                  "layout(local_size_x=8,local_size_y=4,local_size_z=2) in;\n"
                  "layout(set=0,binding=0) uniform sampler3D scalar_samp;\n"
                  "layout(set=0,binding=1) uniform sampler3D occ_samp;\n"
                  "layout(set=0,binding=2) uniform sampler2D spot_proj_samp;\n"
                  "layout(set=0,binding=3,rgba16f) uniform writeonly image3D light_out;\n") +
           kUBOHeader +
           R"GLSL(
float eval_density_ext(vec3 p_local_m, vec3 box_size_m) {
    vec3 unit = p_local_m / box_size_m;
    if (F.cache_size.w > 0.0)
        unit = mat3(F.cache_x.xyz, F.cache_y.xyz, F.cache_z.xyz) * unit + F.cache_offset.xyz;
    vec3 uvw = vec3(-unit.z, unit.x, unit.y) + 0.5;
    if (any(lessThan(uvw, vec3(0.0))) || any(greaterThan(uvw, vec3(1.0)))) return 0.0;
    float raw = textureLod(scalar_samp, uvw, 0.0).r;
    float r0 = F.lgt1_sh_off_rng_q.y;
    float r1 = max(F.lgt1_sh_off_rng_q.z, 1e-5);
    float sigma = F.scene_ambient.w * clamp((raw - r0) / r1, 0.0, 1.0);
    if (F.scene_light_meta.z == 1 && sigma > 2e-5)
        sigma += F.lgt1_sh_off_rng_q.x;
    return max(sigma, 0.0);
}
float march_scene_shadow(vec3 p_local_m, vec3 ray_dir, vec3 occ_low, vec3 occ_high, vec3 box_size_m, vec3 cell_m, float shadow_qual) {
    vec3 inv_d = mix(vec3(-1.0), vec3(1.0), greaterThanEqual(ray_dir, vec3(0.0))) / max(abs(ray_dir), vec3(1e-6));
    vec3 exit_d = max((occ_low - p_local_m) * inv_d, (occ_high - p_local_m) * inv_d);
    float len_m = min(exit_d.x, min(exit_d.y, exit_d.z));
    if (len_m <= 1e-5) return 1.0;
    float min_cell = min(cell_m.x, min(cell_m.y, cell_m.z));
    float shadow_sf = 1.0 / max(shadow_qual, 0.05);
    float step_m = max(min_cell * max(shadow_sf, 0.25), len_m / 96.0);
    float offset = 0.0;
    if (F.scene_light_meta.z == 1) {
        vec3 rate = abs(ray_dir) / cell_m;
        float voxel = 1.0 / max(max(rate.x,rate.y),max(rate.z,1e-6));
        step_m = max(0.5 * voxel * shadow_sf, 0.0001);
        float diagonal = length(box_size_m);
        if (int(diagonal / step_m) > F.light_sz.w)
            step_m = diagonal / float(F.light_sz.w);
        vec3 cache_cell = box_size_m / vec3(max(F.light_sz.yzx, ivec3(1)));
        offset = length(cache_cell) * float(F.scene_light_meta.w) / 65536.0;
    }
    float optical_depth = 0.0;
    bool incident = F.scene_light_meta.z == 1;
    int budget = incident ? F.light_sz.w : 512;
    for (int s = 0; s < budget; ++s) {
        float t = offset + float(s) * step_m;
        if (t >= len_m || optical_depth > (incident ? 16.118095 : 4.60517)) break;
        // UE's shadow path integrates full steps, including the final sample.
        float ds = incident ? step_m : min(step_m, len_m - t);
        optical_depth += eval_density_ext(p_local_m + ray_dir * (t + ds * 0.5), box_size_m) * ds * 100.0;
    }
    return exp(-optical_depth);
}
void main() {
    ivec3 sz = F.light_sz.xyz;
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz))) return;
    ivec3 dims = max(F.scalar_sz.xyz, ivec3(1));
    ivec3 bricks = (dims + 7) / 8;
    ivec3 brick = clamp(ivec3(((vec3(p) + 0.5) / vec3(sz)) * vec3(dims) / 8.0), ivec3(0), bricks - 1);
    // The occupancy texture is indexed in field space. Lighting may be
    // evaluated over larger scene bounds, with a different origin.
    if (F.scene_light_meta.z != 1 && texelFetch(occ_samp, brick, 0).r == 0.0) {
        imageStore(light_out, p, vec4(0.0));
        return;
    }
    vec3 uvw = (vec3(p) + 0.5) / vec3(sz);
    vec3 box_size_m = max(vec3(F.extents_t1.y, F.extents_t1.z, F.extents_t1.x) * 0.01, vec3(1e-4));
    if (F.cache_size.w > 0.0)
        box_size_m = F.cache_size.xyz;
    vec3 p_local_m = vec3(uvw.y - 0.5, uvw.z - 0.5, 0.5 - uvw.x) * box_size_m;
    // RenderLightingCacheWithLiveShadingCS clears empty voxels before the
    // trilinear cache lookup in the primary raymarch.
    if (F.scene_light_meta.z == 1 && eval_density_ext(p_local_m, box_size_m) < 1e-7) {
        imageStore(light_out, p, vec4(0.0));
        return;
    }
    vec3 cell_m = box_size_m / vec3(dims.yzx);
    vec3 low = texelFetch(occ_samp, ivec3(bricks.x, 0, 0), 0).xyz * 8.0 / vec3(dims);
    vec3 high = min(vec3(1.0), texelFetch(occ_samp, ivec3(bricks.x + 1, 0, 0), 0).xyz * 8.0 / vec3(dims));
    vec3 occ_low = (vec3(low.y, low.z, 1.0 - high.x) - 0.5) * box_size_m;
    vec3 occ_high = (vec3(high.y, high.z, 1.0 - low.x) - 0.5) * box_size_m;
    if (F.scene_light_meta.z == 1) {
        occ_low = -0.5 * box_size_m;
        occ_high = 0.5 * box_size_m;
    }

    vec3 inscatter = F.scene_ambient.rgb;
    int count = clamp(F.scene_light_meta.x, 0, 4);
    for (int i = 0; i < count; ++i) {
        int ltype = int(F.scene_light_pos[i].w + 0.5);
        vec3 lcol = F.scene_light_col[i].rgb;
        float cast_sh = F.scene_light_col[i].w;
        if (ltype == 0) {
            vec3 to_light = normalize(-F.scene_light_dir[i].xyz);
            float sh = (cast_sh > 0.5) ? march_scene_shadow(p_local_m, to_light, occ_low, occ_high, box_size_m, cell_m, F.lgt1_sh_off_rng_q.w) : 1.0;
            inscatter += lcol * sh;
        } else {
            vec3 lpos = F.scene_light_pos[i].xyz - F.cache_center.xyz;
            vec3 to_voxel = p_local_m - lpos;
            float dist = length(to_voxel);
            float range_m = max(F.scene_light_dir[i].w, 1e-4);
            if (dist >= range_m) continue;
            float nd = clamp(dist / range_m, 0.0, 1.0);
            nd *= nd;
            nd *= nd;
            float win = max(1.0 - nd, 0.0);
            win *= win;
            float atten = win * pow(max(dist, 0.0001), -F.scene_light_spot[i].y);
            vec3 rad_tint = vec3(1.0);
            if (ltype == 1) {
                vec3 lfwd = normalize(F.scene_light_dir[i].xyz);
                vec3 dir_from_light = to_voxel / max(dist, 1e-5);
                float scos = dot(dir_from_light, lfwd);
                float cos_outer = F.scene_light_spot[i].x;
                if (scos <= cos_outer) continue;
                float half_tan = F.scene_light_spot[i].w;
                if (i == F.scene_light_meta.y && half_tan > 0.0) {
                    float z_proj = dot(to_voxel, lfwd);
                    if (z_proj <= 1e-4) continue;
                    vec2 puv = vec2(dot(to_voxel, F.spot_proj_right.xyz), -dot(to_voxel, F.spot_proj_up.xyz)) / (z_proj * half_tan) * 0.5 + 0.5;
                    if (any(lessThan(puv, vec2(0.0))) || any(greaterThan(puv, vec2(1.0)))) continue;
                    rad_tint = textureLod(spot_proj_samp, puv, 0.0).rgb;
                } else {
                    float ang = clamp((scos - cos_outer) / max(1.0 - cos_outer, 1e-5), 0.0, 1.0);
                    atten *= pow(ang, max(F.scene_light_spot[i].z, 0.001));
                }
            }
            float sh = 1.0;
            if (cast_sh > 0.5 && dist > 1e-4) {
                vec3 to_light = -to_voxel / dist;
                sh = march_scene_shadow(p_local_m, to_light, occ_low, occ_high, box_size_m, cell_m, F.lgt1_sh_off_rng_q.w);
            }
            inscatter += lcol * rad_tint * (atten * sh);
        }
    }
    imageStore(light_out, p, vec4(inscatter, 1.0));
}
)GLSL";
}

// Each coarse cell includes the one-voxel rim needed for trilinear density.
// A trilinear lookup halfway between eight nonnegative voxels tests all eight.
String make_occupancy_glsl() {
    return R"GLSL(#version 450
layout(local_size_x=64) in;
layout(set=0,binding=0) uniform sampler3D density;
layout(set=0,binding=1,rgba16f) uniform writeonly image3D occupied;
shared uint nonempty;
void main() {
    int lane = int(gl_LocalInvocationIndex);
    if (lane == 0) nonempty = 0u;
    barrier();
    ivec3 brick = ivec3(gl_WorkGroupID);
    vec3 inv_size = 1.0 / vec3(textureSize(density,0));
    for (int i=lane; i<125; i+=64) {
        ivec3 pair = ivec3(i%5, (i/5)%5, i/25);
        if (textureLod(density,vec3(brick*8+pair*2)*inv_size,0.0).r > 0.0) {
            atomicOr(nonempty,1u);
            break;
        }
    }
    barrier();
    if (lane == 0) imageStore(occupied,brick,vec4(float(nonempty)));
}
)GLSL";
}

// The final two texels hold the half-open brick bounds used by the proxy mesh.
String make_occupancy_bounds_glsl() {
    return R"GLSL(#version 450
layout(local_size_x=128) in;
layout(set=0,binding=0,rgba16f) uniform image3D occupied;
shared int lower[3];
shared int upper[3];
void main() {
    ivec3 dims = imageSize(occupied) - ivec3(2,0,0);
    int lane = int(gl_LocalInvocationIndex);
    if (lane < 3) { lower[lane] = dims[lane]; upper[lane] = 0; }
    barrier();
    ivec3 lo = dims, hi = ivec3(0);
    for (int i=lane; i<dims.x*dims.y*dims.z; i+=128) {
        ivec3 p = ivec3(i%dims.x, (i/dims.x)%dims.y, i/(dims.x*dims.y));
        if (imageLoad(occupied,p).r > 0.0) {
            lo = min(lo,p);
            hi = max(hi,p+1);
        }
    }
    for (int axis=0; axis<3; ++axis) {
        atomicMin(lower[axis],lo[axis]);
        atomicMax(upper[axis],hi[axis]);
    }
    barrier();
    if (lane == 0) {
        imageStore(occupied,ivec3(dims.x,0,0),vec4(lower[0],lower[1],lower[2],0));
        imageStore(occupied,ivec3(dims.x+1,0,0),vec4(upper[0],upper[1],upper[2],0));
    }
}
)GLSL";
}

// 8. Fused Advect Scalars + Raster Scalar Sourcing + Dissipation + Lighting Resample + SimRT RGBA16F Publish
String make_advect_publish_glsl(bool scalar_only = false, int height = 4, bool has_color = false, bool paired_color = false, bool rgb10a2 = false) {
    return advection_header(height) +
                  "layout(set=0,binding=0) uniform sampler3D vel_samp;\n"
                  "layout(set=0,binding=1) uniform sampler3D scalar_samp;\n"
                  "layout(set=0,binding=2) uniform sampler3D light_samp;\n"
                  "layout(set=0,binding=3,rgba16f) uniform writeonly image3D scalar_out;\n"
                  "layout(set=0,binding=4,rgba16f) uniform writeonly image3D sim_rt_out;\n"
                  "layout(set=0,binding=5,std430) buffer Raster { int v[]; } raster;\n" +
           (rgb10a2 ? String("#define COLOR_RT_RGB10A2\n") : String()) +
           (paired_color ? String("#define PAIRED_COLOR\nlayout(set=0,binding=9,rgba16f) uniform writeonly image3D color_rt;\n") : String()) +
           (has_color ? String("#define HAS_COLOR\nlayout(set=0,binding=7) uniform sampler3D color_samp;\nlayout(set=0,binding=8,rgba16f) uniform writeonly image3D color_out;\n") : String()) +
           kUBOHeader + (scalar_only ? "#define DENSITY_STENCIL\n" : "") + kCubicAdvection + dissipate_kernel +
           R"GLSL(
void main() {
    ivec3 sz = F.scalar_sz.xyz;
    if (F.source_modes.z != 0) cache_stencil(scalar_samp, sz);
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz))) return;
    vec3 uvw = (vec3(p) + 0.5) / vec3(sz);
    // Zero out ONLY open boundary border cells; closed faces (e.g. OpenBoundaryBottom=0) retain & advect floor smoke!
    int oflags = int(F.tdiss_rel_open_sv.z);
    bool open_border = ((p.x == 0 && (oflags & 1) != 0) ||
                        (p.x == sz.x - 1 && (oflags & 2) != 0) ||
                        (p.y == 0 && (oflags & 4) != 0) ||
                        (p.y == sz.y - 1 && (oflags & 8) != 0) ||
                        (p.z == 0 && (oflags & 16) != 0) ||
                        (p.z == sz.z - 1 && (oflags & 32) != 0));
    float density = 0.0;
    float temp = 0.0;
    vec3 col_rgb = vec3(1.0);
    vec4 advected_color = vec4(0.0);
    if (!open_border || abs(F.source_wind.w) > 0.5) {
        // Sample velocity slightly off closed solid wall texels so floor mist advects horizontally along the ground
        vec3 vel_uvw = uvw;
        if (p.z <= 1 && (oflags & 16) == 0) vel_uvw.z = max(vel_uvw.z, 2.5 / float(F.sim_sz.z));
        if (p.z >= sz.z - 2 && (oflags & 32) == 0) vel_uvw.z = min(vel_uvw.z, 1.0 - 2.5 / float(F.sim_sz.z));
        vec3 vel = textureLod(vel_samp, abs(F.source_wind.w) > 0.5 ? uvw : vel_uvw, 0.0).xyz;
        float dt = F.dt_dx_dxs_t.x;
        float dxs = max(F.dt_dx_dxs_t.z, 1e-4);
        vec3 prev;
        if (abs(F.source_wind.w) > 0.5) {
            // Niagara backtraces in cell coordinates before converting to normalized UV.
            prev = (vec3(p) - (dt / dxs) * vel + 0.5) * (1.0 / vec3(sz)) - F.sphere_src_temp_shift.yzw;
        } else {
            vec3 step_cells = clamp((dt / dxs) * vel, vec3(-16.0), vec3(16.0));
            vec3 sample_p = vec3(p);
            if (p.z == 0 && (oflags & 16) == 0) sample_p.z = 1.0;
            prev = (sample_p - step_cells + 0.5) / vec3(sz) - F.sphere_src_temp_shift.yzw;
            if ((oflags & 16) == 0) prev.z = max(prev.z, 1.0 / float(sz.z));
            if ((oflags & 32) == 0) prev.z = min(prev.z, 1.0 - 1.0 / float(sz.z));
        }
        bool moved_out = any(lessThan(prev, vec3(0.0))) || any(greaterThan(prev, vec3(1.0)));
        vec2 sc = moved_out ? vec2(0.0) : advect_sample(scalar_samp, prev, sz, F.source_modes.z != 0).xy;
#ifdef HAS_COLOR
        advected_color = moved_out ? vec4(0) : textureLod(color_samp, prev, 0.0);
        col_rgb = moved_out ? vec3(1.0) : advected_color.rgb;
#endif

        // Optional clamped 2nd-order MacCormack (BFECC) advection for razor-sharp UE5 smoke sheets (skip empty air!)
        float mc_str = F.pt_lgt_cfg.z;
        if (!moved_out && mc_str > 1e-4 && p.z > 0 && max(sc.x, sc.y) > 4e-4) {
            vec3 vel_prev = textureLod(vel_samp, prev, 0.0).xyz;
            vec3 back_cells = clamp((dt / dxs) * vel_prev, vec3(-16.0), vec3(16.0));
            vec3 fwd_uvw = prev + back_cells / vec3(sz);
            vec2 cur_sc = texelFetch(scalar_samp, p, 0).xy;
            vec2 fwd_sc = textureLod(scalar_samp, fwd_uvw, 0.0).xy;
            vec2 mc_sc = sc + 0.5 * (cur_sc - fwd_sc) * mc_str;
            ivec3 base_c = clamp(ivec3(floor(prev * vec3(sz) - 0.5)), ivec3(0), sz - ivec3(2));
            vec2 mn = vec2(1e20), mx = vec2(-1e20);
            for (int dz = 0; dz <= 1; ++dz) {
                for (int dy = 0; dy <= 1; ++dy) {
                    for (int dx = 0; dx <= 1; ++dx) {
                        vec2 s8 = texelFetch(scalar_samp, base_c + ivec3(dx, dy, dz), 0).xy;
                        mn = min(mn, s8);
                        mx = max(mx, s8);
                    }
                }
            }
            sc = clamp(mc_sc, mn, mx);
        }

        if (abs(F.source_wind.w) < 0.5 && F.lgt2_sh_ms_pc_sdt.z > 0.5) {
#ifdef HAS_COLOR
            int rbase = (p.x + sz.x * (p.y + sz.y * p.z)) * 9;
#else
            int rbase = (p.x + sz.x * (p.y + sz.y * p.z)) * 6;
#endif
            int rd = raster.v[rbase + 0];
            int rt = raster.v[rbase + 1];
            if (rd != 0 || rt != 0) {
                float splat_d = float(rd) / 256.0;
#ifdef HAS_COLOR
                if (splat_d > 1e-6) {
                    vec3 splat_rgb = vec3(float(raster.v[rbase + 6]), float(raster.v[rbase + 7]), float(raster.v[rbase + 8])) / (256.0 * max(splat_d, 1e-5));
                    float blend_w = clamp(splat_d / max(sc.x + splat_d, 1e-5), 0.0, 1.0);
                    col_rgb = mix(col_rgb, clamp(splat_rgb, vec3(0.0), vec3(4.0)), blend_w);
                }
#endif
                sc.x += splat_d;
                sc.y += float(rt) / 256.0;
            }
        }
        if (F.sphere_src_pos_rad.w > 0.0) {
            vec3 lcm = (uvw - 0.5) * F.extents_t1.xyz;
            float sdist = length(lcm - F.sphere_src_pos_rad.xyz);
            if (sdist < F.sphere_src_pos_rad.w) {
                float sfall = pow(max(0.0, 1.0 - sdist / F.sphere_src_pos_rad.w), 1.35);
                float nmod = 0.65 + 0.35 * sin(lcm.x * 0.07 + F.dt_dx_dxs_t.w * 3.1) * cos(lcm.y * 0.07 - F.dt_dx_dxs_t.w * 2.3);
                sc.x += F.sphere_src_vel_dens.w * sfall * nmod * dt;
                sc.y += F.sphere_src_temp_shift.x * sfall * nmod * dt;
            }
        }
        density = nb_dissipate_float(max(0.0, sc.x), F.buoy_diss.w, dt, F.source_unit_scale.w);
        temp = nb_dissipate_float(max(0.0, sc.y), F.tdiss_rel_open_sv.x, dt, F.source_unit_offset.w);
        if (abs(F.source_wind.w) < 0.5 && density < 2.5e-4) density = 0.0;
        if (F.source_wind.w > -0.5 && temp < 2.5e-4) temp = 0.0;
    }
    if (abs(F.source_wind.w) < 0.5 && F.lgt2_sh_ms_pc_sdt.z > 0.5) {
#ifdef HAS_COLOR
        int rbase = (p.x + sz.x * (p.y + sz.y * p.z)) * 9;
        raster.v[rbase + 6] = 0; raster.v[rbase + 7] = 0; raster.v[rbase + 8] = 0;
#else
        int rbase = (p.x + sz.x * (p.y + sz.y * p.z)) * 6;
#endif
        if (raster.v[rbase + 5] != 0 || raster.v[rbase + 0] != 0 || raster.v[rbase + 1] != 0 ||
            raster.v[rbase + 2] != 0 || raster.v[rbase + 3] != 0 || raster.v[rbase + 4] != 0) {
            raster.v[rbase + 0] = 0;
            raster.v[rbase + 1] = 0;
            raster.v[rbase + 2] = 0;
            raster.v[rbase + 3] = 0;
            raster.v[rbase + 4] = 0;
            raster.v[rbase + 5] = 0;
        }
    }
    imageStore(scalar_out, p, vec4(density, temp, 0.0, 0.0));
#ifdef HAS_COLOR
#ifdef PAIRED_COLOR
    imageStore(color_out, p, advected_color);
    vec3 rgb = advected_color.a < 1e-5 ? advected_color.rgb : advected_color.rgb / advected_color.a;
    // PostSimScalars gates the published ColorRT by density. Preserve RGBA in the advected grid.
    vec4 published = density > F.pt_lgt_cfg.w ? vec4(rgb, advected_color.a) : vec4(0.0);
#ifdef COLOR_RT_RGB10A2
    // Match the normalized target at publication only, before trilinear sampling.
    const vec4 levels = vec4(1023.0, 1023.0, 1023.0, 3.0);
    published = roundEven(clamp(published, 0.0, 1.0) * levels) / levels;
#endif
    imageStore(color_rt, p, published);
#else
    imageStore(color_out, p, vec4(col_rgb, 1.0));
#endif
#endif
    if (F.source_wind.w > 0.5) {
        imageStore(sim_rt_out, p, vec4(density > F.pt_lgt_cfg.w ? density : 0.0));
        return;
    }
    if (F.source_wind.w < -0.5) {
        // Grid3D_SetRTValues for the paired scalar stage publishes RG00.
        // The legacy light channels are not part of this texture.
        vec2 pair = vec2(density, temp);
        imageStore(sim_rt_out, p, vec4(mix(vec2(0.0), pair, greaterThan(pair, vec2(F.pt_lgt_cfg.w))), 0.0, 0.0));
        return;
    }
    vec3 lgt = textureLod(light_samp, uvw, 0.0).xyz;
    float b_chan = F.pt_lgt_pos.w > 1e-5 ? lgt.z : temp;
    // Exact UE5 NE_Grid3D_Gas SimRT packing: R=Density, G=Light0, B=Temperature (or PointLight), A=Light1
    imageStore(sim_rt_out, p, vec4(density, lgt.x, b_chan, lgt.y));
}
)GLSL";
}

float dict_float(const Dictionary &d, const String &k, float def) {
    if (!d.has(k))
        return def;
    Variant v = d[k];
    if (v.get_type() == Variant::FLOAT || v.get_type() == Variant::INT)
        return float(double(v));
    if (v.get_type() == Variant::BOOL)
        return bool(v) ? 1.0f : 0.0f;
    return def;
}

Vector3 dict_vec3(const Dictionary &d, const String &k, const Vector3 &def) {
    if (!d.has(k))
        return def;
    Variant v = d[k];
    if (v.get_type() == Variant::VECTOR3)
        return v;
    if (v.get_type() == Variant::ARRAY) {
        Array a = v;
        if (a.size() >= 3)
            return Vector3(float(double(a[0])), float(double(a[1])), float(double(a[2])));
    }
    return def;
}

Vector2 dict_vec2(const Dictionary &d, const String &k, const Vector2 &def) {
    if (!d.has(k))
        return def;
    Variant v = d[k];
    if (v.get_type() == Variant::VECTOR2)
        return v;
    if (v.get_type() == Variant::ARRAY) {
        Array a = v;
        if (a.size() >= 2)
            return Vector2(float(double(a[0])), float(double(a[1])));
    }
    return def;
}

void dict_vec4(const Dictionary &d, const String &k, float out[4], const float def[4]) {
    for (int i = 0; i < 4; ++i) out[i] = def[i];
    if (!d.has(k))
        return;
    Variant v = d[k];
    if (v.get_type() == Variant::VECTOR4) {
        Vector4 vv = v;
        out[0] = vv.x; out[1] = vv.y; out[2] = vv.z; out[3] = vv.w;
    } else if (v.get_type() == Variant::COLOR) {
        Color c = v;
        out[0] = c.r; out[1] = c.g; out[2] = c.b; out[3] = c.a;
    } else if (v.get_type() == Variant::ARRAY) {
        Array a = v;
        for (int i = 0; i < std::min<int>(4, a.size()); ++i)
            out[i] = float(double(a[i]));
    }
}

} // namespace

bool is_gas3d_emitter(const Ref<Resource> &emitter) {
    if (emitter.is_null())
        return false;
    Array stages = emitter->get("stages");
    for (int i = 0; i < stages.size(); ++i) {
        Ref<Resource> st = stages[i];
        if (st.is_null())
            continue;
        Array ops = st->get("operations");
        for (int j = 0; j < ops.size(); ++j) {
            Ref<Resource> op = ops[j];
            if (op.is_null() || !bool(op->get("enabled")))
                continue;
            if (has_gas3d_marker(op->get("module_name")))
                return true;
        }
    }
    return false;
}

String compile_gas3d(const Ref<Resource> &emitter, Dictionary &result) {
    String rt_name = "Emitter.SimRT";
    String reader_emitter;
    bool emitter_splat = false;
    bool radius_falloff = false;
    String emitter_name = emitter->get("display_name");
    Vector3i initial_scalar(64, 64, 64);

    Ref<Resource> spawn = emitter->call("get_stage", "EmitterSpawn");
    if (spawn.is_valid()) {
        Array ops = spawn->get("operations");
        for (int i = 0; i < ops.size(); ++i) {
            Ref<Resource> op = ops[i];
            if (!bool(op->get("enabled")))
                continue;
            String kind = op->get("operation_kind");
            String ttype = op->get("target_type");
            String name = op->get("module_name");
            if (name == "/NiagaraFluids/Modules/Grid3D/Grid3D_Gas_InitializeEmitter") {
                const Variant format = op->call("get_input", "ColorRenderTargetFormat", Variant(), 0);
                if (format.get_type() == Variant::DICTIONARY)
                    result["color_rt_rgb10a2"] = String(Dictionary(format).get("name", "")) == "10BitRGB2BitA";
            }
            // Current Niagara Fluids exposes the DI on its initializer instead
            // of as a standalone ParticleRead assignment. NDC uses another DI.
            if (name == "/NiagaraFluids/Modules/Grid3D/Grid3D_Gas_InitializeParticleSource") {
                const Variant use_emitter = op->call("get_input", "UseEmitterSource", false, 0);
                const Variant use_channel = op->call("get_input", "UseDataChannelSource", false, 0);
                if (use_emitter != Variant(true) || use_channel != Variant(false))
                    continue;
                Variant value = op->call("get_input", "ParticleReader", Variant(), 0);
                if (value.get_type() == Variant::STRING)
                    value = JSON::parse_string(String(value));
                if (value.get_type() != Variant::DICTIONARY)
                    continue;
                Dictionary binding = Dictionary(value).get("EmitterBinding", Dictionary());
                if (String(binding.get("bindingMode", "")) != "Other")
                    continue;
                String target = binding.get("emitterName", "");
                if (target.is_empty() || target == emitter_name || target == "None")
                    continue;
                if (!reader_emitter.is_empty() && reader_emitter != target)
                    return "Conflicting Grid3D particle reader bindings.";
                reader_emitter = target;
                emitter_splat = true;
                radius_falloff = op->call("get_input", "UseRadiusFalloff", false, 0) == Variant(true);
            } else if (kind == "assignment" && ttype == "DI<RenderTargetVolume>") {
                rt_name = name;
            } else if (kind == "assignment" && ttype == "DI<ParticleRead>") {
                Array ins = op->get("inputs");
                if (ins.size() == 1) {
                    Variant parsed = JSON::parse_string(String(Ref<Resource>(ins[0])->get("value")));
                    if (parsed.get_type() == Variant::DICTIONARY) {
                        Dictionary binding = Dictionary(parsed).get("EmitterBinding", Dictionary());
                        if (String(binding.get("bindingMode", "")) == "Other")
                            reader_emitter = binding.get("emitterName", "");
                    }
                }
            }
        }
    }

    // Extract static scatter overrides (DensityMult, TemperatureMult, VelocityMult, SplatSize*, UseFalloff, ScaleEmissionbydt)
    Dictionary scatter_cfg;
    int buoyancy_sites = 0;
    Array stages = emitter->get("stages");
    for (int i = 0; i < stages.size(); ++i) {
        Ref<Resource> st = stages[i];
        if (!String(st->get("stage_name")).begins_with("SimulationStage:"))
            continue;
        Array ops = st->get("operations");
        for (int j = 0; j < ops.size(); ++j) {
            Ref<Resource> op = ops[j];
            if (!bool(op->get("enabled")))
                continue;
            if (String(op->get("module_name")) == "/NiagaraFluids/Modules/Grid3D/Grid3D_Gas_Buoyancy") {
                Dictionary settings = st->get("simulation_settings");
                bool applicable = bool(settings.get("enabled", false)) && settings.get("name", "") == Variant("Pre Sim Velocity");
                for (const Variant &v : Array(settings.get("arguments", Array()))) {
                    const Dictionary arg = v;
                    if (arg.get("name", "") == Variant("Enabled") && arg.get("value", false) != Variant(true))
                        applicable = false;
                }
                if (applicable) ++buoyancy_sites;
            }
            // Scalar advection owns its rates. They may override the older
            // spawn controls. Leave linked inputs to the parameter store.
            if (String(op->get("module_name")) == "/NiagaraFluids/Modules/Grid3D/Grid3D_Advect_FluidAttribute") {
                Variant grid = op->call("get_input", "AdvectedGrid", Variant(), 0);
                Variant attribute = op->call("get_input", "Attribute", Variant(), 0);
                if (grid.get_type() == Variant::DICTIONARY && attribute.get_type() == Variant::DICTIONARY &&
                    String(Dictionary(grid).get("name", "")) == "Emitter.ScalarGrid" &&
                    String(Dictionary(attribute).get("name", "")) == "Emitter.DensityAndOrTemperature") {
                    for (const char *pin : {"DissipationRateDensity", "DissipationRateTemperature",
                                            "SubtractionAmountDensity", "SubtractionAmountTemperature"}) {
                        Variant v = op->call("get_input", pin, Variant(), 0);
                        if (v.get_type() == Variant::FLOAT || v.get_type() == Variant::INT)
                            scatter_cfg[pin] = v;
                    }
                    Variant interpolation = op->call("get_input", "InterpolationType", Variant(), 0);
                    if (interpolation.get_type() == Variant::DICTIONARY) {
                        String mode = Dictionary(interpolation).get("name", "");
                        if (mode == "Cubic" || mode == "Linear")
                            scatter_cfg["CubicScalar"] = mode == "Cubic";
                    }
                }
            }
            if (emitter_splat && String(op->get("module_name")) ==
                    "/NiagaraFluids/Modules/Grid3D/Grid3D_Gas_SplatParticleDataIntoRasterGrid") {
                Variant enable = op->call("get_input", "Enable", Variant(), 0);
                if (enable.get_type() != Variant::DICTIONARY ||
                    String(Dictionary(enable).get("name", "")) != "Emitter.UseEmitterParticleSource")
                    continue;
                scatter_cfg["paired_source"] = true;
                Variant color_size = op->call("get_input", "ColorRadiusScale", Variant(), 0);
                if (color_size.get_type() == Variant::NIL)
                    color_size = op->call("get_input", "SplatSizeRGBA", Variant(), 0);
                if (color_size.get_type() == Variant::FLOAT || color_size.get_type() == Variant::INT)
                    scatter_cfg["SplatSizeRGBA"] = color_size;
                scatter_cfg["UseFalloff"] = radius_falloff;
                for (const char *channel : {"Density", "Velocity", "Temperature"}) {
                    String key = channel;
                    Variant scale = op->call("get_input", key + "Scale", Variant(), 0);
                    Variant size = op->call("get_input", key + "RadiusScale", Variant(), 0);
                    if (scale.get_type() == Variant::FLOAT || scale.get_type() == Variant::INT)
                        scatter_cfg[key + "Mult"] = scale;
                    if (size.get_type() == Variant::FLOAT || size.get_type() == Variant::INT)
                        scatter_cfg[String("SplatSize") + key] = size;
                }
            }
            if (String(op->get("module_name")) == "/NiagaraFluids/Modules/Grid3D/Grid3D_Gas_ParticleScatterSource@1.0") {
                Array ins = op->get("inputs");
                for (int k = 0; k < ins.size(); ++k) {
                    Ref<Resource> pin = ins[k];
                    String pname = pin->get("input_name");
                    Variant val = pin->get("value");
                    if (val.get_type() == Variant::FLOAT || val.get_type() == Variant::INT || val.get_type() == Variant::BOOL)
                        scatter_cfg[pname] = val;
                    else if (val.get_type() == Variant::DICTIONARY) {
                        // Simple Multiply_Float(A = const, B = User.*) support
                        Dictionary call = val;
                        if (String(call.get("kind", "")) == "call" && String(call.get("name", "")) == "Multiply_Float") {
                            Array args = call.get("arguments", Array());
                            float factor = 1.0f;
                            String ref_name;
                            for (int a = 0; a < args.size(); ++a) {
                                Dictionary arg = args[a];
                                Variant av = arg.get("value", Variant());
                                if (av.get_type() == Variant::FLOAT || av.get_type() == Variant::INT)
                                    factor *= float(double(av));
                                else if (av.get_type() == Variant::DICTIONARY && String(Dictionary(av).get("kind", "")) == "reference")
                                    ref_name = Dictionary(av).get("name", "");
                            }
                            scatter_cfg[pname + String("_factor")] = factor;
                            if (!ref_name.is_empty())
                                scatter_cfg[pname + String("_ref")] = ref_name;
                        }
                    }
                }
            }
        }
    }

    // Extract render curves from EmitterUpdate (Grid3D_GAS_CONTROLS_UPDATE@1.0)
    Dictionary render_curves;
    Ref<Resource> eupdate = emitter->call("get_stage", "EmitterUpdate");
    if (eupdate.is_valid()) {
        Array ops = eupdate->get("operations");
        for (int i = 0; i < ops.size(); ++i) {
            Ref<Resource> op = ops[i];
            if (!bool(op->get("enabled")))
                continue;
            String mname = op->get("module_name");
            if (mname.begins_with("/NiagaraFluids/Modules/Grid3D/Grid3D_GAS_CONTROLS_UPDATE")) {
                Array ins = op->get("inputs");
                for (int k = 0; k < ins.size(); ++k) {
                    Ref<Resource> pin = ins[k];
                    String pname = pin->get("input_name");
                    if (pname == "RenderTemperatureCurve")
                        render_curves["Emitter.Grid3D_GAS_CONTROLS_UPDATE.RenderTemperatureCurve"] = pin->get("value");
                    else if (pname == "RenderDensityCurve")
                        render_curves["Emitter.Grid3D_GAS_CONTROLS_UPDATE.RenderDensityCurve"] = pin->get("value");
                }
            }
        }
    }

    bool vol_carrier = emitter->has_meta("volume_renderer_id");
    bool gas_temp = bool(emitter->get_meta("gas_has_temperature", false));
    bool gas_col = bool(emitter->get_meta("gas_has_color", false));
    result["gas3d"] = true;
    result["has_volume_carrier"] = vol_carrier;
    bool color_target = false;
    int volume_count = 0;
    for (const Variant &v : Array(emitter->get("renderers"))) {
        Ref<Resource> r = v;
        if (String(r->get("renderer_type")) != "VolumeRenderer") continue;
        ++volume_count;
        for (const char *key : {"LightingDownsampleFactor", "ShadowStepFactor", "ShadowBiasFactor"}) {
            const double fallback = String(key) == "ShadowBiasFactor" ? 0.5 : 2.0;
            result[key] = r->call("get_input", String(key), fallback);
        }
        Dictionary contract = r->get_meta("source_renderer_contract", Dictionary());
        Dictionary material = contract.get("MaterialParameters", Dictionary());
        for (const Variant &raw : Array(material.get("attributeBindings", Array()))) {
            Dictionary row = raw;
            if (Dictionary(row.get("niagaraVariable", Dictionary())).get("name", "") == Variant("Emitter.ColorRT"))
                color_target = true;
        }
    }
    // A translated density grid can retain its native volume material.
    // Only legacy mesh carriers consume phase-weighted lighting directly.
    result["incident_cache"] = volume_count == 1;
    result["has_color"] = gas_col;
    result["density_only"] = vol_carrier && !gas_temp && !gas_col;
    result["rt_name"] = rt_name;
    result["emitter_name"] = emitter_name;
    result["reader_emitter"] = reader_emitter;
    result["initial_size"] = initial_scalar;
    // Modern Grid3D scalar splats assign a single RG pair, including on overlap.
    result["paired_source"] = (!vol_carrier || gas_temp) && !gas_col && bool(scatter_cfg.get("paired_source", false));
    if (bool(result["paired_source"]) && color_target)
        result["has_color"] = true;
    result["literal_buoyancy_stage"] = buoyancy_sites == 1;
    result["scatter_cfg"] = scatter_cfg;
    result["render_curves"] = render_curves;
    result["fields"] = Dictionary();
    // The fused solver has different physical passes from Niagara. Retain
    // the source schedule separately for the shared GPU random stream.
    Array source_schedule;
    for (int i = 0; i < stages.size(); ++i) {
        Ref<Resource> st = stages[i];
        if (!String(st->get("stage_name")).begins_with("SimulationStage:"))
            continue;
        Dictionary settings = st->get("simulation_settings");
        if (settings.is_empty() || !bool(settings.get("enabled", true)))
            continue;
        Dictionary pass;
        Array args = settings.get("arguments", Array());
        for (int j = 0; j < args.size(); ++j) {
            Dictionary arg = args[j];
            String key = arg.get("name", "");
            Variant value = arg.get("value", Variant());
            bool ref = value.get_type() == Variant::DICTIONARY;
            if (ref)
                value = Dictionary(value).get("name", "");
            if (key == "ExecuteBehavior")
                pass["behavior"] = value;
            else if (key == "Enabled")
                pass[ref ? "enable_binding" : "enabled"] = value;
            else if (key == "NumIterations")
                pass[ref ? "iteration_binding" : "iterations"] = value;
        }
        source_schedule.append(pass);
    }
    result["source_stage_schedule"] = source_schedule;
    result["stages"] = Array();
    return "";
}

namespace {
std::mutex g_gas3d_spirv_mutex;
std::unordered_map<uint64_t, Ref<RDShaderSPIRV>> g_gas3d_spirv_cache;
} // namespace

static String pressure_layout(const String &glsl, bool compact, bool full = false) {
    if (full)
        return glsl.replace("#version 450", compact ? "#version 450\n#define PACK_PRESSURE_COLORS\n#define PACK_DIVERGENCE" : "#version 450\n#define PACK_PRESSURE_COLORS")
                   .replace(",r16f)", ",r32f)").replace(",rg16f)", compact ? ",rg32f)" : ",rgba32f)");
    return compact ? glsl : glsl.replace(",r16f)", ",rgba16f)").replace(",rg16f)", ",rgba16f)");
}

PackedStringArray gas_kernel_sources() {
    PackedStringArray sources;
    for (const String &s : {make_scatter_glsl(), make_scatter_glsl(true), make_scatter_glsl(false, true),
            make_scatter_gpu_glsl(), make_scatter_gpu_glsl(true), make_scatter_gpu_glsl(false, true),
            make_pre_sim_glsl(), make_pre_sim_glsl(false,true), make_pre_sim_glsl(true,true), make_advect_vel_glsl(),
            make_divergence_glsl(), make_pressure_glsl(0), make_pressure_glsl(1), make_project_glsl(),
            make_lighting_glsl(), make_density_lighting_glsl(), make_occupancy_glsl(), make_occupancy_bounds_glsl(), make_pre_sim_glsl(true), make_source_scalar_glsl(), make_advect_publish_glsl(),
            make_advect_publish_glsl(false, 4, true),
            make_source_scalar_glsl().replace("rgba16f", "r16f"),
            make_advect_publish_glsl(true).replace("rgba16f", "r16f"), make_advect_vel_glsl(8),
            make_advect_publish_glsl(false, 8), make_advect_publish_glsl(false, 8, true), make_advect_publish_glsl(true, 8).replace("rgba16f", "r16f")}) sources.append(s);
    for (const String &s : {make_divergence_glsl(), make_pressure_glsl(0), make_pressure_glsl(1), make_project_glsl()}) {
        sources.append(pressure_layout(s,false));
        sources.append(pressure_layout(s,true,true));
        sources.append(pressure_layout(s,false,true));
    }
    return sources;
}

void clear_gas3d_spirv_cache() {
    std::lock_guard<std::mutex> lk(g_gas3d_spirv_mutex);
    g_gas3d_spirv_cache.clear();
}

String Gas3DExecution::build_pass(RenderingDevice *rd, Pass &pass, const String &glsl) {
    CharString utf8 = glsl.utf8();
    uint64_t h = 14695981039346656037ULL ^ uint64_t(utf8.length());
    const char *p = utf8.get_data();
    for (int i = 0; i < utf8.length(); ++i) {
        h ^= uint8_t(p[i]);
        h *= 1099511628211ULL;
    }
    Ref<RDShaderSPIRV> spirv;
    {
        std::lock_guard<std::mutex> lk(g_gas3d_spirv_mutex);
        auto it = g_gas3d_spirv_cache.find(h);
        if (it != g_gas3d_spirv_cache.end())
            spirv = it->second;
    }
    if (spirv.is_null()) spirv = packaged_kernel(glsl);
    if (spirv.is_null()) {
        Ref<RDShaderSource> src;
        src.instantiate();
        src->set_stage_source(RenderingDevice::SHADER_STAGE_COMPUTE, glsl);
        spirv = rd->shader_compile_spirv_from_source(src);
        if (spirv.is_null())
            return "Gas3D compute SPIR-V compilation failed.";
        String err = spirv->get_stage_compile_error(RenderingDevice::SHADER_STAGE_COMPUTE);
        if (!err.is_empty())
            return "Gas3D compute compile error: " + err;
        std::lock_guard<std::mutex> lk(g_gas3d_spirv_mutex);
        g_gas3d_spirv_cache[h] = spirv;
    }
    pass.shader = rd->shader_create_from_spirv(spirv);
    if (!pass.shader.is_valid())
        return "Could not create Gas3D shader.";
    pass.pipeline = rd->compute_pipeline_create(pass.shader);
    if (!pass.pipeline.is_valid())
        return "Could not create Gas3D pipeline.";
    return "";
}

void Gas3DExecution::free_pass(RenderingDevice *rd, Pass &pass) {
    for (int i = 0; i < 4; ++i) {
        if (pass.sets[i].is_valid()) {
            if (rd->uniform_set_is_valid(pass.sets[i])) rd->free_rid(pass.sets[i]);
            pass.sets[i] = RID();
        }
    }
    if (pass.pipeline.is_valid()) { rd->free_rid(pass.pipeline); pass.pipeline = RID(); }
    if (pass.shader.is_valid()) { rd->free_rid(pass.shader); pass.shader = RID(); }
}

void Gas3DExecution::free_grids(RenderingDevice *rd) {
    if (!rd)
        return;
    static_collision_snapshot = Array();
    for (Pass *p : {&p_scatter, &p_scatter_gpu, &p_publish, &p_publish_gpu, &p_source_scalar, &p_pre_sim, &p_advect_vel, &p_divergence,
                    &p_pressure_even, &p_pressure_odd, &p_project, &p_lighting, &p_density_lighting, &p_occupancy, &p_occupancy_bounds, &p_pre_sim_matched, &p_advect_publish}) {
        for (int i = 0; i < 4; ++i) {
            if (p->sets[i].is_valid()) {
                if (rd->uniform_set_is_valid(p->sets[i])) rd->free_rid(p->sets[i]);
                p->sets[i] = RID();
            }
        }
    }
    for (int i = 0; i < 2; ++i) {
        if (gpu_src_set[i].is_valid()) {
            if (rd->uniform_set_is_valid(gpu_src_set[i])) rd->free_rid(gpu_src_set[i]);
            gpu_src_set[i] = RID();
        }
        gpu_src_part_rid[i] = RID();
        gpu_src_state_rid[i] = RID();
    }
    if (sim_rt_tex.is_valid())
        sim_rt_tex->set_texture_rd_rid(RID());
    if (occupancy_tex.is_valid())
        occupancy_tex->set_texture_rd_rid(RID());
    if (inscattering_tex.is_valid())
        inscattering_tex->set_texture_rd_rid(RID());
    if (color_tex.is_valid())
        color_tex->set_texture_rd_rid(RID());
    if (color_rt.is_valid()) { rd->free_rid(color_rt); color_rt = RID(); }
    for (int i = 0; i < 2; ++i) {
        if (color_img[i].is_valid()) { rd->free_rid(color_img[i]); color_img[i] = RID(); }
        if (scalar_img[i].is_valid()) { rd->free_rid(scalar_img[i]); scalar_img[i] = RID(); }
        if (vel_img[i].is_valid()) { rd->free_rid(vel_img[i]); vel_img[i] = RID(); }
    }
    if (press_img.is_valid()) { rd->free_rid(press_img); press_img = RID(); }
    if (pressure_rhs.is_valid()) { rd->free_rid(pressure_rhs); pressure_rhs = RID(); }
    if (light_img.is_valid()) { rd->free_rid(light_img); light_img = RID(); }
    if (occupancy_img.is_valid()) { rd->free_rid(occupancy_img); occupancy_img = RID(); }
    if (sim_rt_img.is_valid()) { rd->free_rid(sim_rt_img); sim_rt_img = RID(); }
    if (raster_accum_buf.is_valid()) { rd->free_rid(raster_accum_buf); raster_accum_buf = RID(); }
}

String Gas3DExecution::allocate_grids(RenderingDevice *rd) {
    // Optimal red-black SOR weight on a rectangular 3D grid, stored as
    // omega minus one to match the graph's Relaxation parameter.
    constexpr float pi = 3.14159265358979323846f;
    float rho = (std::cos(pi / sim_size.x) + std::cos(pi / sim_size.y) + std::cos(pi / sim_size.z)) / 3.0f;
    grid_relaxation = 2.0f / (1.0f + std::sqrt(std::max(0.0f, 1.0f - rho * rho))) - 1.0f;
    free_grids(rd);
    const auto scalar_format = density_only ? RenderingDevice::DATA_FORMAT_R16_SFLOAT : RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT;
    for (int i = 0; i < 2; ++i) {
        scalar_img[i] = create_img3d(rd, scalar_size, scalar_format, Color(0, 0, 0, 0));
        vel_img[i] = create_img3d(rd, sim_size, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT, Color(0, 0, 0, 0));
        if (!scalar_img[i].is_valid() || !vel_img[i].is_valid())
            return "Could not allocate Gas3D FP16 3D textures.";
    }
    const auto pressure_format = (density_only || paired_source) ? RenderingDevice::DATA_FORMAT_R32_SFLOAT :
        (compact_pressure ? RenderingDevice::DATA_FORMAT_R16_SFLOAT : RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);
    const auto rhs_format = (density_only || paired_source) ?
        (compact_pressure ? RenderingDevice::DATA_FORMAT_R32_UINT : RenderingDevice::DATA_FORMAT_R32G32B32A32_SFLOAT) :
        (compact_pressure ? RenderingDevice::DATA_FORMAT_R16G16_SFLOAT : RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);
    Vector3i pressure_size = sim_size;
    if (density_only || paired_source) pressure_size.x = ((sim_size.x+1)/2)*2;
    press_img = create_img3d(rd, pressure_size, pressure_format, Color());
    pressure_rhs = create_img3d(rd, pressure_size, rhs_format, Color());
    light_img = create_img3d(rd, light_size, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT, Color(0, 0, 0, 0));
    if (density_only || has_volume_carrier) {
        Vector3i occ_size((scalar_size.x + 7) / 8 + 2, (scalar_size.y + 7) / 8, (scalar_size.z + 7) / 8);
        occupancy_img = create_img3d(rd, occ_size, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT, Color(0, 0, 0, 0));
        if (!occupancy_img.is_valid())
            return "Could not allocate Gas3D occupancy texture.";
    }
    if (has_color) {
        if (paired_source) {
            color_rt = create_img3d(rd, scalar_size, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT, Color(0,0,0,0));
            if (!color_rt.is_valid()) return "Could not allocate Gas3D ColorRT.";
        }
        for (int i = 0; i < 2; ++i) {
            color_img[i] = create_img3d(rd, scalar_size, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT, paired_source ? Color(0,0,0,0) : Color(1, 1, 1, 1));
            if (!color_img[i].is_valid())
                return "Could not allocate Gas3D color volume.";
        }
    }
    light_has_data = false;
    lighting_generation = -1;
    sim_rt_img = create_img3d(rd, scalar_size, scalar_format, Color(0, 0, 0, 0));
    if (!press_img.is_valid() || !pressure_rhs.is_valid() || !light_img.is_valid() || !sim_rt_img.is_valid())
        return "Could not allocate Gas3D pressure / lighting / SimRT textures.";

    const int64_t scalar_cells = int64_t(scalar_size.x) * scalar_size.y * scalar_size.z;
    const int64_t sim_cells = int64_t(sim_size.x) * sim_size.y * sim_size.z;
    const int64_t rbytes = ((density_only || paired_source) ? (has_color ? 4 : 1) * scalar_cells + 4 * sim_cells : (has_color ? 9 : 6) * scalar_cells) * 4;
    raster_accum_buf = rd->storage_buffer_create(rbytes);
    if (!raster_accum_buf.is_valid())
        return "Could not allocate Gas3D raster accumulation buffer.";
    rd->buffer_clear(raster_accum_buf, 0, rbytes);

    if (sim_rt_tex.is_null())
        sim_rt_tex.instantiate();
    sim_rt_tex->set_texture_rd_rid(sim_rt_img);
    if (density_only || has_volume_carrier) {
        if (occupancy_tex.is_null()) occupancy_tex.instantiate();
        occupancy_tex->set_texture_rd_rid(occupancy_img);
        if (inscattering_tex.is_null()) inscattering_tex.instantiate();
        inscattering_tex->set_texture_rd_rid(light_img);
    }
    if (has_color) {
        if (color_tex.is_null()) color_tex.instantiate();
        color_tex->set_texture_rd_rid(paired_source ? color_rt : color_img[0]);
    }
    textures_dirty = true;

    scalar_idx = vel_idx = 0;
    return build_uniform_sets(rd);
}

String Gas3DExecution::build_uniform_sets(RenderingDevice *rd) {
    if (density_only || has_volume_carrier) {
        TypedArray<RDUniform> bindings;
        bindings.append(u_samp(0, sampler, sim_rt_img));
        bindings.append(u_img(1, occupancy_img));
        p_occupancy.sets[0] = rd->uniform_set_create(bindings, p_occupancy.shader, 0);
        bindings.clear();
        bindings.append(u_img(0, occupancy_img));
        p_occupancy_bounds.sets[0] = rd->uniform_set_create(bindings, p_occupancy_bounds.shader, 0);
        bindings.clear();
        bindings.append(u_samp(0, sampler, sim_rt_img));
        bindings.append(u_samp(1, sampler, occupancy_img));
        bindings.append(u_samp(2, sampler, spot_proj_img.is_valid() ? spot_proj_img : default_white_2d));
        bindings.append(u_img(3, light_img));
        bindings.append(u_ubo(6, frame_ubo));
        p_density_lighting.sets[0] = rd->uniform_set_create(bindings, p_density_lighting.shader, 0);
    }
    for (int s = 0; s < 2; ++s) for (int v = 0; v < 2; ++v) {
        TypedArray<RDUniform> bindings;
        bindings.append(u_img(0, scalar_img[s]));
        bindings.append(u_ssbo(1, raster_accum_buf));
        bindings.append(u_samp(2, sampler, vel_img[v]));
        bindings.append(u_ubo(6, frame_ubo));
        if (paired_source && has_color) bindings.append(u_img(3, color_img[s]));
        p_source_scalar.sets[2*v+s] = rd->uniform_set_create(bindings, p_source_scalar.shader, 0);
    }
    // Scatter set 0 (both CPU-packed and direct GPU-SSBO scatter passes)
    {
        TypedArray<RDUniform> u;
        u.append(u_ssbo(0, raster_accum_buf));
        u.append(u_ubo(6, frame_ubo));
        for (Pass *pass : {&p_scatter, &p_scatter_gpu, &p_publish, &p_publish_gpu}) {
            if (pass->shader.is_valid())
                pass->sets[0] = rd->uniform_set_create(u, pass->shader, 0);
        }
    }
    // Pre-sim velocity (v * 2 + s) & Fused Advect+Source+Publish (v * 2 + s)
    for (int v = 0; v < 2; ++v) {
        for (int s = 0; s < 2; ++s) {
            TypedArray<RDUniform> u;
            u.append(u_img(0, vel_img[v]));
            u.append(u_img(1, vel_img[1 - v]));
            bool matched = density_only && scalar_size == sim_size;
            u.append(matched ? u_img(2, scalar_img[s]) : u_samp(2, sampler, scalar_img[s]));
            u.append(u_ssbo(3, raster_accum_buf));
            u.append(u_samp(4, sampler, noise_lattice));
            u.append(u_ubo(6, frame_ubo));
            Pass &pre = matched ? p_pre_sim_matched : p_pre_sim;
            pre.sets[v * 2 + s] = rd->uniform_set_create(u, pre.shader, 0);

            TypedArray<RDUniform> ua;
            ua.append(u_samp(0, sampler, vel_img[v]));
            ua.append(u_samp(1, sampler, scalar_img[s]));
            ua.append(u_samp(2, sampler, light_img));
            ua.append(u_img(3, scalar_img[1 - s]));
            ua.append(u_img(4, sim_rt_img));
            ua.append(u_ssbo(5, raster_accum_buf));
            ua.append(u_ubo(6, frame_ubo));
            if (has_color) {
                ua.append(u_samp(7, sampler, color_img[s]));
                ua.append(u_img(8, color_img[1 - s]));
                if (paired_source) ua.append(u_img(9, color_rt));
            }
            p_advect_publish.sets[v * 2 + s] = rd->uniform_set_create(ua, p_advect_publish.shader, 0);
        }
        TypedArray<RDUniform> uv;
        uv.append(u_samp(0, sampler, vel_img[v]));
        uv.append(u_img(1, vel_img[1 - v]));
        uv.append(u_ubo(6, frame_ubo));
        p_advect_vel.sets[v] = rd->uniform_set_create(uv, p_advect_vel.shader, 0);

        TypedArray<RDUniform> ud;
        ud.append(u_img(0, vel_img[v]));
        ud.append(u_img(1, press_img));
        ud.append(u_img(2, pressure_rhs));
        ud.append(u_ubo(6, frame_ubo));
        p_divergence.sets[v] = rd->uniform_set_create(ud, p_divergence.shader, 0);

        TypedArray<RDUniform> upr;
        upr.append(u_img(0, pressure_rhs));
        upr.append(u_img(1, press_img));
        if ((density_only || paired_source) && compact_pressure) upr.append(u_img(2, vel_img[v]));
        upr.append(u_ubo(6, frame_ubo));
        p_pressure_even.sets[v] = rd->uniform_set_create(upr, p_pressure_even.shader, 0);
        p_pressure_odd.sets[v] = rd->uniform_set_create(upr, p_pressure_odd.shader, 0);

        TypedArray<RDUniform> upj;
        upj.append(u_img(0, vel_img[v]));
        upj.append(u_img(1, press_img));
        upj.append(u_img(2, vel_img[1 - v]));
        upj.append(u_ubo(6, frame_ubo));
        p_project.sets[v] = rd->uniform_set_create(upj, p_project.shader, 0);
    }
    // Lighting
    for (int s = 0; s < 2; ++s) {
        TypedArray<RDUniform> u;
        u.append(u_samp(0, sampler, scalar_img[s]));
        u.append(u_img(1, light_img));
        u.append(u_ubo(6, frame_ubo));
        p_lighting.sets[s] = rd->uniform_set_create(u, p_lighting.shader, 0);
    }
    return "";
}

String Gas3DExecution::initialize(RenderingDevice *rd, const Dictionary &program) {
    clear(rd);
    density_only = bool(program.get("density_only", false));
    paired_source = bool(program.get("paired_source", false));
    incident_cache = bool(program.get("incident_cache", false));
    has_volume_carrier = bool(program.get("has_volume_carrier", false)) || incident_cache;
    lighting_divisor = std::clamp(dict_float(program,"LightingDownsampleFactor",2.f),1.f,16.f);
    shadow_step = std::clamp(dict_float(program,"ShadowStepFactor",2.f),0.05f,64.f);
    shadow_bias = std::max(0.f,dict_float(program,"ShadowBiasFactor",0.5f));
    has_color = bool(program.get("has_color", false));
    has_prev_w2l3 = false;
    auto usage = RenderingDevice::TEXTURE_USAGE_STORAGE_BIT | RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
                 RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT;
    compact_pressure = rd->texture_is_format_supported_for_usage(RenderingDevice::DATA_FORMAT_R16_SFLOAT,usage) &&
                       rd->texture_is_format_supported_for_usage(RenderingDevice::DATA_FORMAT_R16G16_SFLOAT,usage);
    if (density_only || paired_source)
        compact_pressure = rd->texture_is_format_supported_for_usage(RenderingDevice::DATA_FORMAT_R32_UINT,usage);
    advection_group_height = rd->limit_get(RenderingDevice::LIMIT_MAX_COMPUTE_WORKGROUP_INVOCATIONS) >= 256 &&
        rd->limit_get(RenderingDevice::LIMIT_MAX_COMPUTE_SHARED_MEMORY_SIZE) >= 12 * 12 * 8 * 16 + 4 ? 8 : 4;
    rt_name = program.get("rt_name", "Emitter.SimRT");
    emitter_name = program.get("emitter_name", "");
    reader_emitter = program.get("reader_emitter", "");
    scalar_size = program.get("initial_size", Vector3i(64, 64, 64));
    sim_size = scalar_size;
    light_size = (density_only || has_volume_carrier)
        ? Vector3i(std::max(8, (scalar_size.x + 1) / 2), std::max(8, (scalar_size.y + 1) / 2), std::max(8, (scalar_size.z + 1) / 2))
        : Vector3i(std::max(4, scalar_size.x / 2), std::max(4, scalar_size.y / 2), std::max(4, scalar_size.z / 2));

    Ref<RDSamplerState> st;
    st.instantiate();
    st->set_min_filter(RenderingDevice::SAMPLER_FILTER_LINEAR);
    st->set_mag_filter(RenderingDevice::SAMPLER_FILTER_LINEAR);
    st->set_repeat_u(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
    st->set_repeat_v(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
    st->set_repeat_w(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
    st->set_max_lod(0.0);
    sampler = rd->sampler_create(st);
    if (!sampler.is_valid())
        return "Could not create Gas3D sampler.";
    noise_lattice = create_gradient_volume(rd);
    if (!noise_lattice.is_valid()) return "Could not allocate Gas3D gradient texture.";
    default_white_2d = create_white_tex2d(rd);
    if (!default_white_2d.is_valid())
        return "Could not create Gas3D default 2D texture.";

    PackedByteArray zero_ubo;
    zero_ubo.resize(sizeof(Gas3DFrameUBO));
    frame_ubo = rd->uniform_buffer_create(sizeof(Gas3DFrameUBO), zero_ubo);
    if (!frame_ubo.is_valid())
        return "Could not create Gas3D frame UBO.";

    String err;
    if (!(err = build_pass(rd, p_scatter, make_scatter_glsl(false, has_color))).is_empty()) return err;
    if (!(err = build_pass(rd, p_scatter_gpu, make_scatter_gpu_glsl(false, has_color))).is_empty()) return err;
    if (density_only || has_volume_carrier) {
        if (!(err = build_pass(rd, p_occupancy, make_occupancy_glsl())).is_empty()) return err;
        if (!(err = build_pass(rd, p_occupancy_bounds, make_occupancy_bounds_glsl())).is_empty()) return err;
        if (!(err = build_pass(rd, p_density_lighting, make_density_lighting_glsl())).is_empty()) return err;
    }
    if (density_only || paired_source) {
        if (!(err = build_pass(rd, p_publish, make_scatter_glsl(true))).is_empty()) return err;
        if (!(err = build_pass(rd, p_publish_gpu, make_scatter_gpu_glsl(true))).is_empty()) return err;
        if (!(err = build_pass(rd, p_pre_sim_matched, make_pre_sim_glsl(true))).is_empty()) return err;
    }
    if (!(err = build_pass(rd, p_pre_sim, make_pre_sim_glsl())).is_empty()) return err;
    const String scalar_layout = density_only ? "r16f" : "rgba16f";
    if (!(err = build_pass(rd, p_source_scalar, make_source_scalar_glsl(paired_source && has_color).replace("rgba16f", scalar_layout))).is_empty()) return err;
    if (!(err = build_pass(rd, p_advect_vel, make_advect_vel_glsl(advection_group_height))).is_empty()) return err;
    if (!(err = build_pass(rd, p_divergence, pressure_layout(make_divergence_glsl(),compact_pressure,density_only || paired_source))).is_empty()) return err;
    if (!(err = build_pass(rd, p_pressure_even, pressure_layout(make_pressure_glsl(0),compact_pressure,density_only || paired_source))).is_empty()) return err;
    if (!(err = build_pass(rd, p_pressure_odd, pressure_layout(make_pressure_glsl(1),compact_pressure,density_only || paired_source))).is_empty()) return err;
    if (!(err = build_pass(rd, p_project, pressure_layout(make_project_glsl(),compact_pressure,density_only || paired_source))).is_empty()) return err;
    if (!(err = build_pass(rd, p_lighting, make_lighting_glsl())).is_empty()) return err;
    if (!(err = build_pass(rd, p_advect_publish, make_advect_publish_glsl(density_only, advection_group_height, has_color, paired_source && has_color, bool(program.get("color_rt_rgb10a2", false))).replace("rgba16f", scalar_layout))).is_empty()) return err;

    // The first frame provides the resolved VM grid sizes. Keep one stable resource for material bindings.
    sim_rt_tex.instantiate();
    initialized = true;
    first_tick = true;
    return "";
}

String Gas3DExecution::step(RenderingDevice *rd, const Dictionary &frame_data, bool local) {
    if (!initialized)
        return "";

    Dictionary params = frame_data.get("parameters", Dictionary());
    Dictionary scfg = frame_data.get("scatter_cfg", Dictionary());

    Vector3 ext = dict_vec3(params, "Emitter.WorldRenderGridScale",
                            dict_vec3(params, "Emitter.Grid3D_SetResolution004.WorldGridExtents",
                                      dict_vec3(params, "User.WorldSpaceSize", Vector3(800, 250, 250))));

    // Dynamic grid resize from VM volume state OR Emitter.Grid3D_GAS_CONTROLS_SPAWN.MaxResolution
    Vector3i req_scalar = frame_data.get("scalar_size", scalar_size);
    Vector3i req_sim = frame_data.get("sim_size", sim_size);
    Vector3i req_light = frame_data.get("light_size", light_size);
    float max_res_cfg = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.MaxResolution", 0.0f);
    if (!frame_data.has("scalar_size") && max_res_cfg >= 16.0f) {
        int max_res = std::clamp<int>(int(std::round(max_res_cfg)), 16, 512);
        float max_e = std::max({ext.x, ext.y, ext.z, 1e-3f});
        auto align8 = [](float v) { return std::clamp<int>(((int(std::round(v)) + 7) / 8) * 8, 16, 512); };
        req_scalar = Vector3i(align8(ext.x / max_e * max_res), align8(ext.y / max_e * max_res), align8(ext.z / max_e * max_res));
        float sim_div = std::clamp(dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.SimDownsample", 2.0f), 1.0f, 4.0f);
        auto align4 = [](float v) { return std::clamp<int>(((int(std::round(v)) + 3) / 4) * 4, 16, 512); };
        req_sim = Vector3i(align4(req_scalar.x / sim_div), align4(req_scalar.y / sim_div), align4(req_scalar.z / sim_div));
        if (params.has("Emitter.Grid3D_GAS_CONTROLS_SPAWN.AttributeResolutionMultiplier")) {
            auto cells = [](float n) { return std::clamp<int>(int(std::round(n)), 4, 512); };
            req_sim = Vector3i(cells(ext.x / max_e * max_res), cells(ext.y / max_e * max_res), cells(ext.z / max_e * max_res));
            float scale = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.AttributeResolutionMultiplier", 1.0f);
            req_scalar = Vector3i(cells(req_sim.x * scale), cells(req_sim.y * scale), cells(req_sim.z * scale));
        }
        req_light = Vector3i(std::max(8, req_scalar.x / 4), std::max(8, req_scalar.y / 4), std::max(8, req_scalar.z / 4));
    }
    if (density_only || has_volume_carrier)
        req_light = Vector3i(std::max(8, (req_scalar.x + 1) / 2), std::max(8, (req_scalar.y + 1) / 2), std::max(8, (req_scalar.z + 1) / 2));
    if (incident_cache) {
        for (int axis = 0; axis < 3; ++axis)
            req_light[axis] = std::max(1, int(req_scalar[axis] / lighting_divisor));
    }
    if (req_scalar.x >= 4 && req_scalar.y >= 4 && req_scalar.z >= 4 &&
        req_sim.x >= 4 && req_sim.y >= 4 && req_sim.z >= 4 &&
        req_light.x >= 1 && req_light.y >= 1 && req_light.z >= 1 &&
        (!sim_rt_img.is_valid() || req_scalar != scalar_size || req_sim != sim_size || req_light != light_size)) {
        scalar_size = req_scalar;
        sim_size = req_sim;
        light_size = req_light;
        String err = allocate_grids(rd);
        if (!err.is_empty())
            return err;
    }

    if (!sim_rt_img.is_valid()) return "Gas3D first tick requires valid grid dimensions.";
    // The stock density graph runs its grid initialization stages on reset.
    // allocate_grids has already cleared and published their output textures.
    if (density_only && first_tick) {
        first_tick = false;
        if (local) {
            rd->submit();
            rd->sync();
        }
        return "";
    }
    PackedByteArray particles_bytes = frame_data.get("particles", PackedByteArray());
    if (particles_bytes.size() % gas_particle_bytes != 0)
        return "Incomplete Gas3D source particle record.";
    int particle_count = particles_bytes.size() / gas_particle_bytes;

    Ref<NBNativeGPUPersistent> gpu_src;
    PackedInt32Array gpu_src_layout;
    int gpu_src_upper = 0;
    if (frame_data.has("gpu_source") && frame_data.has("gpu_source_layout")) {
        gpu_src = frame_data["gpu_source"];
        gpu_src_layout = frame_data["gpu_source_layout"];
        if (gpu_src.is_valid() && gpu_src_layout.size() >= 6)
            gpu_src_upper = std::max(0, int(gpu_src_layout[5]));
    }

    float max_e_cm = std::max({ext.x, ext.y, ext.z, 1e-3f});
    float auto_dx = max_e_cm / float(std::max({sim_size.x, sim_size.y, sim_size.z, 1}));
    float auto_dxs = max_e_cm / float(std::max({scalar_size.x, scalar_size.y, scalar_size.z, 1}));

    Gas3DFrameUBO ubo{};
    ubo.dt = std::max(1e-5f, dict_float(params, "Emitter.dt", dict_float(params, "Engine.DeltaTime", 0.016667f)));
    ubo.dx = std::max(1e-3f, dict_float(params, "Emitter.dx", auto_dx));
    ubo.dx_scalars = std::max(1e-3f, dict_float(params, "Emitter.dx_scalars", auto_dxs));
    ubo.time_sec = dict_float(params, "Emitter.Age", 0.0f);

    Vector3 g = dict_vec3(params, "Emitter.g", dict_vec3(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.Gravity", Vector3(0, 0, -980.0f)));
    ubo.g_x = g.x; ubo.g_y = g.y; ubo.g_z = g.z;
    ubo.vorticity = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.VorticityConfinement", 10.0f);
    const Dictionary gas = frame_data.get("compiled_buoyancy", Dictionary());
    if (bool(gas.get("confinement_passthrough", false))) ubo.vorticity = 0.0f;
    ubo.buoy_dens = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.DensityBuoyancy", dict_float(gas, "density", 0.0f));
    ubo.buoy_temp = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.TemperatureBuoyancy", dict_float(gas, "temperature", 1.0f));
    if (int(frame_data.get("trace_channels", 0)) > 0)
        UtilityFunctions::print("GridBuoyancy ", frame_data["trace_channels"], " ", ubo.buoy_dens, " ", ubo.buoy_temp, " ", gas.get("sha256", ""));
    ubo.vel_diss = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.VelocityDissipation", 0.0f);
    ubo.dens_diss = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.DensityDissipation", 3.0f);
    ubo.temp_diss = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.TemperatureDissipation", 3.0f);
    ubo.relaxation = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.PressureRelaxation", density_only ? grid_relaxation : 0.9f);
    int oflags = 0;
    if (dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.OpenBoundaryLeft", 1.0f) > 0.5f) oflags |= 1;
    if (dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.OpenBoundaryRight", 1.0f) > 0.5f) oflags |= 2;
    if (dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.OpenBoundaryBack", 1.0f) > 0.5f) oflags |= 4;
    if (dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.OpenBoundaryFront", 1.0f) > 0.5f) oflags |= 8;
    if (dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.OpenBoundaryBottom", 1.0f) > 0.5f) oflags |= 16;
    if (dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.OpenBoundaryTop", 1.0f) > 0.5f) oflags |= 32;
    ubo.open_flags = float(oflags);
    ubo.use_solid_vel = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.UseSolidVelocity", 0.0f);

    const float id0[4] = {1, 0, 0, 0}, id1[4] = {0, 1, 0, 0}, id2[4] = {0, 0, 1, 0}, id3[4] = {0, 0, 0, 1};
    dict_vec4(params, "Emitter.WorldToLocal0", ubo.w2l0, id0);
    dict_vec4(params, "Emitter.WorldToLocal1", ubo.w2l1, id1);
    dict_vec4(params, "Emitter.WorldToLocal2", ubo.w2l2, id2);
    dict_vec4(params, "Emitter.WorldToLocal3", ubo.w2l3, id3);
    const Vector3 pivot = (paired_source || incident_cache) ? dict_vec3(params, "Emitter.LocalPivot",
        dict_vec3(params, "Emitter.Grid3D_CreateUnitToWorldTransform.LocalPivot",
                  dict_vec3(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.GridLocalPivot", Vector3(0.5,0.5,0.5))))
        : Vector3(0.5,0.5,0.5);
    if (density_only || paired_source) {
        // Grid3D Gas builds its inverse scale in the CPU VectorVM. Its
        // reciprocal estimate is also visible at voxel transitions on the GPU.
        for (int axis = 0; axis < 3; ++axis) {
            float extent = std::max(float(ext[axis]), 1e-3f);
            ubo.source_unit_scale[axis] = nbvm::number(nbvm::HardwareReciprocalEstimate(nbvm::bits(extent)));
            ubo.source_unit_offset[axis] = pivot[axis] + ubo.w2l3[axis] / extent;
        }
    }

    // Niagara stores WorldToUnit as a row-major affine matrix for mul(position, M).
    // Replace the derived source transform only for a complete, finite VM value.
    ubo.source_color[2] = 0;
    const Variant matrix_value = params.get("Emitter.WorldToUnit", Variant());
    if (paired_source && matrix_value.get_type() == Variant::ARRAY) {
        const Array matrix = matrix_value;
        bool valid = matrix.size() == 16;
        for (int i=0; valid && i<16; ++i)
            valid = (matrix[i].get_type() == Variant::FLOAT || matrix[i].get_type() == Variant::INT) &&
                    std::isfinite(double(matrix[i]));
        if (valid && double(matrix[3]) == 0 && double(matrix[7]) == 0 &&
            double(matrix[11]) == 0 && double(matrix[15]) == 1) {
            for (int axis=0; axis<3; ++axis) {
                ubo.source_matrix0[axis] = float(matrix[axis]);
                ubo.source_matrix1[axis] = float(matrix[4+axis]);
                ubo.source_matrix2[axis] = float(matrix[8+axis]);
                ubo.source_unit_offset[axis] = float(matrix[12+axis]);
            }
            ubo.source_color[2] = 1;
        }
    }
    const Dictionary noise = gas.get("temperature_noise", Dictionary());
    if (paired_source && !noise.is_empty() && ubo.source_color[2] &&
        Math::abs(Basis(Vector3(ubo.source_matrix0[0],ubo.source_matrix0[1],ubo.source_matrix0[2]),
                        Vector3(ubo.source_matrix1[0],ubo.source_matrix1[1],ubo.source_matrix1[2]),
                        Vector3(ubo.source_matrix2[0],ubo.source_matrix2[1],ubo.source_matrix2[2])).determinant()) > 1e-20f) {
        ubo.noise_settings[0] = dict_float(noise,"gain",0.0f);
        ubo.noise_settings[1] = dict_float(noise,"frequency",0.0f);
    }
    if (sim_rt_tex.is_valid() && (incident_cache || !reader_emitter.is_empty())) {
        sim_rt_tex->set_meta("_nb_grid_generation", int64_t(sim_rt_tex->get_meta("_nb_grid_generation", 0)) + 1);
        sim_rt_tex->set_meta("_nb_grid_extent_cm", ext);
        sim_rt_tex->set_meta("_nb_grid_max_axis", dict_float(params, "Emitter.NumCellsMaxAxisScalar",
            float(std::max({scalar_size.x, scalar_size.y, scalar_size.z}))));
        sim_rt_tex->set_meta("_nb_grid_local_pivot", pivot);
        sim_rt_tex->set_meta("_nb_grid_paired_rg", paired_source);
        for (int i = 0; i < 4; ++i) {
            const float *v = i == 0 ? ubo.w2l0 : i == 1 ? ubo.w2l1 : i == 2 ? ubo.w2l2 : ubo.w2l3;
            sim_rt_tex->set_meta(String("_nb_grid_row") + String::num_int64(i), Vector4(v[0], v[1], v[2], v[3]));
        }
    }
    ubo.extents[0] = ext.x; ubo.extents[1] = ext.y; ubo.extents[2] = ext.z;
    ubo.extents[3] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.UseTurbulence1", 1.0f);

    ubo.turb1_params[0] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1DensityGain", 0.0f);
    ubo.turb1_params[1] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1TemperatureGain", 0.0f);
    ubo.turb1_params[2] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1Scale", 0.05f);
    ubo.turb1_params[3] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1Speed", 10.0f);
    Vector2 t1db = dict_vec2(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1DensityBand", Vector2(0.1f, 99999.0f));
    Vector2 t1tb = dict_vec2(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1TemperatureBand", Vector2(0.1f, 99999.0f));
    ubo.turb1_bands[0] = t1db.x; ubo.turb1_bands[1] = t1db.y; ubo.turb1_bands[2] = t1tb.x; ubo.turb1_bands[3] = t1tb.y;
    Vector3 t1bias = dict_vec3(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1 Bias", Vector3());
    ubo.turb1_bias[0] = t1bias.x; ubo.turb1_bias[1] = t1bias.y; ubo.turb1_bias[2] = t1bias.z;
    ubo.turb1_bias[3] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.UseTurbulence2", 0.0f);

    ubo.turb2_params[0] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence2 Density Gain", 0.0f);
    ubo.turb2_params[1] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence2 Temperature Gain", 0.0f);
    ubo.turb2_params[2] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence2 Scale", 0.01f);
    ubo.turb2_params[3] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence2 Speed", 2.0f);
    Vector2 t2db = dict_vec2(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence2 Density Band", Vector2(0.01f, 99999.0f));
    Vector2 t2tb = dict_vec2(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence2 Temperature Band", Vector2(0.1f, 99999.0f));
    ubo.turb2_bands[0] = t2db.x; ubo.turb2_bands[1] = t2db.y; ubo.turb2_bands[2] = t2tb.x; ubo.turb2_bands[3] = t2tb.y;
    Vector3 t2bias = dict_vec3(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence2 Bias", Vector3());
    ubo.turb2_bias[0] = t2bias.x; ubo.turb2_bias[1] = t2bias.y; ubo.turb2_bias[2] = t2bias.z;
    ubo.turb2_bias[3] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.EnableComputeLighting", 1.0f);

    Vector3 l1d = dict_vec3(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Lgt1Direction", Vector3(-1, 1, -1));
    ubo.lgt1_dir[0] = l1d.x; ubo.lgt1_dir[1] = l1d.y; ubo.lgt1_dir[2] = l1d.z;
    ubo.lgt1_dir[3] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Lgt1Intensity", 1.0f);
    ubo.lgt1_shadow[0] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Lgt1ShadowDensity", 0.9f);
    ubo.lgt1_shadow[1] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.RenderDensityOffset", 0.0f);
    ubo.lgt1_shadow[2] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.RenderDensityRange", 0.1f);
    ubo.lgt1_shadow[3] = dict_float(params, "Emitter.OVERRIDE.ShadowQuality", 0.5f);

    Vector3 l2d = dict_vec3(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Lgt2Direction", Vector3(1, -1, 1));
    ubo.lgt2_dir[0] = l2d.x; ubo.lgt2_dir[1] = l2d.y; ubo.lgt2_dir[2] = l2d.z;
    ubo.lgt2_dir[3] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Lgt2Intensity", 0.3f);
    ubo.lgt2_shadow[0] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.Lgt2ShadowDensity", 0.5f);
    ubo.lgt2_shadow[1] = dict_float(params, "Emitter.OVERRIDE.ShadowMaxNumSteps", 64.0f);
    ubo.lgt2_shadow[2] = (gpu_src.is_valid() && gpu_src_upper > 0) ? 1.0f : float(particle_count);
    ubo.lgt2_shadow[3] = bool(scfg.get("ScaleEmissionbydt", true)) ? 1.0f : 0.0f;

    auto resolve_mult = [&](const String &name, float def) {
        String fk = name + String("_factor");
        if (scfg.has(fk)) {
            float f = float(double(scfg[fk]));
            String r = scfg.get(name + String("_ref"), "");
            return r.is_empty() ? f : f * dict_float(params, r, 1.0f);
        }
        return float(double(scfg.get(name, def)));
    };
    ubo.scatter_mults[0] = resolve_mult("DensityMult", 30.0f);
    ubo.scatter_mults[1] = resolve_mult("TemperatureMult", 30.0f);
    ubo.scatter_mults[2] = resolve_mult("VelocityMult", 100.0f);
    ubo.scatter_mults[3] = bool(scfg.get("UseFalloff", false)) ? 1.0f : 0.0f;
    ubo.scatter_splats[0] = float(double(scfg.get("SplatSizeDensity", 1)));
    ubo.scatter_splats[1] = float(double(scfg.get("SplatSizeTemperature", 1)));
    ubo.scatter_splats[2] = float(double(scfg.get("SplatSizeVelocity", 2)));
    // -1 disables the RGBA stage. 0 selects the CPU record or the GPU
    // attribute reader's default. GPU attribute slots start after fixed fields.
    const int color_slot = gpu_src.is_valid() && gpu_src_layout.size() >= 7 ? gpu_src_layout[6] : -1;
    ubo.source_color[0] = paired_source && has_color ? std::max(0, color_slot) : -1;
    const float color_radius_scale = dict_float(scfg, "SplatSizeRGBA", 1.0f);
    std::memcpy(&ubo.source_color[3], &color_radius_scale, sizeof(float));
    ubo.source_color[1] = scalar_size.x * scalar_size.y * scalar_size.z + 4 * sim_size.x * sim_size.y * sim_size.z;
    ubo.scatter_splats[3] = (gpu_src.is_valid() && gpu_src_layout.size() >= 6) ? float(gpu_src_layout[4]) : -1.0f;

    const Vector3 acceleration = dict_vec3(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.WindDirection", Vector3()) *
        dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.WindMagnitude", 0.0f);
    ubo.source_wind[0] = acceleration.x;
    ubo.source_wind[1] = acceleration.y;
    ubo.source_wind[2] = acceleration.z;
    ubo.source_wind[3] = density_only ? 1.0f : (paired_source ? -1.0f : 0.0f);
    ubo.pt_lgt_cfg[3] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.RenderWriteDensityThreshold", 0.005f);
    const char *mode_keys[] = {"MaxDensitySource", "MaxVelocitySource", "CubicScalar", "CubicVelocity"};
    for (int i = 0; i < 4; ++i)
        ubo.source_modes[i] = dict_float(params, String("Emitter.Grid3D_GAS_CONTROLS_SPAWN.") + mode_keys[i], 0.0f) > 0.5f;
    // The inverse grid transform uses xyz only. Pack the per-second
    // subtraction terms into the two padding lanes of that transform.
    ubo.source_unit_scale[3] = 0.0f;
    ubo.source_unit_offset[3] = 0.0f;
    if (paired_source) {
        ubo.dens_diss = dict_float(scfg, "DissipationRateDensity", ubo.dens_diss);
        ubo.temp_diss = dict_float(scfg, "DissipationRateTemperature", ubo.temp_diss);
        ubo.source_unit_scale[3] = dict_float(scfg, "SubtractionAmountDensity", 0.0f);
        ubo.source_unit_offset[3] = dict_float(scfg, "SubtractionAmountTemperature", 0.0f);
        if (scfg.has("CubicScalar"))
            ubo.source_modes[2] = bool(scfg["CubicScalar"]);
        // Separate the compiled velocity departure mode from scalar advection.
        if (gas.has("velocity_cubic"))
            ubo.source_modes[3] = bool(gas["velocity_cubic"]);
    }
    Vector3 wind = dict_vec3(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.Wind", Vector3());
    ubo.wind_mc[0] = wind.x; ubo.wind_mc[1] = wind.y; ubo.wind_mc[2] = wind.z;
    ubo.wind_mc[3] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.WindDrag", 0.0f);

    Vector3 pt_pos = dict_vec3(params, "Emitter.PointLightLocalPos", Vector3());
    ubo.pt_lgt_pos[0] = pt_pos.x; ubo.pt_lgt_pos[1] = pt_pos.y; ubo.pt_lgt_pos[2] = pt_pos.z;
    ubo.pt_lgt_pos[3] = dict_float(params, "Emitter.PointLightIntensity", 0.0f);
    ubo.pt_lgt_cfg[0] = dict_float(params, "Emitter.PointLightRadius", 120.0f);
    ubo.pt_lgt_cfg[1] = dict_float(params, "Emitter.PointLightShadowDensity", 0.025f);
    ubo.pt_lgt_cfg[2] = dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.MacCormackStrength", 0.0f);

    if (gpu_src.is_valid() && gpu_src_layout.size() >= 6) {
        ubo.gpu_src_meta[0] = gpu_src_layout[0];
        ubo.gpu_src_meta[1] = gpu_src_layout[1];
        ubo.gpu_src_meta[2] = gpu_src_layout[2];
        ubo.gpu_src_meta[3] = gpu_src_layout[3];
    }

    ubo.scalar_sz[0] = scalar_size.x; ubo.scalar_sz[1] = scalar_size.y; ubo.scalar_sz[2] = scalar_size.z;
    ubo.sim_sz[0] = sim_size.x; ubo.sim_sz[1] = sim_size.y; ubo.sim_sz[2] = sim_size.z;
    ubo.light_sz[0] = light_size.x; ubo.light_sz[1] = light_size.y; ubo.light_sz[2] = light_size.z;

    float render_density_gain = dict_float(
        params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.RenderDensityGain",
        dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.RenderDensityGain",
                   dict_float(params, "Emitter.RenderDensityGain", 1.0f)));
    if (density_only || has_volume_carrier) {
        ubo.lgt1_shadow[1] = dict_float(
            params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.RenderDensityOffset",
            dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.RenderDensityOffset",
                       dict_float(params, "Emitter.RenderDensityOffset", ubo.lgt1_shadow[1])));
        ubo.lgt1_shadow[2] = std::max(
            dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_SPAWN.RenderDensityRange",
                       dict_float(params, "Emitter.Grid3D_GAS_CONTROLS_UPDATE.RenderDensityRange",
                                  dict_float(params, "Emitter.RenderDensityRange", ubo.lgt1_shadow[2]))),
            1e-5f);
    }
    Vector3 sp_pos = dict_vec3(params, "Emitter.SphereSourcePosition", Vector3());
    float sp_rad = dict_float(params, "Emitter.SphereSourceRadius", 0.0f);
    ubo.sphere_src_pos_rad[0] = sp_pos.x; ubo.sphere_src_pos_rad[1] = sp_pos.y;
    ubo.sphere_src_pos_rad[2] = sp_pos.z; ubo.sphere_src_pos_rad[3] = sp_rad;
    Vector3 sp_vel = dict_vec3(params, "Emitter.SphereSourceVelocity", Vector3());
    ubo.sphere_src_vel_dens[0] = sp_vel.x; ubo.sphere_src_vel_dens[1] = sp_vel.y;
    ubo.sphere_src_vel_dens[2] = sp_vel.z;
    ubo.sphere_src_vel_dens[3] = dict_float(params, "Emitter.SphereSourceDensity", 0.0f);
    ubo.sphere_src_temp_shift[0] = dict_float(params, "Emitter.SphereSourceTemperature", 0.0f);
    Vector3 cur_w2l3(ubo.w2l3[0], ubo.w2l3[1], ubo.w2l3[2]);
    Vector3 shift_uvw;
    if (has_prev_w2l3 && dict_float(params, "Emitter.MovingGridWorldSpace", 0.0f) > 0.5f) {
        Vector3 dw = cur_w2l3 - prev_w2l3;
        shift_uvw = Vector3(dw.x / std::max(ext.x, 1e-3f), dw.y / std::max(ext.y, 1e-3f), dw.z / std::max(ext.z, 1e-3f));
    }
    prev_w2l3 = cur_w2l3;
    has_prev_w2l3 = true;
    ubo.sphere_src_temp_shift[1] = shift_uvw.x;
    ubo.sphere_src_temp_shift[2] = shift_uvw.y;
    ubo.sphere_src_temp_shift[3] = shift_uvw.z;
    ubo.scene_ambient[3] = render_density_gain;
    ubo.scene_light_meta[0] = 0;
    ubo.scene_light_meta[1] = -1;
    if (incident_cache) {
        const Dictionary transfer = params.get("_NB.VolumeTransfer", Dictionary());
        ubo.light_sz[3] = std::clamp(int(dict_float(transfer, "max_steps", 256.f)), 1, 65535);
        ubo.lgt1_shadow[0] = dict_float(transfer, "ConstantExtinction", 0.f);
        ubo.lgt1_shadow[1] = dict_float(transfer, "DensityOffset", ubo.lgt1_shadow[1]);
        const float range = dict_float(transfer, "DensityRange", ubo.lgt1_shadow[2]);
        ubo.lgt1_shadow[2] = range > 1e-5f ? range : 1.f;
        ubo.scene_ambient[3] = dict_float(transfer, "DensityGain", render_density_gain);
        ubo.lgt1_shadow[3] = 1.f / shadow_step;
        ubo.scene_light_meta[2] = 1;
        ubo.scene_light_meta[3] = int(std::round(std::min(shadow_bias,512.f) * 65536.f));
    }
    Ref<Texture2D> wanted_proj;
    Variant sl_var = params.get("_NB.FluidSceneLights", Variant());
    if (sl_var.get_type() == Variant::DICTIONARY) {
        Dictionary sl = sl_var;
        Vector3 amb = sl.get("ambient", Vector3());
        ubo.scene_ambient[0] = amb.x; ubo.scene_ambient[1] = amb.y; ubo.scene_ambient[2] = amb.z;
        Array lights = sl.get("lights", Array());
        int lcount = std::min<int>(lights.size(), 4);
        ubo.scene_light_meta[0] = lcount;
        int32_t proj_idx = -1;
        for (int li = 0; li < lcount; ++li) {
            Dictionary ld = lights[li];
            int ltype = int(ld.get("type", 0));
            Vector3 lpos = ld.get("pos", Vector3());
            Vector3 ldir = ld.get("dir", Vector3(0.0f, -1.0f, 0.0f));
            Vector3 lcol = ld.get("col", Vector3(1.0f, 1.0f, 1.0f));
            ubo.scene_light_pos[li][0] = lpos.x; ubo.scene_light_pos[li][1] = lpos.y; ubo.scene_light_pos[li][2] = lpos.z;
            ubo.scene_light_pos[li][3] = float(ltype);
            ubo.scene_light_dir[li][0] = ldir.x; ubo.scene_light_dir[li][1] = ldir.y; ubo.scene_light_dir[li][2] = ldir.z;
            ubo.scene_light_dir[li][3] = float(double(ld.get("range", 10.0)));
            ubo.scene_light_col[li][0] = lcol.x; ubo.scene_light_col[li][1] = lcol.y; ubo.scene_light_col[li][2] = lcol.z;
            ubo.scene_light_col[li][3] = bool(ld.get("vol_shadow", ltype == 0)) ? 1.0f : 0.0f;
            ubo.scene_light_spot[li][0] = float(double(ld.get("cos_outer", 0.7)));
            ubo.scene_light_spot[li][1] = float(double(ld.get("decay", 1.0)));
            ubo.scene_light_spot[li][2] = float(double(ld.get("angle_atten", 1.0)));
            float htan = float(double(ld.get("half_tan", -1.0)));
            ubo.scene_light_spot[li][3] = htan;
            if (proj_idx < 0 && htan > 0.0f && ld.has("projector")) {
                Ref<Texture2D> pt = ld["projector"];
                if (pt.is_valid()) {
                    wanted_proj = pt;
                    proj_idx = li;
                    Vector3 pr = ld.get("proj_right", Vector3(1, 0, 0));
                    Vector3 pu = ld.get("proj_up", Vector3(0, 1, 0));
                    ubo.spot_proj_right[0] = pr.x; ubo.spot_proj_right[1] = pr.y; ubo.spot_proj_right[2] = pr.z;
                    ubo.spot_proj_up[0] = pu.x; ubo.spot_proj_up[1] = pu.y; ubo.spot_proj_up[2] = pu.z;
                }
            }
        }
        ubo.scene_light_meta[1] = proj_idx;
    }
    uint64_t wanted_proj_id = wanted_proj.is_valid() ? wanted_proj->get_instance_id() : 0;
    if ((density_only || has_volume_carrier) && wanted_proj_id != spot_proj_id) {
        if (spot_proj_img.is_valid()) { rd->free_rid(spot_proj_img); spot_proj_img = RID(); }
        if (wanted_proj.is_valid())
            spot_proj_img = create_tex2d(rd, wanted_proj);
        spot_proj_id = wanted_proj_id;
        if (p_density_lighting.sets[0].is_valid() && rd->uniform_set_is_valid(p_density_lighting.sets[0])) {
            rd->free_rid(p_density_lighting.sets[0]);
            p_density_lighting.sets[0] = RID();
        }
        TypedArray<RDUniform> b;
        b.append(u_samp(0, sampler, sim_rt_img));
        b.append(u_samp(1, sampler, occupancy_img));
        b.append(u_samp(2, sampler, spot_proj_img.is_valid() ? spot_proj_img : default_white_2d));
        b.append(u_img(3, light_img));
        b.append(u_ubo(6, frame_ubo));
        p_density_lighting.sets[0] = rd->uniform_set_create(b, p_density_lighting.shader, 0);
    }

    // Small sets travel with the frame. Larger sets use a spatial index allocated on demand.
    const bool from_scene = frame_data.has("colliders");
    Variant raw_cols = from_scene ? frame_data["colliders"] : params.get("Emitter.SceneColliders", Variant());
    Array cols;
    if (raw_cols.get_type() == Variant::ARRAY) cols = raw_cols;
    const bool snapshot = from_scene && cols.is_read_only() && !cols.is_empty();
    std::array<float,21> domain{};
    if (snapshot) {
        for (int a=0;a<4;++a) {
            domain[a]=ubo.w2l0[a]; domain[4+a]=ubo.w2l1[a];
            domain[8+a]=ubo.w2l2[a]; domain[12+a]=ubo.w2l3[a];
        }
        std::copy_n(ubo.extents,3,domain.begin()+16);
        domain[19] = ubo.open_flags;
        domain[20] = ubo.source_wind[3];
    }
    // Advection and pressure preserve the boundary channel. Only reuse it for the same
    // immutable set of stationary shapes, with the same grid transform and boundary mode.
    const bool reuse_boundary = snapshot && domain == static_collision_domain &&
        !static_collision_snapshot.is_empty() && UtilityFunctions::is_same(cols, static_collision_snapshot);
    bool cache_boundary = reuse_boundary;
    if (reuse_boundary) {
        ubo.collider_meta[0] = cols.size();
        ubo.collider_meta[2] = 1;
        std::copy_n(static_collision_min,4,ubo.collider_min);
        std::copy_n(static_collision_max,4,ubo.collider_max);
    } else if (!cols.is_empty()) {
        bool stationary = true;
        std::vector<GasCollider> shapes;
        std::vector<AABB> shape_bounds;
        bool indexed_shapes = cols.size() > 8;
        for (int i=0; !indexed_shapes && i<cols.size(); ++i) {
            if (cols[i].get_type()==Variant::DICTIONARY && Dictionary(cols[i]).has("mesh_mask")) indexed_shapes = true;
        }
        std::vector<PackedByteArray> masks;
        std::unordered_map<const uint8_t*, uint32_t> mask_offsets;
        uint32_t mask_words=0;
        if (indexed_shapes) {
            shapes.reserve(cols.size());
            shape_bounds.reserve(cols.size());
        }
        int written = 0;
        for (int i = 0; i < cols.size(); ++i) {
            if (cols[i].get_type() != Variant::DICTIONARY) continue;
            Dictionary c = cols[i];
            Vector3 pos = c.get("position", Vector3());
            if (bool(c.get("world_space", false))) {
                pos = Vector3(
                    pos.x * ubo.w2l0[0] + pos.y * ubo.w2l1[0] + pos.z * ubo.w2l2[0] + ubo.w2l3[0],
                    pos.x * ubo.w2l0[1] + pos.y * ubo.w2l1[1] + pos.z * ubo.w2l2[1] + ubo.w2l3[1],
                    pos.x * ubo.w2l0[2] + pos.y * ubo.w2l1[2] + pos.z * ubo.w2l2[2] + ubo.w2l3[2]);
            }
            String ctype = String(c.get("type", "sphere")).to_lower();
            float rad = float(double(c.get("radius", 10.0)));
            Vector3 ext = c.get("extents", Vector3(10.0f, 10.0f, 10.0f));
            Vector3 vel = c.get("velocity", Vector3());
            stationary = stationary && vel == Vector3();
            GasCollider row{};
            for (int a=0;a<3;++a) {
                row.position_radius[a] = pos[a];
                row.extents_type[a] = ext[a];
                row.velocity[a] = vel[a];
            }
            row.position_radius[3] = rad;
            row.extents_type[3] = ctype == "box" ? 1.f : 0.f;
            Vector3 bounds = ctype == "box" ? ext : Vector3(rad,rad,rad);
            if (c.has("shape_basis")) {
                const Basis to_shape = c["shape_basis"];
                if (to_shape.determinant() == 0) continue;
                const Basis gradient = c.get("velocity_gradient",Basis(Vector3(),Vector3(),Vector3()));
                stationary = stationary && gradient == Basis(Vector3(),Vector3(),Vector3());
                row.extents_type[3] = ctype == "capsule" ? 4.f : (ctype == "box" ? 3.f : 2.f);
                if (ctype == "mesh") {
                    Vector3i dims = c.get("mesh_dims",Vector3i());
                    PackedByteArray mask = c.get("mesh_mask",PackedByteArray());
                    if (!indexed_shapes || dims.x<1 || dims.y<1 || dims.z<1 || dims.x>160 || dims.y>160 || dims.z>160 ||
                        mask.size()!=16*((dims.x*dims.y*dims.z+127)/128) || ext.x<=0 || ext.y<=0 || ext.z<=0) continue;
                    const auto inserted=mask_offsets.emplace(mask.ptr(),mask_words);
                    if (inserted.second) {
                        masks.push_back(mask);
                        mask_words+=uint32_t(mask.size()/4);
                    }
                    memcpy(&row.velocity[3], &inserted.first->second, sizeof(uint32_t));
                    for(int a=0; a<3; ++a) row.to_shape[a][3]=float(dims[a]);
                    row.extents_type[3]=5.f;
                    bounds=ext;
                }
                if (ctype == "capsule") bounds.y += ext.y;
                const Basis to_grid = to_shape.inverse();
                Vector3 world_bounds;
                for (int a=0;a<3;++a) {
                    world_bounds[a] = to_grid[a].abs().dot(bounds);
                    for (int b=0;b<3;++b) {
                        row.to_shape[a][b] = to_shape[a][b];
                        row.velocity_gradient[a][b] = gradient[a][b];
                    }
                }
                bounds=world_bounds;
            }
            if (written < 8) {
                memcpy(ubo.col_pos_rad[written],row.position_radius,sizeof(row.position_radius));
                memcpy(ubo.col_ext_type[written],row.extents_type,sizeof(row.extents_type));
                memcpy(ubo.col_vel[written],row.velocity,sizeof(row.velocity));
                memcpy(ubo.collider_to_shape[written],row.to_shape,sizeof(row.to_shape));
                memcpy(ubo.collider_velocity_gradient[written],row.velocity_gradient,sizeof(row.velocity_gradient));
            }
            if (indexed_shapes) {
                shapes.push_back(row);
                shape_bounds.emplace_back(pos - bounds, 2.f * bounds);
            }
            for (int a=0;a<3;++a) {
                const float lo=pos[a]-bounds[a], hi=pos[a]+bounds[a];
                ubo.collider_min[a]=written ? std::min(ubo.collider_min[a],lo) : lo;
                ubo.collider_max[a]=written ? std::max(ubo.collider_max[a],hi) : hi;
            }
            ++written;
        }
        ubo.collider_meta[0] = written;
        if (written && indexed_shapes) {
            const bool matched = density_only && scalar_size == sim_size;
            Pass &indexed = p_pre_indexed[matched];
            if (!indexed.pipeline.is_valid()) {
                String err = build_pass(rd, indexed, make_pre_sim_glsl(matched, true));
                if (!err.is_empty()) return err;
            }
            String err = collider_index.prepare(rd, indexed.shader, matched, shapes, shape_bounds, masks);
            if (!err.is_empty()) return err;
            ubo.collider_meta[1] = 2 * written - 1;
            cache_boundary = snapshot && stationary && written == cols.size();
            if (cache_boundary) {
                static_collision_domain = domain;
                std::copy_n(ubo.collider_min,4,static_collision_min);
                std::copy_n(ubo.collider_max,4,static_collision_max);
            }
        }
    }

    PackedByteArray ubo_bytes;
    ubo_bytes.resize(sizeof(Gas3DFrameUBO));
    std::memcpy(ubo_bytes.ptrw(), &ubo, sizeof(Gas3DFrameUBO));
    rd->buffer_update(frame_ubo, 0, sizeof(Gas3DFrameUBO), ubo_bytes);

    bool use_gpu_scatter = false;
    RID active_gpu_src_set;
    if (gpu_src.is_valid() && gpu_src_upper > 0) {
        RID p_rid = gpu_src->get_current_particles_rid_rt();
        RID s_rid = gpu_src->get_state_rid_rt();
        if (p_rid.is_valid() && s_rid.is_valid()) {
            int hit = -1;
            for (int k = 0; k < 2; ++k) {
                if (gpu_src_part_rid[k] == p_rid && gpu_src_state_rid[k] == s_rid &&
                    gpu_src_set[k].is_valid() && rd->uniform_set_is_valid(gpu_src_set[k])) {
                    hit = k;
                    break;
                }
            }
            if (hit < 0) {
                hit = gpu_src_evict_cursor & 1;
                gpu_src_evict_cursor = (gpu_src_evict_cursor + 1) & 1;
                if (gpu_src_set[hit].is_valid() && rd->uniform_set_is_valid(gpu_src_set[hit]))
                    rd->free_rid(gpu_src_set[hit]);
                TypedArray<RDUniform> u;
                u.append(u_ssbo(0, p_rid));
                u.append(u_ssbo(1, s_rid));
                gpu_src_set[hit] = rd->uniform_set_create(u, p_scatter_gpu.shader, 1);
                gpu_src_part_rid[hit] = p_rid;
                gpu_src_state_rid[hit] = s_rid;
            }
            active_gpu_src_set = gpu_src_set[hit];
            use_gpu_scatter = active_gpu_src_set.is_valid();
        }
    } else if (particle_count > 0) {
        if (particles_bytes.size() > particle_bytes || !particle_set.is_valid()) {
            if (particle_set.is_valid() && rd->uniform_set_is_valid(particle_set)) rd->free_rid(particle_set);
            particle_set = RID();
            if (particle_buf.is_valid()) rd->free_rid(particle_buf);
            particle_bytes = std::max<int64_t>(particles_bytes.size(), std::max<int64_t>(4096, particle_bytes + particle_bytes / 2));
            particle_buf = rd->storage_buffer_create(particle_bytes);
            TypedArray<RDUniform> u;
            u.append(u_ssbo(0, particle_buf));
            particle_set = rd->uniform_set_create(u, p_scatter.shader, 1);
        }
        rd->buffer_update(particle_buf, 0, particles_bytes.size(), particles_bytes);
    }

    int pressure_iters = std::clamp<int>(int(std::round(dict_float(params, "Emitter.OVERRIDE.PressureSolveIterations", 10.0f))), 1, 64);

    auto groups = [](Vector3i s) { return Vector3i((s.x + 7) / 8, (s.y + 3) / 4, (s.z + 1) / 2); };
    Vector3i g_sc = groups(scalar_size);
    Vector3i g_sim = groups(sim_size);
    Vector3i g_sim_rb = groups(Vector3i((sim_size.x + 1) / 2, sim_size.y, sim_size.z));
    Vector3i g_lgt = groups(light_size);
    bool do_lighting = !density_only && !has_volume_carrier && ubo.turb2_bias[3] >= 0.5f;
    if (!do_lighting && !density_only && !has_volume_carrier && light_has_data) {
        rd->texture_clear(light_img, Color(0, 0, 0, 0), 0, 1, 0, 1);
        light_has_data = false;
    }

    // Optional synchronous diagnostics for paired FP16 grids only. No
    // readback or compute-list splits in ordinary simulation.
    const int trace_tick = int(frame_data.get("trace_channels", 0));
    const bool trace = trace_tick > 0 && paired_source && !local;
    auto trace_channels = [&](const char *phase) {
        for (int i = 0; i < (has_color ? 4 : 2); ++i) {
            RID target = i == 3 ? color_rt : i == 2 ? color_img[scalar_idx] : i ? vel_img[vel_idx] : scalar_img[scalar_idx];
            PackedByteArray bytes = rd->texture_get_data(target, 0);
            for (int channel = 0; channel < (i >= 2 ? 4 : i ? 3 : 2); ++channel) {
                int count = 0;
                double sum = 0, peak = 0;
                for (int64_t j = 2 * channel; j + 1 < bytes.size(); j += 8) {
                    double magnitude = std::abs(double(bytes.decode_half(j)));
                    count += magnitude > 0;
                    sum += magnitude;
                    peak = std::max(peak, magnitude);
                }
                UtilityFunctions::print("GridChannels ", trace_tick, " ", String(phase), " ",
                                        i == 3 ? "ColorRT" : i == 2 ? "color" : i ? "velocity" : "scalar", " ", channel, " ", count, " ", sum, " ", peak);
            }
        }
    };
    if (trace) trace_channels("pre");
    int64_t list = rd->compute_list_begin();

    // 1. Particle Scatter -> Raster SSBO (Zero-copy GPU SSBO path OR CPU-packed path)
    if (use_gpu_scatter || particle_count > 0) {
        const Pass &pass = use_gpu_scatter ? p_scatter_gpu : p_scatter;
        const int groups_x = ((use_gpu_scatter ? gpu_src_upper : particle_count) + 63) / 64;
        rd->compute_list_bind_compute_pipeline(list, pass.pipeline);
        rd->compute_list_bind_uniform_set(list, pass.sets[0], 0);
        rd->compute_list_bind_uniform_set(list, use_gpu_scatter ? active_gpu_src_set : particle_set, 1);
        rd->compute_list_dispatch(list, groups_x, 1, 1);
        rd->compute_list_add_barrier(list);
        if (density_only || paired_source) {
            const Pass &publish = use_gpu_scatter ? p_publish_gpu : p_publish;
            rd->compute_list_bind_compute_pipeline(list, publish.pipeline);
            rd->compute_list_bind_uniform_set(list, publish.sets[0], 0);
            rd->compute_list_bind_uniform_set(list, use_gpu_scatter ? active_gpu_src_set : particle_set, 1);
            rd->compute_list_dispatch(list, groups_x, 1, 1);
            rd->compute_list_add_barrier(list);
        }
    }

    // The source pass consumes and clears the owner words. Only stall for an explicit trace.
    if (trace && ubo.source_color[0] >= 0) {
        rd->compute_list_end();
        const int cells = scalar_size.x * scalar_size.y * scalar_size.z;
        const PackedByteArray words = rd->buffer_get_data(raster_accum_buf, 4 * ubo.source_color[1], 12 * cells);
        if (words.size() == 12 * cells) {
            for (int start = 0; start < cells; start += 8192) {
                PackedByteArray mask;
                mask.resize(1024);
                mask.fill(0);
                uint8_t *bits = mask.ptrw();
                bool active = false;
                for (int j = 0; j < 8192 && start+j < cells; ++j) {
                    const uint8_t *owner = words.ptr() + 12 * (start+j);
                    if (owner[0] || owner[1] || owner[2] || owner[3]) {
                        bits[j/8] |= uint8_t(1u << (j%8));
                        active = true;
                    }
                }
                if (active)
                    UtilityFunctions::print("GridColorOwners ", trace_tick, " ", start, " ", mask.hex_encode());
            }
            UtilityFunctions::print("GridOwnerCells ", trace_tick, " ", cells);
        }
        list = rd->compute_list_begin();
    }
    // 2. Fused Pre-Sim Velocity (Boundary + Buoyancy + Vorticity + Dual Turbulence + Raster Velocity)
    {
        bool matched = density_only && scalar_size == sim_size;
        const Pass &pre = matched ? p_pre_sim_matched : p_pre_sim;
        const bool indexed = ubo.collider_meta[1] > 0;
        auto dispatch_velocity = [&]() {
            rd->compute_list_bind_compute_pipeline(list, indexed ? p_pre_indexed[matched].pipeline : pre.pipeline);
            rd->compute_list_bind_uniform_set(list, pre.sets[vel_idx * 2 + scalar_idx], 0);
            if (indexed)
                rd->compute_list_bind_uniform_set(list, collider_index.get_set(matched), 1);
            rd->compute_list_dispatch(list, g_sim.x, g_sim.y, matched ? (sim_size.z+3)/4 : g_sim.z);
            rd->compute_list_add_barrier(list);
        };
        // Diagnostic replay writes only the inactive texture and leaves the
        // scatter owner words intact for the actual simulation dispatch.
        if (trace && paired_source) {
            rd->compute_list_end();
            PackedByteArray probe = ubo_bytes;
            probe.encode_s32(offsetof(Gas3DFrameUBO, collider_meta) + 3*sizeof(int32_t), 1);
            rd->buffer_update(frame_ubo, 0, probe.size(), probe);
            list = rd->compute_list_begin();
            dispatch_velocity();
            rd->compute_list_end();
            const PackedByteArray terms = rd->texture_get_data(vel_img[1-vel_idx], 0);
            double sums[4]{};
            for (int64_t offset = 0; offset + 8 <= terms.size(); offset += 8)
                for (int k = 0; k < 4; ++k) sums[k] += terms.decode_half(offset + 2*k);
            UtilityFunctions::print("GridForces ", trace_tick, " ", sums[0], " ", sums[1], " ",
                                    sums[2], " ", sums[3], " ", ubo.vorticity);
            if (trace_tick >= 31 && trace_tick <= 47) {
                probe.encode_s32(offsetof(Gas3DFrameUBO, collider_meta)+3*sizeof(int32_t), 2);
                rd->buffer_update(frame_ubo, 0, probe.size(), probe);
                list = rd->compute_list_begin();
                dispatch_velocity();
                rd->compute_list_end();
                const PackedByteArray fields = rd->texture_get_data(vel_img[1-vel_idx], 0);
                double heat = 0, turbulence = 0, energy = 0;
                int walls = 0, first = -1;
                for (int64_t i=0; i+8<=fields.size(); i+=8) {
                    heat += fields.decode_half(i);
                    walls += fields.decode_half(i+2) != 0.0;
                    double dz = fields.decode_half(i+4);
                    turbulence += dz;
                    energy += std::abs(dz);
                    if (first < 0 && dz != 0.0) first = int(i/8);
                }
                UtilityFunctions::print("GridNoise ", trace_tick," ",ubo.noise_settings[0]," ",
                    ubo.noise_settings[1]," ",heat," ",walls," ",turbulence," ",energy," ",first);
            }
            rd->buffer_update(frame_ubo, 0, ubo_bytes.size(), ubo_bytes);
            list = rd->compute_list_begin();
        }
        dispatch_velocity();
        vel_idx = 1 - vel_idx;
    }

    if (paired_source || (density_only && scalar_size != sim_size)) {
        rd->compute_list_bind_compute_pipeline(list, p_source_scalar.pipeline);
        rd->compute_list_bind_uniform_set(list, p_source_scalar.sets[2*vel_idx+scalar_idx], 0);
        rd->compute_list_dispatch(list, g_sc.x, g_sc.y, g_sc.z);
        rd->compute_list_add_barrier(list);
    }
    if (trace) {
        rd->compute_list_end();
        trace_channels("source");
        list = rd->compute_list_begin();
    }
    // Keep signed transport distinct from absolute channel energy. Pressure is
    // stored in parity order, which does not affect these aggregate diagnostics.
    auto trace_phase = [&](const char *phase, RID texture, int stride, int offset) {
        if (!trace) return;
        rd->compute_list_end();
        const PackedByteArray data = rd->texture_get_data(texture, 0);
        double net = 0.0, total = 0.0, peak = 0.0;
        for (int64_t i = offset; i + stride - offset <= data.size(); i += stride) {
            const double v = stride == 4 ? double(data.decode_float(i)) : double(data.decode_half(i));
            net += v;
            total += std::abs(v);
            peak = std::max(peak, std::abs(v));
        }
        UtilityFunctions::print("GridPhase ", trace_tick, " ", String(phase), " ", net, " ", total, " ", peak);
        list = rd->compute_list_begin();
    };
    // The fused pre-simulation pass includes buoyancy, curl and velocity sourcing.
    trace_phase("sourced_velocity_z", vel_img[vel_idx], 8, 4);
    // 3. Advect Velocity
    {
        auto advect = [&]() {
            rd->compute_list_bind_compute_pipeline(list, p_advect_vel.pipeline);
            rd->compute_list_bind_uniform_set(list, p_advect_vel.sets[vel_idx], 0);
            rd->compute_list_dispatch(list, g_sim.x, (sim_size.y + advection_group_height - 1) / advection_group_height, (sim_size.z + 3) / 4);
            rd->compute_list_add_barrier(list);
        };
        if (trace && paired_source && trace_tick >= 31 && trace_tick <= 47) {
            rd->compute_list_end();
            PackedByteArray probe = ubo_bytes;
            probe.encode_s32(offsetof(Gas3DFrameUBO, collider_meta)+3*sizeof(int32_t), 3);
            rd->buffer_update(frame_ubo, 0, probe.size(), probe);
            list = rd->compute_list_begin();
            advect();
            rd->compute_list_end();
            const PackedByteArray departure = rd->texture_get_data(vel_img[1-vel_idx], 0);
            const PackedByteArray velocity = rd->texture_get_data(vel_img[vel_idx], 0);
            double max_delta = 0.0;
            int outside = 0, changed = 0;
            const int dims[] = {sim_size.x, sim_size.y, sim_size.z};
            for (int i=0; i<departure.size()/8; ++i) {
                int index = i;
                outside += departure.decode_half(i*8+6) != 0.0;
                double largest = 0.0;
                for (int axis=0; axis<3; ++axis) {
                    const double vel = velocity.decode_half(i*8+axis*2);
                    const double expected = (index%dims[axis] - vel*ubo.dt/ubo.dx + 0.5) / dims[axis];
                    largest = std::max(largest, std::abs(departure.decode_half(i*8+axis*2) - expected));
                    index /= dims[axis];
                }
                max_delta = std::max(max_delta,largest);
                changed += largest > 0.0005;
            }
            UtilityFunctions::print("GridDeparture ", trace_tick," ",outside," ",changed," ",max_delta," ",ubo.source_modes[3]);
            probe.encode_s32(offsetof(Gas3DFrameUBO, collider_meta)+3*sizeof(int32_t), 4);
            probe.encode_s32(offsetof(Gas3DFrameUBO, source_modes)+3*sizeof(int32_t), 1);
            rd->buffer_update(frame_ubo, 0, probe.size(), probe);
            list = rd->compute_list_begin();
            advect();
            rd->compute_list_end();
            const PackedByteArray samples = rd->texture_get_data(vel_img[1-vel_idx], 0);
            double net_z = 0.0, max_diff = 0.0;
            int different = 0;
            for (int i = 0; i < samples.size()/8; ++i) {
                const double delta = samples.decode_half(i*8+4);
                net_z += delta;
                max_diff = std::max(max_diff, std::abs(delta));
                different += delta != 0.0;
            }
            UtilityFunctions::print("GridSampler ",trace_tick," ",different," ",net_z," ",max_diff);
            if (trace_tick == 31) {
                probe.encode_s32(offsetof(Gas3DFrameUBO, collider_meta)+3*sizeof(int32_t), 5);
                rd->buffer_update(frame_ubo, 0, probe.size(), probe);
                list = rd->compute_list_begin();
                advect();
                rd->compute_list_end();
                const PackedByteArray raw = rd->texture_get_data(vel_img[1-vel_idx], 0);
                probe.encode_s32(offsetof(Gas3DFrameUBO, collider_meta)+3*sizeof(int32_t), 0);
                rd->buffer_update(frame_ubo, 0, probe.size(), probe);
                list = rd->compute_list_begin();
                advect();
                rd->compute_list_end();
                const PackedByteArray limited = rd->texture_get_data(vel_img[1-vel_idx], 0);
                int first = -1, changed_z = 0;
                for (int i = 0; i < raw.size()/8; ++i) {
                    if (raw.decode_half(i*8+4) == limited.decode_half(i*8+4)) continue;
                    if (first == -1) first = i;
                    ++changed_z;
                }
                if (first >= 0)
                    UtilityFunctions::print("GridLimiter ",trace_tick," ",changed_z," ",first," ",
                        raw.decode_half(first*8+4)," ",limited.decode_half(first*8+4)," ",ubo.vel_diss);
            }
            rd->buffer_update(frame_ubo, 0, ubo_bytes.size(), ubo_bytes);
            list = rd->compute_list_begin();
        }
        advect();
        vel_idx = 1 - vel_idx;
    }

    trace_phase("advect_velocity_z", vel_img[vel_idx], 8, 4);
    // 4. Compute Divergence
    {
        rd->compute_list_bind_compute_pipeline(list, p_divergence.pipeline);
        rd->compute_list_bind_uniform_set(list, p_divergence.sets[vel_idx], 0);
        rd->compute_list_dispatch(list, g_sim.x, g_sim.y, g_sim.z);
        rd->compute_list_add_barrier(list);
    }

    // Reconstruct the pressure equation on interior cells from the actual
    // parity-packed solver inputs. Exclude walls, which use a different divisor.
    const bool trace_pressure = trace && paired_source && compact_pressure && (trace_tick == 47 || trace_tick == 72);
    auto trace_sweep = [&](int iteration) {
        rd->compute_list_end();
        const PackedByteArray press = rd->texture_get_data(press_img, 0);
        const PackedByteArray rhs = rd->texture_get_data(pressure_rhs, 0);
        // Optional raw parity-packed sweeps for replaying a cell against the
        // matching six pre-projection faces. The RHS and velocity are immutable
        // during SOR. Read velocity only once and never on the normal tick path.
        const String trace_dir = OS::get_singleton()->get_environment("NB_GRID_SWEEP_DIRECTORY");
        if (!trace_dir.is_empty() && trace_dir.is_absolute_path()) {
            const String prefix = String::num_int64(trace_tick) + "_";
            auto snapshot = [&](const String &channel, const PackedByteArray &data) {
                const String dest = trace_dir.path_join(prefix + channel + ".bin");
                if (FileAccess::file_exists(dest)) return;
                Ref<FileAccess> file = FileAccess::open(dest, FileAccess::WRITE);
                if (file.is_valid()) file->store_buffer(data);
                else UtilityFunctions::push_warning("Cannot write pressure trace ", dest);
            };
            if (iteration == 0) {
                snapshot("velocity", rd->texture_get_data(vel_img[vel_idx], 0));
                snapshot("rhs", rhs);
                UtilityFunctions::print("GridSweepInput ", trace_tick, " ", sim_size, " ", ubo.dx, " ", ubo.dt);
            }
            snapshot("pressure_" + String::num_int64(iteration), press);
        }
        const int width = (sim_size.x+1)/2;
        auto address = [&](int x, int y, int z) {
            return 4*((z*sim_size.y+y)*width*2 + ((x+y+z)&1)*width + x/2);
        };
        int walls = 0, full = 0;
        double active = 0, opposite = 0;
        double div_abs = 0, residual = 0, peak = 0;
        int count = 0;
        for (int z=1; z<sim_size.z-1; ++z)
            for (int y=1; y<sim_size.y-1; ++y)
                for (int x=1; x<sim_size.x-1; ++x) {
                    const int i = address(x,y,z);
                    const uint32_t word = rhs.decode_u32(i);
                    if ((word & 0xfff80000u) != 0x7fc00000u) { ++full; continue; }
                    if (((word >> 16) & 7u) != 6u) { ++walls; continue; }
                    const double divergence = rhs.decode_half(i);
                    const double lap = press.decode_float(address(x-1,y,z)) + press.decode_float(address(x+1,y,z))
                        + press.decode_float(address(x,y-1,z)) + press.decode_float(address(x,y+1,z))
                        + press.decode_float(address(x,y,z-1)) + press.decode_float(address(x,y,z+1))
                        - 6.0*press.decode_float(i);
                    const double e = std::abs(divergence - lap*ubo.dt/(ubo.dx*ubo.dx));
                    div_abs += std::abs(divergence);
                    residual += e;
                    if (((x+y+z)&1) == (iteration&1)) active += e;
                    else opposite += e;
                    peak = std::max(peak,e);
                    ++count;
                }
        UtilityFunctions::print("GridSweep ",trace_tick," ",iteration," ",pressure_iters," ",ubo.relaxation,
                " ",count," ",walls," ",full," ",active," ",opposite," ",peak);
        if (iteration+1 == pressure_iters)
            UtilityFunctions::print("GridResidual ",trace_tick," ",count," ",div_abs," ",residual," ",peak," ",pressure_iters);
        list = rd->compute_list_begin();
    };
    // Divergence writes the first parity. Only diagnostics force a readback.
    if (trace_pressure) trace_sweep(0);
    // 5. In-Place Red-Black SOR Pressure Solve (half-width X dispatch: 0% divergence, 2x fewer threads!)
    {
        for (int it = 1; it < pressure_iters; ++it) {
            Pass &pp = (it & 1) ? p_pressure_odd : p_pressure_even;
            rd->compute_list_bind_compute_pipeline(list, pp.pipeline);
            rd->compute_list_bind_uniform_set(list, pp.sets[vel_idx], 0);
            rd->compute_list_dispatch(list, g_sim_rb.x, g_sim_rb.y, g_sim_rb.z);
            rd->compute_list_add_barrier(list);
            if (trace_pressure) trace_sweep(it);
        }
    }

    trace_phase("pressure", press_img, 4, 0);

    // 6. Project Pressure + Velocity Dissipation (and overlap 7. Half-Res Lighting without extra barrier!)
    {
        rd->compute_list_bind_compute_pipeline(list, p_project.pipeline);
        rd->compute_list_bind_uniform_set(list, p_project.sets[vel_idx], 0);
        rd->compute_list_dispatch(list, g_sim.x, g_sim.y, g_sim.z);
        vel_idx = 1 - vel_idx;
    }

    // 7. Bake Dual Directional Lights (skip dispatch completely when disabled!)
    if (do_lighting) {
        rd->compute_list_bind_compute_pipeline(list, p_lighting.pipeline);
        rd->compute_list_bind_uniform_set(list, p_lighting.sets[scalar_idx], 0);
        rd->compute_list_dispatch(list, g_lgt.x, g_lgt.y, g_lgt.z);
        light_has_data = true;
    }
    rd->compute_list_add_barrier(list);

    trace_phase("project_velocity_z", vel_img[vel_idx], 8, 4);
    // 8. Fused Advect Scalars + Raster Scalar Sourcing + Dissipation + Lighting Resample + SimRT Publish
    {
        rd->compute_list_bind_compute_pipeline(list, p_advect_publish.pipeline);
        rd->compute_list_bind_uniform_set(list, p_advect_publish.sets[vel_idx * 2 + scalar_idx], 0);
        rd->compute_list_dispatch(list, g_sc.x, (scalar_size.y + advection_group_height - 1) / advection_group_height, (scalar_size.z + 3) / 4);
        rd->compute_list_add_barrier(list);
        scalar_idx = 1 - scalar_idx;
        if (has_color && !paired_source && color_tex.is_valid())
            color_tex->set_texture_rd_rid(color_img[scalar_idx]);
    }
    if (density_only || has_volume_carrier) {
        Vector3i bricks((scalar_size.x + 7) / 8, (scalar_size.y + 7) / 8, (scalar_size.z + 7) / 8);
        rd->compute_list_bind_compute_pipeline(list, p_occupancy.pipeline);
        rd->compute_list_bind_uniform_set(list, p_occupancy.sets[0], 0);
        rd->compute_list_dispatch(list, bricks.x, bricks.y, bricks.z);
        rd->compute_list_add_barrier(list);
        rd->compute_list_bind_compute_pipeline(list, p_occupancy_bounds.pipeline);
        rd->compute_list_bind_uniform_set(list, p_occupancy_bounds.sets[0], 0);
        rd->compute_list_dispatch(list, 1, 1, 1);
        rd->compute_list_add_barrier(list);
        rd->compute_list_bind_compute_pipeline(list, p_density_lighting.pipeline);
        rd->compute_list_bind_uniform_set(list, p_density_lighting.sets[0], 0);
        rd->compute_list_dispatch(list, g_lgt.x, g_lgt.y, g_lgt.z);
        light_has_data = true;
    }

    rd->compute_list_end();
    if (local) {
        rd->submit();
        rd->sync();
    }
    // Publish only after the lighting dispatch for this exact scalar generation.
    if (incident_cache && sim_rt_tex.is_valid()) {
        Dictionary light;
        if (inscattering_tex.is_valid() && sl_var.get_type() == Variant::DICTIONARY) {
            light["texture"] = inscattering_tex;
            light["generation"] = sim_rt_tex->get_meta("_nb_grid_generation", -1);
            light["pre_exposure"] = 1.0; // Scene lights are linear and unexposed.
        }
        sim_rt_tex->set_meta("_nb_incident_lighting", light);
    }
    if (trace) trace_channels("advected");
    static_collision_snapshot = cache_boundary ? cols : Array();
    first_tick = false;
    return "";
}

void Gas3DExecution::align_lighting(RenderingDevice *rd, const Transform3D &box, const Transform3D &field) {
    if (!rd || !initialized || !incident_cache || sim_rt_tex.is_null() || !light_has_data ||
        !p_density_lighting.sets[0].is_valid())
        return;
    const int64_t generation = sim_rt_tex->get_meta("_nb_grid_generation", -1);
    if (generation < 0 || (generation == lighting_generation && box == lighting_box && field == lighting_field))
        return;
    // The component's bounds are finalized after all simulation stages. Only
    // re-evaluate incident lighting, preserving both the scalar and color grids.
    float domain[6][4] = {};
    const Vector3 size = box.basis.get_scale().abs();
    for (int i = 0; i < 3; ++i) {
        domain[0][i] = size[i];
        domain[1][i] = box.origin[i];
        for (int j = 0; j < 3; ++j)
            domain[j + 2][i] = field.basis.get_column(j)[i];
        domain[5][i] = field.origin[i];
    }
    domain[0][3] = 1.0f;
    PackedByteArray data;
    data.resize(sizeof(domain));
    std::memcpy(data.ptrw(), domain, sizeof(domain));
    rd->buffer_update(frame_ubo, offsetof(Gas3DFrameUBO, cache_domain), sizeof(domain), data);
    const int64_t list = rd->compute_list_begin();
    rd->compute_list_bind_compute_pipeline(list, p_density_lighting.pipeline);
    rd->compute_list_bind_uniform_set(list, p_density_lighting.sets[0], 0);
    rd->compute_list_dispatch(list, (light_size.x + 7) / 8, (light_size.y + 3) / 4, (light_size.z + 1) / 2);
    rd->compute_list_end();
    lighting_generation = generation;
    lighting_box = box;
    lighting_field = field;
}

Dictionary Gas3DExecution::textures() const {
    Dictionary out;
    if (sim_rt_tex.is_valid()) {
        out[rt_name] = sim_rt_tex;
        if (!emitter_name.is_empty() && rt_name.begins_with("Emitter."))
            out[emitter_name + String(".") + rt_name.substr(8)] = sim_rt_tex;
        if ((density_only || has_volume_carrier) && occupancy_tex.is_valid())
            out["Emitter.DensityOccupancy"] = occupancy_tex;
        if ((density_only || has_volume_carrier) && inscattering_tex.is_valid())
            out["Emitter.InscatteringVolume"] = inscattering_tex;
        if (has_color && color_tex.is_valid()) {
            out["Emitter.ColorVolume"] = color_tex;
            out["Emitter.ColorRT"] = color_tex;
            if (!emitter_name.is_empty())
                out[emitter_name + String(".ColorRT")] = color_tex;
        }
    }
    return out;
}

void Gas3DExecution::clear(RenderingDevice *rd) {
    if (!rd)
        return;
    collider_index.clear(rd);
    for (Pass &p : p_pre_indexed) free_pass(rd, p);
    free_grids(rd);
    for (Pass *p : {&p_scatter, &p_scatter_gpu, &p_publish, &p_publish_gpu, &p_source_scalar, &p_pre_sim, &p_advect_vel, &p_divergence,
                    &p_pressure_even, &p_pressure_odd, &p_project, &p_lighting, &p_density_lighting, &p_occupancy, &p_occupancy_bounds, &p_pre_sim_matched, &p_advect_publish}) {
        free_pass(rd, *p);
    }
    for (int i = 0; i < 2; ++i) {
        if (gpu_src_set[i].is_valid()) {
            if (rd->uniform_set_is_valid(gpu_src_set[i])) rd->free_rid(gpu_src_set[i]);
            gpu_src_set[i] = RID();
        }
        gpu_src_part_rid[i] = RID();
        gpu_src_state_rid[i] = RID();
    }
    if (particle_set.is_valid()) {
        if (rd->uniform_set_is_valid(particle_set)) rd->free_rid(particle_set);
        particle_set = RID();
    }
    if (particle_buf.is_valid()) { rd->free_rid(particle_buf); particle_buf = RID(); }
    if (frame_ubo.is_valid()) { rd->free_rid(frame_ubo); frame_ubo = RID(); }
    if (spot_proj_img.is_valid()) { rd->free_rid(spot_proj_img); spot_proj_img = RID(); }
    if (default_white_2d.is_valid()) { rd->free_rid(default_white_2d); default_white_2d = RID(); }
    if (noise_lattice.is_valid()) { rd->free_rid(noise_lattice); noise_lattice = RID(); }
    if (sampler.is_valid()) { rd->free_rid(sampler); sampler = RID(); }
    spot_proj_id = 0;
    has_prev_w2l3 = false;
    particle_bytes = 0;
    initialized = false;
    first_tick = true;
}

} // namespace godot::nbgrid
