#include "niagara_subsystems.h"
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_texture_view.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace godot {

namespace {
uint16_t float_to_half(float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000u;
    int32_t exp = int32_t((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = x & 0x7FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return uint16_t(sign);
        mant = (mant | 0x800000u) >> (1 - exp);
        return uint16_t(sign | ((mant + 0x1000u) >> 13));
    }
    if (exp >= 31) return uint16_t(sign | 0x7C00u);
    return uint16_t(sign | (uint32_t(exp) << 10) | ((mant + 0x1000u) >> 13));
}
} // namespace

// ============================================================================
// NBNativeVolumeSequence (Sparse Volume Texture / OpenVDB GPU Player)
// ============================================================================

NBNativeVolumeSequence::~NBNativeVolumeSequence() {
    release_gpu();
}

void NBNativeVolumeSequence::release_gpu() {
    if (tex_rd.is_valid()) {
        tex_rd->set_texture_rd_rid(RID());
        tex_rd.unref();
    }
    RenderingServer *rs = RenderingServer::get_singleton();
    RenderingDevice *rd = rs ? rs->get_rendering_device() : nullptr;
    if (rd && gpu_tex.is_valid()) {
        rd->free_rid(gpu_tex);
    }
    gpu_tex = RID();
    gpu_size = Vector3i();
    current_frame = -1;
}

bool NBNativeVolumeSequence::ensure_gpu_texture(const Vector3i &sz) {
    if (sz.x < 1 || sz.y < 1 || sz.z < 1)
        return false;
    RenderingServer *rs = RenderingServer::get_singleton();
    RenderingDevice *rd = rs ? rs->get_rendering_device() : nullptr;
    if (!rd)
        return false;
    if (gpu_tex.is_valid() && gpu_size == sz)
        return true;
    release_gpu();
    Ref<RDTextureFormat> tf;
    tf.instantiate();
    tf->set_texture_type(RenderingDevice::TEXTURE_TYPE_3D);
    tf->set_format(RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);
    tf->set_width(sz.x);
    tf->set_height(sz.y);
    tf->set_depth(sz.z);
    tf->set_usage_bits(RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
                       RenderingDevice::TEXTURE_USAGE_CAN_UPDATE_BIT |
                       RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT);
    Ref<RDTextureView> view;
    view.instantiate();
    gpu_tex = rd->texture_create(tf, view);
    if (!gpu_tex.is_valid())
        return false;
    gpu_size = sz;
    tex_rd.instantiate();
    tex_rd->set_texture_rd_rid(gpu_tex);
    return true;
}

bool NBNativeVolumeSequence::add_dense_frame(const Vector3i &size, const PackedFloat32Array &rgba_floats,
                                             const Vector3 &bounds_min, const Vector3 &bounds_max) {
    if (size.x < 1 || size.y < 1 || size.z < 1)
        return false;
    int64_t voxels = int64_t(size.x) * size.y * size.z;
    if (rgba_floats.size() < voxels * 4)
        return false;
    VolumeFrame vf;
    vf.size = size;
    vf.bounds_min = bounds_min;
    vf.bounds_max = bounds_max;
    vf.rgba16f_bytes.resize(voxels * 8);
    uint16_t *dst = reinterpret_cast<uint16_t *>(vf.rgba16f_bytes.ptrw());
    const float *src = rgba_floats.ptr();
    for (int64_t i = 0; i < voxels * 4; ++i)
        dst[i] = float_to_half(src[i]);
    frames.push_back(std::move(vf));
    return true;
}

bool NBNativeVolumeSequence::add_sparse_frame(const Vector3i &size, int tile_size, const Array &tiles,
                                              const Vector3 &bounds_min, const Vector3 &bounds_max) {
    if (size.x < 1 || size.y < 1 || size.z < 1 || tile_size < 1)
        return false;
    int64_t voxels = int64_t(size.x) * size.y * size.z;
    VolumeFrame vf;
    vf.size = size;
    vf.bounds_min = bounds_min;
    vf.bounds_max = bounds_max;
    vf.rgba16f_bytes.resize(voxels * 8);
    std::memset(vf.rgba16f_bytes.ptrw(), 0, size_t(voxels * 8));
    uint16_t *dst = reinterpret_cast<uint16_t *>(vf.rgba16f_bytes.ptrw());
    int64_t tile_vox = int64_t(tile_size) * tile_size * tile_size;
    for (int ti = 0; ti < tiles.size(); ++ti) {
        Dictionary tile = tiles[ti];
        Vector3i orig = tile.get("origin", Vector3i());
        PackedFloat32Array data = tile.get("data", PackedFloat32Array());
        if (data.size() < tile_vox * 4)
            continue;
        const float *src = data.ptr();
        for (int lz = 0; lz < tile_size; ++lz) {
            int gz = orig.z + lz;
            if (gz < 0 || gz >= size.z) continue;
            for (int ly = 0; ly < tile_size; ++ly) {
                int gy = orig.y + ly;
                if (gy < 0 || gy >= size.y) continue;
                for (int lx = 0; lx < tile_size; ++lx) {
                    int gx = orig.x + lx;
                    if (gx < 0 || gx >= size.x) continue;
                    int64_t s_idx = ((int64_t(lz) * tile_size + ly) * tile_size + lx) * 4;
                    int64_t d_idx = ((int64_t(gz) * size.y + gy) * size.x + gx) * 4;
                    for (int c = 0; c < 4; ++c)
                        dst[d_idx + c] = float_to_half(src[s_idx + c]);
                }
            }
        }
    }
    frames.push_back(std::move(vf));
    return true;
}

Dictionary NBNativeVolumeSequence::get_frame_bounds(int index) const {
    Dictionary out;
    if (index < 0 || index >= int(frames.size()))
        return out;
    out["min"] = frames[index].bounds_min;
    out["max"] = frames[index].bounds_max;
    out["size"] = frames[index].size;
    return out;
}

bool NBNativeVolumeSequence::upload_frame(int index) {
    if (index < 0 || index >= int(frames.size()))
        return false;
    if (index == current_frame && gpu_tex.is_valid())
        return true;
    const VolumeFrame &vf = frames[index];
    if (!ensure_gpu_texture(vf.size))
        return false;
    RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device();
    if (rd->texture_update(gpu_tex, 0, vf.rgba16f_bytes) != OK)
        return false;
    current_frame = index;
    return true;
}

bool NBNativeVolumeSequence::set_time(double seconds) {
    if (frames.empty())
        return false;
    int n = int(frames.size());
    int idx = int(std::floor(seconds * fps));
    if (loop) {
        idx = ((idx % n) + n) % n;
    } else {
        idx = std::clamp(idx, 0, n - 1);
    }
    return upload_frame(idx);
}

String NBNativeVolumeSequence::get_default_raymarch_shader_code() {
    return R"SHADER(shader_type spatial;
render_mode cull_front, unshaded, blend_premul_alpha, depth_draw_never;
uniform sampler3D volume_tex : filter_linear, repeat_disable;
uniform float density_gain = 1.0;
uniform float emission_gain = 2.0;
uniform vec3 smoke_albedo = vec3(0.25, 0.25, 0.25);
uniform vec3 fire_color = vec3(1.0, 0.35, 0.05);
uniform int max_steps = 64;
varying vec3 v_local_pos;
void vertex() { v_local_pos = VERTEX; }
void fragment() {
    vec3 cam_local = (inverse(MODEL_MATRIX) * vec4(CAMERA_POSITION_WORLD, 1.0)).xyz;
    vec3 ray_dir = normalize(v_local_pos - cam_local);
    vec3 inv_d = 1.0 / (ray_dir + vec3(1e-7));
    vec3 t0 = (vec3(-0.5) - cam_local) * inv_d;
    vec3 t1 = (vec3(0.5) - cam_local) * inv_d;
    vec3 tmin = min(t0, t1), tmax = max(t0, t1);
    float t_enter = max(0.0, max(tmin.x, max(tmin.y, tmin.z)));
    float t_exit = min(tmax.x, min(tmax.y, tmax.z));
    if (t_exit <= t_enter) discard;
    float step_len = (t_exit - t_enter) / float(max_steps);
    vec3 accum = vec3(0.0);
    float trans = 1.0;
    for (int i = 0; i < max_steps && trans > 0.005; ++i) {
        vec3 p = cam_local + ray_dir * (t_enter + (float(i) + 0.5) * step_len);
        vec4 s = textureLod(volume_tex, p + vec3(0.5), 0.0);
        float d = max(0.0, s.r) * density_gain;
        float t = max(0.0, s.b);
        float ext = d + t * 0.5;
        if (ext > 1e-4) {
            float att = exp(-ext * step_len * 4.0);
            vec3 emit = fire_color * (t * t * emission_gain) + smoke_albedo * (d * s.g);
            accum += emit * (1.0 - att) * trans;
            trans *= att;
        }
    }
    ALBEDO = accum;
    ALPHA = 1.0 - trans;
    PREMUL_ALPHA_FACTOR = 1.0;
}
)SHADER";
}

void NBNativeVolumeSequence::clear() {
    release_gpu();
    frames.clear();
}

PackedByteArray NBNativeVolumeSequence::serialize_binary() const {
    Dictionary root;
    root["magic"] = "NBVL";
    root["version"] = 1;
    root["fps"] = fps;
    root["loop"] = loop;
    Array arr;
    for (const auto &f : frames) {
        Dictionary d;
        d["sz"] = f.size;
        d["bmin"] = f.bounds_min;
        d["bmax"] = f.bounds_max;
        d["data"] = f.rgba16f_bytes;
        arr.append(d);
    }
    root["frames"] = arr;
    return UtilityFunctions::var_to_bytes(root);
}

bool NBNativeVolumeSequence::deserialize_binary(const PackedByteArray &bytes) {
    if (bytes.is_empty())
        return false;
    Variant v = UtilityFunctions::bytes_to_var(bytes);
    if (v.get_type() != Variant::DICTIONARY)
        return false;
    Dictionary root = v;
    if (String(root.get("magic", "")) != "NBVL")
        return false;
    clear();
    fps = double(root.get("fps", 24.0));
    loop = bool(root.get("loop", true));
    Array arr = root.get("frames", Array());
    for (int i = 0; i < arr.size(); ++i) {
        if (arr[i].get_type() != Variant::DICTIONARY)
            continue;
        Dictionary d = arr[i];
        VolumeFrame vf;
        vf.size = d.get("sz", Vector3i());
        vf.bounds_min = d.get("bmin", Vector3(-1, -1, -1));
        vf.bounds_max = d.get("bmax", Vector3(1, 1, 1));
        vf.rgba16f_bytes = d.get("data", PackedByteArray());
        if (vf.size.x > 0 && vf.size.y > 0 && vf.size.z > 0 && !vf.rgba16f_bytes.is_empty())
            frames.push_back(std::move(vf));
    }
    return !frames.empty();
}

bool NBNativeVolumeSequence::save_to_file(const String &path) const {
    Ref<FileAccess> f = FileAccess::open(path, FileAccess::WRITE);
    if (f.is_null())
        return false;
    f->store_buffer(serialize_binary());
    return true;
}

bool NBNativeVolumeSequence::load_from_file(const String &path) {
    Ref<FileAccess> f = FileAccess::open(path, FileAccess::READ);
    if (f.is_null())
        return false;
    return deserialize_binary(f->get_buffer(f->get_length()));
}

void NBNativeVolumeSequence::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_fps", "fps"), &NBNativeVolumeSequence::set_fps);
    ClassDB::bind_method(D_METHOD("get_fps"), &NBNativeVolumeSequence::get_fps);
    ClassDB::bind_method(D_METHOD("set_loop", "loop"), &NBNativeVolumeSequence::set_loop);
    ClassDB::bind_method(D_METHOD("get_loop"), &NBNativeVolumeSequence::get_loop);
    ClassDB::bind_method(D_METHOD("add_dense_frame", "size", "rgba_floats", "bounds_min", "bounds_max"),
                         &NBNativeVolumeSequence::add_dense_frame, DEFVAL(Vector3(-1, -1, -1)), DEFVAL(Vector3(1, 1, 1)));
    ClassDB::bind_method(D_METHOD("add_sparse_frame", "size", "tile_size", "tiles", "bounds_min", "bounds_max"),
                         &NBNativeVolumeSequence::add_sparse_frame, DEFVAL(Vector3(-1, -1, -1)), DEFVAL(Vector3(1, 1, 1)));
    ClassDB::bind_method(D_METHOD("get_frame_count"), &NBNativeVolumeSequence::get_frame_count);
    ClassDB::bind_method(D_METHOD("get_current_frame"), &NBNativeVolumeSequence::get_current_frame);
    ClassDB::bind_method(D_METHOD("get_volume_size"), &NBNativeVolumeSequence::get_volume_size);
    ClassDB::bind_method(D_METHOD("get_frame_bounds", "index"), &NBNativeVolumeSequence::get_frame_bounds);
    ClassDB::bind_method(D_METHOD("upload_frame", "index"), &NBNativeVolumeSequence::upload_frame);
    ClassDB::bind_method(D_METHOD("set_time", "seconds"), &NBNativeVolumeSequence::set_time);
    ClassDB::bind_method(D_METHOD("get_texture"), &NBNativeVolumeSequence::get_texture);
    ClassDB::bind_method(D_METHOD("serialize_binary"), &NBNativeVolumeSequence::serialize_binary);
    ClassDB::bind_method(D_METHOD("deserialize_binary", "bytes"), &NBNativeVolumeSequence::deserialize_binary);
    ClassDB::bind_method(D_METHOD("save_to_file", "path"), &NBNativeVolumeSequence::save_to_file);
    ClassDB::bind_method(D_METHOD("load_from_file", "path"), &NBNativeVolumeSequence::load_from_file);
    ClassDB::bind_static_method("NBNativeVolumeSequence", D_METHOD("get_default_raymarch_shader_code"),
                                &NBNativeVolumeSequence::get_default_raymarch_shader_code);
    ClassDB::bind_method(D_METHOD("clear"), &NBNativeVolumeSequence::clear);
}

