shader_type spatial;
render_mode unshaded, cull_disabled, blend_mix, depth_draw_never;

uniform vec4 ground_color : source_color = vec4(0.055, 0.065, 0.085, 1.0);
uniform vec4 minor_color : source_color = vec4(0.14, 0.17, 0.22, 1.0);
uniform vec4 major_color : source_color = vec4(0.24, 0.28, 0.36, 1.0);

varying vec3 world_position;

void vertex() {
	world_position = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
}

float grid_line(vec2 coord, float scale) {
	vec2 p = coord / scale;
	vec2 deriv = max(fwidth(p), vec2(0.0001));
	vec2 line = abs(fract(p - 0.5) - 0.5) / deriv;
	return 1.0 - clamp(min(line.x, line.y), 0.0, 1.0);
}

void fragment() {
	float minor = grid_line(world_position.xz, 0.5);
	float major = grid_line(world_position.xz, 2.0);
	float dist = length(world_position.xz);
	float fade = 1.0 - smoothstep(4.5, 9.5, dist);

	vec3 col = mix(ground_color.rgb, minor_color.rgb, minor * 0.45 * fade);
	col = mix(col, major_color.rgb, major * 0.72 * fade);

	// Subtle center X / Z axis accent lines on the floor plane
	float fw_z = max(fwidth(world_position.z), 0.001);
	float fw_x = max(fwidth(world_position.x), 0.001);
	float x_axis = 1.0 - clamp(abs(world_position.z) / (fw_z * 1.4), 0.0, 1.0);
	float z_axis = 1.0 - clamp(abs(world_position.x) / (fw_x * 1.4), 0.0, 1.0);
	col = mix(col, vec3(0.75, 0.28, 0.28), x_axis * 0.14 * fade);
	col = mix(col, vec3(0.26, 0.52, 0.85), z_axis * 0.14 * fade);

	ALBEDO = col;
	ALPHA = fade;
}
