extends SceneTree
## A signed streaming view can change between draws even at fixed simulation time.
const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const Renderer = preload("res://addons/angara_fx/document/nb_renderer.gd")
const EffectInput = preload("res://addons/angara_fx/document/nb_input.gd")
const TEX := "/Game/Test/Regions.Regions"
const SOURCE_HASH := "123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0"
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error(label)

func texture() -> ImageTexture:
	var bytes := PackedByteArray()
	for level in 4:
		var side := 8 >> level
		var image := Image.create(side, side, false, Image.FORMAT_RGBA8)
		image.fill([Color.RED, Color.GREEN, Color.BLUE, Color.WHITE][level])
		bytes.append_array(image.get_data())
	var t := ImageTexture.create_from_image(Image.create_from_data(8, 8, true, Image.FORMAT_RGBA8, bytes))
	t.set_meta("angara_fx_native_texture", {"source_path":TEX, "package_sha256":SOURCE_HASH, "first_source_mip":2, "mip_count":4})
	return t

func sample(player: Node, row: Dictionary, expected: Color, label: String) -> void:
	player.set_meta("_nb_verified_residency", {TEX:row})
	player._tick += 1
	player._sync_renderers()
	var state: Dictionary = player._emitters[0].renderers[0]
	var pool: Array = state.get("decal_pool", [])
	check(not pool.is_empty() and pool.front().texture_emission != null, label + " projection")
	if not pool.is_empty() and pool.front().texture_emission != null:
		var image: Image = pool[0].texture_emission.get_image()
		var value := image.get_pixel(16, 16)
		check(value.is_equal_approx(expected), "%s sample %s expected %s" % [label,value,expected])

func run() -> void:
	run_view(false)
	run_view(true)
	print("Decal streaming and addressing checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)

func run_view(mirrored: bool) -> void:
	var effect: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var renderer := Renderer.new()
	renderer.renderer_type = "DecalRenderer"
	var input := EffectInput.new()
	input.input_name = "DecalProjection"
	input.value = {
		"schema_version":2, "type":"deferred_decal_graph", "texture_size":32,
		"graph_sha256":"test-graph", "source_material":"test-material", "textures":{TEX:texture()},
		"nodes":{"t":{"class":"MaterialExpressionTextureSample", "effective_texture_path":TEX},
			"a":{"class":"MaterialExpressionConstant", "authored_properties":{"R":1.0}}},
		"outputs":{"MP_EmissiveColor":{"expression":"t"}, "MP_Opacity":{"expression":"a"}}}
	if mirrored:
		var image := Image.create(2, 2, false, Image.FORMAT_RGBA8)
		image.fill(Color.RED)
		image.set_pixel(0, 1, Color.GREEN)
		var mirror := ImageTexture.create_from_image(image)
		mirror.set_meta("angara_fx_native_texture", {"source_path":TEX,
			"descriptor_contract":{"address_x":"tamirror", "address_y":"tamirror", "srgb":false}})
		input.value.textures[TEX] = mirror
		input.value.nodes.uv = {"class":"MaterialExpressionConstant2Vector", "authored_properties":{"R":-0.25, "G":1.25}}
		input.value.nodes.t.inputs = [{"name":"Coordinates", "expression":"uv"}]
		input.value.graph_sha256 = "mirrored-sampler"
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
	var record := {"texture_path":TEX, "source_package_sha256":SOURCE_HASH, "resource_state_valid":true, "verified":true,
		"asset_mips":6, "first_resident_asset_mip":3, "resident_mips":3, "first_view_size_x":4, "first_view_size_y":4}
	if mirrored:
		sample(player, {}, Color.GREEN, "Imported mirrored addressing on both axes")
		player.free()
		return
	sample(player, {}, Color.RED, "Full imported image")
	sample(player, record, Color.GREEN, "Resident offset from first imported level")
	sample(player, record.merged({"first_resident_asset_mip":4, "resident_mips":2, "first_view_size_x":2, "first_view_size_y":2}, true), Color.BLUE, "Second streaming view")
	for change: Dictionary in [{"verified":false}, {"resource_state_valid":false}, {"resident_mips":0},
			{"first_resident_asset_mip":1}, {"texture_path":"/Game/Other"}, {"source_package_sha256":"other"},
			{"asset_mips":7}, {"first_view_size_y":3}, {"first_view_size_x":8}]:
		sample(player, record.merged(change, true), Color.RED, "Reject inconsistent view " + str(change))
	sample(player, record, Color.GREEN, "Cached resident image")
	sample(player, {}, Color.RED, "Restored top level")
	player.free()
