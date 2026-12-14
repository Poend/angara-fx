@tool
extends CompositorEffect
## Per-camera masked emission occlusion. Forward+ supplies view-space normals
## and reverse Z after its opaque prepass. No global frame or texture state.
const SOURCE = """
#version 450
layout(local_size_x=8,local_size_y=8) in;
layout(set=0,binding=0) uniform sampler2D depth_tex;
layout(set=0,binding=1) uniform sampler2D normals;
layout(set=0,binding=2,std430) buffer Scratch { float a[]; };
layout(set=0,binding=3,r16f) uniform writeonly image2D output_ao;
layout(push_constant,std430) uniform Params {
 ivec2 size; int stage; int stride;
 vec2 lens; float near_cm; int low;
 int raw; int half_ao; int src; int dst; vec4 depth_info;
} p;
const vec2 R[16]=vec2[](vec2(240,128),vec2(67,219),vec2(147,224),vec2(225,193),
 vec2(89,221),vec2(197,197),vec2(3,152),vec2(38,217),
 vec2(174,240),vec2(127,242),vec2(225,147),vec2(30,168),
 vec2(41,186),vec2(242,175),vec2(103,250),vec2(194,227));
const vec2 D[9]=vec2[](vec2(0,.2),vec2(.325,.101),vec2(.272,-.396),vec2(-.385,-.488),
 vec2(-.711,.274),vec2(.06,.9),vec2(0,-.43),vec2(.406,.5698),vec2(-.58,.814));
float sat(float v){return clamp(v,0.,1.);}
int addr(ivec2 u,int w){return u.y*w+u.x;}
ivec2 hs(){return (p.size+1)/2;}
// Normalize reverse Z to the source infinite-far projection before FP16 reduction.
float device(ivec2 u){
 float d=texelFetch(depth_tex,clamp(u,ivec2(0),p.size-1),0).r;
 return d>0.?min(1.,(d+p.depth_info.x)*10./p.near_cm):0.;
}
float linearize(float v){return 10./max(v,1e-8);}
vec4 pixel(ivec2 u,bool small){
 if(small){
  int i=p.low+4*addr(u,hs().x);
  return vec4(a[i],a[i+1],a[i+2],a[i+3]);
 }
 vec3 n=texelFetch(normals,u,0).xyz*2.-1.;
 return vec4(normalize(n)*vec3(1,1,-1),linearize(device(u)));
}
void setup(ivec2 u){
 float z=0.;
 vec4 s[4];
 for(int j=0;j<4;j++){
  s[j]=pixel(min(u*2+ivec2(j&1,j>>1),p.size-1),false);
  z=max(z,s[j].w);
 }
 vec4 sum=vec4(.0001);
 for(int j=0;j<4;j++)sum+=vec4(.5*s[j].xyz+.5,1.)*sat(1.-abs(z-s[j].w)*.005);
 vec3 n=sum.xyz/sum.w;
 vec2 xy=unpackHalf2x16(packHalf2x16(n.xy));
 vec2 dz=unpackHalf2x16(packHalf2x16(vec2(n.z,min(z/131072.,65504.))));
 int i=p.low+4*addr(u,hs().x);
 a[i]=xy.x*2.-1.;a[i+1]=xy.y*2.-1.;a[i+2]=dz.x*2.-1.;a[i+3]=dz.y*131072.;
}
float ao(ivec2 u,bool small){
 vec4 g=pixel(u,small);
 float z=g.w;
 if(z>=8000.)return 1.;
 vec3 n=normalize(g.xyz);
 vec2 uv=(vec2(u)+.5)/vec2(small?hs():p.size);
 vec3 lens=vec3(p.lens,1);
 vec3 o=vec3(uv*vec2(2,-2)+vec2(-1,1),1)*z+n*lens*(.003*z*(small?2.:1.));
 vec2 xy=o.xy/o.z;
 vec2 r=(R[(u.x&3)+4*(u.y&3)]*(2./255.)-1.)*(.125*(small?1.7:1.)*z/o.z);
 float sum=.0001;
 // UE's 0.5 step factor gives a negative mip for every quality-2 tap.
 int count=small?6:3;
 for(int i=0;i<count;i++){
  vec2 v=D[i+(small?0:6)];
  vec2 dir=(v.x*r+v.y*vec2(-r.y,r.x))*p.lens;
  for(int sign_=-1;sign_<=1;sign_+=2){
   float mx=0.;
   for(int j=1;j<=2;j++){
    vec2 q=xy+dir*float(j*sign_)*.5;
    ivec2 t=clamp(ivec2((1.+q*vec2(1,-1))*.25*vec2(p.size)),ivec2(0),ivec2(p.stride-1));
    vec3 delta=(vec3(q,1)*linearize(a[addr(t,p.stride)])-o)/lens;
    mx=max(mx,sat(dot(delta,n)*(.08*z)/max(dot(delta,delta),1e-12)));
   }
   sum+=(1.-mx)*(1.-mx);
  }
 }
 float value=sum/(float(2*count)+.0001);
 if(small)return value;
 vec2 accum=vec2(.0001);
 for(int j=0;j<4;j++){
  ivec2 t=clamp((u+ivec2((j&1)*2-1,(j&2)-1))/2,ivec2(0),hs()-1);
  vec4 s=pixel(t,true);
  accum+=vec2(a[p.half_ao+addr(t,hs().x)],1)*sat(1.-abs(s.w-z)*.003)*sat(dot(s.xyz,g.xyz));
 }
 value=mix(value,accum.x/accum.y,.6);
 value=mix(value,1.,sat((z-3000.)/5000.));
 return .5+.5*value*value;
}
void main(){
 ivec2 u=ivec2(gl_GlobalInvocationID.xy);
 if(p.stage<9){
  int w=p.stride>>p.stage;
  if(any(greaterThanEqual(u,ivec2(w))))return;
  float z=1.;
  for(int j=0;j<4;j++){
   ivec2 v=2*u+ivec2(j&1,j>>1);
   float d=p.stage==0?(any(greaterThanEqual(v,p.size))?0.:device(v)):a[p.src+addr(v,2*w)];
   z=min(z,d);
  }
  // Discard the low 13 mantissa bits explicitly. Some drivers contract
  // the pack/unpack comparison and use round-to-nearest instead.
  float reduced=z>=exp2(-14.) ? uintBitsToFloat(floatBitsToUint(z)&0xffffe000u)
                              : floor(z*16777216.)/16777216.;
  a[p.dst+addr(u,w)]=reduced;
  return;
 }
 bool small=p.stage<12;
 ivec2 sz=small?hs():p.size;
 if(any(greaterThanEqual(u,sz)))return;
 if(p.stage==9){setup(u);return;}
 int id=addr(u,sz.x);
 if(p.stage==10||p.stage==12){a[p.raw+id]=ao(u,small);return;}
 vec3 n=normalize(pixel(u,small).xyz);
 n.z=abs(n.z);
 vec2 sum=vec2(a[p.raw+id],1);
 for(int j=0;j<2;j++){
  ivec2 q=min(u^(ivec2(1-j,j)),sz-1);
  vec3 b=normalize(pixel(q,small).xyz);
  b.z=abs(b.z);
  sum+=vec2(a[p.raw+addr(q,sz.x)],1)*pow(sat(dot(n,b)),4.);
 }
 float result=sum.x/sum.y;
 if(small)a[p.half_ao+id]=round(result*255.)/255.;
 else imageStore(output_ao,u,vec4(result));
}
"""

