#include "grid_flip.h"
#include "builtin_compute.h"
#include <godot_cpp/classes/rd_shader_source.hpp>
#include <godot_cpp/classes/rd_shader_spirv.hpp>
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_texture_view.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

namespace godot::nbflip {

namespace {
struct CachedMainPass {
    RID shader;
    RID pipeline;
};
std::mutex g_flip_cache_mutex;
std::unordered_map<std::string, CachedMainPass> g_main_rd_passes;
RenderingDevice *g_cached_main_rd = nullptr;

Ref<RDUniform> ssbo_uniform(int binding, RID rid) {
    Ref<RDUniform> u;
    u.instantiate();
    u->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
    u->set_binding(binding);
    u->add_id(rid);
    return u;
}

Ref<RDUniform> img_uniform(int binding, RID rid) {
    Ref<RDUniform> u;
    u.instantiate();
    u->set_uniform_type(RenderingDevice::UNIFORM_TYPE_IMAGE);
    u->set_binding(binding);
    u->add_id(rid);
    return u;
}

const char *kSeedTankGLSL = R"GLSL(
#version 450
layout(local_size_x=64,local_size_y=1,local_size_z=1) in;
struct Particle { vec4 pos_m; vec4 vel_p; };
layout(set=0,binding=0,std430) writeonly buffer Particles { Particle p[]; } parts;
layout(push_constant,std430) uniform Push {
    vec4 bmin_maxy;      // xyz=bounds_min, w=max_y
    vec4 cell_sz_pad;    // xyz=cell_size, w=0
    ivec4 cmin_ppc;      // xyz=cell_min (ix0, iy0, iz0), w=ppc
    ivec4 cspan_seed;    // xyz=cell_span (nx_f, ny_f, nz_f), w=rng_seed
    ivec4 cap_pad;       // x=tank_count, y=max_particles, zw=compiled call ID and counter
    vec4 init_vel_flag;  // xyz=initial_vel_m_s, w=rfx_tank_profile_flag
    ivec4 gsize_pad;     // xyz=grid_size (nx, ny, nz), w=emitter seed
} pc;
uint pcg_hash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
float rand01(inout uint s) {
    s = pcg_hash(s);
    return float(s & 0x00ffffffu) / float(0x01000000u);
}
vec3 tank_offset(ivec3 cell, int layer) {
    // The first pass places one particle at every cell center. UE assigns
    // IDs over the full tank before rejecting the closed boundary cells.
    if (layer == 0) return vec3(0.5);
    int height = pc.cmin_ppc.y + pc.cspan_seed.y;
    int row = cell.x + pc.gsize_pad.x * (cell.y + height * layer);
    uint id = uint(pc.gsize_pad.z - 1 - cell.z + pc.gsize_pad.z * row);
    uvec3 v = uvec3(id, uint(pc.cap_pad.z), uint(pc.cap_pad.w) | (uint(pc.gsize_pad.w) << 16u));
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    vec3 draw = vec3(v >> 8u) * (1.0 / 16777216.0);
    return vec3(draw.y, draw.z, 1.0 - draw.x);
}
void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= uint(pc.cap_pad.y)) return;
    if (idx >= uint(pc.cap_pad.x)) {
        parts.p[idx].pos_m = vec4(0.0);
        parts.p[idx].vel_p = vec4(0.0);
        return;
    }
    int ppc = max(pc.cmin_ppc.w, 1);
    int cell_linear = int(idx) / ppc;
    int sub = int(idx) - cell_linear * ppc;
    int nx_f = max(pc.cspan_seed.x, 1);
    int nz_f = max(pc.cspan_seed.z, 1);
    int ix = pc.cmin_ppc.x + (cell_linear % nx_f);
    int tmp = cell_linear / nx_f;
    int iz = pc.cmin_ppc.z + (tmp % nz_f);
    int iy = pc.cmin_ppc.y + (tmp / nz_f);

    const vec3 SUB_OFF[8] = vec3[8](
        vec3(0.25, 0.25, 0.25), vec3(0.75, 0.25, 0.75),
        vec3(0.75, 0.75, 0.25), vec3(0.25, 0.75, 0.75),
        vec3(0.75, 0.25, 0.25), vec3(0.25, 0.75, 0.25),
        vec3(0.25, 0.25, 0.75), vec3(0.75, 0.75, 0.75)
    );
    vec3 local_u;
    if (pc.cap_pad.w > 0) {
        local_u = tank_offset(ivec3(ix, iy, iz), sub);
    } else {
        uint s = uint(pc.cspan_seed.w) ^ (idx * 1664525u + 1013904223u);
        vec3 base = sub < 8 ? SUB_OFF[sub] : vec3(rand01(s), rand01(s), rand01(s));
        vec3 jitter = vec3(rand01(s) - 0.5, rand01(s) - 0.5, rand01(s) - 0.5) * 0.35;
        local_u = clamp(base + jitter, vec3(0.05), vec3(0.95));
    }
    vec3 x0 = pc.bmin_maxy.xyz + vec3(float(ix), float(iy), float(iz)) * pc.cell_sz_pad.xyz;
    vec3 pos = x0 + local_u * pc.cell_sz_pad.xyz;
    float max_y = pc.bmin_maxy.w;
    float alive = 1.0;
    if (pos.y > max_y) {
        alive = 0.0;
    }
    float vel_mask = 1.0;
    if (pc.init_vel_flag.w > 0.5) {
        // Exact UE RFX_TankInitialProfile reservoir profile (UE +X = Godot -Z, UE +Y = Godot +X, UE +Z = Godot +Y)
        float u = 1.0 - (float(iz) + 0.5) / float(max(pc.gsize_pad.z, 1));
        float v = (float(ix) + 0.5) / float(max(pc.gsize_pad.x, 1));
        float wz = (float(iy) + 0.5) / float(max(pc.gsize_pad.y, 1));
        float start = 0.763 + 0.046 * cos(6.28318 * v);
        float crest = smoothstep(start, start + 0.132, u);
        float high = 0.605 + 0.078 * sin(6.28318 * v) + 0.025 * cos(18.85 * v);
        float h = mix(0.237, high, crest);
        if (wz > h) {
            alive = 0.0;
        }
        // Dam-break reservoir starts quiescent; gravity + RFXReleaseFlow drive the front (matches UE C217/C229/C279)
        vel_mask = 0.0;
    }
    parts.p[idx].pos_m = vec4(pos, alive);
    parts.p[idx].vel_p = vec4(pc.init_vel_flag.xyz * (alive * vel_mask), 0.0);
}
)GLSL";

const char *kEmitNozzleGLSL = R"GLSL(
#version 450
layout(local_size_x=64,local_size_y=1,local_size_z=1) in;
struct Particle { vec4 pos_m; vec4 vel_p; };
layout(set=0,binding=0,std430) buffer Particles { Particle p[]; } parts;
layout(set=0,binding=1,r16f) uniform readonly image3D sdf_grid;
layout(push_constant,std430) uniform Push {
    vec4 center_rad;    // xyz=nozzle_pos, w=radius
    vec4 scale_mode;    // xyz=non_uniform_scale or box_half_extents, w=mode_flags (bit0=use_cone, bit1=box_mode, bit2=subtick_advect, bit3=no_interp, bit4=kill_inside_sdf)
    vec4 base_vel_dt;   // xyz=emit_vel, w=dt
    vec4 cone_axis_ang; // xyz=cone_axis, w=half_angle_rad
    vec4 cone_spd_fall; // x=speed_min, y=speed_max, z=falloff, w=dist_exp
    ivec4 cursor_cnt;   // x=count, y=write_cursor, z=wrap_min, w=max_particles
    vec4 sdf_bmin_seed; // xyz=bounds_min, w=intBitsToFloat(emitter_tick_counter)
    vec4 sdf_inv_ext;   // xyz=1.0/(bounds_max - bounds_min), w=intBitsToFloat(spawn_start_instance)
} pc;
// Matches NiagaraEmitterInstanceShader.usf rand4() + non-deterministic GPU rand_float().
float ue_rand4_x(int s1, int s2, int s3, int s4) {
    ivec4 v = ivec4(s4, s1, s2, s3) * 1664525 + 1013904223;
    v.x += v.y * v.w;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v.w += v.y * v.z;
    v.x += v.y * v.w;
    return float((v.x >> 8) & 0x00ffffff) / 16777216.0;
}
float ue_rand_float(float x, int tid, int tick_counter, inout int rc) {
    rc -= 1;
    return ue_rand4_x(tid, tick_counter, tid, rc) * x;
}
void main() {
    uint i = gl_GlobalInvocationID.x;
    if (i >= uint(pc.cursor_cnt.x)) return;
    int max_p = pc.cursor_cnt.w;
    int wrap_min = clamp(pc.cursor_cnt.z, 0, max(max_p - 1, 0));
    int ring_len = max(max_p - wrap_min, 1);
    int rel = (max(pc.cursor_cnt.y - wrap_min, 0) + int(i)) % ring_len;
    int slot = wrap_min + rel;

    int tick_counter = floatBitsToInt(pc.sdf_bmin_seed.w);
    int spawn_start = floatBitsToInt(pc.sdf_inv_ext.w);
    int tid = spawn_start + int(i);
    int rc = -1;
    const float TWO_PI = 6.283185307179586;

    int flags = int(round(pc.scale_mode.w));
    vec3 pos = pc.center_rad.xyz;
    if ((flags & 2) != 0) {
        vec3 u_ue = vec3(
            ue_rand_float(2.0, tid, tick_counter, rc) - 1.0,
            ue_rand_float(2.0, tid, tick_counter, rc) - 1.0,
            ue_rand_float(2.0, tid, tick_counter, rc) - 1.0
        );
        pos += vec3(u_ue.y, u_ue.z, -u_ue.x) * pc.scale_mode.xyz;
    } else {
        float phi = ue_rand_float(TWO_PI, tid, tick_counter, rc);
        float cos_t = -1.0 + ue_rand_float(2.0, tid, tick_counter, rc);
        float r3 = ue_rand_float(1.0, tid, tick_counter, rc);
        float sin_t = sqrt(max(0.0, 1.0 - cos_t * cos_t));
        vec3 dir_ue = vec3(cos(phi) * sin_t, sin(phi) * sin_t, cos_t) * pow(max(0.0, r3), 0.333333);
        pos += vec3(dir_ue.y, dir_ue.z, -dir_ue.x) * pc.center_rad.w * pc.scale_mode.xyz;
    }

    bool killed = false;
    if ((flags & 16) != 0) {
        ivec3 ssz = imageSize(sdf_grid);
        vec3 uvw = (pos - pc.sdf_bmin_seed.xyz) * pc.sdf_inv_ext.xyz;
        if (ssz.x > 1 && all(greaterThanEqual(uvw, vec3(0.0))) && all(lessThanEqual(uvw, vec3(1.0)))) {
            vec3 tc = clamp(uvw * vec3(ssz) - 0.5, vec3(0.0), vec3(ssz - 1));
            ivec3 i0 = ivec3(floor(tc));
            ivec3 i1 = min(i0 + ivec3(1), ssz - 1);
            vec3 f = tc - vec3(i0);
            float c000 = imageLoad(sdf_grid, ivec3(i0.x, i0.y, i0.z)).r;
            float c100 = imageLoad(sdf_grid, ivec3(i1.x, i0.y, i0.z)).r;
            float c010 = imageLoad(sdf_grid, ivec3(i0.x, i1.y, i0.z)).r;
            float c110 = imageLoad(sdf_grid, ivec3(i1.x, i1.y, i0.z)).r;
            float c001 = imageLoad(sdf_grid, ivec3(i0.x, i0.y, i1.z)).r;
            float c101 = imageLoad(sdf_grid, ivec3(i1.x, i0.y, i1.z)).r;
            float c011 = imageLoad(sdf_grid, ivec3(i0.x, i1.y, i1.z)).r;
            float c111 = imageLoad(sdf_grid, ivec3(i1.x, i1.y, i1.z)).r;
            float c00 = mix(c000, c100, f.x);
            float c10 = mix(c010, c110, f.x);
            float c01 = mix(c001, c101, f.x);
            float c11 = mix(c011, c111, f.x);
            float sdf_val = mix(mix(c00, c10, f.y), mix(c01, c11, f.y), f.z);
            if (sdf_val < 0.0) {
                killed = true;
            }
        }
    }

    vec3 vel = pc.base_vel_dt.xyz;
    if ((flags & 1) != 0) {
        float spd = pc.cone_spd_fall.x;
        if (abs(pc.cone_spd_fall.y - pc.cone_spd_fall.x) > 1e-6) {
            spd = pc.cone_spd_fall.x + ue_rand_float(pc.cone_spd_fall.y - pc.cone_spd_fall.x, tid, tick_counter, rc);
        }
        vec3 axis = pc.cone_axis_ang.xyz;
        float al = length(axis);
        axis = al > 1e-5 ? axis / al : vec3(0.0, 1.0, 0.0);
        float half_ang = clamp(pc.cone_axis_ang.w, 1e-5, 1.5697);
        float dist_exp = pc.cone_spd_fall.w > 0.0 ? pc.cone_spd_fall.w : 0.5;
        float u0 = ue_rand_float(1.0, tid, tick_counter, rc);
        float u1 = ue_rand_float(1.0, tid, tick_counter, rc);
        float u2 = ue_rand_float(1.0, tid, tick_counter, rc);
        float r_dist = pow(max(0.0, u1), dist_exp) * tan(half_ang) * u0;
        vec3 cone_ue = vec3(u0, r_dist * cos(TWO_PI * u2), r_dist * sin(TWO_PI * u2));
        float lsq = dot(cone_ue, cone_ue);
        vec3 cone_dir_ue = lsq >= 1e-10 ? cone_ue * inversesqrt(lsq) : vec3(1.0, 0.0, 0.0);
        float fo = pc.cone_spd_fall.z;
        if (fo > 0.0) {
            float cos_half = cos(half_ang);
            float remapped = clamp((cone_dir_ue.x - cos_half) / max(1.0 - cos_half, 1e-6), 0.0, 1.0);
            spd *= pow(max(remapped, 0.0), max(fo, 1e-4));
        }
        vec3 axis_ue = vec3(-axis.z, axis.x, axis.y);
        float w_q = 1.0 + axis_ue.x;
        vec4 q = (w_q >= 1e-6) ? normalize(vec4(0.0, -axis_ue.z, axis_ue.y, w_q)) : vec4(0.0, 0.0, 1.0, 0.0);
        vec3 qv = q.xyz;
        vec3 rot_ue = qv * (2.0 * dot(qv, cone_dir_ue)) + (q.w * q.w - dot(qv, qv)) * cone_dir_ue + (2.0 * q.w) * cross(qv, cone_dir_ue);
        vec3 dir = vec3(rot_ue.y, rot_ue.z, -rot_ue.x);
        vel += dir * spd;
    }
    if (!killed && (flags & 4) != 0 && pc.base_vel_dt.w > 0.0 && (flags & 8) == 0) {
        pos += vel * (ue_rand_float(1.0, tid, tick_counter, rc) * pc.base_vel_dt.w);
    }
    float alive_w = killed ? 0.0 : ((flags & 8) != 0 ? 2.0 : 1.0);
    parts.p[slot].pos_m = vec4(pos, alive_w);
    parts.p[slot].vel_p = vec4(killed ? vec3(0.0) : vel, 0.0);
}
)GLSL";

const char *kP2GGLSL = R"GLSL(
#version 450
layout(local_size_x=64,local_size_y=1,local_size_z=1) in;
struct Particle { vec4 pos_m; vec4 vel_p; };
layout(set=0,binding=0,std430) readonly buffer Particles { Particle p[]; } parts;
layout(set=0,binding=1,std430) buffer Accum { int a[]; } accum; // 4 ints/cell: vx,vy,vz,w (fixed-point * 4096)
layout(set=0,binding=2,std430) buffer NQCount { int c[]; } nq_cnt;
layout(push_constant,std430) uniform Push {
    vec4 bmin_cnt;   // xyz=bounds_min, w=particle_count
    vec4 bmax_dt;    // xyz=bounds_max, w=dt
    ivec4 gsize;     // xyz=grid_size, w=neighbor_mode | (max_ppc << 8)
} pc;
void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= uint(pc.bmin_cnt.w)) return;
    vec4 pos4 = parts.p[idx].pos_m;
    if (pos4.w <= 0.0 || pos4.w > 1.5) return;
    vec3 pos = pos4.xyz;
    if (any(lessThan(pos, pc.bmin_cnt.xyz)) || any(greaterThan(pos, pc.bmax_dt.xyz))) return;
    vec3 vel = parts.p[idx].vel_p.xyz;
    ivec3 sz = pc.gsize.xyz;
    const float SCALE = 4096.0;
    if (pc.gsize.w != 0) {
        vec3 uvw = clamp((pos - pc.bmin_cnt.xyz) / max(pc.bmax_dt.xyz - pc.bmin_cnt.xyz, vec3(1e-5)), vec3(0.0), vec3(0.999999));
        ivec3 nq = ivec3(floor(uvw * vec3(sz)));
        int vx_i = int(round(vel.x * SCALE));
        int vy_i = int(round(vel.y * SCALE));
        int vz_i = int(round(vel.z * SCALE));
        int w_i = int(SCALE);
        for (int dz = -1; dz <= 0; ++dz) {
            int iz = nq.z + dz;
            if (iz < 0 || iz >= sz.z) continue;
            for (int dy = 0; dy <= 1; ++dy) {
                int iy = nq.y + dy;
                if (iy < 0 || iy >= sz.y) continue;
                for (int dx = 0; dx <= 1; ++dx) {
                    int ix = nq.x + dx;
                    if (ix < 0 || ix >= sz.x) continue;
                    int cell = (ix + sz.x * (iy + sz.y * iz)) * 4;
                    atomicAdd(accum.a[cell + 0], vx_i);
                    atomicAdd(accum.a[cell + 1], vy_i);
                    atomicAdd(accum.a[cell + 2], vz_i);
                    atomicAdd(accum.a[cell + 3], w_i);
                }
            }
        }
        return;
    }
    vec3 uvw = clamp((pos - pc.bmin_cnt.xyz) / max(pc.bmax_dt.xyz - pc.bmin_cnt.xyz, vec3(1e-5)), vec3(0.0), vec3(0.9999));
    vec3 gp = uvw * vec3(sz) - 0.5;
    ivec3 base = ivec3(floor(gp));
    vec3 f = gp - vec3(base);
    for (int dz = 0; dz <= 1; ++dz) {
        int iz = clamp(base.z + dz, 0, sz.z - 1);
        float wz = dz == 0 ? (1.0 - f.z) : f.z;
        for (int dy = 0; dy <= 1; ++dy) {
            int iy = clamp(base.y + dy, 0, sz.y - 1);
            float wy = dy == 0 ? (1.0 - f.y) : f.y;
            for (int dx = 0; dx <= 1; ++dx) {
                int ix = clamp(base.x + dx, 0, sz.x - 1);
                float wx = dx == 0 ? (1.0 - f.x) : f.x;
                float w = wx * wy * wz;
                if (w < 1e-5) continue;
                int cell = (ix + sz.x * (iy + sz.y * iz)) * 4;
                atomicAdd(accum.a[cell + 0], int(round(vel.x * w * SCALE)));
                atomicAdd(accum.a[cell + 1], int(round(vel.y * w * SCALE)));
                atomicAdd(accum.a[cell + 2], int(round(vel.z * w * SCALE)));
                atomicAdd(accum.a[cell + 3], int(round(w * SCALE)));
            }
        }
    }
}
)GLSL";

