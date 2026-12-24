#include <godot_cpp/classes/texture3d.hpp>
#include "renderer_geometry.h"
#include "decal_graph_eval.h"
#include "effect_controller.h"
#include "player_runtime_state.h"
#include "component_bounds.h"
#include "attribute_values.h"
#include "composite_renderer.h"
#include "gpu_backend.h"
#include "gpu_persistent.h"
#include "raster_buffers.h"
#include "renderer_filter.h"
#include "particle_context.h"
#include "particle_lights.h"
#include "value_evaluator.h"
#include "vm_datasets.h"
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/multi_mesh_instance3d.hpp>
#include <godot_cpp/classes/multi_mesh.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <chrono>
#include <mutex>
#include <unordered_map>

namespace godot {
namespace {
static Dictionary renderer_host_values(const Dictionary &em, const Dictionary &base_params, const Dictionary &sys_vars) {
    const Dictionary plan = em.get("plan", Dictionary());
    const Dictionary grid = plan.get("grid_stages", Dictionary());
    const Dictionary curves = grid.get("render_curves", Dictionary());
    Dictionary em_vars = em.get("variables", Dictionary());
    Dictionary em_cache = em.get("variable_cache", Dictionary());
    Dictionary sys_flat;
    Array sys_aliases;
    if (bool(em.get("_vars_from_system_only", false))) {
        Ref<NBNativeVMSystem> sys_ref = em.get("_system_ref", Variant());
        if (sys_ref.is_valid()) {
            sys_flat = sys_ref->flat_values_cached();
            sys_aliases = em.get("system_variable_aliases", Array());
        }
    }
    const bool need_merge = !sys_vars.is_empty() || !sys_flat.is_empty() || !em_vars.is_empty() ||
                            !em_cache.is_empty() || !curves.is_empty();
    Dictionary merged = need_merge ? base_params.duplicate() : base_params;
    if (!sys_vars.is_empty())
        merged.merge(sys_vars, true);
    if (!sys_flat.is_empty()) {
        merged.merge(sys_flat, true);
        for (int i = 0; i + 1 < sys_aliases.size(); i += 2) {
            const Variant &src_key = sys_aliases[i];
            if (sys_flat.has(src_key))
                merged[sys_aliases[i + 1]] = sys_flat[src_key];
        }
    }
    if (!em_vars.is_empty())
        merged.merge(em_vars, true);
    if (!em_cache.is_empty())
        merged.merge(em_cache, true);
    if (!curves.is_empty())
        merged.merge(curves, true);
    return merged;
}
void bind_emitter_material_parameters(const Array &all_emitters, const Dictionary &base_params, const Dictionary &sys_vars) {
    for (int e = 0; e < all_emitters.size(); ++e) {
        Dictionary em = all_emitters[e];
        Array em_renderers = em.get("renderers", Array());
        if (em_renderers.is_empty())
            continue;
        bool any_bindings = false;
        for (int r = 0; r < em_renderers.size(); ++r) {
            Dictionary rd = em_renderers[r];
            if (!rd.has("_cached_mat_param_bindings") || !Array(rd["_cached_mat_param_bindings"]).is_empty()) {
                any_bindings = true;
                break;
            }
        }
        if (!any_bindings)
            continue;
        Dictionary merged = renderer_host_values(em, base_params, sys_vars);
        for (int r = 0; r < em_renderers.size(); ++r)
            NBNativeRendererGeometry::bind_renderer_material_parameters(em_renderers[r], merged);
    }
}

// Stock decals cannot evaluate Niagara's material per pixel. Share quantized
// opacity/UV variants across live projectors, bounded per renderer.
Ref<Texture2D> decal_opacity_variant(Dictionary renderer, const Ref<Texture2D> &albedo,
                                    const Ref<Texture2D> &mask, const Ref<Texture2D> &distortion,
                                    const Dictionary &recipe, const Color &particle_color, double time) {
    constexpr int threshold_steps = 32;
    constexpr int rotation_steps = 24;
    constexpr int phase_steps = 8;
    constexpr int max_variants = 96;
    constexpr int texture_size = 96;
    const double softness = std::max(0.0001, double(recipe.get("softness", 0.1)));
    const double alpha = double(recipe.get("alpha_multiplier", 1.0));
    const double threshold = bool(recipe.get("dynamic_dissolve", false))
        ? particle_color.a : double(recipe.get("static_threshold", 0.0));
    const int threshold_bucket = int(std::round(std::clamp(threshold, -1.0, 1.0) * threshold_steps));
    const int rotation_bucket = int(std::round(Math::fposmod(double(particle_color.r), 1.0) * rotation_steps)) % rotation_steps;
    const double amplitude = double(recipe.get("distortion_intensity", 0.0));
    const Vector2 speed = recipe.get("distortion_speed", Vector2());
    const int phase_x = amplitude == 0.0 ? 0 : int(Math::fposmod(double(speed.x) * time, 1.0) * phase_steps);
    const int phase_y = amplitude == 0.0 ? 0 : int(Math::fposmod(double(speed.y) * time, 1.0) * phase_steps);
    const Vector4i key(threshold_bucket, rotation_bucket, phase_x, phase_y);

    if (renderer.get("decal_variant_albedo", Variant()) != Variant(albedo) ||
        renderer.get("decal_variant_mask", Variant()) != Variant(mask) ||
        renderer.get("decal_variant_distortion", Variant()) != Variant(distortion) ||
        renderer.get("decal_variant_recipe", Variant()) != Variant(recipe)) {
        renderer["decal_variant_albedo"] = albedo;
        renderer["decal_variant_mask"] = mask;
        renderer["decal_variant_distortion"] = distortion;
        renderer["decal_variant_recipe"] = recipe.duplicate();
        renderer["decal_variants"] = Dictionary();
        renderer["decal_albedo_image"] = albedo->get_image();
        renderer["decal_mask_image"] = mask->get_image();
        renderer["decal_distortion_image"] = distortion.is_valid() ? distortion->get_image() : Ref<Image>();
        for (const char *slot : {"decal_albedo_image", "decal_mask_image", "decal_distortion_image"}) {
            Ref<Image> image = renderer[slot];
            if (image.is_valid() && image->is_compressed() && image->decompress() != OK)
                renderer[slot] = Variant();
        }
    }

    Dictionary variants = renderer["decal_variants"];
    if (variants.has(key))
        return variants[key];
    Ref<Image> rgb = renderer["decal_albedo_image"], coverage = renderer["decal_mask_image"];
    Ref<Image> noise = renderer["decal_distortion_image"];
    if (rgb.is_null() || coverage.is_null() || rgb->is_empty() || coverage->is_empty())
        return albedo;

    auto sample = [](const Ref<Image> &image, const Vector2 &uv) {
        return image->get_pixel(std::clamp(int(uv.x * image->get_width()), 0, image->get_width() - 1),
                                std::clamp(int(uv.y * image->get_height()), 0, image->get_height() - 1));
    };
    const double tiling = double(recipe.get("distortion_tiling", 1.0));
    const double rotation = -6.283185307179586 * rotation_bucket / rotation_steps;
    const double cutoff = double(threshold_bucket) / threshold_steps;
    Ref<Image> output = Image::create_empty(texture_size, texture_size, false, Image::FORMAT_RGBA8);
    for (int y = 0; y < texture_size; ++y) {
        for (int x = 0; x < texture_size; ++x) {
            Vector2 uv = (Vector2(x + .5, y + .5) / texture_size - Vector2(.5, .5)).rotated(rotation) + Vector2(.5, .5);
            if (amplitude != 0.0 && noise.is_valid() && !noise->is_empty()) {
                Vector2 noise_uv = uv * tiling + Vector2(double(phase_x) / phase_steps, double(phase_y) / phase_steps);
                noise_uv = Vector2(Math::fposmod(noise_uv.x, 1.0f), Math::fposmod(noise_uv.y, 1.0f));
                const double offset = (sample(noise, noise_uv).r - .5) * amplitude;
                uv += Vector2(offset, offset);
            }
            if (uv.x < 0 || uv.x > 1 || uv.y < 0 || uv.y > 1)
                continue;
            Color pixel = sample(rgb, uv);
            const double ramp = std::clamp((double(sample(coverage, uv).r) - cutoff) / softness, 0.0, 1.0);
            pixel.a = std::clamp(alpha * ramp, 0.0, 1.0);
            output->set_pixel(x, y, pixel);
        }
    }
    const Ref<ImageTexture> texture = ImageTexture::create_from_image(output);
    if (variants.size() >= max_variants)
        variants.erase(variants.keys()[0]);
    variants[key] = texture;
    return texture;
}

// Evaluate deferred-decal recipe v2 (schema_version >= 2) into paired albedo+coverage
// and emissive projector textures with bounded per-renderer cache.
Dictionary decal_deferred_variant(Dictionary renderer, const Ref<Texture2D> &albedo,
                                  const Ref<Texture2D> &emission, const Ref<Texture2D> &mask,
                                  const Ref<Texture2D> &distortion, const Dictionary &recipe,
                                  const nbdecal::CompiledGraph &cg_graph,
                                  const Color &particle_color, double fade, double time,
                                  const Vector3 &decal_pos_ue = Vector3(),
                                  const Vector3 &decal_size_ue = Vector3(100, 100, 100),
                                  const Dictionary &live_params = Dictionary(),
                                  const Transform3D &projector_world_godot = Transform3D(),
                                  const Vector3 &projector_size_godot = Vector3(1, 1, 1),
                                  int target_texture_size = 96,
                                  const Dictionary &receiver_plane = Dictionary(),
                                  PhysicsDirectSpaceState3D *phys_space = nullptr,
                                  uint32_t phys_collision_mask = 0xffffffffu,
                                  bool has_camera = false,
                                  const Vector3 &camera_world_pos = Vector3(),
                                  const Vector3 &camera_forward = Vector3(0, 0, -1)) {
    if (String(recipe.get("type", "")) == "deferred_decal_graph") {
        // Niagara sets the proxy's one-second fade-out from the particle
        // binding. FDeferredDecalProxy retains its default fade-in from
        // world time zero. DecalRenderingShared bypasses both at time zero.
        // Compute this before selecting a cached variant, even without a Time node.
        if (cg_graph.uses_fade && recipe.has("projector_contract"))
            fade = time == 0.0 ? 1.0 : std::clamp(std::min(time, fade), 0.0, 1.0);
        constexpr int max_variants = 96;
        constexpr int cache_texels = max_variants * 192 * 192;
        const int texture_size = std::clamp(
            recipe.has("texture_size") ? int(recipe["texture_size"]) : target_texture_size, 32, 512);

        const bool surface_dependent = cg_graph.uses_receiver_surface;
        const bool has_explicit_plane = receiver_plane.has("origin") && receiver_plane.has("normal");
        const Vector3 proj_dir_godot = -projector_world_godot.basis.get_column(1).normalized();
        // Shoot physics rays from the camera-facing side of the projector box (or top-down when no camera)
        // so we hit the visible receiver face (matching deferred G-Buffer), not the underside of a floor slab.
        Vector3 ray_dir_godot = proj_dir_godot;
        if (has_camera) {
            if ((camera_world_pos - projector_world_godot.origin).dot(ray_dir_godot) > 0.0f)
                ray_dir_godot = -ray_dir_godot;
        } else if (ray_dir_godot.y > 0.0f) {
            ray_dir_godot = -ray_dir_godot;
        }
        const float half_depth = std::max(0.005f, projector_size_godot.y * 0.5f);

        // Probe physics space (9-point 3x3 grid across projector footprint) so bent two-box seams
        // and any movement of only the second receiver surface reliably invalidate the cache.
        bool use_physics_per_texel = false;
        String phys_probe_sig;
        Ref<PhysicsRayQueryParameters3D> probe_rq;
        if (surface_dependent && !has_explicit_plane && phys_space != nullptr) {
            probe_rq = PhysicsRayQueryParameters3D::create(Vector3(), Vector3(), phys_collision_mask);
            if (probe_rq.is_valid()) {
                static const float kProbes[9][2] = {
                    {0.0f, 0.0f}, {-0.4f, -0.4f}, {0.0f, -0.4f}, {0.4f, -0.4f},
                    {-0.4f, 0.0f}, {0.4f, 0.0f}, {-0.4f, 0.4f}, {0.0f, 0.4f}, {0.4f, 0.4f}
                };
                for (int pi = 0; pi < 9; ++pi) {
                    Vector3 lp(kProbes[pi][0] * projector_size_godot.x, 0.0f, kProbes[pi][1] * projector_size_godot.z);
                    Vector3 wp = projector_world_godot.xform(lp);
                    probe_rq->set_from(wp - ray_dir_godot * half_depth);
                    probe_rq->set_to(wp + ray_dir_godot * half_depth);
                    Dictionary hit = phys_space->intersect_ray(probe_rq);
                    if (hit.has("position") && hit.has("normal")) {
                        use_physics_per_texel = true;
                        Vector3 hp = hit["position"];
                        Vector3 hn = hit["normal"];
                        phys_probe_sig += String::num_int64(int64_t(std::llround(hp.x * 100.0))) + "," +
                                          String::num_int64(int64_t(std::llround(hp.y * 100.0))) + "," +
                                          String::num_int64(int64_t(std::llround(hp.z * 100.0))) + "," +
                                          String::num_int64(int64_t(std::llround(hn.x * 100.0))) + "," +
                                          String::num_int64(int64_t(std::llround(hn.y * 100.0))) + "," +
                                          String::num_int64(int64_t(std::llround(hn.z * 100.0))) + ";";
                    } else {
                        phys_probe_sig += "M;";
                    }
                }
            }
        }

        String key;
        {
            const int time_bucket = cg_graph.uses_time ? int(std::llround(time * 60.0)) : 0;
            const int fade_b = int(std::llround(std::clamp(fade, 0.0, 1.0) * 255.0));
            const int cr = int(std::llround(double(particle_color.r) * 255.0));
            const int cg = int(std::llround(double(particle_color.g) * 255.0));
            const int cb = int(std::llround(double(particle_color.b) * 255.0));
            const int ca = int(std::llround(double(particle_color.a) * 255.0));
            const int sx_b = int(std::llround(decal_size_ue.x));
            const int sy_b = int(std::llround(decal_size_ue.y));
            const int sz_b = int(std::llround(decal_size_ue.z));
            key = String::num_int64(texture_size) + ":" + String::num_int64(time_bucket) + ":" +
                  String::num_int64(fade_b) + ":" + String::num_int64(cr) + ":" + String::num_int64(cg) + ":" +
                  String::num_int64(cb) + ":" + String::num_int64(ca) + ":" + String::num_int64(sx_b) + ":" +
                  String::num_int64(sy_b) + ":" + String::num_int64(sz_b);
            if (!live_params.is_empty())
                key += ":" + Variant(live_params).stringify().sha256_text().left(16);
            if (!cg_graph.texture_signature.is_empty())
                key += ":T:" + cg_graph.texture_signature;
            if (surface_dependent) {
                const Vector3 &po = projector_world_godot.origin;
                const Vector3 bx = projector_world_godot.basis.get_column(0);
                const Vector3 by = projector_world_godot.basis.get_column(1);
                key += ":S:" + String::num_int64(int64_t(std::llround(po.x * 1000.0))) + "," +
                       String::num_int64(int64_t(std::llround(po.y * 1000.0))) + "," +
                       String::num_int64(int64_t(std::llround(po.z * 1000.0))) + ":" +
                       String::num_int64(int64_t(std::llround(bx.x * 1000.0))) + "," +
                       String::num_int64(int64_t(std::llround(bx.y * 1000.0))) + "," +
                       String::num_int64(int64_t(std::llround(by.y * 1000.0))) + ":" +
                       (has_explicit_plane ? Variant(receiver_plane).stringify().sha256_text().left(12)
                                           : phys_probe_sig.sha256_text().left(12));
                if (has_camera && cg_graph.uses_camera_depth) {
                    key += ":C:" + String::num_int64(int64_t(std::llround(camera_world_pos.x * 100.0))) + "," +
                           String::num_int64(int64_t(std::llround(camera_world_pos.y * 100.0))) + "," +
                           String::num_int64(int64_t(std::llround(camera_world_pos.z * 100.0))) + ":" +
                           String::num_int64(int64_t(std::llround(camera_forward.x * 1000.0))) + "," +
                           String::num_int64(int64_t(std::llround(camera_forward.y * 1000.0))) + "," +
                           String::num_int64(int64_t(std::llround(camera_forward.z * 1000.0)));
                }
            }

            if (renderer.get("decal_v2_graph_sha", Variant()) != recipe.get("graph_sha256", Variant()) ||
                renderer.get("decal_v2_source_mat", Variant()) != recipe.get("source_material", Variant())) {
                renderer["decal_v2_graph_sha"] = recipe.get("graph_sha256", "");
                renderer["decal_v2_source_mat"] = recipe.get("source_material", "");
                renderer["decal_v2_variants"] = Dictionary();
            }
            Dictionary variants = renderer["decal_v2_variants"];
            if (variants.has(key))
                return variants[key];
        }

        nbdecal::CompiledGraph::EvalCtx eval(cg_graph);
        eval.decal_color = particle_color;
        eval.decal_fade = float(fade);
        eval.sim_time = float(time);
        eval.decal_pos_ue = decal_pos_ue;
        eval.decal_size_ue = decal_size_ue;

        const Vector3 plane_origin = has_explicit_plane ? Vector3(receiver_plane["origin"]) : Vector3();
        const Vector3 plane_normal = has_explicit_plane ? Vector3(receiver_plane["normal"]).normalized() : Vector3(0, 1, 0);
        const Vector3 col_y_godot = projector_world_godot.basis.get_column(1).normalized();
        // A floor receiver faces upward even when the decal projector sits below the floor and projects upward.
        const Vector3 default_norm_godot = col_y_godot.y < 0.0f ? -col_y_godot : col_y_godot;

        bool base_disabled = false;
        bool emis_disabled = false;
        bool emis_additive = false;
        bool emis_src_uses_alpha = true;
        String base_src_factor = "src_alpha";
        String base_dst_factor = "one_minus_src_alpha";
        String emis_src_factor = "src_alpha";
        String emis_dst_factor = "one";
        {
            Variant bv = cg_graph.blend_by_output.get("MP_BaseColor", Variant());
            if (bv.get_type() == Variant::DICTIONARY) {
                Dictionary bd = bv;
                if (bd.has("active") && !bool(bd["active"]))
                    base_disabled = true;
                Dictionary eq = bd.get("equation", Dictionary());
                if (eq.has("source_rgb_factor"))
                    base_src_factor = String(eq["source_rgb_factor"]).to_lower();
                if (eq.has("destination_rgb_factor"))
                    base_dst_factor = String(eq["destination_rgb_factor"]).to_lower();
                if (base_src_factor == "zero" && (base_dst_factor == "one" || base_dst_factor == "dst_color"))
                    base_disabled = true;
            } else if (bv.get_type() == Variant::STRING) {
                String bs = String(bv).to_lower();
                base_disabled = (bs == "none" || bs == "disabled");
            }
            Variant ev = cg_graph.blend_by_output.get("MP_EmissiveColor", Variant());
            if (ev.get_type() == Variant::DICTIONARY) {
                Dictionary ed = ev;
                if (ed.has("active") && !bool(ed["active"]))
                    emis_disabled = true;
                Dictionary eq = ed.get("equation", Dictionary());
                if (eq.has("source_rgb_factor"))
                    emis_src_factor = String(eq["source_rgb_factor"]).to_lower();
                if (eq.has("destination_rgb_factor"))
                    emis_dst_factor = String(eq["destination_rgb_factor"]).to_lower();
                if (emis_src_factor == "zero" && emis_dst_factor == "one")
                    emis_disabled = true;
                if (emis_dst_factor == "one")
                    emis_additive = true;
                if (emis_src_factor == "one")
                    emis_src_uses_alpha = false;
            } else if (ev.get_type() == Variant::STRING) {
                String es = String(ev).to_lower();
                if (es == "none" || es == "disabled") {
                    emis_disabled = true;
                } else if (es == "premultiplied") {
                    emis_additive = true;
                    emis_src_factor = "one";
                    emis_src_uses_alpha = false;
                } else if (es == "additive" || es == "add") {
                    emis_additive = true;
                }
            }
        }
        const float cov_cutoff = cg_graph.coverage_cutoff;
        const float fade_mult = cg_graph.uses_fade ? 1.0f : std::clamp(float(fade), 0.0f, 1.0f);

        const int n_px = texture_size * texture_size;
        std::vector<float> base_buf(size_t(n_px) * 4, 0.0f);
        std::vector<float> emis_buf(size_t(n_px) * 4, 0.0f);
        PackedByteArray orm_bytes;
        uint8_t *orm_out = nullptr;
        if (cg_graph.pin_roughness.node >= 0 || cg_graph.pin_metallic.node >= 0) {
            orm_bytes.resize(n_px * 4);
            orm_bytes.fill(0);
            orm_out = orm_bytes.ptrw();
        }
        float peak_emis = 0.0f;
        Dictionary sample_trace;
        bool has_active_trace = false;
        const int mid_xy = texture_size / 2;
        for (int y = 0; y < texture_size; ++y) {
            for (int x = 0; x < texture_size; ++x) {
                const float u_cur = (float(x) + 0.5f) / float(texture_size);
                const float v_cur = (float(y) + 0.5f) / float(texture_size);
                if (surface_dependent) {
                    Vector3 local_pt((u_cur - 0.5f) * projector_size_godot.x, 0.0f,
                                     (v_cur - 0.5f) * projector_size_godot.z);
                    Vector3 world_pt = projector_world_godot.xform(local_pt);
                    Vector3 world_n = default_norm_godot;
                    bool in_box = true;
                    if (has_explicit_plane) {
                        const float denom = plane_normal.dot(proj_dir_godot);
                        if (std::abs(denom) > 1e-5f) {
                            const float t_hit = plane_normal.dot(plane_origin - world_pt) / denom;
                            if (std::abs(t_hit) <= half_depth) {
                                world_pt = world_pt + proj_dir_godot * t_hit;
                                world_n = plane_normal;
                            } else {
                                in_box = false;
                            }
                        } else {
                            in_box = false;
                        }
                    } else if (use_physics_per_texel && probe_rq.is_valid()) {
                        // Per-texel raycast against actual receiver geometry (handles bent two-box seams & tilted boxes).
                        probe_rq->set_from(world_pt - ray_dir_godot * half_depth);
                        probe_rq->set_to(world_pt + ray_dir_godot * half_depth);
                        Dictionary hit = phys_space->intersect_ray(probe_rq);
                        if (hit.has("position") && hit.has("normal")) {
                            world_pt = hit["position"];
                            world_n = Vector3(hit["normal"]).normalized();
                        } else {
                            in_box = false;
                        }
                    }
                    if (!in_box)
                        continue;
                    // View-space receiver depth in UE cm: dot(P - C, camera_forward) * 100.0.
                    const float depth_cm =
                        has_camera ? std::max(0.0f, (world_pt - camera_world_pos).dot(camera_forward) * 100.0f) : -1.0f;
                    if (!eval.set_receiver_fragment(world_pt, world_n, projector_world_godot, projector_size_godot, depth_cm))
                        continue;
                } else {
                    eval.set_projected_uv(u_cur, v_cur);
                    eval.has_receiver_sample = false;
                }
                ++eval.cur_stamp;
                nbdecal::Val op = eval.eval_pin(cg_graph.pin_opac, nbdecal::Val::s(1.0f));
                const float raw_a = std::clamp(op.get(0), 0.0f, 1.0f);
                const float final_a = (raw_a > cov_cutoff) ? (raw_a * fade_mult) : 0.0f;
                nbdecal::Val bc = eval.eval_pin(cg_graph.pin_base, nbdecal::Val::v3(0.0f, 0.0f, 0.0f));
                nbdecal::Val em = eval.eval_pin(cg_graph.pin_emis, nbdecal::Val::v3(0.0f, 0.0f, 0.0f));
                size_t off = size_t(y * texture_size + x) * 4;
                if (orm_out) {
                    // DBuffer C carries linear material data. Godot applies
                    // coverage using the projected albedo's alpha.
                    auto unorm = [](float f) { return uint8_t(std::lround(std::clamp(f, 0.0f, 1.0f) * 255.0f)); };
                    orm_out[off] = 255;
                    orm_out[off + 1] = unorm(eval.eval_pin(cg_graph.pin_roughness, nbdecal::Val::s(0.5f)).get(0));
                    orm_out[off + 2] = unorm(eval.eval_pin(cg_graph.pin_metallic, nbdecal::Val::s(0.0f)).get(0));
                    orm_out[off + 3] = 255;
                }
                const float br = base_disabled ? 0.0f : std::max(0.0f, bc.get(0));
                const float bg = base_disabled ? 0.0f : std::max(0.0f, bc.get(1));
                const float bb = base_disabled ? 0.0f : std::max(0.0f, bc.get(2));
                base_buf[off + 0] = br;
                base_buf[off + 1] = bg;
                base_buf[off + 2] = bb;
                const float raw_er = emis_disabled ? 0.0f : std::max(0.0f, em.get(0));
                const float raw_eg = emis_disabled ? 0.0f : std::max(0.0f, em.get(1));
                const float raw_eb = emis_disabled ? 0.0f : std::max(0.0f, em.get(2));
                float er = raw_er;
                float eg = raw_eg;
                float eb = raw_eb;
                const bool has_raw_emis = (raw_er > 1e-5f || raw_eg > 1e-5f || raw_eb > 1e-5f);
                const bool backend_applies_emis_alpha = bool(recipe.get("backend_applies_emission_alpha", false));
                // Restore UE per-branch Csrc * Fs + Cdst * Fd: Godot's Decal node adds texture_emission
                // directly without multiplying by albedo alpha, so src_alpha emissive branches must be
                // weighted by final_a (opacity * fade) while src_one branches apply fade_mult only.
                // When backend_applies_emis_alpha is true on a src_alpha branch, do NOT pre-multiply
                // by final_a or fade_mult because the backend multiplies by out_cov (= raw_a * fade_mult).
                if (emis_src_uses_alpha) {
                    if (!backend_applies_emis_alpha) {
                        er *= final_a;
                        eg *= final_a;
                        eb *= final_a;
                    }
                } else {
                    er *= fade_mult;
                    eg *= fade_mult;
                    eb *= fade_mult;
                }
                const bool has_emis = (er > 1e-5f || eg > 1e-5f || eb > 1e-5f);
                // Keep coverage cutoff separate from emission: for src_one additive emission with unconnected
                // opacity, preserve coverage while keeping albedo_mix=0 so base color does not overwrite.
                const float out_cov =
                    (final_a > 0.0f) ? final_a : ((!emis_src_uses_alpha && has_raw_emis && cg_graph.pin_opac.node < 0) ? fade_mult : 0.0f);
                base_buf[off + 3] = out_cov;
                emis_buf[off + 0] = er;
                emis_buf[off + 1] = eg;
                emis_buf[off + 2] = eb;
                emis_buf[off + 3] = out_cov;
                if (out_cov > 0.0f || (emis_additive && has_emis))
                    peak_emis = std::max({peak_emis, er, eg, eb});
                if ((x == mid_xy && y == mid_xy) || (!has_active_trace && (out_cov > 0.0f || has_emis))) {
                    Dictionary s;
                    s["uv"] = Vector2(eval.u, eval.v);
                    s["signed_depth_cm"] = double(eval.receiver_local_depth_cm);
                    s["camera_depth_cm"] = eval.has_camera_depth ? Variant(double(eval.receiver_camera_depth_cm)) : Variant("unmeasured");
                    s["camera_depth_measured"] = eval.has_camera_depth;
                    s["camera_depth_unmeasured"] = eval.camera_depth_unmeasured;
                    s["opacity_before_fade"] = double(raw_a);
                    s["fade"] = double(fade_mult);
                    s["final_alpha"] = double(final_a);
                    s["out_coverage"] = double(out_cov);
                    s["base_linear"] = Vector3(br, bg, bb);
                    s["albedo_buf_rgba"] = Vector4(br, bg, bb, out_cov);
                    s["raw_emissive_linear"] = Vector3(raw_er, raw_eg, raw_eb);
                    s["emissive_linear"] = Vector3(er, eg, eb);
                    s["emis_buf_rgba"] = Vector4(er, eg, eb, out_cov);
                    s["emis_src_factor"] = emis_src_factor;
                    s["emis_dst_factor"] = emis_dst_factor;
                    s["base_src_factor"] = base_src_factor;
                    s["base_dst_factor"] = base_dst_factor;
                    s["backend_applies_emis_alpha"] = backend_applies_emis_alpha;
                    if (x == mid_xy && y == mid_xy)
                        sample_trace["center"] = s;
                    if (!has_active_trace && (out_cov > 0.0f || has_emis)) {
                        sample_trace["first_active"] = s;
                        has_active_trace = true;
                    }
                }
            }
        }
        auto lin_to_srgb_u8 = [](float x) -> uint8_t {
            float c = std::clamp(x, 0.0f, 1.0f);
            float s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
            return uint8_t(std::clamp(int(std::round(s * 255.0f)), 0, 255));
        };
        PackedByteArray albedo_bytes;
        albedo_bytes.resize(n_px * 4);
        uint8_t *adst = albedo_bytes.ptrw();
        for (int i = 0; i < n_px; ++i) {
            size_t off = size_t(i) * 4;
            adst[off + 0] = lin_to_srgb_u8(base_buf[off + 0]);
            adst[off + 1] = lin_to_srgb_u8(base_buf[off + 1]);
            adst[off + 2] = lin_to_srgb_u8(base_buf[off + 2]);
            adst[off + 3] = uint8_t(std::clamp(int(std::round(base_buf[off + 3] * 255.0f)), 0, 255));
        }
        Ref<Image> out_albedo = Image::create_from_data(texture_size, texture_size, false, Image::FORMAT_RGBA8, albedo_bytes);
        Ref<ImageTexture> em_tex;
        double em_energy = 0.0;
        if (peak_emis > 1e-5f) {
            const float scale = std::max(1.0f, peak_emis);
            const float inv_scale = 1.0f / scale;
            PackedByteArray emis_bytes;
            emis_bytes.resize(n_px * 4);
            uint8_t *edst = emis_bytes.ptrw();
            for (int i = 0; i < n_px; ++i) {
                size_t off = size_t(i) * 4;
                edst[off + 0] = lin_to_srgb_u8(emis_buf[off + 0] * inv_scale);
                edst[off + 1] = lin_to_srgb_u8(emis_buf[off + 1] * inv_scale);
                edst[off + 2] = lin_to_srgb_u8(emis_buf[off + 2] * inv_scale);
                edst[off + 3] = uint8_t(std::clamp(int(std::round(emis_buf[off + 3] * 255.0f)), 0, 255));
            }
            Ref<Image> out_em = Image::create_from_data(texture_size, texture_size, false, Image::FORMAT_RGBA8, emis_bytes);
            em_tex = ImageTexture::create_from_image(out_em);
            em_energy = double(scale);
        }
        Dictionary result;
        result["albedo"] = ImageTexture::create_from_image(out_albedo);
        if (orm_out) {
            Ref<Image> out_orm = Image::create_from_data(texture_size, texture_size, false, Image::FORMAT_RGBA8, orm_bytes);
            result["orm"] = ImageTexture::create_from_image(out_orm);
        }
        result["emission"] = em_tex.is_valid() ? Variant(em_tex) : Variant();
        result["emission_energy"] = em_energy;
        result["albedo_mix"] = (!base_disabled && cg_graph.pin_base.node >= 0) ? 1.0 : 0.0;
        result["fade_baked"] = true;
        sample_trace["emission_energy"] = em_energy;
        sample_trace["base_disabled"] = base_disabled;
        sample_trace["emis_disabled"] = emis_disabled;
        sample_trace["emis_src_uses_alpha"] = emis_src_uses_alpha;
        result["sample_trace"] = sample_trace;
        {
            Dictionary variants = renderer["decal_v2_variants"];
            // Keep the same total texel budget when a close view needs
            // a larger projection. Cached sizes may differ as the camera moves.
            const Array keys = variants.keys();
            int remaining = cache_texels - texture_size * texture_size;
            for (int i = keys.size() - 1; i >= 0; --i) {
                const int side = Dictionary(variants[keys[i]]).get("bake_size", 192);
                remaining -= side * side;
                if (remaining < 0 || i <= keys.size() - max_variants)
                    variants.erase(keys[i]);
            }
            result["bake_size"] = texture_size;
            variants[key] = result;
        }
        return result;
    }
    constexpr int threshold_steps = 32;
    constexpr int rotation_steps = 24;
    constexpr int phase_steps = 8;
    constexpr int fade_steps = 16;
    constexpr int max_variants = 96;
    const int texture_size = std::clamp(int(recipe.get("texture_size", 128)), 32, 256);
    const double softness = std::max(0.0001, double(recipe.get("softness", 0.1)));
    const double alpha_mult = double(recipe.get("alpha_multiplier", 1.0));
    const bool rot_from_red = bool(recipe.get("rotation_from_red", false));
    const bool dynamic_dissolve = bool(recipe.get("dynamic_dissolve", false));
    const bool bake_fade = bool(recipe.get("bake_fade", true));
    const bool use_color_tint = bool(recipe.get("use_particle_color", !rot_from_red));
    const double threshold = dynamic_dissolve ? double(particle_color.a)
                                              : double(recipe.get("static_threshold", 0.0));
    const int threshold_bucket = int(std::round(std::clamp(threshold, -1.0, 1.0) * threshold_steps));
    const int rotation_bucket = rot_from_red
        ? int(std::round(Math::fposmod(double(particle_color.r), 1.0) * rotation_steps)) % rotation_steps
        : 0;
    const double amplitude = double(recipe.get("distortion_intensity", 0.0));
    const Vector2 speed = recipe.get("distortion_speed", Vector2());
    const int phase_x = amplitude == 0.0 ? 0 : int(Math::fposmod(double(speed.x) * time, 1.0) * phase_steps);
    const int phase_y = amplitude == 0.0 ? 0 : int(Math::fposmod(double(speed.y) * time, 1.0) * phase_steps);
    const int fade_bucket = bake_fade ? int(std::round(std::clamp(fade, 0.0, 1.0) * fade_steps)) : fade_steps;
    const int tint_r = use_color_tint ? int(std::round(std::clamp(double(particle_color.r), 0.0, 1.0) * 16.0)) : 16;
    const int tint_g = use_color_tint ? int(std::round(std::clamp(double(particle_color.g), 0.0, 1.0) * 16.0)) : 16;
    const int tint_b = use_color_tint ? int(std::round(std::clamp(double(particle_color.b), 0.0, 1.0) * 16.0)) : 16;
    const String key = String::num_int64(threshold_bucket) + ":" + String::num_int64(rotation_bucket) + ":" +
                       String::num_int64(phase_x) + ":" + String::num_int64(phase_y) + ":" +
                       String::num_int64(fade_bucket) + ":" + String::num_int64(tint_r) + ":" +
                       String::num_int64(tint_g) + ":" + String::num_int64(tint_b);

    if (renderer.get("decal_v2_albedo", Variant()) != Variant(albedo) ||
        renderer.get("decal_v2_emission", Variant()) != Variant(emission) ||
        renderer.get("decal_v2_mask", Variant()) != Variant(mask) ||
        renderer.get("decal_v2_distortion", Variant()) != Variant(distortion) ||
        renderer.get("decal_v2_recipe", Variant()) != Variant(recipe)) {
        renderer["decal_v2_albedo"] = albedo;
        renderer["decal_v2_emission"] = emission;
        renderer["decal_v2_mask"] = mask;
        renderer["decal_v2_distortion"] = distortion;
        renderer["decal_v2_recipe"] = recipe.duplicate();
        renderer["decal_v2_variants"] = Dictionary();
        renderer["decal_v2_albedo_image"] = albedo.is_valid() ? albedo->get_image() : Ref<Image>();
        renderer["decal_v2_emission_image"] = emission.is_valid() ? emission->get_image() : Ref<Image>();
        renderer["decal_v2_mask_image"] = mask.is_valid() ? mask->get_image() : Ref<Image>();
        renderer["decal_v2_distortion_image"] = distortion.is_valid() ? distortion->get_image() : Ref<Image>();
        for (const char *slot : {"decal_v2_albedo_image", "decal_v2_emission_image",
                                 "decal_v2_mask_image", "decal_v2_distortion_image"}) {
            Ref<Image> image = renderer[slot];
            if (image.is_valid() && image->is_compressed() && image->decompress() != OK)
                renderer[slot] = Variant();
        }
    }

    Dictionary variants = renderer["decal_v2_variants"];
    if (variants.has(key))
        return variants[key];

    Ref<Image> rgb = renderer["decal_v2_albedo_image"];
    Ref<Image> em_img = renderer["decal_v2_emission_image"];
    Ref<Image> coverage = renderer["decal_v2_mask_image"];
    Ref<Image> noise = renderer["decal_v2_distortion_image"];

    auto sample = [](const Ref<Image> &image, const Vector2 &uv) {
        return image->get_pixel(std::clamp(int(uv.x * image->get_width()), 0, image->get_width() - 1),
                                std::clamp(int(uv.y * image->get_height()), 0, image->get_height() - 1));
    };
    const double tiling = double(recipe.get("distortion_tiling", 1.0));
    const double rotation = -6.283185307179586 * rotation_bucket / rotation_steps;
    const double cutoff = double(threshold_bucket) / threshold_steps;
    const double eff_fade = bake_fade ? (double(fade_bucket) / fade_steps) : 1.0;
    const Color albedo_tint = NBNativeValues::color(recipe.get("albedo_color", Color(1, 1, 1, 1)));
    const Color emissive_tint = NBNativeValues::color(recipe.get("emissive_color", Color(0, 0, 0, 1)));
    const double base_energy = std::max(0.0, double(recipe.get("emission_energy", 1.0)));
    const bool has_emissive = (em_img.is_valid() && !em_img->is_empty()) ||
                              (emissive_tint.r > 0.0f || emissive_tint.g > 0.0f || emissive_tint.b > 0.0f);
    const Color p_tint = use_color_tint
        ? Color(float(tint_r) / 16.0f, float(tint_g) / 16.0f, float(tint_b) / 16.0f, 1.0f)
        : Color(1, 1, 1, 1);

    Ref<Image> out_albedo = Image::create_empty(texture_size, texture_size, false, Image::FORMAT_RGBA8);
    Ref<Image> out_emissive = has_emissive
        ? Image::create_empty(texture_size, texture_size, false, Image::FORMAT_RGBA8)
        : Ref<Image>();

    double peak_emissive = 1.0;
    if (has_emissive) {
        peak_emissive = std::max({1.0, double(emissive_tint.r) * double(p_tint.r),
                                  double(emissive_tint.g) * double(p_tint.g),
                                  double(emissive_tint.b) * double(p_tint.b)});
    }
    const double inv_peak = 1.0 / peak_emissive;

    for (int y = 0; y < texture_size; ++y) {
        for (int x = 0; x < texture_size; ++x) {
            Vector2 uv = (Vector2(x + 0.5, y + 0.5) / texture_size - Vector2(0.5, 0.5)).rotated(rotation) + Vector2(0.5, 0.5);
            if (amplitude != 0.0 && noise.is_valid() && !noise->is_empty()) {
                Vector2 noise_uv = uv * tiling + Vector2(double(phase_x) / phase_steps, double(phase_y) / phase_steps);
                noise_uv = Vector2(Math::fposmod(noise_uv.x, 1.0f), Math::fposmod(noise_uv.y, 1.0f));
                const double offset = (sample(noise, noise_uv).r - 0.5) * amplitude;
                uv += Vector2(offset, offset);
            }
            if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0)
                continue;
            Color base = (rgb.is_valid() && !rgb->is_empty()) ? sample(rgb, uv) : Color(1, 1, 1, 1);
            double cov = (coverage.is_valid() && !coverage->is_empty()) ? double(sample(coverage, uv).r) : double(base.a);
            if (dynamic_dissolve || cutoff > 0.0)
                cov = std::clamp((cov - cutoff) / softness, 0.0, 1.0);
            const double out_a = std::clamp(cov * alpha_mult * eff_fade, 0.0, 1.0);
            Color px(
                std::clamp(double(base.r) * double(albedo_tint.r) * double(p_tint.r), 0.0, 1.0),
                std::clamp(double(base.g) * double(albedo_tint.g) * double(p_tint.g), 0.0, 1.0),
                std::clamp(double(base.b) * double(albedo_tint.b) * double(p_tint.b), 0.0, 1.0),
                out_a);
            out_albedo->set_pixel(x, y, px);
            if (out_emissive.is_valid()) {
                Color em = (em_img.is_valid() && !em_img->is_empty()) ? sample(em_img, uv) : Color(1, 1, 1, 1);
                Color em_px(
                    std::clamp(double(em.r) * double(emissive_tint.r) * double(p_tint.r) * inv_peak * out_a, 0.0, 1.0),
                    std::clamp(double(em.g) * double(emissive_tint.g) * double(p_tint.g) * inv_peak * out_a, 0.0, 1.0),
                    std::clamp(double(em.b) * double(emissive_tint.b) * double(p_tint.b) * inv_peak * out_a, 0.0, 1.0),
                    out_a);
                out_emissive->set_pixel(x, y, em_px);
            }
        }
    }
    Dictionary result;
    result["albedo"] = ImageTexture::create_from_image(out_albedo);
    result["emission"] = out_emissive.is_valid() ? Variant(ImageTexture::create_from_image(out_emissive)) : Variant();
    result["emission_energy"] = base_energy * peak_emissive;
    result["fade_baked"] = bake_fade;
    if (variants.size() >= max_variants)
        variants.erase(variants.keys()[0]);
    variants[key] = result;
    return result;
}

struct DecalBindings {
    String position, orientation, size, color, fade, visible, tag, sort_order;
    explicit DecalBindings(const Ref<Resource> &source) {
        auto binding = [&source](const String &property, const String &fallback) {
            return NBNativeRendererFilter::binding_reference(source, property, property + String("Binding"), fallback);
        };
        position = binding("Position", "Particles.Position");
        orientation = binding("DecalOrientation", "Particles.DecalOrientation");
        size = binding("DecalSize", "Particles.DecalSize");
        color = binding("DecalColor", "Particles.Color");
        fade = binding("DecalFade", "Particles.DecalFade");
        visible = binding("DecalVisible", "Particles.DecalVisible");
        tag = binding("RendererVisibilityTag", "Particles.VisibilityTag");
        sort_order = binding("DecalSortOrder", "Particles.DecalSortOrder");
    }
};

Variant decal_bound_value(const Dictionary &particle, const Dictionary &parameters, const Dictionary &builtins,
                          const String &name, const Variant &fallback = Variant()) {
    Variant value = NBNativeRendererFilter::host(name) ? parameters.get(name, Variant())
        : NBNativeRendererViews::read_particle(particle, name, builtins);
    return value.get_type() == Variant::NIL ? fallback : value;
}

void clear_decal(Node3D *decal) {
    decal->hide();
    decal->set("texture_albedo", Variant());
    decal->set("texture_normal", Variant());
    decal->set("texture_orm", Variant());
    decal->set("texture_emission", Variant());
    decal->set("emission_energy", 1.0);
}

int standalone_facing_int(NBFacingMode mode) {
    switch (mode) {
        case NBFacingMode::Camera: return 0;
        case NBFacingMode::Plane: return 1;
        case NBFacingMode::Custom: return 2;
        case NBFacingMode::Position: return 3;
        case NBFacingMode::DistanceBlend: return 4;
        default: return 0;
    }
}
int standalone_align_int(NBAlignmentMode mode) {
    switch (mode) {
        case NBAlignmentMode::Unaligned: return 0;
        case NBAlignmentMode::Velocity: return 1;
        case NBAlignmentMode::Custom: return 2;
        default: return 0;
    }
}
int standalone_gpu_sort_mode(const Ref<Resource> &source) {
    String mode = NBNativeValues::enum_name(NBNativeRendererFilter::input(source, "SortMode", "None"));
    if (mode == "None") return 0;
    if (mode == "ViewDepth") return 1;
    if (mode == "ViewDistance") return 2;
    return -1;
}
Ref<Shader> make_standalone_gpu_sprite_shader(int blend_mode, bool no_depth_test) {
    String blend_tok = "blend_mix";
    if (blend_mode == BaseMaterial3D::BLEND_MODE_ADD)
        blend_tok = "blend_add";
    else if (blend_mode == BaseMaterial3D::BLEND_MODE_PREMULT_ALPHA)
        blend_tok = "blend_premul_alpha";
    String depth_tok = no_depth_test ? ", depth_test_disabled" : "";
    String code =
        "shader_type spatial;\n"
        "render_mode unshaded, cull_disabled, depth_draw_never, " + blend_tok + depth_tok + ";\n"
        "uniform sampler2D nb_particle_attributes : filter_nearest, repeat_disable;\n"
        "uniform bool nb_particle_attributes_enabled = true;\n"
        "uniform int nb_particle_attribute_stride = 11;\n"
        "uniform bool nb_gpu_quad_active = false;\n"
        "uniform int nb_gpu_quad_stride = 11;\n"
        "uniform float simulation_time = 0.0;\n"
        "uniform vec4 nb_albedo_color : source_color = vec4(1.0);\n"
        "uniform bool nb_use_vertex_color = true;\n"
        "uniform bool nb_srgb_vertex_color = false;\n"
        "uniform bool nb_use_albedo_tex = false;\n"
        "uniform sampler2D nb_albedo_tex : source_color, filter_linear_mipmap, repeat_enable;\n"
        "varying vec4 v_color;\n"
        "void vertex() {\n"
        "    int nb_attr_idx = int(CUSTOM1.y);\n"
        "    v_color = vec4(0.0);\n"
        "    if (nb_gpu_quad_active) {\n"
        "        int nb_w = max(textureSize(nb_particle_attributes, 0).x, 1);\n"
        "        int nb_total = int(texelFetch(nb_particle_attributes, ivec2(0, 0), 0).x + 0.5);\n"
        "        if (nb_attr_idx >= nb_total) {\n"
        "            VERTEX = vec3(0.0);\n"
        "        } else {\n"
        "            int nb_base = (nb_attr_idx + 1) * max(nb_gpu_quad_stride, 1);\n"
        "            vec4 nb_p0 = texelFetch(nb_particle_attributes, ivec2(nb_base % nb_w, nb_base / nb_w), 0);\n"
        "            v_color = texelFetch(nb_particle_attributes, ivec2((nb_base + 4) % nb_w, (nb_base + 4) / nb_w), 0);\n"
        "            vec4 nb_c0 = texelFetch(nb_particle_attributes, ivec2((nb_base + 5) % nb_w, (nb_base + 5) / nb_w), 0);\n"
        "            vec4 nb_c1 = texelFetch(nb_particle_attributes, ivec2((nb_base + 6) % nb_w, (nb_base + 6) / nb_w), 0);\n"
        "            vec4 nb_c2 = texelFetch(nb_particle_attributes, ivec2((nb_base + 7) % nb_w, (nb_base + 7) / nb_w), 0);\n"
        "            vec4 nb_or = texelFetch(nb_particle_attributes, ivec2((nb_base + 8) % nb_w, (nb_base + 8) / nb_w), 0);\n"
        "            VERTEX = nb_c0.xyz * VERTEX.x + nb_c1.xyz * VERTEX.y + nb_c2.xyz * VERTEX.z + nb_or.xyz;\n"
        "            UV = (UV - vec2(0.5)) * nb_p0.zw + vec2(0.5);\n"
        "        }\n"
        "    } else {\n"
        "        VERTEX = vec3(0.0);\n"
        "    }\n"
        "}\n"
        "void fragment() {\n"
        "    if (nb_use_vertex_color && v_color.a <= 0.0001) discard;\n"
        "    vec4 vc = v_color;\n"
        "    if (nb_use_vertex_color && nb_srgb_vertex_color) {\n"
        "        vc.rgb = mix(pow((vc.rgb + vec3(0.055)) * (1.0 / 1.055), vec3(2.4)), vc.rgb * (1.0 / 12.92), lessThan(vc.rgb, vec3(0.04045)));\n"
        "    }\n"
        "    vec4 col = nb_albedo_color;\n"
        "    if (nb_use_vertex_color) col *= vc;\n"
        "    if (nb_use_albedo_tex) col *= texture(nb_albedo_tex, UV);\n"
        "    if (col.a <= 0.0005) discard;\n"
        "    ALBEDO = col.rgb;\n"
        "    ALPHA = clamp(col.a, 0.0, 1.0);\n"
        "}\n";
    Ref<Shader> sh;
    sh.instantiate();
    sh->set_code(code);
    return sh;
}
} // namespace