var texture := Texture2DRD.new()
var shader := RID()
var pipeline := RID()
var sampler := RID()
var output := RID()
var scratch := RID()
var extent := Vector2i.ZERO

func _init() -> void:
	effect_callback_type = EFFECT_CALLBACK_TYPE_PRE_OPAQUE
	needs_normal_roughness = true
	access_resolved_depth = true

static func _dispose(resources: Array) -> void:
	var rd := RenderingServer.get_rendering_device()
	if rd:
		for rid: RID in resources:
			if rid.is_valid():
				rd.free_rid(rid)

func _notification(what: int) -> void:
	if what == NOTIFICATION_PREDELETE and (shader.is_valid() or output.is_valid()):
		RenderingServer.call_on_render_thread(_dispose.bind([shader, sampler, scratch, output]))

func _compile(rd: RenderingDevice) -> bool:
	var source := RDShaderSource.new()
	source.source_compute = SOURCE
	var spirv := rd.shader_compile_spirv_from_source(source)
	if not spirv.compile_error_compute.is_empty():
		push_error(spirv.compile_error_compute)
		return false
	shader = rd.shader_create_from_spirv(spirv)
	pipeline = rd.compute_pipeline_create(shader)
	sampler = rd.sampler_create(RDSamplerState.new())
	return pipeline.is_valid()