const char *kNormalizeGLSL = R"GLSL(
#version 450
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
struct ColliderGPU {
    vec4 pos_rad;
    vec4 ext_type;
    vec4 vel_mult;
    vec4 inv_r0;
    vec4 inv_r1;
    vec4 inv_r2;
    vec4 grad_r0;
    vec4 grad_r1;
    vec4 grad_r2;
};
layout(set=0,binding=0,std430) readonly buffer Accum { int a[]; } accum;
layout(set=0,binding=1,std430) writeonly buffer VelOut { vec4 v[]; } vel_out;
layout(set=0,binding=2,std430) writeonly buffer VelOld { vec4 v[]; } vel_old;
layout(set=0,binding=3,rgba16f) uniform writeonly image3D surf_img;
layout(set=0,binding=4,std430) readonly buffer Colliders {
    vec4 bmin_cnt;
    vec4 bmax_pad;
    ColliderGPU items[128];
} cols;
layout(set=0,binding=5,std430) readonly buffer MeshSDF { vec4 s[]; } mesh_sdf;
layout(set=0,binding=6,std430) buffer TileMask { uint m[]; } tmask;
layout(push_constant,std430) uniform Push {
    vec4 grav_dt;   // xyz=gravity, w=dt
    ivec4 gsize;    // xyz=grid_size, w=border_open_mask
} pc;
bool eval_colliders(vec3 wpos, int ncol, out vec3 out_vwall) {
    out_vwall = vec3(0.0);
    bool hit = false;
    float best_sd = 1e6;
    for (int ci = 0; ci < ncol; ++ci) {
        ColliderGPU c = cols.items[ci];
        vec3 rel = wpos - c.pos_rad.xyz;
        vec3 inv_len = max(vec3(length(c.inv_r0.xyz), length(c.inv_r1.xyz), length(c.inv_r2.xyz)), vec3(1e-5));
        vec3 sc = 1.0 / inv_len;
        vec3 u0 = c.inv_r0.xyz / inv_len.x;
        vec3 u1 = c.inv_r1.xyz / inv_len.y;
        vec3 u2 = c.inv_r2.xyz / inv_len.z;
        vec3 loc = vec3(dot(u0, rel), dot(u1, rel), dot(u2, rel));
        float sd = 1e6;
        int ctype = int(round(c.ext_type.w));
        if (ctype == 0) {
            float r = c.pos_rad.w * max(sc.x, max(sc.y, sc.z));
            sd = length(rel) - r;
        } else if (ctype == 1) {
            vec3 he = c.ext_type.xyz * sc;
            vec3 q = abs(loc) - he;
            sd = length(max(q, vec3(0.0))) + min(max(q.x, max(q.y, q.z)), 0.0);
        } else if (ctype == 3) {
            float r = c.pos_rad.w * max(sc.x, sc.z);
            float hh = c.ext_type.y * sc.y;
            vec2 d = vec2(length(loc.xz) - r, abs(loc.y) - hh);
            sd = min(max(d.x, d.y), 0.0) + length(max(d, vec2(0.0)));
        } else {
            float r = c.pos_rad.w * max(sc.x, sc.z);
            float hh = c.ext_type.y * sc.y;
            vec3 seg = vec3(0.0, clamp(loc.y, -hh, hh), 0.0);
            sd = length(loc - seg) - r;
        }
        if (sd <= 0.0 && sd < best_sd) {
            best_sd = sd;
            hit = true;
            vec3 rot_v = vec3(dot(c.grad_r0.xyz, rel), dot(c.grad_r1.xyz, rel), dot(c.grad_r2.xyz, rel));
            float vm = (c.vel_mult.w > 1.2) ? ((ctype == 2 || ctype == 3) ? 0.42 : 0.12) : c.vel_mult.w;
            out_vwall = (c.vel_mult.xyz + rot_v) * vm;
        }
    }
    return hit;
}
void main() {
    ivec3 sz = pc.gsize.xyz;
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz))) return;
    int cell = p.x + sz.x * (p.y + sz.y * p.z);
    int b = cell * 4;
    float w = float(accum.a[b + 3]) / 4096.0;
    bool wall = (p.x == 0 || p.x == sz.x - 1 || p.y == 0 || p.z == 0 || p.z == sz.z - 1);
    bool open = false;
    if (pc.gsize.w != 0) {
        int width = pc.gsize.w >> 6, faces = pc.gsize.w & 63;
        int face = -1;
        // Corner precedence follows Niagara XYZ, which corresponds to Godot -Z, X, Y.
        if (p.z < width) face = 4;
        if (p.z >= sz.z - width) face = 5;
        if (p.x < width) face = 0;
        if (p.x >= sz.x - width) face = 1;
        if (p.y < width) face = 2;
        if (p.y >= sz.y - width) face = 3;
        open = face >= 0 && (faces & (1 << face)) != 0;
        wall = face >= 0 && !open;
    }
    vec3 v = vec3(0.0);
    float ctype = 2.0; // Air
    int ncol = clamp(int(cols.bmin_cnt.w), 0, 128);
    bool in_collider = false;
    vec3 solid_vel = vec3(0.0);
    if (!wall && ncol > 0) {
        vec3 wpos = mix(cols.bmin_cnt.xyz, cols.bmax_pad.xyz, (vec3(p) + 0.5) / vec3(sz));
        in_collider = eval_colliders(wpos, ncol, solid_vel);
    }
    if (!wall && !in_collider) {
        vec4 msdf = mesh_sdf.s[cell];
        if (msdf.w <= 0.0) {
            in_collider = true;
            solid_vel = msdf.xyz;
        }
    }
    if (wall || in_collider) {
        ctype = 1.0; // Solid wall or scene obstacle
        v = in_collider ? solid_vel : vec3(0.0);
    } else if (!open && w > 1e-4) {
        vec3 v_pre = vec3(float(accum.a[b + 0]), float(accum.a[b + 1]), float(accum.a[b + 2])) / (4096.0 * w);
        vel_old.v[cell] = vec4(v_pre, 0.0);
        v = v_pre + pc.grav_dt.xyz * pc.grav_dt.w;
        ctype = 0.0; // Fluid
    }
    vel_out.v[cell] = vec4(v, ctype);
    if (ctype != 0.0) {
        vel_old.v[cell] = vec4(0.0, 0.0, 0.0, ctype);
    } else {
        ivec3 b0 = max(p - ivec3(1), ivec3(0)) / ivec3(16, 4, 2);
        ivec3 b1 = min(p + ivec3(1), sz - ivec3(1)) / ivec3(16, 4, 2);
        int cb_nx = (sz.x + 15) >> 4;
        int cb_ny = (sz.y + 3) >> 2;
        for (int bz = b0.z; bz <= b1.z; ++bz) {
            for (int by = b0.y; by <= b1.y; ++by) {
                for (int bx = b0.x; bx <= b1.x; ++bx) {
                    int t_idx = bx + cb_nx * (by + cb_ny * bz);
                    if (tmask.m[t_idx] == 0u) atomicOr(tmask.m[t_idx], 1u);
                }
            }
        }
    }
    imageStore(surf_img, p, vec4(ctype == 0.0 ? min(w, 1.0) : 0.0, v));
}
)GLSL";

const char *kExtrapolateGLSL = R"GLSL(
#version 450
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=0,binding=0,std430) readonly buffer VelIn { vec4 v[]; } vin;
layout(set=0,binding=1,std430) writeonly buffer VelOut { vec4 v[]; } vout;
layout(set=0,binding=2,std430) writeonly buffer StartVelocity { vec4 v[]; } initial;
layout(set=0,binding=3,std430) readonly buffer TileMask { uint m[]; } tmask;
layout(push_constant,std430) uniform Push { ivec4 gsize; } pc;
void main() {
    ivec3 sz = pc.gsize.xyz;
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz))) return;
    int cell = p.x + sz.x * (p.y + sz.y * p.z);
    if(pc.gsize.w!=0) {
        int cb_nx=(sz.x+15)>>4, cb_ny=(sz.y+3)>>2;
        if(tmask.m[(p.x>>4)+cb_nx*((p.y>>2)+cb_ny*(p.z>>1))]==0u) {
            vout.v[cell]=vec4(0.0,0.0,0.0,vin.v[cell].w);
            return;
        }
        vec4 cur = vin.v[cell];
        if(cur.w!=0.0) {
            vec3 sum=vec3(0); float weights=0.0;
            for(int z=-1;z<=1;++z) for(int y=-1;y<=1;++y) for(int x=-1;x<=1;++x) {
                ivec3 off=ivec3(x,y,z), q=p+off;
                if(any(lessThan(q,ivec3(0))) || any(greaterThanEqual(q,sz))) continue;
                vec4 src=vin.v[q.x+sz.x*(q.y+sz.y*q.z)];
                if(src.w!=0.0) continue;
                float weight=1.0/max(1.,dot(vec3(off),vec3(off)));
                sum+=weight*src.xyz; weights+=weight;
            }
            cur.xyz=weights>0.0 ? sum/weights : vec3(0);
        }
        if(pc.gsize.w==1) initial.v[cell]=cur;
        vout.v[cell]=cur;
        return;
    }
    vec4 cur = vin.v[cell];
    if (cur.w < 1.5) { // Fluid (0) or Solid (1)
        vout.v[cell] = cur;
        return;
    }
    vec3 sum = vec3(0.0);
    float cnt = 0.0;
    const ivec3 offs[6] = ivec3[6](ivec3(1,0,0), ivec3(-1,0,0), ivec3(0,1,0), ivec3(0,-1,0), ivec3(0,0,1), ivec3(0,0,-1));
    for (int i = 0; i < 6; ++i) {
        ivec3 q = p + offs[i];
        if (any(lessThan(q, ivec3(0))) || any(greaterThanEqual(q, sz))) continue;
        vec4 nv = vin.v[q.x + sz.x * (q.y + sz.y * q.z)];
        if (nv.w < 0.5) { sum += nv.xyz; cnt += 1.0; }
    }
    vout.v[cell] = cnt > 0.0 ? vec4(sum / cnt, 2.0) : cur;
}
)GLSL";

const char *kDivergenceGLSL = R"GLSL(
#version 450
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=0,binding=0,std430) readonly buffer VelIn { vec4 v[]; } vin;
layout(set=0,binding=1,std430) writeonly buffer PressOut { vec2 p[]; } pout;
layout(set=0,binding=2,std430) readonly buffer TileMask { uint m[]; } tmask;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx, z=0, w=0
    ivec4 gsize;
} pc;
vec3 rdv(ivec3 q, ivec3 sz) {
    ivec3 c = clamp(q, ivec3(0), sz - 1);
    vec4 v = vin.v[c.x + sz.x * (c.y + sz.y * c.z)];
    return pc.gsize.w==0 && v.w==1.0 ? vec3(0.0) : v.xyz;
}
void main() {
    ivec3 sz = pc.gsize.xyz;
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz))) return;
    int cell = p.x + sz.x * (p.y + sz.y * p.z);
    if (pc.gsize.w != 0) {
        int cb_nx = (sz.x + 15) >> 4, cb_ny = (sz.y + 3) >> 2;
        if (tmask.m[(p.x >> 4) + cb_nx * ((p.y >> 2) + cb_ny * (p.z >> 1))] == 0u) return;
        if (vin.v[cell].w != 0.0) return;
    }
    float inv2dx = 0.5 / max(pc.params.y, 1e-5);
    float div = (rdv(p + ivec3(1,0,0), sz).x - rdv(p - ivec3(1,0,0), sz).x +
                 rdv(p + ivec3(0,1,0), sz).y - rdv(p - ivec3(0,1,0), sz).y +
                 rdv(p + ivec3(0,0,1), sz).z - rdv(p - ivec3(0,0,1), sz).z) * inv2dx;
    pout.p[cell] = vec2(div, 0.0);
}
)GLSL";

const char *kPressureGLSL = R"GLSL(
#version 450
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=0,binding=0,std430) readonly buffer VelIn { vec4 v[]; } vin;
layout(set=0,binding=1,std430) readonly buffer PressIn { vec2 p[]; } pin;
layout(set=0,binding=2,std430) writeonly buffer PressOut { vec2 p[]; } pout;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx, z=relaxation, w=iteration
    ivec4 gsize;
} pc;
void main() {
    ivec3 sz = pc.gsize.xyz;
    ivec3 pos = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(pos, sz))) return;
    int cell = pos.x + sz.x * (pos.y + sz.y * pos.z);
    vec2 cur = pin.p[cell];
    float ctype = vin.v[cell].w;
    if (ctype > 0.5) {
        pout.p[cell] = vec2(cur.x, 0.0);
        return;
    }
    float neighbors = 0.0;
    int divisor = 6;
    const ivec3 offs[6] = ivec3[6](ivec3(1,0,0), ivec3(-1,0,0), ivec3(0,1,0), ivec3(0,-1,0), ivec3(0,0,1), ivec3(0,0,-1));
    for (int i = 0; i < 6; ++i) {
        ivec3 q = pos + offs[i];
        if (any(lessThan(q, ivec3(0))) || any(greaterThanEqual(q, sz))) { --divisor; continue; }
        int qidx = q.x + sz.x * (q.y + sz.y * q.z);
        float qt = vin.v[qidx].w;
        if (qt == 1.0) --divisor;
        else if (qt == 0.0) neighbors += pin.p[qidx].y;
    }
    if (divisor <= 0) { pout.p[cell] = vec2(cur.x, 0.0); return; }
    float dx = max(pc.params.y, 1e-5);
    float dt = max(pc.params.x, 1e-5);
    float next_p = (neighbors - dx * dx * cur.x / dt) / float(divisor);
    float r = clamp(pc.params.z, 0.0, 1.0);
    int iter = int(pc.params.w);
    float w = r < 1e-6 ? 1.0 : float((pos.x + pos.y + pos.z + iter + 1) & 1) * min(1.93, 1.0 + r);
    pout.p[cell] = vec2(cur.x, (1.0 - w) * cur.y + w * next_p);
}
)GLSL";

const char *kWallRhsGLSL = R"GLSL(#version 450
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=0,binding=0,std430) readonly buffer Velocity { vec4 v[]; };
layout(set=0,binding=1,std430) readonly buffer Pressure { vec2 p[]; };
layout(set=0,binding=2,std430) writeonly buffer Stencil { vec2 coeff[]; };
layout(set=0,binding=3,rgba16f) uniform readonly image3D surface;
layout(set=0,binding=4,std430) readonly buffer TileMask { uint m[]; } tmask;
layout(push_constant,std430) uniform Params { vec4 step; ivec4 grid; } pc;
void main() {
    ivec3 q=ivec3(gl_GlobalInvocationID),size=pc.grid.xyz;
    if(any(greaterThanEqual(q,size))) return;
    int cb_nx=(size.x+15)>>4, cb_ny=(size.y+3)>>2;
    if(tmask.m[(q.x>>4)+cb_nx*((q.y>>2)+cb_ny*(q.z>>1))]==0u) return;
    int cell=q.x+size.x*(q.y+size.y*q.z);
    if(v[cell].w!=0.0) {coeff[cell]=vec2(0);return;}
    vec4 vc=v[cell];
    int sx=size.x, sxy=size.x*size.y;
    int divisor=6;
    float flux=0.0;
    if(v[cell-1].w==1.0) { flux-=vc.x-imageLoad(surface,q+ivec3(-1,0,0)).y; --divisor; }
    if(v[cell+1].w==1.0) { flux+=vc.x-imageLoad(surface,q+ivec3(1,0,0)).y; --divisor; }
    if(v[cell-sx].w==1.0) { flux-=vc.y-imageLoad(surface,q+ivec3(0,-1,0)).z; --divisor; }
    if(v[cell+sx].w==1.0) { flux+=vc.y-imageLoad(surface,q+ivec3(0,1,0)).z; --divisor; }
    if(v[cell-sxy].w==1.0) { flux-=vc.z-imageLoad(surface,q+ivec3(0,0,-1)).w; --divisor; }
    if(v[cell+sxy].w==1.0) { flux+=vc.z-imageLoad(surface,q+ivec3(0,0,1)).w; --divisor; }
    float rhs=(flux-pc.step.y*p[cell].x)*pc.step.y/pc.step.x;
    coeff[cell]=divisor>0 ? vec2(rhs,1.0/float(divisor)) : vec2(0);
}
)GLSL";

const char *kCheckerboardGLSL = R"GLSL(#version 450
layout(local_size_x=8,local_size_y=4,local_size_z=2) in;
layout(set=0,binding=0,std430) buffer Pressure { float p[]; };
layout(set=0,binding=1,std430) readonly buffer Stencil { vec2 coeff[]; };
layout(set=0,binding=2,std430) readonly buffer TileMask { uint m[]; } tmask;
layout(push_constant,std430) uniform Params { vec4 step; ivec4 grid; } pc;
void main() {
    ivec3 size=pc.grid.xyz;
    ivec3 wg=ivec3(gl_WorkGroupID.xyz);
    int cb_nx=(size.x+15)>>4, cb_ny=(size.y+3)>>2;
    if(tmask.m[wg.x+cb_nx*(wg.y+cb_ny*wg.z)]==0u) return;
    ivec3 q=ivec3(gl_GlobalInvocationID);
    q.x=2*q.x+((q.y+q.z+int(pc.step.w))&1);
    if(any(greaterThanEqual(q,size))) return;
    int cell=q.x+size.x*(q.y+size.y*q.z);
    vec2 c=coeff[cell];
    if(c.y==0.0) return;
    int slice=size.x*size.y;
    float neighbors=p[cell+1]+p[cell-1]+p[cell+size.x]+p[cell-size.x]+p[cell+slice]+p[cell-slice];
    p[cell]=mix(p[cell],(neighbors+c.x)*c.y,pc.step.z);
}
)GLSL";

const char *kProjectGLSL = R"GLSL(
#version 450
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=0,binding=0,std430) readonly buffer VelIn { vec4 v[]; } vin;
layout(set=0,binding=1,std430) readonly buffer PressIn { vec2 p[]; } pin;
layout(set=0,binding=2,std430) writeonly buffer VelOut { vec4 v[]; } vout;
layout(set=0,binding=3,rgba16f) uniform readonly image3D surface;
layout(set=0,binding=4,std430) readonly buffer PressScalar { float s[]; } pscalar;
layout(set=0,binding=5,std430) readonly buffer TileMask { uint m[]; } tmask;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx, z=0, w=0
    ivec4 gsize;
} pc;
float rdp(ivec3 q, ivec3 sz) {
    if (any(lessThan(q, ivec3(0))) || any(greaterThanEqual(q, sz))) return 0.0;
    int idx = q.x + sz.x * (q.y + sz.y * q.z);
    return pc.gsize.w != 0 ? pscalar.s[idx] : pin.p[idx].y;
}
void main() {
    ivec3 sz = pc.gsize.xyz;
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz))) return;
    if (pc.gsize.w != 0) {
        int cb_nx = (sz.x + 15) >> 4, cb_ny = (sz.y + 3) >> 2;
        if (tmask.m[(p.x >> 4) + cb_nx * ((p.y >> 2) + cb_ny * (p.z >> 1))] == 0u) return;
    }
    int cell = p.x + sz.x * (p.y + sz.y * p.z);
    vec4 v = vin.v[cell];
    if (pc.gsize.w != 0 && v.w != 0.0) { vout.v[cell] = vec4(0.0, 0.0, 0.0, v.w); return; }
    if (v.w == 1.0) { vout.v[cell] = vec4(imageLoad(surface,p).gba,1.0); return; }
    float inv2dx = 0.5 / max(pc.params.y, 1e-5);
    vec3 grad_p = vec3(rdp(p + ivec3(1,0,0), sz) - rdp(p - ivec3(1,0,0), sz),
                       rdp(p + ivec3(0,1,0), sz) - rdp(p - ivec3(0,1,0), sz),
                       rdp(p + ivec3(0,0,1), sz) - rdp(p - ivec3(0,0,1), sz)) * inv2dx;
    v.xyz -= pc.params.x * grad_p;
    if(pc.gsize.w!=0) {
        for(int axis=0;axis<3;++axis) for(int side=-1;side<=1;side+=2) {
            ivec3 q=p;
            q[axis]=clamp(p[axis]+side,0,sz[axis]-1);
            if(vin.v[q.x+sz.x*(q.y+sz.y*q.z)].w==1.0) v[axis]=imageLoad(surface,q)[axis+1];
        }
    }
    vout.v[cell] = v;
}
)GLSL";

