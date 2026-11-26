#include "gpu_persistent.h"
#include <godot_cpp/classes/rd_sampler_state.hpp>
#include <godot_cpp/classes/rd_shader_source.hpp>
#include <godot_cpp/classes/rd_shader_spirv.hpp>
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_texture_view.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/texture2drd.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace godot {
namespace {

std::mutex g_depth_registry_mutex;
std::vector<NBNativeGPUPersistent *> g_depth_registry;
std::atomic<int> g_depth_registry_count{0};
std::atomic<uint64_t> g_last_depth_dispatch_frame{0};

void register_depth_emitter(NBNativeGPUPersistent *ptr) {
    std::lock_guard<std::mutex> lock(g_depth_registry_mutex);
    if (std::find(g_depth_registry.begin(), g_depth_registry.end(), ptr) == g_depth_registry.end()) {
        g_depth_registry.push_back(ptr);
        g_depth_registry_count.store(int(g_depth_registry.size()), std::memory_order_relaxed);
    }
}

void unregister_depth_emitter(NBNativeGPUPersistent *ptr) {
    std::lock_guard<std::mutex> lock(g_depth_registry_mutex);
    g_depth_registry.erase(std::remove(g_depth_registry.begin(), g_depth_registry.end(), ptr), g_depth_registry.end());
    g_depth_registry_count.store(int(g_depth_registry.size()), std::memory_order_relaxed);
}

void render_call_ext(const Callable &call, bool wait) {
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

Ref<RDUniform> make_ssbo_u(int binding, RID rid) {
    Ref<RDUniform> u;
    u.instantiate();
    u->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
    u->set_binding(binding);
    u->add_id(rid);
    return u;
}

Ref<RDUniform> make_img_u(int binding, RID rid) {
    Ref<RDUniform> u;
    u.instantiate();
    u->set_uniform_type(RenderingDevice::UNIFORM_TYPE_IMAGE);
    u->set_binding(binding);
    u->add_id(rid);
    return u;
}

Ref<RDUniform> make_sampler_tex_u(int binding, RID sampler, RID tex) {
    Ref<RDUniform> u;
    u.instantiate();
    u->set_uniform_type(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE);
    u->set_binding(binding);
    u->add_id(sampler);
    u->add_id(tex);
    return u;
}

bool compile_compute_ext(RenderingDevice *rd, const char *glsl, RID &shader, RID &pipeline) {
    Ref<RDShaderSource> src;
    src.instantiate();
    src->set_stage_source(RenderingDevice::SHADER_STAGE_COMPUTE, String(glsl));
    Ref<RDShaderSPIRV> spirv = rd->shader_compile_spirv_from_source(src);
    if (spirv.is_null() || !spirv->get_stage_compile_error(RenderingDevice::SHADER_STAGE_COMPUTE).is_empty())
        return false;
    shader = rd->shader_create_from_spirv(spirv);
    if (!shader.is_valid())
        return false;
    pipeline = rd->compute_pipeline_create(shader);
    if (!pipeline.is_valid()) {
        rd->free_rid(shader);
        shader = RID();
        return false;
    }
    return true;
}

// Zero-readback GPU Mesh Instancing pack shader:
// Packs 5 RGBA32F texels per instance: row0, row1, row2 (3x4 world transform), color, custom(age, nage, subimage, mat_rand)
constexpr const char *MESH_PACK_GLSL = R"GLSL(#version 450
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
layout(set = 0, binding = 0, std430) readonly buffer Particles { vec4 data[]; } particles;
layout(set = 0, binding = 1, std430) readonly buffer GpuState {
    uint prev_alive;
    uint birth_count;
    uint total_count;
    uint stride_vec4;
} state;
layout(set = 0, binding = 2, std430) readonly buffer MeshParams {
    mat4 space_xform;
    uvec4 dims; // x = tex_width, y = capacity, z = 0, w = 0
} mp;
layout(set = 0, binding = 3, rgba32f) uniform writeonly image2D out_tex;

vec3 u2g_pos(vec3 u) { return vec3(u.y, u.z, -u.x) * 0.01; }

mat3 quat_to_mat3(vec4 q) {
    float l = length(q);
    q = l > 1e-6 ? q / l : vec4(0.0, 0.0, 0.0, 1.0);
    float x = q.x, y = q.y, z = q.z, w = q.w;
    return mat3(
        vec3(1.0 - 2.0*(y*y + z*z), 2.0*(x*y + z*w),       2.0*(x*z - y*w)),
        vec3(2.0*(x*y - z*w),       1.0 - 2.0*(x*x + z*z), 2.0*(y*z + x*w)),
        vec3(2.0*(x*z + y*w),       2.0*(y*z - x*w),       1.0 - 2.0*(x*x + y*y))
    );
}

void write_texel(uint flat_idx, vec4 val) {
    uint w = max(mp.dims.x, 1u);
    imageStore(out_tex, ivec2(int(flat_idx % w), int(flat_idx / w)), val);
}

void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= mp.dims.y) return;
    uint base_tex = idx * 5u;
    if (idx >= state.prev_alive) {
        write_texel(base_tex + 0u, vec4(0.0));
        write_texel(base_tex + 1u, vec4(0.0));
        write_texel(base_tex + 2u, vec4(0.0));
        write_texel(base_tex + 3u, vec4(0.0));
        write_texel(base_tex + 4u, vec4(0.0));
        return;
    }
    uint pbase = idx * state.stride_vec4;
    vec3 pos_g = (mp.space_xform * vec4(u2g_pos(particles.data[pbase + 0u].xyz), 1.0)).xyz;
    vec4 color = particles.data[pbase + 4u];
    vec3 mscale = particles.data[pbase + 37u].xyz;
    if (length(mscale) < 1e-5) mscale = vec3(1.0);
    vec4 mq = particles.data[pbase + 39u];
    // Convert UE quat (x,y,z,w) into Godot basis
    vec4 gq = vec4(mq.x, mq.z, -mq.y, mq.w);
    mat3 rot = mat3(mp.space_xform) * quat_to_mat3(gq);
    vec3 c0 = rot[0] * mscale.x;
    vec3 c1 = rot[1] * mscale.z;
    vec3 c2 = rot[2] * mscale.y;
    write_texel(base_tex + 0u, vec4(c0.x, c1.x, c2.x, pos_g.x));
    write_texel(base_tex + 1u, vec4(c0.y, c1.y, c2.y, pos_g.y));
    write_texel(base_tex + 2u, vec4(c0.z, c1.z, c2.z, pos_g.z));
    write_texel(base_tex + 3u, color);
    write_texel(base_tex + 4u, vec4(
        particles.data[pbase + 0u].w,
        particles.data[pbase + 15u].w,
        particles.data[pbase + 2u].y,
        particles.data[pbase + 2u].z
    ));
}
)GLSL";

