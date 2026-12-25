#include "particle_buffer.h"
#include "user_parameters.h"
#include "vm_datasets.h"
#include "vm_scalar.h"
#include "vm_columns.h"
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/quaternion.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
using namespace godot;
namespace {
int iv(const Dictionary &d, const String &key, int fallback = 0) {
    return int(int64_t(d.get(key, fallback)));
}
bool uint_value(const Variant &v) {
    if (v.get_type() != Variant::INT && v.get_type() != Variant::FLOAT)
        return false;
    double n = v;
    return std::isfinite(n) && n >= 0 && n <= 4294967295. && n == std::floor(n);
}
Dictionary column_map() {
    Dictionary d;
    d["float32"] = Dictionary();
    d["int32"] = Dictionary();
    return d;
}
Dictionary raw_components() {
    Dictionary d;
    d["float32"] = Array();
    d["int32"] = Array();
    return d;
}
Dictionary failure(const String &message, const char *field) {
    Dictionary d;
    TypedArray<String> e;
    e.append(message);
    d["errors"] = e;
    d[field] = Array();
    return d;
}
void append_errors(TypedArray<String> &target, const Variant &values) {
    Array a = values;
    for (int i = 0; i < a.size(); i++)
        target.append(a[i]);
}
struct Type {
    const char *source;
    const char *type;
    int width;
    bool integer;
};
constexpr Type TYPES[] = {{"NiagaraFloat", "float", 1, false}, {"NiagaraInt32", "int", 1, true},
                          {"NiagaraBool", "bool", 1, true},    {"Vector2f", "vec2", 2, false},
                          {"Vector3f", "vec3", 3, false},      {"NiagaraPosition", "position", 3, false},
                          {"Vector4f", "vec4", 4, false},      {"LinearColor", "color", 4, false},
                          {"Quat4f", "quat", 4, false}};
Type type_for(const String &source) {
    for (auto t : TYPES)
        if (source == t.source)
            return t;
    return {"", "", 0, false};
}
struct Field {
    const char *attribute, *type, *view;
};
constexpr Field FIELDS[] = {{"Position", "position", "position"},
                            {"Velocity", "vec3", "velocity"},
                            {"Age", "float", "age"},
                            {"NormalizedAge", "float", "normalized_age"},
                            {"Lifetime", "float", "lifetime"},
                            {"Alive", "bool", "alive"},
                            {"Color", "color", "color"},
                            {"Mass", "float", "mass"},
                            {"SpriteSize", "vec2", "size"},
                            {"SpriteAlignment", "vec3", "alignment"},
                            {"SpriteRotation", "float", "rotation"},
                            {"UVScale", "vec2", ""},
                            {"Scale", "vec3", "mesh_scale"},
                            {"MeshOrientation", "quat", "mesh_orientation"},
                            {"MeshIndex", "int", "mesh_index"},
                            {"SubImageIndex", "float", "subimage_index"},
                            {"MaterialRandom", "float", "material_random"},
                            {"CameraOffset", "float", "camera_offset"},
                            {"DynamicMaterialParameter", "vec4", "dynamic"},
                            {"DynamicMaterialParameter1", "vec4", "dynamic1"},
                            {"DynamicMaterialParameter2", "vec4", "dynamic2"},
                            {"DynamicMaterialParameter3", "vec4", "dynamic3"},
                            {"RibbonWidth", "float", "ribbon_width"},
                            {"RibbonFacing", "vec3", "ribbon_facing"}};
constexpr Field EXTRA[] = {{"UniqueID", "", "id"},
                           {"Initial.Color", "", "initial_color"},
                           {"Initial.SpriteSize", "", "initial_size"},
                           {"Initial.Scale", "", "initial_mesh_scale"},
                           {"Initial.MeshOrientation", "", "initial_mesh_orientation"},
                           {"Initial.Position", "", "initial_position"},
                           {"InitialRotation", "", "initial_rotation"},
                           {"Previous.Velocity", "", "previous_velocity"},
                           {"Previous.Position", "", "previous_position"},
                           {"Previous.Scale", "", "previous_mesh_scale"},
                           {"Previous.MeshOrientation", "", "previous_mesh_orientation"}};
bool compatible(const String &a, const String &b) {
    return a == b || ((a == "position" || a == "vec3") && (b == "position" || b == "vec3")) ||
           ((a == "color" || a == "vec4") && (b == "color" || b == "vec4"));
}
Variant coerce(const Dictionary &raw, const Type &type) {
    Array values = raw.get(type.integer ? "int32" : "float32", Array());
    if (type.width == 0)
        return raw;
    if (type.width == 1) {
        if (String(type.type) == "bool")
            return bool(int64_t(values[0]) != 0);
        if (type.integer)
            return nbvm::signed_word(uint32_t(int64_t(values[0])));
        return double(float(double(values[0])));
    }
    if (type.width == 2)
        return Vector2(float(double(values[0])), float(double(values[1])));
    if (type.width == 3)
        return Vector3(float(double(values[0])), float(double(values[1])), float(double(values[2])));
    if (String(type.type) == "color")
        return Color(float(double(values[0])), float(double(values[1])), float(double(values[2])),
                     float(double(values[3])));
    if (String(type.type) == "quat")
        return Quaternion(float(double(values[0])), float(double(values[1])), float(double(values[2])),
                          float(double(values[3])));
    return Vector4(float(double(values[0])), float(double(values[1])), float(double(values[2])),
                   float(double(values[3])));
}
Variant column_value(const Type &type, int kind, const std::vector<nbvm::ColumnView> &floats,
                     const std::vector<nbvm::ColumnView> &ints, int64_t out) {
                const auto &columns = type.integer ? ints : floats;
                auto component = [&](int n) { return float(columns[n].number_at(out)); };
                switch (type.width) {
                case 1:
                    return  kind == 1      ? Variant(columns[0].number_at(out) != 0.)
                            : type.integer ? Variant(int64_t(int32_t(columns[0].number_at(out))))
                                                 : Variant(double(component(0)));

                case 2:
                    return  Vector2(component(0), component(1));

                case 3:
                    return  Vector3(component(0), component(1), component(2));

                default:
                    if (kind == 2)
                        return  Color(component(0), component(1), component(2), component(3));
                    else if (kind == 3)
                        return  Quaternion(component(0), component(1), component(2), component(3));
                    else
                        return  Vector4(component(0), component(1), component(2), component(3));
                }
    return Variant();
}
} // namespace

