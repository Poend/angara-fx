#include "material_compiler.h"
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/image_texture3d.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace godot::nbmaterial {
namespace {
// Each gradient has two signed axes and a third, neutral channel. Both
// lookup textures use the same ordering but different seeds and encodings.
using Gradient = std::array<int, 3>;
Gradient next_gradient(uint32_t &state) {
    state = 196314165u * state + 907633515u;
    const int index = int(float(state >> 9) * (12.0f / 8388608.0f));
    const int zero = index % 3;
    Gradient result{};
    result[zero == 0 ? 1 : 0] = (index / 3 & 2) ? -1 : 1;
    result[zero == 2 ? 1 : 2] = (index / 3 & 1) ? -1 : 1;
    return result;
}

Ref<ImageTexture> gradient_plane() {
    PackedByteArray bytes;
    bytes.resize(128 * 128 * 4);
    uint8_t *dest = bytes.ptrw();
    uint32_t state = 12345;
    for (int i = 0; i < 128 * 128; ++i) {
        for (int channel : next_gradient(state))
            *dest++ = channel == 0 ? 136 : (channel > 0 ? 255 : 0);
        *dest++ = 0;
    }
    return ImageTexture::create_from_image(Image::create_from_data(128, 128, false, Image::FORMAT_RGBA8, bytes));
}

Ref<ImageTexture3D> gradient_volume() {
    // Repeat the first plane at the far edge in each dimension. Alpha
    // encodes the dot product at the actual texel, including those edges.
    std::array<Gradient, 15 * 15 * 15> gradients;
    uint32_t state = 0x1234;
    for (Gradient &g : gradients)
        g = next_gradient(state);
    TypedArray<Image> images;
    for (int z = 0; z < 16; ++z) {
        PackedByteArray data;
        data.resize(16 * 16 * 4);
        uint8_t *dest = data.ptrw();
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) {
                const Gradient &g = gradients[(z % 15 * 15 + y % 15) * 15 + x % 15];
                for (int channel : g)
                    *dest++ = uint8_t(127 + 127 * channel);
                *dest++ = uint8_t(127 + x * g[0] + y * g[1] + z * g[2]);
            }
        images.append(Image::create_from_data(16, 16, false, Image::FORMAT_RGBA8, data));
    }
    Ref<ImageTexture3D> texture;
    texture.instantiate();
    if (texture->create(Image::FORMAT_RGBA8, 16, 16, 16, false, images) != OK)
        return {};
    return texture;
}

const char *ramp = R"(
vec3 @ramp(vec3 t) {
    return t*t*t*(t*(t*6.0-15.0)+10.0);
}
)";
const char *volume = R"(
float @volume(vec3 pos, float period, int quality) {
    vec3 p = fract(pos / 15.0) * 15.0;
    vec3 uv = floor(p) + @ramp(fract(p));
    vec4 coeff = textureLod(@field, (uv + 0.5) / 16.0, 0.0) * 255.0;
    return dot(p, coeff.rgb / 127.0 - 1.0) - (coeff.a - 127.0);
}
)";
const char *plane = R"(
vec3 @gradient(vec3 cell) {
    vec2 at = cell.xy + vec2(17.0, 89.0) * cell.z;
    return textureLod(@plane, (at + 0.5) / 128.0, 0.0).rgb * 2.0 - 1.0;
}
)";
const char *simplex = R"(
float @simplex_point(vec3 p, vec3 cell) {
    vec3 delta = p - (cell - dot(cell, vec3(1.0 / 6.0)));
    float weight = max(0.0, 0.6 - dot(delta, delta));
    weight *= weight;
    return dot(delta, @gradient(cell)) * weight * weight;
}
float @simplex(vec3 p, float period, int quality) {
    vec3 skew = p + dot(p, vec3(1.0 / 3.0));
    vec3 a = floor(skew);
    vec3 f = fract(skew);
    float hi = max(max(f.x, f.y), f.z);
    float lo = min(min(f.x, f.y), f.z);
    vec3 c = a + vec3(equal(f, vec3(hi)));
    vec3 d = a + vec3(notEqual(f, vec3(lo)));
    return 32.0 * (@simplex_point(p, a) + @simplex_point(p, a + 1.0)
                 + @simplex_point(p, c) + @simplex_point(p, d));
}
)";
const char *pcg = R"(
uvec3 @pcg(ivec3 cell) {
    uvec3 state = uvec3(cell) * 1664525u + 1013904223u;
    for (int i = 0; i < 2; i++) {
        state.x += state.y * state.z;
        state.y += state.z * state.x;
        state.z += state.x * state.y;
    }
    return state >> uvec3(16u);
}
)";
const char *wrap = R"(
vec3 @cell(vec3 cell, float period) {
    return period > 0.0 ? fract(cell / period) * period : cell;
}
)";
const char *cellular = R"(
float @distance_sq(vec3 base, vec3 f, vec3 corner, float period, int quality, float shift) {
    vec3 key = @cell(base + corner, period) + shift;
    vec3 offset = vec3(@pcg(ivec3(key))) / 65535.0 - 0.5;
    if (quality < 4) {
        offset = normalize(offset) * (quality == 3 ? 0.3090 : 0.2588);
    }
    vec3 delta = f - (corner + offset);
    return dot(delta, delta);
}
float @cellular(vec3 p, float period, int quality) {
    float nearest_sq = 100.0;
    vec3 origin = quality == 3 ? p + 0.5 : p;
    int start_cell = quality == 3 ? -1 : 0;
    for (int x = start_cell; x < 2; x++) {
        for (int y = start_cell; y < 2; y++) {
            for (int z = start_cell; z < 2; z++) {
                vec3 off = vec3(float(x), float(y), float(z));
                nearest_sq = min(nearest_sq, @distance_sq(floor(origin), fract(origin), off, period, quality, 0.0));
                if (quality == 2) {
                    nearest_sq = min(nearest_sq, @distance_sq(floor(p+0.5), fract(p+0.5), off, period, quality, 467.0));
                } else if (quality >= 4) {
                    off.x = off.x * 3.0 - 1.0;
                    nearest_sq = min(nearest_sq, @distance_sq(floor(p), fract(p), off, period, quality, 0.0));
                    nearest_sq = min(nearest_sq, @distance_sq(floor(p), fract(p), off.yzx, period, quality, 0.0));
                    nearest_sq = min(nearest_sq, @distance_sq(floor(p), fract(p), off.zxy, period, quality, 0.0));
                }
            }
        }
    }
    return sqrt(nearest_sq) * 2.0 - 1.0;
}
)";
const char *lattice = R"(
float @MODE(vec3 p, float period, int quality) {
    vec3 f = fract(p);
    vec3 w = @ramp(f);
    SETUP
    float corners[8];
    for (int i = 0; i < 8; i++) {
        vec3 off = vec3(float(i & 1), float((i >> 1) & 1), float(i >> 2));
        vec3 key = @cell(floor(p) + off, period);
        CORNER
    }
    float a = mix(mix(corners[0], corners[1], w.x), mix(corners[2], corners[3], w.x), w.y);
    float b = mix(mix(corners[4], corners[5], w.x), mix(corners[6], corners[7], w.x), w.y);
    return mix(a, b, w.z);
}
)";
const char *octaves = R"(
float @sum_MODE(vec3 pos, float footprint, float freq, int levels, float step_scale,
                bool turbulent, vec2 bounds, float period, int quality) {
    vec3 p = pos * freq;
    float width = footprint * freq;
    float weight = 1.0;
    float total = 0.0;
    for (int i = 0; i < levels; i++) {
        weight *= clamp(1.0 - width, 0.0, 1.0);
        float term = @MODE(p, period, quality);
        total += (turbulent ? abs(term) : term) * weight;
        p *= step_scale;
        period *= step_scale;
        width *= step_scale;
        weight *= 1.0 / step_scale;
    }
    return mix(bounds.x, bounds.y, turbulent ? total : total * 0.5 + 0.5);
}
)";
} // namespace