bool NBNativeRendererGeometry::is_aabb_in_camera_frustum(Camera3D *camera, const AABB &aabb) {
    if (!camera || !camera->is_inside_tree())
        return true;
    TypedArray<Plane> planes = camera->get_frustum();
    if (planes.size() < 6)
        return true;
    const Vector3 min_pt = aabb.position;
    const Vector3 max_pt = aabb.position + aabb.size;
    for (int i = 0; i < planes.size(); ++i) {
        const Plane p = planes[i];
        const Vector3 n_vert(p.normal.x >= 0.0f ? min_pt.x : max_pt.x,
                             p.normal.y >= 0.0f ? min_pt.y : max_pt.y,
                             p.normal.z >= 0.0f ? min_pt.z : max_pt.z);
        if (p.distance_to(n_vert) > 0.0f)
            return false;
    }
    return true;
}

bool NBNativeRendererGeometry::is_player_in_frustum(Node3D *host, Camera3D *camera, double margin) {
    if (!host || !camera || !host->is_inside_tree() || !camera->is_inside_tree())
        return true;
    if (int64_t(host->get("_tick")) < 2)
        return true;
    AABB box;
    bool has_box = false;
    Dictionary nb_res = host->get("_native_bounds_result");
    if (bool(nb_res.get("verified", false)) && nb_res.get("world_bounds_godot", Variant()).get_type() == Variant::AABB) {
        box = nb_res["world_bounds_godot"];
        has_box = box.size.length_squared() > 1e-6f;
    }
    if (!has_box) {
        Ref<RefCounted> comp = host->get("_composite");
        if (auto *native_comp = Object::cast_to<NBNativeCompositeRenderer>(comp.ptr())) {
            if (MeshInstance3D *mi = native_comp->get_instance()) {
                Ref<Mesh> m = mi->get_mesh();
                if (m.is_valid()) {
                    box = mi->get_global_transform().xform(m->get_aabb());
                    has_box = box.size.length_squared() > 1e-6f;
                }
            }
        }
    }
    if (!has_box) {
        Array emitters = host->get("_emitters");
        for (int i = 0; i < emitters.size(); ++i) {
            Array renderers = Dictionary(emitters[i]).get("renderers", Array());
            for (int r = 0; r < renderers.size(); ++r) {
                Object *obj = Dictionary(renderers[r]).get("instance", Variant()).get_validated_object();
                if (auto *mmi = Object::cast_to<MultiMeshInstance3D>(obj)) {
                    Ref<MultiMesh> mm = mmi->get_multimesh();
                    if (mm.is_valid() && mm->get_visible_instance_count() > 0) {
                        AABB cur = mmi->get_global_transform().xform(mm->get_custom_aabb());
                        if (cur.size.length_squared() > 1e-6f) {
                            box = has_box ? box.merge(cur) : cur;
                            has_box = true;
                        }
                    }
                }
            }
        }
    }
    if (!has_box)
        return true;
    if (margin > 0.0)
        box = box.grow(real_t(margin));
    return is_aabb_in_camera_frustum(camera, box);
}

