extends SceneTree
## CustomRotator takes turns. Its UV output at a positive quarter turn is (1-V, U).
const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const Renderer = preload("res://addons/angara_fx/document/nb_renderer.gd")
const EffectInput = preload("res://addons/angara_fx/document/nb_input.gd")
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error(label)

func sample(turns: float) -> void:
	var effect: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var renderer := Renderer.new()
	renderer.renderer_type = "DecalRenderer"
	var input := EffectInput.new()
	input.input_name = "DecalProjection"
	input.value = {
		"schema_version":2, "type":"deferred_decal_graph", "texture_size":32,
		"graph_sha256":"test-graph", "source_material":"test-material",
		"nodes":{
			"angle":{"class":"MaterialExpressionConstant", "authored_properties":{"R":turns}},
			"rotator":{"class":"MaterialExpressionMaterialFunctionCall", "material_function_path":"CustomRotator",
				"inputs":[{"name":"Rotation Angle (S)", "expression":"angle"}]},
			"opacity":{"class":"MaterialExpressionConstant", "authored_properties":{"R":1.0}}},
		"outputs":{"MP_EmissiveColor":{"expression":"rotator"}, "MP_Opacity":{"expression":"opacity"}}}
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
	check(not pool.is_empty() and pool[0].texture_emission != null, "Expected a projected UV texture")
	if not pool.is_empty() and pool[0].texture_emission != null:
		var image: Image = pool[0].texture_emission.get_image()
		for pos: Vector2i in [Vector2i(4, 10), Vector2i(26, 21), Vector2i(14, 28)]:
			var uv := (Vector2(pos) + Vector2.ONE * 0.5) / Vector2(image.get_size())
			var rotated := uv
			if turns == 0.25:
				rotated = Vector2(1.0 - uv.y, uv.x)
			elif turns == -0.25:
				rotated = Vector2(uv.y, 1.0 - uv.x)
			var expected := Color(rotated.x, rotated.y, 0).linear_to_srgb()
			var stored := image.get_pixelv(pos)
			check(stored.r8 == expected.r8 and stored.g8 == expected.g8, "UV %s rotated by %s turns gave %s, expected %s" % [uv, turns, stored, expected])
	player.free()

func run() -> void:
	for turns in [0.0, 0.25, -0.25]:
		sample(turns)
	print("Decal rotation checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
