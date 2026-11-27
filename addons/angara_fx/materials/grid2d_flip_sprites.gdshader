shader_type spatial;
render_mode blend_mix, depth_draw_never, cull_disabled, unshaded;

uniform sampler2D pos_tex : filter_nearest, repeat_disable;
uniform vec2 world_wh = vec2(10.24, 5.12);
uniform vec3 sprite_color = vec3(0.015, 0.33, 1.0);
uniform float sprite_opacity : hint_range(0.01, 1.0) = 0.34;
uniform int active_count = 0;

void vertex() {
	if (INSTANCE_ID >= active_count) {
		VERTEX = vec3(0.0);
	} else {
		ivec2 tc = ivec2(INSTANCE_ID & 511, INSTANCE_ID >> 9);
		vec4 p = texelFetch(pos_tex, tc, 0);
		if (p.x < 0.0) {
			VERTEX = vec3(0.0);
		} else {
			vec3 center = vec3(p.x - world_wh.x * 0.5, p.y, 0.0);
			VERTEX += center;
		}
	}
}

void fragment() {
	vec2 d = UV * 2.0 - 1.0;
	float r2 = dot(d, d);
	if (r2 > 1.0) {
		discard;
	}
	// Exact UE 2DFlipMaterial_Inst SphereRenderMask.r * 0.25
	float sphere_mask = sqrt(max(0.0, 1.0 - r2));
	ALBEDO = sprite_color;
	ALPHA = clamp(sphere_mask * sprite_opacity, 0.0, 1.0);
}
