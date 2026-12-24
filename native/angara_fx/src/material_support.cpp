#include "material_compiler.h"
#include "material_shader_text.h"
namespace godot::nbmaterial {
namespace {
bool is_id_char(char32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}
bool has_ident(const String &src, const String &name) {
    int64_t pos = 0, len = src.length(), nlen = name.length();
    while (pos <= len - nlen) {
        int64_t hit = src.find(name, pos);
        if (hit < 0)
            return false;
        bool left_ok = (hit == 0) || !is_id_char(src[hit - 1]);
        bool right_ok = (hit + nlen == len) || !is_id_char(src[hit + nlen]);
        if (left_ok && right_ok)
            return true;
        pos = hit + 1;
    }
    return false;
}
} // namespace
Dictionary Context::shader_support() {
    TypedArray<String> header, vertex;
    bool batch = bool(options.get("batch", false));
    bool prune = bool(options.get("_prune_varyings", false));
    String frag_refs = prune ? text(options, "_frag_refs") : String();
    String vert_refs = prune ? text(options, "_vert_refs") : String();
    auto in_frag = [&](const String &id) { return !prune || has_ident(frag_refs, id); };
    auto in_vert = [&](const String &id) { return !prune || has_ident(frag_refs, id) || has_ident(vert_refs, id); };
    if (features.has("blackbody"))
        header.append(shader_text::blackbody);
    if (features.has("native_unlit_color_limit"))
        header.append(shader_text::unlit_limit);
    if (features.has("tangent_frame"))
        feature("particle");
    if (features.has("particle")) {
        uniforms.merge(dict({{"nb_particle_attributes_enabled", batch},
                             {"nb_particle_attribute_stride", batch ? 10 : 1},
                             {"nb_use_vertex_custom", batch}}));
        if (!batch)
            uniforms.merge(dict({{"nb_dynamic_parameter_valid_mask", 0},
                                 {"nb_subimage_size", Vector2(1, 1)},
                                 {"nb_subimage_blend", false},
                                 {"nb_renderer_kind", 0},
                                 {"nb_instance_id_modulo", 0}}));
        if (batch)
            header.append("#define NB_PARTICLE_CONTEXT_FROM_GEOMETRY");
        header.append(shader_text::particle_include);
        header.append("uniform bool nb_use_vertex_custom = false;");
        if (in_frag("nb_dynamic_values"))
            header.append("varying vec4 nb_dynamic_values;");
        for (int i = 1; i < 4; ++i) {
            String dname = "nb_dynamic_values" + String::num_int64(i);
            if (in_frag(dname))
                header.append("varying vec4 " + dname + ";");
        }
        bool batch_pc_frag = batch && in_frag("nb_particle_color");
        if (batch) {
            if (batch_pc_frag)
                header.append("varying vec4 nb_particle_color;");
        } else {
            header.append("uniform int nb_renderer_kind = 0;\nuniform int nb_instance_id_modulo = 0;");
        }
        // NiagaraSpriteVertexFactory computes the SubUV frame at each vertex.
        // Preserve its fractional blend weight too, without another interpolator.
        const String frame = batch ? "nb_subimage_size.z" : "nb_attributes.x";
        header.append(String(shader_text::sprite_uv).replace("nb_attributes.x", frame));
        if (features.has("particle_subuv")) {
            header.append(String(shader_text::source_subuv).replace("nb_attributes.x", frame));
            header.append(String(shader_text::subuv_lerp).replace("nb_attributes.x", frame));
        }
        if (!batch)
            vertex.append("int nb_inst_id = (nb_instance_id_modulo > 0) ? (INSTANCE_ID % nb_instance_id_modulo) : INSTANCE_ID;");
        vertex.append(batch ? "nb_attributes = nb_read_attributes(int(CUSTOM1.y));"
                            : "nb_attributes = nb_read_attributes(nb_inst_id);");
        if (batch)
            vertex.append("nb_subimage_size.z = nb_attributes.x;");
        if (in_vert("nb_dynamic_values")) {
            String prefix = in_frag("nb_dynamic_values") ? String() : String("vec4 ");
            vertex.append(prefix + (batch ? "nb_dynamic_values = CUSTOM0;"
                                          : "nb_dynamic_values = nb_use_vertex_custom ? CUSTOM0 : INSTANCE_CUSTOM;"));
        }
        for (int i = 1; i < 4; ++i) {
            String field = String::num_int64(i);
            String dname = "nb_dynamic_values" + field;
            if (!in_vert(dname))
                continue;
            String prefix = in_frag(dname) ? String() : String("vec4 ");
            vertex.append(prefix + dname + " = " +
                          (batch ? "nb_read_attribute_record(int(CUSTOM1.y)," + field + ")"
                                 : "(nb_use_vertex_custom ? CUSTOM" + field +
                                       " : nb_read_attribute_record(nb_inst_id," + field + "))") +
                          ";");
        }
        if (batch) {
            vertex.append(String(batch_pc_frag ? "" : "vec4 ") + String(shader_text::particle_color_read));
            vertex.append(shader_text::particle_color_assign);
        } else {
            uniforms["nb_vertex_colors_enabled"] = false;
            header.append(shader_text::vertex_color_include);
            vertex.append(shader_text::vertex_color_assign);
            if (features.has("particle_color") && in_vert("nb_particle_color")) {
                bool pc_frag = in_frag("nb_particle_color");
                if (pc_frag)
                    header.append("varying vec4 nb_particle_color;");
                // Ribbons carry signed/HDR ParticleColor via float vertex-color texture;
                // MultiMesh Sprite/Mesh carries signed/HDR ParticleColor in attribute record 5 (stride >= 6).
                vertex.append(
                    String(pc_frag ? "" : "vec4 ") +
                    "nb_particle_color = (nb_renderer_kind == 2 && nb_vertex_colors_enabled) ? COLOR : "
                    "((nb_particle_attributes_enabled && nb_particle_attribute_stride > 5) ? "
                    "nb_read_attribute_record(nb_inst_id, 5) : COLOR);");
            }
        }
        const bool composed_uv = batch && features.has("mesh_uv_contexts");
        const Dictionary uv_contexts = features.get("mesh_uv_contexts", Dictionary());
        const Dictionary values = options.get("values", Dictionary());
        if (features.has("uv1_fallback")) {
            if (composed_uv) {
                String fallback = "false";
                for (const Variant &slot : uv_contexts.keys()) {
                    const String name = "nb_c" + String(slot) + "_uv1_fallback_to_uv0";
                    header.append("uniform bool " + name + " = false;");
                    fallback += " || (nb_context_slot == " + String(slot) + " && " + name + ")";
                }
                header.append("#define nb_uv1_fallback_to_uv0 (" + fallback + ")");
            } else {
                uniforms["nb_uv1_fallback_to_uv0"] = values.get("nb_uv1_fallback_to_uv0", false);
                header.append("uniform bool nb_uv1_fallback_to_uv0 = false;");
            }
        }
        if (features.has("extra_uv")) {
            if (composed_uv) {
                for (const Variant &slot : uv_contexts.keys()) {
                    if (!bool(uv_contexts[slot]))
                        continue;
                    const String prefix = "nb_c" + String(slot) + "_";
                    header.append(String(shader_text::extra_uv_header).replace("nb_extra_uv", prefix + String("extra_uv"))
                                      .replace("nb_read_extra_uv", prefix + String("read_extra_uv")));
                }
            } else {
                uniforms["nb_extra_uv_enabled"] = values.get("nb_extra_uv_enabled", false);
                uniforms["nb_extra_uv_channels"] = values.get("nb_extra_uv_channels", 0);
                if (values.has("nb_extra_uv"))
                    uniforms["nb_extra_uv"] = values["nb_extra_uv"];
                header.append(shader_text::extra_uv_header);
            }
            // Pack any fragment-used extra UVs in pairs into shared varying vec4s; demote vertex-only extra UVs to locals.
            int frag_pack_count = 0;
            for (int ch = 2; ch <= 7; ++ch) {
                String cstr = String::num_int64(ch);
                String uname = "nb_extra_uv_" + cstr;
                if (!features.has("extra_uv_" + cstr) || !in_vert(uname))
                    continue;
                String rhs = "(nb_uv1_fallback_to_uv0 ? UV : UV2)";
                if (composed_uv) {
                    for (const Variant &slot : uv_contexts.keys()) {
                        if (!bool(uv_contexts[slot]))
                            continue;
                        const String prefix = "nb_c" + String(slot) + "_";
                        rhs = "(nb_context_slot == " + String(slot) + " && " + prefix +
                              "extra_uv_enabled && " + String::num_int64(ch - 2) + " < " + prefix +
                              "extra_uv_channels) ? " + prefix + "read_extra_uv(int(CUSTOM1.z), " + cstr + ") : " + rhs;
                    }
                } else {
                    rhs = "(nb_extra_uv_enabled && " + String::num_int64(ch - 2) +
                          " < nb_extra_uv_channels) ? nb_read_extra_uv(VERTEX_ID, " + cstr + ") : " + rhs;
                }
                if (in_frag(uname)) {
                    int pack_idx = frag_pack_count / 2;
                    bool second = (frag_pack_count % 2) == 1;
                    String pname = "nb_extra_uv_pack_" + String::num_int64(pack_idx);
                    if (!second) {
                        header.append("varying vec4 " + pname + ";");
                        vertex.append(pname + " = vec4(0.0);");
                    }
                    String lane = second ? ".zw" : ".xy";
                    header.append("#define " + uname + " " + pname + lane);
                    vertex.append(pname + lane + " = " + rhs + ";");
                    ++frag_pack_count;
                } else {
                    vertex.append("vec2 " + uname + " = " + rhs + ";");
                }
            }
        }
        // Niagara's vertex factories write Particle.Random and leave the
        // separate material PerInstanceRandom at its zero initializer.
        if (features.has("per_instance_random") && in_vert("nb_per_instance_random"))
            header.append("const float nb_per_instance_random = 0.0;");
    }
    if (features.has("particle_relative_time") && in_vert("nb_particle_relative_time")) {
        int record = batch ? 9 : 4;
        uniforms["nb_particle_relative_time_record"] = record;
        bool rt_frag = in_frag("nb_particle_relative_time");
        if (rt_frag)
            header.append(String(shader_text::relative_time_header).replace("%d", String::num_int64(record)));
        else
            header.append("uniform int nb_particle_relative_time_record = " + String::num_int64(record) + ";");
        String index = batch ? "int(CUSTOM1.y)"
                             : (features.has("particle") ? "(nb_renderer_kind == 2 ? VERTEX_ID : nb_inst_id)"
                                                         : "(nb_renderer_kind == 2 ? VERTEX_ID : INSTANCE_ID)");
        vertex.append(String(rt_frag ? "" : "float ") + String(shader_text::relative_time_vertex).replace("%s", index));
    }
    if (batch && features.has("instance_transform"))
        vertex.append(shader_text::geometry_transform);
    if (features.has("time")) {
        uniforms["simulation_time"] = 0.0;
        header.append(shader_text::simulation_time);
    }
    if (features.has("temporal_view")) {
        uniforms.merge(dict({{"nb_temporal_sample_index", 0.0},
                             {"nb_temporal_sample_count", 1.0},
                             {"nb_temporal_sample_offset", Vector2()}}));
        header.append(shader_text::temporal_view);
    }
    if (features.has("pixel_depth_offset"))
        header.append(shader_text::project_depth);
    if (features.has("exposure")) {
        uniforms["nb_source_exposure"] = 1.0;
        header.append(shader_text::source_exposure);
    }
    if (features.has("world")) {
        header.append(shader_text::world_helpers);
        if (features.has("translated_view"))
            header.append(shader_text::translated_view);
        if (features.has("screen_to_world"))
            header.append(shader_text::screen_to_world);
        if (in_vert("nb_original_world_position")) {
            bool wp_frag = in_frag("nb_original_world_position");
            if (wp_frag)
                header.append("varying vec3 nb_original_world_position;");
            vertex.append(String(wp_frag ? "" : "vec3 ") + String(shader_text::world_position_vertex));
        }
        if (in_vert("nb_original_world_normal")) {
            bool wn_frag = in_frag("nb_original_world_normal");
            if (wn_frag)
                header.append("varying vec3 nb_original_world_normal;");
            vertex.append(String(wn_frag ? "" : "vec3 ") + String(shader_text::world_normal_vertex));
        }
    }
    if (features.has("local_position") && in_vert("nb_local_position")) {
        bool lp_frag = in_frag("nb_local_position");
        if (lp_frag)
            header.append("varying vec3 nb_local_position;");
        vertex.append(String(lp_frag ? "" : "vec3 ") + "nb_local_position = VERTEX;");
        if (batch) {
            // The compositor already applied the particle transform to VERTEX.
            // Recover the mesh vertex before evaluating either material stage.
            vertex.append("if (nb_renderer_kind == 3) {\n"
                          "    mat3 nb_basis = mat3(nb_geometry_local_to_world);\n"
                          "    if (abs(determinant(nb_basis)) > 1e-20) {\n"
                          "        nb_local_position = inverse(nb_basis) * (VERTEX - nb_geometry_local_to_world[3].xyz);\n"
                          "    }\n"
                          "}");
        }
    }
    if (features.has("fragment_world_to_local") || features.has("fragment_local_to_world")) {
        bool forward = features.has("fragment_local_to_world");
        String matrix = batch ? "nb_geometry_local_to_world" : "MODEL_MATRIX";
        vertex.append(
            "mat4 nb_transported_instance_matrix = " + (forward ? matrix : "inverse(" + matrix + ")") + ";");
        for (int row = 0; row < 3; ++row) {
            String index = String::num_int64(row);
            header.append(String(shader_text::instance_row_header).replace("%d", index));
            vertex.append(String(shader_text::instance_row_vertex).replace("%d", index));
        }
        header.append(shader_text::instance_matrix);
        if (features.has("fragment_world_to_local"))
            header.append(String("#define nb_instance_world_to_local ") +
                          (forward ? "inverse(nb_instance_matrix())" : "nb_instance_matrix()"));
        if (forward)
            header.append("#define nb_instance_local_to_world nb_instance_matrix()");
    }
    if (features.has("tangent_frame")) {
        const bool receiver = features.has("receiver_basis");
        const String source_mesh = receiver ? "(nb_renderer_kind == 3 || nb_receiver_source_basis)" : "nb_renderer_kind == 3";
        if (receiver) {
            // Imported static sections keep the original UE tangent sign.
            // Sections built by SurfaceTool already use the Godot frame.
            uniforms["nb_receiver_source_basis"] = false;
            header.append("uniform bool nb_receiver_source_basis = false;");
        }
        bool need_tan = in_vert("nb_view_tangent");
        bool need_bin = in_vert("nb_view_binormal");
        bool need_nrm = in_vert("nb_view_normal");
        bool tan_frag = in_frag("nb_view_tangent");
        bool bin_frag = in_frag("nb_view_binormal");
        bool nrm_frag = in_frag("nb_view_normal");
        if (bin_frag) {
            // Reconstruct view binormal in fragment from packed tangent (xyz + handedness sign in w) and view normal.
            // Saves one vec3 varying slot while preserving exact handedness for meshes, ribbons, and flipped sprites.
            header.append("varying vec4 nb_view_tangent_packed;");
            header.append("varying vec3 nb_view_normal;");
            header.append("vec3 nb_reconstruct_binormal(vec3 n, vec4 t_sign) { "
                          "vec3 c = cross(n, t_sign.xyz); float l2 = dot(c, c); "
                          "return (l2 > 1e-12 ? c * inversesqrt(l2) : vec3(0.0, 1.0, 0.0)) * t_sign.w; }");
            header.append("#define nb_view_tangent nb_view_tangent_packed.xyz");
            // MaterialTemplate.ush AssembleTangentToWorld preserves the lengths
            // of interpolated mesh basis vectors until the final normal transform.
            header.append("#define nb_view_binormal (" + source_mesh + " ? "
                          "cross(nb_view_normal, nb_view_tangent_packed.xyz) * nb_view_tangent_packed.w : "
                          "nb_reconstruct_binormal(nb_view_normal, nb_view_tangent_packed))");
            vertex.append("vec3 nb_vt = normalize((MODELVIEW_MATRIX * vec4(TANGENT,0.0)).xyz);");
            vertex.append("vec3 nb_vb = normalize((MODELVIEW_MATRIX * vec4(BINORMAL,0.0)).xyz);");
            vertex.append("nb_view_normal = normalize(MODELVIEW_NORMAL_MATRIX * NORMAL);");
            vertex.append("if (nb_renderer_kind == 1) { nb_vt *= nb_attributes.z < 0.0 ? -1.0 : 1.0; "
                          "nb_vb *= nb_attributes.w < 0.0 ? 1.0 : -1.0; }");
            // The UE-to-Godot axis conversion reverses handedness. The
            // particle mesh adapter performs its own conversion downstream.
            if (receiver)
                vertex.append("if (nb_receiver_source_basis) { nb_vb = -nb_vb; }");
            vertex.append("float nb_vb_sign = dot(cross(nb_view_normal, nb_vt), nb_vb) < 0.0 ? -1.0 : 1.0;");
            // Restore zero X after reading handedness from the unit-length
            // carrier. The cross products below also yield zero Y in this case.
            vertex.append("if (" + source_mesh + " && CUSTOM1.w == -1.0) { nb_vt = vec3(0.0); }");
            // The Niagara mesh and local vertex factories both reconstruct
            // X from Y and Z before interpolation. The two determinant signs
            // cancel here. Keep the original sign for the pixel basis.
            vertex.append("nb_view_tangent_packed = vec4(" + source_mesh + " ? "
                          "cross(cross(nb_view_normal, nb_vt), nb_view_normal) : nb_vt, nb_vb_sign);");
        } else {
            if (need_tan && tan_frag) header.append("varying vec3 nb_view_tangent;");
            if (need_nrm && nrm_frag) header.append("varying vec3 nb_view_normal;");
            if (need_tan) vertex.append(String(tan_frag ? "" : "vec3 ") + String(shader_text::tangent_vertex));
            if (need_bin) vertex.append(String("vec3 ") + String(shader_text::binormal_vertex));
            if (need_nrm) vertex.append(String(nrm_frag ? "" : "vec3 ") + String(shader_text::normal_vertex));
            if (need_tan && need_bin)
                vertex.append(shader_text::sprite_tangent_sign);
            if (receiver && need_bin)
                vertex.append("if (nb_receiver_source_basis) { nb_view_binormal = -nb_view_binormal; }");
            if (need_tan)
                vertex.append("if (" + source_mesh + " && CUSTOM1.w == -1.0) { nb_view_tangent = vec3(0.0); }");
            if (need_bin)
                vertex.append("if (" + source_mesh + " && CUSTOM1.w == -1.0) { nb_view_binormal = vec3(0.0); }");
        }
    }
    if (features.has("bounds")) {
        uniforms["nb_mesh_bounds_min"] = Vector3();
        uniforms["nb_mesh_bounds_size"] = Vector3();
        header.append(shader_text::bounds);
    }
    if (features.has("component_transform")) {
        uniforms["nb_component_to_world"] = Transform3D();
        uniforms["nb_has_component_transform"] = false;
        header.append("uniform mat4 nb_component_to_world = mat4(1.0);");
        header.append("uniform bool nb_has_component_transform = false;");
    }
    if (features.has("object_position")) {
        uniforms["nb_object_world_center"] = Vector3();
        header.append("uniform vec3 nb_object_world_center = vec3(0.0);");
    }
    if (features.has("decal_color")) {
        uniforms["nb_decal_color"] = Color(1.0, 1.0, 1.0, 1.0);
        header.append("uniform vec4 nb_decal_color = vec4(1.0, 1.0, 1.0, 1.0);");
    }
    if (features.has("decal_lifetime_opacity")) {
        uniforms["nb_decal_lifetime_opacity"] = 1.0;
        header.append("uniform float nb_decal_lifetime_opacity = 1.0;");
    }
    if (features.has("normal_decode"))
        header.append(shader_text::normal_decode);
    if (features.has("positive_power")) {
        header.append(shader_text::positive_power);
        for (int width = 2; width < 5; ++width) {
            TypedArray<String> components;
            for (int index = 0; index < width; ++index) {
                String field = String("xyzw").substr(index, 1);
                components.append("nb_positive_power(b." + field + ",e." + field + ")");
            }
            String w = String::num_int64(width);
            header.append("vec" + w + " nb_positive_power(vec" + w + " b,vec" + w + " e) { return vec" + w +
                          "(" + join(components, ",") + "); }");
        }
    }
    for (const char *name : {"round_even", "safe_divisor"})
        if (features.has(name)) {
            bool round = String(name) == "round_even";
            header.append(round ? shader_text::round_even : shader_text::safe_divisor);
            for (int width = 2; width < 5; ++width) {
                TypedArray<String> parts;
                for (int index = 0; index < width; ++index)
                    parts.append(String(round ? "nb_round_even(x." : "nb_safe_divisor(d.") +
                                 String("xyzw").substr(index, 1) + ")");
                String w = String::num_int64(width);
                header.append("vec" + w + " " + String(round ? "nb_round_even" : "nb_safe_divisor") + "(vec" +
                              w + " " + String(round ? "x" : "d") + ") { return vec" + w + "(" +
                              join(parts, ",") + "); }");
            }
        }
    if (features.has("fmod")) {
        header.append(shader_text::fmod_helper);
        for (int width = 2; width < 5; ++width) {
            TypedArray<String> parts;
            for (int index = 0; index < width; ++index) {
                String field = String("xyzw").substr(index, 1);
                parts.append("nb_fmod(x." + field + ",y." + field + ")");
            }
            String w = String::num_int64(width);
            header.append("vec" + w + " nb_fmod(vec" + w + " x,vec" + w + " y) { return vec" + w + "(" +
                          join(parts, ",") + "); }");
        }
    }
    if (features.has("rotate_axis"))
        header.append(shader_text::rotate_axis);
    if (features.has("pseudorandom"))
        header.append(shader_text::pseudorandom);
    if (features.has("pno")) {
        uniforms["nb_deferred_refraction"] = false;
        header.append(shader_text::refraction);
    } else if (features.has("scene_color_direct")) {
        header.append(shader_text::scene_texture);
    }
    if (features.has("temporal_aa_jitter")) {
        uniforms["nb_view_temporal_aa_jitter"] = Vector4();
        header.append("uniform vec4 nb_view_temporal_aa_jitter = vec4(0.0);");
    }
    if (features.has("device_depth_coefficients"))
        header.append(shader_text::device_depth_coefficients);
    if (features.has("depth")) {
        header.append(shader_text::depth_sampler);
        header.append(shader_text::view_depth);
    }
    return dict({{"header", join(header, "\n")}, {"vertex", vertex}});
}
} // namespace godot::nbmaterial
