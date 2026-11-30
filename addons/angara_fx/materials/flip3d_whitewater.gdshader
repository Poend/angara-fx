shader_type spatial;
render_mode cull_disabled, blend_mix, depth_draw_never, specular_schlick_ggx;

uniform sampler2D particle_data : filter_nearest, repeat_disable;
uniform int tex_width = 256;
uniform vec3 spray_color = vec3(0.90, 0.96, 1.0);
uniform vec3 foam_color = vec3(0.86, 0.94, 0.98);
uniform vec3 bubble_color = vec3(0.72, 0.88, 0.96);
uniform float spray_opacity : hint_range(0.0, 2.0) = 1.05;
uniform float foam_opacity : hint_range(0.0, 2.0) = 0.58;
uniform float bubble_opacity : hint_range(0.0, 2.0) = 0.35;
uniform float base_sprite_size = 0.032;
uniform float fade_power = 1.15;

varying vec4 v_info; // x=state (0=spray,1=foam,2=bubble), y=rel_age, z=seed, w=opacity_scale

float hash21(vec2 p) {
	p = fract(p * vec2(123.34, 456.21));
	p += dot(p, p + 45.32);
	return fract(p.x * p.y);
}

float noise2(vec2 p) {
	vec2 i = floor(p);
	vec2 f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	float a = hash21(i);
	float b = hash21(i + vec2(1.0, 0.0));
	float c = hash21(i + vec2(0.0, 1.0));
	float d = hash21(i + vec2(1.0, 1.0));
	return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

void vertex() {
	int idx = INSTANCE_ID;
	int px = idx % max(tex_width, 1);
	int py = (idx / max(tex_width, 1)) * 2;
	vec4 d0 = texelFetch(particle_data, ivec2(px, py), 0);
	vec4 d1 = texelFetch(particle_data, ivec2(px, py + 1), 0);

	float packed_state = d0.w;
	float rel_age = d1.w;
	if (packed_state <= 0.0 || rel_age >= 1.0) {
		VERTEX = vec3(0.0);
		v_info = vec4(0.0, 1.0, 0.0, 0.0);
	} else {
		// packed_state = (state + 1.0) * 10.0 + size_mult (state in 0..2, size_mult in 0.2..4.0)
		float st_idx = floor(packed_state * 0.1) - 1.0;
		float size_mult = max(packed_state - (st_idx + 1.0) * 10.0, 0.15);
		float seed = fract(sin(float(idx) * 12.9898 + 78.233) * 43758.5453);

		float layer_op = (st_idx < 0.5) ? spray_opacity : ((st_idx < 1.5) ? foam_opacity : bubble_opacity);
		if (layer_op <= 1.0e-4) {
			VERTEX = vec3(0.0);
			v_info = vec4(st_idx, 1.0, seed, 0.0);
		} else {
			vec3 pos_local = d0.xyz;
			vec3 vel_local = d1.xyz;
			float spd = length(vel_local);

			// Size profile: spray droplets are crisp, foam expands gently across surface wake.
			float age_scale = (st_idx < 0.5)
				? mix(1.08, 0.72, rel_age)
				: ((st_idx < 1.5) ? mix(0.88, 1.22, rel_age) : mix(0.45, 0.60, rel_age));
			float r = base_sprite_size * size_mult * age_scale;

			// Camera-facing billboard axes in local space (MODEL_MATRIX transforms local -> world).
			mat4 inv_model = inverse(MODEL_MATRIX);
			vec3 cam_right = normalize((inv_model * vec4(INV_VIEW_MATRIX[0].xyz, 0.0)).xyz);
			vec3 cam_up = normalize((inv_model * vec4(INV_VIEW_MATRIX[1].xyz, 0.0)).xyz);
			vec3 cam_fwd = normalize((inv_model * vec4(INV_VIEW_MATRIX[2].xyz, 0.0)).xyz);

			vec2 q = VERTEX.xy;
			if (st_idx < 0.5 && spd > 0.35) {
				// Velocity-aligned stretch for ballistic spray droplets.
				vec3 v_proj = vel_local - cam_fwd * dot(vel_local, cam_fwd);
				float vp_len = length(v_proj);
				if (vp_len > 0.15) {
					vec3 axis_u = v_proj / vp_len;
					vec3 axis_r = normalize(cross(axis_u, cam_fwd));
					float stretch = clamp(1.0 + spd * 0.08, 1.0, 1.45);
					VERTEX = pos_local + axis_r * (q.x * r * 0.88) + axis_u * (q.y * r * stretch);
				} else {
					VERTEX = pos_local + (cam_right * q.x + cam_up * q.y) * r;
				}
			} else {
				// Random in-plane rotation for organic foam/bubble breakup.
				float ang = seed * 6.2831853;
				float ca = cos(ang);
				float sa = sin(ang);
				vec2 qr = vec2(q.x * ca - q.y * sa, q.x * sa + q.y * ca);
				// Pull surface foam slightly toward camera so sloped SDF depth never slices the billboard.
				float z_bias = (st_idx < 1.5) ? (r * 0.90) : 0.0;
				VERTEX = pos_local + (cam_right * qr.x + cam_up * qr.y) * r + cam_fwd * z_bias;
			}
			NORMAL = cam_fwd;
			v_info = vec4(st_idx, rel_age, seed, layer_op);
		}
	}
}

void fragment() {
	if (v_info.w <= 1.0e-4 || v_info.y >= 1.0) {
		discard;
	}
	float st_idx = v_info.x;
	float rel_age = clamp(v_info.y, 0.0, 1.0);
	float seed = v_info.z;

	vec2 centered = UV - vec2(0.5);
	float dist = length(centered) * 2.0;
	if (dist > 1.0) {
		discard;
	}

	// Soft radial mask + organic noise breakup matching UE WhitewaterMaterial alpha profile.
	float n = noise2(UV * 3.8 + vec2(seed * 17.3, seed * 31.7));
	float n2 = noise2(UV * 7.6 - vec2(seed * 9.1, rel_age * 1.5));
	float fbm = 0.65 * n + 0.35 * n2;

	float radial = (st_idx < 0.5)
		? smoothstep(1.0, 0.18, dist)
		: smoothstep(1.0, 0.08, dist);
	float breakup = (st_idx < 0.5)
		? mix(0.65, 1.15, fbm)
		: smoothstep(0.18 + rel_age * 0.35, 0.88, fbm);

	float fade_in = smoothstep(0.0, 0.08, rel_age);
	float fade_out = pow(max(1.0 - rel_age, 0.0), fade_power);
	float state_gain = (st_idx < 0.5) ? 0.21 : ((st_idx < 1.5) ? 0.205 : 0.16);
	float alpha = clamp(radial * breakup * fade_in * fade_out * v_info.w * state_gain, 0.0, 1.0);
	if (alpha < 0.025) {
		discard;
	}

	vec3 col = (st_idx < 0.5) ? spray_color : ((st_idx < 1.5) ? foam_color : bubble_color);
	ALBEDO = col;
	ROUGHNESS = (st_idx < 0.5) ? 0.12 : 0.38;
	SPECULAR = (st_idx < 0.5) ? 0.45 : 0.18;
	METALLIC = 0.0;
	ALPHA = alpha;
}