Dictionary Context::noise(const Dictionary &node, const Dictionary &scope) {
    Dictionary props = node["properties"], pins = node["inputs"];
    String kind = text(props, "NoiseFunction", "NOISEFUNCTION_SimplexTex")
                      .trim_prefix("ENoiseFunction::").trim_prefix("NOISEFUNCTION_");
    String prefix = text(options, "symbol_prefix") + "nb_noise_";
    auto define = [&](const String &body) {
        String declaration = body.replace("@", prefix);
        if (!declarations.has(declaration))
            declarations.append(declaration);
    };
    const bool plane_lookup = kind == "SimplexTex" || kind == "GradientTex";
    const bool volume_lookup = kind == "GradientTex3D";
    if (plane_lookup || volume_lookup) {
        String base = volume_lookup ? "nb_noise_field" : "nb_noise_plane";
        String name = text(options, "symbol_prefix") + base;
        if (!uniforms.has(name)) {
            aliases[name] = base;
            if (volume_lookup) {
                Ref<ImageTexture3D> texture = gradient_volume();
                if (texture.is_null()) {
                    error("noise_gradient_volume", "Failed to create the material gradient volume.");
                    return constant(0.0);
                }
                uniforms[name] = texture;
                define("uniform sampler3D @field : filter_linear, repeat_enable;");
            } else {
                uniforms[name] = gradient_plane();
                define("uniform sampler2D @plane : filter_nearest, repeat_enable;");
                define(plane);
            }
        }
    }
    String mode;
    if (volume_lookup) {
        define(ramp);
        define(volume);
        mode = "volume";
    } else if (kind == "SimplexTex") {
        define(simplex);
        mode = "simplex";
    } else if (kind == "VoronoiALU") {
        define(wrap);
        define(pcg);
        define(cellular);
        mode = "cellular";
    } else {
        define(wrap);
        define(ramp);
        String corner, setup;
        if (kind == "GradientTex") {
            mode = "gradient_tex";
            corner = "corners[i] = dot(@gradient(key), f - off);";
        } else if (kind == "GradientALU") {
            define(pcg);
            mode = "gradient_alu";
            corner = R"(uint h = @pcg(ivec3(int(dot(key, vec3(19.0, 47.0, 101.0))), 0, 0)).x;
        vec3 grad = vec3(uvec3(h) & uvec3(32768u,16384u,8192u)) / vec3(16384.0,8192.0,4096.0) - 1.0;
        corners[i] = dot(grad, f - off);)";
        } else if (kind == "ValueALU") {
            mode = "value_alu";
            // The non-tiled 5.9 shader scales the cell seed and its constant
            // offsets separately. Rounding them after addition changes the
            // high-frequency values after the two modular squarings.
            setup = R"(float cell_seed = dot(floor(p), vec3(19.0, 47.0, 101.0)) * (1.0 / 4093.0);
    const float offsets[8] = float[8](0.0, 19.0/4093.0, 47.0/4093.0, 66.0/4093.0,
                                      101.0/4093.0, 120.0/4093.0, 148.0/4093.0, 167.0/4093.0);)";
            corner = R"(float seed = period > 0.0 ? dot(key, vec3(19.0, 47.0, 101.0)) * (1.0 / 4093.0)
                                  : cell_seed + offsets[i];
        float v = fract(seed);
        v = fract(v * v * 4093.0);
        corners[i] = fract(v * v * 4093.0) * 2.0 - 1.0;)";
        } else {
            error("noise_function", "Unknown material noise function: " + kind);
            return constant(0.0);
        }
        define(String(lattice).replace("MODE", mode).replace("SETUP", setup).replace("CORNER", corner));
    }
    define(String(octaves).replace("MODE", mode));
    Dictionary position;
    if (pins.has("Position"))
        position = cast(input(node, "Position", scope, constant(0.0)), 3);
    else {
        feature("world");
        position = expression("(nb_to_ue_direction(nb_original_world_position) * 100.0)", 3);
    }
    Dictionary filter = cast(input(node, "FilterWidth", scope, constant(0.0)), 1);
    auto scalar = [&](const String &name, double fallback) {
        return code(constant(double(props.get(name, fallback))));
    };
    const int levels = std::clamp(int(props.get("Levels", 6)), 1, 10);
    const int quality = int(props.get("Quality", 1));
    const String repeat = bool(props.get("bTiling", false)) ? scalar("RepeatSize", 512.0) : String("0.0");
    const String turbulent = bool(props.get("bTurbulence", true)) ? "true" : "false";
    return expression(prefix + "sum_" + mode + "(" + code(position) + ", " + code(filter) + ", " +
                          scalar("Scale", 1.0) + ", " + String::num_int64(levels) + ", " +
                          scalar("LevelScale", 2.0) + ", " + turbulent + ", vec2(" + scalar("OutputMin", -1.0) +
                          ", " + scalar("OutputMax", 1.0) + "), " + repeat + ", " + String::num_int64(quality) + ")",
                      1);
}
} // namespace godot::nbmaterial