bool NBNativeRendererGeometry::is_standalone_gpu_sprite_eligible(Node *host, const Dictionary &emitter) {
    if (!host || !host->is_inside_tree())
        return false;
    if (host->get("_composite").get_validated_object() != nullptr)
        return false;
    if (!RenderingServer::get_singleton() || !RenderingServer::get_singleton()->get_rendering_device())
        return false;
    Dictionary plan = emitter.get("plan", Dictionary());
    if (String(plan.get("backend", "")) != "gpu_compute" || plan.has("grid_stages") ||
        !Array(emitter.get("lights", Array())).is_empty())
        return false;
    auto *gpu = Object::cast_to<NBNativeGPUBackend>(emitter.get("gpu", Variant()).get_validated_object());
    if (!gpu || !gpu->get_particle_reader_columns().is_empty())
        return false;
    Array renderers = emitter.get("renderers", Array());
    if (renderers.size() != 1)
        return false;
    Dictionary renderer = renderers[0];
    if (bool(renderer.get("binding_invalid", false)))
        return false;
    Ref<Resource> source = renderer.get("source", Variant());
    if (source.is_null() || String(source->get("renderer_type")) != "SpriteRenderer")
        return false;
    Array materials = renderer.get("materials", Array());
    if (materials.size() != 1)
        return false;
    auto *std_mat = Object::cast_to<StandardMaterial3D>(materials[0].get_validated_object());
    if (!std_mat || std_mat->get_shading_mode() != BaseMaterial3D::SHADING_MODE_UNSHADED)
        return false;
    const auto bmode = std_mat->get_blend_mode();
    if (bmode != BaseMaterial3D::BLEND_MODE_MIX && bmode != BaseMaterial3D::BLEND_MODE_ADD &&
        bmode != BaseMaterial3D::BLEND_MODE_PREMULT_ALPHA)
        return false;
    if (standalone_gpu_sort_mode(source) < 0)
        return false;
    Ref<Resource> em_src = plan.get("source", Variant());
    String self_name = em_src.is_valid() ? String(em_src->get("display_name")) : String();
    Array all_em = host->get("_emitters");
    for (int i = 0; i < all_em.size(); ++i) {
        Dictionary other = all_em[i];
        Dictionary oplan = other.get("plan", Dictionary());
        Dictionary gprog = oplan.get("grid_stages", Dictionary());
        if (bool(gprog.get("gas3d", false)) && String(gprog.get("reader_emitter", "")) == self_name)
            return false;
        if (auto *ogpu = Object::cast_to<NBNativeGPUBackend>(other.get("gpu", Variant()).get_validated_object())) {
            Array cols = ogpu->get_particle_reader_columns();
            for (int c = 0; c < cols.size(); ++c) {
                if (String(Dictionary(cols[c]).get("emitter", "")) == self_name)
                    return false;
            }
        }
    }
    Dictionary fcfg = NBNativeRendererFilter::configuration(source, plan.get("attribute_types", Dictionary()));
    if (bool(fcfg.get("particle_tag", false)) || bool(fcfg.get("host_tag", false)) ||
        String(fcfg.get("enabled_name", "None")) != "None")
        return false;
    Dictionary layouts = plan.get("renderer_attributes", Dictionary());
    Dictionary layout = layouts.get(source, Dictionary());
    if (bool(layout.get("emitter_source", false)) || !Array(layout.get("fields", Array())).is_empty())
        return false;
    Dictionary smodes = renderer.get("sprite_modes", Dictionary());
    if (smodes.is_empty())
        smodes = NBNativeSpriteFacing::configuration(source, Dictionary());
    String facing = smodes.get("facing", "FaceCamera");
    String alignment = smodes.get("alignment", "Unaligned");
    if (!Array(smodes.get("errors", Array())).is_empty() || facing == "CustomFacingVector")
        return false;
    if (alignment == "VelocityAligned" &&
        String(smodes.get("velocity_attribute", "Particles.Velocity")) != "Particles.Velocity")
        return false;
    if (alignment == "CustomAlignment" &&
        String(smodes.get("alignment_attribute", "Particles.SpriteAlignment")) != "Particles.SpriteAlignment")
        return false;
    Array attr_layout = Dictionary(gpu->get_program()).get("attribute_layout", Array());
    for (int a = 0; a < attr_layout.size(); ++a) {
        String aname = Dictionary(attr_layout[a]).get("name", "");
        if (aname == "Particles.PivotOffset" || aname == "Particles.SpriteFacing" ||
            aname == "Particles.SpriteAlignment" || aname == "Particles.Velocity")
            return false;
    }
    String offset_ref = NBNativeRendererFilter::binding_reference(
        source, "CameraOffset", "CameraOffsetBinding", "Particles.CameraOffset");
    if (offset_ref.begins_with("Particles.") && offset_ref != "Particles.CameraOffset")
        return false;
    return true;
}
void NBNativeRendererGeometry::synchronize_player(Node3D *host, const Ref<Script> &compiler,const Dictionary &builtins) {
    if (!host || !host->is_inside_tree() || !bool(host->call("_validate_temporal_view")))
        return;
    Ref<NBNativeEffectRevision> revision = host->get("_saved_revision");
    const bool authoring = bool(host->get("_authoring_preview"));
    const bool visible_in_tree = host->is_visible_in_tree();
    Camera3D *early_camera = render_camera(host);
    uint64_t cam_id = early_camera ? early_camera->get_instance_id() : 0;
    uint64_t comp_id = 0;
    Engine *eng = Engine::get_singleton();
    const uint64_t cur_frame = eng ? eng->get_process_frames() : 0;
    Ref<Resource> compositor = scene_compositor(early_camera);
    comp_id = compositor.is_valid() ? compositor->get_instance_id() : 0;
    const Transform3D early_cam_xform = early_camera ? early_camera->get_global_transform() : Transform3D();
    const Transform3D early_host_xform = host->get_global_transform();
    const int64_t early_tick = int64_t(host->get("_tick"));
    const double early_sim_time = double(host->get("simulation_time"));
    double early_mat_time = early_sim_time;
    {
        Ref<RefCounted> sc = host->get("_source_clock");
        if (sc.is_valid())
            early_mat_time = std::max(early_mat_time, double(sc->get("engine_age")));
    }
    if (host->has_meta("_nb_material_time_override")) {
        Variant mt_override = host->get_meta("_nb_material_time_override");
        if (mt_override.get_type() == Variant::FLOAT || mt_override.get_type() == Variant::INT)
            early_mat_time = double(mt_override);
    }
    auto &pstate_sync = NBPlayerStateStore::get(host);
    const int64_t early_input_rev = pstate_sync.render_input_revision;
    uint64_t early_emitter_data_hash = 0;
    {
        Array early_emitters = host->get("_emitters");
        uint64_t h = 1469598103934665603ULL;
        for (int i = 0; i < early_emitters.size(); ++i) {
            Dictionary em = early_emitters[i];
            Array p = em.get("particles", Array());
            Variant cols = em.get("native_vm_columns", Variant());
            uint64_t col_id = cols.get_type() == Variant::OBJECT ? uint64_t(cols.get_validated_object()) : 0ULL;
            h = (h ^ uint64_t(p.size())) * 1099511628211ULL;
            h = (h ^ col_id) * 1099511628211ULL;
            if (p.size() > 0) {
                Dictionary first_p = p[0];
                h = (h ^ uint64_t(first_p.hash())) * 1099511628211ULL;
            }
        }
        early_emitter_data_hash = h;
    }
    // Preview draw selections and view residency can become available while the
    // simulation clock is paused. Rebind once on that transition, not per redraw.
    if (authoring && early_camera && host->has_meta("_nb_preview_renderers")) {
        const Array selected = host->get_meta("_nb_preview_renderers");
        const Dictionary residency = host->get_meta("_nb_verified_residency", Dictionary());
        Array key = Array::make(int64_t(cam_id), int64_t(comp_id), int64_t(selected.hash()));
        Array paths = residency.keys();
        paths.sort();
        for (int i = 0; i < paths.size(); ++i) {
            const Variant entry = residency[paths[i]];
            if (entry.get_type() != Variant::DICTIONARY)
                continue;
            const Dictionary row = entry;
            key.append(Array::make(paths[i], row.get("source_package_sha256", ""),
                                   row.get("first_resident_asset_mip", -1), row.get("resident_mips", -1)));
        }
        if (!selected.is_empty() && key != Array(host->get_meta("_nb_bound_preview_view", Array()))) {
            host->set_meta("_nb_bound_preview_view", key);
            pstate_sync.scoped_sig_locked = false;
            pstate_sync.force_sync = true;
            if (host->has_method("_refresh_selected_view"))
                host->call("_refresh_selected_view");
        }
    }
    const bool force_sync = pstate_sync.force_sync;
    if (force_sync)
        pstate_sync.force_sync = false;
    int64_t early_params_hash = 0;
    if (revision.is_valid()) {
        if (!visible_in_tree && revision->has_synced_state && !revision->last_synced_visible)
            return;
        early_params_hash = Dictionary(host->get("user_parameters")).hash();
        if (!force_sync && visible_in_tree && revision->has_synced_state && revision->last_synced_visible &&
            early_tick > 0 && early_tick == revision->last_synced_tick &&
            early_sim_time == revision->last_synced_sim_time &&
            early_mat_time == revision->last_synced_material_time &&
            early_input_rev == revision->last_synced_render_input_revision &&
            early_emitter_data_hash == revision->last_synced_emitter_data_hash &&
            pstate_sync.scoped_sig_locked &&
            cam_id == revision->last_synced_camera_id &&
            comp_id == revision->last_synced_compositor_id &&
            early_cam_xform == revision->last_synced_camera_xform &&
            early_host_xform == revision->last_synced_player_xform &&
            early_params_hash == revision->last_synced_user_params_hash)
            return;
    }
    if (revision.is_valid()) {
        revision->frame_material_signatures.clear();
        revision->frame_validated_materials.clear();
        revision->frame_live_values.clear();
        revision->frame_shader_params.clear();
    }
    NBNativeEffectRevision::RevisionScope saved_graph_scope(revision.ptr());
    if (!visible_in_tree && revision.is_valid()) {
        host->call("_sync_particle_lights", early_camera);
        host->call("_sync_native_surface", early_camera);
        revision->last_synced_visible = false;
        revision->has_synced_state = true;
        return;
    }
    const bool profile=bool(host->get_meta("angara_fx_profile_renderer",false));
    Dictionary phases;
    auto phase_start=profile ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    auto mark=[&](const char *name) {
        if(!profile) return;
        auto now=std::chrono::steady_clock::now();
        phases[name]=std::chrono::duration<double,std::micro>(now-phase_start).count();phase_start=now;
    };
    Dictionary early_inst_params = NBNativeEffectRevision::parameters(host, compiler);
    host->set("_instance_parameters", early_inst_params);
    bind_emitter_material_parameters(host->get("_emitters"), early_inst_params, host->get("_system_variables"));
    const bool static_synced = revision.is_valid() && revision->has_synced_state &&
                               !force_sync &&
                               pstate_sync.scoped_sig_locked &&
                               early_params_hash == revision->last_synced_user_params_hash &&
                               early_input_rev == revision->last_synced_render_input_revision;
    if (static_synced) {
        if (cur_frame == 0 || revision->last_curves_frame != cur_frame) {
            if (NBNativeParticleView::stock_player_method(host, "_refresh_curve_parameters") && compiler.is_valid())
                NBNativeEffectController::refresh_curves(host, compiler->get("GPUProgram"));
            else
                host->call("_refresh_curve_parameters");
            revision->last_curves_frame = cur_frame;
        }
        mark("_refresh_curve_parameters");
        if (NBNativeParticleView::stock_player_method(host, "_sync_primitive_material_bounds"))
            NBNativeEffectController::sync_primitive_bounds(host);
        else
            host->call("_sync_primitive_material_bounds");
        mark("_sync_primitive_material_bounds");
    } else {
        for (const char *method :
             {"_refresh_curve_parameters", "_refresh_mesh_resource_bindings", "_refresh_host_dynamic_masks",
              "_refresh_sprite_coverage", "_check_native_bounds_inputs", "_sync_primitive_material_bounds"}) {
            host->call(method);mark(method);
        }
    }
    Camera3D *camera = early_camera;
    int64_t cached_sig = int64_t(host->get("_scoped_signature"));
    bool need_sig_check = cached_sig == 0 || !pstate_sync.scoped_sig_locked;
    if (need_sig_check) {
        int64_t signature = host->call("_scoped_input_signature");
        if (signature != cached_sig) {
            host->set("_scoped_signature", signature);
            host->call("_prepare_composite");
        }
        if (signature != 0 && (revision.is_valid() || !authoring))
            NBPlayerStateStore::get(host).scoped_sig_locked = true;
    }
    NBNativeRendererGeometry::sync_material_views(host);
    mark("composition_signature_prepare");
    Object *composite = host->get("_composite");
    if (composite) {
        composite->call("update_view", camera);
        host->call("_sync_composite", camera);
    }
    mark("composite_geometry_upload");
    Array emitters = host->get("_emitters");
    Ref<Script> hs_tail = host->get_script();
    const bool is_stock_host = hs_tail.is_valid() && hs_tail->get_path() == "res://addons/angara_fx/runtime/effect_player.gd";
    const bool stock_light_context = is_stock_host || NBNativeParticleView::stock_player_method(host, "_emitter_context");
    const bool stock_view = is_stock_host || NBNativeParticleView::stock_player_method(host, "_renderer_particle_view");
    const bool stock_mesh_sync = is_stock_host || NBNativeParticleView::stock_player_method(host, "_sync_mesh_renderer");
    const bool stock_sprite_sync = is_stock_host || NBNativeParticleView::stock_player_method(host, "_sync_sprite_renderer");
    const bool stock_visible = is_stock_host || NBNativeParticleView::stock_player_method(host, "_render_emitter_visible");
    const bool stock_ctx_frame = is_stock_host || NBNativeParticleView::stock_player_method(host, "_context_frame");
    const bool stock_compiler = compiler.is_valid() && compiler->get_path() == "res://addons/angara_fx/compiler/effect_compiler.gd";
    const bool filter_enabled = stock_visible && bool(host->get("_render_filter_enabled"));
    const PackedStringArray emitter_filter = filter_enabled ? PackedStringArray(host->get("_render_emitter_filter")) : PackedStringArray();
    const Transform3D global_xform = host->get_global_transform();
    const double sim_time = early_sim_time;
    const double mat_time = early_mat_time;
    {
        auto &pst_mt = NBPlayerStateStore::get(host);
        pst_mt.resolved_material_time = mat_time;
        pst_mt.has_resolved_material_time = true;
    }
    Dictionary instance_params = host->get("_instance_parameters");
    Dictionary cached_ctx_frame;
    bool ctx_frame_ready = false;
    auto get_ctx_frame = [&]() -> Dictionary {
        if (!stock_ctx_frame)
            return host->call("_context_frame");
        if (!ctx_frame_ready) {
            cached_ctx_frame["system"] = host->get("_system_state");
            cached_ctx_frame["parameters"] = instance_params;
            cached_ctx_frame["tick"] = host->get("_tick");
            cached_ctx_frame["batch"] = host->get("_context_batch_active");
            cached_ctx_frame["epoch"] = host->get("_context_epoch");
            cached_ctx_frame["simulation_time"] = sim_time;
            cached_ctx_frame["source_transform"] = host->get("_step_source_end");
            cached_ctx_frame["spawning"] = false;
            cached_ctx_frame["spawn_execution"] = false;
            ctx_frame_ready = true;
        }
        return cached_ctx_frame;
    };
    double t_ind_lights = 0., t_ind_mm = 0.;
    for (int index = 0; index < emitters.size(); ++index) {
        Dictionary emitter = emitters[index], plan = emitter["plan"];
        Dictionary light_map = emitter.get("light_configurations", Dictionary());
        if (light_map.is_empty()) {
            if (!Array(emitter.get("light_records", Array())).is_empty())
                emitter["light_records"] = Array();
            if (!Array(emitter.get("light_errors", Array())).is_empty())
                emitter["light_errors"] = TypedArray<String>();
            if (bool(emitter.get("light_error_reported", false)))
                emitter["light_error_reported"] = false;
            if (int64_t(emitter.get("light_error_key", 0)) != 0) {
                Ref<Resource> source = plan["source"];
                String name = source->get("display_name");
                Array previous = host->get("diagnostics");
                TypedArray<Dictionary> diagnostics;
                for (int n = 0; n < previous.size(); ++n) {
                    Dictionary row = previous[n];
                    if (String(row.get("code", "")) != "particle_light_data" ||
                        String(row.get("emitter", "")) != name)
                        diagnostics.append(row);
                }
                host->set("diagnostics", diagnostics);
                emitter["light_error_key"] = 0;
            }
        } else {
            Array light_records;
            TypedArray<String> light_errors;
            Array configurations = light_map.values();
            Ref<NBNativeParticleView> light_view;
            if (stock_light_context)
                light_view = NBNativeParticleView::for_emitter(emitter);
            if (light_view.is_valid() && light_view->get_count() == 0) {
                if (!Array(emitter.get("light_records", Array())).is_empty())
                    emitter["light_records"] = Array();
                if (!Array(emitter.get("light_errors", Array())).is_empty())
                    emitter["light_errors"] = TypedArray<String>();
                if (bool(emitter.get("light_error_reported", false)))
                    emitter["light_error_reported"] = false;
            } else {
            if (light_view.is_null())
                NBNativeParticleView::materialize(emitter);
            Array particles = emitter["particles"];
            bool lights_need_host_ctx = !stock_light_context || light_view.is_null();
            if (!lights_need_host_ctx) {
                for (int n = 0; n < configurations.size(); ++n) {
                    Dictionary cfg = configurations[n];
                    if (!cfg.has("_needs_host_params")) {
                        bool need = String(cfg.get("source_mode", "")) != "Particles";
                        if (!need) {
                            String en_param = cfg.get("renderer_enabled_parameter", "");
                            if (!en_param.is_empty() && en_param != "None")
                                need = true;
                        }
                        if (!need) {
                            Dictionary bmap = cfg.get("bindings", Dictionary());
                            Array bvals = bmap.values();
                            for (int b = 0; b < bvals.size(); ++b) {
                                Dictionary bd = bvals[b];
                                if (!bool(bd.get("particle", false)) || !bool(bd.get("exists", false))) {
                                    String p = bd.get("parameter", "");
                                    if (!p.is_empty() && p != "None" && !p.begins_with("Particles.")) {
                                        need = true;
                                        break;
                                    }
                                }
                            }
                        }
                        cfg["_needs_host_params"] = need;
                    }
                    if (bool(cfg["_needs_host_params"])) {
                        lights_need_host_ctx = true;
                        break;
                    }
                }
            }
            Dictionary light_context;
            if (lights_need_host_ctx) {
                light_context = stock_light_context
                                    ? NBNativeParticleContext::for_emitter(emitter, 0., sim_time, get_ctx_frame())
                                    : Dictionary(host->call("_emitter_context", emitter, 0., sim_time));
            }
            for (int n = 0; n < configurations.size(); ++n) {
                Dictionary config = configurations[n];
                const bool is_native_empty = String(config.get("backend", "")) == "native_empty";
                if (is_native_empty && !lights_need_host_ctx && light_view.is_valid() &&
                    bool(config.get("_empty_validated", false)) && light_view->get_errors().is_empty()) {
                    continue;
                }
                Dictionary lights =
                    light_view.is_valid()
                        ? NBNativeParticleLights::generate_resident(config, light_view, light_context,
                                                                    global_xform,
                                                                    plan["local_space"], host->get_instance_id())
                        : NBNativeParticleLights::generate(config, particles, light_context,
                                                           global_xform, plan["local_space"],
                                                           host->get_instance_id());
                Array records = lights["lights"], errors = lights["errors"];
                if (is_native_empty && !records.is_empty()) {
                    errors.append("LightRenderer exceeded its verified empty-light policy.");
                    records.clear();
                } else if (is_native_empty && !lights_need_host_ctx && light_view.is_valid() && errors.is_empty() &&
                           records.is_empty()) {
                    config["_empty_validated"] = true;
                }
                light_errors.append_array(errors);
                if (errors.is_empty())
                    light_records.append_array(records);
            }
            if (!light_errors.is_empty())
                light_records.clear();
            emitter["light_records"] = light_records;
            emitter["light_errors"] = light_errors;
            emitter["light_error_reported"] = !light_errors.is_empty();
            }
            int64_t light_key = light_errors.is_empty() ? 0 : light_errors.hash();
            if (light_key != int64_t(emitter.get("light_error_key", 0))) {
                Ref<Resource> source = plan["source"];
                String name = source->get("display_name");
                Array previous = host->get("diagnostics");
                TypedArray<Dictionary> diagnostics;
                for (int n = 0; n < previous.size(); ++n) {
                    Dictionary row = previous[n];
                    if (String(row.get("code", "")) != "particle_light_data" ||
                        String(row.get("emitter", "")) != name)
                        diagnostics.append(row);
                }
                for (int n = 0; n < light_errors.size(); ++n) {
                    Dictionary row;
                    row["severity"] = "error";
                    row["code"] = "particle_light_data";
                    row["emitter"] = name;
                    row["message"] = light_errors[n];
                    diagnostics.append(row);
                }
                host->set("diagnostics", diagnostics);
                emitter["light_error_key"] = light_key;
            }
        }
        Transform3D space = bool(plan["local_space"]) ? global_xform : Transform3D();
        bool has_active_decal_renderer = false;
        for (int de = 0; de < emitters.size() && !has_active_decal_renderer; ++de) {
            Dictionary dem = emitters[de];
            Dictionary dplan = dem["plan"];
            Ref<Resource> dem_src = dplan["source"];
            if (dem_src.is_valid() && !bool(dem_src->get("enabled")))
                continue;
            if (filter_enabled && dem_src.is_valid() && !emitter_filter.has(String(dem_src->get("display_name"))))
                continue;
            Array drens = dem.get("renderers", Array());
            for (int dr = 0; dr < drens.size(); ++dr) {
                Dictionary drd = drens[dr];
                Ref<Resource> dsrc = drd.get("source", Variant());
                if (dsrc.is_valid() && bool(dsrc->get("enabled")) &&
                    String(dsrc->get("renderer_type")) == "DecalRenderer") {
                    has_active_decal_renderer = true;
                    break;
                }
            }
        }
        const uint32_t particle_layer_mask =
            (has_active_decal_renderer && (!camera || ((camera->get_cull_mask() & (1u << 19)) != 0)))
                ? (1u << 19)
                : 1u;
        Array renderers = emitter["renderers"];
        for (int n = 0; n < renderers.size(); ++n) {
            Dictionary renderer = renderers[n];
            Node3D *instance = Object::cast_to<Node3D>(static_cast<Object *>(renderer["instance"]));
            if (auto *vi = Object::cast_to<VisualInstance3D>(instance)) {
                if (vi->get_layer_mask() != particle_layer_mask)
                    vi->set_layer_mask(particle_layer_mask);
            }
            if (composite && bool(renderer.get("scoped_hidden", false))) {
                if (instance->is_visible())
                    instance->set_visible(false);
                continue;
            }
            Ref<Resource> source = renderer["source"];
            String type=source->get("renderer_type");
            const bool is_mesh = (type == "MeshRenderer");
            const bool stock_sync = is_mesh ? stock_mesh_sync : stock_sprite_sync;
            if (!is_mesh && type == "SpriteRenderer" && stock_view && stock_sprite_sync &&
                is_standalone_gpu_sprite_eligible(host, emitter)) {
                auto *gpu = Object::cast_to<NBNativeGPUBackend>(emitter.get("gpu", Variant()).get_validated_object());
                // Bind the actual shared renderer during setup, even when its first birth is delayed.
                // Its atlas starts empty and the bank submits zero instances until a particle is alive.
                const bool shared = bool(host->get("_shared_master_role"));
                const bool initialize_empty = shared && gpu && !renderer.has("_standalone_gpu_quad") &&
                        Array(emitter.get("particles", Array())).is_empty() && !emitter.has("gpu_buffer") &&
                        !bool(emitter.get("gpu_failed", false));
                if (gpu && (gpu->has_persistent_active() || (initialize_empty && gpu->ensure_persistent())) &&
                    gpu->get_persistent_render_texture().is_valid()) {
                    if (instance && instance->is_visible())
                        instance->set_visible(false);
                    bool emitter_vis = false;
                    if (stock_visible) {
                        Ref<Resource> emitter_source = plan["source"];
                        emitter_vis = bool(emitter_source->get("enabled")) &&
                                      (!filter_enabled || emitter_filter.has(String(emitter_source->get("display_name"))));
                    } else {
                        emitter_vis = bool(host->call("_render_emitter_visible", emitter));
                    }
                    const bool vis_ok = bool(source->get("enabled")) && emitter_vis &&
                                        !bool(emitter.get("gpu_failed", false)) &&
                                        !bool(emitter.get("curve_parameters_invalid", false));
                    Ref<NBNativeCompositeRenderer> quad_ren = renderer.get("_standalone_gpu_quad", Variant());
                    Array materials = renderer.get("materials", Array());
                    auto *std_mat = materials.size() == 1
                                        ? Object::cast_to<StandardMaterial3D>(materials[0].get_validated_object())
                                        : nullptr;
                    const bool empty = gpu->get_persistent_alive_count() == 0;
                    if (!vis_ok || !std_mat || (empty && (!shared || quad_ren.is_valid()))) {
                        if (quad_ren.is_valid()) {
                            if (MeshInstance3D *qnode = quad_ren->get_instance())
                                qnode->set_visible(false);
                        }
                        continue;
                    }
                    const int bmode = int(std_mat->get_blend_mode());
                    const bool no_dt = std_mat->get_flag(BaseMaterial3D::FLAG_DISABLE_DEPTH_TEST);
                    const int sh_key = (bmode & 7) | (no_dt ? 8 : 0);
                    if (quad_ren.is_null() || int(int64_t(renderer.get("_standalone_gpu_sh_key", -1))) != sh_key) {
                        if (quad_ren.is_valid())
                            quad_ren->dispose();
                        quad_ren.instantiate();
                        Ref<ShaderMaterial> qmat;
                        qmat.instantiate();
                        qmat->set_shader(make_standalone_gpu_sprite_shader(bmode, no_dt));
                        int64_t sort_hint = int64_t(NBNativeRendererFilter::input(source, "SortOrderHint", 0));
                        quad_ren->configure(host, qmat, int(std::clamp<int64_t>(sort_hint, -128, 127)), 0.0);
                        renderer["_standalone_gpu_quad"] = quad_ren;
                        renderer["_standalone_gpu_sh_key"] = sh_key;
                    }
                    if (MeshInstance3D *qnode = quad_ren->get_instance()) {
                        if (shared) {
                            if (empty) qnode->set_meta("niagara_empty_sprite_mesh", true);
                            else if (qnode->has_meta("niagara_empty_sprite_mesh")) qnode->remove_meta("niagara_empty_sprite_mesh");
                        }
                        Ref<ShaderMaterial> qmat = qnode->get_material_override();
                        if (qmat.is_valid()) {
                            qmat->set_shader_parameter("nb_albedo_color", std_mat->get_albedo());
                            qmat->set_shader_parameter("nb_use_vertex_color",
                                                       std_mat->get_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR));
                            qmat->set_shader_parameter("nb_srgb_vertex_color",
                                                       std_mat->get_flag(BaseMaterial3D::FLAG_SRGB_VERTEX_COLOR));
                            Ref<Texture2D> atex = std_mat->get_texture(BaseMaterial3D::TEXTURE_ALBEDO);
                            qmat->set_shader_parameter("nb_use_albedo_tex", atex.is_valid());
                            if (atex.is_valid())
                                qmat->set_shader_parameter("nb_albedo_tex", atex);
                        }
                    }
                    String off_ref = NBNativeRendererFilter::binding_reference(
                        source, "CameraOffset", "CameraOffsetBinding", "Particles.CameraOffset");
                    const NBSpriteFrame sf = prepare_sprite_frame(renderer, camera, space);
                    const NBCoverageFrame cf = prepare_coverage(renderer.get("pixel_coverage", Dictionary()), camera);
                    NBGPUSpritePackParams pack;
                    pack.space_xform = sf.space;
                    pack.vector_xform = sf.vector_transform;
                    pack.camera_position = sf.camera_position;
                    pack.has_camera = sf.has_camera;
                    pack.view_right = sf.view_right;
                    pack.view_up = sf.view_up;
                    pack.view_forward = sf.view_forward;
                    pack.view_col2 = sf.view.get_column(2);
                    pack.facing_mode = standalone_facing_int(sf.facing_mode);
                    pack.alignment_mode = standalone_align_int(sf.alignment_mode);
                    pack.min_blend_cm = sf.min_blend_cm;
                    pack.max_blend_cm = sf.max_blend_cm;
                    pack.pivot = sf.pivot;
                    pack.use_particle_camera_offset = (off_ref == "Particles.CameraOffset");
                    pack.shared_camera_offset =
                        !off_ref.begins_with("Particles.")
                            ? camera_offset(off_ref, Dictionary(), emitter, get_ctx_frame(), builtins)
                            : 0.0;
                    pack.coverage_enabled = cf.enabled;
                    pack.coverage_forward = cf.forward;
                    pack.coverage_blend = cf.blend;
                    pack.coverage_width = cf.width;
                    pack.coverage_scale = cf.scale;
                    pack.context_slot = 0;
                    pack.gpu_visible = true;
                    pack.sort_mode = standalone_gpu_sort_mode(source);
                    gpu->pack_sprites_persistent(pack, PackedByteArray(), 0, 0);
                    const int64_t upper = gpu->get_persistent().is_valid()
                                              ? gpu->get_persistent()->get_dispatch_upper_bound()
                                              : gpu->get_persistent_alive_count();
                    const int64_t quad_cap = std::max<int64_t>(int64_t(64), upper);
                    quad_ren->update_gpu_quad_mode(gpu->get_persistent_render_texture(), quad_cap, sim_time,
                                                   AABB(Vector3(-2500, -2500, -2500), Vector3(5000, 5000, 5000)));
                    continue;
                }
            }
            if(type!="RibbonRenderer" && type!="DecalRenderer" && type!="ComponentRenderer" && type!="VolumeRenderer" && stock_view && stock_sync) {
                Dictionary layouts=plan.get("renderer_attributes",Dictionary()),layout=layouts.get(source,Dictionary());
                auto rview = NBNativeParticleView::for_emitter(emitter);
                if(!bool(layout.get("emitter_source",false)) && rview.is_valid()) {
                    if (rview->get_count() == 0 && !bool(renderer.get("binding_invalid", false))) {
                        auto *mm_inst = Object::cast_to<MultiMeshInstance3D>(instance);
                        if (mm_inst) {
                            Ref<MultiMesh> mm = mm_inst->get_multimesh();
                            if (mm.is_valid() && mm->get_visible_instance_count() != 0)
                                mm->set_visible_instance_count(0);
                        }
                        if (instance->is_visible())
                            instance->set_visible(false);
                        continue;
                    }
                    bool invalid=renderer.get("binding_invalid",false);
                    bool emitter_vis = false;
                    if (stock_visible) {
                        Ref<Resource> emitter_source = plan["source"];
                        emitter_vis = bool(emitter_source->get("enabled")) &&
                                      (!filter_enabled || emitter_filter.has(String(emitter_source->get("display_name"))));
                    } else {
                        emitter_vis = bool(host->call("_render_emitter_visible", emitter));
                    }
                    const bool should_vis = bool(source->get("enabled")) && emitter_vis &&
                                            !invalid && !bool(emitter.get("curve_parameters_invalid", false));
                    if (instance->is_visible() != should_vis)
                        instance->set_visible(should_vis);
                    Array materials=renderer["materials"];
                    for(int64_t slot=0;slot<materials.size();++slot) {
                        Ref<ShaderMaterial> material=materials[slot];if(material.is_valid()) material->set_shader_parameter("simulation_time",mat_time);
                    }
                    if(invalid) continue;
                    String offset_ref;
                    if (revision.is_valid() && stock_compiler && source.is_valid()) {
                        uint64_t rid = source->get_instance_id();
                        auto found = revision->saved_camera_offsets.find(rid);
                        if (found != revision->saved_camera_offsets.end())
                            offset_ref = found->second;
                        else {
                            offset_ref = compiler->call("renderer_camera_offset_reference", source);
                            revision->saved_camera_offsets.emplace(rid, offset_ref);
                        }
                    } else {
                        offset_ref = compiler->call("renderer_camera_offset_reference", source);
                    }
                    Dictionary submitted=synchronize_resident(renderer,emitter,camera,global_xform,get_ctx_frame(),
                                                               builtins,instance_params,
                                                               offset_ref,is_mesh);
                    renderer_view_errors(host,emitter,source,submitted["errors"]);
                    if(bool(submitted["supported"])) continue;
                }
            }
            if (type == "RibbonRenderer" && stock_view &&
                NBNativeParticleView::stock_player_method(host, "_sync_ribbon_renderer")) {
                Dictionary layouts = plan.get("renderer_attributes", Dictionary()),
                           layout = layouts.get(source, Dictionary());
                auto rview = NBNativeParticleView::for_emitter(emitter);
                if (!bool(layout.get("emitter_source", false)) && rview.is_valid()) {
                    if (rview->get_count() == 0 && !instance->is_visible())
                        continue;
                    NBRendererRows rows = NBNativeRendererViews::resident_rows(
                        emitter, source, instance_params, global_xform.origin, get_ctx_frame(), builtins);
                    renderer_view_errors(host, emitter, source, rows.errors);
                    if (rows.source.is_valid() && rows.errors.is_empty()) {
                        if (rows.rows.empty() && !instance->is_visible())
                            continue;
                        synchronize_ribbon_resident(host, emitter, renderer, rows, camera, space);
                        continue;
                    }
                }
            }
            Dictionary view = host->call("_renderer_particle_view", emitter, source);
            Array draw_particles = view["particles"];
            if (type == "RibbonRenderer") {
                if (draw_particles.is_empty() && !instance->is_visible())
                    continue;
                host->call("_sync_ribbon_renderer", emitter, renderer, draw_particles, camera, space);
                continue;
            }
            if (type == "DecalRenderer") {
                const bool visible = bool(source->get("enabled")) &&
                                     bool(host->call("_render_emitter_visible", emitter)) &&
                                     !bool(emitter.get("curve_parameters_invalid", false));
                instance->set_visible(visible);
                Array pool = renderer.get("decal_pool", Array());
                const int max_decals = std::clamp(int(source->call("get_input", "MaxDecals", 64)), 1, 256);
                Ref<Texture2D> albedo = source->call("get_input", "AlbedoTexture", Variant());
                const Ref<Texture2D> normal = source->call("get_input", "NormalTexture", Variant());
                const Ref<Texture2D> orm = source->call("get_input", "ORMTexture", Variant());
                const Ref<Texture2D> emission_tex = source->call("get_input", "EmissionTexture", Variant());
                const Ref<Texture2D> mask = source->call("get_input", "DecalMaskTexture", Variant());
                const Ref<Texture2D> noise = source->call("get_input", "DecalDistortionTexture", Variant());
                const Dictionary recipe = source->call("get_input", "DecalProjection", Dictionary());
                const int schema_version = int(recipe.get("schema_version", 0));
                const bool typed_projection = schema_version == 1;
                const bool deferred_v2 = schema_version >= 2;
                const double default_emission_energy = double(source->call("get_input", "EmissionEnergy", recipe.get("emission_energy", 1.0)));
                // Never synthesize an opaque white 64x64 radial blob when AlbedoTexture is missing;
                // hide decals + record a diagnostic warning unless a deferred v2 graph provides textures.
                if (visible && albedo.is_null() && !deferred_v2) {
                    if (!bool(renderer.get("_missing_decal_albedo_warned", false))) {
                        renderer["_missing_decal_albedo_warned"] = true;
                        Array diagnostics = host->get("diagnostics");
                        Dictionary w;
                        w["severity"] = "warning";
                        w["code"] = "decal_missing_albedo_texture";
                        w["message"] = "DecalRenderer has no AlbedoTexture and no deferred decal projection recipe; decals hidden.";
                        diagnostics.append(w);
                    }
                }
                const DecalBindings bindings(source);
                const int64_t visibility_tag = int64_t(source->call("get_input", "RendererVisibility", 0));
                const double projection_depth = double(source->call("get_input", "ProjectionDepth", 100.0));
                int active = 0;
                if (visible && (albedo.is_valid() || deferred_v2)) {
                    Dictionary live_decal_params;
                    nbdecal::CompiledGraph decal_graph;
                    if (deferred_v2 && !draw_particles.is_empty()) {
                        const Dictionary mp_cfg = recipe.get("material_parameters", Dictionary());
                        const Array ab = mp_cfg.get("attributeBindings", Array());
                        // A VM emitter can expose only an alias into the live system dataset.
                        // Resolve renderer attributes once per emitter, before baking projections.
                        if (!ab.is_empty()) {
                            const Dictionary values = renderer_host_values(emitter, instance_params, host->get("_system_variables"));
                            for (int bi = 0; bi < ab.size(); ++bi) {
                                const Dictionary bind = ab[bi];
                                const String mname = bind.get("materialParameterName", "");
                                if (mname.is_empty())
                                    continue;
                                const String nvar = Dictionary(bind.get("niagaraVariable", Dictionary())).get("name", "");
                                const String rvar = Dictionary(bind.get("resolvedNiagaraVariable", Dictionary())).get("name", "");
                                Variant v;
                                if (!nvar.is_empty() && values.has(nvar))
                                    v = values[nvar];
                                else if (!rvar.is_empty() && values.has(rvar))
                                    v = values[rvar];
                                if (v.get_type() != Variant::NIL)
                                    live_decal_params[mname] = v;
                            }
                        }
                        if (String(recipe.get("type", "")) == "deferred_decal_graph") {
                            const Ref<Material> material = source->get("material");
                            Ref<Resource> graph;
                            if (material.is_valid() && material->has_meta("angara_fx_material_program")) {
                                const Dictionary program = material->get_meta("angara_fx_material_program");
                                graph = program.get("graph", Variant());
                            }
                            decal_graph.build(recipe, live_decal_params, host->get_meta("_nb_verified_residency", Dictionary()), graph);
                        }
                    }
                    for (int64_t i = 0; i < draw_particles.size() && active < max_decals; ++i) {
                        const Dictionary particle = draw_particles[i];
                        auto value = [&](const String &name, const Variant &fallback = Variant()) {
                            return decal_bound_value(particle, instance_params, builtins, name, fallback);
                        };
                        if (!bool(value(bindings.visible, recipe.get("default_visible", true))) ||
                            int64_t(value(bindings.tag, visibility_tag)) != visibility_tag)
                            continue;
                        const double fade = std::clamp(double(value(bindings.fade, recipe.get("default_fade", 1.0))), 0.0, 1.0);
                        if (fade <= 0.0)
                            continue;
                        const Vector3 position = NBNativeValues::vector3(value(bindings.position, particle.get("position", Vector3())));
                        const Variant orientation = value(bindings.orientation);
                        const Variant footprint = value(bindings.size);
                        const Vector3 ue_size = NBNativeValues::vector3(footprint, Vector3(50, 50, 50)).abs();
                        const Vector2 legacy_size = NBNativeValues::vector2(particle.get("size", Vector2(100, 100)));
                        Basis basis;
                        Vector3 size;
                        if (typed_projection || deferred_v2 || orientation.get_type() != Variant::NIL || footprint.get_type() != Variant::NIL) {
                            // Niagara projects along local +X. Godot projects along -Y, with X/Z as its footprint.
                            // UNiagaraDecalRendererProperties::GetDefaultOrientation uses
                            // FRotator(-90, 0, 90). Roll controls the two in-plane UV axes.
                            const Variant quaternion = orientation.get_type() == Variant::NIL
                                ? Variant(Quaternion(-0.5f, 0.5f, 0.5f, 0.5f))
                                : (orientation.get_type() == Variant::VECTOR4
                                    ? Variant(Quaternion(Vector4(orientation).x, Vector4(orientation).y,
                                                         Vector4(orientation).z, Vector4(orientation).w)) : orientation);
                            const Basis ue_rotation(NBNativeValues::quaternion(quaternion));
                            auto axis = [&](int column) {
                                const Vector3 vector = ue_rotation.get_column(column);
                                return Vector3(vector.y, vector.z, -vector.x);
                            };
                            basis = Basis(axis(1), -axis(0), -axis(2));
                            size = Vector3(ue_size.y, ue_size.x, ue_size.z) * 0.01;
                        } else {
                            basis = Basis(Vector3(0, 1, 0), double(particle.get("rotation", 0.)));
                            size = Vector3(std::abs(legacy_size.x), projection_depth, std::abs(legacy_size.y)) * 0.01;
                        }
                        if (!position.is_finite() || !size.is_finite() || !basis.is_finite())
                            continue;
                        if (active == pool.size()) {
                            Variant object = ClassDB::instantiate("Decal");
                            auto *decal = Object::cast_to<Node3D>(object.get_validated_object());
                            if (!decal)
                                break;
                            instance->add_child(decal);
                            pool.append(decal);
                        }
                        auto *decal = Object::cast_to<Node3D>(pool[active].get_validated_object());
                        ++active;
                        if (!decal)
                            continue;
                        const Color color = NBNativeValues::color(value(bindings.color, particle.get("color", Color(1, 1, 1, 1))));
                        Ref<Texture2D> projection = albedo;
                        Ref<Texture2D> out_emission = emission_tex;
                        Ref<Texture2D> out_orm = orm;
                        double out_emission_energy = default_emission_energy;
                        Color modulation = color;
                        if (deferred_v2) {
                            const Transform3D proj_world(space.basis * basis,
                                                         space.xform(NBNativeValues::unreal_to_godot(position)));
                            const Vector3 proj_sz(std::max(0.01f, size.x), std::max(0.01f, size.y), std::max(0.01f, size.z));
                            int target_res = 96;
                            if (camera && camera->get_viewport()) {
                                const float span = std::max(proj_sz.x, proj_sz.z);
                                const Transform3D view = camera->get_camera_transform();
                                const float depth = camera->get_projection() == Camera3D::PROJECTION_ORTHOGONAL
                                                        ? 1.f
                                                        : std::max(0.1f, (view.origin - proj_world.origin).dot(view.basis.get_column(2)));
                                const Projection clip = camera->get_camera_projection();
                                const Vector2 pixels = camera->get_viewport()->get_visible_rect().size;
                                const float focal = 0.5f * std::max(std::abs(clip.columns[0].x) * pixels.x,
                                                                     std::abs(clip.columns[1].y) * pixels.y);
                                const float projected = span * focal / depth;
                                target_res = 64;
                                while (target_res < 512 && float(target_res) < projected)
                                    target_res *= 2;
                            }
                            if (recipe.has("projector_contract") && decal_graph.needs_fragment_projection(target_res) &&
                                normal.is_null() && orm.is_null() && host->has_method("_project_receiver_material")) {
                                const Vector3 axes(decal_graph.swap_uv ? 1.0f : 0.0f,
                                                   decal_graph.flip_u ? -1.0f : 1.0f, decal_graph.flip_v ? -1.0f : 1.0f);
                                const int64_t mask_bits = int64_t(source->call("get_input", "CullMask", 0xfffff)) &
                                                          ~int64_t(1u << 19);
                                const double opacity = mat_time == 0.0 ? 1.0 : std::clamp(std::min(double(mat_time), fade), 0.0, 1.0);
                                Ref<ShaderMaterial> surface = host->call("_project_receiver_material", decal,
                                    source->get("material"), recipe, proj_world, proj_sz, axes, color, opacity,
                                    mat_time, live_decal_params, mask_bits);
                                if (surface.is_valid()) {
                                    const Dictionary residency = host->get_meta("_nb_verified_residency", Dictionary());
                                    const TypedArray<Dictionary> params = surface->get_shader()->get_shader_uniform_list();
                                    for (int j = 0; j < params.size(); ++j) {
                                        const Dictionary param = params[j];
                                        if (int64_t(param.get("type", 0)) != Variant::OBJECT)
                                            continue;
                                        const StringName name = param["name"];
                                        const Ref<Texture2D> texture = surface->get_shader_parameter(name);
                                        if (texture.is_null())
                                            continue;
                                        const Ref<Texture2D> original = texture->get_meta("_nb_view_source", texture);
                                        const Dictionary info = original->get_meta("angara_fx_native_texture", Dictionary());
                                        nbtexture::bind_view(surface, name, texture, original,
                                            nbtexture::resident_level(original, info, residency));
                                    }
                                    decal->set_global_transform(proj_world);
                                    decal->set("size", proj_sz);
                                    decal->set("texture_emission", Variant());
                                    decal->set("cull_mask", int64_t(0));
                                    decal->show();
                                    continue;
                                }
                            }
                            if (decal->has_meta("_nb_surface_projection")) {
                                const Dictionary state = decal->get_meta("_nb_surface_projection");
                                const Array overlays = state.get("overlays", Array());
                                for (int j = 0; j < overlays.size(); ++j)
                                    if (auto *node = Object::cast_to<Node3D>(overlays[j].get_validated_object()))
                                        node->hide();
                            }
                            Dictionary recv_plane;
                            PhysicsDirectSpaceState3D *phys_space = nullptr;
                            // Collision mask is strictly separate from visual cull_mask (never mix visual and collision layers).
                            uint32_t phys_mask = host->has_meta("_nb_decal_physics_mask")
                                                     ? uint32_t(int64_t(host->get_meta("_nb_decal_physics_mask")))
                                                     : 0xffffffffu;
                            if (host->has_meta("_nb_decal_receiver_plane")) {
                                Variant rp = host->get_meta("_nb_decal_receiver_plane");
                                if (rp.get_type() == Variant::DICTIONARY)
                                    recv_plane = rp;
                            } else if (host->is_inside_tree()) {
                                Ref<World3D> w3d = host->get_world_3d();
                                if (w3d.is_valid())
                                    phys_space = w3d->get_direct_space_state();
                            }
                            const bool has_cam = (camera != nullptr);
                            const Vector3 cam_pos = has_cam ? camera->get_global_position() : Vector3();
                            const Vector3 cam_fwd =
                                has_cam ? -camera->get_global_transform().basis.get_column(2).normalized()
                                        : Vector3(0, 0, -1);
                            Dictionary baked = decal_deferred_variant(renderer, albedo, emission_tex, mask, noise,
                                                                      recipe, decal_graph, color, fade, mat_time,
                                                                      position, ue_size, live_decal_params,
                                                                      proj_world, proj_sz, target_res, recv_plane,
                                                                      phys_space, phys_mask, has_cam, cam_pos, cam_fwd);
                            projection = baked.get("albedo", albedo);
                            out_emission = baked.get("emission", Variant());
                            if (out_orm.is_null())
                                out_orm = baked.get("orm", Variant());
                            out_emission_energy = double(baked.get("emission_energy", default_emission_energy));
                            decal->set("albedo_mix", double(baked.get("albedo_mix", 1.0)));
                            const bool fade_baked = bool(baked.get("fade_baked", true));
                            modulation = fade_baked ? Color(1, 1, 1, 1) : Color(1, 1, 1, fade);
                        } else if (typed_projection && mask.is_valid()) {
                            projection = decal_opacity_variant(renderer, albedo, mask, noise, recipe, color, sim_time);
                            // Pass white RGB for a baked projection because Niagara's red lane encodes UV rotation.
                            modulation = Color(1, 1, 1, fade);
                        } else {
                            modulation = typed_projection ? Color(1, 1, 1, fade) : color;
                            if (!typed_projection)
                                modulation.a *= fade;
                        }
                        decal->set_global_transform(Transform3D(space.basis * basis,
                                                               space.xform(NBNativeValues::unreal_to_godot(position))));
                        decal->set("size", Vector3(std::max(0.01f, size.x), std::max(0.01f, size.y), std::max(0.01f, size.z)));
                        decal->set("modulate", modulation);
                        decal->set("texture_albedo", projection);
                        decal->set("texture_normal", normal);
                        decal->set("texture_orm", out_orm);
                        decal->set("texture_emission", out_emission);
                        decal->set("emission_energy", out_emission_energy);
                        // Match UE5 hard projector box bounds (disable Godot's default 0.3 vertical box fade
                        // unless explicitly overridden in recipe) so shifted/bent receivers do not lose fade.
                        decal->set("upper_fade", recipe.has("upper_fade") ? std::max(1e-5, double(recipe["upper_fade"])) : 1e-5);
                        decal->set("lower_fade", recipe.has("lower_fade") ? std::max(1e-5, double(recipe["lower_fade"])) : 1e-5);
                        // Apply normal_fade ONLY for explicit angular normal_fade parameter;
                        // height threshold (Z_Threshhold in cm) is evaluated inside the decal graph.
                        if (recipe.has("normal_fade")) {
                            const double nf = std::clamp(double(recipe["normal_fade"]), 0.0, 1.0);
                            decal->set("normal_fade", nf);
                        }
                        decal->set("sorting_offset", double(value(bindings.sort_order, 0)) * 0.001);
                        int64_t decal_cull_mask = int64_t(source->call("get_input", "CullMask", 0xfffff));
                        // Match UE5 UNiagaraComponent::bReceivesDecals=false: exclude layer 20 (bit 19)
                        // used by opaque Niagara particle renderers so decals project onto scene geometry only.
                        decal_cull_mask &= ~int64_t(1u << 19);
                        decal->set("cull_mask", decal_cull_mask);
                        decal->show();
                    }
                }
                for (int64_t i = active; i < pool.size(); ++i) {
                    auto *decal = Object::cast_to<Node3D>(pool[i].get_validated_object());
                    if (decal && decal->is_visible())
                        clear_decal(decal);
                }
                renderer["decal_pool"] = pool;
                continue;
            }
            if (type == "ComponentRenderer") {
                bool vis = bool(source->get("enabled")) &&
                           bool(host->call("_render_emitter_visible", emitter)) &&
                           !bool(emitter.get("curve_parameters_invalid", false));
                instance->set_visible(vis);
                Array pool = renderer.get("component_pool", Array());
                int64_t max_comp = std::clamp<int64_t>(int64_t(source->call("get_input", "MaxComponents", 64)), 1, 256);
                int64_t active_n = vis ? std::min<int64_t>(draw_particles.size(), max_comp) : 0;
                Variant tmpl = source->call("get_input", "TemplateScene", Variant());
                if (tmpl.get_type() == Variant::NIL || (tmpl.get_type() == Variant::STRING && String(tmpl).is_empty())) {
                    Dictionary up = host->get("user_parameters");
                    if (up.has("User.ComponentScene"))
                        tmpl = up["User.ComponentScene"];
                }
                Ref<Resource> cached_tmpl;
                if (tmpl.get_type() == Variant::STRING && !String(tmpl).is_empty()) {
                    String path = String(tmpl);
                    if (renderer.get("_cached_tmpl_path", Variant()) == Variant(path)) {
                        cached_tmpl = renderer.get("_cached_tmpl_res", Variant());
                    } else if (ResourceLoader::get_singleton()->exists(path)) {
                        cached_tmpl = ResourceLoader::get_singleton()->load(path);
                        renderer["_cached_tmpl_path"] = path;
                        renderer["_cached_tmpl_res"] = cached_tmpl;
                    }
                    if (cached_tmpl.is_valid())
                        tmpl = cached_tmpl;
                }
                Object *tmpl_obj = tmpl.get_type() == Variant::OBJECT ? tmpl.get_validated_object() : nullptr;
                while (pool.size() < active_n && tmpl_obj && tmpl_obj->has_method("instantiate")) {
                    Variant spawned = tmpl_obj->call("instantiate");
                    Node3D *c_node = Object::cast_to<Node3D>(spawned.get_validated_object());
                    if (!c_node)
                        break;
                    instance->add_child(c_node);
                    pool.append(c_node);
                }
                renderer["component_pool"] = pool;
                for (int64_t i = 0; i < pool.size(); ++i) {
                    Node3D *c_node = Object::cast_to<Node3D>(pool[i].get_validated_object());
                    if (!c_node)
                        continue;
                    if (i >= active_n) {
                        c_node->set_visible(false);
                        continue;
                    }
                    Dictionary pt = draw_particles[i];
                    Vector3 pos_g = space.xform(NBNativeValues::unreal_to_godot(
                        NBNativeValues::vector3(pt.get("position", Vector3()))));
                    Vector3 sc = NBNativeValues::vector3(pt.get("mesh_scale", Vector3(1, 1, 1)));
                    Basis basis = space.basis.orthonormalized().scaled(
                        Vector3(std::max(0.001, std::abs(double(sc.x))),
                                std::max(0.001, std::abs(double(sc.y))),
                                std::max(0.001, std::abs(double(sc.z)))));
                    c_node->set_global_transform(Transform3D(basis, pos_g));
                    c_node->set_visible(true);
                }
                continue;
            }
            if (type == "VolumeRenderer") {
                bool vis = bool(source->get("enabled")) &&
                           bool(host->call("_render_emitter_visible", emitter)) &&
                           !bool(emitter.get("curve_parameters_invalid", false));
                if (vis) {
                    // Volume carriers bypass particle filtering, but still obey live host bindings.
                    Dictionary config = NBNativeRendererFilter::configuration(source, Dictionary());
                    const Dictionary values = renderer_host_values(emitter, instance_params, host->get("_system_variables"));
                    const String enabled = config.get("enabled_name", "None");
                    // Legacy payloads can omit the compiled host column. Keep the authored default then.
                    if (!values.has(enabled) && enabled.contains(".") && !NBNativeRendererFilter::host(enabled) &&
                        !values.has(String("Emitter.") + enabled.substr(enabled.find(".") + 1)))
                        config["enabled_name"] = "None";
                    vis = bool(NBNativeRendererFilter::apply(config, Array(), values).get("all_visible", false));
                }
                instance->set_visible(vis);
                Array volume_materials = renderer.get("materials", Array());
                Ref<ShaderMaterial> volume_mat;
                if (!volume_materials.is_empty()) volume_mat = volume_materials[0];
                if (vis && volume_mat.is_valid() && volume_mat->has_meta("_nb_grid_box")) {
                    auto *proxy = Object::cast_to<MultiMeshInstance3D>(instance);
                    Dictionary material_program = volume_mat->get_meta("angara_fx_material_program", Dictionary());
                    Array bindings = material_program.get("bindings", Array());
                    // Smoke and occupancy textures can follow the simulation
                    // texture in compiler order. Only the latter owns the grid.
                    Ref<Resource> tex;
                    bool ambiguous_grid = false;
                    bool declared_grid = false;
                    for (int i = 0; i < bindings.size(); ++i) {
                        Dictionary binding = bindings[i];
                        if (String(binding.get("kind", "")) != "volume_texture")
                            continue;
                        // A missing VolumeTex must not silently alias a second
                        // emitter's auxiliary color or occupancy grid.
                        const bool primary = String(binding.get("parameter", "")) == "VolumeTex";
                        declared_grid |= primary;
                        Ref<Resource> bound = volume_mat->get_shader_parameter(binding["uniform"]);
                        if (bound.is_null() || !bound->has_meta("_nb_grid_extent_cm"))
                            continue;
                        if (primary) {
                            declared_grid = false;
                            tex = bound;
                            ambiguous_grid = false;
                            break;
                        }
                        if (tex.is_null())
                            tex = bound;
                        else if (bound != tex)
                            ambiguous_grid = true;
                    }
                    if (ambiguous_grid || declared_grid)
                        tex.unref();
                    const Dictionary sites = volume_mat->get_meta("_nb_live_volume_sites", Dictionary());
                    if (proxy && (declared_grid || sites.has("VolumeTex")) &&
                        (tex.is_null() || !tex->has_meta("_nb_grid_extent_cm"))) {
                        // A failed publication invalidates last frame's box and cache.
                        volume_mat->set_shader_parameter("nb_volume_has_box", false);
                        volume_mat->set_shader_parameter("nb_volume_has_cache_box", false);
                        volume_mat->set_shader_parameter("nb_volume_has_component", false);
                        volume_mat->set_shader_parameter("nb_incident_cache", Variant());
                        volume_mat->set_shader_parameter("nb_cache_inverse_exposure", 0.0);
                        proxy->set_visible(false);
                        continue;
                    }
                    if (proxy && tex.is_valid() && tex->has_meta("_nb_grid_extent_cm")) {
                        if (volume_mat->has_meta("_nb_legacy_volume_sample"))
                            volume_mat->set_shader_parameter("nb_paired_rg", tex->get_meta("_nb_grid_paired_rg", false));
                        Vector3 extent = tex->get_meta("_nb_grid_extent_cm");
                        volume_mat->set_shader_parameter("nb_volume_local_size_cm", Vector3(extent.y, extent.z, extent.x));
                        const Dictionary resolution_binding = source->call("get_input", "VolumeResolutionMaxAxisBinding", Dictionary());
                        Vector4 march;
                        if (String(resolution_binding.get("dataSetName", "")) == "NumCellsMaxAxisScalar" &&
                            bool(resolution_binding.get("bBindingExistsOnSource", false))) {
                            const double cells = tex->get_meta("_nb_grid_max_axis", 0.0);
                            const double step = source->call("get_input", "StepFactor", 1.0);
                            const double longest = extent[extent.max_axis_index()];
                            if (cells > 0 && longest > 0 && step > 0) {
                                const Vector3 dims = ((extent * (1.0f / float(longest))) * float(cells)).ceil();
                                // The proxy box uses Godot axes Y,Z,X of the UE grid.
                                march = Vector4(dims.y, dims.z, dims.x, step);
                            }
                        }
                        volume_mat->set_shader_parameter("nb_volume_voxels_step", march);
                        // Never carry the previous publication's cache over to a new
                        // grid. A missing or stale cache uses the live light pass.
                        const Dictionary lighting = tex->get_meta("_nb_incident_lighting", Dictionary());
                        Ref<Texture3D> cache = lighting.get("texture", Variant());
                        const double exposure = lighting.get("pre_exposure", 0.0);
                        const int64_t generation = tex->get_meta("_nb_grid_generation", -1);
                        if (generation < 0 || cache.is_null() || cache->get_depth() < 1 || int64_t(lighting.get("generation", -1)) != generation ||
                            !std::isfinite(exposure) || exposure <= 0.0)
                            cache.unref();
                        volume_mat->set_shader_parameter("nb_incident_cache", cache);
                        volume_mat->set_shader_parameter("nb_cache_inverse_exposure", cache.is_valid() ? 1.0 / exposure : 0.0);
                        Dictionary resolved = volume_mat->get_meta("_nb_volume_switches", Dictionary());
                        const Vector3 pivot = tex->get_meta("_nb_grid_local_pivot", Vector3(0.5,0.5,0.5));
                        const Vector3 origin_offset = (Vector3(0.5,0.5,0.5)-pivot)*extent;
                        Vector4 rows[4];
                        for (int i=0; i<4; ++i)
                            rows[i] = tex->get_meta(String("_nb_grid_row") + String::num_int64(i));
                        for (int i=0; i<bindings.size(); ++i) {
                            Dictionary binding = bindings[i];
                            String key = binding.get("parameter", "");
                            if (key == "LocalPivot")
                                volume_mat->set_shader_parameter(binding["uniform"], Vector4(pivot.x,pivot.y,pivot.z,1));
                            if (key == "WorldGridExtents")
                                volume_mat->set_shader_parameter(binding["uniform"], Vector4(extent.x,extent.y,extent.z,0));
                            for (int j=0; j<4; ++j)
                                if (key == String("WorldToLocal") + String::num_int64(j))
                                    // A centered legacy graph adds 0.5 after normalization.
                                    // Convert only its translation, leaving the proxy in the
                                    // same world-space box as the selected grid transform.
                                    volume_mat->set_shader_parameter(binding["uniform"],
                                        j == 3 && bool(resolved.get("Use Legacy Transform", true))
                                            ? rows[j] - Vector4(origin_offset.x,origin_offset.y,origin_offset.z,0)
                                            : rows[j]);
                        }
                        // Godot constructs Basis from columns. UE evaluates row vectors
                        // against these rows, so each row is one transformed basis axis.
                        Basis w2l(Vector3(rows[0].x,rows[0].y,rows[0].z),Vector3(rows[1].x,rows[1].y,rows[1].z),
                                  Vector3(rows[2].x,rows[2].y,rows[2].z));
                        if (Math::abs(w2l.determinant()) > 1e-8 && extent.min_axis_index() >= 0 &&
                            extent[extent.min_axis_index()] > 0) {
                            Basis inverse = w2l.inverse();
                            Basis ue_to_gd(Vector3(0,0,-1),Vector3(1,0,0),Vector3(0,1,0));
                            Vector3 center = inverse.xform(origin_offset - Vector3(rows[3].x,rows[3].y,rows[3].z));
                            Basis axes = ue_to_gd * inverse * ue_to_gd.transposed();
                            Transform3D transform(axes.scaled_local(Vector3(extent.y,extent.z,extent.x)*0.01),
                                                  ue_to_gd.xform(center)*0.01);
                            // NiagaraRendererVolumes marches the scene proxy's local
                            // bounds. The published field and cache keep their own UVW.
                            const Transform3D grid_transform = transform;
                            const Dictionary policy = host->get("_native_bounds_result");
                            const Dictionary bounds = policy.get("primitive_local_bounds_cm", Dictionary());
                            if (bool(policy.get("verified", false)) && bool(bounds.get("valid", false)) &&
                                NBNativeComponentBounds::valid_box(bounds)) {
                                const AABB local = NBNativeComponentBounds::aabb(bounds);
                                const Vector3 size(local.size.y, local.size.z, local.size.x);
                                if (size[size.min_axis_index()] > 0) {
                                    transform = Transform3D(Basis().scaled(size * 0.01), ue_to_gd.xform(local.get_center()) * 0.01);
                                    volume_mat->set_shader_parameter("nb_volume_local_size_cm", size);
                                }
                            }
                            Ref<MultiMesh> box = proxy->get_multimesh();
                            if (box->get_instance_count() == 0) box->set_instance_count(1);
                            box->set_instance_transform(0, transform);
                            // Fragment MODEL_MATRIX can omit MultiMesh instance transforms.
                            // This one-instance carrier owns its material and local unit box.
                            const Transform3D component = proxy->get_global_transform();
                            const Transform3D world = component * transform;
                            Transform3D cache_world = component * grid_transform;
                            Ref<NBNativeGPUBackend> backend = emitter.get("gpu", Variant());
                            if (backend.is_valid() && cache.is_valid() && !transform.is_equal_approx(grid_transform)) {
                                const Transform3D box_to_grid = grid_transform.affine_inverse() * transform;
                                // Scene light positions were collected relative to the
                                // emitter's authored domain, in local Godot meters.
                                const Dictionary volume_plan = emitter["plan"];
                                Ref<Resource> owner = volume_plan["source"];
                                const AABB domain = owner->get_meta("gas_domain", AABB());
                                const Transform3D lighting_box(transform.basis, transform.origin - domain.get_center());
                                if (box_to_grid.is_finite() && backend->align_volume_cache(tex, lighting_box, box_to_grid))
                                    cache_world = world;
                            }
                            const bool cache_valid = cache_world.is_finite() && cache_world.basis.determinant() != 0.0f;
                            if (cache_valid)
                                volume_mat->set_shader_parameter("nb_volume_world_to_cache", cache_world.affine_inverse());
                            volume_mat->set_shader_parameter("nb_volume_has_cache_box", cache_valid);
                            const bool invertible = world.is_finite() && world.basis.determinant() != 0.0f;
                            if (invertible) {
                                volume_mat->set_shader_parameter("nb_volume_world_to_box", world.affine_inverse());
                                volume_mat->set_shader_parameter("nb_volume_component_to_world", component);
                            }
                            volume_mat->set_shader_parameter("nb_volume_has_component", invertible);
                            volume_mat->set_shader_parameter("nb_volume_has_box", invertible);
                            box->set_visible_instance_count(1);
                        }
                    }
                }
                Variant vseq = source->call("get_input", "VolumeSequence", Variant());
                Object *vseq_obj = vseq.get_type() == Variant::OBJECT ? vseq.get_validated_object() : nullptr;
                if (vis && vseq_obj && vseq_obj->has_method("set_time") && vseq_obj->has_method("get_texture")) {
                    vseq_obj->call("set_time", sim_time);
                    Variant tex = vseq_obj->call("get_texture");
                    Array materials = renderer.get("materials", Array());
                    for (int slot = 0; slot < materials.size(); ++slot) {
                        Ref<ShaderMaterial> mat = materials[slot];
                        if (mat.is_valid()) {
                            mat->set_shader_parameter("volume_texture", tex);
                            mat->set_shader_parameter("simulation_time", sim_time);
                        }
                    }
                }
                continue;
            }
            auto *multi_instance = Object::cast_to<MultiMeshInstance3D>(instance);
            Ref<MultiMesh> multimesh = multi_instance->get_multimesh();
            if (draw_particles.is_empty() && !bool(renderer.get("binding_invalid", false))) {
                if (multimesh->get_visible_instance_count() != 0)
                    multimesh->set_visible_instance_count(0);
                if (instance->is_visible())
                    instance->set_visible(false);
                continue;
            }
            Array materials = renderer["materials"];
            for (int slot = 0; slot < materials.size(); ++slot) {
                Ref<ShaderMaterial> material = materials[slot];
                if (material.is_valid())
                    material->set_shader_parameter("simulation_time", mat_time);
            }
            if (draw_particles.size() > int64_t(renderer["capacity"])) {
                const int64_t limit = NBNativeParticleView::emitter_capacity(emitter["plan"], host->get("max_particles_per_emitter"));
                int64_t capacity = std::max<int64_t>(draw_particles.size(), std::min(limit, std::max<int64_t>(16, draw_particles.size() * 2)));
                renderer["capacity"] = capacity;
                multimesh->set_instance_count(capacity);
                int64_t width = std::min(capacity * 6, int64_t(1024));
                int64_t height = (capacity * 6 + width - 1) / width;
                Ref<Image> image = Image::create_empty(width, height, false, Image::FORMAT_RGBAF);
                renderer["attributes_image"] = image;
                Ref<ImageTexture> texture = renderer["attributes_texture"];
                texture->set_image(image);
                renderer.erase("_cached_multimesh_buffer");
                renderer.erase("_cached_multimesh_id");
                renderer.erase("_cached_attributes_bytes");
                renderer.erase("_cached_attributes_image_id");
            }
            multimesh->set_visible_instance_count(draw_particles.size());
            instance->set_visible(bool(source->get("enabled")) &&
                                  bool(host->call("_render_emitter_visible", emitter)) &&
                                  !bool(renderer.get("binding_invalid", false)) &&
                                  !bool(emitter.get("curve_parameters_invalid", false)));
            if (bool(renderer.get("binding_invalid", false)))
                continue;
            const char *method = is_mesh ? "_sync_mesh_renderer" : "_sync_sprite_renderer";
            host->call(method, emitter, renderer, draw_particles, camera, space);
        }
    }
    mark("individual_renderers_lights");
    if (profile) {
        phases["indiv_lights"] = t_ind_lights;
        phases["indiv_mm_sync"] = t_ind_mm;
    }
    host->call("_sync_refraction", camera);mark("refraction");
    host->call("_sync_particle_lights", camera);mark("particle_light_pass");
    host->call("_sync_native_surface", camera);mark("surface");
    if (revision.is_valid()) {
        revision->last_synced_tick = early_tick;
        revision->last_synced_sim_time = early_sim_time;
        revision->last_synced_material_time = early_mat_time;
        revision->last_synced_render_input_revision = early_input_rev;
        revision->last_synced_emitter_data_hash = early_emitter_data_hash;
        revision->last_synced_camera_id = cam_id;
        revision->last_synced_compositor_id = comp_id;
        revision->last_synced_camera_xform = early_cam_xform;
        revision->last_synced_player_xform = early_host_xform;
        revision->last_synced_user_params_hash = early_params_hash;
        revision->last_synced_visible = visible_in_tree;
        revision->has_synced_state = true;
    }
    if(profile) host->set_meta("angara_fx_renderer_timings_usec",phases);
}

