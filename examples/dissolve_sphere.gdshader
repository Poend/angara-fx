shader_type spatial;
render_mode cull_disabled;

uniform sampler2D dissolve_noise : repeat_enable, filter_linear;
uniform sampler2D water_normal : repeat_enable, filter_linear_mipmap;
uniform sampler2D hex_tex : repeat_enable, filter_linear_mipmap;

uniform float alpha_val : hint_range(0.0, 1.0) = 0.30;
uniform float time_override = -1.0;
uniform vec3 base_color = vec3(0.03, 0.035, 0.045);
uniform vec3 edge_color = vec3(1.0, 0.187685, 0.0);
uniform float edge_power = 25.0;
uniform float edge_boost = 100000.0;
uniform float clip_threshold = 0.3333;

void fragment() {
	float t = (time_override >= 0.0) ? time_override : TIME;
	float noise_r = texture(dissolve_noise, UV).r;
	float mask = clamp(noise_r - (alpha_val * 2.0 - 1.0), 0.0, 1.0);

	float edge = pow(max(1.0 - mask, 0.0), edge_power) * edge_boost;
	vec2 distort = texture(water_normal, UV * 5.0 + vec2(0.0, 0.1) * t).rg * 0.1;
	float hex = texture(hex_tex, (UV + distort) * 20.0).g;

	ALBEDO = base_color;
	ROUGHNESS = 0.36;
	METALLIC = 0.08;
	EMISSION = edge_color * min(edge, 64.0) * (1.0 + hex * 1.4);
	ALPHA = mask;
	ALPHA_SCISSOR_THRESHOLD = clip_threshold;
}
