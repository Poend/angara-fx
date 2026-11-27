shader_type spatial;
render_mode cull_disabled, depth_draw_opaque, blend_mix, specular_schlick_ggx;

uniform sampler2D sim_tex : filter_linear, repeat_disable;
uniform sampler2D screen_tex : hint_screen_texture, filter_linear_mipmap, repeat_disable;
uniform sampler2D depth_tex : hint_depth_texture, filter_nearest, repeat_disable;
uniform int fluid_mode = 0; // 0 = Gas2D, 1 = ShallowWater2D, 2 = FLIP2D
uniform bool use_fire = false;
uniform float height_scale = 1.0;
uniform vec4 smoke_color : source_color = vec4(0.86, 0.89, 0.94, 1.0);
uniform vec4 fire_color : source_color = vec4(1.0, 0.65, 0.25, 1.0);
uniform float density_gain = 1.65;
uniform float fire_gain = 1.85;
uniform vec3 water_deep_color : source_color = vec3(0.04, 0.25, 0.44);
uniform vec3 water_shallow_color : source_color = vec3(0.14, 0.58, 0.78);
uniform vec3 foam_color : source_color = vec3(0.92, 0.97, 1.0);
// Single Layer Water parameters for Shallow Water (fluid_mode == 1), in m^-1.
uniform vec3 sw_absorption = vec3(1.5625, 0.7071, 0.1139);
uniform vec3 sw_scattering = vec3(0.0, 0.0, 0.0);
uniform vec3 sw_base_color : source_color = vec3(0.099126, 0.407956, 0.697917);
uniform float sw_opacity : hint_range(0.0, 1.0) = 0.15;
uniform float sw_rest_depth = 0.5;

vec3 blackbody_2d(float t) {
	float x = clamp(t, 0.0, 2.5);
	vec3 c0 = vec3(0.55, 0.06, 0.01);
	vec3 c1 = vec3(1.25, 0.34, 0.03);
	vec3 c2 = vec3(1.75, 0.96, 0.22);
	vec3 c3 = vec3(2.20, 1.85, 1.25);
	if (x < 0.35) { return mix(vec3(0.0), c0, x / 0.35); }
	if (x < 0.75) { return mix(c0, c1, (x - 0.35) / 0.40); }
	if (x < 1.35) { return mix(c1, c2, (x - 0.75) / 0.60); }
	return mix(c2, c3, clamp((x - 1.35) / 1.15, 0.0, 1.0));
}

void vertex() {
	if (fluid_mode == 1 && height_scale > 0.0) {
		float h_delta = textureLod(sim_tex, UV, 0.0).b;
		VERTEX.y += clamp(h_delta * height_scale, -2.5, 2.5);
	}
}