namespace {
Basis pod_ue_axes() {
    return Basis(Vector3(0, 0, -1), Vector3(1, 0, 0), Vector3(0, 1, 0));
}
Basis pod_owner_rotation(const Basis &basis) {
    return Basis(basis.get_column(0).normalized(), basis.get_column(1).normalized(),
                 basis.get_column(2).normalized());
}
Basis pod_mesh_facing_rotation(const NBMeshFacingPod &cfg, const Vector3 &position, const Vector3 &velocity,
                               bool local, const Transform3D &owner, const Transform3D &camera) {
    if (cfg.mode == 0)
        return Basis();
    Basis a = pod_ue_axes(), owner_ue = a.transposed() * owner.basis * a,
          owner_rot(owner_ue.get_column(0).normalized(), owner_ue.get_column(1).normalized(),
                    owner_ue.get_column(2).normalized()),
          to_sim = local ? owner_rot.transposed() : Basis();
    Vector3 world_position = local ? owner.xform(NBNativeValues::unreal_to_godot(position))
                                   : NBNativeValues::unreal_to_godot(position),
            facing;
    if (cfg.mode == 1)
        facing = velocity.length_squared() > 0 ? velocity.normalized() : to_sim.xform(Vector3(0, 0, 1));
    else if (cfg.mode == 2)
        facing = to_sim.xform(a.transposed().xform((camera.origin - world_position).normalized()));
    else
        facing = to_sim.xform(a.transposed().xform(camera.basis.get_column(2)));
    Vector3 x, y, z;
    if (cfg.locked) {
        Vector3 axis = cfg.axis;
        bool world = (cfg.space == 1) || (cfg.space == 0 && !local);
        if (world && local)
            axis = owner_rot.transposed().xform(axis);
        else if (!world && !local)
            axis = owner_rot.xform(axis);
        if (std::abs(facing.dot(axis)) > .99)
            facing = std::abs(axis.z) > .99 ? Vector3(1, 0, 0) : Vector3(0, 0, 1);
        z = axis;
        y = z.cross(facing).normalized();
        x = y.cross(z);
    } else {
        Vector3 reference;
        if (cfg.mode == 3)
            reference = a.transposed().xform(camera.basis.get_column(1));
        else {
            Vector3 world = local ? owner_rot.xform(facing) : facing;
            reference = std::abs(world.z) > .99 ? Vector3(world.z > 0 ? -1 : (world.z < 0 ? 1 : 0), 0, 0)
                                                : Vector3(0, 0, 1);
        }
        reference = to_sim.xform(reference);
        x = facing;
        y = reference.cross(facing).normalized();
        z = x.cross(y);
    }
    return a * Basis(x, y, z) * a.transposed();
}
Transform3D pod_mesh_transform(const NBMeshEntryPod &entry, const NBMeshRow &particle, bool local,
                               const Transform3D &owner, bool has_camera, const Transform3D &cam_xform,
                               double offset) {
    Basis rotation =
        pod_mesh_facing_rotation(entry.facing, particle.position, particle.velocity, local, owner,
                                 has_camera ? cam_xform : Transform3D()) *
        NBNativeValues::unreal_rotation_to_godot(particle.orientation);
    Vector3 source_scale = particle.scale, scale(source_scale.y, source_scale.z, source_scale.x);
    Basis basis = rotation * entry.local_transform.basis.scaled_local(scale);
    Vector3 position = NBNativeValues::unreal_to_godot(particle.position);
    if (has_camera && offset != 0.) {
        Vector3 world = local ? owner.xform(position) : position,
                direction = (cam_xform.origin - world).normalized();
        if (local)
            direction = pod_owner_rotation(owner.basis).transposed().xform(direction);
        position += direction * offset * .01;
    }
    Vector3 pivot = entry.pivot_offset;
    if (entry.pivot_space == 0) {
        position += (rotation * Basis(entry.rotation)).xform(pivot * scale);
    } else {
        if (entry.pivot_space == 1 || (entry.pivot_space == 2 && local))
            pivot = owner.basis.xform(pivot);
        if (local)
            pivot = pod_owner_rotation(owner.basis).transposed().xform(pivot);
        position += pivot;
    }
    Transform3D result(basis, position);
    return local ? owner * result : result;
}
} // namespace

