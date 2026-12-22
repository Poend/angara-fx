extends SceneTree
## Validate material defaults and per-draw primitive bounds in source centimeters.

const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error("FAIL " + label)

func compile_graph(nodes: Array, custom := {}, displace := false) -> String:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"}
	graph.nodes.assign(nodes)
	graph.outputs = {"EmissiveColor": {"source": "result", "output": 0, "mask": []}}
	if displace:
		graph.outputs.WorldPositionOffset = graph.outputs.EmissiveColor
	graph.parameters = {"scalar": {}, "vector": {}, "texture": {}, "static_switch": {}, "static_component_mask": {}}
	graph.custom_shader_functions = custom
	var result: Dictionary = NBNativeMaterialCompiler.compile(graph, {}, {"embedded": true}, {})
	check(result.get("diagnostics", []).is_empty() and not str(result.get("shader_code", "")).is_empty(), "Compiling the material returned %s" % [result.get("diagnostics", [])])
	return str(result.get("shader_code", ""))

func transform_code(properties: Dictionary) -> String:
	return compile_graph([
		{"id": "world", "op": "WorldPosition", "properties": {}, "inputs": {}},
		{"id": "result", "op": "TransformPosition", "properties": properties,
			"inputs": {"Input": {"source": "world", "output": 0, "mask": []}}}
	])

func screen_to_world_code(x: float, y: float) -> String:
	var source := "return mul(float4(%s, %s, 100, 1), DFHackToFloat(ResolvedView.ScreenToWorld)).xyz * 0.002 + 0.5;" % [x, y]
	var slots: Array = []
	for i in 4:
		slots.append({"builtin": "ScreenToWorldRow%d" % i, "width": 4, "used": true})
	var common := {"inputs": slots, "outputs": [{"width": 3}],
		"body": "nbout0 = (nbin0 * %.8f + nbin1 * %.8f + nbin2 * 100.0 + nbin3).xyz * 0.002 + vec3(0.5);" % [x, y]}
	var program := common.duplicate()
	program.stage = "fragment"
	var vertex := common.duplicate()
	vertex.stage = "vertex"
	program.stages = {"vertex": vertex, "fragment": program.duplicate()}
	return compile_graph([{"id": "result", "op": "Custom", "properties": {"Code": source}, "inputs": {}}], {source.sha256_text(): program}, true)

func draw(viewport: SubViewport, expected: Vector3, label: String) -> void:
	viewport.render_target_update_mode = SubViewport.UPDATE_ONCE
	await process_frame
	RenderingServer.force_draw(false)
	var c := viewport.get_texture().get_image().get_pixel(16, 16)
	var rgb := Vector3(c.r, c.g, c.b)
	check(rgb.distance_to(expected) < 0.004, "%s expected %s, got %s" % [label, expected, rgb])

func run() -> void:
	var local := "TRANSFORMPOSSOURCE_Local"
	var world := "TRANSFORMPOSSOURCE_World"
	var implicit := transform_code({"TransformSourceType": world})
	var explicit := transform_code({"TransformSourceType": world, "TransformType": local})
	check(implicit == explicit and implicit.contains("nb_has_component_transform ? inverse(nb_component_to_world) : nb_instance_world_to_local"), "World positions default to the component with a standalone instance fallback")
	check(transform_code({"TransformSourceType": world, "TransformType": "TRANSFORMPOSSOURCE_Instance"}).contains("nb_instance_world_to_local * vec4("), "An explicit instance destination uses the instance transform")
	check(transform_code({}) == transform_code({"TransformSourceType": local, "TransformType": local}), "Both omitted position spaces default to local")
	var forward := transform_code({"TransformType": world})
	check(forward.contains("nb_component_to_world : nb_instance_local_to_world") and not forward.contains("nb_instance_world_to_local * vec4("), "The explicit world destination converts the component position in the opposite direction")

	var source := "return (GetPrimitiveData(Parameters).LocalObjectBoundsMax - GetPrimitiveData(Parameters).LocalObjectBoundsMin) * 0.01;"
	var program := {"stage": "fragment", "inputs": [
		{"builtin": "LocalObjectBoundsMax", "width": 3, "used": true},
		{"builtin": "LocalObjectBoundsMin", "width": 3, "used": true}
	], "outputs": [{"width": 3}], "body": "nbout0 = (nbin0 - nbin1) * 0.01;"}
	var code := compile_graph([{"id": "result", "op": "Custom", "properties": {"Code": source}, "inputs": {}}], {source.sha256_text(): program})
	check(code.contains("nb_mesh_bounds_min") and code.contains("nb_mesh_bounds_size"), "A translated Custom expression reads the live primitive bounds")
	if not code.contains("nb_mesh_bounds_min"):
		quit(1)
		return
	var shader := Shader.new()
	shader.code = code
	var material := ShaderMaterial.new()
	material.shader = shader
	material.set_shader_parameter("nb_mesh_bounds_min", Vector3.ZERO)
	material.set_shader_parameter("nb_mesh_bounds_size", Vector3.ZERO)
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
	quad.material_override = material
	viewport.add_child(quad)
	var renderer := {"materials": [material]}
	var local_bounds := {"valid": true, "min_cm": [-11.0, -21.0, -22.0], "max_cm": [9.0, 9.0, 38.0]}
	var context := {"verified": true, "primitive_local_bounds_cm": local_bounds}
	var errors: Array = NBNativeRendererGeometry.primitive_bounds(renderer, context)
	check(errors.is_empty(), "Binding verified bounds produces no diagnostics")
	check(Vector3(material.get_shader_parameter("nb_mesh_bounds_min")).is_equal_approx(Vector3(-0.21, -0.22, -0.09)), "The source upper X bound maps to the lower Godot Z bound")
	await draw(viewport, Vector3(0.2, 0.3, 0.6), "First draw")
	local_bounds["max_cm"] = [29.0, 29.0, -12.0]
	NBNativeRendererGeometry.primitive_bounds(renderer, context)
	await draw(viewport, Vector3(0.4, 0.5, 0.1), "Second draw with updated bounds")
	var perspective := screen_to_world_code(25.0, 50.0)
	check(perspective.count("nb_screen_to_world_row(") >= 9, "Both stages use the live screen-to-world matrix")
	if perspective.contains("nb_screen_to_world_row("):
		shader.code = perspective
		camera.fov = 90.0
		await draw(viewport, Vector3(0.5, 0.55, 0.60), "Perspective screen coordinates at 100 cm")
		camera.position = Vector3.RIGHT
		camera.rotation.y = PI / 2.0
		quad.rotation.y = PI / 2.0
		await draw(viewport, Vector3(0.55, 0.5, 0.60), "Perspective after moving and turning the camera")
		camera.position = Vector3.BACK
		camera.rotation = Vector3.ZERO
		quad.rotation = Vector3.ZERO
		camera.projection = Camera3D.PROJECTION_ORTHOGONAL
		camera.size = 4.0
		shader.code = screen_to_world_code(0.25, 0.5)
		await draw(viewport, Vector3(0.5, 0.60, 0.70), "Orthographic XY is independent of the linear depth")
	viewport.free()
	print("Receiver materials | checks %d | failures %d" % [checks, failures])
	quit(1 if failures else 0)
