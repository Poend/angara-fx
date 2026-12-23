extends SceneTree
## Verify reverse-Z occlusion for individual draws in a shared distortion pass.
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

func context(refract: bool, ignore_depth: bool) -> Dictionary:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Translucent",
		"MaterialDomain": "MD_Surface", "RefractionMethod": "RM_2DOffset", "bDisableDepthTest": ignore_depth}
	graph.nodes.assign([
		{"id": "color", "op": "Constant3Vector", "properties": {"Constant": [0.2, 0.3, 0.5]}, "inputs": {}},
		{"id": "offset", "op": "Constant2Vector", "properties": {"R": 0.01, "G": 0.0}, "inputs": {}},
		{"id": "opacity", "op": "Constant", "properties": {"R": 0.75}, "inputs": {}}
	])
	graph.outputs = {"EmissiveColor": {"source": "color"}, "Opacity": {"source": "opacity"}}
	if refract:
		graph.outputs.Refraction = {"source": "offset"}
	graph.parameters = {"scalar": {}, "vector": {}, "texture": {}, "static_switch": {}, "static_component_mask": {}}
	var compiled: Dictionary = NBNativeMaterialCompiler.compile(graph, {}, {"embedded": true}, {})
	check(compiled.diagnostics.is_empty(), "Compile surface %s" % [compiled.diagnostics])
	var material := ShaderMaterial.new()
	material.shader = Shader.new()
	material.shader.code = compiled.shader_code
	for key in compiled.uniforms:
		material.set_shader_parameter(key, compiled.uniforms[key])
	compiled.graph = graph
	material.set_meta("angara_fx_material_program", NBNativeMaterialPrograms.seal(compiled))
	return {"material": material, "renderer_kind": 1, "subimage_size": Vector2.ONE, "dynamic_mask": 0, "subimage_blend": false}

func verify(rd: RenderingDevice, refract: Array, disabled: Array) -> void:
	var contexts: Array[Dictionary] = []
	for i in refract.size():
		contexts.append(context(refract[i], disabled[i]))
	var batch: Dictionary = NBNativeMaterialComposer.build(contexts, "surface", Graph)
	check(batch.supported, "Ordered source surface %s" % [batch.errors])
	if not batch.supported:
		return
	var program: Dictionary = NBNativeMaterialDerived.distortion(batch.material, Graph)
	check(program.errors.is_empty(), "Compose distortion %s %s %s" % [refract, disabled, program.errors])
	if not program.errors.is_empty():
		return
	var fragment: String = program.fragment
	var uniform_depth := not disabled.has(true)
	var mixed := disabled.has(true) and disabled.has(false)
	check(fragment.contains("if(gl_FragCoord.z < textureLod(nb_depth_texture,SCREEN_UV,0.0).r)") == uniform_depth, "Pass-wide depth applies only to uniform depth testing")
	var body := fragment.substr(fragment.find("void main()"))
	for i in refract.size():
		var branch := body.split("if (nb_context_slot == %d)" % i)[-1].split("else if (nb_context_slot")[0]
		check(branch != body and branch.contains("if (FRAGCOORD.z < textureLod(nb_depth_texture, SCREEN_UV, 0.0).r)") == (mixed and not disabled[i]),
				"Depth policy for distortion slot %d" % i)
		if not refract[i]:
			check(branch.contains("discard;"), "A non-refractive slot contributes no distortion")
	var code := RDShaderSource.new()
	code.source_vertex = program.vertex
	code.source_fragment = fragment
	var spirv := rd.shader_compile_spirv_from_source(code)
	check(spirv.compile_error_vertex.is_empty(), spirv.compile_error_vertex)
	check(spirv.compile_error_fragment.is_empty(), spirv.compile_error_fragment)

func run() -> void:
	var rd := RenderingServer.create_local_rendering_device()
	check(rd != null, "Create Vulkan device")
	if rd != null:
		verify(rd, [true, true], [false, true])
		verify(rd, [true, true], [true, false])
		verify(rd, [false, true], [true, false])
		verify(rd, [true, false], [false, true])
		verify(rd, [true, true], [false, false])
		verify(rd, [true, true], [true, true])
		rd.free()
	print("Distortion depth | checks %d | failures %d" % [checks, failures])
	quit(1 if failures else 0)
