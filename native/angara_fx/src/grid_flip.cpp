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
#include <cmath>

namespace godot::nbflip {

namespace {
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

const char *kP2GGLSL = R"GLSL(
#version 450
layout(local_size_x=64,local_size_y=1,local_size_z=1) in;
struct Particle { vec4 pos_m; vec4 vel_p; };
layout(set=0,binding=0,std430) readonly buffer Particles { Particle p[]; } parts;
layout(set=0,binding=1,std430) buffer Accum { int a[]; } accum; // 4 ints/cell: vx,vy,vz,w (fixed-point * 4096)
layout(push_constant,std430) uniform Push {
    vec4 bmin_cnt;   // xyz=bounds_min, w=particle_count
    vec4 bmax_dt;    // xyz=bounds_max, w=dt
    ivec4 gsize;     // xyz=grid_size, w=0
} pc;
void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= uint(pc.bmin_cnt.w)) return;
    vec3 pos = parts.p[idx].pos_m.xyz;
    vec3 vel = parts.p[idx].vel_p.xyz;
    vec3 uvw = clamp((pos - pc.bmin_cnt.xyz) / max(pc.bmax_dt.xyz - pc.bmin_cnt.xyz, vec3(1e-5)), vec3(0.0), vec3(0.9999));
    vec3 gp = uvw * vec3(pc.gsize.xyz) - 0.5;
    ivec3 base = ivec3(floor(gp));
    vec3 f = gp - vec3(base);
    ivec3 sz = pc.gsize.xyz;
    const float SCALE = 4096.0;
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
                if (pc.gsize.w!=0) w=1.0;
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
layout(set=0,binding=0,std430) readonly buffer Accum { int a[]; } accum;
layout(set=0,binding=1,std430) writeonly buffer VelOut { vec4 v[]; } vel_out;
layout(set=0,binding=2,std430) writeonly buffer VelOld { vec4 v[]; } vel_old;
layout(set=0,binding=3,rgba16f) uniform writeonly image3D surf_img;
layout(set=0,binding=4,std430) readonly buffer Colliders {
    vec4 bmin_cnt;
    vec4 bmax_pad;
    vec4 pos_rad[8];
    vec4 ext_type[8];
    vec4 vel[8];
} cols;
layout(set=0,binding=5,std430) readonly buffer MeshSDF { vec4 s[]; } mesh_sdf;
layout(push_constant,std430) uniform Push {
    vec4 grav_dt;   // xyz=gravity, w=dt
    ivec4 gsize;    // xyz=grid_size, w=0
} pc;
void main() {
    ivec3 sz = pc.gsize.xyz;
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz))) return;
    int cell = p.x + sz.x * (p.y + sz.y * p.z);
    int b = cell * 4;
    float w = float(accum.a[b + 3]) / 4096.0;
    bool wall = (p.x == 0 || p.x == sz.x - 1 || p.y == 0 || p.z == 0 || p.z == sz.z - 1);
    bool open=false;
    if(pc.gsize.w!=0) {
        int width=pc.gsize.w>>6, faces=pc.gsize.w&63;
        int face=-1;
        // Corner precedence follows Niagara XYZ, which corresponds to Godot -Z, X, Y.
        if(p.z<width) face=4;
        if(p.z>=sz.z-width) face=5;
        if(p.x<width) face=0;
        if(p.x>=sz.x-width) face=1;
        if(p.y<width) face=2;
        if(p.y>=sz.y-width) face=3;
        open=face>=0 && (faces&(1<<face))!=0;
        wall=face>=0 && !open;
    }
    vec3 v = vec3(0.0);
    float ctype = 2.0; // Air
    int ncol = int(cols.bmin_cnt.w);
    bool in_collider = false;
    vec3 solid_vel = vec3(0.0);
    if (!wall && ncol > 0) {
        vec3 wpos = mix(cols.bmin_cnt.xyz, cols.bmax_pad.xyz, (vec3(p) + 0.5) / vec3(sz));
        for (int ci = 0; ci < ncol; ++ci) {
            if (cols.ext_type[ci].w < 0.5) {
                if (length(wpos - cols.pos_rad[ci].xyz) <= cols.pos_rad[ci].w) {
                    in_collider = true;
                    solid_vel = cols.vel[ci].xyz;
                }
            } else {
                vec3 d = abs(wpos - cols.pos_rad[ci].xyz) - cols.ext_type[ci].xyz;
                if (max(d.x, max(d.y, d.z)) <= 0.0) {
                    in_collider = true;
                    solid_vel = cols.vel[ci].xyz;
                }
            }
        }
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
    if (ctype != 0.0) vel_old.v[cell] = vec4(0.0, 0.0, 0.0, ctype);
    imageStore(surf_img, p, vec4(ctype == 0.0 ? min(w, 1.0) : 0.0, v));
}
)GLSL";