// ============================================================================
// NBNativeSimCache (Baked Niagara SimCache Binary Recorder & Player)
// ============================================================================

void NBNativeSimCache::record_frame(double time_sec, const Dictionary &emitter_snapshots) {
    CachedFrame cf;
    cf.time_sec = time_sec;
    cf.emitters = emitter_snapshots.duplicate(true);
    frames.push_back(std::move(cf));
}

Dictionary NBNativeSimCache::get_frame(int index) const {
    Dictionary out;
    if (index < 0 || index >= int(frames.size()))
        return out;
    out["time"] = frames[index].time_sec;
    out["emitters"] = frames[index].emitters;
    return out;
}

Dictionary NBNativeSimCache::sample_time(double time_sec, bool loop) const {
    if (frames.empty())
        return Dictionary();
    int n = int(frames.size());
    int idx = int(std::floor(time_sec * frame_rate));
    idx = loop ? (((idx % n) + n) % n) : std::clamp(idx, 0, n - 1);
    return get_frame(idx);
}

PackedByteArray NBNativeSimCache::serialize_binary() const {
    Dictionary root;
    root["magic"] = "NBSC";
    root["version"] = 1;
    root["frame_rate"] = frame_rate;
    Array arr;
    for (const auto &f : frames) {
        Dictionary d;
        d["t"] = f.time_sec;
        d["e"] = f.emitters;
        arr.append(d);
    }
    root["frames"] = arr;
    return UtilityFunctions::var_to_bytes(root);
}

