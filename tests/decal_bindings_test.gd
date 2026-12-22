extends SceneTree
## Exercise the same deferred renderer with system-only, cached, and direct input values.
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

func verify(mode: String) -> void:
	var effect: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var renderer := Renderer.new()
	renderer.renderer_type = "DecalRenderer"
	var source := "User.Tint" if mode == "user" else "Emitter.Tint"
	var input := EffectInput.new()
	input.input_name = "DecalProjection"
	input.value = {
		"schema_version":2, "type":"deferred_decal_graph", "texture_size":32,
		"graph_sha256":"test-graph", "source_material":"test-material",
		"parameters":{"vector":{"Tint":[0.0,0.0,0.0,1.0]}},
		"material_parameters":{"attributeBindings":[{
			"materialParameterName":"Tint", "niagaraVariable":{"name":source},
			"resolvedNiagaraVariable":{"name":"" if mode == "alias" else "Source.Tint"}}]},
		"nodes":{
			"p":{"class":"MaterialExpressionVectorParameter","authored_properties":{"ParameterName":"Tint"}},
			"a":{"class":"MaterialExpressionConstant","authored_properties":{"R":1.0}}},
		"outputs":{"MP_EmissiveColor":{"expression":"p","mask_enabled":true,"components":"rgb"},
			"MP_Opacity":{"expression":"a"}}}
	renderer.properties.append(input)
	effect.emitters[0].renderers.assign([renderer])
	effect.emit_changed()
	var player := Player.new()
	player.autoplay = false
	player.effect = effect
	if mode == "user":
		player.set_user_parameter("Tint", Vector4(0.25, 0.5, 0.75, 1.0), false)
	root.add_child(player)
	player.restart()
	for i in range(4):
		player.advance(1.0 / 60.0)
	var em: Dictionary = player._emitters[0]
	var state: Dictionary = em.renderers[0]
	var system := NBNativeVMSystem.new()
	system.state["Source.Tint"] = {"float32":[0.25, 0.5, 0.75, 1.0]}
	if mode == "alias" or mode == "resolved" or mode == "cached":
		em._system_ref = system
		em._vars_from_system_only = true
		em.system_variable_aliases = ["Source.Tint", "Emitter.Tint"] if mode != "resolved" else []
	if mode == "cached":
		em.variable_cache = {"Emitter.Tint":Color(0.75, 0.25, 0.125, 1.0)}
	state.decal_v2_variants = {}
	player._tick += 1
	player._sync_renderers()
	var pool: Array = state.get("decal_pool", [])
	var variants: Dictionary = state.get("decal_v2_variants", {})
	check(not pool.is_empty() and not variants.is_empty(), "%s projectors %d and variants %d" % [mode, pool.size(), variants.size()])
	if not pool.is_empty() and not variants.is_empty():
		var expected := Vector3(0.25,0.5,0.75)
		if mode == "cached":
			expected = Vector3(0.75,0.25,0.125)
		if mode == "default":
			expected = Vector3.ZERO
		var value: Vector3 = variants.values()[0].sample_trace.center.raw_emissive_linear
		check(value.is_equal_approx(expected), "%s RGB %s expected %s" % [mode,value,expected])
		check((pool[0].texture_emission != null) == (expected != Vector3.ZERO), mode + " emission texture")
	player.free()

func run() -> void:
	for mode: String in ["default", "alias", "resolved", "user", "cached"]:
		verify(mode)
	print("Decal binding checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