// Zero-readback GPU Ribbon segment generator:
// Packs 4 RGBA32F texels per ribbon node: left_pos_u, right_pos_v, color, normal_width
constexpr const char *RIBBON_PACK_GLSL = R"GLSL(#version 450
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
layout(set = 0, binding = 0, std430) readonly buffer Particles { vec4 data[]; } particles;
layout(set = 0, binding = 1, std430) readonly buffer GpuState {
    uint prev_alive;
    uint birth_count;
    uint total_count;
    uint stride_vec4;
} state;
layout(set = 0, binding = 2, std430) readonly buffer RibbonParams {
    mat4 space_xform;
    vec4 cam_pos_width; // xyz = camera_pos, w = default_width_m
    uvec4 dims;         // x = tex_width, y = capacity
} rp;
layout(set = 0, binding = 3, rgba32f) uniform writeonly image2D out_tex;

vec3 u2g_pos(vec3 u) { return vec3(u.y, u.z, -u.x) * 0.01; }

void write_texel(uint flat_idx, vec4 val) {
    uint w = max(rp.dims.x, 1u);
    imageStore(out_tex, ivec2(int(flat_idx % w), int(flat_idx / w)), val);
}

void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= rp.dims.y) return;
    uint base_tex = idx * 4u;
    uint alive = state.prev_alive;
    if (idx >= alive || alive < 2u) {
        write_texel(base_tex + 0u, vec4(0.0));
        write_texel(base_tex + 1u, vec4(0.0));
        write_texel(base_tex + 2u, vec4(0.0));
        write_texel(base_tex + 3u, vec4(0.0));
        return;
    }
    uint stride = state.stride_vec4;
    vec3 p_cur = (rp.space_xform * vec4(u2g_pos(particles.data[idx * stride + 0u].xyz), 1.0)).xyz;
    uint prev_i = idx > 0u ? idx - 1u : 0u;
    uint next_i = (idx + 1u < alive) ? idx + 1u : alive - 1u;
    vec3 p_prev = (rp.space_xform * vec4(u2g_pos(particles.data[prev_i * stride + 0u].xyz), 1.0)).xyz;
    vec3 p_next = (rp.space_xform * vec4(u2g_pos(particles.data[next_i * stride + 0u].xyz), 1.0)).xyz;
    vec3 tangent = p_next - p_prev;
    float tlen = length(tangent);
    tangent = tlen > 1e-5 ? tangent / tlen : vec3(0.0, 1.0, 0.0);
    vec3 to_cam = normalize(rp.cam_pos_width.xyz - p_cur + vec3(0.0, 0.0, 1e-5));
    vec3 side = cross(tangent, to_cam);
    float slen = length(side);
    side = slen > 1e-5 ? side / slen : vec3(1.0, 0.0, 0.0);
    float raw_w = particles.data[idx * stride + 3u].x * 0.01;
    float half_w = (raw_w > 1e-4 ? raw_w : rp.cam_pos_width.w) * 0.5;
    float u_coord = float(idx) / float(max(alive - 1u, 1u));
    vec3 normal = normalize(cross(side, tangent));
    write_texel(base_tex + 0u, vec4(p_cur - side * half_w, u_coord));
    write_texel(base_tex + 1u, vec4(p_cur + side * half_w, 1.0));
    write_texel(base_tex + 2u, particles.data[idx * stride + 4u]);
    write_texel(base_tex + 3u, vec4(normal, half_w * 2.0));
}
)GLSL";

