shader_type spatial;
render_mode cull_front, depth_draw_never, depth_test_disabled, blend_mix, ambient_light_disabled, specular_disabled;

uniform sampler3D sim_rt : filter_linear, repeat_disable;
uniform sampler3D density_occupancy : filter_nearest, repeat_disable;
uniform sampler3D inscattering_rt : filter_linear, repeat_disable;
uniform sampler3D color_rt : filter_linear, repeat_disable;
uniform sampler2D scene_depth : hint_depth_texture, repeat_disable, filter_nearest;
uniform vec3 box_size;
uniform vec4 smoke_color : source_color = vec4(1.0);
uniform float density_gain = 1.0;
uniform vec2 density_range = vec2(0.0, 1.0);
uniform float step_factor = 1.0;
uniform float shadow_step_factor = 2.0;
uniform bool use_color_grid = false;
uniform int temperature_mode = 0;
uniform float temperature_gain = 1.0;
uniform float temperature_opacity_gain = 1.0;
uniform vec2 temperature_range = vec2(0.0, 1.0);
uniform vec4 fire_color : source_color = vec4(1.0, 0.55, 0.15, 1.0);

vec3 blackbody_rgb(float t) {
	float x = clamp(t, 0.0, 2.5);
	vec3 c0 = vec3(0.42, 0.03, 0.004);
	vec3 c1 = vec3(1.18, 0.24, 0.015);
	vec3 c2 = vec3(1.55, 0.58, 0.07);
	vec3 c3 = vec3(1.95, 1.25, 0.34);
	if (x < 0.35) {
		return mix(vec3(0.0), c0, x / 0.35);
	}
	if (x < 0.75) {
		return mix(c0, c1, (x - 0.35) / 0.40);
	}
	if (x < 1.35) {
		return mix(c1, c2, (x - 0.75) / 0.60);
	}
	return mix(c2, c3, clamp((x - 1.35) / 1.15, 0.0, 1.0));
}
varying vec3 local_pos;
varying mat4 world_to_local;
varying mat3 view_to_local_direction;
varying mat4 local_to_view;
varying vec3 scattering_position;
varying float scattering_gain;
varying flat vec3 occupied_low;
varying flat vec3 occupied_high;

vec3 to_uvw(vec3 p) {
	vec3 unit = p / box_size;
	return vec3(-unit.z, unit.x, unit.y) + 0.5;
}

float extinction(vec3 p) {
	float raw = textureLod(sim_rt, to_uvw(p), 0.0).r;
	return density_gain * clamp((raw - density_range.x) / max(0.00001, density_range.y - density_range.x), 0.0, 1.0);
}

void vertex() {
	ivec3 dims = textureSize(sim_rt, 0);
	ivec3 bricks = (dims + 7) / 8;
	vec3 occupied_low_base = -0.5 * box_size;
	vec3 occupied_high_base = 0.5 * box_size;
	occupied_low = occupied_low_base;
	occupied_high = occupied_high_base;
	bool skip_occ_bounds = (temperature_mode > 0 && density_gain <= 0.001);
	bool has_bounds = !skip_occ_bounds && density_range.x >= 0.0 && all(equal(textureSize(density_occupancy, 0), bricks + ivec3(2,0,0)));
	if (has_bounds) {
		vec3 low = texelFetch(density_occupancy, ivec3(bricks.x,0,0), 0).xyz * 8.0 / vec3(dims);
		vec3 high = min(vec3(1.0), texelFetch(density_occupancy, ivec3(bricks.x+1,0,0), 0).xyz * 8.0 / vec3(dims));
		occupied_low = (vec3(low.y,low.z,1.0-high.x) - 0.5) * box_size;
		occupied_high = (vec3(high.y,high.z,1.0-low.x) - 0.5) * box_size;
		VERTEX = any(lessThanEqual(high, low)) ? vec3(0.0) :
				mix(occupied_low,occupied_high,step(vec3(0.0),VERTEX));
	}
	local_pos = VERTEX;
	world_to_local = inverse(MODEL_MATRIX);
	view_to_local_direction = mat3(inverse(MODELVIEW_MATRIX));
	local_to_view = MODELVIEW_MATRIX;
}

