#include "grid_flip.h"
#include "builtin_compute.h"
#include "gpu_backend.h"
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_texture_view.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace godot::nbflip {
namespace {
const char *raster_source = R"GLSL(#version 450
layout(local_size_x=64) in;
struct Particle { vec4 position, velocity; };
layout(set=0,binding=0,std430) readonly buffer Particles { Particle p[]; };
layout(set=0,binding=1,std430) buffer Raster { int packed[]; };
layout(set=0,binding=2,std430) buffer DirtyBlocks { uint d[]; } curr_dirty;
layout(set=0,binding=3,std430) buffer AnyActive { uint v[8]; } any_act;
layout(push_constant,std430) uniform Params {
    vec4 lower, inverse_extent;
    ivec4 size_count;
    vec4 settings;      // x=radius_cm, y=band_cm, z=cell_max_cm, w=precision
    ivec4 clear_value;  // x=reset_int, y=smooth_radius
    vec4 cell_cm;       // xyz=per-axis voxel size in cm, w=0
} pc;
void main() {
    int i = int(gl_GlobalInvocationID.x);
    if (i >= pc.size_count.w) return;
    vec4 pos4 = p[i].position;
    if (pos4.w <= 0.0) return;
    ivec3 size = pc.size_count.xyz;
    vec3 vox_cm = max(pc.cell_cm.xyz, vec3(1e-4));
    vec3 center = (pos4.xyz - pc.lower.xyz) * pc.inverse_extent.xyz * vec3(size) - 0.5;
    float radius_cm = pc.settings.x;
    float band_cm = pc.settings.y;
    float limit_cm = radius_cm + band_cm;
    vec3 reach_idx = vec3(limit_cm) / vox_cm;
    if (any(lessThan(center + reach_idx, vec3(0.0))) || any(greaterThan(center - reach_idx, vec3(size - 1)))) return;
    ivec3 start = max(ivec3(ceil(center - reach_idx)), ivec3(0));
    ivec3 end = min(ivec3(floor(center + reach_idx)), size - 1);
    float lim_sq = limit_cm * limit_cm;
    bool wrote_any = false;
    for (int z = start.z; z <= end.z; ++z) {
        float dz_cm = (float(z) - center.z) * vox_cm.z;
        for (int y = start.y; y <= end.y; ++y) {
            float dy_cm = (float(y) - center.y) * vox_cm.y;
            float yz_sq = dy_cm * dy_cm + dz_cm * dz_cm;
            if (yz_sq > lim_sq) continue;
            float rx_idx = sqrt(max(0.0, lim_sq - yz_sq)) / vox_cm.x;
            int x0 = max(start.x, int(ceil(center.x - rx_idx)));
            int x1 = min(end.x, int(floor(center.x + rx_idx)));
            int base = size.x * (y + size.y * z);
            for (int x = x0; x <= x1; ++x) {
                float dx_cm = (float(x) - center.x) * vox_cm.x;
                float dist_cm = sqrt(dx_cm * dx_cm + yz_sq) - radius_cm;
                if (abs(dist_cm) > band_cm) continue;
                wrote_any = true;
                int value = int(dist_cm * pc.settings.w);
                int cand = pc.clear_value.x - value;
                if (cand > packed[base + x]) {
                    atomicMax(packed[base + x], cand);
                }
            }
        }
    }
    if (wrote_any) {
        if (any_act.v[0] == 0u) {
            atomicOr(any_act.v[0], 1u);
        }
        int r2 = max(pc.clear_value.y * 2, 2);
        ivec3 b0 = max(start - ivec3(r2), ivec3(0)) / ivec3(8, 4, 4);
        ivec3 b1 = min(end + ivec3(r2), size - ivec3(1)) / ivec3(8, 4, 4);
        uint imx = 65535u - uint(b0.x); if (imx > any_act.v[1]) atomicMax(any_act.v[1], imx);
        uint imy = 65535u - uint(b0.y); if (imy > any_act.v[2]) atomicMax(any_act.v[2], imy);
        uint imz = 65535u - uint(b0.z); if (imz > any_act.v[3]) atomicMax(any_act.v[3], imz);
        uint mx1 = uint(b1.x) + 1u; if (mx1 > any_act.v[4]) atomicMax(any_act.v[4], mx1);
        uint my1 = uint(b1.y) + 1u; if (my1 > any_act.v[5]) atomicMax(any_act.v[5], my1);
        uint mz1 = uint(b1.z) + 1u; if (mz1 > any_act.v[6]) atomicMax(any_act.v[6], mz1);
        int sb_nx = (size.x + 7) >> 3;
        int sb_ny = (size.y + 3) >> 2;
        for (int bz = b0.z; bz <= b1.z; ++bz) {
            for (int by = b0.y; by <= b1.y; ++by) {
                for (int bx = b0.x; bx <= b1.x; ++bx) {
                    int b_idx = bx + sb_nx * (by + sb_ny * bz);
                    if (curr_dirty.d[b_idx] == 0u) {
                        atomicOr(curr_dirty.d[b_idx], 1u);
                    }
                }
            }
        }
    }
}
)GLSL";

const char *coarse_sdf_source = R"GLSL(#version 450
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=0,binding=0,r16f) uniform readonly image3D fine_sdf;
layout(set=0,binding=1,rgba16f) uniform image3D coarse_sdf;
layout(set=0,binding=2,std430) readonly buffer CurrDirty { uint d[]; } curr_dirty;
layout(set=0,binding=3,std430) readonly buffer PrevDirty { uint d[]; } prev_dirty;
layout(set=0,binding=4,std430) readonly buffer AnyActive { uint v[8]; } any_act;
layout(push_constant,std430) uniform Params {
    ivec4 fsize;
    ivec4 csize;
} pc;
shared float s_mn[64];
shared float s_mx[64];
void main() {
    ivec3 c = ivec3(gl_WorkGroupID.xyz);
    if (any(greaterThanEqual(c, pc.csize.xyz))) return;
    uint tid = gl_LocalInvocationIndex;
    int sb_nx = (pc.fsize.x + 7) >> 3;
    int sb_ny = (pc.fsize.y + 3) >> 2;
    int swg_idx = (c.x >> 1) + sb_nx * (c.y + sb_ny * c.z);
    float act_flag = any_act.v[0] != 0u ? 1.0 : 0.0;
    vec2 meta_ba = vec2(act_flag, 0.0);
    if (c.y == 0 && c.z == 0 && c.x < 4) {
        if (act_flag > 0.5 && any_act.v[4] > 0u) {
            ivec3 b0_min = ivec3(65535) - ivec3(int(any_act.v[1]), int(any_act.v[2]), int(any_act.v[3]));
            ivec3 b1_excl = ivec3(int(any_act.v[4]), int(any_act.v[5]), int(any_act.v[6]));
            vec3 u_min = clamp(vec3((b0_min - ivec3(1)) * ivec3(8, 4, 4)) / vec3(pc.fsize.xyz), vec3(0.0), vec3(1.0));
            vec3 u_max = clamp(vec3((b1_excl + ivec3(1)) * ivec3(8, 4, 4)) / vec3(pc.fsize.xyz), vec3(0.0), vec3(1.0));
            if (c.x == 0) meta_ba = vec2(act_flag, u_min.x);
            else if (c.x == 1) meta_ba = vec2(u_min.y, u_min.z);
            else if (c.x == 2) meta_ba = vec2(u_max.x, u_max.y);
            else meta_ba = vec2(u_max.z, 1.0);
        } else {
            if (c.x == 0) meta_ba = vec2(act_flag, 0.0);
            else if (c.x == 1) meta_ba = vec2(0.0, 0.0);
            else if (c.x == 2) meta_ba = vec2(1.0, 1.0);
            else meta_ba = vec2(1.0, act_flag);
        }
    }
    if ((curr_dirty.d[swg_idx] | prev_dirty.d[swg_idx]) == 0u) {
        if (tid == 0u && c.y == 0 && c.z == 0 && c.x < 4) {
            vec2 keep_rg = imageLoad(coarse_sdf, c).rg;
            imageStore(coarse_sdf, c, vec4(keep_rg, meta_ba));
        }
        return;
    }

    ivec3 q = min(c * 4 + ivec3(gl_LocalInvocationID.xyz), pc.fsize.xyz - ivec3(1));
    float v = imageLoad(fine_sdf, q).r;
    s_mn[tid] = v;
    s_mx[tid] = v;
    barrier();
    for (uint s = 32u; s > 0u; s >>= 1u) {
        if (tid < s) {
            s_mn[tid] = min(s_mn[tid], s_mn[tid + s]);
            s_mx[tid] = max(s_mx[tid], s_mx[tid + s]);
        }
        barrier();
    }
    if (tid == 0u) {
        imageStore(coarse_sdf, c, vec4(s_mn[0], s_mx[0], meta_ba));
    }
}
)GLSL";

