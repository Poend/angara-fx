shader_type spatial;
render_mode unshaded, blend_premul_alpha, cull_disabled, depth_draw_never;
#include "res://examples/dissolve/field.gdshaderinc"

#include "res://examples/dissolve/posed_sample.gdshaderinc"

uniform sampler2D anchors : filter_nearest, repeat_disable;
uniform sampler2D by_threshold : filter_nearest, repeat_disable;
uniform sampler2D flow_noise : filter_linear_mipmap, repeat_enable;
uniform float inherit_surface_velocity : hint_range(0.0, 2.0) = 1.0;
instance uniform bool on_sphere = false;
instance uniform bool station_clock = false;
instance uniform float time_origin = 0.0;
instance uniform float earliest_birth = -1000000.0;
instance uniform float last_birth = 1000000.0;
// First atlas frame, cyclic frame count, cycles/second, phase at local effect time zero.
instance uniform vec4 pose_clip = vec4(0.0, 8.0, 1.0, 0.0);
instance uniform vec4 previous_pose = vec4(0.0, 8.0, 1.0, 0.0);
instance uniform float pose_change_time = -1000000.0;
uniform sampler2D nb_particle_attributes : filter_nearest, repeat_disable;
uniform bool nb_particle_attributes_enabled = false;
uniform int nb_particle_attribute_stride = 5;

const float CLUSTER_LIFETIME = 1.50;
const float PACKET_INTERVAL = 0.10;
const int LANES = 256;
varying flat vec3 tint;
varying flat vec4 shading;
varying flat int family;

// A fixed hash for each birth. Using integer bits also keeps adjacent ribbon vertices on the same trajectory.
uint scramble(uint x) {
	x = (x ^ (x >> 16u)) * 2246822519u;
	x = (x ^ (x >> 13u)) * 3266489917u;
	return x ^ (x >> 16u);
}
float rnd(uint h) { return float(scramble(h) >> 8u) * (1.0 / 16777216.0); }

vec3 travel(vec3 p, vec3 outward, vec3 velocity, vec3 inherited, float t, float angle, float spin, int kind, int style, bool spiral) {
	vec3 delta = velocity * t;
	float turb = (kind <= 3 ? 0.23 : 0.34) * t;
	delta += turb * vec3(sin(angle + 5.3*t) - sin(angle), 0.36*(cos(angle + 3.1*t)-cos(angle)), cos(angle+4.1*t)-cos(angle));
	if (kind <= 3 && on_sphere) {
		// Clouds cling to the disappearing shell, then swell and roll away from it.
		delta *= 0.32;
		delta += outward * (0.075 * t + 0.09*t*t);
	}
	if (spiral) {
		float a = spin*t;
		vec2 radial = p.xz;
		vec2 orbit = mat2(vec2(cos(a),sin(a)),vec2(-sin(a),cos(a))) * radial;
		p.xz = orbit + normalize(orbit + vec2(0.003)) * 0.12*t;
		return p + inherited * t + vec3(delta.x*0.14, 0.20*t + 0.16*t*t, delta.z*0.14);
	}
	if (kind == 8) return p + inherited * t + vec3(delta.x*0.37, 0.24*t, delta.z*0.39);
	if (!on_sphere && kind == 4 && cos(angle) > -0.10) {
		// Released chips fall, skip once, and lose their vertical energy on the floor.
		float vy=0.18+0.25*sin(angle)+inherited.y;
		float impact=(vy+sqrt(vy*vy+13.0*max(p.y,0.0)))/6.5;
		float after=max(0.0,t-impact);
		float height=t<impact ? p.y+vy*t-3.25*t*t : max(0.006,0.18*after-0.72*after*after);
		return vec3(p.x+delta.x+inherited.x*t, height, p.z+delta.z+inherited.z*t);
	}
	delta.y += (style == 0 ? 0.40 : 0.17) * t*t;
	return p+delta+inherited*t;
}

