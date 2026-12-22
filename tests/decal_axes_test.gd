extends SceneTree
## Compare both the unbound Niagara projector and explicit host inputs in source coordinates.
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

func vector_ue(axis: Vector3) -> Vector3:
	return Vector3(-axis.z, axis.x, axis.y)

func verify(explicit: bool) -> void:
	var effect: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var renderer := Renderer.new()
	renderer.renderer_type = "DecalRenderer"
	var image := Image.create(8, 8, false, Image.FORMAT_RGBA8)
	image.fill(Color.WHITE)
	var settings := {"AlbedoTexture": ImageTexture.create_from_image(image), "DecalProjection":{"schema_version":1}}
	for key: String in settings:
		var input := EffectInput.new()
		input.input_name = key
		input.value = settings[key]
		renderer.properties.append(input)
	if explicit:
		renderer.bindings.append({"name":"DecalOrientation", "value":"User.Rotation"})
		renderer.bindings.append({"name":"DecalSize", "value":"User.Dimensions"})
	effect.emitters[0].renderers.assign([renderer])
	effect.emit_changed()
	var player := Player.new()
	player.autoplay = false
	player.effect = effect
	if explicit:
		player.set_user_parameter("Rotation", Vector4(0, 0, 0, 1), false)
		player.set_user_parameter("Dimensions", Vector3(60, 70, 80), false)
	root.add_child(player)
	player.restart()
	for i in range(4):
		player.advance(1.0/60.0)
	var pool: Array = player._emitters[0].renderers[0].get("decal_pool", [])
	check(not pool.is_empty(), "Expected a projected decal")
	if not pool.is_empty():
		var node: Decal = pool[0]
		var basis := node.global_basis
		var axes := Basis(vector_ue(-basis.y), vector_ue(basis.x), vector_ue(-basis.z))
		var expected := Basis.IDENTITY if explicit else Basis(Vector3(0,0,-1), Vector3(-1,0,0), Vector3(0,1,0))
		check(axes.is_equal_approx(expected), "Unexpected source projector axes, bound=%s, axes=%s" % [explicit, axes])
		check(node.size.is_equal_approx(Vector3(0.7,0.6,0.8) if explicit else Vector3.ONE * 0.5), "Unexpected source projector size, bound=%s, size=%s" % [explicit, node.size])
	player.free()

func run() -> void:
	verify(false)
	verify(true)
	print("Decal orientation and size | checks %d | failures %d" % [checks, failures])
	quit(1 if failures else 0)
