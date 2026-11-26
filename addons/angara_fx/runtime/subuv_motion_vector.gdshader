shader_type spatial;
render_mode blend_mix, depth_draw_opaque, cull_disabled, unshaded;

uniform sampler2D albedo_texture : source_color, filter_linear_mipmap;
uniform sampler2D nb_motion_vector_texture : filter_linear_mipmap;
uniform vec2 nb_subimage_size = vec2(4.0, 4.0);
uniform bool nb_subimage_blend = true;
uniform float nb_motion_vector_strength : hint_range(0.0, 0.25) = 0.03;
uniform float emissive_boost : hint_range(0.0, 10.0) = 1.0;

varying float v_subimage;

void vertex() {
	v_subimage = INSTANCE_CUSTOM.x;
}

vec2 subuv_cell(vec2 uv, float frame, vec2 grid) {
	float total = max(grid.x * grid.y, 1.0);
	float f = mod(floor(frame), total);
	float col = mod(f, grid.x);
	float row = floor(f / grid.x);
	return (uv + vec2(col, row)) / grid;
}

void fragment() {
	vec2 grid = max(nb_subimage_size, vec2(1.0));
	float f0 = floor(v_subimage);
	float f1 = f0 + 1.0;
	float blend = nb_subimage_blend ? fract(v_subimage) : 0.0;

	vec2 uv0 = subuv_cell(UV, f0, grid);
	vec2 uv1 = subuv_cell(UV, f1, grid);

	if (nb_motion_vector_strength > 0.0001 && nb_subimage_blend) {
		vec2 mv0 = (texture(nb_motion_vector_texture, uv0).rg * 2.0 - 1.0) * nb_motion_vector_strength / grid;
		vec2 mv1 = (texture(nb_motion_vector_texture, uv1).rg * 2.0 - 1.0) * nb_motion_vector_strength / grid;
		uv0 -= mv0 * blend;
		uv1 += mv1 * (1.0 - blend);
	}

	vec4 c0 = texture(albedo_texture, uv0);
	vec4 c1 = nb_subimage_blend ? texture(albedo_texture, uv1) : c0;
	vec4 col = mix(c0, c1, blend) * COLOR;
	ALBEDO = col.rgb * emissive_boost;
	ALPHA = col.a;
}