void NBNativeVMDataset::_bind_methods() {
    ClassDB::bind_method(D_METHOD("configure", "layout"), &NBNativeVMDataset::configure);
    ClassDB::bind_method(D_METHOD("pack", "values", "bindings", "dataset_index"), &NBNativeVMDataset::pack);
    ClassDB::bind_method(D_METHOD("unpack", "dataset", "lane"), &NBNativeVMDataset::unpack, DEFVAL(0));
    ClassDB::bind_static_method("NBNativeVMDataset", D_METHOD("components", "value", "row"),
                                &NBNativeVMDataset::components);
    ClassDB::bind_static_method("NBNativeVMDataset", D_METHOD("value", "raw"), &NBNativeVMDataset::value);
    ClassDB::bind_method(D_METHOD("get_variables"), &NBNativeVMDataset::get_variables);
    ClassDB::bind_method(D_METHOD("get_columns"), &NBNativeVMDataset::get_columns);
    ClassDB::bind_method(D_METHOD("get_errors"), &NBNativeVMDataset::get_errors);
    ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "variables", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
                 "", "get_variables");
    ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "columns", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
                 "", "get_columns");
    ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "errors", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
                 "get_errors");
}
TypedArray<String> NBNativeVMDataset::configure(const Variant &layout) {
    variables = Dictionary();
    columns = column_map();
    compiled_variables.clear();
    slot_by_name.clear();
    errors.clear();
    if (layout.get_type() != Variant::DICTIONARY ||
        Dictionary(layout).get("variables", Variant()).get_type() != Variant::ARRAY) {
        errors.append("Native dataset has no variable layout.");
        return errors;
    }
    Array rows = Dictionary(layout)["variables"];
    for (int n = 0; n < rows.size(); n++) {
        if (rows[n].get_type() != Variant::DICTIONARY) {
            errors.append("Malformed native dataset variable.");
            continue;
        }
        Dictionary row = rows[n];
        String name = row.get("name", "");
        if (row.get("name", Variant()).get_type() != Variant::STRING || name.is_empty() ||
            variables.has(name) || row.get("type", Variant()).get_type() != Variant::STRING) {
            errors.append("Invalid/duplicate native dataset variable.");
            continue;
        }
        variables[name] = row.duplicate(true);
        if (!uint_value(row.get("float16_components", Variant())) || iv(row, "float16_components") != 0)
            errors.append("Half native datasets are not integrated.");
        for (String type : {String("float32"), String("int32")}) {
            String start = type + "_start", count = type + "_components";
            if (!uint_value(row.get(start, Variant())) || !uint_value(row.get(count, Variant())) ||
                int64_t(row[start]) + int64_t(row[count]) > 65536) {
                errors.append("Invalid native dataset component range.");
                continue;
            }
            Dictionary target = columns[type];
            for (int component = 0; component < iv(row, count); component++) {
                int index = iv(row, start) + component;
                if (target.has(index))
                    errors.append("Overlapping native dataset components.");
                Dictionary binding;
                binding["name"] = name;
                binding["component"] = component;
                target[index] = binding;
            }
        }
        if (errors.is_empty()) {
            VariableSlot slot;
            slot.name = name;
            slot.type = String(row.get("type", ""));
            slot.name_key = name;
            slot.float32_start = iv(row, "float32_start");
            slot.float32_components = iv(row, "float32_components");
            slot.int32_start = iv(row, "int32_start");
            slot.int32_components = iv(row, "int32_components");
            slot_by_name[StringName(name)] = compiled_variables.size();
            compiled_variables.push_back(std::move(slot));
        }
    }
    return errors;
}
Dictionary NBNativeVMDataset::components(const Variant &input, const Dictionary &row) {
    if (input.get_type() == Variant::DICTIONARY) {
        Dictionary d = input;
        if (d.get("float32", Variant()).get_type() == Variant::ARRAY &&
            d.get("int32", Variant()).get_type() == Variant::ARRAY)
            return d;
    }
    Array floats, ints;
    if (iv(row, "int32_components") > 0 && iv(row, "float32_components") == 0) {
        if (input.get_type() == Variant::BOOL)
            ints.append(bool(input) ? -1 : 0);
        else if (input.get_type() == Variant::INT || input.get_type() == Variant::FLOAT)
            ints.append(input);
        else if (input.get_type() == Variant::ARRAY)
            ints = Array(input).duplicate();
    } else if (iv(row, "float32_components") > 0 && iv(row, "int32_components") == 0) {
        switch (input.get_type()) {
        case Variant::INT:
        case Variant::FLOAT:
            floats.append(double(input));
            break;
        case Variant::VECTOR2: {
            Vector2 v = input;
            floats = Array::make(v.x, v.y);
            break;
        }
        case Variant::VECTOR3: {
            Vector3 v = input;
            floats = Array::make(v.x, v.y, v.z);
            break;
        }
        case Variant::VECTOR4: {
            Vector4 v = input;
            floats = Array::make(v.x, v.y, v.z, v.w);
            break;
        }
        case Variant::QUATERNION: {
            Quaternion v = input;
            floats = Array::make(v.x, v.y, v.z, v.w);
            break;
        }
        case Variant::COLOR: {
            Color v = input;
            floats = Array::make(v.r, v.g, v.b, v.a);
            break;
        }
        case Variant::ARRAY:
            floats = Array(input).duplicate();
            break;
        default:
            break;
        }
    }
    Dictionary result;
    result["float32"] = floats;
    result["int32"] = ints;
    return result;
}
Dictionary NBNativeVMDataset::pack(const Dictionary &values, const Array &bindings, int dataset_index) const {
    Dictionary result, dataset = raw_components();
    TypedArray<String> problems = errors.duplicate();
    result["errors"] = problems;
    result["dataset"] = dataset;
    for (int n = 0; n < bindings.size(); n++) {
        Dictionary binding = bindings[n];
        if (iv(binding, "dataset") != dataset_index)
            continue;
        String type = binding.get("type", "");
        int index = iv(binding, "component");
        Dictionary available = columns.get(type, Dictionary());
        if (!available.has(index)) {
            problems.append("VM input has no native dataset component.");
            continue;
        }
        Dictionary column = available[index];
        String name = column["name"];
        if (!values.has(name)) {
            problems.append("Missing native dataset input: " + name);
            continue;
        }
        Dictionary row = variables[name], raw = components(values[name], row);
        Array v = raw[type];
        int component = iv(column, "component");
        if (v.size() != iv(row, type + "_components") || component >= v.size()) {
            problems.append("Invalid native dataset input components: " + name);
            continue;
        }
        Array output = dataset[type];
        while (output.size() <= index)
            output.append(Array());
        output[index] = Array::make(v[component]);
    }
    return result;
}
Dictionary NBNativeVMDataset::unpack(const Dictionary &dataset, int lane) const {
    Dictionary result, values;
    TypedArray<String> problems = errors.duplicate();
    result["errors"] = problems;
    result["values"] = values;
    if (lane < 0) {
        problems.append("Negative native dataset lane.");
        return result;
    }
    const Array floats = dataset.get("float32", Array()), ints = dataset.get("int32", Array());
    const Variant f32_key = String("float32"), i32_key = String("int32");
    for (const auto &slot : compiled_variables) {
        Dictionary raw;
        Array f_arr, i_arr;
        auto read_columns = [&](const Array &input, Array &target, int first, int count) {
            for (int c = 0; c < count; c++) {
                int index = first + c;
                nbvm::ColumnView column(index >= 0 && index < input.size() ? input[index] : Variant());
                if (lane >= column.size) {
                    problems.append("Missing native dataset output: " + slot.name);
                    continue;
                }
                target.append(column.at(lane));
            }
        };
        read_columns(floats, f_arr, slot.float32_start, slot.float32_components);
        read_columns(ints, i_arr, slot.int32_start, slot.int32_components);
        raw[f32_key] = f_arr;
        raw[i32_key] = i_arr;
        values[slot.name_key] = raw;
    }
    if (!problems.is_empty())
        values.clear();
    return result;
}
Dictionary NBNativeVMDataset::unpack_flat(const Dictionary &dataset, int lane) const {
    Dictionary result;
    if (lane < 0 || !errors.is_empty())
        return result;
    const Array floats = dataset.get("float32", Array()), ints = dataset.get("int32", Array());
    const Variant f32_key = String("float32"), i32_key = String("int32");
    for (const auto &slot : compiled_variables) {
        if (slot.int32_components == 0 && slot.float32_components == 1) {
            int index = slot.float32_start;
            nbvm::ColumnView column(index >= 0 && index < floats.size() ? floats[index] : Variant());
            if (lane < column.size)
                result[slot.name_key] = column.at(lane);
            continue;
        }
        if (slot.float32_components == 0 && slot.int32_components == 1) {
            int index = slot.int32_start;
            nbvm::ColumnView column(index >= 0 && index < ints.size() ? ints[index] : Variant());
            if (lane < column.size)
                result[slot.name_key] = column.at(lane);
            continue;
        }
        Array f_arr, i_arr;
        for (int c = 0; c < slot.float32_components; ++c) {
            int index = slot.float32_start + c;
            nbvm::ColumnView column(index >= 0 && index < floats.size() ? floats[index] : Variant());
            if (lane < column.size)
                f_arr.append(column.at(lane));
        }
        for (int c = 0; c < slot.int32_components; ++c) {
            int index = slot.int32_start + c;
            nbvm::ColumnView column(index >= 0 && index < ints.size() ? ints[index] : Variant());
            if (lane < column.size)
                i_arr.append(column.at(lane));
        }
        if (slot.int32_components == 0)
            result[slot.name_key] = f_arr;
        else if (slot.float32_components == 0)
            result[slot.name_key] = i_arr;
        else {
            Dictionary raw;
            raw[f32_key] = f_arr;
            raw[i32_key] = i_arr;
            result[slot.name_key] = raw;
        }
    }
    return result;
}
bool NBNativeVMDataset::read_flat_value(const Dictionary &dataset, const String &name, Variant &out, int lane) const {
    if (lane < 0 || !errors.is_empty())
        return false;
    const size_t *found = slot_by_name.getptr(StringName(name));
    if (!found)
        return false;
    static const String k_f32("float32"), k_i32("int32");
    const Array floats = dataset.get(k_f32, Array());
    const Array ints = dataset.get(k_i32, Array());
    return read_flat_by_slot(floats, ints, int32_t(*found), out, lane);
}
int32_t NBNativeVMDataset::find_slot(const String &name) const {
    const size_t *found = slot_by_name.getptr(StringName(name));
    return found ? int32_t(*found) : -1;
}
int32_t NBNativeVMDataset::find_slot_sn(const StringName &name) const {
    const size_t *found = slot_by_name.getptr(name);
    return found ? int32_t(*found) : -1;
}
bool NBNativeVMDataset::read_flat_by_slot(const Array &floats, const Array &ints, int32_t slot_idx,
                                          Variant &out, int lane) const {
    if (lane < 0 || slot_idx < 0 || size_t(slot_idx) >= compiled_variables.size() || !errors.is_empty())
        return false;
    const auto &slot = compiled_variables[size_t(slot_idx)];
    static const String k_f32("float32"), k_i32("int32");
    if (slot.int32_components == 0 && slot.float32_components == 1) {
        int index = slot.float32_start;
        nbvm::ColumnView column(index >= 0 && index < floats.size() ? floats[index] : Variant());
        if (lane >= column.size)
            return false;
        out = column.at(lane);
        return true;
    }
    if (slot.float32_components == 0 && slot.int32_components == 1) {
        int index = slot.int32_start;
        nbvm::ColumnView column(index >= 0 && index < ints.size() ? ints[index] : Variant());
        if (lane >= column.size)
            return false;
        out = column.at(lane);
        return true;
    }
    Array f_arr, i_arr;
    for (int c = 0; c < slot.float32_components; ++c) {
        int index = slot.float32_start + c;
        nbvm::ColumnView column(index >= 0 && index < floats.size() ? floats[index] : Variant());
        if (lane < column.size)
            f_arr.append(column.at(lane));
    }
    for (int c = 0; c < slot.int32_components; ++c) {
        int index = slot.int32_start + c;
        nbvm::ColumnView column(index >= 0 && index < ints.size() ? ints[index] : Variant());
        if (lane < column.size)
            i_arr.append(column.at(lane));
    }
    if (slot.int32_components == 0)
        out = f_arr;
    else if (slot.float32_components == 0)
        out = i_arr;
    else {
        Dictionary raw;
        raw[k_f32] = f_arr;
        raw[k_i32] = i_arr;
        out = raw;
    }
    return true;
}
bool NBNativeVMDataset::read_flat_by_slot_raw(const NBRawPodColumns &raw, int32_t slot_idx, Variant &out,
                                              int lane) const {
    if (lane < 0 || slot_idx < 0 || size_t(slot_idx) >= compiled_variables.size() || !errors.is_empty())
        return false;
    const auto &slot = compiled_variables[size_t(slot_idx)];
    auto read_f = [](uint32_t w) -> double {
        float f = 0.0f;
        std::memcpy(&f, &w, sizeof(float));
        return double(f);
    };
    if (slot.int32_components == 0 && slot.float32_components == 1) {
        int index = slot.float32_start;
        if (index < 0 || size_t(index) >= raw.floats.size() || size_t(lane) >= raw.floats[size_t(index)].size())
            return false;
        out = read_f(raw.floats[size_t(index)][size_t(lane)]);
        return true;
    }
    if (slot.float32_components == 0 && slot.int32_components == 1) {
        int index = slot.int32_start;
        if (index < 0 || size_t(index) >= raw.ints.size() || size_t(lane) >= raw.ints[size_t(index)].size())
            return false;
        out = int64_t(int32_t(raw.ints[size_t(index)][size_t(lane)]));
        return true;
    }
    static const String k_f32("float32"), k_i32("int32");
    Array f_arr, i_arr;
    for (int c = 0; c < slot.float32_components; ++c) {
        int index = slot.float32_start + c;
        if (index >= 0 && size_t(index) < raw.floats.size() && size_t(lane) < raw.floats[size_t(index)].size())
            f_arr.append(read_f(raw.floats[size_t(index)][size_t(lane)]));
    }
    for (int c = 0; c < slot.int32_components; ++c) {
        int index = slot.int32_start + c;
        if (index >= 0 && size_t(index) < raw.ints.size() && size_t(lane) < raw.ints[size_t(index)].size())
            i_arr.append(int64_t(int32_t(raw.ints[size_t(index)][size_t(lane)])));
    }
    if (slot.int32_components == 0)
        out = f_arr;
    else if (slot.float32_components == 0)
        out = i_arr;
    else {
        Dictionary d;
        d[k_f32] = f_arr;
        d[k_i32] = i_arr;
        out = d;
    }
    return true;
}
bool NBNativeVMDataset::read_flat_word_raw(const NBRawPodColumns &raw, int32_t slot_idx, int component, bool is_int,
                                           uint32_t &out_word, int lane) const {
    if (lane < 0 || slot_idx < 0 || size_t(slot_idx) >= compiled_variables.size() || !errors.is_empty())
        return false;
    const auto &slot = compiled_variables[size_t(slot_idx)];
    if (is_int) {
        if (component < 0 || component >= slot.int32_components)
            return false;
        int index = slot.int32_start + component;
        if (index < 0 || size_t(index) >= raw.ints.size() || size_t(lane) >= raw.ints[size_t(index)].size())
            return false;
        out_word = raw.ints[size_t(index)][size_t(lane)];
        return true;
    } else {
        if (component < 0 || component >= slot.float32_components)
            return false;
        int index = slot.float32_start + component;
        if (index < 0 || size_t(index) >= raw.floats.size() || size_t(lane) >= raw.floats[size_t(index)].size())
            return false;
        out_word = raw.floats[size_t(index)][size_t(lane)];
        return true;
    }
}
bool NBNativeVMDataset::read_flat_word_by_slot(const Array &floats, const Array &ints, int32_t slot_idx,
                                               int component, bool is_int, uint32_t &out_word, int lane) const {
    if (lane < 0 || slot_idx < 0 || size_t(slot_idx) >= compiled_variables.size() || !errors.is_empty())
        return false;
    const auto &slot = compiled_variables[size_t(slot_idx)];
    if (is_int) {
        if (component < 0 || component >= slot.int32_components)
            return false;
        int index = slot.int32_start + component;
        if (index < 0 || index >= ints.size())
            return false;
        Variant col = ints[index];
        if (col.get_type() == Variant::PACKED_INT32_ARRAY) {
            PackedInt32Array arr = col;
            if (lane >= arr.size())
                return false;
            out_word = uint32_t(arr.ptr()[lane]);
            return true;
        }
        nbvm::ColumnView cv(col);
        if (lane >= cv.size)
            return false;
        out_word = uint32_t(int64_t(cv.at(lane)));
        return true;
    } else {
        if (component < 0 || component >= slot.float32_components)
            return false;
        int index = slot.float32_start + component;
        if (index < 0 || index >= floats.size())
            return false;
        Variant col = floats[index];
        if (col.get_type() == Variant::PACKED_FLOAT32_ARRAY) {
            PackedFloat32Array arr = col;
            if (lane >= arr.size())
                return false;
            float f = arr.ptr()[lane];
            std::memcpy(&out_word, &f, sizeof(uint32_t));
            return true;
        }
        nbvm::ColumnView cv(col);
        if (lane >= cv.size)
            return false;
        float f = float(double(cv.at(lane)));
        std::memcpy(&out_word, &f, sizeof(uint32_t));
        return true;
    }
}
Array NBNativeVMDataset::variable_names() const {
    Array out;
    out.resize(int64_t(compiled_variables.size()));
    for (size_t i = 0; i < compiled_variables.size(); ++i)
        out[int64_t(i)] = compiled_variables[i].name_key;
    return out;
}
bool NBNativeVMDataset::read_spawn_event(const Dictionary &dataset, const String &name, Dictionary &event,
                                         int64_t order, String &error, int lane) const {
    const size_t *found = slot_by_name.getptr(StringName(name));
    if (!found) {
        error = "Missing native SpawnInfo output.";
        return false;
    }
    const VariableSlot &slot = compiled_variables[*found];
    if (slot.float32_components != 2 || slot.int32_components != 2 || slot.type != "NiagaraSpawnInfo") {
        error = "Invalid native SpawnInfo layout.";
        return false;
    }
    const Array floats = dataset.get("float32", Array()), ints = dataset.get("int32", Array());
    if (slot.float32_start + 1 >= floats.size() || slot.int32_start + 1 >= ints.size()) {
        error = "Missing native SpawnInfo output.";
        return false;
    }
    nbvm::ColumnView f0(floats[slot.float32_start]), f1(floats[slot.float32_start + 1]),
        i0(ints[slot.int32_start]), i1(ints[slot.int32_start + 1]);
    if (lane < 0 || lane >= f0.size || lane >= f1.size || lane >= i0.size || lane >= i1.size) {
        error = "Missing native SpawnInfo output.";
        return false;
    }
    event["count"] = std::max(int(int64_t(i0.at(lane))), 0);
    event["start_dt"] = f0.at(lane);
    event["interval"] = f1.at(lane);
    event["group"] = i1.at(lane);
    event["order"] = order;
    return true;
}
bool NBNativeVMDataset::read_spawn_event_pod(const Array &floats, const Array &ints, int32_t slot_idx,
                                             int &out_count, double &out_start_dt, double &out_interval,
                                             int &out_group, String &error, int lane) const {
    if (slot_idx < 0 || size_t(slot_idx) >= compiled_variables.size()) {
        error = "Missing native SpawnInfo output.";
        return false;
    }
    const VariableSlot &slot = compiled_variables[size_t(slot_idx)];
    if (slot.float32_components != 2 || slot.int32_components != 2 || slot.type != "NiagaraSpawnInfo") {
        error = "Invalid native SpawnInfo layout.";
        return false;
    }
    if (slot.float32_start + 1 >= floats.size() || slot.int32_start + 1 >= ints.size() || lane < 0) {
        error = "Missing native SpawnInfo output.";
        return false;
    }
    Variant vf0 = floats[slot.float32_start], vf1 = floats[slot.float32_start + 1],
            vi0 = ints[slot.int32_start], vi1 = ints[slot.int32_start + 1];
    if (vf0.get_type() == Variant::PACKED_FLOAT32_ARRAY && vf1.get_type() == Variant::PACKED_FLOAT32_ARRAY &&
        vi0.get_type() == Variant::PACKED_INT32_ARRAY && vi1.get_type() == Variant::PACKED_INT32_ARRAY) {
        PackedFloat32Array f0 = vf0, f1 = vf1;
        PackedInt32Array i0 = vi0, i1 = vi1;
        if (lane >= f0.size() || lane >= f1.size() || lane >= i0.size() || lane >= i1.size()) {
            error = "Missing native SpawnInfo output.";
            return false;
        }
        out_count = std::max(int(i0.ptr()[lane]), 0);
        out_start_dt = double(f0.ptr()[lane]);
        out_interval = double(f1.ptr()[lane]);
        out_group = int(i1.ptr()[lane]);
        return true;
    }
    nbvm::ColumnView f0(vf0), f1(vf1), i0(vi0), i1(vi1);
    if (lane >= f0.size || lane >= f1.size || lane >= i0.size || lane >= i1.size) {
        error = "Missing native SpawnInfo output.";
        return false;
    }
    out_count = std::max(int(int64_t(i0.at(lane))), 0);
    out_start_dt = double(f0.at(lane));
    out_interval = double(f1.at(lane));
    out_group = int(int64_t(i1.at(lane)));
    return true;
}
bool NBNativeVMDataset::read_spawn_event_raw(const NBRawPodColumns &raw, int32_t slot_idx, int &out_count,
                                             double &out_start_dt, double &out_interval, int &out_group,
                                             String &error, int lane) const {
    if (slot_idx < 0 || size_t(slot_idx) >= compiled_variables.size()) {
        error = "Missing native SpawnInfo output.";
        return false;
    }
    const VariableSlot &slot = compiled_variables[size_t(slot_idx)];
    if (slot.float32_components != 2 || slot.int32_components != 2 || slot.type != "NiagaraSpawnInfo") {
        error = "Invalid native SpawnInfo layout.";
        return false;
    }
    if (lane < 0 || size_t(slot.float32_start + 1) >= raw.floats.size() ||
        size_t(slot.int32_start + 1) >= raw.ints.size()) {
        error = "Missing native SpawnInfo output.";
        return false;
    }
    const auto &f0 = raw.floats[size_t(slot.float32_start)];
    const auto &f1 = raw.floats[size_t(slot.float32_start + 1)];
    const auto &i0 = raw.ints[size_t(slot.int32_start)];
    const auto &i1 = raw.ints[size_t(slot.int32_start + 1)];
    if (size_t(lane) >= f0.size() || size_t(lane) >= f1.size() || size_t(lane) >= i0.size() ||
        size_t(lane) >= i1.size()) {
        error = "Missing native SpawnInfo output.";
        return false;
    }
    float sf0 = 0.0f, sf1 = 0.0f;
    std::memcpy(&sf0, &f0[size_t(lane)], sizeof(float));
    std::memcpy(&sf1, &f1[size_t(lane)], sizeof(float));
    out_count = std::max(int(int32_t(i0[size_t(lane)])), 0);
    out_start_dt = double(sf0);
    out_interval = double(sf1);
    out_group = int(int32_t(i1[size_t(lane)]));
    return true;
}
bool NBNativeVMDataset::write_spawn_event_raw(NBRawPodColumns &raw, int32_t slot_idx, int count,
                                              double start_dt, double interval, int group, int lane) const {
    if (slot_idx < 0 || size_t(slot_idx) >= compiled_variables.size())
        return false;
    const VariableSlot &slot = compiled_variables[size_t(slot_idx)];
    if (slot.float32_components != 2 || slot.int32_components != 2 || slot.type != "NiagaraSpawnInfo")
        return false;
    if (lane < 0 || size_t(slot.float32_start + 1) >= raw.floats.size() ||
        size_t(slot.int32_start + 1) >= raw.ints.size())
        return false;
    auto &f0 = raw.floats[size_t(slot.float32_start)];
    auto &f1 = raw.floats[size_t(slot.float32_start + 1)];
    auto &i0 = raw.ints[size_t(slot.int32_start)];
    auto &i1 = raw.ints[size_t(slot.int32_start + 1)];
    if (size_t(lane) >= f0.size() || size_t(lane) >= f1.size() || size_t(lane) >= i0.size() ||
        size_t(lane) >= i1.size())
        return false;
    float sf0 = float(start_dt), sf1 = float(interval);
    uint32_t uf0 = 0, uf1 = 0;
    std::memcpy(&uf0, &sf0, sizeof(float));
    std::memcpy(&uf1, &sf1, sizeof(float));
    f0[size_t(lane)] = uf0;
    f1[size_t(lane)] = uf1;
    i0[size_t(lane)] = uint32_t(int32_t(std::max(count, 0)));
    i1[size_t(lane)] = uint32_t(int32_t(group));
    return true;
}
bool NBNativeVMDataset::write_spawn_event_pod(Array floats, Array ints, int32_t slot_idx, int count,
                                              double start_dt, double interval, int group, int lane) const {
    if (slot_idx < 0 || size_t(slot_idx) >= compiled_variables.size())
        return false;
    const VariableSlot &slot = compiled_variables[size_t(slot_idx)];
    if (slot.float32_components != 2 || slot.int32_components != 2 || slot.type != "NiagaraSpawnInfo")
        return false;
    if (lane < 0 || slot.float32_start + 1 >= floats.size() || slot.int32_start + 1 >= ints.size())
        return false;
    PackedFloat32Array f0 = floats[slot.float32_start], f1 = floats[slot.float32_start + 1];
    PackedInt32Array i0 = ints[slot.int32_start], i1 = ints[slot.int32_start + 1];
    if (lane >= f0.size() || lane >= f1.size() || lane >= i0.size() || lane >= i1.size())
        return false;
    f0[lane] = float(start_dt);
    f1[lane] = float(interval);
    i0[lane] = int32_t(std::max(count, 0));
    i1[lane] = int32_t(group);
    floats[slot.float32_start] = f0;
    floats[slot.float32_start + 1] = f1;
    ints[slot.int32_start] = i0;
    ints[slot.int32_start + 1] = i1;
    return true;
}
Variant NBNativeVMDataset::value(const Dictionary &raw) {
    Array floats = raw.get("float32", Array()), ints = raw.get("int32", Array());
    if (ints.is_empty())
        return floats.size() == 1 ? floats[0] : Variant(floats.duplicate());
    if (floats.is_empty())
        return ints.size() == 1 ? ints[0] : Variant(ints.duplicate());
    return raw.duplicate(true);
}

