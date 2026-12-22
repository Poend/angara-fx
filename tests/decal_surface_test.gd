extends SceneTree
## Surface channels may come from a current projection or an older sealed material graph.
const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const Renderer = preload("res://addons/angara_fx/document/nb_renderer.gd")
const EffectInput = preload("res://addons/angara_fx/document/nb_input.gd")
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
const PATH := "/Game/Test/Mark.Mark"
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error(label)

func add_input(renderer: Resource, key: String, value: Variant) -> void:
	var input := EffectInput.new()
	input.input_name = key
	input.value = value
	renderer.properties.append(input)

func sample(mode: String) -> void:
	var effect: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var renderer := Renderer.new()
	renderer.renderer_type = "DecalRenderer"
	var recipe := {
		"schema_version":2, "type":"deferred_decal_graph", "texture_size":32,
		"graph_sha256":"test-graph", "source_material":PATH,
		"parameters":{"scalar":{"Finish":0.625}},
		"nodes":{"opacity":{"class":"MaterialExpressionConstant", "authored_properties":{"R":0.75}}},
		"outputs":{"MP_Opacity":{"expression":"opacity"}}}
	if mode in ["current", "manual"]:
		recipe.nodes.rough = {"class":"MaterialExpressionConstant", "authored_properties":{"R":0.25}}
		recipe.nodes.metal = {"class":"MaterialExpressionConstant", "authored_properties":{"R":0.75}}
		recipe.outputs.MP_Roughness = {"expression":"rough"}
		recipe.outputs.MP_Metallic = {"expression":"metal"}
	if mode in ["legacy", "unrelated"]:
		var graph := Graph.new()
		graph.source_material = PATH if mode == "legacy" else "/Game/Other.Other"
		graph.material_properties = {"MaterialDomain":"MD_DeferredDecal", "ShadingModel":"MSM_Unlit", "BlendMode":"BLEND_Translucent"}
		graph.nodes.assign([{"id":"s", "op":"ScalarParameter", "inputs":{}, "properties":{"ParameterName":"Finish", "DefaultValue":0.12}}])
		graph.outputs = {"Roughness":{"source":"s"}}
		var material := ShaderMaterial.new()
		material.shader = Shader.new()
		material.shader.code = "shader_type spatial;\nvoid fragment(){ ALBEDO=vec3(0.0); }"
		material.set_meta("angara_fx_material_program", {"graph":graph, "schema_version":1, "compiler_abi":1,
			"graph_sha256":NBNativeMaterialPrograms.graph_hash(graph), "shader_sha256":NBNativeMaterialPrograms.shader_code_sha256(material.shader)})
		renderer.material = material
	if mode == "manual":
		var image := Image.create(8, 8, false, Image.FORMAT_RGBA8)
		image.fill(Color(1, 0, 0, 1))
		add_input(renderer, "ORMTexture", ImageTexture.create_from_image(image))
	add_input(renderer, "DecalProjection", recipe)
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
	check(not pool.is_empty(), mode + " projected surface")
	if not pool.is_empty():
		var orm: Texture2D = pool[0].texture_orm
		var expected: Variant = {"current":Color(1,0.25,0.75), "legacy":Color(1,0.625,0), "manual":Color(1,0,0)}.get(mode)
		check((orm == null) == (expected == null), mode + " unexpected material channel presence")
		if orm and expected != null:
			var value := orm.get_image().get_pixel(1, 1)
			check(value.r8 == expected.r8 and value.g8 == expected.g8 and value.b8 == expected.b8, "%s ORM %s expected %s" % [mode,value,expected])
	player.free()

func run() -> void:
	for mode in ["absent", "current", "legacy", "unrelated", "manual"]:
		sample(mode)
	print("Decal surface checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