Transform3D NBNativeRendererGeometry::mesh_transform_pod(const NBMeshEntryPod &entry, const NBMeshRow &particle,
                                                         bool local, const Transform3D &owner, bool has_camera,
                                                         const Transform3D &cam_xform, double offset) {
    return pod_mesh_transform(entry, particle, local, owner, has_camera, cam_xform, offset);
}

namespace {
struct NBCachedIndivMesh {
    bool is_fast_mesh = false;
    Dictionary emitter, renderer, plan;
    Ref<Resource> source, em_source;
    String em_display_name, renderer_type;
    uint64_t mm_inst_id = 0;
    Ref<MultiMesh> multimesh;
    Ref<Image> attr_image;
    Ref<ImageTexture> attr_texture;
    std::vector<Ref<ShaderMaterial>> materials;
    bool local = false;
    AABB mesh_aabb;
    uint8_t sort_mode = 0, sort_custom_field = 0;
    String offset_name;
    bool fixed_offset = true, offset_is_zero = true;
    NBMeshEntryPod mesh_entry;
    bool bulk = false, colors = false, custom = false;
    int64_t stride = 12;
    int64_t cached_capacity = 0;
};
struct NBCachedIndivList {
    std::vector<NBCachedIndivMesh> entries;
};
} // namespace

