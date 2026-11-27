#include "grid2d_stages.h"
#include "builtin_compute.h"
#include "gpu_backend.h"
#include <godot_cpp/classes/rd_sampler_state.hpp>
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

namespace godot::nbgrid2d {

bool declaration(const Ref<Resource> &op) {
    return String(op->get("operation_kind")) == "assignment" &&
           String(op->get("target_type")) == "DI<Grid2DCollection>";
}
bool rt_declaration(const Ref<Resource> &op) {
    return String(op->get("operation_kind")) == "assignment" &&
           String(op->get("target_type")) == "DI<RenderTarget2D>";
}

namespace {
RID create_image_2d(RenderingDevice *rd, Vector2i sz, RenderingDevice::DataFormat fmt, const Color &clear_col) {
    Ref<RDTextureFormat> tf;
    tf.instantiate();
    tf->set_texture_type(RenderingDevice::TEXTURE_TYPE_2D);
    tf->set_format(fmt);
    tf->set_width(sz.x);
    tf->set_height(sz.y);
    tf->set_depth(1);
    tf->set_usage_bits(RenderingDevice::TEXTURE_USAGE_STORAGE_BIT |
                       RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
                       RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT |
                       RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT |
                       RenderingDevice::TEXTURE_USAGE_CAN_UPDATE_BIT);
    Ref<RDTextureView> view;
    view.instantiate();
    RID tex = rd->texture_create(tf, view);
    if (tex.is_valid() && rd->texture_clear(tex, clear_col, 0, 1, 0, 1) != OK) {
        rd->free_rid(tex);
        return RID();
    }
    return tex;
}

Ref<RDUniform> img_uniform(int binding, RID rid) {
    Ref<RDUniform> u;
    u.instantiate();
    u->set_uniform_type(RenderingDevice::UNIFORM_TYPE_IMAGE);
    u->set_binding(binding);
    u->add_id(rid);
    return u;
}

Ref<RDUniform> samp_uniform(int binding, RID sampler, RID rid) {
    Ref<RDUniform> u;
    u.instantiate();
    u->set_uniform_type(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE);
    u->set_binding(binding);
    u->add_id(sampler);
    u->add_id(rid);
    return u;
}

// --- 2D Gas Compute Shaders (RGBA16F, local_size = 8x8) ---
const char *kGasInjectGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,rgba16f) uniform readonly image2D vel_in;
layout(set=0,binding=1,rgba16f) uniform writeonly image2D vel_out;
layout(set=0,binding=2,rgba16f) uniform readonly image2D sc_in;
layout(set=0,binding=3,rgba16f) uniform writeonly image2D sc_out;
layout(push_constant,std430) uniform Push {
    vec4 pos_rad_dt;     // xy=uv center, z=radius_uv, w=dt
    vec4 imp_d_t_vx_vy;  // x=density, y=temp, z=vx, w=vy
    vec4 buoy;           // x=buoy_density, y=buoy_temp, z=dx, w=vorticity
} pc;
void main() {
    ivec2 sz = imageSize(vel_in);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    vec2 uv = (vec2(p) + 0.5) / vec2(sz);
    vec4 vel = imageLoad(vel_in, p);
    vec4 sc = imageLoad(sc_in, p);
    float dt = pc.pos_rad_dt.w;
    float r = max(pc.pos_rad_dt.z, 1e-5);
    float d = length(uv - pc.pos_rad_dt.xy);
    float falloff = smoothstep(r, 0.0, d);
    sc.x += pc.imp_d_t_vx_vy.x * falloff * dt;
    sc.y += pc.imp_d_t_vx_vy.y * falloff * dt;
    vel.xy += pc.imp_d_t_vx_vy.zw * falloff * dt;
    // Buoyancy along +Y
    float force_y = (pc.buoy.y * sc.y - pc.buoy.x * sc.x);
    vel.y += force_y * dt;
    imageStore(vel_out, p, vel);
    imageStore(sc_out, p, sc);
}
)GLSL";

const char *kGasCurlVortGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,rgba16f) uniform readonly image2D vel_in;
layout(set=0,binding=1,rgba16f) uniform writeonly image2D vel_out;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx, z=vorticity, w=0
} pc;
vec2 rd(ivec2 p, ivec2 sz) { return imageLoad(vel_in, clamp(p, ivec2(0), sz - 1)).xy; }
float curl_at(ivec2 p, ivec2 sz, float inv2dx) {
    float dvdx = (rd(p + ivec2(1,0), sz).y - rd(p - ivec2(1,0), sz).y) * inv2dx;
    float dudy = (rd(p + ivec2(0,1), sz).x - rd(p - ivec2(0,1), sz).x) * inv2dx;
    return dvdx - dudy;
}
void main() {
    ivec2 sz = imageSize(vel_in);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    vec4 v = imageLoad(vel_in, p);
    float dx = max(pc.params.y, 1e-5);
    float inv2dx = 0.5 / dx;
    float cL = abs(curl_at(p - ivec2(1,0), sz, inv2dx));
    float cR = abs(curl_at(p + ivec2(1,0), sz, inv2dx));
    float cD = abs(curl_at(p - ivec2(0,1), sz, inv2dx));
    float cU = abs(curl_at(p + ivec2(0,1), sz, inv2dx));
    float cC = curl_at(p, sz, inv2dx);
    vec2 grad = vec2(cR - cL, cU - cD) * inv2dx;
    float glen = length(grad);
    if (glen > 1e-5) {
        vec2 N = grad / glen;
        vec2 force = vec2(N.y * cC, -N.x * cC) * dx * pc.params.z;
        v.xy += force * pc.params.x;
    }
    imageStore(vel_out, p, v);
}
)GLSL";

const char *kGasAdvectVelGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0) uniform sampler2D vel_samp;
layout(set=0,binding=1,rgba16f) uniform writeonly image2D vel_out;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx, z=dissipation, w=0
} pc;
void main() {
    ivec2 sz = imageSize(vel_out);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    vec2 uv = (vec2(p) + 0.5) / vec2(sz);
    vec2 v = textureLod(vel_samp, uv, 0.0).xy;
    vec2 prev_uv = (vec2(p) - (pc.params.x / max(pc.params.y, 1e-5)) * v + 0.5) / vec2(sz);
    vec2 adv = textureLod(vel_samp, prev_uv, 0.0).xy;
    adv /= (1.0 + max(0.0, pc.params.z * pc.params.x));
    imageStore(vel_out, p, vec4(adv, 0.0, 0.0));
}
)GLSL";

const char *kGasDivergenceGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,rgba16f) uniform readonly image2D vel_in;
layout(set=0,binding=1,rgba16f) uniform writeonly image2D aux_out;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx, z=0, w=0
} pc;
vec2 rd(ivec2 p, ivec2 sz) { return imageLoad(vel_in, clamp(p, ivec2(0), sz - 1)).xy; }
void main() {
    ivec2 sz = imageSize(vel_in);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    float inv2dx = 0.5 / max(pc.params.y, 1e-5);
    float div = (rd(p + ivec2(1,0), sz).x - rd(p - ivec2(1,0), sz).x +
                 rd(p + ivec2(0,1), sz).y - rd(p - ivec2(0,1), sz).y) * inv2dx;
    imageStore(aux_out, p, vec4(div, 0.0, 0.0, 0.0));
}
)GLSL";

const char *kGasPressureGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,rgba16f) uniform readonly image2D aux_in;
layout(set=0,binding=1,rgba16f) uniform writeonly image2D aux_out;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx, z=relaxation, w=iteration
} pc;
float rdp(ivec2 p, ivec2 sz) {
    if (any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, sz))) return 0.0;
    return imageLoad(aux_in, p).y;
}
void main() {
    ivec2 sz = imageSize(aux_in);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    vec4 cur = imageLoad(aux_in, p);
    float div = cur.x;
    float center = cur.y;
    float dx = max(pc.params.y, 1e-5);
    float dt = max(pc.params.x, 1e-5);
    float neighbors = rdp(p + ivec2(1,0), sz) + rdp(p - ivec2(1,0), sz) +
                      rdp(p + ivec2(0,1), sz) + rdp(p - ivec2(0,1), sz);
    float next_p = (neighbors - dx * dx * div / dt) * 0.25;
    float r = clamp(pc.params.z, 0.0, 1.0);
    int iter = int(pc.params.w);
    float w = r < 1e-6 ? 1.0 : float((p.x + p.y + iter + 1) & 1) * min(1.93, 1.0 + r);
    cur.y = (1.0 - w) * center + w * next_p;
    imageStore(aux_out, p, cur);
}
)GLSL";

const char *kGasProjectGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,rgba16f) uniform readonly image2D vel_in;
layout(set=0,binding=1,rgba16f) uniform readonly image2D aux_in;
layout(set=0,binding=2,rgba16f) uniform writeonly image2D vel_out;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx, z=0, w=0
} pc;
float rdp(ivec2 p, ivec2 sz) {
    if (any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, sz))) return 0.0;
    return imageLoad(aux_in, p).y;
}
void main() {
    ivec2 sz = imageSize(vel_in);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    vec4 v = imageLoad(vel_in, p);
    float inv2dx = 0.5 / max(pc.params.y, 1e-5);
    vec2 grad_p = vec2(rdp(p + ivec2(1,0), sz) - rdp(p - ivec2(1,0), sz),
                       rdp(p + ivec2(0,1), sz) - rdp(p - ivec2(0,1), sz)) * inv2dx;
    v.xy -= pc.params.x * grad_p;
    imageStore(vel_out, p, v);
}
)GLSL";

const char *kGasAdvectScalarGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0) uniform sampler2D vel_samp;
layout(set=0,binding=1) uniform sampler2D sc_samp;
layout(set=0,binding=2,rgba16f) uniform writeonly image2D sc_out;
layout(set=0,binding=3,rgba16f) uniform writeonly image2D rt_out;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx, z=density_diss, w=temp_diss
} pc;
void main() {
    ivec2 sz = imageSize(sc_out);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    vec2 uv = (vec2(p) + 0.5) / vec2(sz);
    vec2 v = textureLod(vel_samp, uv, 0.0).xy;
    vec2 prev_uv = (vec2(p) - (pc.params.x / max(pc.params.y, 1e-5)) * v + 0.5) / vec2(sz);
    vec4 sc = textureLod(sc_samp, prev_uv, 0.0);
    sc.x /= (1.0 + max(0.0, pc.params.z * pc.params.x));
    sc.y /= (1.0 + max(0.0, pc.params.w * pc.params.x));
    imageStore(sc_out, p, sc);
    imageStore(rt_out, p, vec4(sc.x, sc.y, v.x, v.y));
}
)GLSL";

// --- 2D Shallow Water (UE 5.8.3 Niagara Fluids MAC heightfield + overlap displacement) ---
// scalar_img: rgba16f = (WaterDepth_m, vx_left_mps, vy_down_mps, BottomContour_m)
// aux_img[0]: rgba16f = (IsCollider, OverlapVolume_m, CollVelX_mps, CollVelY_mps)
const char *kSwCollideGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,rgba16f) uniform readonly image2D sw_in;
layout(set=0,binding=1,rgba16f) uniform writeonly image2D col_out;
layout(push_constant,std430) uniform Push {
    vec4 sph_pos_rad; // xyz=sphere local pos (x_m, z_m, y_m), w=radius_m (<=0 if none)
    vec4 sph_vel_dx;  // xy=sphere vel (vx_m, vz_m), z=dx_m, w=soft_falloff (0.8)
    vec4 world_sz;    // xy=world_size_m, z=border_width, w=0
} pc;
void main() {
    ivec2 sz = imageSize(sw_in);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    vec4 cur = imageLoad(sw_in, p);
    float depth = cur.r;
    float bottom = cur.a;
    float height = bottom + depth;
    int bw = int(pc.world_sz.z);
    float is_col = (p.x < bw || p.y < bw || p.x > sz.x - 1 - bw || p.y > sz.y - 1 - bw) ? 1.0 : 0.0;
    float ov_vol = 0.0;
    vec2 coll_vel = vec2(0.0);

    float R = pc.sph_pos_rad.w;
    if (R > 1e-4 && depth > 1e-6) {
        float dx = pc.sph_vel_dx.z;
        float half_dx = 0.5 * dx;
        vec2 cell_xy = ((vec2(p) + 0.5) / vec2(sz) - 0.5) * pc.world_sz.xy;
        float col_z = (pc.world_sz.w > 0.5) ? height : 0.0;
        vec3 cell_pos = vec3(cell_xy, col_z);
        vec3 sph_pos = pc.sph_pos_rad.xyz;
        float dist = length(cell_pos - sph_pos);
        float cell_ov = smoothstep(R + half_dx, R * pc.sph_vel_dx.w, dist);
        if (cell_ov > 1e-5) {
            if (sph_pos.z < cell_pos.z) {
                sph_pos.z += 2.0 * (cell_pos.z - sph_pos.z);
            }
            float R2 = R * R;
            float total_ov = 0.0;
            const vec2 offs[4] = vec2[4](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));
            for (int c = 0; c < 4; ++c) {
                vec2 corner = cell_pos.xy + half_dx * offs[c];
                vec2 diff = sph_pos.xy - corner;
                float A = dot(diff, diff);
                if (R2 - A > 1e-5) {
                    float B = sqrt(R2 - A);
                    float tmp = B - (sph_pos.z - cell_pos.z);
                    if (tmp > 1e-5) total_ov += tmp;
                }
            }
            total_ov *= 0.25;
            if (total_ov > 0.0) {
                ov_vol = total_ov;
                is_col = max(is_col, cell_ov);
                coll_vel = pc.sph_vel_dx.xy;
            }
        }
    }
    imageStore(col_out, p, vec4(is_col, ov_vol, coll_vel.x, coll_vel.y));
}
)GLSL";

