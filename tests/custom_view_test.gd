extends SceneTree
## Exercise per-view Custom inputs and independent image / sampler assignments.
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
const IMAGE := "/Game/Tests/Stripes.Stripes"
const SAMPLER := "/Game/Tests/Wrap.Wrap"
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error("FAIL " + label)

func make_graph(expression: String, program: Dictionary, pins: Dictionary, translucent: bool) -> Resource:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Translucent" if translucent else "BLEND_Opaque", "MaterialDomain": "MD_Surface"}
	graph.nodes.assign([{"id": "result", "op": "Custom", "properties": {"Code": expression}, "inputs": pins}])
	graph.outputs = {"EmissiveColor": {"source": "result", "output": 0, "mask": []}}
	graph.parameters = {"scalar": {}, "vector": {}, "texture": {}, "static_switch": {}, "static_component_mask": {}}
	graph.custom_shader_functions = {expression.sha256_text(): program}
	return graph

func compile_view() -> Dictionary:
	var slots: Array = []
	for matrix in ["WorldToClip", "TranslatedWorldToClip", "ViewToTranslatedWorld"]:
		for r in 4:
			slots.append({"builtin": matrix + "Row" + str(r), "width": 4, "used": true})
	for name in ["WorldCameraOrigin", "PreViewTranslation"]:
		slots.append({"builtin": name, "width": 3, "used": true})
	for name in ["ViewSizeAndInvSize", "BufferBilinearUVMinMax", "TemporalAAJitter", "DeviceDepthToView"]:
		slots.append({"builtin": name, "width": 4, "used": true})
	slots.append({"builtin": "SceneDepthTexture", "texture": "Texture2D", "used": true})
	var source := """
float3 world = float3(0,25,0);
float4 a = mul(float4(world,1),LWCToFloat(ResolvedView.WorldToClip));
float4 b = mul(float4(world + DFDemote(ResolvedView.PreViewTranslation),1),ResolvedView.TranslatedWorldToClip);
float3 forward = mul(float3(0,0,1),(MaterialFloat3x3)ResolvedView.ViewToTranslatedWorld);
float2 uv = clamp(16.0 * View.ViewSizeAndInvSize.zw,ResolvedView.BufferBilinearUVMinMax.xy,ResolvedView.BufferBilinearUVMinMax.zw);
return float3(0.25+a.x/a.w+ResolvedView.TemporalAAJitter.x, 0.25+b.x/b.w+0.001*dot(forward,world-DFDemote(ResolvedView.WorldCameraOrigin)), CalcSceneDepth(uv)*0.0025);
""".strip_edges()
	var program := {"stage":"fragment", "inputs":slots, "outputs":[{"width":3}], "body":"""
vec3 nbl1 = vec3(0.0,25.0,0.0);
vec4 nbl2 = mat4(nbin0,nbin1,nbin2,nbin3) * vec4(nbl1,1.0);
vec4 nbl3 = mat4(nbin4,nbin5,nbin6,nbin7) * vec4(nbl1 + nbin13,1.0);
vec3 nbl4 = (mat4(nbin8,nbin9,nbin10,nbin11) * vec4(0.0,0.0,1.0,0.0)).xyz;
vec2 nbl5 = clamp(16.0 * nbin14.zw,nbin15.xy,nbin15.zw);
float nbl6 = textureLod(nbin18,nbl5,0.0).r;
float nbl7 = (nbl6 * nbin17.x + nbin17.y) / (nbl6 * nbin17.z + nbin17.w);
nbout0 = vec3(0.25+nbl2.x/nbl2.w+nbin16.x,0.25+nbl3.x/nbl3.w+0.001*dot(nbl4,nbl1-nbin12),nbl7*0.0025);
"""}
	return NBNativeMaterialCompiler.compile(make_graph(source, program, {}, true), {}, {"embedded":true}, {})