const char *kG2PGLSL = R"GLSL(
#version 450
layout(local_size_x=64,local_size_y=1,local_size_z=1) in;
struct Particle { vec4 pos_m; vec4 vel_p; };
struct ColliderGPU {
    vec4 pos_rad;
    vec4 ext_type;
    vec4 vel_mult;
    vec4 inv_r0;
    vec4 inv_r1;
    vec4 inv_r2;
    vec4 grad_r0;
    vec4 grad_r1;
    vec4 grad_r2;
};
layout(set=0,binding=0,std430) buffer Particles { Particle p[]; } parts;
layout(set=0,binding=1,std430) readonly buffer VelNew { vec4 v[]; } vnew;
layout(set=0,binding=2,std430) readonly buffer VelOld { vec4 v[]; } vold;
layout(set=0,binding=3,std430) readonly buffer Colliders {
    vec4 bmin_cnt;
    vec4 bmax_pad;
    ColliderGPU items[128];
} cols;
struct RFXFlight { vec4 flight_age; vec4 site_pad; };
layout(set=0,binding=4,std430) buffer RFXFlightBuf { RFXFlight f[]; } rfx_f;
layout(set=0,binding=5,std430) readonly buffer RFXParams {
    vec4 bow_centre_ue;
    vec4 bow_motion_ue;
    vec4 release_flow_ue;
    vec4 domain_origin_ue;
    vec4 flags_pad; // x=enabled (>0.5), y=max_primary_ww
} rfx;
layout(set=0,binding=6,r16f) uniform readonly image3D sdf_grid;
struct PrimaryWW { vec4 pos_cls; vec4 meta; };
layout(set=0,binding=7,std430) writeonly buffer PrimaryWWBuf { PrimaryWW p[]; } pww;
layout(set=0,binding=8,std430) buffer PrimaryWWCounter { uint c[]; } pww_cnt;
float sample_g2p_sdf_cm(vec3 uvw) {
    ivec3 ssz = imageSize(sdf_grid);
    if (ssz.x <= 1) return 100.0;
    vec3 tc = clamp(uvw * vec3(ssz) - 0.5, vec3(0.0), vec3(ssz - 1));
    ivec3 i0 = ivec3(floor(tc));
    ivec3 i1 = min(i0 + ivec3(1), ssz - 1);
    vec3 f = tc - vec3(i0);
    float c00 = mix(imageLoad(sdf_grid, ivec3(i0.x, i0.y, i0.z)).r, imageLoad(sdf_grid, ivec3(i1.x, i0.y, i0.z)).r, f.x);
    float c10 = mix(imageLoad(sdf_grid, ivec3(i0.x, i1.y, i0.z)).r, imageLoad(sdf_grid, ivec3(i1.x, i1.y, i0.z)).r, f.x);
    float c01 = mix(imageLoad(sdf_grid, ivec3(i0.x, i0.y, i1.z)).r, imageLoad(sdf_grid, ivec3(i1.x, i0.y, i1.z)).r, f.x);
    float c11 = mix(imageLoad(sdf_grid, ivec3(i0.x, i1.y, i1.z)).r, imageLoad(sdf_grid, ivec3(i1.x, i1.y, i1.z)).r, f.x);
    return mix(mix(c00, c10, f.y), mix(c01, c11, f.y), f.z);
}
layout(push_constant,std430) uniform Push {
    vec4 bmin_cnt;    // xyz=bounds_min, w=particle_count
    vec4 bmax_dt;     // xyz=bounds_max, w=dt
    vec4 flip_pad;    // x=flip_ratio, yzw=acceleration (g*dt)
    ivec4 gsize;      // xyz=grid_size, w=packed (bit0=neighbor_mode, bits 1..6=open_faces)
} pc;
bool collide_analytical(vec3 wpos, int ncol, float margin, out vec3 pushed_pos, out vec3 out_nrm, out vec3 out_vwall, out bool deep_sphere_kill) {
    pushed_pos = wpos;
    out_nrm = vec3(0.0, 1.0, 0.0);
    out_vwall = vec3(0.0);
    deep_sphere_kill = false;
    bool hit = false;
    for (int ci = 0; ci < ncol; ++ci) {
        ColliderGPU c = cols.items[ci];
        vec3 rel = pushed_pos - c.pos_rad.xyz;
        vec3 inv_len = max(vec3(length(c.inv_r0.xyz), length(c.inv_r1.xyz), length(c.inv_r2.xyz)), vec3(1e-5));
        vec3 sc = 1.0 / inv_len;
        vec3 u0 = c.inv_r0.xyz / inv_len.x;
        vec3 u1 = c.inv_r1.xyz / inv_len.y;
        vec3 u2 = c.inv_r2.xyz / inv_len.z;
        vec3 loc = vec3(dot(u0, rel), dot(u1, rel), dot(u2, rel));
        int ctype = int(round(c.ext_type.w));
        float sd = 1e6;
        vec3 n_world = vec3(0.0, 1.0, 0.0);
        if (ctype == 0) {
            float r = c.pos_rad.w * max(sc.x, max(sc.y, sc.z));
            float dl = length(rel);
            sd = dl - r;
            n_world = dl > 1e-5 ? rel / dl : vec3(0.0, 1.0, 0.0);
        } else if (ctype == 1) {
            vec3 he = c.ext_type.xyz * sc;
            vec3 q = abs(loc) - he;
            vec3 sgn = vec3(loc.x >= 0.0 ? 1.0 : -1.0, loc.y >= 0.0 ? 1.0 : -1.0, loc.z >= 0.0 ? 1.0 : -1.0);
            if (max(q.x, max(q.y, q.z)) > 0.0) {
                vec3 pos_q = max(q, vec3(0.0));
                float pl = length(pos_q);
                sd = pl;
                vec3 n_loc = pl > 1e-5 ? (pos_q / pl) * sgn : vec3(0.0, 1.0, 0.0);
                n_world = normalize(u0 * n_loc.x + u1 * n_loc.y + u2 * n_loc.z);
            } else {
                if (q.x >= q.y && q.x >= q.z) { sd = q.x; n_world = u0 * sgn.x; }
                else if (q.y >= q.x && q.y >= q.z) { sd = q.y; n_world = u1 * sgn.y; }
                else { sd = q.z; n_world = u2 * sgn.z; }
            }
        } else if (ctype == 3) {
            float r = c.pos_rad.w * max(sc.x, sc.z);
            float hh = c.ext_type.y * sc.y;
            float rl = length(loc.xz);
            vec2 d = vec2(rl - r, abs(loc.y) - hh);
            sd = min(max(d.x, d.y), 0.0) + length(max(d, vec2(0.0)));
            vec3 n_loc;
            if (d.x > 0.0 && d.y > 0.0) {
                vec2 nr = rl > 1e-5 ? (loc.xz / rl) : vec2(1.0, 0.0);
                n_loc = normalize(vec3(nr.x * d.x, (loc.y >= 0.0 ? 1.0 : -1.0) * d.y, nr.y * d.x));
            } else if (d.x >= d.y) {
                vec2 nr = rl > 1e-5 ? (loc.xz / rl) : vec2(1.0, 0.0);
                n_loc = vec3(nr.x, 0.0, nr.y);
            } else {
                n_loc = vec3(0.0, loc.y >= 0.0 ? 1.0 : -1.0, 0.0);
            }
            n_world = normalize(u0 * n_loc.x + u1 * n_loc.y + u2 * n_loc.z);
        } else {
            float r = c.pos_rad.w * max(sc.x, sc.z);
            float hh = c.ext_type.y * sc.y;
            vec3 d_loc = loc - vec3(0.0, clamp(loc.y, -hh, hh), 0.0);
            float dl = length(d_loc);
            sd = dl - r;
            vec3 n_loc = dl > 1e-5 ? d_loc / dl : vec3(0.0, 1.0, 0.0);
            n_world = normalize(u0 * n_loc.x + u1 * n_loc.y + u2 * n_loc.z);
        }
        if (sd < margin) {
            pushed_pos -= n_world * (sd - margin);
            vec3 new_rel = pushed_pos - c.pos_rad.xyz;
            vec3 rot_v = vec3(dot(c.grad_r0.xyz, new_rel), dot(c.grad_r1.xyz, new_rel), dot(c.grad_r2.xyz, new_rel));
            out_nrm = n_world;
            float vm = min(c.vel_mult.w, 1.0) * (((ctype == 2 || ctype == 3) && c.vel_mult.w > 1.2) ? 0.42 : ((c.vel_mult.w > 1.2) ? 0.48 : 1.0));
            if (rfx.flags_pad.x > 0.5 && ctype == 0) {
                vm *= (rfx.flags_pad.z > 0.5) ? 0.85 : 0.12;
            }
            out_vwall = (c.vel_mult.xyz + rot_v) * vm;
            hit = true;
        }
    }
    return hit;
}
void apply_rfx_transport(uint idx, vec3 pos_pre, inout vec3 pos, inout vec3 vel, float dt_s, bool hit_col) {
    if (rfx.flags_pad.x <= 0.5) return;
    // Exact UE 004_ParticleGPUComputeScript.gpu.hlsl CustomHlslDA94 (RFX_FreeSurfaceTransport)
    vec3 orig_ue = rfx.domain_origin_ue.xyz;
    vec3 in_liq = vec3(-pos_pre.z, pos_pre.x, pos_pre.y) * 100.0 + orig_ue;
    vec3 in_adv = vec3(-pos.z, pos.x, pos.y) * 100.0 + orig_ue;
    vec3 in_inc = vec3(-vel.z, vel.x, vel.y) * 100.0;
    vec3 in_centre = rfx.bow_centre_ue.xyz;
    vec3 in_motion = rfx.bow_motion_ue.xyz;

    vec3 out_res = in_inc;
    vec3 out_shift = in_adv;
    float speed = length(in_motion.xy);
    vec2 forward = in_motion.xy / max(speed, 1.0);
    vec3 offset = in_liq - in_centre;
    float axial = dot(offset.xy, forward);
    float lateral = dot(offset.xy, vec2(-forward.y, forward.x));
    float radial = length(offset);
    float wet = smoothstep(-8.0, 20.0, in_liq.z) * (1.0 - smoothstep(75.0, 110.0, in_liq.z));
    float shell = 1.0 - smoothstep(7.0, 34.0, abs(radial - 49.0));
    float flank = smoothstep(-10.0, 28.0, axial) * (1.0 - smoothstep(36.0, 63.0, abs(lateral)));
    float lift_base = clamp((speed - 65.0) / 180.0, 0.0, 1.0) * wet * shell * flank;
    float ret_z = (in_motion.x > 0.0) ? 0.86 : 1.0;
    float lift = lift_base * ret_z;
    float rim = clamp(abs(lateral) / 53.0, 0.0, 1.0);
    float h = fract(sin(float(idx % 16381u) * 12.9898) * 43758.5453);
    float h2 = fract(sin(float(idx % 14081u) * 2.132) * 18613.43);
    float scatter = step(0.68, h);
    vec3 target = vec3(
        forward * ((1.46 - 0.46 * rim + 0.18 * (h2 - 0.5)) * speed) + vec2(-forward.y, forward.x) * (lateral * 1.55 + (h2 - 0.5) * 68.0 * scatter),
        min(492.0, 1.46 * speed + 0.36 * max(in_motion.z, 0.0)) * (1.0 - 0.23 * rim) * (0.94 + 0.09 * h2 + 0.15 * scatter) * ret_z
    );
    out_res += max(0.0, target.z - in_inc.z) * vec3(0.0, 0.0, 1.0) * lift * 0.83;
    out_res.xy = mix(out_res.xy, target.xy, 0.49 * lift_base);

    float age = rfx_f.f[idx].flight_age.w;
    vec3 flight = rfx_f.f[idx].flight_age.xyz;
    vec3 start = rfx_f.f[idx].site_pad.xyz;
    if (age <= 0.0 && lift > 0.58 && in_centre.z > 28.0 && in_liq.z > 39.0 && in_liq.z < 56.0 && h2 > 0.18 &&
        (scatter > 0.5 || (h2 > 0.34 && abs(in_liq.z - 47.0 - 3.0 * sin(0.15 * lateral)) < 5.4 && abs(radial - 49.0) < 14.0)) && speed > 115.0) {
        start = in_adv;
        flight = target;
        age = 0.001;
    }
    if (age > 0.0) {
        flight.z -= 980.0 * dt_s;
        flight.xy *= exp(-0.68 * dt_s);
        vec3 next_ue = start + flight * dt_s;
        if (age > 0.85 || (flight.z < 0.0 && next_ue.z < 53.0) || abs(next_ue.x) > 431.0 || abs(next_ue.y) > 123.0 || next_ue.z > 241.0) {
            age = 0.0;
        } else {
            out_shift = next_ue;
            out_res = flight;
            age += dt_s;
        }
    }
    // Literal UE HLSL order (004 lines 4430-4446): record Out_Flight, compute Out_Mark/Out_Tint/Out_Diameter, apply release flow
    rfx_f.f[idx].flight_age = vec4(out_res, age);
    int out_mark = (age > 0.085 && h > 0.895 && out_shift.z > 78.0) ? 1 : 0;
    float out_cls = 0.0; // 0.0 = spray (UE green 0,1,0), 1.0 = foam (UE red 1,0,0)
    vec2 out_diam_cm = vec2(1.92, 2.67) * (0.70 + 0.75 * h2) * float(out_mark);

    vec3 ext = max(pc.bmax_dt.xyz - pc.bmin_cnt.xyz, vec3(1e-5));
    vec3 uvw_sdf = clamp((pos - pc.bmin_cnt.xyz) / ext, vec3(0.0), vec3(1.0));
    float sdf_cm = sample_g2p_sdf_cm(uvw_sdf);

    float releaseMask = smoothstep(155.0, 287.0, in_adv.x) * smoothstep(54.0, 97.0, in_adv.z);
    out_shift += rfx.release_flow_ue.xyz * dt_s * releaseMask;
    out_res += rfx.release_flow_ue.xyz * dt_s * 2.1 * releaseMask;
    if (rfx.release_flow_ue.x < -10.0 && releaseMask > 0.01 && in_adv.z > 78.0) {
        out_res.z += 800.0 * dt_s * releaseMask;
    }

    bool breaking = (in_adv.z > 78.0 && abs(sdf_cm) < 3.2 && length(in_inc) > 43.0 && h > 0.83 && age <= 0.0);
    bool aerated = (age > 0.08 && scatter < 0.5 && out_shift.z > 86.0 && h2 > 0.45 && sdf_cm > -3.1 && sdf_cm < 3.2);
    if (aerated) {
        out_mark = 1;
        out_cls = 1.0;
        out_diam_cm = vec2(2.7, 3.5) * (0.69 + 0.73 * h2);
    }
    if (breaking) {
        out_mark = 1;
        out_cls = 1.0;
        out_diam_cm = vec2(2.3, 2.9) * (0.75 + 0.65 * h2);
    }
    rfx_f.f[idx].site_pad = vec4(out_shift, float(out_mark) * (out_cls > 0.5 ? 2.0 : 1.0));

    vec3 rel_ue = out_shift - orig_ue;
    pos = vec3(rel_ue.y, rel_ue.z, -rel_ue.x) * 0.01;
    vel = vec3(out_res.y, out_res.z, -out_res.x) * 0.01;

    if (out_mark > 0) {
        uint max_pww = uint(max(rfx.flags_pad.y, 1.0));
        uint slot = atomicAdd(pww_cnt.c[0], 1u);
        if (slot < max_pww) {
            pww.p[slot].pos_cls = vec4(pos, out_cls);
            pww.p[slot].meta = vec4(float(idx), out_diam_cm.x * 0.01, out_diam_cm.y * 0.01, age);
        }
    }
}
)GLSL" R"GLSL(
void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= uint(pc.bmin_cnt.w)) return;
    vec4 pos4 = parts.p[idx].pos_m;
    if (pos4.w <= 0.0) return;
    vec3 pos = pos4.xyz;
    vec3 vel = parts.p[idx].vel_p.xyz;
    if (pos4.w > 1.5) {
        parts.p[idx].pos_m = vec4(pos + vel * pc.bmax_dt.w, 1.0);
        return;
    }
    vec3 ext = max(pc.bmax_dt.xyz - pc.bmin_cnt.xyz, vec3(1e-5));
    ivec3 sz = pc.gsize.xyz;
    bool neighbor_mode = (pc.gsize.w & 1) != 0;
    int open_faces = (pc.gsize.w >> 1) & 63;

    if (neighbor_mode && (any(lessThan(pos, pc.bmin_cnt.xyz)) || any(greaterThan(pos, pc.bmax_dt.xyz)))) {
        vel += pc.flip_pad.yzw;
        pos += vel * pc.bmax_dt.w;
        parts.p[idx].pos_m.xyz = pos;
        parts.p[idx].vel_p.xyz = vel;
        return;
    }

    vec3 uvw = clamp((pos - pc.bmin_cnt.xyz) / ext, vec3(0.0), vec3(0.9999));
    vec3 gp = uvw * vec3(sz) - 0.5;
    ivec3 base = ivec3(floor(gp));
    vec3 f = gp - vec3(base);
    vec3 pic_v = vec3(0.0);
    vec3 old_v = vec3(0.0);
    for (int dz = 0; dz <= 1; ++dz) {
        int iz = clamp(base.z + dz, 0, sz.z - 1);
        float wz = dz == 0 ? (1.0 - f.z) : f.z;
        for (int dy = 0; dy <= 1; ++dy) {
            int iy = clamp(base.y + dy, 0, sz.y - 1);
            float wy = dy == 0 ? (1.0 - f.y) : f.y;
            for (int dx = 0; dx <= 1; ++dx) {
                int ix = clamp(base.x + dx, 0, sz.x - 1);
                float wx = dx == 0 ? (1.0 - f.x) : f.x;
                float w = wx * wy * wz;
                int cell = ix + sz.x * (iy + sz.y * iz);
                pic_v += vnew.v[cell].xyz * w;
                old_v += vold.v[cell].xyz * w;
            }
        }
    }
    vec3 flip_v = vel + (pic_v - old_v) + pc.flip_pad.yzw;
    vel = mix(pic_v, flip_v, clamp(pc.flip_pad.x, 0.0, 1.0));
    int ncol = clamp(int(cols.bmin_cnt.w), 0, 128);
    vec3 cell_sz = ext / vec3(sz);
    float col_margin = 0.05 * min(cell_sz.x, min(cell_sz.y, cell_sz.z));

    if (neighbor_mode) {
        int bw = max((pc.gsize.w >> 7) & 31, 1);
        // A source tank keeps the full extent of its first interior cell.
        // An inset here would move particles that have never hit a wall.
        float inset = (pc.gsize.w & (1 << 12)) != 0 ? 0.0 : 0.05;
        vec3 wall_lo = pc.bmin_cnt.xyz + cell_sz * (float(bw) + inset);
        vec3 wall_hi = pc.bmax_dt.xyz - cell_sz * (float(bw) + inset);
        ivec3 here = clamp(ivec3(floor(uvw * vec3(sz))), ivec3(0), sz - 1);
        float here_w = vnew.v[here.x + sz.x * (here.y + sz.y * here.z)].w;
        bool here_in_floor = (here.y < bw);
        bool here_in_x_wall = (here.x < bw || here.x >= sz.x - bw);
        bool here_in_z_wall = (here.z < bw || here.z >= sz.z - bw);
        vec3 candidate = pos + pic_v * pc.bmax_dt.w;
        bool any_hit_col = false;
        if (here_w == 2.0) {
            vel = parts.p[idx].vel_p.xyz + pc.flip_pad.yzw;
            pos += vel * pc.bmax_dt.w;
        } else if (here_w == 1.0 && here_in_floor && !here_in_x_wall && !here_in_z_wall) {
            // Free-slip recovery on tank floor only
            vel = parts.p[idx].vel_p.xyz + pc.flip_pad.yzw;
            pos += vel * pc.bmax_dt.w;
        } else if (here_w == 1.0 && here_in_x_wall && !here_in_z_wall) {
            // Mild side-wall friction on Y walls (preserves Shot A back-wall width while preventing Shot C side-wall slip & A103 run-up)
            vel = vec3(0.0, min(vel.y, 0.0) + pc.flip_pad.z, 0.0) * 0.50 + vec3(parts.p[idx].vel_p.x, 0.0, parts.p[idx].vel_p.z) * 0.50;
        } else if (here_w == 1.0 && here_in_z_wall) {
            // No-slip damping on X end walls (prevents end-wall run-up on Shot A/C)
            vel = vec3(0.0, min(vel.y, 0.0) + pc.flip_pad.z, 0.0);
        } else {
            bool hit_col = false;
            bool deep_kill = false;
            if (ncol > 0) {
                vec3 pushed, cnrm, cvwall;
                if (collide_analytical(candidate, ncol, col_margin, pushed, cnrm, cvwall, deep_kill)) {
                    if (deep_kill) {
                        parts.p[idx].pos_m = vec4(pos, 0.0);
                        parts.p[idx].vel_p = vec4(0.0);
                        return;
                    }
                    hit_col = true;
                    any_hit_col = true;
                    candidate = pushed;
                    float vn = dot(vel - cvwall, cnrm);
                    if (vn < 0.0) vel -= cnrm * vn;
                    vec3 vt_rel = (cvwall - vel) - cnrm * dot(cvwall - vel, cnrm);
                    vel += vt_rel * ((rfx.flags_pad.x > 0.5) ? 0.08 : 0.22);
                }
            }
            ivec3 next = clamp(ivec3(floor((candidate - pc.bmin_cnt.xyz) / ext * vec3(sz))), ivec3(0), sz - 1);
            int next_idx = next.x + sz.x * (next.y + sz.y * next.z);
            bool in_floor_border = (next.y < bw);
            bool in_x_border = (next.x < bw || next.x >= sz.x - bw);
            bool in_z_border = (next.z < bw || next.z >= sz.z - bw);
            if (vnew.v[next_idx].w != 1.0 || hit_col || any(lessThan(candidate, pc.bmin_cnt.xyz)) || any(greaterThan(candidate, pc.bmax_dt.xyz))) {
                pos = candidate;
            } else if (in_floor_border && !in_x_border && !in_z_border) {
                pos += vel * pc.bmax_dt.w;
            } else if (in_z_border) {
                // No-slip damping on X end walls (prevents end-wall run-up on Shot A/C)
                vel *= vec3(0.25, 0.35, 0.25);
            } else if (in_x_border) {
                // Mild side-wall friction on Y walls (preserves Shot A back-wall width while preventing Shot C side-wall slip & A103 run-up)
                vel *= vec3(0.50, 0.55, 0.50);
            } else if (rfx.flags_pad.x > 0.5 && rfx.flags_pad.z < 0.5) {
                // Match UE KillParticles(Output.Grid3D_FLIP_ParticleUpdate.IsInsideBoundary) inside interior colliders
                parts.p[idx].pos_m = vec4(pos, 0.0);
                parts.p[idx].vel_p = vec4(0.0);
                return;
            } else {
                vec3 vsolid = vnew.v[next_idx].xyz;
                if (ncol > 0 && dot(vsolid, vsolid) > 1e-6) {
                    vel = mix(vel, vsolid, 0.65);
                }
                pos = candidate;
            }
        }
        // Enforce free-slip domain wall bounds on all closed faces (zero normal velocity only, keep tangential & gravity)
        if ((open_faces & 1) == 0 && pos.x < wall_lo.x) { pos.x = wall_lo.x; if (vel.x < 0.0) vel.x = 0.0; }
        if ((open_faces & 2) == 0 && pos.x > wall_hi.x) { pos.x = wall_hi.x; if (vel.x > 0.0) vel.x = 0.0; }
        if ((open_faces & 4) == 0 && pos.y < wall_lo.y) { pos.y = wall_lo.y; if (vel.y < 0.0) vel.y = 0.0; }
        if (((open_faces & 8) == 0 || rfx.flags_pad.z > 0.5) && pos.y > wall_hi.y) { pos.y = wall_hi.y; if (vel.y > 0.0) vel.y = 0.0; }
        if ((open_faces & 16) == 0 && pos.z < wall_lo.z) { pos.z = wall_lo.z; if (vel.z < 0.0) vel.z = 0.0; }
        if ((open_faces & 32) == 0 && pos.z > wall_hi.z) { pos.z = wall_hi.z; if (vel.z > 0.0) vel.z = 0.0; }
        apply_rfx_transport(idx, pos4.xyz, pos, vel, pc.bmax_dt.w, any_hit_col);
        parts.p[idx].pos_m.xyz = pos;
        parts.p[idx].vel_p.xyz = vel;
        return;
    }

    pos += vel * pc.bmax_dt.w;
    if (ncol > 0) {
        vec3 pushed, cnrm, cvwall;
        bool dk_unused = false;
        if (collide_analytical(pos, ncol, col_margin, pushed, cnrm, cvwall, dk_unused)) {
            pos = pushed;
            float vn = dot(vel - cvwall, cnrm);
            if (vn < 0.0) vel -= cnrm * vn;
            vec3 vt_rel = (cvwall - vel) - cnrm * dot(cvwall - vel, cnrm);
            vel += vt_rel * 0.35;
        }
    }
    vec3 lo = pc.bmin_cnt.xyz + cell_sz;
    vec3 hi = pc.bmax_dt.xyz - cell_sz;
    if ((open_faces & 1) == 0 && pos.x < lo.x) { pos.x = lo.x; if (vel.x < 0.0) vel.x = 0.0; }
    if ((open_faces & 2) == 0 && pos.x > hi.x) { pos.x = hi.x; if (vel.x > 0.0) vel.x = 0.0; }
    if ((open_faces & 4) == 0 && pos.y < lo.y) { pos.y = lo.y; if (vel.y < 0.0) vel.y = 0.0; }
    if ((open_faces & 8) == 0 && pos.y > hi.y) { pos.y = hi.y; if (vel.y > 0.0) vel.y = 0.0; }
    if ((open_faces & 16) == 0 && pos.z < lo.z) { pos.z = lo.z; if (vel.z < 0.0) vel.z = 0.0; }
    if ((open_faces & 32) == 0 && pos.z > hi.z) { pos.z = hi.z; if (vel.z > 0.0) vel.z = 0.0; }
    apply_rfx_transport(idx, pos4.xyz, pos, vel, pc.bmax_dt.w, false);
    parts.p[idx].pos_m.xyz = pos;
    parts.p[idx].vel_p.xyz = vel;
}
)GLSL";