const char *kSwDistOverlapGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,rgba16f) uniform readonly image2D sw_in;
layout(set=0,binding=1,rgba16f) uniform readonly image2D col_in;
layout(set=0,binding=2,rgba16f) uniform writeonly image2D sw_out;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=max_depth, z=half_width(2), w=mult(1.0)
} pc;
void main() {
    ivec2 sz = imageSize(sw_in);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    vec4 cur = imageLoad(sw_in, p);
    float is_col = imageLoad(col_in, p).r;
    float depth = cur.r;
    if (is_col < 1.0 - 1e-5) {
        int W = int(pc.params.z);
        float sum_ov = 0.0;
        for (int yy = -W; yy <= W; ++yy) {
            for (int xx = -W; xx <= W; ++xx) {
                ivec2 q = clamp(p + ivec2(xx, yy), ivec2(0), sz - 1);
                sum_ov += imageLoad(col_in, q).g;
            }
        }
        float num_cells = float((2 * W + 1) * (2 * W + 1));
        depth += (sum_ov / num_cells * pc.params.w) * pc.params.x * 30.0;
        depth = clamp(depth, 0.0, pc.params.y);
    }
    imageStore(sw_out, p, vec4(depth, cur.g, cur.b, cur.a));
}
)GLSL";

const char *kSwAdvectGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0) uniform sampler2D sw_samp;
layout(set=0,binding=1,rgba16f) uniform readonly image2D col_in;
layout(set=0,binding=2,rgba16f) uniform writeonly image2D sw_out;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx, z=0, w=0
} pc;
vec4 rd(ivec2 q, ivec2 sz) {
    return textureLod(sw_samp, (vec2(clamp(q, ivec2(0), sz - 1)) + 0.5) / vec2(sz), 0.0);
}
vec4 cubic_w(float f) {
    float f2 = f * f;
    float f3 = f2 * f;
    return vec4(-0.5*f3 + f2 - 0.5*f, 1.5*f3 - 2.5*f2 + 1.0, -1.5*f3 + 2.0*f2 + 0.5*f, 0.5*f3 - 0.5*f2);
}
vec4 sample_cubic(vec2 idx, ivec2 sz) {
    vec2 p = clamp(idx, vec2(0.0), vec2(sz - 1));
    ivec2 b = ivec2(floor(p));
    vec2 f = p - vec2(b);
    vec4 wx = cubic_w(f.x);
    vec4 wy = cubic_w(f.y);
    vec4 acc = vec4(0.0);
    vec4 mn = vec4(1e9), mx = vec4(-1e9);
    for (int j = -1; j <= 2; ++j) {
        vec4 row = vec4(0.0);
        for (int i = -1; i <= 2; ++i) {
            vec4 s = rd(b + ivec2(i, j), sz);
            if (i >= 0 && i <= 1 && j >= 0 && j <= 1) { mn = min(mn, s); mx = max(mx, s); }
            row += s * wx[i + 1];
        }
        acc += row * wy[j + 1];
    }
    return clamp(acc, mn, mx);
}
void main() {
    ivec2 sz = imageSize(sw_out);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    vec4 cur = rd(p, sz);
    float is_col = imageLoad(col_in, p).r;
    if (is_col > 1.0 - 1e-5) {
        imageStore(sw_out, p, cur);
        return;
    }
    float scale = pc.params.x / max(pc.params.y, 1e-5);

    // Advect vx (left face) with clamped Catmull-Rom cubic interpolation (matching UE CubicInterpolation=true)
    float vy_avg_x = 0.25 * (rd(p + ivec2(0, 1), sz).b + rd(p + ivec2(-1, 1), sz).b + rd(p + ivec2(-1, 0), sz).b + cur.b);
    float out_vx = sample_cubic(vec2(p) - scale * vec2(cur.g, vy_avg_x), sz).g;

    // Advect vy (bottom face)
    float vx_avg_y = 0.25 * (rd(p + ivec2(1, 0), sz).g + rd(p + ivec2(1, -1), sz).g + rd(p + ivec2(0, -1), sz).g + cur.g);
    float out_vy = sample_cubic(vec2(p) - scale * vec2(vx_avg_y, cur.b), sz).b;

    // Advect depth (cell center)
    vec2 v_cen = vec2(0.5 * (cur.g + rd(p + ivec2(1, 0), sz).g), 0.5 * (cur.b + rd(p + ivec2(0, 1), sz).b));
    float out_d = max(0.0, sample_cubic(vec2(p) - scale * v_cen, sz).r);

    imageStore(sw_out, p, vec4(out_d, out_vx, out_vy, cur.a));
}
)GLSL";

const char *kSwUpdateVelGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,rgba16f) uniform readonly image2D sw_in;
layout(set=0,binding=1,rgba16f) uniform readonly image2D col_in;
layout(set=0,binding=2,rgba16f) uniform writeonly image2D sw_out;
layout(push_constant,std430) uniform Push {
    vec4 p0; // x=dt, y=dx, z=gravity, w=friction
    vec4 p1; // x=vel_dissipation, y=max_vel, z=0, w=0
} pc;
vec4 rd_sw(ivec2 q, ivec2 sz) { return imageLoad(sw_in, clamp(q, ivec2(0), sz - 1)); }
vec4 rd_col(ivec2 q, ivec2 sz) { return imageLoad(col_in, clamp(q, ivec2(0), sz - 1)); }
void main() {
    ivec2 sz = imageSize(sw_in);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    vec4 cur = rd_sw(p, sz);
    vec4 ccur = rd_col(p, sz);
    vec4 left = rd_sw(p - ivec2(1, 0), sz);
    vec4 cleft = rd_col(p - ivec2(1, 0), sz);
    vec4 down = rd_sw(p - ivec2(0, 1), sz);
    vec4 cdown = rd_col(p - ivec2(0, 1), sz);

    float dt = pc.p0.x;
    float dx = max(pc.p0.y, 1e-5);
    float scale = (dt / dx) * pc.p0.z;
    float eps = 1e-8;

    float d_cur = cur.r, b_cur = cur.a, h_cur = b_cur + d_cur;
    float d_left = left.r, b_left = left.a, h_left = b_left + d_left;
    float d_down = down.r, b_down = down.a, h_down = b_down + d_down;

    vec2 vel = cur.gb;
    float l_mask = cleft.r;
    float l_vx = cleft.b;
    if ((b_left > h_cur && d_left < eps) || (b_cur > h_left && d_cur < eps) || (d_left < eps && d_cur < eps)) {
        l_vx = 0.0; l_mask = 1.0;
    }
    vel.x -= scale * (h_cur - h_left);
    vel.x = mix(vel.x, l_vx, l_mask);

    float dn_mask = cdown.r;
    float dn_vy = cdown.a;
    if ((b_down > h_cur && d_down < eps) || (b_cur > h_down && d_cur < eps) || (d_down < eps && d_cur < eps)) {
        dn_vy = 0.0; dn_mask = 1.0;
    }
    vel.y -= scale * (h_cur - h_down);
    vel.y = mix(vel.y, dn_vy, dn_mask);

    vel = mix(vel, ccur.ba, ccur.r);

    // Bottom friction (UE Manning-style: UE In_Friction=0.001 operates on cm/s velocity vs m depth -> *100 in SI)
    float vmag = length(vel);
    if (vmag > eps) {
        vec2 avg_d = vec2(vel.x >= 0.0 ? d_left : d_cur, vel.y >= 0.0 ? d_down : d_cur);
        float fric_si = pc.p0.w * 100.0;
        vec2 fric = -vel * fric_si * vmag / max(vec2(eps), pow(max(avg_d, vec2(1e-4)), vec2(4.0 / 3.0)));
        float fmag = length(fric);
        if (fmag > eps) {
            fric = clamp(fmag, 0.0, vmag / max(dt, 1e-5)) * (fric / fmag);
        }
        vel += dt * fric;
    }

    vel *= clamp(1.0 - pc.p1.x, 0.0, 1.0);
    vmag = length(vel);
    if (vmag > pc.p1.y && vmag > eps) {
        vel *= pc.p1.y / vmag;
    }
    if (p.x == 0) vel.x = 0.0;
    if (p.y == 0) vel.y = 0.0;

    imageStore(sw_out, p, vec4(cur.r, vel.x, vel.y, cur.a));
}
)GLSL";

const char *kSwUpdateDepthGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,rgba16f) uniform readonly image2D sw_in;
layout(set=0,binding=1,rgba16f) uniform readonly image2D col_in;
layout(set=0,binding=2,rgba16f) uniform writeonly image2D sw_out;
layout(push_constant,std430) uniform Push {
    vec4 p0; // x=dt, y=dx, z=gravity, w=max_depth
    vec4 p1; // x=integration_depth_max(2.0), y=fade_start(0.1), z=fade_speed(0.05), w=0
} pc;
vec4 rd_sw(ivec2 q, ivec2 sz) { return imageLoad(sw_in, clamp(q, ivec2(0), sz - 1)); }
void main() {
    ivec2 sz = imageSize(sw_in);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    vec4 cur = rd_sw(p, sz);
    vec4 right = rd_sw(p + ivec2(1, 0), sz);
    vec4 left = rd_sw(p - ivec2(1, 0), sz);
    vec4 up = rd_sw(p + ivec2(0, 1), sz);
    vec4 down = rd_sw(p - ivec2(0, 1), sz);
    vec4 ccur = imageLoad(col_in, p);

    float dt = pc.p0.x;
    float dx = max(pc.p0.y, 1e-5);
    float g = pc.p0.z;
    float depth = cur.r;
    float dL = left.r, dR = right.r, dD = down.r, dU = up.r;
    float vx = cur.g, vxR = right.g;
    float vy = cur.b, vyU = up.b;

    // 1st-order Upwind (UE default)
    float intR = (vxR <= 0.0) ? dR : depth;
    float intL = (vx > 0.0) ? dL : depth;
    float intU = (vyU <= 0.0) ? dU : depth;
    float intD = (vy > 0.0) ? dD : depth;

    // UE DepthLimiter
    float tw = (dL > 1e-8 ? 1.0 : 0.0) + (dR > 1e-8 ? 1.0 : 0.0) + (dD > 1e-8 ? 1.0 : 0.0) + (dU > 1e-8 ? 1.0 : 0.0);
    if (tw > 0.5) {
        float avg_d = (dL + dR + dD + dU) / tw;
        float min_int_d = pc.p1.x * dx / max(g * dt, 1e-5);
        float adj = max(0.0, avg_d - min_int_d);
        intL = max(0.0, intL - adj);
        intR = max(0.0, intR - adj);
        intD = max(0.0, intD - adj);
        intU = max(0.0, intU - adj);
    }

    depth -= (dt / dx) * ((intR * vxR - intL * vx) + (intU * vyU - intD * vy));
    depth -= dt * pc.p1.z * (1.0 - smoothstep(0.0, dx * pc.p1.y, depth));

    float depth_inside = max(0.0, -cur.a - ccur.g);
    depth = mix(depth, depth_inside, ccur.r);
    depth = clamp(depth, 0.0, pc.p0.w);

    imageStore(sw_out, p, vec4(depth, cur.g, cur.b, cur.a));
}
)GLSL";

const char *kSwExtrapRenderHeightGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,rgba16f) uniform readonly image2D sw_in;
layout(set=0,binding=1,rgba16f) uniform readonly image2D col_in;
layout(set=0,binding=2,rgba16f) uniform writeonly image2D ren_out;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=half_width(2), y=cutoff_m(0.50), z=border_width(2), w=smoothing_method(1)
} pc;
void main() {
    ivec2 sz = imageSize(sw_in);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    vec4 cur = imageLoad(sw_in, p);
    float in_depth = cur.r;
    float in_height = cur.a + cur.r;
    float is_col = imageLoad(col_in, p).r;
    int hw = int(pc.params.x);
    float cutoff = pc.params.y;
    int bw = int(pc.params.z);
    int method = int(pc.params.w);

    bool is_border = (p.x < bw || p.y < bw || p.x > sz.x - 1 - bw || p.y > sz.y - 1 - bw);
    bool is_extrap = !is_border && (is_col > 1.0 - 1e-5 || in_depth < 1e-5);

    float out_h = is_extrap ? 0.0 : in_height;
    float out_d = is_extrap ? 0.0 : in_depth;
    float tw_h = is_extrap ? 0.0 : 1.0;
    float tw_d = is_extrap ? 0.0 : 1.0;
    int hw_d = max(hw - 2, 1);

    for (int xx = -hw; xx <= hw; ++xx) {
        for (int yy = -hw; yy <= hw; ++yy) {
            // Exact UE HLSL:2012 condition: if (xx != 0 && yy != 0)
            if (xx == 0 || yy == 0) continue;
            ivec2 q = clamp(p + ivec2(xx, yy), ivec2(0), sz - 1);
            float dist = length(vec2(q - p));
            vec4 qs = imageLoad(sw_in, q);
            float q_col = imageLoad(col_in, q).r;
            if (q_col < 1.0 - 1e-5 && qs.r > 1e-5) {
                float q_h = qs.a + qs.r;
                float w = 0.0;
                if (is_extrap) {
                    w = dist;
                } else if (method != 0) {
                    w = 1.0 - smoothstep(0.0, float(hw), dist);
                    if (method == 1) {
                        w *= 1.0 - smoothstep(0.0, max(cutoff, 1e-5), abs(q_h - in_height));
                    }
                }
                out_h += q_h * w;
                tw_h += w;
                if (abs(xx) <= hw_d && abs(yy) <= hw_d) {
                    out_d += qs.r * w;
                    tw_d += w;
                }
            }
        }
    }
    if (tw_h > 1e-8) out_h /= tw_h;
    else if (is_extrap) out_h = in_height;
    if (tw_d > 1e-8) out_d /= tw_d;
    else if (is_extrap) out_d = in_depth;
    if (is_border) out_d = 0.0;

    imageStore(ren_out, p, vec4(out_d, out_h, 0.0, 0.0));
}
)GLSL";

