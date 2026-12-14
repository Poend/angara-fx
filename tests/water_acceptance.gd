extends SceneTree
## Water acceptance on the installed project (drives res://water_showroom.tscn paused, 1/60 s steps).
##   godot --path <T> --script <A>/tests/water_acceptance.gd -- <out_dir> [modes e.g. 0,3]
## Writes <out_dir>/water_acceptance.json plus PNG frames. Engine errors are read from the log.
const DT := 1.0 / 60.0
const NAMES := ["Pool", "Hose", "Splash", "Drop", "Collide", "Hose2D", "Pool2D"]
var out_dir := ""
var report := {"modes": {}}
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(valid: bool, label: String) -> void:
	if not valid:
		failures += 1
		push_error("FAIL " + label)
	else:
		print("ok   ", label)

func run() -> void:
	var args := OS.get_cmdline_user_args()
	if args.is_empty():
		push_error("Usage: -- <out_dir> [modes]")
		quit(2)
		return
	out_dir = args[0]
	DirAccess.make_dir_recursive_absolute(out_dir)
	var wanted := range(7)
	if args.size() > 1:
		wanted = []
		for token in args[1].split(","):
			wanted.append(int(token))
	root.size = Vector2i(960, 540)
	for idx in wanted:
		await run_mode(idx)
	report["failures"] = failures
	var file := FileAccess.open(out_dir.path_join("water_acceptance.json"), FileAccess.WRITE)
	file.store_string(JSON.stringify(report, "\t"))
	file.close()
	print("water acceptance | failures ", failures)
	quit(1 if failures else 0)

func make_room(idx: int) -> Node:
	var room: Node = (load("res://water_showroom.tscn") as PackedScene).instantiate()
	root.add_child(room)
	await process_frame
	room.show_mode(idx, true)
	room._auto_orbit = false
	room.reset_view()
	room._set_paused(true)
	await process_frame
	return room

func step(room: Node, count: int) -> void:
	for i in count:
		room._step_simulation_once(DT)
		await process_frame

func capture(file_name: String) -> Image:
	await RenderingServer.frame_post_draw
	var image := root.get_texture().get_image()
	image.save_png(out_dir.path_join(file_name))
	return image

func roi_blue_minus_red(image: Image, x0: float, y0: float, x1: float, y1: float) -> float:
	var total := 0.0
	var count := 0
	var w := image.get_width()
	var h := image.get_height()
	for y in range(int(h * y0), int(h * y1), 4):
		for x in range(int(w * x0), int(w * x1), 4):
			var c := image.get_pixel(x, y)
			total += c.b - c.r
			count += 1
	return total / maxf(count, 1)

func run_mode(idx: int) -> void:
	var label: String = NAMES[idx]
	var room := await make_room(idx)
	var info := {}
	var player: Node = room._player
	await step(room, 58)
	var image := await capture("mode%d_%s_step58.png" % [idx + 1, label])
	var stats: Dictionary = player.get_clock_statistics()
	info["clock"] = stats
	info["telemetry"] = player.get_fluid_telemetry() if player.has_method("get_fluid_telemetry") else []
	var errors := []
	for d in player.diagnostics:
		if str(d.get("severity", "")) == "error":
			errors.append(d)
	info["diagnostic_errors"] = errors
	check(errors.is_empty(), "%s: no diagnostic errors" % label)
	check(int(stats.simulation_ticks) == 58, "%s: 58 ticks after 58 steps (%d)" % [label, int(stats.simulation_ticks)])
	var bg := image.get_pixel(2, 2)
	var bg_rgb := Vector3(bg.r, bg.g, bg.b)
	var lit := 0
	for y in range(0, image.get_height(), 4):
		for x in range(0, image.get_width(), 4):
			var sample := image.get_pixel(x, y)
			if Vector3(sample.r, sample.g, sample.b).distance_to(bg_rgb) > 0.08:
				lit += 1
	info["lit_samples"] = lit
	check(lit > 300, "%s: the frame shows geometry (%d samples)" % [label, lit])
	if idx == 0:
		await pool_views(room, info)
	if idx == 3:
		await drop_fields(room, info)
	report.modes[label] = info
	room.queue_free()
	await process_frame
	await process_frame