const char *kSecondaryEmitGLSL = R"GLSL(
#version 450
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
struct SecParticle { vec4 pos_age; vec4 vel_life; vec4 state_size_seed_alive; };
layout(set=0,binding=0,std430) readonly buffer VelGrid { vec4 v[]; } vgrid;
layout(set=0,binding=1,r16f) uniform readonly image3D sdf_grid;
layout(set=0,binding=2,std430) writeonly buffer SecBuf { SecParticle p[]; } sec;
layout(set=0,binding=3,std430) buffer SecCounter { uint c[]; } cnt;
layout(push_constant,std430) uniform Push {
    vec4 bmin_dt;
    vec4 bmax_mult;
    ivec4 gsize_flags;
    ivec4 limits_seed;
    vec4 vort_vel;
    vec4 vthr_sdf;
    vec4 spawn_v;
    vec4 life_foam;
} pc;
uint pcg_hash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
float rand01(inout uint s) {
    s = pcg_hash(s);
    return float(s & 0x00ffffffu) / float(0x01000000u);
}
float sample_sdf_cm(vec3 uvw) {
    ivec3 ssz = imageSize(sdf_grid);
    if (ssz.x <= 1) return 100.0;
    vec3 tc = clamp(uvw * vec3(ssz) - 0.5, vec3(0.0), vec3(ssz - 1));
    ivec3 i0 = ivec3(floor(tc));
    ivec3 i1 = min(i0 + ivec3(1), ssz - 1);
    vec3 f = tc - vec3(i0);
    float c00 = mix(imageLoad(sdf_grid, ivec3(i0.x, i0.y, i0.z)).r, imageLoad(sdf_grid, ivec3(i1.x, i0.y, i0.z)).r, f.x);
    float c10 = mix(imageLoad(sdf_grid, ivec3(i0.x, i1.y, i0.z)).r, imageLoad(sdf_grid, ivec3(i1.x, i1.y, i0.z)).r, f.x);
    float c01 = mix(imageLoad(sdf_grid, ivec3(i0.x, i0.y, i1.z)).r, imageLoad(sdf_grid, ivec3(i1.x, i0.y, i1.z)).r, f.x);
    float c11 = mix(imageLoad(sdf_grid, ivec3(i0.x, i1.y, i1.z)).r, imageLoad(sdf_grid, ivec3(i1.x, i1.y, i1.z)).r, f.x);
    return mix(mix(c00, c10, f.y), mix(c01, c11, f.y), f.z);
}
void main() {
    ivec3 sz = pc.gsize_flags.xyz;
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz - 1)) || any(lessThan(p, ivec3(1)))) return;
    int cell = p.x + sz.x * (p.y + sz.y * p.z);
    vec4 vc = vgrid.v[cell];
    if (vc.w > 0.5) return; // only fluid cells (ctype == 0)

    vec3 ext = max(pc.bmax_mult.xyz - pc.bmin_dt.xyz, vec3(1e-5));
    vec3 cell_sz = ext / vec3(sz);
    vec3 uvw = (vec3(p) + 0.5) / vec3(sz);
    float sdf_cm = sample_sdf_cm(uvw);
    int flags = pc.gsize_flags.w;
    bool is_sphere = (flags & 4) != 0;
    bool is_foot = ((flags & 8) != 0) && !is_sphere;
    // UE 007_ParticleGPUComputeScript.gpu.hlsl: In_SDFMinValue = -1e6, In_SDFMaxValue = 0.0001 cm
    // Allow full submerged depth (-100 cm) matching UE (needed for both foot strokes and StopTest t=120..150 residual vorticity)
    float min_cm = -100.0;
    float max_cm = min(max(pc.vthr_sdf.w, 5.0), 6.0);
    if (sdf_cm < min_cm || sdf_cm > max_cm) return;

    int sx = sz.x, sxy = sz.x * sz.y;
    vec3 vxp = vgrid.v[cell + 1].xyz;
    vec3 vxm = vgrid.v[cell - 1].xyz;
    vec3 vyp = vgrid.v[cell + sx].xyz;
    vec3 vym = vgrid.v[cell - sx].xyz;
    vec3 vzp = vgrid.v[cell + sxy].xyz;
    vec3 vzm = vgrid.v[cell - sxy].xyz;
    vec3 inv2d = 0.5 / max(cell_sz, vec3(1e-4));
    vec3 curl = vec3(
        (vyp.z - vym.z) * inv2d.y - (vzp.y - vzm.y) * inv2d.z,
        (vzp.x - vzm.x) * inv2d.z - (vxp.z - vxm.z) * inv2d.x,
        (vxp.y - vxm.y) * inv2d.x - (vyp.x - vym.x) * inv2d.y
    );
    float vort = length(curl);
    float spd = length(vc.xyz);

    // Check surface crest / air-adjacency and solid-collider adjacency (strict vorticity emission matching UE)
    bool near_air = (vgrid.v[cell + sx].w > 1.5) || (vgrid.v[cell + 1].w > 1.5) || (vgrid.v[cell - 1].w > 1.5)
                 || (vgrid.v[cell + sxy].w > 1.5) || (vgrid.v[cell - sxy].w > 1.5);
    bool near_solid = (vgrid.v[cell + 1].w > 0.5 && vgrid.v[cell + 1].w < 1.5)
                   || (vgrid.v[cell - 1].w > 0.5 && vgrid.v[cell - 1].w < 1.5)
                   || (vgrid.v[cell + sx].w > 0.5 && vgrid.v[cell + sx].w < 1.5)
                   || (vgrid.v[cell - sx].w > 0.5 && vgrid.v[cell - sx].w < 1.5)
                   || (vgrid.v[cell + sxy].w > 0.5 && vgrid.v[cell + sxy].w < 1.5)
                   || (vgrid.v[cell - sxy].w > 0.5 && vgrid.v[cell - sxy].w < 1.5);
    float col_spd = 0.0;
    if (vgrid.v[cell + 1].w > 0.5 && vgrid.v[cell + 1].w < 1.5) col_spd = max(col_spd, length(vgrid.v[cell + 1].xyz));
    if (vgrid.v[cell - 1].w > 0.5 && vgrid.v[cell - 1].w < 1.5) col_spd = max(col_spd, length(vgrid.v[cell - 1].xyz));
    if (vgrid.v[cell + sx].w > 0.5 && vgrid.v[cell + sx].w < 1.5) col_spd = max(col_spd, length(vgrid.v[cell + sx].xyz));
    if (vgrid.v[cell - sx].w > 0.5 && vgrid.v[cell - sx].w < 1.5) col_spd = max(col_spd, length(vgrid.v[cell - sx].xyz));
    if (vgrid.v[cell + sxy].w > 0.5 && vgrid.v[cell + sxy].w < 1.5) col_spd = max(col_spd, length(vgrid.v[cell + sxy].xyz));
    if (vgrid.v[cell - sxy].w > 0.5 && vgrid.v[cell - sxy].w < 1.5) col_spd = max(col_spd, length(vgrid.v[cell - sxy].xyz));
    bool interior = (p.x > 2 && p.x < sz.x - 3 && p.y > 2 && p.z > 2 && p.z < sz.z - 3);
    bool near_collider = near_solid && interior;
    float energy = 0.0;
    bool is_sphere_late = (flags & 16) != 0;
    bool is_sphere_ret = (flags & 32) != 0;
    vec3 wpos_cell = pc.bmin_dt.xyz + uvw * ext;
    // UE breaking crest height z > 78 cm (+14 cm domain origin = 0.92 m Godot)
    bool high_crest = (wpos_cell.y > 0.92);
    // Require actual collider motion for non-foot sphere contact; walking feet emit from fluid wake vorticity (matches UE 007 timing: contact + 8..10 ticks)
    bool foot_surface_zone = (!is_foot) || (wpos_cell.y < 0.76);
    bool active_col_emit = (!is_foot) && near_collider && col_spd > 0.28 && spd > 0.45;
    // Exact UE 007_ParticleGPUComputeScript.gpu.hlsl vorticity emission (StaticTest has vort==0 & spd==0 -> 0 births)
    float vort_thr = is_foot ? (pc.vort_vel.x * 0.85) : (pc.vort_vel.x * 0.16);
    bool wake_emit = (vort > vort_thr && spd > (is_foot ? 0.18 : 0.06) && (!near_solid || is_foot) && interior && foot_surface_zone);
    if (active_col_emit) {
        energy += clamp((vort - pc.vort_vel.x * 0.25) / max(pc.vort_vel.y - pc.vort_vel.x * 0.25, 0.5), 0.0, 1.0);
        energy += clamp((spd - 0.45) / 0.85, 0.0, 1.0);
        energy *= 1.85;
    } else if (wake_emit) {
        energy += clamp((vort - vort_thr) / max(pc.vort_vel.y - vort_thr, 1.0), 0.0, 1.0) * pc.vort_vel.z;
        energy *= is_foot ? 1.72 : 0.62;
    } else {
        return;
    }
    if (energy <= 0.002) return;

    uint seed = uint(pc.limits_seed.z) ^ (uint(cell) * 747796405u) ^ (uint(pc.limits_seed.w) * 2654435761u);
    float rate_mult = active_col_emit ? 1.75 : (is_foot ? 2.60 : 0.72);
    float prob = clamp(energy * pc.bmax_mult.w * pc.bmin_dt.w * 13.5 * rate_mult, 0.0, 0.95);
    if (rand01(seed) >= prob) return;

    uint spawned = atomicAdd(cnt.c[0], 1u);
    if (spawned >= uint(pc.limits_seed.y)) return;

    uint max_sec = uint(max(pc.limits_seed.x, 1));
    uint slot = atomicAdd(cnt.c[1], 1u) % max_sec;

    vec3 jitter = (vec3(rand01(seed), rand01(seed), rand01(seed)) - 0.5) * (cell_sz + vec3(pc.spawn_v.z));
    vec3 wpos = pc.bmin_dt.xyz + uvw * ext + jitter;
    vec3 rvel = (vec3(rand01(seed), rand01(seed), rand01(seed)) - 0.5) * 2.0 * pc.spawn_v.w;
    vec3 pvel = vc.xyz * (pc.spawn_v.x * pc.spawn_v.y) + rvel;
    float ps = length(pvel);
    if (ps > pc.life_foam.z && pc.life_foam.z > 0.1) {
        pvel *= (pc.life_foam.z / ps);
    }
    float life = mix(pc.life_foam.x, pc.life_foam.y, rand01(seed));
    float sdf_m = sdf_cm * 0.01;
    float fband = pc.life_foam.w;
    // Classify initial state directly from SDF & local fluid velocity (no artificial height cutoff or upward boost; matches UE 007)
    float st = 1.0;
    if (sdf_m > fband) {
        st = 0.0;
    } else if (sdf_m < -fband) {
        st = 2.0;
    } else if (near_air && pvel.y > 0.95 && sdf_m > -fband * 0.25) {
        st = 0.0;
    }
    float size_m = mix(0.65, 1.45, rand01(seed));
    sec.p[slot].pos_age = vec4(wpos, 0.0);
    sec.p[slot].vel_life = vec4(pvel, max(life, 0.15));
    sec.p[slot].state_size_seed_alive = vec4(st, size_m, rand01(seed), 1.0);
}
)GLSL";

const char *kSecondaryUpdateGLSL = R"GLSL(
#version 450
layout(local_size_x=64,local_size_y=1,local_size_z=1) in;
struct SecParticle { vec4 pos_age; vec4 vel_life; vec4 state_size_seed_alive; };
layout(set=0,binding=0,std430) buffer SecBuf { SecParticle p[]; } sec;
layout(set=0,binding=1,std430) readonly buffer VelGrid { vec4 v[]; } vgrid;
layout(set=0,binding=2,r16f) uniform readonly image3D sdf_grid;
layout(set=0,binding=3,rgba32f) uniform writeonly image2D pack_img;
layout(push_constant,std430) uniform Push {
    vec4 bmin_dt;
    vec4 bmax_foam;
    vec4 grav_flags;
    vec4 buoy_maxs;
    vec4 aging_pad;
    ivec4 gsize_max;
    ivec4 tex_pad;
} pc;
float sample_sdf_m(vec3 uvw) {
    ivec3 ssz = imageSize(sdf_grid);
    if (ssz.x <= 1) return 1.0;
    vec3 tc = clamp(uvw * vec3(ssz) - 0.5, vec3(0.0), vec3(ssz - 1));
    ivec3 i0 = ivec3(floor(tc));
    ivec3 i1 = min(i0 + ivec3(1), ssz - 1);
    vec3 f = tc - vec3(i0);
    float c00 = mix(imageLoad(sdf_grid, ivec3(i0.x, i0.y, i0.z)).r, imageLoad(sdf_grid, ivec3(i1.x, i0.y, i0.z)).r, f.x);
    float c10 = mix(imageLoad(sdf_grid, ivec3(i0.x, i1.y, i0.z)).r, imageLoad(sdf_grid, ivec3(i1.x, i1.y, i0.z)).r, f.x);
    float c01 = mix(imageLoad(sdf_grid, ivec3(i0.x, i0.y, i1.z)).r, imageLoad(sdf_grid, ivec3(i1.x, i0.y, i1.z)).r, f.x);
    float c11 = mix(imageLoad(sdf_grid, ivec3(i0.x, i1.y, i1.z)).r, imageLoad(sdf_grid, ivec3(i1.x, i1.y, i1.z)).r, f.x);
    return 0.01 * mix(mix(c00, c10, f.y), mix(c01, c11, f.y), f.z);
}
vec4 sample_vel_type(vec3 uvw, ivec3 sz) {
    vec3 gp = clamp(uvw * vec3(sz) - 0.5, vec3(0.0), vec3(sz - 1));
    ivec3 i0 = ivec3(floor(gp));
    ivec3 i1 = min(i0 + ivec3(1), sz - 1);
    vec3 f = gp - vec3(i0);
    int sx = sz.x, sxy = sz.x * sz.y;
    vec3 v000 = vgrid.v[i0.x + sx * i0.y + sxy * i0.z].xyz;
    vec3 v100 = vgrid.v[i1.x + sx * i0.y + sxy * i0.z].xyz;
    vec3 v010 = vgrid.v[i0.x + sx * i1.y + sxy * i0.z].xyz;
    vec3 v110 = vgrid.v[i1.x + sx * i1.y + sxy * i0.z].xyz;
    vec3 v001 = vgrid.v[i0.x + sx * i0.y + sxy * i1.z].xyz;
    vec3 v101 = vgrid.v[i1.x + sx * i0.y + sxy * i1.z].xyz;
    vec3 v011 = vgrid.v[i0.x + sx * i1.y + sxy * i1.z].xyz;
    vec3 v111 = vgrid.v[i1.x + sx * i1.y + sxy * i1.z].xyz;
    vec3 v00 = mix(v000, v100, f.x);
    vec3 v10 = mix(v010, v110, f.x);
    vec3 v01 = mix(v001, v101, f.x);
    vec3 v11 = mix(v011, v111, f.x);
    vec3 vel = mix(mix(v00, v10, f.y), mix(v01, v11, f.y), f.z);
    ivec3 nc = clamp(ivec3(floor(uvw * vec3(sz))), ivec3(0), sz - 1);
    float ctype = vgrid.v[nc.x + sx * nc.y + sxy * nc.z].w;
    return vec4(vel, ctype);
}
void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= uint(pc.gsize_max.w)) return;
    int tw = max(pc.tex_pad.x, 1);
    ivec2 tc0 = ivec2(int(idx) % tw, (int(idx) / tw) * 2);
    ivec2 tc1 = ivec2(tc0.x, tc0.y + 1);

    vec4 p_age = sec.p[idx].pos_age;
    vec4 v_life = sec.p[idx].vel_life;
    vec4 st_meta = sec.p[idx].state_size_seed_alive;
    if (st_meta.w < 0.5) {
        imageStore(pack_img, tc0, vec4(0.0));
        imageStore(pack_img, tc1, vec4(0.0, 0.0, 0.0, 1.0));
        return;
    }

    float dt = pc.bmin_dt.w;
    vec3 pos = p_age.xyz;
    vec3 vel = v_life.xyz;
    float life = max(v_life.w, 0.1);
    int st = int(round(st_meta.x));
    float rate = (st == 0) ? pc.aging_pad.x : ((st == 1) ? pc.aging_pad.y : pc.aging_pad.z);
    float age = p_age.w + dt * max(rate, 0.05);

    vec3 ext = max(pc.bmax_foam.xyz - pc.bmin_dt.xyz, vec3(1e-5));
    vec3 uvw = (pos - pc.bmin_dt.xyz) / ext;
    if (age >= life || any(lessThan(uvw, vec3(0.0))) || any(greaterThan(uvw, vec3(1.0)))) {
        sec.p[idx].state_size_seed_alive.w = 0.0;
        imageStore(pack_img, tc0, vec4(0.0));
        imageStore(pack_img, tc1, vec4(0.0, 0.0, 0.0, 1.0));
        return;
    }

    vec4 vt = sample_vel_type(uvw, pc.gsize_max.xyz);
    if (vt.w > 0.5 && vt.w < 1.5) {
        // Inside solid boundary/collider -> KillParticles(IsInsideBoundary)
        sec.p[idx].state_size_seed_alive.w = 0.0;
        imageStore(pack_img, tc0, vec4(0.0));
        imageStore(pack_img, tc1, vec4(0.0, 0.0, 0.0, 1.0));
        return;
    }

    float sdf_m = sample_sdf_m(uvw);
    int uflags = pc.tex_pad.y;
    bool u_is_foot = ((uflags & 8) != 0) && ((uflags & 4) == 0);
    float fband = max(pc.bmax_foam.w, 0.010);
    float spray_thr = u_is_foot ? 0.002 : 0.0;

    // Exact UE 007_ParticleGPUComputeScript.gpu.hlsl CustomHlsl5FE505E1 state machine:
    // On birth tick (p_age.w <= 1e-5), UE MapSpawn leaves State=Foam before first MapUpdate runs;
    // on subsequent ticks: -fband < SDF < spray_thr -> Foam (1), SDF >= spray_thr -> Spray (0), SDF <= -fband -> Bubble (2).
    if (p_age.w <= 1e-5) {
        st = 1;
        pos += vel * dt;
    } else if (sdf_m > -fband && sdf_m < spray_thr) {
        st = 1;
        vel = vt.xyz;
        pos += vel * dt;
    } else if (sdf_m >= spray_thr) {
        st = 0;
        vel += pc.grav_flags.xyz * dt;
        pos += vel * dt;
    } else {
        st = 2;
        // Accumulate buoyancy acceleration with fluid drag (matches UE 007 OutVelocity += BubbleBuoyancy * dt)
        vel = mix(vel, vt.xyz, 0.12) + pc.buoy_maxs.xyz * dt;
        pos += vel * dt;
    }

    sec.p[idx].pos_age = vec4(pos, age);
    sec.p[idx].vel_life = vec4(vel, life);
    sec.p[idx].state_size_seed_alive.x = float(st);

    float rel_age = clamp(age / life, 0.0, 1.0);
    float packed = (float(st) + 1.0) * 10.0 + clamp(st_meta.y, 0.2, 4.0);
    // Lift rendered foam sprites +2.4 cm above SDF==0 depth buffer without altering physics position pos
    vec3 render_pos = pos + vec3(0.0, (st == 1) ? 0.024 : 0.0, 0.0);
    imageStore(pack_img, tc0, vec4(render_pos, packed));
    imageStore(pack_img, tc1, vec4(vel, rel_age));
}
)GLSL";

const char *kPrimaryWWPackGLSL = R"GLSL(
#version 450
layout(local_size_x=64,local_size_y=1,local_size_z=1) in;
struct PrimaryWW { vec4 pos_cls; vec4 meta; };
layout(set=0,binding=0,std430) readonly buffer PrimaryWWBuf { PrimaryWW p[]; } pww;
layout(set=0,binding=1,std430) readonly buffer PrimaryWWCounter { uint c[]; } pww_cnt;
layout(set=0,binding=2,rgba32f) uniform writeonly image2D pack_img;
layout(push_constant,std430) uniform Push {
    ivec4 max_tw_pad; // x=max_count, y=tex_width, z=0, w=0
} pc;
void main() {
    uint idx = gl_GlobalInvocationID.x;
    uint cap = uint(max(pc.max_tw_pad.x, 1));
    if (idx >= cap) return;
    int tw = max(pc.max_tw_pad.y, 1);
    ivec2 tc0 = ivec2(int(idx) % tw, (int(idx) / tw) * 2);
    ivec2 tc1 = ivec2(tc0.x, tc0.y + 1);
    uint active_cnt = min(pww_cnt.c[0], cap);
    if (idx >= active_cnt) {
        imageStore(pack_img, tc0, vec4(0.0));
        imageStore(pack_img, tc1, vec4(0.0, 0.0, 0.0, 1.0));
        return;
    }
    vec4 pc0 = pww.p[idx].pos_cls;
    vec4 mt = pww.p[idx].meta;
    float cls = clamp(round(pc0.w), 0.0, 1.0); // 0=spray, 1=foam
    float diam_m = 0.5 * (mt.y + mt.z);
    float size_scale = clamp(diam_m / 0.032, 0.25, 4.0);
    float packed = (cls + 1.0) * 10.0 + size_scale;
    imageStore(pack_img, tc0, vec4(pc0.xyz, packed));
    imageStore(pack_img, tc1, vec4(0.0, 0.0, 0.0, 0.25));
}
)GLSL";
} // namespace

PackedStringArray flip_kernel_sources() {
    PackedStringArray sources = surface_kernel_sources();
    for (auto *code : {kSeedTankGLSL, kEmitNozzleGLSL, kP2GGLSL, kNormalizeGLSL, kExtrapolateGLSL,
                       kDivergenceGLSL, kPressureGLSL, kWallRhsGLSL, kCheckerboardGLSL, kProjectGLSL, kG2PGLSL,
                       kSecondaryEmitGLSL, kSecondaryUpdateGLSL, kPrimaryWWPackGLSL}) {
        sources.append(code);
    }
    return sources;
}

void clear_flip_pipeline_cache() {
    RenderingServer *rs = RenderingServer::get_singleton();
    RenderingDevice *main_rd = rs ? rs->get_rendering_device() : nullptr;
    auto free_on_rt = []() {
        std::lock_guard<std::mutex> lock(g_flip_cache_mutex);
        RenderingServer *srv = RenderingServer::get_singleton();
        RenderingDevice *rd = srv ? srv->get_rendering_device() : nullptr;
        if (rd && rd == g_cached_main_rd) {
            for (auto &kv : g_main_rd_passes) {
                if (kv.second.pipeline.is_valid()) rd->free_rid(kv.second.pipeline);
                if (kv.second.shader.is_valid()) rd->free_rid(kv.second.shader);
            }
        }
        g_main_rd_passes.clear();
        g_cached_main_rd = nullptr;
    };
    if (rs && main_rd) {
        if (rs->is_on_render_thread()) {
            free_on_rt();
        } else {
            std::lock_guard<std::mutex> lock(g_flip_cache_mutex);
            g_main_rd_passes.clear();
            g_cached_main_rd = nullptr;
        }
    } else {
        std::lock_guard<std::mutex> lock(g_flip_cache_mutex);
        g_main_rd_passes.clear();
        g_cached_main_rd = nullptr;
    }
}