const char *smooth_source = R"GLSL(#version 450
layout(local_size_x=8,local_size_y=4,local_size_z=4) in;
layout(set=0,binding=0,std430) buffer Raster { int packed[]; };
layout(set=0,binding=1,r16f) uniform readonly image3D previous_grid;
layout(set=0,binding=2,r16f) uniform writeonly image3D result_grid;
layout(set=0,binding=3,std430) readonly buffer Weights { float weight[]; };
layout(set=0,binding=4,std430) readonly buffer CurrDirty { uint d[]; } curr_dirty;
layout(set=0,binding=5,std430) readonly buffer PrevDirty { uint d[]; } prev_dirty;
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
    ivec3 size=pc.size_radius.xyz;
    ivec3 wg=ivec3(gl_WorkGroupID.xyz);
    int sb_nx=(size.x+7)>>3, sb_ny=(size.y+3)>>2;
    int wg_idx=wg.x+sb_nx*(wg.y+sb_ny*wg.z);
    uint cd=curr_dirty.d[wg_idx];
    if((cd|prev_dirty.d[wg_idx])==0u) return;
    ivec3 p=ivec3(gl_GlobalInvocationID);
    if(any(greaterThanEqual(p,size))) return;
    float value=0.0;
    for(int j=-pc.size_radius.w;j<=pc.size_radius.w;++j) {
        ivec3 q=clamp(p+pc.axis_first.xyz*j,ivec3(0),size-1);
        float sample_value=pc.axis_first.w!=0 ?
            float(pc.clear_value-packed[q.x+size.x*(q.y+size.y*q.z)])/pc.precision_scale : imageLoad(previous_grid,q).r;
        value+=sample_value*half_store(weight[abs(j)]);
    }
    imageStore(result_grid,p,vec4(half_store(value)));
    if(pc.padding.x>0.5 && cd!=0u) {
        packed[p.x+size.x*(p.y+size.y*p.z)]=0;
    }
}
)GLSL";