// GPU Scene Depth-Buffer Collision compute shader (runs on main RenderingDevice inside CompositorEffect)
constexpr const char *DEPTH_COLLIDE_GLSL = R"GLSL(#version 450
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
layout(set = 0, binding = 0, std430) buffer Particles { vec4 data[]; } particles;
layout(set = 0, binding = 1, std430) readonly buffer GpuState {
    uint prev_alive;
    uint birth_count;
    uint total_count;
    uint stride_vec4;
} state;
layout(set = 0, binding = 2, std430) readonly buffer DepthParams {
    mat4 effect_xform;
    mat4 inv_effect_xform;
    mat4 view_xform;
    mat4 inv_view_xform;
    mat4 proj_mat;
    mat4 inv_proj_mat;
    vec4 col_params; // x = restitution, y = friction, z = thickness_m, w = 0
    vec4 vp_dims;    // x = width, y = height, z = 1/w, w = 1/h
} dp;
layout(set = 0, binding = 3) uniform sampler2D scene_depth;

vec3 u2g_pos(vec3 u) { return vec3(u.y, u.z, -u.x) * 0.01; }
vec3 g2u_pos(vec3 g) { return vec3(-g.z, g.x, g.y) * 100.0; }

vec3 reconstruct_view_pos(vec2 uv, float depth) {
    vec4 ndc = vec4(uv * 2.0 - 1.0, depth, 1.0);
    vec4 vp = dp.inv_proj_mat * ndc;
    return vp.xyz / max(abs(vp.w), 1e-6) * sign(vp.w);
}

void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= state.prev_alive) return;
    uint base = idx * state.stride_vec4;
    if (particles.data[base + 9u].w <= 0.5) return;

    vec3 local_g = u2g_pos(particles.data[base + 0u].xyz);
    vec3 world_g = (dp.effect_xform * vec4(local_g, 1.0)).xyz;
    vec3 view_p = (dp.view_xform * vec4(world_g, 1.0)).xyz;
    if (view_p.z >= -0.02) return; // Behind camera

    vec4 clip = dp.proj_mat * vec4(view_p, 1.0);
    if (abs(clip.w) < 1e-6) return;
    vec3 ndc = clip.xyz / clip.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) return;

    float d_scene = textureLod(scene_depth, uv, 0.0).r;
    if (d_scene <= 1e-6) return; // Far plane / skybox

    vec3 surf_v = reconstruct_view_pos(uv, d_scene);
    // In Godot view space, forward is -Z, so penetration means particle is farther (-view_p.z > -surf_v.z)
    float pen = (-view_p.z) - (-surf_v.z);
    if (pen <= 0.0 || pen > dp.col_params.z) return;

    // Reconstruct surface normal in view space via finite differences (with skybox/edge guards)
    float d_rx = textureLod(scene_depth, clamp(uv + vec2(dp.vp_dims.z, 0.0), vec2(0.0), vec2(1.0)), 0.0).r;
    float d_uy = textureLod(scene_depth, clamp(uv + vec2(0.0, dp.vp_dims.w), vec2(0.0), vec2(1.0)), 0.0).r;
    if (d_rx <= 1e-6)
        d_rx = textureLod(scene_depth, clamp(uv - vec2(dp.vp_dims.z, 0.0), vec2(0.0), vec2(1.0)), 0.0).r;
    if (d_uy <= 1e-6)
        d_uy = textureLod(scene_depth, clamp(uv - vec2(0.0, dp.vp_dims.w), vec2(0.0), vec2(1.0)), 0.0).r;
    vec3 p_rx = (d_rx > 1e-6) ? reconstruct_view_pos(uv + vec2(dp.vp_dims.z, 0.0), d_rx) : (surf_v + vec3(1e-3, 0.0, 0.0));
    vec3 p_uy = (d_uy > 1e-6) ? reconstruct_view_pos(uv + vec2(0.0, dp.vp_dims.w), d_uy) : (surf_v + vec3(0.0, 1e-3, 0.0));
    vec3 raw_n = cross(p_rx - surf_v, p_uy - surf_v);
    float raw_len2 = dot(raw_n, raw_n);
    vec3 n_view = (raw_len2 > 1e-12) ? (raw_n * inversesqrt(raw_len2)) : vec3(0.0, 0.0, 1.0);
    if (n_view.z < 0.0) n_view = -n_view; // Face camera

    vec3 n_world = normalize(mat3(dp.inv_view_xform) * n_view);
    vec3 vel_local_g = u2g_pos(particles.data[base + 1u].xyz);
    vec3 vel_world_g = mat3(dp.effect_xform) * vel_local_g;
    float vn = dot(vel_world_g, n_world);
    if (vn >= 0.0) return;

    float rest = clamp(dp.col_params.x, 0.0, 1.0);
    float fric = clamp(dp.col_params.y, 0.0, 1.0);
    vec3 v_norm = n_world * vn;
    vec3 v_tan = vel_world_g - v_norm;
    vec3 new_vel_world = v_tan * (1.0 - fric) - v_norm * rest;
    vec3 new_world_pos = (dp.inv_view_xform * vec4(surf_v + n_view * 0.015, 1.0)).xyz;

    vec3 new_local_g = (dp.inv_effect_xform * vec4(new_world_pos, 1.0)).xyz;
    vec3 new_local_vel_g = mat3(dp.inv_effect_xform) * new_vel_world;
    particles.data[base + 0u].xyz = g2u_pos(new_local_g);
    particles.data[base + 1u].xyz = g2u_pos(new_local_vel_g);
}
)GLSL";

