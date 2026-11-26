#include "user_parameters.h"
#include "attribute_values.h"
#include <godot_cpp/core/class_db.hpp>
#include <cmath>
#include <limits>
#include <vector>

namespace godot {
void NBNativeUserParameters::_bind_methods() {
    ClassDB::bind_static_method("NBNativeUserParameters", D_METHOD("qualified_name", "name"), &NBNativeUserParameters::qualified_name);
    ClassDB::bind_static_method("NBNativeUserParameters", D_METHOD("declaration", "effect", "name"), &NBNativeUserParameters::declaration);
    ClassDB::bind_static_method("NBNativeUserParameters", D_METHOD("typed_value", "declared_type", "value"), &NBNativeUserParameters::typed_value);
}

String NBNativeUserParameters::qualified_name(const String &name) {
    String local = name.strip_edges().trim_prefix("User.");
    return local.is_valid_identifier() ? String("User.") + local : String();
}

Ref<Resource> NBNativeUserParameters::declaration(const Ref<Resource> &effect, const String &name) {
    if (effect.is_null() || name.is_empty())
        return {};
    // Imported declarations can already be qualified and can contain nested namespaces.
    String key = name.begins_with("User.") ? name : "User." + name;
    Array entries = effect->get("user_parameters");
    Ref<Resource> ci_match;
    for (int64_t i = 0; i < entries.size(); ++i) {
        Ref<Resource> entry = entries[i];
        if (entry.is_valid()) {
            String stored = entry->get("input_name");
            String qualified = stored.begins_with("User.") ? stored : "User." + stored;
            if (qualified == key)
                return entry;
            if (ci_match.is_null() && qualified.nocasecmp_to(key) == 0)
                ci_match = entry;
        }
    }
    return ci_match;
}

bool NBNativeUserParameters::lookup_user_parameter(const Dictionary &dict, const String &name, Variant &out) {
    if (dict.has(name)) {
        out = dict[name];
        return true;
    }
    if (name.begins_with("User.")) {
        Array keys = dict.keys();
        for (int64_t i = 0; i < keys.size(); ++i) {
            if (keys[i].get_type() != Variant::STRING)
                continue;
            String k = keys[i];
            if (k.begins_with("User.") && k.nocasecmp_to(name) == 0) {
                out = dict[k];
                return true;
            }
        }
    }
    return false;
}

void NBNativeUserParameters::merge_user_parameters(Dictionary &dst, const Dictionary &src) {
    if (src.is_empty())
        return;
    dst.merge(src, true);
    Array src_keys = src.keys();
    struct UserEntry {
        String key;
        Variant value;
    };
    std::vector<UserEntry> src_users;
    for (int64_t j = 0; j < src_keys.size(); ++j) {
        if (src_keys[j].get_type() != Variant::STRING)
            continue;
        String sk = src_keys[j];
        if (sk.begins_with("User."))
            src_users.push_back({sk, src[sk]});
    }
    if (src_users.empty())
        return;
    Array dst_keys = dst.keys();
    for (int64_t i = 0; i < dst_keys.size(); ++i) {
        if (dst_keys[i].get_type() != Variant::STRING)
            continue;
        String dk = dst_keys[i];
        if (!dk.begins_with("User.") || src.has(dk))
            continue;
        for (const auto &su : src_users) {
            if (su.key.nocasecmp_to(dk) == 0) {
                dst[dk] = su.value;
                break;
            }
        }
    }
}

Variant NBNativeUserParameters::typed_value(const String &declared_type, const Variant &value) {
    String type = NBNativeAttributeValues::type_name(declared_type);
    if (type.is_empty())
        return Variant();
    if (type == "bool")
        return value.get_type() == Variant::BOOL ? value : Variant();
    if (!NBNativeRendererViews::valid(value, type))
        return Variant();
    if (type == "float" && std::abs(double(value)) > std::numeric_limits<float>::max())
        return Variant();
    Variant converted = NBNativeAttributeValues::coerce(value, type);
    return NBNativeRendererViews::valid(converted, type) ? converted : Variant();
}
}