Ref<RDUniform> bind_resource(int binding, RenderingDevice::UniformType type, RID id) {
    Ref<RDUniform> u;
    u.instantiate(); u->set_binding(binding); u->set_uniform_type(type); u->add_id(id);
    return u;
}

float half_to_float(uint16_t h) {
    uint32_t sign = uint32_t(h & 0x8000u) << 16;
    uint32_t exp = (h >> 10) & 0x1fu;
    uint32_t mant = h & 0x03ffu;
    uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            exp = 1;
            while ((mant & 0x0400u) == 0) {
                mant <<= 1;
                --exp;
            }
            mant &= 0x03ffu;
            bits = sign | ((exp + 112u) << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7f800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, 4);
    return out;
}
} // namespace

PackedStringArray surface_kernel_sources() {
    PackedStringArray out;
    out.append(raster_source); out.append(smooth_source); out.append(coarse_sdf_source);
    return out;
}

String Execution::initialize_sdf(RenderingDevice *rd, const Dictionary &config) {
    sdf_size = config.get("size", grid_size);
    for (int i = 0; i < 3; ++i)
        if (sdf_size[i] < 1 || sdf_size[i] > 512)
            return "FLIP surface grid size must be in [1,512].";
    Vector3 extent = bounds_max - bounds_min;
    if (!extent.is_finite() || !bounds_min.is_finite() || extent.x <= 0 || extent.y <= 0 || extent.z <= 0)
        return "Invalid FLIP surface domain.";
    const int radius = config.get("smoothing_radius", 1);
    const int band = config.get("half_bandwidth", radius + 1);
    const float scale = float(double(config.get("particle_size_multiplier", 1.0)));
    const float precision = float(double(config.get("raster_precision", 1000.0)));
    const int longest = extent.max_axis_index();
    const Vector3 vox_cm(100.0f * extent.x / float(sdf_size.x),
                         100.0f * extent.y / float(sdf_size.y),
                         100.0f * extent.z / float(sdf_size.z));
    const float cell_cm = float(double(config.get("raster_dx_cm", vox_cm[longest])));
    const float sim_cm = float(double(config.get("sim_dx_cm", 100.0f * extent[longest] / float(grid_size[longest]))));
    if (!(cell_cm > 0.0f && sim_cm > 0.0f) || !std::isfinite(cell_cm) || !std::isfinite(sim_cm))
        return "Invalid FLIP surface cell spacing.";
    // The imported particle raster measures length in index space, then
    // converts to centimeters with a single step, even on non-cubic grids.
    const Vector3 spacing = config.has("raster_dx_cm") ? Vector3(cell_cm, cell_cm, cell_cm) : vox_cm;
    const float particle_radius_vox = std::max(0.5f, 0.5f * sim_cm * scale * scale / std::max(cell_cm, 1e-4f));
    const float particle_radius_cm = particle_radius_vox * cell_cm;
    const float band_cm = float(band) * cell_cm;
    if (radius < 0 || radius > 64 || band < 0 || band > 64 || !std::isfinite(precision) || precision <= 0 ||
        !std::isfinite(particle_radius_vox) || !std::isfinite(scale) || scale < 0 ||
        (2.0 * double(band) + 1.0) * double(cell_cm) * double(precision) >= 2147483647.0 || particle_radius_vox > 512.0f)
        return "Invalid FLIP surface raster or smoothing settings.";
    const int reset = int((double(band) + 1.0) * double(cell_cm) * double(precision));
    const Vector3i axes = config.get("axis_order", Vector3i(2, 0, 1)); // Niagara XYZ in Godot (Z, X, Y).
    if (axes.x < 0 || axes.x > 2 || axes.y < 0 || axes.y > 2 || axes.z < 0 || axes.z > 2 ||
        axes.x == axes.y || axes.x == axes.z || axes.y == axes.z)
        return "Invalid FLIP convolution axis order.";

    sdf_raster_constants.resize(96);
    sdf_raster_constants.fill(0);
    for (int i = 0; i < 3; ++i) {
        sdf_raster_constants.encode_float(4 * i, bounds_min[i]);
        sdf_raster_constants.encode_float(16 + 4 * i, 1.0f / extent[i]);
        sdf_raster_constants.encode_s32(32 + 4 * i, sdf_size[i]);
        sdf_raster_constants.encode_float(80 + 4 * i, spacing[i]);
    }
    sdf_raster_constants.encode_s32(44, particle_count);
    sdf_raster_constants.encode_float(48, particle_radius_cm);
    sdf_raster_constants.encode_float(52, band_cm);
    sdf_raster_constants.encode_float(56, cell_cm);
    sdf_raster_constants.encode_float(60, precision);
    sdf_raster_constants.encode_s32(64, reset);
    sdf_raster_constants.encode_s32(68, radius);

    for (int pass = 0; pass < 3; ++pass) {
        auto &constants = sdf_smooth_constants[pass];
        constants.resize(48);
        constants.fill(0);
        for (int i = 0; i < 3; ++i) constants.encode_s32(4 * i, sdf_size[i]);
        constants.encode_s32(12, radius);
        constants.encode_s32(16 + 4 * axes[pass], 1);
        constants.encode_s32(28, pass == 0);
        constants.encode_s32(32, reset);
        constants.encode_float(36, precision);
        constants.encode_float(40, pass == 2 ? 1.0f : 0.0f);
    }
    const String kernel_type = String(config.get("smoothing_kernel", "gaussian")).to_lower();
    const bool use_triangle = (kernel_type == "triangle");
    PackedFloat32Array weights;
    weights.resize(radius + 1);
    double sum = 0.0;
    for (int i = 0; i <= radius; ++i) {
        float w = 1.0f;
        if (radius > 0) {
            w = use_triangle
                ? float(1.0 - double(i) / double(radius + 1))
                : float(std::exp(-0.5 * double(i * i) / double(radius * radius)));
        }
        weights.set(i, w);
        sum += weights[i] * (i == 0 ? 1 : 2);
    }
    for (int i = 0; i <= radius; ++i)
        weights.set(i, float(double(weights[i]) / sum));

    const int64_t sdf_voxels = int64_t(sdf_size.x) * int64_t(sdf_size.y) * int64_t(sdf_size.z);
    sdf_weights = rd->storage_buffer_create(weights.size() * 4, weights.to_byte_array());
    sdf_accum = rd->storage_buffer_create(uint32_t(sdf_voxels * 4));
    Ref<RDTextureFormat> format;
    format.instantiate();
    format->set_texture_type(RenderingDevice::TEXTURE_TYPE_3D);
    format->set_format(RenderingDevice::DATA_FORMAT_R16_SFLOAT);
    format->set_width(sdf_size.x);
    format->set_height(sdf_size.y);
    format->set_depth(sdf_size.z);
    format->set_usage_bits(RenderingDevice::TEXTURE_USAGE_STORAGE_BIT | RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
                           RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT |
                           RenderingDevice::TEXTURE_USAGE_CAN_UPDATE_BIT);
    Ref<RDTextureView> view;
    view.instantiate();
    for (RID &img : sdf_images)
        img = rd->texture_create(format, view);
    sdf_coarse_size = Vector3i((sdf_size.x + 3) / 4, (sdf_size.y + 3) / 4, (sdf_size.z + 3) / 4);
    Ref<RDTextureFormat> cformat;
    cformat.instantiate();
    cformat->set_texture_type(RenderingDevice::TEXTURE_TYPE_3D);
    cformat->set_format(RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);
    cformat->set_width(sdf_coarse_size.x);
    cformat->set_height(sdf_coarse_size.y);
    cformat->set_depth(sdf_coarse_size.z);
    cformat->set_usage_bits(RenderingDevice::TEXTURE_USAGE_STORAGE_BIT | RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
                            RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT);
    sdf_coarse_img = rd->texture_create(cformat, view);
    if (sdf_coarse_img.is_valid())
        rd->texture_clear(sdf_coarse_img, Color(100.0f, 100.0f, 0.0f, 0.0f), 0, 1, 0, 1);
    const int64_t sb_blocks = int64_t((sdf_size.x + 7) / 8) * int64_t((sdf_size.y + 3) / 4) * int64_t((sdf_size.z + 3) / 4);
    PackedByteArray init_dirty;
    init_dirty.resize(sb_blocks * 4);
    init_dirty.fill(1);
    sdf_dirty_buf[0] = rd->storage_buffer_create(uint32_t(sb_blocks * 4), init_dirty);
    sdf_dirty_buf[1] = rd->storage_buffer_create(uint32_t(sb_blocks * 4), init_dirty);
    PackedByteArray init_any;
    init_any.resize(32);
    init_any.fill(0);
    init_any.encode_u32(0, 1u);
    init_any.encode_u32(4, 65535u);
    init_any.encode_u32(8, 65535u);
    init_any.encode_u32(12, 65535u);
    init_any.encode_u32(16, uint32_t((sdf_size.x + 7) / 8));
    init_any.encode_u32(20, uint32_t((sdf_size.y + 3) / 4));
    init_any.encode_u32(24, uint32_t((sdf_size.z + 3) / 4));
    sdf_any_active_buf = rd->storage_buffer_create(32, init_any);
    sdf_dirty_idx = 0;
    if (!sdf_weights.is_valid() || !sdf_accum.is_valid() || !sdf_images[0].is_valid() || !sdf_images[1].is_valid() ||
        !sdf_coarse_img.is_valid() || !sdf_dirty_buf[0].is_valid() || !sdf_dirty_buf[1].is_valid() || !sdf_any_active_buf.is_valid())
        return "Could not allocate FLIP surface storage.";
    const int64_t coarse_voxels = int64_t(sdf_coarse_size.x) * int64_t(sdf_coarse_size.y) * int64_t(sdf_coarse_size.z);
    allocated_vram_bytes += sdf_voxels * 4 + sdf_voxels * 2 * 2 + coarse_voxels * 8 + sb_blocks * 8 + 32 + weights.size() * 4;

    sdf_coarse_constants.resize(32);
    sdf_coarse_constants.fill(0);
    for (int i = 0; i < 3; ++i) {
        sdf_coarse_constants.encode_s32(4 * i, sdf_size[i]);
        sdf_coarse_constants.encode_s32(16 + 4 * i, sdf_coarse_size[i]);
    }

    String err = build_pass(rd, p_sdf_raster, raster_source);
    if (!err.is_empty()) return err;
    err = build_pass(rd, p_sdf_smooth, smooth_source);
    if (!err.is_empty()) return err;
    err = build_pass(rd, p_sdf_coarse, coarse_sdf_source);
    if (!err.is_empty()) return err;
    const auto buffer = RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, image = RenderingDevice::UNIFORM_TYPE_IMAGE;
    TypedArray<RDUniform> u;
    for (int d = 0; d < 2; ++d) {
        u.clear();
        u.append(bind_resource(0, buffer, particle_buf));
        u.append(bind_resource(1, buffer, sdf_accum));
        u.append(bind_resource(2, buffer, sdf_dirty_buf[d]));
        u.append(bind_resource(3, buffer, sdf_any_active_buf));
        p_sdf_raster.sets[d] = rd->uniform_set_create(u, p_sdf_raster.shader, 0);

        for (int i = 0; i < 2; ++i) {
            u.clear();
            u.append(bind_resource(0, buffer, sdf_accum));
            u.append(bind_resource(1, image, sdf_images[1 - i]));
            u.append(bind_resource(2, image, sdf_images[i]));
            u.append(bind_resource(3, buffer, sdf_weights));
            u.append(bind_resource(4, buffer, sdf_dirty_buf[d]));
            u.append(bind_resource(5, buffer, sdf_dirty_buf[1 - d]));
            p_sdf_smooth.sets[d * 2 + i] = rd->uniform_set_create(u, p_sdf_smooth.shader, 0);
        }

        u.clear();
        u.append(bind_resource(0, image, sdf_images[0]));
        u.append(bind_resource(1, image, sdf_coarse_img));
        u.append(bind_resource(2, buffer, sdf_dirty_buf[d]));
        u.append(bind_resource(3, buffer, sdf_dirty_buf[1 - d]));
        u.append(bind_resource(4, buffer, sdf_any_active_buf));
        p_sdf_coarse.sets[d] = rd->uniform_set_create(u, p_sdf_coarse.shader, 0);
    }
    if (!p_sdf_raster.sets[0].is_valid() || !p_sdf_raster.sets[1].is_valid() ||
        !p_sdf_smooth.sets[0].is_valid() || !p_sdf_smooth.sets[3].is_valid() ||
        !p_sdf_coarse.sets[0].is_valid() || !p_sdf_coarse.sets[1].is_valid())
        return "Could not bind FLIP surface storage.";
    if (sdf_accum.is_valid()) {
        rd->buffer_clear(sdf_accum, 0, uint32_t(sdf_voxels * 4));
    }
    int64_t list = rd->compute_list_begin();
    draw_sdf(rd, list);
    rd->compute_list_end();
    if (rd == RenderingServer::get_singleton()->get_rendering_device()) {
        sdf_texture.instantiate();
        sdf_texture->set_texture_rd_rid(sdf_images[0]);
        sdf_coarse_texture.instantiate();
        sdf_coarse_texture->set_texture_rd_rid(sdf_coarse_img);
    } else {
        rd->submit();
        rd->sync();
    }
    return "";
}

