extends SceneTree
## Exercise a rectangular linear atlas through shader compilation and draw-time row changes.
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
const ATLAS := "/Game/Tests/Atlas.Atlas"
const BRIGHT := "/Game/Tests/Bright.Bright"
const DARK := "/Game/Tests/Dark.Dark"
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error("FAIL " + label)

func compile_graph(texture: ImageTexture, connected := true, overrides := {}, curve := BRIGHT) -> Dictionary:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"}
	var feed := {"InputTime": {"source": "time", "output": 0, "mask": []}} if connected else {}
	graph.nodes.assign([
		{"id": "time", "op": "ScalarParameter", "properties": {"ParameterName": "Time", "DefaultValue": 0.25}, "inputs": {}},
		{"id": "result", "op": "CurveAtlasRowParameter",
		 "properties": {"ParameterName": "ColorCurve", "Atlas": "/Script/Engine.CurveLinearColorAtlas'%s'" % ATLAS,
			"Curve": "/Script/Engine.CurveLinearColor'%s'" % curve, "DefaultValue": 0.0}, "inputs": feed}])
	graph.outputs = {"EmissiveColor": {"source": "result", "output": 0, "mask": [0, 1, 2]}}
	graph.parameters = {"scalar": overrides, "vector": {}, "texture": {}, "static_switch": {}, "static_component_mask": {}}
	graph.texture_dependencies = {ATLAS: {
		"class": "CurveLinearColorAtlas", "status": "exported", "file": "embedded", "srgb": false,
		"address_x": "TA_WRAP", "address_y": "TA_WRAP", "filter": "TF_BILINEAR", "mip_gen_settings": "TMGS_NoMipmaps",
		"lod_bias": 0, "num_cinematic_mip_levels": 0, "source_path": ATLAS,
		"curve_atlas": {"texture_size": 5, "texel_step": [0.2, 0.5], "rows": [{"curve": DARK, "index": 0}, {"curve": BRIGHT, "index": 1}]}}}
	return NBNativeMaterialCompiler.compile(graph, {ATLAS: texture}, {"embedded": true, "values": {"t0": texture, "t1": texture}}, {})

func draw(viewport: SubViewport, expected: Vector3, label: String) -> void:
	viewport.render_target_update_mode = SubViewport.UPDATE_ONCE
	await process_frame
	RenderingServer.force_draw(false)
	var c := viewport.get_texture().get_image().get_pixel(16, 16)
	var rgb := Vector3(c.r, c.g, c.b)
	check(rgb.distance_to(expected) < 0.004, "%s expected %s, got %s" % [label, expected, rgb])

func bind_graph(quad: MeshInstance3D, result: Dictionary) -> ShaderMaterial:
	var shader := Shader.new()
	var code := str(result.get("shader_code", ""))
	check(result.get("diagnostics", []).is_empty() and not code.is_empty(), "Graph resolved %s" % [result.get("diagnostics", [])])
	check("textureSize(" in code and "textureLod(" in code and "repeat_disable" in code, "Atlas uses real dimensions and a clamped sampler")
	shader.code = code
	var material := ShaderMaterial.new()
	material.shader = shader
	for key in result.uniforms:
		material.set_shader_parameter(key, result.uniforms[key])
	quad.material_override = material
	return material

func run() -> void:
	var image := Image.create(5, 2, false, Image.FORMAT_RGBAF)
	for row in 2:
		for column in 5:
			image.set_pixel(column, row, Color(0.125 + 0.125 * column, 0.125 + 0.5 * row, 0.75, 1.0))
	var texture := ImageTexture.create_from_image(image)
	var viewport := SubViewport.new()
	viewport.size = Vector2i(32, 32)
	viewport.own_world_3d = true
	viewport.use_hdr_2d = true
	viewport.render_target_update_mode = SubViewport.UPDATE_DISABLED
	root.add_child(viewport)
	var camera := Camera3D.new()
	camera.environment = Environment.new()
	camera.environment.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	camera.position.z = 1.0
	viewport.add_child(camera)
	var quad := MeshInstance3D.new()
	quad.mesh = QuadMesh.new()
	viewport.add_child(quad)
	var result := compile_graph(texture)
	var material := bind_graph(quad, result)
	var parameters := {}
	for binding in result.parameter_bindings:
		if binding.kind == "scalar":
			parameters[binding.parameter] = binding.uniform
	check(parameters.has("Time") and parameters.has("ColorCurve"), "Both scalar bindings are exposed to renderers")
	await draw(viewport, Vector3(0.25, 0.625, 0.75), "Curve identity overrides the stale scalar default")
	material.set_shader_parameter(parameters.get("Time", "missing_time"), 0.375)
	await draw(viewport, Vector3(0.3125, 0.625, 0.75), "Fractional time interpolates between columns")
	material.set_shader_parameter(parameters.get("ColorCurve", "missing_curve"), 0.0)
	material.set_shader_parameter(parameters.get("Time", "missing_time"), 1.25)
	await draw(viewport, Vector3(0.625, 0.125, 0.75), "Runtime row change and end clamp")
	bind_graph(quad, compile_graph(texture, false, {"ColorCurve": 0.0}))
	await draw(viewport, Vector3(0.125, 0.125, 0.75), "Unconnected time starts at zero with the instance row")
	var missing := compile_graph(texture, true, {}, "/Game/Tests/Other.Other")
	check("curve_atlas_row" in str(missing.get("diagnostics", [])), "An absent curve fails graph compilation")
	viewport.free()
	print("Curve atlas | checks %d | failures %d" % [checks, failures])
	quit(1 if failures else 0)