const char *kExtrapolateGLSL = R"GLSL(
#version 450
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=0,binding=0,std430) readonly buffer VelIn { vec4 v[]; } vin;
layout(set=0,binding=1,std430) writeonly buffer VelOut { vec4 v[]; } vout;
layout(set=0,binding=2,std430) writeonly buffer StartVelocity { vec4 v[]; } initial;
layout(push_constant,std430) uniform Push { ivec4 gsize; } pc;
void main() {
    ivec3 sz = pc.gsize.xyz;
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz))) return;
    int cell = p.x + sz.x * (p.y + sz.y * p.z);
    vec4 cur = vin.v[cell];
    if(pc.gsize.w!=0) {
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
    if (ctype > 0.5) { // Solid or Air (Dirichlet p=0)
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
        // qt == 2.0 (air): contributes p=0, keeps divisor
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

// The domain and obstacle velocities are constant over all pressure iterations of one step.
const char *kWallRhsGLSL = R"GLSL(#version 450
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=0,binding=0,std430) readonly buffer Velocity { vec4 v[]; };
layout(set=0,binding=1,std430) readonly buffer Pressure { vec2 p[]; };
layout(set=0,binding=2,std430) writeonly buffer Stencil { vec2 coeff[]; };
layout(set=0,binding=3,rgba16f) uniform readonly image3D surface;
layout(push_constant,std430) uniform Params { vec4 step; ivec4 grid; } pc;
void main() {
    ivec3 q=ivec3(gl_GlobalInvocationID),size=pc.grid.xyz;
    if(any(greaterThanEqual(q,size))) return;
    int cell=q.x+size.x*(q.y+size.y*q.z);
    if(v[cell].w!=0.0) {coeff[cell]=vec2(0);return;}
    int stride[3]=int[3](1,size.x,size.x*size.y);
    int divisor=6;
    float flux=0.0;
    for(int axis=0;axis<3;++axis) for(int side=-1;side<=1;side+=2) {
        int n=cell+side*stride[axis];
        if(v[n].w==1.0) {
            ivec3 s=q; s[axis]+=side;
            flux+=float(side)*(v[cell][axis]-imageLoad(surface,s)[axis+1]);
            --divisor;
        }
    }
    float rhs=(flux-pc.step.y*p[cell].x)*pc.step.y/pc.step.x;
    coeff[cell]=divisor>0 ? vec2(rhs,1.0/float(divisor)) : vec2(0);
}
)GLSL";

const char *kCheckerboardGLSL = R"GLSL(#version 450
layout(local_size_x=8,local_size_y=4,local_size_z=2) in;
layout(set=0,binding=0,std430) buffer Pressure { vec2 p[]; };
layout(set=0,binding=1,std430) readonly buffer Stencil { vec2 coeff[]; };
layout(push_constant,std430) uniform Params { vec4 step; ivec4 grid; } pc;
void main() {
    ivec3 q=ivec3(gl_GlobalInvocationID),size=pc.grid.xyz;
    q.x=2*q.x+((q.y+q.z+int(pc.step.w))&1);
    if(any(greaterThanEqual(q,size))) return;
    int cell=q.x+size.x*(q.y+size.y*q.z);
    vec2 c=coeff[cell];
    // All fluid cells have a border voxel. All six neighbours are of the opposite parity.
    if(c.y==0.0) return;
    int slice=size.x*size.y;
    float neighbors=p[cell+1].y+p[cell-1].y+p[cell+size.x].y+p[cell-size.x].y+p[cell+slice].y+p[cell-slice].y;
    p[cell].y=mix(p[cell].y,(neighbors+c.x)*c.y,pc.step.z);
}
)GLSL";

