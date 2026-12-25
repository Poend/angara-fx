extends SceneTree
## Equivalent attribute and direct connections must generate the same vertex and fragment programs.
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
var checks := 0
var failures := 0

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", label)

func wire(id: String) -> Dictionary:
	return {"source":id, "output":0, "mask":[]}

func document() -> Resource:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel":"MSM_DefaultLit", "BlendMode":"BLEND_Translucent",
		"MaterialDomain":"MD_Surface"}
	graph.nodes.assign([
		{"id":"base", "op":"Constant3Vector", "properties":{"Constant":[0.21,0.42,0.13]}, "inputs":{}},
		{"id":"bright", "op":"Constant3Vector", "properties":{"Constant":[4.0,1.25,0.03]}, "inputs":{}},
		{"id":"move", "op":"Constant3Vector", "properties":{"Constant":[3.0,1.0,0.0]}, "inputs":{}},
		{"id":"axis", "op":"Constant3Vector", "properties":{"Constant":[0.0,0.0,1.0]}, "inputs":{}},
		{"id":"fade", "op":"Constant", "properties":{"R":0.35}, "inputs":{}},
		{"id":"override", "op":"Constant", "properties":{"R":0.73}, "inputs":{}},
		{"id":"rim", "op":"Fresnel", "properties":{}, "inputs":{}},
	])
	graph.outputs = {"BaseColor":wire("base"), "EmissiveColor":wire("bright"), "Opacity":wire("fade"),
		"Roughness":wire("override"), "WorldPositionOffset":wire("move")}
	return graph

func compare(graph: Resource, direct: Resource, label: String, options := {}) -> void:
	var before: Dictionary = graph.outputs.duplicate(true)
	var expected := NBNativeMaterialCompiler.compile(direct, {}, options, {})
	var compiled := NBNativeMaterialCompiler.compile(graph, {}, options, {})
	check(expected.diagnostics.is_empty() and not expected.shader_code.is_empty(), label + " direct pins")
	check(compiled.diagnostics.is_empty() and not compiled.shader_code.is_empty(), label + " attribute pins")
	check(compiled.shader_code == expected.shader_code, label + " shader matches direct connections")
	check(compiled.used_operations == expected.used_operations, label + " operation traversal")
	check(compiled.uniforms == expected.uniforms, label + " material bindings")
	check(graph.outputs == before, label + " imported graph remains intact")

func as_attributes(direct: Resource) -> Resource:
	var graph := direct.duplicate(true)
	graph.material_properties.bUseMaterialAttributes = true
	graph.nodes.append({"id":"attributes", "op":"MakeMaterialAttributes",
		"properties":{}, "inputs":direct.outputs.duplicate(true)})
	graph.outputs = {"MaterialAttributes":wire("attributes")}
	return graph

func _initialize() -> void:
	var direct := document()
	var made := as_attributes(direct)
	compare(made, direct, "Translucent surface")
	compare(made, direct, "Embedded surface", {"embedded":true, "render_pass":"native_surface"})
	var modified := made.duplicate(true)
	modified.nodes.append({"id":"replaced", "op":"SetMaterialAttributes", "properties":{},
		"inputs":{"MaterialAttributes":wire("attributes"), "Opacity":wire("override")}})
	modified.outputs.MaterialAttributes = wire("replaced")
	var changed := direct.duplicate(true)
	changed.outputs.Opacity = wire("override")
	compare(modified, changed, "Override one pin and inherit the rest")
	var lit := document()
	lit.material_properties.BlendMode = "BLEND_Opaque"
	lit.outputs.erase("Opacity")
	lit.outputs.Normal = wire("axis")
	lit.outputs.EmissiveColor = wire("rim")
	lit.outputs.PixelDepthOffset = wire("fade")
	compare(as_attributes(lit), lit, "Surface normal and depth", {"implicit_fresnel_pixel_normal":true})
	var slab := document()
	slab.outputs.erase("WorldPositionOffset")
	var front := slab.duplicate(true)
	front.nodes.append({"id":"slab", "op":"SubstrateSlabBSDF", "properties":{},
		"inputs":{"DiffuseAlbedo":wire("base"), "EmissiveColor":wire("bright"),
			"Coverage":wire("fade"), "Roughness":wire("override")}})
	front.outputs = {"FrontMaterial":wire("slab")}
	compare(front, slab, "Front material outputs")
	compare(made, direct, "Repeat after other graphs")
	print("Material attribute root checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
