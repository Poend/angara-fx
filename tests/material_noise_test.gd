extends SceneTree
## Check the generated material on a real draw, independent of particle simulation.
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
const PLANE_HASH := "b5912ef59469abca3ab27758ca0593fea07226ed3201e5f44dbb885dfa158d56"
const VOLUME_HASH := "fd01a19cf42c9e66bb281833ddb0620b77375d9c12f22c9fecdfe621146b8006"
var checks := 0
var failures := 0
var viewport := SubViewport.new()
var quad := MeshInstance3D.new()

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ",label)

func build(kind: String, options: Dictionary, point: Array, footprint: float) -> Dictionary:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel":"MSM_Unlit","BlendMode":"BLEND_Opaque","MaterialDomain":"MD_Surface"}
	var config := {"Scale":1.5,"Levels":3,"OutputMin":0.2,"OutputMax":0.7}
	if not kind.is_empty():
		config.NoiseFunction = "NOISEFUNCTION_"+kind
	config.merge(options,true)
	graph.nodes.assign([
		{"id":"pt","op":"Constant3Vector","properties":{"Constant":point},"inputs":{}},
		{"id":"fw","op":"Constant","properties":{"R":footprint},"inputs":{}},
		{"id":"n","op":"Noise","properties":config,"inputs":{
			"Position":{"source":"pt","output":0,"mask":[]},
			"FilterWidth":{"source":"fw","output":0,"mask":[]}}}])
	graph.outputs = {"EmissiveColor":{"source":"n","output":0,"mask":[]}}
	return NBNativeMaterialCompiler.compile(graph,{},{},{})

func texture_hash(images: Array) -> String:
	var hasher := HashingContext.new()
	hasher.start(HashingContext.HASH_SHA256)
	for image: Image in images:
		hasher.update(image.get_data())
	return hasher.finish().hex_encode()

func draw(kind: String, expected: float, options := {}, point := [-0.8125,0.625,1.375], footprint := 0.0625) -> void:
	var result := build(kind,options,point,footprint)
	check(not result.shader_code.is_empty(),"Compile %s %s" % [kind,result.diagnostics])
	if result.shader_code.is_empty():
		return
	var material := ShaderMaterial.new()
	material.shader = Shader.new()
	material.shader.code = result.shader_code
	for key in result.uniforms:
		var value: Variant = result.uniforms[key]
		material.set_shader_parameter(key,value)
		if value is Texture3D:
			check(texture_hash(value.get_data())==VOLUME_HASH,"Check all volume gradients and signed plane offsets")
		elif value is Texture2D and key=="nb_noise_plane":
			check(texture_hash([value.get_image()])==PLANE_HASH,"Check the gradient lattice texture")
	quad.material_override = material
	viewport.render_target_update_mode = SubViewport.UPDATE_ONCE
	await process_frame
	RenderingServer.force_draw(false)
	var pixel := viewport.get_texture().get_image().get_pixel(16,16)
	var actual := Vector3(pixel.r,pixel.g,pixel.b)
	check(actual.distance_to(Vector3.ONE*expected)<0.004,
		"%s %s at %s expected %f, got %s" % [kind,options,point,expected,actual])

func run() -> void:
	viewport.size = Vector2i(32,32)
	viewport.own_world_3d = true
	viewport.use_hdr_2d = true
	viewport.render_target_update_mode = SubViewport.UPDATE_DISABLED
	root.add_child(viewport)
	var camera := Camera3D.new()
	camera.environment = Environment.new()
	camera.environment.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	camera.position.z = 1.0
	viewport.add_child(camera)
	quad.mesh = QuadMesh.new()
	viewport.add_child(quad)
	# UE 5.9 D3D12 evaluation at the negative position above. The two
	# columns use turbulent amplitudes and signed, period-eight sampling.
	var cases := {
		"SimplexTex":[0.46245481,0.53044755],
		"GradientTex":[0.28387923,0.49833133],
		"GradientTex3D":[0.39800471,0.54900235],
		"GradientALU":[0.31190089,0.32853787],
		"ValueALU":[0.38858017,0.47499517],
		"VoronoiALU":[0.55459178,0.32152403]}
	for kind in cases:
		await draw(kind,cases[kind][0])
		await draw(kind,cases[kind][1],{"bTurbulence":false,"bTiling":true,"RepeatSize":8})
	var nearest := [0.33095405,0.53142520,0.29593786,0.41287736]
	for i in nearest.size():
		await draw("VoronoiALU",nearest[i],{"Quality":i+1},[0.125,0.25,0.375])
	await draw("GradientTex3D",0.38299444,{"LevelScale":3.0})
	await draw("GradientTex3D",0.38739318,{"Scale":1.0,"Levels":1},[0.25,0.5,0.75],0.0)
	await draw("",0.46876685,{"LevelScale":3.0})
	await draw("GradientALU",0.2,{},[7.0,5.0,1.0],1.0)
	viewport.queue_free()
	await process_frame
	print("Material noise | checks ",checks," | failures ",failures)
	quit(1 if failures else 0)