bool NBNativeRendererGeometry::prepare_player_composite_pod(Node3D *host, Camera3D *camera,
                                                            const Ref<Script> &compiler,
                                                            const Dictionary &builtins,
                                                            NBPlayerCompositeJob &out_job) {
    out_job.already_handled = false;
    if (!host || !host->is_inside_tree() || !validate_temporal(host))
        return false;
    Ref<NBNativeEffectRevision> revision = host->get("_saved_revision");
    if (revision.is_null())
        return false;
    const bool visible_in_tree = host->is_visible_in_tree();
    if (!visible_in_tree)
        return false;
    const auto *pstate_pod = NBPlayerStateStore::find(host);
    if (pstate_pod && pstate_pod->force_sync)
        return false;
    if (!pstate_pod || !pstate_pod->scoped_sig_locked || int64_t(host->get("_scoped_signature")) == 0)
        return false;
    if (pstate_pod->has_hybrid_gpu_composites)
        return false;
    Ref<RefCounted> comp_rc = host->get("_composite");
    Ref<NBNativeCompositeRenderer> native_comp = comp_rc;
    if (native_comp.is_null() || native_comp->is_gpu_quad_active())
        return false;
    Ref<Script> comp_script = comp_rc->get_script();
    if (comp_script.is_valid() && comp_script->has_script_method("update"))
        return false;
    Ref<ShaderMaterial> comp_mat = native_comp->get_material();
    if (comp_mat.is_valid() && comp_mat->has_meta("angara_fx_gpu_quad_mode"))
        return false;

    Engine *eng = Engine::get_singleton();
    const uint64_t cur_frame = eng ? eng->get_process_frames() : 0;
    uint64_t cam_id = camera ? camera->get_instance_id() : 0;
    uint64_t comp_id = 0;
    Ref<Resource> compositor = scene_compositor(camera);
    comp_id = compositor.is_valid() ? compositor->get_instance_id() : 0;
    const Transform3D early_cam_xform = camera ? camera->get_global_transform() : Transform3D();
    const Transform3D early_host_xform = host->get_global_transform();
    const int64_t early_tick = int64_t(host->get("_tick"));
    const double early_sim_time = double(host->get("simulation_time"));
    double early_mat_time = early_sim_time;
    {
        Ref<RefCounted> sc = host->get("_source_clock");
        if (sc.is_valid())
            early_mat_time = std::max(early_mat_time, double(sc->get("engine_age")));
    }
    if (host->has_meta("_nb_material_time_override")) {
        Variant mt_override = host->get_meta("_nb_material_time_override");
        if (mt_override.get_type() == Variant::FLOAT || mt_override.get_type() == Variant::INT)
            early_mat_time = double(mt_override);
    }
    const int64_t early_input_rev = pstate_pod->render_input_revision;
    const int64_t early_params_hash = Dictionary(host->get("user_parameters")).hash();
    if (!revision->has_synced_state || early_params_hash != revision->last_synced_user_params_hash ||
        early_input_rev != revision->last_synced_render_input_revision)
        return false;
    uint64_t early_emitter_data_hash = revision->last_synced_emitter_data_hash;
    if (revision->last_synced_visible && early_tick > 0 && early_tick == revision->last_synced_tick &&
        early_sim_time == revision->last_synced_sim_time &&
        early_mat_time == revision->last_synced_material_time &&
        cam_id == revision->last_synced_camera_id &&
        comp_id == revision->last_synced_compositor_id &&
        early_cam_xform == revision->last_synced_camera_xform &&
        early_host_xform == revision->last_synced_player_xform) {
        Array early_emitters = host->get("_emitters");
        uint64_t h = 1469598103934665603ULL;
        for (int i = 0; i < early_emitters.size(); ++i) {
            Dictionary em = early_emitters[i];
            Array p = em.get("particles", Array());
            Variant cols = em.get("native_vm_columns", Variant());
            uint64_t col_id = cols.get_type() == Variant::OBJECT ? uint64_t(cols.get_validated_object()) : 0ULL;
            h = (h ^ uint64_t(p.size())) * 1099511628211ULL;
            h = (h ^ col_id) * 1099511628211ULL;
            if (p.size() > 0) {
                Dictionary first_p = p[0];
                h = (h ^ uint64_t(first_p.hash())) * 1099511628211ULL;
            }
        }
        early_emitter_data_hash = h;
        if (early_emitter_data_hash == revision->last_synced_emitter_data_hash) {
            out_job.already_handled = true;
            return false;
        }
    }

    // Validate all composite contexts are POD-eligible BEFORE mutating any host state!
    Array raw_contexts = host->get("_composite_contexts");
    NBShapePointers quad_shape;
    if (!native_comp->get_cached_quad_shape(quad_shape))
        return false;
    if (!revision->composite_contexts_pod_checked) {
        bool all_static_ok = true;
        bool any_curve_invalid = false;
        for (int n = 0; n < raw_contexts.size(); ++n) {
            Dictionary state = raw_contexts[n], emitter = state["emitter"], renderer = state["renderer"];
            if (bool(emitter.get("curve_parameters_invalid", false))) {
                any_curve_invalid = true;
                continue;
            }
            const int64_t kind = state["kind"];
            if (kind != 1 && kind != 3) {
                all_static_ok = false;
                break;
            }
            Dictionary plan = emitter["plan"];
            Dictionary layouts = plan.get("renderer_attributes", Dictionary());
            Ref<Resource> renderer_source = renderer["source"];
            Dictionary layout = layouts.get(renderer_source, Dictionary());
            if (bool(layout.get("emitter_source", false))) {
                all_static_ok = false;
                break;
            }
            if (kind == 3) {
                Dictionary binding = renderer.get("mesh_binding", Dictionary());
                Ref<Resource> entry = binding.get("entry", Variant());
                if (entry.is_null()) {
                    all_static_ok = false;
                    break;
                }
            }
        }
        if (!all_static_ok) {
            if (!any_curve_invalid) {
                revision->composite_contexts_pod_checked = true;
                revision->composite_contexts_pod_eligible = false;
            }
            return false;
        }
        if (!any_curve_invalid) {
            revision->composite_contexts_pod_checked = true;
            revision->composite_contexts_pod_eligible = true;
        }
    } else if (!revision->composite_contexts_pod_eligible) {
        return false;
    }
    for (int n = 0; n < raw_contexts.size(); ++n) {
        Dictionary state = raw_contexts[n], emitter = state["emitter"];
        if (bool(emitter.get("curve_parameters_invalid", false)))
            continue;
        if (NBNativeParticleView::for_emitter(emitter).is_null() &&
            !Array(emitter.get("particles", Array())).is_empty())
            return false;
    }

    // All checks passed: commit to POD parallel path for this player!
    NBNativeEffectRevision::RevisionScope saved_graph_scope(revision.ptr());
    revision->frame_material_signatures.clear();
    revision->frame_validated_materials.clear();
    revision->frame_live_values.clear();
    revision->frame_shader_params.clear();
    Dictionary instance_params;
    if (cur_frame != 0 && revision->last_params_frame == cur_frame) {
        instance_params = host->get("_instance_parameters");
    } else {
        instance_params = NBNativeEffectRevision::parameters(host, compiler);
        host->set("_instance_parameters", instance_params);
        revision->last_params_frame = cur_frame;
    }
    if (cur_frame == 0 || revision->last_curves_frame != cur_frame) {
        if (compiler.is_valid())
            NBNativeEffectController::refresh_curves(host, compiler->get("GPUProgram"));
        revision->last_curves_frame = cur_frame;
    }
    NBNativeEffectController::sync_primitive_bounds(host);
    bind_emitter_material_parameters(host->get("_emitters"), instance_params, host->get("_system_variables"));
    static const bool physical_light_units = bool(ProjectSettings::get_singleton()->get_setting_with_override(
        "rendering/lights_and_shadows/use_physical_light_units"));
    native_comp->material_view(camera, physical_light_units);
    {
        auto &pst_mt = NBPlayerStateStore::get(host);
        pst_mt.resolved_material_time = early_mat_time;
        pst_mt.has_resolved_material_time = true;
    }

    Ref<RefCounted> native_bounds = host->get("_native_bounds");
    if (native_bounds.is_valid()) {
        Ref<NBNativeComponentBounds> native_cb = native_bounds;
        Dictionary stepped = (native_cb.is_valid() && native_cb->get_script().get_validated_object() == nullptr)
                                 ? native_cb->step(Array(), early_host_xform, 0., false, false)
                                 : Dictionary(native_bounds->call("step", Array(), early_host_xform, 0., false, false));
        host->set("_native_bounds_result", stepped);
        if (!Array(host->get("_native_bounds_omitted")).is_empty() && bool(stepped.get("verified", false)))
            NBNativeEffectController::mark_partial_bounds(host);
    }
    Dictionary bounds_result = host->get("_native_bounds_result"), status = host->get("_scoped_status");
    status["native_bounds"] = bounds_result;
    const bool bounds_verified = bounds_result.get("verified", false);
    status["bounds_history_verified"] = bounds_verified;
    status["bounds_mode"] = bounds_verified ? "native_component_history" : "current_geometry_union";

    out_job.host = host;
    out_job.revision = revision;
    out_job.native_composite = native_comp;
    out_job.owner = early_host_xform;
    out_job.has_camera = (camera != nullptr);
    out_job.cam_xform = early_cam_xform;
    out_job.cam_pos = camera ? early_cam_xform.origin : Vector3();
    out_job.cam_fwd = camera ? early_cam_xform.basis.get_column(2) : Vector3();
    out_job.cam_id = cam_id;
    out_job.comp_id = comp_id;
    out_job.early_tick = early_tick;
    out_job.early_sim_time = early_sim_time;
    out_job.early_mat_time = early_mat_time;
    out_job.early_input_rev = early_input_rev;
    out_job.early_emitter_data_hash = early_emitter_data_hash;
    out_job.early_params_hash = early_params_hash;
    out_job.visible_in_tree = visible_in_tree;
    out_job.bounds_verified = bounds_verified;
    out_job.bounds_override = bounds_verified ? bounds_result["world_bounds_godot"] : Variant();
    out_job.refractive_slot_mask = native_comp->get_refractive_slot_mask();
    out_job.quad_shape = std::move(quad_shape);
    out_job.computed_bounds.reset();
    out_job.contexts.clear();
    out_job.contexts.reserve(size_t(raw_contexts.size()));

    const bool filter_enabled = bool(host->get("_render_filter_enabled"));
    const PackedStringArray emitter_filter =
        filter_enabled ? PackedStringArray(host->get("_render_emitter_filter")) : PackedStringArray();
    const bool stock_compiler =
        compiler.is_valid() && compiler->get_path() == "res://addons/angara_fx/compiler/effect_compiler.gd";
    Dictionary ctx_frame;
    bool ctx_frame_ready = false;
    auto get_ctx_frame = [&]() -> const Dictionary & {
        if (!ctx_frame_ready) {
            ctx_frame["system"] = host->get("_system_state");
            ctx_frame["parameters"] = instance_params;
            ctx_frame["tick"] = early_tick;
            ctx_frame["batch"] = host->get("_context_batch_active");
            ctx_frame["epoch"] = host->get("_context_epoch");
            ctx_frame["simulation_time"] = early_sim_time;
            ctx_frame["source_transform"] = host->get("_step_source_end");
            ctx_frame["spawning"] = false;
            ctx_frame["spawn_execution"] = false;
            ctx_frame_ready = true;
        }
        return ctx_frame;
    };

    struct NBCachedCompositeCtx {
        Dictionary emitter, renderer;
        Ref<Resource> source, em_source;
        String em_display_name;
        int64_t kind = 1;
        int64_t context_slot = 0;
        bool local = false;
        AABB mesh_aabb;
        uint8_t sort_mode = 0;
        uint8_t sort_custom_field = 0;
        String offset_name;
        bool fixed_offset = true;
        bool offset_is_zero = true;
        bool trivial_rows = false;
        NBMeshEntryPod mesh_entry;
        NBShapePointers mesh_shape;
        bool has_mesh_shape = false;
        NBSpriteFrame base_sprite_frame;
        bool has_custom_sprite_attrs = false;
        bool coverage_enabled = false;
        Color coverage_blend;
    };

    auto cached_vec = std::static_pointer_cast<std::vector<NBCachedCompositeCtx>>(revision->cached_composite_ctxs);
    if (!cached_vec) {
        cached_vec = std::make_shared<std::vector<NBCachedCompositeCtx>>();
        cached_vec->reserve(size_t(raw_contexts.size()));
        for (int n = 0; n < raw_contexts.size(); ++n) {
            Dictionary state = raw_contexts[n], emitter = state["emitter"], renderer = state["renderer"];
            Object *obj = renderer.get("instance", Variant());
            if (bool(renderer.get("scoped_hidden", false))) {
                if (auto *inst = Object::cast_to<Node3D>(obj)) {
                    if (inst->is_visible())
                        inst->set_visible(false);
                }
            }
            NBCachedCompositeCtx cc;
            cc.emitter = emitter;
            cc.renderer = renderer;
            Dictionary plan = emitter["plan"];
            cc.source = renderer["source"];
            cc.em_source = plan["source"];
            cc.em_display_name = String(cc.em_source->get("display_name"));
            cc.kind = state["kind"];
            cc.context_slot = state["context_slot"];
            cc.local = bool(plan["local_space"]);
            cc.mesh_aabb = renderer["mesh_aabb"];
            cc.sort_mode = NBRendererRows::resolve_sort_policy(cc.source, cc.sort_custom_field);
            if (stock_compiler && cc.source.is_valid()) {
                uint64_t rid = cc.source->get_instance_id();
                auto found = revision->saved_camera_offsets.find(rid);
                if (found != revision->saved_camera_offsets.end())
                    cc.offset_name = found->second;
                else {
                    cc.offset_name = compiler->call("renderer_camera_offset_reference", cc.source);
                    revision->saved_camera_offsets.emplace(rid, cc.offset_name);
                }
            } else {
                cc.offset_name = compiler->call("renderer_camera_offset_reference", cc.source);
            }
            cc.fixed_offset = !cc.offset_name.begins_with("Particles.");
            cc.offset_is_zero = cc.fixed_offset && (cc.offset_name.is_empty() || cc.offset_name == "None");
            Dictionary filters = plan.get("renderer_filters", Dictionary()),
                       layouts = plan.get("renderer_attributes", Dictionary()),
                       fcfg = filters.get(cc.source, Dictionary()),
                       acfg = layouts.get(cc.source, Dictionary());
            String en_name = fcfg.get("enabled_name", "None");
            const bool needs_host_filter = (!en_name.is_empty() && en_name != "None") || bool(fcfg.get("host_tag", false)) || bool(fcfg.get("static_disabled", false));
            const bool tagged = bool(fcfg.get("particle_tag", false));
            const bool has_fields = !Array(acfg.get("fields", Array())).is_empty();
            const bool has_attr_errs = !Array(acfg.get("errors", Array())).is_empty();
            cc.trivial_rows = !needs_host_filter && !tagged && !has_fields && !has_attr_errs;
            if (cc.kind == 3) {
                Dictionary binding = renderer.get("mesh_binding", Dictionary());
                Ref<Resource> entry = binding.get("entry", Variant());
                cc.mesh_entry.source_index = int64_t(binding.get("source_index", 0));
                cc.mesh_entry.local_transform = entry->get("local_transform");
                cc.mesh_entry.pivot_offset = entry->get("pivot_offset");
                String ps = entry->get("pivot_space");
                cc.mesh_entry.pivot_space = ps == "Mesh" ? 0 : (ps == "Local" ? 1 : (ps == "Simulation" ? 2 : 3));
                cc.mesh_entry.rotation = Quaternion(entry->get("rotation"));
                Dictionary fc = binding.get("facing", Dictionary());
                String fm = fc.get("mode", "Default");
                cc.mesh_entry.facing.mode = fm == "Velocity" ? 1 : (fm == "CameraPosition" ? 2 : (fm == "CameraPlane" ? 3 : 0));
                cc.mesh_entry.facing.locked = bool(fc.get("locked", false));
                cc.mesh_entry.facing.axis = fc.get("axis", Vector3(0, 0, 1));
                String fs = fc.get("space", "Simulation");
                cc.mesh_entry.facing.space = fs == "World" ? 1 : (fs == "Local" ? 2 : 0);
                const uint64_t shape_key = (cc.source.is_valid() ? cc.source->get_instance_id() : uint64_t(n)) ^
                                           (uint64_t(cc.context_slot) << 48);
                cc.has_mesh_shape = native_comp->get_cached_mesh_shape(shape_key, Array(state["arrays"]), cc.mesh_shape);
            } else {
                cc.base_sprite_frame = prepare_sprite_frame(renderer, camera, Transform3D());
                cc.has_custom_sprite_attrs =
                    (cc.base_sprite_frame.facing_attribute.get_type() == Variant::STRING &&
                     !String(cc.base_sprite_frame.facing_attribute).is_empty()) ||
                    (cc.base_sprite_frame.alignment_attribute.get_type() == Variant::STRING &&
                     !String(cc.base_sprite_frame.alignment_attribute).is_empty()) ||
                    (cc.base_sprite_frame.velocity_attribute.get_type() == Variant::STRING &&
                     !String(cc.base_sprite_frame.velocity_attribute).is_empty());
                Dictionary cov = renderer.get("pixel_coverage", Dictionary());
                cc.coverage_enabled = bool(cov.get("enabled", false));
                if (cc.coverage_enabled)
                    cc.coverage_blend = cov["blend"];
            }
            cached_vec->push_back(std::move(cc));
        }
        revision->cached_composite_ctxs = cached_vec;
    }

    const Basis conv(Vector3(0, 0, -1), Vector3(1, 0, 0), Vector3(0, 1, 0));
    const Basis conv_inv = conv.inverse();
    const Basis cam_view = camera ? early_cam_xform.basis : Basis();
    const Vector3 cam_pos_g = camera ? early_cam_xform.origin : Vector3();
    const Vector3 cam_view_right = conv_inv.xform(cam_view.get_column(0));
    const Vector3 cam_view_up = conv_inv.xform(cam_view.get_column(1));
    const Vector3 cam_view_fwd = conv_inv.xform(-cam_view.get_column(2));
    const Basis local_vec_xform = conv_inv * early_host_xform.basis * conv;
    const Basis world_vec_xform = conv_inv * conv;
    bool cov_cam_computed = false;
    bool cov_cam_valid = false;
    double cov_cam_width = 0., cov_cam_scale = 0.;
    Vector3 cov_cam_fwd;

    for (size_t ci = 0; ci < cached_vec->size(); ++ci) {
        const NBCachedCompositeCtx &cc = (*cached_vec)[ci];
        if (bool(cc.emitter.get("curve_parameters_invalid", false)))
            continue;
        if (cc.kind == 3 && !cc.has_mesh_shape)
            continue;
        NBCompositeContextPod ctx;
        if (cc.trivial_rows) {
            Ref<NBNativeParticleView> cview = NBNativeParticleView::for_emitter(cc.emitter);
            if (cview.is_null())
                continue;
            const int64_t cnt = cview->get_count();
            if (cnt == 0) {
                if (cc.emitter.has("renderer_filter_keys"))
                    renderer_view_errors(host, cc.emitter, cc.source, Array());
                continue;
            }
            const Array &verrs = cview->get_errors();
            if (!verrs.is_empty()) {
                renderer_view_errors(host, cc.emitter, cc.source, verrs);
                continue;
            }
            if (cc.emitter.has("renderer_filter_keys"))
                renderer_view_errors(host, cc.emitter, cc.source, Array());
            ctx.rows.source = cview;
            ctx.trivial_lane_count = cnt;
        } else {
            Ref<NBNativeParticleView> cview = NBNativeParticleView::for_emitter(cc.emitter);
            if (cview.is_null())
                continue;
            NBRendererRows rows = NBNativeRendererViews::resident_rows(
                cc.emitter, cc.source, instance_params, early_host_xform.origin, get_ctx_frame(), builtins);
            if (rows.source.is_null())
                continue;
            renderer_view_errors(host, cc.emitter, cc.source, rows.errors);
            if (!rows.errors.is_empty() || rows.rows.empty())
                continue;
            ctx.rows = std::move(rows);
        }

        const int64_t lane_count = ctx.trivial_lane_count > 0 ? ctx.trivial_lane_count : int64_t(ctx.rows.rows.size());
        ctx.kind = cc.kind;
        ctx.context_slot = cc.context_slot;
        ctx.visible = bool(cc.em_source->get("enabled")) &&
                      (!filter_enabled || emitter_filter.has(cc.em_display_name));
        ctx.local = cc.local;
        ctx.space = cc.local ? early_host_xform : Transform3D();
        ctx.mesh_aabb = cc.mesh_aabb;
        const auto &ch = ctx.rows.source->common_handles();
        ctx.sort_mode = cc.sort_mode;
        ctx.sort_custom_field = cc.sort_custom_field;
        if (ctx.sort_mode != 0 && lane_count >= 2) {
            const bool spatial = (ctx.sort_mode == 1 || ctx.sort_mode == 2);
            ctx.sort_pos_h = spatial ? ch.position : -1;
            ctx.sort_id_h = ch.id;
            ctx.sort_custom_h = spatial ? -1
                                        : (ctx.sort_custom_field == 1   ? ch.age
                                           : ctx.sort_custom_field == 2 ? ch.lifetime
                                           : ctx.sort_custom_field == 3 ? ch.id
                                                                        : ch.normalized_age);
        }
        ctx.fixed_offset = cc.fixed_offset;
        ctx.shared_offset = (cc.fixed_offset && !cc.offset_is_zero)
                                ? camera_offset(cc.offset_name, Dictionary(), cc.emitter, get_ctx_frame(), builtins)
                                : 0.;
        if (!cc.fixed_offset) {
            if (cc.offset_name == "Particles.SpriteRotation")
                ctx.offset_h = ctx.rows.source->binding_handle(cc.offset_name, builtins);
            else if (builtins.has(cc.offset_name))
                ctx.offset_h = ctx.rows.source->field_handle(Array(builtins[cc.offset_name])[1]);
            else
                ctx.offset_h = ctx.rows.source->attribute_handle(cc.offset_name);
        }
        ctx.color_h = ch.color;
        ctx.subimage_h = ch.subimage;
        ctx.random_h = ch.random;
        ctx.age_h = ch.normalized_age;
        ctx.dyn_h[0] = ch.dyn[0];
        ctx.dyn_h[1] = ch.dyn[1];
        ctx.dyn_h[2] = ch.dyn[2];
        ctx.dyn_h[3] = ch.dyn[3];

        if (cc.kind == 3) {
            ctx.mesh_index_h = ch.mesh_index;
            ctx.pos_h = ch.position;
            ctx.vel_h = ch.velocity;
            ctx.scale_h = ch.mesh_scale;
            ctx.orient_h = ch.mesh_orientation;
            ctx.mesh_entry = cc.mesh_entry;
            ctx.mesh_shape = cc.mesh_shape;
        } else {
            ctx.sprite_frame = cc.base_sprite_frame;
            ctx.sprite_frame.space = ctx.space;
            ctx.sprite_frame.inverse = conv_inv;
            ctx.sprite_frame.view = cam_view;
            ctx.sprite_frame.vector_transform = cc.local ? local_vec_xform : world_vec_xform;
            ctx.sprite_frame.has_camera = (camera != nullptr);
            ctx.sprite_frame.camera_position = cam_pos_g;
            ctx.sprite_frame.view_right = cam_view_right;
            ctx.sprite_frame.view_up = cam_view_up;
            ctx.sprite_frame.view_forward = cam_view_fwd;
            if (!cc.has_custom_sprite_attrs) {
                ctx.sprite_cols.view = ctx.rows.source;
                ctx.sprite_cols.position = ch.position;
                ctx.sprite_cols.size = ch.size;
                ctx.sprite_cols.pivot = ch.pivot;
                ctx.sprite_cols.alignment = ch.alignment;
                ctx.sprite_cols.velocity = ch.velocity;
                ctx.sprite_cols.rotation = ch.rotation;
                ctx.sprite_cols.uv_x = ch.uv_x;
                ctx.sprite_cols.uv_y = ch.uv_y;
                ctx.sprite_cols.custom_facing = -1;
                ctx.sprite_cols.custom_alignment = -1;
                ctx.sprite_cols.custom_velocity = -1;
            } else {
                ctx.sprite_cols = sprite_columns(ctx.sprite_frame, ctx.rows.source);
            }
            if (cc.coverage_enabled) {
                if (!cov_cam_computed) {
                    cov_cam_computed = true;
                    if (camera && camera->get_projection() != Camera3D::PROJECTION_ORTHOGONAL) {
                        if (Viewport *vp = camera->get_viewport()) {
                            cov_cam_width = coverage_raster_width(vp);
                            cov_cam_scale = camera->get_camera_projection().columns[0].x;
                            if (cov_cam_width > 0. && cov_cam_scale > 0.) {
                                cov_cam_valid = true;
                                cov_cam_fwd = -cam_view.get_column(2).normalized();
                            }
                        }
                    }
                }
                if (cov_cam_valid) {
                    ctx.coverage_frame.enabled = true;
                    ctx.coverage_frame.width = cov_cam_width;
                    ctx.coverage_frame.scale = cov_cam_scale;
                    ctx.coverage_frame.camera_position = cam_pos_g;
                    ctx.coverage_frame.forward = cov_cam_fwd;
                    ctx.coverage_frame.blend = cc.coverage_blend;
                }
            }
        }
        out_job.contexts.push_back(std::move(ctx));
    }
    if (revision->all_lights_verified_empty && revision->non_hidden_emitters_cached &&
        revision->cached_indiv_renderers) {
        auto indiv_cache = std::static_pointer_cast<NBCachedIndivList>(revision->cached_indiv_renderers);
        if (indiv_cache && !indiv_cache->entries.empty()) {
            out_job.indiv_mesh_jobs.reserve(indiv_cache->entries.size());
            for (size_t ci = 0; ci < indiv_cache->entries.size(); ++ci) {
                const auto &cm = indiv_cache->entries[ci];
                if (!cm.is_fast_mesh || !cm.bulk || !cm.fixed_offset || !cm.offset_is_zero)
                    continue;
                if (bool(cm.renderer.get("binding_invalid", false)) ||
                    bool(cm.emitter.get("curve_parameters_invalid", false)))
                    continue;
                Ref<NBNativeParticleView> rview = NBNativeParticleView::for_emitter(cm.emitter);
                if (rview.is_null() || !rview->get_errors().is_empty())
                    continue;
                const int64_t rcount = rview->get_count();
                if (rcount <= 0)
                    continue;
                NBPlayerCompositeJob::NBIndivMeshPodJob im;
                im.cache_idx = ci;
                im.rview = rview;
                im.rcount = rcount;
                im.mesh_entry = cm.mesh_entry;
                im.local = cm.local;
                im.mesh_aabb = cm.mesh_aabb;
                im.sort_mode = cm.sort_mode;
                im.sort_custom_field = cm.sort_custom_field;
                im.fixed_offset = true;
                im.shared_off = 0.0;
                im.offset_h = -1;
                im.colors = cm.colors;
                im.custom = cm.custom;
                im.stride = cm.stride;
                im.pack_attrs = cm.attr_image.is_valid() && cm.attr_image->get_format() == Image::FORMAT_RGBAF &&
                                !cm.attr_image->has_mipmaps();
                out_job.indiv_mesh_jobs.push_back(std::move(im));
            }
        }
    }
    return true;
}