void write_mat4_bytes(uint8_t *dst, const Transform3D &x) {
    float m[16] = {
        float(x.basis[0][0]), float(x.basis[1][0]), float(x.basis[2][0]), 0.0f,
        float(x.basis[0][1]), float(x.basis[1][1]), float(x.basis[2][1]), 0.0f,
        float(x.basis[0][2]), float(x.basis[1][2]), float(x.basis[2][2]), 0.0f,
        float(x.origin.x),    float(x.origin.y),    float(x.origin.z),    1.0f
    };
    std::memcpy(dst, m, sizeof(m));
}

void write_proj_bytes(uint8_t *dst, const Projection &p) {
    float m[16];
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            m[c * 4 + r] = float(p.columns[c][r]);
    std::memcpy(dst, m, sizeof(m));
}

} // namespace

void NBNativeGPUPersistent::_bind_methods() {
    ClassDB::bind_method(D_METHOD("_accept_count_readback", "data", "generation"), &NBNativeGPUPersistent::accept_count_readback);
    ClassDB::bind_method(D_METHOD("get_mesh_render_texture"), &NBNativeGPUPersistent::get_mesh_render_texture);
    ClassDB::bind_method(D_METHOD("get_ribbon_render_texture"), &NBNativeGPUPersistent::get_ribbon_render_texture);
    ClassDB::bind_method(D_METHOD("pack_mesh_instances", "space_xform"), &NBNativeGPUPersistent::pack_mesh_instances);
    ClassDB::bind_method(D_METHOD("pack_ribbon_segments", "space_xform", "cam_pos", "default_width"),
                         &NBNativeGPUPersistent::pack_ribbon_segments, DEFVAL(0.1f));
    ClassDB::bind_method(D_METHOD("set_depth_collision", "enabled", "restitution", "friction", "thickness_m"),
                         &NBNativeGPUPersistent::set_depth_collision, DEFVAL(0.5f), DEFVAL(0.2f), DEFVAL(0.25f));
    ClassDB::bind_method(D_METHOD("set_depth_effect_transform", "xform"), &NBNativeGPUPersistent::set_depth_effect_transform);
    ClassDB::bind_static_method("NBNativeGPUPersistent", D_METHOD("get_gpu_mesh_vertex_shader_snippet"),
                                &NBNativeGPUPersistent::get_gpu_mesh_vertex_shader_snippet);
    ClassDB::bind_static_method("NBNativeGPUPersistent", D_METHOD("get_gpu_ribbon_vertex_shader_snippet"),
                                &NBNativeGPUPersistent::get_gpu_ribbon_vertex_shader_snippet);
}

