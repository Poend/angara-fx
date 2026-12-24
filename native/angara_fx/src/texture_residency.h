#pragma once
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <algorithm>

namespace godot::nbtexture {
// Only apply residency for the same source package and mip range. The
// imported base can already start below the first mip of the source asset.
inline int resident_level(const Ref<Texture2D> &texture, const Dictionary &info, const Dictionary &records) {
    const String path = info.get("source_path", "");
    if (path.is_empty() || records.get(path, Variant()).get_type() != Variant::DICTIONARY)
        return 0;
    const Dictionary row = records[path];
    const String package = info.get("package_sha256", "");
    const int first = int(info.get("first_source_mip", 0));
    const int count = int(info.get("mip_count", 0));
    const int resident = int(row.get("first_resident_asset_mip", -1));
    if (!bool(row.get("verified", false)) || !bool(row.get("resource_state_valid", false)) ||
        row.get("texture_path", "") != Variant(path) || package.length() != 64 ||
        row.get("source_package_sha256", "") != Variant(package) ||
        first < 0 || first >= 31 || resident <= first || resident >= 31 ||
        count < 1 || count > 31 || int(row.get("asset_mips", -1)) != first + count)
        return 0;
    const int level = resident - first;
    if (level >= count || int(row.get("resident_mips", 0)) != count - level ||
        int(row.get("first_view_size_x", 0)) != std::max(1, texture->get_width() >> level) ||
        int(row.get("first_view_size_y", 0)) != std::max(1, texture->get_height() >> level))
        return 0;
    return level;
}

// Bind a physical texture view so explicit and derivative-based samples share
// the same first mip. Only the instance material owns the view.
inline void bind_view(const Ref<ShaderMaterial> &material, const StringName &name, const Ref<Texture2D> &texture,
                      const Ref<Texture2D> &original, int level) {
    if (level <= 0) {
        if (texture != original)
            material->set_shader_parameter(name, original);
        return;
    }
    if (level == int(texture->get_meta("_nb_view_level", 0)))
        return;
    Ref<Image> image = original->get_image();
    if (image.is_null() || level > image->get_mipmap_count())
        return;
    Ref<Image> tail = Image::create_from_data(std::max(1, image->get_width() >> level),
        std::max(1, image->get_height() >> level), level < image->get_mipmap_count(),
        image->get_format(), image->get_data().slice(image->get_mipmap_offset(level)));
    if (tail.is_null() || tail->is_empty())
        return;
    Ref<ImageTexture> view = ImageTexture::create_from_image(tail);
    if (view.is_null())
        return;
    view->set_meta("_nb_view_source", original);
    view->set_meta("_nb_view_level", level);
    material->set_shader_parameter(name, view);
}
} // namespace godot::nbtexture
