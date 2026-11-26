#include "vm_to_gpu.h"
#include "vm_program.h"
#include "value_evaluator.h"
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/quaternion.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/variant/vector4.hpp>
#include <cmath>
#include <unordered_map>
#include <vector>

namespace godot {
namespace {

static int iv(const Dictionary &d, const char *key, int fallback = 0) {
    return int(int64_t(d.get(key, fallback)));
}

static String fmt_float(double v) {
    if (!std::isfinite(v))
        return "0.0";
    String s = String::num(v, 7);
    if (!s.contains(".") && !s.contains("e") && !s.contains("E"))
        s += ".0";
    return s;
}

static const char *kVMHelpersGLSL = R"GLSL(
uint nb_vm_f2u(float x) { return floatBitsToUint(x); }
float nb_vm_u2f(uint x) { return uintBitsToFloat(x); }
int nb_vm_u2i(uint x) { return int(x); }
uint nb_vm_i2u(int x) { return uint(x); }
uint nb_vm_b2u(bool b) { return b ? 0xFFFFFFFFu : 0u; }
bool nb_vm_u2b(uint x) { return x != 0u; }
float nb_vm_div(float a, float b) { return abs(b) > 1e-30 ? (a / b) : 0.0; }
float nb_vm_rcp(float a) { return abs(a) > 1e-30 ? (1.0 / a) : 0.0; }
float nb_vm_rsq(float a) { return a > 1e-30 ? inversesqrt(a) : 0.0; }
float nb_vm_sqrt(float a) { return sqrt(max(a, 0.0)); }
float nb_vm_log(float a) { return log(max(a, 1e-30)); }
float nb_vm_log2(float a) { return log2(max(a, 1e-30)); }
float nb_vm_pow(float a, float b) { return pow(max(a, 1e-30), b); }
float nb_vm_fmod(float a, float b) { return abs(b) > 1e-30 ? (a - b * trunc(a / b)) : 0.0; }
int nb_vm_divi(int a, int b) { return b != 0 ? (a / b) : 0; }
)GLSL";

struct FieldBinding {
    String expr;
    bool is_int = false;
    bool writable = true;
};

static bool map_builtin_field(const String &var_name, int comp, FieldBinding &out) {
    static const char *xyzw[4] = {".x", ".y", ".z", ".w"};
    static const char *rgba[4] = {".r", ".g", ".b", ".a"};
    if (var_name == "Position" && comp >= 0 && comp < 3) {
        out = {String("p.position") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "Velocity" && comp >= 0 && comp < 3) {
        out = {String("p.velocity") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "Previous.Velocity" && comp >= 0 && comp < 3) {
        out = {String("p.previous_velocity") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "Color" && comp >= 0 && comp < 4) {
        out = {String("p.color") + rgba[comp], false, true};
        return true;
    }
    if (var_name == "Initial.Color" && comp >= 0 && comp < 4) {
        out = {String("p.initial_color") + rgba[comp], false, true};
        return true;
    }
    if (var_name == "SpriteSize" && comp >= 0 && comp < 2) {
        out = {String("p.size") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "Initial.SpriteSize" && comp >= 0 && comp < 2) {
        out = {String("p.initial_size") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "SpriteRotation" && comp == 0) {
        out = {"p.rotation", false, true};
        return true;
    }
    if (var_name == "SpriteAlignment" && comp >= 0 && comp < 3) {
        out = {String("p.alignment") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "Age" && comp == 0) {
        out = {"p.age", false, true};
        return true;
    }
    if (var_name == "Lifetime" && comp == 0) {
        out = {"p.lifetime", false, true};
        return true;
    }
    if (var_name == "NormalizedAge" && comp == 0) {
        out = {"p.normalized_age", false, true};
        return true;
    }
    if (var_name == "Mass" && comp == 0) {
        out = {"p.mass", false, true};
        return true;
    }
    if (var_name == "Scale" && comp >= 0 && comp < 3) {
        out = {String("p.mesh_scale") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "Initial.Scale" && comp >= 0 && comp < 3) {
        out = {String("p.initial_mesh_scale") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "MeshOrientation" && comp >= 0 && comp < 4) {
        out = {String("p.mesh_orientation") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "Initial.MeshOrientation" && comp >= 0 && comp < 4) {
        out = {String("p.initial_mesh_orientation") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "Initial.Position" && comp >= 0 && comp < 3) {
        out = {String("p.initial_position") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "SubImageIndex" && comp == 0) {
        out = {"p.subimage", false, true};
        return true;
    }
    if (var_name == "MaterialRandom" && comp == 0) {
        out = {"p.material_random", false, true};
        return true;
    }
    if (var_name == "CameraOffset" && comp == 0) {
        out = {"p.camera_offset", false, true};
        return true;
    }
    if (var_name == "MeshIndex" && comp == 0) {
        out = {"p.mesh_index", false, true};
        return true;
    }
    if (var_name == "UniqueID" && comp == 0) {
        out = {"p.id", false, true};
        return true;
    }
    if (var_name == "DynamicMaterialParameter" && comp >= 0 && comp < 4) {
        out = {String("p.dynamic_value") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "DynamicMaterialParameter1" && comp >= 0 && comp < 4) {
        out = {String("p.dynamic_value1") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "DynamicMaterialParameter2" && comp >= 0 && comp < 4) {
        out = {String("p.dynamic_value2") + xyzw[comp], false, true};
        return true;
    }
    if (var_name == "DynamicMaterialParameter3" && comp >= 0 && comp < 4) {
        out = {String("p.dynamic_value3") + xyzw[comp], false, true};
        return true;
    }
    return false;
}

struct DatasetMapper {
    struct VarInfo {
        String name;
        String type;
        int float_start = 0, float_count = 0;
        int int_start = 0, int_count = 0;
        int extra_slot = -1;
    };
    std::vector<VarInfo> vars;
    std::unordered_map<int, std::pair<int, int>> float_col; // col -> (var_idx, comp)
    std::unordered_map<int, std::pair<int, int>> int_col;   // col -> (var_idx, comp)
    Array extra_attribute_rows;
    int next_extra_slot = 0;

    bool init(const Dictionary &layout, Array &errors) {
        if (layout.get("variables", Variant()).get_type() != Variant::ARRAY) {
            errors.append("VM-to-GPU: missing particle_dataset variables.");
            return false;
        }
        Array rows = layout["variables"];
        for (int i = 0; i < rows.size(); ++i) {
            if (rows[i].get_type() != Variant::DICTIONARY)
                continue;
            Dictionary r = rows[i];
            if (iv(r, "float16_components", 0) != 0) {
                errors.append("VM-to-GPU: float16 particle columns are not supported.");
                return false;
            }
            VarInfo vi;
            vi.name = String(r.get("name", ""));
            vi.type = String(r.get("type", ""));
            vi.float_start = iv(r, "float32_start", 0);
            vi.float_count = iv(r, "float32_components", 0);
            vi.int_start = iv(r, "int32_start", 0);
            vi.int_count = iv(r, "int32_components", 0);
            FieldBinding test_b;
            const bool is_builtin =
                (vi.float_count > 0 && map_builtin_field(vi.name, 0, test_b)) ||
                (vi.int_count > 0 && map_builtin_field(vi.name, 0, test_b));
            if (!is_builtin && (vi.float_count > 0 || vi.int_count > 0)) {
                if (vi.float_count > 4 || vi.int_count > 4) {
                    errors.append("VM-to-GPU: custom attribute exceeds 4 components: " + vi.name);
                    return false;
                }
                vi.extra_slot = next_extra_slot++;
                Dictionary arow;
                arow["name"] = "Particles." + vi.name;
                arow["type"] = vi.int_count > 0 ? "int" : (vi.float_count == 1 ? "float" : (vi.float_count == 2 ? "vec2" : (vi.float_count == 3 ? "vec3" : "vec4")));
                arow["slot"] = vi.extra_slot;
                extra_attribute_rows.append(arow);
            }
            const int idx = int(vars.size());
            vars.push_back(vi);
            for (int c = 0; c < vi.float_count; ++c)
                float_col[vi.float_start + c] = {idx, c};
            for (int c = 0; c < vi.int_count; ++c)
                int_col[vi.int_start + c] = {idx, c};
        }
        return true;
    }

    bool resolve(bool is_int, int col, FieldBinding &out) const {
        const auto &tbl = is_int ? int_col : float_col;
        auto it = tbl.find(col);
        if (it == tbl.end())
            return false;
        const VarInfo &vi = vars[static_cast<size_t>(it->second.first)];
        const int comp = it->second.second;
        if (map_builtin_field(vi.name, comp, out)) {
            out.is_int = is_int;
            return true;
        }
        if (vi.extra_slot >= 0 && comp >= 0 && comp < 4) {
            static const char *xyzw[4] = {".x", ".y", ".z", ".w"};
            out.expr = "p.attributes[" + String::num_int64(vi.extra_slot) + "]" + xyzw[comp];
            out.is_int = is_int;
            out.writable = true;
            return true;
        }
        return false;
    }
};

static bool resolve_constant_expr(const Dictionary &row, const Dictionary &parameters, String &expr_uint) {
    const String type = row.get("type", "");
    const bool is_int = (type == "int32");
    const String buffer = row.get("buffer", "");
    if (buffer == "literals") {
        Variant v = row.get("value", 0);
        if (is_int) {
            expr_uint = "nb_vm_i2u(" + String::num_int64(int64_t(v)) + ")";
            return true;
        }
        double fv = 0.0;
        if (v.get_type() == Variant::STRING) {
            String s = v;
            if (s == "-0")
                fv = -0.0;
            else
                return false;
        } else {
            fv = double(v);
        }
        expr_uint = "nb_vm_f2u(" + fmt_float(fv) + ")";
        return true;
    }
    const String pname = row.get("parameter", "");
    const int comp = iv(row, "component", 0);
    if (pname == "Engine.DeltaTime") {
        expr_uint = "nb_vm_f2u(dt)";
        return true;
    }
    if (pname == "Engine.InverseDeltaTime") {
        expr_uint = "nb_vm_f2u(dt > 1e-30 ? (1.0 / dt) : 0.0)";
        return true;
    }
    if (pname == "Engine.Time" || pname == "Engine.RealTime") {
        expr_uint = "nb_vm_f2u(params.data[0].y)";
        return true;
    }
    if (pname == "Emitter.Age" || pname == "System.Age") {
        expr_uint = "nb_vm_f2u(params.data[0].z)";
        return true;
    }
    if (pname == "Engine.Owner.Position" && comp >= 0 && comp < 3) {
        static const char *xyz[3] = {".x", ".y", ".z"};
        expr_uint = String("nb_vm_f2u(nb_origin(p, spawning)") + xyz[comp] + ")";
        return true;
    }
    if (pname == "Engine.Owner.Scale" && comp >= 0 && comp < 3) {
        static const char *xyz[3] = {".x", ".y", ".z"};
        expr_uint = String("nb_vm_f2u(nb_owner_scale(p, spawning)") + xyz[comp] + ")";
        return true;
    }
    if (parameters.has(pname)) {
        Variant v = parameters[pname];
        double fv = 0.0;
        int64_t iv_val = 0;
        bool ok = false;
        switch (v.get_type()) {
        case Variant::FLOAT:
        case Variant::INT:
            fv = double(v);
            iv_val = int64_t(v);
            ok = (comp == 0);
            break;
        case Variant::BOOL:
            fv = bool(v) ? 1.0 : 0.0;
            iv_val = bool(v) ? -1 : 0;
            ok = (comp == 0);
            break;
        case Variant::VECTOR2: {
            Vector2 u = v;
            if (comp >= 0 && comp < 2) {
                fv = u[comp];
                ok = true;
            }
            break;
        }
        case Variant::VECTOR3: {
            Vector3 u = v;
            if (comp >= 0 && comp < 3) {
                fv = u[comp];
                ok = true;
            }
            break;
        }
        case Variant::VECTOR4: {
            Vector4 u = v;
            if (comp >= 0 && comp < 4) {
                fv = u[comp];
                ok = true;
            }
            break;
        }
        case Variant::COLOR: {
            Color u = v;
            if (comp >= 0 && comp < 4) {
                fv = u[comp];
                ok = true;
            }
            break;
        }
        case Variant::QUATERNION: {
            Quaternion u = v;
            if (comp >= 0 && comp < 4) {
                fv = u[comp];
                ok = true;
            }
            break;
        }
        default:
            break;
        }
        if (ok) {
            expr_uint = is_int ? ("nb_vm_i2u(" + String::num_int64(iv_val) + ")")
                               : ("nb_vm_f2u(" + fmt_float(fv) + ")");
            return true;
        }
    }
    return false;
}

static String reg_u(int r) { return "r[" + String::num_int64(r) + "]"; }
static String reg_f(int r) { return "nb_vm_u2f(r[" + String::num_int64(r) + "])"; }
static String reg_i(int r) { return "nb_vm_u2i(r[" + String::num_int64(r) + "])"; }
static String reg_b(int r) { return "nb_vm_u2b(r[" + String::num_int64(r) + "])"; }

static bool emit_primitive_op(const String &op, const Array &in, const Array &out, String &code) {
    auto I = [&](int k) -> int { return int(int64_t(in[k])); };
    auto O = [&](int k) -> int { return int(int64_t(out[k])); };
    auto set_f = [&](int dst, const String &expr) { code += "  " + reg_u(dst) + " = nb_vm_f2u(" + expr + ");\n"; };
    auto set_i = [&](int dst, const String &expr) { code += "  " + reg_u(dst) + " = nb_vm_i2u(" + expr + ");\n"; };
    auto set_u = [&](int dst, const String &expr) { code += "  " + reg_u(dst) + " = (" + expr + ");\n"; };
    auto set_b = [&](int dst, const String &expr) { code += "  " + reg_u(dst) + " = nb_vm_b2u(" + expr + ");\n"; };

    if (op == "add") { set_f(O(0), reg_f(I(0)) + " + " + reg_f(I(1))); return true; }
    if (op == "sub") { set_f(O(0), reg_f(I(0)) + " - " + reg_f(I(1))); return true; }
    if (op == "mul") { set_f(O(0), reg_f(I(0)) + " * " + reg_f(I(1))); return true; }
    if (op == "div") { set_f(O(0), "nb_vm_div(" + reg_f(I(0)) + ", " + reg_f(I(1)) + ")"); return true; }
    if (op == "mad") { set_f(O(0), reg_f(I(0)) + " * " + reg_f(I(1)) + " + " + reg_f(I(2))); return true; }
    if (op == "lerp") { set_f(O(0), "mix(" + reg_f(I(0)) + ", " + reg_f(I(1)) + ", " + reg_f(I(2)) + ")"); return true; }
    if (op == "rcp") { set_f(O(0), "nb_vm_rcp(" + reg_f(I(0)) + ")"); return true; }
    if (op == "rsq") { set_f(O(0), "nb_vm_rsq(" + reg_f(I(0)) + ")"); return true; }
    if (op == "sqrt") { set_f(O(0), "nb_vm_sqrt(" + reg_f(I(0)) + ")"); return true; }
    if (op == "neg") { set_f(O(0), "-" + reg_f(I(0))); return true; }
    if (op == "abs") { set_f(O(0), "abs(" + reg_f(I(0)) + ")"); return true; }
    if (op == "exp") { set_f(O(0), "exp(" + reg_f(I(0)) + ")"); return true; }
    if (op == "exp2") { set_f(O(0), "exp2(" + reg_f(I(0)) + ")"); return true; }
    if (op == "log") { set_f(O(0), "nb_vm_log(" + reg_f(I(0)) + ")"); return true; }
    if (op == "log2") { set_f(O(0), "nb_vm_log2(" + reg_f(I(0)) + ")"); return true; }
    if (op == "sin") { set_f(O(0), "sin(" + reg_f(I(0)) + ")"); return true; }
    if (op == "cos") { set_f(O(0), "cos(" + reg_f(I(0)) + ")"); return true; }
    if (op == "tan") { set_f(O(0), "tan(" + reg_f(I(0)) + ")"); return true; }
    if (op == "acos") { set_f(O(0), "acos(clamp(" + reg_f(I(0)) + ", -1.0, 1.0))"); return true; }
    if (op == "asin") { set_f(O(0), "asin(clamp(" + reg_f(I(0)) + ", -1.0, 1.0))"); return true; }
    if (op == "atan") { set_f(O(0), "atan(" + reg_f(I(0)) + ")"); return true; }
    if (op == "atan2") { set_f(O(0), "atan(" + reg_f(I(0)) + ", " + reg_f(I(1)) + ")"); return true; }
    if (op == "ceil") { set_f(O(0), "ceil(" + reg_f(I(0)) + ")"); return true; }
    if (op == "floor") { set_f(O(0), "floor(" + reg_f(I(0)) + ")"); return true; }
    if (op == "fmod") { set_f(O(0), "nb_vm_fmod(" + reg_f(I(0)) + ", " + reg_f(I(1)) + ")"); return true; }
    if (op == "frac") { set_f(O(0), "fract(" + reg_f(I(0)) + ")"); return true; }
    if (op == "trunc") { set_f(O(0), "trunc(" + reg_f(I(0)) + ")"); return true; }
    if (op == "clamp") { set_f(O(0), "clamp(" + reg_f(I(0)) + ", " + reg_f(I(1)) + ", " + reg_f(I(2)) + ")"); return true; }
    if (op == "min") { set_f(O(0), "min(" + reg_f(I(0)) + ", " + reg_f(I(1)) + ")"); return true; }
    if (op == "max") { set_f(O(0), "max(" + reg_f(I(0)) + ", " + reg_f(I(1)) + ")"); return true; }
    if (op == "pow") { set_f(O(0), "nb_vm_pow(" + reg_f(I(0)) + ", " + reg_f(I(1)) + ")"); return true; }
    if (op == "round") { set_f(O(0), "round(" + reg_f(I(0)) + ")"); return true; }
    if (op == "sign") { set_f(O(0), "sign(" + reg_f(I(0)) + ")"); return true; }
    if (op == "step") { set_f(O(0), "step(" + reg_f(I(0)) + ", " + reg_f(I(1)) + ")"); return true; }

    // Float comparisons & select
    if (op == "cmplt") { set_b(O(0), reg_f(I(0)) + " < " + reg_f(I(1))); return true; }
    if (op == "cmple") { set_b(O(0), reg_f(I(0)) + " <= " + reg_f(I(1))); return true; }
    if (op == "cmpgt") { set_b(O(0), reg_f(I(0)) + " > " + reg_f(I(1))); return true; }
    if (op == "cmpge") { set_b(O(0), reg_f(I(0)) + " >= " + reg_f(I(1))); return true; }
    if (op == "cmpeq") { set_b(O(0), reg_f(I(0)) + " == " + reg_f(I(1))); return true; }
    if (op == "cmpneq") { set_b(O(0), reg_f(I(0)) + " != " + reg_f(I(1))); return true; }
    if (op == "select") { set_u(O(0), reg_b(I(0)) + " ? " + reg_u(I(1)) + " : " + reg_u(I(2))); return true; }

    // Integer arithmetic & comparisons
    if (op == "addi") { set_i(O(0), reg_i(I(0)) + " + " + reg_i(I(1))); return true; }
    if (op == "subi") { set_i(O(0), reg_i(I(0)) + " - " + reg_i(I(1))); return true; }
    if (op == "muli") { set_i(O(0), reg_i(I(0)) + " * " + reg_i(I(1))); return true; }
    if (op == "divi") { set_i(O(0), "nb_vm_divi(" + reg_i(I(0)) + ", " + reg_i(I(1)) + ")"); return true; }
    if (op == "clampi") { set_i(O(0), "clamp(" + reg_i(I(0)) + ", " + reg_i(I(1)) + ", " + reg_i(I(2)) + ")"); return true; }
    if (op == "mini") { set_i(O(0), "min(" + reg_i(I(0)) + ", " + reg_i(I(1)) + ")"); return true; }
    if (op == "maxi") { set_i(O(0), "max(" + reg_i(I(0)) + ", " + reg_i(I(1)) + ")"); return true; }
    if (op == "absi") { set_i(O(0), "abs(" + reg_i(I(0)) + ")"); return true; }
    if (op == "negi") { set_i(O(0), "-" + reg_i(I(0))); return true; }
    if (op == "signi") { set_i(O(0), "sign(" + reg_i(I(0)) + ")"); return true; }
    if (op == "cmplti") { set_b(O(0), reg_i(I(0)) + " < " + reg_i(I(1))); return true; }
    if (op == "cmplei") { set_b(O(0), reg_i(I(0)) + " <= " + reg_i(I(1))); return true; }
    if (op == "cmpgti") { set_b(O(0), reg_i(I(0)) + " > " + reg_i(I(1))); return true; }
    if (op == "cmpgei") { set_b(O(0), reg_i(I(0)) + " >= " + reg_i(I(1))); return true; }
    if (op == "cmpeqi") { set_b(O(0), reg_i(I(0)) + " == " + reg_i(I(1))); return true; }
    if (op == "cmpneqi") { set_b(O(0), reg_i(I(0)) + " != " + reg_i(I(1))); return true; }

    // Bitwise & logical
    if (op == "bit_and") { set_u(O(0), reg_u(I(0)) + " & " + reg_u(I(1))); return true; }
    if (op == "bit_or") { set_u(O(0), reg_u(I(0)) + " | " + reg_u(I(1))); return true; }
    if (op == "bit_xor") { set_u(O(0), reg_u(I(0)) + " ^ " + reg_u(I(1))); return true; }
    if (op == "bit_not") { set_u(O(0), "~" + reg_u(I(0))); return true; }
    if (op == "bit_lshift") { set_u(O(0), reg_u(I(0)) + " << (" + reg_u(I(1)) + " & 31u)"); return true; }
    if (op == "bit_rshift") { set_u(O(0), reg_u(I(0)) + " >> (" + reg_u(I(1)) + " & 31u)"); return true; }
    if (op == "logic_and") { set_b(O(0), reg_b(I(0)) + " && " + reg_b(I(1))); return true; }
    if (op == "logic_or") { set_b(O(0), reg_b(I(0)) + " || " + reg_b(I(1))); return true; }
    if (op == "logic_xor") { set_b(O(0), reg_b(I(0)) + " ^^ " + reg_b(I(1))); return true; }
    if (op == "logic_not") { set_b(O(0), "!" + reg_b(I(0))); return true; }

    // Conversions
    if (op == "f2i") { set_i(O(0), "int(" + reg_f(I(0)) + ")"); return true; }
    if (op == "i2f") { set_f(O(0), "float(" + reg_i(I(0)) + ")"); return true; }
    if (op == "f2b") { set_b(O(0), reg_f(I(0)) + " > 0.0"); return true; }
    if (op == "b2f") { set_f(O(0), reg_b(I(0)) + " ? 1.0 : 0.0"); return true; }
    if (op == "i2b") { set_b(O(0), reg_i(I(0)) + " > 0"); return true; }
    if (op == "b2i") { set_i(O(0), reg_b(I(0)) + " ? 1 : 0"); return true; }

    // Common fused opcodes generated by Unreal's VectorVM optimizer
    if (op == "cmplt_select") { set_u(O(0), "(" + reg_f(I(0)) + " < " + reg_f(I(1)) + ") ? " + reg_u(I(2)) + " : " + reg_u(I(3))); return true; }
    if (op == "cmple_select") { set_u(O(0), "(" + reg_f(I(0)) + " <= " + reg_f(I(1)) + ") ? " + reg_u(I(2)) + " : " + reg_u(I(3))); return true; }
    if (op == "cmpeq_select") { set_u(O(0), "(" + reg_f(I(0)) + " == " + reg_f(I(1)) + ") ? " + reg_u(I(2)) + " : " + reg_u(I(3))); return true; }
    if (op == "cmplti_select") { set_u(O(0), "(" + reg_i(I(0)) + " < " + reg_i(I(1)) + ") ? " + reg_u(I(2)) + " : " + reg_u(I(3))); return true; }
    if (op == "cmplei_select") { set_u(O(0), "(" + reg_i(I(0)) + " <= " + reg_i(I(1)) + ") ? " + reg_u(I(2)) + " : " + reg_u(I(3))); return true; }
    if (op == "cmpeqi_select") { set_u(O(0), "(" + reg_i(I(0)) + " == " + reg_i(I(1)) + ") ? " + reg_u(I(2)) + " : " + reg_u(I(3))); return true; }
    if (op == "mad_add") { set_f(O(0), "(" + reg_f(I(0)) + " * " + reg_f(I(1)) + " + " + reg_f(I(2)) + ") + " + reg_f(I(3))); return true; }
    if (op == "mad_sub0") { set_f(O(0), "(" + reg_f(I(0)) + " * " + reg_f(I(1)) + " + " + reg_f(I(2)) + ") - " + reg_f(I(3))); return true; }
    if (op == "mad_sub1") { set_f(O(0), reg_f(I(3)) + " - (" + reg_f(I(0)) + " * " + reg_f(I(1)) + " + " + reg_f(I(2)) + ")"); return true; }
    if (op == "mad_mul") { set_f(O(0), "(" + reg_f(I(0)) + " * " + reg_f(I(1)) + " + " + reg_f(I(2)) + ") * " + reg_f(I(3))); return true; }
    if (op == "mad_sqrt") { set_f(O(0), "nb_vm_sqrt(" + reg_f(I(0)) + " * " + reg_f(I(1)) + " + " + reg_f(I(2)) + ")"); return true; }
    if (op == "mul_add") { set_f(O(0), reg_f(I(0)) + " * " + reg_f(I(1)) + " + " + reg_f(I(2))); return true; }
    if (op == "mul_sub0") { set_f(O(0), reg_f(I(0)) + " * " + reg_f(I(1)) + " - " + reg_f(I(2))); return true; }
    if (op == "mul_sub1") { set_f(O(0), reg_f(I(2)) + " - " + reg_f(I(0)) + " * " + reg_f(I(1))); return true; }
    if (op == "mul_mul") { set_f(O(0), reg_f(I(0)) + " * " + reg_f(I(1)) + " * " + reg_f(I(2))); return true; }
    if (op == "mul_max") { set_f(O(0), "max(" + reg_f(I(0)) + " * " + reg_f(I(1)) + ", " + reg_f(I(2)) + ")"); return true; }
    if (op == "add_add") { set_f(O(0), reg_f(I(0)) + " + " + reg_f(I(1)) + " + " + reg_f(I(2))); return true; }
    if (op == "sub_neg") { set_f(O(0), "-(" + reg_f(I(0)) + " - " + reg_f(I(1)) + ")"); return true; }
    if (op == "sub_mul") { set_f(O(0), "(" + reg_f(I(0)) + " - " + reg_f(I(1)) + ") * " + reg_f(I(2))); return true; }
    if (op == "sub_cmplt1") { set_b(O(0), reg_f(I(2)) + " < (" + reg_f(I(0)) + " - " + reg_f(I(1)) + ")"); return true; }
    if (op == "div_mul") { set_f(O(0), "nb_vm_div(" + reg_f(I(0)) + ", " + reg_f(I(1)) + ") * " + reg_f(I(2))); return true; }
    if (op == "div_f2i") { set_i(O(0), "int(nb_vm_div(" + reg_f(I(0)) + ", " + reg_f(I(1)) + "))"); return true; }
    if (op == "muli_addi") { set_i(O(0), reg_i(I(0)) + " * " + reg_i(I(1)) + " + " + reg_i(I(2))); return true; }
    if (op == "addi_muli") { set_i(O(0), "(" + reg_i(I(0)) + " + " + reg_i(I(1)) + ") * " + reg_i(I(2))); return true; }
    if (op == "i2f_mul") { set_f(O(0), "float(" + reg_i(I(0)) + ") * " + reg_f(I(1))); return true; }
    if (op == "i2f_div0") { set_f(O(0), "nb_vm_div(float(" + reg_i(I(0)) + "), " + reg_f(I(1)) + ")"); return true; }
    if (op == "i2f_div1") { set_f(O(0), "nb_vm_div(" + reg_f(I(1)) + ", float(" + reg_i(I(0)) + "))"); return true; }
    if (op == "select_mul") { set_f(O(0), "(" + reg_b(I(0)) + " ? " + reg_f(I(1)) + " : " + reg_f(I(2)) + ") * " + reg_f(I(3))); return true; }
    if (op == "select_add") { set_f(O(0), "(" + reg_b(I(0)) + " ? " + reg_f(I(1)) + " : " + reg_f(I(2)) + ") + " + reg_f(I(3))); return true; }
    if (op == "neg_cmplt") { set_b(O(0), "(-" + reg_f(I(0)) + ") < " + reg_f(I(1))); return true; }
    if (op == "fmod_add") { set_f(O(0), "nb_vm_fmod(" + reg_f(I(0)) + ", " + reg_f(I(1)) + ") + " + reg_f(I(2))); return true; }
    if (op == "max_f2i") { set_i(O(0), "int(max(" + reg_f(I(0)) + ", " + reg_f(I(1)) + "))"); return true; }

    return false;
}

static bool translate_stage(const Dictionary &prog, const DatasetMapper &mapper, const Dictionary &parameters,
                            bool is_spawn, String &glsl_body, int &translated_ops, Array &errors) {
    TypedArray<String> val_errs = NBNativeVMExecutor::validate_program(prog);
    if (!val_errs.is_empty()) {
        for (int i = 0; i < val_errs.size(); ++i)
            errors.append(val_errs[i]);
        return false;
    }
    if (iv(prog, "input_dataset_count") > 1 || iv(prog, "output_dataset_count") > 1) {
        errors.append("VM-to-GPU: multi-dataset event programs require CPU VM.");
        return false;
    }
    Array ext = prog["external_functions"];
    if (!ext.is_empty()) {
        errors.append("VM-to-GPU: external data interface functions require CPU VM.");
        return false;
    }
    const int reg_count = iv(prog, "register_count");
    if (reg_count <= 0 || reg_count > 512) {
        errors.append("VM-to-GPU: register count out of GPU range (" + String::num_int64(reg_count) + ").");
        return false;
    }
    String code = "{\n  uint r[" + String::num_int64(reg_count) + "];\n";

    // 1. Load constants
    Array cs = prog["constants"];
    for (int i = 0; i < cs.size(); ++i) {
        Dictionary row = cs[i];
        String expr;
        if (!resolve_constant_expr(row, parameters, expr)) {
            errors.append("VM-to-GPU: unsupported constant parameter '" + String(row.get("parameter", "")) + "'.");
            return false;
        }
        code += "  " + reg_u(iv(row, "register")) + " = " + expr + ";\n";
    }

    // 2. Load dataset 0 inputs
    Array ins = prog["inputs"];
    for (int i = 0; i < ins.size(); ++i) {
        Dictionary row = ins[i];
        const bool is_int = (String(row.get("type", "")) == "int32");
        const int col = iv(row, "component");
        FieldBinding fb;
        if (!mapper.resolve(is_int, col, fb)) {
            errors.append("VM-to-GPU: unmapped input column " + String::num_int64(col) + ".");
            return false;
        }
        const int r = iv(row, "register");
        const int br = iv(row, "base_register");
        const String load_expr = is_int ? ("nb_vm_i2u(int(" + fb.expr + "))") : ("nb_vm_f2u(" + fb.expr + ")");
        code += "  " + reg_u(r) + " = " + load_expr + ";\n";
        code += "  " + reg_u(br) + " = " + reg_u(r) + ";\n";
    }

    // Build output register map for outputdata_float / outputdata_int32
    Array outs = prog["outputs"];
    std::unordered_map<int, FieldBinding> out_reg_map;
    for (int i = 0; i < outs.size(); ++i) {
        Dictionary row = outs[i];
        const bool is_int = (String(row.get("type", "")) == "int32");
        const int col = iv(row, "component");
        FieldBinding fb;
        if (!mapper.resolve(is_int, col, fb)) {
            errors.append("VM-to-GPU: unmapped output column " + String::num_int64(col) + ".");
            return false;
        }
        out_reg_map[iv(row, "register")] = fb;
    }

    // 3. Emit instructions
    Array instrs = prog["instructions"];
    for (int i = 0; i < instrs.size(); ++i) {
        Dictionary row = instrs[i];
        const String op = row.get("op", "");
        const Array a = row.get("inputs", Array());
        const Array b = row.get("outputs", Array());
        ++translated_ops;

        if (op == "done")
            break;
        if (op == "acquireindex") {
            if (a.size() >= 1) {
                code += "  if (!nb_vm_u2b(" + reg_u(int(int64_t(a[0]))) + ")) { p.alive = 0.0; }\n";
            }
            continue;
        }
        if (op == "outputdata_float" || op == "outputdata_int32") {
            const bool is_int = (op == "outputdata_int32");
            for (int k = 0; k < b.size() && k < a.size(); ++k) {
                const int dst_r = int(int64_t(b[k]));
                const int src_r = int(int64_t(a[k]));
                auto it = out_reg_map.find(dst_r);
                if (it != out_reg_map.end()) {
                    const FieldBinding &fb = it->second;
                    if (is_int)
                        code += "  " + fb.expr + " = float(nb_vm_u2i(" + reg_u(src_r) + "));\n";
                    else
                        code += "  " + fb.expr + " = nb_vm_u2f(" + reg_u(src_r) + ");\n";
                }
            }
            continue;
        }
        if (op == "exec_index") {
            code += "  " + reg_u(int(int64_t(b[0]))) + " = nb_vm_i2u(int(gl_GlobalInvocationID.x));\n";
            continue;
        }
        if (op == "exec_indexf") {
            code += "  " + reg_u(int(int64_t(b[0]))) + " = nb_vm_f2u(float(gl_GlobalInvocationID.x));\n";
            continue;
        }
        if (op == "exec_index_addi") {
            code += "  " + reg_u(int(int64_t(b[0]))) + " = nb_vm_i2u(int(gl_GlobalInvocationID.x) + " +
                    reg_i(int(int64_t(a[0]))) + ");\n";
            continue;
        }
        if (op == "random") {
            code += "  " + reg_u(int(int64_t(b[0]))) + " = nb_vm_f2u(nb_random(p) * " +
                    reg_f(int(int64_t(a[0]))) + ");\n";
            continue;
        }
        if (op == "random_add") {
            code += "  " + reg_u(int(int64_t(b[0]))) + " = nb_vm_f2u(nb_random(p) * " +
                    reg_f(int(int64_t(a[0]))) + " + " + reg_f(int(int64_t(a[1]))) + ");\n";
            continue;
        }
        if (op == "random_2x") {
            code += "  " + reg_u(int(int64_t(b[0]))) + " = nb_vm_f2u(nb_random(p) * " + reg_f(int(int64_t(a[0]))) + ");\n";
            code += "  " + reg_u(int(int64_t(b[1]))) + " = nb_vm_f2u(nb_random(p) * " + reg_f(int(int64_t(a[1]))) + ");\n";
            continue;
        }
        if (op == "sin_cos") {
            code += "  " + reg_u(int(int64_t(b[0]))) + " = nb_vm_f2u(sin(" + reg_f(int(int64_t(a[0]))) + "));\n";
            code += "  " + reg_u(int(int64_t(b[1]))) + " = nb_vm_f2u(cos(" + reg_f(int(int64_t(a[0]))) + "));\n";
            continue;
        }
        if (op == "acquire_id") {
            code += "  " + reg_u(int(int64_t(b[0]))) + " = nb_vm_i2u(int(p.id));\n";
            if (b.size() > 1)
                code += "  " + reg_u(int(int64_t(b[1]))) + " = 0u;\n";
            continue;
        }
        if (op == "update_id") {
            continue;
        }
        if (!emit_primitive_op(op, a, b, code)) {
            errors.append("VM-to-GPU: unsupported VM opcode '" + op + "'.");
            return false;
        }
    }

    if (is_spawn)
        code += "  p.alive = 1.0;\n";
    code += "}\n";
    glsl_body = code;
    return true;
}

} // namespace

void NBNativeVMToGPU::_bind_methods() {
    ClassDB::bind_static_method(
        "NBNativeVMToGPU",
        D_METHOD("translate_programs", "spawn_program", "update_program", "dataset_layout", "parameters", "contracts"),
        &NBNativeVMToGPU::translate_programs);
    ClassDB::bind_static_method("NBNativeVMToGPU", D_METHOD("is_opcode_supported", "opcode"),
                                &NBNativeVMToGPU::is_opcode_supported);
}

bool NBNativeVMToGPU::is_opcode_supported(const String &opcode) {
    if (opcode == "done" || opcode == "acquireindex" || opcode == "outputdata_float" ||
        opcode == "outputdata_int32" || opcode == "exec_index" || opcode == "exec_indexf" ||
        opcode == "exec_index_addi" || opcode == "random" || opcode == "random_add" ||
        opcode == "random_2x" || opcode == "sin_cos" || opcode == "acquire_id" || opcode == "update_id")
        return true;
    Array dummy_in = Array::make(0, 1, 2, 3);
    Array dummy_out = Array::make(0, 1);
    String scratch;
    return emit_primitive_op(opcode, dummy_in, dummy_out, scratch);
}

Dictionary NBNativeVMToGPU::translate_programs(const Dictionary &spawn_program, const Dictionary &update_program,
                                               const Dictionary &dataset_layout, const Dictionary &parameters,
                                               const Dictionary &contracts) {
    Dictionary result;
    Array errors;
    result["supported"] = false;
    result["errors"] = errors;
    if (!contracts.has("kernel") || !contracts.has("stride")) {
        errors.append("VM-to-GPU: missing GPU kernel contracts.");
        return result;
    }
    DatasetMapper mapper;
    if (!mapper.init(dataset_layout, errors))
        return result;

    String spawn_glsl, update_glsl;
    int ops_spawn = 0, ops_update = 0;
    if (!translate_stage(spawn_program, mapper, parameters, true, spawn_glsl, ops_spawn, errors))
        return result;
    if (!translate_stage(update_program, mapper, parameters, false, update_glsl, ops_update, errors))
        return result;

    const int64_t base_stride = int64_t(contracts["stride"]);
    const int extra_count = mapper.next_extra_slot;
    String loads, stores;
    for (int i = 0; i < extra_count; ++i) {
        String s = String::num_int64(i);
        String off = String::num_int64(base_stride + i);
        loads += "p.attributes[" + s + "] = particles.data[base + " + off + "u];\n";
        stores += "particles.data[base + " + off + "u] = p.attributes[" + s + "];\n";
    }

    String source = String(contracts["kernel"])
                        .replace("/*NB_HELPERS*/", String(kVMHelpersGLSL))
                        .replace("/*NB_SPAWN*/", spawn_glsl)
                        .replace("/*NB_UPDATE*/", update_glsl)
                        .replace("/*NB_BIRTH_UPDATE*/", String())
                        .replace("/*NB_STRIDE*/", String::num_int64(base_stride + extra_count) + "u")
                        .replace("/*NB_ATTRIBUTE_FIELDS*/",
                                 extra_count > 0 ? ("vec4 attributes[" + String::num_int64(extra_count) + "];") : String())
                        .replace("/*NB_ATTRIBUTE_LOAD*/", loads)
                        .replace("/*NB_ATTRIBUTE_STORE*/", stores)
                        .replace("/*NB_ATTRIBUTE_INITIAL*/", String());

    Dictionary stats;
    stats["spawn_ops"] = ops_spawn;
    stats["update_ops"] = ops_update;
    stats["extra_attributes"] = extra_count;

    result["supported"] = true;
    result["errors"] = errors;
    result["cache_slots"] = Dictionary();
    result["parameters"] = Array();
    result["static_parameters"] = Dictionary();
    result["source"] = source;
    result["attribute_layout"] = mapper.extra_attribute_rows;
    result["stride_vec4"] = base_stride + extra_count;
    result["vector_fields"] = Array();
    result["translated_from_vm"] = true;
    result["stats"] = stats;
    return result;
}
} // namespace godot