void NBNativeGPUPersistent::clear_ext_rt(RenderingDevice *rd) {
    if (depth_registered) {
        unregister_depth_emitter(this);
        depth_registered = false;
    }
    if (mesh_render_texture.is_valid())
        mesh_render_texture->set("texture_rd_rid", RID());
    if (ribbon_render_texture.is_valid())
        ribbon_render_texture->set("texture_rd_rid", RID());
    if (rd) {
        for (int s = 0; s < 2; ++s) {
            if (mesh_pack_uniforms[s].is_valid()) rd->free_rid(mesh_pack_uniforms[s]);
            if (ribbon_pack_uniforms[s].is_valid()) rd->free_rid(ribbon_pack_uniforms[s]);
            mesh_pack_uniforms[s] = ribbon_pack_uniforms[s] = RID();
        }
        for (RID h : {mesh_pack_pipeline, mesh_pack_shader, mesh_pack_params_buf, mesh_render_tex_rid,
                      ribbon_pack_pipeline, ribbon_pack_shader, ribbon_pack_params_buf, ribbon_render_tex_rid,
                      depth_collide_pipeline, depth_collide_shader, depth_collide_params_buf, depth_collide_sampler}) {
            if (h.is_valid())
                rd->free_rid(h);
        }
    }
    mesh_pack_pipeline = mesh_pack_shader = mesh_pack_params_buf = mesh_render_tex_rid = RID();
    ribbon_pack_pipeline = ribbon_pack_shader = ribbon_pack_params_buf = ribbon_render_tex_rid = RID();
    depth_collide_pipeline = depth_collide_shader = depth_collide_params_buf = depth_collide_sampler = RID();
    mesh_render_capacity = ribbon_render_capacity = 0;
    mesh_render_tex_height = ribbon_render_tex_height = 0;
}

bool NBNativeGPUPersistent::ensure_mesh_pack_rt(RenderingDevice *rd, int64_t required_particles) {
    if (!rd || !rd_initialized)
        return false;
    if (!mesh_pack_pipeline.is_valid()) {
        if (!compile_compute_ext(rd, MESH_PACK_GLSL, mesh_pack_shader, mesh_pack_pipeline))
            return false;
        PackedByteArray init_p;
        init_p.resize(80);
        init_p.fill(0);
        mesh_pack_params_buf = rd->storage_buffer_create(80, init_p);
    }
    int64_t cap = std::max<int64_t>(required_particles, 64);
    int64_t texels = cap * 5;
    int h = int((texels + RENDER_TEX_WIDTH - 1) / RENDER_TEX_WIDTH);
    if (h < 1) h = 1;
    if (!mesh_render_tex_rid.is_valid() || h > mesh_render_tex_height) {
        if (mesh_render_tex_rid.is_valid()) {
            for (int s = 0; s < 2; ++s) {
                if (mesh_pack_uniforms[s].is_valid()) {
                    rd->free_rid(mesh_pack_uniforms[s]);
                    mesh_pack_uniforms[s] = RID();
                }
            }
            rd->free_rid(mesh_render_tex_rid);
        }
        Ref<RDTextureFormat> fmt;
        fmt.instantiate();
        fmt->set_width(RENDER_TEX_WIDTH);
        fmt->set_height(h);
        fmt->set_format(RenderingDevice::DATA_FORMAT_R32G32B32A32_SFLOAT);
        fmt->set_usage_bits(RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice::TEXTURE_USAGE_STORAGE_BIT);
        Ref<RDTextureView> view;
        view.instantiate();
        mesh_render_tex_rid = rd->texture_create(fmt, view);
        mesh_render_tex_height = h;
        mesh_render_capacity = (int64_t(RENDER_TEX_WIDTH) * int64_t(h)) / 5;
        if (mesh_render_texture.is_null()) {
            Ref<Texture2DRD> t2;
            t2.instantiate();
            mesh_render_texture = t2;
        }
        mesh_render_texture->set("texture_rd_rid", mesh_render_tex_rid);
    }
    for (int s = 0; s < 2; ++s) {
        if (!mesh_pack_uniforms[s].is_valid() && particles_buf[s].is_valid()) {
            TypedArray<RDUniform> u;
            u.append(make_ssbo_u(0, particles_buf[s]));
            u.append(make_ssbo_u(1, state_buf));
            u.append(make_ssbo_u(2, mesh_pack_params_buf));
            u.append(make_img_u(3, mesh_render_tex_rid));
            mesh_pack_uniforms[s] = rd->uniform_set_create(u, mesh_pack_shader, 0);
        }
    }
    return mesh_pack_uniforms[cur_slot].is_valid();
}

