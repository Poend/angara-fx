extends SceneTree

const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")

func _initialize() -> void:
	run.call_deferred()

func center_pixel(viewport: SubViewport) -> Color:
	for frame in 3:
		await process_frame
		await RenderingServer.frame_post_draw
	return viewport.get_texture().get_image().get_pixel(48, 48)

func run() -> void:
	var graph = Graph.new()
	graph.material_properties = {"ShadingModel":"MSM_Unlit","BlendMode":"BLEND_Translucent","MaterialDomain":"MD_Surface","RefractionMethod":"RM_2DOffset"}
	graph.nodes.assign([
		{"id":"scene","op":"SceneColor","properties":{},"inputs":{}},
		{"id":"bias","op":"Constant3Vector","properties":{"Constant":[0.12,0.05,0.03]},"inputs":{}},
		{"id":"add","op":"Add","properties":{},"inputs":{"A":{"source":"scene"},"B":{"source":"bias"}}},
		{"id":"opacity","op":"Constant","properties":{"R":1.0},"inputs":{}},
		{"id":"offset","op":"Constant2Vector","properties":{"R":0.01,"G":0.0},"inputs":{}}
	])
	graph.outputs = {"EmissiveColor":{"source":"add"},"Opacity":{"source":"opacity"},"Refraction":{"source":"offset"}}
	graph.parameters = {"scalar":{},"vector":{},"texture":{},"static_switch":{},"static_component_mask":{}}
	var compiled = NBNativeMaterialCompiler.compile(graph,{},{"embedded":true},{})
	if str(compiled.get("shader_code","")).is_empty():
		printerr(compiled)
		quit(1)
		return
	var shader := Shader.new()
	shader.code = compiled.shader_code
	var material := ShaderMaterial.new()
	material.shader = shader
	for key in compiled.uniforms:
		material.set_shader_parameter(key,compiled.uniforms[key])
	material.set_shader_parameter("nb_deferred_refraction",true)
	var viewport := SubViewport.new()
	viewport.size = Vector2i(96,96)
	viewport.own_world_3d = true
	viewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	root.add_child(viewport)
	var camera := Camera3D.new()
	camera.position.z = 3.0
	var env := Environment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color(0.08,0.08,0.08,1.0)
	camera.environment = env
	viewport.add_child(camera)
	camera.current = true
	var background: Color = await center_pixel(viewport)
	var samples: Array[Color] = []
	for layer in 2:
		var node := MeshInstance3D.new()
		node.mesh = QuadMesh.new()
		node.mesh.size = Vector2(2,2)
		node.material_override = material
		node.position.z = layer*0.25
		viewport.add_child(node)
		samples.append(await center_pixel(viewport))
	print("Background ", background," one ",samples[0]," two ",samples[1])
	var difference  :=  Vector3(samples[1].r - samples[0].r, samples[1].g - samples[0].g, samples[1].b - samples[0].b)
	var passed: bool = samples[0].r > background.r + 0.02 and difference.length() < 0.01
	viewport.free()
	quit(int(not passed))