func _render_callback(_type: int, data: RenderData) -> void:
	var buffers := data.get_render_scene_buffers() as RenderSceneBuffersRD
	if not buffers or buffers.get_view_count() != 1 or not buffers.has_texture("forward_clustered","normal_roughness"):
		return
	var proj := data.get_render_scene_data().get_cam_projection()
	if proj.is_orthogonal():
		return
	var rd := RenderingServer.get_rendering_device()
	var size := buffers.get_internal_size()
	var normal := buffers.get_texture("forward_clustered","normal_roughness")
	if not shader.is_valid() and not _compile(rd):
		return
	dispatch(rd, size, buffers.get_depth_layer(0), normal, Vector2(absf(proj.x.x),absf(proj.y.y)), absf(proj.w.z)*100.0,proj.z.z)

func dispatch(rd: RenderingDevice, size: Vector2i, depth: RID, normal: RID, lens: Vector2, near_cm: float, bias: float) -> void:
	var half_size := (size+Vector2i.ONE)/2
	var stride := maxi(256,nearest_po2(maxi(half_size.x,half_size.y)))
	var low := 0
	for mip in 9:
		low += (stride>>mip)*(stride>>mip)
	var half_ao := low+4*half_size.x*half_size.y
	var raw := half_ao+half_size.x*half_size.y
	if extent != size:
		var old := output
		if scratch.is_valid():
			rd.free_rid(scratch)
		scratch = rd.storage_buffer_create(4*(raw+size.x*size.y))
		if not output.is_valid() or rd.texture_get_format(output).width != size.x or rd.texture_get_format(output).height != size.y:
			_allocate(rd,size)
		extent = size
		if old != output and rd == RenderingServer.get_rendering_device():
			_publish.call_deferred(output,old)
	var uniforms: Array[RDUniform] = []
	for i in 4:
		var u := RDUniform.new()
		u.binding = i
		if i < 2:
			u.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
			u.add_id(sampler)
			u.add_id(depth if i==0 else normal)
		else:
			u.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER if i==2 else RenderingDevice.UNIFORM_TYPE_IMAGE
			u.add_id(scratch if i==2 else output)
		uniforms.append(u)
	var bindings := UniformSetCacheRD.get_cache(shader,0,uniforms)
	var list := rd.compute_list_begin()
	rd.compute_list_bind_compute_pipeline(list,pipeline)
	rd.compute_list_bind_uniform_set(list,bindings,0)
	var src := 0
	var dst := 0
	for stage in 14:
		var pc := PackedInt32Array([size.x,size.y,stage,stride,0,0,0,low,raw,half_ao,src,dst,0,0,0,0]).to_byte_array()
		pc.encode_float(16,lens.x)
		pc.encode_float(20,lens.y)
		pc.encode_float(24,near_cm)
		pc.encode_float(48,bias)
		rd.compute_list_set_push_constant(list,pc,64)
		var dims := half_size if stage<12 else size
		if stage<9:
			dims = Vector2i.ONE*(stride>>stage)
			src = dst
			dst += dims.x*dims.y
		rd.compute_list_dispatch(list,(dims.x+7)/8,(dims.y+7)/8,1)
		if stage<13:
			rd.compute_list_add_barrier(list)
	rd.compute_list_end()

func _allocate(rd: RenderingDevice, size: Vector2i) -> void:
	var fmt := RDTextureFormat.new()
	fmt.width = size.x
	fmt.height = size.y
	fmt.format = RenderingDevice.DATA_FORMAT_R16_SFLOAT
	fmt.usage_bits = RenderingDevice.TEXTURE_USAGE_STORAGE_BIT | RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
	output = rd.texture_create(fmt,RDTextureView.new())

func initialize_target(size: Vector2i) -> void:
	if size.x <= 0 or size.y <= 0 or output.is_valid():
		return
	# Publish a stable RID before the first opaque draw binds the sampler.
	var ready := Semaphore.new()
	RenderingServer.call_on_render_thread(func():
		_allocate(RenderingServer.get_rendering_device(),size)
		ready.post())
	ready.wait()
	texture.texture_rd_rid = output

func _publish(current: RID, old: RID) -> void:
	if current == output:
		texture.texture_rd_rid = current
	if old.is_valid():
		RenderingServer.call_on_render_thread(_dispose.bind([old]))
