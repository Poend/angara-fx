shader_type spatial;
uniform sampler2D concrete : filter_linear_mipmap, repeat_enable;
uniform bool vertical = false;
varying vec3 world;
void vertex() {
	world = (MODEL_MATRIX*vec4(VERTEX,1.0)).xyz;
}
void fragment() {
	vec2 p = vertical ? world.xy : world.xz;
	vec2 tile = p / (vertical ? vec2(1.05,0.90) : vec2(1.12,1.12));
	vec2 grid = 0.5 - abs(fract(tile+0.5)-0.5);
	vec2 pixel = fwidth(tile);
	float mortar = min(smoothstep(0.0025,0.0055+pixel.x,grid.x),smoothstep(0.0025,0.0055+pixel.y,grid.y));
	float aggregate=texture(concrete,p*0.60).r;
	float pores=texture(concrete,p*6.8).r;
	vec3 slate = vertical ? vec3(0.025,0.023,0.028) : vec3(0.032,0.028,0.032);
	ALBEDO = slate * mix(0.27, 1.0, mortar) * (0.88+0.18*aggregate+0.07*pores);
	ROUGHNESS = 0.54 + 0.31*aggregate;
	SPECULAR = vertical ? 0.19 : 0.32;
}

