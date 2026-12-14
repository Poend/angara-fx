extends Control

const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const MANIFEST := preload("beam_blood_showcase_assets/shot_manifest.json")
const CAPTURE_SIZE := Vector2i(960, 540)
const MAX_PENDING_WRITES := 12

@onready var viewport: SubViewport = $Studio
@onready var camera: Camera3D = $Studio/Camera
@onready var backdrop: MeshInstance3D = $Studio/Camera/Backdrop
@onready var platform: StaticBody3D = $Studio/BloodPlatform
@onready var platform_mesh: CylinderMesh = $Studio/BloodPlatform/Mesh.mesh
@onready var platform_shape: CylinderShape3D = $Studio/BloodPlatform/Collision.shape
@onready var picker: OptionButton = $PreviewControls/Effect

var manifest: Dictionary = MANIFEST.data
var player: Node3D
var shot_index := 0
var frame := 0
var preview_elapsed := 0.0
var capturing := false
var trigger_frames: Array[int] = []
var trigger_log: Array[Dictionary] = []

func _ready() -> void:
	$ImageLayout/Image.texture = viewport.get_texture()
	var arguments := OS.get_cmdline_user_args()
	var capture_arg := arguments.find("--capture-frames")
	if capture_arg != -1:
		capturing = true
		$PreviewControls.hide()
		if capture_arg + 1 >= arguments.size():
			push_error("Expected an absolute capture output directory.")
			get_tree().quit(2)
			return
		_capture.call_deferred(arguments, capture_arg)
		return

	for shot: Dictionary in manifest.effects:
		picker.add_item("%02d   %s · %s" % [shot.order, shot.pack, shot.title])
	picker.item_selected.connect(_choose_effect)
	$PreviewControls/Previous.pressed.connect(_browse.bind(-1))
	$PreviewControls/Next.pressed.connect(_browse.bind(1))
	$PreviewControls/Replay.pressed.connect(_choose_current)
	_choose_effect(0)

func _browse(offset: int) -> void:
	_choose_effect(posmod(shot_index + offset, manifest.effects.size()))

func _choose_current() -> void:
	if player == null:
		return
	player.restart()
	preview_elapsed = 0.0
	_render_frame(0)
	frame = 1

func _choose_effect(index: int) -> void:
	picker.select(index)
	if _load_shot(index):
		preview_elapsed = 0.0
		_render_frame(0)
		frame = 1

func _process(delta: float) -> void:
	if capturing or player == null:
		return
	preview_elapsed += delta
	var frame_time := 1.0 / float(manifest.fps)
	while preview_elapsed >= frame_time:
		preview_elapsed -= frame_time
		if frame == int(manifest.frame_count_per_effect):
			_browse(1)
			return
		_render_frame(frame)
		frame += 1

func _load_shot(index: int) -> bool:
	shot_index = index
	var shot: Dictionary = manifest.effects[index]
	trigger_frames.clear()
	trigger_log.clear()
	var previous := -1
	for raw: Variant in shot.trigger_frames:
		if (typeof(raw) != TYPE_FLOAT and typeof(raw) != TYPE_INT) or not is_finite(float(raw)):
			push_error("Invalid trigger for " + shot.id)
			return false
		var trigger := int(raw)
		if float(raw) != float(trigger) or trigger <= previous or trigger >= int(manifest.frame_count_per_effect):
			push_error("Triggers must be integral, in range and strictly increasing for " + shot.id)
			return false
		trigger_frames.append(trigger)
		previous = trigger
	if trigger_frames.is_empty() or trigger_frames[0] != 0:
		push_error("The first trigger must be frame zero for " + shot.id)
		return false
	if is_instance_valid(player):
		viewport.remove_child(player)
		player.queue_free()
		player = null
	var path := "res://beam_blood_imported/%s/effect.tres" % shot.bundle_key
	var effect := ResourceLoader.load(path)
	if effect == null:
		push_error("Unable to load " + path)
		return false

	var has_platform := shot.has("floor_z_cm")
	platform.visible = has_platform
	platform.collision_layer = 1 if has_platform else 0
	if has_platform:
		var radius := float(shot.floor_width_cm) / 200.0
		platform_mesh.top_radius = radius
		platform_mesh.bottom_radius = radius
		platform_shape.radius = radius
		platform.position.y = float(shot.floor_z_cm) / 100.0 - platform_shape.height / 2.0

	player = Player.new()
	player.name = "AngaraEffect"
	player.autoplay = false
	player.seed = 431
	player.position = _vec3(shot.effect_origin_godot_m)
	player.effect = effect
	viewport.add_child(player)
	return true

