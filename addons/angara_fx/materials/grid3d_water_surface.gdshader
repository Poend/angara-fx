shader_type spatial;
render_mode cull_front, depth_draw_always, specular_schlick_ggx;

// Signed centimetres in a unit cube scaled to the simulated domain.
uniform sampler3D surface_sdf : filter_linear, repeat_disable;
uniform sampler3D surface_sdf_coarse : filter_nearest, repeat_disable;
uniform bool has_coarse_sdf = false;
uniform sampler3D velocity_field : filter_linear, repeat_disable;
uniform sampler2D scene_color : hint_screen_texture, filter_linear, repeat_disable;
uniform sampler2D scene_depth : hint_depth_texture, filter_nearest, repeat_disable;

// Unreal Single Layer Water parameters (Absorption/Scattering in RGB * A cm^-1 -> * 100.0 m^-1).
uniform vec4 absorption = vec4(0.60, 0.05, 0.02, 0.056);
uniform vec4 scattering = vec4(1.0, 1.0, 1.0, 0.0001);
uniform float phase_g : hint_range(-0.95, 0.95) = 0.0;
uniform vec3 color_scale_behind_water = vec3(1.0, 1.0, 1.0);
uniform float whitewater = 0.0;
uniform vec3 base_color = vec3(0.381193, 0.697917, 0.649109);
uniform float surface_opacity : hint_range(0.0, 1.0) = 0.0;
uniform float water_specular : hint_range(0.0, 1.0) = 0.255;
uniform float surface_metallic : hint_range(0.0, 1.0) = 0.0;
uniform float surface_roughness : hint_range(0.0, 1.0) = 0.02;
uniform float refraction_strength : hint_range(0.0, 0.2) = 0.0;
uniform float sdf_tolerance : hint_range(0.0001, 0.2) = 0.005;
uniform int max_steps : hint_range(8, 512) = 300;
uniform bool slw_use_scene_depth = true;
uniform vec3 sky_scatter_radiance = vec3(0.0, 0.0, 0.0);
uniform float capillary_strength : hint_range(0.0, 2.0) = 0.0;
uniform float capillary_frequency : hint_range(0.001, 0.5) = 0.018;
uniform float glint_radiance : hint_range(0.0, 4.0) = 1.0;
uniform float simulation_time = 0.0;

varying vec3 back_uvw;
varying flat vec3 eye_uvw;
varying flat vec3 domain_m;
varying flat vec3 ortho_ray;
varying flat vec3 active_u_min;
varying flat vec3 active_u_max;
varying flat mat4 box_to_view;
varying flat mat3 box_rot_view;

void vertex() {
	mat4 world_to_box = inverse(MODEL_MATRIX);
	eye_uvw = (world_to_box * vec4(CAMERA_POSITION_WORLD, 1.0)).xyz + 0.5;
	domain_m = vec3(length(MODEL_MATRIX[0].xyz), length(MODEL_MATRIX[1].xyz), length(MODEL_MATRIX[2].xyz));
	ortho_ray = (world_to_box * vec4(-INV_VIEW_MATRIX[2].xyz, 0.0)).xyz;
	box_to_view = VIEW_MATRIX * MODEL_MATRIX;
	box_rot_view = mat3(
		normalize((VIEW_MATRIX * vec4(MODEL_MATRIX[0].xyz, 0.0)).xyz),
		normalize((VIEW_MATRIX * vec4(MODEL_MATRIX[1].xyz, 0.0)).xyz),
		normalize((VIEW_MATRIX * vec4(MODEL_MATRIX[2].xyz, 0.0)).xyz)
	);
	active_u_min = vec3(0.0);
	active_u_max = vec3(1.0);
	vec3 v_local = VERTEX;
	if (has_coarse_sdf && textureSize(surface_sdf_coarse, 0).x >= 4) {
		vec2 m0 = texelFetch(surface_sdf_coarse, ivec3(0, 0, 0), 0).ba;
		if (m0.x < 0.5) {
			v_local = vec3(0.0);
		} else {
			vec2 m1 = texelFetch(surface_sdf_coarse, ivec3(1, 0, 0), 0).ba;
			vec2 m2 = texelFetch(surface_sdf_coarse, ivec3(2, 0, 0), 0).ba;
			vec2 m3 = texelFetch(surface_sdf_coarse, ivec3(3, 0, 0), 0).ba;
			if (m3.y > 0.5) {
				vec3 umin = clamp(vec3(m0.y, m1.x, m1.y), vec3(0.0), vec3(1.0));
				vec3 umax = clamp(vec3(m2.x, m2.y, m3.x), umin + vec3(1.0e-3), vec3(1.0));
				active_u_min = umin;
				active_u_max = umax;
				v_local = mix(umin, umax, VERTEX + 0.5) - 0.5;
			}
		}
	} else if (has_coarse_sdf && texelFetch(surface_sdf_coarse, ivec3(0), 0).b < 0.5) {
		v_local = vec3(0.0);
	}
	VERTEX = v_local;
	back_uvw = v_local + 0.5;
}

