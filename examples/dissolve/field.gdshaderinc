// Seconds, loop duration, initial phase and palette. Shared by the mesh and its Angara particles.
instance uniform vec4 playback = vec4(0.0, 6.8, 0.26, 0.0);

// A ring and a sphere share a burn lookup in spherical coordinates.
instance uniform bool ring_shape = false;
const float RING_MAJOR = 0.50;
const float RING_TUBE = 0.22;

vec3 field_direction(vec3 point) {
	if (!ring_shape) return normalize(point);
	vec2 radial = normalize(point.xz);
	float latitude = 0.5 * atan(point.y, length(point.xz) - RING_MAJOR);
	return vec3(radial.x*cos(latitude), sin(latitude), radial.y*cos(latitude));
}

vec3 ring_point(vec3 direction) {
	float angle = 2.0 * asin(clamp(direction.y, -1.0, 1.0));
	vec2 radial = normalize(direction.xz);
	float radius = RING_MAJOR + RING_TUBE*cos(angle);
	return vec3(radial.x*radius, RING_TUBE*sin(angle), radial.y*radius);
}

float front(float seconds, vec4 run) {
	float phase = fract(seconds / run.y + run.z);
	// Light, consume, leave a short afterglow, then reform.
	float t = smoothstep(0.07, 0.54, phase) * (1.0 - smoothstep(0.57, 0.96, phase));
	if (run.w < 0.5 || (run.w > 2.5 && run.w < 3.5)) {
		// Organic masks contain most of their surface near the median. Linger there as the remaining islands break away.
		float d = t * 2.0 - 1.0;
		return 0.41 + 0.27 * d + 0.27 * d * d * d + 0.07 * max(d, 0.0);
	}
	return mix(-0.105, 1.065, t);
}

vec3 fringe_color(int style) {
	if (style == 1) return vec3(0.20, 0.001, 0.91);
	if (style == 2) return vec3(0.003, 0.57, 0.82);
	if (style == 3) return vec3(0.58, 1.0, 0.008);
	if (style == 4) return vec3(1.0, 0.17, 0.002);
	return vec3(1.0, 0.082, 0.002);
}

vec3 hot_color(int style) {
	if (style == 1) return vec3(0.53, 0.047, 1.0);
	if (style == 2) return vec3(0.38, 1.0, 0.92);
	if (style == 3) return vec3(0.92, 1.0, 0.018);
	if (style == 4) return vec3(1.0, 0.53, 0.014);
	return vec3(1.0, 0.50, 0.044);
}

// RGBA are islands, opposed sectors, polar caps and diagonal sweep. The particle
// lookup indexes these same maps at the sampled triangle positions in the bind pose.
float field_channel(vec4 fields, int style) {
	if (style == 1) return fields.g;
	if (style == 2) return fields.a;
	if (style == 4) return fields.b;
	return fields.r;
}