func _render_frame(number: int) -> void:
	var shot: Dictionary = manifest.effects[shot_index]
	var orbit: Dictionary = shot.camera
	var angle := deg_to_rad(float(orbit.start_angle_degrees) + float(orbit.angular_speed_degrees_per_second) * number / float(manifest.fps))
	var center := _vec3(orbit.center_godot_m)
	var radius := float(orbit.radius_godot_m)
	camera.position = center + Vector3(radius * sin(angle), orbit.height_offset_godot_m, -radius * cos(angle))
	camera.look_at(center)
	camera.fov = orbit.vertical_fov_degrees
	var depth := maxf(12.0, radius * 2.5)
	var height := 2.0 * depth * tan(deg_to_rad(camera.fov) / 2.0) * 1.002
	backdrop.position.z = -depth
	backdrop.scale = Vector3(height * CAPTURE_SIZE.aspect(), height, 1.0)

	var triggered := number in trigger_frames
	# Entering the tree starts the player before its first manual simulation step.
	if triggered and number != 0:
		player.restart()
	var tick := 1.0 / float(manifest.simulation_ticks_per_second)
	var ticks_per_frame := roundi(float(manifest.simulation_ticks_per_second) / float(manifest.fps))
	for step in range(ticks_per_frame):
		player.advance(tick)
	if capturing and triggered:
		var clock: Dictionary = player.get_clock_statistics()
		var counts: Array[int] = []
		for emitter: Dictionary in player.get_backend_statistics():
			counts.append(int(emitter.particles))
		trigger_log.append({"frame": number, "instance_id": player.get_instance_id(), "clock": clock, "particles": counts})
	viewport.render_target_update_mode = SubViewport.UPDATE_ONCE

