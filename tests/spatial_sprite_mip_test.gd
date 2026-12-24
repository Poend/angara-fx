extends SceneTree
## A spatial draw uses the Forward+ sampler even when a sprite faces the camera.
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
const TEX := "/Game/Tests/Surface.Surface"
var checks := 0
var failures := 0

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error("FAIL " + label)

func build(pass_name: String, levels: int = 7, limit: int = 8, explicit: bool = false,
		filter: String = "AnisotropicPoint", blend: String = "BLEND_Masked") -> String:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel":"MSM_Unlit", "BlendMode":blend, "MaterialDomain":"MD_Surface"}
	graph.parameters = {"scalar":{}, "vector":{}, "texture":{}, "static_switch":{}, "static_component_mask":{}}
	graph.texture_dependencies = {TEX:{"class":"Texture2D", "status":"exported", "source_path":TEX,
		"srgb":false, "address_x":"TA_WRAP", "address_y":"TA_WRAP", "filter":"TF_DEFAULT",
		"effective_sampler_filter":filter, "source_max_anisotropy":limit, "view_mip_count":levels}}
	var props := {"Texture":TEX}
	if explicit:
		props.merge({"MipValueMode":"TMVM_MipLevel", "ConstMipValue":0})
	graph.nodes.assign([{"id":"sample", "op":"TextureSample", "inputs":{}, "properties":props}])
	graph.outputs = {"EmissiveColor":{"source":"sample", "output":0, "mask":[0,1,2]}}
	var image := Image.create(64, 64, levels > 1, Image.FORMAT_RGBA8)
	image.fill(Color.WHITE)
	if levels > 1:
		image.generate_mipmaps()
	var opts := {"embedded":true, "values":{"t0":ImageTexture.create_from_image(image)}}
	if not pass_name.is_empty():
		opts[pass_name] = true
	var result := NBNativeMaterialCompiler.compile(graph, {}, opts, {})
	check(result.diagnostics.is_empty(), "Compile sprite sample %s" % [result.diagnostics])
	return result.shader_code

func _initialize() -> void:
	for blend in ["BLEND_Masked", "BLEND_Opaque"]:
		var code := build("spatial_sprite", 7, 8, false, "AnisotropicPoint", blend)
		check("FRAGCOORD.x / vec2(textureSize(t0, 0))" in code, "Probe the spatial sampler")
		check("1.859375, 2.4609375" in code and "2.75, 3.40234375" in code, "Recognize both sampler limits")
		check("? -0.25 : 0.0" in code, "Only correct the measured response")
		check("_dx = abs(dFdx(" not in code, "Retain the spatial correction on screen-aligned derivatives")
	var native := build("native_sprite")
	check("gl_FragCoord.x" in native and "_dx = abs(dFdx(" in native, "Preserve the compositor axis check")
	check("2.75, 3.40234375" not in native, "Keep the extra signature spatial only")
	check("nb_view_bias_" not in build(""), "Leave non-sprite materials untouched")
	check("nb_view_bias_" not in build("spatial_sprite", 1), "Single-level view")
	check("nb_view_bias_" not in build("spatial_sprite", 7, 4), "Other anisotropy")
	check("nb_view_bias_" not in build("spatial_sprite", 7, 8, false, "Trilinear"), "Non-anisotropic filter")
	var level := build("spatial_sprite", 7, 8, true)
	check("nb_view_bias_" not in level and "textureLod(t0," in level, "Explicit mip level")
	print("Spatial sprite mip checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
