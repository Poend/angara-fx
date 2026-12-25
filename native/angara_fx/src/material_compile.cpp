#include "material_compiler.h"
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <algorithm>
#include <cmath>
namespace godot::nbmaterial {
Dictionary Context::fluid_surface() {
    const Dictionary properties = property("material_properties");
    if (shading_model(properties) != "MSM_SingleLayerWater" ||
        bool(properties.get("tangent_space_normal", properties.get("bTangentSpaceNormal", true))))
        return {};
    const Dictionary nodes = node_map(graph->get("nodes"));
    // Only replace the Niagara direct volume trace. Screen-space normals,
    // mesh water, and other Custom nodes have different input contracts.
    for (const Variant &raw : nodes.values()) {
        const Dictionary n = raw;
        if (text(n, "op") != "Custom")
            continue;
        const Dictionary inputs = n.get("inputs", Dictionary()), p = n.get("properties", Dictionary());
        const Array outputs = p.get("AdditionalOutputs", Array());
        if (!inputs.has("VolumeTexture") || !inputs.has("WorldGridExtents") || !inputs.has("LocalRayStart") ||
            !inputs.has("LocalRayDir") || !inputs.has("SceneDepth") || !inputs.has("ComputeNormals") ||
            text(p, "OutputType") != "CMOT_Float4" || outputs.size() < 2 || outputs.size() > 3 ||
            text(outputs[0], "OutputName") != "Depth" || text(outputs[1], "OutputName") != "Whitewater" ||
            (outputs.size() == 3 && text(outputs[2], "OutputType") != "CMOT_Float3"))
            continue;
        if (options.has("liquid_hit_id"))
            return {};
        options["liquid_hit_id"] = n["id"];
    }
    if (!options.has("liquid_hit_id"))
        return {};
    resolve_outputs(properties, nodes);
    const Dictionary scope = dict({{"id", "root"}, {"nodes", nodes}, {"bindings", Dictionary()},
                                   {"function_paths", Array()}, {"stage", "fragment"}});
    const Dictionary black = constant(list({0.0, 0.0, 0.0}));
    auto output = [&](const String &name, const String &target, const Dictionary &fallback, int channels) {
        const Dictionary value = cast(root_pin(name, fallback, scope), channels);
        body.append(target + String(" = ") + code(value) + ";");
    };
    output("BaseColor", "nb_liquid_color", black, 3);
    output("Normal", "nb_liquid_shading_normal", expression("nb_liquid_normal", 3), 3);
    output("EmissiveColor", "nb_liquid_emission", black, 3);
    output("Opacity", "nb_liquid_opacity", constant(1.0), 1);
    output("Metallic", "nb_liquid_metallic", constant(0.0), 1);
    output("Specular", "nb_liquid_specular", constant(0.5), 1);
    output("Roughness", "nb_liquid_roughness", constant(0.5), 1);
    if (!errors.is_empty())
        return dict({{"diagnostics", errors}});
    // The liquid proxy is a box, not the material's displaced quad. Supply
    // the pre-depth-offset vertex in view space and keep world queries local
    // to the fragment instead of interpolating the corners of that box.
    const String fragment = join(body, "\n");
    if (!fragment.contains("nb_liquid_normal") && !fragment.contains("nb_liquid_hit"))
        return {};
    options["_prune_varyings"] = true;
    options["_frag_refs"] = fragment.replace("nb_original_world_position", "");
    options["_vert_refs"] = "";
    const Dictionary generated = shader_support();
    if (!vertex_body.is_empty() || !Array(generated["vertex"]).is_empty()) {
        error("liquid_vertex", "Surface requires vertex data unavailable from a volume intersection.");
        return dict({{"diagnostics", errors}});
    }
    return dict({{"body", fragment}, {"header", text(generated, "header") + "\n" + join(declarations, "\n")},
                 {"uniforms", uniforms}, {"parameter_bindings", bindings}});
}

// Resolve the graph once per compilation. Nested functions, the vertex and
// fragment stages and the isolated normal pass all read these same pins.
// Only mutate a private copy when a wrapper needs expansion.
void Context::resolve_outputs(const Dictionary &properties, const Dictionary &nodes_dict) {
    output_pins = property("outputs");
    Dictionary &roots = output_pins;
    if (bool(properties.get("bUseMaterialAttributes", false))) {
        bool unwrapped = false;
        if (connected("MaterialAttributes")) {
            Dictionary mapped_roots = roots.duplicate();
            String cur_id = text(mapped_roots["MaterialAttributes"], "source");
            for (int depth = 0; depth < 8 && !cur_id.is_empty(); ++depth) {
                Dictionary ma_node = nodes_dict.get(cur_id, Dictionary());
                String ma_op = text(ma_node, "op");
                String ma_cls = text(ma_node, "class");
                if (ma_op != "MakeMaterialAttributes" && ma_op != "SetMaterialAttributes" &&
                    ma_cls != "MaterialExpressionMakeMaterialAttributes" &&
                    ma_cls != "MaterialExpressionSetMaterialAttributes")
                    break;
                Dictionary ma_inputs = ma_node.get("inputs", Dictionary());
                for (const char *pin : {"BaseColor", "Metallic", "Specular", "Roughness", "Anisotropy",
                                         "EmissiveColor", "Opacity", "OpacityMask", "Normal", "Tangent",
                                         "WorldPositionOffset", "SubsurfaceColor", "ClearCoat",
                                         "AmbientOcclusion", "Refraction", "PixelDepthOffset"}) {
                    if (ma_inputs.has(pin) && !mapped_roots.has(pin))
                        mapped_roots[pin] = ma_inputs[pin];
                }
                unwrapped = true;
                if ((ma_op == "SetMaterialAttributes" || ma_cls == "MaterialExpressionSetMaterialAttributes") &&
                    ma_inputs.has("MaterialAttributes"))
                    cur_id = text(ma_inputs["MaterialAttributes"], "source");
                else
                    cur_id = String();
            }
            if (unwrapped) {
                mapped_roots.erase("MaterialAttributes");
                roots = mapped_roots;
                require("material_attributes_make_unwrapped");
            }
        }
        if (!unwrapped)
            error("material_attributes", "Material Attributes graph expansion is not implemented.");
    }
    if (connected("FrontMaterial")) {
        String fm_src = text(roots["FrontMaterial"], "source");
        Dictionary fm_node = nodes_dict.get(fm_src, Dictionary());
        String fm_cls = text(fm_node, "class");
        String fm_op = text(fm_node, "op");
        if (fm_op == "SubstrateSlabBSDF" || fm_op == "SubstrateUnlitBSDF" ||
            fm_op == "SubstrateVolumetricFogCloudBSDF" ||
            fm_cls == "MaterialExpressionSubstrateSlabBSDF" ||
            fm_cls == "MaterialExpressionSubstrateUnlitBSDF" ||
            fm_cls == "MaterialExpressionSubstrateVolumetricFogCloudBSDF") {
            Dictionary fm_inputs = fm_node.get("inputs", Dictionary());
            Dictionary mapped_roots = roots.duplicate();
            auto map_pin = [&](const String &src_pin, const String &dst_pin) {
                if (fm_inputs.has(src_pin) && !mapped_roots.has(dst_pin))
                    mapped_roots[dst_pin] = fm_inputs[src_pin];
            };
            map_pin("DiffuseAlbedo", "BaseColor");
            map_pin("Albedo", "BaseColor");
            map_pin("EmissiveColor", "EmissiveColor");
            map_pin("Roughness", "Roughness");
            map_pin("Normal", "Normal");
            map_pin("Coverage", "Opacity");
            map_pin("Opacity", "Opacity");
            mapped_roots.erase("FrontMaterial");
            roots = mapped_roots;
            require("substrate_front_material_mapped_to_standard_pbr");
        }
    }
}

Dictionary Context::run() {
    Dictionary result = dict({{"shader_code", ""},
                              {"uniforms", uniforms},
                              {"parameter_bindings", bindings},
                              {"requirements", requirements},
                              {"used_operations", used_ops},
                              {"diagnostics", errors},
                              {"visual_parity", "unverified"}});
    if (graph.is_null()) {
        error("material_graph", "Material graph is missing.");
        return result;
    }
    Array diagnostics = graph->get("diagnostics");
    for (int64_t i = 0; i < diagnostics.size(); ++i) {
        Dictionary item = diagnostics[i];
        if (item.get("severity", Variant()) == Variant("error"))
            errors.append(item.duplicate(true));
    }
    Dictionary properties = property("material_properties");
    String shading = shading_model(properties),
           blend = text(properties, "BlendMode", "BLEND_Opaque");
    String domain = text(properties, "MaterialDomain", "MD_Surface");
    bool volume_domain = domain == "MD_Volume";
    bool single_layer_water = shading == "MSM_SingleLayerWater";
    bool alpha_composite = blend == "BLEND_AlphaComposite";
    const bool translucent = blend == "BLEND_Translucent" || blend == "BLEND_Additive" || alpha_composite;
    bool transparent = translucent || volume_domain || single_layer_water;
    translucent_surface = domain == "MD_Surface" && translucent;
    two_sided = bool(properties.get("TwoSided", false)) || bool(properties.get("bTwoSided", false)) ||
                bool(properties.get("two_sided", false));
    if (domain != "MD_Surface" && domain != "MD_DeferredDecal" && !volume_domain)
        error("material_domain", "Only Surface, DeferredDecal and Volume material domains are implemented.");
    if (domain == "MD_DeferredDecal")
        require("deferred_decal_material_domain_compiled_as_surface");
    if (volume_domain)
        require("volume_material_domain_compiled_as_translucent_proxy");
    if (volume_domain && properties.has("volume_sampling")) {
        const Dictionary policy = properties["volume_sampling"];
        // Register the view resource before graph traversal so folding static
        // material branches cannot change its embedded texture slot.
        if (int64_t(policy.get("jitter", 0)) != 0) {
            Dictionary sample = dict({
                {"op", "TextureSample"}, {"raw_sampler", true}, {"inputs", Dictionary()},
                {"properties", dict({{"Texture", text(policy, "blue_noise")},
                                     {"SamplerType", "SAMPLERTYPE_LinearGrayscale"}})}
            });
            Dictionary noise = texture(sample, Dictionary());
            if (width(noise) != -1 || text(noise, "texture_type") != "Texture2D") {
                error("volume_jitter", "The scalar blue-noise texture must be a bound 2D texture.");
            } else {
                declarations.append("uniform int nb_volume_frame = 0;\n"
                                    "float nb_volume_jitter(ivec2 pixel) {\n"
                                    "    ivec2 size_xy = textureSize(" + code(noise) + ", 0);\n"
                                    "    int layers = max(size_xy.y / size_xy.x, 1);\n"
                                    "    ivec2 address = pixel % ivec2(size_xy.x);\n"
                                    "    address.y += ((nb_volume_frame & 7) % layers) * size_xy.x;\n"
                                    "    return texelFetch(" + code(noise) + ", address, 0).r;\n"
                                    "}");
            }
        } else {
            declarations.append("float nb_volume_jitter(ivec2 pixel) { return 0.0; }");
        }
    }
    if (shading != "MSM_Unlit" && shading != "MSM_DefaultLit" && !single_layer_water)
        error("shading_model", "Unsupported shading model: " + shading);
    if (blend != "BLEND_Opaque" && blend != "BLEND_Masked" && blend != "BLEND_Translucent" &&
        blend != "BLEND_Additive" && !alpha_composite)
        error("blend_mode", "Unsupported blend mode: " + blend);
    Dictionary nodes_dict = node_map(graph->get("nodes"));
    resolve_outputs(properties, nodes_dict);
    for (const char *name : {"MaterialAttributes", "FrontMaterial", "Displacement"})
        if (connected(name))
            error("material_output", String("Output requires a dedicated implementation: ") + name);
    Dictionary scope = dict({{"id", "root"},
                             {"nodes", nodes_dict},
                             {"bindings", Dictionary()},
                             {"function_paths", Array()},
                             {"stage", "fragment"}});
    if (connected("WorldPositionOffset")) {
        Dictionary vertex_scope = scope.duplicate();
        vertex_scope["id"] = "vertex";
        vertex_scope["stage"] = "vertex";
        Dictionary offset =
            cast(root_pin("WorldPositionOffset", constant(list({0.0, 0.0, 0.0})), vertex_scope), 3);
        body.append("vec3 nb_wpo_ue = " + code(offset) + ";");
        body.append("VERTEX += inverse(mat3(MODEL_MATRIX)) * (vec3(nb_wpo_ue.y, nb_wpo_ue.z, -nb_wpo_ue.x) * 0.01);");
        vertex_body.assign(body);
        body.clear();
        require("WorldPositionOffset_requires_nonsingular_model_transform");
    }
    TypedArray<String> outputs;
    String pass = text(options, "render_pass", "surface");
    bool distortion = pass == "distortion", surface = pass == "native_surface",
         premultiplied = !distortion && !surface && shading == "MSM_Unlit" && blend == "BLEND_Additive";
    String ref_method_initial = text(properties, "effective_refraction_method");
    if (ref_method_initial.is_empty())
        ref_method_initial = text(properties, "RefractionMethod", "RM_IndexOfRefraction");
    bool is_2d_offset_initial = (ref_method_initial == "RM_2DOffset" || ref_method_initial == "RM_2D_OFFSET");
    bool additive_refraction = blend == "BLEND_Additive" && connected("Refraction") &&
                               (ref_method_initial == "RM_IndexOfRefraction" || is_2d_offset_initial);
    if (distortion && !connected("Refraction"))
        error("refraction_pass", "Distortion pass requires a connected refraction output.");
    const String imported_lighting = text(options, "lighting_model", text(properties, "lighting_model", ""));
    if (!imported_lighting.is_empty() && (shading.is_empty() || shading == "MSM_DefaultLit")) {
        if (imported_lighting == "MSM_Unlit" || imported_lighting == "MSM_DefaultLit" ||
            imported_lighting == "MSM_Subsurface" || imported_lighting == "MSM_ClearCoat" ||
            imported_lighting == "MSM_SingleLayerWater")
            shading = imported_lighting;
    }
    auto explicit_false_flag = [](const Dictionary &d, const char *k) -> bool {
        if (!d.has(k))
            return false;
        Variant v = d[k];
        if (v.get_type() == Variant::BOOL)
            return !bool(v);
        if (v.get_type() == Variant::INT)
            return int64_t(v) == 0;
        // "unmeasured" or NIL is distinct from false and must NOT disable direct specular.
        return false;
    };
    const bool explicit_spec_off =
        explicit_false_flag(options, "direct_specular_enabled") ||
        explicit_false_flag(options, "direct_specular_participation") ||
        explicit_false_flag(properties, "direct_specular_enabled") ||
        explicit_false_flag(properties, "direct_specular_participation");
    const bool disable_direct_specular =
        bool(options.get("disable_direct_specular", false)) ||
        bool(properties.get("direct_specular_disabled", false)) ||
        bool(properties.get("bFullyRough", false)) ||
        explicit_spec_off;
    const bool explicit_diff_off =
        explicit_false_flag(options, "direct_diffuse_enabled") ||
        explicit_false_flag(properties, "direct_diffuse_enabled");
    const bool disable_direct_diffuse =
        bool(options.get("disable_direct_diffuse", false)) ||
        bool(properties.get("direct_diffuse_disabled", false)) ||
        explicit_diff_off;
    double direct_light_scale = 1.0;
    if (options.has("test_light_intensity") && options.has("calibration_light_intensity")) {
        const double test_i = double(options.get("test_light_intensity", 1.0));
        const double cal_i = double(options.get("calibration_light_intensity", 1.0));
        if (std::isfinite(test_i) && std::isfinite(cal_i) && cal_i > 1e-9)
            direct_light_scale = std::max(0.0, test_i / cal_i);
    } else if (options.has("direct_light_intensity_scale")) {
        const double sc = double(options.get("direct_light_intensity_scale", 1.0));
        if (std::isfinite(sc) && sc >= 0.0)
            direct_light_scale = sc;
    } else if (properties.has("direct_light_intensity_scale")) {
        const double sc = double(properties.get("direct_light_intensity_scale", 1.0));
        if (std::isfinite(sc) && sc >= 0.0)
            direct_light_scale = sc;
    }
    const bool disable_opacity_mask = bool(options.get("disable_opacity_mask", false));
    if (shading == "MSM_Unlit") {
        Dictionary emitted = root_pin("EmissiveColor", constant(list({0.0, 0.0, 0.0})), scope);
        if (blend == "BLEND_Additive")
            outputs.append("ALBEDO = max(" + code(cast(emitted, 3)) + ", vec3(0.0));");
        else
            outputs.append("ALBEDO = min(max(" + code(cast(emitted, 3)) + ", vec3(0.0)), vec3(32256.0));");
    } else {
        outputs.append("ALBEDO = clamp(" +
                       code(cast(root_pin("BaseColor", constant(list({0.0, 0.0, 0.0})), scope), 3)) +
                       ", vec3(0.0), vec3(1.0));");
        const char *source[] = {"Metallic", "Specular", "Roughness", "AmbientOcclusion"},
                   *target[] = {"METALLIC", "SPECULAR", "ROUGHNESS", "AO"};
        // Missing Specular pin defaults to 0.5 (UE5 dielectric F0 = 0.08 * Specular = 0.04, mixed with BaseColor by Metallic).
        double fallback[] = {0.0, 0.5, 0.5, 1.0};
        for (int i = 0; i < 4; ++i) {
            if (i == 1 && disable_direct_specular) {
                outputs.append("SPECULAR = 0.0;");
                continue;
            }
            // Match UE5 BRDF.ush analytical GGX minimum roughness floor (0.04) to prevent
            // Godot Schlick-GGX singularity fireflies when Roughness == 0.0.
            String lo = (i == 2) ? "0.04" : "0.0";
            outputs.append(String(target[i]) + " = clamp(" +
                           code(cast(root_pin(source[i], constant(fallback[i]), scope), 1)) + ", " + lo + ", 1.0);");
        }
        outputs.append("EMISSION = min(max(" +
                       code(cast(root_pin("EmissiveColor", constant(list({0.0, 0.0, 0.0})), scope), 3)) +
                       ", vec3(0.0)), vec3(32256.0));");
        if (connected("Anisotropy")) {
            outputs.append("ANISOTROPY = clamp(" +
                           code(cast(root_pin("Anisotropy", constant(0.0), scope), 1)) + ", -1.0, 1.0);");
            require("anisotropy_output_requires_visual_comparison");
        }
        if (connected("Tangent")) {
            Dictionary tan = cast(root_pin("Tangent", constant(list({1.0, 0.0, 0.0})), scope), 3);
            outputs.append("ANISOTROPY_FLOW = normalize((" + code(tan) + ").xy + vec2(0.00001, 0.0));");
            require("tangent_output_requires_visual_comparison");
        }
        if (connected("ClearCoat")) {
            outputs.append("CLEARCOAT = clamp(" +
                           code(cast(root_pin("ClearCoat", constant(0.0), scope), 1)) + ", 0.0, 1.0);");
            require("clearcoat_output_requires_visual_comparison");
        }
        if (connected("SubsurfaceColor") && !volume_domain) {
            outputs.append("BACKLIGHT = clamp(" +
                           code(cast(root_pin("SubsurfaceColor", constant(list({0.0, 0.0, 0.0})), scope), 3)) +
                           ", vec3(0.0), vec3(1.0));");
            require("subsurface_color_approximated_via_backlight");
        }
        require(surface ? "native_lighting_stage_requires_visual_comparison"
                        : "Godot_DefaultLit_BRDF_requires_visual_comparison");
    }
    if (connected("Normal")) {
        feature("tangent_frame");
        Dictionary normal = root_pin("Normal", constant(list({0.0, 0.0, 1.0})), scope);
        // MP_Normal is a float3 property. Unreal appends zero when the input is a float2.
        normal = width(normal) == 2 ? expression("vec3(" + code(normal) + ", 0.0)", 3) : cast(normal, 3);
        String value = code(normal);
        if (bool(properties.get("bTangentSpaceNormal", true))) {
            // Deferred distortion compiles directly from the graph, bypassing the
            // spatial mesh adapter. Recover UE tangent Y only for imported meshes.
            const String bitangent = distortion ? "(nb_renderer_kind == 3 ? -nb_view_binormal : nb_view_binormal)"
                                                : "nb_view_binormal";
            outputs.append("NORMAL = normalize(nb_view_tangent * (" + value + ").x + " + bitangent + " * (" +
                           value + ").y + nb_view_normal * (" + value + ").z);");
        } else
            outputs.append("NORMAL = normalize(mat3(VIEW_MATRIX) * vec3((" + value + ").y, (" + value +
                           ").z, -(" + value + ").x));");
    }
    if (transparent) {
        if (volume_domain && !connected("Opacity") && connected("SubsurfaceColor")) {
            Dictionary ext = cast(root_pin("SubsurfaceColor", constant(list({0.0, 0.0, 0.0})), scope), 3);
            outputs.append("vec3 nb_vol_ext = max(" + code(ext) + ", vec3(0.0));");
            outputs.append("ALPHA = clamp(1.0 - exp(-max(nb_vol_ext.r, max(nb_vol_ext.g, nb_vol_ext.b))), 0.0, 1.0);");
        } else if (single_layer_water) {
            Dictionary op_val = connected("Opacity") ? cast(root_pin("Opacity", constant(0.65), scope), 1) : constant(0.65);
            outputs.append("float nb_water_fresnel = pow(clamp(1.0 - max(dot(NORMAL, VIEW), 0.0), 0.0, 1.0), 4.0);");
            outputs.append("ALPHA = clamp(mix(clamp(" + code(op_val) + ", 0.25, 0.92), 0.96, nb_water_fresnel), 0.2, 0.96);");
        } else {
            outputs.append("ALPHA = clamp(" + code(cast(root_pin("Opacity", constant(1.0), scope), 1)) +
                           ", 0.0, 1.0);");
        }
    } else if (blend == "BLEND_Masked") {
        Variant clip = properties.get("OpacityMaskClipValue", 0.3333);
        if (!nbdocument::number(clip) || !std::isfinite(double(clip)))
            error("opacity_mask_clip", "OpacityMaskClipValue must be a finite scalar.");
        else {
            Dictionary mask = cast(root_pin("OpacityMask", constant(1.0), scope), 1);
            if (!disable_opacity_mask)
                outputs.append("if ((" + code(mask) + ") - " + number(clip) + " < 0.0) { discard; }");
        }
    }
    if (!distortion && !surface) {
        if (shading == "MSM_Unlit") {
            feature("native_unlit_color_limit");
            outputs.append(String("ALBEDO = nb_limit_unlit_color(ALBEDO, ") +
                           (blend == "BLEND_Additive" ? "ALPHA" : "1.0") + ");");
            if (premultiplied && !additive_refraction)
                outputs.append("PREMUL_ALPHA_FACTOR = ALPHA; ALPHA = 0.0;");
            require("native_unlit_output_limit_exact_for_unit_source_pre_exposure_without_fog;final_fog_and_"
                    "view_exposure_integration_pending");
        } else
            require("native_output_limit_requires_final_lighting_stage;not_reproduced_by_lit_spatial_shader");
    }
    if (connected("Refraction")) {
        String method = text(properties, "effective_refraction_method");
        if (method.is_empty())
            method = text(properties, "RefractionMethod", "RM_IndexOfRefraction");
        bool supported_shading = shading == "MSM_Unlit" || shading == "MSM_DefaultLit" || single_layer_water;
        bool refraction_active = properties.has("refraction_active")
                                     ? bool(properties["refraction_active"])
                                     : (transparent && method != "RM_None");
        bool is_2d_offset = (method == "RM_2DOffset" || method == "RM_2D_OFFSET");
        if (!refraction_active || !transparent || method == "RM_None") {
            // In Unreal Engine, Refraction is inactive on Opaque/Masked materials, RM_None, or when refraction_active=false.
            require("refraction_pin_ignored_for_blend_or_method:" + blend + ":" + method);
        } else if ((method != "RM_PixelNormalOffset" && method != "RM_IndexOfRefraction" && !is_2d_offset) ||
                   !supported_shading)
            error("refraction_mode", "Refraction supports unlit or default-lit translucent/additive/alpha-composite "
                                     "PixelNormalOffset, IndexOfRefraction, or 2DOffset; appearance requires paired validation.");
        else {
            if (!distortion)
                feature("pno");
            feature("depth");
            if (!is_2d_offset)
                feature("tangent_frame");
            require("refraction_requires_camera_accumulation_pass_and_matching_source_render_policy");
            String active_check;
            auto apply_projection = [&]() {
                outputs.append("float nb_projection_x=abs(PROJECTION_MATRIX[0][0]);");
                outputs.append("nb_pno *= VIEWPORT_SIZE * vec2(0.00023,-0.00023) * "
                               "vec2(nb_projection_x,VIEWPORT_SIZE.x/VIEWPORT_SIZE.y*nb_projection_x);");
            };
            if (is_2d_offset) {
                // FHLSLMaterialTranslator uses MFCF_ExactMatch without
                // ReplicateValue for MP_Refraction. A scalar supplies X only.
                Dictionary offset = root_pin("Refraction", constant(list({0.0, 0.0})), scope);
                Dictionary refraction = width(offset) == 1 ? expression("vec2(" + code(offset) + ", 0.0)", 2)
                                                           : cast(offset, 2);
                String unit = text(properties, "refraction_offset_unit", "uv").to_lower();
                if (unit == "pixels" || unit == "px")
                    outputs.append("vec2 nb_pno = (" + code(refraction) + ") / max(VIEWPORT_SIZE, vec2(1.0));");
                else
                    outputs.append("vec2 nb_pno = " + code(refraction) + ";");
                outputs.append(String("if (all(lessThan(abs(nb_pno),vec2(1.0)/max(VIEWPORT_SIZE, vec2(1.0))))) { ") +
                               (distortion ? "discard;" : "nb_pno=vec2(0.0);") + " }");
                // DistortionCommon.ush applies the same viewport and FOV
                // correction to every refraction mode, after subpixel clipping.
                apply_projection();
                String bias = number(-double(properties.get("RefractionDepthBias", 0.0)));
                outputs.append(
                    "float nb_depth_delta=(nb_view_depth(clamp(SCREEN_UV+nb_pno,vec2(0.0),vec2(1.0)),"
                    "INV_PROJECTION_MATRIX)+VERTEX.z)*100.0;");
                outputs.append("nb_pno *= clamp(nb_depth_delta / max(1.0,clamp(abs(" + bias +
                               "*0.5),0.0,50.0))+" + bias + ",0.0,1.0);");
                active_check = "any(greaterThan(abs(nb_pno), vec2(0.000001)))";
            } else {
                Dictionary refraction = cast(root_pin("Refraction", constant(1.0), scope), 1);
                String normal = method == "RM_PixelNormalOffset"
                                    ? "(nb_view_normal.xy - NORMAL.xy * (FRONT_FACING ? 1.0 : -1.0))"
                                    : "(NORMAL.xy * (FRONT_FACING ? 1.0 : -1.0))";
                outputs.append("vec2 nb_pno = " + normal + " * (" + code(refraction) + " - 1.0);");
                outputs.append(String("if (all(lessThan(abs(nb_pno),vec2(1.0)/VIEWPORT_SIZE))) { ") +
                               (distortion ? "discard;" : "nb_pno=vec2(0.0);") + " }");
                apply_projection();
                String bias = number(-double(properties.get("RefractionDepthBias", 0.0)));
                outputs.append(
                    "float "
                    "nb_depth_delta=(nb_view_depth(SCREEN_UV+nb_pno,INV_PROJECTION_MATRIX)+VERTEX.z)*100.0;");
                outputs.append("nb_pno *= clamp(nb_depth_delta / max(1.0,clamp(abs(" + bias +
                               "*0.5),0.0,50.0))+" + bias + ",0.0,1.0);");
                active_check = "abs(" + code(refraction) + "-1.0)>0.000001";
            }
            if (distortion)
                outputs.append(
                    "vec4 nb_packed_offset=vec4(max(nb_pno*4.0,vec2(0.0)),max(-nb_pno*4.0,vec2(0.0))); "
                    "ALBEDO=nb_packed_offset.rgb; ALPHA=nb_packed_offset.a;");
            else {
                outputs.append("vec2 nb_refracted_uv=SCREEN_UV+nb_pno;");
                outputs.append("if (any(lessThan(nb_refracted_uv,vec2(0.0))) || "
                               "any(greaterThan(nb_refracted_uv,vec2(1.0)))) { nb_refracted_uv=SCREEN_UV; }");
                const bool inline_surface = surface && bool(options.get("batch", false)) &&
                    features.has("scene_color_direct") && blend == "BLEND_Translucent";
                const String refrac_gate = inline_surface ? "true" : "!nb_deferred_refraction";
                if (!surface && additive_refraction)
                    outputs.append("if (" + refrac_gate + " && any(notEqual(nb_refracted_uv, SCREEN_UV))) { "
                                   "ALBEDO = textureLod(nb_scene_texture,nb_refracted_uv,0.0).rgb + ALBEDO * ALPHA; "
                                   "PREMUL_ALPHA_FACTOR = 1.0; ALPHA = 1.0; "
                                   "} else { PREMUL_ALPHA_FACTOR = ALPHA; ALPHA = 0.0; }");
                else if ((!surface || inline_surface) && shading == "MSM_Unlit")
                    outputs.append("if (" + refrac_gate + " && " + active_check +
                                   " && any(notEqual(nb_refracted_uv, SCREEN_UV))) { "
                                   "ALBEDO=ALBEDO*ALPHA+textureLod(nb_scene_texture,nb_refracted_uv,0.0).rgb*"
                                   "(1.0-ALPHA); ALPHA=1.0; }");
                else if (!surface)
                    outputs.append("if (" + refrac_gate + " && " + active_check +
                                   " && any(notEqual(nb_refracted_uv, SCREEN_UV))) { "
                                   "ALBEDO *= ALPHA; "
                                   "EMISSION = EMISSION * ALPHA + textureLod(nb_scene_texture,nb_refracted_uv,0.0).rgb * "
                                   "(1.0 - ALPHA); ALPHA = 1.0; }");
            }
        }
    }
    if (connected("PixelDepthOffset")) {
        String mode = text(properties, "PixelDepthOffsetMode", "PDOM_Legacy");
        if (mode != "PDOM_Legacy" && mode != "PDOM_CameraVector")
            error("pixel_depth_offset_mode", "Unsupported PixelDepthOffset mode: " + mode);
        else {
            if (transparent)
                require("PixelDepthOffset_translucent_parity_requires_source_comparison");
            Dictionary offset = cast(root_pin("PixelDepthOffset", constant(0.0), scope), 1);
            feature("pixel_depth_offset");
            require("PixelDepthOffset_shadow_and_lighting_parity_requires_source_comparison");
            // An opaque depth-only prepass omits the fragment function.
            // Unit-alpha scissor forces the same custom depth in both passes.
            if (domain == "MD_Surface" && blend == "BLEND_Opaque" && !transparent && !bool(options.get("batch", false)))
                outputs.append("ALPHA = 1.0; ALPHA_SCISSOR_THRESHOLD = 0.5;");
            outputs.append("float nb_pdo = " + code(offset) + " * 0.01;");
            outputs.append(
                "float nb_axial_depth = -VERTEX.z; bool nb_ortho = PROJECTION_MATRIX[3][3] == 1.0;");
            outputs.append("vec3 nb_forward_ray = nb_ortho ? vec3(0.0,0.0,-1.0) : normalize(VERTEX);");
            if (mode == "PDOM_CameraVector")
                outputs.append("if (!nb_ortho) { nb_pdo *= -nb_forward_ray.z; }");
            outputs.append("float nb_offset_depth = nb_ortho ? max(nb_axial_depth + nb_pdo, nb_axial_depth) "
                           ": nb_axial_depth + nb_pdo;");
            outputs.append("DEPTH = min(nb_project_depth(nb_offset_depth,PROJECTION_MATRIX), FRAGCOORD.z);");
            outputs.append("float nb_world_offset = nb_ortho ? "
                           "(nb_project_depth(2.0*nb_axial_depth-nb_offset_depth,PROJECTION_MATRIX)-"
                           "FRAGCOORD.z)*0.01 : max(nb_pdo,0.0);");
            outputs.append("LIGHT_VERTEX = VERTEX + nb_forward_ray * nb_world_offset;");
        }
    }
    diagnostics = graph->get("diagnostics");
    for (int64_t i = 0; i < diagnostics.size(); ++i) {
        Dictionary item = diagnostics[i];
        if (item.get("severity", Variant()) == Variant("error") && !errors.has(item))
            errors.append(item.duplicate(true));
    }
    if (!errors.is_empty())
        return result;
    TypedArray<String> modes;
    modes.append(two_sided ? "cull_disabled" : "cull_back");
    if (shading == "MSM_Unlit")
        modes.append("unshaded");
    else if (disable_direct_specular)
        modes.append("specular_disabled");
    if (alpha_composite) {
        modes.append("blend_premul_alpha");
        if (!surface && !distortion)
            outputs.append("PREMUL_ALPHA_FACTOR = 1.0;");
    } else if (blend == "BLEND_Additive")
        modes.append(premultiplied ? "blend_premul_alpha" : "blend_add");
    else if (blend == "BLEND_Translucent" || (single_layer_water && blend == "BLEND_Opaque"))
        modes.append("blend_mix");
    if (transparent)
        modes.append("depth_draw_never");
    if (bool(properties.get("bDisableDepthTest", false)))
        modes.append("depth_test_disabled");
    if (features.has("pixel_world_normal")) {
        // MaterialTemplate.ush evaluates MP_Normal before the remaining pixel inputs.
        // Keep the original uniform traversal order for saved imports. The isolated
        // normal scope shares the bound textures, but cannot reuse later locals.
        TypedArray<String> remaining = body;
        body = TypedArray<String>();
        Dictionary normal_scope = scope.duplicate();
        normal_scope["id"] = "surface_normal";
        computing_pixel_normal = true;
        Dictionary normal = root_pin("Normal", constant(list({0.0, 0.0, 1.0})), normal_scope);
        computing_pixel_normal = false;
        String v = width(normal) == 2 ? "vec3(" + code(normal) + ", 0.0)" : code(cast(normal, 3));
        if (bool(properties.get("bTangentSpaceNormal", true))) {
            feature("tangent_frame");
            // Translucent passes do not go through the opaque mesh adapter.
            // Match Transform(Tangent, World) for mesh and sprite tangent Y.
            const String bitangent = translucent_surface
                                         ? "(nb_renderer_kind == 3 ? -nb_view_binormal : nb_view_binormal)"
                                         : "nb_view_binormal";
            body.append("vec3 nb_pixel_world_normal = normalize(mat3(INV_VIEW_MATRIX) * "
                        "(nb_view_tangent * (" + v + ").x + " + bitangent + " * (" + v +
                        ").y + nb_view_normal * (" + v + ").z));");
        } else {
            feature("world");
            body.append("vec3 nb_pixel_world_normal = normalize(nb_to_godot_direction(" + v + "));");
        }
        body.append_array(remaining);
    }
    if (!bool(options.get("batch", false))) {
        options["_prune_varyings"] = true;
        options["_frag_refs"] = join(body, "\n") + "\n" + join(outputs, "\n");
        options["_vert_refs"] = join(vertex_body, "\n");
    }
    if (features.has("tangent_frame") && domain == "MD_Surface" && bool(properties.get("scene_receiver_occlusion", false)))
        feature("receiver_basis");
    Dictionary generated = shader_support();
    String light;
    if ((shading == "MSM_DefaultLit" || single_layer_water) && transparent && !surface && !distortion) {
        String lighting = text(properties, "TranslucencyLightingMode", "TLM_VolumetricNonDirectional");
        require("source_translucency_lighting_volume_sampling_not_reproduced:" + lighting);
        if (lighting == "TLM_VolumetricNonDirectional" ||
            lighting == "TLM_VolumetricPerVertexNonDirectional") {
            modes.append("specular_disabled");
            light = "\nvoid light() { DIFFUSE_LIGHT += LIGHT_COLOR * ATTENUATION * (0.25 / PI); }\n";
        } else if (lighting == "TLM_VolumetricDirectional" ||
                   lighting == "TLM_VolumetricPerVertexDirectional") {
            modes.append("specular_disabled");
            require("directional_translucency_analytic_per_light_SH_requires_volume_for_multi_light_color_"
                    "compression_and_spatial_variation");
            String intensity = number(properties.get("TranslucencyDirectionalLightingIntensity", 1.0));
            light = "\nvoid light() {\n\tvec3 nb_incident = LIGHT_COLOR * ATTENUATION;\n\tfloat "
                    "nb_ambient_luminance = dot(nb_incident * (0.282095 / PI), "
                    "vec3(0.2126390059,0.7151686788,0.0721923153));\n\tfloat nb_directional_reconstruction = "
                    "nb_ambient_luminance / (nb_ambient_luminance + 0.00001);\n\tfloat nb_transfer = "
                    "0.282095 * 0.282095 + (2.0 / 3.0) * 0.488603 * 0.488603 * dot(NORMAL,LIGHT) * " +
                    intensity +
                    " * nb_directional_reconstruction;\n\tDIFFUSE_LIGHT += nb_incident * "
                    "max(nb_transfer,0.0);\n}\n";
        } else if (lighting == "TLM_Surface") {
            // UE5 BasePassPixelShader.usf:1480-1503: TLM_Surface evaluates direct GGX specular
            // along surface NORMAL (do NOT force specular_disabled unless explicitly disabled).
            declarations.append(String("uniform float nb_direct_light_scale = ") + number(direct_light_scale) + String(";"));
            if (disable_direct_specular) {
                light = "\nvoid light() {\n"
                        "\tfloat nb_nol = max(dot(NORMAL, LIGHT), 0.0);\n"
                        "\tDIFFUSE_LIGHT += LIGHT_COLOR * ATTENUATION * (nb_nol / PI);\n"
                        "}\n";
            } else {
                const String spec_varying = "nb_mat_specular";
                declarations.append(String("varying float ") + spec_varying + String(";"));
                outputs.append(spec_varying + String(" = SPECULAR;"));
                light = String("\nvoid light() {\n"
                        "\tfloat nb_nol = max(dot(NORMAL, LIGHT), 0.0);\n"
                        "\tvec3 nb_incident = LIGHT_COLOR * ATTENUATION;\n"
                        "\tDIFFUSE_LIGHT += nb_incident * (nb_nol / PI);\n"
                        "\tfloat nb_light_spec = max(SPECULAR_AMOUNT, 0.0);\n"
                        "\tfloat nb_light_norm = max(nb_direct_light_scale, 0.0);\n"
                        "\tif (nb_nol > 0.0 && nb_light_spec > 0.0 && nb_light_norm > 0.0) {\n"
                        "\t\tfloat nb_nov = max(abs(dot(NORMAL, VIEW)), 0.00001);\n"
                        "\t\tvec3 nb_h = normalize(VIEW + LIGHT);\n"
                        "\t\tfloat nb_noh = clamp(dot(NORMAL, nb_h), 0.0, 1.0);\n"
                        "\t\tfloat nb_voh = clamp(dot(VIEW, nb_h), 0.0, 1.0);\n"
                        "\t\tfloat nb_r = max(ROUGHNESS, 0.04);\n"
                        "\t\tfloat nb_a = max(nb_r * nb_r, 0.001);\n"
                        "\t\tfloat nb_a2 = nb_a * nb_a;\n"
                        "\t\tfloat nb_enorm = nb_a / (nb_a + 0.5 * 0.004675);\n"
                        "\t\tnb_enorm *= nb_enorm;\n"
                        "\t\tfloat nb_denom = (nb_noh * nb_noh) * (nb_a2 - 1.0) + 1.0;\n"
                        "\t\tfloat nb_d = (nb_a2 * nb_enorm) / (PI * nb_denom * nb_denom);\n"
                        "\t\tfloat nb_vis_v = nb_nol * (nb_nov * (1.0 - nb_a) + nb_a);\n"
                        "\t\tfloat nb_vis_l = nb_nov * (nb_nol * (1.0 - nb_a) + nb_a);\n"
                        "\t\tfloat nb_vis = 0.5 / max(nb_vis_v + nb_vis_l, 0.00001);\n"
                        "\t\tfloat nb_mat_spec = clamp(") + spec_varying + String(", 0.0, 1.0);\n"
                        "\t\tvec3 nb_f0 = mix(vec3(0.08 * nb_mat_spec), ALBEDO, METALLIC);\n"
                        "\t\tfloat nb_fc = pow(1.0 - nb_voh, 5.0);\n"
                        "\t\tvec3 nb_f = clamp(50.0 * nb_f0.g, 0.0, 1.0) * nb_fc + (1.0 - nb_fc) * nb_f0;\n"
                        "\t\tSPECULAR_LIGHT += nb_incident * nb_nol * (nb_d * nb_vis) * nb_f * (nb_light_spec * nb_light_norm);\n"
                        "\t}\n"
                        "}\n");
            }
        }
    } else if (shading == "MSM_DefaultLit" && !transparent && !surface && !distortion) {
        // Match UE5.8 DefaultLitBxDF (ShadingModels.ush:129-191, 223-288):
        // Directional source angle is the full angular diameter in degrees.
        // - UE BRDF.ush clamps the roughness axes after applying signed anisotropy.
        // - ComputeEnergyPreservation (diffuse *= 1 - EnvBRDF) & ComputeEnergyConservation (multiscatter)
        // - F0 = mix(0.08 * materialSpecular, BaseColor, Metallic) with decoupled light SPECULAR_AMOUNT
        declarations.append(String("uniform float nb_direct_light_scale = ") + number(direct_light_scale) + String(";"));
        const double source_angle = double(options.get("source_angle_degrees", properties.get("source_angle_degrees", 0.0)));
        declarations.append(String("uniform float nb_source_angle_degrees = ") +
                            number(std::isfinite(source_angle) ? std::clamp(source_angle, 0.0, 180.0) : 0.0) + ";");
        declarations.append("uniform vec4 nb_directional_extent[8];");
        declarations.append("vec2 nb_env_brdf_approx(float r, float nov) {\n"
                            "\tconst vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);\n"
                            "\tconst vec4 c1 = vec4(1.0, 0.0425, 1.04, -0.04);\n"
                            "\tvec4 br = r * c0 + c1;\n"
                            "\tfloat a004 = min(br.x * br.x, exp2(-9.28 * nov)) * br.x + br.y;\n"
                            "\treturn vec2(-1.04, 1.04) * a004 + br.zw;\n"
                            "}");
        declarations.append("float nb_sphere_max_noh(float nov, float nol, float vol, float sin_a) {\n"
                            "\tfloat rol = 2.0 * nol * nov - vol;\n"
                            "\tfloat cos_a = sqrt(max(1.0 - sin_a * sin_a, 0.0));\n"
                            "\tif (rol >= cos_a) return 1.0;\n"
                            "\tfloat r_inv_len_t = sin_a * inversesqrt(max(1.0 - rol * rol, 0.000001));\n"
                            "\tfloat no_tr = r_inv_len_t * (nov - rol * nol);\n"
                            "\tfloat vo_tr = r_inv_len_t * (2.0 * nov * nov - 1.0 - rol * vol);\n"
                            "\tfloat nx_lov = sqrt(clamp(1.0 - nol * nol - nov * nov - vol * vol + 2.0 * nol * nov * vol, 0.0, 1.0));\n"
                            "\tfloat no_br = r_inv_len_t * nx_lov;\n"
                            "\tfloat vo_br = r_inv_len_t * nx_lov * 2.0 * nov;\n"
                            "\tfloat no_lv_tr = nol * cos_a + nov + no_tr;\n"
                            "\tfloat vo_lv_tr = vol * cos_a + 1.0 + vo_tr;\n"
                            "\tfloat p = no_br * vo_lv_tr;\n"
                            "\tfloat q = no_lv_tr * vo_lv_tr;\n"
                            "\tfloat s = vo_br * no_lv_tr;\n"
                            "\tfloat x_num = q * (-0.5 * p + 0.25 * vo_br * no_lv_tr);\n"
                            "\tfloat x_den = p * p + s * (s - 2.0 * p) + no_lv_tr * ((nol * cos_a + nov) * vo_lv_tr * vo_lv_tr + q * (-0.5 * (vo_lv_tr + vol * cos_a) - 0.5));\n"
                            "\tfloat two_x1 = 2.0 * x_num / max(x_den * x_den + x_num * x_num, 0.000001);\n"
                            "\tfloat sin_t = two_x1 * x_den;\n"
                            "\tfloat cos_t = 1.0 - two_x1 * x_num;\n"
                            "\tno_tr = cos_t * no_tr + sin_t * no_br;\n"
                            "\tvo_tr = cos_t * vo_tr + sin_t * vo_br;\n"
                            "\tfloat nl = nol * cos_a + no_tr;\n"
                            "\tfloat vl = vol * cos_a + vo_tr;\n"
                            "\tfloat noh2 = (nl + nov) * (nl + nov) / max(2.0 + 2.0 * vl, 0.000001);\n"
                            "\treturn sqrt(clamp(noh2, 0.0, 1.0));\n"
                            "}");
        if (disable_direct_specular) {
            if (disable_direct_diffuse) {
                light = "\nvoid light() {\n}\n";
            } else {
                light = "\nvoid light() {\n"
                        "\tfloat nb_nol = max(dot(NORMAL, LIGHT), 0.0);\n"
                        "\tDIFFUSE_LIGHT += LIGHT_COLOR * ATTENUATION * (nb_nol / PI);\n"
                        "}\n";
            }
        } else {
            const String spec_varying = "nb_mat_specular";
            declarations.append(String("varying float ") + spec_varying + String(";"));
            outputs.append(spec_varying + String(" = SPECULAR;"));
            // The spatial renderer may widen roughness between fragment() and
            // light(). The source BRDF takes the material's original value.
            declarations.append("varying float nb_mat_roughness;");
            outputs.append("nb_mat_roughness = ROUGHNESS;");
            const bool has_aniso = connected("Anisotropy");
            if (has_aniso) {
                declarations.append("varying float nb_mat_anisotropy;");
                declarations.append("varying vec3 nb_mat_tangent;");
                outputs.append("nb_mat_anisotropy = ANISOTROPY;");
                outputs.append("nb_mat_tangent = TANGENT;");
                outputs.append("if (nb_renderer_kind == 3) { nb_mat_tangent = nb_view_tangent; }");
            }
            // Forward+ multiplies DIFFUSE_LIGHT by ALBEDO and (1 - METALLIC)
            // after light(). Only the source microfacet preservation remains.
            // ShadingEnergyConservationTemplate uses directional albedo
            // luminance for transmission through the specular layer. Applying
            // this term per channel suppresses saturated metallic highlights.
            String diff_stmt = disable_direct_diffuse
                                   ? String("")
                                   : String("\tfloat nb_f90 = clamp(50.0 * max(nb_f0.r, max(nb_f0.g, nb_f0.b)), 0.0, 1.0);\n"
                                            "\tvec3 nb_energy = nb_ec * (nb_f0 * nb_ab.x + vec3(nb_f90 * nb_ab.y));\n"
                                            "\tfloat nb_diff_preserve = clamp(1.0 - dot(nb_energy, vec3(0.2126390059, 0.7151686788, 0.0721923154)), 0.0, 1.0);\n"
                                            "\tDIFFUSE_LIGHT += nb_incident * (nb_nol / PI) * nb_diff_preserve;\n");
            String aniso_block = has_aniso
                                     ? String("\t\tfloat nb_aniso = clamp(nb_mat_anisotropy, -1.0, 1.0);\n"
                                              "\t\tif (nb_aniso != 0.0) {\n"
                                              "\t\t\tfloat nb_ax = max(nb_a * (1.0 + nb_aniso), 0.001);\n"
                                              "\t\t\tfloat nb_ay = max(nb_a * (1.0 - nb_aniso), 0.001);\n"
                                              "\t\t\tvec3 nb_t_raw = nb_mat_tangent - NORMAL * dot(NORMAL, nb_mat_tangent);\n"
                                              "\t\t\tvec3 nb_t = dot(nb_t_raw, nb_t_raw) > 0.00000001 ? normalize(nb_t_raw) : normalize(cross(abs(NORMAL.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0), NORMAL));\n"
                                              "\t\t\tvec3 nb_b = cross(NORMAL, nb_t);\n"
                                              "\t\t\tfloat nb_xoh = dot(nb_t, nb_h), nb_yoh = dot(nb_b, nb_h);\n"
                                              "\t\t\tfloat nb_xov = dot(nb_t, VIEW), nb_yov = dot(nb_b, VIEW);\n"
                                              "\t\t\tfloat nb_xol = dot(nb_t, LIGHT), nb_yol = dot(nb_b, LIGHT);\n"
                                              "\t\t\tfloat nb_ad = (nb_xoh * nb_xoh) / (nb_ax * nb_ax) + (nb_yoh * nb_yoh) / (nb_ay * nb_ay) + nb_noh_raw * nb_noh_raw;\n"
                                              "\t\t\tnb_d = 1.0 / (PI * nb_ax * nb_ay * nb_ad * nb_ad);\n"
                                              "\t\t\tfloat nb_lv = nb_nol * length(vec3(nb_ax * nb_xov, nb_ay * nb_yov, nb_nov));\n"
                                              "\t\t\tfloat nb_ll = nb_nov * length(vec3(nb_ax * nb_xol, nb_ay * nb_yol, nb_nol));\n"
                                              "\t\t\tnb_vis = 0.5 / max(nb_lv + nb_ll, 0.00001);\n"
                                              "\t\t}\n")
                                     : String("");
            light = String("\nvoid light() {\n"
                    "\tfloat nb_nol = max(dot(NORMAL, LIGHT), 0.0);\n"
                    "\tvec3 nb_incident = LIGHT_COLOR * ATTENUATION;\n"
                    "\tfloat nb_signed_nov = dot(NORMAL, VIEW);\n"
                    "\tfloat nb_nov = min(abs(nb_signed_nov) + 0.00001, 1.0);\n"
                    "\tfloat nb_r = max(nb_mat_roughness, 0.04);\n"
                    "\tfloat nb_mat_spec = clamp(") + spec_varying + String(", 0.0, 1.0);\n"
                    "\tvec3 nb_f0 = mix(vec3(0.08 * nb_mat_spec), ALBEDO, METALLIC);\n"
                    "\tvec2 nb_ab = nb_env_brdf_approx(nb_r, nb_nov);\n"
                    "\tvec3 nb_ec = vec3(1.0) + nb_f0 * (1.0 / max(nb_ab.x + nb_ab.y, 0.0001) - 1.0);\n") +
                    diff_stmt +
                    String("\tfloat nb_light_spec = max(SPECULAR_AMOUNT, 0.0);\n"
                    "\tfloat nb_light_norm = max(nb_direct_light_scale, 0.0);\n"
                    "\tif (nb_nol > 0.0 && nb_light_spec > 0.0 && nb_light_norm > 0.0) {\n"
                    "\t\tvec3 nb_h = normalize(VIEW + LIGHT);\n"
                    "\t\tfloat nb_noh_raw = clamp(dot(NORMAL, nb_h), 0.0, 1.0);\n"
                    "\t\tfloat nb_voh = clamp(dot(VIEW, nb_h), 0.0, 1.0);\n"
                    "\t\tfloat nb_a = max(nb_r * nb_r, 0.001);\n"
                    "\t\tfloat nb_a2 = nb_a * nb_a;\n"
                    "\t\tfloat nb_sin_a = 0.0; if (LIGHT_IS_DIRECTIONAL) { nb_sin_a = sin(radians(nb_source_angle_degrees) * 0.5); vec3 world_light = mat3(INV_VIEW_MATRIX) * LIGHT; float closest = 0.9999; for (int i = 0; i < 8; i++) { vec4 extent = nb_directional_extent[i]; float alignment = dot(world_light,extent.xyz); if (alignment > closest) { closest = alignment; nb_sin_a = extent.w; } } }\n"
                    "\t\tfloat nb_new_a2 = nb_a2 + 0.25 * nb_sin_a * (3.0 * nb_a + nb_sin_a) / (nb_voh + 0.001);\n"
                    "\t\tfloat nb_enorm = nb_a2 / nb_new_a2;\n"
                    "\t\tfloat nb_noh = nb_sin_a > 0.0 ? nb_sphere_max_noh(nb_signed_nov, nb_nol, dot(VIEW, LIGHT), nb_sin_a) : nb_noh_raw;\n"
                    "\t\tfloat nb_denom = (nb_noh * nb_noh) * (nb_a2 - 1.0) + 1.0;\n"
                    "\t\tfloat nb_d = (nb_a2 * nb_enorm) / (PI * nb_denom * nb_denom);\n"
                    "\t\tfloat nb_vis_v = nb_nol * (nb_nov * (1.0 - nb_a) + nb_a);\n"
                    "\t\tfloat nb_vis_l = nb_nov * (nb_nol * (1.0 - nb_a) + nb_a);\n"
                    "\t\tfloat nb_vis = 0.5 / max(nb_vis_v + nb_vis_l, 0.00001);\n") +
                    aniso_block +
                    String("\t\tfloat nb_fc = pow(1.0 - nb_voh, 5.0);\n"
                    "\t\tvec3 nb_f = clamp(50.0 * nb_f0.g, 0.0, 1.0) * nb_fc + (1.0 - nb_fc) * nb_f0;\n"
                    "\t\tSPECULAR_LIGHT += nb_incident * nb_nol * (nb_d * nb_vis) * nb_f * nb_ec * (nb_light_spec * nb_light_norm);\n"
                    "\t}\n"
                    "}\n");
        }
    }
    if (bool(properties.get("scene_receiver_occlusion", false)) && domain == "MD_Surface" &&
        (blend == "BLEND_Opaque" || blend == "BLEND_Masked") && shading == "MSM_DefaultLit") {
        // UE initializes SurfaceShadow from the screen-space occlusion buffer.
        // A light with a shadow map replaces that value with its own shadow terms.
        declarations.append("uniform sampler2D nb_receiver_ao : hint_default_white, filter_nearest, repeat_disable;");
        declarations.append("uniform vec3 nb_unshadowed_directions[8];");
        declarations.append("varying float nb_receiver_visibility;");
        outputs.append("nb_receiver_visibility = textureLod(nb_receiver_ao, SCREEN_UV, 0.0).r;");
        outputs.append("EMISSION *= nb_receiver_visibility;");
        if (light.contains("LIGHT_COLOR * ATTENUATION")) {
            const Dictionary cvars = properties.get("source_render_cvars", Dictionary());
            auto setting = [&](const char *name, int fallback) {
                const Variant value = cvars.get(name, fallback);
                if (value.get_type() == Variant::STRING) {
                    const String text = value;
                    return text.is_valid_int() ? int(text.to_int()) : fallback;
                }
                return value.get_type() == Variant::INT || value.get_type() == Variant::FLOAT ? int(value) : fallback;
            };
            // ShadingEnergyConservation.ush enables the energy terms for the
            // adaptive Substrate GBuffer or a legacy project that opts in.
            const bool adaptive = setting("r.Substrate", 0) && setting("r.Substrate.ProjectGBufferFormat", 1) > 0;
            const bool energy = adaptive || setting("r.Material.EnergyConservation", 0) > 0;
            if (!energy || !setting("r.Shading.EnergyPreservation", 1))
                light = light.replace(" * nb_diff_preserve;", ";");
            if (!energy || !setting("r.Shading.EnergyConservation", 1))
                light = light.replace("* nb_f * nb_ec *", "* nb_f *").replace("nb_energy = nb_ec * ", "nb_energy = ");
            const int format = setting("r.GBufferFormat", 1);
            String inputs;
            if (!adaptive && format < 5) {
                // Godot applies decals before light() and multiplies DIFFUSE_LIGHT
                // by ALBEDO afterwards. Preserve that split for the packed sRGB8
                // base color and UNORM8 material properties.
                const bool authored_roughness = light.contains("nb_mat_roughness");
                light = light.replace("ALBEDO", "nb_gbuffer_rgb")
                             .replace("nb_mat_roughness", "nb_gbuffer_roughness")
                             .replace("ROUGHNESS", "nb_gbuffer_roughness")
                             .replace("METALLIC", "nb_gbuffer_metallic")
                             .replace("clamp(nb_mat_specular, 0.0, 1.0)", "roundEven(clamp(nb_mat_specular, 0.0, 1.0) * 255.0) / 255.0")
                             .replace("DIFFUSE_LIGHT +=", "DIFFUSE_LIGHT += (nb_gbuffer_rgb / max(ALBEDO, vec3(1e-6))) *");
                inputs += R"NB(
    vec3 nb_source = clamp(ALBEDO, vec3(0.0), vec3(1.0));
    vec3 nb_enc = mix(nb_source * 12.92, 1.055 * pow(nb_source, vec3(1.0 / 2.4)) - 0.055, greaterThan(nb_source, vec3(0.0031308)));
    vec3 nb_quant = roundEven(nb_enc * 255.0) / 255.0;
    vec3 nb_gbuffer_rgb = mix(nb_quant / 12.92, pow((nb_quant + 0.055) / 1.055, vec3(2.4)), greaterThan(nb_quant, vec3(0.04045)));
    float nb_gbuffer_roughness = roundEven(clamp(ROUGHNESS, 0.0, 1.0) * 255.0) / 255.0;
    float nb_gbuffer_metallic = roundEven(clamp(METALLIC, 0.0, 1.0) * 255.0) / 255.0;
)NB";
                if (authored_roughness)
                    inputs = inputs.replace("clamp(ROUGHNESS,", "clamp(nb_mat_roughness,");
                if (format != 3) {
                    light = light.replace("dot(NORMAL,", "dot(nb_surface_normal,");
                    inputs += String("    const float nb_normal_max = ") + (format == 0 ? "255.0;" : "1023.0;") + R"NB(
    vec3 nb_nw = mat3(INV_VIEW_MATRIX) * NORMAL;
    vec3 nb_nue = vec3(-nb_nw.z, nb_nw.x, nb_nw.y);
    vec3 nb_npacked = roundEven(clamp(nb_nue * 0.5 + 0.5, vec3(0.0), vec3(1.0)) * nb_normal_max) / nb_normal_max;
    vec3 nb_nd = nb_npacked * 2.0 - 1.0;
    vec3 nb_surface_normal = normalize(transpose(mat3(INV_VIEW_MATRIX)) * vec3(nb_nd.y, nb_nd.z, -nb_nd.x));
)NB";
                }
            }
            light = light.replace("LIGHT_COLOR * ATTENUATION", "LIGHT_COLOR * ATTENUATION * nb_direct_visibility")
                         .replace("void light() {", String("void light() {") + inputs + R"NB(
    float nb_direct_visibility = 1.0;
    if (LIGHT_IS_DIRECTIONAL) {
        vec3 nb_light_dir = mat3(INV_VIEW_MATRIX) * LIGHT;
        for (int i = 0; i < 8; ++i) {
            if (dot(nb_unshadowed_directions[i], nb_light_dir) > 0.99999) {
                nb_direct_visibility = nb_receiver_visibility;
                break;
            }
        }
    })NB");
        }
    }
    if (features.has("scene_color_direct"))
        declarations.append("const bool nb_scene_color_direct = true;");
    if (features.has("scene_world_normal")) {
        declarations.append("#if CURRENT_RENDERER == RENDERER_FORWARD_PLUS\n"
                            "uniform sampler2D nb_scene_normals : hint_normal_roughness_texture, repeat_disable, filter_nearest;\n"
                            "#endif");
        declarations.append("vec3 nb_reconstruct_scene_world_normal(vec2 uv, mat4 inv_projection, mat4 inv_view) {\n"
                            "\tfloat raw_d = textureLod(nb_depth_texture, uv, 0.0).r;\n"
                            // PPI_WorldNormal uses GetScreenSpaceData(UV, false). A cleared
                            // reverse-Z pixel has zero packed channels. Near depth 1 is valid.
                            "\tif (raw_d == 0.0) return vec3(-1.0);\n"
                            "#if CURRENT_RENDERER == RENDERER_FORWARD_PLUS\n"
                            "\tvec3 n = textureLod(nb_scene_normals, uv, 0.0).xyz * 2.0 - 1.0;\n"
                            "\treturn nb_to_ue_direction(normalize(mat3(inv_view) * n));\n"
                            "#else\n"
                            "\tvec3 ndc = vec3(uv * 2.0 - 1.0, raw_d);\n"
                            "#if CURRENT_RENDERER == RENDERER_COMPATIBILITY\n"
                            "\tndc.z = raw_d * 2.0 - 1.0;\n"
                            "#endif\n"
                            "\tvec4 vp = inv_projection * vec4(ndc, 1.0);\n"
                            "\tvec3 view_pos = abs(vp.w) > 0.000001 ? (vp.xyz / vp.w) : vec3(0.0);\n"
                            "\tvec3 wpos = (inv_view * vec4(view_pos, 1.0)).xyz;\n"
                            "\tvec3 gn = cross(dFdy(wpos), dFdx(wpos));\n"
                            "\tfloat len2 = dot(gn, gn);\n"
                            "\tif (len2 <= 0.000000000001) {\n"
                            "\t\treturn vec3(0.0);\n"
                            "\t}\n"
                            "\tgn *= inversesqrt(len2);\n"
                            "\tif (dot(gn, inv_view[3].xyz - wpos) < 0.0) {\n"
                            "\t\tgn = -gn;\n"
                            "\t}\n"
                            "\treturn nb_to_ue_direction(gn);\n"
                            "#endif\n"
                            "}");
    }
    TypedArray<String> fragment;
    fragment.append_array(body);
    fragment.append_array(outputs);
    Array vertex = Array(generated["vertex"]).duplicate();
    vertex.append_array(vertex_body);
    result["parts"] = dict({{"source_blend", blend},
                            {"lighting_model", shading},
                            {"direct_specular_enabled",
                             shading != "MSM_Unlit" && !disable_direct_specular && !modes.has("specular_disabled")},
                            {"direct_diffuse_enabled", shading != "MSM_Unlit" && !disable_direct_diffuse},
                            {"direct_light_intensity_scale", direct_light_scale},
                            {"opacity_mask_disabled", disable_opacity_mask},
                            {"native_premultiplied_additive", premultiplied},
                            {"render_modes", modes.duplicate()},
                            {"features", features.duplicate()},
                            {"declarations", declarations.duplicate()},
                            {"support", generated},
                            {"vertex", vertex_body.duplicate()},
                            {"fragment", fragment.duplicate()},
                            {"light", light.trim_prefix("\nvoid light() {").trim_suffix("}\n")},
                            {"uniform_aliases", aliases.duplicate()}});
    Dictionary formats;
    Array keys = textures.keys();
    for (int64_t i = 0; i < keys.size(); ++i) {
        Ref<Texture2D> texture = textures[keys[i]];
        Dictionary provenance =
            texture.is_valid() ? Dictionary(texture->get_meta("angara_fx_native_texture", Dictionary()))
                               : Dictionary();
        formats[keys[i]] = text(provenance, "native_format");
    }
    result["native_texture_formats"] = formats;
    result["shader_code"] = "shader_type spatial;\nrender_mode " + join(modes, ", ") + ";\n" +
                            text(generated, "header") + "\n" + join(declarations, "\n") +
                            "\nvoid vertex() {\n\t" + join(vertex, "\n\t") + "\n}\nvoid fragment() {\n\t" +
                            join(fragment, "\n\t") + "\n}\n" + light;
    return result;
}
} // namespace godot::nbmaterial
namespace godot {
// Sealed graphs and freshly generated materials use the same proxy integration.
String NBNativeMaterialCompiler::integrate_volume(const String &code, const String &legacy_sampler) {
    const String position = "(INV_VIEW_MATRIX * vec4(VERTEX,1.0)).xyz";
    const int start = code.find("void fragment() {");
    const int end = code.find("ALPHA = clamp(1.0 - exp(-max(nb_vol_ext");
    if (start >= 0 && end > start && code.contains(position) && code.contains("uniform sampler3D ") &&
        code.contains("render_mode cull_back, blend_add, depth_draw_never, specular_disabled;")) {
        String head = code.substr(0, start).replace(
            "render_mode cull_back, blend_add, depth_draw_never, specular_disabled;",
            "render_mode cull_front, blend_premul_alpha, depth_draw_never, depth_test_disabled, ambient_light_disabled, specular_disabled;");
        String body = code.substr(start + 17, end - start - 17).replace(position, "nb_world_sample")
            .replace("EMISSION =", "vec3 nb_emit =")
            .replace("ALBEDO =", "vec3 nb_scatter =");
        // The unit cube is raster geometry. Niagara's material local space is
        // the scene proxy's unscaled component space in centimeter units.
        // A second inverse of the proxy box would shrink and recenter UVW.
        if (head.contains("mat4 nb_transported_instance_matrix = ")) {
            head = head.replace("void vertex() {",
                "uniform mat4 nb_volume_component_to_world = mat4(1.0);\n"
                "uniform bool nb_volume_has_component = false;\n"
                "void vertex() {\n"
                "\tmat4 nb_material_matrix = nb_volume_has_component ? nb_volume_component_to_world : MODEL_MATRIX;")
                .replace("nb_transported_instance_matrix = inverse(MODEL_MATRIX);",
                         "nb_transported_instance_matrix = inverse(nb_material_matrix);")
                .replace("nb_transported_instance_matrix = MODEL_MATRIX;",
                         "nb_transported_instance_matrix = nb_material_matrix;");
        }
        // The ray/box intersection needs safe division even if static folding
        // removed every graph node that requested the regular math helpers.
        if (!head.contains("vec3 nb_safe_divisor(")) {
            head += R"VOL(
vec3 nb_safe_divisor(vec3 d) {
    vec3 eps = mix(vec3(0.00001),vec3(-0.00001),lessThan(d,vec3(0.0)));
    return mix(d,eps,lessThan(abs(d),vec3(0.00001)));
}
)VOL";
        }
        // Older sealed graphs have already folded UseLegacyVolumeSample.
        // Adapt only the VolumeTex read, never ramps or other volume inputs.
        if (!legacy_sampler.is_empty() && head.contains("uniform sampler3D " + legacy_sampler + " ")) {
            head += R"VOL(
uniform bool nb_paired_rg = false;
vec4 nb_legacy_volume_read(sampler3D volume_map, vec3 coord) {
    vec4 value = texture(volume_map, coord);
    if (nb_paired_rg) value.b = value.g;
    return value;
}
)VOL";
            body = body.replace("texture(" + legacy_sampler + ",", "nb_legacy_volume_read(" + legacy_sampler + ",");
        }
        // Legacy graphs do not carry the original view texture. Preserve
        // midpoint sampling for these imports without generating synthetic noise.
        if (!head.contains("float nb_volume_jitter("))
            head += "\nfloat nb_volume_jitter(ivec2 pixel) { return 0.5; }\n";
        return head + R"VOL(
uniform sampler2D nb_volume_depth : hint_depth_texture, repeat_disable, filter_nearest;
uniform mat4 nb_volume_world_to_box;
uniform bool nb_volume_has_box = false;
uniform mat4 nb_volume_world_to_cache;
uniform bool nb_volume_has_cache_box = false;
uniform vec4 nb_volume_voxels_step = vec4(0.0);
uniform vec3 nb_volume_local_size_cm = vec3(0.0);
uniform int nb_volume_max_steps = 256;
uniform float nb_volume_step_cm = -1.0;
uniform bool nb_volume_entry_sample = false;
uniform float nb_volume_max_trace_cm = 30000.0;
uniform int nb_volume_downsample = 2;
uniform int nb_volume_upsample = 2;
uniform int nb_volume_filter = 2;
uniform vec3 nb_volume_luminance = vec3(0.2126390059, 0.7151686788, 0.0721923154);
// Incident radiance is pre-exposed in the lighting volume, whereas the
// density, extinction and emission graph is evaluated at camera samples.
uniform sampler3D nb_incident_cache : repeat_disable, filter_linear;
uniform float nb_cache_inverse_exposure = 0.0;
vec2 nb_volume_taps(vec2 relative) {
    if (nb_volume_upsample == 2)
        return max(vec2(1.0) - abs(relative), vec2(0.0));
    return step(vec2(0.0), relative) - step(vec2(1.0), relative);
}
void fragment() {
    mat4 world_to_box = nb_volume_has_box ? nb_volume_world_to_box : inverse(MODEL_MATRIX);
    vec2 nb_pixel = floor(SCREEN_UV * VIEWPORT_SIZE);
    float nb_stride = float(clamp(nb_volume_downsample, 1, 8));
    vec2 nb_cell = floor(nb_pixel / nb_stride);
    vec2 nb_phase = nb_pixel / nb_stride - nb_cell;
    vec2 nb_last = ceil(VIEWPORT_SIZE / nb_stride) - vec2(1.0);
    vec3 nb_radiance = vec3(0.0);
    vec3 nb_scatter_sum = vec3(0.0);
    float nb_opacity = 0.0;
    int nb_count = nb_stride > 1.0 && nb_volume_upsample != 0 ? 9 : 1;
    for (int nb_tap = 0; nb_tap < nb_count; ++nb_tap) {
        vec2 nb_offset = nb_count > 1 ? vec2(float(nb_tap%3), float(nb_tap/3))-vec2(1.0) : vec2(0.0);
        vec2 nb_weights = nb_volume_taps(nb_phase - nb_offset);
        if (nb_count > 1 && nb_volume_filter == 2) {
            // Combine the bilinear/nearest upsample and separable 3x3 Gaussian
            // in the low-resolution lattice before evaluating expensive rays.
            nb_weights = 0.5 * nb_weights + 0.25 * (
                nb_volume_taps(nb_phase - nb_offset - vec2(1.0/nb_stride)) +
                nb_volume_taps(nb_phase - nb_offset + vec2(1.0/nb_stride)));
        }
        float nb_weight = nb_weights.x * nb_weights.y;
        if (nb_weight <= 0.0) continue;
        ivec2 nb_coord = ivec2(clamp(nb_cell + nb_offset, vec2(0.0), nb_last) * nb_stride);
        vec2 nb_ndc = vec2(nb_coord) * (2.0 / VIEWPORT_SIZE) - vec2(1.0);
        vec4 nb_view_point = INV_PROJECTION_MATRIX * vec4(nb_ndc, 1.0, 1.0);
        bool nb_orthographic = PROJECTION_MATRIX[3][3] == 1.0;
        vec3 nb_view_ray = nb_orthographic ? vec3(0.0,0.0,-1.0) : normalize(nb_view_point.xyz);
        vec3 eye = INV_VIEW_MATRIX[3].xyz;
        if (nb_orthographic)
            eye += mat3(INV_VIEW_MATRIX) * vec3(nb_view_point.xy / nb_view_point.w, 0.0);
        vec3 ray = normalize(mat3(INV_VIEW_MATRIX) * nb_view_ray);
        vec3 origin = (world_to_box * vec4(eye,1.0)).xyz;
        vec3 dir = mat3(world_to_box) * ray;
        vec3 invdir = 1.0 / nb_safe_divisor(dir);
        vec3 lo = (-vec3(0.5)-origin)*invdir;
        vec3 hi = (vec3(0.5)-origin)*invdir;
        vec3 bounds_min = min(lo,hi);
        vec3 bounds_max = max(lo,hi);
        float near_t = max(0.0,max(bounds_min.x,max(bounds_min.y,bounds_min.z)));
        float far_t = min(bounds_max.x,min(bounds_max.y,bounds_max.z));
        // Unreal clamps linear view depth before unprojecting the end point.
        float nb_axial_m = nb_volume_max_trace_cm * 0.01;
        float device_z = texelFetch(nb_volume_depth, nb_coord, 0).r;
        if (device_z > 0.0) {
            vec4 hit = INV_PROJECTION_MATRIX * vec4(nb_ndc, device_z, 1.0);
            if (hit.w > 0.0) nb_axial_m = min(nb_axial_m, -hit.z / hit.w);
        }
        far_t = min(far_t, nb_axial_m / max(-nb_view_ray.z, 1e-8));
        if (far_t <= near_t) continue;
        bool nb_has_size = nb_volume_has_box && all(greaterThan(nb_volume_local_size_cm, vec3(0.0)));
        float nb_cm_per_m = nb_has_size ? length(dir * nb_volume_local_size_cm) : 100.0;
        float step_m = (far_t-near_t)/96.0;
        int steps = 96;
        if (nb_volume_has_box && (nb_volume_voxels_step.w > 0.0 || nb_volume_step_cm > 0.0)) {
            // One local half-voxel in the fastest crossing dimension.
            vec3 rate = abs(dir) * nb_volume_voxels_step.xyz;
            float voxel_step = 0.5 * nb_volume_voxels_step.w / max(max(rate.x,rate.y),max(rate.z,1e-8));
            float candidate_cm = nb_volume_step_cm > 0.0 ? nb_volume_step_cm : voxel_step * nb_cm_per_m;
            float diagonal_cm = length(nb_volume_local_size_cm);
            if (!nb_has_size) {
                mat3 box = inverse(mat3(world_to_box));
                diagonal_cm = 100.0 * length(vec3(length(box[0]),length(box[1]),length(box[2])));
            }
            candidate_cm = max(candidate_cm, 0.01);
            int budget = max(nb_volume_max_steps, 1);
            if (int(diagonal_cm / candidate_cm) > budget)
                candidate_cm = diagonal_cm / float(budget);
            step_m = candidate_cm / nb_cm_per_m;
            steps = max(int(ceil((far_t-near_t)/step_m)),1);
        }
        float nb_jitter = nb_volume_entry_sample ? 0.0 : nb_volume_jitter(nb_coord);
        vec3 grid_origin = vec3(-origin.z,origin.x,origin.y);
        vec3 grid_dir = vec3(-dir.z,dir.x,dir.y);
        vec3 tr = vec3(1.0);
        vec3 scatter = vec3(0.0);
        vec3 radiance = vec3(0.0);
        for (int i=0;i<steps;i++) {
            float segment_start = near_t + float(i)*step_m;
            if (segment_start >= far_t) break;
            // Clip only the unjittered integration span at the last segment.
            float step_cm = min(step_m,far_t-segment_start) * nb_cm_per_m;
            float sample_t = segment_start + nb_jitter * step_m;
            vec3 nb_world_sample = eye + ray*sample_t;
)VOL" + body + R"VOL(
            vec3 attenuation = exp(-nb_vol_ext * step_cm);
            radiance += tr * nb_emit * step_cm;
            // UE live shading integrates the scattering coefficient at the
            // current sample, then advances the Beer transmittance for the next.
            vec3 weight = tr * (nb_scatter * nb_vol_ext) * step_cm;
            if (nb_cache_inverse_exposure > 0.0) {
                // Fetch the lighting cache at the same jittered location as extinction.
                vec3 grid = grid_origin + grid_dir * sample_t;
                if (nb_volume_has_cache_box) {
                    vec3 cache_local = (nb_volume_world_to_cache * vec4(nb_world_sample, 1.0)).xyz;
                    grid = vec3(-cache_local.z, cache_local.x, cache_local.y);
                }
                vec3 uvw = clamp(grid + vec3(0.5), vec3(0.0), vec3(1.0));
                vec3 incident = textureLod(nb_incident_cache, uvw, 0.0).rgb;
                radiance += weight * incident * (nb_cache_inverse_exposure / (4.0 * PI));
            } else {
                scatter += weight;
            }
            tr *= attenuation;
            if (all(lessThan(tr,vec3(1e-7)))) break;
        }
        nb_radiance += nb_weight * radiance;
        nb_scatter_sum += nb_weight * scatter;
        nb_opacity += nb_weight * dot(vec3(1.0)-tr, nb_volume_luminance);
    }
    // The integrated source already includes transmittance. Premultiplied
    // composition also represents emission with zero extinction exactly.
    ALPHA = nb_opacity;
    PREMUL_ALPHA_FACTOR = 1.0;
    EMISSION = nb_radiance;
    ALBEDO = nb_scatter_sum;
}
void light() {
    // Isotropic phase function. Surface normals do not affect in-scattering.
    DIFFUSE_LIGHT += LIGHT_COLOR * ATTENUATION / (4.0 * PI);
}
)VOL";
    }
    return String();
}

