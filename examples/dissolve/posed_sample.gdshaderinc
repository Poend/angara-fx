// RGB stores the local position. Alpha stores the two bytes of an octahedral unit normal.
vec4 surface_sample(sampler2D atlas, int index, int frame) {
	return texelFetch(atlas, ivec2(index % 4096, frame * 2 + index / 4096), 0);
}
vec3 surface_point(vec4 sample_value) {
	return vec3(-1.0, -0.8, -1.0) + sample_value.rgb * vec3(2.0, 2.9, 2.0);
}
vec3 surface_normal(vec4 sample_value) {
	uint packed_normal = uint(round(sample_value.a * 65535.0));
	vec2 xy = vec2(float(packed_normal & 255u), float(packed_normal >> 8u)) * (2.0 / 255.0) - 1.0;
	vec3 n = vec3(xy, 1.0 - abs(xy.x) - abs(xy.y));
	if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(n.xy, vec2(0.0)));
	return normalize(n);
}
void animated_surface(sampler2D atlas, int index, int first_frame, int count, float frame,
		float frames_per_second, out vec3 point, out vec3 normal, out vec3 velocity) {
	int lo = int(floor(frame)) % count;
	vec4 a = surface_sample(atlas, index, first_frame + lo);
	vec4 b = surface_sample(atlas, index, first_frame + (lo + 1) % count);
	point = mix(surface_point(a), surface_point(b), fract(frame));
	normal = normalize(mix(surface_normal(a), surface_normal(b), fract(frame)));
	velocity = (surface_point(b) - surface_point(a)) * frames_per_second;
}