func _capture(arguments: PackedStringArray, capture_arg: int) -> void:
	if not _studio_matches_manifest():
		get_tree().quit(2)
		return
	var manifest_sha := FileAccess.get_sha256(MANIFEST.resource_path)
	var scene_files := [
		get_script().resource_path, scene_file_path,
		"res://addons/angara_fx/native/bin/angara_fx_native.dll",
		"res://addons/niagara_importer/native/bin/niagara_importer.dll",
	]
	var capture_hashes := PackedStringArray()
	for path: String in scene_files:
		capture_hashes.append(FileAccess.get_sha256(path))
	var output := arguments[capture_arg + 1]
	var first := 0
	var last: int = manifest.effects.size()
	var frames_per_shot: int = manifest.frame_count_per_effect
	var from_arg := arguments.find("--first-shot")
	var to_arg := arguments.find("--last-shot")
	var frame_arg := arguments.find("--frame-limit")
	var log_arg := arguments.find("--import-logs-directory")
	var import_logs := "" if log_arg == -1 else arguments[log_arg + 1]
	if from_arg != -1:
		first = int(arguments[from_arg + 1]) - 1
	if to_arg != -1:
		last = int(arguments[to_arg + 1])
	if frame_arg != -1:
		frames_per_shot = mini(frames_per_shot, int(arguments[frame_arg + 1]))
	if not output.is_absolute_path() or first < 0 or first >= last or last > manifest.effects.size() or frames_per_shot < 1:
		push_error("Invalid capture directory or shot range.")
		get_tree().quit(2)
		return

	var pending := range(first, last)
	var last_progress := Time.get_ticks_msec()
	while not pending.is_empty():
		var index: int = _next_ready_shot(pending, import_logs)
		if index == -1:
			if Time.get_ticks_msec() - last_progress > 1_800_000:
				push_error("Import readiness did not advance for 30 minutes. Pending shots: " + str(pending))
				get_tree().quit(1)
				return
			await get_tree().create_timer(2.0).timeout
			continue
		pending.erase(index)
		var shot: Dictionary = manifest.effects[index]
		var directory := output.path_join(shot.id)
		var receipt := directory.path_join("complete.txt")
		var effect_path := "res://beam_blood_imported/%s/effect.tres" % shot.bundle_key
		var dependencies := capture_hashes.duplicate()
		dependencies.append(FileAccess.get_sha256(effect_path))
		var receipt_text := "%d\n%s\n%s" % [frames_per_shot, manifest_sha, "\n".join(dependencies).sha256_text()]
		if FileAccess.get_file_as_string(receipt).strip_edges() == receipt_text:
			var complete := true
			for number in range(frames_per_shot):
				if not FileAccess.file_exists(directory.path_join(str(shot.frame_pattern) % number)):
					complete = false
					break
			if complete:
				last_progress = Time.get_ticks_msec()
				continue
		var mkdir := DirAccess.make_dir_recursive_absolute(directory)
		if mkdir != OK or not _load_shot(index):
			push_error("Capture setup failed for " + shot.id)
			get_tree().quit(1)
			return
		# Flush the new collider to the physics space before the first burst.
		await get_tree().physics_frame
		await get_tree().process_frame
		var writes: Array[int] = []
		var decal_samples: Array[Dictionary] = []
		for number in range(frames_per_shot):
			_render_frame(number)
			await RenderingServer.frame_post_draw
			var image := viewport.get_texture().get_image()
			if image == null or image.get_size() != CAPTURE_SIZE:
				push_error("Invalid image for %s frame %d" % [shot.id, number])
				get_tree().quit(1)
				return
			var path := directory.path_join(str(shot.frame_pattern) % number)
			writes.append(WorkerThreadPool.add_task(_write_frame.bind(image, path)))
			if "Decal" in str(shot.asset_name) and number in [30, 88, 149]:
				decal_samples.append(await _capture_without_decals(number, directory))
			if writes.size() == MAX_PENDING_WRITES:
				_wait_for_writes(writes)
		_wait_for_writes(writes)
		var telemetry := FileAccess.open(directory.path_join("triggers.json"), FileAccess.WRITE)
		if telemetry == null:
			push_error("Unable to write trigger telemetry for " + shot.id)
			get_tree().quit(1)
			return
		telemetry.store_line(JSON.stringify(trigger_log))
		telemetry.close()
		if not decal_samples.is_empty():
			var evidence := FileAccess.open(directory.path_join("decals.json"), FileAccess.WRITE)
			if evidence == null:
				push_error("Unable to write decal telemetry for " + shot.id)
				get_tree().quit(1)
				return
			evidence.store_line(JSON.stringify({"samples": decal_samples, "renderers": _decal_textures()}))
			evidence.close()
		for number in range(frames_per_shot):
			if not FileAccess.file_exists(directory.path_join(str(shot.frame_pattern) % number)):
				push_error("Frame write failed for %s frame %d" % [shot.id, number])
				get_tree().quit(1)
				return
		var marker := FileAccess.open(receipt, FileAccess.WRITE)
		if marker == null:
			push_error("Unable to write the completion receipt for " + shot.id)
			get_tree().quit(1)
			return
		marker.store_line(receipt_text)
		marker.close()
		print("Captured [%d/%d] %s (%d frames)" % [index + 1, manifest.effects.size(), shot.id, frames_per_shot])
		last_progress = Time.get_ticks_msec()
	get_tree().quit()

