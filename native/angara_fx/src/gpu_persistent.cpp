#include "builtin_compute.h"
#include "gpu_persistent.h"
#include "gpu_backend.h"
#include <godot_cpp/classes/rd_shader_source.hpp>
#include <godot_cpp/classes/rd_shader_spirv.hpp>
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_texture_view.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace godot {
namespace {

void render_call(const Callable &call, bool wait) {
    RenderingServer *rs = RenderingServer::get_singleton();
    if (!rs)
        return;
    if (rs->is_on_render_thread()) {
        call.call();
        return;
    }
    rs->call_on_render_thread(call);
    if (wait)
        rs->force_sync();
}

constexpr const char *PREP_GLSL = R"GLSL(#version 450
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
layout(set = 0, binding = 0, std430) buffer Particles { vec4 data[]; } particles;
layout(set = 0, binding = 1, std430) readonly buffer Births { vec4 data[]; } births;
layout(set = 0, binding = 2, std430) buffer Parameters { vec4 data[]; } params;
layout(set = 0, binding = 3, std430) buffer OutputCount { uint count; } output_count;
layout(set = 0, binding = 4, std430) buffer GpuState {
    uint prev_alive;
    uint birth_count;
    uint total_count;
    uint stride_vec4;
    uint sim_groups_x;
    uint sim_groups_y;
    uint sim_groups_z;
    uint readback_slot;
    uint readback_counts[8];
} state;

void main() {
    uint idx = gl_GlobalInvocationID.x;
    uint prev_alive = state.prev_alive;
    uint bcount = state.birth_count;
    uint total = prev_alive + bcount;
    uint stride = state.stride_vec4;
    if (idx == 0u) {
        state.total_count = total;
        params.data[0].w = float(total);
        output_count.count = 0u;
        state.sim_groups_x = (total + 63u) / 64u;
        state.sim_groups_y = 1u;
        state.sim_groups_z = 1u;
    }
    if (idx < prev_alive) {
        uint base = idx * stride;
        particles.data[base + 46u].z = float(idx);
        particles.data[base + 46u].w = float(prev_alive);
        particles.data[base + 47u] = vec4(0.0);
    }
    if (idx < bcount) {
        uint src_base = idx * stride;
        uint dst_base = (prev_alive + idx) * stride;
        for (uint k = 0u; k < stride; ++k) {
            particles.data[dst_base + k] = births.data[src_base + k];
        }
    }
}
)GLSL";

constexpr const char *COMPACT_GLSL = R"GLSL(#version 450
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
layout(set = 0, binding = 0, std430) readonly buffer SrcParticles { vec4 data[]; } src;
layout(set = 0, binding = 1, std430) writeonly buffer DstParticles { vec4 data[]; } dst;
layout(set = 0, binding = 2, std430) readonly buffer OutputCount { uint count; } output_count;
layout(set = 0, binding = 3, std430) buffer GpuState {
    uint prev_alive;
    uint birth_count;
    uint total_count;
    uint stride_vec4;
    uint sim_groups_x;
    uint sim_groups_y;
    uint sim_groups_z;
    uint readback_slot;
    uint readback_counts[8];
} state;

void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx == 0u) {
        uint alive_count = output_count.count;
        state.prev_alive = alive_count;
        state.readback_counts[state.readback_slot & 7u] = alive_count;
    }
    if (idx >= state.total_count) return;
    uint stride = state.stride_vec4;
    uint src_base = idx * stride;
    float alive = src.data[src_base + 9u].w;
    if (alive <= 0.5) return;
    uint out_idx = uint(src.data[src_base + 47u].x);
    uint dst_base = out_idx * stride;
    for (uint k = 0u; k < stride; ++k) {
        vec4 v = src.data[src_base + k];
        if (k == 9u) {
            v.w = 1.0;
        } else if (k == 13u || k == 42u) {
            v.w = v.w > 0.5 ? 1.0 : 0.0;
        }
        dst.data[dst_base + k] = v;
    }
}
)GLSL";

constexpr const char *SORT_KEY_GLSL = R"GLSL(#version 450
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
layout(set = 0, binding = 0, std430) readonly buffer Particles { vec4 data[]; } particles;
layout(set = 0, binding = 1, std430) readonly buffer GpuState {
    uint prev_alive;
    uint birth_count;
    uint total_count;
    uint stride_vec4;
    uint sim_groups_x;
    uint sim_groups_y;
    uint sim_groups_z;
    uint readback_slot;
    uint readback_counts[8];
} state;
layout(set = 0, binding = 2, std430) readonly buffer RenderParams {
    mat4 space_xform;
    mat4 vector_xform;
    vec4 camera_pos_has_cam;
    vec4 view_right_facing;
    vec4 view_up_alignment;
    vec4 view_forward_offset;
    vec4 cam_fwd_cov_en;
    vec4 cov_blend;
    vec4 pivot_blend_dist;
    vec4 cov_ws_flags;
    vec4 view_col2_maxcap;
    uvec4 counts_vis;
} rp;
struct SortPair {
    float key;
    uint pid;
    uint slot;
    uint _pad;
};
layout(set = 0, binding = 3, std430) writeonly buffer SortPairs { SortPair data[]; } pairs;
layout(push_constant) uniform Push {
    uint sort_n;
    uint sort_mode;
    uint _p0;
    uint _p1;
} pc;

vec3 u2g_pos(vec3 u) { return vec3(u.y, u.z, -u.x) * 0.01; }

void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= pc.sort_n) return;
    if (idx >= state.prev_alive) {
        pairs.data[idx] = SortPair(3.402823466e+38, 0xffffffffu, idx, 0u);
        return;
    }
    uint base = idx * state.stride_vec4;
    uint pid = uint(max(particles.data[base + 11u].w + 0.5, 0.0));
    float key = 0.0;
    if (pc.sort_mode == 1u || pc.sort_mode == 2u) {
        vec3 wp = (rp.space_xform * vec4(u2g_pos(particles.data[base + 0u].xyz), 1.0)).xyz;
        vec3 diff = wp - rp.camera_pos_has_cam.xyz;
        // Descending ViewDepth (-dot(view_col2, diff)) / ViewDistance (dot(diff, diff)) -> negate for ascending sort
        key = (pc.sort_mode == 2u) ? -dot(diff, diff) : dot(rp.view_col2_maxcap.xyz, diff);
    } else if (pc.sort_mode == 3u) {
        key = particles.data[base + 0u].w; // Age ascending
    } else if (pc.sort_mode == 4u) {
        key = -particles.data[base + 0u].w; // Age descending
    } else if (pc.sort_mode == 5u) {
        key = particles.data[base + 15u].w; // NormalizedAge ascending
    } else if (pc.sort_mode == 6u) {
        key = -particles.data[base + 15u].w; // NormalizedAge descending
    } else if (pc.sort_mode == 7u) {
        key = particles.data[base + 1u].w; // Lifetime ascending
    } else if (pc.sort_mode == 8u) {
        key = -particles.data[base + 1u].w; // Lifetime descending
    } else if (pc.sort_mode == 9u) {
        key = float(pid); // ID ascending
    } else if (pc.sort_mode == 10u) {
        key = -float(pid); // ID descending
    }
    pairs.data[idx] = SortPair(key, pid, idx, 0u);
}
)GLSL";

constexpr const char *BITONIC_SORT_GLSL = R"GLSL(#version 450
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
struct SortPair {
    float key;
    uint pid;
    uint slot;
    uint _pad;
};
layout(set = 0, binding = 0, std430) buffer SortPairs { SortPair data[]; } pairs;
layout(push_constant) uniform Push {
    uint j;
    uint k;
    uint n;
    uint _pad;
} pc;

bool less_pair(SortPair a, SortPair b) {
    if (abs(a.key - b.key) <= 1e-5 * max(1.0, max(abs(a.key), abs(b.key))))
        return a.pid < b.pid;
    return a.key < b.key;
}

void main() {
    uint i = gl_GlobalInvocationID.x;
    if (i >= pc.n) return;
    uint ixj = i ^ pc.j;
    if (ixj > i && ixj < pc.n) {
        SortPair a = pairs.data[i];
        SortPair b = pairs.data[ixj];
        bool ascending = (i & pc.k) == 0u;
        bool swap_needed = ascending ? less_pair(b, a) : less_pair(a, b);
        if (swap_needed) {
            pairs.data[i] = b;
            pairs.data[ixj] = a;
        }
    }
}
)GLSL";

constexpr const char *SPRITE_PACK_GLSL = R"GLSL(#version 450
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
layout(set = 0, binding = 0, std430) readonly buffer Particles { vec4 data[]; } particles;
layout(set = 0, binding = 1, std430) readonly buffer GpuState {
    uint prev_alive;
    uint birth_count;
    uint total_count;
    uint stride_vec4;
    uint sim_groups_x;
    uint sim_groups_y;
    uint sim_groups_z;
    uint readback_slot;
    uint readback_counts[8];
} state;
layout(set = 0, binding = 2, std430) readonly buffer RenderParams {
    mat4 space_xform;
    mat4 vector_xform;
    vec4 camera_pos_has_cam;
    vec4 view_right_facing;
    vec4 view_up_alignment;
    vec4 view_forward_offset;
    vec4 cam_fwd_cov_en;
    vec4 cov_blend;
    vec4 pivot_blend_dist;
    vec4 cov_ws_flags;
    vec4 view_col2_maxcap;
    uvec4 counts_vis;
} rp;
layout(set = 0, binding = 3, std430) readonly buffer CpuSprites { vec4 data[]; } cpu_sprites;
layout(set = 0, binding = 4, rgba32f) uniform writeonly image2D render_tex;
struct SortPair {
    float key;
    uint pid;
    uint slot;
    uint _pad;
};
layout(set = 0, binding = 5, std430) readonly buffer SortPairs { SortPair data[]; } sort_pairs;
layout(set = 0, binding = 6, std430) buffer CompositeCursor {
    uint c[2];
    uint _p0;
    uint _p1;
} comp_cursor;