bool NBNativeGPUPersistent::ensure_ribbon_pack_rt(RenderingDevice *rd, int64_t required_particles) {
    if (!rd || !rd_initialized)
        return false;
    if (!ribbon_pack_pipeline.is_valid()) {
        if (!compile_compute_ext(rd, RIBBON_PACK_GLSL, ribbon_pack_shader, ribbon_pack_pipeline))
            return false;
        PackedByteArray init_p;
        init_p.resize(96);
        init_p.fill(0);
        ribbon_pack_params_buf = rd->storage_buffer_create(96, init_p);
    }
    int64_t cap = std::max<int64_t>(required_particles, 64);
    int64_t texels = cap * 4;
    int h = int((texels + RENDER_TEX_WIDTH - 1) / RENDER_TEX_WIDTH);
    if (h < 1) h = 1;
    if (!ribbon_render_tex_rid.is_valid() || h > ribbon_render_tex_height) {
        if (ribbon_render_tex_rid.is_valid()) {
            for (int s = 0; s < 2; ++s) {
                if (ribbon_pack_uniforms[s].is_valid()) {
                    rd->free_rid(ribbon_pack_uniforms[s]);
                    ribbon_pack_uniforms[s] = RID();
                }
            }
            rd->free_rid(ribbon_render_tex_rid);
        }
        Ref<RDTextureFormat> fmt;
        fmt.instantiate();
        fmt->set_width(RENDER_TEX_WIDTH);
        fmt->set_height(h);
        fmt->set_format(RenderingDevice::DATA_FORMAT_R32G32B32A32_SFLOAT);
        fmt->set_usage_bits(RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice::TEXTURE_USAGE_STORAGE_BIT);
        Ref<RDTextureView> view;
        view.instantiate();
        ribbon_render_tex_rid = rd->texture_create(fmt, view);
        ribbon_render_tex_height = h;
        ribbon_render_capacity = (int64_t(RENDER_TEX_WIDTH) * int64_t(h)) / 4;
        if (ribbon_render_texture.is_null()) {
            Ref<Texture2DRD> t2;
            t2.instantiate();
            ribbon_render_texture = t2;
        }
        ribbon_render_texture->set("texture_rd_rid", ribbon_render_tex_rid);
    }
    for (int s = 0; s < 2; ++s) {
        if (!ribbon_pack_uniforms[s].is_valid() && particles_buf[s].is_valid()) {
            TypedArray<RDUniform> u;
            u.append(make_ssbo_u(0, particles_buf[s]));
            u.append(make_ssbo_u(1, state_buf));
            u.append(make_ssbo_u(2, ribbon_pack_params_buf));
            u.append(make_img_u(3, ribbon_render_tex_rid));
            ribbon_pack_uniforms[s] = rd->uniform_set_create(u, ribbon_pack_shader, 0);
        }
    }
    return ribbon_pack_uniforms[cur_slot].is_valid();
}

void NBNativeGPUPersistent::rt_pack_mesh(Ref<NBNativeGPUPersistent> self, Transform3D space_xform, int64_t dispatch_count) {
    RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device();
    if (!rd || self->rd_disposed || !self->rd_initialized)
        return;
    int64_t count = std::max<int64_t>(dispatch_count, 64);
    if (!self->ensure_mesh_pack_rt(rd, count))
        return;
    PackedByteArray pb;
    pb.resize(80);
    write_mat4_bytes(pb.ptrw(), space_xform);
    uint32_t dims[4] = {uint32_t(RENDER_TEX_WIDTH), uint32_t(std::min<int64_t>(count, self->mesh_render_capacity)), 0u, 0u};
    std::memcpy(pb.ptrw() + 64, dims, sizeof(dims));
    rd->buffer_update(self->mesh_pack_params_buf, 0, pb.size(), pb);
    int64_t cl = rd->compute_list_begin();
    rd->compute_list_bind_compute_pipeline(cl, self->mesh_pack_pipeline);
    rd->compute_list_bind_uniform_set(cl, self->mesh_pack_uniforms[self->cur_slot], 0);
    rd->compute_list_dispatch(cl, uint32_t((dims[1] + 63u) / 64u), 1u, 1u);
    rd->compute_list_end();
}

void NBNativeGPUPersistent::pack_mesh_instances(const Transform3D &space_xform) {
    int64_t upper = 0;
    {
        std::lock_guard<std::mutex> g(track_mutex);
        upper = std::max<int64_t>(cpu_upper_bound, approx_alive.load(std::memory_order_relaxed));
    }
    render_call_ext(callable_mp_static(&NBNativeGPUPersistent::rt_pack_mesh)
                        .bind(Ref<NBNativeGPUPersistent>(this), space_xform, upper),
                    false);
}

