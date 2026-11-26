shader_type spatial;
render_mode blend_add, unshaded, depth_draw_never, cull_disabled;
#include "res://examples/dissolve/field.gdshaderinc"
void fragment() {
	vec2 q=(UV-0.5)*2.0;
	float r=dot(q, q*vec2(1.2,2.7));
	float edge=front(playback.x,playback);
	float active=smoothstep(0.05,0.34,edge)*(1.0-smoothstep(0.64,1.0,edge));
	ALBEDO=fringe_color(int(playback.w+0.5));
	ALPHA=0.13 * active * exp(-5.4*r) * (1.0-smoothstep(0.62,1.0,r));
}