void fragment() {
	vec2 tex_sz = vec2(max(textureSize(sim_tex, 0), ivec2(1)));
	vec2 texel = 1.0 / tex_sz;

	if (fluid_mode == 0) {
		vec2 suv = vec2(UV.x, 1.0 - UV.y);
		vec4 s = texture(sim_tex, suv);
		float d = clamp(s.r * density_gain, 0.0, 1.0);
		float temp = max(s.g, 0.0);
		float dx = texture(sim_tex, suv + vec2(texel.x * 2.0, 0.0)).r - texture(sim_tex, suv - vec2(texel.x * 2.0, 0.0)).r;
		float dy = texture(sim_tex, suv + vec2(0.0, texel.y * 2.0)).r - texture(sim_tex, suv - vec2(0.0, texel.y * 2.0)).r;
		vec3 grad_n = normalize(vec3(-dx * 4.5, dy * 4.5, 0.35));
		NORMAL = normalize((VIEW_MATRIX * vec4(grad_n, 0.0)).xyz);
		vec3 col = smoke_color.rgb;
		vec3 emis = col * 0.14;
		float f_alpha = 0.0;
		if (use_fire && temp > 0.01) {
			float tn = temp * 1.45;
			vec3 f_col = blackbody_2d(tn) * vec3(1.0, 0.52, 0.12) * fire_gain * 1.35;
			vec3 f_mapped = f_col / (vec3(1.0) + f_col * 0.45);
			emis += f_mapped;
			f_alpha = clamp(temp * 0.95, 0.0, 1.0);
		}
		float alpha = clamp(max(d, f_alpha), 0.0, 1.0);
		if (alpha < 0.01) { discard; }
		ALBEDO = col;
		EMISSION = emis;
		ROUGHNESS = 0.9;
		ALPHA = alpha;
	} else if (fluid_mode == 1) {
		vec4 sw = textureLod(sim_tex, UV, 0.0);
		vec2 nxy = sw.rg * 2.0 - 1.0;
		vec2 n_xp = textureLod(sim_tex, UV + vec2(texel.x * 2.0, 0.0), 0.0).rg * 2.0 - 1.0;
		vec2 n_xm = textureLod(sim_tex, UV - vec2(texel.x * 2.0, 0.0), 0.0).rg * 2.0 - 1.0;
		vec2 n_yp = textureLod(sim_tex, UV + vec2(0.0, texel.y * 2.0), 0.0).rg * 2.0 - 1.0;
		vec2 n_ym = textureLod(sim_tex, UV - vec2(0.0, texel.y * 2.0), 0.0).rg * 2.0 - 1.0;
		float curv = clamp(-((n_xp.x - n_xm.x) + (n_yp.y - n_ym.y)) * 0.85, 0.0, 0.35);

		// Bounded normal slope prevents back-facing grazing normals that caused black crest arcs.
		vec2 slope = clamp(nxy * 1.65, vec2(-0.85), vec2(0.85));
		vec3 n_world = normalize((MODEL_MATRIX * vec4(normalize(vec3(slope.x, 1.0, slope.y)), 0.0)).xyz);
		vec3 n_view = normalize((VIEW_MATRIX * vec4(n_world, 0.0)).xyz);
		float ndotv_raw = dot(n_view, VIEW);
		if (ndotv_raw < 0.08) {
			n_view = normalize(mix(n_view, VIEW, clamp((0.08 - ndotv_raw) * 2.0, 0.0, 0.85)));
		}
		NORMAL = n_view;
		float ndotv = clamp(dot(NORMAL, VIEW), 0.12, 1.0);
		float fresnel = 0.02 + 0.58 * pow(1.0 - ndotv, 5.0);

		// Depth-safe screen refraction so objects above the water surface are never smeared onto the water.
		vec3 hit_view = VERTEX;
		vec2 refr_uv = SCREEN_UV;
		vec2 cand_uv = clamp(SCREEN_UV + slope * 0.018, vec2(0.002), vec2(0.998));
		float d_refr = textureLod(depth_tex, cand_uv, 0.0).r;
		vec4 view_refr_clip = INV_PROJECTION_MATRIX * vec4(cand_uv * 2.0 - 1.0, d_refr, 1.0);
		float behind_refr = hit_view.z - view_refr_clip.z / max(view_refr_clip.w, 1.0e-7);
		if (d_refr <= 1.0e-6 || behind_refr >= 0.0) {
			refr_uv = cand_uv;
		}
		vec3 bg = textureLod(screen_tex, refr_uv, 0.0).rgb;

		// Single Layer Water depth absorption from scene depth buffer (underwater tinting + floor depth).
		float raw_depth = textureLod(depth_tex, SCREEN_UV, 0.0).r;
		float opt_thickness = max(sw_rest_depth * 2.0, 1.0);
		if (raw_depth > 1.0e-6) {
			vec4 bg_clip = INV_PROJECTION_MATRIX * vec4(SCREEN_UV * 2.0 - 1.0, raw_depth, 1.0);
			vec3 bg_view = bg_clip.xyz / max(bg_clip.w, 1.0e-7);
			opt_thickness = clamp(max(hit_view.z - bg_view.z, 0.0), 0.0, 8.0);
		}
		vec3 sigma_a = max(sw_absorption, vec3(0.0));
		vec3 sigma_s = max(sw_scattering, vec3(0.0));
		vec3 sigma_t = sigma_a + sigma_s;
		vec3 transmit = exp(-opt_thickness * sigma_t);
		vec3 water_body = bg * transmit;
		vec3 scatter_tint = sw_base_color * (vec3(1.0) - transmit) * 0.12;
		vec3 sky_refl = vec3(0.10, 0.24, 0.42) * fresnel * 0.22;
		float foam = smoothstep(0.28, 0.88, sw.a) * 0.45;

		ALBEDO = mix(sw_base_color * sw_opacity, foam_color * 0.65, foam);
		EMISSION = (1.0 - foam) * (1.0 - sw_opacity * 0.5) * ((1.0 - fresnel * 0.35) * water_body + scatter_tint + sky_refl + vec3(0.08, 0.18, 0.28) * curv);
		ROUGHNESS = mix(0.04, 0.42, foam);
		SPECULAR = mix(0.32, 0.22, foam);
		METALLIC = 0.0;
		ALPHA = 1.0;
	} else {
		vec2 suv = vec2(UV.x, 1.0 - UV.y);
		vec4 fl = textureLod(sim_tex, suv, 0.0);
		float a = fl.r;
		float fw = max(fwidth(a) * 1.35, 0.04);
		float iso = smoothstep(0.28 - fw, 0.28 + fw, a);
		float foam = smoothstep(0.72, 1.35, fl.a) * 0.45;
		float ax = textureLod(sim_tex, suv + vec2(texel.x * 2.0, 0.0), 0.0).r - textureLod(sim_tex, suv - vec2(texel.x * 2.0, 0.0), 0.0).r;
		float ay = textureLod(sim_tex, suv + vec2(0.0, texel.y * 2.0), 0.0).r - textureLod(sim_tex, suv - vec2(0.0, texel.y * 2.0), 0.0).r;
		vec2 n2 = vec2(-ax, ay);
		vec3 n_world = normalize((MODEL_MATRIX * vec4(normalize(vec3(n2.x * 3.0, n2.y * 3.0, 1.0)), 0.0)).xyz);
		NORMAL = normalize((VIEW_MATRIX * vec4(n_world, 0.0)).xyz);
		float rim = smoothstep(0.08, 0.42, length(n2)) * iso;

		float border = float(UV.x < 0.008 || UV.x > 0.992 || UV.y < 0.010 || UV.y > 0.990);
		if (iso < 0.01 && border < 0.5) {
			discard;
		} else if (border > 0.5 && iso < 0.1) {
			ALBEDO = vec3(0.28, 0.46, 0.64);
			EMISSION = vec3(0.10, 0.18, 0.28);
			ALPHA = 0.55;
		} else {
			vec2 refr_uv = clamp(SCREEN_UV + n2 * 0.05, vec2(0.002), vec2(0.998));
			vec3 bg = textureLod(screen_tex, refr_uv, 0.0).rgb;
			float depth_t = clamp(1.0 - suv.y * 1.15, 0.0, 1.0);
			vec3 body_col = mix(vec3(0.08, 0.54, 0.84), vec3(0.02, 0.20, 0.48), depth_t * 0.82);
			vec3 refr_water = mix(bg * vec3(0.38, 0.78, 0.94), body_col, 0.48) + vec3(0.35, 0.72, 0.92) * (rim * 0.35);
			refr_water = mix(refr_water, foam_color, foam * iso);

			ALBEDO = mix(body_col * 0.15, foam_color * 0.65, foam);
			EMISSION = refr_water * 0.85;
			ROUGHNESS = mix(0.025, 0.42, foam);
			SPECULAR = 0.36;
			ALPHA = clamp(iso * 0.95 + border * 0.35, 0.12, 0.98);
		}
	}
}
