extends SceneTree
## Verify the imported tangent frame and fallback orientation on the same receiver.
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
const SceneReceiver = preload("res://addons/angara_fx/runtime/scene_receiver.gd")
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error("FAIL " + label)

func make_material(lit: bool, receiver: bool) -> ShaderMaterial:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel": "MSM_DefaultLit" if lit else "MSM_Unlit",
		"BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface", "scene_receiver_occlusion": receiver}
	graph.nodes.assign([
		{"id": "axis", "op": "Constant3Vector", "properties": {"Constant": [0.0, 0.8, 0.6]}, "inputs": {}},
		{"id": "world", "op": "Transform", "properties": {"TransformSourceType": "TRANSFORMSOURCE_Tangent",
			"TransformType": "TRANSFORM_World"}, "inputs": {"Input": {"source": "axis"}}},
		{"id": "half", "op": "Multiply", "properties": {"ConstB": 0.5}, "inputs": {"A": {"source": "world"}}},
		{"id": "rgb", "op": "Add", "properties": {"ConstB": 0.5}, "inputs": {"A": {"source": "half"}}}
	])
	graph.outputs = {"EmissiveColor": {"source": "rgb"}}
	if lit:
		graph.outputs.Normal = {"source": "axis"}
	graph.parameters = {"scalar": {}, "vector": {}, "texture": {}, "static_switch": {}, "static_component_mask": {}}
	var result: Dictionary = NBNativeMaterialCompiler.compile(graph, {}, {"embedded": true}, {})
	check(result.diagnostics.is_empty(), "Compile receiver graph %s" % [result.diagnostics])
	var material := ShaderMaterial.new()
	material.shader = Shader.new()
	material.shader.code = result.shader_code
	for key in result.uniforms:
		material.set_shader_parameter(key, result.uniforms[key])
	return material

func make_mesh(material: ShaderMaterial) -> ArrayMesh:
	var mesh := ArrayMesh.new()
	for i in 4:
		var arrays := QuadMesh.new().get_mesh_arrays()
		var vertices: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX]
		var tangents: PackedFloat32Array = arrays[Mesh.ARRAY_TANGENT]
		var custom := PackedFloat32Array()
		for vertex in vertices.size():
			vertices[vertex].x += i - 1.5
			tangents[vertex * 4] = 1.0
			tangents[vertex * 4 + 1] = 0.0
			tangents[vertex * 4 + 2] = 0.0
			tangents[vertex * 4 + 3] = -1.0 if i == 1 else 1.0
			custom.append_array(PackedFloat32Array([0, 0, 0, -1 if i == 3 else 0]))
		arrays[Mesh.ARRAY_VERTEX] = vertices
		arrays[Mesh.ARRAY_TANGENT] = tangents
		arrays[Mesh.ARRAY_CUSTOM1] = custom
		mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays, [], {}, Mesh.ARRAY_CUSTOM_RGBA_FLOAT << Mesh.ARRAY_FORMAT_CUSTOM1_SHIFT)
		mesh.surface_set_material(i, material)
	# Surface mappings are keyed by surface index, independent of slot order.
	mesh.set_meta("surface_slot_mapping", [
		{"surface_index": 2, "render_basis_preserved": false},
		{"surface_index": 0, "render_basis_preserved": true},
		{"surface_index": 3, "render_basis_preserved": true},
		{"surface_index": 1, "render_basis_preserved": true}
	])
	return mesh

func run() -> void:
	var viewport := SubViewport.new()
	viewport.size = Vector2i(128, 32)
	viewport.own_world_3d = true
	viewport.use_hdr_2d = true
	viewport.render_target_update_mode = SubViewport.UPDATE_DISABLED
	root.add_child(viewport)
	var camera := Camera3D.new()
	camera.environment = Environment.new()
	camera.environment.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	camera.environment.ambient_light_source = Environment.AMBIENT_SOURCE_DISABLED
	camera.environment.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
	camera.projection = Camera3D.PROJECTION_ORTHOGONAL
	camera.size = 1.0
	camera.position.z = 1.0
	viewport.add_child(camera)
	for lit in [false, true]:
		var ordinary := make_material(lit, false)
		check(not ordinary.shader.code.contains("nb_receiver_source_basis"), "Ordinary shaders retain their existing mesh adapter")
		var shared := make_material(lit, true)
		var receiver := SceneReceiver.new()
		receiver.mesh = make_mesh(shared)
		viewport.add_child(receiver)
		viewport.render_target_update_mode = SubViewport.UPDATE_ONCE
		await process_frame
		RenderingServer.force_draw(false)
		var frame := viewport.get_texture().get_image()
		for i in 4:
			var bound := receiver.get_active_material(i) as ShaderMaterial
			check(bound != shared and bound.get_shader_parameter("nb_receiver_source_basis") == (i != 2), "Basis metadata for surface %d" % i)
			var color := frame.get_pixel(i * 32 + 16, 16)
			# Source crosses reverse under (Y,Z,-X). A regenerated Godot basis
			# already has the local sign. Masked source tangents contribute zero.
			var expected := Vector3(0.2, 0.5, [0.1, 0.9, 0.9, 0.5][i])
			check(Vector3(color.r, color.g, color.b).distance_to(expected) < 0.004,
				"Lit %s surface %d expected %s, got %s" % [lit, i, expected, color])
		check(not shared.get_shader_parameter("nb_receiver_source_basis"), "Shared source material stays unmodified")
		receiver.free()
	viewport.free()
	print("Receiver basis | checks %d | failures %d" % [checks, failures])
	quit(1 if failures else 0)
