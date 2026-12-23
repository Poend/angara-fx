extends SceneTree
## Preserve the source vertex and per-mesh UV bindings through a composed Niagara draw.
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
var checks := 0
var failures := 0

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error("FAIL " + label)

func make_material(texture: Texture2D, channels: int, fallback: bool) -> ShaderMaterial:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel":"MSM_Unlit", "BlendMode":"BLEND_Translucent", "MaterialDomain":"MD_Surface"}
	graph.nodes.assign([
		{"id":"coord", "op":"TextureCoordinate", "properties":{"CoordinateIndex":3}, "inputs":{}},
		{"id":"height", "op":"ParticleRandom", "properties":{}, "inputs":{}},
		{"id":"bump", "op":"BumpOffset", "properties":{}, "inputs":{"Height":{"source":"height"}, "Coordinate":{"source":"coord"}}},
		{"id":"random", "op":"PerInstanceRandom", "properties":{}, "inputs":{}},
		{"id":"wpo", "op":"Add", "properties":{}, "inputs":{"A":{"source":"coord"}, "B":{"source":"random"}}}
	])
	graph.outputs = {"EmissiveColor":{"source":"bump", "mask":[0,1,0]}, "WorldPositionOffset":{"source":"wpo", "mask":[0,1,0]}, "Opacity":{"source":"height"}}
	graph.parameters = {"scalar":{}, "vector":{}, "texture":{}, "static_switch":{}, "static_component_mask":{}}
	var result: Dictionary = NBNativeMaterialCompiler.compile(graph, {}, {"embedded":true}, {})
	check(result.diagnostics.is_empty(), "Surface compilation %s" % [result.diagnostics])
	var material := ShaderMaterial.new()
	material.shader = Shader.new()
	material.shader.code = result.shader_code
	for key in result.uniforms:
		material.set_shader_parameter(key, result.uniforms[key])
	result.graph = graph
	var seal: Dictionary = NBNativeMaterialPrograms.seal(result)
	# Old imports stored the bound sampler only on the authored material.
	seal.defaults.erase("nb_extra_uv")
	material.set_meta("angara_fx_material_program", seal)
	material.set_shader_parameter("nb_extra_uv", texture)
	material.set_shader_parameter("nb_extra_uv_enabled", true)
	material.set_shader_parameter("nb_extra_uv_channels", channels)
	material.set_shader_parameter("nb_uv1_fallback_to_uv0", fallback)
	return material

func verify_geometry(material: ShaderMaterial) -> void:
	var surface := []
	surface.resize(Mesh.ARRAY_MAX)
	surface[Mesh.ARRAY_VERTEX] = PackedVector3Array([Vector3.ZERO, Vector3.RIGHT, Vector3.UP])
	surface[Mesh.ARRAY_NORMAL] = PackedVector3Array([Vector3.BACK, Vector3.BACK, Vector3.BACK])
	surface[Mesh.ARRAY_CUSTOM1] = PackedFloat32Array([0,0,0,0, 0,0,0,-1, 0,0,0,0])
	surface[Mesh.ARRAY_TEX_UV] = PackedVector2Array([Vector2.ZERO, Vector2.RIGHT, Vector2.UP])
	surface[Mesh.ARRAY_INDEX] = PackedInt32Array([0, 2, 1])
	var node := Node3D.new()
	root.add_child(node)
	var batch := NBNativeCompositeRenderer.new()
	batch.configure(node, material, 0, 0.0)
	batch.update([{"transform":Transform3D.IDENTITY, "arrays":surface, "context_slot":0},
			{"transform":Transform3D.IDENTITY, "arrays":surface, "context_slot":1}], 0.0, null)
	var draw := batch.get_instance()
	check(draw != null and draw.mesh != null and draw.mesh.get_surface_count() == 1, "Two meshes share a draw")
	if draw != null and draw.mesh != null and draw.mesh.get_surface_count() == 1:
		var context: PackedFloat32Array = draw.mesh.surface_get_arrays(0)[Mesh.ARRAY_CUSTOM1]
		check(context.size() >= 24, "Composed mesh carries the geometry context")
		if context.size() >= 24:
			for i in 6:
				check(int(context[4 * i]) == int(i / 3.0) and int(context[4 * i + 2]) == i % 3, "Source vertex index %d" % i)
				check(context[4 * i + 3] == (-1.0 if i % 3 == 1 else 0.0), "Preserve zero tangent at source vertex %d" % i)
	batch.dispose()
	node.free()

func run() -> void:
	var contexts: Array[Dictionary] = []
	var textures: Array[Texture2D] = []
	for i in 2:
		var image := Image.create(3 * (i + 2), 1, false, Image.FORMAT_RGBAF)
		image.fill(Color(i, 1.0 - i, 0, 1))
		textures.append(ImageTexture.create_from_image(image))
		var source := make_material(textures[i], i + 2, i == 0)
		var values: Dictionary = NBNativeMaterialPrograms.current_values(source)
		check(values.get("nb_extra_uv") == textures[i], "Live source UV sampler %d" % i)
		var shader := source.shader.code
		check(shader.contains("CUSTOM1.w == -1.0"), "Restore the source tangent before interpolation")
		check(shader.contains("nb_renderer_kind == 3 ? -nb_view_binormal : nb_view_binormal") and not shader.contains("-dot(nb_view_binormal"), "BumpOffset uses the renderer tangent basis")
		check(shader.contains("nb_per_instance_random = 0.0") and shader.contains("clamp(nb_attributes.y"), "Material instance and particle random use separate inputs")
		contexts.append({"material":source, "renderer_kind":3, "subimage_size":Vector2.ONE, "dynamic_mask":0, "subimage_blend":false})
	var composed: Dictionary = NBNativeMaterialComposer.build(contexts, "surface", Graph)
	check(composed.get("supported", false), "Compose meshes %s" % [composed.get("errors", [])])
	if composed.get("supported", false):
		var batch: ShaderMaterial = composed.material
		var restored: Array = NBNativeMaterialPrograms.source_contexts(batch)
		for i in 2:
			var restored_material: ShaderMaterial = restored[i].material
			check(restored_material.get_shader_parameter("nb_extra_uv") == textures[i], "Reconstructed sampler %d" % i)
			check(restored_material.get_shader_parameter("nb_extra_uv_channels") == i + 2, "Reconstructed channel count %d" % i)
		for pass_name in ["surface", "native_surface"]:
			var pass_data: Dictionary = NBNativeMaterialComposer.build(restored, pass_name, Graph)
			var uniforms: Dictionary = pass_data.get("uniforms", {})
			var code: String = pass_data.get("shader_code", "")
			check(pass_data.get("supported", false) and code.contains("int(CUSTOM1.z)"), pass_name + " uses the original mesh vertex")
			check(code.contains("CUSTOM1.w == -1.0"), pass_name + " preserves zero tangents")
			for i in 2:
				var prefix := "nb_c%d_" % i
				check(uniforms.get(prefix + "extra_uv") == textures[i] and uniforms.get(prefix + "extra_uv_channels") == i + 2 and uniforms.get(prefix + "extra_uv_enabled") == true, pass_name + " retains source UV binding %d" % i)
				check(uniforms.get(prefix + "uv1_fallback_to_uv0") == (i == 0), pass_name + " retains fallback %d" % i)
		verify_geometry(batch)
	print("Particle coordinate checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)

func _initialize() -> void:
	run.call_deferred()