vec3 safe_normalize(vec3 v) {
    return v / max(length(v), 0.000001);
}
vec3 u2g_pos(vec3 u) { return vec3(u.y, u.z, -u.x) * 0.01; }
vec3 g2u_pos(vec3 g) { return vec3(-g.z, g.x, g.y) * 100.0; }
vec3 conv_vec(vec3 u) { return vec3(u.y, u.z, -u.x); }

void store_texel(uint tex_idx, uint tex_width, vec4 val) {
    imageStore(render_tex, ivec2(int(tex_idx % tex_width), int(tex_idx / tex_width)), val);
}

void write_cpu_record(uint src_sprite_idx, uint dst_record_idx, uint tex_width) {
    uint sbase = src_sprite_idx * 11u;
    uint dbase = dst_record_idx * 11u;
    for (uint k = 0u; k < 11u; ++k) {
        store_texel(dbase + k, tex_width, cpu_sprites.data[sbase + k]);
    }
}

void main() {
    uint idx = gl_GlobalInvocationID.x;
    uint pre_cpu = rp.counts_vis.x;
    uint post_cpu = rp.counts_vis.y;
    uint tex_width = rp.counts_vis.z;
    uint flags = rp.counts_vis.w;
    uint gpu_visible = flags & 1u;
    uint sort_mode = (flags >> 1u) & 15u;
    uint multi_mode = (flags >> 5u) & 3u;
    uint c_phase = (flags >> 7u) & 1u;
    uint gpu_alive = gpu_visible != 0u ? state.prev_alive : 0u;
    uint max_cap = uint(rp.view_col2_maxcap.w + 0.5);

    uint dst_slot = 0u;
    if (multi_mode == 2u) {
        // Multi-emitter CPU slice append mode (race-free ping-pong cursor)
        uint base_dst = comp_cursor.c[c_phase];
        if (idx == 0u) {
            uint next_c = min(base_dst + pre_cpu, max_cap);
            comp_cursor.c[1u - c_phase] = next_c;
            imageStore(render_tex, ivec2(0, 0), vec4(float(next_c), 0.0, 0.0, 0.0));
        }
        if (idx < pre_cpu && (base_dst + idx) < max_cap) {
            write_cpu_record(idx, 1u + base_dst + idx, tex_width);
        }
        return;
    } else if (multi_mode == 1u) {
        // Multi-emitter GPU append mode (race-free ping-pong cursor)
        uint base_dst = comp_cursor.c[c_phase];
        if (idx == 0u) {
            uint next_c = min(base_dst + gpu_alive, max_cap);
            comp_cursor.c[1u - c_phase] = next_c;
            imageStore(render_tex, ivec2(0, 0), vec4(float(next_c), 0.0, 0.0, 0.0));
        }
        if (idx >= gpu_alive) return;
        dst_slot = base_dst + idx;
        if (dst_slot >= max_cap) return;
    } else {
        // Standard single-GPU-emitter mode
        uint total_draw = min(pre_cpu + gpu_alive + post_cpu, max_cap);
        if (idx == 0u) {
            imageStore(render_tex, ivec2(0, 0), vec4(float(total_draw), 0.0, 0.0, 0.0));
        }
        if (idx < pre_cpu && idx < max_cap) {
            write_cpu_record(idx, 1u + idx, tex_width);
        }
        if (idx < post_cpu) {
            uint p_dst = pre_cpu + gpu_alive + idx;
            if (p_dst < max_cap) {
                write_cpu_record(pre_cpu + idx, 1u + p_dst, tex_width);
            }
        }
        if (idx >= gpu_alive) return;
        dst_slot = pre_cpu + idx;
        if (dst_slot >= max_cap) return;
    }

    uint p_idx = (sort_mode != 0u) ? sort_pairs.data[idx].slot : idx;
    uint base = p_idx * state.stride_vec4;
    vec3 p_pos = particles.data[base + 0u].xyz;
    vec3 p_vel = particles.data[base + 1u].xyz;
    vec4 v2 = particles.data[base + 2u];
    vec3 p_align = v2.xyz;
    float p_rot = v2.w;
    vec2 p_size = particles.data[base + 3u].xy;
    vec4 p_color = particles.data[base + 4u];
    vec4 p_dyn0 = particles.data[base + 6u];
    vec4 v7 = particles.data[base + 7u];
    float p_uvx = v7.y;
    float p_subimg = v7.z;
    float p_rand = v7.w;
    float p_nage = particles.data[base + 15u].w;
    float p_cam_off = particles.data[base + 16u].w;
    float p_uvy = particles.data[base + 38u].w;
    vec4 p_dyn1 = particles.data[base + 43u];
    vec4 p_dyn2 = particles.data[base + 44u];
    vec4 p_dyn3 = particles.data[base + 45u];

    vec3 world_pos = (rp.space_xform * vec4(u2g_pos(p_pos), 1.0)).xyz;

    float size_ratio = 1.0;
    vec4 color_scale = vec4(1.0);
    if (rp.cam_fwd_cov_en.w > 0.5) {
        float half_sz = max(abs(p_size.x), abs(p_size.y)) * 0.005;
        if (half_sz > 0.0) {
            float depth = dot(world_pos - rp.camera_pos_has_cam.xyz, rp.cam_fwd_cov_en.xyz);
            float pixel = max(2.0 * depth / (rp.cov_ws_flags.x * rp.cov_ws_flags.y), half_sz);
            float amount = clamp(2.0 * half_sz / pixel, 0.0, 1.0);
            size_ratio = pixel / half_sz;
            amount *= amount;
            color_scale = vec4(1.0) + rp.cov_blend * (amount - 1.0);
        }
    }

    vec3 ue_pos = g2u_pos(world_pos);
    vec3 cam_pos_g = rp.camera_pos_has_cam.w > 0.5
        ? rp.camera_pos_has_cam.xyz
        : world_pos + rp.view_col2_maxcap.xyz * 10.0;
    vec3 ue_cam = g2u_pos(cam_pos_g);

    int fmode = int(rp.view_right_facing.w + 0.5);
    int amode = int(rp.view_up_alignment.w + 0.5);
    vec3 d_right = vec3(1.0, 0.0, 0.0);
    vec3 d_up = vec3(0.0, 1.0, 0.0);

    if (amode != 0) {
        vec3 facing = (fmode == 2)
            ? safe_normalize((rp.vector_xform * vec4(0.0, 0.0, 1.0, 0.0)).xyz)
            : safe_normalize(ue_cam - ue_pos);
        vec3 dir;
        if (amode == 2) {
            dir = safe_normalize((rp.vector_xform * vec4(p_align, 0.0)).xyz);
        } else {
            vec3 vel_ue = (rp.vector_xform * vec4(p_vel, 0.0)).xyz;
            float vl = length(vel_ue);
            dir = vl > 0.000001 ? vel_ue / vl : vec3(0.0, 0.0, 1.0);
        }
        d_right = safe_normalize(cross(facing, dir));
        d_up = (fmode == 2) ? cross(facing, d_right) : -dir;
    } else if (fmode == 0) {
        d_right = rp.view_right_facing.xyz;
        d_up = -rp.view_up_alignment.xyz;
    } else if (fmode == 1) {
        vec3 nrm = -rp.view_forward_offset.xyz;
        d_right = safe_normalize(cross(nrm, rp.view_up_alignment.xyz));
        d_up = cross(nrm, d_right);
    } else if (fmode == 2) {
        vec3 facing = safe_normalize((rp.vector_xform * vec4(0.0, 0.0, 1.0, 0.0)).xyz);
        d_right = safe_normalize(cross(facing, rp.view_up_alignment.xyz));
        d_up = cross(facing, d_right);
    } else if (fmode == 3) {
        vec3 cam_dir = safe_normalize(ue_cam - ue_pos);
        d_right = safe_normalize(cross(cam_dir, vec3(0.0, 0.0, 1.0)));
        d_up = cross(cam_dir, d_right);
    } else if (fmode == 4) {
        vec3 cam_vec = ue_cam - ue_pos;
        vec3 cam_dir = safe_normalize(cam_vec);
        float near_sq = rp.pivot_blend_dist.z * rp.pivot_blend_dist.z;
        float far_sq = rp.pivot_blend_dist.w * rp.pivot_blend_dist.w;
        float inv_d = 1.0 / max(far_sq - near_sq, 1.0);
        float w = clamp(dot(cam_vec, cam_vec) * inv_d - near_sq * inv_d, 0.0, 1.0);
        d_right = cross(cam_dir, vec3(0.0, 0.0, 1.0));
        d_up = cross(cam_dir, d_right);
        d_right = mix(d_right, rp.view_right_facing.xyz, w);
        d_up = mix(d_up, -rp.view_up_alignment.xyz, w);
    }

    float angle = (amode == 1) ? 0.0 : p_rot;
    float s = sin(angle);
    float c = cos(angle);
    vec3 rot_right = d_up * s + d_right * c;
    vec3 rot_up = d_up * c - d_right * s;

    vec3 g_right = conv_vec(rot_right);
    vec3 g_up = -conv_vec(rot_up);
    vec3 cr = cross(g_right, g_up);
    float cr_len = length(cr);
    vec3 g_normal = cr_len > 0.0 ? cr / cr_len : vec3(0.0);

    vec2 sz = abs(p_size) * 0.01 * size_ratio;
    float cam_offset = rp.cov_ws_flags.z > 0.5 ? p_cam_off : rp.view_forward_offset.w;
    vec3 pos = world_pos;
    if (rp.camera_pos_has_cam.w > 0.5) {
        vec3 diff = rp.camera_pos_has_cam.xyz - pos;
        pos += diff / max(length(diff), 1e-8) * cam_offset * 0.01;
    }
    vec2 piv = rp.pivot_blend_dist.xy;
    pos += g_right * (0.5 - piv.x) * sz.x + g_up * (piv.y - 0.5) * sz.y;

    vec3 col0 = g_right * sz.x;
    vec3 col1 = g_up * sz.y;
    vec3 col2 = g_normal;
    float det = dot(col0, cross(col1, col2));
    float det_sign = det < 0.0 ? -1.0 : 1.0;

    vec4 attrs = vec4(p_subimg, p_rand, p_uvx * (p_size.x < 0.0 ? -1.0 : 1.0), p_uvy * (p_size.y < 0.0 ? -1.0 : 1.0));
    uint dbase = (1u + dst_slot) * 11u;
    store_texel(dbase + 0u, tex_width, attrs);
    store_texel(dbase + 1u, tex_width, p_dyn1);
    store_texel(dbase + 2u, tex_width, p_dyn2);
    store_texel(dbase + 3u, tex_width, p_dyn3);
    store_texel(dbase + 4u, tex_width, p_color * color_scale);
    store_texel(dbase + 5u, tex_width, vec4(col0, 0.0));
    store_texel(dbase + 6u, tex_width, vec4(col1, 0.0));
    store_texel(dbase + 7u, tex_width, vec4(col2, 0.0));
    store_texel(dbase + 8u, tex_width, vec4(pos, 1.0));
    store_texel(dbase + 9u, tex_width, vec4(p_nage, rp.cov_ws_flags.w, det_sign, 0.0));
    store_texel(dbase + 10u, tex_width, p_dyn0);
}
)GLSL";

