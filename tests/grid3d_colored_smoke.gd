extends SceneTree

const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const Gas = preload("res://addons/angara_fx/compiler/grid3d_density.gd")

func _initialize() -> void:
	run.call_deferred()

func run() -> void:
	var args := OS.get_cmdline_user_args()
	if args.size() != 1:
		printerr("Pass the imported UE Grid3D_Gas_ColoredSmoke effect resource path.")
		quit(2)
		return
	var effect: Resource = load(args[0])
	if effect == null or not Gas.playback(effect).emitters.has(effect.emitters[0]):
		printerr("Grid3D playback lost the authored source emitter.")
		quit(1)
		return
	var player := Player.new()
	player.autoplay = false
	player.effect = effect
	root.add_child(player)
	for frame in 3:
		player.advance(1.0 / 60)
		await process_frame
	var count := 0
	var incorrect := 0
	for particle in player.get_particle_snapshot():
		if particle.emitter != "ParticleSourceEmitter":
			continue
		count += 1
		var attrs: Dictionary = particle.attributes
		var velocity: Vector3 = particle.world_velocity
		var published_velocity := Vector3(-velocity.z, velocity.x, velocity.y) * 90.0
		var source_color: Variant = attrs.get("Particles.fluids_source_color")
		var expected_color: Color = particle.color
		var color_error := INF
		if source_color is Vector4:
			color_error = source_color.distance_to(Vector4(expected_color.r, expected_color.g, expected_color.b, expected_color.a))
		elif source_color is Color:
			color_error = Vector3(source_color.r,source_color.g,source_color.b).distance_to(Vector3(expected_color.r,expected_color.g,expected_color.b))
		if not is_equal_approx(float(attrs.get("Particles.fluids_source_density", -1.0)), 0.4) \
				or float(attrs.get("Particles.fluids_source_temperature", -1.0)) != 0.0 \
				or float(attrs.get("Particles.fluids_source_radius", -1.0)) != particle.size_cm.x \
				or published_velocity.distance_to(attrs.get("Particles.fluids_source_velocity", Vector3.INF)) > 0.01 \
				or color_error > 0.001:
			incorrect += 1
	print("ColoredSmoke source particles %d, incorrect source attributes %d" % [count, incorrect])
	player.free()
	quit(int(count != 1000 or incorrect != 0))