const char *kProjectGLSL = R"GLSL(
#version 450
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=0,binding=0,std430) readonly buffer VelIn { vec4 v[]; } vin;
layout(set=0,binding=1,std430) readonly buffer PressIn { vec2 p[]; } pin;
layout(set=0,binding=2,std430) writeonly buffer VelOut { vec4 v[]; } vout;
layout(set=0,binding=3,rgba16f) uniform readonly image3D surface;
layout(push_constant,std430) uniform Push {
    vec4 params; // x=dt, y=dx, z=0, w=0
    ivec4 gsize;
} pc;
float rdp(ivec3 q, ivec3 sz) {
    if (any(lessThan(q, ivec3(0))) || any(greaterThanEqual(q, sz))) return 0.0;
    return pin.p[q.x + sz.x * (q.y + sz.y * q.z)].y;
}
void main() {
    ivec3 sz = pc.gsize.xyz;
    ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
    if (any(greaterThanEqual(p, sz))) return;
    int cell = p.x + sz.x * (p.y + sz.y * p.z);
    vec4 v = vin.v[cell];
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
layout(set=0,binding=0,std430) buffer Particles { Particle p[]; } parts;
layout(set=0,binding=1,std430) readonly buffer VelNew { vec4 v[]; } vnew;
layout(set=0,binding=2,std430) readonly buffer VelOld { vec4 v[]; } vold;
layout(push_constant,std430) uniform Push {
    vec4 bmin_cnt;    // xyz=bounds_min, w=particle_count
    vec4 bmax_dt;     // xyz=bounds_max, w=dt
    vec4 flip_pad;    // x=flip_ratio, yzw=0
    ivec4 gsize;      // xyz=grid_size, w=0
} pc;
void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= uint(pc.bmin_cnt.w)) return;
    vec3 pos = parts.p[idx].pos_m.xyz;
    vec3 vel = parts.p[idx].vel_p.xyz;
    vec3 ext = max(pc.bmax_dt.xyz - pc.bmin_cnt.xyz, vec3(1e-5));
    vec3 uvw = clamp((pos - pc.bmin_cnt.xyz) / ext, vec3(0.0), vec3(0.9999));
    vec3 gp = uvw * vec3(pc.gsize.xyz) - 0.5;
    ivec3 base = ivec3(floor(gp));
    vec3 f = gp - vec3(base);
    ivec3 sz = pc.gsize.xyz;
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
    bool neighbor_mode=pc.gsize.w!=0;
    vec3 flip_v = vel + (pic_v - old_v) + pc.flip_pad.yzw;
    vel = mix(pic_v, flip_v, clamp(pc.flip_pad.x, 0.0, 1.0));
    if(neighbor_mode) {
        ivec3 here=clamp(ivec3(floor(uvw*vec3(sz))),ivec3(0),sz-1);
        vec3 candidate=pos+pic_v*pc.bmax_dt.w;
        ivec3 next=clamp(ivec3(floor((candidate-pc.bmin_cnt.xyz)/ext*vec3(sz))),ivec3(0),sz-1);
        if(vnew.v[here.x+sz.x*(here.y+sz.y*here.z)].w==2.0 || any(lessThan(pos,pc.bmin_cnt.xyz)) || any(greaterThan(pos,pc.bmax_dt.xyz))) {
            vel=parts.p[idx].vel_p.xyz+pc.flip_pad.yzw;
            pos+=vel*pc.bmax_dt.w;
        } else if(vnew.v[next.x+sz.x*(next.y+sz.y*next.z)].w!=1.0) pos=candidate;
        else vel=vec3(0);
        parts.p[idx].pos_m.xyz=pos;
        parts.p[idx].vel_p.xyz=vel;
        return;
    }
    pos += vel * pc.bmax_dt.w;
    // Domain box collision with slight margin
    vec3 cell_sz = ext / vec3(sz);
    vec3 lo = pc.bmin_cnt.xyz + cell_sz;
    vec3 hi = pc.bmax_dt.xyz - cell_sz;
    for (int a = 0; a < 3; ++a) {
        if (pos[a] < lo[a]) { pos[a] = lo[a]; if (vel[a] < 0.0) vel[a] = 0.0; }
        if (pos[a] > hi[a]) { pos[a] = hi[a]; if (vel[a] > 0.0) vel[a] = 0.0; }
    }
    parts.p[idx].pos_m.xyz = pos;
    parts.p[idx].vel_p.xyz = vel;
}
)GLSL";
} // namespace

PackedStringArray flip_kernel_sources() {
    PackedStringArray sources=surface_kernel_sources();
    for (auto *code : {kP2GGLSL,kNormalizeGLSL,kExtrapolateGLSL,kDivergenceGLSL,kPressureGLSL,kWallRhsGLSL,kCheckerboardGLSL,kProjectGLSL,kG2PGLSL})
        sources.append(code);
    return sources;
}

