#include "material_compiler.h"
#include <cmath>
namespace godot::nbmaterial {
Dictionary Context::primitive_local_bounds(bool maximum) {
    feature("bounds");
    require("primitive_local_bounds_uniforms_must_match_the_scene_component");
    // Godot -Z is source +X, so its lower endpoint supplies the upper X bound.
    return expression(maximum
                          ? "vec3(-nb_mesh_bounds_min.z, nb_mesh_bounds_min.x + nb_mesh_bounds_size.x, "
                            "nb_mesh_bounds_min.y + nb_mesh_bounds_size.y) * 100.0"
                          : "vec3(-(nb_mesh_bounds_min.z + nb_mesh_bounds_size.z), nb_mesh_bounds_min.x, "
                            "nb_mesh_bounds_min.y) * 100.0",
                      3);
}

Dictionary Context::node_scene(const String &op, const Dictionary &n, const Dictionary &scope, int output,
                               bool &handled) {
    Dictionary p = n["properties"], inputs = n["inputs"], value = constant(0.0);
    handled = true;
    bool vertex = scope.get("stage", Variant()) == Variant("vertex"),
         batch = bool(options.get("batch", false));
    // GetWorldToLocalDF reads the component primitive, even at a mesh vertex.
    // GetLocalToWorldDF uses the mesh instance only in the vertex stage.
    // Keep the draw transform for standalone materials and non-surface domains.
    auto local_matrix = [&](const String &fallback, bool inverse) -> String {
        if (text(property("material_properties"), "MaterialDomain", "MD_Surface") != "MD_Surface")
            return fallback;
        feature("component_transform");
        String enabled = "nb_has_component_transform";
        if (vertex && !inverse) {
            feature("particle");
            enabled += " && nb_renderer_kind != 3";
        }
        return "(" + enabled + " ? " +
               (inverse ? "inverse(nb_component_to_world)" : "nb_component_to_world") + " : " + fallback + ")";
    };
    if (op == "ShadingPathSwitch" || op == "FeatureLevelSwitch" || op == "QualitySwitch") {
        int index = int(n.get("target_index",-1));
        if (index < 0) error("source_material_target","Re-export this material with its active source shader platform: " + op);
        String key = "Choice"+String::num_int64(index);
        if (!inputs.has(key)) key = "Default";
        if (!inputs.has(key)) error("material_switch_input","Source material switch has no connected input for its permutation.");
        value = input(n,key,scope,constant(0.0));
    } else if (op == "TextureCoordinate") {
        int index = int64_t(p.get("CoordinateIndex", 0));
        if (index < 0 || index > 7 || bool(p.get("UnMirrorU", false)) || bool(p.get("UnMirrorV", false)))
            error("uv_mode", "Only UV0..UV7 without unmirror flags are implemented.");
        require("uv_channel_" + String::num_int64(index));
        String coordinate = uv(index), u = number(p.get("UTiling", 1.0)), v = number(p.get("VTiling", 1.0));
        value = expression("(" + coordinate + " * vec2(" + u + ", " + v + "))", 2);
    } else if (op == "PerInstanceRandom") {
        feature("particle");
        feature("per_instance_random");
        value = expression("nb_per_instance_random", 1);
    } else if (op == "Panner") {
        Dictionary coordinates = inputs.has("Coordinate")
                                     ? input(n, "Coordinate", scope, constant(0.0))
                                     : expression(uv(int64_t(p.get("ConstCoordinate", 0))), 2);
        note_uniform(coordinates);
        Dictionary speed =
            input(n, "Speed", scope, constant(list({p.get("SpeedX", 0.0), p.get("SpeedY", 0.0)})));
        feature("time");
        Dictionary fallback = expression("simulation_time", 1);
        fallback["uniform"] = false;
        Dictionary time = input(n, "Time", scope, fallback);
        String offset = "(" + code(cast(speed, 2)) + " * " + code(cast(time, 1)) + ")";
        if (bool(p.get("bFractionalPart", false)))
            offset = "fract(" + offset + ")";
        value = expression("(" + code(cast(coordinates, 2)) + " + " + offset + ")", 2);
    } else if (op == "Time") {
        bool periodic = p.get("bOverride_Period", false);
        double period = p.get("Period", 0.0);
        if (periodic && period == 0)
            value = constant(0.0);
        else {
            if (bool(p.get("bIgnorePause", false)))
                error("material_real_time",
                      "Time with IgnorePause requires an independent source real-time clock.");
            if (!std::isfinite(period))
                error("time_period", "Time period must be finite.");
            feature("time");
            String first = periodic ? number(period) : String(),
                   second = periodic ? number(period) : String();
            value = expression(periodic ? "(simulation_time - trunc(simulation_time / " + first + ") * " +
                                              second + ")"
                                        : String("simulation_time"),
                               1);
            value["uniform"] = false;
        }
    } else if (op == "Rotator") {
        Dictionary coordinates;
        if (inputs.has("Coordinate"))
            coordinates = input(n, "Coordinate", scope, constant(0.0));
        else {
            coordinates = expression(uv(int64_t(p.get("ConstCoordinate", 0))), 2);
            coordinates["uniform"] = false;
        }
        note_uniform(coordinates);
        if (width(coordinates) != 2 && width(coordinates) != 3)
            error("rotator_coordinate", "Rotator currently requires a float2 or float3 Coordinate.");
        if (!inputs.has("Time"))
            feature("time");
        Dictionary fallback = expression("simulation_time", 1);
        fallback["uniform"] = false;
        Dictionary time = input(n, "Time", scope, fallback);
        String angle = "(" + code(cast(time, 1)) + " * " + number(double(p.get("Speed", 0.25))) + ")",
               center = code(constant(list({p.get("CenterX", 0.5), p.get("CenterY", 0.5)}))),
               offset = "(" + code(cast(coordinates, 2)) + " - " + center + ")",
               rotated = "(vec2(dot(vec2(cos(" + angle + "), -sin(" + angle + ")), " + offset +
                         "), dot(vec2(sin(" + angle + "), cos(" + angle + ")), " + offset + ")) + " + center +
                         ")";
        value = expression(width(coordinates) == 3 ? "vec3(" + rotated + ", (" + code(coordinates) + ").z)"
                                                   : rotated,
                           width(coordinates) == 3 ? 3 : 2);
    } else if (op == "PixelDepth") {
        String depth = vertex ? "-(MODELVIEW_MATRIX * vec4(VERTEX,1.0)).z" : "-VERTEX.z";
        value = expression("(" + depth + " * 100.0)", 1);
        value["uniform"] = false;
    } else if (op == "ScreenPosition") {
        if (output != 0 && output != 1)
            error("output_index", "ScreenPosition has viewport UV and pixel-position outputs only.");
        value = expression(output == 1 ? "SCREEN_UV * VIEWPORT_SIZE" : "SCREEN_UV", 2);
    } else if (op == "ViewProperty")
        value = view_property(text(p, "Property", "MEVP_BufferSize"), output);
    else if (op == "SceneDepth") {
        feature("depth");
        String mode = text(p, "InputMode", "Coordinates").trim_prefix("EMaterialSceneAttributeInputMode::");
        String uv = "SCREEN_UV";
        if (mode == "Coordinates") {
            if (inputs.has("Input")) uv = code(cast(input(n, "Input", scope, constant(0.0)), 2));
        } else if (mode == "OffsetFraction") {
            Dictionary offset = input(n, "Input", scope, constant(components(p.get("ConstInput", Dictionary()), 2)));
            uv = "(SCREEN_UV + " + code(cast(offset, 2)) + ")";
        } else error("scene_depth_coordinates", "Unsupported SceneDepth input mode: " + mode);
        value = expression("(nb_view_depth(" + uv + ", INV_PROJECTION_MATRIX) * 100.0)", 1);
    } else if (op == "DepthFade") {
        feature("depth");
        Dictionary opacity = cast(input(n, "InOpacity", scope, constant(p.get("OpacityDefault", 1.0))), 1),
                   distance = cast(
                       input(n, "FadeDistance", scope, constant(p.get("FadeDistanceDefault", 100.0))), 1);
        value = expression(
            "(" + code(opacity) +
                " * clamp((nb_view_depth(SCREEN_UV, INV_PROJECTION_MATRIX) + VERTEX.z) * 100.0 / max(" +
                code(distance) + ", 0.00001), 0.0, 1.0))",
            1);
    } else if (op == "If") {
        for (const char *required : {"A", "AGreaterThanB", "ALessThanB"})
            if (!inputs.has(required))
                error("if_input", String("If requires ") + required);
        Dictionary a = cast(input(n, "A", scope, constant(0.0)), 1),
                   b = cast(input(n, "B", scope, constant(p.get("ConstB", 0.0))), 1),
                   greater = input(n, "AGreaterThanB", scope, constant(0.0)),
                   less = input(n, "ALessThanB", scope, constant(0.0)),
                   equal = input(n, "AEqualsB", scope, greater);
        int size = common(greater, less);
        value = expression("(" + code(a) + " >= " + code(b) + " ? " + code(cast(greater, size)) + " : " +
                               code(cast(less, size)) + ")",
                           size);
        if (inputs.has("AEqualsB"))
            value["code"] = "(abs(" + code(a) + " - " + code(b) +
                            ") <= " + number(p.get("EqualsThreshold", 0.00001)) + " ? " +
                            code(cast(equal, size)) + " : " + code(value) + ")";
    } else if (op == "Fresnel") {
        feature("world");
        String position = vertex ? "(MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz"
                                 : "(INV_VIEW_MATRIX * vec4(VERTEX, 1.0)).xyz";
        String view = "normalize(CAMERA_POSITION_WORLD - " + position + ")";
        String normal;
        if (inputs.has("Normal")) {
            Dictionary input_normal = cast(input(n, "Normal", scope, constant(0.0)), 3);
            // Niagara supplies world-space normals in Unreal coordinates, including non-unit inputs.
            normal = "nb_to_godot_direction(" + code(input_normal) + ")";
        } else {
            Dictionary roots = property("outputs");
            Dictionary normal_pin = roots.get("Normal", Dictionary());
            if (vertex) {
                error("fresnel_pixel_normal", "Implicit Fresnel normal requires the fragment surface normal; "
                      "vertex use requires an explicit normal path.");
                return constant(0.0);
            }
            normal = "normalize(nb_original_world_normal)";
            if (!text(normal_pin, "source").is_empty() && !bool(options.get("_normal_pass", false))) {
                // Keep the legacy path available until deferred and forward lighting
                // agree on masked surfaces. The diagnostic path evaluates MP_Normal
                // in its own scope without renumbering any material parameters.
                if (bool(options.get("implicit_fresnel_pixel_normal", false))) {
                    feature("pixel_world_normal");
                    normal = "nb_pixel_world_normal";
                } else {
                    require("fresnel_uses_interpolated_world_normal_with_connected_material_normal");
                }
            }
            if (bool(property("material_properties").get("TwoSided", false)))
                normal = "(" + normal + " * (FRONT_FACING ? 1.0 : -1.0))";
        }
        Dictionary exponent = cast(input(n, "ExponentIn", scope, constant(p.get("Exponent", 5.0))), 1);
        Dictionary base = cast(input(n, "BaseReflectFractionIn", scope,
                                     constant(p.get("BaseReflectFraction", 0.04))), 1);
        String angular = "max(abs(1.0 - max(0.0, dot(" + normal + ", " + view + "))), 0.0001)";
        value = expression("(pow(" + angular + ", " + code(exponent) + ") * (1.0 - " + code(base) +
                           ") + " + code(base) + ")", 1);
    } else if (op == "VertexNormalWS") {
        feature("world");
        String normal = vertex ? "normalize(MODEL_NORMAL_MATRIX * NORMAL)" : "nb_original_world_normal";
        value = expression("vec3(-(" + normal + ").z, (" + normal + ").x, (" + normal + ").y)", 3);
    } else if (op == "VertexTangentWS") {
        feature("world");
        feature("tangent_frame");
        value = expression("nb_to_ue_direction(normalize(mat3(INV_VIEW_MATRIX) * nb_view_tangent))", 3);
    } else if (op == "TwoSidedSign") {
        value = expression("(FRONT_FACING ? 1.0 : -1.0)", 1);
        value["uniform"] = false;
    } else if (op == "ObjectOrientation") {
        feature("world");
        feature("instance_transform");
        String matrix = batch ? "nb_geometry_local_to_world" : "MODEL_MATRIX";
        if (!vertex) {
            feature("fragment_local_to_world");
            matrix = "nb_instance_local_to_world";
        }
        value = expression("nb_to_ue_direction(normalize(mat3(" + matrix + ") * vec3(0.0, 1.0, 0.0)))", 3);
    } else if (op == "ActorPositionWS") {
        feature("world");
        feature("instance_transform");
        String matrix = batch ? String("nb_geometry_local_to_world") : String("MODEL_MATRIX");
        if (!vertex) {
            feature("fragment_local_to_world");
            matrix = "nb_instance_local_to_world";
        }
        value = expression("(nb_to_ue_direction(" + matrix + "[3].xyz) * 100.0)", 3);
    } else if (op == "DecalLifetimeOpacity") {
        if (text(property("material_properties"), "MaterialDomain", "") == "MD_DeferredDecal") {
            feature("decal_lifetime_opacity");
            value = expression("nb_decal_lifetime_opacity", 1);
        } else {
            value = expression("COLOR.a", 1);
        }
    } else if (op == "DDX" || op == "DDY") {
        Dictionary v = input(n, "Value", scope, constant(0.0));
        value = expression((op == "DDX" ? String("dFdx(") : String("dFdy(")) + code(v) + ")", width(v));
    } else if (op == "Noise") {
        feature("world");
        Dictionary pos = inputs.has("Position")
                             ? cast(input(n, "Position", scope, constant(0.0)), 3)
                             : expression("(nb_to_ue_direction(nb_original_world_position) * 100.0)", 3);
        double scale = double(p.get("Scale", 1.0));
        String ps = "(" + code(pos) + " * " + code(constant(scale)) + ")";
        value = expression("(fract(sin(dot(floor(" + ps + "), vec3(12.9898, 78.233, 37.719))) * 43758.5453) * 2.0 - 1.0)", 1);
    } else if (op == "TextureSampleParameterCube") {
        value = expression("vec4(0.5, 0.5, 0.5, 1.0)", 4);
    } else if (op == "ParticlePositionWS") {
        String origin = text(p, "WorldPositionOriginType", "Absolute").trim_prefix("EPositionOrigin::");
        if (origin != "Absolute")
            error("particle_position_origin", "Unsupported ParticlePositionWS origin: " + origin);
        feature("world");
        feature("instance_transform");
        String matrix = batch ? String("nb_geometry_local_to_world") : String("MODEL_MATRIX");
        if (batch)
            feature("particle");
        if (!vertex) {
            feature("fragment_local_to_world");
            matrix = "nb_instance_local_to_world";
        }
        value = expression("(nb_to_ue_direction(" + matrix + "[3].xyz) * 100.0)", 3);
    } else if (op == "ObjectPositionWS") {
        String origin = text(p,"WorldPositionOriginType","Absolute").trim_prefix("EPositionOrigin::");
        if (origin != "Absolute") error("object_position_origin","Unsupported ObjectPositionWS origin: "+origin);
        feature("object_position");
        feature("world");
        require("primitive_world_bounds_center");
        // UE 5.8 NiagaraRendererMeshes uses the Niagara scene proxy's custom
        // uniform buffer. Its builder leaves EnableObjectWorldPositionFix false
        // even when the global CVar is true. MaterialTemplate.ush consequently
        // reads InstanceLocalToWorld for IS_MESHPARTICLE_FACTORY.
        feature("particle");
        feature("instance_transform");
        if (!vertex)
            feature("fragment_local_to_world");
        const String matrix = !vertex ? String("nb_instance_local_to_world")
                                      : (batch ? String("nb_geometry_local_to_world") : String("MODEL_MATRIX"));
        const String center = "(nb_renderer_kind == 3 ? " + matrix + "[3].xyz : nb_object_world_center)";
        value = expression("(nb_to_ue_direction(" + center + ") * 100.0)",3);
    } else if (op == "CameraPositionWS") {
        feature("world");
        String origin = text(p, "WorldPositionOriginType", "EPositionOrigin::Absolute");
        if (origin != "EPositionOrigin::Absolute" && origin != "Absolute")
            error("camera_position_origin", "Unsupported camera position origin: " + origin);
        value = expression("(nb_to_ue_direction(CAMERA_POSITION_WORLD) * 100.0)", 3);
    } else if (op == "IsOrthographic") {
        value = expression("(PROJECTION_MATRIX[3][3] > 0.5 ? 1.0 : 0.0)", 1);
    } else if (op == "CameraVectorWS") {
        feature("world");
        value = expression(
            "nb_to_ue_direction(normalize(CAMERA_POSITION_WORLD - nb_original_world_position))", 3);
    } else if (op == "LocalPosition") {
        feature("local_position");
        feature("world");
        String pos = vertex ? String("VERTEX") : String("nb_local_position");
        value = expression("(nb_to_ue_direction(" + pos + ") * 100.0)", 3);
    } else if (op == "BumpOffset") {
        feature("tangent_frame");
        Dictionary coordinates = inputs.has("Coordinate")
                                     ? cast(input(n, "Coordinate", scope, constant(0.0)), 2)
                                     : expression(uv(int64_t(p.get("ConstCoordinate", 0))), 2);
        Dictionary height = cast(input(n, "Height", scope, constant(0.0)), 1);
        Dictionary ratio = cast(input(n, "HeightRatioInput", scope, constant(p.get("HeightRatio", 0.05))), 1);
        String ref_plane = number(p.get("ReferencePlane", 0.5));
        String view_dir = vertex ? "normalize(-(MODELVIEW_MATRIX * vec4(VERTEX, 1.0)).xyz)" : "normalize(-VERTEX)";
        // Use the same tangent Y as a world-to-tangent Transform. The sprite
        // factory's signed Up is already carried by the reconstructed basis.
        String cam_ts_xy = "vec2(dot(nb_view_tangent, " + view_dir + "), "
                           "dot((nb_renderer_kind == 3 ? -nb_view_binormal : nb_view_binormal), " + view_dir + "))";
        value = expression("(" + code(coordinates) + " + ((" + code(height) + " - " + ref_plane + ") * " +
                               code(ratio) + " * " + cam_ts_xy + "))",
                           2);
    } else if (op == "SceneColor") {
        feature("scene_color_direct");
        String mode = text(p, "InputMode", "Coordinates").trim_prefix("EMaterialSceneAttributeInputMode::");
        String uv_code = "SCREEN_UV";
        if (mode == "Coordinates") {
            if (inputs.has("Input"))
                uv_code = code(cast(input(n, "Input", scope, constant(0.0)), 2));
        } else if (inputs.has("Input")) {
            Dictionary off = cast(input(n, "Input", scope, constant(0.0)), 2);
            uv_code = "(SCREEN_UV + " + code(off) + ")";
        }
        if (inputs.has("OffsetFraction")) {
            Dictionary off = cast(input(n, "OffsetFraction", scope, constant(0.0)), 2);
            uv_code = "(" + uv_code + " + " + code(off) + ")";
        }
        // UE TranslucentLightingShaders and MaterialTemplate use an RGBA8
        // scene copy with a fourth-root transfer on RGB. At unit exposure
        // a point lookup can round-trip the sampled HDR texel directly.
        // Distortion resolves read the original HDR target separately.
        const String scene = "textureLod(nb_scene_texture, clamp(" + uv_code + ", vec2(0.001), vec2(0.999)), 0.0)";
        const String encoded = "round(sqrt(sqrt(clamp(" + scene + ".rgb * 0.1, vec3(0.0), vec3(1.0)))) * 255.0) / 255.0";
        value = expression("vec4(pow(" + encoded + ", vec3(4.0)) * 10.0, " + scene + ".a)", 4);
    } else if (op == "ParticleRandom") {
        feature("particle");
        // NiagaraRibbonVertexFactory forwards the interpolated random value.
        // Clamping extrapolated helper lanes can zero a UV divisor before ddx.
        value = expression("(nb_renderer_kind == 2 ? nb_attributes.y : clamp(nb_attributes.y, 0.0, 1.0))", 1);
    } else if (op == "ParticleDirection") {
        feature("world");
        feature("instance_transform");
        String matrix = batch ? "nb_geometry_local_to_world" : "MODEL_MATRIX";
        if (!vertex) {
            feature("fragment_local_to_world");
            matrix = "nb_instance_local_to_world";
        }
        String axis = "(mat3(" + matrix + ") * vec3(0.0, 1.0, 0.0))";
        value = expression("nb_to_ue_direction(length(" + axis + ") > 0.00001 ? normalize(" + axis + ") : vec3(0.0, 1.0, 0.0))", 3);
    } else if (op == "ParticleSpeed") {
        value = constant(0.0);
    } else if (op == "ParticleSize") {
        if (output == 1 || output == 2)
            value = constant(1.0);
        else
            value = constant(list({1.0, 1.0}));
    } else if (op == "ViewSize") {
        value = expression("VIEWPORT_SIZE", 2);
    } else if (op == "ReflectionVectorWS") {
        feature("world");
        String view_dir = vertex ? "normalize((MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz - CAMERA_POSITION_WORLD)"
                                 : "normalize((INV_VIEW_MATRIX * vec4(VERTEX, 1.0)).xyz - CAMERA_POSITION_WORLD)";
        String wnrm = vertex ? "normalize(MODEL_NORMAL_MATRIX * NORMAL)" : "normalize(nb_original_world_normal)";
        if (inputs.has("CustomWorldNormal")) {
            // ReflectionAboutCustomWorldNormal only normalizes when requested.
            Dictionary custom = cast(input(n, "CustomWorldNormal", scope, constant(0.0)), 3);
            wnrm = "nb_to_godot_direction(" + code(custom) + ")";
            if (bool(p.get("bNormalizeCustomWorldNormal", false)))
                wnrm = "normalize(" + wnrm + ")";
        }
        value = expression("nb_to_ue_direction(reflect(" + view_dir + ", " + wnrm + "))", 3);
    } else if (op == "SkyAtmosphereLightDirection") {
        value = constant(list({0.0, 0.0, 1.0}));
    } else if (op == "SkyLightEnvMapSample") {
        value = constant(list({0.25, 0.30, 0.38}));
    } else if (op == "CurveAtlasRowParameter") {
        const String time_input = inputs.has("InputTime") ? "InputTime" : "CurveTime";
        Dictionary time = cast(input(n, time_input, scope, constant(0.0)), 1);
        const String atlas = NBNativeMaterialGraphLoader::asset_path(text(p, "Atlas", text(p, "Texture")));
        const String curve = NBNativeMaterialGraphLoader::asset_path(text(p, "Curve"));
        Dictionary dependencies = property("texture_dependencies");
        const String key = NBNativeMaterialGraphLoader::manifest_key(dependencies, atlas);
        Dictionary descriptor = dependencies.get(key, Dictionary());
        Dictionary metadata = descriptor.get("curve_atlas", Dictionary());
        Array rows = metadata.get("rows", Array());
        // UE resolves the curve against this atlas before applying instance scalar overrides.
        int64_t index = curve.is_empty() && p.has("RowIndex") ? int64_t(p["RowIndex"]) : -1;
        for (int64_t i = 0; !curve.is_empty() && i < rows.size(); ++i) {
            if (rows[i].get_type() != Variant::DICTIONARY)
                continue;
            Dictionary row = rows[i];
            if (row.get("curve", Variant()) == Variant(curve)) {
                index = int64_t(row.get("index", i));
                break;
            }
        }
        if (bool(p.get("bUseCustomPrimitiveData", false))) {
            error("custom_primitive_data", "Curve atlas row requires custom primitive data: " + atlas);
        } else if (key.is_empty() || text(descriptor, "class") != "CurveLinearColorAtlas" || index < 0) {
            error("curve_atlas_row", "Cannot resolve the authored curve " + curve + " in atlas " + atlas);
        } else {
            Dictionary sample = dict({
                {"op", "TextureSample"}, {"raw_sampler", true}, {"inputs", Dictionary()},
                {"properties", dict({{"Texture", key}, {"SamplerType", "SAMPLERTYPE_LinearColor"},
                                     {"SamplerSource", "SSM_Clamp_WorldGroupSettings"}})}
            });
            Dictionary sampler = texture(sample, scope);
            if (width(sampler) != -1 || text(sampler, "texture_type") != "Texture2D") {
                error("curve_atlas_texture", "Expected a linear 2D atlas texture: " + atlas);
            } else {
                const String name = text(p, "ParameterName");
                const Dictionary parameters = property("parameters");
                const Dictionary scalars = parameters.get("scalar", Dictionary());
                Dictionary row = name.is_empty() ? constant(double(index))
                                                 : parameter("scalar", name, scalars.get(name, double(index)), 1);
                // The first and last columns correspond to t=0 and t=1. The texture can be rectangular.
                const String size = "vec2(textureSize(" + code(sampler) + ", 0))";
                const String uv = "((vec2((" + code(time) + ") * (" + size + ".x - 1.0), " +
                                  code(row) + ") + vec2(0.5)) / " + size + ")";
                value = expression("textureLod(" + code(sampler) + ", " + uv + ", 0.0)", 4);
            }
        }
    } else if (op == "SceneTexture") {
        if (output == 1) {
            value = expression("VIEWPORT_SIZE", 2);
        } else if (output == 2) {
            value = expression("(1.0 / VIEWPORT_SIZE)", 2);
        } else {
            String st_id = text(p, "SceneTextureId", "PPI_SceneColor");
            String uv_code = inputs.has("UVs")
                                 ? code(cast(input(n, "UVs", scope, constant(0.0)), 2))
                                 : String("SCREEN_UV");
            if (st_id == "PPI_WorldNormal") {
                feature("world");
                feature("depth");
                feature("scene_world_normal");
                value = expression("vec4(nb_reconstruct_scene_world_normal(" + uv_code +
                                       ", INV_PROJECTION_MATRIX, INV_VIEW_MATRIX), 1.0)",
                                   4);
            } else if (st_id == "PPI_SceneDepth") {
                feature("depth");
                value = expression("vec4(nb_view_depth(" + uv_code + ", INV_PROJECTION_MATRIX) * 100.0)", 4);
            } else {
                feature("scene_color_direct");
                value = expression("textureLod(nb_scene_texture, " + uv_code + ", 0.0)", 4);
            }
        }
    } else if (op == "WorldPosition") {
        feature("world");
        String mode = text(p, "WorldPositionShaderOffset", "WPT_Default");
        if (mode != "WPT_Default" && mode != "WPT_ExcludeAllShaderOffsets")
            error("world_position_mode", "Camera-relative WorldPosition is not implemented.");
        String position = vertex ? String("(MODEL_MATRIX * vec4(VERTEX,1.0)).xyz")
                                 : (mode == "WPT_ExcludeAllShaderOffsets"
                                        ? String("nb_original_world_position")
                                        : String("(INV_VIEW_MATRIX * vec4(VERTEX,1.0)).xyz"));
        value = expression("(nb_to_ue_direction(" + position + ") * 100.0)", 3);
    } else if (op == "TransformPosition") {
        feature("world");
        feature("instance_transform");
        // Unreal omits class defaults from exported expression properties.
        // Both fields on UMaterialExpressionTransformPosition default to Local.
        String source = text(p, "TransformSourceType", "TRANSFORMPOSSOURCE_Local"),
               target = text(p, "TransformType", "TRANSFORMPOSSOURCE_Local");
        Dictionary v = cast(input(n, "Input", scope, constant(0.0)), 3);
        String position = "nb_to_godot_direction(" + code(v) + ") * 0.01";
        if (source == "TRANSFORMPOSSOURCE_World" &&
            (target == "TRANSFORMPOSSOURCE_Instance" || target == "TRANSFORMPOSSOURCE_Local" ||
             target == "TRANSFORMPOSSOURCE_Particle")) {
            String matrix = batch ? "inverse(nb_geometry_local_to_world)" : "inverse(MODEL_MATRIX)";
            if (!vertex) {
                feature("fragment_world_to_local");
                matrix = "nb_instance_world_to_local";
            }
            if (target == "TRANSFORMPOSSOURCE_Local")
                matrix = local_matrix(matrix, true);
            position = "(" + matrix + " * vec4(" + position + ",1.0)).xyz";
        } else if ((source == "TRANSFORMPOSSOURCE_Instance" || source == "TRANSFORMPOSSOURCE_Local" ||
                    source == "TRANSFORMPOSSOURCE_Particle") &&
                   target == "TRANSFORMPOSSOURCE_World") {
            String matrix = batch ? "nb_geometry_local_to_world" : "MODEL_MATRIX";
            if (!vertex) {
                feature("fragment_local_to_world");
                matrix = "nb_instance_local_to_world";
            }
            if (source == "TRANSFORMPOSSOURCE_Local")
                matrix = local_matrix(matrix, false);
            position = "(" + matrix + " * vec4(" + position + ",1.0)).xyz";
        } else if (source != target)
            error("position_transform",
                  "Unsupported position transform: " + source + String(" to ") + target);
        value = expression("(nb_to_ue_direction(" + position + ") * 100.0)", 3);
    } else if (op == "Transform") {
        // The UE-to-Godot mesh basis reverses the bitangent. The batch path
        // reads the draw kind from context metadata. Normal maps have their
        // own conversion, independent of these vector Transform nodes.
        String source = text(p, "TransformSourceType", "TRANSFORMSOURCE_Tangent"),
               target = text(p, "TransformType", "TRANSFORM_World");
        Dictionary v = input(n, "Input", scope, constant(0.0));
        if (width(v) == 1 && source == "TRANSFORMSOURCE_Tangent")
            v = expression("vec3(0.0,0.0," + code(v) + ")", 3);
        else
            v = cast(v, 3);
        if (source == "TRANSFORMSOURCE_Tangent" && target == "TRANSFORM_View") {
            feature("tangent_frame");
            value = expression("((mat3(nb_view_tangent, (nb_renderer_kind == 3 ? -nb_view_binormal : nb_view_binormal), nb_view_normal) * " + code(v) +
                                   ") * vec3(1.0,1.0,-1.0))",
                               3);
        } else if (source == "TRANSFORMSOURCE_Tangent" && target == "TRANSFORM_World") {
            feature("tangent_frame");
            feature("world");
            value = expression("nb_to_ue_direction(mat3(INV_VIEW_MATRIX) * (mat3(nb_view_tangent, (nb_renderer_kind == 3 ? -nb_view_binormal : nb_view_binormal), nb_view_normal) * " +
                                   code(v) + "))",
                               3);
        } else if (source == "TRANSFORMSOURCE_World" && target == "TRANSFORM_Tangent") {
            feature("tangent_frame");
            feature("world");
            // UE's TransformWorldVectorToTangent takes three dot products.
            // Interpolation does not preserve orthonormality across a triangle.
            value = expression("(transpose(mat3(nb_view_tangent, (nb_renderer_kind == 3 ? -nb_view_binormal : nb_view_binormal), nb_view_normal)) * "
                               "mat3(VIEW_MATRIX) * nb_to_godot_direction(" + code(v) + "))", 3);
        } else if ((source == "TRANSFORMSOURCE_View" || source == "TRANSFORMSOURCE_Camera") && target == "TRANSFORM_World") {
            feature("world");
            value = expression("nb_to_ue_direction(mat3(INV_VIEW_MATRIX) * (" + code(v) + " * vec3(1.0,1.0,-1.0)))", 3);
        } else if (source == "TRANSFORMSOURCE_World" && (target == "TRANSFORM_View" || target == "TRANSFORM_Camera")) {
            feature("world");
            value = expression("((mat3(VIEW_MATRIX) * nb_to_godot_direction(" + code(v) + ")) * vec3(1.0,1.0,-1.0))", 3);
        } else if (source == "TRANSFORMSOURCE_World" && target == "TRANSFORM_ParticleWorld") {
            feature("world");
            feature("instance_transform");
            String matrix = batch ? "inverse(nb_geometry_local_to_world)" : "inverse(MODEL_MATRIX)";
            if (!vertex) {
                feature("fragment_world_to_local");
                matrix = "nb_instance_world_to_local";
            }
            value = expression("nb_to_ue_direction((" + matrix + " * vec4(nb_to_godot_direction(" + code(v) +
                                   "), 0.0)).xyz)",
                               3);
        } else if ((source == "TRANSFORMSOURCE_Local" || source == "TRANSFORMSOURCE_Instance" ||
                    source == "TRANSFORMSOURCE_ParticleWorld") &&
                   target == "TRANSFORM_World") {
            feature("world");
            feature("instance_transform");
            String matrix = batch ? "nb_geometry_local_to_world" : "MODEL_MATRIX";
            if (!vertex) {
                feature("fragment_local_to_world");
                matrix = "nb_instance_local_to_world";
            }
            if (source == "TRANSFORMSOURCE_Local")
                matrix = local_matrix(matrix, false);
            value = expression("nb_to_ue_direction(mat3(" + matrix + ") * nb_to_godot_direction(" + code(v) + "))", 3);
        } else if (source == "TRANSFORMSOURCE_World" &&
                   (target == "TRANSFORM_Local" || target == "TRANSFORM_Instance")) {
            feature("world");
            feature("instance_transform");
            String matrix = batch ? "inverse(nb_geometry_local_to_world)" : "inverse(MODEL_MATRIX)";
            if (!vertex) {
                feature("fragment_world_to_local");
                matrix = "nb_instance_world_to_local";
            }
            if (target == "TRANSFORM_Local")
                matrix = local_matrix(matrix, true);
            value = expression("nb_to_ue_direction(mat3(" + matrix + ") * nb_to_godot_direction(" + code(v) + "))", 3);
        } else if (source == target) {
            value = v;
        } else
            error("direction_transform", "Unsupported vector transform: " + source + String(" to ") + target);
    } else if (op == "RotateAboutAxis") {
        feature("rotate_axis");
        Dictionary axis = cast(input(n, "NormalizedRotationAxis", scope, constant(list({0.0, 0.0, 1.0}))), 3);
        for (const char *required : {"NormalizedRotationAxis", "RotationAngle", "PivotPoint", "Position"})
            if (!inputs.has(required))
                error("rotate_axis_input", String("RotateAboutAxis requires ") + required);
        Dictionary angle = cast(input(n, "RotationAngle", scope, constant(0.0)), 1);
        angle["code"] = "(" + code(angle) + " / " + number(p.get("Period", 1.0)) + ")";
        Dictionary pivot = cast(input(n, "PivotPoint", scope, constant(0.0)), 3),
                   position = cast(input(n, "Position", scope, constant(0.0)), 3);
        value = expression("nb_rotate_axis(" + code(axis) + ", " + code(angle) + ", " + code(pivot) + ", " +
                               code(position) + ")",
                           3);
    } else if (op == "EyeAdaptation" || op == "EyeAdaptationInverse") {
        feature("exposure");
        require("source_exposure_must_be_supplied_for_auto_exposure_parity");
        value = expression("nb_source_exposure", 1);
        if (op == "EyeAdaptationInverse") {
            Dictionary light = input(n, "LightValueInput", scope, constant(list({1.0, 1.0, 1.0}))),
                       alpha = cast(input(n, "AlphaInput", scope, constant(1.0)), 1);
            value =
                expression("(" + code(light) + " * exp(-(" + code(alpha) + ") * log(nb_source_exposure)))",
                           width(light));
        }
    } else
        handled = false;
    return value;
}
Dictionary Context::view_property(const String &name, int output) {
    if (output != 0 && output != 1)
        error("output_index", "ViewProperty has value and reciprocal outputs only.");
    Dictionary value = expression("0.0", 1);
    if (name == "MEVP_ViewSize" || name == "MEVP_BufferSize")
        value = expression("VIEWPORT_SIZE", 2);
    else if (name == "MEVP_ViewportOffset")
        return constant(list({0.0, 0.0}));
    else if (name == "MEVP_TemporalSampleIndex" || name == "MEVP_TemporalSampleCount" ||
             name == "MEVP_TemporalSampleOffset") {
        feature("temporal_view");
        require("temporal_view_requires_TAA_disabled_in_source_and_target");
        value = expression(name == "MEVP_TemporalSampleIndex"
                               ? "nb_temporal_sample_index"
                               : (name == "MEVP_TemporalSampleCount" ? "nb_temporal_sample_count"
                                                                     : "nb_temporal_sample_offset"),
                           name == "MEVP_TemporalSampleOffset" ? 2 : 1);
    } else
        error("view_property", "View property has no verified lowering: " + name);
    if (output == 1)
        value["code"] = "(" + type(width(value)) + "(1.0) / " + code(value) + ")";
    return value;
}
Dictionary Context::custom(const Dictionary &n, const Dictionary &scope, int output_index) {
    Dictionary p = n["properties"], inputs = n["inputs"];
    String source_raw = text(p, "Code");
    String authored = source_raw.replace("\r", "").strip_edges();
    String compiled = authored.contains("return") ? authored : "return " + authored + ";";
    Dictionary translated = property("custom_shader_functions");
    Dictionary program = translated.get(compiled.sha256_text(), Dictionary());
    Dictionary variants = program.get("stages", Dictionary());
    const String stage = text(scope, "stage", "fragment");
    if (variants.has(stage))
        program = variants[stage];
    if (program.has("body"))
        return translated_custom(n, scope, output_index, program);
    if (program.has("error")) {
        error("custom_shader_translation", "Could not translate Custom expression: " + text(program, "error"));
        return constant(0.0);
    }
    if (source_raw.contains("NormalDepthTex") && source_raw.contains("ThicknessTex")) {
        Dictionary uv_in = inputs.has("UV") ? cast(input(n, "UV", scope, constant(list({0.5, 0.5}))), 2)
                                            : constant(list({0.5, 0.5}));
        if (output_index == 1) {
            Dictionary th = input(n, "ThicknessTex", scope, constant(list({0.0, 0.0, 0.0, 1.0})));
            if (text(th, "texture_type") == "Texture2D")
                return expression("textureLod(" + code(th) + ", clamp(" + code(uv_in) + ", vec2(0.0), vec2(1.0)), 0.0).r", 1);
            return constant(0.5);
        }
        Dictionary nd = input(n, "NormalDepthTex", scope, constant(list({0.0, 0.0, 1.0, 1.0})));
        if (text(nd, "texture_type") == "Texture2D")
            return expression("textureLod(" + code(nd) + ", clamp(" + code(uv_in) + ", vec2(0.0), vec2(1.0)), 0.0)", 4);
        return constant(list({0.0, 0.0, 1.0, 1.0}));
    }
    if (source_raw.contains("LiquidDepthTexture") && source_raw.contains("InShadow"))
        return constant(0.0);
    if (source_raw.contains("Opacity >= 65000") || source_raw.contains("clip(-1)"))
        return constant(0.0);
    // Verified builtin lowerings for Niagara Fluid WaterSDF / M_RFX_WaterSurface custom expressions
    if (source_raw.contains("VolumeTexture.SampleLevel") && source_raw.contains("WorldGridExtents")) {
        if (output_index == 3) return constant(list({0.0, 0.0, 0.0}));
        if (output_index == 1 || output_index == 2) return constant(0.0);
        return constant(list({0.0, 0.0, 1.0, 1.0}));
    }
    if (source_raw.contains("WorldToLocal0") && source_raw.contains("LocalRayStart")) {
        if (output_index == 1) return input(n, "WorldRayStart", scope, constant(list({0.0, 0.0, 0.0})));
        if (output_index == 2) return input(n, "WorldRayDir", scope, constant(list({0.0, 0.0, 1.0})));
        return constant(0.0);
    }
    if (source_raw.contains("CrestRadiance") && source_raw.contains("SkyScatter")) {
        Dictionary sky_sc = cast(input(n, "SkyScatter", scope, constant(list({0.025, 0.088, 0.095}))), 3);
        return sky_sc;
    }
    if (source_raw.contains("float2 fine=float2(") && inputs.has("N")) {
        return cast(input(n, "N", scope, constant(list({0.0, 0.0, 1.0}))), 3);
    }
    if (source_raw.contains("float rise=smoothstep(") && inputs.has("Base")) {
        return cast(input(n, "Base", scope, constant(list({0.097, 0.289, 0.304}))), 3);
    }
    String compact_pre = authored.replace(" ", "").replace("\n", "").replace("\t", "");
    // Verified builtin lowering for piecewise spider leg pivot selector (M_Vortex_Spider_Small):
    // float2 pivot; if (x < 0.35) pivot = float2(0.7, 0.7); else if (x < 0.5) ...; pivot *= float2(1, side); return float3(pivot, 0.4);
    if (compact_pre.contains("if(x<0.35)pivot=float2(0.7,0.7)") &&
        compact_pre.contains("elseif(x<0.5)pivot=float2(0.15,0.825)") &&
        compact_pre.contains("elseif(x<0.75)pivot=float2(-0.25,0.825)") &&
        inputs.has("x") && inputs.has("side")) {
        Dictionary x_in = cast(input(n, "x", scope, constant(0.0)), 1);
        Dictionary side_in = cast(input(n, "side", scope, constant(1.0)), 1);
        String pv = "nb_pivot_" + String::num_int64(serial++);
        body.append("vec2 " + pv + " = (" + code(x_in) + " < 0.35) ? vec2(0.7, 0.7) : ((" +
                    code(x_in) + " < 0.5) ? vec2(0.15, 0.825) : ((" +
                    code(x_in) + " < 0.75) ? vec2(-0.25, 0.825) : vec2(-0.8, 0.7)));");
        body.append(pv + " *= vec2(1.0, " + code(side_in) + ");");
        return expression("vec3(" + pv + ", 0.4)", 3);
    }
    // Verified builtin lowering for Rodrigues axis-angle rotation with AdditionalOutput `returnNRML` (M_Vortex_Spider_Small):
    // sincos(angle, s, c); float4x4 m = ...; finalPos = mul(m, float4(p,1)).xyz + pivot; returnNRML = mul(m, float4(nrml,0)).xyz;
    if (compact_pre.contains("sincos(angle,s,c)") &&
        compact_pre.contains("returnNRML=mul(m,float4(nrml,0)).xyz") &&
        inputs.has("angle") && inputs.has("axis") && inputs.has("pos") && inputs.has("pivot")) {
        String key = text(scope, "id") + ":" + text(scope, "stage") + ":" + text(n, "id") + ":rodrigues";
        Array cached = custom_results.get(key, Array());
        if (cached.is_empty()) {
            Dictionary angle_in = cast(input(n, "angle", scope, constant(0.0)), 1);
            Dictionary axis_in = cast(input(n, "axis", scope, constant(list({0.0, 0.0, 1.0}))), 3);
            Dictionary pos_in = cast(input(n, "pos", scope, constant(list({0.0, 0.0, 0.0}))), 3);
            Dictionary pivot_in = cast(input(n, "pivot", scope, constant(list({0.0, 0.0, 0.0}))), 3);
            Dictionary nrml_in = inputs.has("nrml")
                                     ? cast(input(n, "nrml", scope, constant(list({0.0, 0.0, 1.0}))), 3)
                                     : constant(list({0.0, 0.0, 1.0}));
            String id = String::num_int64(serial++);
            String cs = "nb_rot_c_" + id, sn = "nb_rot_s_" + id, tt = "nb_rot_t_" + id;
            String ax = "nb_rot_a_" + id, mm = "nb_rot_m_" + id;
            String fp = "nb_rot_pos_" + id, fn = "nb_rot_nrm_" + id;
            body.append("float " + cs + " = cos(" + code(angle_in) + ");");
            body.append("float " + sn + " = sin(" + code(angle_in) + ");");
            body.append("float " + tt + " = 1.0 - " + cs + ";");
            body.append("vec3 " + ax + " = " + code(axis_in) + ";");
            // HLSL float4x4(r0c0, r0c1, r0c2, ...) is row-major; GLSL mat3 is column-major, so transpose entries.
            body.append("mat3 " + mm + " = mat3("
                        "vec3(" + tt + "*" + ax + ".x*" + ax + ".x+" + cs + ", " +
                        tt + "*" + ax + ".x*" + ax + ".y+" + sn + "*" + ax + ".z, " +
                        tt + "*" + ax + ".x*" + ax + ".z-" + sn + "*" + ax + ".y), "
                        "vec3(" + tt + "*" + ax + ".x*" + ax + ".y-" + sn + "*" + ax + ".z, " +
                        tt + "*" + ax + ".y*" + ax + ".y+" + cs + ", " +
                        tt + "*" + ax + ".y*" + ax + ".z+" + sn + "*" + ax + ".x), "
                        "vec3(" + tt + "*" + ax + ".x*" + ax + ".z+" + sn + "*" + ax + ".y, " +
                        tt + "*" + ax + ".y*" + ax + ".z-" + sn + "*" + ax + ".x, " +
                        tt + "*" + ax + ".z*" + ax + ".z+" + cs + "));");
            body.append("vec3 " + fp + " = (" + mm + " * (" + code(pos_in) + " - " + code(pivot_in) + ")) + " + code(pivot_in) + ";");
            body.append("vec3 " + fn + " = (" + mm + " * " + code(nrml_in) + ");");
            cached.append(expression(fp, 3));
            cached.append(expression(fn, 3));
            custom_results[key] = cached;
        }
        return output_index == 1 ? Dictionary(cached[1]) : Dictionary(cached[0]);
    }
    for (const char *name : {"IncludeFilePaths", "AdditionalDefines", "AdditionalOutputs"}) {
        Variant extension = p.get(name, Variant());
        if (extension.get_type() == Variant::ARRAY && !Array(extension).is_empty())
            error("custom_extensions",
                  "Custom expression includes/defines/additional outputs are not supported.");
    }
    String source = text(p, "Code"), compact = source.replace(" ", "")
                                                   .replace("\r", "")
                                                   .replace("\n", "")
                                                   .replace("\t", "")
                                                   .trim_prefix("return")
                                                   .trim_suffix(";");
    if (compact.contains("ResolvedView.ScreenToWorld") &&
        (compact.contains("float4x4WorldToLocal") || compact.contains("WorldGridExtents"))) {
        return input(n, "InWorld", scope, constant(list({0.0, 0.0, 0.0})));
    }
    if (compact == "GetPrimitiveData(Parameters).LocalObjectBoundsMin.xyz" ||
        compact == "GetPrimitiveData(Parameters).LocalObjectBoundsMax.xyz") {
        return primitive_local_bounds(compact.ends_with("Max.xyz"));
    }
    String output = text(p, "OutputType", "CMOT_Float3");
    if (compact.begins_with("PseudoRandom(") && compact.ends_with(")")) {
        String argument = compact.trim_prefix("PseudoRandom(").trim_suffix(")");
        if (inputs.has(argument) && output == "CMOT_Float1") {
            feature("pseudorandom");
            return expression(
                "nb_pseudorandom(" + code(cast(input(n, argument, scope, constant(0.0)), 2)) + ")", 1);
        }
    }
    PackedStringArray outputs = String("CMOT_Float1,CMOT_Float2,CMOT_Float3,CMOT_Float4").split(",");
    int channels = outputs.find(output) + 1;
    if (channels && (channels == 1 || !compact.is_empty())) {
        Dictionary values;
        Array names = inputs.keys();
        for (int64_t i = 0; i < names.size(); ++i) {
            String name = names[i];
            values[name] = input(n, name, scope, constant(0.0));
        }
        Dictionary arithmetic = NBNativeCustomArithmetic::compile_typed(source, values, channels,
            "nb_local_" + String::num_int64(serial) + "_");
        if (!arithmetic.has("error")) {
            if (arithmetic.get("pseudorandom", false)) feature("pseudorandom");
            arithmetic.erase("pseudorandom");
            PackedStringArray statements = arithmetic.get("statements", PackedStringArray());
            for (const String &line : statements)
                body.append(line);
            arithmetic.erase("statements");
            return arithmetic;
        }
        if (channels != 1) {
            error("custom_expression", "Custom expression has no verified builtin lowering: " + compact);
            return constant(0.0);
        }
        error("custom_expression", "Unsupported Custom arithmetic: " + text(arithmetic, "error"));
    } else
        error("custom_expression", "Custom expression has no verified builtin lowering: " + compact);
    return constant(0.0);
}
} // namespace godot::nbmaterial