void vertex() {
	int style = int(playback.w + 0.5);
	int lane = int(UV2.x + 0.5);
	family = lane % 8;
	// Human silhouettes shed bright airborne grains. Spheres accumulate a denser rolling mantle.
	if (!on_sphere && family > 0 && family < 4) family = 5;
	if (!on_sphere && lane % 16 == 0) family = 8;
	uint key = scramble(uint(INSTANCE_CUSTOM.y*65535.0) + uint(lane)*283u + uint(style)*10037u);
	float r0=rnd(key+1u), r1=rnd(key+2u), r2=rnd(key+3u), r3=rnd(key+4u);
	float birth = INSTANCE_CUSTOM.x - time_origin + (float(lane)+0.5) * (PACKET_INTERVAL / float(LANES));
	float clock = playback.x;
	if (!station_clock && nb_particle_attributes_enabled) {
		int texel = INSTANCE_ID * nb_particle_attribute_stride + 4;
		int width = textureSize(nb_particle_attributes,0).x;
		clock = INSTANCE_CUSTOM.x + CLUSTER_LIFETIME * texelFetch(nb_particle_attributes,ivec2(texel%width,texel/width),0).r;
	}
	float age = max(0.0,clock-birth);
	float life = family<=3 ? mix(0.19, on_sphere ? 0.76 : 0.39, r1) : mix(0.39,1.36,r1);
	if (family==8) life=mix(0.77,1.38,r1);
	float u=age/life;
	POSITION = vec4(2.0,2.0,2.0,1.0);
	tint = vec3(0.0);
	shading = vec4(0.0);
	if (birth >= earliest_birth && birth < last_birth && clock >= birth && u < 1.0) {
		float threshold=front(birth,playback);
		float spread= family<=3 ? (on_sphere ? 0.066 : 0.029) : 0.014;
		int col=clamp(int((threshold+(r3-.5)*spread)*192.0),0,191);
		int row=(style + (on_sphere ? 5 : 0))*160 + int(rnd(key+5u)*160.0);
		vec4 lookup=texelFetch(by_threshold,ivec2(col,row),0);
		int index=int(lookup.r*255.0+0.5)+256*int(lookup.g*255.0+0.5);
		bool active=lookup.a>0.5 && threshold>0.0 && threshold<1.0 && rnd(key+6u)<lookup.b;
		if (!on_sphere && (family==7 || family==5)) active = active && rnd(key+7u)<(family==7 ? 0.51 : 0.76);
		if (active) {
			vec3 p;
			vec3 surface_velocity = vec3(0.0);
			vec3 surface_direction = vec3(0.0);
			if (on_sphere) {
				p=surface_point(surface_sample(anchors, index, 54));
				if (ring_shape) p=ring_point(normalize(p));
			} else {
				vec4 clip = birth < pose_change_time ? previous_pose : pose_clip;
				int count=int(clip.y);
				float frame=fract(birth*clip.z+clip.w)*clip.y;
				int first=int(clip.x);
				animated_surface(anchors, index, first, count, frame, clip.y * clip.z, p, surface_direction, surface_velocity);
				surface_velocity = mat3(MODEL_MATRIX) * surface_velocity;
				surface_direction = normalize(MODEL_NORMAL_MATRIX * surface_direction);
			}

			p=mat3(MODEL_MATRIX)*p;
			float a=TAU*r2;
			vec3 outward=on_sphere ? normalize(p+vec3(0.001)) : surface_direction;
			vec3 velocity=outward*mix(0.14,0.65,r0) + vec3(cos(a)*0.28,0.05+0.36*r2,sin(a)*0.22);
			bool spiral=!on_sphere && family==7 && (p.y<0.90 || r2<0.23);
			if (!on_sphere) {
				velocity.y += family>=4 ? mix(0.34,1.40,r3) : 0.19;
				velocity.x -= (style==0 ? 0.25 : -0.33)*r0;
				if (family<=3) velocity *= 0.60;
			} else if (family>=4 && family!=8) {
				velocity += vec3((style==1 ? 0.8 : 0.20)*r3,0.20+0.24*r1,0.09);
			}
			surface_velocity *= inherit_surface_velocity;
			float spin=mix(4.2,8.4,r0)*(r1>0.25?1.0:-1.0);
			float tail = spiral ? mix(0.042,0.135,r3) : mix(0.012,0.059,r3);
			float t = family==7 ? max(0.0,age-tail*(1.0-UV.y)) : age;
			vec3 current = travel(p,outward,velocity,surface_velocity,t,a,spin,family,style,spiral);
			vec3 center = (VIEW_MATRIX * vec4(MODEL_MATRIX[3].xyz+current,1.0)).xyz;
			float fade=(1.0-smoothstep(family<=3?0.04:0.25,1.0,u))*smoothstep(-0.012,0.032,age);
			vec2 quad=UV*2.0-1.0;
			if (family==7) {
				vec3 next = travel(p,outward,velocity,surface_velocity,t+0.012,a,spin,family,style,spiral);
				vec2 axis=normalize((VIEW_MATRIX*vec4(next-current,0.0)).xy + vec2(0.000001));
				float half_width=mix(0.0019,0.0061,r0)*sqrt(fade)*(0.20+0.8*UV.y);
				center.xy += vec2(-axis.y,axis.x)*quad.x*half_width;
			} else {
				float rotation=a + age*(r0-0.5)*2.6;
				mat2 basis=mat2(vec2(cos(rotation),sin(rotation)),vec2(-sin(rotation),cos(rotation)));
				float size=family<=3 ? mix(0.022,0.080,r0*r0)*(on_sphere?1.03:0.52)*(0.70+0.60*u) : mix(0.0016,0.0066,r0*r0);
				if (family>=4 && family!=8) {
					vec3 next=travel(p,outward,velocity,surface_velocity,t+.013,a,spin,family,style,false);
					vec2 axis=normalize((VIEW_MATRIX*vec4(next-current,0.0)).xy+vec2(0.00001));
					basis=mat2(vec2(axis.y,-axis.x),axis);
					quad*=vec2(0.78, family==6 ? 2.5 : 1.45);
				}
				if (family==8) size=mix(.04,.12,r0)*(.50+1.6*u);
				center.xy += basis*quad*size;
			}
			POSITION = PROJECTION_MATRIX * vec4(center,1.0);
			float cooling=pow(max(0.0,1.0-u),1.55);
			tint=mix(fringe_color(style),hot_color(style),cooling*(family<=3?0.62:0.89));
			if (style==0 || style==4) tint *= mix(vec3(1.0,0.40,0.24),vec3(1.0),cooling);
			shading=vec4(fade,age,r2,r3);
		}
	}
}