const char *kSwNormalsGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,rgba16f) uniform readonly image2D ren_in;
layout(set=0,binding=1,rgba16f) uniform writeonly image2D rt_out;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dx, y=0, z=0, w=0
} pc;
void main() {
    ivec2 sz = imageSize(ren_in);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    vec4 cur = imageLoad(ren_in, p);
    vec4 right = imageLoad(ren_in, clamp(p + ivec2(1, 0), ivec2(0), sz - 1));
    vec4 up = imageLoad(ren_in, clamp(p + ivec2(0, 1), ivec2(0), sz - 1));
    float dx = max(pc.params.x, 1e-5);
    float h = cur.g;
    vec3 nrm = vec3(0.0, 0.0, 1.0);
    if (cur.r > 1e-5) {
        float hr = right.g;
        float hu = up.g;
        vec3 cr = cross(vec3(dx, 0.0, hr - h), vec3(0.0, dx, hu - h));
        float len = length(cr);
        if (len > 1e-6) nrm = cr / len;
    }
    imageStore(rt_out, p, vec4(nrm.x * 0.5 + 0.5, nrm.y * 0.5 + 0.5, h, 0.0));
}
)GLSL";

// --- 2D FLIP Liquid Compute Shaders ---
const char *kFlip2DP2GGLSL = R"GLSL(
#version 450
layout(local_size_x=64,local_size_y=1,local_size_z=1) in;
layout(set=0,binding=0,std430) readonly buffer Particles { vec4 p[]; } parts; // xy=pos_m, zw=vel_mps
layout(set=0,binding=1,std430) buffer Accum { int a[]; } accum; // 4 ints/cell: vx,vy,w,0 (*4096)
layout(push_constant,std430) uniform Push {
    vec4 dom_cnt; // xy=world_wh, z=particle_count, w=0
    ivec4 gsize;  // xy=grid_size
} pc;
void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= uint(pc.dom_cnt.z)) return;
    vec2 pos = parts.p[idx].xy;
    if (pos.x < 0.0) return;
    vec2 vel = parts.p[idx].zw;
    vec2 uv = clamp(pos / max(pc.dom_cnt.xy, vec2(1e-4)), vec2(0.0), vec2(0.9999));
    vec2 gp = uv * vec2(pc.gsize.xy) - 0.5;
    ivec2 base = ivec2(floor(gp));
    vec2 f = gp - vec2(base);
    ivec2 sz = pc.gsize.xy;
    const float SCALE = 4096.0;
    for (int dy = 0; dy <= 1; ++dy) {
        int iy = clamp(base.y + dy, 0, sz.y - 1);
        float wy = dy == 0 ? (1.0 - f.y) : f.y;
        for (int dx = 0; dx <= 1; ++dx) {
            int ix = clamp(base.x + dx, 0, sz.x - 1);
            float wx = dx == 0 ? (1.0 - f.x) : f.x;
            float w = wx * wy;
            if (w < 1e-5) continue;
            int cell = (ix + sz.x * iy) * 4;
            atomicAdd(accum.a[cell + 0], int(round(clamp(vel.x, -80.0, 80.0) * w * SCALE)));
            atomicAdd(accum.a[cell + 1], int(round(clamp(vel.y, -80.0, 80.0) * w * SCALE)));
            atomicAdd(accum.a[cell + 2], int(round(w * SCALE)));
        }
    }
}
)GLSL";

const char *kFlip2DNormGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,std430) readonly buffer Accum { int a[]; } accum;
layout(set=0,binding=1,std430) writeonly buffer VelOut { vec4 v[]; } vout;
layout(set=0,binding=2,std430) writeonly buffer VelOld { vec4 v[]; } vold;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=grav_y, y=dt, z=open_flags, w=col_rad_uv
    vec4 dom_col; // xy=world_wh, zw=col_uv
    ivec4 gsize;  // xy=grid_size
} pc;
void main() {
    ivec2 sz = pc.gsize.xy;
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    int cell = p.x + sz.x * p.y;
    int b = cell * 4;
    float w = float(accum.a[b + 2]) / 4096.0;
    int oflags = int(pc.params.z);
    // Exact UE 2-cell closed boundary (first free fluid cell is index 2 .. sz-3).
    bool wall = (p.x <= 1 && (oflags & 1) == 0) || (p.x >= sz.x - 2 && (oflags & 2) == 0) ||
                (p.y <= 1 && (oflags & 4) == 0) || (p.y >= sz.y - 2 && (oflags & 8) == 0);
    if (!wall && pc.params.w > 0.001) {
        vec2 uv = (vec2(p) + 0.5) / vec2(sz);
        if (length(uv - pc.dom_col.zw) <= pc.params.w) wall = true;
    }
    vec2 v = vec2(0.0);
    float ctype = 2.0; // Air
    float valid = 0.0;
    if (wall) {
        ctype = 1.0; // Solid
    } else if (w > 1e-4) {
        vec2 vp = vec2(float(accum.a[b + 0]), float(accum.a[b + 1])) / (4096.0 * w);
        vold.v[cell] = vec4(vp, 0.0, 1.0);
        v = vp + vec2(0.0, pc.params.x * pc.params.y);
        ctype = 0.0; // Fluid
        // Store particle weight (>= 0.1) in .w for both validity and incompressibility density control.
        valid = max(w, 0.1);
    }
    if (ctype != 0.0) vold.v[cell] = vec4(0.0, 0.0, ctype, 0.0);
    vout.v[cell] = vec4(v, ctype, valid);
}
)GLSL";

const char *kFlip2DExtrapGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,std430) readonly buffer VelIn { vec4 v[]; } vin;
layout(set=0,binding=1,std430) writeonly buffer VelOut { vec4 v[]; } vout;
layout(push_constant,std430) uniform Push { ivec4 gsize; } pc;
void main() {
    ivec2 sz = pc.gsize.xy;
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    int cell = p.x + sz.x * p.y;
    vec4 cur = vin.v[cell];
    if (cur.z == 2.0 && cur.w < 0.05) {
        vec2 sum = vec2(0.0);
        float cnt = 0.0;
        const ivec2 offs[4] = ivec2[4](ivec2(1,0), ivec2(-1,0), ivec2(0,1), ivec2(0,-1));
        for (int i = 0; i < 4; ++i) {
            ivec2 q = p + offs[i];
            if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, sz))) continue;
            vec4 nb = vin.v[q.x + sz.x * q.y];
            if (nb.z != 1.0 && nb.w > 0.05) {
                sum += nb.xy;
                cnt += 1.0;
            }
        }
        if (cnt > 0.5) {
            cur = vec4(sum / cnt, 2.0, 0.08);
        }
    }
    vout.v[cell] = cur;
}
)GLSL";

const char *kFlip2DDivGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,std430) readonly buffer VelIn { vec4 v[]; } vin;
layout(set=0,binding=1,std430) writeonly buffer PressOut { vec2 p[]; } pout;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx
    ivec4 gsize;
} pc;
vec2 rdv(ivec2 q, ivec2 sz) {
    ivec2 c = clamp(q, ivec2(0), sz - 1);
    vec4 v = vin.v[c.x + sz.x * c.y];
    return v.z == 1.0 ? vec2(0.0) : v.xy;
}
void main() {
    ivec2 sz = pc.gsize.xy;
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    int cell = p.x + sz.x * p.y;
    float inv2dx = 0.5 / max(pc.params.y, 1e-5);
    float div = ((rdv(p + ivec2(1,0), sz).x - rdv(p - ivec2(1,0), sz).x) +
                 (rdv(p + ivec2(0,1), sz).y - rdv(p - ivec2(0,1), sz).y)) * inv2dx;
    vec4 cv = vin.v[cell];
    // Gentle volume-preserving density correction prevents FLIP particle clumping without over-expanding rest state.
    if (cv.z == 0.0) {
        float excess = max(0.0, cv.w - 4.0);
        div -= min(excess, 6.0) * (0.00145 / max(pc.params.x, 1e-4));
    }
    pout.p[cell] = vec2(div, 0.0);
}
)GLSL";

const char *kFlip2DPressGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,std430) readonly buffer VelIn { vec4 v[]; } vin;
layout(set=0,binding=1,std430) readonly buffer PressIn { vec2 p[]; } pin;
layout(set=0,binding=2,std430) writeonly buffer PressOut { vec2 p[]; } pout;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx, z=relaxation, w=iteration
    ivec4 gsize;
} pc;
void main() {
    ivec2 sz = pc.gsize.xy;
    ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(pos, sz))) return;
    int cell = pos.x + sz.x * pos.y;
    vec2 cur = pin.p[cell];
    if (vin.v[cell].z > 0.5) { pout.p[cell] = vec2(cur.x, 0.0); return; }
    float neighbors = 0.0;
    int divisor = 4;
    const ivec2 offs[4] = ivec2[4](ivec2(1,0), ivec2(-1,0), ivec2(0,1), ivec2(0,-1));
    for (int i = 0; i < 4; ++i) {
        ivec2 q = pos + offs[i];
        if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, sz))) { --divisor; continue; }
        int qidx = q.x + sz.x * q.y;
        float qt = vin.v[qidx].z;
        if (qt == 1.0) --divisor;
        else if (qt == 0.0) neighbors += pin.p[qidx].y;
    }
    if (divisor <= 0) { pout.p[cell] = vec2(cur.x, 0.0); return; }
    float dx = max(pc.params.y, 1e-5);
    float dt = max(pc.params.x, 1e-5);
    float next_p = (neighbors - dx * dx * cur.x / dt) / float(divisor);
    float r = clamp(pc.params.z, 0.0, 1.0);
    int iter = int(pc.params.w);
    float w = r < 1e-6 ? 1.0 : float((pos.x + pos.y + iter + 1) & 1) * min(1.93, 1.0 + r);
    pout.p[cell] = vec2(cur.x, (1.0 - w) * cur.y + w * next_p);
}
)GLSL";

const char *kFlip2DProjGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,std430) readonly buffer VelIn { vec4 v[]; } vin;
layout(set=0,binding=1,std430) readonly buffer PressIn { vec2 p[]; } pin;
layout(set=0,binding=2,std430) writeonly buffer VelOut { vec4 v[]; } vout;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx
    ivec4 gsize;
} pc;
float rdp(ivec2 q, ivec2 sz, float cp) {
    if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, sz))) return 0.0;
    vec4 v = vin.v[q.x + sz.x * q.y];
    if (v.z == 1.0) return cp;
    if (v.z == 2.0) return 0.0;
    return pin.p[q.x + sz.x * q.y].y;
}
void main() {
    ivec2 sz = pc.gsize.xy;
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    int cell = p.x + sz.x * p.y;
    vec4 v = vin.v[cell];
    if (v.z == 0.0) {
        float cp = pin.p[cell].y;
        float inv2dx = 0.5 / max(pc.params.y, 1e-5);
        vec2 grad_p = vec2(rdp(p + ivec2(1,0), sz, cp) - rdp(p - ivec2(1,0), sz, cp),
                           rdp(p + ivec2(0,1), sz, cp) - rdp(p - ivec2(0,1), sz, cp)) * inv2dx;
        v.xy -= pc.params.x * grad_p;
    } else if (v.z == 1.0) {
        v.xy = vec2(0.0);
    }
    vout.v[cell] = v;
}
)GLSL";