func pool_views(room: Node, info: Dictionary) -> void:
	var cam: Camera3D = room.get_node("Camera3D")
	var host: Node3D = room.get_node("EffectHost")
	var views := {}
	var front := roi_blue_minus_red(await capture("pool_persp.png"), 0.25, 0.60, 0.75, 0.90)
	views["persp_front_b_minus_r"] = front
	cam.position = Vector3(0.0, 1.1, 9.0)
	cam.look_at(Vector3(0.0, 0.9, 0.0), Vector3.UP)
	await process_frame
	views["side_b_minus_r"] = roi_blue_minus_red(await capture("pool_side.png"), 0.2, 0.3, 0.8, 0.8)
	cam.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam.size = 10.0
	cam.position = Vector3(0.0, 10.0, 0.0)
	cam.look_at(Vector3(0.0, 0.0, 0.0), Vector3.FORWARD)
	await process_frame
	views["ortho_top_b_minus_r"] = roi_blue_minus_red(await capture("pool_ortho_top.png"), 0.2, 0.2, 0.8, 0.8)
	cam.projection = Camera3D.PROJECTION_PERSPECTIVE
	room.reset_view()
	host.rotation_degrees = Vector3(0.0, 35.0, 0.0)
	host.scale = Vector3(1.3, 1.3, 1.3)
	await process_frame
	await process_frame
	views["rotated_scaled_b_minus_r"] = roi_blue_minus_red(await capture("pool_rotated_scaled.png"), 0.2, 0.3, 0.8, 0.9)
	host.rotation_degrees = Vector3.ZERO
	host.scale = Vector3.ONE
	info["pool_views"] = views
	check(float(views["persp_front_b_minus_r"]) > 0.05, "Pool: water visible in the foreground (%f)" % float(views["persp_front_b_minus_r"]))

func grid_stats(grid: Object, width: int, height: int) -> Dictionary:
	var data: PackedFloat32Array = grid.snapshot()
	var peak := -INF
	var low := INF
	var cells := width * height
	for i in cells:
		var v := data[i * 4 + 2]
		peak = maxf(peak, v)
		low = minf(low, v)
	# Ring radius: mean distance (in UV) from the grid centre of cells at or above 40 % of the largest deviation.
	var amplitude := maxf(absf(peak), absf(low))
	var radius_sum := 0.0
	var radius_count := 0
	for y in height:
		for x in width:
			var v := data[(y * width + x) * 4 + 2]
			if absf(v) >= 0.4 * amplitude:
				radius_sum += Vector2((x + 0.5) / width - 0.5, (y + 0.5) / height - 0.5).length()
				radius_count += 1
	return {"h_max_m": peak, "h_min_m": low, "ring_mean_radius_uv": radius_sum / maxf(radius_count, 1), "channels": data.size() / maxi(cells, 1)}

func drop_fields(room: Node, info: Dictionary) -> void:
	# A second player in the same scene is not needed: restart the paused one and record steps 0/14/36/58.
	var player: Node = room._player
	player.restart()
	room._set_paused(true)
	await process_frame
	var solver: Dictionary = player._grid2d_fluid_solvers[0]
	var cfg: Dictionary = solver.cfg
	var size: Vector2i = Vector2i(int(cfg.get("grid_w", cfg.get("width", 64))), int(cfg.get("grid_h", cfg.get("height", 64))))
	info["drop_config_keys"] = cfg.keys()
	info["drop_grid_size"] = [size.x, size.y]
	var fields := {}
	var done := 0
	for target in [0, 14, 36, 58]:
		await step(room, target - done)
		done = target
		fields["step_%d" % target] = grid_stats(solver.grid, size.x, size.y)
		await capture("drop_step%d.png" % target)
	info["drop_fields"] = fields
	check(absf(float(fields["step_0"].h_max_m) - float(cfg.initial_drop_height_m)) < 0.002, "Drop: initial peak %.3f m" % float(fields["step_0"].h_max_m))
	check(float(fields["step_58"].ring_mean_radius_uv) > float(fields["step_0"].ring_mean_radius_uv) * 3.0, "Drop: ring grows")
