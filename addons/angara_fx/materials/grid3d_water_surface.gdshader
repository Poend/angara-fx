shader_type spatial;
render_mode cull_front, depth_draw_always, specular_schlick_ggx;

// Signed centimetres in a unit cube scaled to the simulated domain.
uniform sampler3D surface_sdf : filter_linear, repeat_disable;
uniform sampler3D velocity_field : filter_linear, repeat_disable;
uniform sampler2D scene_color : hint_screen_texture, filter_linear_mipmap, repeat_disable;
uniform sampler2D scene_depth : hint_depth_texture, filter_nearest, repeat_disable;
uniform vec4 absorption = vec4(0.78, 0.18, 0.045, 0.085);
uniform vec4 scattering = vec4(0.10, 0.58, 0.76, 0.24);
uniform float whitewater = 1.0;
uniform vec3 base_color = vec3(0.06, 0.44, 0.68);
uniform float surface_opacity : hint_range(0, 1) = 0.04;
uniform float water_specular : hint_range(0, 1) = 0.92;
uniform float surface_roughness : hint_range(0, 1) = 0.022;
uniform float refraction_strength : hint_range(0.0, 0.2) = 0.055;
uniform int max_steps : hint_range(8, 512) = 320;

varying vec3 back_uvw;
varying flat vec3 eye_uvw;
varying flat vec3 domain_m;
varying flat vec3 ortho_ray;