void fragment() {
	vec3 origin = (world_to_local * vec4(CAMERA_POSITION_WORLD, 1.0)).xyz;
	vec3 ray = normalize(local_pos - origin);
	if (PROJECTION_MATRIX[3][3] > 0.5) {
		vec3 back_view = (local_to_view * vec4(local_pos,1.0)).xyz;
		origin = (world_to_local * INV_VIEW_MATRIX * vec4(back_view.xy,0.0,1.0)).xyz;
		ray = normalize(view_to_local_direction * vec3(0.0,0.0,-1.0));
	}
	vec3 inv_ray = mix(vec3(-1.0), vec3(1.0), greaterThanEqual(ray, vec3(0.0))) / max(abs(ray), vec3(0.000001));
	vec3 a = (-0.5 * box_size - origin) * inv_ray;
	vec3 b = (0.5 * box_size - origin) * inv_ray;
	vec3 entry = min(a, b);
	float t = max(0.0, max(entry.x, max(entry.y, entry.z)));
	vec3 exit_distance = max(a, b);
	float end_t = min(exit_distance.x, min(exit_distance.y, exit_distance.z));
	float depth = textureLod(scene_depth, SCREEN_UV, 0.0).r;
	vec4 view = INV_PROJECTION_MATRIX * vec4(SCREEN_UV * 2.0 - 1.0, mix(CLIP_SPACE_FAR, 1.0, depth), 1.0);
	vec3 opaque = (world_to_local * INV_VIEW_MATRIX * vec4(view.xyz / view.w, 1.0)).xyz;
	end_t = min(end_t, dot(opaque - origin, ray));
	if (end_t <= t) { discard; }

	// Clip ray to occupied AABB before computing step count so high-res step_factor isn't clamped across empty air.
	vec3 oa = (occupied_low - origin) * inv_ray;
	vec3 ob = (occupied_high - origin) * inv_ray;
	vec3 occupied_entry = min(oa, ob);
	vec3 occupied_exit = max(oa, ob);
	float occ_t0 = max(t, max(occupied_entry.x, max(occupied_entry.y, occupied_entry.z)));
	float occ_t1 = min(end_t, min(occupied_exit.x, min(occupied_exit.y, occupied_exit.z)));
	if (occ_t1 <= occ_t0) { discard; }

	ivec3 dims = textureSize(sim_rt, 0);
	vec3 cell = box_size / max(vec3(dims.yzx), vec3(1.0));
	float step_m = max(min(cell.x, min(cell.y, cell.z)) * max(step_factor, 0.01), (occ_t1 - occ_t0) / 512.0);
	float stop_t = min(occ_t1, length(local_pos - origin) + step_m);
	t = occ_t0;
	// Interleaved gradient noise breaks wood-grain slice contouring along grazing density gradients.
	float ign = fract(52.9829189 * fract(dot(FRAGCOORD.xy, vec2(0.06711056, 0.00583715))));
	t += (ign - 0.5) * min(step_m, (stop_t - t) * 0.5);
	t = clamp(t, occ_t0, stop_t);
	if (t >= stop_t) { discard; }

	float transmittance = 1.0;
	float weighted_distance = 0.0;
	float scattering = 0.0;
	vec3 inscatter_accum = vec3(0.0);
	vec3 fire_accum = vec3(0.0);
	bool has_inscattering = all(greaterThanEqual(textureSize(inscattering_rt, 0), ivec3(8)));
	bool has_color = use_color_grid && all(greaterThanEqual(textureSize(color_rt, 0), ivec3(2)));
	bool pure_fire_volume = (temperature_mode > 0 && density_gain <= 0.001);

	ivec3 brick_dims = (dims + 7) / 8;
	ivec3 stored = textureSize(density_occupancy, 0);
	bool has_bricks = !pure_fire_volume && density_range.x >= 0.0 && (all(equal(stored, brick_dims)) || all(equal(stored, brick_dims + ivec3(2, 0, 0))));
	vec3 grid_origin = (vec3(-origin.z, origin.x, origin.y) / box_size.zxy + 0.5) * vec3(dims);
	vec3 grid_dir = vec3(-ray.z, ray.x, ray.y) / box_size.zxy * vec3(dims);
	vec3 inv_grid_speed = 1.0 / max(abs(grid_dir), vec3(0.000001));
	float brick_exit = t;

	for (int iter = 0; iter < 640; iter++) {
		if (t >= stop_t || transmittance < 0.005) { break; }
		float ds = min(step_m, stop_t - t);
		float mid = t + ds * 0.5;
		if (has_bricks && mid >= brick_exit) {
			vec3 cell_pos = grid_origin + mid * grid_dir;
			ivec3 brick = clamp(ivec3(floor(cell_pos / 8.0)), ivec3(0), brick_dims - 1);
			vec3 edge = (vec3(brick) + step(vec3(0.0), grid_dir)) * 8.0;
			vec3 dist = mix(vec3(1e20), abs(edge - cell_pos) * inv_grid_speed, greaterThan(abs(grid_dir), vec3(0.000001)));
			brick_exit = mid + min(dist.x, min(dist.y, dist.z));
			if (texelFetch(density_occupancy, brick, 0).r == 0.0) {
				float skip_steps = max(1.0, floor((brick_exit - t) / step_m));
				t += skip_steps * step_m;
				continue;
			}
		}
		vec3 sample_p = origin + ray * mid;
		vec3 uvw = to_uvw(sample_p);
		vec4 sim_s = textureLod(sim_rt, uvw, 0.0);
		float raw_d = sim_s.r;
		float raw_t = sim_s.b;
		float ext = density_gain * clamp((raw_d - density_range.x) / max(0.00001, density_range.y - density_range.x), 0.0, 1.0);
		float temp_n = 0.0;
		float ext_t = 0.0;
		if (temperature_mode > 0) {
			temp_n = clamp((raw_t - temperature_range.x) / max(0.00001, temperature_range.y - temperature_range.x), 0.0, 2.2);
			ext_t = temperature_opacity_gain * clamp(temp_n * 0.55, 0.0, 1.0) * 0.085;
		}
		float total_ext = ext + ext_t;
		float optical_depth = total_ext * ds * 100.0;
		float weight = transmittance * (ext * ds * 100.0);
		vec3 tint = has_color ? max(textureLod(color_rt, uvw, 0.0).rgb, vec3(0.05)) : vec3(1.0);
		if (has_inscattering) {
			inscatter_accum += weight * textureLod(inscattering_rt, uvw, 0.0).rgb * tint;
		} else {
			scattering += weight;
			weighted_distance += weight * mid;
		}
		if (temperature_mode > 0 && temp_n > 0.002) {
			float f_pow = pow(temp_n, 1.35);
			fire_accum += transmittance * f_pow * temperature_gain * blackbody_rgb(temp_n) * fire_color.rgb * ds * 1.45;
		}
		transmittance *= exp(-optical_depth);
		t += ds;
	}
	ALPHA = 1.0 - transmittance;
	if (ALPHA < 0.00001) { discard; }
	vec3 fire_mapped = fire_accum / (vec3(1.0) + fire_accum * 0.42);
	if (has_inscattering) {
		ALBEDO = vec3(0.0);
		// Godot blend_mix premultiplies total fragment output by ALPHA during hardware blend; divide out ALPHA here so EMISSION preserves exact linear radiance.
		EMISSION = (inscatter_accum * smoke_color.rgb + fire_mapped) / max(ALPHA, 0.00001);
		scattering_gain = 0.0;
		scattering_position = origin + ray * 0.5 * (occ_t0 + occ_t1);
	} else {
		ALBEDO = smoke_color.rgb;
		EMISSION = fire_mapped / max(ALPHA, 0.00001);
		scattering_gain = scattering / ALPHA;
		scattering_position = origin + ray * weighted_distance / max(scattering, 0.00001);
	}
	LIGHT_VERTEX = (local_to_view * vec4(scattering_position, 1.0)).xyz;
}