std::mutex g_gpu_persistent_spirv_mutex;
std::unordered_map<uint64_t, Ref<RDShaderSPIRV>> g_gpu_persistent_spirv_cache;

RID compile_compute(RenderingDevice *rd, const String &glsl, String &out_error, const Dictionary &library = Dictionary()) {
    CharString utf8 = glsl.utf8();
    uint64_t h = 14695981039346656037ULL ^ uint64_t(utf8.length());
    const char *cp = utf8.get_data();
    for (int i = 0; i < utf8.length(); ++i) {
        h ^= uint8_t(cp[i]);
        h *= 1099511628211ULL;
    }
    Ref<RDShaderSPIRV> spirv;
    {
        std::lock_guard<std::mutex> lk(g_gpu_persistent_spirv_mutex);
        auto it = g_gpu_persistent_spirv_cache.find(h);
        if (it != g_gpu_persistent_spirv_cache.end())
            spirv = it->second;
    }
    if (spirv.is_null()) spirv = packaged_kernel(glsl, library);
    if (spirv.is_null()) {
        Ref<RDShaderSource> src;
        src.instantiate();
        src->set_language(RenderingDevice::SHADER_LANGUAGE_GLSL);
        src->set_stage_source(RenderingDevice::SHADER_STAGE_COMPUTE, glsl);
        spirv = rd->shader_compile_spirv_from_source(src);
        if (spirv.is_null()) {
            out_error = "No SPIR-V returned for persistent GPU compute shader.";
            return RID();
        }
        String err = spirv->get_stage_compile_error(RenderingDevice::SHADER_STAGE_COMPUTE);
        if (!err.is_empty()) {
            out_error = "Persistent GPU compute compile error: " + err;
            return RID();
        }
        std::lock_guard<std::mutex> lk(g_gpu_persistent_spirv_mutex);
        g_gpu_persistent_spirv_cache[h] = spirv;
    }
    RID sh = rd->shader_create_from_spirv(spirv);
    if (!sh.is_valid())
        out_error = "Persistent GPU shader creation failed.";
    return sh;
}

void write_mat4_std430(float *dst, const Transform3D &t) {
    for (int col = 0; col < 3; ++col) {
        Vector3 c = t.basis.get_column(col);
        dst[col * 4 + 0] = float(c.x);
        dst[col * 4 + 1] = float(c.y);
        dst[col * 4 + 2] = float(c.z);
        dst[col * 4 + 3] = 0.f;
    }
    dst[12] = float(t.origin.x);
    dst[13] = float(t.origin.y);
    dst[14] = float(t.origin.z);
    dst[15] = 1.f;
}

void write_basis_mat4_std430(float *dst, const Basis &b) {
    for (int col = 0; col < 3; ++col) {
        Vector3 c = b.get_column(col);
        dst[col * 4 + 0] = float(c.x);
        dst[col * 4 + 1] = float(c.y);
        dst[col * 4 + 2] = float(c.z);
        dst[col * 4 + 3] = 0.f;
    }
    dst[12] = 0.f;
    dst[13] = 0.f;
    dst[14] = 0.f;
    dst[15] = 1.f;
}

} // namespace

PackedStringArray persistent_kernel_sources() {
    PackedStringArray sources;
    for (const char *source : {PREP_GLSL, COMPACT_GLSL, SPRITE_PACK_GLSL, SORT_KEY_GLSL, BITONIC_SORT_GLSL})
        sources.append(source);
    return sources;
}

NBNativeGPUPersistent::~NBNativeGPUPersistent() {
    if (rd_initialized && !rd_disposed)
        dispose();
}

bool NBNativeGPUPersistent::rebuild_sim_prep_compact_uniforms_rt(RenderingDevice *rd) {
    for (int s = 0; s < 2; ++s) {
        if (sim_uniforms[s].is_valid()) rd->free_rid(sim_uniforms[s]);
        if (prep_uniforms[s].is_valid()) rd->free_rid(prep_uniforms[s]);
        if (compact_uniforms[s].is_valid()) rd->free_rid(compact_uniforms[s]);
        sim_uniforms[s] = RID();
        prep_uniforms[s] = RID();
        compact_uniforms[s] = RID();
    }
    if (!particles_buf[0].is_valid() || !particles_buf[1].is_valid() ||
        !births_buf.is_valid() || !params_buf.is_valid() ||
        !output_count_buf.is_valid() || !state_buf.is_valid())
        return false;

    for (int s = 0; s < 2; ++s) {
        // Sim uniform set (binding 0=particles[s], 1=params, 2=output_count, + vector_fields)
        {
            TypedArray<RDUniform> u;
            RID bufs[3] = {particles_buf[s], params_buf, output_count_buf};
            for (int b = 0; b < 3; ++b) {
                Ref<RDUniform> item;
                item.instantiate();
                item->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
                item->set_binding(b);
                item->add_id(bufs[b]);
                u.append(item);
            }
            for (int n = 0; n < int(field_textures.size()); ++n) {
                Ref<RDUniform> item;
                item.instantiate();
                item->set_uniform_type(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE);
                Dictionary field = vector_field_specs[n];
                item->set_binding(field.get("binding", 0));
                item->add_id(field_samplers[n]);
                item->add_id(field_textures[n]);
                u.append(item);
            }
            sim_uniforms[s] = rd->uniform_set_create(u, sim_shader, 0);
            if (!sim_uniforms[s].is_valid()) return false;
        }
        // Prep uniform set (binding 0=particles[s], 1=births, 2=params, 3=output_count, 4=state)
        {
            TypedArray<RDUniform> u;
            RID bufs[5] = {particles_buf[s], births_buf, params_buf, output_count_buf, state_buf};
            for (int b = 0; b < 5; ++b) {
                Ref<RDUniform> item;
                item.instantiate();
                item->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
                item->set_binding(b);
                item->add_id(bufs[b]);
                u.append(item);
            }
            prep_uniforms[s] = rd->uniform_set_create(u, prep_shader, 0);
            if (!prep_uniforms[s].is_valid()) return false;
        }
        // Compact uniform set (binding 0=particles[s], 1=particles[1-s], 2=output_count, 3=state)
        {
            TypedArray<RDUniform> u;
            RID bufs[4] = {particles_buf[s], particles_buf[1 - s], output_count_buf, state_buf};
            for (int b = 0; b < 4; ++b) {
                Ref<RDUniform> item;
                item.instantiate();
                item->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
                item->set_binding(b);
                item->add_id(bufs[b]);
                u.append(item);
            }
            compact_uniforms[s] = rd->uniform_set_create(u, compact_shader, 0);
            if (!compact_uniforms[s].is_valid()) return false;
        }
    }
    return true;
}

