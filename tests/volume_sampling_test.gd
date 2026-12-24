extends SceneTree
## Run the integrated shader from the Grid3D smoke fixture against a homogeneous medium.
## Isolate the authored volume renderer from the stock gas mesh adapter.
const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error("FAIL " + label)

func integrated_code() -> String:
	var player := Player.new()
	player.autoplay = false
	var args := OS.get_cmdline_user_args()
	var effect: Resource = load(args[0] if args.size() else "res://gas_proof/effect.tres")
	root.add_child(player)
	player.set_process(false)
	var source := ""
	for emitter in effect.emitters:
		for authored in emitter.renderers:
			if authored.renderer_type != "VolumeRenderer":
				continue
			var renderer: Dictionary = NBNativeRendererGeometry.create_renderer(player, authored, 0, {}, 0)
			for material in renderer.get("materials", []):
				if material is ShaderMaterial and material.shader and "nb_volume_has_box" in material.shader.code:
					source = material.shader.code
	player.free()
	return source

func expected_radiance(limit: int, cells: int) -> float:
	var diagonal := sqrt(3.0) * 100.0
	var step_cm := 50.0 / cells
	if int(diagonal / step_cm) > limit:
		step_cm = diagonal / limit
	var tr := 1.0
	var radiance := 0.0
	for i in ceili(100.0 / step_cm):
		var length_cm := minf(step_cm, 100.0 - step_cm * i)
		radiance += tr * 0.003 * length_cm
		tr *= exp(-0.01 * length_cm)
	return radiance

func run() -> void:
	var gas := preload("res://addons/angara_fx/compiler/grid3d_density.gd")
	var original := preload("res://addons/angara_fx/document/nb_renderer.gd").new()
	original.stable_id = "shared"
	var other: Resource = original.duplicate()
	var controls := preload("res://addons/angara_fx/document/nb_module.gd").new()
	var proxy := gas._volume_renderer(original, Vector3.ONE, Vector3.ZERO, controls)
	check(proxy.get_meta("_nb_authored_renderer") == original and proxy.get_meta("_nb_authored_renderer") != other,
		"Volume preview follows the authored renderer even when two renderers share an ID")
	var source := integrated_code()
	var begin := source.find("vec3 nb_world_sample =")
	var end := source.find("vec3 attenuation =", begin)
	check(begin > 0 and end > begin, "A live renderer exposes a complete volume integrator")
	if begin < 0 or end <= begin:
		quit(1)
		return
	var declaration := "uniform bool nb_test_edge = false;\nuniform bool nb_test_front = false;\nuniform float nb_test_ext = 0.01;\n"
	var shader := Shader.new()
	var prefix := source.left(begin).replace("void fragment() {", declaration + "void fragment() {")
	# Supply a known half-step displacement in place of the noise texture.
	check(prefix.count("nb_volume_jitter(nb_coord)") == 1, "A single jitter offset drives the ray samples")
	prefix = prefix.replace("nb_volume_jitter(nb_coord)", "0.5")
	var position := source.substr(begin, source.find(";", begin) + 1 - begin)
	shader.code = prefix + position + """
		vec3 nb_vol_ext = vec3(nb_test_ext);
		vec3 nb_emit = vec3(nb_test_edge && nb_world_sample.x < -0.00001 ? 0.0 : 0.003);
		if (nb_test_front && nb_world_sample.z < 0.40) nb_emit = vec3(0.0);
		vec3 nb_scatter = vec3(0.0);
	""" + source.substr(end)
	var viewport := SubViewport.new()
	viewport.size = Vector2i(64, 64)
	viewport.own_world_3d = true
	viewport.use_hdr_2d = true
	viewport.render_target_update_mode = SubViewport.UPDATE_DISABLED
	root.add_child(viewport)
	var camera := Camera3D.new()
	camera.fov = 8.0
	camera.position = Vector3.BACK * 3.0
	camera.environment = Environment.new()
	camera.environment.background_mode = Environment.BG_COLOR
	camera.environment.background_color = Color.BLACK
	camera.environment.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	viewport.add_child(camera)
	var box := MeshInstance3D.new()
	box.mesh = BoxMesh.new()
	var material := ShaderMaterial.new()
	material.shader = shader
	box.material_override = material
	viewport.add_child(box)
	material.set_shader_parameter("nb_volume_has_box", true)
	material.set_shader_parameter("nb_volume_local_size_cm", Vector3.ONE * 100.0)
	material.set_shader_parameter("nb_volume_voxels_step", Vector4(16,16,16,1))
	for scale_z in [0.5, 1.0, 1.75]:
		box.scale = Vector3(1.0, 1.0, scale_z)
		material.set_shader_parameter("nb_volume_world_to_box", box.global_transform.affine_inverse())
		for cap in [4, 256]:
			material.set_shader_parameter("nb_volume_max_steps", cap)
			var frame := await draw(viewport)
			var actual := frame.get_pixel(32,32).r
			var expected := expected_radiance(cap,16)
			check(absf(expected - actual) < 0.003, "Local length for Z scale %.3f and budget %d expected %.6f, got %.6f" % [scale_z, cap, expected, actual])
	material.set_shader_parameter("nb_test_ext", 0.0)
	var clear := await draw(viewport)
	check(absf(clear.get_pixel(32,32).r - 0.3) < 0.003, "Emission survives zero extinction")
	material.set_shader_parameter("nb_test_ext", 0.01)
	material.set_shader_parameter("nb_test_edge", true)
	var edge := await draw(viewport)
	var plateau := expected_radiance(256,16)
	var weights := [0.0, 0.125, 0.5, 0.875, 1.0]
	for i in weights.size():
		var ratio := edge.get_pixel(29+i,32).r / plateau
		check(absf(ratio - weights[i]) < 0.008, "Bilinear and Gaussian reconstruction at x=%d expected %.3f, got %.3f" % [29+i, weights[i], ratio])
	# A 10 cm emitting layer at the front of the box is visible only when
	# the first 25 cm segment is sampled at entry. Its length stays 25 cm.
	box.scale = Vector3.ONE
	material.set_shader_parameter("nb_volume_world_to_box", box.global_transform.affine_inverse())
	material.set_shader_parameter("nb_volume_voxels_step", Vector4(2,2,2,1))
	material.set_shader_parameter("nb_test_edge", false)
	material.set_shader_parameter("nb_test_front", true)
	material.set_shader_parameter("nb_test_ext", 0.0)
	var shifted := await draw(viewport)
	check(shifted.get_pixel(32,32).r < 0.001, "Live volume sampling retains the half-step displacement")
	material.set_shader_parameter("nb_volume_entry_sample", true)
	var at_entry := await draw(viewport)
	check(absf(at_entry.get_pixel(32,32).r - 0.075) < 0.002, "An entry sample retains the full first segment")
	material.set_shader_parameter("nb_volume_entry_sample", false)
	var resumed := await draw(viewport)
	check(resumed.get_pixel(32,32).r < 0.001, "Restoring live sampling restores the displacement")
	viewport.free()
	print("Volume sampling | checks %d | failures %d" % [checks, failures])
	quit(1 if failures else 0)

func draw(viewport: SubViewport) -> Image:
	viewport.render_target_update_mode = SubViewport.UPDATE_ONCE
	await process_frame
	RenderingServer.force_draw(false)
	return viewport.get_texture().get_image()