const char *kFlip2DG2PGLSL = R"GLSL(
#version 450
layout(local_size_x=64,local_size_y=1,local_size_z=1) in;
layout(set=0,binding=0,std430) buffer Particles { vec4 p[]; } parts;
layout(set=0,binding=1,std430) readonly buffer VelNew { vec4 v[]; } vnew;
layout(set=0,binding=2,std430) readonly buffer VelOld { vec4 v[]; } vold;
layout(push_constant,std430) uniform Push {
    vec4 dom_dt; // xy=world_wh, z=dt, w=particle_count
    vec4 col_cfg; // x=flip_ratio, y=col_rad_uv, zw=col_uv
    ivec4 gsize;  // xy=grid_size
} pc;
void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= uint(pc.dom_dt.w)) return;
    vec2 pos = parts.p[idx].xy;
    if (pos.x < 0.0) return;
    vec2 vel = parts.p[idx].zw;
    vec2 ext = max(pc.dom_dt.xy, vec2(1e-4));
    vec2 uv = clamp(pos / ext, vec2(0.0), vec2(0.9999));
    ivec2 sz = pc.gsize.xy;
    // Exact UE FlipParticleUpdate + KillParticles: check VelocityGrid.Boundary and interior [2..N-3]
    ivec2 ci = ivec2(floor(uv * vec2(sz)));
    bool in_solid = (ci.x < 2 || ci.y < 2 || ci.x > sz.x - 3 || ci.y > sz.y - 3) ||
                    (vnew.v[clamp(ci.x, 0, sz.x - 1) + sz.x * clamp(ci.y, 0, sz.y - 1)].z == 1.0);
    if (in_solid) {
        parts.p[idx] = vec4(-1000.0, -1000.0, 0.0, 0.0);
        return;
    }
    vec2 gp = uv * vec2(sz) - 0.5;
    ivec2 base = ivec2(floor(gp));
    vec2 f = gp - vec2(base);
    vec2 pic_v = vec2(0.0), pic_c = vec2(0.0), old_c = vec2(0.0);
    float wsum = 0.0, cwsum = 0.0;
    for (int dy = 0; dy <= 1; ++dy) {
        int iy = clamp(base.y + dy, 0, sz.y - 1);
        float wy = dy == 0 ? (1.0 - f.y) : f.y;
        for (int dx = 0; dx <= 1; ++dx) {
            int ix = clamp(base.x + dx, 0, sz.x - 1);
            float wx = dx == 0 ? (1.0 - f.x) : f.x;
            float w = wx * wy;
            int cell = ix + sz.x * iy;
            vec4 vn = vnew.v[cell];
            vec4 vo = vold.v[cell];
            if (vn.z != 1.0 && vn.w > 0.05) {
                pic_v += vn.xy * w;
                wsum += w;
                // Evaluate FLIP difference (new - old) on the exact same valid cell set & weights.
                if (vo.z != 1.0 && vo.w > 0.05) {
                    pic_c += vn.xy * w;
                    old_c += vo.xy * w;
                    cwsum += w;
                }
            }
        }
    }
    vec2 adv_v = vel;
    if (wsum > 1e-5) {
        pic_v /= wsum;
        adv_v = pic_v;
        if (cwsum > 1e-5) {
            vec2 dv = (pic_c - old_c) / cwsum;
            vel = mix(pic_v, vel + dv, clamp(pc.col_cfg.x, 0.0, 1.0));
        } else {
            vel = pic_v;
        }
    } else {
        vel.y -= 9.8 * pc.dom_dt.z;
        adv_v = vel;
    }
    // UE FlipParticleUpdate advects position with PIC grid velocity, then updates velocity with FLIP.
    pos += adv_v * pc.dom_dt.z;
    if (pc.col_cfg.y > 0.001) {
        vec2 cpos = pc.col_cfg.zw * ext;
        float r_m = pc.col_cfg.y * max(ext.x, ext.y);
        vec2 d = pos - cpos;
        float dl = length(d);
        if (dl < r_m && dl > 1e-5) {
            vec2 nrm = d / dl;
            pos = cpos + nrm * r_m;
            float vn = dot(vel, nrm);
            if (vn < 0.0) vel -= nrm * vn;
        }
    }
    vec2 cell_sz = ext / vec2(sz);
    // Particles penetrating past solid cell boundary (< 1.75*dx) are left for next-step KillParticles;
    // gentle free-slip at first free cell center (~2.25*dx) matches UE y=429 bottom edge.
    vec2 kill_lo = cell_sz * 1.82;
    vec2 kill_hi = ext - cell_sz * 1.82;
    if (pos.x < kill_lo.x || pos.x > kill_hi.x || pos.y < kill_lo.y || pos.y > kill_hi.y) {
        parts.p[idx] = vec4(-1000.0, -1000.0, 0.0, 0.0);
        return;
    }
    vec2 lo = cell_sz * 2.25;
    vec2 hi = ext - cell_sz * 2.25;
    if (pos.x < lo.x) {
        pos.x = lo.x;
        if (vel.x < 0.0) vel.x = 0.0;
    }
    if (pos.x > hi.x) {
        pos.x = hi.x;
        if (vel.x > 0.0) vel.x = 0.0;
    }
    if (pos.y < lo.y) {
        pos.y = lo.y;
        if (vel.y < 0.0) vel.y = 0.0;
    }
    if (pos.y > hi.y) {
        pos.y = hi.y;
        if (vel.y > 0.0) vel.y = 0.0;
    }
    parts.p[idx] = vec4(pos, vel);
}
)GLSL";

const char *kFlip2DSplatGLSL = R"GLSL(
#version 450
layout(local_size_x=64,local_size_y=1,local_size_z=1) in;
layout(set=0,binding=0,std430) readonly buffer Particles { vec4 p[]; } parts;
layout(set=0,binding=1,std430) buffer SurfAccum { int s[]; } surf;
layout(push_constant,std430) uniform Push {
    vec4 dom_cnt; // xy=world_wh, z=particle_count
    ivec4 gsize;
} pc;
void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= uint(pc.dom_cnt.z)) return;
    vec2 pos = parts.p[idx].xy;
    if (pos.x < 0.0) return;
    vec2 uv = clamp(pos / max(pc.dom_cnt.xy, vec2(1e-4)), vec2(0.0), vec2(0.9999));
    vec2 gp = uv * vec2(pc.gsize.xy) - 0.5;
    ivec2 c = ivec2(round(gp));
    ivec2 sz = pc.gsize.xy;
    float spd = length(parts.p[idx].zw);
    // Crisp particle splat preserves sparse wall splashes and per-cell particle granularity
    ivec2 base = ivec2(floor(gp));
    vec2 f = gp - vec2(base);
    for (int dy = 0; dy <= 1; ++dy) {
        int iy = base.y + dy;
        if (iy < 0 || iy >= sz.y) continue;
        float wy = dy == 0 ? (1.0 - f.y) : f.y;
        for (int dx = 0; dx <= 1; ++dx) {
            int ix = base.x + dx;
            if (ix < 0 || ix >= sz.x) continue;
            float wx = dx == 0 ? (1.0 - f.x) : f.x;
            float w = wx * wy;
            if (w > 1e-4) {
                int cell = (ix + sz.x * iy) * 2;
                atomicAdd(surf.s[cell + 0], int(round(w * 256.0)));
                atomicAdd(surf.s[cell + 1], int(round(w * min(spd, 20.0) * 64.0)));
            }
        }
    }
}
)GLSL";

const char *kFlip2DPublishGLSL = R"GLSL(
#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0,std430) readonly buffer SurfAccum { int s[]; } surf;
layout(set=0,binding=1,std430) readonly buffer VelNew { vec4 v[]; } vnew;
layout(set=0,binding=2,rgba16f) uniform writeonly image2D rt_out;
layout(push_constant,std430) uniform Push { ivec4 gsize; } pc;
void main() {
    ivec2 sz = pc.gsize.xy;
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, sz))) return;
    int c0 = (p.x + sz.x * p.y) * 2;
    float raw_cnt = float(surf.s[c0 + 0]) / 256.0;
    float wsum = 0.0, spd_sum = 0.0, ksum = 0.0;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            ivec2 q = clamp(p + ivec2(dx, dy), ivec2(0), sz - 1);
            int c = (q.x + sz.x * q.y) * 2;
            float k = exp(-1.1 * float(dx * dx + dy * dy));
            wsum += k * float(surf.s[c + 0]) / 256.0;
            spd_sum += k * float(surf.s[c + 1]) / 64.0;
            ksum += k;
        }
    }
    // Keep unblurred per-cell particle coverage in .r so sparse wall droplets never vanish,
    // and store local granularity contrast in .a for sprite-like texture inside dense water.
    float smooth_cov = wsum / max(ksum, 1e-4);
    float alpha = clamp(max(raw_cnt * 0.72, smooth_cov * 0.65), 0.0, 1.0);
    vec2 vel = vnew.v[p.x + sz.x * p.y].xy;
    float grain = clamp(raw_cnt / max(smooth_cov + 0.15, 0.15), 0.0, 2.5);
    imageStore(rt_out, p, vec4(alpha, vel.x, vel.y, grain));
}
)GLSL";

const char *kFlip2DPackPosGLSL = R"GLSL(
#version 450
layout(local_size_x=64,local_size_y=1,local_size_z=1) in;
layout(set=0,binding=0,std430) readonly buffer Particles { vec4 p[]; } parts;
layout(set=0,binding=1,rgba32f) uniform writeonly image2D pos_out;
layout(push_constant,std430) uniform Push { ivec4 cnt; } pc;
void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= uint(pc.cnt.x)) return;
    ivec2 tc = ivec2(int(idx & 511u), int(idx >> 9u));
    imageStore(pos_out, tc, parts.p[idx]);
}
)GLSL";

} // namespace

PackedStringArray grid2d_kernel_sources() {
    PackedStringArray out;
    for (auto *code : {kGasInjectGLSL, kGasCurlVortGLSL, kGasAdvectVelGLSL, kGasDivergenceGLSL,
                       kGasPressureGLSL, kGasProjectGLSL, kGasAdvectScalarGLSL,
                       kSwCollideGLSL, kSwDistOverlapGLSL, kSwAdvectGLSL, kSwUpdateVelGLSL, kSwUpdateDepthGLSL, kSwExtrapRenderHeightGLSL, kSwNormalsGLSL,
                       kFlip2DP2GGLSL, kFlip2DNormGLSL, kFlip2DExtrapGLSL, kFlip2DDivGLSL, kFlip2DPressGLSL,
                       kFlip2DProjGLSL, kFlip2DG2PGLSL, kFlip2DSplatGLSL, kFlip2DPublishGLSL,
                       kFlip2DPackPosGLSL}) {
        out.append(code);
    }
    return out;
}

String Execution::build_pass(RenderingDevice *rd, Pass &pass, const String &glsl) {
    Ref<RDShaderSPIRV> spirv = packaged_kernel(glsl);
    if (spirv.is_null()) {
        Ref<RDShaderSource> src;
        src.instantiate();
        src->set_stage_source(RenderingDevice::SHADER_STAGE_COMPUTE, glsl);
        spirv = rd->shader_compile_spirv_from_source(src);
    }
    if (spirv.is_null())
        return "Grid2D compute shader SPIR-V compilation failed.";
    String err = spirv->get_stage_compile_error(RenderingDevice::SHADER_STAGE_COMPUTE);
    if (!err.is_empty())
        return "Grid2D compute compile error: " + err;
    pass.shader = rd->shader_create_from_spirv(spirv);
    if (!pass.shader.is_valid())
        return "Could not create Grid2D shader.";
    pass.pipeline = rd->compute_pipeline_create(pass.shader);
    if (!pass.pipeline.is_valid())
        return "Could not create Grid2D compute pipeline.";
    return "";
}

void Execution::free_pass(RenderingDevice *rd, Pass &pass) {
    for (int i = 0; i < 4; ++i) {
        if (pass.sets[i].is_valid()) {
            rd->free_rid(pass.sets[i]);
            pass.sets[i] = RID();
        }
    }
    if (pass.pipeline.is_valid()) {
        rd->free_rid(pass.pipeline);
        pass.pipeline = RID();
    }
    if (pass.shader.is_valid()) {
        rd->free_rid(pass.shader);
        pass.shader = RID();
    }
}