void light() {
	if (!all(greaterThanEqual(textureSize(inscattering_rt, 0), ivec3(8)))) {
		float transmittance = 1.0;
		if (LIGHT_IS_DIRECTIONAL) {
			vec3 dir = normalize(view_to_local_direction * LIGHT);
			bvec3 positive = greaterThanEqual(dir, vec3(0.0));
			vec3 inverse_speed = 1.0 / max(abs(dir), vec3(0.000001));
			vec3 edge = mix(-0.5 * box_size, 0.5 * box_size, positive);
			vec3 distances = abs(edge - scattering_position) * inverse_speed;
			float length_m = min(distances.x, min(distances.y, distances.z));
			vec3 occupied_exit = abs(mix(occupied_low, occupied_high, positive) - scattering_position) * inverse_speed;
			float last_sample = min(occupied_exit.x, min(occupied_exit.y, occupied_exit.z));
			vec3 cell = box_size / vec3(textureSize(sim_rt, 0).yzx);
			float step_m = max(min(cell.x, min(cell.y, cell.z)) * max(shadow_step_factor, 0.01), length_m / 128.0);
			float optical_depth = 0.0;
			for (int i = 0; i < 128; i++) {
				float t = float(i) * step_m;
				if (t >= last_sample || optical_depth > 4.60517019) { break; }
				float ds = min(step_m, length_m - t);
				optical_depth += extinction(scattering_position + dir * (t + ds * 0.5)) * ds * 100.0;
			}
			transmittance = exp(-optical_depth);
		}
		DIFFUSE_LIGHT += scattering_gain * transmittance * LIGHT_COLOR * ATTENUATION / (4.0 * PI);
	}
}