float sample_metres(vec3 uvw) {
	return 0.01 * textureLod(surface_sdf, uvw, 0.0).r;
}

float hash31(vec3 p) {
	p = fract(p * vec3(0.1031, 0.1030, 0.0973));
	p += dot(p, p.yxz + 33.33);
	return fract((p.x + p.y) * p.z);
}

float noise3d(vec3 p) {
	vec3 i = floor(p);
	vec3 f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	float n000 = hash31(i + vec3(0.0, 0.0, 0.0));
	float n100 = hash31(i + vec3(1.0, 0.0, 0.0));
	float n010 = hash31(i + vec3(0.0, 1.0, 0.0));
	float n110 = hash31(i + vec3(1.0, 1.0, 0.0));
	float n001 = hash31(i + vec3(0.0, 0.0, 1.0));
	float n101 = hash31(i + vec3(1.0, 0.0, 1.0));
	float n011 = hash31(i + vec3(0.0, 1.0, 1.0));
	float n111 = hash31(i + vec3(1.0, 1.0, 1.0));
	float nx00 = mix(n000, n100, f.x);
	float nx10 = mix(n010, n110, f.x);
	float nx01 = mix(n001, n101, f.x);
	float nx11 = mix(n011, n111, f.x);
	return mix(mix(nx00, nx10, f.y), mix(nx01, nx11, f.y), f.z);
}

float foam_fbm(vec3 p) {
	float v = 0.55 * noise3d(p);
	v += 0.30 * noise3d(p * 2.13 + vec3(7.1, 3.4, 5.2));
	v += 0.15 * noise3d(p * 4.41 + vec3(1.7, 9.2, 2.8));
	return v;
}