void NBNativeGPUPersistent::rt_pack_ribbon(Ref<NBNativeGPUPersistent> self, Transform3D space_xform,
                                           Vector3 cam_pos, float default_width, int64_t dispatch_count) {
    RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device();
    if (!rd || self->rd_disposed || !self->rd_initialized)
        return;
    int64_t count = std::max<int64_t>(dispatch_count, 64);
    if (!self->ensure_ribbon_pack_rt(rd, count))
        return;
    PackedByteArray pb;
    pb.resize(96);
    write_mat4_bytes(pb.ptrw(), space_xform);
    float cw[4] = {float(cam_pos.x), float(cam_pos.y), float(cam_pos.z), default_width};
    std::memcpy(pb.ptrw() + 64, cw, sizeof(cw));
    uint32_t dims[4] = {uint32_t(RENDER_TEX_WIDTH), uint32_t(std::min<int64_t>(count, self->ribbon_render_capacity)), 0u, 0u};
    std::memcpy(pb.ptrw() + 80, dims, sizeof(dims));
    rd->buffer_update(self->ribbon_pack_params_buf, 0, pb.size(), pb);
    int64_t cl = rd->compute_list_begin();
    rd->compute_list_bind_compute_pipeline(cl, self->ribbon_pack_pipeline);
    rd->compute_list_bind_uniform_set(cl, self->ribbon_pack_uniforms[self->cur_slot], 0);
    rd->compute_list_dispatch(cl, uint32_t((dims[1] + 63u) / 64u), 1u, 1u);
    rd->compute_list_end();
}

void NBNativeGPUPersistent::pack_ribbon_segments(const Transform3D &space_xform, const Vector3 &cam_pos, float default_width) {
    int64_t upper = 0;
    {
        std::lock_guard<std::mutex> g(track_mutex);
        upper = std::max<int64_t>(cpu_upper_bound, approx_alive.load(std::memory_order_relaxed));
    }
    render_call_ext(callable_mp_static(&NBNativeGPUPersistent::rt_pack_ribbon)
                        .bind(Ref<NBNativeGPUPersistent>(this), space_xform, cam_pos, default_width, upper),
                    false);
}

void NBNativeGPUPersistent::set_depth_collision(bool enabled, float restitution, float friction, float thickness_m) {
    std::lock_guard<std::mutex> g(track_mutex);
    depth_collision_enabled = enabled;
    depth_restitution = std::clamp(restitution, 0.0f, 1.0f);
    depth_friction = std::clamp(friction, 0.0f, 1.0f);
    depth_thickness_m = std::max(thickness_m, 0.01f);
    if (enabled && !depth_registered) {
        register_depth_emitter(this);
        depth_registered = true;
    } else if (!enabled && depth_registered) {
        unregister_depth_emitter(this);
        depth_registered = false;
    }
}

void NBNativeGPUPersistent::set_depth_effect_transform(const Transform3D &xform) {
    std::lock_guard<std::mutex> g(track_mutex);
    depth_effect_xform = xform;
}