void vertex() {
	mat4 world_to_box = inverse(MODEL_MATRIX);
	eye_uvw = (world_to_box * vec4(CAMERA_POSITION_WORLD, 1.0)).xyz + 0.5;
	domain_m = vec3(length(MODEL_MATRIX[0].xyz), length(MODEL_MATRIX[1].xyz), length(MODEL_MATRIX[2].xyz));
	ortho_ray = (world_to_box * vec4(-INV_VIEW_MATRIX[2].xyz, 0.0)).xyz;
	back_uvw = VERTEX + 0.5;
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
	vec3 ray = orthographic ? ortho_ray : (back_uvw - eye_uvw) / max(length((back_uvw - eye_uvw) * domain_m), 0.00001);
	vec3 origin = orthographic ? back_uvw - ray * length(domain_m) : eye_uvw;
	vec3 safe_dir = mix(vec3(1.0e-9), ray, greaterThan(abs(ray), vec3(1.0e-9)));
	vec3 t0 = -origin / safe_dir;
	vec3 t1 = (1.0 - origin) / safe_dir;
	vec3 entry = min(t0, t1);
	vec3 exit_t = max(t0, t1);
	float t = max(0.0, max(entry.x, max(entry.y, entry.z)));
	float far_t = min(exit_t.x, min(exit_t.y, exit_t.z));

	vec3 dims = vec3(texture_dims);
	vec3 spacing = domain_m / dims;
	float voxel = min(spacing.x, min(spacing.y, spacing.z));
	float tolerance = max(voxel * 0.005, 0.00001);
	vec3 uvw = origin + ray * t;
	float sign_at_entry = sample_metres(uvw) < 0.0 ? -1.0 : 1.0;
	bool hit = false;
	float prev_t = t;
	for (int i = 0; i < max_steps && t <= far_t; ++i) {
		uvw = origin + ray * t;
		float dist = sign_at_entry * sample_metres(uvw);
		if (dist <= tolerance) {
			hit = true;
			break;
		}
		prev_t = t;
		t += max(tolerance, dist * 0.9);
	}
	if (!hit) { discard; }

	// Binary refinement for sub-voxel iso-surface precision.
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

	// Smooth finite-difference normal over ~1.35 cells to eliminate voxel faceting on flat pools.
	vec3 ndelta = 1.35 / dims;
	float s_xp = sample_metres(uvw + vec3(ndelta.x, 0.0, 0.0));
	float s_xm = sample_metres(uvw - vec3(ndelta.x, 0.0, 0.0));
	float s_yp = sample_metres(uvw + vec3(0.0, ndelta.y, 0.0));
	float s_ym = sample_metres(uvw - vec3(0.0, ndelta.y, 0.0));
	float s_zp = sample_metres(uvw + vec3(0.0, 0.0, ndelta.z));
	float s_zm = sample_metres(uvw - vec3(0.0, 0.0, ndelta.z));
	vec3 grad = vec3(s_xp - s_xm, s_yp - s_ym, s_zp - s_zm);
	vec3 local_normal = length(grad) > 1.0e-7 ? normalize(grad * dims) : normalize(-ray * domain_m * domain_m);
	NORMAL = normalize(mat3(VIEW_MATRIX) * MODEL_NORMAL_MATRIX * local_normal) * sign_at_entry;

	vec3 hit_view = (VIEW_MATRIX * MODEL_MATRIX * vec4(uvw - 0.5, 1.0)).xyz;
	vec3 hit_world = (INV_VIEW_MATRIX * vec4(hit_view, 1.0)).xyz;
	LIGHT_VERTEX = hit_view;
	vec4 projected = PROJECTION_MATRIX * vec4(hit_view, 1.0);
	DEPTH = projected.z / projected.w;

	float depth = textureLod(scene_depth, SCREEN_UV, 0.0).r;
	vec4 background_view = INV_PROJECTION_MATRIX * vec4(SCREEN_UV * 2.0 - 1.0, depth, 1.0);
	float behind = hit_view.z - background_view.z / max(background_view.w, 0.0000001);
	if (depth > 0.0 && behind < 0.0) { discard; }

	float base_thick = (depth > 0.00001) ? (max(behind, 0.0) / (orthographic ? 1.0 : max(abs(normalize(hit_view).z), 0.12))) : 6.0;

	// Screen-space refraction with foreground occlusion leak guard.
	vec2 refr_off = -NORMAL.xy * refraction_strength * clamp(base_thick * 1.15, 0.12, 1.25) / max(-hit_view.z, 0.65);
	vec2 refr_uv = clamp(SCREEN_UV + refr_off, vec2(0.002), vec2(0.998));
	float d_refr = textureLod(scene_depth, refr_uv, 0.0).r;
	vec4 view_refr = INV_PROJECTION_MATRIX * vec4(refr_uv * 2.0 - 1.0, d_refr, 1.0);
	float behind_refr = hit_view.z - view_refr.z / max(view_refr.w, 0.0000001);
	if (d_refr > 0.0 && behind_refr < 0.0) {
		refr_off = vec2(0.0);
		refr_uv = SCREEN_UV;
		behind_refr = behind;
	}

	float opt_thickness = (d_refr > 0.00001) ? min(12.0, max(behind_refr, 0.0) / (orthographic ? 1.0 : max(abs(normalize(hit_view).z), 0.12))) : 6.0;

	// Subtle chromatic dispersion across refracted RGB channels.
	vec2 uv_r = clamp(SCREEN_UV + refr_off * 0.94, vec2(0.002), vec2(0.998));
	vec2 uv_g = refr_uv;
	vec2 uv_b = clamp(SCREEN_UV + refr_off * 1.06, vec2(0.002), vec2(0.998));
	vec3 behind_color = vec3(
		textureLod(scene_color, uv_r, 0.0).r,
		textureLod(scene_color, uv_g, 0.0).g,
		textureLod(scene_color, uv_b, 0.0).b
	);

	// Beer-Lambert optical attenuation + turquoise subsurface scattering.
	vec3 sigma_a = max(absorption.rgb * absorption.a * 14.0, vec3(0.0));
	vec3 transmit = exp(-opt_thickness * sigma_a);
	vec3 scatter_col = scattering.rgb * scattering.a * (1.0 - transmit);

	// Schlick Fresnel & sky/horizon reflection.
	vec3 n_world = normalize((INV_VIEW_MATRIX * vec4(NORMAL, 0.0)).xyz);
	vec3 v_world = normalize(CAMERA_POSITION_WORLD - hit_world);
	float ndotv = clamp(dot(n_world, v_world), 0.0, 1.0);
	float fresnel = 0.02 + 0.98 * pow(1.0 - ndotv, 5.0);
	vec3 r_world = reflect(-v_world, n_world);
	float sky_t = clamp(r_world.y * 0.5 + 0.5, 0.0, 1.0);
	vec3 sky_refl = mix(vec3(0.56, 0.73, 0.88), vec3(0.16, 0.42, 0.78), pow(sky_t, 0.75));
	vec3 sun_dir = normalize(vec3(0.45, 0.72, 0.52));
	float sun_glint = pow(max(dot(r_world, sun_dir), 0.0), 180.0) * 1.65;

	// Dynamic whitewater foam on fast flows, splashes, and high-curvature wave crests.
	float s_c = sample_metres(uvw);
	float lap = ((s_xp + s_xm + s_yp + s_ym + s_zp + s_zm) - 6.0 * s_c) / max(voxel, 0.005);
	float speed = 0.0;
	vec3 flow_v = vec3(0.0);
	if (all(greaterThanEqual(textureSize(velocity_field, 0), ivec3(2)))) {
		vec4 vf = textureLod(velocity_field, uvw, 0.0);
		flow_v = vf.gba;
		speed = length(flow_v);
	}
	float foam_signal = smoothstep(4.2, 8.5, speed) * 0.32 + smoothstep(0.14, 0.42, lap) * smoothstep(1.2, 3.8, speed) * 0.55;
	float fbm = foam_fbm(hit_world * 5.5 - flow_v * 0.08);
	float foam = clamp(whitewater * foam_signal * (0.30 + 0.70 * fbm), 0.0, 0.52);

	vec3 water_body = behind_color * transmit + scatter_col * 0.58;
	vec3 foam_rgb = vec3(0.92, 0.97, 1.0);
	vec3 combined_trans = mix(water_body, sky_refl, fresnel * 0.72) + vec3(1.0, 0.97, 0.90) * sun_glint;

	ALBEDO = mix(surface_opacity * base_color, foam_rgb * 0.45, foam);
	EMISSION = (1.0 - surface_opacity) * (1.0 - foam * 0.75) * combined_trans + foam_rgb * (foam * 0.22);
	ROUGHNESS = mix(surface_roughness, 0.45, foam);
	SPECULAR = mix(water_specular, 0.25, foam);
	METALLIC = 0.0;
	ALPHA = 1.0;
}