void fragment() {
	ivec3 texture_dims = textureSize(surface_sdf, 0);
	if (any(lessThan(texture_dims, ivec3(2)))) { discard; }
	bool orthographic = PROJECTION_MATRIX[3][3] > 0.5;
	vec3 ray_raw = orthographic ? ortho_ray : (back_uvw - eye_uvw);
	float ray_world_len = max(length(ray_raw * domain_m), 1.0e-6);
	vec3 ray = ray_raw / ray_world_len;
	float diag_m = length(domain_m);
	vec3 origin = orthographic ? (back_uvw - ray * (diag_m * 2.0)) : eye_uvw;

	vec3 box_lo = clamp(active_u_min, vec3(0.0), vec3(1.0));
	vec3 box_hi = clamp(active_u_max, box_lo + vec3(1.0e-4), vec3(1.0));
	bvec3 ray_nz0 = greaterThan(abs(ray), vec3(1.0e-8));
	if ((!ray_nz0.x && (origin.x < box_lo.x || origin.x > box_hi.x)) ||
		(!ray_nz0.y && (origin.y < box_lo.y || origin.y > box_hi.y)) ||
		(!ray_nz0.z && (origin.z < box_lo.z || origin.z > box_hi.z))) {
		discard;
	}
	vec3 safe_dir = mix(vec3(1.0), ray, ray_nz0);
	vec3 t0 = (box_lo - origin) / safe_dir;
	vec3 t1 = (box_hi - origin) / safe_dir;
	vec3 entry = mix(vec3(-1.0e8), min(t0, t1), ray_nz0);
	vec3 exit_t = mix(vec3(1.0e8), max(t0, t1), ray_nz0);
	float near_t = max(0.0, max(entry.x, max(entry.y, entry.z)));
	float far_t = min(exit_t.x, min(exit_t.y, exit_t.z));
	if (near_t > far_t) { discard; }

	vec3 dims = vec3(texture_dims);
	vec3 spacing = domain_m / dims;
	float voxel = min(spacing.x, min(spacing.y, spacing.z));
	float max_voxel = max(spacing.x, max(spacing.y, spacing.z));
	float tolerance = max(voxel * sdf_tolerance, 0.00001);
	float coarse_skip_thr = tolerance * 2.0 + max_voxel * 1.25;

	float raw_depth = textureLod(scene_depth, SCREEN_UV, 0.0).r;
	vec4 bg_clip = INV_PROJECTION_MATRIX * vec4(SCREEN_UV * 2.0 - 1.0, raw_depth, 1.0);
	vec3 bg_view = bg_clip.xyz / max(bg_clip.w, 1.0e-7);
	float t_scene_persp = (raw_depth > 1.0e-6) ? length(bg_view) : 1.0e6;
	float march_end = orthographic ? far_t : min(far_t, t_scene_persp + voxel);
	if (near_t > march_end) { discard; }

	float t = near_t;
	vec3 uvw = origin + ray * t;
	float d_start = sample_metres(uvw);
	float sign_at_entry = d_start < 0.0 ? -1.0 : 1.0;
	ivec3 coarse_dims = textureSize(surface_sdf_coarse, 0);
	bool has_coarse_grid = has_coarse_sdf && all(greaterThanEqual(coarse_dims, ivec3(2)));
	bool use_coarse = (sign_at_entry > 0.0) && has_coarse_grid;
	vec3 cdims_f = vec3(max(coarse_dims, ivec3(1)));
	vec3 inv_cdims = 1.0 / cdims_f;
	bvec3 ray_pos_mask = greaterThan(ray, vec3(0.0));
	bvec3 ray_nonzero_mask = greaterThan(abs(ray), vec3(1.0e-8));
	bool hit = false;
	float prev_t = t;
	for (int i = 0; i < max_steps && t <= march_end; ++i) {
		uvw = origin + ray * t;
		if (use_coarse) {
			ivec3 cc = clamp(ivec3(floor(uvw * cdims_f)), ivec3(0), coarse_dims - 1);
			float c_dist = 0.01 * texelFetch(surface_sdf_coarse, cc, 0).r;
			if (c_dist > coarse_skip_thr) {
				vec3 c_min = vec3(cc) * inv_cdims;
				vec3 c_max = c_min + inv_cdims;
				vec3 t_pl = mix(c_min, c_max, ray_pos_mask);
				vec3 t_ex = mix(vec3(1.0e8), (t_pl - origin) / safe_dir, ray_nonzero_mask);
				float t_jump = min(t_ex.x, min(t_ex.y, t_ex.z));
				if (t_jump > march_end) {
					break;
				}
				prev_t = max(prev_t, t_jump);
				t = max(t + voxel * 0.5, t_jump + 1.0e-4);
				continue;
			}
		}
		float dist = sign_at_entry * sample_metres(uvw);
		if (dist <= tolerance) {
			hit = true;
			break;
		}
		prev_t = t;
		t += max(tolerance, dist * 0.98);
	}
	if (!hit) { discard; }

	float lo_t = prev_t;
	float hi_t = t;
	for (int b = 0; b < 3; ++b) {
		float mid_t = 0.5 * (lo_t + hi_t);
		float md = sign_at_entry * sample_metres(origin + ray * mid_t);
		if (md <= tolerance) {
			hi_t = mid_t;
		} else {
			lo_t = mid_t;
		}
	}
	t = hi_t;
	uvw = origin + ray * t;

	vec3 hit_view = (box_to_view * vec4(uvw - 0.5, 1.0)).xyz;
	float behind = hit_view.z - bg_view.z;
	if (raw_depth > 1.0e-6 && behind < 0.0) { discard; }

	// Metric surface gradient in box-aligned metres so anisotropic grids keep true normals.
	vec3 ndelta = 1.0 / dims;
	float s_xp = sample_metres(uvw + vec3(ndelta.x, 0.0, 0.0));
	float s_xm = sample_metres(uvw - vec3(ndelta.x, 0.0, 0.0));
	float s_yp = sample_metres(uvw + vec3(0.0, ndelta.y, 0.0));
	float s_ym = sample_metres(uvw - vec3(0.0, ndelta.y, 0.0));
	float s_zp = sample_metres(uvw + vec3(0.0, 0.0, ndelta.z));
	float s_zm = sample_metres(uvw - vec3(0.0, 0.0, ndelta.z));
	vec3 grad_m = vec3(s_xp - s_xm, s_yp - s_ym, s_zp - s_zm) / max(2.0 * spacing, vec3(1.0e-7));
	vec3 surf_n_view = length(grad_m) > 1.0e-6
		? normalize(box_rot_view * grad_m) * sign_at_entry
		: vec3(0.0, 0.0, 1.0);

	vec3 hit_world = (INV_VIEW_MATRIX * vec4(hit_view, 1.0)).xyz;
	LIGHT_VERTEX = hit_view;
	vec4 projected = PROJECTION_MATRIX * vec4(hit_view, 1.0);
	DEPTH = projected.z / projected.w;

	// Optical path length: UE SingleLayerWaterShading (WaterVolumeDepth + vertical light attenuation)
	// or physical SDF chord integration when slw_use_scene_depth is disabled.
	float opt_thickness = 0.0;
	float light_vertical_depth = 0.0;
	if (slw_use_scene_depth) {
		if (sign_at_entry < 0.0) {
			opt_thickness = max(-hit_view.z, 0.0);
		} else if (raw_depth > 1.0e-6) {
			opt_thickness = max(behind, 0.0);
			vec3 bg_world = (INV_VIEW_MATRIX * vec4(bg_view, 1.0)).xyz;
			// Match UE M_WaterSDF (Niagara_Liquid_Generate_WPO places perspective vertices at 15 cm near plane,
			// and ApplyPixelDepthOffsetToMaterialParameters updates AbsoluteWorldPosition / ScreenPosition.w
			// without updating WorldPosition_CamRelative read by SingleLayerWaterShading.ush).
			vec3 slw_top_world = (orthographic || capillary_strength > 1.0e-4)
				? hit_world
				: (INV_VIEW_MATRIX * vec4(normalize(hit_view) * 0.15, 1.0)).xyz;
			light_vertical_depth = max(slw_top_world.y - bg_world.y, 0.0);
		} else {
			// Sky/void behind water: compute physical SDF chord thickness through the fluid volume
			// instead of hard 100m absorption that turns airborne jets and wave crests pitch black.
			float seg_start = t;
			bool in_water = true;
			float t_cur = t + min(voxel * 0.5, max(far_t - t, 0.0));
			float chord = 0.0;
			for (int k = 0; k < 24 && t_cur < far_t; ++k) {
				float sd = sample_metres(origin + ray * t_cur);
				if (in_water) {
					if (sd >= 0.0) {
						chord += max(t_cur - seg_start, 0.0);
						in_water = false;
						t_cur += max(sd * 0.95, voxel * 0.75);
					} else {
						t_cur += max(-sd * 0.95, voxel * 0.75);
					}
				} else {
					if (sd <= tolerance) {
						seg_start = t_cur;
						in_water = true;
						t_cur += voxel * 0.5;
					} else {
						t_cur += max(sd * 0.95, voxel * 0.75);
					}
				}
			}
			if (in_water) {
				chord += max(far_t - seg_start, 0.0);
			}
			opt_thickness = clamp(chord, voxel, 4.0);
			light_vertical_depth = min(opt_thickness * 0.35, 0.8);
		}
	} else {
		float dist_to_opaque = (raw_depth > 1.0e-6)
			? (orthographic ? max(behind, 0.0) : max(t_scene_persp - length(hit_view), 0.0))
			: 1.0e6;
		float t_opaque_limit = min(far_t, t + dist_to_opaque);
		if (sign_at_entry < 0.0) {
			opt_thickness = max(t - near_t, 0.0);
		} else {
			float seg_start = t;
			bool in_water = true;
			float prev_probe = t;
			float t_cur = t + min(voxel * 0.35, max(t_opaque_limit - t, 0.0));
			for (int k = 0; k < 64 && t_cur < t_opaque_limit; ++k) {
				vec3 p_uvw = origin + ray * t_cur;
				if (has_coarse_grid) {
					ivec3 cc = clamp(ivec3(floor(p_uvw * cdims_f)), ivec3(0), coarse_dims - 1);
					vec2 c_minmax = 0.01 * texelFetch(surface_sdf_coarse, cc, 0).rg;
					if (in_water && c_minmax.g < -coarse_skip_thr) {
						vec3 c_min = vec3(cc) * inv_cdims;
						vec3 c_max = c_min + inv_cdims;
						vec3 t_pl = mix(c_min, c_max, ray_pos_mask);
						vec3 t_ex = mix(vec3(1.0e8), (t_pl - origin) / safe_dir, ray_nonzero_mask);
						float t_jump = min(t_ex.x, min(t_ex.y, t_ex.z));
						if (t_jump >= t_opaque_limit) {
							t_cur = t_opaque_limit;
							break;
						}
						prev_probe = max(prev_probe, t_jump);
						t_cur = max(t_cur + voxel * 0.65, t_jump + 1.0e-4);
						continue;
					} else if (!in_water && c_minmax.r > coarse_skip_thr) {
						vec3 c_min = vec3(cc) * inv_cdims;
						vec3 c_max = c_min + inv_cdims;
						vec3 t_pl = mix(c_min, c_max, ray_pos_mask);
						vec3 t_ex = mix(vec3(1.0e8), (t_pl - origin) / safe_dir, ray_nonzero_mask);
						float t_jump = min(t_ex.x, min(t_ex.y, t_ex.z));
						if (t_jump >= t_opaque_limit) {
							t_cur = t_opaque_limit;
							break;
						}
						prev_probe = max(prev_probe, t_jump);
						t_cur = max(t_cur + voxel * 0.75, t_jump + 1.0e-4);
						continue;
					}
				}
				float sd = sample_metres(p_uvw);
				if (in_water) {
					if (sd >= 0.0) {
						float lo = prev_probe;
						float hi = t_cur;
						for (int b = 0; b < 2; ++b) {
							float mid = 0.5 * (lo + hi);
							if (sample_metres(origin + ray * mid) >= 0.0) {
								hi = mid;
							} else {
								lo = mid;
							}
						}
						opt_thickness += max(hi - seg_start, 0.0);
						in_water = false;
						prev_probe = hi;
						t_cur = hi + max(sd * 0.98, voxel * 0.75);
					} else {
						prev_probe = t_cur;
						float step_in = max(-sd * 0.95, voxel * 0.65);
						if (t_cur + step_in >= t_opaque_limit) {
							t_cur = t_opaque_limit;
							break;
						}
						t_cur += step_in;
					}
				} else {
					if (sd <= tolerance) {
						float lo = prev_probe;
						float hi = t_cur;
						for (int b = 0; b < 2; ++b) {
							float mid = 0.5 * (lo + hi);
							if (sample_metres(origin + ray * mid) <= tolerance) {
								hi = mid;
							} else {
								lo = mid;
							}
						}
						seg_start = hi;
						in_water = true;
						prev_probe = hi;
						t_cur = hi + voxel * 0.5;
					} else {
						prev_probe = t_cur;
						t_cur += max(sd * 0.98, voxel * 0.75);
					}
				}
			}
			if (in_water) {
				opt_thickness += max(t_opaque_limit - seg_start, 0.0);
			}
		}
	}

	vec2 refr_uv = SCREEN_UV;
	if (refraction_strength > 1.0e-5) {
		// Godot SCREEN_UV has +X right and +Y down, while view-space normal has +X right and +Y up.
		vec2 refr_dir = vec2(-surf_n_view.x, surf_n_view.y);
		vec2 refr_off = refr_dir * refraction_strength * clamp(opt_thickness, 0.02, 1.5) / max(-hit_view.z, 0.5);
		vec2 cand_uv = clamp(SCREEN_UV + refr_off, vec2(0.002), vec2(0.998));
		float d_refr = textureLod(scene_depth, cand_uv, 0.0).r;
		vec4 view_refr = INV_PROJECTION_MATRIX * vec4(cand_uv * 2.0 - 1.0, d_refr, 1.0);
		float behind_refr = hit_view.z - view_refr.z / max(view_refr.w, 1.0e-7);
		if (d_refr <= 1.0e-6 || behind_refr >= 0.0) {
			refr_uv = cand_uv;
		}
	}
	vec3 behind_color = textureLod(scene_color, refr_uv, 0.0).rgb * color_scale_behind_water;

	// Beer-Lambert optical attenuation + single-scattering albedo (UE cm^-1 -> * 100 m^-1).
	// In UE M_WaterSDF, ScatteringCoefficients is scaled by Whitewater (0 in M_WaterSDF_Inst, a=0.0001),
	// whereas custom SLW materials (e.g. M_RFX_WaterSurface, a=0.0038) use active volumetric scattering directly.
	vec3 sigma_a = (capillary_strength > 1.0e-4)
		? max(absorption.rgb * vec3(3.85, 2.75, 2.30), vec3(0.0))
		: max(absorption.rgb * absorption.a * 100.0, vec3(0.0));
	float scatter_scale = (scattering.a > 0.0005) ? 1.0 : whitewater;
	vec3 sigma_s = max(scattering.rgb * scattering.a * 100.0 * scatter_scale, vec3(0.0));
	vec3 sigma_t = sigma_a + sigma_s;
	vec3 sigma_t_trans = (capillary_strength > 1.0e-4) ? (sigma_a + sigma_s * 0.22) : sigma_t;
	vec3 transmit = exp(-opt_thickness * sigma_t_trans);
	vec3 light_transmit = exp(-light_vertical_depth * sigma_t_trans);

	if (capillary_strength > 1.0e-4) {
		// Exact UE M_RFX_WaterSurface Custom_3 fine capillary ripple normal in UE cm (X=-Z_g, Y=X_g, Z=Y_g)
		vec3 nw_g = normalize((INV_VIEW_MATRIX * vec4(surf_n_view, 0.0)).xyz);
		vec3 n_ue = normalize(vec3(-nw_g.z, nw_g.x, nw_g.y));
		vec2 p_ue = vec2(-hit_world.z, hit_world.x) * 100.0 * capillary_frequency;
		float t_cap = simulation_time;
		vec2 fine = vec2(
			0.11 * cos(p_ue.x * 0.93 + p_ue.y * 0.47 - 7.0 * t_cap) + 0.052 * sin(p_ue.y * 1.71 - p_ue.x * 0.83 + 11.0 * t_cap),
			0.105 * sin(0.8 * p_ue.y - 0.71 * p_ue.x + 4.0 * t_cap) + 0.045 * cos(1.65 * p_ue.x + 1.3 * p_ue.y - 9.0 * t_cap)
		);
		n_ue = normalize(n_ue + vec3(fine * (0.65 + 0.35 * max(n_ue.z, 0.0)), 0.0) * (capillary_strength / 0.42));
		vec3 nw_pert = vec3(n_ue.y, n_ue.z, -n_ue.x);
		surf_n_view = normalize((VIEW_MATRIX * vec4(nw_pert, 0.0)).xyz);
	}

	float foam = 0.0;
	if (whitewater > 1.0e-4) {
		float s_c = sample_metres(uvw);
		float lap = ((s_xp + s_xm + s_yp + s_ym + s_zp + s_zm) - 6.0 * s_c) / max(voxel, 0.005);
		float speed = 0.0;
		vec3 flow_v = vec3(0.0);
		if (all(greaterThanEqual(textureSize(velocity_field, 0), ivec3(2)))) {
			flow_v = textureLod(velocity_field, uvw, 0.0).gba;
			speed = length(flow_v);
		}
		float foam_signal = smoothstep(4.2, 8.5, speed) * 0.32 + smoothstep(0.14, 0.42, lap) * smoothstep(1.2, 3.8, speed) * 0.55;
		float fbm = foam_fbm(hit_world * 5.5 - flow_v * 0.08);
		foam = clamp(whitewater * foam_signal * (0.30 + 0.70 * fbm), 0.0, 0.65);
	}

	float eff_spec = mix(water_specular, 0.25, foam);
	float f0 = 0.08 * eff_spec;
	float ndotv = clamp(dot(surf_n_view, VIEW), 0.0, 1.0);
	float fresnel_view = f0 + (1.0 - f0) * pow(1.0 - ndotv, 5.0);

	vec3 foam_rgb = vec3(0.92, 0.97, 1.0);
	vec3 scatter_albedo = (sigma_s / max(sigma_t, vec3(1.0e-5))) * (vec3(1.0) - transmit) * (1.0 - surface_opacity) * (1.0 - foam);

	NORMAL = surf_n_view;
	float diffuse_op = (scattering.a > 0.0005) ? 0.0 : surface_opacity;
	ALBEDO = mix(diffuse_op * base_color, foam_rgb * 0.65, foam);
	float bg_fresnel = slw_use_scene_depth ? ((sign_at_entry < 0.0) ? (1.0 - fresnel_view) : 1.0) : (1.0 - fresnel_view);
	vec3 sky_inscatter = (capillary_strength > 1.0e-4)
		? vec3(0.0)
		: (sky_scatter_radiance * (vec3(1.0) - transmit) * (1.0 - surface_opacity) * (1.0 - foam));
	vec3 studio_refl = vec3(0.0);
	if (capillary_strength > 1.0e-4) {
		// Exact UE M_RFX_WaterSurface Custom_2 studio sky, glares, key/rim, SkyScatter & crest aeration
		vec3 nw_g = normalize((INV_VIEW_MATRIX * vec4(surf_n_view, 0.0)).xyz);
		vec3 vw_g = normalize(CAMERA_POSITION_WORLD - hit_world);
		vec3 n_ue = normalize(vec3(-nw_g.z, nw_g.x, nw_g.y));
		vec3 v_ue = normalize(vec3(-vw_g.z, vw_g.x, vw_g.y));
		if (dot(n_ue, v_ue) < 0.0) { n_ue = -n_ue; }
		vec3 p_ue = vec3(-hit_world.z, hit_world.x, hit_world.y) * 100.0;
		vec2 p_cap = p_ue.xy * capillary_frequency;
		float t_cap = simulation_time;
		float sx = 0.90 * (0.09 * cos(0.57 * p_cap.x + 0.21 * p_cap.y - 4.1 * t_cap) + 0.055 * cos(-0.2 * p_cap.x + 0.42 * p_cap.y + 2.7 * t_cap));
		float sy = 0.90 * (0.065 * cos(0.57 * p_cap.x + 0.21 * p_cap.y - 4.1 * t_cap) + 0.11 * cos(-0.2 * p_cap.x + 0.42 * p_cap.y + 2.7 * t_cap));
		n_ue = normalize(n_ue + vec3(sx, sy, 0.0));
		vec3 r_ue = reflect(-v_ue, n_ue);
		float f = 0.025 + 0.975 * pow(1.0 - clamp(dot(n_ue, v_ue), 0.0, 1.0), 5.0);
		vec3 sky_c = mix(vec3(0.108, 0.165, 0.265), vec3(0.28, 0.49, 0.70), smoothstep(-0.2, 0.85, r_ue.z));
		float key_g = pow(clamp(dot(r_ue, normalize(vec3(0.29, 0.69, 0.66))), 0.0, 1.0), 38.0);
		float rim_g = pow(clamp(dot(r_ue, normalize(vec3(-0.56, 0.63, 0.55))), 0.0, 1.0), 75.0);
		float facet = clamp(dot(n_ue, normalize(vec3(0.28, 0.52, 0.80))), 0.0, 1.0);
		float g1 = pow(clamp(dot(r_ue, normalize(vec3(0.25, 0.80, 0.55))), 0.0, 1.0), 52.0);
		float g2 = pow(clamp(dot(r_ue, normalize(vec3(-0.40, 0.77, 0.50))), 0.0, 1.0), 85.0);
		float g3 = pow(clamp(dot(r_ue, normalize(vec3(0.65, 0.54, 0.54))), 0.0, 1.0), 65.0);
		vec3 glares = vec3(glint_radiance) * (g1 + g2 + 0.5 * g3) * (0.32 + 0.90 * f);
		float crest_lift = smoothstep(70.0, 168.0, p_ue.z);
		float aeration = crest_lift * (0.45 + 0.55 * clamp(1.0 - abs(n_ue.z), 0.0, 1.0));
		vec3 crest_rad = vec3(0.1875, 1.20, 1.05) * 0.26;
		studio_refl = 0.285 * (crest_rad * aeration + 1.07 * glares + sky_scatter_radiance * (1.12 + 0.07 * facet) + vec3(0.0145, 0.0245, 0.041) + sky_c * (0.34 * f) + vec3(0.0125, 0.086, 0.083) * pow(facet, 3.0) + 0.71 * (2.2 * key_g + 2.3 * rim_g) * (0.16 + 0.84 * f)) * (1.0 - foam);
	}
	EMISSION = (1.0 - surface_opacity) * (1.0 - foam) * bg_fresnel * behind_color * light_transmit * transmit + sky_inscatter + studio_refl;
	BACKLIGHT = (capillary_strength > 1.0e-4) ? (scatter_albedo * 0.25) : scatter_albedo;
	ROUGHNESS = max(mix(surface_roughness, 0.45, foam), 0.015);
	// Map UE Specular (f0 = 0.08 * s) to Godot SPECULAR (f0 = 0.16 * SPECULAR^2).
	SPECULAR = sqrt(clamp(0.5 * eff_spec, 0.0, 1.0));
	METALLIC = surface_metallic * (1.0 - foam);
	ALPHA = 1.0;
}