void Execution::clear_sdf_raster(RenderingDevice *rd) {
    sdf_dirty_idx = 1 - sdf_dirty_idx;
    if (sdf_dirty_buf[sdf_dirty_idx].is_valid()) {
        const uint32_t sb_bytes = uint32_t(int64_t((sdf_size.x + 7) / 8) * int64_t((sdf_size.y + 3) / 4) * int64_t((sdf_size.z + 3) / 4) * 4);
        rd->buffer_clear(sdf_dirty_buf[sdf_dirty_idx], 0, sb_bytes);
    }
    if (sdf_any_active_buf.is_valid()) {
        rd->buffer_clear(sdf_any_active_buf, 0, 32);
    }
}

void Execution::draw_sdf(RenderingDevice *rd, int64_t list) {
    if (!p_sdf_raster.pipeline.is_valid()) return;
    sdf_raster_constants.encode_s32(44, particle_count);
    if (particle_count > 0) {
        rd->compute_list_bind_compute_pipeline(list, p_sdf_raster.pipeline);
        rd->compute_list_bind_uniform_set(list, p_sdf_raster.sets[sdf_dirty_idx], 0);
        rd->compute_list_set_push_constant(list, sdf_raster_constants, sdf_raster_constants.size());
        rd->compute_list_dispatch(list, (particle_count + 63) / 64, 1, 1);
    }
    for (int pass = 0; pass < 3; ++pass) {
        if (particle_count > 0 || pass > 0)
            rd->compute_list_add_barrier(list);
        rd->compute_list_bind_compute_pipeline(list, p_sdf_smooth.pipeline);
        rd->compute_list_bind_uniform_set(list, p_sdf_smooth.sets[sdf_dirty_idx * 2 + (pass % 2)], 0);
        const auto &constants = sdf_smooth_constants[pass];
        rd->compute_list_set_push_constant(list, constants, constants.size());
        rd->compute_list_dispatch(list, (sdf_size.x + 7) / 8, (sdf_size.y + 3) / 4, (sdf_size.z + 3) / 4);
    }
    if (p_sdf_coarse.pipeline.is_valid() && p_sdf_coarse.sets[sdf_dirty_idx].is_valid()) {
        rd->compute_list_add_barrier(list);
        rd->compute_list_bind_compute_pipeline(list, p_sdf_coarse.pipeline);
        rd->compute_list_bind_uniform_set(list, p_sdf_coarse.sets[sdf_dirty_idx], 0);
        rd->compute_list_set_push_constant(list, sdf_coarse_constants, sdf_coarse_constants.size());
        rd->compute_list_dispatch(list, sdf_coarse_size.x, sdf_coarse_size.y, sdf_coarse_size.z);
    }
}

