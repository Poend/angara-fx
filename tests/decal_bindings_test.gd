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
	if mode == "arithmetic":
		input.value.nodes.ratio = {"class":"MaterialExpressionDivide"}
		input.value.nodes.complement = {"class":"MaterialExpressionSubtract",
			"inputs":[{"name":"B", "expression":"ratio"}]}
		input.value.nodes.p = {"class":"MaterialExpressionAdd",
			"inputs":[{"name":"A", "expression":"complement"}]}
		input.value.outputs.MP_EmissiveColor = {"expression":"p"}
	renderer.properties.append(input)
	if mode == "user":
		renderer.bindings.append({"name":"RendererEnabled", "value":"User.Project"})
	effect.emitters[0].renderers.assign([renderer])
	effect.emit_changed()
	var player := Player.new()
	player.autoplay = false
	player.effect = effect
	if mode == "user":
		player.set_user_parameter("Tint", Vector4(0.25, 0.5, 0.75, 1.0), false)
		player.set_user_parameter("Project", true, false)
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
		if mode == "arithmetic":
			expected = Vector3.ONE * 1.5
		var value: Vector3 = variants.values()[0].sample_trace.center.raw_emissive_linear
		check(value.is_equal_approx(expected), "%s RGB %s expected %s" % [mode,value,expected])
		check((pool[0].texture_emission != null) == (expected != Vector3.ZERO), mode + " emission texture")
		if mode == "user":
			check(pool[0].visible, "An enabled decal projects its live rows")
			player.set_user_parameter("Project", false, false)
			player._tick += 1
			player._sync_renderers()
			check(not pool[0].visible, "A disabled renderer clears a previously visible projector")
			player.set_user_parameter("Project", true, false)
			player._tick += 1
			player._sync_renderers()
			check(pool[0].visible, "Re-enabling a renderer restores the projector without a restart")
	player.free()

const Receiver = preload("res://addons/angara_fx/runtime/scene_receiver.gd")

func projected_surface() -> void:
	var receiver := Receiver.new()
	receiver.mesh = PlaneMesh.new()
	receiver.layers = 4
	root.add_child(receiver)
	var decal := Decal.new()
	root.add_child(decal)
	var source := ShaderMaterial.new()
	source.shader = Shader.new()
	source.shader.code = """
shader_type spatial;
uniform vec4 nb_decal_color;
uniform float nb_decal_lifetime_opacity;
uniform float simulation_time;
uniform float test_scalar;
void vertex() { }
void fragment() { ALBEDO=vec3(UV, test_scalar); ALPHA=nb_decal_lifetime_opacity * nb_decal_color.r; }
"""
	source.set_shader_parameter("test_scalar", 0.25)
	var program := {"shader_sha256":NBNativeMaterialPrograms.shader_code_sha256(source.shader),
		"bindings":[{"parameter":"Strength", "uniform":"test_scalar"}]}
	source.set_meta("angara_fx_material_program", program)
	var recipe := {"blend_mode":"BLEND_Translucent", "outputs":{"MP_Opacity":{}, "MP_BaseColor":{}}}
	var axes := Vector3(1, 1, -1)
	var tint := Color(2, 1, 3, 0.35)
	var pose := Transform3D(Basis(Vector3.UP, 0.5), Vector3(0.1, 0.2, 0.1))
	var size := Vector3(1.0, 3.0, 2.0)
	var first := Receiver.project(decal, source, recipe, pose, size, axes, tint, 0.8, 0.2, {"Strength":0.5}, 4)
	check(first != null and first != source, "Direct decal shader belongs to this projector")
	if first:
		var surface := decal.get_child(0) as MeshInstance3D
		check(surface.mesh == receiver.mesh and surface.layers == 4, "Projection tracks the selected receiver layer")
		check(first.get_shader_parameter("test_scalar") == 0.5 and source.get_shader_parameter("test_scalar") == 0.25,
			"Projector overrides stay local")
		check(first.get_shader_parameter("nb_projector_axes") == axes, "Source axes survive projector transforms")
		var inverse: Transform3D = first.get_shader_parameter("nb_world_to_projector")
		check((inverse * (pose * (size * 0.5))).is_equal_approx(Vector3.ONE * 0.5), "Projection bounds use the oriented box")
		decal.hide()
		check(not surface.is_visible_in_tree(), "Returning a projector to its pool hides the receiver overlay")
		decal.show()
		receiver.position = Vector3(0.1, 0.1, 0.1)
		var next := Receiver.project(decal, source, recipe, pose, size, axes, tint, 0.2, 0.5, {}, 4)
		check(first == next and decal.get_child_count() == 1, "The same projector reuses the shader and overlay")
		check(next.get_shader_parameter("test_scalar") == 0.25, "Removed bindings revert to source values")
		check(surface.global_transform == receiver.global_transform, "Moving geometry updates the projection surface")
		check(Receiver.project(decal, source, recipe, pose, size, axes, tint, 1.0, 0.0, {}, 1) == null and not surface.visible,
			"Unmatched receiver layers use the stock decal")
		check(Receiver.project(decal, source, recipe, pose, Vector3.ZERO, axes, tint, 1.0, 0.0, {}, 4) == null,
			"Singular boxes cannot leave a stale projection")
		source.shader.code += "\n// Edited in place"
		check(Receiver.project(decal, source, recipe, pose, size, axes, tint, 1.0, 0.0, {}, 4) == null,
			"An edited source cannot reuse the previous sealed projection")
	decal.free()
	receiver.free()

func run() -> void:
	projected_surface()
	for mode: String in ["default", "alias", "resolved", "user", "cached", "arithmetic"]:
		verify(mode)
	print("Decal binding checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