func compile_pair(image: Texture2D, state: Texture2D) -> Dictionary:
	var source := "return (Texture2DSample(A,ASampler,float2(1.25,0.5)) + Texture2DSample(A,BSampler,float2(1.25,0.5))).rgb;"
	var program := {"stage":"fragment", "inputs":[
		{"name":"A","texture":"Texture2D","used":true,"source_sampler":"ASampler"},
		{"name":"B","texture":"Texture2D","used":false,"source_sampler":"BSampler"},
		{"name":"A","texture":"Texture2D","used":true,"source_sampler":"BSampler","sampler_from":"B"}],
		"outputs":[{"width":3}],
		"body":"nbout0 = (texture(nbin0, vec2(1.25,0.5)) + texture(nbin2, vec2(1.25,0.5))).xyz;"}
	var graph := make_graph(source, program, {"A":{"source":"image","output":0,"mask":[]}, "B":{"source":"other","output":0,"mask":[]}}, false)
	for row in [["image","A",IMAGE,"TA_CLAMP"], ["other","B",SAMPLER,"TA_WRAP"]]:
		graph.nodes.append({"id":row[0], "op":"TextureObjectParameter",
			"properties":{"ParameterName":row[1], "Texture":row[2], "SamplerType":"SAMPLERTYPE_LinearColor"}, "inputs":{}})
		graph.texture_dependencies[row[2]] = {
			"class":"Texture2D","status":"exported","file":"embedded","srgb":false,"source_path":row[2],
			"address_x":row[3],"address_y":row[3],"filter":"TF_NEAREST","mip_gen_settings":"TMGS_NoMipmaps",
			"lod_bias":0,"num_cinematic_mip_levels":0}
	return NBNativeMaterialCompiler.compile(graph, {IMAGE:image, SAMPLER:state}, {"embedded":true, "values":{"t0":image, "t1":image}}, {})

func apply_result(quad: MeshInstance3D, result: Dictionary) -> ShaderMaterial:
	var shader := Shader.new()
	var text := str(result.get("shader_code", ""))
	check(not text.is_empty() and result.get("diagnostics", []).is_empty(), "Graph compilation %s" % [result.get("diagnostics", [])])
	shader.code = text
	var mat := ShaderMaterial.new()
	mat.shader = shader
	quad.material_override = mat
	return mat

func draw(viewport: SubViewport, expected: Vector3, label: String) -> void:
	viewport.render_target_update_mode = SubViewport.UPDATE_ONCE
	await process_frame
	RenderingServer.force_draw(false)
	var color := viewport.get_texture().get_image().get_pixel(16, 16)
	var rgb := Vector3(color.r, color.g, color.b)
	check(rgb.distance_to(expected) < 0.004, "%s expected %s, got %s" % [label, expected, rgb])

func run() -> void:
	var viewport := SubViewport.new()
	viewport.size = Vector2i(32,32)
	viewport.own_world_3d = true
	viewport.use_hdr_2d = true
	root.add_child(viewport)
	var camera := Camera3D.new()
	camera.environment = Environment.new()
	camera.environment.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	camera.fov = 90.0
	camera.position.z = 1.0
	viewport.add_child(camera)
	var quad := MeshInstance3D.new()
	quad.mesh = QuadMesh.new()
	viewport.add_child(quad)
	var stripes := Image.create(2,1,false,Image.FORMAT_RGBAH)
	stripes.set_pixel(0,0,Color(0.25,0.0,0.0,1.0))
	stripes.set_pixel(1,0,Color(0.0,0.5,0.0,1.0))
	var image := ImageTexture.create_from_image(stripes)
	stripes.fill(Color.BLUE)
	var state := ImageTexture.create_from_image(stripes)
	var pair := compile_pair(image,state)
	var material := apply_result(quad,pair)
	var count := 0
	for entry in pair.get("parameter_bindings",[]):
		if entry.kind == "texture":
			count += 1
			check(entry.source_path == IMAGE and entry.parameter == "A","Cross sampling keeps the image parameter")
			material.set_shader_parameter(entry.uniform,image if entry.source_path == IMAGE else state)
	check(count == 2, "Two distinct sampler states require two bindings")
	if count == 2:
		await draw(viewport, Vector3(0.25,0.5,0.0), "Image sampled with wrap and clamp")
	var receiver := MeshInstance3D.new()
	receiver.mesh = QuadMesh.new()
	viewport.add_child(receiver)
	quad.position.z = 0.25
	var view := compile_view()
	material = apply_result(quad,view)
	if "nb_depth_coefficients" in material.shader.code:
		await draw(viewport,Vector3(0.50,0.60,0.25),"Perspective and background depth")
		camera.position.x = 0.25
		material.set_shader_parameter("nb_view_temporal_aa_jitter",Vector4(0.125,0,0,0))
		await draw(viewport,Vector3(0.375,0.35,0.25),"Camera motion and independent jitter")
		camera.projection = Camera3D.PROJECTION_ORTHOGONAL
		camera.size = 2.0
		camera.position.x = 0.0
		receiver.position.z = -0.5
		await draw(viewport,Vector3(0.625,0.60,0.375),"Orthographic position and receiver depth")
	viewport.free()
	print("Custom view | checks %d | failures %d" % [checks, failures])
	quit(1 if failures else 0)