NBNativeVMParticles::NBNativeVMParticles() {
    executor.instantiate();
}
Dictionary NBNativeVMParticles::type_table() {
    Dictionary result;
    for (auto type : TYPES)
        result[type.source] = type.type;
    return result;
}
Array NBNativeVMParticles::existing_particles(const Array &particles) {
    Array result;
    for (int n = 0; n < particles.size(); n++) {
        Dictionary particle = particles[n];
        if (!bool(particle.get("vm_needs_spawn", false)))
            result.append(particle);
    }
    return result;
}
void NBNativeVMParticles::clear_spawn_flags(const Array &particles) {
    for (int n = 0; n < particles.size(); n++) {
        Dictionary particle = particles[n];
        particle.erase("vm_needs_spawn");
    }
}
void NBNativeVMParticles::_bind_methods() {
    ClassDB::bind_method(D_METHOD("import_buffer", "particles"), &NBNativeVMParticles::import_buffer);
    ClassDB::bind_method(D_METHOD("run_buffer", "buffer", "current", "previous", "random_stream",
                                  "event_inputs", "id_state", "particle_offset"),
                         &NBNativeVMParticles::run_buffer, DEFVAL(Variant()), DEFVAL(Dictionary()),
                         DEFVAL(Variant()), DEFVAL(0));

    ClassDB::bind_static_method("NBNativeVMParticles", D_METHOD("existing_particles", "particles"),
                                &NBNativeVMParticles::existing_particles);
    ClassDB::bind_static_method("NBNativeVMParticles", D_METHOD("clear_spawn_flags", "particles"),
                                &NBNativeVMParticles::clear_spawn_flags);
    ClassDB::bind_method(D_METHOD("configure", "program", "interfaces", "parameters", "contract"),
                         &NBNativeVMParticles::configure, DEFVAL(Array()), DEFVAL(Dictionary()),
                         DEFVAL(Dictionary()));
    ClassDB::bind_method(D_METHOD("pack", "particles", "packed_columns"), &NBNativeVMParticles::pack,
                         DEFVAL(false));
    ClassDB::bind_method(D_METHOD("unpack", "dataset", "templates", "kept", "include_raw_fields"),
                         &NBNativeVMParticles::unpack, DEFVAL(true));
    ClassDB::bind_method(D_METHOD("run", "particles", "current", "previous", "random_stream", "event_inputs",
                                  "id_state", "particle_offset"),
                         &NBNativeVMParticles::run, DEFVAL(Variant()), DEFVAL(Dictionary()),
                         DEFVAL(Variant()), DEFVAL(0));
    ClassDB::bind_static_method("NBNativeVMParticles", D_METHOD("parameter_values", "values"),
                                &NBNativeVMParticles::parameter_values);
    ClassDB::bind_static_method("NBNativeVMParticles", D_METHOD("type_table"),
                                &NBNativeVMParticles::type_table);
    ClassDB::bind_static_method("NBNativeVMParticles",
                                D_METHOD("append_spawn_templates", "emitter", "count", "time", "delta",
                                         "start_dt", "interval", "source_start", "source_end"),
                                &NBNativeVMParticles::append_spawn_templates);
    ClassDB::bind_static_method("NBNativeVMParticles", D_METHOD("project_field", "particle", "row", "raw"),
                                &NBNativeVMParticles::project_field);
    ClassDB::bind_method(D_METHOD("get_executor"), &NBNativeVMParticles::get_executor);
    ClassDB::bind_method(D_METHOD("get_variables"), &NBNativeVMParticles::get_variables);
    ClassDB::bind_method(D_METHOD("get_columns"), &NBNativeVMParticles::get_columns);
    ClassDB::bind_method(D_METHOD("get_event_layouts"), &NBNativeVMParticles::get_event_layouts);
    ClassDB::bind_method(D_METHOD("get_ready"), &NBNativeVMParticles::get_ready);
    ClassDB::bind_method(D_METHOD("set_capture_execution", "value"),
                         &NBNativeVMParticles::set_capture_execution);
    ClassDB::bind_method(D_METHOD("get_capture_execution"), &NBNativeVMParticles::get_capture_execution);
    ClassDB::bind_method(D_METHOD("get_last_execution"), &NBNativeVMParticles::get_last_execution);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "executor", PROPERTY_HINT_RESOURCE_TYPE, "NBNativeVMExecutor",
                              PROPERTY_USAGE_NONE),
                 "", "get_executor");
    ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "variables", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
                 "get_variables");
    ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "columns", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
                 "", "get_columns");
    ADD_PROPERTY(
        PropertyInfo(Variant::DICTIONARY, "event_layouts", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
        "get_event_layouts");
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "ready", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
                 "get_ready");
    ADD_PROPERTY(
        PropertyInfo(Variant::BOOL, "capture_execution", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE),
        "set_capture_execution", "get_capture_execution");
    ADD_PROPERTY(
        PropertyInfo(Variant::DICTIONARY, "last_execution", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "",
        "get_last_execution");
}
TypedArray<String> NBNativeVMParticles::configure(const Dictionary &program, const Array &interfaces,
                                                  const Dictionary &parameters, const Dictionary &contract) {
    ++layout_revision;
    ready = false;
    external_defaults = Dictionary();
    variables = Array();
    columns = column_map();
    dataset0_float_inputs.clear();
    dataset0_int_inputs.clear();
    compiled_view_fields.clear();
    event_layouts = Dictionary();
    event_layouts["inputs"] = Dictionary();
    event_layouts["outputs"] = Dictionary();
    TypedArray<String> errors = executor->configure(program, interfaces, parameters);
    if (!errors.is_empty())
        return errors;
    if (contract.get("external_parameter_defaults", Array()).get_type() != Variant::ARRAY) {
        errors.append("Invalid native particle external defaults.");
        return errors;
    }
    Array defaults = contract.get("external_parameter_defaults", Array());
    if (!defaults.is_empty() && contract.get("external_parameter_defaults_producer", "") !=
                                    Variant("FNiagaraScriptRuntimeData.GetExecutionReadyParameterStore"))
        errors.append("Native particle external defaults lack provenance.");
    for (int n = 0; n < defaults.size(); n++) {
        if (defaults[n].get_type() != Variant::DICTIONARY) {
            errors.append("Invalid native particle external parameter.");
            continue;
        }
        Dictionary row = defaults[n];
        String name = row.get("name", "");
        if (row.get("name", Variant()).get_type() != Variant::STRING || external_defaults.has(name) ||
            row.get("float32", Variant()).get_type() != Variant::ARRAY ||
            row.get("int32", Variant()).get_type() != Variant::ARRAY) {
            errors.append("Invalid native particle external parameter.");
            continue;
        }
        external_defaults[name] = row.duplicate(true);
    }
    if (iv(program, "output_dataset_count") < 1)
        errors.append("Particle VM requires an output dataset.");
    for (String direction : {String("inputs"), String("outputs")}) {
        Variant value = program.get("event_" + direction, Array());
        if (value.get_type() != Variant::ARRAY) {
            errors.append("Malformed native event table.");
            continue;
        }
        Array rows = value;
        Dictionary targets = event_layouts[direction];
        for (int n = 0; n < rows.size(); n++) {
            if (rows[n].get_type() != Variant::DICTIONARY) {
                errors.append("Invalid native event dataset.");
                continue;
            }
            Dictionary row = rows[n];
            int index = iv(row, "dataset");
            String name = row.get("name", "");
            if (!uint_value(row.get("dataset", Variant())) || index < 1 || name.is_empty() ||
                targets.has(index)) {
                errors.append("Invalid/duplicate native event dataset.");
                continue;
            }
            Ref<NBNativeVMDataset> adapter;
            adapter.instantiate();
            append_errors(errors, adapter->configure(row.get("layout", Variant())));
            Dictionary item;
            item["name"] = name;
            item["adapter"] = adapter;
            targets[index] = item;
        }
    }
    if ((iv(program, "input_dataset_count") > 1 || iv(program, "output_dataset_count") > 1) &&
        program.get("event_dataset_producer", "") !=
            Variant("FNiagaraEmitterScriptProperties.EventGenerators; FNiagaraEmitterInstanceImpl.BindData"))
        errors.append("Native event dataset provenance is absent.");
    Variant layout = program.get("particle_dataset", Dictionary());
    Ref<NBNativeVMDataset> dataset;
    dataset.instantiate();
    append_errors(errors, dataset->configure(layout));
    if (!errors.is_empty())
        return errors;
    variables = Dictionary(layout)["variables"];
    columns = dataset->get_columns();
    if (variables.is_empty()) {
        errors.append("Particle VM has no attribute layout.");
        return errors;
    }
    for (int n = 0; n < variables.size(); n++) {
        Dictionary row = variables[n];
        String name = row["name"], source_type = row["type"];
        Type type = type_for(source_type);
        if (type.width && (iv(row, "int32_components") != (type.integer ? type.width : 0) ||
                           iv(row, "float32_components") != (type.integer ? 0 : type.width)))
            errors.append("Native particle type/component mismatch: " + name);
        for (auto field : FIELDS)
            if (name == field.attribute && !compatible(type.type, field.type))
                errors.append("Native particle type differs from renderer binding: " + name);
    }
    for (String direction : {String("inputs"), String("outputs")}) {
        Array mappings = program[direction];
        for (int n = 0; n < mappings.size(); n++) {
            Dictionary binding = mappings[n], layout_columns = columns;
            int index = iv(binding, "dataset");
            if (index > 0) {
                Dictionary direction_layouts = event_layouts[direction];
                if (!direction_layouts.has(index)) {
                    errors.append("VM event register has no dataset layout.");
                    continue;
                }
                Dictionary item = direction_layouts[index];
                Ref<NBNativeVMDataset> adapter = item["adapter"];
                layout_columns = adapter->get_columns();
            }
            Dictionary available = layout_columns.get(binding.get("type", ""), Dictionary());
            if (!available.has(iv(binding, "component")))
                errors.append("VM register has no native dataset attribute binding.");
        }
    }
    Array mappings = program["outputs"];
    for (String type : {String("float32"), String("int32")}) {
        Dictionary available = columns[type];
        Array keys = available.keys();
        for (int n = 0; n < keys.size(); n++) {
            bool found = false;
            for (int j = 0; j < mappings.size(); j++) {
                Dictionary row = mappings[j];
                if (iv(row, "dataset") == 0 && row.get("type", "") == Variant(type) &&
                    iv(row, "component") == int64_t(keys[n])) {
                    found = true;
                    break;
                }
            }
            if (!found)
                errors.append("Particle program does not write persisted component.");
        }
    }
    ready = errors.is_empty();
    if (ready) {
        Array in_mappings = program["inputs"];
        for (int n = 0; n < in_mappings.size(); ++n) {
            Dictionary row = in_mappings[n];
            if (iv(row, "dataset") != 0)
                continue;
            int comp = iv(row, "component");
            String type = row.get("type", "");
            if (type == "float32") {
                if (std::find(dataset0_float_inputs.begin(), dataset0_float_inputs.end(), comp) ==
                    dataset0_float_inputs.end())
                    dataset0_float_inputs.push_back(comp);
            } else if (type == "int32") {
                if (std::find(dataset0_int_inputs.begin(), dataset0_int_inputs.end(), comp) ==
                    dataset0_int_inputs.end())
                    dataset0_int_inputs.push_back(comp);
            }
        }
        compiled_view_fields.reserve(size_t(variables.size()));
        for (int n = 0; n < variables.size(); ++n) {
            Dictionary row = variables[n];
            CompiledViewField cf;
            cf.name = row["name"];
            cf.source_type = row["type"];
            Type type = type_for(cf.source_type);
            cf.width = type.width;
            cf.integer = type.integer;
            cf.kind = String(type.type) == "bool" ? 1 : String(type.type) == "color" ? 2 : String(type.type) == "quat" ? 3 : 0;
            cf.f_start = iv(row, "float32_start");
            cf.f_count = iv(row, "float32_components");
            cf.i_start = iv(row, "int32_start");
            cf.i_count = iv(row, "int32_components");
            String attr_str = String("Particles.") + cf.name;
            cf.attr_var = attr_str;
            cf.attr_key = StringName(attr_str);
            String field;
            for (auto item : EXTRA) if (cf.name == item.attribute) { field = item.view; break; }
            for (auto item : FIELDS) if (cf.name == item.attribute) { field = item.view; break; }
            cf.has_field = !field.is_empty();
            if (cf.has_field) {
                cf.field_var = field;
                cf.field_key = StringName(field);
            }
            if (cf.name == "UVScale") cf.special = 1;
            else if (cf.name == "SpriteRotation") cf.special = 2;
            else if (cf.name.begins_with("DynamicMaterialParameter")) cf.special = 3;
            compiled_view_fields.push_back(std::move(cf));
        }
        // The spawn batch uses the display spelling. UE FName may retain a
        // different spelling in the compiled particle script. Resolve just
        // these external inputs once, on this adapter's private bindings.
        const String emitter = contract.get("spawn_emitter", "");
        if (!emitter.is_empty()) {
            const String fields[] = {emitter + String(".SpawnInterval"), emitter + String(".InterpSpawnStartDt"),
                                     emitter + String(".SpawnGroup")};
            const Array constants = program["constants"];
            for (size_t i = 0; i < executor->constants.size(); ++i) {
                auto &binding = executor->constants[i];
                if (binding.literal || binding.is_user)
                    continue;
                for (const String &field : fields) {
                    if (binding.name_str.length() != field.length() || binding.name_str == field ||
                        binding.name_str.nocasecmp_to(field) != 0)
                        continue;
                    if (Dictionary(constants[int(i)]).get("buffer", "") != Variant("external"))
                        break;
                    if (external_defaults.has(binding.name_str) && !external_defaults.has(field))
                        external_defaults[field] = external_defaults[binding.name_str];
                    binding.name_str = field;
                    binding.name_sn = StringName(field);
                    break;
                }
            }
        }
        executor->bake_default_constants(external_defaults, default_const_words, has_default_const);
    }
    return errors;
}
Dictionary NBNativeVMParticles::parameter_values(const Dictionary &values) {
    Dictionary result;
    Array names = values.keys();
    for (int n = 0; n < names.size(); n++) {
        Variant value = values[names[n]];
        if (value.get_type() == Variant::BOOL)
            result[names[n]] = bool(value) ? -1 : 0;
        else if (value.get_type() == Variant::VECTOR2 || value.get_type() == Variant::VECTOR3 ||
                 value.get_type() == Variant::VECTOR4 || value.get_type() == Variant::QUATERNION ||
                 value.get_type() == Variant::COLOR) {
            Dictionary row;
            row["float32_components"] = 1;
            row["int32_components"] = 0;
            Dictionary raw = NBNativeVMDataset::components(value, row);
            result[names[n]] = raw["float32"];
        } else
            result[names[n]] = value;
    }
    return result;
}
Dictionary NBNativeVMParticles::pack(const Array &particles, bool packed_columns) const {
    if (!ready)
        return failure("Configure a valid particle VM adapter first.", "datasets");
    Dictionary result;
    TypedArray<String> errors;
    Array datasets;
    Dictionary dataset = raw_components();
    datasets.append(dataset);
    result["errors"] = errors;
    result["datasets"] = datasets;
    Array bindings = executor->source_program()["inputs"];
    for (int n = 0; n < bindings.size(); n++) {
        Dictionary binding = bindings[n];
        if (iv(binding, "dataset") != 0)
            continue;
        String type = binding["type"];
        int index = iv(binding, "component");
        Dictionary layout = Dictionary(columns[type])[index];
        String name = layout["name"];
        int component = iv(layout, "component");
        Array column;
        PackedFloat32Array float_column;
        PackedInt32Array int_column;
        float *float_data = nullptr;
        int32_t *int_data = nullptr;
        if (!packed_columns)
            column.resize(particles.size());
        else if (type == "float32") {
            float_column.resize(particles.size());
            float_data = float_column.ptrw();
        } else {
            int_column.resize(particles.size());
            int_data = int_column.ptrw();
        }
        for (int lane = 0; lane < particles.size(); lane++) {
            Dictionary particle = particles[lane], fields = particle.get("_vm_fields", Dictionary()),
                       raw = fields.get(name, Dictionary());
            if (raw.get(type, Variant()).get_type() != Variant::ARRAY ||
                Array(raw[type]).size() <= component) {
                errors.append("Missing persisted particle attribute: " + name + "/" + type);
                return result;
            }
            Variant value = Array(raw[type])[component];
            if (!packed_columns)
                column[lane] = value;
            else {
                bool numeric = value.get_type() == Variant::INT || value.get_type() == Variant::FLOAT;
                if (type == "int32") {
                    if (!numeric || !std::isfinite(double(value)) ||
                        double(value) != std::floor(double(value)) || double(value) < -2147483648. ||
                        double(value) > 2147483647.) {
                        errors.append("Invalid persisted int32 particle attribute: " + name);
                        return result;
                    }
                    int_data[lane] = int32_t(int64_t(value));
                } else if (numeric)
                    float_data[lane] = float(double(value));
                else if (value == Variant("NaN"))
                    float_data[lane] = NAN;
                else if (value == Variant("Infinity"))
                    float_data[lane] = INFINITY;
                else if (value == Variant("-Infinity"))
                    float_data[lane] = -INFINITY;
                else {
                    errors.append("Invalid persisted float32 particle attribute: " + name);
                    return result;
                }
            }
        }
        Array output = dataset[type];
        while (output.size() <= index)
            output.append(Array());
        output[index] = !packed_columns     ? Variant(column)
                        : type == "float32" ? Variant(float_column)
                                            : Variant(int_column);
    }
    return result;
}
Dictionary NBNativeVMParticles::unpack(const Dictionary &dataset, const Array &templates, const Array &kept,
                                       bool include_raw_fields) const {
    return project_dataset(dataset, templates, kept, variables, include_raw_fields);
}
Dictionary NBNativeVMParticles::project_dataset(const Dictionary &dataset, const Array &templates,
                                                const Array &kept, const Array &layout,
                                                bool include_raw_fields, bool deep_metadata,
                                                const PackedInt32Array &update_indices,
                                                const PackedInt32Array &update_counts) {
    Dictionary result;
    TypedArray<String> errors;
    Array particles;
    result["errors"] = errors;
    result["particles"] = particles;
    if ((!update_indices.is_empty() || !update_counts.is_empty()) &&
        (update_indices.size() != templates.size() || update_counts.size() != templates.size())) {
        errors.append("Invalid resident tick metadata columns.");
        return result;
    }
    struct Field {
        Dictionary row;
        Type type;
        String name, attribute, view;
        int projection = 0, kind = 0;
        std::vector<nbvm::ColumnView> floats, ints;
    };
    std::vector<Field> fields;
    fields.reserve(layout.size());
    for (int n = 0; n < layout.size(); n++) {
        Field field;
        field.row = layout[n];
        String name = field.row["name"];
        field.name = name;
        field.attribute = String("Particles.") + name;
        field.type = type_for(field.row["type"]);
        field.kind = String(field.type.type) == "bool"    ? 1
                     : String(field.type.type) == "color" ? 2
                     : String(field.type.type) == "quat"  ? 3
                                                          : 0;
        for (auto item : EXTRA)
            if (name == item.attribute) {
                field.view = item.view;
                break;
            }
        for (auto item : FIELDS)
            if (name == item.attribute) {
                field.view = item.view;
                field.projection = name == "UVScale"                              ? 1
                                   : name == "SpriteRotation"                     ? 2
                                   : name.begins_with("DynamicMaterialParameter") ? 3
                                                                                  : 0;
                break;
            }
        for (String type : {String("float32"), String("int32")}) {
            Array input_columns = dataset.get(type, Array());
            auto &views = type == "float32" ? field.floats : field.ints;
            for (int c = 0; c < iv(field.row, type + "_components"); c++) {
                int index = iv(field.row, type + "_start") + c;
                nbvm::ColumnView column(index < input_columns.size() ? input_columns[index] : Variant());
                if (column.size < kept.size()) {
                    errors.append("Missing VM output attribute: " + String(field.row["name"]));
                    return result;
                }
                views.push_back(std::move(column));
            }
        }
        fields.push_back(std::move(field));
    }
    for (int out = 0; out < kept.size(); out++) {
        int input = int(int64_t(kept[out]));
        if (input < 0 || input >= templates.size()) {
            errors.append("Invalid particle compaction source index.");
            return result;
        }
        Dictionary particle = Dictionary(templates[input]).duplicate(deep_metadata);
        // Match the old preparation order without duplicating the template on
        // every tick. This dictionary is already isolated for the snapshot.
        if (!update_indices.is_empty() && update_indices[input] >= 0) {
            particle["update_execution_index"] = int64_t(update_indices[input]);
            particle["update_execution_count"] = int64_t(update_counts[input]);
        }
        Dictionary attributes = particle.get("attributes", Dictionary()), raw_fields;
        if (!deep_metadata)
            attributes = attributes.duplicate(true);
        particle["attributes"] = attributes;
        if (include_raw_fields)
            particle["_vm_fields"] = raw_fields;
        else
            particle.erase("_vm_fields");
        for (const auto &field : fields) {
            Dictionary raw;
            if (include_raw_fields || field.type.width == 0) {
                raw = raw_components();
                for (String type : {String("float32"), String("int32")}) {
                    Array values = raw[type];
                    const auto &views = type == "float32" ? field.floats : field.ints;
                    for (const auto &column : views)
                        values.append(column.at(out));
                }
                if (include_raw_fields)
                    raw_fields[field.name] = raw;
            }
            Variant value;
            if (field.type.width == 0)
                value = raw;
            else {
                value = column_value(field.type, field.kind, field.floats, field.ints, out);
            }
            attributes[field.attribute] = value;
            if (field.projection == 1) {
                Vector2 uv = value;
                particle["uv_flip"] = uv.x;
                particle["uv_flip_y"] = uv.y;
            } else if (field.projection == 2)
                particle[field.view] = double(value) * (3.14159265358979323846 / 180.);
            else if (field.projection == 3) {
                Vector4 vector = value;
                particle[field.view] = Color(vector.x, vector.y, vector.z, vector.w);
            } else if (!field.view.is_empty())
                particle[field.view] = value;
        }
        particle["alive"] = true;
        particle["newborn"] = false;
        particles.append(particle);
    }
    return result;
}
Ref<NBNativeParticleView> NBNativeVMParticles::create_view(const Dictionary &dataset, const Array &metadata,
                                                           const Array &layout, const PackedInt32Array &indices,
                                                           const PackedInt32Array &counts,
                                                           bool metadata_has_attributes) {
    Ref<NBNativeParticleView> view;
    view.instantiate();
    view->initialize(metadata, metadata_has_attributes);
    if ((!indices.is_empty() || !counts.is_empty()) && (indices.size() != metadata.size() || counts.size() != metadata.size())) {
        view->add_error("Invalid resident tick metadata columns.");
        return view;
    }
    struct AttributeColumns {
        std::vector<nbvm::ColumnView> floats, ints;
    };
    const int64_t fields = layout.size(), lanes = metadata.size();
    auto storage = std::make_shared<std::vector<AttributeColumns>>(fields);
    Array float_inputs = dataset.get("float32", Array()), int_inputs = dataset.get("int32", Array());
    for (int64_t n = 0; n < fields; ++n) {
        Dictionary row = layout[n];
        String name = row["name"];
        Type type = type_for(row["type"]);
        int kind = String(type.type) == "bool" ? 1 : String(type.type) == "color" ? 2 : String(type.type) == "quat" ? 3 : 0;
        // Attribute, field and typed renderer accessors all retain the same
        // immutable columns, even if a caller keeps a view across frames.
        std::shared_ptr<AttributeColumns> binding(storage, &(*storage)[n]);
        auto bind = [&](const Array &input, std::vector<nbvm::ColumnView> &columns, int start, int count) {
            for (int c = 0; c < count; ++c) {
                int index = start + c;
                nbvm::ColumnView column(index >= 0 && index < input.size() ? input[index] : Variant());
                if (column.size < lanes) return false;
                columns.push_back(std::move(column));
            }
            return true;
        };
        if (!bind(float_inputs, binding->floats, iv(row, "float32_start"), iv(row, "float32_components")) ||
            !bind(int_inputs, binding->ints, iv(row, "int32_start"), iv(row, "int32_components"))) {
            view->add_error("Missing VM output attribute: " + name);
            return view;
        }
        if (type.width > int((type.integer ? binding->ints : binding->floats).size())) {
            view->add_error("Invalid VM output component width: " + name);
            return view;
        }
        std::function<Variant(int64_t)> read = [type, kind, binding](int64_t lane) -> Variant {
            if (type.width) return column_value(type, kind, binding->floats, binding->ints, lane);
            Dictionary raw;
            Array f, i;
            for (const auto &column : binding->floats) f.append(column.at(lane));
            for (const auto &column : binding->ints) i.append(column.at(lane));
            raw["float32"] = f; raw["int32"] = i;
            return raw;
        };
        view->add_attribute(String("Particles.") + name, read);
        String field;
        for (auto item : EXTRA) if (name == item.attribute) { field = item.view; break; }
        for (auto item : FIELDS) if (name == item.attribute) { field = item.view; break; }
        if (name == "UVScale") {
            view->add_field("uv_flip", [read](int64_t lane) { return double(Vector2(read(lane)).x); });
            view->add_field("uv_flip_y", [read](int64_t lane) { return double(Vector2(read(lane)).y); });
        } else if (name == "SpriteRotation")
            view->add_field(field, [read](int64_t lane) { return double(read(lane)) * (3.14159265358979323846 / 180.); });
        else if (name.begins_with("DynamicMaterialParameter"))
            view->add_field(field, [read](int64_t lane) { Vector4 v = read(lane); return Color(v.x, v.y, v.z, v.w); });
        else if (!field.is_empty()) view->add_field(field, read);
        if(!field.is_empty() && !type.integer && type.width>0) {
            auto component=[binding](int64_t lane,int n){return float(binding->floats[size_t(n)].number_at(lane));};
            bool all_packed = true;
            for (int c = 0; c < type.width; ++c)
                if (!binding->floats[size_t(c)].float_data)
                    all_packed = false;
            if(name=="SpriteRotation") {
                view->add_native_field<double>(field,[component](int64_t lane){return double(component(lane,0))*(3.14159265358979323846/180.);});
                if (all_packed)
                    view->set_fast_float_columns<double>(field, binding->floats[0].float_data, nullptr, nullptr, nullptr, 3.14159265358979323846/180.);
            } else if(name.begins_with("DynamicMaterialParameter") || kind==2) {
                view->add_native_field<Color>(field,[component](int64_t lane){return Color(component(lane,0),component(lane,1),component(lane,2),component(lane,3));});
                if (all_packed)
                    view->set_fast_float_columns<Color>(field, binding->floats[0].float_data, binding->floats[1].float_data, binding->floats[2].float_data, binding->floats[3].float_data);
            } else if(kind==3) {
                view->add_native_field<Quaternion>(field,[component](int64_t lane){return Quaternion(component(lane,0),component(lane,1),component(lane,2),component(lane,3));});
                if (all_packed)
                    view->set_fast_float_columns<Quaternion>(field, binding->floats[0].float_data, binding->floats[1].float_data, binding->floats[2].float_data, binding->floats[3].float_data);
            } else if(type.width==1) {
                view->add_native_field<double>(field,[component](int64_t lane){return double(component(lane,0));});
                if (all_packed)
                    view->set_fast_float_columns<double>(field, binding->floats[0].float_data);
            } else if(type.width==2 && name!="UVScale") {
                view->add_native_field<Vector2>(field,[component](int64_t lane){return Vector2(component(lane,0),component(lane,1));});
                if (all_packed)
                    view->set_fast_float_columns<Vector2>(field, binding->floats[0].float_data, binding->floats[1].float_data);
            } else if(type.width==3) {
                view->add_native_field<Vector3>(field,[component](int64_t lane){return Vector3(component(lane,0),component(lane,1),component(lane,2));});
                if (all_packed)
                    view->set_fast_float_columns<Vector3>(field, binding->floats[0].float_data, binding->floats[1].float_data, binding->floats[2].float_data);
            }
        }
        if(name=="UVScale") {
            view->add_native_field<double>("uv_flip",[binding](int64_t lane){return double(float(binding->floats[0].number_at(lane)));});
            view->add_native_field<double>("uv_flip_y",[binding](int64_t lane){return double(float(binding->floats[1].number_at(lane)));});
            if (binding->floats[0].float_data)
                view->set_fast_float_columns<double>("uv_flip", binding->floats[0].float_data);
            if (binding->floats[1].float_data)
                view->set_fast_float_columns<double>("uv_flip_y", binding->floats[1].float_data);
        }
    }
    view->add_field("alive", [](int64_t) { return true; });
    view->add_field("newborn", [](int64_t) { return false; });
    if (!indices.is_empty()) {
        view->add_field("update_execution_index", [indices, metadata](int64_t lane) -> Variant {
            return indices[lane] >= 0 ? Variant(int64_t(indices[lane])) : Dictionary(metadata[lane]).get("update_execution_index", Variant());
        });
        view->add_field("update_execution_count", [indices, counts, metadata](int64_t lane) -> Variant {
            return indices[lane] >= 0 ? Variant(int64_t(counts[lane])) : Dictionary(metadata[lane]).get("update_execution_count", Variant());
        });
    }
    return view;
}
Ref<NBNativeParticleView> NBNativeVMParticles::create_view_compiled(const Dictionary &dataset,
                                                                    const Array &metadata,
                                                                    const PackedInt32Array &indices,
                                                                    const PackedInt32Array &counts,
                                                                    bool metadata_has_attributes) const {
    if (compiled_view_fields.empty())
        return create_view(dataset, metadata, variables, indices, counts, metadata_has_attributes);
    if ((!indices.is_empty() || !counts.is_empty()) &&
        (indices.size() != metadata.size() || counts.size() != metadata.size())) {
        Ref<NBNativeParticleView> err_view;
        err_view.instantiate();
        err_view->initialize(metadata, metadata_has_attributes);
        err_view->add_error("Invalid resident tick metadata columns.");
        return err_view;
    }
    const int64_t lanes = metadata.size();
    Array float_inputs = dataset.get("float32", Array()), int_inputs = dataset.get("int32", Array());
    const int64_t f_total = float_inputs.size(), i_total = int_inputs.size();
    // Pre-extract raw pointers for all packed columns once (avoids repeated Variant unpacks).
    std::vector<const float *> f_ptrs(size_t(f_total), nullptr);
    for (int64_t c = 0; c < f_total; ++c) {
        if (float_inputs[c].get_type() == Variant::PACKED_FLOAT32_ARRAY) {
            PackedFloat32Array arr = float_inputs[c];
            if (arr.size() >= lanes)
                f_ptrs[size_t(c)] = arr.ptr();
        }
    }
    std::vector<const int32_t *> i_ptrs(size_t(i_total), nullptr);
    for (int64_t c = 0; c < i_total; ++c) {
        if (int_inputs[c].get_type() == Variant::PACKED_INT32_ARRAY) {
            PackedInt32Array arr = int_inputs[c];
            if (arr.size() >= lanes)
                i_ptrs[size_t(c)] = arr.ptr();
        }
    }
    // Verify all compiled fields can use the zero-allocation fast path; fall back if any column is non-packed or custom width 0.
    for (const auto &cf : compiled_view_fields) {
        if (cf.width <= 0)
            return create_view(dataset, metadata, variables, indices, counts, metadata_has_attributes);
        if (cf.integer) {
            if (cf.width != 1 || cf.i_count < 1 || cf.i_start < 0 || cf.i_start >= i_total ||
                !i_ptrs[size_t(cf.i_start)])
                return create_view(dataset, metadata, variables, indices, counts, metadata_has_attributes);
        } else {
            if (cf.f_count < cf.width || cf.f_start < 0 || cf.f_start + cf.width > f_total)
                return create_view(dataset, metadata, variables, indices, counts, metadata_has_attributes);
            for (int k = 0; k < cf.width; ++k)
                if (!f_ptrs[size_t(cf.f_start + k)])
                    return create_view(dataset, metadata, variables, indices, counts, metadata_has_attributes);
        }
    }
    Ref<NBNativeParticleView> view;
    view.instantiate();
    view->initialize(metadata, metadata_has_attributes);
    view->retain_storage(float_inputs);
    view->retain_storage(int_inputs);
    view->reserve_readers(compiled_view_fields.size() * 2 + 8);
    static const StringName sn_uv_flip("uv_flip"), sn_uv_flip_y("uv_flip_y");
    static const Variant v_uv_flip = String("uv_flip"), v_uv_flip_y = String("uv_flip_y");
    for (const auto &cf : compiled_view_fields) {
        if (cf.integer) {
            const int32_t *ip = i_ptrs[size_t(cf.i_start)];
            const bool is_bool = (cf.kind == 1);
            view->add_fast_int_attribute(cf.attr_key, cf.attr_var, ip, is_bool);
            if (cf.has_field)
                view->add_fast_int_field(cf.field_key, cf.field_var, ip, is_bool);
        } else {
            const float *p0 = f_ptrs[size_t(cf.f_start)];
            const float *p1 = cf.width > 1 ? f_ptrs[size_t(cf.f_start + 1)] : nullptr;
            const float *p2 = cf.width > 2 ? f_ptrs[size_t(cf.f_start + 2)] : nullptr;
            const float *p3 = cf.width > 3 ? f_ptrs[size_t(cf.f_start + 3)] : nullptr;
            const int attr_kind_tag = cf.width == 1 ? 1
                                    : cf.width == 2 ? 2
                                    : cf.width == 3 ? 3
                                    : cf.kind == 2  ? 4
                                    : cf.kind == 3  ? 5
                                                    : 0;
            const bool attr_vec4 = (cf.width == 4 && cf.kind != 2 && cf.kind != 3);
            view->add_fast_float_attribute(cf.attr_key, cf.attr_var, attr_kind_tag, p0, p1, p2, p3, attr_vec4);
            if (cf.special == 1) {
                view->add_fast_float_field(sn_uv_flip, v_uv_flip, 1, p0);
                view->add_fast_float_field(sn_uv_flip_y, v_uv_flip_y, 1, p1);
            } else if (cf.special == 2) {
                view->add_fast_float_field(cf.field_key, cf.field_var, 1, p0, nullptr, nullptr, nullptr,
                                           3.14159265358979323846 / 180.);
            } else if (cf.special == 3) {
                view->add_fast_float_field(cf.field_key, cf.field_var, 4, p0, p1, p2, p3, 1., false);
            } else if (cf.has_field) {
                view->add_fast_float_field(cf.field_key, cf.field_var, attr_kind_tag, p0, p1, p2, p3, 1., attr_vec4);
            }
        }
    }
    view->add_field("alive", [](int64_t) { return true; });
    view->add_field("newborn", [](int64_t) { return false; });
    if (!indices.is_empty()) {
        view->add_field("update_execution_index", [indices, metadata](int64_t lane) -> Variant {
            return indices[lane] >= 0 ? Variant(int64_t(indices[lane])) : Dictionary(metadata[lane]).get("update_execution_index", Variant());
        });
        view->add_field("update_execution_count", [indices, counts, metadata](int64_t lane) -> Variant {
            return indices[lane] >= 0 ? Variant(int64_t(counts[lane])) : Dictionary(metadata[lane]).get("update_execution_count", Variant());
        });
    }
    return view;
}
Ref<NBNativeParticleView> NBNativeVMParticles::create_view_compiled_raw(
    const std::shared_ptr<NBRawPodColumns> &raw_cols, const Array &metadata,
    const PackedInt32Array &indices, const PackedInt32Array &counts, bool metadata_has_attributes,
    const Ref<NBNativeParticleView> &reuse) const {
    if (!raw_cols || compiled_view_fields.empty())
        return Ref<NBNativeParticleView>();
    if ((!indices.is_empty() || !counts.is_empty()) &&
        (indices.size() != metadata.size() || counts.size() != metadata.size())) {
        Ref<NBNativeParticleView> err_view;
        err_view.instantiate();
        err_view->initialize(metadata, metadata_has_attributes);
        err_view->add_error("Invalid resident tick metadata columns.");
        return err_view;
    }
    const size_t lanes = size_t(metadata.size());
    const auto &rf = raw_cols->floats;
    const auto &ri = raw_cols->ints;
    for (const auto &cf : compiled_view_fields) {
        if (cf.width <= 0)
            return Ref<NBNativeParticleView>();
        if (cf.integer) {
            if (cf.width != 1 || cf.i_count < 1 || cf.i_start < 0 || size_t(cf.i_start) >= ri.size() ||
                ri[size_t(cf.i_start)].size() < lanes)
                return Ref<NBNativeParticleView>();
        } else {
            if (cf.f_count < cf.width || cf.f_start < 0 || size_t(cf.f_start + cf.width) > rf.size())
                return Ref<NBNativeParticleView>();
            for (int k = 0; k < cf.width; ++k)
                if (rf[size_t(cf.f_start + k)].size() < lanes)
                    return Ref<NBNativeParticleView>();
        }
    }
    const bool want_tick_readers = !indices.is_empty();
    const uint64_t my_id = get_instance_id();
    if (reuse.is_valid() && reuse->compiled_schema_id == my_id && reuse->compiled_schema_rev == layout_revision &&
        reuse->compiled_has_tick_readers == want_tick_readers &&
        reuse->reader_count() >= (want_tick_readers ? reuse->compiled_tick_reader_start + 2 : 3)) {
        reuse->reset_for_rebind(metadata, metadata_has_attributes, raw_cols);
        // reader[0] is "attributes" created by NBNativeParticleView::initialize().
        size_t ridx = 1;
        for (const auto &cf : compiled_view_fields) {
            if (cf.integer) {
                const int32_t *ip = reinterpret_cast<const int32_t *>(ri[size_t(cf.i_start)].data());
                reuse->rebind_reader_int(ridx++, ip);
                if (cf.has_field)
                    reuse->rebind_reader_int(ridx++, ip);
            } else {
                const float *p0 = reinterpret_cast<const float *>(rf[size_t(cf.f_start)].data());
                const float *p1 = cf.width > 1 ? reinterpret_cast<const float *>(rf[size_t(cf.f_start + 1)].data()) : nullptr;
                const float *p2 = cf.width > 2 ? reinterpret_cast<const float *>(rf[size_t(cf.f_start + 2)].data()) : nullptr;
                const float *p3 = cf.width > 3 ? reinterpret_cast<const float *>(rf[size_t(cf.f_start + 3)].data()) : nullptr;
                reuse->rebind_reader_float(ridx++, p0, p1, p2, p3);
                if (cf.special == 1) {
                    reuse->rebind_reader_float(ridx++, p0, nullptr, nullptr, nullptr);
                    reuse->rebind_reader_float(ridx++, p1, nullptr, nullptr, nullptr);
                } else if (cf.special == 2) {
                    reuse->rebind_reader_float(ridx++, p0, nullptr, nullptr, nullptr);
                } else if (cf.special == 3) {
                    reuse->rebind_reader_float(ridx++, p0, p1, p2, p3);
                } else if (cf.has_field) {
                    reuse->rebind_reader_float(ridx++, p0, p1, p2, p3);
                }
            }
        }
        if (want_tick_readers)
            reuse->rebind_tick_lambdas(reuse->compiled_tick_reader_start, indices, counts, metadata);
        return reuse;
    }
    Ref<NBNativeParticleView> view;
    view.instantiate();
    view->initialize(metadata, metadata_has_attributes);
    view->retain_native_storage(raw_cols);
    view->reserve_readers(compiled_view_fields.size() * 2 + 8);
    static const StringName sn_uv_flip("uv_flip"), sn_uv_flip_y("uv_flip_y");
    static const Variant v_uv_flip = String("uv_flip"), v_uv_flip_y = String("uv_flip_y");
    for (const auto &cf : compiled_view_fields) {
        if (cf.integer) {
            const int32_t *ip = reinterpret_cast<const int32_t *>(ri[size_t(cf.i_start)].data());
            const bool is_bool = (cf.kind == 1);
            view->add_fast_int_attribute(cf.attr_key, cf.attr_var, ip, is_bool);
            if (cf.has_field)
                view->add_fast_int_field(cf.field_key, cf.field_var, ip, is_bool);
        } else {
            const float *p0 = reinterpret_cast<const float *>(rf[size_t(cf.f_start)].data());
            const float *p1 = cf.width > 1 ? reinterpret_cast<const float *>(rf[size_t(cf.f_start + 1)].data()) : nullptr;
            const float *p2 = cf.width > 2 ? reinterpret_cast<const float *>(rf[size_t(cf.f_start + 2)].data()) : nullptr;
            const float *p3 = cf.width > 3 ? reinterpret_cast<const float *>(rf[size_t(cf.f_start + 3)].data()) : nullptr;
            const int attr_kind_tag = cf.width == 1 ? 1
                                    : cf.width == 2 ? 2
                                    : cf.width == 3 ? 3
                                    : cf.kind == 2  ? 4
                                    : cf.kind == 3  ? 5
                                                    : 0;
            const bool attr_vec4 = (cf.width == 4 && cf.kind != 2 && cf.kind != 3);
            view->add_fast_float_attribute(cf.attr_key, cf.attr_var, attr_kind_tag, p0, p1, p2, p3, attr_vec4);
            if (cf.special == 1) {
                view->add_fast_float_field(sn_uv_flip, v_uv_flip, 1, p0);
                view->add_fast_float_field(sn_uv_flip_y, v_uv_flip_y, 1, p1);
            } else if (cf.special == 2) {
                view->add_fast_float_field(cf.field_key, cf.field_var, 1, p0, nullptr, nullptr, nullptr,
                                           3.14159265358979323846 / 180.);
            } else if (cf.special == 3) {
                view->add_fast_float_field(cf.field_key, cf.field_var, 4, p0, p1, p2, p3, 1., false);
            } else if (cf.has_field) {
                view->add_fast_float_field(cf.field_key, cf.field_var, attr_kind_tag, p0, p1, p2, p3, 1., attr_vec4);
            }
        }
    }
    view->add_field("alive", [](int64_t) { return true; });
    view->add_field("newborn", [](int64_t) { return false; });
    view->compiled_schema_id = my_id;
    view->compiled_schema_rev = layout_revision;
    view->compiled_has_tick_readers = want_tick_readers;
    if (want_tick_readers) {
        view->compiled_tick_reader_start = view->reader_count();
        view->add_field("update_execution_index", [indices, metadata](int64_t lane) -> Variant {
            return indices[lane] >= 0 ? Variant(int64_t(indices[lane])) : Dictionary(metadata[lane]).get("update_execution_index", Variant());
        });
        view->add_field("update_execution_count", [indices, counts, metadata](int64_t lane) -> Variant {
            return indices[lane] >= 0 ? Variant(int64_t(counts[lane])) : Dictionary(metadata[lane]).get("update_execution_count", Variant());
        });
    }
    return view;
}
void NBNativeVMParticles::project_field(Dictionary particle, const Dictionary &row, const Dictionary &raw) {
    String name = row["name"];
    Dictionary fields = particle.get("_vm_fields", Dictionary());
    fields[name] = raw;
    particle["_vm_fields"] = fields;
    Type type = type_for(row["type"]);
    Variant value = coerce(raw, type);
    Dictionary attributes = particle.get("attributes", Dictionary());
    attributes["Particles." + name] = value;
    particle["attributes"] = attributes;
    for (auto field : EXTRA)
        if (name == field.attribute) {
            particle[field.view] = value;
            return;
        }
    for (auto field : FIELDS)
        if (name == field.attribute) {
            if (name == "UVScale") {
                Vector2 uv = value;
                particle["uv_flip"] = uv.x;
                particle["uv_flip_y"] = uv.y;
            } else if (name == "SpriteRotation")
                particle[field.view] = double(value) * (3.14159265358979323846 / 180.);
            else if (name.begins_with("DynamicMaterialParameter")) {
                Vector4 color = value;
                particle[field.view] = Color(color.x, color.y, color.z, color.w);
            } else
                particle[field.view] = value;
            return;
        }
}
Dictionary NBNativeVMParticles::run(const Array &particles, const Dictionary &current,
                                    const Dictionary &previous, const Ref<NBNativeVMRandom> &random,
                                    const Dictionary &event_inputs, const Ref<NBNativeVMIDs> &ids,
                                    int offset) {
    Dictionary packed = pack(particles, !capture_execution);
    if (!Array(packed["errors"]).is_empty()) {
        Dictionary result;
        result["errors"] = packed["errors"];
        result["particles"] = Array();
        return result;
    }
    Array sets = packed["datasets"];
    return execute_dataset(sets[0], particles, current, previous, random, event_inputs, ids, offset,
                           Ref<NBNativeParticleBuffer>());
}
Dictionary NBNativeVMParticles::import_buffer(const Array &particles) {
    for (int i = 0; i < particles.size(); ++i) {
        Dictionary p = particles[i];
        if (p.has("_vm_fields") && !Dictionary(p["_vm_fields"]).is_empty())
            continue;
        Dictionary vm_fields;
        Dictionary attrs = p.get("attributes", Dictionary());
        for (int v = 0; v < variables.size(); ++v) {
            Dictionary row = variables[v];
            String name = row["name"];
            String attr_key = "Particles." + name;
            int f_count = iv(row, "float32_components");
            int i_count = iv(row, "int32_components");
            Variant val;
            bool found = false;
            for (auto item : FIELDS) {
                if (name == item.attribute) {
                    if (name == "UVScale") {
                        val = Vector2(double(p.get("uv_flip", 1.0)), double(p.get("uv_flip_y", 1.0)));
                        found = true;
                    } else if (name == "SpriteRotation" && p.has(item.view)) {
                        val = double(p[item.view]) * (180.0 / 3.14159265358979323846);
                        found = true;
                    } else if (name.begins_with("DynamicMaterialParameter") && p.has(item.view)) {
                        Color c = p[item.view];
                        val = Vector4(c.r, c.g, c.b, c.a);
                        found = true;
                    } else if (p.has(item.view)) {
                        val = p[item.view];
                        found = true;
                    }
                    break;
                }
            }
            if (!found) {
                for (auto item : EXTRA) {
                    if (name == item.attribute && p.has(item.view) && p[item.view].get_type() != Variant::NIL) {
                        val = p[item.view];
                        found = true;
                        break;
                    }
                }
            }
            if (!found && attrs.has(attr_key) && attrs[attr_key].get_type() != Variant::NIL) {
                val = attrs[attr_key];
                found = true;
            }
            if (!found) {
                if (name == "UniqueID") {
                    val = int64_t(p.get("id", 0));
                    found = true;
                } else if (name == "ID") {
                    Dictionary id_raw = raw_components();
                    Array ints = id_raw["int32"];
                    ints.append(int64_t(p.get("id", 0)));
                    ints.append(int64_t(0));
                    vm_fields[name] = id_raw;
                    continue;
                } else if (name == "Alive") {
                    val = bool(p.get("alive", true));
                    found = true;
                } else if (name == "Initial.Velocity" || name == "Previous.Velocity") {
                    val = p.get("velocity", Vector3());
                    found = true;
                } else if (name == "Initial.Color") {
                    val = p.get("color", Color(1, 1, 1, 1));
                    found = true;
                } else if (name == "Initial.Scale") {
                    val = p.get("mesh_scale", Vector3(1, 1, 1));
                    found = true;
                } else if (name == "Initial.SpriteSize") {
                    val = p.get("size", Vector2(10, 10));
                    found = true;
                } else if (name == "Initial.MeshOrientation") {
                    val = p.get("mesh_orientation", Quaternion());
                    found = true;
                } else if (name == "Initial.Position") {
                    val = p.get("position", Vector3());
                    found = true;
                } else if (name == "Initial.SpriteRotation") {
                    val = double(p.get("rotation", 0.0)) * (180.0 / 3.14159265358979323846);
                    found = true;
                }
            }
            Dictionary raw = raw_components();
            Array floats = raw["float32"], ints = raw["int32"];
            if (found) {
                if (val.get_type() == Variant::DICTIONARY && Dictionary(val).has("float32") &&
                    Dictionary(val).has("int32")) {
                    raw = val;
                } else {
                    Dictionary comps = NBNativeVMDataset::components(val, row);
                    if (Array(comps.get("errors", Array())).is_empty()) {
                        raw["float32"] = comps["float32"];
                        raw["int32"] = comps["int32"];
                    }
                }
            }
            floats = raw["float32"];
            ints = raw["int32"];
            while (floats.size() < f_count)
                floats.append(0.0);
            while (ints.size() < i_count)
                ints.append(int64_t(0));
            vm_fields[name] = raw;
        }
        p["_vm_fields"] = vm_fields;
    }
    Dictionary result = pack(particles, true);
    if (!Array(result["errors"]).is_empty())
        return result;
    Ref<NBNativeParticleBuffer> buffer;
    buffer.instantiate();
    Array sets = result["datasets"];
    buffer->initialize(Ref<NBNativeVMParticles>(this), sets[0], particles, true);
    result["buffer"] = buffer;
    return result;
}
Dictionary NBNativeVMParticles::import_full_buffer(const Array &particles) {
    if (!ready)
        return failure("Configure a valid particle VM adapter first.", "datasets");
    // Ensure _vm_fields is populated from authored particle dictionaries.
    import_buffer(particles);
    Dictionary dataset = raw_components();
    for (const char *type_c : {"float32", "int32"}) {
        String type(type_c);
        Dictionary col_map = columns.get(type, Dictionary());
        Array indices = col_map.keys();
        int max_idx = -1;
        for (int i = 0; i < indices.size(); ++i)
            max_idx = std::max(max_idx, int(int64_t(indices[i])));
        Array output;
        output.resize(max_idx + 1);
        for (int i = 0; i < indices.size(); ++i) {
            int index = int(int64_t(indices[i]));
            Dictionary layout = col_map[indices[i]];
            String name = layout["name"];
            int component = iv(layout, "component");
            if (type == "float32") {
                PackedFloat32Array col;
                col.resize(particles.size());
                float *ptr = col.ptrw();
                for (int lane = 0; lane < particles.size(); ++lane) {
                    Dictionary p = particles[lane];
                    Dictionary raw = Dictionary(p.get("_vm_fields", Dictionary())).get(name, Dictionary());
                    Array vals = raw.get("float32", Array());
                    ptr[lane] = (component < vals.size()) ? float(double(vals[component])) : 0.0f;
                }
                output[index] = col;
            } else {
                PackedInt32Array col;
                col.resize(particles.size());
                int32_t *ptr = col.ptrw();
                for (int lane = 0; lane < particles.size(); ++lane) {
                    Dictionary p = particles[lane];
                    Dictionary raw = Dictionary(p.get("_vm_fields", Dictionary())).get(name, Dictionary());
                    Array vals = raw.get("int32", Array());
                    ptr[lane] = (component < vals.size()) ? int32_t(int64_t(vals[component])) : 0;
                }
                output[index] = col;
            }
        }
        dataset[type] = output;
    }
    Ref<NBNativeParticleBuffer> buffer;
    buffer.instantiate();
    buffer->initialize(Ref<NBNativeVMParticles>(this), dataset, particles, false);
    Dictionary result;
    result["errors"] = TypedArray<String>();
    result["buffer"] = buffer;
    return result;
}
Dictionary NBNativeVMParticles::run_buffer(const Ref<NBNativeParticleBuffer> &buffer,
                                           const Dictionary &current, const Dictionary &previous,
                                           const Ref<NBNativeVMRandom> &random,
                                           const Dictionary &event_inputs, const Ref<NBNativeVMIDs> &ids,
                                           int offset) {
    if (!ready || buffer.is_null())
        return failure("Configure an adapter and resident particle buffer first.", "particles");
    Dictionary input =
        buffer->input_for(Ref<NBNativeVMParticles>(this), executor->source_program()["inputs"]);
    if (!Array(input["errors"]).is_empty())
        return input;
    return execute_dataset(input["dataset"], buffer->metadata(), current, previous, random, event_inputs, ids,
                           offset, buffer);
}
Dictionary NBNativeVMParticles::run_fast_spawn(int count, const Dictionary &default_meta,
                                               const Dictionary &current, const Dictionary &previous,
                                               const Ref<NBNativeVMRandom> &random,
                                               const Dictionary &event_inputs, const Ref<NBNativeVMIDs> &ids,
                                               int offset) {
    if (!ready || count < 0 || offset < 0)
        return failure("Invalid native fast spawn arguments.", "particles");
    Dictionary primary;
    primary["float32"] = Array();
    primary["int32"] = Array();
    primary["instance_offset"] = offset;
    Array sets;
    sets.append(primary);
    Dictionary event_layout_inputs = event_layouts["inputs"];
    Array event_indices = event_layout_inputs.keys();
    for (int n = 0; n < event_indices.size(); n++) {
        int index = int(int64_t(event_indices[n]));
        if (event_inputs.get(index, Variant()).get_type() != Variant::DICTIONARY)
            return failure("Missing native event input dataset.", "particles");
        while (sets.size() <= index)
            sets.append(Dictionary());
        sets[index] = event_inputs[index];
    }
    Dictionary parameters;
    parameters["current"] = current;
    parameters["previous"] = previous;
    Dictionary id_states;
    if (ids.is_valid())
        id_states[0] = ids;
    Dictionary actual = executor->execute_frame(parameters, sets, count, random, id_states, true, &external_defaults);
    if (!Array(actual["errors"]).is_empty()) {
        Dictionary result;
        result["errors"] = actual["errors"];
        result["particles"] = Array();
        return result;
    }
    Array output_sets = actual["datasets"], indices = actual["dataset_indices"];
    Array kept = indices[0];
    Array metadata;
    metadata.resize(kept.size());
    metadata.fill(default_meta);
    Ref<NBNativeParticleBuffer> output;
    output.instantiate();
    const bool has_meta_attrs =
        default_meta.has("attributes") && !Dictionary(default_meta["attributes"]).is_empty();
    output->initialize(Ref<NBNativeVMParticles>(this), output_sets[0], metadata, false, has_meta_attrs);
    Dictionary decoded, events;
    decoded["buffer"] = output;
    decoded["errors"] = TypedArray<String>();
    decoded["datasets"] = output_sets;
    decoded["events"] = events;
    Dictionary layouts = event_layouts["outputs"];
    if (!layouts.is_empty()) {
        Array keys = layouts.keys(), counts = actual["dataset_counts"];
        for (int n = 0; n < keys.size(); n++) {
            int index = int(int64_t(keys[n]));
            Dictionary row = layouts[index], event;
            event["data"] = output_sets[index];
            event["count"] = counts[index];
            events[row["name"]] = event;
        }
    }
    return decoded;
}
Dictionary NBNativeVMParticles::execute_dataset(const Dictionary &dataset, const Array &particles,
                                                const Dictionary &current, const Dictionary &previous,
                                                const Ref<NBNativeVMRandom> &random,
                                                const Dictionary &event_inputs, const Ref<NBNativeVMIDs> &ids,
                                                int offset, const Ref<NBNativeParticleBuffer> &resident) {
    if (offset < 0)
        return failure("Negative native particle dataset offset.", "particles");
    Array sets;
    Dictionary primary;
    if (capture_execution || (offset > 0 && (!dataset0_float_inputs.empty() || !dataset0_int_inputs.empty()))) {
        primary = dataset.duplicate();
        for (String type : {String("float32"), String("int32")})
            primary[type] = Array(primary.get(type, Array())).duplicate();
        primary["instance_offset"] = offset;
        if (offset > 0) {
            auto prefix_column = [&](Array &columns, int c) {
                if (c < 0 || c >= columns.size())
                    return;
                Variant column = columns[c];
                if (column.get_type() == Variant::PACKED_FLOAT32_ARRAY) {
                    PackedFloat32Array values = column, prefixed;
                    prefixed.resize(offset + values.size());
                    float *target = prefixed.ptrw();
                    std::fill(target, target + offset, 0.f);
                    if (values.size())
                        std::memcpy(target + offset, values.ptr(), values.size() * sizeof(float));
                    columns[c] = prefixed;
                    return;
                }
                if (column.get_type() == Variant::PACKED_INT32_ARRAY) {
                    PackedInt32Array values = column, prefixed;
                    prefixed.resize(offset + values.size());
                    int32_t *target = prefixed.ptrw();
                    std::fill(target, target + offset, 0);
                    if (values.size())
                        std::memcpy(target + offset, values.ptr(), values.size() * sizeof(int32_t));
                    columns[c] = prefixed;
                    return;
                }
                Array prefixed;
                prefixed.resize(offset);
                prefixed.fill(0);
                prefixed.append_array(columns[c]);
                columns[c] = prefixed;
            };
            if (capture_execution) {
                for (String type : {String("float32"), String("int32")}) {
                    Array columns = primary[type];
                    for (int c = 0; c < columns.size(); c++)
                        prefix_column(columns, c);
                }
            } else {
                Array f_cols = primary["float32"], i_cols = primary["int32"];
                for (int c : dataset0_float_inputs)
                    prefix_column(f_cols, c);
                for (int c : dataset0_int_inputs)
                    prefix_column(i_cols, c);
            }
        }
    } else {
        primary = dataset.duplicate();
        primary["instance_offset"] = offset;
    }
    sets.append(primary);
    Dictionary event_layout_inputs = event_layouts["inputs"];
    Array event_indices = event_layout_inputs.keys();
    for (int n = 0; n < event_indices.size(); n++) {
        int index = int(int64_t(event_indices[n]));
        if (event_inputs.get(index, Variant()).get_type() != Variant::DICTIONARY)
            return failure("Missing native event input dataset.", "particles");
        while (sets.size() <= index)
            sets.append(Dictionary());
        sets[index] = event_inputs[index];
    }
    Dictionary parameters;
    if (capture_execution) {
        Dictionary current_values = external_defaults.duplicate(), previous_values = external_defaults.duplicate();
        NBNativeUserParameters::merge_user_parameters(current_values, parameter_values(current));
        NBNativeUserParameters::merge_user_parameters(previous_values, parameter_values(previous));
        parameters["current"] = current_values;
        parameters["previous"] = previous_values;
        last_execution = Dictionary();
        last_execution["parameters"] = parameters.duplicate(true);
        last_execution["datasets"] = sets.duplicate(true);
        last_execution["instance_count"] = particles.size();
        Ref<NBNativeVMReaders> readers = executor->get_particle_context();
        if (readers.is_valid())
            last_execution["reader_sources"] =
                readers->capture(executor->get_curves(), executor->get_reader_scope());
        if (ids.is_valid()) {
            Array trace_sets = last_execution["datasets"];
            Dictionary trace_primary = trace_sets[0];
            trace_primary["persistent_ids"] = ids->snapshot();
        }
    }
    if (!capture_execution) {
        parameters["current"] = current;
        parameters["previous"] = previous;
    }
    Dictionary id_states;
    if (ids.is_valid())
        id_states[0] = ids;
    Dictionary actual =
        executor->execute_frame(parameters, sets, int(particles.size()), random, id_states, !capture_execution,
                                capture_execution ? nullptr : &external_defaults);
    if (capture_execution) {
        last_execution["result"] = actual.duplicate(true);
        if (ids.is_valid()) {
            Dictionary trace_result = last_execution["result"];
            trace_result["persistent_ids"] = ids->snapshot();
        }
    }
    if (!Array(actual["errors"]).is_empty()) {
        Dictionary result;
        result["errors"] = actual["errors"];
        result["particles"] = Array();
        return result;
    }
    Array output_sets = actual["datasets"], indices = actual["dataset_indices"];
    Dictionary decoded, events;
    if (resident.is_valid()) {
        Array kept = indices[0], metadata;
        bool is_identity = (kept.size() == particles.size());
        if (is_identity) {
            for (int n = 0; n < kept.size(); ++n) {
                if (int64_t(kept[n]) != n) {
                    is_identity = false;
                    break;
                }
            }
        }
        if (is_identity) {
            metadata = particles;
        } else {
            metadata.resize(kept.size());
            for (int n = 0; n < kept.size(); ++n) {
                int64_t index = kept[n];
                if (index < 0 || index >= particles.size())
                    return failure("Invalid resident particle compaction index.", "particles");
                metadata[n] = particles[index];
            }
        }
        Ref<NBNativeParticleBuffer> output;
        output.instantiate();
        output->initialize(Ref<NBNativeVMParticles>(this), output_sets[0], metadata, false,
                           resident->metadata_has_attributes());
        output->inherit_tick_metadata(resident, kept);
        decoded["buffer"] = output;
        decoded["errors"] = TypedArray<String>();
    } else
        decoded = unpack(output_sets[0], particles, indices[0]);
    decoded["datasets"] = output_sets;
    decoded["events"] = events;
    Dictionary layouts = event_layouts["outputs"];
    Array keys = layouts.keys(), counts = actual["dataset_counts"];
    for (int n = 0; n < keys.size(); n++) {
        int index = int(int64_t(keys[n]));
        Dictionary row = layouts[index], event;
        event["data"] = output_sets[index];
        event["count"] = counts[index];
        events[row["name"]] = event;
    }
    return decoded;
}