String Execution::build_pass(RenderingDevice *rd, Pass &pass, const String &glsl) {
    RenderingServer *rs = RenderingServer::get_singleton();
    const bool is_main_rd = rs && rd == rs->get_rendering_device();
    std::string digest_key;
    if (is_main_rd) {
        digest_key = glsl.sha256_text().utf8().get_data();
        std::lock_guard<std::mutex> lock(g_flip_cache_mutex);
        if (g_cached_main_rd != rd) {
            g_main_rd_passes.clear();
            g_cached_main_rd = rd;
        }
        auto it = g_main_rd_passes.find(digest_key);
        if (it != g_main_rd_passes.end() && it->second.shader.is_valid() && it->second.pipeline.is_valid()) {
            pass.shader = it->second.shader;
            pass.pipeline = it->second.pipeline;
            pass.shared = true;
            return "";
        }
    }

    Ref<RDShaderSPIRV> spirv = packaged_kernel(glsl);
    if (spirv.is_null()) {
        Ref<RDShaderSource> src;
        src.instantiate();
        src->set_stage_source(RenderingDevice::SHADER_STAGE_COMPUTE, glsl);
        spirv = rd->shader_compile_spirv_from_source(src);
    }
    if (spirv.is_null())
        return "FLIP compute shader SPIR-V compilation failed.";
    String err = spirv->get_stage_compile_error(RenderingDevice::SHADER_STAGE_COMPUTE);
    if (!err.is_empty())
        return "FLIP compute compile error: " + err;
    pass.shader = rd->shader_create_from_spirv(spirv);
    if (!pass.shader.is_valid())
        return "Could not create FLIP shader.";
    pass.pipeline = rd->compute_pipeline_create(pass.shader);
    if (!pass.pipeline.is_valid())
        return "Could not create FLIP pipeline.";
    pass.shared = false;
    if (is_main_rd && !digest_key.empty()) {
        std::lock_guard<std::mutex> lock(g_flip_cache_mutex);
        g_main_rd_passes[digest_key] = CachedMainPass{pass.shader, pass.pipeline};
        pass.shared = true;
    }
    return "";
}

void Execution::free_pass(RenderingDevice *rd, Pass &pass) {
    for (int i = 0; i < 4; ++i) {
        if (pass.sets[i].is_valid()) {
            if (rd->uniform_set_is_valid(pass.sets[i]))
                rd->free_rid(pass.sets[i]);
            pass.sets[i] = RID();
        }
    }
    if (!pass.shared) {
        if (pass.pipeline.is_valid()) rd->free_rid(pass.pipeline);
        if (pass.shader.is_valid()) rd->free_rid(pass.shader);
    }
    pass.pipeline = RID();
    pass.shader = RID();
    pass.shared = false;
}

String Execution::initialize(RenderingDevice *rd, const Dictionary &config, const PackedFloat32Array &initial_particles) {
    clear(rd);
    grid_size = Vector3i(std::clamp<int>(int(config.get("nx", 32)), 4, 256),
                         std::clamp<int>(int(config.get("ny", 32)), 4, 256),
                         std::clamp<int>(int(config.get("nz", 32)), 4, 256));
    bounds_min = config.get("bounds_min", Vector3(0.0f, 0.0f, 0.0f));
    bounds_max = config.get("bounds_max", Vector3(3.2f, 3.2f, 3.2f));
    gravity = config.get("gravity", Vector3(0.0f, -9.8f, 0.0f));
    pressure_iterations = std::clamp<int>(int(config.get("pressure_iterations", 16)), 1, 512);
    extrapolate_iterations = std::clamp<int>(int(config.get("extrapolate_iterations", 2)), 0, 8);
    flip_ratio = std::clamp(float(double(config.get("flip_ratio", 0.95))), 0.0f, 1.0f);
    relaxation = std::clamp(float(double(config.get("relaxation", 1.0))), 0.0f, 1.0f);
    collision_velocity_mult = float(double(config.get("collision_velocity_mult", 1.0)));
    neighbor_transfer = bool(config.get("neighbor_grid_transfer", false));
    boundary_width = int(config.get("boundary_width", 2));
    open_faces = int(config.get("open_faces", 8));
    rng_seed = uint32_t(int64_t(config.get("rng_seed", 4242)));
    rfx_tank_profile = bool(config.get("rfx_tank_profile", false));
    rfx_free_surface_transport = bool(config.get("rfx_free_surface_transport", false));
    preserve_volume = bool(config.get("preserve_volume", false));
    rfx_initial_flow = config.get("rfx_initial_flow", Vector3(0.0f, 0.0f, 0.0f));
    rfx_domain_origin_ue = config.get("rfx_domain_origin_ue", Vector3(0.0f, 0.0f, 0.0f));
    rfx_bow_centre_ue = Vector3(0.0f, 0.0f, -500.0f);
    rfx_bow_motion_ue = Vector3(0.0f, 0.0f, 0.0f);
    rfx_release_flow_ue = Vector3(0.0f, 0.0f, 0.0f);
    rfx_params_dirty = true;
    total_emitted_births = 0;

    if (neighbor_transfer && (boundary_width < 1 || 2 * int64_t(boundary_width) >= std::min({grid_size.x, grid_size.y, grid_size.z}) || open_faces < 0 || open_faces > 63))
        return "Invalid FLIP domain border width or open face mask.";
    if (initial_particles.size() % 6 != 0)
        return "FLIP particles require six floats per record.";

    const bool seed_gpu = bool(config.get("seed_tank_gpu", false)) && initial_particles.is_empty();
    particles_per_cell = std::clamp<int>(int(config.get("particles_per_cell", 8)), 1, 16);
    int gpu_tank_ppc = particles_per_cell;
    Vector3i gpu_cmin(0, 0, 0), gpu_cspan(0, 0, 0);
    float gpu_max_y = bounds_min.y;
    int computed_gpu_tank = 0;
    const int tank_height = std::clamp<int>(int(config.get("tank_height_cells", -1)), -1, grid_size.y);
    indexed_tank = tank_height > 0;
    tank_reset_pending = indexed_tank && !bool(config.get("pressure_on_reset", true));
    if (seed_gpu) {
        float water_h = float(double(config.get("water_height_m", 0.0)));
        if (tank_height >= 0 ? tank_height > 0 : water_h > 0.005f) {
            Vector3 ext = bounds_max - bounds_min;
            Vector3 csz(ext.x / float(grid_size.x), ext.y / float(grid_size.y), ext.z / float(grid_size.z));
            int bw = neighbor_transfer ? boundary_width : 1;
            int ix0 = (neighbor_transfer && (open_faces & 1)) ? 0 : bw;
            int ix1 = (neighbor_transfer && (open_faces & 2)) ? grid_size.x : (grid_size.x - bw);
            int iy0 = (neighbor_transfer && (open_faces & 4)) ? 0 : bw;
            int iy1_cap = (neighbor_transfer && (open_faces & 8)) ? grid_size.y : (grid_size.y - bw);
            int iz0 = (neighbor_transfer && (open_faces & 16)) ? 0 : bw;
            int iz1 = (neighbor_transfer && (open_faces & 32)) ? grid_size.z : (grid_size.z - bw);
            int ny_fill = 0;
            if (tank_height >= 0) {
                // The source spawn index includes entire layers. Never cull
                // individual jittered particles against the unrounded height.
                ny_fill = std::min(iy1_cap, tank_height) - iy0;
                gpu_max_y = bounds_max.y;
            } else {
                gpu_max_y = std::min(bounds_min.y + water_h, bounds_min.y + float(iy1_cap) * csz.y);
                for (int iy = iy0; iy < iy1_cap; ++iy) {
                    if (bounds_min.y + float(iy) * csz.y < gpu_max_y - 1e-5f)
                        ++ny_fill;
                }
            }
            if (ix1 > ix0 && iz1 > iz0 && ny_fill > 0) {
                gpu_cmin = Vector3i(ix0, iy0, iz0);
                gpu_cspan = Vector3i(ix1 - ix0, ny_fill, iz1 - iz0);
                int oversampling = std::max(0, int(config.get("tank_oversampling", 0)));
                if (oversampling > 0)
                    gpu_tank_ppc = std::min(16, gpu_tank_ppc + std::min(oversampling, 3));
                int64_t raw_tank = int64_t(gpu_cspan.x) * int64_t(gpu_cspan.y) * int64_t(gpu_cspan.z) * int64_t(gpu_tank_ppc);
                computed_gpu_tank = int(std::min<int64_t>(raw_tank, kMaxParticlesLimit));
            }
        }
    }

    int init_cnt = seed_gpu ? computed_gpu_tank : int(initial_particles.size() / 6);
    max_particles = std::clamp<int>(int(config.get("max_particles", std::max(init_cnt, 65536))),
                                    std::max(init_cnt, 1), kMaxParticlesLimit);
    if (seed_gpu && computed_gpu_tank > max_particles) {
        int64_t cell_total = std::max<int64_t>(1, int64_t(gpu_cspan.x) * int64_t(gpu_cspan.y) * int64_t(gpu_cspan.z));
        gpu_tank_ppc = std::max(1, int(max_particles / cell_total));
        computed_gpu_tank = int(std::min<int64_t>(cell_total * gpu_tank_ppc, max_particles));
        init_cnt = computed_gpu_tank;
    }
    particle_count = init_cnt;
    tank_particle_count = int(config.get("preserve_tank_floor", true)) ? std::min(init_cnt, std::max(0, max_particles - 4096)) : 0;
    write_cursor = (max_particles > 0) ? (particle_count % max_particles) : 0;
    if (write_cursor < tank_particle_count && particle_count >= max_particles)
        write_cursor = tank_particle_count;

    const int64_t cells = int64_t(grid_size.x) * int64_t(grid_size.y) * int64_t(grid_size.z);
    const int64_t part_bytes = int64_t(max_particles) * 32;
    const int64_t grid_bytes = cells * (16 + 4 + 16 * 3 + 8 * 2 + 4 + 16 + 8);
    const int64_t max_budget_bytes = int64_t(config.get("max_vram_mb", 1536)) * 1024 * 1024;
    if (part_bytes + grid_bytes > max_budget_bytes)
        return "FLIP solver configuration exceeds per-instance VRAM budget.";

    if (!initial_particles.is_empty()) {
        PackedFloat32Array packed;
        packed.resize(int64_t(max_particles) * 8);
        packed.fill(0.0f);
        float *dst = packed.ptrw();
        const float *src = initial_particles.ptr();
        for (int i = 0; i < particle_count; ++i) {
            float *d = dst + int64_t(i) * 8;
            const float *s = src + int64_t(i) * 6;
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 1.0f;
            d[4] = s[3]; d[5] = s[4]; d[6] = s[5]; d[7] = 0.0f;
        }
        PackedByteArray pbytes = packed.to_byte_array();
        particle_buf = rd->storage_buffer_create(uint32_t(pbytes.size()), pbytes);
    } else {
        particle_buf = rd->storage_buffer_create(uint32_t(part_bytes));
        if (particle_buf.is_valid() && computed_gpu_tank == 0)
            rd->buffer_clear(particle_buf, 0, uint32_t(part_bytes));
    }

    p2g_accum_buf = rd->storage_buffer_create(uint32_t(cells * 16));
    nq_count_buf = rd->storage_buffer_create(uint32_t(cells * 4));
    vel_buf[0] = rd->storage_buffer_create(uint32_t(cells * 16));
    vel_buf[1] = rd->storage_buffer_create(uint32_t(cells * 16));
    vel_old_buf = rd->storage_buffer_create(uint32_t(cells * 16));
    press_buf[0] = rd->storage_buffer_create(uint32_t(cells * 8));
    press_buf[1] = rd->storage_buffer_create(uint32_t(cells * 8));
    press_ping_buf = rd->storage_buffer_create(uint32_t(cells * 4));
    const int64_t cb_tiles = int64_t((grid_size.x + 15) / 16) * int64_t((grid_size.y + 3) / 4) * int64_t((grid_size.z + 1) / 2);
    tile_mask_buf = rd->storage_buffer_create(uint32_t(cb_tiles * 4));

    const uint32_t col_buf_bytes = uint32_t(32 + kMaxColliders * 9 * 16);
    PackedByteArray col_init;
    col_init.resize(col_buf_bytes);
    col_init.fill(0);
    collider_buf = rd->storage_buffer_create(col_buf_bytes, col_init);
    colliders_dirty = true;
    had_nonzero_colliders = true;

    PackedFloat32Array sdf_init;
    sdf_init.resize(cells * 4);
    float *msdf_ptr = sdf_init.ptrw();
    for (int64_t ci = 0; ci < cells; ++ci) {
        msdf_ptr[ci * 4 + 0] = 0.0f;
        msdf_ptr[ci * 4 + 1] = 0.0f;
        msdf_ptr[ci * 4 + 2] = 0.0f;
        msdf_ptr[ci * 4 + 3] = 1e6f;
    }
    PackedByteArray sdf_bytes = sdf_init.to_byte_array();
    mesh_sdf_buf = rd->storage_buffer_create(uint32_t(sdf_bytes.size()), sdf_bytes);
    mesh_sdf_dirty = false;

    const uint32_t rfx_flight_bytes = uint32_t(int64_t(rfx_free_surface_transport ? max_particles : 1) * 32);
    rfx_flight_buf = rd->storage_buffer_create(rfx_flight_bytes);
    if (rfx_flight_buf.is_valid())
        rd->buffer_clear(rfx_flight_buf, 0, rfx_flight_bytes);
    PackedByteArray rfx_init;
    rfx_init.resize(80);
    rfx_init.fill(0);
    rfx_params_buf = rd->storage_buffer_create(80, rfx_init);

    const uint32_t pww_bytes = uint32_t(int64_t(rfx_free_surface_transport ? kPrimaryWWMaxCount : 1) * 32);
    primary_ww_buf = rd->storage_buffer_create(pww_bytes);
    if (primary_ww_buf.is_valid())
        rd->buffer_clear(primary_ww_buf, 0, pww_bytes);
    PackedByteArray pww_cnt_init;
    pww_cnt_init.resize(16);
    pww_cnt_init.fill(0);
    primary_ww_counter_buf = rd->storage_buffer_create(16, pww_cnt_init);

    if (!particle_buf.is_valid() || !p2g_accum_buf.is_valid() || !nq_count_buf.is_valid() || !vel_buf[0].is_valid() ||
        !vel_buf[1].is_valid() || !vel_old_buf.is_valid() || !press_buf[0].is_valid() ||
        !press_buf[1].is_valid() || !press_ping_buf.is_valid() || !tile_mask_buf.is_valid() || !collider_buf.is_valid() || !mesh_sdf_buf.is_valid() ||
        !rfx_flight_buf.is_valid() || !rfx_params_buf.is_valid() || !primary_ww_buf.is_valid() || !primary_ww_counter_buf.is_valid())
        return "Could not allocate FLIP GPU storage buffers.";

    allocated_vram_bytes = part_bytes + grid_bytes + col_buf_bytes;

    Ref<RDTextureFormat> tf;
    tf.instantiate();
    tf->set_texture_type(RenderingDevice::TEXTURE_TYPE_3D);
    tf->set_format(RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);
    tf->set_width(grid_size.x);
    tf->set_height(grid_size.y);
    tf->set_depth(grid_size.z);
    tf->set_usage_bits(RenderingDevice::TEXTURE_USAGE_STORAGE_BIT | RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
                       RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT | RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT);
    Ref<RDTextureView> view;
    view.instantiate();
    surface_img = rd->texture_create(tf, view);
    if (!surface_img.is_valid())
        return "Could not create FLIP surface 3D texture.";
    rd->texture_clear(surface_img, Color(0, 0, 0, 0), 0, 1, 0, 1);
    if (rd == RenderingServer::get_singleton()->get_rendering_device()) {
        surface_tex.instantiate();
        surface_tex->set_texture_rd_rid(surface_img);
    }

    String err;
    if (!(err = build_pass(rd, p_seed_tank, kSeedTankGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_emit_nozzle, kEmitNozzleGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_p2g, kP2GGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_normalize, kNormalizeGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_extrapolate, kExtrapolateGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_divergence, kDivergenceGLSL)).is_empty()) return err;
    if (!neighbor_transfer && !(err = build_pass(rd, p_pressure, kPressureGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_project, kProjectGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_g2p, kG2PGLSL)).is_empty()) return err;
    if (neighbor_transfer) {
        if (!(err = build_pass(rd, p_wall_rhs, kWallRhsGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_checkerboard, kCheckerboardGLSL)).is_empty()) return err;
        TypedArray<RDUniform> bindings;
        bindings.append(ssbo_uniform(0, press_ping_buf));
        bindings.append(ssbo_uniform(1, press_buf[1]));
        bindings.append(ssbo_uniform(2, tile_mask_buf));
        p_checkerboard.sets[0] = rd->uniform_set_create(bindings, p_checkerboard.shader, 0);
        if (!p_checkerboard.sets[0].is_valid()) return "Could not bind FLIP pressure stencil.";
    }

    {
        TypedArray<RDUniform> u;
        u.append(ssbo_uniform(0, particle_buf));
        p_seed_tank.sets[0] = rd->uniform_set_create(u, p_seed_tank.shader, 0);
    }
    {
        TypedArray<RDUniform> u;
        u.append(ssbo_uniform(0, particle_buf));
        u.append(ssbo_uniform(1, p2g_accum_buf));
        u.append(ssbo_uniform(2, nq_count_buf));
        p_p2g.sets[0] = rd->uniform_set_create(u, p_p2g.shader, 0);
    }
    {
        TypedArray<RDUniform> u;
        u.append(ssbo_uniform(0, p2g_accum_buf));
        u.append(ssbo_uniform(1, vel_buf[0]));
        u.append(ssbo_uniform(2, vel_old_buf));
        u.append(img_uniform(3, surface_img));
        u.append(ssbo_uniform(4, collider_buf));
        u.append(ssbo_uniform(5, mesh_sdf_buf));
        u.append(ssbo_uniform(6, tile_mask_buf));
        p_normalize.sets[0] = rd->uniform_set_create(u, p_normalize.shader, 0);
    }
    for (int v = 0; v < 2; ++v) {
        TypedArray<RDUniform> ue;
        ue.append(ssbo_uniform(0, vel_buf[v]));
        ue.append(ssbo_uniform(1, vel_buf[1 - v]));
        ue.append(ssbo_uniform(2, vel_old_buf));
        ue.append(ssbo_uniform(3, tile_mask_buf));
        p_extrapolate.sets[v] = rd->uniform_set_create(ue, p_extrapolate.shader, 0);

        TypedArray<RDUniform> ud;
        ud.append(ssbo_uniform(0, vel_buf[v]));
        ud.append(ssbo_uniform(1, press_buf[0]));
        ud.append(ssbo_uniform(2, tile_mask_buf));
        p_divergence.sets[v] = rd->uniform_set_create(ud, p_divergence.shader, 0);
        if (neighbor_transfer) {
            TypedArray<RDUniform> urhs;
            urhs.append(ssbo_uniform(0, vel_buf[v]));
            urhs.append(ssbo_uniform(1, press_buf[0]));
            urhs.append(ssbo_uniform(2, press_buf[1]));
            urhs.append(img_uniform(3, surface_img));
            urhs.append(ssbo_uniform(4, tile_mask_buf));
            p_wall_rhs.sets[v] = rd->uniform_set_create(urhs, p_wall_rhs.shader, 0);
            if (!p_wall_rhs.sets[v].is_valid()) return "Could not bind FLIP pressure boundary conditions.";
        }

        for (int p = 0; p < 2; ++p) {
            if (!neighbor_transfer) {
                TypedArray<RDUniform> upr;
                upr.append(ssbo_uniform(0, vel_buf[v]));
                upr.append(ssbo_uniform(1, press_buf[p]));
                upr.append(ssbo_uniform(2, press_buf[1 - p]));
                p_pressure.sets[v * 2 + p] = rd->uniform_set_create(upr, p_pressure.shader, 0);
            }

            TypedArray<RDUniform> upj;
            upj.append(ssbo_uniform(0, vel_buf[v]));
            upj.append(ssbo_uniform(1, press_buf[p]));
            upj.append(ssbo_uniform(2, vel_buf[1 - v]));
            upj.append(img_uniform(3, surface_img));
            upj.append(ssbo_uniform(4, press_ping_buf));
            upj.append(ssbo_uniform(5, tile_mask_buf));
            p_project.sets[v * 2 + p] = rd->uniform_set_create(upj, p_project.shader, 0);
        }
    }

    if (seed_gpu && computed_gpu_tank > 0) {
        Vector3 ext = bounds_max - bounds_min;
        Vector3 csz(ext.x / float(grid_size.x), ext.y / float(grid_size.y), ext.z / float(grid_size.z));
        PackedByteArray spc;
        spc.resize(112);
        spc.fill(0);
        spc.encode_float(0, bounds_min.x); spc.encode_float(4, bounds_min.y); spc.encode_float(8, bounds_min.z); spc.encode_float(12, gpu_max_y);
        spc.encode_float(16, csz.x); spc.encode_float(20, csz.y); spc.encode_float(24, csz.z); spc.encode_float(28, 0.0f);
        spc.encode_s32(32, gpu_cmin.x); spc.encode_s32(36, gpu_cmin.y); spc.encode_s32(40, gpu_cmin.z); spc.encode_s32(44, gpu_tank_ppc);
        spc.encode_s32(48, gpu_cspan.x); spc.encode_s32(52, gpu_cspan.y); spc.encode_s32(56, gpu_cspan.z); spc.encode_s32(60, int32_t(rng_seed));
        spc.encode_s32(64, computed_gpu_tank); spc.encode_s32(68, max_particles);
        spc.encode_float(80, rfx_initial_flow.x); spc.encode_float(84, rfx_initial_flow.y); spc.encode_float(88, rfx_initial_flow.z); spc.encode_float(92, rfx_tank_profile ? 1.0f : 0.0f);
        spc.encode_s32(96, grid_size.x); spc.encode_s32(100, grid_size.y); spc.encode_s32(104, grid_size.z); spc.encode_s32(108, 0);
        const Dictionary tank_random = config.get("tank_random", Dictionary());
        if (tank_height > 0 && tank_random.has("call_id") && tank_random.has("emitter_seed")) {
            spc.encode_s32(72, int32_t(tank_random["call_id"]));
            spc.encode_s32(76, int32_t(tank_random.get("counter", 0)));
            spc.encode_s32(108, int32_t(tank_random["emitter_seed"]));
        }
        int64_t slist = rd->compute_list_begin();
        rd->compute_list_bind_compute_pipeline(slist, p_seed_tank.pipeline);
        rd->compute_list_bind_uniform_set(slist, p_seed_tank.sets[0], 0);
        rd->compute_list_set_push_constant(slist, spc, spc.size());
        rd->compute_list_dispatch(slist, (max_particles + 63) / 64, 1, 1);
        rd->compute_list_add_barrier(slist);
        rd->compute_list_end();
    }

    if (config.has("surface_sdf")) {
        if (config["surface_sdf"].get_type() != Variant::DICTIONARY)
            return "Expected a surface_sdf dictionary.";
        String sdf_err = initialize_sdf(rd, config["surface_sdf"]);
        if (!sdf_err.is_empty())
            return sdf_err;
    } else {
        Ref<RDTextureFormat> sfmt;
        sfmt.instantiate();
        sfmt->set_texture_type(RenderingDevice::TEXTURE_TYPE_3D);
        sfmt->set_format(RenderingDevice::DATA_FORMAT_R16_SFLOAT);
        sfmt->set_width(1);
        sfmt->set_height(1);
        sfmt->set_depth(1);
        sfmt->set_usage_bits(RenderingDevice::TEXTURE_USAGE_STORAGE_BIT | RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
                             RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT);
        Ref<RDTextureView> sview;
        sview.instantiate();
        sdf_images[0] = rd->texture_create(sfmt, sview);
        if (sdf_images[0].is_valid())
            rd->texture_clear(sdf_images[0], Color(100.0f, 0, 0, 0), 0, 1, 0, 1);
    }
    for (int v = 0; v < 2; ++v) {
        TypedArray<RDUniform> ug;
        ug.append(ssbo_uniform(0, particle_buf));
        ug.append(ssbo_uniform(1, vel_buf[v]));
        ug.append(ssbo_uniform(2, vel_old_buf));
        ug.append(ssbo_uniform(3, collider_buf));
        ug.append(ssbo_uniform(4, rfx_flight_buf));
        ug.append(ssbo_uniform(5, rfx_params_buf));
        ug.append(img_uniform(6, sdf_images[0]));
        ug.append(ssbo_uniform(7, primary_ww_buf));
        ug.append(ssbo_uniform(8, primary_ww_counter_buf));
        p_g2p.sets[v] = rd->uniform_set_create(ug, p_g2p.shader, 0);
        if (!p_g2p.sets[v].is_valid()) return "Could not bind FLIP G2P uniform set.";
    }
    if (rfx_free_surface_transport) {
        const int pww_rows = (kPrimaryWWMaxCount + kPrimaryWWTexWidth - 1) / kPrimaryWWTexWidth;
        primary_ww_size = Vector2i(kPrimaryWWTexWidth, std::max(1, pww_rows) * 2);
        Ref<RDTextureFormat> ptf;
        ptf.instantiate();
        ptf->set_texture_type(RenderingDevice::TEXTURE_TYPE_2D);
        ptf->set_format(RenderingDevice::DATA_FORMAT_R32G32B32A32_SFLOAT);
        ptf->set_width(primary_ww_size.x);
        ptf->set_height(primary_ww_size.y);
        ptf->set_usage_bits(RenderingDevice::TEXTURE_USAGE_STORAGE_BIT | RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
                            RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT | RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT);
        Ref<RDTextureView> pview;
        pview.instantiate();
        primary_ww_img = rd->texture_create(ptf, pview);
        if (!primary_ww_img.is_valid()) return "Could not create FLIP primary whitewater texture.";
        rd->texture_clear(primary_ww_img, Color(0, 0, 0, 0), 0, 1, 0, 1);
        if (rd == RenderingServer::get_singleton()->get_rendering_device()) {
            primary_ww_tex.instantiate();
            primary_ww_tex->set_texture_rd_rid(primary_ww_img);
        }
        if (!(err = build_pass(rd, p_primary_ww_pack, kPrimaryWWPackGLSL)).is_empty()) return err;
        TypedArray<RDUniform> upw;
        upw.append(ssbo_uniform(0, primary_ww_buf));
        upw.append(ssbo_uniform(1, primary_ww_counter_buf));
        upw.append(img_uniform(2, primary_ww_img));
        p_primary_ww_pack.sets[0] = rd->uniform_set_create(upw, p_primary_ww_pack.shader, 0);
        if (!p_primary_ww_pack.sets[0].is_valid()) return "Could not bind FLIP primary whitewater pack set.";
    }
    {
        TypedArray<RDUniform> un;
        un.append(ssbo_uniform(0, particle_buf));
        un.append(img_uniform(1, sdf_images[0]));
        p_emit_nozzle.sets[0] = rd->uniform_set_create(un, p_emit_nozzle.shader, 0);
        if (!p_emit_nozzle.sets[0].is_valid())
            return "Could not bind FLIP nozzle emitter.";
    }
    if (config.has("secondary") && config["secondary"].get_type() == Variant::DICTIONARY) {
        String sec_err = initialize_secondary(rd, config["secondary"]);
        if (!sec_err.is_empty())
            return sec_err;
    }
    if (rd != RenderingServer::get_singleton()->get_rendering_device()) {
        rd->submit();
        rd->sync();
    }
    return "";
}