bool NBNativeGPUPersistent::rebuild_pack_uniforms_rt(RenderingDevice *rd) {
    for (int s = 0; s < 2; ++s) {
        if (pack_uniforms[s].is_valid()) rd->free_rid(pack_uniforms[s]);
        pack_uniforms[s] = RID();
    }
    if (!particles_buf[0].is_valid() || !particles_buf[1].is_valid() ||
        !state_buf.is_valid() || !render_params_buf.is_valid() ||
        !cpu_sprites_buf.is_valid() || !render_tex_rid.is_valid() ||
        !sort_pairs_buf.is_valid() || !composite_cursor_buf.is_valid())
        return false;
    for (int s = 0; s < 2; ++s) {
        TypedArray<RDUniform> u;
        RID bufs[4] = {particles_buf[s], state_buf, render_params_buf, cpu_sprites_buf};
        for (int b = 0; b < 4; ++b) {
            Ref<RDUniform> item;
            item.instantiate();
            item->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
            item->set_binding(b);
            item->add_id(bufs[b]);
            u.append(item);
        }
        Ref<RDUniform> img;
        img.instantiate();
        img->set_uniform_type(RenderingDevice::UNIFORM_TYPE_IMAGE);
        img->set_binding(4);
        img->add_id(render_tex_rid);
        u.append(img);
        RID extra[2] = {sort_pairs_buf, composite_cursor_buf};
        for (int e = 0; e < 2; ++e) {
            Ref<RDUniform> item;
            item.instantiate();
            item->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
            item->set_binding(5 + e);
            item->add_id(extra[e]);
            u.append(item);
        }
        pack_uniforms[s] = rd->uniform_set_create(u, pack_shader, 0);
        if (!pack_uniforms[s].is_valid()) return false;
    }
    return true;
}

bool NBNativeGPUPersistent::rebuild_sort_uniforms_rt(RenderingDevice *rd) {
    for (int s = 0; s < 2; ++s) {
        if (sort_key_uniforms[s].is_valid()) rd->free_rid(sort_key_uniforms[s]);
        sort_key_uniforms[s] = RID();
    }
    if (bitonic_uniforms.is_valid()) rd->free_rid(bitonic_uniforms);
    bitonic_uniforms = RID();
    if (!particles_buf[0].is_valid() || !particles_buf[1].is_valid() ||
        !state_buf.is_valid() || !render_params_buf.is_valid() ||
        !sort_pairs_buf.is_valid())
        return false;
    for (int s = 0; s < 2; ++s) {
        TypedArray<RDUniform> u;
        RID bufs[4] = {particles_buf[s], state_buf, render_params_buf, sort_pairs_buf};
        for (int b = 0; b < 4; ++b) {
            Ref<RDUniform> item;
            item.instantiate();
            item->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
            item->set_binding(b);
            item->add_id(bufs[b]);
            u.append(item);
        }
        sort_key_uniforms[s] = rd->uniform_set_create(u, sort_key_shader, 0);
        if (!sort_key_uniforms[s].is_valid()) return false;
    }
    {
        TypedArray<RDUniform> u;
        Ref<RDUniform> item;
        item.instantiate();
        item->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
        item->set_binding(0);
        item->add_id(sort_pairs_buf);
        u.append(item);
        bitonic_uniforms = rd->uniform_set_create(u, bitonic_shader, 0);
        if (!bitonic_uniforms.is_valid()) return false;
    }
    return true;
}

bool NBNativeGPUPersistent::ensure_sort_capacity_rt(RenderingDevice *rd, int64_t required_power_of_two) {
    int64_t req = std::max<int64_t>(64, required_power_of_two);
    if (req <= sort_capacity && sort_pairs_buf.is_valid())
        return true;
    int64_t next_cap = 64;
    while (next_cap < req)
        next_cap *= 2;
    RID next_buf = rd->storage_buffer_create(uint32_t(next_cap * 16));
    if (!next_buf.is_valid())
        return false;
    RID old = sort_pairs_buf;
    sort_pairs_buf = next_buf;
    sort_capacity = next_cap;
    bool ok = rebuild_sort_uniforms_rt(rd);
    if (ok && render_tex_rid.is_valid())
        ok = rebuild_pack_uniforms_rt(rd);
    if (old.is_valid())
        rd->free_rid(old);
    return ok;
}

void NBNativeGPUPersistent::run_bitonic_sort_rt(RenderingDevice *rd, int64_t dispatch_count, int sort_mode) {
    if (sort_mode == 0 || dispatch_count <= 1)
        return;
    int64_t n = 2;
    while (n < dispatch_count)
        n <<= 1;
    if (!ensure_sort_capacity_rt(rd, n))
        return;
    if (!sort_key_uniforms[cur_slot].is_valid() || !bitonic_uniforms.is_valid())
        return;

    uint32_t groups = uint32_t((n + 63) / 64);
    PackedByteArray pc;
    pc.resize(16);
    uint32_t key_pc[4] = {uint32_t(n), uint32_t(sort_mode), 0u, 0u};
    std::memcpy(pc.ptrw(), key_pc, 16);

    int64_t list = rd->compute_list_begin();
    rd->compute_list_bind_compute_pipeline(list, sort_key_pipeline);
    rd->compute_list_bind_uniform_set(list, sort_key_uniforms[cur_slot], 0);
    rd->compute_list_set_push_constant(list, pc, 16);
    rd->compute_list_dispatch(list, groups, 1, 1);
    rd->compute_list_add_barrier(list);

    rd->compute_list_bind_compute_pipeline(list, bitonic_pipeline);
    rd->compute_list_bind_uniform_set(list, bitonic_uniforms, 0);
    for (uint32_t k = 2u; k <= uint32_t(n); k <<= 1u) {
        for (uint32_t j = k >> 1u; j > 0u; j >>= 1u) {
            uint32_t b_pc[4] = {j, k, uint32_t(n), 0u};
            std::memcpy(pc.ptrw(), b_pc, 16);
            rd->compute_list_set_push_constant(list, pc, 16);
            rd->compute_list_dispatch(list, groups, 1, 1);
            rd->compute_list_add_barrier(list);
        }
    }
    rd->compute_list_end();
}

bool NBNativeGPUPersistent::ensure_particle_capacity_rt(RenderingDevice *rd, int64_t required) {
    if (required <= particle_capacity && particles_buf[0].is_valid())
        return true;
    int64_t next_cap = std::max<int64_t>(256, particle_capacity ? particle_capacity * 2 : 256);
    while (next_cap < required)
        next_cap *= 2;
    if (next_cap > INT32_MAX / stride_bytes)
        return false;
    uint32_t new_size = uint32_t(next_cap * stride_bytes);
    RID next_buf[2];
    for (int s = 0; s < 2; ++s) {
        next_buf[s] = rd->storage_buffer_create(new_size);
        if (!next_buf[s].is_valid()) {
            for (int k = 0; k < s; ++k) rd->free_rid(next_buf[k]);
            return false;
        }
    }
    if (particles_buf[cur_slot].is_valid() && particle_capacity > 0) {
        rd->buffer_copy(particles_buf[cur_slot], next_buf[cur_slot], 0, 0, uint32_t(particle_capacity * stride_bytes));
    }
    RID old_buf[2] = {particles_buf[0], particles_buf[1]};
    particles_buf[0] = next_buf[0];
    particles_buf[1] = next_buf[1];
    particle_capacity = next_cap;
    bool ok = rebuild_sim_prep_compact_uniforms_rt(rd);
    if (ok && sort_pairs_buf.is_valid())
        ok = rebuild_sort_uniforms_rt(rd);
    if (ok && render_tex_rid.is_valid())
        ok = rebuild_pack_uniforms_rt(rd);
    for (int s = 0; s < 2; ++s)
        if (old_buf[s].is_valid()) rd->free_rid(old_buf[s]);
    return ok;
}

bool NBNativeGPUPersistent::ensure_birth_capacity_rt(RenderingDevice *rd, int64_t required) {
    int64_t req = std::max<int64_t>(1, required);
    if (req <= birth_capacity && births_buf.is_valid())
        return true;
    int64_t next_cap = std::max<int64_t>(64, birth_capacity ? birth_capacity * 2 : 256);
    while (next_cap < req)
        next_cap *= 2;
    if (next_cap > INT32_MAX / stride_bytes)
        return false;
    RID next_buf = rd->storage_buffer_create(uint32_t(next_cap * stride_bytes));
    if (!next_buf.is_valid()) return false;
    RID old = births_buf;
    births_buf = next_buf;
    birth_capacity = next_cap;
    bool ok = rebuild_sim_prep_compact_uniforms_rt(rd);
    if (old.is_valid()) rd->free_rid(old);
    return ok;
}