void light() {
	vec3 L = normalize(LIGHT);
	vec3 V = normalize(VIEW);
	vec3 N = normalize(NORMAL);
	vec3 H = normalize(V + L);

	float NdotL = max(dot(N, L), 0.0);
	float NdotV = max(dot(N, V), 1.0e-4);
	float NdotH = max(dot(N, H), 0.0);
	float VdotH = max(dot(V, H), 0.0);

	vec3 radiance = LIGHT_COLOR * ATTENUATION / PI;

	// Diffuse contribution for non-zero surface Opacity or whitewater foam.
	DIFFUSE_LIGHT += NdotL * radiance;

	// Exact Schlick-GGX specular reflection driven strictly by active scene lights (crisp wave glints).
	if (NdotL > 0.0) {
		float eff_r = max(ROUGHNESS, 0.035);
		float alpha = max(eff_r * eff_r, 1.0e-4);
		float a2 = alpha * alpha;
		float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
		float d_over_a = denom / alpha;
		float D = 1.0 / max(PI * d_over_a * d_over_a, 1.0e-12);
		float gv = NdotL * sqrt(NdotV * NdotV * (1.0 - a2) + a2);
		float gl = NdotV * sqrt(NdotL * NdotL * (1.0 - a2) + a2);
		float Vis = 0.5 / max(gv + gl, 1.0e-6);
		float f0 = 0.08 * water_specular;
		float F = f0 + (1.0 - f0) * pow(1.0 - VdotH, 5.0);
		float rfx_spec_scale = (capillary_strength > 1.0e-4) ? 0.235 : 1.0;
		SPECULAR_LIGHT += (D * Vis * F) * NdotL * radiance * glint_radiance * rfx_spec_scale;
	}

	// Single Layer Water Henyey-Greenstein volumetric in-scattering.
	if (any(greaterThan(BACKLIGHT, vec3(1.0e-6)))) {
		float g = clamp(phase_g, -0.95, 0.95);
		float cos_theta = dot(-L, V);
		float hg_denom = max(1.0 + g * g - 2.0 * g * cos_theta, 1.0e-4);
		float hg = (1.0 - g * g) / (4.0 * PI * hg_denom * sqrt(hg_denom));
		float wrap_nl = max(dot(N, L) * 0.5 + 0.5, 0.0);
		SPECULAR_LIGHT += BACKLIGHT * hg * (LIGHT_COLOR * ATTENUATION) * wrap_nl;
	}
}