void NBNativeRendererGeometry::run_player_composite_pod(NBPlayerCompositeJob &job) {
    std::vector<NBGeometryRecord> records;
    std::vector<const NBShapePointers *> record_shapes;
    size_t est = 0;
    for (const auto &ctx : job.contexts)
        if (ctx.visible)
            est += ctx.trivial_lane_count > 0 ? size_t(ctx.trivial_lane_count) : ctx.rows.rows.size();
    records.reserve(est);
    record_shapes.reserve(est);
    std::optional<AABB> bounds;
    auto merge = [&](const AABB &box) {
        bounds = bounds ? bounds->merge(box) : box;
    };
    for (auto &ctx : job.contexts) {
        if (ctx.trivial_lane_count > 0 && ctx.rows.rows.empty()) {
            ctx.rows.rows.resize(size_t(ctx.trivial_lane_count));
            for (int64_t lane = 0; lane < ctx.trivial_lane_count; ++lane)
                ctx.rows.rows[size_t(lane)].lane = lane;
        }
        if (ctx.sort_mode != 0 && ctx.rows.rows.size() >= 2) {
            ctx.rows.sort_pod(ctx.sort_mode, ctx.sort_custom_field, job.has_camera, job.cam_pos, job.cam_fwd,
                              ctx.space, ctx.sort_pos_h, ctx.sort_id_h, ctx.sort_custom_h);
        }
        for (size_t i = 0; i < ctx.rows.rows.size(); ++i) {
            const auto &row = ctx.rows.rows[i];
            if (ctx.kind == 3 && ctx.rows.source->read_int_or(ctx.mesh_index_h, row.lane, 0) != ctx.mesh_entry.source_index)
                continue;
            const double offset_value = ctx.fixed_offset
                                            ? ctx.shared_offset
                                            : ctx.rows.source->read_native_or<double>(ctx.offset_h, row.lane, 0.);
            Transform3D transform;
            Color color_value = ctx.rows.field_native<Color>(row, ctx.color_h);
            Color attributes_value;
            if (ctx.kind == 3) {
                NBMeshRow particle;
                particle.position = ctx.rows.field_native<Vector3>(row, ctx.pos_h);
                particle.velocity = ctx.rows.field_native<Vector3>(row, ctx.vel_h);
                particle.scale = ctx.rows.field_native<Vector3>(row, ctx.scale_h);
                particle.orientation = ctx.rows.field_native<Quaternion>(row, ctx.orient_h);
                transform = pod_mesh_transform(ctx.mesh_entry, particle, ctx.local, job.owner,
                                               job.has_camera, job.cam_xform, offset_value);
                attributes_value = Color(ctx.rows.field_native<double>(row, ctx.subimage_h),
                                         ctx.rows.field_native<double>(row, ctx.random_h), 1, 1);
            } else {
                const auto sprite = sprite_renderer_row(ctx.sprite_frame, ctx.sprite_cols, ctx.rows, row);
                const auto footprint = coverage_prepared(
                    ctx.coverage_frame, sprite.size, ctx.space.xform(NBNativeValues::unreal_to_godot(sprite.position)));
                transform = sprite_transform_row(ctx.sprite_frame, sprite, offset_value, footprint.size_ratio);
                color_value *= footprint.color_scale;
                attributes_value = Color(ctx.sprite_frame.atlas_coordinate(ctx.rows.field_native<double>(row, ctx.subimage_h)),
                                         ctx.rows.field_native<double>(row, ctx.random_h),
                                         sprite.uv_x * (sprite.size.x < 0 ? -1. : 1.),
                                         sprite.uv_y * (sprite.size.y < 0 ? -1. : 1.));
            }
            merge(transform.xform(ctx.mesh_aabb));
            if (!ctx.visible)
                continue;
            NBGeometryRecord &record = records.emplace_back();
            record.transform = transform;
            record.color = color_value;
            record.dynamic = ctx.rows.field_native<Color>(row, ctx.dyn_h[0]);
            record.dynamic1 = ctx.rows.field_native<Color>(row, ctx.dyn_h[1]);
            record.dynamic2 = ctx.rows.field_native<Color>(row, ctx.dyn_h[2]);
            record.dynamic3 = ctx.rows.field_native<Color>(row, ctx.dyn_h[3]);
            record.attributes = attributes_value;
            record.geometry_colors = (ctx.kind == 3);
            record.context_slot = ctx.context_slot;
            record.relative_time = ctx.rows.field_native<double>(row, ctx.age_h);
            record_shapes.push_back(ctx.kind == 3 ? &ctx.mesh_shape : &job.quad_shape);
        }
    }
    job.computed_bounds = bounds;
    NBNativeCompositeRenderer::build_pod_upload(records, record_shapes, job.refractive_slot_mask, job.upload);

    // Parallel worker packing for individual MultiMesh MeshRenderers:
    for (auto &im : job.indiv_mesh_jobs) {
        const auto &ch = im.rview->common_handles();
        std::vector<int64_t> lanes;
        int64_t single_lane = -1;
        int64_t count = 0;
        if (im.rcount == 1) {
            if (im.rview->read_int_or(ch.mesh_index, 0, 0) == im.mesh_entry.source_index) {
                single_lane = 0;
                count = 1;
            }
        } else {
            lanes.reserve(size_t(im.rcount));
            for (int64_t lane = 0; lane < im.rcount; ++lane) {
                if (im.rview->read_int_or(ch.mesh_index, lane, 0) == im.mesh_entry.source_index)
                    lanes.push_back(lane);
            }
            count = int64_t(lanes.size());
            if (im.sort_mode != 0 && count >= 2) {
                NBRendererRows tmp_rows;
                tmp_rows.source = im.rview;
                tmp_rows.rows.resize(size_t(count));
                for (int64_t i = 0; i < count; ++i)
                    tmp_rows.rows[size_t(i)].lane = lanes[size_t(i)];
                const bool spatial = (im.sort_mode == 1 || im.sort_mode == 2);
                int64_t custom_h = spatial ? -1
                                           : (im.sort_custom_field == 1   ? ch.age
                                              : im.sort_custom_field == 2 ? ch.lifetime
                                              : im.sort_custom_field == 3 ? ch.id
                                                                          : ch.normalized_age);
                tmp_rows.sort_pod(im.sort_mode, im.sort_custom_field, job.has_camera, job.cam_pos, job.cam_fwd,
                                  im.local ? job.owner : Transform3D(), spatial ? ch.position : -1, ch.id, custom_h);
                for (int64_t i = 0; i < count; ++i)
                    lanes[size_t(i)] = tmp_rows.rows[size_t(i)].lane;
            }
        }
        im.out_count = count;
        im.out_bounds = AABB();
        if (count > 0) {
            im.out_instances.resize(size_t(count * im.stride));
            if (im.pack_attrs)
                im.out_attr_floats.resize(size_t(count * 24));
            float *inst_dst = im.out_instances.data();
            float *attr_dst = im.pack_attrs ? im.out_attr_floats.data() : nullptr;
            AABB b;
            for (int64_t idx = 0; idx < count; ++idx) {
                const int64_t lane = (single_lane >= 0) ? single_lane : lanes[size_t(idx)];
                NBMeshRow particle;
                particle.position = im.rview->read_native_or<Vector3>(ch.position, lane, Vector3());
                particle.velocity = im.rview->read_native_or<Vector3>(ch.velocity, lane, Vector3());
                particle.scale = im.rview->read_native_or<Vector3>(ch.mesh_scale, lane, Vector3(1, 1, 1));
                particle.orientation = im.rview->read_native_or<Quaternion>(ch.mesh_orientation, lane, Quaternion());
                const Transform3D transform = pod_mesh_transform(im.mesh_entry, particle, im.local, job.owner,
                                                                 job.has_camera, job.cam_xform, 0.0);
                const Color color = im.rview->read_native_or<Color>(ch.color, lane, Color(1, 1, 1, 1));
                const Color dynamic = im.rview->read_native_or<Color>(ch.dyn[0], lane, Color(0, 0, 0, 0));
                float *out = inst_dst + idx * im.stride;
                for (int axis = 0; axis < 3; ++axis) {
                    out[axis * 4 + 0] = float(transform.basis.rows[axis][0]);
                    out[axis * 4 + 1] = float(transform.basis.rows[axis][1]);
                    out[axis * 4 + 2] = float(transform.basis.rows[axis][2]);
                    out[axis * 4 + 3] = float(transform.origin[axis]);
                }
                int cursor = 12;
                if (im.colors) {
                    out[cursor++] = color.r;
                    out[cursor++] = color.g;
                    out[cursor++] = color.b;
                    out[cursor++] = color.a;
                }
                if (im.custom) {
                    out[cursor++] = dynamic.r;
                    out[cursor++] = dynamic.g;
                    out[cursor++] = dynamic.b;
                    out[cursor++] = dynamic.a;
                }
                AABB current = transform.xform(im.mesh_aabb);
                b = idx == 0 ? current : b.merge(current);
                if (attr_dst) {
                    float *pf = attr_dst + idx * 24;
                    pf[0] = float(im.rview->read_native_or<double>(ch.subimage, lane, 0.));
                    pf[1] = float(im.rview->read_native_or<double>(ch.random, lane, 0.));
                    pf[2] = 1.f;
                    pf[3] = 1.f;
                    const Color d1 = im.rview->read_native_or<Color>(ch.dyn[1], lane, Color(0, 0, 0, 0));
                    const Color d2 = im.rview->read_native_or<Color>(ch.dyn[2], lane, Color(0, 0, 0, 0));
                    const Color d3 = im.rview->read_native_or<Color>(ch.dyn[3], lane, Color(0, 0, 0, 0));
                    pf[4] = d1.r; pf[5] = d1.g; pf[6] = d1.b; pf[7] = d1.a;
                    pf[8] = d2.r; pf[9] = d2.g; pf[10] = d2.b; pf[11] = d2.a;
                    pf[12] = d3.r; pf[13] = d3.g; pf[14] = d3.b; pf[15] = d3.a;
                    pf[16] = float(im.rview->read_native_or<double>(ch.normalized_age, lane, 0.));
                    pf[17] = 0.f; pf[18] = 0.f; pf[19] = 0.f;
                    pf[20] = color.r; pf[21] = color.g; pf[22] = color.b; pf[23] = color.a;
                }
            }
            im.out_bounds = b;
        }
        im.ran_on_worker = true;
    }
}