bool NBNativeGPUPersistent::ensure_param_capacity_rt(RenderingDevice *rd, int64_t required_bytes) {
    int64_t req = std::max<int64_t>(128, required_bytes);
    if (req <= param_capacity && params_buf.is_valid())
        return true;
    int64_t next_cap = std::max<int64_t>(req, param_capacity ? param_capacity * 2 : 512);
    RID next_buf = rd->storage_buffer_create(uint32_t(next_cap));
    if (!next_buf.is_valid()) return false;
    RID old = params_buf;
    params_buf = next_buf;
    param_capacity = next_cap;
    bool ok = rebuild_sim_prep_compact_uniforms_rt(rd);
    if (old.is_valid()) rd->free_rid(old);
    return ok;
}

bool NBNativeGPUPersistent::ensure_cpu_sprite_capacity_rt(RenderingDevice *rd, int64_t required_sprites) {
    int64_t req = std::max<int64_t>(1, required_sprites);
    if (req <= cpu_sprite_capacity && cpu_sprites_buf.is_valid())
        return true;
    int64_t next_cap = std::max<int64_t>(64, cpu_sprite_capacity ? cpu_sprite_capacity * 2 : 64);
    while (next_cap < req)
        next_cap *= 2;
    RID next_buf = rd->storage_buffer_create(uint32_t(next_cap * RENDER_ATTR_STRIDE * 16));
    if (!next_buf.is_valid()) return false;
    RID old = cpu_sprites_buf;
    cpu_sprites_buf = next_buf;
    cpu_sprite_capacity = next_cap;
    bool ok = render_tex_rid.is_valid() ? rebuild_pack_uniforms_rt(rd) : true;
    if (old.is_valid()) rd->free_rid(old);
    return ok;
}

bool NBNativeGPUPersistent::ensure_render_texture_rt(RenderingDevice *rd, int64_t required_particles) {
    int64_t req = std::max<int64_t>(64, required_particles);
    if (req <= render_particle_capacity && render_tex_rid.is_valid())
        return true;
    int64_t next_cap = std::max<int64_t>(256, render_particle_capacity ? render_particle_capacity * 2 : 256);
    while (next_cap < req)
        next_cap *= 2;
    int height = int(((next_cap + 1) * RENDER_ATTR_STRIDE + RENDER_TEX_WIDTH - 1) / RENDER_TEX_WIDTH);
    Ref<RDTextureFormat> fmt;
    fmt.instantiate();
    fmt->set_texture_type(RenderingDevice::TEXTURE_TYPE_2D);
    fmt->set_format(RenderingDevice::DATA_FORMAT_R32G32B32A32_SFLOAT);
    fmt->set_width(RENDER_TEX_WIDTH);
    fmt->set_height(height);
    fmt->set_depth(1);
    fmt->set_array_layers(1);
    fmt->set_mipmaps(1);
    fmt->set_usage_bits(RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
                        RenderingDevice::TEXTURE_USAGE_STORAGE_BIT |
                        RenderingDevice::TEXTURE_USAGE_CAN_UPDATE_BIT);
    Ref<RDTextureView> view;
    view.instantiate();
    PackedByteArray zero;
    zero.resize(RENDER_TEX_WIDTH * height * 16);
    zero.fill(0);
    TypedArray<PackedByteArray> data;
    data.append(zero);
    RID new_tex = rd->texture_create(fmt, view, data);
    if (!new_tex.is_valid())
        return false;
    RID old_tex = render_tex_rid;
    render_tex_rid = new_tex;
    render_tex_height = height;
    render_particle_capacity = next_cap;
    if (render_texture.is_valid())
        render_texture->set("texture_rd_rid", render_tex_rid);
    bool ok = rebuild_pack_uniforms_rt(rd);
    if (old_tex.is_valid())
        rd->free_rid(old_tex);
    return ok;
}

void NBNativeGPUPersistent::clear_rt(RenderingDevice *rd) {
    rd_disposed = true;
    clear_ext_rt(rd);
    if (render_texture.is_valid())
        render_texture->set("texture_rd_rid", RID());
    if (rd) {
        for (int s = 0; s < 2; ++s) {
            if (sim_uniforms[s].is_valid()) rd->free_rid(sim_uniforms[s]);
            if (prep_uniforms[s].is_valid()) rd->free_rid(prep_uniforms[s]);
            if (compact_uniforms[s].is_valid()) rd->free_rid(compact_uniforms[s]);
            if (pack_uniforms[s].is_valid()) rd->free_rid(pack_uniforms[s]);
            if (sort_key_uniforms[s].is_valid()) rd->free_rid(sort_key_uniforms[s]);
            sim_uniforms[s] = prep_uniforms[s] = compact_uniforms[s] = pack_uniforms[s] = sort_key_uniforms[s] = RID();
        }
        if (bitonic_uniforms.is_valid()) rd->free_rid(bitonic_uniforms);
        bitonic_uniforms = RID();
        for (RID h : {sim_pipeline, prep_pipeline, compact_pipeline, pack_pipeline,
                      sort_key_pipeline, bitonic_pipeline,
                      sim_shader, prep_shader, compact_shader, pack_shader,
                      sort_key_shader, bitonic_shader,
                      particles_buf[0], particles_buf[1], births_buf, params_buf,
                      output_count_buf, state_buf, render_params_buf, cpu_sprites_buf,
                      sort_pairs_buf, composite_cursor_buf, render_tex_rid}) {
            if (h.is_valid())
                rd->free_rid(h);
        }
        for (RID h : field_textures)
            if (h.is_valid()) rd->free_rid(h);
        for (RID h : field_samplers)
            if (h.is_valid()) rd->free_rid(h);
    }
    field_textures.clear();
    field_samplers.clear();
    sim_pipeline = prep_pipeline = compact_pipeline = pack_pipeline = sort_key_pipeline = bitonic_pipeline = RID();
    sim_shader = prep_shader = compact_shader = pack_shader = sort_key_shader = bitonic_shader = RID();
    particles_buf[0] = particles_buf[1] = births_buf = params_buf = RID();
    output_count_buf = state_buf = render_params_buf = cpu_sprites_buf = sort_pairs_buf = composite_cursor_buf = render_tex_rid = RID();
    particle_capacity = birth_capacity = param_capacity = cpu_sprite_capacity = render_particle_capacity = sort_capacity = 0;
    rd_initialized = false;
}

