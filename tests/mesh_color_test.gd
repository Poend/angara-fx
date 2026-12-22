extends SceneTree
## Check the independent mesh, particle, and component inputs in a real draw.
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const Renderer = preload("res://addons/angara_fx/document/nb_renderer.gd")
var checks := 0
var failures := 0
var viewport: SubViewport
var player: Player
var mesh: ArrayMesh

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error("FAIL " + label)

func seal(nodes: Array) -> ShaderMaterial:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel":"MSM_Unlit", "BlendMode":"BLEND_Opaque", "MaterialDomain":"MD_Surface"}
	graph.nodes.assign(nodes)
	graph.outputs = {"EmissiveColor":{"source":"out"}}
	graph.parameters = {"scalar":{}, "vector":{}, "texture":{}, "static_switch":{}, "static_component_mask":{}}
	var result: Dictionary = NBNativeMaterialCompiler.compile(graph, {}, {"embedded":true}, {})
	check(result.get("diagnostics", []).is_empty() and not str(result.get("shader_code", "")).is_empty(), "Mesh material diagnostics %s" % [result.get("diagnostics", [])])
	result.graph = graph
	var material := ShaderMaterial.new()
	material.shader = Shader.new()
	material.shader.code = result.shader_code
	for key in result.uniforms:
		material.set_shader_parameter(key, result.uniforms[key])
	material.set_meta("angara_fx_material_program", NBNativeMaterialPrograms.seal(result))
	return material

func create(material: Material) -> Dictionary:
	var source := Renderer.new()
	source.renderer_type = "MeshRenderer"
	var renderer: Dictionary = NBNativeRendererGeometry.create_renderer(player, source, 0, {"mesh":mesh, "materials":[material]}, 0)
	var multimesh: MultiMesh = renderer.instance.multimesh
	multimesh.instance_count = 1
	multimesh.set_instance_transform(0, Transform3D(Basis.IDENTITY, Vector3(0.1, 0, 0)))
	player._emitters.append({"renderers":[renderer]})
	return renderer

func clear_renderer(renderer: Dictionary) -> void:
	player._emitters.clear()
	renderer.instance.free()

func draw(expected: Vector3, label: String) -> void:
	viewport.render_target_update_mode = SubViewport.UPDATE_ONCE
	await process_frame
	RenderingServer.force_draw(false)
	var color := viewport.get_texture().get_image().get_pixel(16, 16)
	var rgb := Vector3(color.r, color.g, color.b)
	check(rgb.distance_to(expected) < 0.006, "%s expected %s, got %s" % [label, expected, rgb])

func position_material(target: String) -> ShaderMaterial:
	var properties := {"TransformSourceType":"TRANSFORMPOSSOURCE_World"}
	if not target.is_empty():
		properties.TransformType = target
	return seal([
		{"id":"world", "op":"Constant3Vector", "properties":{"Constant":[40.0, 50.0, 60.0]}, "inputs":{}},
		{"id":"local", "op":"TransformPosition", "properties":properties, "inputs":{"Input":{"source":"world"}}},
		{"id":"scale", "op":"Constant", "properties":{"R":0.01}, "inputs":{}},
		{"id":"out", "op":"Multiply", "properties":{}, "inputs":{"A":{"source":"local"}, "B":{"source":"scale"}}}
	])

func run() -> void:
	viewport = SubViewport.new()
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
	player = Player.new()
	player.autoplay = false
	viewport.add_child(player)
	# This fixture writes the multimesh and attribute texture directly. The
	# player would otherwise clear them on every tick with no simulated particles.
	player.set_process(false)
	var arrays := QuadMesh.new().get_mesh_arrays()
	var colors := PackedColorArray()
	colors.resize(arrays[Mesh.ARRAY_VERTEX].size())
	colors.fill(Color(0.2, 0.4, 0.0, 1.0))
	arrays[Mesh.ARRAY_COLOR] = colors
	mesh = ArrayMesh.new()
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
	var renderer := create(seal([
		{"id":"vertex", "op":"VertexColor", "inputs":{}, "properties":{}},
		{"id":"particle", "op":"ParticleColor", "inputs":{}, "properties":{}},
		{"id":"out", "op":"Add", "inputs":{"A":{"source":"vertex"}, "B":{"source":"particle"}}, "properties":{}}
	]))
	check(renderer.attributes_supported, "The compiled graph requests particle attributes")
	check(not renderer.instance.multimesh.use_colors, "No automatic color modulation on sealed meshes")
	renderer.attributes_image.set_pixel(5, 0, Color(0.4, 0.1, 0.25, 1.0))
	renderer.attributes_texture.update(renderer.attributes_image)
	await draw(Vector3(0.6, 0.5, 0.25), "Vertex color plus independent particle color")
	renderer.attributes_image.set_pixel(5, 0, Color(0.0, 0.0, 0.5, 0.0))
	renderer.attributes_texture.update(renderer.attributes_image)
	await draw(Vector3(0.2, 0.4, 0.5), "Changing the particle tint preserves the mesh channels")
	clear_renderer(renderer)
	renderer = create(StandardMaterial3D.new())
	check(renderer.instance.multimesh.use_colors, "Unsealed materials retain Godot instance colors")
	clear_renderer(renderer)
	player.position = Vector3(0.2, 0.3, -0.1)
	renderer = create(position_material(""))
	NBNativeEffectController.sync_primitive_bounds(player)
	await draw(Vector3(0.3, 0.3, 0.3), "World to component position")
	player.scale = Vector3(2.0, 0.5, 1.5)
	NBNativeEffectController.sync_primitive_bounds(player)
	await draw(Vector3(0.2, 0.15, 0.6), "Nonuniform scale on the component")
	clear_renderer(renderer)
	renderer = create(position_material("TRANSFORMPOSSOURCE_Instance"))
	NBNativeEffectController.sync_primitive_bounds(player)
	await draw(Vector3(0.4, 0.4, 0.6), "Explicit instance position ignores the component")
	clear_renderer(renderer)
	viewport.free()
	print("Mesh channels | checks %d | failures %d" % [checks, failures])
	quit(1 if failures else 0)