bool NBNativeGPUPersistent::ensure_depth_collide_rt(RenderingDevice *rd) {
    if (!rd || !rd_initialized)
        return false;
    if (!depth_collide_pipeline.is_valid()) {
        if (!compile_compute_ext(rd, DEPTH_COLLIDE_GLSL, depth_collide_shader, depth_collide_pipeline))
            return false;
        PackedByteArray init_p;
        init_p.resize(416);
        init_p.fill(0);
        depth_collide_params_buf = rd->storage_buffer_create(416, init_p);
        Ref<RDSamplerState> ss;
        ss.instantiate();
        ss->set_min_filter(RenderingDevice::SAMPLER_FILTER_NEAREST);
        ss->set_mag_filter(RenderingDevice::SAMPLER_FILTER_NEAREST);
        ss->set_repeat_u(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
        ss->set_repeat_v(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
        depth_collide_sampler = rd->sampler_create(ss);
    }
    return depth_collide_pipeline.is_valid() && depth_collide_params_buf.is_valid() && depth_collide_sampler.is_valid();
}

void NBNativeGPUPersistent::apply_depth_collision_rt(RenderingDevice *rd, RID depth_tex, const Projection &cam_proj,
                                                     const Transform3D &cam_xform, const Vector2i &vp_size) {
    if (!rd || rd_disposed || !rd_initialized || !depth_tex.is_valid() || vp_size.x <= 0 || vp_size.y <= 0)
        return;
    bool enabled = false;
    float rest = 0.5f, fric = 0.2f, thick = 0.25f;
    Transform3D eff_xform;
    int64_t upper = 0;
    {
        std::lock_guard<std::mutex> g(track_mutex);
        enabled = depth_collision_enabled;
        rest = depth_restitution;
        fric = depth_friction;
        thick = depth_thickness_m;
        eff_xform = depth_effect_xform;
        upper = std::max<int64_t>(cpu_upper_bound, approx_alive.load(std::memory_order_relaxed));
    }
    if (!enabled || upper <= 0 || !ensure_depth_collide_rt(rd) || !particles_buf[cur_slot].is_valid())
        return;

    Transform3D view_xform = cam_xform.affine_inverse();
    Projection inv_proj = cam_proj.inverse();
    PackedByteArray pb;
    pb.resize(416);
    uint8_t *w = pb.ptrw();
    write_mat4_bytes(w + 0, eff_xform);
    write_mat4_bytes(w + 64, eff_xform.affine_inverse());
    write_mat4_bytes(w + 128, view_xform);
    write_mat4_bytes(w + 192, cam_xform);
    write_proj_bytes(w + 256, cam_proj);
    write_proj_bytes(w + 320, inv_proj);
    float cp[4] = {rest, fric, thick, 0.0f};
    float vd[4] = {float(vp_size.x), float(vp_size.y), 1.0f / float(vp_size.x), 1.0f / float(vp_size.y)};
    std::memcpy(w + 384, cp, sizeof(cp));
    std::memcpy(w + 400, vd, sizeof(vd));
    rd->buffer_update(depth_collide_params_buf, 0, pb.size(), pb);

    TypedArray<RDUniform> u;
    u.append(make_ssbo_u(0, particles_buf[cur_slot]));
    u.append(make_ssbo_u(1, state_buf));
    u.append(make_ssbo_u(2, depth_collide_params_buf));
    u.append(make_sampler_tex_u(3, depth_collide_sampler, depth_tex));
    RID uset = rd->uniform_set_create(u, depth_collide_shader, 0);
    if (!uset.is_valid())
        return;

    int64_t cl = rd->compute_list_begin();
    rd->compute_list_bind_compute_pipeline(cl, depth_collide_pipeline);
    rd->compute_list_bind_uniform_set(cl, uset, 0);
    rd->compute_list_dispatch(cl, uint32_t((upper + 63) / 64), 1u, 1u);
    rd->compute_list_end();
    rd->free_rid(uset);
}

bool NBNativeGPUPersistent::has_depth_collision_emitters() {
    return g_depth_registry_count.load(std::memory_order_relaxed) > 0;
}

void NBNativeGPUPersistent::dispatch_depth_collisions_rt(RenderingDevice *rd, RID depth_tex, const Projection &cam_proj,
                                                         const Transform3D &cam_xform, const Vector2i &vp_size) {
    if (g_depth_registry_count.load(std::memory_order_relaxed) <= 0)
        return;
    uint64_t frame_id = Engine::get_singleton() ? Engine::get_singleton()->get_process_frames() + 1ULL : 0ULL;
    if (frame_id != 0ULL) {
        uint64_t prev = g_last_depth_dispatch_frame.exchange(frame_id, std::memory_order_relaxed);
        if (prev == frame_id)
            return;
    }
    std::vector<NBNativeGPUPersistent *> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_depth_registry_mutex);
        if (g_depth_registry.empty())
            return;
        snapshot = g_depth_registry;
    }
    for (NBNativeGPUPersistent *emitter : snapshot) {
        if (emitter)
            emitter->apply_depth_collision_rt(rd, depth_tex, cam_proj, cam_xform, vp_size);
    }
}

String NBNativeGPUPersistent::get_gpu_mesh_vertex_shader_snippet() {
    return String(
        "uniform sampler2D angara_mesh_instances : filter_nearest, repeat_disable;\n"
        "// Inside vertex():\n"
        "// int w = textureSize(angara_mesh_instances, 0).x;\n"
        "// int b = INSTANCE_ID * 5;\n"
        "// vec4 r0 = texelFetch(angara_mesh_instances, ivec2((b+0)%w, (b+0)/w), 0);\n"
        "// vec4 r1 = texelFetch(angara_mesh_instances, ivec2((b+1)%w, (b+1)/w), 0);\n"
        "// vec4 r2 = texelFetch(angara_mesh_instances, ivec2((b+2)%w, (b+2)/w), 0);\n"
        "// COLOR = texelFetch(angara_mesh_instances, ivec2((b+3)%w, (b+3)/w), 0);\n"
        "// INSTANCE_CUSTOM = texelFetch(angara_mesh_instances, ivec2((b+4)%w, (b+4)/w), 0);\n"
        "// mat4 m = mat4(vec4(r0.x,r1.x,r2.x,0), vec4(r0.y,r1.y,r2.y,0), vec4(r0.z,r1.z,r2.z,0), vec4(r0.w,r1.w,r2.w,1));\n"
        "// VERTEX = (m * vec4(VERTEX, 1.0)).xyz;\n");
}

String NBNativeGPUPersistent::get_gpu_ribbon_vertex_shader_snippet() {
    return String(
        "uniform sampler2D angara_ribbon_segments : filter_nearest, repeat_disable;\n"
        "// 4 texels per node: left_pos_u, right_pos_v, color, normal_width\n");
}

} // namespace godot
