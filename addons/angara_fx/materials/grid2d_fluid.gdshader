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
uniform vec3 sw_absorption = vec3(1.5625, 0.7071, 0.22);
uniform vec3 sw_scattering = vec3(0.0, 0.0, 0.0);
uniform vec3 sw_base_color : source_color = vec3(0.099126, 0.407956, 0.697917);
uniform float sw_opacity : hint_range(0.0, 1.0) = 0.14;
uniform float sw_rest_depth = 0.5;
uniform bool show_container_border = false;
uniform bool use_sprite_renderer = false;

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
		vec2 nxy = clamp(sw.rg * 2.0 - 1.0, vec2(-0.92), vec2(0.92));
		float nz = sqrt(max(0.06, 1.0 - dot(nxy, nxy)));
		vec2 slope = nxy / max(nz, 0.25);
		vec3 n_world = normalize((MODEL_MATRIX * vec4(normalize(vec3(nxy.x, nz, nxy.y)), 0.0)).xyz);
		vec3 n_view = normalize((VIEW_MATRIX * vec4(n_world, 0.0)).xyz);
		float ndotv_raw = dot(n_view, VIEW);
		if (ndotv_raw < 0.10) {
			n_view = normalize(mix(n_view, VIEW, clamp((0.10 - ndotv_raw) * 2.0, 0.0, 0.85)));
		}
		NORMAL = n_view;
		float ndotv = clamp(dot(NORMAL, VIEW), 0.14, 1.0);
		float fresnel = 0.02 + 0.58 * pow(1.0 - ndotv, 5.0);

		// Depth-safe screen refraction: prevent refraction from jumping across submerged object silhouettes
		// (eliminates bright halo rim around submerged sphere) and keep quiet-water refraction subtle like UE.
		vec3 hit_view = VERTEX;
		float raw_depth = textureLod(depth_tex, SCREEN_UV, 0.0).r;
		vec2 refr_uv = SCREEN_UV;
		float nlen = length(nxy);
		// UE WaterMaterialSimple_Inst does not apply screen-space UV refraction across background checker seams
		// on gentle waves; keep refraction zero below strong wake slopes to eliminate false seam shifts.
		float refr_w = smoothstep(0.095, 0.25, nlen);
		vec2 cand_uv = clamp(SCREEN_UV + nxy * (0.004 * refr_w), vec2(0.002), vec2(0.998));
		float d_refr = textureLod(depth_tex, cand_uv, 0.0).r;
		vec4 view_refr_clip = INV_PROJECTION_MATRIX * vec4(cand_uv * 2.0 - 1.0, d_refr, 1.0);
		float behind_refr = hit_view.z - view_refr_clip.z / max(view_refr_clip.w, 1.0e-7);
		if ((d_refr <= 1.0e-6 || behind_refr >= 0.0) && abs(d_refr - raw_depth) < 0.008) {
			refr_uv = cand_uv;
			raw_depth = d_refr;
		}
		vec3 bg = textureLod(screen_tex, refr_uv, 0.0).rgb;

		// Single Layer Water depth absorption (UE WaterMaterialSimple_Inst: Absorption 1.56/0.71/0.22 m^-1)
		// plus subtle in-water body scatter that matches UE quiet-water contrast (0.077) and cyan-blue submerged tint.
		float opt_thickness = max(sw_rest_depth * 2.0, 1.0);
		if (raw_depth > 1.0e-6) {
			vec4 bg_clip = INV_PROJECTION_MATRIX * vec4(refr_uv * 2.0 - 1.0, raw_depth, 1.0);
			vec3 bg_view = bg_clip.xyz / max(bg_clip.w, 1.0e-7);
			opt_thickness = clamp(max(hit_view.z - bg_view.z, 0.0), 0.0, 8.0);
		}
		vec3 sigma_a = max(sw_absorption, vec3(0.0));
		vec3 sigma_s = max(sw_scattering, vec3(0.0));
		vec3 sigma_t = sigma_a + sigma_s;
		float shallow_tint = smoothstep(0.0, 0.06, opt_thickness) * (1.0 - smoothstep(0.45, 1.25, opt_thickness));
		float eff_depth = opt_thickness + 0.16 * shallow_tint;
		vec3 transmit = exp(-eff_depth * sigma_t);
		float slope_shade = 1.0 - clamp(max(nlen - 0.035, 0.0) * 0.19, 0.0, 0.26);
		vec3 water_body = bg * transmit * slope_shade;
		// Surface/body in-scattering matches UE Water Color * Opacity over dark & light tiles + submerged sphere.
		vec3 body_scatter = vec3(0.009, 0.048, 0.102) * (1.0 - exp(-eff_depth * 1.7)) + vec3(0.006, 0.022, 0.024) * shallow_tint;

		ALBEDO = sw_base_color * (sw_opacity * 0.45);
		EMISSION = (1.0 - sw_opacity * 0.45) * ((1.0 - fresnel * 0.35) * water_body + body_scatter * slope_shade);
		ROUGHNESS = 0.08;
		SPECULAR = 0.22;
		METALLIC = 0.0;
		ALPHA = 1.0;
	} else {
		if (use_sprite_renderer) {
			discard;
		}
		vec2 suv = vec2(UV.x, 1.0 - UV.y);
		vec4 fl = textureLod(sim_tex, suv, 0.0);
		float a = fl.r;
		float border = show_container_border ? float(UV.x < 0.006 || UV.x > 0.994 || UV.y < 0.008 || UV.y > 0.992) : 0.0;
		if (a < 0.035 && border < 0.5) {
			discard;
		} else if (border > 0.5 && a < 0.04) {
			ALBEDO = vec3(0.28, 0.46, 0.64);
			EMISSION = vec3(0.10, 0.18, 0.28);
			ALPHA = 0.45;
		} else {
			// Translucent particle-sprite shading: preserves sparse wall splashes and per-particle granularity.
			vec3 bg = textureLod(screen_tex, SCREEN_UV, 0.0).rgb;
			float grain = clamp(fl.a, 0.2, 2.2);
			// Fine particle sprite micro-texture driven by local grid coordinates + advected velocity phase
			vec2 cell_p = floor(suv * tex_sz * 1.5);
			float h_p = fract(sin(dot(cell_p, vec2(127.1, 311.7))) * 43758.5453);
			float sprite_var = mix(0.76, 1.24, h_p) * mix(0.85, 1.18, clamp(grain * 0.55, 0.0, 1.0));
			float dens = clamp(a * 1.15, 0.0, 1.0);
			vec3 flip_col = mix(vec3(0.10, 0.44, 0.86), vec3(0.05, 0.38, 0.90), dens) * vec3(0.95, 0.98, sprite_var);
			float coverage = clamp(smoothstep(0.03, 0.42, a) * mix(0.42, 0.84, dens) * mix(0.82, 1.12, h_p), 0.14, 0.92);
			vec3 blended = mix(bg, flip_col, coverage);

			ALBEDO = vec3(0.0);
			EMISSION = blended;
			ROUGHNESS = 0.25;
			SPECULAR = 0.15;
			METALLIC = 0.0;
			ALPHA = 1.0;
		}
	}
}
