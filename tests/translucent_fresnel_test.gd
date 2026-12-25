extends SceneTree
## Implicit Fresnel reads the shaded normal, including the imported mesh tangent basis.
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
const EARLY := "vec3 nb_pixel_world_normal ="
const MESH_Y := "(nb_renderer_kind == 3 ? -nb_view_binormal : nb_view_binormal)"
const FALLBACK := "fresnel_uses_interpolated_world_normal_with_connected_material_normal"
var checks := 0
var failures := 0

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", label)

func wire(id: String) -> Dictionary:
	return {"source":id, "output":0, "mask":[]}

func document(blend := "BLEND_Translucent") -> Resource:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel":"MSM_Unlit", "BlendMode":blend, "MaterialDomain":"MD_Surface"}
	graph.nodes.assign([
		{"id":"angle", "op":"ScalarParameter", "properties":{"ParameterName":"Curve", "DefaultValue":3.0}, "inputs":{}},
		{"id":"tilt", "op":"VectorParameter", "properties":{"ParameterName":"Normal", "DefaultValue":[0.2,-0.7,0.6,0.0]}, "inputs":{}},
		{"id":"rim", "op":"Fresnel", "properties":{}, "inputs":{"ExponentIn":wire("angle")}},
		{"id":"other", "op":"Fresnel", "properties":{}, "inputs":{}},
		{"id":"ior", "op":"Constant", "properties":{"R":1.33}, "inputs":{}},
	])
	graph.outputs = {"Normal":wire("tilt"), "EmissiveColor":wire("rim"), "Opacity":wire("other")}
	return graph

func compiled(graph: Resource, options := {}) -> Dictionary:
	var result := NBNativeMaterialCompiler.compile(graph, {}, options, {})
	check(result.diagnostics.is_empty() and not result.shader_code.is_empty(),
		"Compile %s %s %s" % [graph.material_properties.BlendMode, options.get("render_pass", "spatial"), result.diagnostics])
	return result

func _initialize() -> void:
	for mode in ["BLEND_Translucent", "BLEND_Additive", "BLEND_AlphaComposite"]:
		for pass_name in ["surface", "native_surface", "distortion"]:
			var graph := document(mode)
			var options := {"render_pass":pass_name, "embedded":pass_name != "surface"}
			if pass_name == "distortion":
				graph.outputs.Refraction = wire("ior")
			var label: String = mode + " " + pass_name
			var result := compiled(graph, options)
			var shader: String = result.shader_code
			var use := shader.find("dot(nb_pixel_world_normal,")
			check(shader.count(EARLY) == 1 and use > shader.find(EARLY), label + " computes one early normal")
			check(shader.get_slice(EARLY, 1).get_slice(";", 0).contains(MESH_Y), label + " mesh tangent handedness")
			check(not result.requirements.has(FALLBACK), label + " removes the geometric fallback")
			var again := compiled(graph, options.duplicate())
			check(result.shader_code == again.shader_code and result.parameter_bindings == again.parameter_bindings,
				label + " stable names and bindings")
	var world := document()
	world.material_properties.bTangentSpaceNormal = false
	world.material_properties.TwoSided = true
	var world_code: String = compiled(world).shader_code
	check(world_code.contains(EARLY + " normalize(nb_to_godot_direction("), "World normal skips tangent space")
	check(world_code.contains("dot((nb_pixel_world_normal * (FRONT_FACING ? 1.0 : -1.0)),"),
		"Flip the two-sided shaded normal exactly once")
	var explicit := document()
	for node in explicit.nodes:
		if node.op == "Fresnel":
			node.inputs.Normal = wire("tilt")
	var supplied: String = compiled(explicit).shader_code
	check(not supplied.contains(EARLY) and supplied.contains("dot(nb_to_godot_direction("),
		"Explicit world input bypasses implicit normal evaluation")
	var flat := document()
	flat.outputs.erase("Normal")
	var flat_code: String = compiled(flat).shader_code
	check(not flat_code.contains(EARLY) and flat_code.contains("dot(normalize(nb_original_world_normal),"),
		"Unwired normal retains the geometric normal")
	var vertex := document()
	vertex.outputs.WorldPositionOffset = wire("rim")
	var invalid := NBNativeMaterialCompiler.compile(vertex, {}, {}, {})
	check(str(invalid.diagnostics).contains("fresnel_pixel_normal"), "Implicit Fresnel remains invalid in vertex code")
	for mode in ["BLEND_Opaque", "BLEND_Masked"]:
		var opaque := document(mode)
		var previous := compiled(opaque)
		check(not previous.shader_code.contains(EARLY) and previous.requirements.has(FALLBACK),
			mode + " keeps the deferred mesh adapter")
		var adapter := compiled(opaque, {"implicit_fresnel_pixel_normal":true})
		check(adapter.shader_code.contains(EARLY) and not adapter.shader_code.contains(MESH_Y),
			mode + " lets the adapter apply the mesh sign")
	print("Translucent Fresnel checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
