#include "material_compiler.h"
#include <godot_cpp/classes/config_file.hpp>
#include <godot_cpp/classes/image_texture3d.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/hashing_context.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <algorithm>
namespace godot {
bool NBNativeMaterialCompiler::verified_unbiased_full_chain(const Dictionary &descriptor,
                                                            const Ref<Texture2D> &texture) {
    if (int64_t(descriptor.get("lod_bias", 0)) >= 0 || texture.is_null())
        return false;
    Dictionary build = descriptor.get("native_texture_build", Dictionary()),
               observed = build.get("verified_residency", Dictionary()),
               evidence = descriptor.get("native_texture_evidence", Dictionary()),
               native = texture->get_meta("angara_fx_native_texture", Dictionary());
    if (evidence.is_empty() ||
        native.get("package_sha256", Variant()) != evidence.get("package_sha256", Variant()) ||
        !bool(native.get("native_bytes_preserved", false)))
        return false;
    bool paired = false;
    Array records = native.get("capture_evidence", Array());
    for (int64_t i = 0; i < records.size(); ++i) {
        Dictionary record = records[i];
        if (record.get("file", Variant()) ==
                Variant(NBNativeTextureBuilder::project_path(nbmaterial::text(evidence, "manifest"))) &&
            record.get("sha256", Variant()) == evidence.get("manifest_sha256", Variant()))
            paired = true;
    }
    if (!paired || !nbdocument::equal(observed.get("asset_lod_bias", -1), 0) ||
        bool(observed.get("virtual_streaming", true)) || !bool(observed.get("resource_state_valid", false)) ||
        !bool(observed.get("fully_streamed_in", false)))
        return false;
    int64_t count = native.get("mip_count", 0);
    Ref<Image> image = texture->get_image();
    return count > 0 && image.is_valid() && image->get_mipmap_count() + 1 == count &&
           nbdocument::equal(observed.get("asset_mips", Variant()), count) &&
           nbdocument::equal(observed.get("resident_mips", Variant()), count) &&
           nbdocument::equal(observed.get("resource_max_mips", Variant()), count);
}
namespace nbmaterial {
// These imported formats expose both linear and sRGB views through RenderingDevice.
static bool has_srgb_view(const String &format) {
    return format == "PF_DXT1" || format == "PF_DXT5" || format == "PF_BC7" ||
           format == "PF_B8G8R8A8" || format == "PF_R8G8B8A8";
}
String Context::sampler_filter_hint(const Dictionary &descriptor, bool no_mips) {
    String effective = text(descriptor, "effective_sampler_filter")
                           .trim_prefix("ETextureSamplerFilter::")
                           .trim_prefix("SF_"),
           filter = text(descriptor, "filter");
    if (effective.is_empty()) {
        if (filter.contains("TF_NEAREST"))
            effective = "Point";
        else if (filter.contains("TF_TRILINEAR"))
            effective = "Trilinear";
        else if (filter.contains("TF_BILINEAR"))
            effective = "Bilinear";
        else if (filter.contains("TF_DEFAULT")) {
            require("source_texture_group_filter_requires_comparison");
            return String("filter_linear") + (no_mips ? "" : "_mipmap");
        } else
            error("texture_filter", "Unsupported explicit texture filter: " + filter);
    }
    bool nearest = ProjectSettings::get_singleton()->get_setting(
        "rendering/textures/default_filters/use_nearest_mipmap_filter", false);
    if (effective == "AnisotropicPoint" || effective == "AnisotropicLinear") {
        int64_t level = ProjectSettings::get_singleton()->get_setting(
            "rendering/textures/default_filters/anisotropic_filtering_level", 2);
        Variant source = descriptor.get("source_max_anisotropy", Variant());
        require("source_anisotropic_filter:" + effective +
                ";Godot_max=" + String::num_int64(1LL << CLAMP(level, int64_t(0), int64_t(4))) +
                ";source_max=" + source.stringify() + ";mip_filter_backend_requires_comparison");
        if (nbdocument::number(source) && double(source) <= 1) {
            Dictionary evidence = descriptor.get("native_texture_evidence", Dictionary());
            String backend = text(evidence, "graphics_mode");
            if (effective == "AnisotropicPoint" && !backend.begins_with("D3D12"))
                error("texture_filter",
                      "Disabled native anisotropy needs a verified backend mip-filter rule.");
            if (nearest && !no_mips)
                require("disabled_source_anisotropy_requires_linear_mip_filter");
            return String("filter_linear") + (no_mips ? "" : "_mipmap");
        }
        return "filter_linear_mipmap_anisotropic";
    }
    if (effective != "Point" && effective != "Bilinear" && effective != "Trilinear") {
        error("texture_filter", "Unrecognized effective native sampler filter: " + effective);
        return "filter_linear";
    }
    if (!no_mips && nearest != (effective != "Trilinear"))
        require("source_sampler_mip_filter:" + effective +
                ";requires_Godot_use_nearest_mipmap_filter=" + Variant(effective != "Trilinear").stringify());
    return String(effective == "Point" ? "filter_nearest" : "filter_linear") + (no_mips ? "" : "_mipmap");
}
Dictionary Context::volume_texture(const Dictionary &node, const Dictionary &scope,
                                   const Dictionary &descriptor, const String &source,
                                   const String &parameter) {
    Dictionary props = node["properties"], pins = node["inputs"],
               images = descriptor.get("source_images", Dictionary());
    String sampler = text(props, "SamplerType"), mode = text(props, "MipValueMode", "TMVM_None"),
           sampler_source = text(props, "SamplerSource", "SSM_FromTextureAsset");
    String address = text(descriptor, "address_mode");
    bool shared =
        sampler_source == "SSM_Clamp_WorldGroupSettings" || sampler_source == "SSM_Wrap_WorldGroupSettings";
    bool wrap = shared ? sampler_source == "SSM_Wrap_WorldGroupSettings" : address.contains("TA_WRAP");
    const bool is_placeholder_volume =
        !parameter.is_empty() && (source.contains("DefaultVolumeTexture") || source.contains("VolumeToRender"));
    if ((!shared && (sampler_source != "SSM_FromTextureAsset" || (!wrap && !address.contains("TA_CLAMP")))) ||
        (mode != "TMVM_None" && mode != "TMVM_MipLevel") ||
        (!is_placeholder_volume &&
         ((sampler != "SAMPLERTYPE_LinearColor" && sampler != "SAMPLERTYPE_Masks") ||
          descriptor.get("srgb", true) ||
          !text(descriptor, "mip_gen_settings").replace("_", "").to_lower().contains("nomipmaps"))) ||
        int(descriptor.get("lod_bias", 0)) != 0 || int(descriptor.get("num_cinematic_mip_levels", 0)) != 0) {
        error("volume_sampling", "Unsupported volume addressing, decode or mip chain: " + source);
        return constant(0.0);
    }
    if (is_placeholder_volume)
        require("volume_placeholder_replaced_at_runtime:" + source);
    if (shared) require("source_shared_world_sampler_filter_requires_comparison:" + source);
    require("volume_source_mip0_preserved;platform_texture_build_requires_comparison:" + source);
    String filter = shared ? "filter_linear" : sampler_filter_hint(descriptor, true);
    String key = "volume:" + source + ":" + parameter + ":" + filter + (wrap ? ":wrap" : ":clamp");
    String uniform = text(uniform_keys, key);
    if (uniform.is_empty()) {
        String base = "t" + String::num_int64(uniform_keys.size());
        uniform = text(options, "symbol_prefix") + base;
        uniform_keys[key] = uniform;
        aliases[uniform] = base;
        bool force_clamp_vol = !parameter.is_empty();
        declarations.append("uniform sampler3D " + uniform + " : " + filter +
                            ((!force_clamp_vol && wrap) ? ", repeat_enable;" : ", repeat_disable;"));
        if (bool(options.get("embedded", false))) {
            Dictionary values = options.get("values", Dictionary());
            // A newly reachable volume parameter has no sealed sampler ordinal.
            // Bind by source and name so inserting ColorTexture cannot shift SimRT.
            Dictionary volumes = options.get("renderer_volumes", Dictionary());
            Ref<Texture3D> texture = !options.has("renderer_volumes") ? values.get(base, Variant())
                : volumes.get(source + String(":") + parameter, volumes.get(source, Variant()));
            if (texture.is_null())
                error("volume_uniform", "Missing embedded volume: " + source);
            uniforms[uniform] = texture;
        } else {
            Array slices = images.get("slices", Array());
            int w = images.get("width", 0), h = images.get("height", 0), d = images.get("source_slices", 0);
            if (text(descriptor, "status") != "exported" || text(images, "layout") != "source_slices" ||
                text(images, "exported_pixels") != "source_mip0" ||
                int(images.get("source_blocks", 0)) != 1 || int(images.get("source_layers", 0)) != 1 ||
                w < 1 || h < 1 || d < 1 || d != slices.size()) {
                error("volume_layout", "Incomplete volume source slices: " + source);
                return constant(0.0);
            }
            TypedArray<Ref<Image>> layers;
            Image::Format format = Image::FORMAT_MAX;
            Dictionary hashes = property("source_hashes");
            for (int z = 0; z < d; ++z) {
                Dictionary slice = slices[z];
                String path = NBNativeMaterialGraphLoader::project_path(text(slice, "file"));
                String hash = text(slice, "sha256");
                if (int(slice.get("index", -1)) != z || !bool(slice.get("saved", false)) ||
                    hash.length() != 64 || !FileAccess::file_exists(path) ||
                    FileAccess::get_sha256(path) != hash) {
                    error("volume_slice", "Volume source slice index or digest mismatch: " + path);
                    return constant(0.0);
                }
                Ref<Image> image = Image::load_from_file(path);
                if (image.is_null() || image->get_width() != w || image->get_height() != h ||
                    (z > 0 && image->get_format() != format)) {
                    error("volume_slice", "Inconsistent volume slice size or format: " + path);
                    return constant(0.0);
                }
                format = image->get_format();
                layers.append(image);
                hashes[path] = hash;
            }
            Ref<ImageTexture3D> texture;
            texture.instantiate();
            if (texture->create(format, w, h, d, false, layers) != OK) {
                error("volume_texture", "Could not create the volume texture: " + source);
                return constant(0.0);
            }
            uniforms[uniform] = texture;
        }
        bindings.append(dict({{"kind", "volume_texture"},
                              {"parameter", parameter},
                              {"uniform", uniform},
                              {"source_path", source}}));
    }
    if (bool(node.get("raw_sampler", false)))
        return dict({{"code", uniform}, {"channels", -1}, {"texture_type", "Texture3D"}});
    Dictionary coords = input(node, "Coordinates", scope, constant(0.0));
    if (!pins.has("Coordinates") || width(coords) != 3) {
        error("volume_coordinates", "Volume texture sampling requires three coordinates: " + source);
        return constant(0.0);
    }
    if (mode == "TMVM_MipLevel") {
        Dictionary mip = input(node, "MipValue", scope, constant(props.get("ConstMipValue", 0.0)));
        return expression("textureLod(" + uniform + ", " + code(coords) + ", " + code(cast(mip, 1)) + ")", 4);
    }
    if (scope.get("stage", Variant()) == Variant("vertex"))
        return expression("textureLod(" + uniform + ", " + code(coords) + ", 0.0)", 4);
    return expression("texture(" + uniform + ", " + code(coords) + ")", 4);
}
Dictionary Context::cube_texture(const Dictionary &n, const Dictionary &scope,
                                 const Dictionary &descriptor, const String &key,
                                 const String &parameter) {
    Dictionary p = n["properties"], pins = n["inputs"];
    bool embedded = options.get("embedded", false);
    String raw_file = text(descriptor, "file");
    String file = raw_file.is_empty() ? String() : NBNativeMaterialGraphLoader::project_path(raw_file);
    Dictionary built_platform = descriptor.get("built_platform", Dictionary());
    Dictionary source_images = descriptor.get("source_images", Dictionary());
    Array source_slices = source_images.get("slices", Array());
    bool has_built_stream = !built_platform.is_empty() &&
                            text(built_platform, "status") == "exported" &&
                            !text(built_platform, "encoded_file").is_empty() &&
                            !text(built_platform, "encoded_sha256").is_empty();
    if (descriptor.get("status", Variant()) != Variant("exported")) {
        error("texture_provenance", "TextureCube dependency status is not exported: " + key);
        return constant(list({0.0, 0.0, 0.0, 1.0}));
    }
    Ref<Resource> loaded;
    if (!embedded) {
        Dictionary hashes = property("source_hashes");
        if (has_built_stream) {
            String bp_file = NBNativeMaterialGraphLoader::project_path(text(built_platform, "encoded_file"));
            String bp_sha = text(built_platform, "encoded_sha256");
            if (bp_file.is_empty() || !FileAccess::file_exists(bp_file) || FileAccess::get_sha256(bp_file) != bp_sha) {
                error("texture_provenance", "TextureCube built_platform stream failed SHA-256 validation: " + key);
                return constant(list({0.0, 0.0, 0.0, 1.0}));
            }
            Ref<FileAccess> stream = FileAccess::open(bp_file, FileAccess::READ);
            if (stream.is_null()) {
                error("texture_provenance", "Could not open TextureCube built_platform stream: " + key);
                return constant(list({0.0, 0.0, 0.0, 1.0}));
            }
            int64_t total_len = int64_t(stream->get_length());
            if (built_platform.has("encoded_bytes") &&
                !nbdocument::equal(total_len, built_platform.get("encoded_bytes", Variant()))) {
                error("texture_provenance", "TextureCube built_platform stream size mismatch: " + key);
                return constant(list({0.0, 0.0, 0.0, 1.0}));
            }
            String fmt_name = text(built_platform, "pixel_format");
            nbtexture::Format fmt;
            if (!nbtexture::format(fmt_name, fmt)) {
                error("texture_provenance", "Unsupported TextureCube built_platform format: " + fmt_name + " (" + key + ")");
                return constant(list({0.0, 0.0, 0.0, 1.0}));
            }
            Array mips = built_platform.get("mips", Array());
            if (mips.is_empty()) {
                error("texture_provenance", "TextureCube built_platform has no mip entries: " + key);
                return constant(list({0.0, 0.0, 0.0, 1.0}));
            }
            Dictionary first_mip = mips[0];
            int64_t base_w = int64_t(first_mip.get("size_x", 0));
            int64_t base_h = int64_t(first_mip.get("size_y", 0));
            int64_t first_z = int64_t(first_mip.get("size_z", 1));
            if (base_w < 1 || base_h < 1 || base_w > 16384 || base_h > 16384) {
                error("texture_provenance", "Invalid TextureCube base dimensions: " + key);
                return constant(list({0.0, 0.0, 0.0, 1.0}));
            }
            PackedByteArray face_buffers[6];
            bool use_mipmaps = false;
            if (first_z == 6) {
                use_mipmaps = mips.size() > 1;
                for (int64_t level = 0; level < mips.size(); ++level) {
                    Dictionary mip = mips[level];
                    int64_t mw = MAX(int64_t(1), base_w >> level);
                    int64_t mh = MAX(int64_t(1), base_h >> level);
                    int64_t face_bytes = ((mw + fmt.block - 1) / fmt.block) * ((mh + fmt.block - 1) / fmt.block) * fmt.bytes;
                    int64_t expected_bytes = face_bytes * 6;
                    int64_t offset = int64_t(mip.get("byte_offset", -1));
                    if (int64_t(mip.get("size_z", 0)) != 6 ||
                        !nbdocument::equal(mip.get("encoded_bytes", Variant()), expected_bytes) ||
                        offset < 0 || offset + expected_bytes > total_len) {
                        error("texture_provenance", "Invalid TextureCube mip layout at level " + String::num_int64(level) + ": " + key);
                        return constant(list({0.0, 0.0, 0.0, 1.0}));
                    }
                    stream->seek(uint64_t(offset));
                    PackedByteArray raw = stream->get_buffer(expected_bytes);
                    if (int64_t(raw.size()) != expected_bytes) {
                        error("texture_provenance", "Truncated TextureCube stream read: " + key);
                        return constant(list({0.0, 0.0, 0.0, 1.0}));
                    }
                    String mip_sha256 = text(mip, "encoded_sha256");
                    if (!mip_sha256.is_empty() && NBNativeTextureBuilder::hash_bytes(raw) != mip_sha256) {
                        error("texture_provenance", "TextureCube mip SHA-256 mismatch at level " + String::num_int64(level) + ": " + key);
                        return constant(list({0.0, 0.0, 0.0, 1.0}));
                    }
                    String mip_sha1 = text(mip, "encoded_sha1").to_lower();
                    if (!mip_sha1.is_empty() &&
                        NBNativeTextureBuilder::hash_bytes(raw, HashingContext::HASH_SHA1).to_lower() != mip_sha1) {
                        error("texture_provenance", "TextureCube mip SHA-1 mismatch at level " + String::num_int64(level) + ": " + key);
                        return constant(list({0.0, 0.0, 0.0, 1.0}));
                    }
                    for (int f = 0; f < 6; ++f) {
                        PackedByteArray slice = raw.slice(f * face_bytes, (f + 1) * face_bytes);
                        if (fmt_name == "PF_B8G8R8A8") {
                            uint8_t *px = slice.ptrw();
                            for (int64_t k = 0; k + 3 < slice.size(); k += 4)
                                std::swap(px[k], px[k + 2]);
                        }
                        face_buffers[f].append_array(slice);
                    }
                }
            } else if (mips.size() == 6 || (mips.size() > 6 && mips.size() % 6 == 0)) {
                int64_t mips_per_face = mips.size() / 6;
                use_mipmaps = mips_per_face > 1;
                for (int64_t idx = 0; idx < mips.size(); ++idx) {
                    Dictionary mip = mips[idx];
                    int f = int(mip.get("face", idx / mips_per_face));
                    int64_t level = int64_t(mip.get("level", idx % mips_per_face));
                    if (f < 0 || f >= 6) {
                        error("texture_provenance", "Invalid TextureCube face index: " + key);
                        return constant(list({0.0, 0.0, 0.0, 1.0}));
                    }
                    int64_t mw = MAX(int64_t(1), base_w >> level);
                    int64_t mh = MAX(int64_t(1), base_h >> level);
                    int64_t expected_bytes = ((mw + fmt.block - 1) / fmt.block) * ((mh + fmt.block - 1) / fmt.block) * fmt.bytes;
                    int64_t offset = int64_t(mip.get("byte_offset", -1));
                    if (!nbdocument::equal(mip.get("encoded_bytes", Variant()), expected_bytes) ||
                        offset < 0 || offset + expected_bytes > total_len) {
                        error("texture_provenance", "Invalid TextureCube face mip layout: " + key);
                        return constant(list({0.0, 0.0, 0.0, 1.0}));
                    }
                    stream->seek(uint64_t(offset));
                    PackedByteArray raw = stream->get_buffer(expected_bytes);
                    if (int64_t(raw.size()) != expected_bytes) {
                        error("texture_provenance", "Truncated TextureCube face read: " + key);
                        return constant(list({0.0, 0.0, 0.0, 1.0}));
                    }
                    String mip_sha256 = text(mip, "encoded_sha256");
                    if (!mip_sha256.is_empty() && NBNativeTextureBuilder::hash_bytes(raw) != mip_sha256) {
                        error("texture_provenance", "TextureCube face SHA-256 mismatch: " + key);
                        return constant(list({0.0, 0.0, 0.0, 1.0}));
                    }
                    String mip_sha1 = text(mip, "encoded_sha1").to_lower();
                    if (!mip_sha1.is_empty() &&
                        NBNativeTextureBuilder::hash_bytes(raw, HashingContext::HASH_SHA1).to_lower() != mip_sha1) {
                        error("texture_provenance", "TextureCube face SHA-1 mismatch: " + key);
                        return constant(list({0.0, 0.0, 0.0, 1.0}));
                    }
                    if (fmt_name == "PF_B8G8R8A8") {
                        uint8_t *px = raw.ptrw();
                        for (int64_t k = 0; k + 3 < raw.size(); k += 4)
                            std::swap(px[k], px[k + 2]);
                    }
                    face_buffers[f].append_array(raw);
                }
            } else {
                error("texture_provenance", "Unsupported TextureCube built_platform face/mip layout: " + key);
                return constant(list({0.0, 0.0, 0.0, 1.0}));
            }
            TypedArray<Image> face_images;
            for (int f = 0; f < 6; ++f) {
                Ref<Image> face = Image::create_from_data(int(base_w), int(base_h), use_mipmaps, fmt.image, face_buffers[f]);
                if (face.is_null() || face->is_empty()) {
                    error("texture_provenance", "Failed to build TextureCube face image " + String::num_int64(f) + ": " + key);
                    return constant(list({0.0, 0.0, 0.0, 1.0}));
                }
                face_images.append(face);
            }
            Variant cube_v = ClassDB::instantiate("Cubemap");
            Ref<Resource> cubemap = cube_v;
            if (cubemap.is_null() || Error(int64_t(cubemap->call("create_from_images", face_images))) != OK) {
                error("texture_provenance", "Failed to create Godot Cubemap from built_platform faces: " + key);
                return constant(list({0.0, 0.0, 0.0, 1.0}));
            }
            loaded = cubemap;
            hashes[bp_file] = bp_sha;
        } else if (source_slices.size() == 6) {
            TypedArray<Image> face_images;
            int w = 0, h = 0;
            Image::Format img_fmt = Image::FORMAT_MAX;
            for (int f = 0; f < 6; ++f) {
                Dictionary slice = source_slices[f];
                String spath = NBNativeMaterialGraphLoader::project_path(text(slice, "file"));
                String ssha = text(slice, "sha256");
                if (spath.is_empty() || !FileAccess::file_exists(spath) ||
                    (!ssha.is_empty() && FileAccess::get_sha256(spath) != ssha)) {
                    error("texture_provenance", "TextureCube source_images slice failed validation: " + spath);
                    return constant(list({0.0, 0.0, 0.0, 1.0}));
                }
                Ref<Image> img = Image::load_from_file(spath);
                if (img.is_null() || img->is_empty()) {
                    error("texture_provenance", "Failed to load TextureCube source_images slice: " + spath);
                    return constant(list({0.0, 0.0, 0.0, 1.0}));
                }
                if (f == 0) {
                    w = img->get_width();
                    h = img->get_height();
                    img_fmt = img->get_format();
                } else if (img->get_width() != w || img->get_height() != h || img->get_format() != img_fmt) {
                    error("texture_provenance", "Inconsistent TextureCube source_images slice dimensions/format: " + spath);
                    return constant(list({0.0, 0.0, 0.0, 1.0}));
                }
                face_images.append(img);
                if (!ssha.is_empty())
                    hashes[spath] = ssha;
            }
            Variant cube_v = ClassDB::instantiate("Cubemap");
            Ref<Resource> cubemap = cube_v;
            if (cubemap.is_null() || Error(int64_t(cubemap->call("create_from_images", face_images))) != OK) {
                error("texture_provenance", "Failed to create Godot Cubemap from source_images slices: " + key);
                return constant(list({0.0, 0.0, 0.0, 1.0}));
            }
            loaded = cubemap;
        } else if (!file.is_empty()) {
            if (!FileAccess::file_exists(file) ||
                (!text(descriptor, "sha256").is_empty() &&
                 Variant(FileAccess::get_sha256(file)) != descriptor.get("sha256", ""))) {
                error("texture_provenance", "TextureCube file/SHA-256 validation failed: " + key);
                return constant(list({0.0, 0.0, 0.0, 1.0}));
            }
            if (ResourceLoader::get_singleton()->exists(file))
                loaded = ResourceLoader::get_singleton()->load(file);
            if (!text(descriptor, "sha256").is_empty())
                hashes[file] = descriptor["sha256"];
        } else {
            error("texture_provenance", "TextureCube dependency has no valid built_platform, 6-slice source_images, or file: " + key);
            return constant(list({0.0, 0.0, 0.0, 1.0}));
        }
    }
    String sampler = text(p, "SamplerType", "SAMPLERTYPE_Color");
    bool srgb = bool(descriptor.get("srgb", true));
    bool use_srgb = srgb && (sampler == "SAMPLERTYPE_Color" || sampler == "SAMPLERTYPE_Grayscale" ||
                             has_srgb_view(text(built_platform, "pixel_format")) ||
                             (!parameter.is_empty() && descriptor.has("srgb")));
    bool is_cubemap = embedded ? (text(descriptor, "class") == "TextureCube" || has_built_stream || source_slices.size() == 6)
                               : (loaded.is_valid() && loaded->is_class("Cubemap"));
    String uniform_key = "cube:" + key + ":" + sampler + ":" + parameter + (is_cubemap ? ":cube" : ":2d");
    String uniform = text(uniform_keys, uniform_key);
    if (uniform.is_empty()) {
        String base = "t" + String::num_int64(uniform_keys.size());
        uniform = text(options, "symbol_prefix") + base;
        aliases[uniform] = base;
        uniform_keys[uniform_key] = uniform;
        TypedArray<String> hints;
        if (use_srgb)
            hints.append("source_color");
        hints.append("filter_linear_mipmap");
        if (is_cubemap) {
            declarations.append("uniform samplerCube " + uniform + " : " + join(hints, ", ") + ";");
        } else {
            hints.append("repeat_enable");
            declarations.append("uniform sampler2D " + uniform + " : " + join(hints, ", ") + ";");
        }
        if (embedded) {
            Dictionary values = options.get("values", Dictionary());
            Dictionary remap = options.get("renderer_textures", Dictionary());
            uniforms[uniform] = options.has("renderer_textures")
                                    ? remap.get(key + String(":") + parameter, remap.get(key, Variant()))
                                    : values.get(base, Variant());
            if (options.has("renderer_textures") && uniforms[uniform].get_type() == Variant::NIL)
                error("cube_uniform", "Missing embedded cube texture: " + key);
        } else if (loaded.is_valid()) {
            uniforms[uniform] = loaded;
        }
        bindings.append(dict({{"kind", is_cubemap ? "cube_texture" : "texture"},
                              {"parameter", parameter},
                              {"uniform", uniform},
                              {"source_path", key}}));
    }
    if (bool(n.get("raw_sampler", false)))
        return dict({{"code", uniform}, {"channels", -1}, {"texture_type", "TextureCube"}});
    Dictionary dir;
    if (pins.has("Coordinates")) {
        dir = cast(input(n, "Coordinates", scope, constant(list({0.0, 0.0, 1.0}))), 3);
    } else {
        feature("world");
        bool vertex = scope.get("stage", Variant()) == Variant("vertex");
        String view_dir = vertex ? "normalize((MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz - CAMERA_POSITION_WORLD)"
                                 : "normalize((INV_VIEW_MATRIX * vec4(VERTEX, 1.0)).xyz - CAMERA_POSITION_WORLD)";
        String wnrm = vertex ? "normalize(MODEL_NORMAL_MATRIX * NORMAL)" : "normalize(nb_original_world_normal)";
        dir = expression("nb_to_ue_direction(reflect(" + view_dir + ", " + wnrm + "))", 3);
    }
    String mip_mode = text(p, "MipValueMode", "TMVM_None");
    bool use_explicit_mip = (mip_mode == "TMVM_MipLevel") &&
                            (pins.has("MipValue") || int64_t(p.get("ConstMipValue", -1)) >= 0);
    String dir_code = "normalize(" + code(dir) + " + vec3(0.0, 0.0, 0.000001))";
    if (is_cubemap) {
        feature("world");
        // Built platform faces are uploaded unchanged in +X,-X,+Y,-Y,+Z,-Z order.
        // Common.ush TextureCubeSample passes the graph's UE vector straight to Sample.
        String gdir = code(dir);
        if (use_explicit_mip) {
            Dictionary mip = cast(input(n, "MipValue", scope, constant(p.get("ConstMipValue", 0.0))), 1);
            return expression("textureLod(" + uniform + ", " + gdir + ", " + code(mip) + ")", 4);
        }
        return expression("texture(" + uniform + ", " + gdir + ")", 4);
    }
    // Equirectangular / lat-long 2D projection fallback for TextureCube exported as 2D texture.
    String dvar = "nb_cdir_" + String::num_int64(serial++);
    body.append("vec3 " + dvar + " = " + dir_code + ";");
    String equirect_uv = "vec2(atan(" + dvar + ".y, " + dvar + ".x) * 0.15915494 + 0.5, "
                         "asin(clamp(" + dvar + ".z, -1.0, 1.0)) * -0.31830989 + 0.5)";
    if (use_explicit_mip) {
        Dictionary mip = cast(input(n, "MipValue", scope, constant(p.get("ConstMipValue", 0.0))), 1);
        return expression("textureLod(" + uniform + ", " + equirect_uv + ", " + code(mip) + ")", 4);
    }
    return expression("texture(" + uniform + ", " + equirect_uv + ")", 4);
}
Dictionary Context::texture(const Dictionary &n, const Dictionary &scope, const Dictionary &raw_object) {
    Dictionary p = n["properties"], inputs = n["inputs"], parameters = property("parameters"),
               texture_parameters = parameters["texture"];
    String op = n["op"], path = text(p, "Texture");
    bool sub_uv = op == "ParticleSubUV" || op == "TextureSampleParameterSubUV",
         texture_parameter = op == "TextureSampleParameter2D" || op == "TextureSampleParameterVolume" ||
                             op == "TextureSampleParameterSubUV" || op == "TextureSampleParameterCube";
    Dictionary texture_object = raw_object;
    if (!raw_object.is_empty())
        path = text(raw_object, "texture");
    else if (inputs.has("TextureObject") && op != "TextureSampleParameterSubUV") {
        texture_object =
            input(n, "TextureObject", scope, dict({{"code", ""}, {"channels", -1}, {"texture", ""}}));
        if (width(texture_object) != -1)
            error("texture_object_type", "TextureObject input is not a texture reference.");
        path = text(texture_object, "texture");
    }
    String name = Variant(texture_object.get("parameter", p.get("ParameterName", "Param"))).stringify();
    if (texture_parameter)
        path = Variant(texture_parameters.get(name, path)).stringify();
    path = NBNativeMaterialGraphLoader::asset_path(path);
    String key = NBNativeMaterialGraphLoader::manifest_key(property("texture_dependencies"), path);
    if (key.is_empty()) {
        if (op == "TextureSampleParameterCube")
            return expression("vec4(0.5, 0.5, 0.5, 1.0)", 4);
        error("texture_missing", "Texture dependency is unresolved: " + path);
        return constant(list({0.0, 0.0, 0.0, 0.0}));
    }
    Dictionary dependencies = property("texture_dependencies"), descriptor = dependencies[key];
    // A connected TextureObject supplies the effective sampler type, including
    // through function inputs. The sample still owns filtering and mip policy.
    Dictionary sample_node = n;
    if (texture_object.has("sampler_type")) {
        p = p.duplicate(false);
        p["SamplerType"] = texture_object["sampler_type"];
        sample_node = n.duplicate(false);
        sample_node["properties"] = p;
    }
    String desc_class = text(descriptor, "class");
    if (desc_class == "VolumeTexture" && (op == "TextureSample" || op == "TextureSampleParameterVolume"))
        return volume_texture(sample_node, scope, descriptor, key, texture_parameter || !texture_object.is_empty() ? name : String());
    if (desc_class == "TextureCube" || op == "TextureSampleParameterCube")
        return cube_texture(sample_node, scope, descriptor, key, texture_parameter || !texture_object.is_empty() ? name : String());
    if (op == "TextureSampleParameterVolume") {
        error("volume_type", "A volume parameter requires a VolumeTexture: " + key);
        return constant(0.0);
    }
    for (const char *required : {"srgb", "address_x", "address_y", "filter"})
        if (!descriptor.has(required))
            error("texture_metadata", String("Texture native metadata lacks ") + required + ": " + key);
    if (!descriptor.has("mip_gen_settings"))
        require("source_mip_generation_not_recorded:" + key);
    if (!descriptor.has("lod_bias") || !descriptor.has("num_cinematic_mip_levels"))
        require("source_texture_LOD_bias_not_fully_recorded:" + key);
    String file = NBNativeMaterialGraphLoader::project_path(text(descriptor, "file"));
    bool embedded = options.get("embedded", false);
    if ((desc_class != "Texture2D" && desc_class != "CurveLinearColorAtlas") ||
        descriptor.get("status", Variant()) != Variant("exported") ||
        (!embedded && (!FileAccess::file_exists(file) ||
                       Variant(FileAccess::get_sha256(file)) != descriptor.get("sha256", "")))) {
        error("texture_provenance", "Texture2D dependency failed type/status/SHA-256 validation: " + key);
        return constant(list({0.0, 0.0, 0.0, 0.0}));
    }
    String mip_mode = text(p, "MipValueMode", "TMVM_None");
    if (mip_mode != "TMVM_None" && mip_mode != "TMVM_MipLevel" && mip_mode != "TMVM_MipBias")
        error("texture_sampling", "Unsupported explicit mip mode: " + mip_mode);
    if (mip_mode == "TMVM_MipBias" && scope.get("stage", Variant()) == Variant("vertex"))
        error("texture_sampling", "Implicit derivatives for mip bias require fragment sampling.");
    String sampler_source = text(p, "SamplerSource", "SSM_FromTextureAsset");
    if (sampler_source != "SSM_FromTextureAsset" &&
        sampler_source != "SSM_Wrap_WorldGroupSettings" &&
        sampler_source != "SSM_Clamp_WorldGroupSettings")
        error("texture_sampling", "Shared 2D sampler-source override requires its source sampler state: " + sampler_source);
    Dictionary sampler_descriptor = descriptor;
    String sampler_key;
    if (n.has("sampler_texture")) {
        const String state_path = NBNativeMaterialGraphLoader::asset_path(text(n, "sampler_texture"));
        sampler_key = NBNativeMaterialGraphLoader::manifest_key(dependencies, state_path);
        sampler_descriptor = dependencies.get(sampler_key, Dictionary());
        if (sampler_key.is_empty() || text(sampler_descriptor, "class") != "Texture2D" ||
            !sampler_descriptor.has("filter") || text(sampler_descriptor, "status") != "exported") {
            error("texture_sampling", "Unresolved Custom sampler state: " + state_path);
            return constant(0.0);
        }
    }
    String address_x = text(sampler_descriptor, "address_x"), address_y = text(sampler_descriptor, "address_y");
    if (sampler_source == "SSM_Wrap_WorldGroupSettings") {
        address_x = "TA_WRAP";
        address_y = "TA_WRAP";
    } else if (sampler_source == "SSM_Clamp_WorldGroupSettings") {
        address_x = "TA_CLAMP";
        address_y = "TA_CLAMP";
    }
    auto valid_addr = [](const String &a) {
        return a.contains("TA_WRAP") || a.contains("TA_CLAMP") || a.contains("TA_MIRROR");
    };
    if (!valid_addr(address_x) || !valid_addr(address_y))
        error("texture_address", "Unsupported texture addressing mode: " + address_x + " / " + address_y);
    bool both_wrap = address_x.contains("TA_WRAP") && address_y.contains("TA_WRAP");
    bool both_clamp = address_x.contains("TA_CLAMP") && address_y.contains("TA_CLAMP");
    bool needs_uv_remap = !both_wrap && !both_clamp;
    if (needs_uv_remap && !sampler_key.is_empty())
        error("texture_address", "Custom sampler state requires per-axis texture addressing: " + sampler_key);
    String sampler = text(p, "SamplerType", "SAMPLERTYPE_Color");
    PackedStringArray supported = String("SAMPLERTYPE_Color,SAMPLERTYPE_LinearColor,SAMPLERTYPE_Masks,"
                                         "SAMPLERTYPE_Alpha,SAMPLERTYPE_Normal,SAMPLERTYPE_LinearGrayscale,"
                                         "SAMPLERTYPE_Grayscale")
                                      .split(",");
    if (!supported.has(sampler))
        error("texture_sampler_type", "Sampler decode requires a dedicated implementation: " + sampler);
    String uniform_key = "texture:" + key + ":" + sampler + ":" + sampler_source + ":" + (texture_parameter || !texture_object.is_empty() ? name : String());
    if (!sampler_key.is_empty())
        uniform_key += ":sampler:" + sampler_key;
    Ref<Texture2D> native = textures.get(key, Variant());
    String format;
    if (embedded) {
        Dictionary formats = options.get("native_texture_formats", Dictionary());
        format = text(formats, key);
    } else if (native.is_valid()) {
        Dictionary provenance = native->get_meta("angara_fx_native_texture", Dictionary());
        format = text(provenance, "native_format");
    }
    bool uses_native = !format.is_empty();
    // The instance may override a linear grayscale default with an sRGB asset.
    // MaterialTexture.ush replicates the sampled red channel for both grayscale
    // samplers. The resource view, not the default's sampler type, owns transfer.
    const bool gray = sampler == "SAMPLERTYPE_Grayscale" || sampler == "SAMPLERTYPE_LinearGrayscale";
    const bool gray_srgb = gray && bool(descriptor.get("srgb", false));
    const bool manual_gray = gray_srgb && (format == "PF_G8" || format == "PF_BC4" || format == "PF_BC5");
    if (!embedded && textures.has(key) &&
        !NBNativeTextureBuilder::matches_descriptor(native, descriptor, key))
        error("native_texture_binding",
              "Native texture binding does not match source/package/color metadata: " + key);
    String uniform = text(uniform_keys, uniform_key);
    if (uniform.is_empty()) {
        String base = "t" + String::num_int64(uniform_keys.size());
        uniform = text(options, "symbol_prefix") + base;
        aliases[uniform] = base;
        uniform_keys[uniform_key] = uniform;
        TypedArray<String> hints;
        hints.append(both_wrap ? "repeat_enable" : "repeat_disable");
        // UE binds the effective texture's SRV before applying the material sampler's
        // channel operations. A parameter may replace a linear default with an sRGB asset.
        const bool srgb = descriptor.get("srgb", false);
        const bool resource_view = has_srgb_view(format) ||
                                   (format.is_empty() && (texture_parameter || !texture_object.is_empty()));
        const bool use_srgb = resource_view || sampler == "SAMPLERTYPE_Color" || gray;
        if (srgb && use_srgb && !manual_gray)
            hints.append("source_color");
        else if (srgb && !use_srgb && supported.has(sampler))
            require("linear_sampler_view_on_srgb_asset:" + key);
        String mip_mode =
            Variant(descriptor.get("effective_mip_gen_settings", descriptor.get("mip_gen_settings", "")))
                .stringify()
                .to_lower()
                .replace("_", "");
        bool no_mips = mip_mode.contains("nomipmaps");
        hints.append(sampler_filter_hint(sampler_descriptor, no_mips));
        declarations.append("uniform sampler2D " + uniform + " : " + join(hints, ", ") + ";");
        if (embedded) {
            Dictionary values = options.get("values", Dictionary());
            Dictionary remap = options.get("renderer_textures", Dictionary());
            const String param = texture_parameter || !texture_object.is_empty() ? name : String();
            uniforms[uniform] = options.has("renderer_textures")
                                    ? remap.get(key + String(":") + param, remap.get(key, Variant()))
                                    : values.get(base, Variant());
        } else if (native.is_valid())
            uniforms[uniform] = native;
        else
            uniforms[uniform] = ResourceLoader::get_singleton()->exists(file)
                                    ? Variant(ResourceLoader::get_singleton()->load(file))
                                    : Variant();
        Ref<Texture2D> texture = uniforms[uniform];
        if (texture.is_null())
            error("godot_texture",
                  "Texture dependency must be imported as a Godot Texture2D before conversion: " + file);
        else if (!embedded) {
            Ref<Image> image = texture->get_image();
            if (image.is_null() || image->is_empty() ||
                (!no_mips && !image->has_mipmaps() && (image->get_width() > 1 || image->get_height() > 1)))
                error("texture_mipmaps_missing",
                      "Source sampler requires mipmaps but the imported Godot texture has no mip chain. Run "
                      "prepare_import.gd --prepare-textures, then Godot editor import, before conversion: " +
                          file);
            else if (no_mips && image->has_mipmaps())
                error(
                    "texture_mipmaps_unexpected",
                    "Source texture uses NoMipmaps but Godot generated a mip chain. Prepare texture settings "
                    "and reimport; automatic 3D import detection must not change this source setting: " +
                        file);
            else if (native.is_null()) {
                uniforms[uniform] = NBNativeTextureBuilder::snapshot(texture, key, file, descriptor);
                require("godot_imported_mip_bytes_preserved_as_text;native_platform_equivalence_unverified:" +
                        key);
            }
        }
        Dictionary hashes = property("source_hashes");
        if (!embedded && native.is_valid()) {
            Dictionary provenance = native->get_meta("angara_fx_native_texture", Dictionary());
            hashes[text(provenance, "manifest")] = text(provenance, "manifest_sha256");
            hashes[text(provenance, "payload")] = text(provenance, "payload_sha256");
            Array evidence = provenance.get("capture_evidence", Array());
            for (int64_t i = 0; i < evidence.size(); ++i) {
                Dictionary record = evidence[i];
                hashes[record["file"]] = record["sha256"];
            }
            require("native_platform_mip_bytes_preserved:" + key +
                    ";hardware_sampling_and_visual_parity_require_comparison");
        } else if (!embedded && FileAccess::file_exists(file + ".import")) {
            hashes[file + ".import"] = FileAccess::get_sha256(file + ".import");
            Ref<ConfigFile> settings;
            settings.instantiate();
            if (settings->load(file + ".import") != OK ||
                bool(settings->get_value("params", "process/fix_alpha_border", true)))
                error("texture_pixels_modified",
                      "Godot alpha-border repair changes source RGB independently of the material graph. "
                      "Prepare reviewed texture settings and reimport with process/fix_alpha_border=false: " +
                          file);
        }
        bindings.append(
            dict({{"kind", "texture"},
                  {"parameter", texture_parameter || !texture_object.is_empty() ? name : String()},
                  {"uniform", uniform},
                  {"effective_filter", text(sampler_descriptor, "effective_sampler_filter")},
                  {"max_anisotropy", sampler_descriptor.get("source_max_anisotropy", 0)},
                  {"source_path", key}}));
        if (!embedded)
            hashes[file] = descriptor["sha256"];
    }
    Ref<Texture2D> bound = uniforms.get(uniform, Variant());
    Dictionary mip_info = bound.is_valid() ? Dictionary(bound->get_meta("angara_fx_native_texture", Dictionary())) : Dictionary();
    Dictionary resource = mip_info.get("source_resource_mips", Dictionary());
    bool resource_range = !resource.is_empty() && int64_t(descriptor.get("lod_bias",0))>0 &&
                          nbdocument::equal(mip_info.get("first_source_mip",-1),resource.get("asset_lod_bias",-2)) &&
                          nbdocument::equal(mip_info.get("mip_count",-1),resource.get("resource_max_mips",-2)) &&
                          mip_info.get("package_sha256",Variant()) == descriptor.get("package_sha256",Variant());
    if (int64_t(descriptor.get("num_cinematic_mip_levels", 0)) != 0)
        error("texture_lod_bias", "Cinematic mip bias is unsupported: " + key);
    else if (int64_t(descriptor.get("lod_bias", 0)) != 0 &&
             !resource_range && !NBNativeMaterialCompiler::verified_unbiased_full_chain(descriptor, bound))
        require("source_texture_lod_bias_requires_visual_check:" + key);
    if (!raw_object.is_empty() || bool(n.get("raw_sampler", false)))
        return dict({{"code", uniform}, {"channels", -1}, {"texture_type", "Texture2D"}});
    TypedArray<String> coordinates;
    if (sub_uv) {
        feature("particle");
        feature("particle_subuv");
        require("uv_channel_0");
        coordinates.append("nb_source_subuv(UV,0)");
        if (bool(p.get("bBlend", true)))
            coordinates.append("nb_source_subuv(UV,1)");
    } else {
        int index = int64_t(p.get("ConstCoordinate", 0));
        if (index < 0 || index > 7)
            error("texture_uv", "Texture coordinate channel exceeds UV0..UV7.");
        Dictionary v = inputs.has("Coordinates") ? input(n, "Coordinates", scope, constant(0.0))
                                                 : expression(uv(index), 2);
        coordinates.append(code(cast(v, 2)));
    }
    bool flip = false;
    if (sampler == "SAMPLERTYPE_Normal") {
        feature("normal_decode");
        bool supported_normal_native =
            (format == "PF_BC5" || format == "PF_B8G8R8A8" || format == "PF_R8G8B8A8");
        if (uses_native && !supported_normal_native)
            error("normal_platform_encoding",
                  "Native normal decode supports verified BC5 RG and BGRA8/RGBA8 payloads: " + key +
                      " (" + format + ")");
        else if (!uses_native && (text(descriptor, "exported_pixels") != "source_mip0" ||
                                  !descriptor.has("flip_green_channel") ||
                                  !descriptor.has("normal_build_green_flip_applied")))
            error("normal_pixel_provenance",
                  "Normal map requires source-pixel and green-flip provenance: " + key);
        if (uses_native && (format == "PF_B8G8R8A8" || format == "PF_R8G8B8A8")) {
            flip = bool(descriptor.get("flip_green_channel", false)) &&
                   !bool(descriptor.get("normal_build_green_flip_applied", false));
            require("normal_bgra8_reconstruct_z:" + key);
        } else {
            flip = !uses_native && bool(descriptor.get("flip_green_channel", false)) &&
                   !bool(descriptor.get("normal_build_green_flip_applied", false));
        }
    }
    // In exported UE graphs TMVM_MipLevel always requests SampleLevel.
    // The manifest can omit the default ConstMipValue, which clamps to the
    // first level of the resident SRV. Legacy standalone graphs used a
    // missing or negative unwired constant to request derivative sampling.
    const bool use_explicit_mip_level =
        mip_mode == "TMVM_MipLevel" &&
        (inputs.has("MipValue") || int64_t(p.get("ConstMipValue", -1)) >= 0 ||
         !String(graph->get("source_manifest")).is_empty());
    Dictionary mip;
    if (use_explicit_mip_level || mip_mode == "TMVM_MipBias")
        mip = cast(input(n, "MipValue", scope, constant(p.get("ConstMipValue", use_explicit_mip_level ? 0 : -1))), 1);
    int64_t first_imported_mip = std::max<int64_t>(0, int64_t(mip_info.get("first_source_mip", 0)));
    int64_t loaded_mips = 0;
    if (bound.is_valid()) {
        Ref<Image> bimg = bound->get_image();
        if (bimg.is_valid())
            loaded_mips = int64_t(bimg->get_mipmap_count()) + 1;
    }
    if (loaded_mips <= 0)
        loaded_mips = std::max<int64_t>(1, int64_t(mip_info.get("mip_count", 1)));
    Dictionary build_info = descriptor.get("native_texture_build", Dictionary());
    Dictionary observed_res;
    const String tex_pkg_sha = String(descriptor.get("source_package_sha256",
                                                     build_info.get("source_package_sha256", "")));
    const String tex_src_path = String(descriptor.get("source_path",
                                                      descriptor.get("asset_path", key)));
    // Priority 1: frame/profile verified_residency passed in compile options
    // (indexed by texture_path, source_package_sha256, uniform, or direct observation dict).
    if (options.get("verified_residency", Variant()).get_type() == Variant::DICTIONARY) {
        Dictionary vr_opt = options["verified_residency"];
        auto try_pick = [&](const String &k) {
            if (observed_res.is_empty() && !k.is_empty() && vr_opt.has(k) &&
                vr_opt[k].get_type() == Variant::DICTIONARY)
                observed_res = vr_opt[k];
        };
        try_pick(key);
        try_pick(tex_src_path);
        if (!tex_pkg_sha.is_empty()) {
            try_pick(tex_pkg_sha);
            try_pick(tex_src_path + String("|") + tex_pkg_sha);
            try_pick(String(key) + String("|") + tex_pkg_sha);
        }
        try_pick(uniform);
        if (observed_res.is_empty() &&
            (vr_opt.has("first_resident_asset_mip") || vr_opt.has("resident_mips"))) {
            const String vr_sha = String(vr_opt.get("source_package_sha256", ""));
            const String vr_path = String(vr_opt.get("texture_path", vr_opt.get("path", "")));
            const bool sha_ok = vr_sha.is_empty() || tex_pkg_sha.is_empty() || vr_sha == tex_pkg_sha;
            const bool path_ok = vr_path.is_empty() || vr_path == key || vr_path == tex_src_path;
            if (sha_ok && path_ok)
                observed_res = vr_opt;
        }
    }
    // Priority 1.5: direct Texture2D resource metadata (all unified *verified_residency keys)
    if (observed_res.is_empty() && bound.is_valid()) {
        TypedArray<StringName> bmlist = bound->get_meta_list();
        for (int64_t mi = 0; mi < bmlist.size(); ++mi) {
            if (String(bmlist[mi]).ends_with("verified_residency")) {
                Variant mv = bound->get_meta(bmlist[mi]);
                if (mv.get_type() == Variant::DICTIONARY && !Dictionary(mv).is_empty()) {
                    observed_res = Dictionary(mv);
                    break;
                }
            }
        }
    }
    // Priority 2: descriptor-level verified_residency -> native_texture_build.verified_residency -> observed_residency
    if (observed_res.is_empty() && descriptor.get("verified_residency", Variant()).get_type() == Variant::DICTIONARY)
        observed_res = descriptor["verified_residency"];
    if (observed_res.is_empty())
        observed_res = build_info.get("verified_residency", descriptor.get("observed_residency", Dictionary()));
    int64_t first_resident_mip = first_imported_mip;
    int64_t view_mip_count = loaded_mips;
    bool has_explicit_residency = false;
    if (observed_res.has("first_resident_asset_mip")) {
        first_resident_mip = std::max<int64_t>(0, int64_t(observed_res["first_resident_asset_mip"]));
        has_explicit_residency = true;
    } else if (observed_res.has("asset_mips") && observed_res.has("resident_mips")) {
        int64_t asset_mips = int64_t(observed_res["asset_mips"]);
        int64_t res_mips = int64_t(observed_res["resident_mips"]);
        if (asset_mips > 0 && res_mips > 0 && res_mips <= asset_mips) {
            first_resident_mip = asset_mips - res_mips;
            view_mip_count = res_mips;
            has_explicit_residency = true;
        }
    } else if (descriptor.has("first_resident_asset_mip")) {
        first_resident_mip = std::max<int64_t>(0, int64_t(descriptor["first_resident_asset_mip"]));
        has_explicit_residency = true;
    }
    if (observed_res.has("resident_mips") && int64_t(observed_res["resident_mips"]) > 0) {
        view_mip_count = int64_t(observed_res["resident_mips"]);
        has_explicit_residency = true;
    } else if (descriptor.has("view_mip_count") && int64_t(descriptor["view_mip_count"]) > 0) {
        view_mip_count = int64_t(descriptor["view_mip_count"]);
        has_explicit_residency = true;
    } else {
        view_mip_count = std::max<int64_t>(1, loaded_mips - std::max<int64_t>(0, first_resident_mip - first_imported_mip));
    }
    // A sealed system can be lowered again for the native surface and
    // distortion passes. Its live uniform then already owns the mip tail.
    // Keep the source offset in metadata, but address the view from LOD 0.
    if (has_explicit_residency && bound.is_valid() && bound->has_meta("_nb_view_source") &&
        bound->has_meta("_nb_view_level") && loaded_mips == view_mip_count) {
        // _nb_view_level is relative to the imported texture. Its parent
        // may itself start below asset mip zero because of the UE LOD group.
        Ref<Texture2D> parent = bound->get_meta("_nb_view_source");
        const int64_t level = bound->get_meta("_nb_view_level");
        if (parent.is_valid() && level >= 0 && level < 31 &&
            bound->get_width() == std::max(1, parent->get_width() >> level) &&
            bound->get_height() == std::max(1, parent->get_height() >> level)) {
            const Dictionary origin = parent->get_meta("angara_fx_native_texture", Dictionary());
            const int64_t imported = origin.get("first_source_mip", first_imported_mip);
            if (imported >= 0 && imported == first_resident_mip - level)
                first_imported_mip = first_resident_mip;
        }
    }
    // If the bound Texture2D is already a pre-sliced resident view (e.g. niagara-bridge 0.3.19
    // persisted 64x64 7-mip view texture for observe), align first_imported_mip so we do not double-shift.
    if (has_explicit_residency && bound.is_valid() && observed_res.has("first_view_size")) {
        Variant fvs_v = observed_res["first_view_size"];
        Vector2i fvs;
        if (fvs_v.get_type() == Variant::VECTOR2I)
            fvs = Vector2i(fvs_v);
        else if (fvs_v.get_type() == Variant::ARRAY && Array(fvs_v).size() >= 2)
            fvs = Vector2i(int(Array(fvs_v)[0]), int(Array(fvs_v)[1]));
        if (fvs.x > 0 && fvs.y > 0 && bound->get_width() == fvs.x && bound->get_height() == fvs.y &&
            loaded_mips == view_mip_count)
            first_imported_mip = first_resident_mip;
    }
    if (has_explicit_residency) {
        String res_mode = String(observed_res.get("mode", "verified"));
        for (int64_t bi = bindings.size() - 1; bi >= 0; --bi) {
            Dictionary b = bindings[bi];
            if (String(b.get("uniform", "")) == uniform) {
                b["first_resident_asset_mip"] = first_resident_mip;
                b["view_mip_count"] = view_mip_count;
                b["residency_mode"] = res_mode;
                bindings[bi] = b;
                break;
            }
        }
    }
    int64_t base_mip_offset = std::max<int64_t>(0, first_resident_mip - first_imported_mip);
    // Only anisotropic footprints need a physical mip tail. Isotropic
    // samples use the explicit resident-LOD clamp below, preserving the
    // original texture dimensions used by UV and atlas calculations.
    if (embedded && bool(options.get("geometry_uvs", false)) && bound.is_valid() &&
        base_mip_offset > 0 && view_mip_count + base_mip_offset == loaded_mips &&
        options.has("verified_residency") && bool(observed_res.get("resource_state_valid", false)) &&
        text(descriptor, "effective_sampler_filter").contains("Anisotropic") &&
        !use_explicit_mip_level && view_mip_count > 1) {
        Ref<Image> image = bound->get_image();
        if (image.is_valid() && base_mip_offset <= image->get_mipmap_count()) {
            Ref<Image> tail = Image::create_from_data(std::max(1, image->get_width() >> base_mip_offset),
                std::max(1, image->get_height() >> base_mip_offset), view_mip_count > 1, image->get_format(),
                image->get_data().slice(image->get_mipmap_offset(base_mip_offset)));
            if (tail.is_valid() && !tail->is_empty()) {
                Ref<ImageTexture> view = ImageTexture::create_from_image(tail);
                if (view.is_valid()) {
                    view->set_meta("_nb_view_source", bound);
                    view->set_meta("_nb_view_level", base_mip_offset);
                    // The resident view owns the sampler limit from the resolved
                    // source texture. Do not modify the project-wide viewport setting.
                    const Variant limit = descriptor.get("source_max_anisotropy", Variant());
                    if (nbdocument::number(limit) && double(limit) > 1.0)
                        view->set_meta("_nb_max_anisotropy", CLAMP(int(limit), 2, 16));
                    uniforms[uniform] = view;
                    loaded_mips = view_mip_count;
                    base_mip_offset = 0;
                }
            }
        }
    }
    int64_t explicit_lod_bias = int64_t(descriptor.get("lod_bias", 0));
    if (explicit_lod_bias > 0 && !resource_range && !has_explicit_residency && first_resident_mip == first_imported_mip)
        base_mip_offset = std::min<int64_t>(std::max<int64_t>(0, loaded_mips - 1), base_mip_offset + explicit_lod_bias);
    const int64_t max_view_lod =
        (!has_explicit_residency && loaded_mips <= 1) ? 15 : std::max<int64_t>(0, view_mip_count - 1);
    const int64_t max_loaded_lod =
        (!has_explicit_residency && loaded_mips <= 1) ? 15 : std::max<int64_t>(0, loaded_mips - 1);
    String mip_level_expr;
    if (use_explicit_mip_level) {
        if (mip.has("constant") && nbdocument::number(mip["constant"])) {
            double req = double(mip["constant"]);
            double clamped_req = std::clamp(req, 0.0, double(max_view_lod));
            double local_lod = std::clamp(double(base_mip_offset) + clamped_req, 0.0, double(max_loaded_lod));
            mip_level_expr = number(local_lod);
        } else {
            String clamped_req = "clamp(" + code(mip) + ", 0.0, " + number(double(max_view_lod)) + ")";
            mip_level_expr = base_mip_offset > 0
                                 ? ("clamp(" + number(double(base_mip_offset)) + " + " + clamped_req + ", 0.0, " +
                                    number(double(max_loaded_lod)) + ")")
                                 : clamped_req;
        }
    }
    auto wrap_axis = [](const String &uv_expr, const String &axis, const String &addr) {
        if (addr.contains("TA_MIRROR"))
            return "(1.0 - abs(mod((" + uv_expr + ")." + axis + ", 2.0) - 1.0))";
        if (addr.contains("TA_WRAP"))
            return "fract((" + uv_expr + ")." + axis + ")";
        return "clamp((" + uv_expr + ")." + axis + ", 0.0, 1.0)";
    };
    bool tex_no_mips = Variant(descriptor.get("effective_mip_gen_settings", descriptor.get("mip_gen_settings", "")))
                           .stringify()
                           .to_lower()
                           .replace("_", "")
                           .contains("nomipmaps");
    TypedArray<String> samples;
    for (int64_t i = 0; i < coordinates.size(); ++i) {
        String raw_coord = coordinates[i];
        String coordinate = needs_uv_remap
                                ? ("vec2(" + wrap_axis(raw_coord, "x", address_x) + ", " + wrap_axis(raw_coord, "y", address_y) + ")")
                                : raw_coord;
        String sample;
        bool in_vertex = scope.get("stage", Variant()) == Variant("vertex");
        if (use_explicit_mip_level)
            sample = "textureLod(" + uniform + ", " + coordinate + ", " + mip_level_expr + ")";
        else if (in_vertex) {
            String v_lod = mip_mode == "TMVM_MipBias" ? ("max(" + code(mip) + ", 0.0)") : String("0.0");
            if (has_explicit_residency) {
                v_lod = "clamp(" + number(double(base_mip_offset)) + " + clamp(" + v_lod + ", 0.0, " +
                        number(double(max_view_lod)) + "), 0.0, " + number(double(max_loaded_lod)) + ")";
            }
            sample = "textureLod(" + uniform + ", " + coordinate + ", " + v_lod + ")";
        } else if (mip_mode == "TMVM_MipBias") {
            if (has_explicit_residency && base_mip_offset > 0) {
                String tsz = "vec2(textureSize(" + uniform + ", " + String::num_int64(base_mip_offset) + "))";
                String dx = "(dFdx(" + raw_coord + ") * " + tsz + ")";
                String dy = "(dFdy(" + raw_coord + ") * " + tsz + ")";
                String view_lod = "(0.5 * log2(max(max(dot(" + dx + ", " + dx + "), dot(" + dy + ", " + dy +
                                  ")), 1e-12)) + (" + code(mip) + "))";
                String full_lod = "clamp(" + number(double(base_mip_offset)) + " + clamp(" + view_lod + ", 0.0, " +
                                  number(double(max_view_lod)) + "), 0.0, " + number(double(max_loaded_lod)) + ")";
                sample = "textureLod(" + uniform + ", " + coordinate + ", " + full_lod + ")";
            } else {
                if (needs_uv_remap) {
                    const String scale = " * exp2(" + code(mip) + ")";
                    sample = "textureGrad(" + uniform + ", " + coordinate + ", dFdx(" + raw_coord + ")" + scale +
                             ", dFdy(" + raw_coord + ")" + scale + ")";
                } else
                    sample = "texture(" + uniform + ", " + coordinate + ", " + code(mip) + ")";
            }
        } else if (has_explicit_residency && base_mip_offset > 0 && !tex_no_mips) {
            String tsz = "vec2(textureSize(" + uniform + ", " + String::num_int64(base_mip_offset) + "))";
            String dx = "(dFdx(" + raw_coord + ") * " + tsz + ")";
            String dy = "(dFdy(" + raw_coord + ") * " + tsz + ")";
            String view_lod = "0.5 * log2(max(max(dot(" + dx + ", " + dx + "), dot(" + dy + ", " + dy + ")), 1e-12))";
            String full_lod = "clamp(" + number(double(base_mip_offset)) + " + clamp(" + view_lod + ", 0.0, " +
                              number(double(max_view_lod)) + "), 0.0, " + number(double(max_loaded_lod)) + ")";
            sample = "textureLod(" + uniform + ", " + coordinate + ", " + full_lod + ")";
            // Scalar LOD discards the short axis of the footprint on oblique sprites.
            // Preserve hardware anisotropy when the footprint fits the resident mip
            // range. The projected short axis is area / major axis in resident texels.
            if (text(descriptor, "effective_sampler_filter").contains("Anisotropic") &&
                double(descriptor.get("source_max_anisotropy", 4.0)) > 1.0 &&
                base_mip_offset + max_view_lod == max_loaded_lod) {
                String area = "abs(dot(" + dx + ", (" + dy + ").yx * vec2(1.0,-1.0)))";
                String major = "max(length(" + dx + "),length(" + dy + "))";
                String grad = "textureGrad(" + uniform + ", " + coordinate + ", dFdx(" + raw_coord + "), dFdy(" + raw_coord + "))";
                // A clamped UV can collapse one axis while crossing many texels
                // along the other. Hardware caps the ratio at maxAnisotropy, so
                // major / maxAnisotropy also bounds the effective minor axis.
                const String limit = number(double(descriptor.get("source_max_anisotropy", 4.0)));
                sample = "((" + area + " >= max(" + major + ", 1e-6) || " + major + " >= " + limit + ") ? " + grad +
                         " : textureLod(" + uniform + ", " + coordinate + ", " + number(double(base_mip_offset)) + "))";
            }
        } else if (needs_uv_remap && !tex_no_mips)
            sample = "textureGrad(" + uniform + ", " + coordinate + ", dFdx(" + raw_coord + "), dFdy(" + raw_coord + "))";
        else
            sample = "texture(" + uniform + ", " + coordinate + ")";
        // Check the actual bound view, independent of adapter or driver name.
        // Two rank-one footprints distinguish the shifted anisotropic mip
        // transition from the D3D12 source response. A quarter-level sample
        // bias reproduces the latter on this sampler signature. Leave explicit
        // levels, unrecognized devices and the viewport sampler untouched.
        // A second sample can already be bound to the rebased mip tail.
        // The sampler transition also applies when the full mip chain
        // starts at level zero. Keep single-level atlas views unchanged.
        const bool spatial_sprite = bool(options.get("spatial_sprite", false));
        const bool sprite_view = (spatial_sprite || bool(options.get("native_sprite", false))) && !tex_no_mips &&
                                 view_mip_count > 1;
        if (!in_vertex && (bool(options.get("native_refractive_ribbon", false)) || sprite_view) &&
            text(descriptor, "effective_sampler_filter").contains("Anisotropic") &&
            int(descriptor.get("source_max_anisotropy", 0)) == 8 &&
            sample == "texture(" + uniform + ", " + raw_coord + ")") {
            const String scale = "nb_probe_scale_" + String::num_int64(serial++);
            const String bias = "nb_view_bias_" + String::num_int64(serial++);
            const String coord = spatial_sprite ? "FRAGCOORD" : "gl_FragCoord";
            body.append("vec2 " + scale + " = " + coord + ".x / vec2(textureSize(" + uniform + ", 0));");
            const String signature = scale + String("_lod");
            body.append("vec2 " + signature + " = vec2(textureQueryLod(" + uniform + ", " + scale +
                        " * vec2(16.0)).y, textureQueryLod(" + uniform + ", " + scale +
                        " * vec2(32.0,16.0)).y);");
            // The compositor and Forward+ bind separate samplers. Both show
            // the same early fractional transition at different axis limits.
            const String spatial_check = spatial_sprite
                                             ? String(" || all(equal(") + signature + String(", vec2(2.75, 3.40234375)))")
                                             : String();
            body.append("float " + bias + " = (all(equal(" + signature + ", vec2(1.859375, 2.4609375)))" +
                        spatial_check + ") ? -0.25 : 0.0;");
            if (sprite_view && !spatial_sprite) {
                // Only the compositor matches at axis-aligned footprints.
                // Forward+ retains the measured mip shift there as well.
                const String dx = scale + String("_dx"), dy = scale + String("_dy");
                body.append("vec2 " + dx + " = abs(dFdx(" + raw_coord + "));");
                body.append("vec2 " + dy + " = abs(dFdy(" + raw_coord + "));");
                body.append("if (max(min(" + dx + ".x," + dx + ".y), min(" + dy + ".x," + dy +
                            ".y)) <= 1e-6) " + bias + " = 0.0;");
            }
            sample = "texture(" + uniform + ", " + raw_coord + ", " + bias + ")";
        }
        const int spatial_limit = int(options.get("spatial_anisotropy", 0));
        if (spatial_limit > 1 && !in_vertex && sampler == "SAMPLERTYPE_Normal" &&
            text(descriptor, "effective_sampler_filter").contains("Anisotropic") &&
            int(descriptor.get("source_max_anisotropy", 0)) == 2 * spatial_limit &&
            sample == "texture(" + uniform + ", " + raw_coord + ")")
            sample = "nb_split_normal_sample(" + uniform + ", " + raw_coord + ", " +
                     number(double(spatial_limit)) + ")";
        if (manual_gray) {
            // Godot has no sRGB view for R8 or RGTC. Decode exactly once after
            // sampling, before any SubUV interpolation or channel replication.
            String red = "nb_gray_" + String::num_int64(serial++);
            body.append("float " + red + " = " + sample + ".r;");
            sample = "vec4(" + red + " <= 0.04045 ? " + red + " / 12.92 : pow((" +
                     red + " + 0.055) / 1.055, 2.4))";
        } else if (sampler == "SAMPLERTYPE_Alpha" || gray)
            sample = "vec4(" + sample + ".r)";
        else if (sampler == "SAMPLERTYPE_Normal")
            sample = "nb_decode_normal(" + sample + ", " + String(flip ? "true" : "false") + ")";
        samples.append(sample);
    }
    String sampled = samples.size() == 1 ? String(samples[0])
                                         : "mix(" + String(samples[0]) + ", " + String(samples[1]) +
                                               ", nb_source_subuv_lerp())";
    return expression(sampled, 4);
}
} // namespace nbmaterial
} // namespace godot
