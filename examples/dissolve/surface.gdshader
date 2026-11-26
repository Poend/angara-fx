shader_type spatial;
render_mode cull_disabled;
#include "res://examples/dissolve/field.gdshaderinc"

uniform sampler2D fields : filter_linear, repeat_disable;
uniform sampler2D flow_noise : filter_linear_mipmap, repeat_enable;
uniform sampler2D armor_color : source_color, filter_linear_mipmap, repeat_disable, hint_default_white;
uniform sampler2D armor_detail : filter_linear_mipmap, repeat_disable;
uniform bool sphere = false;
uniform bool chest_light = false;
uniform vec4 ceramic : source_color = vec4(0.83, 0.84, 0.85, 1.0);
uniform float metalness = 0.72;
varying vec2 bind_uv;
varying vec3 local_point;

void vertex() {
	bind_uv = UV2;
	local_point = VERTEX;
}

void fragment() {
	int style = int(playback.w + 0.5);
	vec2 p = bind_uv;
	if (sphere) {
		vec3 n = field_direction(local_point);
		p = vec2(0.5 + atan(n.x, n.z) / TAU, 0.5 - asin(clamp(n.y,-1.0,1.0)) / PI);
	}
	float heat_front = front(playback.x, playback);
	float gap = field_channel(textureLod(fields, p, 0.0), style) - heat_front;
	vec2 drift = vec2(-0.028, 0.072) * playback.x;
	vec3 fine = texture(flow_noise, p * 5.2 + drift).rgb;
	float billow = texture(flow_noise, p * 2.1 - drift * 0.45 + fine.rb * 0.07).r;
	// Keep the large meridian and polar cuts clean. Burn through smaller pockets inside the organic fronts.
	bool shaped = style == 1 || style == 4;
	float torn_gap = gap + (fine.g - 0.5) * (shaped ? 0.006 : 0.064);
	float clinker = 0.46 * fine.g + 0.34 * billow + 0.20 * texture(flow_noise, p * 15.0 + fine.rb * 0.21 - drift).r;
	bool remnant = torn_gap < 0.0;
	float cooling = 1.0 - smoothstep(0.0, 0.20, -torn_gap);
	if (remnant && (sphere || heat_front > 0.985 || clinker < mix(0.80, 0.39, cooling))) discard;

	vec3 hull = vec3(0.009, 0.007, 0.013);
	float rough = 0.43;
	float metal = 0.60;
	if (!sphere) {
		vec4 coat = texture(armor_color, UV);
		vec3 detail = texture(armor_detail, UV).rgb;
		hull = coat.rgb * ceramic.rgb;
		rough = clamp(0.23 + coat.a * 0.52, 0.24, 0.80);
		metal = mix(0.12, metalness, detail.b);
		NORMAL_MAP = vec3(detail.rg, sqrt(max(0.0, 1.0 - dot(detail.rg * 2.0 - 1.0, detail.rg * 2.0 - 1.0))) * 0.5 + 0.5);
		NORMAL_MAP_DEPTH = 0.77;
	}
	float active_heat = smoothstep(-0.08, 0.07, heat_front);
	float width = style == 4 ? 0.31 : (style == 1 ? 0.24 : (sphere ? 0.12 : 0.13));
	if (!shaped) width *= mix(0.60, 1.50, billow);
	float warm = (1.0 - smoothstep(0.0, width, torn_gap)) * active_heat;
	float molten = (1.0 - smoothstep(0.0, width * (shaped ? 0.42 : 0.52), torn_gap)) * active_heat;
	float seam = (1.0 - smoothstep(0.0, width * 0.11, torn_gap)) * active_heat;
	float flecks = smoothstep(0.50, 0.78, fine.g + 0.21 * billow);
	float etching = 1.0;
	if (style == 1) etching = 0.48 + 0.52 * smoothstep(0.12, 0.22, fract(torn_gap * 13.0));
	ALBEDO = hull * (1.0 - 0.58 * warm);
	METALLIC = metal * (1.0 - 0.75 * molten);
	ROUGHNESS = mix(rough, 0.30, molten);
	SPECULAR = sphere ? 0.20 : 0.48;
	vec3 plasma = fringe_color(style) * (1.65 * warm * warm + 3.2 * molten * etching);
	float crust = shaped ? 1.0 : (0.44 + 0.80 * smoothstep(0.30, 0.72, fine.g + 0.25 * billow));
	plasma *= crust;
	plasma += hot_color(style) * (molten * molten * (0.77 + 3.0 * flecks) + (1.60 + 1.68 * flecks) * seam);
	if (style == 0) plasma += vec3(1.0,0.027,0.001) * pow(warm, 1.6) * 1.6;
	if (remnant) {
		float sparks = smoothstep(0.39, 0.69, clinker);
		ALBEDO *= 0.12;
		plasma = mix(vec3(0.16,0.005,0.001), hot_color(style)*3.2, sparks*cooling) * cooling;
	}
	if (chest_light && !remnant) {
		// MI_Manny_02 contains the circular inset on the chest plate.
		float r = length((UV - vec2(0.7405, 0.236)) * vec2(1.0, 1.03));
		float emitter = 1.0 - smoothstep(0.013, 0.0155, r);
		float bezel = 1.0 - smoothstep(0.0008, 0.0023, abs(r - 0.019));
		plasma += (emitter * 4.0 + bezel * 1.50) * vec3(0.18, 1.0, 0.91);
	}
	EMISSION = plasma;
}