String Execution::build_pass(RenderingDevice *rd, Pass &pass, const String &glsl) {
    Ref<RDShaderSPIRV> spirv=packaged_kernel(glsl);
    if (spirv.is_null()) {
        Ref<RDShaderSource> src;
        src.instantiate();
        src->set_stage_source(RenderingDevice::SHADER_STAGE_COMPUTE, glsl);
        spirv=rd->shader_compile_spirv_from_source(src);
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
    return "";
}

void Execution::free_pass(RenderingDevice *rd, Pass &pass) {
    for (int i = 0; i < 4; ++i) {
        if (pass.sets[i].is_valid()) { rd->free_rid(pass.sets[i]); pass.sets[i] = RID(); }
    }
    if (pass.pipeline.is_valid()) { rd->free_rid(pass.pipeline); pass.pipeline = RID(); }
    if (pass.shader.is_valid()) { rd->free_rid(pass.shader); pass.shader = RID(); }
}

String Execution::initialize(RenderingDevice *rd, const Dictionary &config, const PackedFloat32Array &initial_particles) {
    clear(rd);
    grid_size = Vector3i(std::clamp<int>(int(config.get("nx", 32)), 4, 256),
                         std::clamp<int>(int(config.get("ny", 32)), 4, 256),
                         std::clamp<int>(int(config.get("nz", 32)), 4, 256));
    bounds_min = config.get("bounds_min", Vector3(0.0f, 0.0f, 0.0f));
    bounds_max = config.get("bounds_max", Vector3(3.2f, 3.2f, 3.2f));
    gravity = config.get("gravity", Vector3(0.0f, -9.81f, 0.0f));
    pressure_iterations = std::clamp<int>(int(config.get("pressure_iterations", 16)), 1, 512);
    extrapolate_iterations = std::clamp<int>(int(config.get("extrapolate_iterations", 2)), 0, 8);
    flip_ratio = std::clamp(float(double(config.get("flip_ratio", 0.95))), 0.0f, 1.0f);
    relaxation = std::clamp(float(double(config.get("relaxation", 0.9))), 0.0f, 1.0f);
    neighbor_transfer = config.get("neighbor_grid_transfer",false);
    boundary_width = config.get("boundary_width",2);
    open_faces = config.get("open_faces",8);
    if(neighbor_transfer && (boundary_width<1 || 2*int64_t(boundary_width)>=std::min({grid_size.x,grid_size.y,grid_size.z}) || open_faces<0 || open_faces>63))
        return "Invalid FLIP domain border width or open face mask.";

    if (initial_particles.size()%6) return "FLIP particles require six floats per record.";
    particle_count = initial_particles.size() / 6;
    max_particles = std::clamp<int>(int(config.get("max_particles", std::max(particle_count, 65536))),
                                    std::max(particle_count, 1), 1000000);
    write_cursor = (max_particles > 0) ? (particle_count % max_particles) : 0;

    PackedFloat32Array packed;
    packed.resize(max_particles * 8);
    packed.fill(0.0f);
    for (int i = 0; i < particle_count; ++i) {
        packed.set(i * 8 + 0, initial_particles[i * 6 + 0]);
        packed.set(i * 8 + 1, initial_particles[i * 6 + 1]);
        packed.set(i * 8 + 2, initial_particles[i * 6 + 2]);
        packed.set(i * 8 + 3, 1.0f);
        packed.set(i * 8 + 4, initial_particles[i * 6 + 3]);
        packed.set(i * 8 + 5, initial_particles[i * 6 + 4]);
        packed.set(i * 8 + 6, initial_particles[i * 6 + 5]);
        packed.set(i * 8 + 7, 0.0f);
    }
    PackedByteArray pbytes = packed.to_byte_array();
    particle_buf = rd->storage_buffer_create(pbytes.size(), pbytes);
    int64_t cells = int64_t(grid_size.x) * grid_size.y * grid_size.z;
    p2g_accum_buf = rd->storage_buffer_create(cells * 16);
    vel_buf[0] = rd->storage_buffer_create(cells * 16);
    vel_buf[1] = rd->storage_buffer_create(cells * 16);
    vel_old_buf = rd->storage_buffer_create(cells * 16);
    press_buf[0] = rd->storage_buffer_create(cells * 8);
    press_buf[1] = rd->storage_buffer_create(cells * 8);
    PackedByteArray col_init;
    col_init.resize(26 * 16);
    col_init.fill(0);
    collider_buf = rd->storage_buffer_create(col_init.size(), col_init);
    colliders_dirty = true;
    PackedFloat32Array sdf_init;
    sdf_init.resize(cells * 4);
    for (int64_t ci = 0; ci < cells; ++ci) {
        sdf_init.set(ci * 4 + 0, 0.0f);
        sdf_init.set(ci * 4 + 1, 0.0f);
        sdf_init.set(ci * 4 + 2, 0.0f);
        sdf_init.set(ci * 4 + 3, 1e6f);
    }
    PackedByteArray sdf_bytes = sdf_init.to_byte_array();
    mesh_sdf_buf = rd->storage_buffer_create(sdf_bytes.size(), sdf_bytes);
    mesh_sdf_dirty = false;
    if (!particle_buf.is_valid() || !p2g_accum_buf.is_valid() || !vel_buf[0].is_valid() ||
        !vel_buf[1].is_valid() || !vel_old_buf.is_valid() || !press_buf[0].is_valid() ||
        !press_buf[1].is_valid() || !collider_buf.is_valid() || !mesh_sdf_buf.is_valid())
        return "Could not allocate FLIP GPU storage buffers.";

    Ref<RDTextureFormat> tf;
    tf.instantiate();
    tf->set_texture_type(RenderingDevice::TEXTURE_TYPE_3D);
    tf->set_format(RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);
    tf->set_width(grid_size.x);
    tf->set_height(grid_size.y);
    tf->set_depth(grid_size.z);
    tf->set_usage_bits(RenderingDevice::TEXTURE_USAGE_STORAGE_BIT | RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
                       RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT);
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
    if (!(err = build_pass(rd, p_p2g, kP2GGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_normalize, kNormalizeGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_extrapolate, kExtrapolateGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_divergence, kDivergenceGLSL)).is_empty()) return err;
    if (!neighbor_transfer && !(err = build_pass(rd, p_pressure, kPressureGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_project, kProjectGLSL)).is_empty()) return err;
    if (!(err = build_pass(rd, p_g2p, kG2PGLSL)).is_empty()) return err;
    if(neighbor_transfer) {
        if (!(err=build_pass(rd,p_wall_rhs,kWallRhsGLSL)).is_empty()) return err;
        if (!(err=build_pass(rd,p_checkerboard,kCheckerboardGLSL)).is_empty()) return err;
        TypedArray<RDUniform> bindings;
        bindings.append(ssbo_uniform(0,press_buf[0])); bindings.append(ssbo_uniform(1,press_buf[1]));
        p_checkerboard.sets[0]=rd->uniform_set_create(bindings,p_checkerboard.shader,0);
        if(!p_checkerboard.sets[0].is_valid()) return "Could not bind FLIP pressure stencil.";
    }

    {
        TypedArray<RDUniform> u;
        u.append(ssbo_uniform(0, particle_buf));
        u.append(ssbo_uniform(1, p2g_accum_buf));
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
        p_normalize.sets[0] = rd->uniform_set_create(u, p_normalize.shader, 0);
    }
    for (int v = 0; v < 2; ++v) {
        TypedArray<RDUniform> ue;
        ue.append(ssbo_uniform(0, vel_buf[v]));
        ue.append(ssbo_uniform(1, vel_buf[1 - v]));
        ue.append(ssbo_uniform(2, vel_old_buf));
        p_extrapolate.sets[v] = rd->uniform_set_create(ue, p_extrapolate.shader, 0);

        TypedArray<RDUniform> ud;
        ud.append(ssbo_uniform(0, vel_buf[v]));
        ud.append(ssbo_uniform(1, press_buf[0]));
        p_divergence.sets[v] = rd->uniform_set_create(ud, p_divergence.shader, 0);
        if(neighbor_transfer) {
            ud.append(ssbo_uniform(2,press_buf[1]));
            ud.append(img_uniform(3,surface_img));
            p_wall_rhs.sets[v]=rd->uniform_set_create(ud,p_wall_rhs.shader,0);
            if(!p_wall_rhs.sets[v].is_valid()) return "Could not bind FLIP pressure boundary conditions.";
        }

        TypedArray<RDUniform> ug;
        ug.append(ssbo_uniform(0, particle_buf));
        ug.append(ssbo_uniform(1, vel_buf[v]));
        ug.append(ssbo_uniform(2, vel_old_buf));
        p_g2p.sets[v] = rd->uniform_set_create(ug, p_g2p.shader, 0);

        for (int p = 0; p < 2; ++p) {
            if(!neighbor_transfer) {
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
            upj.append(img_uniform(3,surface_img));
            p_project.sets[v * 2 + p] = rd->uniform_set_create(upj, p_project.shader, 0);
        }
    }
    if (config.has("surface_sdf")) {
        if (config["surface_sdf"].get_type()!=Variant::DICTIONARY) return "Expected a surface_sdf dictionary.";
        return initialize_sdf(rd,config["surface_sdf"]);
    }
    return "";
}

String Execution::step(RenderingDevice *rd, float dt, bool local) {
    if (!particle_buf.is_valid() || dt <= 0.0f)
        return "";
    if (colliders_dirty && collider_buf.is_valid()) {
        PackedFloat32Array cdata;
        cdata.resize(26 * 4);
        cdata.fill(0.0f);
        int n = std::min<int>(pending_colliders.size(), 8);
        int written = 0;
        for (int i = 0; i < n; ++i) {
            if (pending_colliders[i].get_type() != Variant::DICTIONARY) continue;
            Dictionary c = pending_colliders[i];
            Vector3 pos = c.get("position", Vector3());
            String ctype = String(c.get("type", "sphere")).to_lower();
            float rad = float(double(c.get("radius", 0.5)));
            Vector3 ext = c.get("extents", Vector3(0.5f, 0.5f, 0.5f));
            Vector3 vel = c.get("velocity", Vector3());
            int p_off = (2 + written) * 4;
            int e_off = (10 + written) * 4;
            int v_off = (18 + written) * 4;
            cdata.set(p_off + 0, pos.x); cdata.set(p_off + 1, pos.y); cdata.set(p_off + 2, pos.z); cdata.set(p_off + 3, rad);
            cdata.set(e_off + 0, ext.x); cdata.set(e_off + 1, ext.y); cdata.set(e_off + 2, ext.z); cdata.set(e_off + 3, ctype == "box" ? 1.0f : 0.0f);
            cdata.set(v_off + 0, vel.x); cdata.set(v_off + 1, vel.y); cdata.set(v_off + 2, vel.z); cdata.set(v_off + 3, 0.0f);
            ++written;
        }
        cdata.set(0, bounds_min.x); cdata.set(1, bounds_min.y); cdata.set(2, bounds_min.z); cdata.set(3, float(written));
        cdata.set(4, bounds_max.x); cdata.set(5, bounds_max.y); cdata.set(6, bounds_max.z); cdata.set(7, 0.0f);
        PackedByteArray cb = cdata.to_byte_array();
        rd->buffer_update(collider_buf, 0, cb.size(), cb);
        colliders_dirty = false;
    }
    if (mesh_sdf_dirty && mesh_sdf_buf.is_valid() && !pending_mesh_sdf.is_empty()) {
        PackedByteArray sb = pending_mesh_sdf.to_byte_array();
        rd->buffer_update(mesh_sdf_buf, 0, sb.size(), sb);
        mesh_sdf_dirty = false;
    }
    int64_t cells = int64_t(grid_size.x) * grid_size.y * grid_size.z;
    rd->buffer_clear(p2g_accum_buf, 0, cells * 16);
    clear_sdf_raster(rd);
    if (particle_count <= 0) {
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
    float dx = (bounds_max.x - bounds_min.x) / float(grid_size.x);

    int64_t list = rd->compute_list_begin();
    auto extrapolate = [&](int mode,int iterations) {
        PackedByteArray pc;
        pc.resize(16);
        pc.encode_s32(0,grid_size.x); pc.encode_s32(4,grid_size.y);
        pc.encode_s32(8,grid_size.z); pc.encode_s32(12,mode);
        rd->compute_list_bind_compute_pipeline(list,p_extrapolate.pipeline);
        rd->compute_list_set_push_constant(list,pc,pc.size());
        for(int i=0;i<iterations;++i) {
            rd->compute_list_bind_uniform_set(list,p_extrapolate.sets[vel_idx],0);
            rd->compute_list_dispatch(list,gx,gy,gz);
            rd->compute_list_add_barrier(list);
            vel_idx=1-vel_idx;
        }
    };

    // 1. P2G
    {
        PackedByteArray pc;
        pc.resize(48);
        pc.encode_float(0, bounds_min.x); pc.encode_float(4, bounds_min.y); pc.encode_float(8, bounds_min.z); pc.encode_float(12, float(particle_count));
        pc.encode_float(16, bounds_max.x); pc.encode_float(20, bounds_max.y); pc.encode_float(24, bounds_max.z); pc.encode_float(28, dt);
        pc.encode_s32(32, grid_size.x); pc.encode_s32(36, grid_size.y); pc.encode_s32(40, grid_size.z); pc.encode_s32(44, neighbor_transfer);
        rd->compute_list_bind_compute_pipeline(list, p_p2g.pipeline);
        rd->compute_list_bind_uniform_set(list, p_p2g.sets[0], 0);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        rd->compute_list_dispatch(list, pg, 1, 1);
        rd->compute_list_add_barrier(list);
    }
    // 2. Normalize + Gravity + Boundary
    {
        PackedByteArray pc;
        pc.resize(32);
        pc.encode_float(0, gravity.x); pc.encode_float(4, gravity.y); pc.encode_float(8, gravity.z); pc.encode_float(12, dt);
        pc.encode_s32(16, grid_size.x); pc.encode_s32(20, grid_size.y); pc.encode_s32(24, grid_size.z); pc.encode_s32(28, neighbor_transfer ? boundary_width*64+open_faces : 0);
        rd->compute_list_bind_compute_pipeline(list, p_normalize.pipeline);
        rd->compute_list_bind_uniform_set(list, p_normalize.sets[0], 0);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        rd->compute_list_dispatch(list, gx, gy, gz);
        rd->compute_list_add_barrier(list);
        vel_idx = 0;
    }
    // 3. Divergence
    if(neighbor_transfer) extrapolate(1,1);
    {
        PackedByteArray pc;
        pc.resize(32);
        pc.encode_float(0, dt); pc.encode_float(4, dx); pc.encode_float(8, 0.0f); pc.encode_float(12, 0.0f);
        pc.encode_s32(16, grid_size.x); pc.encode_s32(20, grid_size.y); pc.encode_s32(24, grid_size.z); pc.encode_s32(28, neighbor_transfer);
        rd->compute_list_bind_compute_pipeline(list, p_divergence.pipeline);
        rd->compute_list_bind_uniform_set(list, p_divergence.sets[vel_idx], 0);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        rd->compute_list_dispatch(list, gx, gy, gz);
        rd->compute_list_add_barrier(list);
        press_idx = 0;
    }
    // 4. Free-surface pressure projection.
    if(neighbor_transfer) {
        PackedByteArray pc; pc.resize(32); pc.fill(0);
        pc.encode_float(0,dt); pc.encode_float(4,dx); pc.encode_float(8,std::min(1.99999f,1.f+relaxation));
        pc.encode_s32(16,grid_size.x); pc.encode_s32(20,grid_size.y); pc.encode_s32(24,grid_size.z);
        rd->compute_list_bind_compute_pipeline(list,p_wall_rhs.pipeline);
        rd->compute_list_bind_uniform_set(list,p_wall_rhs.sets[vel_idx],0);
        rd->compute_list_set_push_constant(list,pc,pc.size());
        rd->compute_list_dispatch(list,gx,gy,gz); rd->compute_list_add_barrier(list);
        rd->compute_list_bind_compute_pipeline(list,p_checkerboard.pipeline);
        rd->compute_list_bind_uniform_set(list,p_checkerboard.sets[0],0);
        for(int i=0;i<pressure_iterations;++i) {
            pc.encode_float(12,float((i+grid_size.z-1)&1));
            rd->compute_list_set_push_constant(list,pc,pc.size());
            rd->compute_list_dispatch(list,(grid_size.x+15)/16,gy,(grid_size.z+1)/2);
            rd->compute_list_add_barrier(list);
        }
    } else {
        PackedByteArray pc;
        pc.resize(32);
        pc.encode_float(0, dt); pc.encode_float(4, dx); pc.encode_float(8, relaxation); pc.encode_float(12, 0.0f);
        pc.encode_s32(16, grid_size.x); pc.encode_s32(20, grid_size.y); pc.encode_s32(24, grid_size.z); pc.encode_s32(28, neighbor_transfer);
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
    // 5. Project Pressure
    {
        PackedByteArray pc;
        pc.resize(32);
        pc.encode_float(0, dt); pc.encode_float(4, dx); pc.encode_float(8, 0.0f); pc.encode_float(12, 0.0f);
        pc.encode_s32(16, grid_size.x); pc.encode_s32(20, grid_size.y); pc.encode_s32(24, grid_size.z); pc.encode_s32(28, neighbor_transfer);
        rd->compute_list_bind_compute_pipeline(list, p_project.pipeline);
        rd->compute_list_bind_uniform_set(list, p_project.sets[vel_idx * 2 + press_idx], 0);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        rd->compute_list_dispatch(list, gx, gy, gz);
        rd->compute_list_add_barrier(list);
        vel_idx = 1 - vel_idx;
    }
    // 6. Velocity Extrapolation into Air Band
    if(neighbor_transfer) extrapolate(2,1);
    else if(extrapolate_iterations>0) extrapolate(0,extrapolate_iterations);
    // 7. G2P (PIC/FLIP blend + advect + clamp)
    {
        PackedByteArray pc;
        pc.resize(64);
        pc.encode_float(0, bounds_min.x); pc.encode_float(4, bounds_min.y); pc.encode_float(8, bounds_min.z); pc.encode_float(12, float(particle_count));
        pc.encode_float(16, bounds_max.x); pc.encode_float(20, bounds_max.y); pc.encode_float(24, bounds_max.z); pc.encode_float(28, dt);
        Vector3 acceleration=neighbor_transfer ? gravity*dt : Vector3();
        pc.encode_float(32, flip_ratio); pc.encode_float(36,acceleration.x); pc.encode_float(40,acceleration.y); pc.encode_float(44,acceleration.z);
        pc.encode_s32(48, grid_size.x); pc.encode_s32(52, grid_size.y); pc.encode_s32(56, grid_size.z); pc.encode_s32(60, neighbor_transfer);
        rd->compute_list_bind_compute_pipeline(list, p_g2p.pipeline);
        rd->compute_list_bind_uniform_set(list, p_g2p.sets[vel_idx], 0);
        rd->compute_list_set_push_constant(list, pc, pc.size());
        rd->compute_list_dispatch(list, pg, 1, 1);
        rd->compute_list_add_barrier(list);
    }

    draw_sdf(rd,list);
    rd->compute_list_end();
    if (local) {
        rd->submit();
        rd->sync();
    }
    return "";
}

void Execution::emit_particles(RenderingDevice *rd, const PackedFloat32Array &particles) {
    if (!rd || !particle_buf.is_valid() || max_particles <= 0 || particles.size() < 6 || (particles.size() % 6) != 0)
        return;
    int n = particles.size() / 6;
    int src_offset = 0;
    if (n > max_particles) {
        src_offset = n - max_particles;
        n = max_particles;
    }
    PackedFloat32Array packed;
    packed.resize(n * 8);
    for (int i = 0; i < n; ++i) {
        const int si = (src_offset + i) * 6;
        packed.set(i * 8 + 0, particles[si + 0]);
        packed.set(i * 8 + 1, particles[si + 1]);
        packed.set(i * 8 + 2, particles[si + 2]);
        packed.set(i * 8 + 3, 1.0f);
        packed.set(i * 8 + 4, particles[si + 3]);
        packed.set(i * 8 + 5, particles[si + 4]);
        packed.set(i * 8 + 6, particles[si + 5]);
        packed.set(i * 8 + 7, 0.0f);
    }
    PackedByteArray bytes = packed.to_byte_array();
    const int first = std::min(n, max_particles - write_cursor);
    if (first > 0)
        rd->buffer_update(particle_buf, write_cursor * 32, first * 32, bytes.slice(0, first * 32));
    const int second = n - first;
    if (second > 0)
        rd->buffer_update(particle_buf, 0, second * 32, bytes.slice(first * 32, n * 32));
    write_cursor = (write_cursor + n) % max_particles;
    particle_count = std::min(max_particles, particle_count + n);
}

PackedFloat32Array Execution::read_particles(RenderingDevice *rd) const {
    PackedFloat32Array out;
    if (!particle_buf.is_valid() || particle_count <= 0)
        return out;
    PackedFloat32Array raw = rd->buffer_get_data(particle_buf).to_float32_array();
    if (raw.size() < particle_count * 8)
        return out;
    out.resize(particle_count * 6);
    for (int i = 0; i < particle_count; ++i) {
        out.set(i * 6 + 0, raw[i * 8 + 0]);
        out.set(i * 6 + 1, raw[i * 8 + 1]);
        out.set(i * 6 + 2, raw[i * 8 + 2]);
        out.set(i * 6 + 3, raw[i * 8 + 4]);
        out.set(i * 6 + 4, raw[i * 8 + 5]);
        out.set(i * 6 + 5, raw[i * 8 + 6]);
    }
    return out;
}

void Execution::clear(RenderingDevice *rd) {
    if (!rd)
        return;
    release_sdf(rd);
    free_pass(rd, p_p2g);
    free_pass(rd, p_normalize);
    free_pass(rd, p_extrapolate);
    free_pass(rd, p_divergence);
    free_pass(rd, p_pressure);
    free_pass(rd, p_wall_rhs);
    free_pass(rd, p_checkerboard);
    free_pass(rd, p_project);
    free_pass(rd, p_g2p);
    if (surface_tex.is_valid())
        surface_tex->set_texture_rd_rid(RID());
    if (surface_img.is_valid()) { rd->free_rid(surface_img); surface_img = RID(); }
    for (RID *r : {&particle_buf, &p2g_accum_buf, &vel_buf[0], &vel_buf[1], &vel_old_buf, &press_buf[0], &press_buf[1], &collider_buf, &mesh_sdf_buf}) {
        if (r->is_valid()) { rd->free_rid(*r); *r = RID(); }
    }
    particle_count = 0;
    max_particles = 0;
    write_cursor = 0;
    vel_idx = press_idx = 0;
}

} // namespace godot::nbflip

namespace godot {
namespace {
void render_call_flip(const Callable &call, bool wait) {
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

void NBNativeFLIPFluid::_bind_methods() {
    ClassDB::bind_method(D_METHOD("initialize", "config", "initial_particles", "local_device"),
                         &NBNativeFLIPFluid::initialize, DEFVAL(false));
    ClassDB::bind_method(D_METHOD("emit_particles", "particles"), &NBNativeFLIPFluid::emit_particles);
    ClassDB::bind_method(D_METHOD("get_particle_count"), &NBNativeFLIPFluid::get_particle_count);
    ClassDB::bind_method(D_METHOD("get_grid_size"), &NBNativeFLIPFluid::get_grid_size);
    ClassDB::bind_method(D_METHOD("set_colliders", "colliders"), &NBNativeFLIPFluid::set_colliders);
    ClassDB::bind_method(D_METHOD("set_mesh_colliders", "mesh_entries"), &NBNativeFLIPFluid::set_mesh_colliders);
    ClassDB::bind_method(D_METHOD("step", "dt"), &NBNativeFLIPFluid::step);
    ClassDB::bind_method(D_METHOD("read_particles"), &NBNativeFLIPFluid::read_particles);
    ClassDB::bind_method(D_METHOD("extract_surface_mesh", "iso_level"), &NBNativeFLIPFluid::extract_surface_mesh, DEFVAL(0.25f));
    ClassDB::bind_method(D_METHOD("get_surface_texture"), &NBNativeFLIPFluid::get_surface_texture);
    ClassDB::bind_method(D_METHOD("get_surface_sdf_texture"), &NBNativeFLIPFluid::get_surface_sdf_texture);
    ClassDB::bind_static_method("NBNativeFLIPFluid", D_METHOD("get_default_surface_shader_code"),
                                &NBNativeFLIPFluid::get_default_surface_shader_code);
    ClassDB::bind_method(D_METHOD("dispose"), &NBNativeFLIPFluid::dispose);
}

NBNativeFLIPFluid::~NBNativeFLIPFluid() {
    dispose();
}

void NBNativeFLIPFluid::prepare(Ref<NBNativeFLIPFluid> job, Dictionary config, PackedFloat32Array particles, Dictionary receipt) {
    auto *rd=RenderingServer::get_singleton()->get_rendering_device();
    receipt["error"] = rd ? job->execution.initialize(rd,config,particles) : String("FLIP requires a RenderingDevice.");
}

String NBNativeFLIPFluid::initialize(const Dictionary &config, const PackedFloat32Array &initial_particles, bool local_device) {
    dispose();
    use_render_thread = !local_device;
    int init_cnt = initial_particles.size() / 6;
    host_particle_count = init_cnt;
    host_max_particles = std::clamp<int>(int(config.get("max_particles", std::max(init_cnt, 65536))),
                                         std::max(init_cnt, 1), 1000000);
    host_grid_size = Vector3i(std::clamp<int>(int(config.get("nx", 32)), 4, 256),
                              std::clamp<int>(int(config.get("ny", 32)), 4, 256),
                              std::clamp<int>(int(config.get("nz", 32)), 4, 256));
    if (local_device) {
        local_rd = RenderingServer::get_singleton()->create_local_rendering_device();
        if (!local_rd)
            return "Could not create local RenderingDevice for FLIP.";
        String err=execution.initialize(local_rd, config, initial_particles);
        if(!err.is_empty()) dispose();
        return err;
    }
    Dictionary receipt;
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::prepare)
                         .bind(Ref<NBNativeFLIPFluid>(this), config, initial_particles, receipt),
                     true);
    String err=receipt.get("error", "Render thread did not initialize FLIP.");
    if(!err.is_empty()) dispose();
    return err;
}

void NBNativeFLIPFluid::append_particles(Ref<NBNativeFLIPFluid> job, PackedFloat32Array particles) {
    if (RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device())
        job->execution.emit_particles(rd, particles);
}

void NBNativeFLIPFluid::emit_particles(const PackedFloat32Array &particles) {
    if (particles.size() < 6 || (particles.size() % 6) != 0)
        return;
    int n = particles.size() / 6;
    host_particle_count = std::min(std::max(host_max_particles, 1), host_particle_count + n);
    if (!use_render_thread && local_rd) {
        execution.emit_particles(local_rd, particles);
        return;
    }
    render_call_flip(callable_mp_static(&NBNativeFLIPFluid::append_particles)
                         .bind(Ref<NBNativeFLIPFluid>(this), particles),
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
    if (!use_render_thread && local_rd) {
        execution.clear(local_rd);
        memdelete(local_rd);
        local_rd = nullptr;
        return;
    }
    if (use_render_thread && RenderingServer::get_singleton()) {
        use_render_thread = false;
        // A destructor cannot acquire another Ref to itself. Keep the execution
        // alive until all queued simulation steps and this release have completed.
        render_call_flip(callable_mp_static(&NBNativeFLIPFluid::release_execution)
                             .bind(uint64_t(reinterpret_cast<uintptr_t>(&execution))), true);
    }
}
} // namespace godot
