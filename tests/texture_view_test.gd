extends SceneTree
## The first imported mip can already be below the original asset's top level.
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
const TEX := "/Game/Tests/Mips.Mips"
var checks := 0
var failures := 0

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error("FAIL " + label)

func texture(width: int) -> Texture2D:
	var img := Image.create(width, width, true, Image.FORMAT_RGBA8)
	img.fill(Color(0.5, 0.25, 0.125, 1.0))
	img.generate_mipmaps()
	return ImageTexture.create_from_image(img)

func compile_view(tex: Texture2D, first: int, request: int) -> String:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel":"MSM_Unlit", "BlendMode":"BLEND_Translucent", "MaterialDomain":"MD_Surface"}
	graph.parameters = {"scalar":{}, "vector":{}, "texture":{}, "static_switch":{}, "static_component_mask":{}}
	graph.texture_dependencies = {TEX:{"class":"Texture2D", "status":"exported", "source_path":TEX, "source_package_sha256":"01234567",
		"srgb":false, "address_x":"TA_WRAP", "address_y":"TA_WRAP", "filter":"TF_DEFAULT"}}
	graph.nodes.assign([{"id":"color", "op":"TextureSample", "inputs":{}, "properties":{"Texture":TEX, "MipValueMode":"TMVM_MipLevel", "ConstMipValue":request}}])
	graph.outputs = {"EmissiveColor":{"source":"color", "output":0, "mask":[0,1,2]}}
	var observation := {TEX:{"first_resident_asset_mip":first, "resident_mips":5, "resource_state_valid":true, "source_package_sha256":"01234567"}}
	var result: Dictionary = NBNativeMaterialCompiler.compile(graph, {}, {"embedded":true, "values":{"t0":tex}, "verified_residency":observation}, {})
	check(result.diagnostics.is_empty(), "Compile mip sample %s" % [result.diagnostics])
	for line in String(result.shader_code).split("\n"):
		if line.contains("textureLod(t0,"):
			return line.substr(line.rfind(", ") + 2).get_slice(")", 0)
	return "missing"

func check_object_sampler(tex: Texture2D, operation: String) -> void:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel":"MSM_Unlit", "BlendMode":"BLEND_Opaque", "MaterialDomain":"MD_Surface"}
	graph.parameters = {"scalar":{}, "vector":{}, "texture":{}, "static_switch":{}, "static_component_mask":{}}
	graph.texture_dependencies = {TEX:{"class":"Texture2D","status":"exported","source_path":TEX,
		"srgb":false,"address_x":"TA_WRAP","address_y":"TA_WRAP","filter":"TF_DEFAULT"}}
	graph.nodes.assign([
		{"id":"normal","op":operation,"inputs":{},"properties":{"Texture":TEX,"SamplerType":"SAMPLERTYPE_Normal","ParameterName":"Detail"}},
		{"id":"sample","op":"TextureSample","inputs":{"TextureObject":{"source":"normal","output":0}},
			"properties":{"SamplerType":"SAMPLERTYPE_Color"}}])
	graph.outputs = {"EmissiveColor":{"source":"sample","output":0,"mask":[0,1,2]}}
	var compiled: Dictionary = NBNativeMaterialCompiler.compile(graph,{},{"embedded":true,
		"values":{"t0":tex},"native_texture_formats":{TEX:"PF_BC5"}},{})
	check(compiled.diagnostics.is_empty(),"Compile connected texture input %s" % [compiled.diagnostics])
	check("= nb_decode_normal(" in compiled.shader_code,"Decode the normal from "+operation)
	check(graph.nodes[1].properties.SamplerType=="SAMPLERTYPE_Color","Preserve the sample's own defaults")

func check_tangent_projection() -> void:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel":"MSM_Unlit", "BlendMode":"BLEND_Opaque", "MaterialDomain":"MD_Surface"}
	graph.parameters = {"scalar":{}, "vector":{}, "texture":{}, "static_switch":{}, "static_component_mask":{}}
	graph.nodes.assign([
		{"id":"view","op":"CameraVectorWS","inputs":{},"properties":{}},
		{"id":"surface","op":"Transform","inputs":{"Input":{"source":"view","output":0}},
			"properties":{"TransformSourceType":"TRANSFORMSOURCE_World","TransformType":"TRANSFORM_Tangent"}}])
	graph.outputs = {"EmissiveColor":{"source":"surface","output":0,"mask":[0,1,2]}}
	var compiled: Dictionary = NBNativeMaterialCompiler.compile(graph,{},{"embedded":true},{})
	check(compiled.diagnostics.is_empty(),"Compile camera direction projection %s" % [compiled.diagnostics])
	check("transpose(mat3(nb_view_tangent" in compiled.shader_code,"Project onto the interpolated tangent basis")

func _initialize() -> void:
	check_tangent_projection()
	for operation in ["TextureObject","TextureObjectParameter"]:
		check_object_sampler(texture(16),operation)
	for imported in [0, 2]:
		var source := texture(64)
		source.set_meta("angara_fx_native_texture", {"first_source_mip":imported, "mip_count":7, "source_path":TEX, "package_sha256":"01234567"})
		var tail := texture(16)
		tail.set_meta("_nb_view_source", source)
		tail.set_meta("_nb_view_level", 2)
		for request in [0, 1, 9]:
			var physical := mini(request, 4)
			var full_shader := compile_view(source, imported + 2, request)
			var resident_shader := compile_view(tail, imported + 2, request)
			check(full_shader == "%d.0" % (2 + physical), "Source mip %d and request %d give full LOD %s" % [imported, request, full_shader])
			check(resident_shader == "%d.0" % physical, "Source mip %d and request %d give view LOD %s" % [imported + 2, request, resident_shader])
	print("Resident texture checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
