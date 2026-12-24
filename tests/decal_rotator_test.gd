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

func sample(turns: float, projector: bool = false, flip_u: bool = false, lifetime: bool = false, polar: int = -1, density: int = -1) -> void:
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
	if projector:
		input.value.projector_contract = {"uv_axes":["local_z", "local_y"], "uv_flip":[flip_u, false]}
	if lifetime:
		input.value.nodes.opacity = {"class":"MaterialExpressionDecalLifetimeOpacity"}
		input.value.default_fade = 0.4
	if polar >= 0:
		input.value.nodes.vector = {"class":"MaterialExpressionConstant2Vector",
			"authored_properties":{"R":0.0,"G":-0.25}}
		input.value.nodes.swap = {"class":"MaterialExpressionConstant", "authored_properties":{"R":float(polar)}}
		input.value.nodes.rotator = {"class":"MaterialExpressionMaterialFunctionCall",
			"material_function_path":"VectorToRadialValue","inputs":[
				{"name":"Vector or UVs (V2)","expression":"vector"},
				{"name":"Swizzle Coordinate Output (SB)","expression":"swap"}]}
		if polar == 2:
			input.value.nodes.rotator.inputs.clear()
			input.value.nodes.radius = {"class":"MaterialExpressionSaturate",
				"inputs":[{"name":"Input","expression":"rotator","output_index":2}]}
			input.value.outputs.MP_EmissiveColor.expression = "radius"
	if density >= 0:
		input.value.nodes.inverted = {"class":"MaterialExpressionConstant", "authored_properties":{"R":float(density)}}
		input.value.nodes.rotator = {"class":"MaterialExpressionMaterialFunctionCall",
			"material_function_path":"RadialGradientExponential",
			"inputs":[{"name":"Invert Density (SB)","expression":"inverted"}]}
	renderer.properties.append(input)
	effect.emitters[0].renderers.assign([renderer])
	effect.emit_changed()
	var player := Player.new()
	player.autoplay = false
	player.effect = effect
	root.add_child(player)
	if lifetime:
		player.set_meta("_nb_material_time_override", 0.2)
	player.restart()
	for i in 4:
		player.advance(1.0 / 60.0)
	if lifetime:
		for seconds: float in [0.2, 0.7, 0.0]:
			player.set_meta("_nb_material_time_override", seconds)
			player.advance(1.0 / 60.0)
			var variants: Dictionary = player._emitters[0].renderers[0].get("decal_v2_variants", {})
			var target := 1.0 if seconds == 0.0 else minf(seconds, 0.4)
			var found := false
			for baked: Dictionary in variants.values():
				if is_equal_approx(baked.sample_trace.center.final_alpha, target):
					found = true
			check(found, "Expected lifetime opacity %s at world time %s" % [target, seconds])
		player.free()
		return
	var pool: Array = player._emitters[0].renderers[0].get("decal_pool", [])
	check(not pool.is_empty() and pool[0].texture_emission != null, "Expected a projected UV texture")
	if not pool.is_empty() and pool[0].texture_emission != null:
		var image: Image = pool[0].texture_emission.get_image()
		for pos: Vector2i in [Vector2i(4, 10), Vector2i(26, 21), Vector2i(14, 28)]:
			var uv := (Vector2(pos) + Vector2.ONE * 0.5) / Vector2(image.get_size())
			if projector:
				uv = Vector2(uv.y if flip_u else 1.0 - uv.y, uv.x)
			var rotated := uv
			if density >= 0:
				var radius := 2.0 * uv.distance_to(Vector2(0.5,0.5))
				var distance := radius if density else maxf(0.0,1.0-radius)
				var transmission := exp(-pow(distance * 2.333, 2))
				rotated = Vector2.ONE * (transmission if density else 1.0 - transmission)
			if polar >= 0:
				rotated = Vector2(0.25,0.75) if polar else Vector2(0.75,0.25)
			if polar == 2:
				rotated = Vector2.ONE * minf(1.0,(uv * 2.0 - Vector2.ONE).length())
			if turns == 0.25:
				rotated = Vector2(1.0 - uv.y, uv.x)
			elif turns == -0.25:
				rotated = Vector2(uv.y, 1.0 - uv.x)
			var expected := Color(rotated.x, rotated.y, 0).linear_to_srgb()
			var stored := image.get_pixelv(pos)
			check(stored.r8 == expected.r8 and stored.g8 == expected.g8, "UV %s rotated by %s turns gave %s, expected %s" % [uv, turns, stored, expected])
	player.free()

func run() -> void:
	sample(0.0, true, false, true)
	sample(0.0, true, false, false, 2)
	for polar in 2:
		sample(0.0, true, false, false, polar)
		sample(0.0, false, false, false, -1, polar)
	for turns in [0.0, 0.25, -0.25]:
		sample(turns)
		sample(turns, true)
		sample(turns, true, true)
	print("Decal rotation checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
