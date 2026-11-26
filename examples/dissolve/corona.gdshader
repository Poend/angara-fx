shader_type spatial;
render_mode unshaded, blend_add, cull_disabled, depth_draw_never;
#include "res://examples/dissolve/field.gdshaderinc"

uniform sampler2D fields : filter_linear, repeat_disable;
uniform sampler2D flow_noise : filter_linear_mipmap, repeat_enable;
instance uniform float shell_layer = 0.0;
varying vec3 direction;
varying float noise_at_vertex;

vec2 sphere_coords(vec3 p) {
	return vec2(0.5 + atan(p.x,p.z)/TAU, 0.5-asin(clamp(p.y,-1.0,1.0))/PI);
}

void vertex() {
	direction=field_direction(VERTEX);
	vec2 st=sphere_coords(direction);
	float clock=playback.x;
	// Sample the noise as a function of the surface normal so the two poles and longitude seam stay continuous.
	vec2 flow=vec2(direction.x+.43*direction.z, direction.y-.31*direction.z);
	float curl=textureLod(flow_noise,flow*0.58-vec2(.027,.065)*clock,0.0).r;
	float cells=textureLod(flow_noise,flow*1.85+curl*.19-vec2(.014,.08)*clock,0.0).g;
	float edge=front(clock,playback);
	float gap=field_channel(textureLod(fields,st,0.0),int(playback.w+0.5))-edge;
	float band=1.0-smoothstep(.025,.27,abs(gap+.045));
	noise_at_vertex=curl;
	float lift = (0.008+.012*shell_layer) + band*(.015+.075*shell_layer)*(.37+curl*.7+cells*.36);
	VERTEX += NORMAL*lift;
}

void fragment() {
	vec3 n=normalize(direction);
	int style=int(playback.w+0.5);
	float edge=front(playback.x,playback);
	float signed_gap=field_channel(textureLod(fields,sphere_coords(n),0.0),style)-edge;
	float last_glow=smoothstep(-.012,.065,edge)*(1.0-smoothstep(.89,1.05,edge));
	vec2 p=vec2(n.x+.43*n.z,n.y-.31*n.z);
	vec2 wind=vec2(.026,.085)*playback.x;
	vec3 curl=texture(flow_noise,p*.91-wind+0.20*shell_layer).rgb;
	vec2 fold=p*2.5 + curl.rg*.33-wind*1.37;
	float islands=texture(flow_noise,fold).r;
	float grit=texture(flow_noise,fold*3.2+curl.gb*.28+wind*.37).g;
	float grain=0.53*islands+0.27*curl.g+0.20*grit;
	float back=style==4?.34:(style==1?.23:.18);
	float displaced=signed_gap + (grain-.5)*.18 + .018*shell_layer;
	float band=smoothstep(-back,-back*.38,displaced)*(1.0-smoothstep(-.035,.031,displaced));
	float density=smoothstep(.29+.069*shell_layer,.62+.025*shell_layer,grain) * band;
	float lace=smoothstep(.38,.76,grit);
	ALBEDO=mix(fringe_color(style),hot_color(style),.20+.60*lace)*mix(1.3,4.8,grain);
	ALPHA=last_glow*density*(shell_layer>.5?.74:.98);
}

