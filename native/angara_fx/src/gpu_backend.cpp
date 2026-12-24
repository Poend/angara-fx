#include "data_interfaces.h"
#include "distance_field_grid.h"
#include "distance_field_box.h"
#include <godot_cpp/variant/plane.hpp>
#include "value_evaluator.h"
#include "gpu_backend.h"
#include "vm_program.h"
#include "builtin_compute.h"
#include <godot_cpp/classes/resource_loader.hpp>
#include "gpu_buffers.h"
#include "grid_scatter.h"
#include "particle_view.h"
#include <godot_cpp/classes/rd_sampler_state.hpp>
#include <godot_cpp/classes/rd_shader_source.hpp>
#include <godot_cpp/classes/rd_shader_spirv.hpp>
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_texture_view.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>
namespace godot {
// NiagaraGpuComputeDispatch adds submitted births immediately. A count readback
// retires only deaths since the previous submission. Model the two outstanding
// frames of the fixed-step render pipeline without delaying the actual rows.
void NBNativeVMReaders::publish_gpu(const String &name, const Array &particles, Dictionary emitter) {
    const int64_t submitted = int64_t(emitter.get("emitted", 0));
    const int64_t last = int64_t(emitter.get("_reader_submitted", 0));
    const int64_t live = particles.size();
    const int64_t births = submitted >= last ? submitted - last : submitted;
    const int64_t before = submitted >= last ? int64_t(emitter.get("_reader_live", 0)) : 0;
    const int64_t pending = submitted >= last ? int64_t(emitter.get("_reader_deaths", 0)) : 0;
    const int64_t deaths = std::max<int64_t>(0, before + births - live);
    const int64_t estimate = live + pending + deaths;
    emitter["_reader_submitted"] = submitted;
    emitter["_reader_live"] = live;
    emitter["_reader_deaths"] = deaths;
    emitter["_reader_estimate"] = estimate;
    if (has_meta("_nb_reader_probe")) {
        Dictionary probe = get_meta("_nb_reader_probe");
        probe[String("gpu/") + name] = Array::make(submitted, live, pending, deaths, estimate);
        Object *gpu = emitter.get("gpu", Variant());
        if (const auto *backend = Object::cast_to<NBNativeGPUBackend>(gpu))
            probe[String("gpu_generation/") + name] = Array::make(frame_generation,
                backend->get_dispatch_count(), backend->get_last_source_dispatch_counter(),
                int64_t(backend->get_persistent_generation()));
    }
    publish(name, particles, Ref<NBNativeVMIDs>(), int(births));
    Dictionary frame = current[name];
    frame["gpu_estimate"] = estimate;
}

namespace {
std::atomic<uint32_t> source_counter{0};
std::mutex shared_local_rd_mutex;
RenderingDevice *shared_local_rd = nullptr;
int64_t shared_local_rd_refs = 0;
std::mutex g_gpu_backend_spirv_mutex;
std::unordered_map<uint64_t, Ref<RDShaderSPIRV>> g_gpu_backend_spirv_cache;

RenderingDevice *acquire_shared_local_rd() {
    std::lock_guard<std::mutex> lock(shared_local_rd_mutex);
    if (!shared_local_rd) {
        shared_local_rd = RenderingServer::get_singleton()->create_local_rendering_device();
        if (!shared_local_rd)
            return nullptr;
    }
    ++shared_local_rd_refs;
    return shared_local_rd;
}

void release_shared_local_rd(RenderingDevice *rd) {
    if (!rd)
        return;
    std::lock_guard<std::mutex> lock(shared_local_rd_mutex);
    const bool rs_alive = RenderingServer::get_singleton() && RenderingServer::get_singleton()->get_rendering_device();
    if (rd == shared_local_rd) {
        if (--shared_local_rd_refs <= 0) {
            if (rs_alive)
                memdelete(shared_local_rd);
            shared_local_rd = nullptr;
            shared_local_rd_refs = 0;
        }
    } else if (rs_alive) {
        memdelete(rd);
    }
}
}
void NBNativeVectorFieldGPU::_bind_methods() {
    ClassDB::bind_static_method("NBNativeVectorFieldGPU", D_METHOD("_float32_to_half", "bits"),
                                &NBNativeVectorFieldGPU::float32_to_half);
    ClassDB::bind_static_method("NBNativeVectorFieldGPU", D_METHOD("texture_data", "field"),
                                &NBNativeVectorFieldGPU::texture_data);
    ClassDB::bind_static_method("NBNativeVectorFieldGPU", D_METHOD("create_texture", "device", "field"),
                                &NBNativeVectorFieldGPU::create_texture);
    ClassDB::bind_static_method("NBNativeVectorFieldGPU", D_METHOD("create_sampler", "device", "tiling"),
                                &NBNativeVectorFieldGPU::create_sampler, DEFVAL(Vector3i(1, 1, 1)));
}
int64_t NBNativeVectorFieldGPU::float32_to_half(int64_t bits) {
    uint32_t raw = uint32_t(bits), sign = (raw >> 16) & 0x8000, mantissa = raw & 0x7fffff;
    int exponent = int((raw >> 23) & 0xff) - 127 + 15;
    if (exponent < -10)
        return sign;
    if (exponent <= 0) {
        mantissa |= 0x800000;
        int shift = 14 - exponent;
        return sign | ((mantissa + (1u << (shift - 1)) - 1 + ((mantissa >> shift) & 1)) >> shift);
    }
    if (exponent >= 31)
        return sign | 0x7c00;
    return sign | ((uint32_t(exponent) << 10) + ((mantissa + 0xfff + ((mantissa >> 13) & 1)) >> 13));
}
PackedByteArray NBNativeVectorFieldGPU::texture_data(const Ref<Resource> &field) {
    PackedByteArray bytes;
    if (field.is_null())
        return bytes;
    Vector3i size = field->get("size");
    PackedFloat32Array source = field->get("vectors_xyz");
    if (size.x <= 0 || size.y <= 0 || size.z <= 0 || size.x > 4096 || size.y > 4096 || size.z > 4096)
        return bytes;
    int64_t count = int64_t(size.x) * size.y * size.z;
    if (count > INT32_MAX / 8 || source.size() != count * 3)
        return bytes;
    bytes.resize(count * 8);
    bytes.fill(0);
    uint8_t *out = bytes.ptrw();
    for (int64_t n = 0; n < count; ++n)
        for (int axis = 0; axis < 3; ++axis) {
            uint32_t bits;
            float value = source[n * 3 + axis];
            std::memcpy(&bits, &value, 4);
            uint16_t half = uint16_t(float32_to_half(bits));
            std::memcpy(out + n * 8 + axis * 2, &half, 2);
        }
    return bytes;
}
RID NBNativeVectorFieldGPU::create_texture(RenderingDevice *device, const Ref<Resource> &field) {
    Ref<Texture2D> texture = field;
    if (device && texture.is_valid()) {
        Ref<Image> image = texture->get_image();
        if (image.is_null() || image->is_empty())
            return RID();
        const Dictionary info = texture->get_meta("angara_fx_native_texture", Dictionary());
        const bool srgb = info.get("srgb", false);
        using RD = RenderingDevice;
        auto rd_format = RD::DATA_FORMAT_MAX;
        // Let the GPU filter the source blocks in linear space. Converting the
        // base image and regenerating mips loses the authored mip chain.
        if (image->get_format() == Image::FORMAT_DXT1)
            rd_format = srgb ? RD::DATA_FORMAT_BC1_RGB_SRGB_BLOCK : RD::DATA_FORMAT_BC1_RGB_UNORM_BLOCK;
        else if (image->get_format() == Image::FORMAT_DXT5)
            rd_format = srgb ? RD::DATA_FORMAT_BC3_SRGB_BLOCK : RD::DATA_FORMAT_BC3_UNORM_BLOCK;
        else if (image->get_format() == Image::FORMAT_BPTC_RGBA)
            rd_format = srgb ? RD::DATA_FORMAT_BC7_SRGB_BLOCK : RD::DATA_FORMAT_BC7_UNORM_BLOCK;
        if (rd_format == RD::DATA_FORMAT_MAX ||
            !device->texture_is_format_supported_for_usage(rd_format, RD::TEXTURE_USAGE_SAMPLING_BIT)) {
            if (image->is_compressed() && image->decompress() != OK)
                return RID();
            switch (image->get_format()) {
                case Image::FORMAT_RGBAH: rd_format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT; break;
                case Image::FORMAT_RGBAF: rd_format = RD::DATA_FORMAT_R32G32B32A32_SFLOAT; break;
                case Image::FORMAT_RGB8:
                case Image::FORMAT_RGBA8:
                    image->convert(Image::FORMAT_RGBA8);
                    rd_format = srgb ? RD::DATA_FORMAT_R8G8B8A8_SRGB : RD::DATA_FORMAT_R8G8B8A8_UNORM;
                    break;
                default:
                    image->convert(Image::FORMAT_RGBAF);
                    rd_format = RD::DATA_FORMAT_R32G32B32A32_SFLOAT;
                    break;
            }
        }
        Ref<RDTextureFormat> format;
        format.instantiate();
        format->set_format(rd_format);
        format->set_texture_type(RenderingDevice::TEXTURE_TYPE_2D);
        format->set_width(image->get_width());
        format->set_height(image->get_height());
        format->set_mipmaps(1 + image->get_mipmap_count());
        format->set_usage_bits(RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT);
        Ref<RDTextureView> view;
        view.instantiate();
        TypedArray<PackedByteArray> data;
        data.append(image->get_data());
        return device->texture_create(format, view, data);
    }
    if (!device || field.is_null() || !field->has_method("validation_error") ||
        !String(field->call("validation_error")).is_empty())
        return RID();
    PackedByteArray bytes = texture_data(field);
    if (bytes.is_empty())
        return RID();
    Vector3i size = field->get("size");
    Ref<RDTextureFormat> format;
    format.instantiate();
    format->set_texture_type(RenderingDevice::TEXTURE_TYPE_3D);
    format->set_format(RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);
    format->set_width(size.x);
    format->set_height(size.y);
    format->set_depth(size.z);
    format->set_usage_bits(RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT);
    Ref<RDTextureView> view;
    view.instantiate();
    TypedArray<PackedByteArray> data;
    data.append(bytes);
    return device->texture_create(format, view, data);
}
RID NBNativeVectorFieldGPU::create_sampler(RenderingDevice *device, const Dictionary &field) {
    if (!device)
        return RID();
    Ref<RDSamplerState> state;
    state.instantiate();
    const Vector3i tiling = field.get("tiling", Vector3i(1, 1, 1));
    const String filter = field.get("sampler_filter", "");
    const String kind = filter.trim_prefix("ETextureSamplerFilter::").to_lower().replace("_", "");
    const bool point = kind == "point" || kind == "tfnearest";
    // UE's D3D12 backend maps both anisotropic filters to the same sampler.
    // A limit of one selects trilinear. Preserve the legacy mip selection
    // when the source sampler state is unknown.
    const int64_t limit = field.get("d3d12_max_anisotropy", 0);
    const bool native = (kind == "anisotropicpoint" || kind == "anisotropiclinear") &&
                        (limit == 1 || limit == 2 || limit == 4 || limit == 8 || limit == 16);
    const bool point_mip = point || kind == "bilinear" || kind == "tfbilinear" || (kind == "anisotropicpoint" && !native);
    state->set_min_filter(point ? RenderingDevice::SAMPLER_FILTER_NEAREST : RenderingDevice::SAMPLER_FILTER_LINEAR);
    state->set_mag_filter(point ? RenderingDevice::SAMPLER_FILTER_NEAREST : RenderingDevice::SAMPLER_FILTER_LINEAR);
    state->set_mip_filter(point_mip ? RenderingDevice::SAMPLER_FILTER_NEAREST : RenderingDevice::SAMPLER_FILTER_LINEAR);
    if (native && limit > 1) {
        state->set_use_anisotropy(true);
        state->set_anisotropy_max(double(limit));
        // Measured with identical seven-level SampleLevel and textureLod
        // ramps. Vulkan starts the fractional transition earlier, by these
        // offsets in 1/256 mip units. Integral levels still sample exactly.
        if (RenderingServer::get_singleton()->get_current_rendering_driver_name() == "vulkan") {
            const int offset = limit == 2 ? 42 : limit == 4 ? 54 : 64;
            state->set_lod_bias(-double(offset) / 256.0);
        }
    }
    state->set_max_lod(32.);
    state->set_repeat_u(tiling.x ? RenderingDevice::SAMPLER_REPEAT_MODE_REPEAT
                                 : RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
    state->set_repeat_v(tiling.y ? RenderingDevice::SAMPLER_REPEAT_MODE_REPEAT
                                 : RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
    state->set_repeat_w(tiling.z ? RenderingDevice::SAMPLER_REPEAT_MODE_REPEAT
                                 : RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
    return device->sampler_create(state);
}
namespace {
Dictionary *packaged_spirv = nullptr;
std::mutex packaged_mutex;
bool loaded_pack = false;
}
PackedStringArray NBNativeGPUBackend::builtin_kernel_sources() {
    PackedStringArray sources = nbgrid::gas_kernel_sources();
    sources.append_array(persistent_kernel_sources());
    sources.append_array(nbflip::flip_kernel_sources());
    sources.append_array(nbgrid2d::grid2d_kernel_sources());
    return sources;
}
void initialize_packaged_kernels() {
    std::lock_guard<std::mutex> lock(packaged_mutex);
    if (loaded_pack) return;
    loaded_pack = true;
    if (!RenderingServer::get_singleton() || RenderingServer::get_singleton()->get_current_rendering_driver_name() != "vulkan") return;
    const String path = "res://addons/angara_fx/native/builtin_compute.res";
    auto *loader = ResourceLoader::get_singleton();
    if (!loader || !loader->exists(path)) return;
    Ref<Resource> library = loader->load(path);
    if (library.is_valid()) packaged_spirv = new Dictionary(library->get_meta("spirv", Dictionary()));
}
Ref<RDShaderSPIRV> packaged_kernel(const String &source, const Dictionary &effect_library) {
    initialize_packaged_kernels();
    std::lock_guard<std::mutex> lock(packaged_mutex);
    if (RenderingServer::get_singleton()->get_current_rendering_driver_name() != "vulkan") return {};
    const String digest = source.sha256_text();
    PackedByteArray bytes = effect_library.get(digest, PackedByteArray());
    if (bytes.is_empty() && packaged_spirv)
        bytes = packaged_spirv->get(digest, PackedByteArray());
    if (bytes.size() < 20 || bytes.decode_u32(0) != 0x07230203) return {};
    Ref<RDShaderSPIRV> shader;
    shader.instantiate();
    shader->set_stage_bytecode(RenderingDevice::SHADER_STAGE_COMPUTE, bytes);
    return shader;
}
void NBNativeGPUBackend::_bind_methods() {
    ClassDB::bind_static_method("NBNativeGPUBackend", D_METHOD("builtin_kernel_sources"), &NBNativeGPUBackend::builtin_kernel_sources);
    ClassDB::bind_method(D_METHOD("grid_snapshot"), &NBNativeGPUBackend::grid_snapshot);
    ClassDB::bind_method(D_METHOD("get_volume_textures"), &NBNativeGPUBackend::get_volume_textures);
    ClassDB::bind_static_method("NBNativeGPUBackend", D_METHOD("device_available"),
                                &NBNativeGPUBackend::device_available);
    ClassDB::bind_static_method("NBNativeGPUBackend", D_METHOD("get_source_dispatch_counter"),
                                &NBNativeGPUBackend::get_source_dispatch_counter);
    ClassDB::bind_static_method("NBNativeGPUBackend", D_METHOD("set_source_dispatch_counter", "value"),
                                &NBNativeGPUBackend::set_source_dispatch_counter);
    ClassDB::bind_method(D_METHOD("initialize", "compiled_program"), &NBNativeGPUBackend::initialize);
    ClassDB::bind_method(D_METHOD("run", "particles", "delta", "time", "duration", "local_space",
                                  "source_transform", "user_parameters"),
                         &NBNativeGPUBackend::run);
    ClassDB::bind_method(D_METHOD("run_buffer", "buffer", "delta", "time", "duration", "local_space", "source_transform", "user_parameters", "compact"), &NBNativeGPUBackend::run_buffer, DEFVAL(true));
    ClassDB::bind_method(D_METHOD("reset_persistent"), &NBNativeGPUBackend::reset_persistent);
    ClassDB::bind_method(D_METHOD("set_depth_collision", "enabled", "restitution", "friction", "thickness_m"),
                         &NBNativeGPUBackend::set_depth_collision, DEFVAL(0.5f), DEFVAL(0.2f), DEFVAL(0.25f));
    ClassDB::bind_method(D_METHOD("dispose"), &NBNativeGPUBackend::dispose);
    ClassDB::bind_method(D_METHOD("set_profile_phases", "value"), &NBNativeGPUBackend::set_profile_phases);
    ClassDB::bind_method(D_METHOD("get_profile_phases"), &NBNativeGPUBackend::get_profile_phases);
    ClassDB::bind_method(D_METHOD("get_phase_timings"), &NBNativeGPUBackend::get_phase_timings);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "profile_phases", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
                 "set_profile_phases", "get_profile_phases");
    ClassDB::bind_method(D_METHOD("_pack", "particles"), &NBNativeGPUBackend::pack);
    ClassDB::bind_method(D_METHOD("_unpack", "bytes", "particles"), &NBNativeGPUBackend::unpack);
    ClassDB::bind_method(D_METHOD("_parameter_data", "delta", "time", "duration", "count", "local_space",
                                  "source", "user_parameters"),
                         &NBNativeGPUBackend::parameter_data);
    ClassDB::bind_method(D_METHOD("get_program"), &NBNativeGPUBackend::get_program);
    ClassDB::bind_method(D_METHOD("set_program", "value"), &NBNativeGPUBackend::set_program);
    ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "program", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
                 "set_program", "get_program");
    ClassDB::bind_method(D_METHOD("get_error_message"), &NBNativeGPUBackend::get_error_message);
    ClassDB::bind_method(D_METHOD("set_error_message", "value"), &NBNativeGPUBackend::set_error_message);
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "error_message", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
                 "set_error_message", "get_error_message");
    ClassDB::bind_method(D_METHOD("get_last_source_dispatch_counter"),
                         &NBNativeGPUBackend::get_last_source_dispatch_counter);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "last_source_dispatch_counter", PROPERTY_HINT_NONE, "",
                              PROPERTY_USAGE_NONE),
                 "", "get_last_source_dispatch_counter");
    ClassDB::bind_method(D_METHOD("get_last_dispatch_usec"), &NBNativeGPUBackend::get_last_dispatch_usec);
    ADD_PROPERTY(
        PropertyInfo(Variant::INT, "last_dispatch_usec", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
        "get_last_dispatch_usec");
    ClassDB::bind_method(D_METHOD("get_dispatch_count"), &NBNativeGPUBackend::get_dispatch_count);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "dispatch_count", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
                 "", "get_dispatch_count");
    ClassDB::bind_method(D_METHOD("get_bytes_transferred"), &NBNativeGPUBackend::get_bytes_transferred);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "bytes_transferred", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
                 "", "get_bytes_transferred");
}
NBNativeGPUBackend::~NBNativeGPUBackend() {
    dispose();
}
bool NBNativeGPUBackend::device_available() {
    return RenderingServer::get_singleton() && RenderingServer::get_singleton()->get_rendering_device();
}
int64_t NBNativeGPUBackend::get_source_dispatch_counter() {
    return source_counter.load();
}
uint32_t NBNativeGPUBackend::reserve_source_dispatches(uint32_t count) {
    auto &counter = preview_dispatch_counter ? *preview_dispatch_counter : source_counter;
    return counter.fetch_add(count, std::memory_order_relaxed) + 1;
}
void NBNativeGPUBackend::set_source_dispatch_counter(int64_t value) {
    source_counter.store(uint32_t(value));
}
bool NBNativeGPUBackend::initialize(const Dictionary &compiled) {
    return configure(compiled, false);
}
bool NBNativeGPUBackend::configure(const Dictionary &compiled, bool defer_local) {
    dispose();
    error_message = String();
    program = compiled;
    int64_t stride = program.get("stride_vec4", 48);
    if (stride < 48 || stride > 65536) {
        error_message = "Invalid GPU particle stride.";
        return false;
    }
    width = stride * 4;
    if (!device_available()) {
        error_message = "Native GPU particles require a RenderingDevice (Forward+ or Mobile); Compatibility "
                        "and headless have no compute device.";
        return false;
    }
    Dictionary grid_program = program.get("grid_stages", Dictionary());
    const Dictionary collision = program.get("scene_collision", Dictionary());
    needs_collision_view = bool(collision.get("needs_view", false));
    if (!collision.is_empty())
        set_depth_collision(true, float(collision["restitution"]), float(collision["friction"]), depth_collision_thickness);
    spline_header_slot = distance_header_slot = mesh_header_slot = -1;
    Array definitions = program.get("parameters", Array());
    for (int i = 0; i < definitions.size(); ++i)
        if (Dictionary(definitions[i]).get("name", "") == Variant("_NB.SplinePacket"))
            spline_header_slot = 8 + i;
        else if (Dictionary(definitions[i]).get("name", "") == Variant("_NB.DFGrid"))
            distance_header_slot = 8 + i;
        else if (Dictionary(definitions[i]).get("name", "") == Variant("_NB.StaticMeshPacket"))
            mesh_header_slot = 8 + i;
    particle_reader_columns = program.get("reader_columns", Array());
    grid_parameter_layouts.clear();
    positive_grid_parameters.clear();
    gas3d_program = Dictionary();
    source_grid_reset = true;
    if (bool(grid_program.get("gas3d", false))) {
        gas3d_program = grid_program;
        published_grids.instantiate();
    } else {
        Array grid_passes = grid_program.get("stages", Array());
        for (int i = 0; i < grid_passes.size(); ++i) {
            Dictionary pass=grid_passes[i];
            if(pass.has("scatter_pins")) {
                grid_parameter_layouts.resize(grid_passes.size());
                grid_parameter_layouts[i]=pass;
                continue;
            }
            Array keys = Dictionary(grid_passes[i]).get("parameters", Array());
            if (!keys.is_empty()) {
                grid_parameter_layouts.resize(grid_passes.size());
                grid_parameter_layouts[i] = keys;
                positive_grid_parameters.resize(grid_passes.size());
                positive_grid_parameters[i] = uint32_t(int64_t(Dictionary(grid_passes[i]).get("positive_parameters", 0)));
            }
        }
        Array layouts = Dictionary(grid_program.get("fields", Dictionary())).values();
        for (int i = 0; i < layouts.size(); ++i) {
            if (Dictionary(layouts[i]).has("target")) {
                published_grids.instantiate();
                break;
            }
        }
    }
    initialize_packaged_kernels();
    if (published_grids.is_valid()) {
        error_message = published_grids->initialize(grid_program, volume_textures);
        if (!error_message.is_empty()) { dispose(); return false; }
    }
    // Resident simulations use the main RenderingDevice. A local device is only needed for readback.
    local_pending = true;
    return (defer_local && (published_grids.is_valid() || grid_program.is_empty())) || ensure_local();
}
bool NBNativeGPUBackend::ensure_local() {
    if (device) return true;
    if (!local_pending) { error_message = "GPU backend is not initialized."; return false; }
    local_pending = false;
    device = acquire_shared_local_rd();
    if (!device) {
        error_message = "The renderer could not create a local compute device.";
        return false;
    }
    if (published_grids.is_null()) {
        error_message = grids.initialize(device, program.get("grid_stages", Dictionary()));
        if (!error_message.is_empty()) { dispose(); return false; }
    }
    String glsl_src = program.get("source", "");
    CharString utf8 = glsl_src.utf8();
    uint64_t h = 14695981039346656037ULL ^ uint64_t(utf8.length());
    const char *cp = utf8.get_data();
    for (int i = 0; i < utf8.length(); ++i) {
        h ^= uint8_t(cp[i]);
        h *= 1099511628211ULL;
    }
    Ref<RDShaderSPIRV> spirv;
    {
        std::lock_guard<std::mutex> lk(g_gpu_backend_spirv_mutex);
        auto it = g_gpu_backend_spirv_cache.find(h);
        if (it != g_gpu_backend_spirv_cache.end())
            spirv = it->second;
    }
    if (spirv.is_null()) spirv = packaged_kernel(glsl_src, program.get("effect_library", Dictionary()));
    if (spirv.is_null()) {
        Ref<RDShaderSource> source;
        source.instantiate();
        source->set_language(RenderingDevice::SHADER_LANGUAGE_GLSL);
        source->set_stage_source(RenderingDevice::SHADER_STAGE_COMPUTE, glsl_src);
        spirv = device->shader_compile_spirv_from_source(source);
        String failure = spirv.is_null() ? String("No SPIR-V returned.")
                                         : spirv->get_stage_compile_error(RenderingDevice::SHADER_STAGE_COMPUTE);
        if (!failure.is_empty()) {
            error_message = "GPU shader compilation failed: " + failure;
            dispose();
            return false;
        }
        std::lock_guard<std::mutex> lk(g_gpu_backend_spirv_mutex);
        g_gpu_backend_spirv_cache[h] = spirv;
    }
    shader = device->shader_create_from_spirv(spirv);
    if (!shader.is_valid()) {
        error_message = "GPU shader creation failed.";
        dispose();
        return false;
    }
    pipeline = device->compute_pipeline_create(shader);
    if (!pipeline.is_valid()) {
        error_message = "GPU compute pipeline creation failed.";
        dispose();
        return false;
    }
    Array parameters = program.get("parameters", Array());
    PackedByteArray bytes;
    bytes.resize((8 + parameters.size()) * 16);
    bytes.fill(0);
    parameter_buffer = device->storage_buffer_create(bytes.size(), bytes);
    parameter_capacity = bytes.size();
    bytes.resize(16);
    bytes.fill(0);
    output_count = device->storage_buffer_create(16, bytes);
    Array fields = program.get("vector_fields", Array());
    for (int n = 0; n < fields.size(); ++n) {
        Dictionary field = fields[n];
        RID texture = NBNativeVectorFieldGPU::create_texture(device, field.get("resource", Variant())),
            sampler = NBNativeVectorFieldGPU::create_sampler(device, field);
        field_textures.push_back(texture);
        field_samplers.push_back(sampler);
        if (!texture.is_valid() || !sampler.is_valid()) {
            error_message = "Cannot create native vector-field volume/sampler.";
            dispose();
            return false;
        }
    }
    if (!parameter_buffer.is_valid() || !output_count.is_valid() || !resize(16)) {
        if (error_message.is_empty())
            error_message = "GPU parameter-buffer allocation failed.";
        dispose();
        return false;
    }
    return true;
}
bool NBNativeGPUBackend::resize(int64_t count) {
    if (!device || count < 1 || count > INT32_MAX / (width * 4)) {
        error_message = "Invalid GPU buffer capacity.";
        return false;
    }
    if (uniforms.is_valid())
        device->free_rid(uniforms);
    if (particles.is_valid())
        device->free_rid(particles);
    uniforms = RID();
    particles = RID();
    capacity = count;
    PackedByteArray bytes;
    bytes.resize(capacity * width * 4);
    bytes.fill(0);
    particles = device->storage_buffer_create(bytes.size(), bytes);
    return bind_buffers();
}
bool NBNativeGPUBackend::bind_buffers() {
    TypedArray<RDUniform> bindings;
    for (int n = 0; n < 3; ++n) {
        Ref<RDUniform> binding;
        binding.instantiate();
        binding->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
        binding->set_binding(n);
        binding->add_id(n == 0 ? particles : n == 1 ? parameter_buffer : output_count);
        bindings.append(binding);
    }
    Array fields = program.get("vector_fields", Array());
    for (int n = 0; n < int(field_textures.size()); ++n) {
        Ref<RDUniform> binding;
        binding.instantiate();
        binding->set_uniform_type(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE);
        Dictionary field = fields[n];
        binding->set_binding(field.get("binding", 0));
        binding->add_id(field_samplers[n]);
        binding->add_id(field_textures[n]);
        bindings.append(binding);
    }
    uniforms = device->uniform_set_create(bindings, shader, 0);
    if (!particles.is_valid() || !uniforms.is_valid()) {
        error_message = "GPU storage-buffer allocation failed.";
        return false;
    }
    return true;
}
bool NBNativeGPUBackend::run(const Array &values, double delta, double time, double duration, bool local,
                             const Transform3D &source, const Dictionary &user_values) {
    int64_t phase_start = 0;
    if (profile_phases) {
        phase_timings = Dictionary();
        phase_start = Time::get_singleton()->get_ticks_usec();
    }
    auto mark = [&](const char *name) {
        if (profile_phases) {
            int64_t now = Time::get_singleton()->get_ticks_usec();
            phase_timings[name] = now - phase_start;
            phase_start = now;
        }
    };
    if (values.is_empty()) {
        if (delta > 0.) last_source_dispatch_counter = reserve_source_dispatches(1);
        return true;
    }
    if (!ensure_local()) return false;
    int64_t started = Time::get_singleton()->get_ticks_usec();
    if (values.size() > capacity && !resize(values.size() * 2))
        return false;
    PackedByteArray upload = pack(values);
    if (upload.is_empty()) {
        error_message = "GPU particle layout or capacity is invalid.";
        return false;
    }
    mark("pack");
    PackedByteArray output = dispatch_bytes(upload, values.size(), delta, time, duration, local, source, user_values);
    if (output.size() != upload.size())
        return false;
    if (profile_phases)
        phase_start = Time::get_singleton()->get_ticks_usec();
    if (!unpack(output, values)) {
        error_message = "GPU snapshot layout or byte count is invalid.";
        return false;
    }
    mark("unpack");
    std::vector<int64_t> indices;
    for (int n = 0; n < values.size(); ++n) {
        Dictionary p = values[n];
        if (bool(p.get("alive", false)))
            indices.push_back(p.get("gpu_output_index", -1));
    }
    std::sort(indices.begin(), indices.end());
    for (int64_t n = 0; n < int64_t(indices.size()); ++n)
        if (indices[n] != n) {
            error_message = "GPU output allocation contains a missing or repeated particle index.";
            return false;
        }
    last_dispatch_usec = Time::get_singleton()->get_ticks_usec() - started;
    mark("allocation_validation");
    ++dispatch_count;
    bytes_transferred += upload.size() + output.size() + (8 + Array(program.get("parameters", Array())).size()) * 16;
    return true;
}
PackedByteArray NBNativeGPUBackend::dispatch_bytes(const PackedByteArray &upload, int64_t count,
                                                    double delta, double time, double duration, bool local,
                                                    const Transform3D &source, const Dictionary &user_values) {
    int64_t phase_start = profile_phases ? Time::get_singleton()->get_ticks_usec() : 0;
    auto mark = [&](const char *name) {
        if (profile_phases) {
            int64_t now = Time::get_singleton()->get_ticks_usec();
            phase_timings[name] = now - phase_start;
            phase_start = now;
        }
    };
    uint32_t counter = reserve_source_dispatches(1);
    last_source_dispatch_counter = counter;
    Dictionary parameters = user_values.duplicate();
    if (spline_header_slot >= 0 && parameters.has("User.Spline")) {
        const Variant spline = parameters["User.Spline"];
        Object *host = spline.get_validated_object();
        parameters["_NB.SplineData"] = NBNativeDataInterfaces::spline_packet(host).to_byte_array();
    }
    if (distance_header_slot >= 0) {
        // The explicit Godot Plane interface also constrains velocity. A source
        // distance-field position query leaves that to the separate update module.
        Variant plane = parameters.get("User.DistanceFieldPlane", parameters.get("User.ScenePlane", Variant()));
        parameters["_NB.DFPlaneTangent"] = 0.0;
        if (plane.get_type() == Variant::PLANE && !parameters.has("User.DistanceFieldGrid") &&
            !parameters.has("User.DistanceFieldSphereRadius") && !parameters.has("User.DistanceFieldValid")) {
            const Plane receiver = plane;
            parameters["_NB.DFPlaneNormal"] = NBNativeValues::godot_to_unreal(receiver.normal).normalized();
            parameters["_NB.DFPlaneOffset"] = double(receiver.d) * 100.0;
            parameters["_NB.DFPlaneTangent"] = 1.0;
        } else if (parameters.has("User.DistanceFieldSurfaceNormal")) {
            Vector3 nrm = NBNativeValues::vector3(parameters["User.DistanceFieldSurfaceNormal"], Vector3());
            const double threshold = parameters.has("User.DistanceFieldValid") ? 1e-8 : 1e-6;
            parameters["_NB.DFPlaneNormal"] = nrm.is_finite() && nrm.length_squared() > threshold ? nrm.normalized() : Vector3();
            const double unit_scale = String(parameters.get("User.DistanceFieldUnits", "cm")).to_lower() == "m" ? 100.0 : 1.0;
            parameters["_NB.DFPlaneOffset"] = double(parameters.get("User.DistanceFieldSurfaceOffset", 0.0)) * unit_scale;
        } else if (!parameters.has("_NB.DFPlaneNormal")) {
            parameters["_NB.DFPlaneNormal"] = Vector3(0.0, 0.0, 0.0);
            parameters["_NB.DFPlaneOffset"] = 0.0;
        }
        const bool explicit_sample = bool(parameters.get("User.DistanceFieldValid", false)) &&
                                     parameters.has("User.DistanceFieldSignedDistance") &&
                                     !parameters.has("User.DistanceFieldGrid") &&
                                     !parameters.has("User.DistanceFieldSphereRadius");
        const double sample_scale = String(parameters.get("User.DistanceFieldUnits", "cm")).to_lower() == "m" ? 100.0 : 1.0;
        const double sample_distance = double(parameters.get("User.DistanceFieldSignedDistance", 0.0)) * sample_scale;
        parameters["_NB.DFUseSample"] = explicit_sample ? 1.0 : 0.0;
        parameters["_NB.DFSampleDistance"] = explicit_sample && std::isfinite(sample_distance) ? sample_distance : 0.0;
        parameters["_NB.DFSphereCenter"] = parameters.get("User.DistanceFieldSphereCenter", Vector3());
        parameters["_NB.DFSphereRadius"] = parameters.get("User.DistanceFieldSphereRadius", 0.);
        const Vector3 sphere_center = NBNativeValues::vector3(parameters["_NB.DFSphereCenter"]);
        if (!sphere_center.is_finite() || !std::isfinite(double(parameters["_NB.DFSphereRadius"]))) {
            parameters["_NB.DFSphereCenter"] = Vector3();
            parameters["_NB.DFSphereRadius"] = 0.;
        }
        const bool bounded = parameters.has("User.DistanceFieldFaceCenter") &&
                             double(parameters["_NB.DFPlaneTangent"]) == 0.0;
        parameters["_NB.DFUseFace"] = bounded ? 1.0 : 0.0;
        for (const String &suffix : {String("Center"), String("U"), String("V")})
            parameters["_NB.DFFace" + suffix] = parameters.get("User.DistanceFieldFace" + suffix, Vector3());
        parameters["_NB.DFBoxW"] = Vector3();
        parameters["_NB.DFBoxVoxel"] = 0.f;
        if (bounded && parameters.has("User.DistanceFieldBoxW") && !parameters.has("User.DistanceFieldGrid") &&
            !parameters.has("User.DistanceFieldSphereRadius") && !explicit_sample) {
            const Vector3 height = NBNativeValues::vector3(parameters["User.DistanceFieldBoxW"]);
            const NBDistanceFieldBox box(NBNativeValues::vector3(parameters["_NB.DFFaceCenter"]),
                NBNativeValues::vector3(parameters["_NB.DFFaceU"]), NBNativeValues::vector3(parameters["_NB.DFFaceV"]),
                height, float(parameters.get("User.DistanceFieldVoxelSizeCm", NBDistanceFieldBox::default_voxel_cm)));
            if (box.valid()) {
                parameters["_NB.DFBoxW"] = height;
                parameters["_NB.DFBoxVoxel"] = box.voxel;
            }
        }
        if (!std::isfinite(double(parameters.get("_NB.DFPlaneOffset", 0.0)))) {
            parameters["_NB.DFPlaneOffset"] = 0.0;
            if (!explicit_sample) parameters["_NB.DFPlaneNormal"] = Vector3();
        }
        if (parameters.has("User.DistanceFieldSphereRadius") || (explicit_sample && !std::isfinite(sample_distance)))
            parameters["_NB.DFPlaneNormal"] = Vector3();
        if (!bool(parameters.get("User.DistanceFieldValid", true))) {
            parameters["_NB.DFPlaneNormal"] = Vector3();
            parameters["_NB.DFSphereRadius"] = 0.;
        } else {
            // Samples are in world space, in UE centimetres, with X varying fastest.
            const NBDistanceFieldGrid grid(parameters.get("User.DistanceFieldGrid", Dictionary()));
            if (grid.valid()) {
                PackedFloat32Array rows;
                for (Vector3 row : {Vector3(grid.dimensions), grid.origin, grid.spacing}) {
                    rows.append(row.x); rows.append(row.y); rows.append(row.z); rows.append(0.f);
                }
                rows.append_array(grid.values);
                rows.resize((rows.size() + 3) / 4 * 4);
                parameters["_NB.DistanceData"] = rows.to_byte_array();
            } else if (parameters.has("User.DistanceFieldGrid")) {
                parameters["_NB.DFPlaneNormal"] = Vector3();
                parameters["_NB.DFSphereRadius"] = 0.;
            }
        }
    }
    int32_t signed_counter;
    std::memcpy(&signed_counter, &counter, 4);
    parameters["_NB.GPU.DispatchCounter"] = signed_counter;
    PackedFloat32Array floats =
        parameter_data(delta, time, duration, count, local, source, parameters);
    PackedByteArray bytes = floats.to_byte_array();
    if (device->buffer_clear(output_count, 0, 16) != OK) {
        error_message = "Cannot reset GPU output allocation counter.";
        return PackedByteArray();
    }
    Array definitions = program.get("parameters", Array());
    for (int n = 0; n < definitions.size(); ++n) {
        Dictionary definition = definitions[n];
        if (definition.get("type", "") == Variant("int")) {
            uint32_t value = uint32_t(int64_t(parameters.get(definition.get("name", ""), 0)));
            std::memcpy(bytes.ptrw() + (8 + n) * 16, &value, 4);
        }
    }
    int64_t reader_upload_bytes = 0;
    if (!particle_reader_columns.is_empty()) {
        PackedByteArray packet = parameters.get("_NB.ReaderColumns", PackedByteArray());
        if (packet.size() < particle_reader_columns.size()*16 || packet.size()%16 != 0 ||
            bytes.size() > INT32_MAX - packet.size()) {
            error_message = "Invalid indexed particle reader packet.";
            return PackedByteArray();
        }
        bytes.append_array(packet);
        reader_upload_bytes = packet.size();
    }
    for (const auto &binding : {std::make_pair(spline_header_slot, "_NB.SplineData"),
                                 std::make_pair(mesh_header_slot, "_NB.StaticMeshData"),
                                std::make_pair(distance_header_slot, "_NB.DistanceData")}) {
        if (binding.first < 0)
            continue;
        PackedByteArray packet = parameters.get(binding.second, PackedByteArray());
        if (packet.size() % 16 || packet.size() > INT32_MAX - bytes.size()) {
            error_message = "Invalid spatial data packet size.";
            return {};
        }
        const int32_t base = packet.is_empty() ? 0 : int32_t(bytes.size() / 16);
        std::memcpy(bytes.ptrw() + binding.first * 16, &base, 4);
        bytes.append_array(packet);
        reader_upload_bytes += packet.size();
    }
    if (bytes.size() > parameter_capacity) {
        int64_t next = std::max<int64_t>(bytes.size(), std::min<int64_t>(INT32_MAX, parameter_capacity * 2));
        RID replacement = device->storage_buffer_create(next);
        if (!replacement.is_valid()) {
            error_message = "Cannot grow GPU parameter buffer.";
            return PackedByteArray();
        }
        RID old_buffer = parameter_buffer, old_set = uniforms;
        parameter_buffer = replacement;
        if (!bind_buffers()) {
            device->free_rid(replacement);
            uniforms = old_set;
            parameter_buffer = old_buffer;
            return PackedByteArray();
        }
        device->free_rid(old_set);
        device->free_rid(old_buffer);
        parameter_capacity = next;
    }
    if (device->buffer_update(particles, 0, upload.size(), upload) != OK ||
        device->buffer_update(parameter_buffer, 0, bytes.size(), bytes) != OK) {
        error_message = "GPU storage-buffer upload failed.";
        return PackedByteArray();
    }
    mark("parameters_and_upload");
    int64_t list = device->compute_list_begin();
    device->compute_list_bind_compute_pipeline(list, pipeline);
    device->compute_list_bind_uniform_set(list, uniforms, 0);
    device->compute_list_dispatch(list, uint32_t((count + 63) / 64), 1, 1);
    device->compute_list_end();
    // Synchronous readback submits the pending compute and copy together and
    // waits for both. A separate submit/sync would stall this device twice.
    mark("dispatch_record");
    PackedByteArray output = device->buffer_get_data(particles, 0, upload.size());
    mark("dispatch_and_readback");
    if (output.size() != upload.size()) {
        error_message = "GPU snapshot readback returned an invalid byte count.";
        return PackedByteArray();
    }
    bytes_transferred += reader_upload_bytes;
    return output;
}
bool NBNativeGPUBackend::run_buffer(const Ref<NBNativeGPUParticleBuffer> &buffer, double delta, double time,
                                    double duration, bool local, const Transform3D &source,
                                    const Dictionary &user_values, bool compact) {
    if (buffer.is_null() || !buffer->matches_layout(program)) {
        error_message = "Resident GPU buffer has an incompatible schema.";
        return false;
    }
    if (!buffer->get_count()) {
        // Niagara increments TickCounter for the scheduled stage before
        // skipping dispatches with no instances (NiagaraGpuComputeDispatch).
        if (delta > 0.) last_source_dispatch_counter = reserve_source_dispatches(1);
        return true;
    }
    if (!ensure_local()) return false;
    int64_t started = Time::get_singleton()->get_ticks_usec();
    if (profile_phases)
        phase_timings = Dictionary();
    if (buffer->get_count() > capacity && !resize(buffer->get_count() * 2))
        return false;
    PackedByteArray upload = buffer->dispatch_bytes();
    if (profile_phases)
        phase_timings["resident_prepare"] = Time::get_singleton()->get_ticks_usec() - started;
    PackedByteArray output = dispatch_bytes(upload, buffer->get_count(), delta, time, duration, local, source, user_values);
    if (output.size() != upload.size())
        return false;
    int64_t commit_started = profile_phases ? Time::get_singleton()->get_ticks_usec() : 0;
    TypedArray<String> errors = buffer->commit_output(output, compact);
    if (!errors.is_empty()) {
        error_message = errors[0];
        return false;
    }
    if (profile_phases)
        phase_timings["resident_commit"] = Time::get_singleton()->get_ticks_usec() - commit_started;
    last_dispatch_usec = Time::get_singleton()->get_ticks_usec() - started;
    ++dispatch_count;
    bytes_transferred += upload.size() + output.size() + (8 + Array(program.get("parameters", Array())).size()) * 16;
    return true;
}
bool NBNativeGPUBackend::step_grids(const Dictionary &parameters, const Array &emitter_states,
                                    const Dictionary &volume_state, const Array &scene_colliders) {
    // NiagaraGpuComputeDispatch builds one dispatch per scheduled iteration,
    // even for stages that ultimately have no particles to process. The particle
    // simulation itself already reserved its counter in step().
    const bool trace_grid = has_meta("_nb_trace_grid_publication") && bool(get_meta("_nb_trace_grid_publication"));
    auto account_stages = [&](const Array &schedule) {
        Array iteration_trace;
        int64_t extra = 0;
        for (int i = 0; i < schedule.size(); ++i) {
            Dictionary stage = schedule[i];
            String behavior = stage.get("behavior", "Always");
            if ((source_grid_reset && behavior == "NotOnSimulationReset") ||
                (!source_grid_reset && behavior == "OnSimulationReset"))
                continue;
            Variant enabled = stage.get("enabled", true);
            if (stage.has("enable_binding"))
                enabled = parameters.get(stage["enable_binding"], enabled);
            if (!bool(enabled))
                continue;
            Variant iterations = stage.get("iterations", 1);
            if (stage.has("iteration_binding"))
                iterations = parameters.get(stage["iteration_binding"], iterations);
            const int64_t resolved = std::clamp<int64_t>(int64_t(iterations), 0, 65535);
            extra += resolved;
            if (trace_grid)
                iteration_trace.append(Array::make(i, stage.get("iteration_binding", ""), resolved));
        }
        if (extra > 0)
            reserve_source_dispatches(extra);
        if (trace_grid)
            set_meta("_nb_grid_iterations", iteration_trace);
        source_grid_reset = false;
    };
    if (bool(gas3d_program.get("gas3d", false)) && published_grids.is_valid()) {
        Dictionary frame_data;
        frame_data["parameters"] = parameters;
        if (!scene_colliders.is_empty()) frame_data["colliders"] = scene_colliders;
        frame_data["scatter_cfg"] = gas3d_program.get("scatter_cfg", Dictionary());
        frame_data["compiled_buoyancy"] = gas3d_program.get("compiled_buoyancy", Dictionary());
        String ename = gas3d_program.get("emitter_name", "");
        if (!ename.is_empty() && !volume_state.is_empty()) {
            String pfx = ename + ".";
            if (volume_state.has(pfx + "ScalarGrid"))
                frame_data["scalar_size"] = volume_state[pfx + "ScalarGrid"];
            if (volume_state.has(pfx + "SimGrid"))
                frame_data["sim_size"] = volume_state[pfx + "SimGrid"];
            if (volume_state.has(pfx + "LightingGrid"))
                frame_data["light_size"] = volume_state[pfx + "LightingGrid"];
        }
        String reader = gas3d_program.get("reader_emitter", "");
        if (!reader.is_empty()) {
            Dictionary source_state;
            for (int i = 0; i < emitter_states.size(); ++i) {
                Dictionary cur = emitter_states[i];
                Ref<Resource> em = Dictionary(cur["plan"])["source"];
                if (em.is_valid() && String(em->get("display_name")) == reader) {
                    source_state = cur;
                    break;
                }
            }
            if (!source_state.is_empty()) {
                Object *src_gpu_obj = source_state.get("gpu", nullptr);
                auto *src_native = Object::cast_to<NBNativeGPUBackend>(src_gpu_obj);
                if (src_native && src_native->has_persistent_active() &&
                    bool(source_state.get("gpu_births_only", false))) {
                    Ref<NBNativeGPUPersistent> src_pers = src_native->get_persistent();
                    Dictionary src_prog = src_native->get_program();
                    Array attr_layout = src_prog.get("attribute_layout", Array());
                    int32_t rad_slot = -1, dens_slot = -1, temp_slot = -1, vel_slot = -1, color_slot = -1;
                    for (int a = 0; a < attr_layout.size(); ++a) {
                        Dictionary row = attr_layout[a];
                        String aname = row.get("name", "");
                        int32_t vec4_idx = 48 + int32_t(int64_t(row.get("slot", a)));
                        if (aname == "Particles.fluids_source_radius") rad_slot = vec4_idx;
                        else if (aname == "Particles.fluids_source_density") dens_slot = vec4_idx;
                        else if (aname == "Particles.fluids_source_temperature") temp_slot = vec4_idx;
                        else if (aname == "Particles.fluids_source_velocity") vel_slot = vec4_idx;
                        else if (aname == "Particles.fluids_source_color") color_slot = vec4_idx;
                    }
                    PackedInt32Array layout_meta;
                    layout_meta.resize(7);
                    layout_meta.set(6, color_slot);
                    layout_meta.set(0, int32_t(src_pers->get_stride_vec4()));
                    layout_meta.set(1, rad_slot);
                    layout_meta.set(2, dens_slot);
                    layout_meta.set(3, temp_slot);
                    layout_meta.set(4, vel_slot);
                    layout_meta.set(5, int32_t(std::max<int64_t>(0, src_pers->get_dispatch_upper_bound())));
                    frame_data["gpu_source"] = src_pers;
                    frame_data["gpu_source_layout"] = layout_meta;
                } else {
                    auto view = NBNativeParticleView::for_emitter(source_state);
                    if (view.is_valid() && view->get_errors().is_empty() && view->get_count() > 0) {
                        int64_t pos_h = view->field_handle("position");
                        int64_t col_h = view->field_handle("color");
                        int64_t rad_h = view->attribute_handle("Particles.fluids_source_radius");
                        int64_t dens_h = view->attribute_handle("Particles.fluids_source_density");
                        int64_t temp_h = view->attribute_handle("Particles.fluids_source_temperature");
                        int64_t vel_h = view->attribute_handle("Particles.fluids_source_velocity");
                        const int64_t rgba_h = view->attribute_handle("Particles.fluids_source_color");
                        int64_t cnt = view->get_count();
                        PackedFloat32Array words;
                        words.resize(cnt * nbgrid::gas_particle_words);
                        float *out = words.ptrw();
                        for (int64_t i = 0; i < cnt; ++i, out += nbgrid::gas_particle_words) {
                            Vector3 pt = view->read(pos_h, i);
                            Vector3 v = view->attribute_or(vel_h, i, Vector3());
                            Color col = (col_h >= 0) ? Color(view->read(col_h, i)) : Color(1, 1, 1, 1);
                            out[0] = pt.x; out[1] = pt.y; out[2] = pt.z;
                            out[3] = float(double(view->attribute_or(rad_h, i, 0.0)));
                            out[4] = v.x; out[5] = v.y; out[6] = v.z;
                            out[7] = float(double(view->attribute_or(dens_h, i, 0.0)));
                            out[8] = float(double(view->attribute_or(temp_h, i, 0.0)));
                            out[9] = col.r; out[10] = col.g; out[11] = col.b;
                            // GetColorByIndex returns the module's white default
                            // for a missing source attribute. Tint can be unrelated.
                            const Color rgba = NBNativeValues::color(view->attribute_or(rgba_h, i, Variant()), Color(1, 1, 1, 1));
                            out[12] = rgba.r; out[13] = rgba.g; out[14] = rgba.b; out[15] = rgba.a;
                        }
                        frame_data["particles"] = words.to_byte_array();
                    }
                }
            }
        }
        if (trace_grid && has_meta("_nb_trace_grid_channels"))
            frame_data["trace_channels"] = get_meta("_nb_trace_grid_channels");
        published_grids->step_gas3d(frame_data);
        if (trace_grid) {
            Dictionary trace;
            trace["reader"] = reader;
            trace["has_color"] = gas3d_program.get("has_color", false);
            for (const Variant &key : parameters.keys()) {
                const String k = key;
                if (k.ends_with(".WorldToUnit") || k.ends_with(".LocalPivot") || k.ends_with(".GridLocalPivot"))
                    trace[k] = parameters[key];
            }
            trace["paired_source"] = gas3d_program.get("paired_source", false);
            trace["scatter_cfg"] = frame_data.get("scatter_cfg", Dictionary());
            trace["dispatch"] = last_source_dispatch_counter;
            trace["gpu_source_layout"] = frame_data.get("gpu_source_layout", Variant());
            trace["cpu_source_count"] = PackedByteArray(frame_data.get("particles", PackedByteArray())).size() / nbgrid::gas_particle_bytes;
            trace["scalar_size"] = frame_data.get("scalar_size", Variant());
            trace["sim_size"] = frame_data.get("sim_size", Variant());
            trace["textures"] = get_volume_textures().keys();
            set_meta("_nb_grid_submission", trace);
        }
        account_stages(gas3d_program.get("source_stage_schedule", Array()));
        return true;
    }
    Array stages;
    stages.resize(grid_parameter_layouts.size());
    for (int i = 0; i < stages.size(); ++i) {
        if(grid_parameter_layouts[i].get_type()==Variant::DICTIONARY) {
            PackedByteArray packet;
            error_message=nbgrid::scatter_particles(grid_parameter_layouts[i],emitter_states,parameters,packet);
            if(!error_message.is_empty()) return false;
            stages[i]=packet;
            continue;
        }
        if (grid_parameter_layouts[i].get_type() != Variant::ARRAY)
            continue;
        Array keys = grid_parameter_layouts[i];
        PackedFloat32Array values;
        values.resize(((keys.size() + 3) / 4) * 4);
        values.fill(0.0f);
        for (int j = 0; j < keys.size(); ++j) {
            if (keys[j] == Variant("@iteration")) continue;
            Variant v = parameters.get(keys[j], Variant());
            if ((v.get_type() != Variant::FLOAT && v.get_type() != Variant::INT) ||
                !std::isfinite(float(double(v))) ||
                ((positive_grid_parameters[i] & (uint32_t(1) << j)) && float(double(v)) <= 0.0f)) {
                error_message = "Missing or invalid live grid scalar: " + String(keys[j]);
                return false;
            }
            values.set(j, float(double(v)));
        }
        stages[i] = values.to_byte_array();
    }
    if (published_grids.is_valid())
        published_grids->step(stages);
    else if (device) {
        error_message=grids.step(device, stages);
        if(!error_message.is_empty()) return false;
    }
    if (published_grids.is_valid() || device)
        account_stages(Dictionary(program.get("grid_stages", Dictionary())).get("stages", Array()));
    return true;
}
bool NBNativeGPUBackend::ensure_persistent() {
    if (persistent.is_valid() && persistent->is_initialized())
        return true;
    if (!device_available() || program.is_empty() || distance_header_slot >= 0 || spline_header_slot >= 0 || mesh_header_slot >= 0 || !particle_reader_columns.is_empty())
        return false;
    Ref<NBNativeGPUPersistent> driver;
    driver.instantiate();
    String err = driver->initialize(program);
    if (!err.is_empty()) {
        error_message = err;
        return false;
    }
    persistent = driver;
    if (pending_depth_collision && persistent.is_valid())
        persistent->set_depth_collision(true, depth_collision_restitution, depth_collision_friction,
                                        depth_collision_thickness);
    return true;
}
void NBNativeGPUBackend::set_depth_collision(bool enabled, float restitution, float friction, float thickness_m) {
    pending_depth_collision = enabled;
    depth_collision_restitution = restitution;
    depth_collision_friction = friction;
    depth_collision_thickness = thickness_m;
    if (persistent.is_valid())
        persistent->set_depth_collision(enabled, restitution, friction, thickness_m);
}
void NBNativeGPUBackend::seed_persistent(const PackedByteArray &initial_bytes, int64_t initial_count) {
    if (persistent.is_valid())
        persistent->seed_particles(initial_bytes, initial_count);
}
void NBNativeGPUBackend::reset_persistent() {
    if (persistent.is_valid() && persistent->is_initialized())
        persistent->reset_state();
}
bool NBNativeGPUBackend::step_persistent(const PackedByteArray &birth_bytes, int64_t birth_count,
                                         double delta, double time, double duration, bool local,
                                         const Transform3D &source, const Dictionary &user_values) {
    if (persistent.is_null() || !persistent->is_initialized())
        return false;
    int64_t started = Time::get_singleton()->get_ticks_usec();
    if (profile_phases)
        phase_timings = Dictionary();
    uint32_t counter = reserve_source_dispatches(1);
    last_source_dispatch_counter = counter;
    Dictionary parameters = user_values.duplicate();
    int32_t signed_counter;
    std::memcpy(&signed_counter, &counter, 4);
    parameters["_NB.GPU.DispatchCounter"] = signed_counter;
    PackedFloat32Array floats = parameter_data(delta, time, duration, 0, local, source, parameters);
    PackedByteArray bytes = floats.to_byte_array();
    Array definitions = program.get("parameters", Array());
    for (int n = 0; n < definitions.size(); ++n) {
        Dictionary definition = definitions[n];
        if (definition.get("type", "") == Variant("int")) {
            uint32_t value = uint32_t(int64_t(parameters.get(definition.get("name", ""), 0)));
            std::memcpy(bytes.ptrw() + (8 + n) * 16, &value, 4);
        }
    }
    if (pending_depth_collision)
        persistent->set_depth_effect_transform(local ? source : Transform3D());
    if (!persistent->step(birth_bytes, birth_count, bytes)) {
        error_message = persistent->get_error();
        return false;
    }
    last_dispatch_usec = Time::get_singleton()->get_ticks_usec() - started;
    if (profile_phases)
        phase_timings["persistent_enqueue"] = last_dispatch_usec;
    ++dispatch_count;
    bytes_transferred += birth_bytes.size() + bytes.size();
    return true;
}
void NBNativeGPUBackend::pack_sprites_persistent(const NBGPUSpritePackParams &params,
                                                 const PackedByteArray &cpu_sprites_bytes,
                                                 int64_t pre_count, int64_t post_count) {
    if (persistent.is_valid() && persistent->is_initialized())
        persistent->pack_sprites(params, cpu_sprites_bytes, pre_count, post_count);
}
bool NBNativeGPUBackend::readback_persistent(PackedByteArray &out_bytes, int64_t &out_count) {
    if (persistent.is_null() || !persistent->is_initialized())
        return false;
    return persistent->readback(out_bytes, out_count);
}
void NBNativeGPUBackend::dispose() {
    local_pending = false;
    if (persistent.is_valid()) {
        persistent->dispose();
        persistent.unref();
    }
    if (published_grids.is_valid()) {
        published_grids->dispose();
        published_grids.unref();
        volume_textures.clear();
    }
    if (device) {
        if (RenderingServer::get_singleton() && RenderingServer::get_singleton()->get_rendering_device()) {
            grids.clear(device);
            for (RID handle : {uniforms, pipeline, particles, parameter_buffer, shader, output_count})
                if (handle.is_valid())
                    device->free_rid(handle);
            for (RID handle : field_textures)
                if (handle.is_valid())
                    device->free_rid(handle);
            for (RID handle : field_samplers)
                if (handle.is_valid())
                    device->free_rid(handle);
        }
        release_shared_local_rd(device);
        device = nullptr;
    }
    field_textures.clear();
    field_samplers.clear();
    uniforms = RID();
    pipeline = RID();
    particles = RID();
    parameter_buffer = RID();
    shader = RID();
    output_count = RID();
    capacity = 0;
}
PackedByteArray NBNativeGPUBackend::pack(const Array &values) const {
    return NBNativeGPUBuffers::pack(values, program);
}
bool NBNativeGPUBackend::unpack(const PackedByteArray &bytes, const Array &values) const {
    return NBNativeGPUBuffers::unpack(bytes, values, program);
}
PackedFloat32Array NBNativeGPUBackend::parameter_data(double delta, double time, double duration,
                                                      int64_t count, bool local, const Transform3D &source,
                                                      const Dictionary &values) const {
    return NBNativeGPUBuffers::parameters(program, delta, time, duration, count, local, source, values);
}
void clear_gpu_backend_spirv_cache() {
    loaded_pack = false;
    delete packaged_spirv;
    packaged_spirv = nullptr;
    std::lock_guard<std::mutex> lk(g_gpu_backend_spirv_mutex);
    g_gpu_backend_spirv_cache.clear();
}
} // namespace godot