void Execution::rebuild_sdf_only(RenderingDevice *rd, bool local) {
    if (!rd || !p_sdf_raster.pipeline.is_valid())
        return;
    clear_sdf_raster(rd);
    int64_t list = rd->compute_list_begin();
    draw_sdf(rd, list);
    rd->compute_list_end();
    if (local) {
        rd->submit();
        rd->sync();
    }
}

PackedFloat32Array Execution::read_sdf_field(RenderingDevice *rd) const {
    PackedFloat32Array out;
    if (!rd || !sdf_images[0].is_valid())
        return out;
    const int64_t count = int64_t(sdf_size.x) * int64_t(sdf_size.y) * int64_t(sdf_size.z);
    if (count <= 0)
        return out;
    PackedByteArray raw = rd->texture_get_data(sdf_images[0], 0);
    if (raw.size() < count * 2)
        return out;
    out.resize(count);
    const uint16_t *src = reinterpret_cast<const uint16_t *>(raw.ptr());
    float *dst = out.ptrw();
    for (int64_t i = 0; i < count; ++i)
        dst[i] = half_to_float(src[i]);
    return out;
}

String Execution::set_sdf_field(RenderingDevice *rd, const PackedFloat32Array &values, Vector3i expected_size) {
    if (!rd || !sdf_images[0].is_valid())
        return "SDF texture is not initialized.";
    if (expected_size != sdf_size)
        return "SDF size mismatch.";
    const int64_t count = int64_t(sdf_size.x) * int64_t(sdf_size.y) * int64_t(sdf_size.z);
    if (values.size() != count)
        return "SDF float array length does not match voxel count.";
    PackedByteArray bytes;
    bytes.resize(count * 2);
    uint16_t *dst = reinterpret_cast<uint16_t *>(bytes.ptrw());
    const float *src = values.ptr();
    for (int64_t i = 0; i < count; ++i) {
        uint32_t fbits = 0;
        std::memcpy(&fbits, &src[i], 4);
        dst[i] = uint16_t(NBNativeVectorFieldGPU::float32_to_half(int64_t(fbits)));
    }
    Error err = rd->texture_update(sdf_images[0], 0, bytes);
    if (err == OK && p_sdf_coarse.pipeline.is_valid() && p_sdf_coarse.sets[sdf_dirty_idx].is_valid()) {
        const int64_t sb_blocks = int64_t((sdf_size.x + 7) / 8) * int64_t((sdf_size.y + 3) / 4) * int64_t((sdf_size.z + 3) / 4);
        PackedByteArray ones;
        ones.resize(sb_blocks * 4);
        ones.fill(1);
        rd->buffer_update(sdf_dirty_buf[0], 0, uint32_t(ones.size()), ones);
        rd->buffer_update(sdf_dirty_buf[1], 0, uint32_t(ones.size()), ones);
        if (sdf_any_active_buf.is_valid()) {
            PackedByteArray act1;
            act1.resize(32);
            act1.fill(0);
            act1.encode_u32(0, 1u);
            act1.encode_u32(4, 65535u);
            act1.encode_u32(8, 65535u);
            act1.encode_u32(12, 65535u);
            act1.encode_u32(16, uint32_t((sdf_size.x + 7) / 8));
            act1.encode_u32(20, uint32_t((sdf_size.y + 3) / 4));
            act1.encode_u32(24, uint32_t((sdf_size.z + 3) / 4));
            rd->buffer_update(sdf_any_active_buf, 0, 32, act1);
        }
        if (sdf_accum.is_valid()) {
            rd->buffer_clear(sdf_accum, 0, uint32_t(count * 4));
        }
        int64_t list = rd->compute_list_begin();
        rd->compute_list_bind_compute_pipeline(list, p_sdf_coarse.pipeline);
        rd->compute_list_bind_uniform_set(list, p_sdf_coarse.sets[sdf_dirty_idx], 0);
        rd->compute_list_set_push_constant(list, sdf_coarse_constants, sdf_coarse_constants.size());
        rd->compute_list_dispatch(list, sdf_coarse_size.x, sdf_coarse_size.y, sdf_coarse_size.z);
        rd->compute_list_end();
        if (rd != RenderingServer::get_singleton()->get_rendering_device()) {
            rd->submit();
            rd->sync();
        }
    }
    return err == OK ? String() : String("texture_update failed on SDF 3D texture.");
}

void Execution::release_sdf(RenderingDevice *rd) {
    free_pass(rd, p_sdf_raster);
    free_pass(rd, p_sdf_smooth);
    free_pass(rd, p_sdf_coarse);
    if (sdf_texture.is_valid()) {
        sdf_texture->set_texture_rd_rid(RID());
        sdf_texture.unref();
    }
    if (sdf_coarse_texture.is_valid()) {
        sdf_coarse_texture->set_texture_rd_rid(RID());
        sdf_coarse_texture.unref();
    }
    for (RID *rid : {&sdf_images[0], &sdf_images[1], &sdf_coarse_img, &sdf_dirty_buf[0], &sdf_dirty_buf[1], &sdf_any_active_buf, &sdf_accum, &sdf_weights}) {
        if (rid->is_valid()) {
            rd->free_rid(*rid);
            *rid = RID();
        }
    }
    sdf_size = Vector3i();
    sdf_coarse_size = Vector3i();
}
} // namespace godot::nbflip