void NBNativeGPUPersistent::rt_init(Ref<NBNativeGPUPersistent> self, Dictionary program, Dictionary receipt) {
    RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device();
    if (!rd) {
        receipt["error"] = "Main RenderingDevice unavailable for persistent GPU particles.";
        return;
    }
    int64_t stride = program.get("stride_vec4", 48);
    if (stride < 48 || stride > 65536) {
        receipt["error"] = "Invalid persistent GPU particle stride.";
        return;
    }
    self->stride_vec4 = stride;
    self->stride_bytes = stride * 16;
    String err;
    self->sim_shader = compile_compute(rd, program.get("source", ""), err, program.get("effect_library", Dictionary()));
    if (!err.is_empty()) { self->clear_rt(rd); receipt["error"] = err; return; }
    self->prep_shader = compile_compute(rd, PREP_GLSL, err);
    if (!err.is_empty()) { self->clear_rt(rd); receipt["error"] = err; return; }
    self->compact_shader = compile_compute(rd, COMPACT_GLSL, err);
    if (!err.is_empty()) { self->clear_rt(rd); receipt["error"] = err; return; }
    self->pack_shader = compile_compute(rd, SPRITE_PACK_GLSL, err);
    if (!err.is_empty()) { self->clear_rt(rd); receipt["error"] = err; return; }
    self->sort_key_shader = compile_compute(rd, SORT_KEY_GLSL, err);
    if (!err.is_empty()) { self->clear_rt(rd); receipt["error"] = err; return; }
    self->bitonic_shader = compile_compute(rd, BITONIC_SORT_GLSL, err);
    if (!err.is_empty()) { self->clear_rt(rd); receipt["error"] = err; return; }

    self->sim_pipeline = rd->compute_pipeline_create(self->sim_shader);
    self->prep_pipeline = rd->compute_pipeline_create(self->prep_shader);
    self->compact_pipeline = rd->compute_pipeline_create(self->compact_shader);
    self->pack_pipeline = rd->compute_pipeline_create(self->pack_shader);
    self->sort_key_pipeline = rd->compute_pipeline_create(self->sort_key_shader);
    self->bitonic_pipeline = rd->compute_pipeline_create(self->bitonic_shader);
    if (!self->sim_pipeline.is_valid() || !self->prep_pipeline.is_valid() ||
        !self->compact_pipeline.is_valid() || !self->pack_pipeline.is_valid() ||
        !self->sort_key_pipeline.is_valid() || !self->bitonic_pipeline.is_valid()) {
        self->clear_rt(rd);
        receipt["error"] = "Persistent GPU compute pipeline creation failed.";
        return;
    }

    self->vector_field_specs = Array(program.get("vector_fields", Array())).duplicate(true);
    for (int n = 0; n < self->vector_field_specs.size(); ++n) {
        Dictionary field = self->vector_field_specs[n];
        RID tex = NBNativeVectorFieldGPU::create_texture(rd, field.get("resource", Variant()));
        RID samp = NBNativeVectorFieldGPU::create_sampler(rd, field.get("tiling", Vector3i(1, 1, 1)),
                                                         field.get("sampler_filter",""));
        self->field_textures.push_back(tex);
        self->field_samplers.push_back(samp);
        if (!tex.is_valid() || !samp.is_valid()) {
            self->clear_rt(rd);
            receipt["error"] = "Persistent GPU vector-field creation failed.";
            return;
        }
    }

    PackedByteArray zero16, zero64, zero_rp;
    zero16.resize(16); zero16.fill(0);
    zero64.resize(64); zero64.fill(0);
    uint32_t s_init[8] = {0u, 0u, 0u, uint32_t(stride), 0u, 1u, 1u, 0u};
    std::memcpy(zero64.ptrw(), s_init, 32);
    zero_rp.resize(288); zero_rp.fill(0);

    self->output_count_buf = rd->storage_buffer_create(16, zero16);
    self->state_buf = rd->storage_buffer_create(64, zero64, RenderingDevice::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
    self->render_params_buf = rd->storage_buffer_create(288, zero_rp);
    self->composite_cursor_buf = rd->storage_buffer_create(16, zero16);
    self->sort_pairs_buf = rd->storage_buffer_create(64 * 16);
    self->sort_capacity = 64;

    Array params = program.get("parameters", Array());
    int64_t param_bytes = std::max<int64_t>(128, (8 + params.size()) * 16);
    self->params_buf = rd->storage_buffer_create(uint32_t(param_bytes));
    self->param_capacity = param_bytes;
    self->births_buf = rd->storage_buffer_create(uint32_t(512 * self->stride_bytes));
    self->birth_capacity = 512;
    self->cpu_sprites_buf = rd->storage_buffer_create(uint32_t(64 * RENDER_ATTR_STRIDE * 16));
    self->cpu_sprite_capacity = 64;

    if (!self->output_count_buf.is_valid() || !self->state_buf.is_valid() ||
        !self->render_params_buf.is_valid() || !self->composite_cursor_buf.is_valid() ||
        !self->sort_pairs_buf.is_valid() || !self->params_buf.is_valid() ||
        !self->births_buf.is_valid() || !self->cpu_sprites_buf.is_valid() ||
        !self->ensure_particle_capacity_rt(rd, 256) ||
        !self->ensure_render_texture_rt(rd, 256)) {
        self->clear_rt(rd);
        receipt["error"] = "Persistent GPU buffer/texture allocation failed.";
        return;
    }

    self->rd_initialized = true;
    self->rd_disposed = false;
    {
        std::lock_guard<std::mutex> g(self->track_mutex);
        self->last_render_capacity = self->render_particle_capacity;
    }
    receipt["error"] = String();
}

String NBNativeGPUPersistent::initialize(const Dictionary &program) {
    if (rd_initialized && !rd_disposed)
        return String();
    Variant tex_var = ClassDB::instantiate("Texture2DRD");
    Ref<Texture2D> tex = Object::cast_to<Texture2D>(tex_var.get_validated_object());
    if (tex.is_null())
        return "Texture2DRD class is unavailable.";
    render_texture = tex;
    Dictionary receipt;
    render_call(callable_mp_static(&NBNativeGPUPersistent::rt_init)
                    .bind(Ref<NBNativeGPUPersistent>(this), program, receipt),
                true);
    String err = receipt.get("error", "Render thread failed to initialize persistent GPU backend.");
    if (!err.is_empty()) {
        std::lock_guard<std::mutex> g(track_mutex);
        last_error = err;
        render_texture.unref();
    }
    return err;
}

void NBNativeGPUPersistent::rt_seed(Ref<NBNativeGPUPersistent> self, PackedByteArray initial_bytes,
                                    int64_t initial_count) {
    RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device();
    if (!rd || !self->rd_initialized || self->rd_disposed)
        return;
    if (initial_count > 0) {
        if (!self->ensure_particle_capacity_rt(rd, initial_count))
            return;
        rd->buffer_update(self->particles_buf[self->cur_slot], 0, uint32_t(initial_bytes.size()), initial_bytes);
    }
    uint32_t s_data[8] = {uint32_t(initial_count), 0u, uint32_t(initial_count), uint32_t(self->stride_vec4),
                          0u, 1u, 1u, 0u};
    PackedByteArray sb;
    sb.resize(32);
    std::memcpy(sb.ptrw(), s_data, 32);
    rd->buffer_update(self->state_buf, 0, 32, sb);
    PackedByteArray oc;
    oc.resize(16);
    oc.fill(0);
    uint32_t ic = uint32_t(initial_count);
    std::memcpy(oc.ptrw(), &ic, 4);
    rd->buffer_update(self->output_count_buf, 0, 16, oc);
}

void NBNativeGPUPersistent::seed_particles(const PackedByteArray &initial_bytes, int64_t initial_count) {
    {
        std::lock_guard<std::mutex> g(track_mutex);
        active = true;
        last_readback_gen = ++dispatch_gen;
        cpu_upper_bound = initial_count;
        approx_alive.store(initial_count, std::memory_order_relaxed);
        pending_births.clear();
    }
    render_call(callable_mp_static(&NBNativeGPUPersistent::rt_seed)
                    .bind(Ref<NBNativeGPUPersistent>(this), initial_bytes, initial_count),
                false);
}

void NBNativeGPUPersistent::rt_reset_state(Ref<NBNativeGPUPersistent> self) {
    RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device();
    if (!rd || !self->rd_initialized || self->rd_disposed)
        return;
    uint32_t s_data[8] = {0u, 0u, 0u, uint32_t(self->stride_vec4), 0u, 1u, 1u, 0u};
    PackedByteArray sb;
    sb.resize(32);
    std::memcpy(sb.ptrw(), s_data, 32);
    rd->buffer_update(self->state_buf, 0, 32, sb);
    PackedByteArray oc;
    oc.resize(16);
    oc.fill(0);
    rd->buffer_update(self->output_count_buf, 0, 16, oc);
}

void NBNativeGPUPersistent::reset_state() {
    if (!rd_initialized || rd_disposed)
        return;
    {
        std::lock_guard<std::mutex> g(track_mutex);
        active = false;
        last_readback_gen = ++dispatch_gen;
        cpu_upper_bound = 0;
        approx_alive.store(0, std::memory_order_relaxed);
        pending_births.clear();
    }
    render_call(callable_mp_static(&NBNativeGPUPersistent::rt_reset_state)
                    .bind(Ref<NBNativeGPUPersistent>(this)),
                false);
}

void NBNativeGPUPersistent::accept_count_readback(PackedByteArray data, uint64_t generation) {
    if (data.size() < 4)
        return;
    uint32_t exact_alive = 0;
    std::memcpy(&exact_alive, data.ptr(), 4);
    std::lock_guard<std::mutex> g(track_mutex);
    if (generation < last_readback_gen)
        return;
    last_readback_gen = generation;
    while (!pending_births.empty() && pending_births.front().generation <= generation)
        pending_births.pop_front();
    int64_t births_after = 0;
    for (const auto &pb : pending_births)
        births_after += pb.count;
    approx_alive.store(int64_t(exact_alive), std::memory_order_relaxed);
    cpu_upper_bound = std::min(cpu_upper_bound, int64_t(exact_alive) + births_after);
}

void NBNativeGPUPersistent::rt_step(Ref<NBNativeGPUPersistent> self, PackedByteArray birth_bytes,
                                    int64_t birth_count, PackedByteArray param_bytes, int64_t upper_bound,
                                    uint64_t generation) {
    RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device();
    if (!rd || !self->rd_initialized || self->rd_disposed)
        return;
    if (!self->ensure_particle_capacity_rt(rd, std::max<int64_t>(1, upper_bound)) ||
        !self->ensure_birth_capacity_rt(rd, std::max<int64_t>(1, birth_count)) ||
        !self->ensure_param_capacity_rt(rd, param_bytes.size()))
        return;

    if (birth_count > 0 && !birth_bytes.is_empty())
        rd->buffer_update(self->births_buf, 0, uint32_t(birth_bytes.size()), birth_bytes);
    if (!param_bytes.is_empty())
        rd->buffer_update(self->params_buf, 0, uint32_t(param_bytes.size()), param_bytes);

    // Update birth_count (word 1) and readback_slot (word 7) in state_buf without clobbering prev_alive (word 0).
    PackedByteArray bc_bytes;
    bc_bytes.resize(4);
    uint32_t bc_u32 = uint32_t(birth_count);
    std::memcpy(bc_bytes.ptrw(), &bc_u32, 4);
    rd->buffer_update(self->state_buf, 4, 4, bc_bytes);

    uint32_t rb_slot = uint32_t(generation & 7ULL);
    PackedByteArray rb_slot_bytes;
    rb_slot_bytes.resize(4);
    std::memcpy(rb_slot_bytes.ptrw(), &rb_slot, 4);
    rd->buffer_update(self->state_buf, 28, 4, rb_slot_bytes);

    int slot = self->cur_slot;
    uint32_t dispatch_groups = uint32_t((std::max<int64_t>(1, upper_bound) + 63) / 64);

    int64_t list = rd->compute_list_begin();
    // Pass 0: prepare update_execution_index/count + append births + set params.data[0].w
    rd->compute_list_bind_compute_pipeline(list, self->prep_pipeline);
    rd->compute_list_bind_uniform_set(list, self->prep_uniforms[slot], 0);
    rd->compute_list_dispatch(list, dispatch_groups, 1, 1);
    rd->compute_list_add_barrier(list);

    // Pass 1: run exact unmodified simulation shader (bounds-checked on params.data[0].w)
    rd->compute_list_bind_compute_pipeline(list, self->sim_pipeline);
    rd->compute_list_bind_uniform_set(list, self->sim_uniforms[slot], 0);
    rd->compute_list_dispatch(list, dispatch_groups, 1, 1);
    rd->compute_list_add_barrier(list);

    // Pass 2: compact alive particles from slot -> 1 - slot and store output_count into state.prev_alive & ring slot
    rd->compute_list_bind_compute_pipeline(list, self->compact_pipeline);
    rd->compute_list_bind_uniform_set(list, self->compact_uniforms[slot], 0);
    rd->compute_list_dispatch(list, dispatch_groups, 1, 1);
    rd->compute_list_end();

    self->cur_slot = 1 - slot;

    // Non-blocking 4-byte async readback from per-generation ring slot to tighten upper bound & track alive count
    rd->buffer_get_data_async(
        self->state_buf,
        Callable(self.ptr(), "_accept_count_readback").bind(generation),
        32u + rb_slot * 4u, 4u);
}

bool NBNativeGPUPersistent::step(const PackedByteArray &birth_bytes, int64_t birth_count,
                                 const PackedByteArray &param_bytes) {
    if (!rd_initialized || rd_disposed)
        return false;
    int64_t upper_bound = 0;
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> g(track_mutex);
        active = true;
        gen = ++dispatch_gen;
        cpu_upper_bound += birth_count;
        upper_bound = cpu_upper_bound;
        if (birth_count > 0)
            pending_births.push_back({gen, birth_count});
        // Optimistically update approx_alive when births occur before first async callback arrives
        if (last_readback_gen == 0)
            approx_alive.store(cpu_upper_bound, std::memory_order_relaxed);
    }
    render_call(callable_mp_static(&NBNativeGPUPersistent::rt_step)
                    .bind(Ref<NBNativeGPUPersistent>(this), birth_bytes, birth_count, param_bytes, upper_bound, gen),
                false);
    return true;
}