void fragment() {
	vec2 q=UV*2.0-1.0;
	float alpha;
	vec3 light=tint;
	if (family==8) {
		vec2 st=UV*.77+shading.zw-vec2(.03,.15)*shading.y;
		vec3 noise=texture(flow_noise,st).rgb;
		float holes=texture(flow_noise,st*2.4+noise.rg*.27).g;
		float shape=smoothstep(.1,.75,1.0-dot(q,q)+(noise.r-.5)*.92);
		alpha=shape*smoothstep(.26,.68,holes)*shading.x*smoothstep(.08,.44,shading.y)*.33;
		light=vec3(.007,.005,.007);
	} else if (family<=3) {
		// Advection and a second, finer octave erode each cloud from within. The cards have no visible rectangular boundary.
		vec2 offset=vec2(shading.z,shading.w);
		vec3 flow=texture(flow_noise, UV*0.59+offset+vec2(0.035,-0.12)*shading.y).rgb;
		vec2 warp=0.12*(flow.rb-.5);
		float grain=texture(flow_noise,UV*1.64+offset*3.0+warp-vec2(.02,.12)*shading.y).g;
		float density=1.0-dot(q,q)+(flow.r-.52)*1.48+(grain-.5)*1.02;
		float cloud=smoothstep(0.16,0.75,density)*smoothstep(.24,.62,grain*0.48+flow.r*0.52);
		float feather=smoothstep(0.0,0.50,1.0-dot(q,q));
		alpha=cloud*feather*shading.x*(on_sphere?0.63:0.27);
		light *= 0.94+1.82*grain;
	} else if (family==7) {
		alpha=(1.0-smoothstep(0.04,1.0,abs(q.x)))*pow(UV.y,0.66)*shading.x;
		light*=6.2;
	} else {
		float core=1.0-smoothstep(0.0,1.0,dot(q,q));
		alpha=core*shading.x;
		light*=2.6+3.2*core;
	}
	ALBEDO=light*alpha;
	// Radiant grains add their own light. Only the cooled soot attenuates the scene behind it.
	ALPHA=family==8 ? alpha : alpha*0.012;
}