void Execution::set_colliders(const Array &colliders) {
    if (colliders.is_empty() && pending_colliders.is_empty() && !had_nonzero_colliders && !colliders_dirty)
        return;
    pending_colliders = colliders.duplicate(true);
    colliders_dirty = true;
}

void Execution::set_rfx_transport(const Vector3 &bow_centre_ue, const Vector3 &bow_motion_ue, const Vector3 &release_flow_ue, const Vector3 &domain_origin_ue) {
    rfx_bow_centre_ue = bow_centre_ue;
    rfx_bow_motion_ue = bow_motion_ue;
    rfx_release_flow_ue = release_flow_ue;
    rfx_domain_origin_ue = domain_origin_ue;
    rfx_params_dirty = true;
}

void Execution::emit_nozzle(RenderingDevice *rd, int count, const Dictionary &params) {
    if (!rd || !particle_buf.is_valid() || !p_emit_nozzle.pipeline.is_valid() || count <= 0 || max_particles <= 0)
        return;
    int wrap_min = std::clamp(tank_particle_count, 0, std::max(max_particles - 1, 0));
    int ring_len = std::max(max_particles - wrap_min, 1);
    int n = std::min(count, ring_len);

    Vector3 center = params.get("nozzle_pos", Vector3(0.0f, 1.5f, 0.0f));
    float radius = std::max(0.0f, float(double(params.get("nozzle_radius", 0.5))));
    Vector3 nscale = params.get("nozzle_scale", Vector3(1.0f, 1.0f, 1.0f));
    bool box_mode = bool(params.get("box_mode", false));
    if (box_mode)
        nscale = params.get("box_extents", Vector3(0.5f, 0.5f, 0.5f));
    Vector3 base_vel = params.get("emit_vel", Vector3());
    float dt_jitter = float(double(params.get("subtick_dt", 0.0)));
    bool use_cone = bool(params.get("use_cone", false));
    Vector3 cone_axis = params.get("cone_axis", Vector3(0.0f, 1.0f, 0.0f));
    float cone_deg = float(double(params.get("cone_angle_deg", 0.0)));
    float half_ang = float(Math::deg_to_rad(std::clamp(double(cone_deg) * 0.5, 0.0, 180.0)));
    float spd_min = float(double(params.get("cone_speed_min", 0.0)));
    float spd_max = float(double(params.get("cone_speed_max", 0.0)));
    float falloff = float(double(params.get("cone_falloff", 0.0)));
    float dist_exp = float(double(params.get("cone_dist_exp", 0.5)));
    bool no_interp = bool(params.get("no_interp", false));
    bool kill_inside_sdf = bool(params.get("kill_inside_sdf", false)) && (sdf_size.x > 1);

    int flags = (use_cone ? 1 : 0) | (box_mode ? 2 : 0) | (dt_jitter > 0.0f ? 4 : 0) | (no_interp ? 8 : 0) | (kill_inside_sdf ? 16 : 0);
    int32_t emitter_tick = params.has("emitter_tick_counter")
        ? int32_t(int64_t(params["emitter_tick_counter"]))
        : int32_t(1 + (total_emitted_births / std::max(count, 1)) * (12 + pressure_iterations));
    int32_t spawn_start = int32_t(particle_count);
    Vector3 ext = bounds_max - bounds_min;
    Vector3 inv_ext(1.0f / std::max(ext.x, 1e-5f), 1.0f / std::max(ext.y, 1e-5f), 1.0f / std::max(ext.z, 1e-5f));

    PackedByteArray pc;
    pc.resize(128);
    pc.fill(0);
    pc.encode_float(0, center.x); pc.encode_float(4, center.y); pc.encode_float(8, center.z); pc.encode_float(12, radius);
    pc.encode_float(16, nscale.x); pc.encode_float(20, nscale.y); pc.encode_float(24, nscale.z); pc.encode_float(28, float(flags));
    pc.encode_float(32, base_vel.x); pc.encode_float(36, base_vel.y); pc.encode_float(40, base_vel.z); pc.encode_float(44, dt_jitter);
    pc.encode_float(48, cone_axis.x); pc.encode_float(52, cone_axis.y); pc.encode_float(56, cone_axis.z); pc.encode_float(60, half_ang);
    pc.encode_float(64, spd_min); pc.encode_float(68, spd_max); pc.encode_float(72, falloff); pc.encode_float(76, dist_exp);
    pc.encode_s32(80, n); pc.encode_s32(84, write_cursor); pc.encode_s32(88, wrap_min); pc.encode_s32(92, max_particles);
    pc.encode_float(96, bounds_min.x); pc.encode_float(100, bounds_min.y); pc.encode_float(104, bounds_min.z); pc.encode_s32(108, emitter_tick);
    pc.encode_float(112, inv_ext.x); pc.encode_float(116, inv_ext.y); pc.encode_float(120, inv_ext.z); pc.encode_s32(124, spawn_start);

    int64_t list = rd->compute_list_begin();
    rd->compute_list_bind_compute_pipeline(list, p_emit_nozzle.pipeline);
    rd->compute_list_bind_uniform_set(list, p_emit_nozzle.sets[0], 0);
    rd->compute_list_set_push_constant(list, pc, pc.size());
    rd->compute_list_dispatch(list, (n + 63) / 64, 1, 1);
    rd->compute_list_add_barrier(list);
    rd->compute_list_end();

    int rel = (std::max(write_cursor - wrap_min, 0) + n) % ring_len;
    write_cursor = wrap_min + rel;
    particle_count = std::min(max_particles, particle_count + n);
    total_emitted_births += count;
}

Dictionary Execution::get_stage_timings() const {
    std::lock_guard<std::mutex> lock(timings_mutex);
    return last_stage_timings.duplicate(true);
}

String Execution::step(RenderingDevice *rd, float dt, bool local) {
    if (!particle_buf.is_valid() || dt <= 0.0f)
        return "";

    const bool do_prof = profiling_enabled;
    const bool sync_prof = do_prof && local;
    auto now_tp = []() { return std::chrono::steady_clock::now(); };
    auto dt_us = [](const std::chrono::steady_clock::time_point &a, const std::chrono::steady_clock::time_point &b) {
        return std::chrono::duration<double, std::micro>(b - a).count();
    };
    auto t_step_start = do_prof ? now_tp() : std::chrono::steady_clock::time_point();

    if (colliders_dirty && collider_buf.is_valid()) {
        int n = std::min<int>(int(pending_colliders.size()), kMaxColliders);
        if (n > 0 || had_nonzero_colliders) {
            PackedFloat32Array cdata;
            cdata.resize(8 + kMaxColliders * 36);
            cdata.fill(0.0f);
            float *cd = cdata.ptrw();
            int written = 0;
            active_collider_mask = 0;
            for (int i = 0; i < n; ++i) {
                if (pending_colliders[i].get_type() != Variant::DICTIONARY) continue;
                Dictionary c = pending_colliders[i];
                Vector3 pos = c.get("position", Vector3());
                String ctype_s = String(c.get("type", "sphere")).to_lower();
                int ctype = (ctype_s == "box") ? 1 : ((ctype_s == "capsule") ? 2 : ((ctype_s == "cylinder") ? 3 : 0));
                active_collider_mask |= (1 << ctype);
                float rad = float(double(c.get("radius", 0.5)));
                Vector3 ext = c.get("extents", Vector3(0.5f, 0.5f, 0.5f));
                Vector3 vel = c.get("velocity", Vector3());
                float vmult = float(double(c.get("velocity_mult", collision_velocity_mult)));
                Basis inv_b = c.get("inv_basis", Basis());
                Basis vgrad = c.get("vel_grad", Basis(Vector3(), Vector3(), Vector3()));
                if (c.has("angular_velocity")) {
                    Vector3 w = c["angular_velocity"];
                    // omega x r matrix rows: (0, -wz, wy), (wz, 0, -wx), (-wy, wx, 0)
                    vgrad = Basis(Vector3(0.0f, w.z, -w.y), Vector3(-w.z, 0.0f, w.x), Vector3(w.y, -w.x, 0.0f));
                }
                float *base_p = cd + 8 + written * 36;
                base_p[0] = pos.x; base_p[1] = pos.y; base_p[2] = pos.z; base_p[3] = rad;
                base_p[4] = ext.x; base_p[5] = ext.y; base_p[6] = ext.z; base_p[7] = float(ctype);
                base_p[8] = vel.x; base_p[9] = vel.y; base_p[10] = vel.z; base_p[11] = vmult;
                for (int r = 0; r < 3; ++r) {
                    base_p[12 + r * 4 + 0] = inv_b.rows[r].x;
                    base_p[12 + r * 4 + 1] = inv_b.rows[r].y;
                    base_p[12 + r * 4 + 2] = inv_b.rows[r].z;
                    base_p[12 + r * 4 + 3] = 0.0f;
                    base_p[24 + r * 4 + 0] = vgrad.rows[r].x;
                    base_p[24 + r * 4 + 1] = vgrad.rows[r].y;
                    base_p[24 + r * 4 + 2] = vgrad.rows[r].z;
                    base_p[24 + r * 4 + 3] = 0.0f;
                }
                ++written;
            }
            cd[0] = bounds_min.x; cd[1] = bounds_min.y; cd[2] = bounds_min.z; cd[3] = float(written);
            cd[4] = bounds_max.x; cd[5] = bounds_max.y; cd[6] = bounds_max.z; cd[7] = 0.0f;
            PackedByteArray cb = cdata.to_byte_array();
            rd->buffer_update(collider_buf, 0, uint32_t(cb.size()), cb);
            had_nonzero_colliders = (written > 0);
        }
        colliders_dirty = false;
    }
    if (mesh_sdf_dirty && mesh_sdf_buf.is_valid() && !pending_mesh_sdf.is_empty()) {
        PackedByteArray sb = pending_mesh_sdf.to_byte_array();
        rd->buffer_update(mesh_sdf_buf, 0, uint32_t(sb.size()), sb);
        mesh_sdf_dirty = false;
    }
    if (rfx_params_dirty && rfx_params_buf.is_valid()) {
        PackedFloat32Array rp;
        rp.resize(20);
        float *p = rp.ptrw();
        p[0] = rfx_bow_centre_ue.x; p[1] = rfx_bow_centre_ue.y; p[2] = rfx_bow_centre_ue.z; p[3] = 0.0f;
        p[4] = rfx_bow_motion_ue.x; p[5] = rfx_bow_motion_ue.y; p[6] = rfx_bow_motion_ue.z; p[7] = 0.0f;
        p[8] = rfx_release_flow_ue.x; p[9] = rfx_release_flow_ue.y; p[10] = rfx_release_flow_ue.z; p[11] = 0.0f;
        p[12] = rfx_domain_origin_ue.x; p[13] = rfx_domain_origin_ue.y; p[14] = rfx_domain_origin_ue.z; p[15] = 0.0f;
        p[16] = rfx_free_surface_transport ? 1.0f : 0.0f; p[17] = float(kPrimaryWWMaxCount); p[18] = preserve_volume ? 1.0f : 0.0f; p[19] = 0.0f;
        PackedByteArray rb = rp.to_byte_array();
        rd->buffer_update(rfx_params_buf, 0, uint32_t(rb.size()), rb);
        rfx_params_dirty = false;
    }

    auto t0 = do_prof ? now_tp() : std::chrono::steady_clock::time_point();
    const int64_t cells = int64_t(grid_size.x) * int64_t(grid_size.y) * int64_t(grid_size.z);
    rd->buffer_clear(p2g_accum_buf, 0, uint32_t(cells * 16));
    if (rfx_free_surface_transport && primary_ww_counter_buf.is_valid())
        rd->buffer_clear(primary_ww_counter_buf, 0, 4);
    if (neighbor_transfer && nq_count_buf.is_valid())
        rd->buffer_clear(nq_count_buf, 0, uint32_t(cells * 4));
    if (neighbor_transfer && press_ping_buf.is_valid())
        rd->buffer_clear(press_ping_buf, 0, uint32_t(cells * 4));
    if (tile_mask_buf.is_valid()) {
        const uint32_t tm_bytes = uint32_t(int64_t((grid_size.x + 15) / 16) * int64_t((grid_size.y + 3) / 4) * int64_t((grid_size.z + 1) / 2) * 4);
        rd->buffer_clear(tile_mask_buf, 0, tm_bytes);
    }
    if (sec_cfg.enabled && sec_counter_buf.is_valid()) {
        rd->buffer_clear(sec_counter_buf, 0, 4);
    }
    clear_sdf_raster(rd);
    // An imported tank can schedule pressure and velocity projection only
    // after the reset tick. Publish the seeded surface on that tick.
    const bool tank_reset = tank_reset_pending && particle_count == tank_particle_count;
    tank_reset_pending = false;
    if (particle_count <= 0 || tank_reset) {
        int64_t list = rd->compute_list_begin();
        draw_sdf(rd, list);
        rd->compute_list_end();
        if (local) {
            rd->submit();
            rd->sync();
        }
        return "";
    }

    int gx = (grid_size.x + 3) / 4;
    int gy = (grid_size.y + 3) / 4;
    int gz = (grid_size.z + 3) / 4;
    int pg = (particle_count + 63) / 64;
    int longest = (bounds_max - bounds_min).max_axis_index();
    float dx = (bounds_max[longest] - bounds_min[longest]) / float(grid_size[longest]);

    int64_t list = rd->compute_list_begin();
    auto split_stage = [&]() {
        if (!sync_prof) return;
        rd->compute_list_end();
        rd->submit();
        rd->sync();
        list = rd->compute_list_begin();
    };
    auto extrapolate = [&](int mode, int iterations) {
        PackedByteArray pc;
        pc.resize(16);
        pc.encode_s32(0, grid_size.x); pc.encode_s32(4, grid_size.y);
        pc.encode_s32(8, grid_size.z); pc.encode_s32(12, mode);
        rd->compute_list_bind_compute_pipeline(list, p_extrapolate.pipeline);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        for (int i = 0; i < iterations; ++i) {
            rd->compute_list_bind_uniform_set(list, p_extrapolate.sets[vel_idx], 0);
            rd->compute_list_dispatch(list, gx, gy, gz);
            rd->compute_list_add_barrier(list);
            vel_idx = 1 - vel_idx;
        }
    };

    // 1. P2G (Fill)
    {
        PackedByteArray pc;
        pc.resize(48);
        pc.encode_float(0, bounds_min.x); pc.encode_float(4, bounds_min.y); pc.encode_float(8, bounds_min.z); pc.encode_float(12, float(particle_count));
        pc.encode_float(16, bounds_max.x); pc.encode_float(20, bounds_max.y); pc.encode_float(24, bounds_max.z); pc.encode_float(28, dt);
        int p2g_mode = neighbor_transfer ? (1 | (std::max(particles_per_cell, 1) << 8)) : 0;
        pc.encode_s32(32, grid_size.x); pc.encode_s32(36, grid_size.y); pc.encode_s32(40, grid_size.z); pc.encode_s32(44, p2g_mode);
        rd->compute_list_bind_compute_pipeline(list, p_p2g.pipeline);
        rd->compute_list_bind_uniform_set(list, p_p2g.sets[0], 0);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        rd->compute_list_dispatch(list, pg, 1, 1);
        rd->compute_list_add_barrier(list);
    }
    split_stage();
    auto t1 = do_prof ? now_tp() : std::chrono::steady_clock::time_point();

    // 2. Normalize + Gravity + Boundary + Pre-Extrapolate + Divergence (Velocity transfer)
    {
        PackedByteArray pc;
        pc.resize(32);
        pc.encode_float(0, gravity.x); pc.encode_float(4, gravity.y); pc.encode_float(8, gravity.z); pc.encode_float(12, dt);
        pc.encode_s32(16, grid_size.x); pc.encode_s32(20, grid_size.y); pc.encode_s32(24, grid_size.z);
        pc.encode_s32(28, neighbor_transfer ? (boundary_width * 64 + open_faces) : 0);
        rd->compute_list_bind_compute_pipeline(list, p_normalize.pipeline);
        rd->compute_list_bind_uniform_set(list, p_normalize.sets[0], 0);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        rd->compute_list_dispatch(list, gx, gy, gz);
        rd->compute_list_add_barrier(list);
        vel_idx = 0;
    }
    if (neighbor_transfer) extrapolate(1, 1);
    {
        PackedByteArray pc;
        pc.resize(32);
        pc.encode_float(0, dt); pc.encode_float(4, dx); pc.encode_float(8, 0.0f); pc.encode_float(12, 0.0f);
        pc.encode_s32(16, grid_size.x); pc.encode_s32(20, grid_size.y); pc.encode_s32(24, grid_size.z); pc.encode_s32(28, neighbor_transfer ? 1 : 0);
        rd->compute_list_bind_compute_pipeline(list, p_divergence.pipeline);
        rd->compute_list_bind_uniform_set(list, p_divergence.sets[vel_idx], 0);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        rd->compute_list_dispatch(list, gx, gy, gz);
        rd->compute_list_add_barrier(list);
        press_idx = 0;
    }
    split_stage();
    auto t2 = do_prof ? now_tp() : std::chrono::steady_clock::time_point();

    // 3. Free-surface Pressure Projection + Velocity Project
    if (neighbor_transfer) {
        PackedByteArray pc;
        pc.resize(32);
        pc.fill(0);
        pc.encode_float(0, dt); pc.encode_float(4, dx); pc.encode_float(8, std::min(1.99999f, 1.0f + relaxation));
        pc.encode_s32(16, grid_size.x); pc.encode_s32(20, grid_size.y); pc.encode_s32(24, grid_size.z);
        rd->compute_list_bind_compute_pipeline(list, p_wall_rhs.pipeline);
        rd->compute_list_bind_uniform_set(list, p_wall_rhs.sets[vel_idx], 0);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        rd->compute_list_dispatch(list, gx, gy, gz);
        rd->compute_list_add_barrier(list);
        rd->compute_list_bind_compute_pipeline(list, p_checkerboard.pipeline);
        rd->compute_list_bind_uniform_set(list, p_checkerboard.sets[0], 0);
        for (int i = 0; i < pressure_iterations; ++i) {
            pc.encode_float(12, float((i + grid_size.z - 1) & 1));
            rd->compute_list_set_push_constant(list, pc, pc.size());
            rd->compute_list_dispatch(list, (grid_size.x + 15) / 16, gy, (grid_size.z + 1) / 2);
            rd->compute_list_add_barrier(list);
        }
        press_idx = 0;
    } else {
        PackedByteArray pc;
        pc.resize(32);
        pc.encode_float(0, dt); pc.encode_float(4, dx); pc.encode_float(8, relaxation); pc.encode_float(12, 0.0f);
        pc.encode_s32(16, grid_size.x); pc.encode_s32(20, grid_size.y); pc.encode_s32(24, grid_size.z); pc.encode_s32(28, 0);
        rd->compute_list_bind_compute_pipeline(list, p_pressure.pipeline);
        for (int it = 0; it < pressure_iterations; ++it) {
            pc.encode_float(12, float(it));
            rd->compute_list_bind_uniform_set(list, p_pressure.sets[vel_idx * 2 + press_idx], 0);
            rd->compute_list_set_push_constant(list, pc, pc.size());
            rd->compute_list_dispatch(list, gx, gy, gz);
            rd->compute_list_add_barrier(list);
            press_idx = 1 - press_idx;
        }
    }
    {
        PackedByteArray pc;
        pc.resize(32);
        pc.encode_float(0, dt); pc.encode_float(4, dx); pc.encode_float(8, 0.0f); pc.encode_float(12, 0.0f);
        pc.encode_s32(16, grid_size.x); pc.encode_s32(20, grid_size.y); pc.encode_s32(24, grid_size.z); pc.encode_s32(28, neighbor_transfer ? 1 : 0);
        rd->compute_list_bind_compute_pipeline(list, p_project.pipeline);
        rd->compute_list_bind_uniform_set(list, p_project.sets[vel_idx * 2 + press_idx], 0);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        rd->compute_list_dispatch(list, gx, gy, gz);
        rd->compute_list_add_barrier(list);
        vel_idx = 1 - vel_idx;
    }
    split_stage();
    auto t3 = do_prof ? now_tp() : std::chrono::steady_clock::time_point();

    // 4. Post-Extrapolate + G2P (Velocity transfer back to particles & advection)
    if (neighbor_transfer) extrapolate(2, 1);
    else if (extrapolate_iterations > 0) extrapolate(0, extrapolate_iterations);
    {
        PackedByteArray pc;
        pc.resize(64);
        pc.encode_float(0, bounds_min.x); pc.encode_float(4, bounds_min.y); pc.encode_float(8, bounds_min.z); pc.encode_float(12, float(particle_count));
        pc.encode_float(16, bounds_max.x); pc.encode_float(20, bounds_max.y); pc.encode_float(24, bounds_max.z); pc.encode_float(28, dt);
        Vector3 acceleration = neighbor_transfer ? gravity * dt : Vector3();
        pc.encode_float(32, flip_ratio); pc.encode_float(36, acceleration.x); pc.encode_float(40, acceleration.y); pc.encode_float(44, acceleration.z);
        int gmode = (neighbor_transfer ? 1 : 0) | ((open_faces & 63) << 1) | ((boundary_width & 31) << 7);
        if (indexed_tank) gmode |= 1 << 12;
        pc.encode_s32(48, grid_size.x); pc.encode_s32(52, grid_size.y); pc.encode_s32(56, grid_size.z); pc.encode_s32(60, gmode);
        rd->compute_list_bind_compute_pipeline(list, p_g2p.pipeline);
        rd->compute_list_bind_uniform_set(list, p_g2p.sets[vel_idx], 0);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        rd->compute_list_dispatch(list, pg, 1, 1);
        rd->compute_list_add_barrier(list);
    }
    if (rfx_free_surface_transport && p_primary_ww_pack.pipeline.is_valid()) {
        PackedByteArray ppc;
        ppc.resize(16);
        ppc.encode_s32(0, kPrimaryWWMaxCount);
        ppc.encode_s32(4, kPrimaryWWTexWidth);
        ppc.encode_s32(8, 0);
        ppc.encode_s32(12, 0);
        rd->compute_list_bind_compute_pipeline(list, p_primary_ww_pack.pipeline);
        rd->compute_list_bind_uniform_set(list, p_primary_ww_pack.sets[0], 0);
        rd->compute_list_set_push_constant(list, ppc, ppc.size());
        rd->compute_list_dispatch(list, (kPrimaryWWMaxCount + 63) / 64, 1, 1);
        rd->compute_list_add_barrier(list);
    }
    split_stage();
    auto t4 = do_prof ? now_tp() : std::chrono::steady_clock::time_point();

    // 5. Surface SDF Rasterization & Separable Smoothing
    draw_sdf(rd, list);
    // 6. GPU-resident Secondary Whitewater (Spray / Surface Foam / Bubbles)
    if (sec_cfg.enabled) {
        step_secondary_gpu(rd, list, dt);
    }
    rd->compute_list_end();
    if (local) {
        rd->submit();
        rd->sync();
    }
    if (do_prof) {
        auto t5 = now_tp();
        std::lock_guard<std::mutex> lock(timings_mutex);
        last_stage_timings["fill_p2g_us"] = dt_us(t0, t1);
        last_stage_timings["vel_grid_us"] = dt_us(t1, t2);
        last_stage_timings["pressure_us"] = dt_us(t2, t3);
        last_stage_timings["g2p_advect_us"] = dt_us(t3, t4);
        last_stage_timings["sdf_us"] = dt_us(t4, t5);
        last_stage_timings["total_step_us"] = dt_us(t_step_start, t5);
        last_stage_timings["gpu_synced"] = sync_prof;
        last_stage_timings["step_index"] = int64_t(++prof_step_counter);
    }
    return "";
}