PackedByteArray NBNativeGPUPersistent::build_render_params_bytes(const NBGPUSpritePackParams &p,
                                                                 int64_t pre_count, int64_t post_count,
                                                                 int64_t req_cap, uint32_t multi_mode,
                                                                 uint32_t cursor_phase) {
    PackedByteArray rp;
    rp.resize(288);
    rp.fill(0);
    float *f = reinterpret_cast<float *>(rp.ptrw());
    write_mat4_std430(f + 0, p.space_xform);
    write_basis_mat4_std430(f + 16, p.vector_xform);
    f[32] = float(p.camera_position.x);
    f[33] = float(p.camera_position.y);
    f[34] = float(p.camera_position.z);
    f[35] = p.has_camera ? 1.f : 0.f;
    f[36] = float(p.view_right.x);
    f[37] = float(p.view_right.y);
    f[38] = float(p.view_right.z);
    f[39] = float(p.facing_mode);
    f[40] = float(p.view_up.x);
    f[41] = float(p.view_up.y);
    f[42] = float(p.view_up.z);
    f[43] = float(p.alignment_mode);
    f[44] = float(p.view_forward.x);
    f[45] = float(p.view_forward.y);
    f[46] = float(p.view_forward.z);
    f[47] = float(p.shared_camera_offset);
    f[48] = float(p.coverage_forward.x);
    f[49] = float(p.coverage_forward.y);
    f[50] = float(p.coverage_forward.z);
    f[51] = p.coverage_enabled ? 1.f : 0.f;
    f[52] = p.coverage_blend.r;
    f[53] = p.coverage_blend.g;
    f[54] = p.coverage_blend.b;
    f[55] = p.coverage_blend.a;
    f[56] = float(p.pivot.x);
    f[57] = float(p.pivot.y);
    f[58] = float(p.min_blend_cm);
    f[59] = float(p.max_blend_cm);
    f[60] = float(p.coverage_width);
    f[61] = float(p.coverage_scale);
    f[62] = p.use_particle_camera_offset ? 1.f : 0.f;
    f[63] = float(p.context_slot);
    f[64] = float(p.view_col2.x);
    f[65] = float(p.view_col2.y);
    f[66] = float(p.view_col2.z);
    f[67] = float(req_cap);
    uint32_t flags = (p.gpu_visible ? 1u : 0u) |
                     ((uint32_t(p.sort_mode) & 15u) << 1u) |
                     ((multi_mode & 3u) << 5u) |
                     ((cursor_phase & 1u) << 7u);
    uint32_t u[4] = {uint32_t(pre_count), uint32_t(post_count), uint32_t(RENDER_TEX_WIDTH), flags};
    std::memcpy(rp.ptrw() + 272, u, 16);
    return rp;
}

void NBNativeGPUPersistent::rt_pack_sprites(Ref<NBNativeGPUPersistent> self, PackedByteArray render_param_bytes,
                                            PackedByteArray cpu_sprite_bytes, int64_t pre_count, int64_t post_count,
                                            int64_t required_render_cap, int64_t dispatch_count, int sort_mode) {
    RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device();
    if (!rd || !self->rd_initialized || self->rd_disposed)
        return;
    int64_t total_cpu = pre_count + post_count;
    if (!self->ensure_cpu_sprite_capacity_rt(rd, std::max<int64_t>(1, total_cpu)) ||
        !self->ensure_render_texture_rt(rd, std::max<int64_t>(64, required_render_cap)))
        return;
    {
        std::lock_guard<std::mutex> g(self->track_mutex);
        self->last_render_capacity = self->render_particle_capacity;
    }
    float maxcap_f = float(self->render_particle_capacity);
    std::memcpy(render_param_bytes.ptrw() + 268, &maxcap_f, 4);

    rd->buffer_update(self->render_params_buf, 0, uint32_t(render_param_bytes.size()), render_param_bytes);
    if (total_cpu > 0 && !cpu_sprite_bytes.is_empty())
        rd->buffer_update(self->cpu_sprites_buf, 0, uint32_t(cpu_sprite_bytes.size()), cpu_sprite_bytes);

    if (sort_mode != 0 && dispatch_count > 1)
        self->run_bitonic_sort_rt(rd, dispatch_count, sort_mode);

    uint32_t groups = uint32_t((std::max<int64_t>(1, dispatch_count) + 63) / 64);
    int64_t list = rd->compute_list_begin();
    rd->compute_list_bind_compute_pipeline(list, self->pack_pipeline);
    rd->compute_list_bind_uniform_set(list, self->pack_uniforms[self->cur_slot], 0);
    rd->compute_list_dispatch(list, groups, 1, 1);
    rd->compute_list_end();
}

void NBNativeGPUPersistent::pack_sprites(const NBGPUSpritePackParams &p, const PackedByteArray &cpu_sprites_bytes,
                                         int64_t pre_count, int64_t post_count) {
    if (!rd_initialized || rd_disposed)
        return;
    int64_t upper_gpu = 0;
    int64_t req_cap = 0;
    {
        std::lock_guard<std::mutex> g(track_mutex);
        upper_gpu = cpu_upper_bound;
        req_cap = pre_count + (p.gpu_visible ? upper_gpu : 0) + post_count + 1;
        packed_quad_limit = req_cap;
        if (req_cap > last_render_capacity)
            last_render_capacity = req_cap;
    }
    int64_t dispatch_count = std::max<int64_t>({int64_t(1), pre_count, post_count, p.gpu_visible ? upper_gpu : 0});
    int active_sort = (p.gpu_visible && upper_gpu > 1) ? p.sort_mode : 0;
    NBGPUSpritePackParams eff = p;
    eff.sort_mode = active_sort;
    PackedByteArray rp = build_render_params_bytes(eff, pre_count, post_count, req_cap, 0u, 0u);

    render_call(callable_mp_static(&NBNativeGPUPersistent::rt_pack_sprites)
                    .bind(Ref<NBNativeGPUPersistent>(this), rp, cpu_sprites_bytes, pre_count, post_count,
                          req_cap, dispatch_count, active_sort),
                false);
}

