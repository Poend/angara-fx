#pragma once
#include "texture_residency.h"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/core/math.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/variant/vector4.hpp>
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace godot::nbdecal {

struct Val {
    float v[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    int ch = 1;

    static Val s(float x) {
        Val r;
        r.v[0] = r.v[1] = r.v[2] = r.v[3] = x;
        r.ch = 1;
        return r;
    }
    static Val v2(float x, float y) {
        Val r;
        r.v[0] = x; r.v[1] = y; r.ch = 2;
        return r;
    }
    static Val v3(float x, float y, float z) {
        Val r;
        r.v[0] = x; r.v[1] = y; r.v[2] = z; r.ch = 3;
        return r;
    }
    static Val v4(float x, float y, float z, float w) {
        Val r;
        r.v[0] = x; r.v[1] = y; r.v[2] = z; r.v[3] = w; r.ch = 4;
        return r;
    }
    inline float get(int i) const { return ch == 1 ? v[0] : (i < ch ? v[i] : 0.0f); }
};

enum AddrMode { ADDR_WRAP = 0, ADDR_CLAMP = 1, ADDR_MIRROR = 2 };

inline AddrMode parse_addr_mode(const String &s) {
    String u = s.to_upper();
    if (u.contains("CLAMP")) return ADDR_CLAMP;
    if (u.contains("MIRROR")) return ADDR_MIRROR;
    return ADDR_WRAP;
}

inline float srgb_to_linear(float s) {
    float c = std::clamp(s, 0.0f, 1.0f);
    return c <= 0.04045f ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

struct CachedImage {
    int w = 0, h = 0;
    bool default_srgb = false;
    bool has_source_transfer = false;
    AddrMode addr_x = ADDR_WRAP;
    AddrMode addr_y = ADDR_WRAP;
    std::vector<float> rgba;        // raw [0..1]
    std::vector<float> rgba_linear; // sRGB->linear decoded RGB, raw A
};

inline void address_axis(float u, int dim, AddrMode mode, int &i0, int &i1, float &t) {
    float fu = u;
    if (mode == ADDR_CLAMP) {
        fu = std::clamp(u, 0.0f, 1.0f);
        float fx = fu * float(dim) - 0.5f;
        int x0 = int(std::floor(fx));
        t = fx - float(x0);
        i0 = std::clamp(x0, 0, dim - 1);
        i1 = std::clamp(x0 + 1, 0, dim - 1);
        return;
    }
    if (mode == ADDR_MIRROR) {
        float m = std::fmod(std::abs(u), 2.0f);
        fu = m > 1.0f ? (2.0f - m) : m;
        float fx = fu * float(dim) - 0.5f;
        int x0 = int(std::floor(fx));
        t = fx - float(x0);
        i0 = std::clamp(x0, 0, dim - 1);
        i1 = std::clamp(x0 + 1, 0, dim - 1);
        return;
    }
    fu = std::fmod(u, 1.0f);
    if (fu < 0.0f) fu += 1.0f;
    float fx = fu * float(dim) - 0.5f;
    int x0 = int(std::floor(fx));
    t = fx - float(x0);
    i0 = ((x0 % dim) + dim) % dim;
    i1 = (i0 + 1) % dim;
}

inline Val sample_cached(const CachedImage &img, float u, float v, bool use_srgb = false) {
    if (img.w <= 0 || img.h <= 0 || img.rgba.empty())
        return Val::v4(0.0f, 0.0f, 0.0f, 1.0f);
    int wx0 = 0, wx1 = 0, wy0 = 0, wy1 = 0;
    float tx = 0.0f, ty = 0.0f;
    address_axis(u, img.w, img.addr_x, wx0, wx1, tx);
    address_axis(v, img.h, img.addr_y, wy0, wy1, ty);
    const size_t i00 = size_t(wy0 * img.w + wx0) * 4;
    const size_t i10 = size_t(wy0 * img.w + wx1) * 4;
    const size_t i01 = size_t(wy1 * img.w + wx0) * 4;
    const size_t i11 = size_t(wy1 * img.w + wx1) * 4;
    const std::vector<float> &buf = (use_srgb && !img.rgba_linear.empty()) ? img.rgba_linear : img.rgba;
    Val out;
    out.ch = 4;
    for (int c = 0; c < 4; ++c) {
        float a = buf[i00 + c] * (1.0f - tx) + buf[i10 + c] * tx;
        float b = buf[i01 + c] * (1.0f - tx) + buf[i11 + c] * tx;
        out.v[c] = a * (1.0f - ty) + b * ty;
    }
    return out;
}

enum SceneTexSemantic {
    STEX_WORLD_NORMAL = 0,
    STEX_SCENE_DEPTH = 1,
    STEX_CUSTOM_DEPTH = 2,
    STEX_SCENE_COLOR = 3,
    STEX_POST_PROCESS_0 = 4,
    STEX_BASE_COLOR = 5
};

enum OpKind {
    OP_CONST = 0, OP_DECAL_COLOR, OP_DECAL_FADE, OP_TIME, OP_TEXCOORD, OP_PANNER,
    OP_WORLD_POS, OP_OBJ_POS, OP_SCENE_TEXTURE, OP_PIXEL_NORMAL, OP_TEX_SAMPLE,
    OP_PASSTHROUGH, OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MAX, OP_MIN, OP_POW,
    OP_ABS, OP_ONEMINUS, OP_SATURATE, OP_ROUND, OP_FLOOR, OP_CEIL, OP_FRAC, OP_SQRT,
    OP_SIN, OP_COS, OP_CLAMP, OP_STEP, OP_SMOOTHSTEP, OP_LERP, OP_APPEND, OP_MASK,
    OP_DESAT, OP_DOT, OP_ATAN2, OP_IF,
    OP_DISTANCE, OP_LENGTH, OP_ROTATE_ABOUT_AXIS,
    OP_NORMALIZE, OP_DYNAMIC_PARAM, OP_POM_UV, OP_TEX_OBJECT,
    OP_FN_RADIAL_GRAD, OP_FN_VEC_TO_RADIAL, OP_FN_CUSTOM_ROT, OP_FN_HUE_SHIFT, OP_FN_LIN_DODGE
};

struct PinRef {
    int node = -1;
    int out_idx = 0;
    int mask_len = 0;
    int mask[4] = {0, 1, 2, 3};
};

struct CompiledOp {
    OpKind kind = OP_CONST;
    Val cval = Val::s(0.0f);
    float f0 = 0.0f, f1 = 0.0f, f2 = 0.0f;
    int mask_len = 0;
    int mask[4] = {0, 1, 2, 3};
    int tex_idx = -1;
    int scene_tex_semantic = STEX_WORLD_NORMAL;
    bool tex_srgb = false;
    PinRef in[5];
};

struct CompiledGraph {
    std::vector<CompiledOp> ops;
    std::vector<std::shared_ptr<CachedImage>> images;
    String texture_signature;
    std::unordered_map<std::string, int> name_to_idx;
    std::unordered_map<std::string, int> tex_to_idx;
    PinRef pin_base, pin_opac, pin_emis;
    PinRef pin_roughness, pin_metallic;
    Dictionary blend_by_output;
    float coverage_cutoff = 1e-4f;
    bool flip_u = false;
    bool flip_v = false;
    bool swap_uv = false;
    bool depth_along_local_x = false;
    bool uses_time = false;
    bool uses_fade = false;
    bool uses_receiver_surface = false;

    // Prefer the deferred projector to preserve the receiving surface's
    // lighting. Baking cannot represent sub-texel detail or the singular
    // response near zero in a negative power before the opacity multiply.
    bool needs_fragment_projection(int resolution) const {
        if (images.empty())
            return false;
        for (const auto &image : images)
            if (image && std::max(image->w, image->h) >= resolution)
                return true;
        for (const CompiledOp &op : ops) {
            if (op.kind != OP_POW)
                continue;
            int n = op.in[1].node;
            if (n < 0 && op.f0 < 0.0f)
                return true;
            for (size_t i = 0; i < ops.size() && n >= 0 && size_t(n) < ops.size(); ++i) {
                const CompiledOp &exponent = ops[n];
                if (exponent.kind == OP_PASSTHROUGH) {
                    n = exponent.in[0].node;
                    continue;
                }
                if (exponent.kind == OP_CONST)
                    for (int k = 0; k < exponent.cval.ch; ++k)
                        if (exponent.cval.get(k) < 0.0f)
                            return true;
                break;
            }
        }
        return false;
    }
    bool uses_camera_depth = false;
    bool use_projector_signed_depth = false;

    static void parse_mask(const String &comps, int &len, int m[4]) {
        len = 0;
        for (int i = 0; i < comps.length() && len < 4; ++i) {
            char32_t c = comps[i];
            int ci = (c == 'r' || c == 'R' || c == 'x' || c == 'X') ? 0
                   : (c == 'g' || c == 'G' || c == 'y' || c == 'Y') ? 1
                   : (c == 'b' || c == 'B' || c == 'z' || c == 'Z') ? 2
                   : (c == 'a' || c == 'A' || c == 'w' || c == 'W') ? 3 : -1;
            if (ci >= 0) m[len++] = ci;
        }
    }

    PinRef compile_pin(const Dictionary &pin) {
        PinRef pr;
        String expr = pin.get("expression", "");
        if (expr.is_empty()) return pr;
        auto it = name_to_idx.find(std::string(expr.utf8().get_data()));
        if (it == name_to_idx.end()) return pr;
        pr.node = it->second;
        pr.out_idx = int(pin.get("output_index", 0));
        if (bool(pin.get("mask_enabled", false)))
            parse_mask(pin.get("components", ""), pr.mask_len, pr.mask);
        return pr;
    }

    PinRef find_in(const Array &inputs, const char *name) {
        for (int i = 0; i < inputs.size(); ++i) {
            Dictionary inp = inputs[i];
            String in_name = inp.get("name", "");
            if (in_name == name || in_name.begins_with(String(name) + " (")) {
                if (!String(inp.get("expression", "")).is_empty())
                    return compile_pin(inp);
            }
        }
        return PinRef();
    }

    // Earlier projection recipes saved only color and opacity. A direct scalar
    // input is still recoverable from the matching imported material graph.
    PinRef legacy_scalar(const Ref<Resource> &graph, const String &channel, const Dictionary &scalars) {
        const Dictionary outputs = graph->get("outputs");
        const Dictionary pin = outputs.get(channel, Dictionary());
        const String source = pin.get("source", "");
        if (source.is_empty() || bool(pin.get("use_constant", false)))
            return {};
        const Array nodes = graph->get("nodes");
        for (int i = 0; i < nodes.size(); ++i) {
            const Dictionary node = nodes[i];
            if (String(node.get("id", "")) != source)
                continue;
            const String op = node.get("op", "");
            const Dictionary props = node.get("properties", Dictionary());
            Variant value;
            if (op == "Constant")
                value = props.get("R", Variant());
            else if (op == "ScalarParameter")
                value = scalars.get(props.get("ParameterName", ""), props.get("DefaultValue", Variant()));
            if (value.get_type() != Variant::FLOAT && value.get_type() != Variant::INT)
                break;
            CompiledOp constant;
            constant.cval = Val::s(float(double(value)));
            PinRef result;
            result.node = int(ops.size());
            ops.push_back(constant);
            texture_signature += ":" + channel + ":" + String::num(double(value), 9);
            return result;
        }
        return {};
    }

    void build(const Dictionary &recipe, const Dictionary &live_params, const Dictionary &records,
               const Ref<Resource> &material_graph) {
        Dictionary nodes = recipe.get("nodes", Dictionary());
        Dictionary params = recipe.get("parameters", Dictionary());
        Dictionary scalars = Dictionary(params.get("scalar", Dictionary())).duplicate(false);
        Dictionary vectors = Dictionary(params.get("vector", Dictionary())).duplicate(false);
        if (recipe.has("Z_Threshhold"))
            scalars["Z_Threshhold"] = double(recipe["Z_Threshhold"]);
        Array live_keys = live_params.keys();
        for (int li = 0; li < live_keys.size(); ++li) {
            String lk = live_keys[li];
            Variant lv = live_params[lk];
            if (lv.get_type() == Variant::FLOAT || lv.get_type() == Variant::INT)
                scalars[lk] = double(lv);
            else if (lv.get_type() == Variant::COLOR || lv.get_type() == Variant::ARRAY || lv.get_type() == Variant::VECTOR4)
                vectors[lk] = lv;
        }
        static std::mutex s_img_cache_mu;
        using ImageKey = std::tuple<uint64_t, int, AddrMode, AddrMode, int>;
        static std::map<ImageKey, std::shared_ptr<CachedImage>> s_img_cache;
        static const float *srgb_lut = []() {
            static float lut[256];
            for (int i = 0; i < 256; ++i)
                lut[i] = srgb_to_linear(float(i) / 255.0f);
            return lut;
        }();
        Dictionary tex_map = recipe.get("textures", Dictionary());
        Dictionary sampler_states = recipe.get("sampler_state", Dictionary());
        Array tex_keys = tex_map.keys();
        for (int ti = 0; ti < tex_keys.size(); ++ti) {
            String tk = tex_keys[ti];
            Ref<Texture2D> t2d = tex_map[tk];
            if (t2d.is_null()) continue;
            Dictionary prov = t2d->has_meta("angara_fx_native_texture")
                                  ? Dictionary(t2d->get_meta("angara_fx_native_texture"))
                                  : Dictionary();
            Dictionary sstate = sampler_states.has(tk) && sampler_states[tk].get_type() == Variant::DICTIONARY
                                    ? Dictionary(sampler_states[tk])
                                    : Dictionary();
            // TextureBuilder stores UE addressing in the original descriptor.
            // Keep explicit sampler overrides and older flat metadata usable.
            Dictionary descriptor = prov.get("descriptor_contract", Dictionary());
            auto address = [&](const String &key) {
                return parse_addr_mode(String(sstate.get(key, prov.get(key, descriptor.get(key, "TA_Wrap")))));
            };
            const AddrMode ax = address("address_x");
            const AddrMode ay = address("address_y");
            int level = nbtexture::resident_level(t2d, prov, records);
            const int srgb = sstate.has("srgb") ? int(bool(sstate["srgb"])) :
                             prov.has("srgb") ? int(bool(prov["srgb"])) :
                             descriptor.has("srgb") ? int(bool(descriptor["srgb"])) : -1;
            ImageKey cache_key(t2d->get_instance_id(), level, ax, ay, srgb);
            std::shared_ptr<CachedImage> cached;
            {
                std::lock_guard<std::mutex> lk(s_img_cache_mu);
                auto it = s_img_cache.find(cache_key);
                if (it != s_img_cache.end())
                    cached = it->second;
            }
            if (!cached) {
                Ref<Image> img = t2d->get_image();
                if (img.is_null() || img->is_empty()) continue;
                // A projector evaluates its first resident mip on the CPU. Verify the
                // image as well as the profile before indexing its compressed payload.
                if (level > 0) {
                    if (1 + img->get_mipmap_count() != int(prov.get("mip_count", 0))) {
                        level = 0;
                        std::get<1>(cache_key) = 0;
                    } else {
                        const PackedByteArray bytes = img->get_data();
                        const int64_t end = level == img->get_mipmap_count() ? bytes.size() : img->get_mipmap_offset(level + 1);
                        img = Image::create_from_data(std::max(1, img->get_width() >> level),
                            std::max(1, img->get_height() >> level), false, img->get_format(),
                            bytes.slice(img->get_mipmap_offset(level), end));
                        if (img.is_null() || img->is_empty()) continue;
                    }
                }
                if (img->is_compressed() && img->decompress() != OK) continue;
                auto ci = std::make_shared<CachedImage>();
                ci->w = img->get_width();
                ci->h = img->get_height();
                ci->addr_x = ax;
                ci->addr_y = ay;
                ci->has_source_transfer = srgb >= 0;
                if (ci->has_source_transfer)
                    ci->default_srgb = srgb != 0;
                else
                    ci->default_srgb = (img->get_format() == Image::FORMAT_RGBA8 || img->get_format() == Image::FORMAT_RGB8);
                const size_t n_px = size_t(ci->w) * size_t(ci->h);
                ci->rgba.resize(n_px * 4);
                ci->rgba_linear.resize(n_px * 4);
                if (img->get_format() == Image::FORMAT_RGBA8) {
                    PackedByteArray raw = img->get_data();
                    const uint8_t *src = raw.ptr();
                    const float inv255 = 1.0f / 255.0f;
                    for (size_t idx = 0; idx < n_px; ++idx) {
                        const size_t off = idx * 4;
                        const uint8_t r = src[off + 0], g = src[off + 1], b = src[off + 2], a = src[off + 3];
                        ci->rgba[off + 0] = r * inv255;
                        ci->rgba[off + 1] = g * inv255;
                        ci->rgba[off + 2] = b * inv255;
                        ci->rgba[off + 3] = a * inv255;
                        ci->rgba_linear[off + 0] = srgb_lut[r];
                        ci->rgba_linear[off + 1] = srgb_lut[g];
                        ci->rgba_linear[off + 2] = srgb_lut[b];
                        ci->rgba_linear[off + 3] = a * inv255;
                    }
                } else {
                    for (int py = 0; py < ci->h; ++py) {
                        for (int px = 0; px < ci->w; ++px) {
                            Color c = img->get_pixel(px, py);
                            size_t off = size_t(py * ci->w + px) * 4;
                            ci->rgba[off + 0] = c.r;
                            ci->rgba[off + 1] = c.g;
                            ci->rgba[off + 2] = c.b;
                            ci->rgba[off + 3] = c.a;
                            ci->rgba_linear[off + 0] = srgb_to_linear(c.r);
                            ci->rgba_linear[off + 1] = srgb_to_linear(c.g);
                            ci->rgba_linear[off + 2] = srgb_to_linear(c.b);
                            ci->rgba_linear[off + 3] = c.a;
                        }
                    }
                }
                {
                    std::lock_guard<std::mutex> lk(s_img_cache_mu);
                    if (s_img_cache.size() >= 64)
                        s_img_cache.clear();
                    s_img_cache[cache_key] = ci;
                }
                cached = std::move(ci);
            }
            texture_signature += tk + ":" + String::num_int64(t2d->get_instance_id()) + ":" +
                String::num_int64(level) + ":" + String::num_int64(ax) + ":" + String::num_int64(ay) +
                ":" + String::num_int64(srgb) + ";";
            tex_to_idx[std::string(tk.utf8().get_data())] = int(images.size());
            images.push_back(std::move(cached));
        }
        if (!texture_signature.is_empty())
            texture_signature = texture_signature.sha256_text();

        Array nkeys = nodes.keys();
        ops.resize(nkeys.size());
        for (int i = 0; i < nkeys.size(); ++i)
            name_to_idx[std::string(String(nkeys[i]).utf8().get_data())] = i;

        for (int i = 0; i < nkeys.size(); ++i) {
            Dictionary node = nodes[nkeys[i]];
            Dictionary props = node.get("authored_properties", Dictionary());
            Array inputs = node.get("inputs", Array());
            String cls = String(node.get("class", "")).trim_prefix("MaterialExpression");
            String op_code = String(node.get("op", "")).to_lower();
            CompiledOp &op = ops[i];

            if (cls == "Constant") {
                op.kind = OP_CONST;
                op.cval = Val::s(float(double(props.get("R", 0.0))));
            } else if (cls == "Constant2Vector") {
                op.kind = OP_CONST;
                op.cval = Val::v2(float(double(props.get("R", 0.0))), float(double(props.get("G", 0.0))));
            } else if (cls == "Constant3Vector" || cls == "Constant4Vector") {
                op.kind = OP_CONST;
                Variant cv = props.get("Constant", Color(0, 0, 0, 1));
                Color c = cv.get_type() == Variant::COLOR ? Color(cv) : Color(0, 0, 0, 1);
                if (cv.get_type() == Variant::DICTIONARY) {
                    Dictionary d = cv;
                    c = Color(float(double(d.get("R", 0.0))), float(double(d.get("G", 0.0))),
                              float(double(d.get("B", 0.0))), float(double(d.get("A", 1.0))));
                }
                op.cval = cls == "Constant3Vector" ? Val::v3(c.r, c.g, c.b) : Val::v4(c.r, c.g, c.b, c.a);
            } else if (cls == "ScalarParameter") {
                op.kind = OP_CONST;
                String pname = props.get("ParameterName", node.get("parameter_name", ""));
                float defv = float(double(props.get("DefaultValue", 0.0)));
                op.cval = Val::s(scalars.has(pname) ? float(double(scalars[pname])) : defv);
            } else if (cls == "VectorParameter") {
                op.kind = OP_CONST;
                String pname = props.get("ParameterName", node.get("parameter_name", ""));
                Color c(0, 0, 0, 1);
                if (vectors.has(pname)) {
                    Variant vv = vectors[pname];
                    if (vv.get_type() == Variant::ARRAY) {
                        Array a = vv;
                        c = Color(a.size() > 0 ? float(double(a[0])) : 0.0f,
                                  a.size() > 1 ? float(double(a[1])) : 0.0f,
                                  a.size() > 2 ? float(double(a[2])) : 0.0f,
                                  a.size() > 3 ? float(double(a[3])) : 1.0f);
                    } else if (vv.get_type() == Variant::COLOR) {
                        c = Color(vv);
                    } else if (vv.get_type() == Variant::VECTOR4) {
                        const Vector4 v = vv;
                        c = Color(v.x, v.y, v.z, v.w);
                    }
                } else if (props.has("DefaultValue") && props["DefaultValue"].get_type() == Variant::DICTIONARY) {
                    Dictionary d = props["DefaultValue"];
                    c = Color(float(double(d.get("R", 0.0))), float(double(d.get("G", 0.0))),
                              float(double(d.get("B", 0.0))), float(double(d.get("A", 1.0))));
                }
                op.cval = Val::v4(c.r, c.g, c.b, c.a);
            } else if (cls == "DecalColor") {
                op.kind = OP_DECAL_COLOR;
            } else if (cls == "DecalLifetimeOpacity") {
                op.kind = OP_DECAL_FADE;
                uses_fade = true;
            } else if (cls == "Time") {
                op.kind = OP_TIME;
                uses_time = true;
            } else if (cls == "TextureCoordinate") {
                op.kind = OP_TEXCOORD;
                op.f0 = float(double(props.get("UTiling", 1.0)));
                op.f1 = float(double(props.get("VTiling", 1.0)));
            } else if (cls == "Panner") {
                op.kind = OP_PANNER;
                uses_time = true;
                op.f0 = float(double(props.get("SpeedX", 0.0)));
                op.f1 = float(double(props.get("SpeedY", 0.0)));
                op.in[0] = find_in(inputs, "Coordinate");
                op.in[1] = find_in(inputs, "Time");
                op.in[2] = find_in(inputs, "Speed");
            } else if (cls == "WorldPosition" || cls == "AbsoluteWorldPosition") {
                op.kind = OP_WORLD_POS;
                uses_receiver_surface = true;
            } else if (cls == "ObjectPositionWS" || cls == "ActorPositionWS") {
                op.kind = OP_OBJ_POS;
            } else if (cls == "SceneTexture") {
                op.kind = OP_SCENE_TEXTURE;
                String stid = String(props.get("SceneTextureId",
                                               node.get("scene_texture_id",
                                                        node.get("semantic", "PPI_WorldNormal"))));
                if (stid.contains("SceneDepth") || stid.contains("DeviceZ")) {
                    op.scene_tex_semantic = STEX_SCENE_DEPTH;
                    uses_receiver_surface = true;
                    uses_camera_depth = true;
                } else if (stid.contains("CustomDepth")) {
                    op.scene_tex_semantic = STEX_CUSTOM_DEPTH;
                    uses_receiver_surface = true;
                    uses_camera_depth = true;
                } else if (stid.contains("PostProcessInput0")) {
                    op.scene_tex_semantic = STEX_POST_PROCESS_0;
                } else if (stid.contains("SceneColor")) {
                    op.scene_tex_semantic = STEX_SCENE_COLOR;
                } else if (stid.contains("BaseColor")) {
                    op.scene_tex_semantic = STEX_BASE_COLOR;
                } else {
                    op.scene_tex_semantic = STEX_WORLD_NORMAL;
                    uses_receiver_surface = true;
                }
            } else if (cls == "SceneDepth" || cls == "PixelDepth") {
                op.kind = OP_SCENE_TEXTURE;
                op.scene_tex_semantic = STEX_SCENE_DEPTH;
                uses_receiver_surface = true;
                uses_camera_depth = true;
            } else if (cls == "PixelNormalWS" || cls == "SceneNormal" || cls == "SceneNormalWS" ||
                       cls == "VertexNormalWS" || op_code == "vertex_normal_ws") {
                op.kind = OP_PIXEL_NORMAL;
                uses_receiver_surface = true;
            } else if (cls == "TextureObject" || cls == "TextureObjectParameter" ||
                       op_code == "texture_object" || op_code == "texture_object_parameter") {
                op.kind = OP_TEX_OBJECT;
                String tpath = node.get("effective_texture_path", node.get("default_texture_path", props.get("Texture", "")));
                auto tit = tex_to_idx.find(std::string(tpath.utf8().get_data()));
                op.tex_idx = tit != tex_to_idx.end() ? tit->second : -1;
                op.cval = Val::s(float(op.tex_idx));
            } else if (cls == "TextureSample" || cls == "TextureSampleParameter2D" || op_code == "texture_sample") {
                op.kind = OP_TEX_SAMPLE;
                String tpath = node.get("effective_texture_path", node.get("default_texture_path", ""));
                auto tit = tex_to_idx.find(std::string(tpath.utf8().get_data()));
                op.tex_idx = tit != tex_to_idx.end() ? tit->second : -1;
                String stype = String(props.get("SamplerType", node.get("sampler_type", "")));
                if (stype.contains("Linear") || stype.contains("Masks") || stype.contains("Alpha") ||
                    stype.contains("Normal") || stype.contains("Data"))
                    op.tex_srgb = false;
                else if (stype.contains("Color") || stype.contains("Grayscale"))
                    op.tex_srgb = true;
                else
                    op.tex_srgb = (op.tex_idx >= 0 && op.tex_idx < int(images.size())) ? images[op.tex_idx]->default_srgb : false;
                op.in[0] = find_in(inputs, "Coordinates");
                op.in[1] = find_in(inputs, "Tex");
                if (op.in[1].node < 0) op.in[1] = find_in(inputs, "TextureObject");
            } else if (cls == "StaticSwitchParameter" || cls == "StaticSwitch") {
                op.kind = OP_PASSTHROUGH;
                bool branch_a = bool(props.get("DefaultValue", false));
                String pname = String(props.get("ParameterName", node.get("parameter_name", "")));
                Dictionary static_switches = params.get("static_switch", Dictionary());
                if (!pname.is_empty() && static_switches.has(pname))
                    branch_a = bool(static_switches[pname]);
                if (!pname.is_empty() && live_params.has(pname))
                    branch_a = bool(live_params[pname]);
                if (node.has("selected_branch")) {
                    Variant sb = node["selected_branch"];
                    if (sb.get_type() == Variant::BOOL)
                        branch_a = bool(sb);
                    else {
                        String sbs = String(sb).to_lower();
                        branch_a = (sbs == "a" || sbs == "true" || sbs == "1");
                    }
                } else if (node.has("effective_value")) {
                    branch_a = bool(node["effective_value"]);
                } else if (node.has("active_branch")) {
                    String ab = String(node["active_branch"]).to_lower();
                    branch_a = (ab == "a" || ab == "true" || ab == "1");
                }
                PinRef pin_a = find_in(inputs, "A");
                if (pin_a.node < 0) pin_a = find_in(inputs, "True");
                PinRef pin_b = find_in(inputs, "B");
                if (pin_b.node < 0) pin_b = find_in(inputs, "False");
                if (pin_a.node < 0 && inputs.size() > 0) pin_a = compile_pin(inputs[0]);
                if (pin_b.node < 0 && inputs.size() > 1) pin_b = compile_pin(inputs[1]);
                // Compile ONLY the active branch so inactive branches are never evaluated.
                op.in[0] = branch_a ? pin_a : pin_b;
                if (op.in[0].node < 0 && inputs.size() == 1)
                    op.in[0] = compile_pin(inputs[0]);
            } else if (cls == "Reroute" || cls == "NamedRerouteUsage") {
                op.kind = OP_PASSTHROUGH;
                if (inputs.size() > 0) {
                    op.in[0] = compile_pin(inputs[0]);
                } else if (node.has("declaration")) {
                    String decl = String(node["declaration"]);
                    auto dit = name_to_idx.find(std::string(decl.utf8().get_data()));
                    if (dit != name_to_idx.end())
                        op.in[0].node = dit->second;
                }
            } else if (cls == "Add" || cls == "Subtract" || cls == "Multiply" || cls == "Divide" || cls == "Max" || cls == "Min") {
                op.kind = cls == "Add" ? OP_ADD : cls == "Subtract" ? OP_SUB : cls == "Multiply" ? OP_MUL
                        : cls == "Divide" ? OP_DIV : cls == "Max" ? OP_MAX : OP_MIN;
                // Default-valued input properties may be omitted by the UE exporter.
                op.f0 = float(double(props.get("ConstA", (cls == "Divide" || cls == "Subtract") ? 1.0 : 0.0)));
                op.f1 = float(double(props.get("ConstB", cls == "Divide" ? 2.0 : 1.0)));
                op.in[0] = find_in(inputs, "A");
                op.in[1] = find_in(inputs, "B");
            } else if (cls == "Power") {
                op.kind = OP_POW;
                op.f0 = float(double(props.get("ConstExponent", 2.0)));
                op.in[0] = find_in(inputs, "Base");
                op.in[1] = find_in(inputs, "Exponent");
                if (op.in[1].node < 0) op.in[1] = find_in(inputs, "Exp");
            } else if (cls == "Abs" || cls == "OneMinus" || cls == "Saturate" || cls == "Round" || cls == "Floor" || cls == "Ceil" || cls == "Frac" || cls == "SquareRoot") {
                op.kind = cls == "Abs" ? OP_ABS : cls == "OneMinus" ? OP_ONEMINUS : cls == "Saturate" ? OP_SATURATE
                        : cls == "Round" ? OP_ROUND : cls == "Floor" ? OP_FLOOR : cls == "Ceil" ? OP_CEIL
                        : cls == "Frac" ? OP_FRAC : OP_SQRT;
                if (inputs.size() > 0) op.in[0] = compile_pin(inputs[0]);
            } else if (cls == "Sine" || cls == "Cosine") {
                op.kind = cls == "Sine" ? OP_SIN : OP_COS;
                float period = float(double(props.get("Period", 1.0)));
                op.f0 = period != 0.0f ? (6.28318530718f / period) : 6.28318530718f;
                if (inputs.size() > 0) op.in[0] = compile_pin(inputs[0]);
            } else if (cls == "Clamp") {
                op.kind = OP_CLAMP;
                op.f0 = float(double(props.get("MinDefault", 0.0)));
                op.f1 = float(double(props.get("MaxDefault", 1.0)));
                op.in[0] = find_in(inputs, "Input");
                op.in[1] = find_in(inputs, "Min");
                op.in[2] = find_in(inputs, "Max");
            } else if (cls == "Step") {
                op.kind = OP_STEP;
                op.f0 = float(double(props.get("ConstY", 0.0)));
                op.f1 = float(double(props.get("ConstX", 1.0)));
                op.in[0] = find_in(inputs, "Y");
                op.in[1] = find_in(inputs, "X");
            } else if (cls == "SmoothStep") {
                op.kind = OP_SMOOTHSTEP;
                op.f0 = float(double(props.get("ConstMin", 0.0)));
                op.f1 = float(double(props.get("ConstMax", 1.0)));
                op.f2 = float(double(props.get("ConstValue", 0.0)));
                op.in[0] = find_in(inputs, "Min");
                op.in[1] = find_in(inputs, "Max");
                op.in[2] = find_in(inputs, "Value");
            } else if (cls == "LinearInterpolate") {
                op.kind = OP_LERP;
                op.f0 = float(double(props.get("ConstA", 0.0)));
                op.f1 = float(double(props.get("ConstB", 1.0)));
                op.f2 = float(double(props.get("ConstAlpha", 0.5)));
                op.in[0] = find_in(inputs, "A");
                op.in[1] = find_in(inputs, "B");
                op.in[2] = find_in(inputs, "Alpha");
            } else if (cls == "AppendVector") {
                op.kind = OP_APPEND;
                op.in[0] = find_in(inputs, "A");
                op.in[1] = find_in(inputs, "B");
            } else if (cls == "ComponentMask") {
                op.kind = OP_MASK;
                if (inputs.size() > 0) op.in[0] = compile_pin(inputs[0]);
                if (bool(props.get("R", false))) op.mask[op.mask_len++] = 0;
                if (bool(props.get("G", false))) op.mask[op.mask_len++] = 1;
                if (bool(props.get("B", false))) op.mask[op.mask_len++] = 2;
                if (bool(props.get("A", false))) op.mask[op.mask_len++] = 3;
            } else if (cls == "Desaturation") {
                op.kind = OP_DESAT;
                if (inputs.size() > 0) op.in[0] = compile_pin(inputs[0]);
                op.in[1] = find_in(inputs, "Fraction");
            } else if (cls == "DotProduct") {
                op.kind = OP_DOT;
                op.in[0] = find_in(inputs, "A");
                op.in[1] = find_in(inputs, "B");
            } else if (cls == "Arctangent2") {
                op.kind = OP_ATAN2;
                op.in[0] = find_in(inputs, "Y");
                op.in[1] = find_in(inputs, "X");
            } else if (cls == "If") {
                op.kind = OP_IF;
                op.f0 = float(double(props.get("ConstB", 0.0)));
                op.f1 = float(double(props.get("EqualsThreshold", 0.00001)));
                op.in[0] = find_in(inputs, "A");
                op.in[1] = find_in(inputs, "B");
                op.in[2] = find_in(inputs, "AGreaterThanB");
                op.in[3] = find_in(inputs, "ALessThanB");
                op.in[4] = find_in(inputs, "AEqualsB");
            } else if (cls == "MaterialFunctionCall") {
                String fpath = String(node.get("material_function_path", ""));
                if (fpath.is_empty())
                    fpath = String(props.get("MaterialFunction", ""));
                if (fpath.contains("RadialGradientExponential")) {
                    op.kind = OP_FN_RADIAL_GRAD;
                    op.in[0] = find_in(inputs, "UVs");
                    op.in[1] = find_in(inputs, "CenterPosition");
                    op.in[2] = find_in(inputs, "Radius");
                    op.in[3] = find_in(inputs, "Density");
                    op.in[4] = find_in(inputs, "Invert Density");
                    if (op.in[4].node < 0) op.in[4] = find_in(inputs, "InvertDensity");
                } else if (fpath.contains("VectorToRadialValue")) {
                    op.kind = OP_FN_VEC_TO_RADIAL;
                    op.in[0] = find_in(inputs, "Vector or UVs");
                    op.in[1] = find_in(inputs, "Swizzle Coordinate Output");
                } else if (fpath.contains("CustomRotator")) {
                    op.kind = OP_FN_CUSTOM_ROT;
                    op.in[0] = find_in(inputs, "UVs");
                    op.in[1] = find_in(inputs, "Rotation Center");
                    op.in[2] = find_in(inputs, "Rotation Angle");
                } else if (fpath.contains("HueShift")) {
                    op.kind = OP_FN_HUE_SHIFT;
                    op.in[0] = find_in(inputs, "Hue Shift Percentage");
                    op.in[1] = find_in(inputs, "Texture");
                } else if (fpath.contains("Blend_LinearDodge")) {
                    op.kind = OP_FN_LIN_DODGE;
                    op.in[0] = find_in(inputs, "Blend");
                    op.in[1] = find_in(inputs, "Base");
                } else if (fpath.contains("ParallaxOcclusionMapping")) {
                    op.kind = OP_POM_UV;
                    op.in[0] = find_in(inputs, "UVs");
                    if (op.in[0].node < 0) op.in[0] = find_in(inputs, "Coordinates");
                    if (op.in[0].node < 0) op.in[0] = find_in(inputs, "UV");
                    op.in[1] = find_in(inputs, "Height Ratio");
                    if (op.in[1].node < 0) op.in[1] = find_in(inputs, "HeightRatio");
                    op.in[2] = find_in(inputs, "Reference Plane");
                    if (op.in[2].node < 0) op.in[2] = find_in(inputs, "ReferencePlane");
                    op.in[3] = find_in(inputs, "Heightmap Texture");
                    if (op.in[3].node < 0) op.in[3] = find_in(inputs, "HeightmapTexture");
                    if (op.in[3].node < 0) op.in[3] = find_in(inputs, "Tex");
                    if (op.in[3].node < 0) op.in[3] = find_in(inputs, "TextureObject");
                }
            } else if (op_code == "pom_uv" || cls == "ParallaxOcclusionMapping") {
                op.kind = OP_POM_UV;
                op.in[0] = find_in(inputs, "UVs");
                if (op.in[0].node < 0) op.in[0] = find_in(inputs, "Coordinates");
                if (op.in[0].node < 0) op.in[0] = find_in(inputs, "UV");
                if (op.in[0].node < 0 && inputs.size() > 0) op.in[0] = compile_pin(inputs[0]);
                op.in[1] = find_in(inputs, "Height Ratio");
                if (op.in[1].node < 0) op.in[1] = find_in(inputs, "HeightRatio");
                op.in[2] = find_in(inputs, "Reference Plane");
                if (op.in[2].node < 0) op.in[2] = find_in(inputs, "ReferencePlane");
                op.in[3] = find_in(inputs, "Heightmap Texture");
                if (op.in[3].node < 0) op.in[3] = find_in(inputs, "HeightmapTexture");
                if (op.in[3].node < 0) op.in[3] = find_in(inputs, "Tex");
                if (op.in[3].node < 0) op.in[3] = find_in(inputs, "TextureObject");
            } else if (cls == "Normalize" || op_code == "normalize") {
                op.kind = OP_NORMALIZE;
                op.in[0] = find_in(inputs, "VectorInput");
                if (op.in[0].node < 0) op.in[0] = find_in(inputs, "Input");
                if (op.in[0].node < 0 && inputs.size() > 0) op.in[0] = compile_pin(inputs[0]);
            } else if (cls == "DynamicParameter" || op_code == "dynamic_parameter") {
                op.kind = OP_DYNAMIC_PARAM;
                Val dv = Val::v4(1.0f, 1.0f, 1.0f, 1.0f);
                Variant raw_def = props.get("DefaultValue", Variant());
                if (raw_def.get_type() == Variant::COLOR) {
                    Color c = raw_def;
                    dv = Val::v4(c.r, c.g, c.b, c.a);
                } else if (raw_def.get_type() == Variant::VECTOR4) {
                    Vector4 v4 = raw_def;
                    dv = Val::v4(v4.x, v4.y, v4.z, v4.w);
                } else if (raw_def.get_type() == Variant::DICTIONARY) {
                    Dictionary d = raw_def;
                    dv = Val::v4(float(double(d.get("R", d.get("X", 1.0)))),
                                 float(double(d.get("G", d.get("Y", 1.0)))),
                                 float(double(d.get("B", d.get("Z", 1.0)))),
                                 float(double(d.get("A", d.get("W", 1.0)))));
                } else if (raw_def.get_type() == Variant::ARRAY) {
                    Array a = raw_def;
                    dv = Val::v4(a.size() > 0 ? float(double(a[0])) : 1.0f,
                                 a.size() > 1 ? float(double(a[1])) : 1.0f,
                                 a.size() > 2 ? float(double(a[2])) : 1.0f,
                                 a.size() > 3 ? float(double(a[3])) : 1.0f);
                }
                int pidx = int(props.get("ParameterIndex", 0));
                String dyn_key = pidx == 0 ? String("DynamicParameter") : (String("DynamicParameter") + String::num_int64(pidx));
                if (vectors.has(dyn_key)) {
                    Variant lv = vectors[dyn_key];
                    if (lv.get_type() == Variant::COLOR) {
                        Color c = lv;
                        dv = Val::v4(c.r, c.g, c.b, c.a);
                    } else if (lv.get_type() == Variant::VECTOR4) {
                        Vector4 v4 = lv;
                        dv = Val::v4(v4.x, v4.y, v4.z, v4.w);
                    } else if (lv.get_type() == Variant::ARRAY) {
                        Array a = lv;
                        for (int ci = 0; ci < 4 && ci < a.size(); ++ci)
                            dv.v[ci] = float(double(a[ci]));
                    }
                }
                if (props.get("ParamNames", Variant()).get_type() == Variant::ARRAY) {
                    Array pnames = props["ParamNames"];
                    for (int ci = 0; ci < 4 && ci < pnames.size(); ++ci) {
                        String pn = String(pnames[ci]);
                        if (!pn.is_empty() && scalars.has(pn))
                            dv.v[ci] = float(double(scalars[pn]));
                    }
                }
                op.cval = dv;
            } else if (cls == "Distance" || op_code == "distance") {
                op.kind = OP_DISTANCE;
                op.in[0] = find_in(inputs, "A");
                op.in[1] = find_in(inputs, "B");
                if (op.in[0].node < 0 && inputs.size() > 0) op.in[0] = compile_pin(inputs[0]);
                if (op.in[1].node < 0 && inputs.size() > 1) op.in[1] = compile_pin(inputs[1]);
            } else if (cls == "Length" || op_code == "length") {
                op.kind = OP_LENGTH;
                op.in[0] = find_in(inputs, "Input");
                if (op.in[0].node < 0 && inputs.size() > 0) op.in[0] = compile_pin(inputs[0]);
            } else if (cls == "RotateAboutAxis" || op_code == "rotate_about_axis") {
                op.kind = OP_ROTATE_ABOUT_AXIS;
                op.f0 = float(double(props.get("Period", 1.0)));
                op.in[0] = find_in(inputs, "NormalizedRotationAxis");
                if (op.in[0].node < 0) op.in[0] = find_in(inputs, "Axis");
                op.in[1] = find_in(inputs, "RotationAngle");
                if (op.in[1].node < 0) op.in[1] = find_in(inputs, "Angle");
                op.in[2] = find_in(inputs, "PivotPoint");
                if (op.in[2].node < 0) op.in[2] = find_in(inputs, "Pivot");
                op.in[3] = find_in(inputs, "Position");
                if (op.in[0].node < 0 && inputs.size() > 0) op.in[0] = compile_pin(inputs[0]);
                if (op.in[1].node < 0 && inputs.size() > 1) op.in[1] = compile_pin(inputs[1]);
                if (op.in[2].node < 0 && inputs.size() > 2) op.in[2] = compile_pin(inputs[2]);
                if (op.in[3].node < 0 && inputs.size() > 3) op.in[3] = compile_pin(inputs[3]);
            } else if (op_code == "vector_to_radial_value" || cls == "VectorToRadialValue" ||
                       (cls == "Custom" && (String(props.get("Code", "")).contains("atan2") ||
                                            String(props.get("Description", "")).contains("VectorToRadialValue")))) {
                op.kind = OP_FN_VEC_TO_RADIAL;
                op.in[0] = find_in(inputs, "Vector or UVs");
                if (op.in[0].node < 0) op.in[0] = find_in(inputs, "Input");
                if (op.in[0].node < 0 && inputs.size() > 0) op.in[0] = compile_pin(inputs[0]);
            }
        }
        Dictionary outputs = recipe.get("outputs", Dictionary());
        pin_base = compile_pin(outputs.get("MP_BaseColor", Dictionary()));
        pin_opac = compile_pin(outputs.get("MP_Opacity", Dictionary()));
        pin_emis = compile_pin(outputs.get("MP_EmissiveColor", Dictionary()));
        pin_roughness = compile_pin(outputs.get("MP_Roughness", Dictionary()));
        pin_metallic = compile_pin(outputs.get("MP_Metallic", Dictionary()));
        const String material_path = recipe.get("source_material", "");
        if (material_graph.is_valid() && !material_path.is_empty() &&
            String(material_graph->get("source_material")) == material_path) {
            if (!outputs.has("MP_Roughness"))
                pin_roughness = legacy_scalar(material_graph, "Roughness", scalars);
            if (!outputs.has("MP_Metallic"))
                pin_metallic = legacy_scalar(material_graph, "Metallic", scalars);
        }
        if (recipe.get("blend_by_output", Variant()).get_type() == Variant::DICTIONARY)
            blend_by_output = Dictionary(recipe["blend_by_output"]);
        if (recipe.has("coverage_cutoff"))
            coverage_cutoff = std::max(0.0f, float(double(recipe["coverage_cutoff"])));
        // The projector basis maps Godot +X to source +Y, -Y to +X and
        // -Z to +Z. DeferredDecal.usf addresses the box in Z,Y order.
        const Dictionary projector = recipe.get("projector_contract", Dictionary());
        const Array axes = projector.get("uv_axes", Array());
        const Array flips = projector.get("uv_flip", Array());
        const Dictionary depth = projector.get("projector_depth", Dictionary());
        depth_along_local_x = depth.get("axis", "") == Variant("local_x");
        swap_uv = axes.size() == 2 && axes[0] == Variant("local_z") && axes[1] == Variant("local_y");
        const bool yz = axes.size() == 2 && axes[0] == Variant("local_y") && axes[1] == Variant("local_z");
        flip_u = bool(recipe.get("flip_u", flips.size() == 2 && bool(flips[0]))) != swap_uv;
        flip_v = bool(recipe.get("flip_v", flips.size() == 2 && bool(flips[1]))) != yz;
        String depth_type = String(recipe.get("depth_type", "")).to_lower();
        use_projector_signed_depth =
            (depth_type == "projector_signed_depth" || depth_type == "projector_depth" || depth_type == "local_depth");
        if (bool(recipe.get("requires_receiver_position", false)))
            uses_receiver_surface = true;
    }

    static inline Vector3 godot_to_ue_cm(const Vector3 &p) {
        return Vector3(-p.z, p.x, p.y) * 100.0f;
    }
    static inline Vector3 godot_dir_to_ue(const Vector3 &d) {
        Vector3 n(-d.z, d.x, d.y);
        float l = n.length();
        return l > 1e-6f ? (n / l) : Vector3(0.0f, 0.0f, 1.0f);
    }

    struct EvalCtx {
        const CompiledGraph &g;
        Color decal_color;
        float decal_fade = 1.0f, sim_time = 0.0f, u = 0.5f, v = 0.5f;
        Vector3 decal_pos_ue;
        Vector3 decal_size_ue;
        // Actual receiver fragment world position (UE cm), surface normal (UE Z-up),
        // view-space camera depth dot(P - C, camera_forward) * 100 (UE cm), and projector-local signed depth (UE cm).
        Vector3 receiver_world_pos_ue;
        Vector3 receiver_world_normal_ue = Vector3(0.0f, 0.0f, 1.0f);
        float receiver_camera_depth_cm = -1.0f;
        float receiver_local_depth_cm = 0.0f;
        bool has_camera_depth = false;
        bool has_receiver_sample = false;
        bool camera_depth_unmeasured = false;
        std::vector<uint8_t> unmeasured_nodes;
        std::vector<Val> cache;
        std::vector<int> stamp;
        int cur_stamp = 0;

        EvalCtx(const CompiledGraph &graph)
            : g(graph), unmeasured_nodes(graph.ops.size(), 0), cache(graph.ops.size()), stamp(graph.ops.size(), 0) {}

        inline void set_projected_uv(float raw_u, float raw_v) {
            const float x = g.swap_uv ? raw_v : raw_u;
            const float y = g.swap_uv ? raw_u : raw_v;
            u = g.flip_u ? (1.0f - x) : x;
            v = g.flip_v ? (1.0f - y) : y;
        }

        // Configure EvalCtx from an actual receiver fragment in Godot world space and projector world transform.
        inline bool set_receiver_fragment(const Vector3 &recv_world_godot, const Vector3 &recv_normal_godot,
                                          const Transform3D &projector_world_godot, const Vector3 &projector_size_godot,
                                          float camera_view_depth_cm = -1.0f) {
            Vector3 local = projector_world_godot.affine_inverse().xform(recv_world_godot);
            float sx = std::max(1e-5f, projector_size_godot.x);
            float sy = std::max(1e-5f, projector_size_godot.y);
            float sz = std::max(1e-5f, projector_size_godot.z);
            float raw_u = local.x / sx + 0.5f;
            float raw_v = local.z / sz + 0.5f;
            set_projected_uv(raw_u, raw_v);
            receiver_world_pos_ue = godot_to_ue_cm(recv_world_godot);
            receiver_world_normal_ue = godot_dir_to_ue(recv_normal_godot);
            receiver_local_depth_cm = local.y * (g.depth_along_local_x ? -100.0f : 100.0f);
            has_camera_depth = (camera_view_depth_cm >= 0.0f && std::isfinite(camera_view_depth_cm));
            // Keep cameraViewDepth strictly independent from projector-local signedDepth;
            // if missing, leave unmeasured (-1.0) so dependent SceneDepth nodes are marked unmeasured.
            receiver_camera_depth_cm = has_camera_depth ? camera_view_depth_cm : -1.0f;
            has_receiver_sample = true;
            return (raw_u >= 0.0f && raw_u <= 1.0f && raw_v >= 0.0f && raw_v <= 1.0f && std::abs(local.y) <= sy * 0.5f);
        }

        inline Val eval_pin(const PinRef &pr, Val fallback) {
            if (pr.node < 0) return fallback;
            Val r = eval_node(pr.node, pr.out_idx);
            if (pr.mask_len > 0) {
                Val out;
                out.ch = pr.mask_len;
                for (int i = 0; i < pr.mask_len; ++i) out.v[i] = r.get(pr.mask[i]);
                if (out.ch == 1) out.v[1] = out.v[2] = out.v[3] = out.v[0];
                return out;
            }
            return r;
        }

        Val eval_node(int idx, int out_idx) {
            const CompiledOp &op = g.ops[idx];
            // Only cache output_index==0 directly; multi-output nodes are cheap selectors
            if (out_idx == 0 && stamp[idx] == cur_stamp)
                return cache[idx];
            if (out_idx == 0) {
                stamp[idx] = cur_stamp;
                cache[idx] = Val::s(0.0f);
            }
            Val r = Val::s(0.0f);
            switch (op.kind) {
                case OP_CONST:
                    if (op.cval.ch == 4) {
                        if (out_idx == 1) r = Val::s(op.cval.v[0]);
                        else if (out_idx == 2) r = Val::s(op.cval.v[1]);
                        else if (out_idx == 3) r = Val::s(op.cval.v[2]);
                        else if (out_idx == 4) r = Val::s(op.cval.v[3]);
                        else if (out_idx == 5) r = op.cval;
                        else r = Val::v3(op.cval.v[0], op.cval.v[1], op.cval.v[2]);
                    } else {
                        r = op.cval;
                    }
                    break;
                case OP_DECAL_COLOR:
                    if (out_idx == 1) r = Val::s(decal_color.r);
                    else if (out_idx == 2) r = Val::s(decal_color.g);
                    else if (out_idx == 3) r = Val::s(decal_color.b);
                    else if (out_idx == 4) r = Val::s(decal_color.a);
                    else r = Val::v4(decal_color.r, decal_color.g, decal_color.b, decal_color.a);
                    break;
                case OP_DECAL_FADE: r = Val::s(decal_fade); break;
                case OP_TIME: r = Val::s(sim_time); break;
                case OP_TEXCOORD: r = Val::v2(u * op.f0, v * op.f1); break;
                case OP_PANNER: {
                    Val c = eval_pin(op.in[0], Val::v2(u, v));
                    Val t = eval_pin(op.in[1], Val::s(sim_time));
                    Val sp = eval_pin(op.in[2], Val::v2(op.f0, op.f1));
                    r = Val::v2(c.get(0) + sp.get(0) * t.get(0), c.get(1) + sp.get(1) * t.get(0));
                    break;
                }
                case OP_WORLD_POS:
                    if (has_receiver_sample)
                        r = Val::v3(receiver_world_pos_ue.x, receiver_world_pos_ue.y, receiver_world_pos_ue.z);
                    else
                        r = Val::v3(decal_pos_ue.x + (u - 0.5f) * decal_size_ue.y,
                                    decal_pos_ue.y + (v - 0.5f) * decal_size_ue.z, decal_pos_ue.z);
                    break;
                case OP_OBJ_POS: r = Val::v3(decal_pos_ue.x, decal_pos_ue.y, decal_pos_ue.z); break;
                case OP_SCENE_TEXTURE:
                    if (op.scene_tex_semantic == STEX_SCENE_DEPTH || op.scene_tex_semantic == STEX_CUSTOM_DEPTH) {
                        if (g.use_projector_signed_depth) {
                            const float d = receiver_local_depth_cm;
                            r = Val::v4(d, d, d, 1.0f);
                        } else if (has_camera_depth) {
                            const float d = receiver_camera_depth_cm;
                            r = Val::v4(d, d, d, 1.0f);
                        } else {
                            camera_depth_unmeasured = true;
                            if (idx >= 0 && idx < int(unmeasured_nodes.size()))
                                unmeasured_nodes[idx] = 1;
                            r = Val::v4(0.0f, 0.0f, 0.0f, 1.0f);
                        }
                    } else if (op.scene_tex_semantic == STEX_WORLD_NORMAL)
                        r = Val::v4(receiver_world_normal_ue.x, receiver_world_normal_ue.y, receiver_world_normal_ue.z, 1.0f);
                    else
                        r = Val::v4(0.0f, 0.0f, 0.0f, 1.0f);
                    break;
                case OP_PIXEL_NORMAL:
                    r = Val::v3(receiver_world_normal_ue.x, receiver_world_normal_ue.y, receiver_world_normal_ue.z);
                    break;
                case OP_TEX_OBJECT:
                    r = op.cval;
                    break;
                case OP_TEX_SAMPLE: {
                    Val uv = eval_pin(op.in[0], Val::v2(u, v));
                    int tidx = op.tex_idx;
                    if (tidx < 0 && op.in[1].node >= 0 && op.in[1].node < int(g.ops.size())) {
                        int src_node = op.in[1].node;
                        for (int hops = 0; hops < 4 && src_node >= 0 && src_node < int(g.ops.size()); ++hops) {
                            if (g.ops[src_node].tex_idx >= 0) {
                                tidx = g.ops[src_node].tex_idx;
                                break;
                            }
                            if (g.ops[src_node].kind == OP_PASSTHROUGH && g.ops[src_node].in[0].node >= 0)
                                src_node = g.ops[src_node].in[0].node;
                            else
                                break;
                        }
                    }
                    Val samp = Val::v4(1.0f, 1.0f, 1.0f, 1.0f);
                    if (tidx >= 0 && tidx < int(g.images.size())) {
                        // TextureObject may resolve a different resource from the sample's default.
                        const CachedImage &image = *g.images[tidx];
                        samp = sample_cached(image, uv.get(0), uv.get(1),
                                             image.has_source_transfer ? image.default_srgb : op.tex_srgb);
                    }
                    if (out_idx == 1) r = Val::s(samp.v[0]);
                    else if (out_idx == 2) r = Val::s(samp.v[1]);
                    else if (out_idx == 3) r = Val::s(samp.v[2]);
                    else if (out_idx == 4) r = Val::s(samp.v[3]);
                    else if (out_idx == 5) r = samp;
                    else r = Val::v3(samp.v[0], samp.v[1], samp.v[2]);
                    break;
                }
                case OP_PASSTHROUGH: r = eval_pin(op.in[0], Val::s(0.0f)); break;
                case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MAX: case OP_MIN: {
                    Val a = eval_pin(op.in[0], Val::s(op.f0));
                    Val b = eval_pin(op.in[1], Val::s(op.f1));
                    int ch = std::max(a.ch, b.ch);
                    r.ch = ch;
                    for (int i = 0; i < ch; ++i) {
                        float av = a.get(i), bv = b.get(i);
                        if (op.kind == OP_ADD) r.v[i] = av + bv;
                        else if (op.kind == OP_SUB) r.v[i] = av - bv;
                        else if (op.kind == OP_MUL) r.v[i] = av * bv;
                        else if (op.kind == OP_DIV)
                            r.v[i] = av / (std::abs(bv) < 1e-5f ? (bv < 0.0f ? -1e-5f : 1e-5f) : bv);
                        else if (op.kind == OP_MAX) r.v[i] = std::max(av, bv);
                        else r.v[i] = std::min(av, bv);
                    }
                    if (ch == 1) r.v[1] = r.v[2] = r.v[3] = r.v[0];
                    break;
                }
                case OP_POW: {
                    Val a = eval_pin(op.in[0], Val::s(0.0f));
                    Val b = eval_pin(op.in[1], Val::s(op.f0));
                    int ch = std::max(a.ch, b.ch);
                    r.ch = ch;
                    // Common.ush PositiveClampedPow also guards a zero base with a negative exponent.
                    for (int i = 0; i < ch; ++i)
                        r.v[i] = a.get(i) <= 2.980233e-8f ? 0.0f : std::pow(a.get(i), b.get(i));
                    if (ch == 1) r.v[1] = r.v[2] = r.v[3] = r.v[0];
                    break;
                }
                case OP_ABS: case OP_ONEMINUS: case OP_SATURATE: case OP_ROUND: case OP_FLOOR: case OP_CEIL: case OP_FRAC: case OP_SQRT: {
                    Val x = eval_pin(op.in[0], Val::s(0.0f));
                    r.ch = x.ch;
                    for (int i = 0; i < x.ch; ++i) {
                        float xv = x.get(i);
                        if (op.kind == OP_ABS) r.v[i] = std::abs(xv);
                        else if (op.kind == OP_ONEMINUS) r.v[i] = 1.0f - xv;
                        else if (op.kind == OP_SATURATE) r.v[i] = std::clamp(xv, 0.0f, 1.0f);
                        else if (op.kind == OP_ROUND) r.v[i] = std::round(xv);
                        else if (op.kind == OP_FLOOR) r.v[i] = std::floor(xv);
                        else if (op.kind == OP_CEIL) r.v[i] = std::ceil(xv);
                        else if (op.kind == OP_FRAC) r.v[i] = xv - std::floor(xv);
                        else r.v[i] = std::sqrt(std::max(0.0f, xv));
                    }
                    if (r.ch == 1) r.v[1] = r.v[2] = r.v[3] = r.v[0];
                    break;
                }
                case OP_SIN: case OP_COS: {
                    Val x = eval_pin(op.in[0], Val::s(0.0f));
                    r.ch = x.ch;
                    for (int i = 0; i < x.ch; ++i)
                        r.v[i] = op.kind == OP_SIN ? std::sin(x.get(i) * op.f0) : std::cos(x.get(i) * op.f0);
                    if (r.ch == 1) r.v[1] = r.v[2] = r.v[3] = r.v[0];
                    break;
                }
                case OP_CLAMP: {
                    Val x = eval_pin(op.in[0], Val::s(0.0f));
                    Val lo = eval_pin(op.in[1], Val::s(op.f0));
                    Val hi = eval_pin(op.in[2], Val::s(op.f1));
                    r.ch = x.ch;
                    for (int i = 0; i < x.ch; ++i) r.v[i] = std::clamp(x.get(i), lo.get(i), hi.get(i));
                    if (r.ch == 1) r.v[1] = r.v[2] = r.v[3] = r.v[0];
                    break;
                }
                case OP_STEP: {
                    Val y = eval_pin(op.in[0], Val::s(op.f0));
                    Val x = eval_pin(op.in[1], Val::s(op.f1));
                    int ch = std::max(x.ch, y.ch);
                    r.ch = ch;
                    for (int i = 0; i < ch; ++i) r.v[i] = x.get(i) >= y.get(i) ? 1.0f : 0.0f;
                    if (ch == 1) r.v[1] = r.v[2] = r.v[3] = r.v[0];
                    break;
                }
                case OP_SMOOTHSTEP: {
                    Val lo = eval_pin(op.in[0], Val::s(op.f0));
                    Val hi = eval_pin(op.in[1], Val::s(op.f1));
                    Val x = eval_pin(op.in[2], Val::s(op.f2));
                    int ch = std::max({lo.ch, hi.ch, x.ch});
                    r.ch = ch;
                    for (int i = 0; i < ch; ++i) {
                        float e0 = lo.get(i), e1 = hi.get(i), xv = x.get(i), d = e1 - e0;
                        float t = std::abs(d) > 1e-7f ? std::clamp((xv - e0) / d, 0.0f, 1.0f) : (xv >= e1 ? 1.0f : 0.0f);
                        r.v[i] = t * t * (3.0f - 2.0f * t);
                    }
                    if (ch == 1) r.v[1] = r.v[2] = r.v[3] = r.v[0];
                    break;
                }
                case OP_LERP: {
                    Val a = eval_pin(op.in[0], Val::s(op.f0));
                    Val b = eval_pin(op.in[1], Val::s(op.f1));
                    Val al = eval_pin(op.in[2], Val::s(op.f2));
                    int ch = std::max({a.ch, b.ch, al.ch});
                    r.ch = ch;
                    for (int i = 0; i < ch; ++i) r.v[i] = a.get(i) + (b.get(i) - a.get(i)) * al.get(i);
                    if (ch == 1) r.v[1] = r.v[2] = r.v[3] = r.v[0];
                    break;
                }
                case OP_APPEND: {
                    Val a = eval_pin(op.in[0], Val::s(0.0f));
                    Val b = eval_pin(op.in[1], Val::s(0.0f));
                    r.ch = 0;
                    for (int i = 0; i < a.ch && r.ch < 4; ++i) r.v[r.ch++] = a.v[i];
                    for (int i = 0; i < b.ch && r.ch < 4; ++i) r.v[r.ch++] = b.v[i];
                    break;
                }
                case OP_MASK: {
                    Val x = eval_pin(op.in[0], Val::s(0.0f));
                    if (op.mask_len == 0) { r = x; break; }
                    r.ch = op.mask_len;
                    for (int i = 0; i < op.mask_len; ++i) r.v[i] = x.get(op.mask[i]);
                    if (r.ch == 1) r.v[1] = r.v[2] = r.v[3] = r.v[0];
                    break;
                }
                case OP_DESAT: {
                    Val x = eval_pin(op.in[0], Val::v3(0, 0, 0));
                    Val f = eval_pin(op.in[1], Val::s(0.0f));
                    float lum = 0.3f * x.get(0) + 0.59f * x.get(1) + 0.11f * x.get(2);
                    float t = f.get(0);
                    r = Val::v3(x.get(0) + (lum - x.get(0)) * t, x.get(1) + (lum - x.get(1)) * t, x.get(2) + (lum - x.get(2)) * t);
                    break;
                }
                case OP_DOT: {
                    Val a = eval_pin(op.in[0], Val::s(0.0f));
                    Val b = eval_pin(op.in[1], Val::s(0.0f));
                    int ch = std::max(a.ch, b.ch);
                    float sum = 0.0f;
                    for (int i = 0; i < ch; ++i) sum += a.get(i) * b.get(i);
                    r = Val::s(sum);
                    break;
                }
                case OP_ATAN2: {
                    Val y = eval_pin(op.in[0], Val::s(0.0f));
                    Val x = eval_pin(op.in[1], Val::s(1.0f));
                    r = Val::s(std::atan2(y.get(0), x.get(0)));
                    break;
                }
                case OP_IF: {
                    Val a = eval_pin(op.in[0], Val::s(0.0f));
                    Val b = eval_pin(op.in[1], Val::s(op.f0));
                    if (a.get(0) > b.get(0) + op.f1) r = eval_pin(op.in[2], Val::s(0.0f));
                    else if (a.get(0) < b.get(0) - op.f1) r = eval_pin(op.in[3], Val::s(0.0f));
                    else r = eval_pin(op.in[4], eval_pin(op.in[2], Val::s(0.0f)));
                    break;
                }
                case OP_FN_RADIAL_GRAD: {
                    Val uv = eval_pin(op.in[0], Val::v2(u, v));
                    Val ctr = eval_pin(op.in[1], Val::v2(0.5f, 0.5f));
                    Val rad = eval_pin(op.in[2], Val::s(0.5f));
                    Val den = eval_pin(op.in[3], Val::s(2.333f));
                    Val inv = eval_pin(op.in[4], Val::s(0.0f));
                    float dx = uv.get(0) - ctr.get(0), dy = uv.get(1) - ctr.get(1);
                    float rv = std::max(1e-6f, rad.get(0));
                    // The source function calls ExponentialDensity with
                    // radius or one minus radius, then selects its complement.
                    const float radius = std::sqrt(dx * dx + dy * dy) / rv;
                    const bool invert = inv.get(0) > 0.5f;
                    const float distance = invert ? radius : std::max(0.0f, 1.0f - radius);
                    const float term = distance * den.get(0);
                    const float transmission = std::exp(-(term * term));
                    r = Val::s(invert ? transmission : 1.0f - transmission);
                    break;
                }
                case OP_FN_VEC_TO_RADIAL: {
                    // The UE function's disconnected input uses TexCoord * 2 - 1.
                    // An explicit vector already includes the caller's transform.
                    Val uv = eval_pin(op.in[0], Val::v2(u * 2.0f - 1.0f, v * 2.0f - 1.0f));
                    float vx = uv.get(0), vy = uv.get(1);
                    float ang = std::atan2(vy, vx) / 6.28318530718f;
                    if (ang < 0.0f) ang += 1.0f;
                    float dist = std::sqrt(vx * vx + vy * vy);
                    if (out_idx == 1 || out_idx == 3) r = Val::s(ang);
                    else if (out_idx == 2) r = Val::s(dist);
                    else if (eval_pin(op.in[1], Val::s(0.0f)).get(0) > 0.5f) r = Val::v2(dist, ang);
                    else r = Val::v2(ang, dist);
                    break;
                }
                case OP_DISTANCE: {
                    Val a = eval_pin(op.in[0], Val::s(0.0f));
                    Val b = eval_pin(op.in[1], Val::s(0.0f));
                    int ch = std::max(a.ch, b.ch);
                    float s2 = 0.0f;
                    for (int i = 0; i < ch; ++i) {
                        float d = a.get(i) - b.get(i);
                        s2 += d * d;
                    }
                    r = Val::s(std::sqrt(s2));
                    break;
                }
                case OP_LENGTH: {
                    Val a = eval_pin(op.in[0], Val::s(0.0f));
                    float s2 = 0.0f;
                    for (int i = 0; i < a.ch; ++i) {
                        float d = a.get(i);
                        s2 += d * d;
                    }
                    r = Val::s(std::sqrt(s2));
                    break;
                }
                case OP_NORMALIZE: {
                    Val a = eval_pin(op.in[0], Val::v3(0.0f, 0.0f, 1.0f));
                    float s2 = 0.0f;
                    for (int i = 0; i < a.ch; ++i) s2 += a.v[i] * a.v[i];
                    float len = std::sqrt(s2);
                    r.ch = a.ch;
                    if (len > 1e-6f) {
                        float inv = 1.0f / len;
                        for (int i = 0; i < a.ch; ++i) r.v[i] = a.v[i] * inv;
                    } else {
                        for (int i = 0; i < a.ch; ++i) r.v[i] = 0.0f;
                    }
                    if (r.ch == 1) r.v[1] = r.v[2] = r.v[3] = r.v[0];
                    break;
                }
                case OP_DYNAMIC_PARAM: {
                    int ch_idx = std::clamp(out_idx, 0, 3);
                    r = Val::s(op.cval.v[ch_idx]);
                    break;
                }
                case OP_POM_UV: {
                    Val uv = eval_pin(op.in[0], Val::v2(u, v));
                    if (out_idx == 0)
                        r = Val::v2(uv.get(0), uv.get(1));
                    else
                        r = Val::s(0.0f);
                    break;
                }
                case OP_ROTATE_ABOUT_AXIS: {
                    Val axv = eval_pin(op.in[0], Val::v3(0.0f, 0.0f, 1.0f));
                    Val angv = eval_pin(op.in[1], Val::s(0.0f));
                    Val pivv = eval_pin(op.in[2], Val::v3(0.0f, 0.0f, 0.0f));
                    Val posv = eval_pin(op.in[3], Val::v3(0.0f, 0.0f, 0.0f));
                    Vector3 axis(axv.get(0), axv.get(1), axv.get(2));
                    float alen = axis.length();
                    if (alen > 1e-6f) axis /= alen;
                    else axis = Vector3(0.0f, 0.0f, 1.0f);
                    Vector3 pivot(pivv.get(0), pivv.get(1), pivv.get(2));
                    Vector3 pos(posv.get(0), posv.get(1), posv.get(2));
                    float period = std::abs(op.f0) > 1e-6f ? op.f0 : 1.0f;
                    float rad = (angv.get(0) / period) * 6.28318530718f;
                    Vector3 closest = pivot + axis * axis.dot(pos - pivot);
                    Vector3 uvec = pos - closest;
                    Vector3 vvec = axis.cross(uvec);
                    Vector3 delta = closest + uvec * std::cos(rad) + vvec * std::sin(rad) - pos;
                    r = Val::v3(delta.x, delta.y, delta.z);
                    break;
                }
                case OP_FN_CUSTOM_ROT: {
                    Val uv = eval_pin(op.in[0], Val::v2(u, v));
                    Val ctr = eval_pin(op.in[1], Val::v2(0.5f, 0.5f));
                    Val ang = eval_pin(op.in[2], Val::s(0.0f));
                    // CustomRotator returns the rotated UV, before texture sampling.
                    const float rad = 6.28318530718f * ang.get(0);
                    float cs = std::cos(rad), sn = std::sin(rad);
                    float dx = uv.get(0) - ctr.get(0), dy = uv.get(1) - ctr.get(1);
                    r = Val::v2(dx * cs - dy * sn + ctr.get(0), dx * sn + dy * cs + ctr.get(1));
                    break;
                }
                case OP_FN_HUE_SHIFT: {
                    Val pct = eval_pin(op.in[0], Val::s(0.0f));
                    Val tex = eval_pin(op.in[1], Val::v3(1, 1, 1));
                    float rad = 6.28318530718f * pct.get(0);
                    float cs = std::cos(rad), sn = std::sin(rad);
                    const float k = 0.577350269f;
                    Vector3 col(tex.get(0), tex.get(1), tex.get(2));
                    Vector3 axis(k, k, k);
                    Vector3 rot = col * cs + axis.cross(col) * sn + axis * (axis.dot(col) * (1.0f - cs));
                    r = Val::v3(rot.x, rot.y, rot.z);
                    break;
                }
                case OP_FN_LIN_DODGE: {
                    Val blend = eval_pin(op.in[0], Val::s(0.0f));
                    Val base = eval_pin(op.in[1], Val::s(0.0f));
                    int ch = std::max(blend.ch, base.ch);
                    r.ch = ch;
                    for (int i = 0; i < ch; ++i) r.v[i] = base.get(i) + blend.get(i);
                    if (ch == 1) r.v[1] = r.v[2] = r.v[3] = r.v[0];
                    break;
                }
            }
            if (out_idx == 0) cache[idx] = r;
            return r;
        }
    };
};

} // namespace godot::nbdecal