void NBNativeRendererGeometry::commit_player_composite_pod(NBPlayerCompositeJob &job, Camera3D *camera,
                                                           const Ref<Script> &compiler,
                                                           const Dictionary &builtins) {
    Node3D *host = job.host;
    Ref<NBNativeEffectRevision> revision = job.revision;
    NBNativeEffectRevision::RevisionScope saved_graph_scope(revision.ptr());
    const bool profile = bool(host->get_meta("angara_fx_profile_renderer", false));
    Dictionary phases;
    auto phase_start = profile ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    auto mark = [&](const char *name) {
        if (!profile) return;
        auto now = std::chrono::steady_clock::now();
        phases[name] = std::chrono::duration<double, std::micro>(now - phase_start).count();
        phase_start = now;
    };
    Variant bounds = job.bounds_verified ? job.bounds_override
                                         : (job.computed_bounds ? Variant(*job.computed_bounds) : Variant());
    job.native_composite->commit_pod_upload(job.upload, job.early_mat_time, bounds);
    mark("composite_pod_commit");

    Array emitters = host->get("_emitters");
    const bool filter_enabled = bool(host->get("_render_filter_enabled"));
    const PackedStringArray emitter_filter =
        filter_enabled ? PackedStringArray(host->get("_render_emitter_filter")) : PackedStringArray();
    const bool stock_compiler =
        compiler.is_valid() && compiler->get_path() == "res://addons/angara_fx/compiler/effect_compiler.gd";
    const Transform3D global_xform = job.owner;
    const double sim_time = job.early_sim_time;
    const double mat_time = job.early_mat_time;
    Dictionary instance_params = host->get("_instance_parameters");
    Dictionary cached_ctx_frame;
    bool ctx_frame_ready = false;
    auto get_ctx_frame = [&]() -> Dictionary {
        if (!ctx_frame_ready) {
            cached_ctx_frame["system"] = host->get("_system_state");
            cached_ctx_frame["parameters"] = instance_params;
            cached_ctx_frame["tick"] = job.early_tick;
            cached_ctx_frame["batch"] = host->get("_context_batch_active");
            cached_ctx_frame["epoch"] = host->get("_context_epoch");
            cached_ctx_frame["simulation_time"] = sim_time;
            cached_ctx_frame["source_transform"] = host->get("_step_source_end");
            cached_ctx_frame["spawning"] = false;
            cached_ctx_frame["spawn_execution"] = false;
            ctx_frame_ready = true;
        }
        return cached_ctx_frame;
    };
    double t_ind_lights = 0., t_ind_mm = 0.;
    auto ind_now = [&]() { return profile ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point(); };
    auto ind_dt = [&](const std::chrono::steady_clock::time_point &a, const std::chrono::steady_clock::time_point &b) {
        return profile ? std::chrono::duration<double, std::micro>(b - a).count() : 0.;
    };
    const bool fast_emitter_loop = revision->all_lights_verified_empty && revision->non_hidden_emitters_cached;
    bool handled_via_cached_indiv = false;
    if (fast_emitter_loop) {
        auto indiv_cache = std::static_pointer_cast<NBCachedIndivList>(revision->cached_indiv_renderers);
        if (!indiv_cache) {
            indiv_cache = std::make_shared<NBCachedIndivList>();
            for (int idx : revision->non_hidden_emitter_indices) {
                Dictionary emitter = emitters[idx], plan = emitter["plan"];
                Array renderers = emitter["renderers"];
                for (int n = 0; n < renderers.size(); ++n) {
                    Dictionary renderer = renderers[n];
                    if (bool(renderer.get("scoped_hidden", false)))
                        continue;
                    NBCachedIndivMesh cm;
                    cm.emitter = emitter;
                    cm.renderer = renderer;
                    cm.plan = plan;
                    cm.source = renderer["source"];
                    cm.em_source = plan["source"];
                    cm.em_display_name = String(cm.em_source->get("display_name"));
                    cm.renderer_type = String(cm.source->get("renderer_type"));
                    cm.local = bool(plan["local_space"]);
                    Node3D *inst_node = Object::cast_to<Node3D>(static_cast<Object *>(renderer["instance"]));
                    cm.mm_inst_id = inst_node ? inst_node->get_instance_id() : 0;
                    auto *mm_inst = Object::cast_to<MultiMeshInstance3D>(inst_node);
                    bool fast_ok = (cm.renderer_type == "MeshRenderer" && mm_inst && mm_inst->get_multimesh().is_valid());
                    Dictionary binding;
                    Ref<Resource> entry;
                    if (fast_ok) {
                        Dictionary filters = plan.get("renderer_filters", Dictionary()),
                                   layouts = plan.get("renderer_attributes", Dictionary()),
                                   fcfg = filters.get(cm.source, Dictionary()),
                                   acfg = layouts.get(cm.source, Dictionary());
                        String en_name = fcfg.get("enabled_name", "None");
                        const bool needs_host_f =
                            (!en_name.is_empty() && en_name != "None") || bool(fcfg.get("host_tag", false)) || bool(fcfg.get("static_disabled", false));
                        const bool tagged = bool(fcfg.get("particle_tag", false));
                        const bool has_fields = !Array(acfg.get("fields", Array())).is_empty();
                        const bool has_attr_errs = !Array(acfg.get("errors", Array())).is_empty();
                        binding = renderer.get("mesh_binding", Dictionary());
                        entry = binding.get("entry", Variant());
                        if (bool(acfg.get("emitter_source", false)) || needs_host_f || tagged || has_fields ||
                            has_attr_errs || entry.is_null()) {
                            fast_ok = false;
                        }
                    }
                    if (fast_ok) {
                        cm.is_fast_mesh = true;
                        cm.multimesh = mm_inst->get_multimesh();
                        cm.attr_image = renderer["attributes_image"];
                        cm.attr_texture = renderer["attributes_texture"];
                        cm.cached_capacity = int64_t(renderer["capacity"]);
                        Array mats = renderer["materials"];
                        cm.materials.reserve(size_t(mats.size()));
                        for (int64_t slot = 0; slot < mats.size(); ++slot) {
                            Ref<ShaderMaterial> m = mats[slot];
                            if (m.is_valid())
                                cm.materials.push_back(m);
                        }
                        cm.mesh_aabb = renderer["mesh_aabb"];
                        cm.sort_mode = NBRendererRows::resolve_sort_policy(cm.source, cm.sort_custom_field);
                        if (stock_compiler && cm.source.is_valid()) {
                            uint64_t rid = cm.source->get_instance_id();
                            auto found = revision->saved_camera_offsets.find(rid);
                            if (found != revision->saved_camera_offsets.end())
                                cm.offset_name = found->second;
                            else {
                                cm.offset_name = compiler->call("renderer_camera_offset_reference", cm.source);
                                revision->saved_camera_offsets.emplace(rid, cm.offset_name);
                            }
                        } else {
                            cm.offset_name = compiler->call("renderer_camera_offset_reference", cm.source);
                        }
                        cm.fixed_offset = !cm.offset_name.begins_with("Particles.");
                        cm.offset_is_zero = cm.fixed_offset && (cm.offset_name.is_empty() || cm.offset_name == "None");
                        cm.mesh_entry.source_index = int64_t(binding.get("source_index", 0));
                        cm.mesh_entry.local_transform = entry->get("local_transform");
                        cm.mesh_entry.pivot_offset = entry->get("pivot_offset");
                        String ps = entry->get("pivot_space");
                        cm.mesh_entry.pivot_space = ps == "Mesh" ? 0 : (ps == "Local" ? 1 : (ps == "Simulation" ? 2 : 3));
                        cm.mesh_entry.rotation = Quaternion(entry->get("rotation"));
                        Dictionary fc = binding.get("facing", Dictionary());
                        String fm = fc.get("mode", "Default");
                        cm.mesh_entry.facing.mode =
                            fm == "Velocity" ? 1 : (fm == "CameraPosition" ? 2 : (fm == "CameraPlane" ? 3 : 0));
                        cm.mesh_entry.facing.locked = bool(fc.get("locked", false));
                        cm.mesh_entry.facing.axis = fc.get("axis", Vector3(0, 0, 1));
                        String fs = fc.get("space", "Simulation");
                        cm.mesh_entry.facing.space = fs == "World" ? 1 : (fs == "Local" ? 2 : 0);
                        cm.bulk = cm.multimesh->get_transform_format() == MultiMesh::TRANSFORM_3D;
                        cm.colors = cm.multimesh->is_using_colors();
                        cm.custom = cm.multimesh->is_using_custom_data();
                        cm.stride = 12 + (cm.colors ? 4 : 0) + (cm.custom ? 4 : 0);
                    }
                    indiv_cache->entries.push_back(std::move(cm));
                }
            }
            revision->cached_indiv_renderers = indiv_cache;
        }
        handled_via_cached_indiv = true;
        size_t im_cursor = 0;
        for (size_t cm_idx = 0; cm_idx < indiv_cache->entries.size(); ++cm_idx) {
            auto &cm = indiv_cache->entries[cm_idx];
            const NBPlayerCompositeJob::NBIndivMeshPodJob *worker_im = nullptr;
            while (im_cursor < job.indiv_mesh_jobs.size() && job.indiv_mesh_jobs[im_cursor].cache_idx < cm_idx)
                ++im_cursor;
            if (im_cursor < job.indiv_mesh_jobs.size() && job.indiv_mesh_jobs[im_cursor].cache_idx == cm_idx &&
                job.indiv_mesh_jobs[im_cursor].ran_on_worker) {
                worker_im = &job.indiv_mesh_jobs[im_cursor];
            }
            auto tm0 = ind_now();
            if (!cm.is_fast_mesh) {
                Node3D *inst = cm.mm_inst_id ? Object::cast_to<Node3D>(ObjectDB::get_instance(cm.mm_inst_id)) : nullptr;
                Ref<NBNativeParticleView> rview = NBNativeParticleView::for_emitter(cm.emitter);
                const bool empty_particles =
                    rview.is_valid() ? (rview->get_count() == 0)
                                     : Array(cm.emitter.get("particles", Array())).is_empty();
                if (empty_particles && !bool(cm.renderer.get("binding_invalid", false))) {
                    if (auto *mm_inst = Object::cast_to<MultiMeshInstance3D>(inst)) {
                        Ref<MultiMesh> mm = mm_inst->get_multimesh();
                        if (mm.is_valid() && mm->get_visible_instance_count() != 0)
                            mm->set_visible_instance_count(0);
                    }
                    if (inst && inst->is_visible())
                        inst->set_visible(false);
                    continue;
                }
                const bool is_mesh = (cm.renderer_type == "MeshRenderer");
                if (cm.renderer_type != "RibbonRenderer" && cm.renderer_type != "DecalRenderer" &&
                    cm.renderer_type != "ComponentRenderer" && cm.renderer_type != "VolumeRenderer") {
                    Dictionary layouts = cm.plan.get("renderer_attributes", Dictionary()),
                               layout = layouts.get(cm.source, Dictionary());
                    if (!bool(layout.get("emitter_source", false)) && rview.is_valid()) {
                        bool invalid = cm.renderer.get("binding_invalid", false);
                        bool emitter_vis = bool(cm.em_source->get("enabled")) &&
                                           (!filter_enabled || emitter_filter.has(cm.em_display_name));
                        const bool should_vis = bool(cm.source->get("enabled")) && emitter_vis && !invalid &&
                                                !bool(cm.emitter.get("curve_parameters_invalid", false));
                        if (inst && inst->is_visible() != should_vis)
                            inst->set_visible(should_vis);
                        Array materials = cm.renderer["materials"];
                        for (int64_t slot = 0; slot < materials.size(); ++slot) {
                            Ref<ShaderMaterial> material = materials[slot];
                            if (material.is_valid())
                                material->set_shader_parameter("simulation_time", mat_time);
                        }
                        if (invalid)
                            continue;
                        String offset_ref;
                        if (stock_compiler && cm.source.is_valid()) {
                            uint64_t rid = cm.source->get_instance_id();
                            auto found = revision->saved_camera_offsets.find(rid);
                            if (found != revision->saved_camera_offsets.end())
                                offset_ref = found->second;
                            else {
                                offset_ref = compiler->call("renderer_camera_offset_reference", cm.source);
                                revision->saved_camera_offsets.emplace(rid, offset_ref);
                            }
                        } else {
                            offset_ref = compiler->call("renderer_camera_offset_reference", cm.source);
                        }
                        Dictionary submitted = synchronize_resident(cm.renderer, cm.emitter, camera, global_xform,
                                                                    get_ctx_frame(), builtins, instance_params,
                                                                    offset_ref, is_mesh);
                        renderer_view_errors(host, cm.emitter, cm.source, submitted["errors"]);
                        t_ind_mm += ind_dt(tm0, ind_now());
                        if (bool(submitted["supported"]))
                            continue;
                    }
                }
                Transform3D space = cm.local ? global_xform : Transform3D();
                Dictionary view = renderer_view(host, cm.emitter, cm.source, builtins);
                Array draw_particles = view["particles"];
                if (cm.renderer_type == "RibbonRenderer") {
                    if (draw_particles.is_empty() && (!inst || !inst->is_visible()))
                        continue;
                    host->call("_sync_ribbon_renderer", cm.emitter, cm.renderer, draw_particles, camera, space);
                } else {
                    const char *method = is_mesh ? "_sync_mesh_renderer" : "_sync_sprite_renderer";
                    host->call(method, cm.emitter, cm.renderer, draw_particles, camera, space);
                }
                continue;
            }
            auto *mm_inst = Object::cast_to<MultiMeshInstance3D>(ObjectDB::get_instance(cm.mm_inst_id));
            if (!mm_inst) {
                handled_via_cached_indiv = false;
                break;
            }
            Ref<NBNativeParticleView> rview = NBNativeParticleView::for_emitter(cm.emitter);
            const int64_t rcount = rview.is_valid() ? rview->get_count() : 0;
            if (rview.is_null() && !Array(cm.emitter.get("particles", Array())).is_empty()) {
                handled_via_cached_indiv = false;
                break;
            }
            if (rcount == 0 && !bool(cm.renderer.get("binding_invalid", false))) {
                if (cm.multimesh->get_visible_instance_count() != 0)
                    cm.multimesh->set_visible_instance_count(0);
                if (mm_inst->is_visible())
                    mm_inst->set_visible(false);
                continue;
            }
            const bool invalid = bool(cm.renderer.get("binding_invalid", false));
            const bool emitter_vis = bool(cm.em_source->get("enabled")) &&
                                     (!filter_enabled || emitter_filter.has(cm.em_display_name));
            const bool should_vis = bool(cm.source->get("enabled")) && emitter_vis && !invalid &&
                                    !bool(cm.emitter.get("curve_parameters_invalid", false));
            if (mm_inst->is_visible() != should_vis)
                mm_inst->set_visible(should_vis);
            for (const auto &mat : cm.materials)
                mat->set_shader_parameter("simulation_time", mat_time);
            if (invalid || rview.is_null())
                continue;
            const Array &verrs = rview->get_errors();
            if (!verrs.is_empty()) {
                renderer_view_errors(host, cm.emitter, cm.source, verrs);
                if (cm.multimesh->get_visible_instance_count() != 0)
                    cm.multimesh->set_visible_instance_count(0);
                continue;
            }
            if (cm.emitter.has("renderer_filter_keys"))
                renderer_view_errors(host, cm.emitter, cm.source, Array());
            const auto &ch = rview->common_handles();
            if (rcount > cm.cached_capacity) {
                int64_t cap = std::max(int64_t(16), rcount * 2);
                cm.cached_capacity = cap;
                cm.renderer["capacity"] = cap;
                cm.multimesh->set_instance_count(cap);
                int64_t width = std::min(cap * 6, int64_t(1024)), height = (cap * 6 + width - 1) / width;
                cm.attr_image = Image::create_empty(width, height, false, Image::FORMAT_RGBAF);
                cm.renderer["attributes_image"] = cm.attr_image;
                if (cm.attr_texture.is_valid())
                    cm.attr_texture->set_image(cm.attr_image);
            }
            if (worker_im) {
                const int64_t wcount = worker_im->out_count;
                if (cm.multimesh->get_visible_instance_count() != wcount)
                    cm.multimesh->set_visible_instance_count(wcount);
                if (wcount == 0) {
                    cm.multimesh->set_custom_aabb(AABB().grow(.01));
                    t_ind_mm += ind_dt(tm0, ind_now());
                    continue;
                }
                const uint64_t mm_id = cm.multimesh->get_instance_id();
                const int64_t expected_floats = cm.multimesh->get_instance_count() * cm.stride;
                PackedFloat32Array &cached_mm = revision->cached_mm_buffers[mm_id];
                if (cached_mm.size() != expected_floats) {
                    cached_mm = cm.multimesh->get_buffer();
                    if (cached_mm.size() != expected_floats)
                        cached_mm.resize(expected_floats);
                }
                if (!worker_im->out_instances.empty())
                    std::memcpy(cached_mm.ptrw(), worker_im->out_instances.data(),
                                worker_im->out_instances.size() * sizeof(float));
                cm.multimesh->set_buffer(cached_mm);
                if (worker_im->pack_attrs && cm.attr_image.is_valid() && !worker_im->out_attr_floats.empty()) {
                    const uint64_t img_id = cm.attr_image->get_instance_id();
                    const int64_t expected_bytes =
                        int64_t(cm.attr_image->get_width()) * int64_t(cm.attr_image->get_height()) * 16;
                    PackedByteArray &cached_ab = revision->cached_attr_bytes[img_id];
                    if (cached_ab.size() != expected_bytes)
                        cached_ab = cm.attr_image->get_data();
                    const size_t copy_bytes = worker_im->out_attr_floats.size() * sizeof(float);
                    if (copy_bytes <= size_t(cached_ab.size())) {
                        std::memcpy(cached_ab.ptrw(), worker_im->out_attr_floats.data(), copy_bytes);
                        cm.attr_image->set_data(cm.attr_image->get_width(), cm.attr_image->get_height(), false,
                                                Image::FORMAT_RGBAF, cached_ab);
                        if (cm.attr_texture.is_valid())
                            cm.attr_texture->update(cm.attr_image);
                    }
                }
                cm.multimesh->set_custom_aabb(worker_im->out_bounds.grow(.01));
                t_ind_mm += ind_dt(tm0, ind_now());
                continue;
            }
            std::vector<int64_t> lanes;
            int64_t single_lane = -1;
            int64_t count = 0;
            if (rcount == 1) {
                if (rview->read_int_or(ch.mesh_index, 0, 0) == cm.mesh_entry.source_index) {
                    single_lane = 0;
                    count = 1;
                }
            } else {
                lanes.reserve(size_t(rcount));
                for (int64_t lane = 0; lane < rcount; ++lane) {
                    if (rview->read_int_or(ch.mesh_index, lane, 0) == cm.mesh_entry.source_index)
                        lanes.push_back(lane);
                }
                count = int64_t(lanes.size());
                if (cm.sort_mode != 0 && count >= 2) {
                    NBRendererRows tmp_rows;
                    tmp_rows.source = rview;
                    tmp_rows.rows.resize(size_t(count));
                    for (int64_t i = 0; i < count; ++i)
                        tmp_rows.rows[size_t(i)].lane = lanes[size_t(i)];
                    const bool spatial = (cm.sort_mode == 1 || cm.sort_mode == 2);
                    int64_t custom_h = spatial ? -1
                                               : (cm.sort_custom_field == 1   ? ch.age
                                                  : cm.sort_custom_field == 2 ? ch.lifetime
                                                  : cm.sort_custom_field == 3 ? ch.id
                                                                              : ch.normalized_age);
                    tmp_rows.sort_pod(cm.sort_mode, cm.sort_custom_field, job.has_camera, job.cam_pos, job.cam_fwd,
                                      cm.local ? global_xform : Transform3D(), spatial ? ch.position : -1, ch.id,
                                      custom_h);
                    for (int64_t i = 0; i < count; ++i)
                        lanes[size_t(i)] = tmp_rows.rows[size_t(i)].lane;
                }
            }
            if (cm.multimesh->get_visible_instance_count() != count)
                cm.multimesh->set_visible_instance_count(count);
            if (count == 0) {
                cm.multimesh->set_custom_aabb(AABB().grow(.01));
                t_ind_mm += ind_dt(tm0, ind_now());
                continue;
            }
            const double shared_off =
                (cm.fixed_offset && !cm.offset_is_zero)
                    ? camera_offset(cm.offset_name, Dictionary(), cm.emitter, get_ctx_frame(), builtins)
                    : 0.;
            int64_t offset_h = -1;
            if (!cm.fixed_offset) {
                if (cm.offset_name == "Particles.SpriteRotation")
                    offset_h = rview->binding_handle(cm.offset_name, builtins);
                else if (builtins.has(cm.offset_name))
                    offset_h = rview->field_handle(Array(builtins[cm.offset_name])[1]);
                else
                    offset_h = rview->attribute_handle(cm.offset_name);
            }
            const uint64_t mm_id = cm.multimesh->get_instance_id();
            PackedFloat32Array *instances_ptr = nullptr;
            float *instance_data = nullptr;
            if (cm.bulk) {
                const int64_t expected_floats = cm.multimesh->get_instance_count() * cm.stride;
                PackedFloat32Array &cached = revision->cached_mm_buffers[mm_id];
                if (cached.size() != expected_floats) {
                    cached = cm.multimesh->get_buffer();
                    if (cached.size() != expected_floats)
                        cached.resize(expected_floats);
                }
                instances_ptr = &cached;
                instance_data = cached.ptrw();
            }
            const bool bulk_img = cm.attr_image.is_valid() && cm.attr_image->get_format() == Image::FORMAT_RGBAF &&
                                  !cm.attr_image->has_mipmaps();
            PackedByteArray *pixels_ptr = nullptr;
            uint8_t *pixel_data = nullptr;
            if (bulk_img) {
                const uint64_t img_id = cm.attr_image->get_instance_id();
                const int64_t expected_bytes =
                    int64_t(cm.attr_image->get_width()) * int64_t(cm.attr_image->get_height()) * 16;
                PackedByteArray &cached = revision->cached_attr_bytes[img_id];
                if (cached.size() != expected_bytes)
                    cached = cm.attr_image->get_data();
                pixels_ptr = &cached;
                pixel_data = cached.ptrw();
            }
            AABB bounds;
            for (int64_t idx = 0; idx < count; ++idx) {
                const int64_t lane = (single_lane >= 0) ? single_lane : lanes[size_t(idx)];
                const double cam_off = cm.fixed_offset ? shared_off : rview->read_native_or<double>(offset_h, lane, 0.);
                NBMeshRow particle;
                particle.position = rview->read_native_or<Vector3>(ch.position, lane, Vector3());
                particle.velocity = rview->read_native_or<Vector3>(ch.velocity, lane, Vector3());
                particle.scale = rview->read_native_or<Vector3>(ch.mesh_scale, lane, Vector3(1, 1, 1));
                particle.orientation = rview->read_native_or<Quaternion>(ch.mesh_orientation, lane, Quaternion());
                const Transform3D transform = pod_mesh_transform(cm.mesh_entry, particle, cm.local, global_xform,
                                                                 job.has_camera, job.cam_xform, cam_off);
                const Color color = rview->read_native_or<Color>(ch.color, lane, Color(1, 1, 1, 1));
                const Color dynamic = rview->read_native_or<Color>(ch.dyn[0], lane, Color(0, 0, 0, 0));
                if (instance_data) {
                    float *out = instance_data + idx * cm.stride;
                    for (int axis = 0; axis < 3; ++axis) {
                        out[axis * 4 + 0] = float(transform.basis.rows[axis][0]);
                        out[axis * 4 + 1] = float(transform.basis.rows[axis][1]);
                        out[axis * 4 + 2] = float(transform.basis.rows[axis][2]);
                        out[axis * 4 + 3] = float(transform.origin[axis]);
                    }
                    int cursor = 12;
                    if (cm.colors) {
                        out[cursor++] = color.r;
                        out[cursor++] = color.g;
                        out[cursor++] = color.b;
                        out[cursor++] = color.a;
                    }
                    if (cm.custom) {
                        out[cursor++] = dynamic.r;
                        out[cursor++] = dynamic.g;
                        out[cursor++] = dynamic.b;
                        out[cursor++] = dynamic.a;
                    }
                } else {
                    cm.multimesh->set_instance_transform(idx, transform);
                    if (cm.colors)
                        cm.multimesh->set_instance_color(idx, color);
                    cm.multimesh->set_instance_custom_data(idx, dynamic);
                }
                AABB current = transform.xform(cm.mesh_aabb);
                bounds = idx == 0 ? current : bounds.merge(current);
                if (cm.attr_image.is_valid()) {
                    const Color attributes(float(rview->read_native_or<double>(ch.subimage, lane, 0.)),
                                           float(rview->read_native_or<double>(ch.random, lane, 0.)), 1.f, 1.f);
                    const Color values[6] = {
                        attributes,
                        rview->read_native_or<Color>(ch.dyn[1], lane, Color(0, 0, 0, 0)),
                        rview->read_native_or<Color>(ch.dyn[2], lane, Color(0, 0, 0, 0)),
                        rview->read_native_or<Color>(ch.dyn[3], lane, Color(0, 0, 0, 0)),
                        Color(float(rview->read_native_or<double>(ch.normalized_age, lane, 0.)), 0.f, 0.f, 0.f),
                        color};
                    if (pixel_data && (idx * 6 + 6) * 16 <= pixels_ptr->size()) {
                        float *pf_dst = reinterpret_cast<float *>(pixel_data + idx * 6 * 16);
                        for (int f = 0; f < 6; ++f) {
                            pf_dst[f * 4 + 0] = values[f].r;
                            pf_dst[f * 4 + 1] = values[f].g;
                            pf_dst[f * 4 + 2] = values[f].b;
                            pf_dst[f * 4 + 3] = values[f].a;
                        }
                    } else {
                        int64_t width = cm.attr_image->get_width();
                        for (int f = 0; f < 6; ++f) {
                            int64_t px = idx * 6 + f;
                            cm.attr_image->set_pixel(px % width, px / width, values[f]);
                        }
                    }
                }
            }
            if (instance_data)
                cm.multimesh->set_buffer(*instances_ptr);
            if (pixel_data)
                cm.attr_image->set_data(cm.attr_image->get_width(), cm.attr_image->get_height(), false,
                                        Image::FORMAT_RGBAF, *pixels_ptr);
            cm.multimesh->set_custom_aabb(bounds.grow(.01));
            if (cm.attr_texture.is_valid())
                cm.attr_texture->update(cm.attr_image);
            t_ind_mm += ind_dt(tm0, ind_now());
        }
    }
    bool can_latch_empty_lights = !revision->all_lights_verified_empty;
    const bool build_non_hidden = !revision->non_hidden_emitters_cached;
    std::vector<int> discovered_non_hidden;
    if (build_non_hidden)
        discovered_non_hidden.reserve(size_t(emitters.size()));
    const int loop_count = handled_via_cached_indiv ? 0
                                                    : (fast_emitter_loop ? int(revision->non_hidden_emitter_indices.size())
                                                                         : emitters.size());
    for (int iter = 0; iter < loop_count; ++iter) {
        const int index = fast_emitter_loop ? revision->non_hidden_emitter_indices[size_t(iter)] : iter;
        Dictionary emitter = emitters[index], plan = emitter["plan"];
        if (!revision->all_lights_verified_empty) {
            auto tl0 = ind_now();
            Dictionary light_map = emitter.get("light_configurations", Dictionary());
            if (light_map.is_empty()) {
                if (!Array(emitter.get("light_records", Array())).is_empty())
                    emitter["light_records"] = Array();
                if (!Array(emitter.get("light_errors", Array())).is_empty())
                    emitter["light_errors"] = TypedArray<String>();
                if (bool(emitter.get("light_error_reported", false)))
                    emitter["light_error_reported"] = false;
                if (int64_t(emitter.get("light_error_key", 0)) != 0) {
                    Ref<Resource> source = plan["source"];
                    String name = source->get("display_name");
                    Array previous = host->get("diagnostics");
                    TypedArray<Dictionary> diagnostics;
                    for (int n = 0; n < previous.size(); ++n) {
                        Dictionary row = previous[n];
                        if (String(row.get("code", "")) != "particle_light_data" ||
                            String(row.get("emitter", "")) != name)
                            diagnostics.append(row);
                    }
                    host->set("diagnostics", diagnostics);
                    emitter["light_error_key"] = 0;
                }
            } else {
                Array light_records;
                TypedArray<String> light_errors;
                Array configurations = light_map.values();
                Ref<NBNativeParticleView> light_view = NBNativeParticleView::for_emitter(emitter);
                bool emitter_lights_verified_empty = true;
                const bool light_empty = light_view.is_valid()
                                             ? (light_view->get_count() == 0)
                                             : Array(emitter.get("particles", Array())).is_empty();
                if (light_empty) {
                    if (!Array(emitter.get("light_records", Array())).is_empty())
                        emitter["light_records"] = Array();
                    if (!Array(emitter.get("light_errors", Array())).is_empty())
                        emitter["light_errors"] = TypedArray<String>();
                    if (bool(emitter.get("light_error_reported", false)))
                        emitter["light_error_reported"] = false;
                    for (int n = 0; n < configurations.size(); ++n) {
                        Dictionary cfg = configurations[n];
                        if (String(cfg.get("backend", "")) != "native_empty" ||
                            bool(cfg.get("_needs_host_params", true)) ||
                            !bool(cfg.get("_empty_validated", false))) {
                            emitter_lights_verified_empty = false;
                            break;
                        }
                    }
                } else {
                    if (light_view.is_null())
                        NBNativeParticleView::materialize(emitter);
                    Array particles = emitter["particles"];
                    bool lights_need_host_ctx = light_view.is_null();
                    if (!lights_need_host_ctx) {
                        for (int n = 0; n < configurations.size(); ++n) {
                            Dictionary cfg = configurations[n];
                            if (!cfg.has("_needs_host_params")) {
                                bool need = String(cfg.get("source_mode", "")) != "Particles";
                                if (!need) {
                                    String en_param = cfg.get("renderer_enabled_parameter", "");
                                    if (!en_param.is_empty() && en_param != "None")
                                        need = true;
                                }
                                if (!need) {
                                    Dictionary bmap = cfg.get("bindings", Dictionary());
                                    Array bvals = bmap.values();
                                    for (int b = 0; b < bvals.size(); ++b) {
                                        Dictionary bd = bvals[b];
                                        if (!bool(bd.get("particle", false)) || !bool(bd.get("exists", false))) {
                                            String p = bd.get("parameter", "");
                                            if (!p.is_empty() && p != "None" && !p.begins_with("Particles.")) {
                                                need = true;
                                                break;
                                            }
                                        }
                                    }
                                }
                                cfg["_needs_host_params"] = need;
                            }
                            if (bool(cfg["_needs_host_params"])) {
                                lights_need_host_ctx = true;
                                break;
                            }
                        }
                    }
                    if (lights_need_host_ctx || light_view.is_null() || !light_view->get_errors().is_empty())
                        emitter_lights_verified_empty = false;
                    Dictionary light_context;
                    if (lights_need_host_ctx)
                        light_context = NBNativeParticleContext::for_emitter(emitter, 0., sim_time, get_ctx_frame());
                    for (int n = 0; n < configurations.size(); ++n) {
                        Dictionary config = configurations[n];
                        const bool is_native_empty = String(config.get("backend", "")) == "native_empty";
                        if (is_native_empty && !lights_need_host_ctx && light_view.is_valid() &&
                            bool(config.get("_empty_validated", false)) && light_view->get_errors().is_empty()) {
                            continue;
                        }
                        Dictionary lights =
                            light_view.is_valid()
                                ? NBNativeParticleLights::generate_resident(config, light_view, light_context,
                                                                            global_xform, plan["local_space"],
                                                                            host->get_instance_id())
                                : NBNativeParticleLights::generate(config, particles, light_context, global_xform,
                                                                   plan["local_space"], host->get_instance_id());
                        Array records = lights["lights"], errors = lights["errors"];
                        if (is_native_empty && !records.is_empty()) {
                            errors.append("LightRenderer exceeded its verified empty-light policy.");
                            records.clear();
                        } else if (is_native_empty && !lights_need_host_ctx && light_view.is_valid() &&
                                   errors.is_empty() && records.is_empty()) {
                            config["_empty_validated"] = true;
                        }
                        if (!is_native_empty || !bool(config.get("_empty_validated", false)))
                            emitter_lights_verified_empty = false;
                        light_errors.append_array(errors);
                        if (errors.is_empty())
                            light_records.append_array(records);
                    }
                    if (!light_errors.is_empty())
                        light_records.clear();
                    emitter["light_records"] = light_records;
                    emitter["light_errors"] = light_errors;
                    emitter["light_error_reported"] = !light_errors.is_empty();
                }
                int64_t light_key = light_errors.is_empty() ? 0 : light_errors.hash();
                if (light_key != int64_t(emitter.get("light_error_key", 0))) {
                    Ref<Resource> source = plan["source"];
                    String name = source->get("display_name");
                    Array previous = host->get("diagnostics");
                    TypedArray<Dictionary> diagnostics;
                    for (int n = 0; n < previous.size(); ++n) {
                        Dictionary row = previous[n];
                        if (String(row.get("code", "")) != "particle_light_data" ||
                            String(row.get("emitter", "")) != name)
                            diagnostics.append(row);
                    }
                    for (int n = 0; n < light_errors.size(); ++n) {
                        Dictionary row;
                        row["severity"] = "error";
                        row["code"] = "particle_light_data";
                        row["emitter"] = name;
                        row["message"] = light_errors[n];
                        diagnostics.append(row);
                    }
                    host->set("diagnostics", diagnostics);
                    emitter["light_error_key"] = light_key;
                }
                if (!emitter_lights_verified_empty || !light_errors.is_empty() || !light_records.is_empty() ||
                    light_key != 0)
                    can_latch_empty_lights = false;
            }
            t_ind_lights += ind_dt(tl0, ind_now());
        }
        Transform3D space = bool(plan["local_space"]) ? global_xform : Transform3D();
        Array renderers = emitter["renderers"];
        bool has_non_hidden = false;
        for (int n = 0; n < renderers.size(); ++n) {
            auto tm0 = ind_now();
            Dictionary renderer = renderers[n];
            Node3D *inst = Object::cast_to<Node3D>(static_cast<Object *>(renderer["instance"]));
            if (bool(renderer.get("scoped_hidden", false))) {
                if (inst && inst->is_visible())
                    inst->set_visible(false);
                continue;
            }
            has_non_hidden = true;
            Ref<Resource> source = renderer["source"];
            String type = source->get("renderer_type");
            const bool is_mesh = (type == "MeshRenderer");
            if (type != "RibbonRenderer" && type != "DecalRenderer" && type != "ComponentRenderer" &&
                type != "VolumeRenderer") {
                Dictionary layouts = plan.get("renderer_attributes", Dictionary()),
                           layout = layouts.get(source, Dictionary());
                auto rview = NBNativeParticleView::for_emitter(emitter);
                if (!bool(layout.get("emitter_source", false)) && rview.is_valid()) {
                    if (rview->get_count() == 0 && !bool(renderer.get("binding_invalid", false))) {
                        auto *mm_inst = Object::cast_to<MultiMeshInstance3D>(inst);
                        if (mm_inst) {
                            Ref<MultiMesh> mm = mm_inst->get_multimesh();
                            if (mm.is_valid() && mm->get_visible_instance_count() != 0)
                                mm->set_visible_instance_count(0);
                        }
                        if (inst && inst->is_visible())
                            inst->set_visible(false);
                        continue;
                    }
                    bool invalid = renderer.get("binding_invalid", false);
                    Ref<Resource> emitter_source = plan["source"];
                    bool emitter_vis = bool(emitter_source->get("enabled")) &&
                                       (!filter_enabled || emitter_filter.has(String(emitter_source->get("display_name"))));
                    const bool should_vis = bool(source->get("enabled")) && emitter_vis &&
                                            !invalid && !bool(emitter.get("curve_parameters_invalid", false));
                    if (inst && inst->is_visible() != should_vis)
                        inst->set_visible(should_vis);
                    Array materials = renderer["materials"];
                    for (int64_t slot = 0; slot < materials.size(); ++slot) {
                        Ref<ShaderMaterial> material = materials[slot];
                        if (material.is_valid())
                            material->set_shader_parameter("simulation_time", mat_time);
                    }
                    if (invalid)
                        continue;
                    String offset_ref;
                    if (stock_compiler && source.is_valid()) {
                        uint64_t rid = source->get_instance_id();
                        auto found = revision->saved_camera_offsets.find(rid);
                        if (found != revision->saved_camera_offsets.end())
                            offset_ref = found->second;
                        else {
                            offset_ref = compiler->call("renderer_camera_offset_reference", source);
                            revision->saved_camera_offsets.emplace(rid, offset_ref);
                        }
                    } else {
                        offset_ref = compiler->call("renderer_camera_offset_reference", source);
                    }
                    Dictionary fcfg = Dictionary(plan.get("renderer_filters", Dictionary())).get(source, Dictionary());
                    String en_name = fcfg.get("enabled_name", "None");
                    const bool needs_host_ctx =
                        (!en_name.is_empty() && en_name != "None") || bool(fcfg.get("host_tag", false)) ||
                        bool(layout.get("host_bound", false)) ||
                        (!offset_ref.is_empty() && offset_ref != "None" && !offset_ref.begins_with("Particles."));
                    Dictionary submitted = synchronize_resident(renderer, emitter, camera, global_xform,
                                                                needs_host_ctx ? get_ctx_frame() : Dictionary(),
                                                                builtins, instance_params, offset_ref, is_mesh);
                    renderer_view_errors(host, emitter, source, submitted["errors"]);
                    t_ind_mm += ind_dt(tm0, ind_now());
                    if (bool(submitted["supported"]))
                        continue;
                }
            }
            // Non-resident or special renderer fallback (Ribbon/Decal/Component/Volume):
            Dictionary view = renderer_view(host, emitter, source, builtins);
            Array draw_particles = view["particles"];
            if (type == "RibbonRenderer") {
                if (draw_particles.is_empty() && (!inst || !inst->is_visible()))
                    continue;
                host->call("_sync_ribbon_renderer", emitter, renderer, draw_particles, camera, space);
            } else {
                const char *method = is_mesh ? "_sync_mesh_renderer" : "_sync_sprite_renderer";
                host->call(method, emitter, renderer, draw_particles, camera, space);
            }
        }
        if (build_non_hidden && has_non_hidden)
            discovered_non_hidden.push_back(index);
    }
    if (!revision->all_lights_verified_empty && can_latch_empty_lights)
        revision->all_lights_verified_empty = true;
    if (build_non_hidden) {
        revision->non_hidden_emitter_indices = std::move(discovered_non_hidden);
        revision->non_hidden_emitters_cached = true;
    }
    mark("individual_renderers_lights");
    if (profile) {
        phases["indiv_lights"] = t_ind_lights;
        phases["indiv_mm_sync"] = t_ind_mm;
    }
    if (!revision->cached_stock_host_passes) {
        Ref<Script> hs = host->get_script();
        if (hs.is_valid() && hs->get_path() == "res://addons/angara_fx/runtime/effect_player.gd") {
            Dictionary cmap = hs->get_script_constant_map();
            revision->cached_refraction_pass_script = cmap.get("RefractionPass", Variant());
            revision->cached_surface_pass_script = cmap.get("NativeSurfacePass", Variant());
        }
        revision->cached_stock_host_passes = true;
    }
    if (revision->cached_refraction_pass_script.is_valid())
        NBNativeRendererGeometry::synchronize_refraction(host, camera, revision->cached_refraction_pass_script);
    else
        host->call("_sync_refraction", camera);
    mark("refraction");
    if (revision->cached_surface_pass_script.is_valid())
        NBNativeRendererGeometry::synchronize_lights(host, camera, revision->cached_surface_pass_script);
    else
        host->call("_sync_particle_lights", camera);
    mark("particle_light_pass");
    if (revision->cached_surface_pass_script.is_valid())
        NBNativeRendererGeometry::synchronize_surface(host, camera, revision->cached_surface_pass_script);
    else
        host->call("_sync_native_surface", camera);
    mark("surface");
    revision->last_synced_tick = job.early_tick;
    revision->last_synced_sim_time = job.early_sim_time;
    revision->last_synced_material_time = job.early_mat_time;
    revision->last_synced_render_input_revision = job.early_input_rev;
    revision->last_synced_emitter_data_hash = job.early_emitter_data_hash;
    revision->last_synced_camera_id = job.cam_id;
    revision->last_synced_compositor_id = job.comp_id;
    revision->last_synced_camera_xform = job.cam_xform;
    revision->last_synced_player_xform = job.owner;
    revision->last_synced_user_params_hash = job.early_params_hash;
    revision->last_synced_visible = job.visible_in_tree;
    revision->has_synced_state = true;
    if (profile)
        host->set_meta("angara_fx_renderer_timings_usec", phases);
}
} // namespace godot