void NBNativeGPUPersistent::rt_pack_multi_sprites(Ref<NBNativeGPUPersistent> primary, Array segment_specs,
                                                  int64_t required_render_cap) {
    RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device();
    if (!rd || primary.is_null() || !primary->rd_initialized || primary->rd_disposed)
        return;
    if (!primary->ensure_render_texture_rt(rd, std::max<int64_t>(64, required_render_cap)))
        return;
    {
        std::lock_guard<std::mutex> g(primary->track_mutex);
        primary->last_render_capacity = primary->render_particle_capacity;
    }
    float maxcap_f = float(primary->render_particle_capacity);

    // Zero composite cursor {0, 0, 0, 0} before packing segments in draw order
    PackedByteArray zero16;
    zero16.resize(16);
    zero16.fill(0);
    rd->buffer_update(primary->composite_cursor_buf, 0, 16, zero16);

    for (int i = 0; i < segment_specs.size(); ++i) {
        Dictionary seg = segment_specs[i];
        bool is_gpu = bool(seg.get("is_gpu", false));
        PackedByteArray rp = seg.get("rp", PackedByteArray());
        if (rp.size() < 288)
            continue;
        std::memcpy(rp.ptrw() + 268, &maxcap_f, 4);

        if (!is_gpu) {
            int64_t cpu_count = int64_t(seg.get("cpu_count", 0));
            PackedByteArray cpu_bytes = seg.get("cpu_bytes", PackedByteArray());
            if (!primary->ensure_cpu_sprite_capacity_rt(rd, std::max<int64_t>(1, cpu_count)))
                continue;
            rd->buffer_update(primary->render_params_buf, 0, uint32_t(rp.size()), rp);
            if (cpu_count > 0 && !cpu_bytes.is_empty())
                rd->buffer_update(primary->cpu_sprites_buf, 0, uint32_t(cpu_bytes.size()), cpu_bytes);
            uint32_t groups = uint32_t((std::max<int64_t>(1, cpu_count) + 63) / 64);
            int64_t list = rd->compute_list_begin();
            rd->compute_list_bind_compute_pipeline(list, primary->pack_pipeline);
            rd->compute_list_bind_uniform_set(list, primary->pack_uniforms[primary->cur_slot], 0);
            rd->compute_list_dispatch(list, groups, 1, 1);
            rd->compute_list_end();
        } else {
            Ref<NBNativeGPUPersistent> g = seg.get("gpu", Variant());
            if (g.is_null() || !g->rd_initialized || g->rd_disposed)
                continue;
            int64_t dispatch_count = int64_t(seg.get("dispatch_count", 1));
            int sort_mode = int(seg.get("sort_mode", 0));
            rd->buffer_update(g->render_params_buf, 0, uint32_t(rp.size()), rp);
            if (sort_mode != 0 && dispatch_count > 1)
                g->run_bitonic_sort_rt(rd, dispatch_count, sort_mode);

            RID uset;
            bool transient = false;
            if (g.ptr() == primary.ptr()) {
                uset = primary->pack_uniforms[primary->cur_slot];
            } else {
                TypedArray<RDUniform> u;
                RID bufs[4] = {g->particles_buf[g->cur_slot], g->state_buf, g->render_params_buf, primary->cpu_sprites_buf};
                for (int b = 0; b < 4; ++b) {
                    Ref<RDUniform> item;
                    item.instantiate();
                    item->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
                    item->set_binding(b);
                    item->add_id(bufs[b]);
                    u.append(item);
                }
                Ref<RDUniform> img;
                img.instantiate();
                img->set_uniform_type(RenderingDevice::UNIFORM_TYPE_IMAGE);
                img->set_binding(4);
                img->add_id(primary->render_tex_rid);
                u.append(img);
                RID extra[2] = {g->sort_pairs_buf, primary->composite_cursor_buf};
                for (int e = 0; e < 2; ++e) {
                    Ref<RDUniform> item;
                    item.instantiate();
                    item->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
                    item->set_binding(5 + e);
                    item->add_id(extra[e]);
                    u.append(item);
                }
                uset = rd->uniform_set_create(u, g->pack_shader, 0);
                transient = true;
            }
            if (uset.is_valid()) {
                uint32_t groups = uint32_t((std::max<int64_t>(1, dispatch_count) + 63) / 64);
                int64_t list = rd->compute_list_begin();
                rd->compute_list_bind_compute_pipeline(list, g->pack_pipeline);
                rd->compute_list_bind_uniform_set(list, uset, 0);
                rd->compute_list_dispatch(list, groups, 1, 1);
                rd->compute_list_end();
                if (transient)
                    rd->free_rid(uset);
            }
        }
    }
}

void NBNativeGPUPersistent::pack_multi_sprites(const Ref<NBNativeGPUPersistent> &primary,
                                               const std::vector<NBGPUMultiPackSegment> &segments) {
    if (primary.is_null() || !primary->rd_initialized || primary->rd_disposed)
        return;
    int64_t total_req = 1;
    Array specs;
    uint32_t phase = 0u;
    for (const auto &seg : segments) {
        Dictionary d;
        if (!seg.is_gpu) {
            total_req += seg.cpu_count;
            NBGPUSpritePackParams dummy;
            dummy.gpu_visible = false;
            dummy.sort_mode = 0;
            d["is_gpu"] = false;
            d["cpu_count"] = seg.cpu_count;
            d["cpu_bytes"] = seg.cpu_sprites_bytes;
            d["rp"] = build_render_params_bytes(dummy, seg.cpu_count, 0, total_req, 2u, phase);
            specs.append(d);
            phase ^= 1u;
        } else {
            if (seg.gpu.is_null() || !seg.gpu->rd_initialized || seg.gpu->rd_disposed)
                continue;
            int64_t upper_gpu = 0;
            {
                std::lock_guard<std::mutex> g(seg.gpu->track_mutex);
                upper_gpu = seg.gpu->cpu_upper_bound;
            }
            int64_t vis_upper = seg.gpu_params.gpu_visible ? upper_gpu : 0;
            total_req += vis_upper;
            int active_sort = (seg.gpu_params.gpu_visible && upper_gpu > 1) ? seg.gpu_params.sort_mode : 0;
            NBGPUSpritePackParams eff = seg.gpu_params;
            eff.sort_mode = active_sort;
            d["is_gpu"] = true;
            d["gpu"] = seg.gpu;
            d["dispatch_count"] = std::max<int64_t>(1, vis_upper);
            d["sort_mode"] = active_sort;
            d["rp"] = build_render_params_bytes(eff, 0, 0, total_req, 1u, phase);
            specs.append(d);
            phase ^= 1u;
        }
    }
    if (specs.is_empty()) {
        // Ensure texel (0,0) is cleared to 0 sprites
        NBGPUSpritePackParams dummy;
        dummy.gpu_visible = false;
        Dictionary d;
        d["is_gpu"] = false;
        d["cpu_count"] = int64_t(0);
        d["cpu_bytes"] = PackedByteArray();
        d["rp"] = build_render_params_bytes(dummy, 0, 0, 1, 2u, 0u);
        specs.append(d);
    }
    {
        std::lock_guard<std::mutex> g(primary->track_mutex);
        primary->packed_quad_limit = total_req;
        if (total_req > primary->last_render_capacity)
            primary->last_render_capacity = total_req;
    }
    render_call(callable_mp_static(&NBNativeGPUPersistent::rt_pack_multi_sprites)
                    .bind(primary, specs, total_req),
                false);
}

void NBNativeGPUPersistent::rt_readback(Ref<NBNativeGPUPersistent> self, Dictionary receipt) {
    RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device();
    if (!rd || !self->rd_initialized || self->rd_disposed) {
        receipt["ok"] = false;
        return;
    }
    PackedByteArray st = rd->buffer_get_data(self->state_buf, 0, 16);
    if (st.size() < 4) {
        receipt["ok"] = false;
        return;
    }
    uint32_t count = 0;
    std::memcpy(&count, st.ptr(), 4);
    PackedByteArray bytes;
    if (count > 0) {
        uint32_t byte_len = uint32_t(int64_t(count) * self->stride_bytes);
        bytes = rd->buffer_get_data(self->particles_buf[self->cur_slot], 0, byte_len);
        if (bytes.size() != int64_t(byte_len)) {
            receipt["ok"] = false;
            return;
        }
    }
    {
        std::lock_guard<std::mutex> g(self->track_mutex);
        self->approx_alive.store(int64_t(count), std::memory_order_relaxed);
        self->cpu_upper_bound = int64_t(count);
        self->pending_births.clear();
        self->last_readback_gen = self->dispatch_gen;
    }
    receipt["ok"] = true;
    receipt["count"] = int64_t(count);
    receipt["bytes"] = bytes;
}

bool NBNativeGPUPersistent::readback(PackedByteArray &out_bytes, int64_t &out_count) {
    if (!rd_initialized || rd_disposed)
        return false;
    Dictionary receipt;
    render_call(callable_mp_static(&NBNativeGPUPersistent::rt_readback)
                    .bind(Ref<NBNativeGPUPersistent>(this), receipt),
                true);
    if (!bool(receipt.get("ok", false)))
        return false;
    out_count = int64_t(receipt["count"]);
    out_bytes = receipt["bytes"];
    return true;
}

void NBNativeGPUPersistent::rt_dispose(Ref<NBNativeGPUPersistent> self) {
    RenderingServer *rs = RenderingServer::get_singleton();
    RenderingDevice *rd = rs ? rs->get_rendering_device() : nullptr;
    self->clear_rt(rd);
    self->render_texture.unref();
}

void NBNativeGPUPersistent::dispose() {
    {
        std::lock_guard<std::mutex> g(track_mutex);
        active = false;
    }
    if (rd_initialized && !rd_disposed) {
        if (RenderingServer::get_singleton() && RenderingServer::get_singleton()->get_rendering_device()) {
            render_call(callable_mp_static(&NBNativeGPUPersistent::rt_dispose)
                            .bind(Ref<NBNativeGPUPersistent>(this)),
                        true);
        } else {
            rd_disposed = true;
            render_texture.unref();
        }
    } else {
        render_texture.unref();
    }
}

void clear_gpu_persistent_spirv_cache() {
    std::lock_guard<std::mutex> lk(g_gpu_persistent_spirv_mutex);
    g_gpu_persistent_spirv_cache.clear();
}

} // namespace godot