bool NBNativeSimCache::deserialize_binary(const PackedByteArray &bytes) {
    if (bytes.is_empty())
        return false;
    Variant v = UtilityFunctions::bytes_to_var(bytes);
    if (v.get_type() != Variant::DICTIONARY)
        return false;
    Dictionary root = v;
    if (String(root.get("magic", "")) != "NBSC")
        return false;
    frames.clear();
    frame_rate = double(root.get("frame_rate", 60.0));
    Array arr = root.get("frames", Array());
    frames.reserve(arr.size());
    for (int i = 0; i < arr.size(); ++i) {
        Dictionary d = arr[i];
        CachedFrame cf;
        cf.time_sec = double(d.get("t", 0.0));
        cf.emitters = d.get("e", Dictionary());
        frames.push_back(std::move(cf));
    }
    return true;
}

void NBNativeSimCache::clear() {
    frames.clear();
}

void NBNativeSimCache::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_frame_rate", "rate"), &NBNativeSimCache::set_frame_rate);
    ClassDB::bind_method(D_METHOD("get_frame_rate"), &NBNativeSimCache::get_frame_rate);
    ClassDB::bind_method(D_METHOD("get_frame_count"), &NBNativeSimCache::get_frame_count);
    ClassDB::bind_method(D_METHOD("record_frame", "time_sec", "emitter_snapshots"), &NBNativeSimCache::record_frame);
    ClassDB::bind_method(D_METHOD("get_frame", "index"), &NBNativeSimCache::get_frame);
    ClassDB::bind_method(D_METHOD("sample_time", "time_sec", "loop"), &NBNativeSimCache::sample_time, DEFVAL(true));
    ClassDB::bind_method(D_METHOD("serialize_binary"), &NBNativeSimCache::serialize_binary);
    ClassDB::bind_method(D_METHOD("deserialize_binary", "bytes"), &NBNativeSimCache::deserialize_binary);
    ClassDB::bind_method(D_METHOD("clear"), &NBNativeSimCache::clear);
}

} // namespace godot