void Execution::emit_particles(RenderingDevice *rd, const PackedFloat32Array &particles) {
    if (!rd || !particle_buf.is_valid() || max_particles <= 0 || particles.size() < 6 || (particles.size() % 6) != 0)
        return;
    int raw_n = int(particles.size() / 6);
    int wrap_min = std::clamp(tank_particle_count, 0, std::max(max_particles - 1, 0));
    int ring_len = std::max(max_particles - wrap_min, 1);
    int n = raw_n;
    int src_offset = 0;
    if (n > ring_len) {
        src_offset = n - ring_len;
        n = ring_len;
    }
    PackedFloat32Array packed;
    packed.resize(int64_t(n) * 8);
    float *dst = packed.ptrw();
    const float *src = particles.ptr();
    for (int i = 0; i < n; ++i) {
        const float *s = src + int64_t(src_offset + i) * 6;
        float *d = dst + int64_t(i) * 8;
        d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 1.0f;
        d[4] = s[3]; d[5] = s[4]; d[6] = s[5]; d[7] = 0.0f;
    }
    PackedByteArray bytes = packed.to_byte_array();
    int cur = std::max(write_cursor, wrap_min);
    const int first = std::min(n, max_particles - cur);
    if (first > 0)
        rd->buffer_update(particle_buf, uint32_t(int64_t(cur) * 32), uint32_t(int64_t(first) * 32), bytes.slice(0, int64_t(first) * 32));
    const int second = n - first;
    if (second > 0)
        rd->buffer_update(particle_buf, uint32_t(int64_t(wrap_min) * 32), uint32_t(int64_t(second) * 32), bytes.slice(int64_t(first) * 32, int64_t(n) * 32));
    write_cursor = wrap_min + ((cur - wrap_min + n) % ring_len);
    particle_count = std::min(max_particles, particle_count + n);
    total_emitted_births += raw_n;
}

PackedFloat32Array Execution::read_particles(RenderingDevice *rd) const {
    PackedFloat32Array out;
    if (!particle_buf.is_valid() || particle_count <= 0)
        return out;
    PackedFloat32Array raw = rd->buffer_get_data(particle_buf).to_float32_array();
    if (raw.size() < int64_t(particle_count) * 8)
        return out;
    out.resize(int64_t(particle_count) * 6);
    float *dst = out.ptrw();
    const float *src = raw.ptr();
    int64_t active = 0;
    for (int i = 0; i < particle_count; ++i) {
        const float *s = src + int64_t(i) * 8;
        if (s[3] <= 0.0f) continue;
        float *d = dst + active * 6;
        d[0] = s[0]; d[1] = s[1]; d[2] = s[2];
        d[3] = s[4]; d[4] = s[5]; d[5] = s[6];
        ++active;
    }
    if (active < particle_count)
        out.resize(active * 6);
    return out;
}

PackedFloat32Array Execution::read_primary_whitewater(RenderingDevice *rd) const {
    PackedFloat32Array out;
    if (!rd || !rfx_free_surface_transport || !primary_ww_buf.is_valid() || !primary_ww_counter_buf.is_valid())
        return out;
    PackedByteArray cb = rd->buffer_get_data(primary_ww_counter_buf, 0, 4);
    if (cb.size() < 4) return out;
    uint32_t raw_cnt = uint32_t(cb.decode_u32(0));
    uint32_t cnt = std::min<uint32_t>(raw_cnt, uint32_t(kPrimaryWWMaxCount));
    if (cnt == 0) return out;
    PackedFloat32Array raw = rd->buffer_get_data(primary_ww_buf, 0, cnt * 32u).to_float32_array();
    if (raw.size() < int64_t(cnt) * 8) return out;
    return raw;
}

String Execution::initialize_secondary(RenderingDevice *rd, const Dictionary &cfg) {
    release_secondary(rd);
    sec_cfg = SecondaryConfig();
    sec_cfg.enabled = bool(cfg.get("enabled", false));
    if (!sec_cfg.enabled || !rd || !sdf_images[0].is_valid()) {
        sec_cfg.enabled = false;
        return "";
    }
    sec_cfg.max_particles = std::clamp<int>(int(cfg.get("max_secondary_particles", 16384)), 256, 65536);
    sec_cfg.max_per_frame = std::clamp<int>(int(cfg.get("max_per_frame", std::max(256, sec_cfg.max_particles / 16))), 16, 4096);
    sec_cfg.emit_from_vorticity = bool(cfg.get("emit_from_vorticity", true));
    sec_cfg.min_vorticity = std::max(0.1f, float(double(cfg.get("min_vorticity", 5.0))));
    sec_cfg.max_vorticity = std::max(sec_cfg.min_vorticity + 0.5f, float(double(cfg.get("max_vorticity", 20.0))));
    sec_cfg.vorticity_mult = std::max(0.0f, float(double(cfg.get("vorticity_emission_mult", 1.0))));
    sec_cfg.emit_from_velocity = bool(cfg.get("emit_from_velocity", false));
    sec_cfg.min_velocity = std::max(0.0f, float(double(cfg.get("min_velocity", 1.5))));
    sec_cfg.max_velocity = std::max(sec_cfg.min_velocity + 0.25f, float(double(cfg.get("max_velocity", 6.0))));
    sec_cfg.velocity_mult = std::max(0.0f, float(double(cfg.get("velocity_emission_mult", 0.0))));
    sec_cfg.emission_mult = std::max(0.0f, float(double(cfg.get("emission_mult", 1.0))));
    sec_cfg.sdf_min_cm = float(double(cfg.get("sdf_min_cm", -15.0)));
    sec_cfg.sdf_max_cm = float(double(cfg.get("sdf_max_cm", 8.0)));
    sec_cfg.fluid_vel_fraction = std::clamp(float(double(cfg.get("fluid_velocity_fraction", 1.0))), 0.0f, 2.0f);
    sec_cfg.spawn_vel_mult = std::clamp(float(double(cfg.get("velocity_mult", 1.0))), 0.0f, 4.0f);
    sec_cfg.random_pos_m = std::max(0.0f, float(double(cfg.get("random_position_m", 0.02))));
    sec_cfg.random_vel_m = std::max(0.0f, float(double(cfg.get("random_velocity_m", 0.25))));
    sec_cfg.max_speed_m = std::max(0.5f, float(double(cfg.get("max_speed_m", 10.0))));
    sec_cfg.foam_thickness_cells = std::clamp(float(double(cfg.get("foam_thickness", 1.0))), 0.25f, 4.0f);
    sec_cfg.spray_aging_rate = std::max(0.05f, float(double(cfg.get("spray_aging_rate", 1.0))));
    sec_cfg.foam_aging_rate = std::max(0.05f, float(double(cfg.get("foam_aging_rate", 0.65))));
    sec_cfg.bubble_aging_rate = std::max(0.05f, float(double(cfg.get("bubble_aging_rate", 0.85))));
    sec_cfg.bubble_buoyancy = cfg.get("bubble_buoyancy", Vector3(0.0f, 3.2f, 0.0f));
    sec_cfg.life_min = std::max(0.15f, float(double(cfg.get("life_min", 0.8))));
    sec_cfg.life_max = std::max(sec_cfg.life_min, float(double(cfg.get("life_max", 1.8))));
    sec_cfg.one_way_state_change = bool(cfg.get("one_way_state_change", false));
    sec_step_counter = 0;

    const uint32_t sec_bytes = uint32_t(sec_cfg.max_particles * 48);
    PackedByteArray sec_init;
    sec_init.resize(sec_bytes);
    sec_init.fill(0);
    sec_buf = rd->storage_buffer_create(sec_bytes, sec_init);

    PackedByteArray cnt_init;
    cnt_init.resize(16);
    cnt_init.fill(0);
    sec_counter_buf = rd->storage_buffer_create(16, cnt_init);

    const int rows = (sec_cfg.max_particles + kSecondaryTexWidth - 1) / kSecondaryTexWidth;
    sec_pack_size = Vector2i(kSecondaryTexWidth, std::max(1, rows) * 2);
    Ref<RDTextureFormat> tf;
    tf.instantiate();
    tf->set_texture_type(RenderingDevice::TEXTURE_TYPE_2D);
    tf->set_format(RenderingDevice::DATA_FORMAT_R32G32B32A32_SFLOAT);
    tf->set_width(sec_pack_size.x);
    tf->set_height(sec_pack_size.y);
    tf->set_usage_bits(RenderingDevice::TEXTURE_USAGE_STORAGE_BIT | RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
                       RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT | RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT);
    Ref<RDTextureView> view;
    view.instantiate();
    sec_pack_img = rd->texture_create(tf, view);
    if (!sec_buf.is_valid() || !sec_counter_buf.is_valid() || !sec_pack_img.is_valid()) {
        release_secondary(rd);
        return "Could not allocate FLIP secondary whitewater GPU resources.";
    }
    rd->texture_clear(sec_pack_img, Color(0, 0, 0, 0), 0, 1, 0, 1);
    if (rd == RenderingServer::get_singleton()->get_rendering_device()) {
        sec_pack_tex.instantiate();
        sec_pack_tex->set_texture_rd_rid(sec_pack_img);
    }

    String err;
    if (!(err = build_pass(rd, p_sec_emit, kSecondaryEmitGLSL)).is_empty()) {
        release_secondary(rd);
        return err;
    }
    if (!(err = build_pass(rd, p_sec_update, kSecondaryUpdateGLSL)).is_empty()) {
        release_secondary(rd);
        return err;
    }
    for (int v = 0; v < 2; ++v) {
        TypedArray<RDUniform> ue;
        ue.append(ssbo_uniform(0, vel_buf[v]));
        ue.append(img_uniform(1, sdf_images[0]));
        ue.append(ssbo_uniform(2, sec_buf));
        ue.append(ssbo_uniform(3, sec_counter_buf));
        p_sec_emit.sets[v] = rd->uniform_set_create(ue, p_sec_emit.shader, 0);

        TypedArray<RDUniform> uu;
        uu.append(ssbo_uniform(0, sec_buf));
        uu.append(ssbo_uniform(1, vel_buf[v]));
        uu.append(img_uniform(2, sdf_images[0]));
        uu.append(img_uniform(3, sec_pack_img));
        p_sec_update.sets[v] = rd->uniform_set_create(uu, p_sec_update.shader, 0);
        if (!p_sec_emit.sets[v].is_valid() || !p_sec_update.sets[v].is_valid()) {
            release_secondary(rd);
            return "Could not bind FLIP secondary whitewater uniform sets.";
        }
    }
    allocated_vram_bytes += int64_t(sec_bytes) + 16 + int64_t(sec_pack_size.x) * int64_t(sec_pack_size.y) * 16;
    return "";
}

void Execution::step_secondary_gpu(RenderingDevice *rd, int64_t list, float dt) {
    if (!sec_cfg.enabled || !rd || !p_sec_emit.pipeline.is_valid() || !p_sec_update.pipeline.is_valid())
        return;
    ++sec_step_counter;
    // UE In_FoamThickness = 1.0 cm (0.01 m) in 007_ParticleGPUComputeScript.gpu.hlsl
    float foam_band_m = std::max(0.010f, sec_cfg.foam_thickness_cells * 0.012f);

    bool has_sphere_col = (active_collider_mask & 1) != 0;
    bool has_foot_col = (active_collider_mask & (4 | 8)) != 0;
    bool sphere_late = has_sphere_col && rfx_free_surface_transport && (rfx_bow_centre_ue.x < 35.0f);
    bool sphere_ret = sphere_late && (rfx_bow_motion_ue.x > 10.0f);
    int col_flags = (has_sphere_col ? 4 : 0) | (has_foot_col ? 8 : 0) | (sphere_late ? 16 : 0) | (sphere_ret ? 32 : 0);

    // 1. Emit new secondary particles from local 3D FLIP vorticity / velocity near the free surface
    {
        PackedByteArray pc;
        pc.resize(128);
        pc.fill(0);
        int flags = (sec_cfg.emit_from_vorticity ? 1 : 0) | (sec_cfg.emit_from_velocity ? 2 : 0) | col_flags;
        pc.encode_float(0, bounds_min.x); pc.encode_float(4, bounds_min.y); pc.encode_float(8, bounds_min.z); pc.encode_float(12, dt);
        pc.encode_float(16, bounds_max.x); pc.encode_float(20, bounds_max.y); pc.encode_float(24, bounds_max.z); pc.encode_float(28, sec_cfg.emission_mult);
        pc.encode_s32(32, grid_size.x); pc.encode_s32(36, grid_size.y); pc.encode_s32(40, grid_size.z); pc.encode_s32(44, flags);
        pc.encode_s32(48, sec_cfg.max_particles); pc.encode_s32(52, sec_cfg.max_per_frame); pc.encode_s32(56, int32_t(rng_seed)); pc.encode_s32(60, int32_t(sec_step_counter));
        pc.encode_float(64, sec_cfg.min_vorticity); pc.encode_float(68, sec_cfg.max_vorticity); pc.encode_float(72, sec_cfg.vorticity_mult); pc.encode_float(76, sec_cfg.velocity_mult);
        pc.encode_float(80, sec_cfg.min_velocity); pc.encode_float(84, sec_cfg.max_velocity); pc.encode_float(88, sec_cfg.sdf_min_cm); pc.encode_float(92, sec_cfg.sdf_max_cm);
        pc.encode_float(96, sec_cfg.fluid_vel_fraction); pc.encode_float(100, sec_cfg.spawn_vel_mult); pc.encode_float(104, sec_cfg.random_pos_m); pc.encode_float(108, sec_cfg.random_vel_m);
        pc.encode_float(112, sec_cfg.life_min); pc.encode_float(116, sec_cfg.life_max); pc.encode_float(120, sec_cfg.max_speed_m); pc.encode_float(124, foam_band_m);
        rd->compute_list_bind_compute_pipeline(list, p_sec_emit.pipeline);
        rd->compute_list_bind_uniform_set(list, p_sec_emit.sets[vel_idx], 0);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        rd->compute_list_dispatch(list, (grid_size.x + 3) / 4, (grid_size.y + 3) / 4, (grid_size.z + 3) / 4);
        rd->compute_list_add_barrier(list);
    }

    // 2. Classify & integrate Spray (ballistic), Foam (3D local SDF surface advection), and Bubbles (buoyant rise)
    {
        PackedByteArray pc;
        pc.resize(112);
        pc.fill(0);
        pc.encode_float(0, bounds_min.x); pc.encode_float(4, bounds_min.y); pc.encode_float(8, bounds_min.z); pc.encode_float(12, dt);
        pc.encode_float(16, bounds_max.x); pc.encode_float(20, bounds_max.y); pc.encode_float(24, bounds_max.z); pc.encode_float(28, foam_band_m);
        pc.encode_float(32, gravity.x); pc.encode_float(36, gravity.y); pc.encode_float(40, gravity.z); pc.encode_float(44, sec_cfg.one_way_state_change ? 1.0f : 0.0f);
        pc.encode_float(48, sec_cfg.bubble_buoyancy.x); pc.encode_float(52, sec_cfg.bubble_buoyancy.y); pc.encode_float(56, sec_cfg.bubble_buoyancy.z); pc.encode_float(60, sec_cfg.max_speed_m);
        pc.encode_float(64, sec_cfg.spray_aging_rate); pc.encode_float(68, sec_cfg.foam_aging_rate); pc.encode_float(72, sec_cfg.bubble_aging_rate); pc.encode_float(76, 0.0f);
        pc.encode_s32(80, grid_size.x); pc.encode_s32(84, grid_size.y); pc.encode_s32(88, grid_size.z); pc.encode_s32(92, sec_cfg.max_particles);
        pc.encode_s32(96, kSecondaryTexWidth); pc.encode_s32(100, col_flags); pc.encode_s32(104, 0); pc.encode_s32(108, 0);
        rd->compute_list_bind_compute_pipeline(list, p_sec_update.pipeline);
        rd->compute_list_bind_uniform_set(list, p_sec_update.sets[vel_idx], 0);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        rd->compute_list_dispatch(list, (sec_cfg.max_particles + 63) / 64, 1, 1);
        rd->compute_list_add_barrier(list);
    }
}