func _capture_without_decals(number: int, directory: String) -> Dictionary:
	var projectors: Array[Decal] = []
	var observed: Array[Dictionary] = []
	var was_processing := player.is_processing()
	player.set_process(false)
	for node: Node in player.find_children("*", "Decal", true, false):
		var decal := node as Decal
		if not decal.is_visible_in_tree():
			continue
		projectors.append(decal)
		observed.append({"size": Array([decal.size.x, decal.size.y, decal.size.z]),
			"origin": Array([decal.global_position.x, decal.global_position.y, decal.global_position.z]),
			"depth_axis": Array([decal.global_basis.y.x, decal.global_basis.y.y, decal.global_basis.y.z]),
			"has_albedo": decal.texture_albedo != null})
		decal.hide()
	viewport.render_target_update_mode = SubViewport.UPDATE_ONCE
	await RenderingServer.frame_post_draw
	_write_frame(viewport.get_texture().get_image(), directory.path_join("without_decals_%04d.png" % number))
	for decal: Decal in projectors:
		decal.show()
	player.set_process(was_processing)
	return {"frame": number, "projectors": observed}

func _decal_textures() -> Array[Dictionary]:
	var slots: Array[Dictionary] = []
	for emitter: Resource in player.effect.emitters:
		for renderer: Resource in emitter.renderers:
			if renderer.renderer_type != "DecalRenderer":
				continue
			var albedo := renderer.get_input("AlbedoTexture") as Texture2D
			var recipe: Dictionary = renderer.get_input("DecalProjection", {})
			var alpha_range := Vector2(1.0, 0.0)
			if albedo != null:
				var pixels := albedo.get_image()
				for y in pixels.get_height():
					for x in pixels.get_width():
						var alpha := pixels.get_pixel(x, y).a
						alpha_range.x = minf(alpha, alpha_range.x)
						alpha_range.y = maxf(alpha, alpha_range.y)
			slots.append({"material": recipe.get("source_material", ""), "albedo": albedo.resource_path if albedo != null else "",
				"alpha_range": [alpha_range.x, alpha_range.y], "has_normal": renderer.get_input("NormalTexture") is Texture2D,
				"has_orm": renderer.get_input("ORMTexture") is Texture2D})
	return slots

func _studio_matches_manifest() -> bool:
	var studio: Dictionary = manifest.lighting.studio
	var backdrop_path := MANIFEST.resource_path.get_base_dir().path_join(str(studio.background.file))
	if FileAccess.get_sha256(backdrop_path) != str(studio.background.sha256):
		push_error("The studio backdrop does not match the shot manifest.")
		return false
	var floor: Dictionary = studio.blood_floor
	var color := _vec3(floor.base_color_linear)
	var expected_albedo := Color(color.x, color.y, color.z).linear_to_srgb()
	var material := platform_mesh.material as StandardMaterial3D
	var thickness := float(floor.thickness_cm) / 100.0
	if material == null or not material.albedo_color.is_equal_approx(expected_albedo) \
			or not is_equal_approx(material.roughness, float(floor.roughness)) \
			or not is_equal_approx(material.metallic_specular, float(floor.specular)) \
			or not is_equal_approx(platform_mesh.height, thickness) \
			or not is_equal_approx(platform_shape.height, thickness):
		push_error("The authored platform material or thickness does not match the shot manifest.")
		return false
	return true

func _next_ready_shot(pending: Array, import_logs: String) -> int:
	if import_logs.is_empty():
		return pending[0]
	var loaded_paths := {}
	for filename in DirAccess.get_files_at(import_logs):
		if not filename.begins_with("import") or not filename.ends_with(".log"):
			continue
		var log := FileAccess.open(import_logs.path_join(filename), FileAccess.READ)
		if log == null:
			continue
		while not log.eof_reached():
			var line := log.get_line()
			if line.begins_with("Loaded res://"):
				loaded_paths[line.get_slice(" ", 1)] = true
	for index: int in pending:
		var path := "res://beam_blood_imported/%s/effect.tres" % manifest.effects[index].bundle_key
		if loaded_paths.has(path) and FileAccess.file_exists(path):
			return index
	return -1

func _wait_for_writes(writes: Array[int]) -> void:
	for task in writes:
		WorkerThreadPool.wait_for_task_completion(task)
	writes.clear()

static func _write_frame(image: Image, path: String) -> void:
	image.convert(Image.FORMAT_RGB8)
	var result := image.save_png(path)
	if result != OK:
		push_error("Failed to save %s (%s)" % [path, error_string(result)])

static func _vec3(values: Array) -> Vector3:
	return Vector3(values[0], values[1], values[2])