String Execution::initialize(RenderingDevice *rd, const Dictionary &config) {
    clear(rd);
    String mode_name = String(config.get("mode", "gas")).to_lower();
    if (mode_name == "shallow_water" || mode_name == "shallowwater")
        mode = MODE_SHALLOW_WATER;
    else if (mode_name == "flip" || mode_name == "flip2d" || mode_name == "flip_2d")
        mode = MODE_FLIP_2D;
    else
        mode = MODE_GAS_2D;
    size = Vector2i(std::clamp<int>(int(config.get("width", 128)), 4, 4096),
                    std::clamp<int>(int(config.get("height", 128)), 4, 4096));
    pressure_iterations = std::clamp<int>(int(config.get("pressure_iterations", 12)), 1, 128);
    dx = std::max(1e-4f, float(double(config.get("dx", 1.0))));
    relaxation = std::clamp(float(double(config.get("relaxation", 0.9))), 0.0f, 1.0f);
    vorticity = float(double(config.get("vorticity", 8.0)));
    buoyancy_temp = float(double(config.get("buoyancy_temperature", 1.0)));
    buoyancy_density = float(double(config.get("buoyancy_density", 0.0)));
    density_dissipation = float(double(config.get("density_dissipation", 1.5)));
    temperature_dissipation = float(double(config.get("temperature_dissipation", 2.0)));
    velocity_dissipation = float(double(config.get("velocity_dissipation", 0.1)));
    sw_gravity = float(double(config.get("gravity", 9.81)));
    sw_damping = float(double(config.get("damping", 0.0)));
    sw_rest_height = std::max(0.05f, float(double(config.get("rest_height", 0.5))));
    sw_foam_decay = float(double(config.get("foam_decay", 0.8)));
    sw_friction = float(double(config.get("friction", 0.001)));
    sw_vel_dissipation = float(double(config.get("velocity_dissipation", 0.0)));
    sw_max_velocity = float(double(config.get("max_velocity", 50.0)));
    sw_use_water_height_for_collision = bool(config.get("use_water_height_for_collision", false));
    sw_world_size = config.get("world_size_m", Vector2(10.0f, 10.0f));

    Ref<RDSamplerState> st;
    st.instantiate();
    st->set_min_filter(RenderingDevice::SAMPLER_FILTER_LINEAR);
    st->set_mag_filter(RenderingDevice::SAMPLER_FILTER_LINEAR);
    st->set_repeat_u(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
    st->set_repeat_v(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
    st->set_max_lod(0.0);
    sampler = rd->sampler_create(st);
    if (!sampler.is_valid())
        return "Could not create Grid2D sampler.";

    Color init_sc = (mode == MODE_SHALLOW_WATER) ? Color(sw_rest_height, 0, 0, -sw_rest_height) : Color(0, 0, 0, 0);
    for (int i = 0; i < 2; ++i) {
        scalar_img[i] = create_image_2d(rd, size, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT, init_sc);
        if (!scalar_img[i].is_valid())
            return "Could not allocate Grid2D scalar texture.";
        if (mode == MODE_GAS_2D) {
            vel_img[i] = create_image_2d(rd, size, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT, Color(0, 0, 0, 0));
            aux_img[i] = create_image_2d(rd, size, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT, Color(0, 0, 0, 0));
            if (!vel_img[i].is_valid() || !aux_img[i].is_valid())
                return "Could not allocate Grid2D gas textures.";
        } else if (mode == MODE_SHALLOW_WATER) {
            aux_img[i] = create_image_2d(rd, size, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT, Color(0, 0, 0, 0));
            if (!aux_img[i].is_valid())
                return "Could not allocate Grid2D shallow water aux textures.";
        }
    }
    rt_img = create_image_2d(rd, size, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT, Color(0.5f, 0.5f, 0.0f, 0.0f));
    if (!rt_img.is_valid())
        return "Could not allocate Grid2D render target.";
    if (rd == RenderingServer::get_singleton()->get_rendering_device()) {
        texture.instantiate();
        texture->set_texture_rd_rid(rt_img);
    }

    if (mode == MODE_SHALLOW_WATER) {
        String err;
        if (!(err = build_pass(rd, p_sw_collide, kSwCollideGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_sw_dist_overlap, kSwDistOverlapGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_sw_advect, kSwAdvectGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_sw_update_vel, kSwUpdateVelGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_sw_update_depth, kSwUpdateDepthGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_sw_extrap_render, kSwExtrapRenderHeightGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_sw_normals, kSwNormalsGLSL)).is_empty()) return err;
        for (int s = 0; s < 2; ++s) {
            TypedArray<RDUniform> uc;
            uc.append(img_uniform(0, scalar_img[s]));
            uc.append(img_uniform(1, aux_img[0]));
            p_sw_collide.sets[s] = rd->uniform_set_create(uc, p_sw_collide.shader, 0);

            TypedArray<RDUniform> ua;
            ua.append(samp_uniform(0, sampler, scalar_img[s]));
            ua.append(img_uniform(1, aux_img[0]));
            ua.append(img_uniform(2, scalar_img[1 - s]));
            p_sw_advect.sets[s] = rd->uniform_set_create(ua, p_sw_advect.shader, 0);

            TypedArray<RDUniform> ud;
            ud.append(img_uniform(0, scalar_img[s]));
            ud.append(img_uniform(1, aux_img[0]));
            ud.append(img_uniform(2, scalar_img[1 - s]));
            p_sw_dist_overlap.sets[s] = rd->uniform_set_create(ud, p_sw_dist_overlap.shader, 0);
            p_sw_update_vel.sets[s] = rd->uniform_set_create(ud, p_sw_update_vel.shader, 0);
            p_sw_update_depth.sets[s] = rd->uniform_set_create(ud, p_sw_update_depth.shader, 0);

            TypedArray<RDUniform> ue;
            ue.append(img_uniform(0, scalar_img[s]));
            ue.append(img_uniform(1, aux_img[0]));
            ue.append(img_uniform(2, aux_img[1]));
            p_sw_extrap_render.sets[s] = rd->uniform_set_create(ue, p_sw_extrap_render.shader, 0);
        }
        {
            TypedArray<RDUniform> un;
            un.append(img_uniform(0, aux_img[1]));
            un.append(img_uniform(1, rt_img));
            p_sw_normals.sets[0] = rd->uniform_set_create(un, p_sw_normals.shader, 0);
        }
        float init_drop_h = float(double(config.has("initial_drop_height_m")
            ? config["initial_drop_height_m"]
            : config.get("initial_drop_height", 0.0)));
        float init_drop_r = float(double(config.get("initial_drop_radius_uv", 0.0)));
        if (std::abs(init_drop_h) > 1e-4f && init_drop_r > 1e-4f) {
            Vector2 duv = config.get("initial_drop_uv", Vector2(0.5f, 0.5f));
            PackedByteArray sw_bytes, rt_bytes;
            int64_t total_px = int64_t(size.x) * int64_t(size.y);
            sw_bytes.resize(total_px * 8);
            rt_bytes.resize(total_px * 8);
            uint16_t *sw_dst = reinterpret_cast<uint16_t *>(sw_bytes.ptrw());
            uint16_t *rt_dst = reinterpret_cast<uint16_t *>(rt_bytes.ptrw());
            auto to_h = [](float v) -> uint16_t {
                uint32_t bits = 0;
                std::memcpy(&bits, &v, 4);
                return uint16_t(NBNativeVectorFieldGPU::float32_to_half(int64_t(bits)));
            };
            // Exact UE Grid2D_SW_Init: constant absolute height inside disk (dist < size_cells),
            // Depth = max(0, Height - BottomContour), BottomContour = -sw_rest_height.
            int cen_x = int(duv.x * float(size.x));
            int cen_y = int(duv.y * float(size.y));
            float size_cells = init_drop_r * float(std::max(size.x, size.y));
            float bottom = -sw_rest_height;
            std::vector<float> hgrid(size_t(total_px), 0.0f);
            for (int y = 0; y < size.y; ++y) {
                for (int x = 0; x < size.x; ++x) {
                    float dist = Vector2(float(x - cen_x), float(y - cen_y)).length();
                    float h = (dist < size_cells) ? init_drop_h : 0.0f;
                    hgrid[size_t(x + size.x * y)] = std::max(bottom, h);
                }
            }
            uint16_t zero_h = to_h(0.0f);
            uint16_t bot_h = to_h(bottom);
            for (int y = 0; y < size.y; ++y) {
                for (int x = 0; x < size.x; ++x) {
                    int idx = x + size.x * y;
                    float h = hgrid[size_t(idx)];
                    float depth = std::max(0.0f, h - bottom);
                    float hr = hgrid[size_t(std::min(x + 1, size.x - 1) + size.x * y)];
                    float hu = hgrid[size_t(x + size.x * std::min(y + 1, size.y - 1))];
                    Vector3 cr = Vector3(dx, 0.0f, hr - h).cross(Vector3(0.0f, dx, hu - h));
                    Vector3 nrm = cr.length() > 1e-6f ? cr.normalized() : Vector3(0.0f, 0.0f, 1.0f);
                    sw_dst[idx * 4 + 0] = to_h(depth);
                    sw_dst[idx * 4 + 1] = zero_h;
                    sw_dst[idx * 4 + 2] = zero_h;
                    sw_dst[idx * 4 + 3] = bot_h;
                    rt_dst[idx * 4 + 0] = to_h(nrm.x * 0.5f + 0.5f);
                    rt_dst[idx * 4 + 1] = to_h(nrm.y * 0.5f + 0.5f);
                    rt_dst[idx * 4 + 2] = to_h(h);
                    rt_dst[idx * 4 + 3] = zero_h;
                }
            }
            if (rd->texture_update(scalar_img[0], 0, sw_bytes) != OK ||
                rd->texture_update(scalar_img[1], 0, sw_bytes) != OK ||
                rd->texture_update(rt_img, 0, rt_bytes) != OK) {
                return "Failed to upload initial Shallow Water heightfield to GPU textures.";
            }
        }
        return "";
    }
    if (mode == MODE_FLIP_2D) {
        flip_world_w = std::max(0.1f, float(double(config.get("world_w", 10.24))));
        flip_world_h = std::max(0.1f, float(double(config.get("world_h", 5.12))));
        flip_ratio = std::clamp(float(double(config.get("flip_ratio", 0.85))), 0.0f, 1.0f);
        flip_gravity = float(double(config.get("gravity", 9.81)));
        flip_max_particles = std::clamp<int>(int(config.get("max_particles", 65536)), 64, 500000);
        flip_open_faces = int(config.get("open_faces", 0));
        float water_h_uv = std::clamp(float(double(config.get("water_height_uv", 0.0))), 0.0f, 0.95f);
        int init_burst = std::clamp<int>(int(config.get("init_burst_count", 0)), 0, flip_max_particles);

        PackedFloat32Array pinit;
        pinit.resize(flip_max_particles * 4);
        pinit.fill(0.0f);
        float *pptr = pinit.ptrw();
        flip_particle_count = 0;
        if (init_burst > 0) {
            Vector2 bmin_m = config.get("init_box_min_m", Vector2(2.62f, 0.22f));
            Vector2 bmax_m = config.get("init_box_max_m", Vector2(7.62f, 2.78f));
            Vector2 init_vel = config.get("init_vel", Vector2());
            float cell_x = flip_world_w / float(size.x);
            float cell_y = flip_world_h / float(size.y);
            bmin_m.x = std::clamp(bmin_m.x, cell_x * 2.05f, flip_world_w - cell_x * 2.05f);
            bmax_m.x = std::clamp(bmax_m.x, bmin_m.x + 0.01f, flip_world_w - cell_x * 2.05f);
            bmin_m.y = std::clamp(bmin_m.y, cell_y * 2.05f, flip_world_h - cell_y * 2.05f);
            bmax_m.y = std::clamp(bmax_m.y, bmin_m.y + 0.01f, flip_world_h - cell_y * 2.05f);
            // Exact UE RandomPointInBox: independent uniform (ux, uy) per particle (no grid rows / banding).
            uint32_t rng = 1337u;
            auto next_u = [&]() {
                rng = rng * 1664525u + 1013904223u;
                return float(rng & 0x00ffffffu) / float(0x01000000u);
            };
            for (int i = 0; i < init_burst && flip_particle_count < flip_max_particles; ++i) {
                float ux = next_u();
                float uy = next_u();
                int o = flip_particle_count * 4;
                pptr[o + 0] = bmin_m.x + ux * (bmax_m.x - bmin_m.x);
                pptr[o + 1] = bmin_m.y + uy * (bmax_m.y - bmin_m.y);
                pptr[o + 2] = init_vel.x;
                pptr[o + 3] = init_vel.y;
                ++flip_particle_count;
            }
        } else if (water_h_uv > 0.005f) {
            float cell_m_x = flip_world_w / float(size.x);
            float cell_m_y = flip_world_h / float(size.y);
            float max_y = water_h_uv * flip_world_h;
            for (int y = 1; y < size.y - 1 && flip_particle_count < flip_max_particles; ++y) {
                float yc = (float(y) + 0.5f) * cell_m_y;
                if (yc > max_y) break;
                for (int x = 1; x < size.x - 1 && flip_particle_count < flip_max_particles; ++x) {
                    for (int sy = 0; sy < 2; ++sy) {
                        for (int sx = 0; sx < 2; ++sx) {
                            if (flip_particle_count >= flip_max_particles) break;
                            int o = flip_particle_count * 4;
                            pinit.set(o + 0, (float(x) + 0.25f + 0.5f * float(sx)) * cell_m_x);
                            pinit.set(o + 1, (float(y) + 0.25f + 0.5f * float(sy)) * cell_m_y);
                            pinit.set(o + 2, 0.0f);
                            pinit.set(o + 3, 0.0f);
                            ++flip_particle_count;
                        }
                    }
                }
            }
        }
        flip_write_cursor = flip_particle_count % flip_max_particles;
        auto mk_ssbo = [&](RID buf_src, int64_t sz, const PackedByteArray &init_bytes = PackedByteArray()) {
            return init_bytes.is_empty() ? rd->storage_buffer_create(sz) : rd->storage_buffer_create(sz, init_bytes);
        };
        auto u_ssbo = [](int binding, RID rid) {
            Ref<RDUniform> u; u.instantiate();
            u->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
            u->set_binding(binding); u->add_id(rid);
            return u;
        };
        PackedByteArray pb = pinit.to_byte_array();
        flip_particle_buf = rd->storage_buffer_create(pb.size(), pb);
        int64_t cells = int64_t(size.x) * size.y;
        flip_p2g_accum_buf = mk_ssbo(RID(), cells * 16);
        flip_vel_buf[0] = mk_ssbo(RID(), cells * 16);
        flip_vel_buf[1] = mk_ssbo(RID(), cells * 16);
        flip_vel_old_buf = mk_ssbo(RID(), cells * 16);
        flip_press_buf[0] = mk_ssbo(RID(), cells * 8);
        flip_press_buf[1] = mk_ssbo(RID(), cells * 8);
        flip_surf_accum_buf = mk_ssbo(RID(), cells * 8);
        if (!flip_particle_buf.is_valid() || !flip_p2g_accum_buf.is_valid() ||
            !flip_vel_buf[0].is_valid() || !flip_vel_buf[1].is_valid() ||
            !flip_vel_old_buf.is_valid() || !flip_press_buf[0].is_valid() ||
            !flip_press_buf[1].is_valid() || !flip_surf_accum_buf.is_valid())
            return "Could not allocate Grid2D FLIP buffers.";

        String err;
        if (!(err = build_pass(rd, p_flip_p2g, kFlip2DP2GGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_flip_norm, kFlip2DNormGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_flip_extrap, kFlip2DExtrapGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_flip_div, kFlip2DDivGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_flip_press, kFlip2DPressGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_flip_proj, kFlip2DProjGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_flip_g2p, kFlip2DG2PGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_flip_splat, kFlip2DSplatGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_flip_publish, kFlip2DPublishGLSL)).is_empty()) return err;
        if (!(err = build_pass(rd, p_flip_pack, kFlip2DPackPosGLSL)).is_empty()) return err;

        int pos_rows = std::max(1, (flip_max_particles + 511) / 512);
        flip_pos_img = create_image_2d(rd, Vector2i(512, pos_rows), RenderingDevice::DATA_FORMAT_R32G32B32A32_SFLOAT, Color(0, 0, 0, 0));
        if (!flip_pos_img.is_valid())
            return "Could not allocate Grid2D FLIP particle position texture.";
        if (flip_pos_texture.is_null())
            flip_pos_texture.instantiate();
        flip_pos_texture->set_texture_rd_rid(flip_pos_img);

        {
            TypedArray<RDUniform> u; u.append(u_ssbo(0, flip_particle_buf)); u.append(u_ssbo(1, flip_p2g_accum_buf));
            p_flip_p2g.sets[0] = rd->uniform_set_create(u, p_flip_p2g.shader, 0);
        }
        {
            TypedArray<RDUniform> u; u.append(u_ssbo(0, flip_p2g_accum_buf)); u.append(u_ssbo(1, flip_vel_buf[0])); u.append(u_ssbo(2, flip_vel_old_buf));
            p_flip_norm.sets[0] = rd->uniform_set_create(u, p_flip_norm.shader, 0);
        }
        {
            TypedArray<RDUniform> u; u.append(u_ssbo(0, flip_particle_buf)); u.append(u_ssbo(1, flip_surf_accum_buf));
            p_flip_splat.sets[0] = rd->uniform_set_create(u, p_flip_splat.shader, 0);
        }
        {
            TypedArray<RDUniform> u; u.append(u_ssbo(0, flip_particle_buf)); u.append(img_uniform(1, flip_pos_img));
            p_flip_pack.sets[0] = rd->uniform_set_create(u, p_flip_pack.shader, 0);
        }
        for (int v = 0; v < 2; ++v) {
            TypedArray<RDUniform> ue; ue.append(u_ssbo(0, flip_vel_buf[v])); ue.append(u_ssbo(1, flip_vel_buf[1 - v]));
            p_flip_extrap.sets[v] = rd->uniform_set_create(ue, p_flip_extrap.shader, 0);

            TypedArray<RDUniform> ud; ud.append(u_ssbo(0, flip_vel_buf[v])); ud.append(u_ssbo(1, flip_press_buf[0]));
            p_flip_div.sets[v] = rd->uniform_set_create(ud, p_flip_div.shader, 0);

            TypedArray<RDUniform> ug; ug.append(u_ssbo(0, flip_particle_buf)); ug.append(u_ssbo(1, flip_vel_buf[v])); ug.append(u_ssbo(2, flip_vel_old_buf));
            p_flip_g2p.sets[v] = rd->uniform_set_create(ug, p_flip_g2p.shader, 0);

            TypedArray<RDUniform> upub; upub.append(u_ssbo(0, flip_surf_accum_buf)); upub.append(u_ssbo(1, flip_vel_buf[v])); upub.append(img_uniform(2, rt_img));
            p_flip_publish.sets[v] = rd->uniform_set_create(upub, p_flip_publish.shader, 0);

            for (int p = 0; p < 2; ++p) {
                TypedArray<RDUniform> upr; upr.append(u_ssbo(0, flip_vel_buf[v])); upr.append(u_ssbo(1, flip_press_buf[p])); upr.append(u_ssbo(2, flip_press_buf[1 - p]));
                p_flip_press.sets[v * 2 + p] = rd->uniform_set_create(upr, p_flip_press.shader, 0);

                TypedArray<RDUniform> upj; upj.append(u_ssbo(0, flip_vel_buf[v])); upj.append(u_ssbo(1, flip_press_buf[p])); upj.append(u_ssbo(2, flip_vel_buf[1 - v]));
                p_flip_proj.sets[v * 2 + p] = rd->uniform_set_create(upj, p_flip_proj.shader, 0);
            }
        }
        flip_vel_idx = flip_press_idx = 0;
        if (flip_particle_count > 0) {
            rd->buffer_clear(flip_surf_accum_buf, 0, cells * 8);
            rd->buffer_clear(flip_vel_buf[0], 0, cells * 16);
            int64_t l = rd->compute_list_begin();
            PackedByteArray spc; spc.resize(32);
            spc.encode_float(0, flip_world_w); spc.encode_float(4, flip_world_h); spc.encode_float(8, float(flip_particle_count)); spc.encode_float(12, 0.0f);
            spc.encode_s32(16, size.x); spc.encode_s32(20, size.y); spc.encode_s32(24, 0); spc.encode_s32(28, 0);
            rd->compute_list_bind_compute_pipeline(l, p_flip_splat.pipeline);
            rd->compute_list_bind_uniform_set(l, p_flip_splat.sets[0], 0);
            rd->compute_list_set_push_constant(l, spc, spc.size());
            rd->compute_list_dispatch(l, (flip_particle_count + 63) / 64, 1, 1);
            rd->compute_list_add_barrier(l);
            PackedByteArray ppc; ppc.resize(16);
            ppc.encode_s32(0, size.x); ppc.encode_s32(4, size.y); ppc.encode_s32(8, 0); ppc.encode_s32(12, 0);
            rd->compute_list_bind_compute_pipeline(l, p_flip_publish.pipeline);
            rd->compute_list_bind_uniform_set(l, p_flip_publish.sets[0], 0);
            rd->compute_list_set_push_constant(l, ppc, ppc.size());
            rd->compute_list_dispatch(l, (size.x + 7) / 8, (size.y + 7) / 8, 1);
            rd->compute_list_add_barrier(l);
            PackedByteArray kpc; kpc.resize(16);
            kpc.encode_s32(0, flip_particle_count); kpc.encode_s32(4, 0); kpc.encode_s32(8, 0); kpc.encode_s32(12, 0);
            rd->compute_list_bind_compute_pipeline(l, p_flip_pack.pipeline);
            rd->compute_list_bind_uniform_set(l, p_flip_pack.sets[0], 0);
            rd->compute_list_set_push_constant(l, kpc, kpc.size());
            rd->compute_list_dispatch(l, (flip_particle_count + 63) / 64, 1, 1);
            rd->compute_list_end();
        }
        return "";
    }

    String err;
    if (!(err = build_pass(rd, p_inject, kGasInjectGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_curl_vort, kGasCurlVortGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_advect_vel, kGasAdvectVelGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_divergence, kGasDivergenceGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_pressure, kGasPressureGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_project, kGasProjectGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_advect_scalar, kGasAdvectScalarGLSL)).is_empty()) return err;

    for (int v = 0; v < 2; ++v) {
        for (int s = 0; s < 2; ++s) {
            TypedArray<RDUniform> u;
            u.append(img_uniform(0, vel_img[v]));
            u.append(img_uniform(1, vel_img[1 - v]));
            u.append(img_uniform(2, scalar_img[s]));
            u.append(img_uniform(3, scalar_img[1 - s]));
            p_inject.sets[v * 2 + s] = rd->uniform_set_create(u, p_inject.shader, 0);

            TypedArray<RDUniform> ua;
            ua.append(samp_uniform(0, sampler, vel_img[v]));
            ua.append(samp_uniform(1, sampler, scalar_img[s]));
            ua.append(img_uniform(2, scalar_img[1 - s]));
            ua.append(img_uniform(3, rt_img));
            p_advect_scalar.sets[v * 2 + s] = rd->uniform_set_create(ua, p_advect_scalar.shader, 0);

            TypedArray<RDUniform> up;
            up.append(img_uniform(0, vel_img[v]));
            up.append(img_uniform(1, aux_img[s]));
            up.append(img_uniform(2, vel_img[1 - v]));
            p_project.sets[v * 2 + s] = rd->uniform_set_create(up, p_project.shader, 0);
        }
        TypedArray<RDUniform> uc;
        uc.append(img_uniform(0, vel_img[v]));
        uc.append(img_uniform(1, vel_img[1 - v]));
        p_curl_vort.sets[v] = rd->uniform_set_create(uc, p_curl_vort.shader, 0);

        TypedArray<RDUniform> uv;
        uv.append(samp_uniform(0, sampler, vel_img[v]));
        uv.append(img_uniform(1, vel_img[1 - v]));
        p_advect_vel.sets[v] = rd->uniform_set_create(uv, p_advect_vel.shader, 0);

        TypedArray<RDUniform> ud;
        ud.append(img_uniform(0, vel_img[v]));
        ud.append(img_uniform(1, aux_img[0]));
        p_divergence.sets[v] = rd->uniform_set_create(ud, p_divergence.shader, 0);

        TypedArray<RDUniform> upr;
        upr.append(img_uniform(0, aux_img[v]));
        upr.append(img_uniform(1, aux_img[1 - v]));
        p_pressure.sets[v] = rd->uniform_set_create(upr, p_pressure.shader, 0);
    }
    return "";
}

String Execution::step(RenderingDevice *rd, float dt, const Dictionary &impulse, bool local) {
    if (!rt_img.is_valid() || dt <= 0.0f)
        return "";
    int gx = (size.x + 7) / 8;
    int gy = (size.y + 7) / 8;
    int64_t list = rd->compute_list_begin();

    if (mode == MODE_SHALLOW_WATER) {
        Vector3 sph_pos(0.0f, 0.0f, 0.0f);
        Vector2 sph_vel(0.0f, 0.0f);
        float sph_rad = 0.0f;
        if (impulse.has("collider") && impulse["collider"].get_type() == Variant::DICTIONARY) {
            Dictionary col = impulse["collider"];
            sph_pos = col.get("pos_m", Vector3(0.0f, 0.0f, 0.0f));
            sph_vel = col.get("vel_m", Vector2(0.0f, 0.0f));
            sph_rad = float(double(col.get("radius_m", 0.0)));
        }
        // 1. Update Collisions (exact UE ParticleCollisionReader + BorderWidth=2)
        {
            PackedFloat32Array pc; pc.resize(12);
            pc.set(0, sph_pos.x); pc.set(1, sph_pos.y); pc.set(2, sph_pos.z); pc.set(3, sph_rad);
            pc.set(4, sph_vel.x); pc.set(5, sph_vel.y); pc.set(6, dx); pc.set(7, 0.8f);
            pc.set(8, sw_world_size.x); pc.set(9, sw_world_size.y); pc.set(10, 2.0f); pc.set(11, sw_use_water_height_for_collision ? 1.0f : 0.0f);
            PackedByteArray bytes = pc.to_byte_array();
            rd->compute_list_bind_compute_pipeline(list, p_sw_collide.pipeline);
            rd->compute_list_bind_uniform_set(list, p_sw_collide.sets[scalar_idx], 0);
            rd->compute_list_set_push_constant(list, bytes, bytes.size());
            rd->compute_list_dispatch(list, gx, gy, 1);
            rd->compute_list_add_barrier(list);
        }
        // 2. DistributeOverlapVolume (5x5 window, SimDt * 30)
        {
            PackedFloat32Array pc; pc.resize(4);
            pc.set(0, dt); pc.set(1, 20.0f); pc.set(2, 2.0f); pc.set(3, 1.0f);
            PackedByteArray bytes = pc.to_byte_array();
            rd->compute_list_bind_compute_pipeline(list, p_sw_dist_overlap.pipeline);
            rd->compute_list_bind_uniform_set(list, p_sw_dist_overlap.sets[scalar_idx], 0);
            rd->compute_list_set_push_constant(list, bytes, bytes.size());
            rd->compute_list_dispatch(list, gx, gy, 1);
            rd->compute_list_add_barrier(list);
            scalar_idx = 1 - scalar_idx;
        }
        // 2b. AdvectWater (staggered semi-Lagrangian advection of velocity + depth, matching UE)
        {
            PackedFloat32Array pc; pc.resize(4);
            pc.set(0, dt); pc.set(1, dx); pc.set(2, 0.0f); pc.set(3, 0.0f);
            PackedByteArray bytes = pc.to_byte_array();
            rd->compute_list_bind_compute_pipeline(list, p_sw_advect.pipeline);
            rd->compute_list_bind_uniform_set(list, p_sw_advect.sets[scalar_idx], 0);
            rd->compute_list_set_push_constant(list, bytes, bytes.size());
            rd->compute_list_dispatch(list, gx, gy, 1);
            rd->compute_list_add_barrier(list);
            scalar_idx = 1 - scalar_idx;
        }
        // 3. UpdateVelocity (MAC staggered faces + bottom friction + velocity dissipation)
        {
            PackedFloat32Array pc; pc.resize(8);
            pc.set(0, dt); pc.set(1, dx); pc.set(2, sw_gravity); pc.set(3, sw_friction);
            pc.set(4, sw_vel_dissipation); pc.set(5, sw_max_velocity); pc.set(6, 0.0f); pc.set(7, 0.0f);
            PackedByteArray bytes = pc.to_byte_array();
            rd->compute_list_bind_compute_pipeline(list, p_sw_update_vel.pipeline);
            rd->compute_list_bind_uniform_set(list, p_sw_update_vel.sets[scalar_idx], 0);
            rd->compute_list_set_push_constant(list, bytes, bytes.size());
            rd->compute_list_dispatch(list, gx, gy, 1);
            rd->compute_list_add_barrier(list);
            scalar_idx = 1 - scalar_idx;
        }
        // 4. UpdateDepthGrid (Upwind + DepthLimiter + collider interior depth)
        {
            PackedFloat32Array pc; pc.resize(8);
            pc.set(0, dt); pc.set(1, dx); pc.set(2, sw_gravity); pc.set(3, 20.0f);
            pc.set(4, 2.0f); pc.set(5, 0.1f); pc.set(6, 0.05f); pc.set(7, 0.0f);
            PackedByteArray bytes = pc.to_byte_array();
            rd->compute_list_bind_compute_pipeline(list, p_sw_update_depth.pipeline);
            rd->compute_list_bind_uniform_set(list, p_sw_update_depth.sets[scalar_idx], 0);
            rd->compute_list_set_push_constant(list, bytes, bytes.size());
            rd->compute_list_dispatch(list, gx, gy, 1);
            rd->compute_list_add_barrier(list);
            scalar_idx = 1 - scalar_idx;
        }
        // 4b. ExtrapolateRenderHeight into separate render buffer aux_img[1] (UE HalfWidth=2, Cutoff=0.5m, Method=1)
        {
            PackedFloat32Array pc; pc.resize(4);
            pc.set(0, 2.0f); pc.set(1, 0.50f); pc.set(2, 2.0f); pc.set(3, 1.0f);
            PackedByteArray bytes = pc.to_byte_array();
            rd->compute_list_bind_compute_pipeline(list, p_sw_extrap_render.pipeline);
            rd->compute_list_bind_uniform_set(list, p_sw_extrap_render.sets[scalar_idx], 0);
            rd->compute_list_set_push_constant(list, bytes, bytes.size());
            rd->compute_list_dispatch(list, gx, gy, 1);
            rd->compute_list_add_barrier(list);
        }
        // 5. ComputeNormals on extrapolated render heightfield -> rt_img
        {
            PackedFloat32Array pc; pc.resize(4);
            pc.set(0, dx); pc.set(1, 0.0f); pc.set(2, 0.0f); pc.set(3, 0.0f);
            PackedByteArray bytes = pc.to_byte_array();
            rd->compute_list_bind_compute_pipeline(list, p_sw_normals.pipeline);
            rd->compute_list_bind_uniform_set(list, p_sw_normals.sets[0], 0);
            rd->compute_list_set_push_constant(list, bytes, bytes.size());
            rd->compute_list_dispatch(list, gx, gy, 1);
            rd->compute_list_add_barrier(list);
        }
        rd->compute_list_end();
        if (local) {
            rd->submit();
            rd->sync();
        }
        return "";
    }

    if (mode == MODE_FLIP_2D) {
        rd->compute_list_end();
        int emit_cnt = std::clamp<int>(int(impulse.get("emit_count", 0)), 0, 16384);
        if (emit_cnt > 0 && flip_particle_buf.is_valid() && flip_max_particles > 0) {
            Vector2 euv = impulse.get("emit_uv", Vector2(0.5f, 0.39f));
            Vector2 center_m = impulse.has("emit_pos_m")
                                   ? Vector2(impulse["emit_pos_m"])
                                   : Vector2(euv.x * flip_world_w, euv.y * flip_world_h);
            float rad_m = impulse.has("emit_radius_m")
                              ? std::max(0.01f, float(double(impulse["emit_radius_m"])))
                              : std::max(0.01f, float(double(impulse.get("emit_radius_uv", 0.04))) * flip_world_w);
            Vector2 evel = impulse.get("emit_vel", Vector2(5.0f, 0.0f));
            float cell_x = flip_world_w / float(size.x);
            float cell_y = flip_world_h / float(size.y);
            PackedFloat32Array pnew;
            pnew.resize(emit_cnt * 4);
            float *np = pnew.ptrw();
            uint32_t seed = uint32_t(flip_write_cursor * 747796405u + 2891336453u);
            auto next_u = [&]() {
                seed = seed * 1664525u + 1013904223u;
                return float(seed & 0x00ffffffu) / float(0x01000000u);
            };
            for (int k = 0; k < emit_cnt; ++k) {
                // Exact UE RandomPointInSphere projected onto (X, 0, Z) with radius rad_m
                float phi = next_u() * 6.2831853f;
                float cos_t = next_u() * 2.0f - 1.0f;
                float sin_t = std::sqrt(std::max(0.0f, 1.0f - cos_t * cos_t));
                float r = std::cbrt(next_u()) * rad_m;
                Vector2 pm = center_m + Vector2(std::cos(phi) * sin_t * r, cos_t * r);
                np[k * 4 + 0] = std::clamp(pm.x, cell_x * 2.05f, flip_world_w - cell_x * 2.05f);
                np[k * 4 + 1] = std::clamp(pm.y, cell_y * 2.05f, flip_world_h - cell_y * 2.05f);
                np[k * 4 + 2] = evel.x;
                np[k * 4 + 3] = evel.y;
            }
            PackedByteArray pb = pnew.to_byte_array();
            int first = std::min(emit_cnt, flip_max_particles - flip_write_cursor);
            if (first > 0)
                rd->buffer_update(flip_particle_buf, uint32_t(flip_write_cursor * 16), uint32_t(first * 16), pb.slice(0, first * 16));
            int second = emit_cnt - first;
            if (second > 0)
                rd->buffer_update(flip_particle_buf, 0, uint32_t(second * 16), pb.slice(first * 16, emit_cnt * 16));
            flip_write_cursor = (flip_write_cursor + emit_cnt) % flip_max_particles;
            flip_particle_count = std::min(flip_max_particles, flip_particle_count + emit_cnt);
        }
        int64_t cells = int64_t(size.x) * size.y;
        rd->buffer_clear(flip_p2g_accum_buf, 0, cells * 16);
        rd->buffer_clear(flip_surf_accum_buf, 0, cells * 8);
        if (flip_particle_count <= 0) {
            if (local) { rd->submit(); rd->sync(); }
            return "";
        }
        float cell_dx = flip_world_h / float(size.y);
        int pg = (flip_particle_count + 63) / 64;
        Vector2 cuv = impulse.get("collider_uv", Vector2(-1.0f, -1.0f));
        float crad = float(double(impulse.get("collider_radius_uv", 0.0)));
        int64_t flist = rd->compute_list_begin();
        // 1. P2G
        {
            PackedByteArray pc; pc.resize(32);
            pc.encode_float(0, flip_world_w); pc.encode_float(4, flip_world_h); pc.encode_float(8, float(flip_particle_count)); pc.encode_float(12, 0.0f);
            pc.encode_s32(16, size.x); pc.encode_s32(20, size.y); pc.encode_s32(24, 0); pc.encode_s32(28, 0);
            rd->compute_list_bind_compute_pipeline(flist, p_flip_p2g.pipeline);
            rd->compute_list_bind_uniform_set(flist, p_flip_p2g.sets[0], 0);
            rd->compute_list_set_push_constant(flist, pc, pc.size());
            rd->compute_list_dispatch(flist, pg, 1, 1);
            rd->compute_list_add_barrier(flist);
        }
        // 2. Normalize + Gravity + Boundaries
        {
            PackedByteArray pc; pc.resize(48);
            pc.encode_float(0, -flip_gravity); pc.encode_float(4, dt); pc.encode_float(8, float(flip_open_faces)); pc.encode_float(12, crad);
            pc.encode_float(16, flip_world_w); pc.encode_float(20, flip_world_h); pc.encode_float(24, cuv.x); pc.encode_float(28, cuv.y);
            pc.encode_s32(32, size.x); pc.encode_s32(36, size.y); pc.encode_s32(40, 0); pc.encode_s32(44, 0);
            rd->compute_list_bind_compute_pipeline(flist, p_flip_norm.pipeline);
            rd->compute_list_bind_uniform_set(flist, p_flip_norm.sets[0], 0);
            rd->compute_list_set_push_constant(flist, pc, pc.size());
            rd->compute_list_dispatch(flist, gx, gy, 1);
            rd->compute_list_add_barrier(flist);
            flip_vel_idx = 0;
        }
        // 2b. Extrapolate velocity into Air before pressure solve (2 passes, matching UE)
        {
            PackedByteArray epc; epc.resize(16);
            epc.encode_s32(0, size.x); epc.encode_s32(4, size.y); epc.encode_s32(8, 0); epc.encode_s32(12, 0);
            rd->compute_list_bind_compute_pipeline(flist, p_flip_extrap.pipeline);
            for (int it = 0; it < 2; ++it) {
                rd->compute_list_bind_uniform_set(flist, p_flip_extrap.sets[flip_vel_idx], 0);
                rd->compute_list_set_push_constant(flist, epc, epc.size());
                rd->compute_list_dispatch(flist, gx, gy, 1);
                rd->compute_list_add_barrier(flist);
                flip_vel_idx = 1 - flip_vel_idx;
            }
        }
        // 3. Divergence
        {
            PackedByteArray pc; pc.resize(32);
            pc.encode_float(0, dt); pc.encode_float(4, cell_dx); pc.encode_float(8, 0.0f); pc.encode_float(12, 0.0f);
            pc.encode_s32(16, size.x); pc.encode_s32(20, size.y); pc.encode_s32(24, 0); pc.encode_s32(28, 0);
            rd->compute_list_bind_compute_pipeline(flist, p_flip_div.pipeline);
            rd->compute_list_bind_uniform_set(flist, p_flip_div.sets[flip_vel_idx], 0);
            rd->compute_list_set_push_constant(flist, pc, pc.size());
            rd->compute_list_dispatch(flist, gx, gy, 1);
            rd->compute_list_add_barrier(flist);
            flip_press_idx = 0;
        }
        // 4. Pressure SOR
        {
            PackedByteArray pc; pc.resize(32);
            pc.encode_float(0, dt); pc.encode_float(4, cell_dx); pc.encode_float(8, relaxation); pc.encode_float(12, 0.0f);
            pc.encode_s32(16, size.x); pc.encode_s32(20, size.y); pc.encode_s32(24, 0); pc.encode_s32(28, 0);
            rd->compute_list_bind_compute_pipeline(flist, p_flip_press.pipeline);
            for (int it = 0; it < pressure_iterations; ++it) {
                pc.encode_float(12, float(it));
                rd->compute_list_bind_uniform_set(flist, p_flip_press.sets[flip_vel_idx * 2 + flip_press_idx], 0);
                rd->compute_list_set_push_constant(flist, pc, pc.size());
                rd->compute_list_dispatch(flist, gx, gy, 1);
                rd->compute_list_add_barrier(flist);
                flip_press_idx = 1 - flip_press_idx;
            }
        }
        // 5. Project
        {
            PackedByteArray pc; pc.resize(32);
            pc.encode_float(0, dt); pc.encode_float(4, cell_dx); pc.encode_float(8, 0.0f); pc.encode_float(12, 0.0f);
            pc.encode_s32(16, size.x); pc.encode_s32(20, size.y); pc.encode_s32(24, 0); pc.encode_s32(28, 0);
            rd->compute_list_bind_compute_pipeline(flist, p_flip_proj.pipeline);
            rd->compute_list_bind_uniform_set(flist, p_flip_proj.sets[flip_vel_idx * 2 + flip_press_idx], 0);
            rd->compute_list_set_push_constant(flist, pc, pc.size());
            rd->compute_list_dispatch(flist, gx, gy, 1);
            rd->compute_list_add_barrier(flist);
            flip_vel_idx = 1 - flip_vel_idx;
        }
        // 5b. Extrapolate velocity into Air after projection (2 passes, matching UE)
        {
            PackedByteArray epc; epc.resize(16);
            epc.encode_s32(0, size.x); epc.encode_s32(4, size.y); epc.encode_s32(8, 0); epc.encode_s32(12, 0);
            rd->compute_list_bind_compute_pipeline(flist, p_flip_extrap.pipeline);
            for (int it = 0; it < 2; ++it) {
                rd->compute_list_bind_uniform_set(flist, p_flip_extrap.sets[flip_vel_idx], 0);
                rd->compute_list_set_push_constant(flist, epc, epc.size());
                rd->compute_list_dispatch(flist, gx, gy, 1);
                rd->compute_list_add_barrier(flist);
                flip_vel_idx = 1 - flip_vel_idx;
            }
        }
        // 6. G2P
        {
            PackedByteArray pc; pc.resize(48);
            pc.encode_float(0, flip_world_w); pc.encode_float(4, flip_world_h); pc.encode_float(8, dt); pc.encode_float(12, float(flip_particle_count));
            pc.encode_float(16, flip_ratio); pc.encode_float(20, crad); pc.encode_float(24, cuv.x); pc.encode_float(28, cuv.y);
            pc.encode_s32(32, size.x); pc.encode_s32(36, size.y); pc.encode_s32(40, 0); pc.encode_s32(44, 0);
            rd->compute_list_bind_compute_pipeline(flist, p_flip_g2p.pipeline);
            rd->compute_list_bind_uniform_set(flist, p_flip_g2p.sets[flip_vel_idx], 0);
            rd->compute_list_set_push_constant(flist, pc, pc.size());
            rd->compute_list_dispatch(flist, pg, 1, 1);
            rd->compute_list_add_barrier(flist);
        }
        // 7. Splat + Publish RT
        {
            PackedByteArray pc; pc.resize(32);
            pc.encode_float(0, flip_world_w); pc.encode_float(4, flip_world_h); pc.encode_float(8, float(flip_particle_count)); pc.encode_float(12, 0.0f);
            pc.encode_s32(16, size.x); pc.encode_s32(20, size.y); pc.encode_s32(24, 0); pc.encode_s32(28, 0);
            rd->compute_list_bind_compute_pipeline(flist, p_flip_splat.pipeline);
            rd->compute_list_bind_uniform_set(flist, p_flip_splat.sets[0], 0);
            rd->compute_list_set_push_constant(flist, pc, pc.size());
            rd->compute_list_dispatch(flist, pg, 1, 1);
            rd->compute_list_add_barrier(flist);

            PackedByteArray ppc; ppc.resize(16);
            ppc.encode_s32(0, size.x); ppc.encode_s32(4, size.y); ppc.encode_s32(8, 0); ppc.encode_s32(12, 0);
            rd->compute_list_bind_compute_pipeline(flist, p_flip_publish.pipeline);
            rd->compute_list_bind_uniform_set(flist, p_flip_publish.sets[flip_vel_idx], 0);
            rd->compute_list_set_push_constant(flist, ppc, ppc.size());
            rd->compute_list_dispatch(flist, gx, gy, 1);
            rd->compute_list_add_barrier(flist);

            PackedByteArray kpc; kpc.resize(16);
            kpc.encode_s32(0, flip_particle_count); kpc.encode_s32(4, 0); kpc.encode_s32(8, 0); kpc.encode_s32(12, 0);
            rd->compute_list_bind_compute_pipeline(flist, p_flip_pack.pipeline);
            rd->compute_list_bind_uniform_set(flist, p_flip_pack.sets[0], 0);
            rd->compute_list_set_push_constant(flist, kpc, kpc.size());
            rd->compute_list_dispatch(flist, pg, 1, 1);
        }
        rd->compute_list_end();
        if (local) { rd->submit(); rd->sync(); }
        return "";
    }

    // 1. Inject + Buoyancy
    {
        Vector2 pos = impulse.get("position_uv", Vector2(0.5f, 0.2f));
        float rad = float(double(impulse.get("radius_uv", 0.08)));
        float dens = float(double(impulse.get("density", 0.0)));
        float temp = float(double(impulse.get("temperature", 0.0)));
        Vector2 iv = impulse.get("velocity", Vector2(0.0f, 0.0f));
        PackedFloat32Array pc;
        pc.resize(12);
        pc.set(0, pos.x); pc.set(1, pos.y); pc.set(2, rad); pc.set(3, dt);
        pc.set(4, dens); pc.set(5, temp); pc.set(6, iv.x); pc.set(7, iv.y);
        pc.set(8, buoyancy_density); pc.set(9, buoyancy_temp); pc.set(10, dx); pc.set(11, vorticity);
        PackedByteArray bytes = pc.to_byte_array();
        rd->compute_list_bind_compute_pipeline(list, p_inject.pipeline);
        rd->compute_list_bind_uniform_set(list, p_inject.sets[vel_idx * 2 + scalar_idx], 0);
        rd->compute_list_set_push_constant(list, bytes, bytes.size());
        rd->compute_list_dispatch(list, gx, gy, 1);
        rd->compute_list_add_barrier(list);
        vel_idx = 1 - vel_idx;
        scalar_idx = 1 - scalar_idx;
    }
    // 2. Vorticity Confinement
    if (std::abs(vorticity) > 1e-6f) {
        PackedFloat32Array pc;
        pc.resize(4);
        pc.set(0, dt); pc.set(1, dx); pc.set(2, vorticity); pc.set(3, 0.0f);
        PackedByteArray bytes = pc.to_byte_array();
        rd->compute_list_bind_compute_pipeline(list, p_curl_vort.pipeline);
        rd->compute_list_bind_uniform_set(list, p_curl_vort.sets[vel_idx], 0);
        rd->compute_list_set_push_constant(list, bytes, bytes.size());
        rd->compute_list_dispatch(list, gx, gy, 1);
        rd->compute_list_add_barrier(list);
        vel_idx = 1 - vel_idx;
    }
    // 3. Advect Velocity
    {
        PackedFloat32Array pc;
        pc.resize(4);
        pc.set(0, dt); pc.set(1, dx); pc.set(2, velocity_dissipation); pc.set(3, 0.0f);
        PackedByteArray bytes = pc.to_byte_array();
        rd->compute_list_bind_compute_pipeline(list, p_advect_vel.pipeline);
        rd->compute_list_bind_uniform_set(list, p_advect_vel.sets[vel_idx], 0);
        rd->compute_list_set_push_constant(list, bytes, bytes.size());
        rd->compute_list_dispatch(list, gx, gy, 1);
        rd->compute_list_add_barrier(list);
        vel_idx = 1 - vel_idx;
    }
    // 4. Divergence
    {
        PackedFloat32Array pc;
        pc.resize(4);
        pc.set(0, dt); pc.set(1, dx); pc.set(2, 0.0f); pc.set(3, 0.0f);
        PackedByteArray bytes = pc.to_byte_array();
        rd->compute_list_bind_compute_pipeline(list, p_divergence.pipeline);
        rd->compute_list_bind_uniform_set(list, p_divergence.sets[vel_idx], 0);
        rd->compute_list_set_push_constant(list, bytes, bytes.size());
        rd->compute_list_dispatch(list, gx, gy, 1);
        rd->compute_list_add_barrier(list);
        aux_idx = 0;
    }
    // 5. Pressure Solve (Red-Black SOR)
    {
        PackedFloat32Array pc;
        pc.resize(4);
        pc.set(0, dt); pc.set(1, dx); pc.set(2, relaxation); pc.set(3, 0.0f);
        rd->compute_list_bind_compute_pipeline(list, p_pressure.pipeline);
        for (int it = 0; it < pressure_iterations; ++it) {
            pc.set(3, float(it));
            PackedByteArray bytes = pc.to_byte_array();
            rd->compute_list_bind_uniform_set(list, p_pressure.sets[aux_idx], 0);
            rd->compute_list_set_push_constant(list, bytes, bytes.size());
            rd->compute_list_dispatch(list, gx, gy, 1);
            rd->compute_list_add_barrier(list);
            aux_idx = 1 - aux_idx;
        }
    }
    // 6. Project Pressure
    {
        PackedFloat32Array pc;
        pc.resize(4);
        pc.set(0, dt); pc.set(1, dx); pc.set(2, 0.0f); pc.set(3, 0.0f);
        PackedByteArray bytes = pc.to_byte_array();
        rd->compute_list_bind_compute_pipeline(list, p_project.pipeline);
        rd->compute_list_bind_uniform_set(list, p_project.sets[vel_idx * 2 + aux_idx], 0);
        rd->compute_list_set_push_constant(list, bytes, bytes.size());
        rd->compute_list_dispatch(list, gx, gy, 1);
        rd->compute_list_add_barrier(list);
        vel_idx = 1 - vel_idx;
    }
    // 7. Advect Scalars + Publish RGBA16F RT
    {
        PackedFloat32Array pc;
        pc.resize(4);
        pc.set(0, dt); pc.set(1, dx); pc.set(2, density_dissipation); pc.set(3, temperature_dissipation);
        PackedByteArray bytes = pc.to_byte_array();
        rd->compute_list_bind_compute_pipeline(list, p_advect_scalar.pipeline);
        rd->compute_list_bind_uniform_set(list, p_advect_scalar.sets[vel_idx * 2 + scalar_idx], 0);
        rd->compute_list_set_push_constant(list, bytes, bytes.size());
        rd->compute_list_dispatch(list, gx, gy, 1);
        rd->compute_list_add_barrier(list);
        scalar_idx = 1 - scalar_idx;
    }

    rd->compute_list_end();
    if (local) {
        rd->submit();
        rd->sync();
    }
    return "";
}

PackedFloat32Array Execution::snapshot(RenderingDevice *rd) const {
    PackedFloat32Array out;
    if (!rt_img.is_valid())
        return out;
    PackedByteArray raw = rd->texture_get_data(rt_img, 0);
    // Decode RGBA16F half-floats to float32
    int count = raw.size() / 2;
    out.resize(count);
    const uint16_t *src = reinterpret_cast<const uint16_t *>(raw.ptr());
    for (int i = 0; i < count; ++i) {
        uint16_t h = src[i];
        uint32_t s = uint32_t(h & 0x8000u) << 16;
        uint32_t e = (h >> 10) & 0x1Fu;
        uint32_t m = h & 0x03FFu;
        uint32_t f = 0;
        if (e == 0) {
            if (m != 0) {
                e = 113;
                while ((m & 0x0400u) == 0) { m <<= 1; --e; }
                m &= 0x03FFu;
                f = s | (e << 23) | (m << 13);
            } else {
                f = s;
            }
        } else if (e == 31) {
            f = s | 0x7F800000u | (m << 13);
        } else {
            f = s | ((e + 112) << 23) | (m << 13);
        }
        float val;
        std::memcpy(&val, &f, 4);
        out.set(i, val);
    }
    return out;
}

void Execution::clear(RenderingDevice *rd) {
    if (!rd)
        return;
    free_pass(rd, p_inject);
    free_pass(rd, p_curl_vort);
    free_pass(rd, p_advect_vel);
    free_pass(rd, p_divergence);
    free_pass(rd, p_pressure);
    free_pass(rd, p_project);
    free_pass(rd, p_advect_scalar);
    free_pass(rd, p_publish);
    free_pass(rd, p_sw_step);
    free_pass(rd, p_sw_impulse);
    free_pass(rd, p_sw_publish);
    free_pass(rd, p_sw_collide);
    free_pass(rd, p_sw_dist_overlap);
    free_pass(rd, p_sw_advect);
    free_pass(rd, p_sw_update_vel);
    free_pass(rd, p_sw_update_depth);
    free_pass(rd, p_sw_extrap_render);
    free_pass(rd, p_sw_normals);
    for (Pass *p : {&p_flip_p2g, &p_flip_norm, &p_flip_extrap, &p_flip_div, &p_flip_press, &p_flip_proj, &p_flip_g2p, &p_flip_splat, &p_flip_publish, &p_flip_pack})
        free_pass(rd, *p);
    for (RID *r : {&flip_particle_buf, &flip_p2g_accum_buf, &flip_vel_buf[0], &flip_vel_buf[1], &flip_vel_old_buf, &flip_press_buf[0], &flip_press_buf[1], &flip_surf_accum_buf}) {
        if (r->is_valid()) { rd->free_rid(*r); *r = RID(); }
    }
    if (flip_pos_texture.is_valid())
        flip_pos_texture->set_texture_rd_rid(RID());
    if (flip_pos_img.is_valid()) { rd->free_rid(flip_pos_img); flip_pos_img = RID(); }
    flip_particle_count = flip_max_particles = flip_write_cursor = flip_vel_idx = flip_press_idx = 0;
    if (texture.is_valid())
        texture->set_texture_rd_rid(RID());
    if (rt_img.is_valid()) { rd->free_rid(rt_img); rt_img = RID(); }
    for (int i = 0; i < 2; ++i) {
        if (vel_img[i].is_valid()) { rd->free_rid(vel_img[i]); vel_img[i] = RID(); }
        if (scalar_img[i].is_valid()) { rd->free_rid(scalar_img[i]); scalar_img[i] = RID(); }
        if (aux_img[i].is_valid()) { rd->free_rid(aux_img[i]); aux_img[i] = RID(); }
    }
    if (sampler.is_valid()) { rd->free_rid(sampler); sampler = RID(); }
    vel_idx = scalar_idx = aux_idx = 0;
}

} // namespace godot::nbgrid2d

namespace godot {
namespace {
void render_call_2d(const Callable &call, bool wait) {
    RenderingServer *rs = RenderingServer::get_singleton();
    if (rs->is_on_render_thread()) {
        call.call();
        return;
    }
    rs->call_on_render_thread(call);
    if (wait)
        rs->force_sync();
}
} // namespace

void NBNativeGrid2D::_bind_methods() {
    ClassDB::bind_method(D_METHOD("initialize", "config", "local_device"), &NBNativeGrid2D::initialize, DEFVAL(false));
    ClassDB::bind_method(D_METHOD("step", "dt", "impulse"), &NBNativeGrid2D::step, DEFVAL(Dictionary()));
    ClassDB::bind_method(D_METHOD("get_texture"), &NBNativeGrid2D::get_texture);
    ClassDB::bind_method(D_METHOD("get_particle_texture"), &NBNativeGrid2D::get_particle_texture);
    ClassDB::bind_method(D_METHOD("get_active_particle_count"), &NBNativeGrid2D::get_active_particle_count);
    ClassDB::bind_method(D_METHOD("snapshot"), &NBNativeGrid2D::snapshot);
    ClassDB::bind_method(D_METHOD("dispose"), &NBNativeGrid2D::dispose);
}

NBNativeGrid2D::~NBNativeGrid2D() {
    dispose();
}

void NBNativeGrid2D::prepare(Ref<NBNativeGrid2D> job, Dictionary config, Dictionary receipt) {
    auto *rd = RenderingServer::get_singleton()->get_rendering_device();
    receipt["error"] = job->execution.initialize(rd, config);
}

String NBNativeGrid2D::initialize(const Dictionary &config, bool local_device) {
    dispose();
    use_render_thread = !local_device;
    if (local_device) {
        local_rd = RenderingServer::get_singleton()->create_local_rendering_device();
        if (!local_rd)
            return "Could not create local RenderingDevice for Grid2D.";
        return execution.initialize(local_rd, config);
    }
    Dictionary receipt;
    render_call_2d(callable_mp_static(&NBNativeGrid2D::prepare)
                       .bind(Ref<NBNativeGrid2D>(this), config, receipt),
                   true);
    return receipt.get("error", "Render thread did not initialize Grid2D.");
}

void NBNativeGrid2D::advance(Ref<NBNativeGrid2D> job, float dt, Dictionary impulse) {
    String err = job->execution.step(RenderingServer::get_singleton()->get_rendering_device(), dt, impulse, false);
    ERR_FAIL_COND_MSG(!err.is_empty(), err);
}

void NBNativeGrid2D::step(float dt, const Dictionary &impulse) {
    if (!use_render_thread && local_rd) {
        execution.step(local_rd, dt, impulse, true);
        return;
    }
    render_call_2d(callable_mp_static(&NBNativeGrid2D::advance)
                       .bind(Ref<NBNativeGrid2D>(this), dt, impulse),
                   false);
}

Ref<Texture2DRD> NBNativeGrid2D::get_texture() const {
    return execution.get_texture();
}

Ref<Texture2DRD> NBNativeGrid2D::get_particle_texture() const {
    return execution.get_particle_texture();
}

int NBNativeGrid2D::get_active_particle_count() const {
    return execution.get_active_particle_count();
}

void NBNativeGrid2D::read(Ref<NBNativeGrid2D> job, Dictionary receipt) {
    receipt["data"] = job->execution.snapshot(RenderingServer::get_singleton()->get_rendering_device());
}

PackedFloat32Array NBNativeGrid2D::snapshot() {
    if (!use_render_thread && local_rd)
        return execution.snapshot(local_rd);
    Dictionary receipt;
    render_call_2d(callable_mp_static(&NBNativeGrid2D::read)
                       .bind(Ref<NBNativeGrid2D>(this), receipt),
                   true);
    return receipt.get("data", PackedFloat32Array());
}

void NBNativeGrid2D::release_execution(uint64_t address) {
    auto *state = reinterpret_cast<nbgrid2d::Execution *>(static_cast<uintptr_t>(address));
    state->clear(RenderingServer::get_singleton()->get_rendering_device());
}

void NBNativeGrid2D::dispose() {
    if (!use_render_thread && local_rd) {
        execution.clear(local_rd);
        memdelete(local_rd);
        local_rd = nullptr;
        return;
    }
    if (use_render_thread && RenderingServer::get_singleton()) {
        use_render_thread = false;
        render_call_2d(callable_mp_static(&NBNativeGrid2D::release_execution)
                           .bind(uint64_t(reinterpret_cast<uintptr_t>(&execution))),
                       true);
    }
}
} // namespace godot
