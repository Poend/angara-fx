extends SceneTree
## UE samples the bound resource's view even if a material instance changes its color space.
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const Renderer = preload("res://addons/angara_fx/document/nb_renderer.gd")
const EffectInput = preload("res://addons/angara_fx/document/nb_input.gd")
const DEFAULT := "/Game/Test/Default.Default"
const REPLACEMENT := "/Game/Test/Replacement.Replacement"
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", label)

func texture(srgb: bool) -> ImageTexture:
	var image := Image.create(4, 4, false, Image.FORMAT_RGBA8)
	image.fill(Color8(128, 64, 192, 255))
	var result := ImageTexture.create_from_image(image)
	result.set_meta("angara_fx_native_texture", {"srgb":srgb, "native_format":"PF_R8G8B8A8", "source_path":REPLACEMENT})
	return result

func compile_view(sampler: String, srgb: bool, as_object: bool, format: String) -> void:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel":"MSM_Unlit", "BlendMode":"BLEND_Opaque", "MaterialDomain":"MD_Surface"}
	graph.parameters = {"scalar":{}, "vector":{}, "texture":{"Layer":REPLACEMENT}, "static_switch":{}, "static_component_mask":{}}
	for key in [DEFAULT, REPLACEMENT]:
		graph.texture_dependencies[key] = {"class":"Texture2D", "status":"exported", "source_path":key,
			"srgb":srgb if key == REPLACEMENT else sampler == "Color", "address_x":"TA_WRAP", "address_y":"TA_WRAP",
			"filter":"TF_BILINEAR", "mip_gen_settings":"TMGS_NoMipmaps"}
	var properties := {"Texture":DEFAULT, "ParameterName":"Layer", "SamplerType":"SAMPLERTYPE_" + sampler}
	if as_object:
		graph.nodes.assign([{"id":"object", "op":"TextureObjectParameter", "inputs":{}, "properties":properties},
			{"id":"sample", "op":"TextureSample", "inputs":{"TextureObject":{"source":"object","output":0,"mask":[]}},
				"properties":{"SamplerType":properties.SamplerType}}])
	else:
		graph.nodes.assign([{"id":"sample", "op":"TextureSampleParameter2D", "inputs":{}, "properties":properties}])
	graph.outputs = {"EmissiveColor":{"source":"sample", "output":0, "mask":[0,1,2]}}
	var options := {"embedded":true, "values":{"t0":texture(srgb)}, "native_texture_formats":{REPLACEMENT:format}}
	var result: Dictionary = NBNativeMaterialCompiler.compile(graph, {}, options, {})
	var label := "%s, sRGB %s, object %s, %s" % [sampler, srgb, as_object, format]
	check(result.diagnostics.is_empty(), "%s diagnostics %s" % [label, result.diagnostics])
	var shader := str(result.get("shader_code", ""))
	check(shader.contains("uniform sampler2D t0 ") and shader.contains("source_color") == srgb, label + " resource transfer")
	var bindings: Array = result.get("parameter_bindings", [])
	check(bindings.size() == 1 and bindings[0].source_path == REPLACEMENT, label + " effective resource")

func project(sampler: String, srgb: bool, as_object: bool) -> void:
	var effect: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var renderer := Renderer.new()
	renderer.renderer_type = "DecalRenderer"
	var sample := {"class":"MaterialExpressionTextureSampleParameter2D", "effective_texture_path":REPLACEMENT,
		"sampler_type":"SAMPLERTYPE_" + sampler}
	if as_object:
		sample = {"class":"MaterialExpressionTextureSample", "sampler_type":"SAMPLERTYPE_" + sampler,
			"inputs":[{"name":"TextureObject", "expression":"object"}]}
	var input := EffectInput.new()
	input.input_name = "DecalProjection"
	input.value = {"schema_version":2, "type":"deferred_decal_graph", "texture_size":32,
		"graph_sha256":"test-graph", "source_material":"test-material", "textures":{REPLACEMENT:texture(srgb)},
		"nodes":{"sample":sample, "object":{"class":"MaterialExpressionTextureObjectParameter", "effective_texture_path":REPLACEMENT},
			"alpha":{"class":"MaterialExpressionConstant", "authored_properties":{"R":1.0}}},
		"outputs":{"MP_EmissiveColor":{"expression":"sample"}, "MP_Opacity":{"expression":"alpha"}}}
	renderer.properties.append(input)
	effect.emitters[0].renderers.assign([renderer])
	effect.emit_changed()
	var player := Player.new()
	player.autoplay = false
	player.effect = effect
	root.add_child(player)
	player.restart()
	for i in 4:
		player.advance(1.0 / 60.0)
	var pool: Array = player._emitters[0].renderers[0].get("decal_pool", [])
	var label := "Decal %s, sRGB %s, object %s" % [sampler, srgb, as_object]
	check(not pool.is_empty() and pool[0].texture_emission != null, label + " missing projection")
	if not pool.is_empty() and pool[0].texture_emission != null:
		var measured: Color = pool[0].texture_emission.get_image().get_pixel(16,16)
		var raw := Color8(128,64,192,255)
		var expected := raw if srgb else raw.linear_to_srgb()
		check(measured.to_rgba32() == expected.to_rgba32(), "%s got %s expected %s" % [label, measured, expected])
	player.free()

func run() -> void:
	for as_object in [false, true]:
		for sampler in ["Color", "LinearColor", "Masks"]:
			for srgb in [false, true]:
				for format in ["PF_DXT1", "PF_R8G8B8A8"]:
					compile_view(sampler, srgb, as_object, format)
				project(sampler, srgb, as_object)
	print("Texture transfer checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