Dictionary NBNativeMaterialCompiler::compile(const Ref<Resource> &graph, const Dictionary &textures,
                                             const Dictionary &options, Dictionary trace) {
    nbmaterial::Context context(graph, textures, options);
    Dictionary result = context.run();
    trace["body"] = context.body;
    trace["vertex"] = context.vertex_body;
    return result;
}
Dictionary NBNativeMaterialCompiler::support_for_features(const Dictionary &features, bool batch) {
    nbmaterial::Context context;
    context.features = features.duplicate();
    context.options = nbdocument::dict({{"batch", batch}});
    Dictionary support = context.shader_support();
    support["uniforms"] = context.uniforms.duplicate();
    return support;
}
Dictionary NBNativeMaterialCompiler::support_for_features_pruned(const Dictionary &features, bool batch,
                                                                 const String &frag_refs,
                                                                 const String &vert_refs) {
    nbmaterial::Context context;
    context.features = features.duplicate();
    context.options = nbdocument::dict({{"batch", batch},
                                        {"_prune_varyings", true},
                                        {"_frag_refs", frag_refs},
                                        {"_vert_refs", vert_refs}});
    Dictionary support = context.shader_support();
    support["uniforms"] = context.uniforms.duplicate();
    return support;
}
void NBNativeMaterialCompiler::_bind_methods() {
    ClassDB::bind_static_method("NBNativeMaterialCompiler", D_METHOD("compile_fluid_surface", "material"),
                                &NBNativeMaterialCompiler::compile_fluid_surface);
    ClassDB::bind_static_method("NBNativeMaterialCompiler",
                                D_METHOD("compile", "graph", "textures", "options", "trace"),
                                &NBNativeMaterialCompiler::compile);
    ClassDB::bind_static_method("NBNativeMaterialCompiler",
                                D_METHOD("support_for_features", "features", "batch"),
                                &NBNativeMaterialCompiler::support_for_features);
    ClassDB::bind_static_method("NBNativeMaterialCompiler",
                                D_METHOD("verified_unbiased_full_chain", "descriptor", "texture"),
                                &NBNativeMaterialCompiler::verified_unbiased_full_chain);
}
} // namespace godot