void Execution::release_secondary(RenderingDevice *rd) {
    if (rd) {
        free_pass(rd, p_sec_emit);
        free_pass(rd, p_sec_update);
        if (sec_pack_tex.is_valid())
            sec_pack_tex->set_texture_rd_rid(RID());
        if (sec_pack_img.is_valid()) {
            rd->free_rid(sec_pack_img);
            sec_pack_img = RID();
        }
        if (sec_buf.is_valid()) {
            rd->free_rid(sec_buf);
            sec_buf = RID();
        }
        if (sec_counter_buf.is_valid()) {
            rd->free_rid(sec_counter_buf);
            sec_counter_buf = RID();
        }
    }
    sec_pack_tex.unref();
    sec_pack_size = Vector2i(0, 0);
    sec_cfg.enabled = false;
    sec_step_counter = 0;
}

void Execution::clear(RenderingDevice *rd) {
    if (!rd)
        return;
    free_pass(rd, p_seed_tank);
    free_pass(rd, p_emit_nozzle);
    free_pass(rd, p_p2g);
    free_pass(rd, p_normalize);
    free_pass(rd, p_extrapolate);
    free_pass(rd, p_divergence);
    free_pass(rd, p_pressure);
    free_pass(rd, p_wall_rhs);
    free_pass(rd, p_checkerboard);
    free_pass(rd, p_project);
    free_pass(rd, p_g2p);
    free_pass(rd, p_primary_ww_pack);
    release_secondary(rd);
    release_sdf(rd);
    if (primary_ww_tex.is_valid())
        primary_ww_tex->set_texture_rd_rid(RID());
    primary_ww_tex.unref();
    if (primary_ww_img.is_valid()) {
        rd->free_rid(primary_ww_img);
        primary_ww_img = RID();
    }
    primary_ww_size = Vector2i(0, 0);
    if (surface_tex.is_valid())
        surface_tex->set_texture_rd_rid(RID());
    if (surface_img.is_valid()) {
        rd->free_rid(surface_img);
        surface_img = RID();
    }
    for (RID *r : {&particle_buf, &p2g_accum_buf, &nq_count_buf, &vel_buf[0], &vel_buf[1], &vel_old_buf, &press_buf[0], &press_buf[1], &press_ping_buf, &tile_mask_buf, &collider_buf, &mesh_sdf_buf, &rfx_flight_buf, &rfx_params_buf, &primary_ww_buf, &primary_ww_counter_buf}) {
        if (r->is_valid()) {
            rd->free_rid(*r);
            *r = RID();
        }
    }
    particle_count = 0;
    tank_particle_count = 0;
    max_particles = 0;
    write_cursor = 0;
    total_emitted_births = 0;
    allocated_vram_bytes = 0;
    vel_idx = press_idx = 0;
}

} // namespace godot::nbflip

namespace godot {
namespace {
void render_call_flip(const Callable &call, bool wait) {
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
} // namespace

void NBNativeFLIPFluid::_bind_methods() {
    ClassDB::bind_method(D_METHOD("initialize", "config", "initial_particles", "local_device"),
                         &NBNativeFLIPFluid::initialize, DEFVAL(false));
    ClassDB::bind_method(D_METHOD("emit_particles", "particles"), &NBNativeFLIPFluid::emit_particles);
    ClassDB::bind_method(D_METHOD("emit_nozzle", "count", "params"), &NBNativeFLIPFluid::emit_nozzle);
    ClassDB::bind_method(D_METHOD("get_particle_count"), &NBNativeFLIPFluid::get_particle_count);
    ClassDB::bind_method(D_METHOD("get_total_emitted_births"), &NBNativeFLIPFluid::get_total_emitted_births);
    ClassDB::bind_method(D_METHOD("get_allocated_vram_bytes"), &NBNativeFLIPFluid::get_allocated_vram_bytes);
    ClassDB::bind_method(D_METHOD("get_grid_size"), &NBNativeFLIPFluid::get_grid_size);
    ClassDB::bind_method(D_METHOD("get_sdf_size"), &NBNativeFLIPFluid::get_sdf_size);
    ClassDB::bind_method(D_METHOD("set_gravity", "gravity"), &NBNativeFLIPFluid::set_gravity);
    ClassDB::bind_method(D_METHOD("set_colliders", "colliders"), &NBNativeFLIPFluid::set_colliders);
    ClassDB::bind_method(D_METHOD("set_rfx_transport", "bow_centre_ue", "bow_motion_ue", "release_flow_ue", "domain_origin_ue"), &NBNativeFLIPFluid::set_rfx_transport);
    ClassDB::bind_method(D_METHOD("set_mesh_colliders", "mesh_entries"), &NBNativeFLIPFluid::set_mesh_colliders);
    ClassDB::bind_method(D_METHOD("set_profiling_enabled", "enabled"), &NBNativeFLIPFluid::set_profiling_enabled);
    ClassDB::bind_method(D_METHOD("get_stage_timings"), &NBNativeFLIPFluid::get_stage_timings);
    ClassDB::bind_method(D_METHOD("step", "dt"), &NBNativeFLIPFluid::step);
    ClassDB::bind_method(D_METHOD("rebuild_sdf_only"), &NBNativeFLIPFluid::rebuild_sdf_only);
    ClassDB::bind_method(D_METHOD("read_sdf_field"), &NBNativeFLIPFluid::read_sdf_field);
    ClassDB::bind_method(D_METHOD("set_sdf_field", "values", "expected_size"), &NBNativeFLIPFluid::set_sdf_field);
    ClassDB::bind_method(D_METHOD("read_particles"), &NBNativeFLIPFluid::read_particles);
    ClassDB::bind_method(D_METHOD("extract_surface_mesh", "iso_level"), &NBNativeFLIPFluid::extract_surface_mesh, DEFVAL(0.25f));
    ClassDB::bind_method(D_METHOD("get_surface_texture"), &NBNativeFLIPFluid::get_surface_texture);
    ClassDB::bind_method(D_METHOD("get_surface_sdf_texture"), &NBNativeFLIPFluid::get_surface_sdf_texture);
    ClassDB::bind_method(D_METHOD("get_surface_sdf_coarse_texture"), &NBNativeFLIPFluid::get_surface_sdf_coarse_texture);
    ClassDB::bind_method(D_METHOD("get_secondary_texture"), &NBNativeFLIPFluid::get_secondary_texture);
    ClassDB::bind_method(D_METHOD("get_secondary_max_count"), &NBNativeFLIPFluid::get_secondary_max_count);
    ClassDB::bind_method(D_METHOD("get_secondary_tex_width"), &NBNativeFLIPFluid::get_secondary_tex_width);
    ClassDB::bind_method(D_METHOD("get_primary_whitewater_texture"), &NBNativeFLIPFluid::get_primary_whitewater_texture);
    ClassDB::bind_method(D_METHOD("get_primary_whitewater_max_count"), &NBNativeFLIPFluid::get_primary_whitewater_max_count);
    ClassDB::bind_method(D_METHOD("get_primary_whitewater_tex_width"), &NBNativeFLIPFluid::get_primary_whitewater_tex_width);
    ClassDB::bind_method(D_METHOD("read_primary_whitewater"), &NBNativeFLIPFluid::read_primary_whitewater);
    ClassDB::bind_static_method("NBNativeFLIPFluid", D_METHOD("get_default_surface_shader_code"),
                                &NBNativeFLIPFluid::get_default_surface_shader_code);
    ClassDB::bind_method(D_METHOD("dispose"), &NBNativeFLIPFluid::dispose);
}

NBNativeFLIPFluid::~NBNativeFLIPFluid() {
    dispose();
}

void NBNativeFLIPFluid::prepare(Ref<NBNativeFLIPFluid> job, Dictionary config, PackedFloat32Array particles, Dictionary receipt) {
    auto *rd = RenderingServer::get_singleton()->get_rendering_device();
    receipt["error"] = rd ? job->execution.initialize(rd, config, particles) : String("FLIP requires a RenderingDevice.");
    receipt["particles"] = job->execution.get_particle_count();
}

String NBNativeFLIPFluid::initialize(const Dictionary &config, const PackedFloat32Array &initial_particles, bool local_device) {
    dispose();
    use_render_thread = !local_device;
    int init_cnt = int(initial_particles.size() / 6);
    host_emitted_births = 0;
    host_max_particles = std::clamp<int>(int(config.get("max_particles", std::max(init_cnt, 65536))),
                                         std::max(init_cnt, 1), nbflip::Execution::kMaxParticlesLimit);
    host_grid_size = Vector3i(std::clamp<int>(int(config.get("nx", 32)), 4, 256),
                              std::clamp<int>(int(config.get("ny", 32)), 4, 256),
                              std::clamp<int>(int(config.get("nz", 32)), 4, 256));
    if (local_device) {
        local_rd = RenderingServer::get_singleton()->create_local_rendering_device();
        if (!local_rd)
            return "Could not create local RenderingDevice for FLIP.";
        String err = execution.initialize(local_rd, config, initial_particles);
        host_particle_count = execution.get_particle_count();
        host_tank_count = host_particle_count;
        host_max_particles = std::max(host_max_particles, host_particle_count);
        if (!err.is_empty()) dispose();
        return err;
    }
    Dictionary receipt;
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::prepare)
                         .bind(Ref<NBNativeFLIPFluid>(this), config, initial_particles, receipt),
                     true);
    String err = receipt.get("error", "Render thread did not initialize FLIP.");
    host_particle_count = int(receipt.get("particles", init_cnt));
    host_tank_count = host_particle_count;
    host_max_particles = std::max(host_max_particles, host_particle_count);
    if (!err.is_empty()) dispose();
    return err;
}

void NBNativeFLIPFluid::append_particles(Ref<NBNativeFLIPFluid> job, PackedFloat32Array particles) {
    if (RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device())
        job->execution.emit_particles(rd, particles);
}

void NBNativeFLIPFluid::emit_particles(const PackedFloat32Array &particles) {
    if (particles.size() < 6 || (particles.size() % 6) != 0)
        return;
    int n = int(particles.size() / 6);
    host_emitted_births += n;
    host_particle_count = std::min(std::max(host_max_particles, 1), host_particle_count + n);
    if (!use_render_thread && local_rd) {
        execution.emit_particles(local_rd, particles);
        return;
    }
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::append_particles)
                         .bind(Ref<NBNativeFLIPFluid>(this), particles),
                     false);
}

void NBNativeFLIPFluid::append_nozzle(Ref<NBNativeFLIPFluid> job, int count, Dictionary params) {
    if (RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device())
        job->execution.emit_nozzle(rd, count, params);
}

void NBNativeFLIPFluid::emit_nozzle(int count, const Dictionary &params) {
    if (count <= 0)
        return;
    host_emitted_births += count;
    host_particle_count = std::min(std::max(host_max_particles, 1), host_particle_count + count);
    if (!use_render_thread && local_rd) {
        execution.emit_nozzle(local_rd, count, params);
        return;
    }
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::append_nozzle)
                         .bind(Ref<NBNativeFLIPFluid>(this), count, params.duplicate(true)),
                     false);
}

void NBNativeFLIPFluid::update_gravity(Ref<NBNativeFLIPFluid> job, Vector3 g) {
    job->execution.set_gravity(g);
}

void NBNativeFLIPFluid::set_gravity(const Vector3 &g) {
    if (!use_render_thread && local_rd) {
        execution.set_gravity(g);
        return;
    }
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::update_gravity)
                         .bind(Ref<NBNativeFLIPFluid>(this), g),
                     false);
}

void NBNativeFLIPFluid::update_colliders(Ref<NBNativeFLIPFluid> job, Array colliders) {
    job->execution.set_colliders(colliders);
}

void NBNativeFLIPFluid::set_colliders(const Array &colliders) {
    if (!use_render_thread && local_rd) {
        execution.set_colliders(colliders);
        return;
    }
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::update_colliders)
                         .bind(Ref<NBNativeFLIPFluid>(this), colliders.duplicate(true)),
                     false);
}

void NBNativeFLIPFluid::update_rfx_transport(Ref<NBNativeFLIPFluid> job, Vector3 bow_centre_ue, Vector3 bow_motion_ue, Vector3 release_flow_ue, Vector3 domain_origin_ue) {
    job->execution.set_rfx_transport(bow_centre_ue, bow_motion_ue, release_flow_ue, domain_origin_ue);
}

void NBNativeFLIPFluid::set_rfx_transport(const Vector3 &bow_centre_ue, const Vector3 &bow_motion_ue, const Vector3 &release_flow_ue, const Vector3 &domain_origin_ue) {
    if (!use_render_thread && local_rd) {
        execution.set_rfx_transport(bow_centre_ue, bow_motion_ue, release_flow_ue, domain_origin_ue);
        return;
    }
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::update_rfx_transport)
                         .bind(Ref<NBNativeFLIPFluid>(this), bow_centre_ue, bow_motion_ue, release_flow_ue, domain_origin_ue),
                     false);
}

void NBNativeFLIPFluid::set_profiling_enabled(bool enabled) {
    execution.set_profiling_enabled(enabled);
}

Dictionary NBNativeFLIPFluid::get_stage_timings() const {
    return execution.get_stage_timings();
}

void NBNativeFLIPFluid::advance(Ref<NBNativeFLIPFluid> job, float dt) {
    String err = job->execution.step(RenderingServer::get_singleton()->get_rendering_device(), dt, false);
    ERR_FAIL_COND_MSG(!err.is_empty(), err);
}

void NBNativeFLIPFluid::step(float dt) {
    if (!use_render_thread && local_rd) {
        execution.step(local_rd, dt, true);
        return;
    }
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::advance).bind(Ref<NBNativeFLIPFluid>(this), dt), false);
}

void NBNativeFLIPFluid::rebuild_sdf_rt(Ref<NBNativeFLIPFluid> job) {
    job->execution.rebuild_sdf_only(RenderingServer::get_singleton()->get_rendering_device(), false);
}

void NBNativeFLIPFluid::rebuild_sdf_only() {
    if (!use_render_thread && local_rd) {
        execution.rebuild_sdf_only(local_rd, true);
        return;
    }
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::rebuild_sdf_rt).bind(Ref<NBNativeFLIPFluid>(this)), true);
}

void NBNativeFLIPFluid::read_sdf_rt(Ref<NBNativeFLIPFluid> job, Dictionary receipt) {
    receipt["sdf"] = job->execution.read_sdf_field(RenderingServer::get_singleton()->get_rendering_device());
}

PackedFloat32Array NBNativeFLIPFluid::read_sdf_field() {
    if (!use_render_thread && local_rd)
        return execution.read_sdf_field(local_rd);
    Dictionary receipt;
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::read_sdf_rt).bind(Ref<NBNativeFLIPFluid>(this), receipt), true);
    return receipt.get("sdf", PackedFloat32Array());
}

void NBNativeFLIPFluid::write_sdf_rt(Ref<NBNativeFLIPFluid> job, PackedFloat32Array values, Vector3i expected_size, Dictionary receipt) {
    receipt["error"] = job->execution.set_sdf_field(RenderingServer::get_singleton()->get_rendering_device(), values, expected_size);
}

String NBNativeFLIPFluid::set_sdf_field(const PackedFloat32Array &values, Vector3i expected_size) {
    if (!use_render_thread && local_rd)
        return execution.set_sdf_field(local_rd, values, expected_size);
    Dictionary receipt;
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::write_sdf_rt)
                         .bind(Ref<NBNativeFLIPFluid>(this), values, expected_size, receipt),
                     true);
    return receipt.get("error", "Failed to write SDF field.");
}

void NBNativeFLIPFluid::read(Ref<NBNativeFLIPFluid> job, Dictionary receipt) {
    receipt["data"] = job->execution.read_particles(RenderingServer::get_singleton()->get_rendering_device());
}

PackedFloat32Array NBNativeFLIPFluid::read_particles() {
    if (!use_render_thread && local_rd)
        return execution.read_particles(local_rd);
    Dictionary receipt;
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::read).bind(Ref<NBNativeFLIPFluid>(this), receipt), true);
    return receipt.get("data", PackedFloat32Array());
}

void NBNativeFLIPFluid::read_primary_ww_rt(Ref<NBNativeFLIPFluid> job, Dictionary receipt) {
    receipt["data"] = job->execution.read_primary_whitewater(RenderingServer::get_singleton()->get_rendering_device());
}

PackedFloat32Array NBNativeFLIPFluid::read_primary_whitewater() {
    if (!use_render_thread && local_rd)
        return execution.read_primary_whitewater(local_rd);
    Dictionary receipt;
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::read_primary_ww_rt).bind(Ref<NBNativeFLIPFluid>(this), receipt), true);
    return receipt.get("data", PackedFloat32Array());
}

Ref<Texture3DRD> NBNativeFLIPFluid::get_surface_texture() const {
    return execution.get_surface_texture();
}

String NBNativeFLIPFluid::get_default_surface_shader_code() {
    return String(
        "shader_type spatial;\n"
        "render_mode cull_front, depth_draw_opaque, blend_mix;\n"
        "uniform sampler3D surface_texture : filter_linear, repeat_disable;\n"
        "uniform sampler2D screen_texture : hint_screen_texture, filter_linear_mipmap;\n"
        "uniform vec3 liquid_color : source_color = vec3(0.06, 0.42, 0.76);\n"
        "uniform vec3 absorption_coeff = vec3(0.85, 0.28, 0.14);\n"
        "uniform float refraction_strength = 0.035;\n"
        "uniform float iso_threshold = 0.22;\n"
        "uniform int max_steps = 48;\n"
        "varying vec3 v_local_pos;\n"
        "varying vec3 v_cam_local;\n"
        "void vertex() {\n"
        "    v_local_pos = VERTEX;\n"
        "    v_cam_local = (inverse(MODEL_MATRIX) * vec4(CAMERA_POSITION_WORLD, 1.0)).xyz;\n"
        "}\n"
        "void fragment() {\n"
        "    vec3 ro = v_cam_local;\n"
        "    vec3 rd = normalize(v_local_pos - ro);\n"
        "    vec3 inv_rd = 1.0 / max(abs(rd), vec3(1e-5)) * sign(rd);\n"
        "    vec3 t0 = (-0.5 - ro) * inv_rd;\n"
        "    vec3 t1 = (0.5 - ro) * inv_rd;\n"
        "    float tmin = max(max(min(t0.x, t1.x), min(t0.y, t1.y)), max(min(t0.z, t1.z), 0.0));\n"
        "    float tmax = min(min(max(t0.x, t1.x), max(t0.y, t1.y)), max(t0.z, t1.z));\n"
        "    if (tmax <= tmin) discard;\n"
        "    float dt = (tmax - tmin) / float(max(max_steps, 8));\n"
        "    bool hit = false;\n"
        "    vec3 hp = vec3(0.0);\n"
        "    float thickness = 0.0;\n"
        "    for (int i = 0; i < 96; ++i) {\n"
        "        if (i >= max_steps) break;\n"
        "        float t = tmin + (float(i) + 0.5) * dt;\n"
        "        vec3 uvw = ro + rd * t + 0.5;\n"
        "        float d = texture(surface_texture, uvw).r;\n"
        "        if (d >= iso_threshold) {\n"
        "            if (!hit) { hit = true; hp = uvw; }\n"
        "            thickness += dt * d;\n"
        "        }\n"
        "    }\n"
        "    if (!hit) discard;\n"
        "    float eps = 1.0 / 32.0;\n"
        "    vec3 grad = vec3(\n"
        "        texture(surface_texture, hp + vec3(eps,0,0)).r - texture(surface_texture, hp - vec3(eps,0,0)).r,\n"
        "        texture(surface_texture, hp + vec3(0,eps,0)).r - texture(surface_texture, hp - vec3(0,eps,0)).r,\n"
        "        texture(surface_texture, hp + vec3(0,0,eps)).r - texture(surface_texture, hp - vec3(0,0,eps)).r);\n"
        "    vec3 n = normalize(-grad + vec3(0.0, 1e-4, 0.0));\n"
        "    float fresnel = pow(1.0 - max(dot(n, -rd), 0.0), 4.0);\n"
        "    vec3 transmittance = exp(-absorption_coeff * thickness * 6.0);\n"
        "    vec2 refr_uv = clamp(SCREEN_UV + n.xy * refraction_strength, vec2(0.001), vec2(0.999));\n"
        "    vec3 bg = texture(screen_texture, refr_uv).rgb;\n"
        "    vec3 body = mix(liquid_color, bg * transmittance, 0.55);\n"
        "    ALBEDO = mix(body, vec3(0.88, 0.96, 1.0), fresnel * 0.72);\n"
        "    ROUGHNESS = 0.05;\n"
        "    SPECULAR = 0.85;\n"
        "    METALLIC = 0.02;\n"
        "    ALPHA = clamp(0.68 + (1.0 - transmittance.r) * 0.25 + fresnel * 0.22, 0.0, 1.0);\n"
        "}\n");
}

void NBNativeFLIPFluid::release_execution(uint64_t address) {
    auto *state = reinterpret_cast<nbflip::Execution *>(static_cast<uintptr_t>(address));
    state->clear(RenderingServer::get_singleton()->get_rendering_device());
}

void NBNativeFLIPFluid::dispose() {
    host_particle_count = 0;
    host_tank_count = 0;
    host_emitted_births = 0;
    if (!use_render_thread && local_rd) {
        execution.clear(local_rd);
        memdelete(local_rd);
        local_rd = nullptr;
        return;
    }
    if (use_render_thread && RenderingServer::get_singleton()) {
        use_render_thread = false;
        render_call_flip(callable_mp_static(&NBNativeFLIPFluid::release_execution)
                             .bind(uint64_t(reinterpret_cast<uintptr_t>(&execution))),
                         true);
    }
}
} // namespace godot
