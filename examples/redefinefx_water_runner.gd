extends SceneTree
## RedefineFX Water Iter 4 Godot parity runner & capture harness.
## Uses redefinefx_water_scene.gd (Manny FBX + Walk anim, DaylightAmbientCubemap HDR,
## StudioFloor/ChannelPlinth/ChannelReturnWall/StudioBackdrop, OverheadCard/FarStrip,
## UnderwaterTargets, and per-tick 1/60s tracks including negative-time warmup).

const SceneCtrl = preload("res://redefinefx_water_scene.gd")

var _out_root := "C:/Users/maxte/Documents/gaara/.godot/redefinefx_iter5/godot"
var _ue_root := "C:/Users/maxte/Documents/gaara/.godot/redefinefx_iter3"
var _effect_path := "res://redefinefx_imported/RedefineFXWater/NS_RedefineFX_Water/effect.tres"
var _keyframes_only := false
var _scene: Node3D = null

func _initialize() -> void:
	_run.call_deferred()

func _ue_frame_set(shot_name: String) -> Dictionary:
	if _keyframes_only:
		var kf_map := {
			"A": [0, 44, 97, 126],
			"B": [127, 161, 216],
			"C": [217, 279, 301],
			"D": [302, 324, 350, 383],
			"E": [384, 410, 435, 468],
			"StaticTest": [0, 15, 30],
			"StopTest": [15, 29, 36, 45, 60],
			"UnderwaterTest": [10],
		}
		var out_k := {}
		for v in kf_map.get(shot_name, []):
			out_k[int(v)] = true
		return out_k
	var dpath := _ue_root + "/" + ("shot_%s_seed101_beauty" % shot_name if shot_name in ["A", "B", "C", "D", "E"] else "shot_%s_beauty" % shot_name)
	var out := {}
	var da := DirAccess.open(dpath)
	if da == null:
		return out
	da.list_dir_begin()
	var fn := da.get_next()
	while not fn.is_empty():
		if fn.begins_with("frame_") and fn.ends_with(".png"):
			out[int(fn.substr(6, 4))] = true
		fn = da.get_next()
	return out

func _count_secondary_states() -> Dictionary:
	var pl: Node = _scene.get("player")
	var solvers: Array = pl.get("_flip3d_solvers") if (pl != null and pl.get("_flip3d_solvers") is Array) else []
	if solvers.is_empty():
		return {"airborne": 0, "surface": 0, "spray": 0, "foam": 0}
	var flip: NBNativeFLIPFluid = solvers[0]["flip"]
	var sec_tex: Texture2D = flip.get_secondary_texture()
	if sec_tex == null:
		return {"airborne": 0, "surface": 0, "spray": 0, "foam": 0}
	RenderingServer.force_sync()
	var rd := RenderingServer.get_rendering_device()
	var floats: PackedFloat32Array = rd.texture_get_data(sec_tex.get_texture_rd_rid(), 0).to_float32_array()
	var tw: int = flip.get_secondary_tex_width()
	var max_p: int = flip.get_secondary_max_count()
	var airborne := 0; var surface := 0; var spray := 0; var foam := 0
	for idx in range(max_p):
		var px := idx % tw
		var py := (idx / tw) * 2
		var o0 := (py * tw + px) * 4
		var o1 := ((py + 1) * tw + px) * 4
		if floats[o0 + 3] > 0.0 and floats[o1 + 3] < 1.0:
			var st := int(floor(floats[o0 + 3] * 0.1)) - 1
			if st == 0: spray += 1
			else: foam += 1
			if floats[o0 + 1] > 0.60: airborne += 1
			else: surface += 1
	return {"airborne": airborne, "surface": surface, "spray": spray, "foam": foam}

func _grab_viewport_image() -> Image:
	await RenderingServer.frame_post_draw
	return root.get_viewport().get_texture().get_image()

func _save_image_pair(img: Image, dir_path: String, vframe: int) -> void:
	DirAccess.make_dir_recursive_absolute(dir_path)
	var tag := "frame_%04d" % vframe
	var hdr := img.duplicate()
	if hdr.get_width() != 960 or hdr.get_height() != 540:
		hdr.resize(960, 540, Image.INTERPOLATE_BILINEAR)
	if hdr.get_format() != Image.FORMAT_RGBAF and hdr.get_format() != Image.FORMAT_RGBAH:
		hdr.srgb_to_linear()
		hdr.convert(Image.FORMAT_RGBAF)
	hdr.save_exr(dir_path + "/" + tag + ".exr")
	var sdr := img.duplicate()
	if sdr.get_width() != 768 or sdr.get_height() != 432:
		sdr.resize(768, 432, Image.INTERPOLATE_BILINEAR)
	sdr.save_png(dir_path + "/" + tag + ".png")

func _run_shot(shot_name: String, seed_val: int, passes: Array, refraction_strength: float = 0.0, tag_suffix: String = "") -> Dictionary:
	var track: Dictionary = _scene.call("load_per_tick_shot", shot_name)
	var steps: Array = track.get("steps", [])
	if steps.is_empty():
		return {"shot": shot_name, "error": "missing per_tick track"}
	var wanted := _ue_frame_set(shot_name)
	_scene.call("recreate_player", seed_val, steps[0], refraction_strength)
	var pl_chk: Node = _scene.get("player")
	var eff_chk: Resource = pl_chk.get("effect") if pl_chk != null else null
	if eff_chk == null or eff_chk.resource_path != _effect_path:
		push_error("Effect path mismatch: got '%s', expected '%s'" % [eff_chk.resource_path if eff_chk != null else "<null>", _effect_path])
		return {"shot": shot_name, "error": "effect_path_mismatch"}
	await process_frame

	var dt := 1.0 / 60.0
	var captured := 0
	var repeat_exact := true
	var checked_repeat := false

	for si in range(steps.size()):
		var st: Dictionary = steps[si]
		_scene.call("step_sim", st, dt)
		var vf_var: Variant = st.get("video_frame")
		if vf_var != null:
			var vf := int(vf_var)
			if wanted.has(vf):
				var water_first_bytes := PackedByteArray()
				for pmode in passes:
					_scene.call("apply_step_visuals", shot_name, st)
					_scene.call("set_pass_mode", pmode)
					await process_frame
					var img := await _grab_viewport_image()
					var dir_name := ("shot_%s_seed%d_%s" % [shot_name, seed_val, pmode]) if shot_name in ["A", "B", "C", "D", "E"] else ("shot_%s_%s%s" % [shot_name, pmode, tag_suffix])
					_save_image_pair(img, _out_root + "/" + dir_name, vf)
					if pmode == "water_only" and not checked_repeat and seed_val == 101:
						water_first_bytes = img.get_data()
				if not water_first_bytes.is_empty() and not checked_repeat:
					_scene.call("apply_step_visuals", shot_name, st)
					_scene.call("set_pass_mode", "water_only")
					await process_frame
					var img2 := await _grab_viewport_image()
					repeat_exact = (img2.get_data() == water_first_bytes)
					checked_repeat = true
					print("WATER_ONLY_REPEAT ", shot_name, " f=", vf, " byte_identical=", repeat_exact)
				if shot_name == "StopTest":
					var sc := _count_secondary_states()
					print("STOP_TEST f=", vf, " airborne=", sc["airborne"], " surface=", sc["surface"], " spray=", sc["spray"], " foam=", sc["foam"])
				captured += 1
	print("SHOT_DONE ", shot_name, " seed=", seed_val, " steps=", steps.size(), " captured=", captured, " repeat_exact=", repeat_exact)
	return {"shot": shot_name, "seed": seed_val, "total_steps": steps.size(), "captured_frames": captured, "water_only_repeat_exact": repeat_exact}

func _run_fps_benchmark() -> Dictionary:
	DisplayServer.window_set_vsync_mode(DisplayServer.VSYNC_DISABLED)
	DisplayServer.window_set_size(Vector2i(1280, 720))
	await process_frame
	await process_frame
	var track: Dictionary = _scene.call("load_per_tick_shot", "A")
	var steps: Array = track.get("steps", [])
	var warmup := int(track.get("warmup_steps", 24))
	var dt := 1.0 / 60.0
	var runs: Array = []
	for r in range(3):
		_scene.call("recreate_player", 101 + r, steps[0], 0.0)
		await process_frame
		_scene.call("set_pass_mode", "beauty")
		for w in range(warmup):
			_scene.call("step_sim", steps[w], dt)
		var frame_ms: Array[float] = []
		var t_start := Time.get_ticks_usec()
		var si := warmup
		while float(Time.get_ticks_usec() - t_start) < 10.0e6:
			var t0 := Time.get_ticks_usec()
			var st: Dictionary = steps[si]
			_scene.call("apply_step_visuals", "A", st)
			_scene.call("step_sim", st, dt)
			await process_frame
			frame_ms.append(float(Time.get_ticks_usec() - t0) * 0.001)
			si += 1
			if si >= steps.size():
				si = warmup
		var total_s := float(Time.get_ticks_usec() - t_start) * 1.0e-6
		frame_ms.sort()
		var p50 := frame_ms[frame_ms.size() / 2] if not frame_ms.is_empty() else 0.0
		var p95 := frame_ms[mini(frame_ms.size() - 1, int(floor(float(frame_ms.size()) * 0.95)))] if not frame_ms.is_empty() else 0.0
		var fps := float(frame_ms.size()) / maxf(total_s, 1e-4)
		runs.append({"run": r + 1, "frames": frame_ms.size(), "seconds": snappedf(total_s, 0.01), "fps": snappedf(fps, 0.01), "p50_ms": snappedf(p50, 0.01), "p95_ms": snappedf(p95, 0.01)})
		print("FPS_BENCH run=", r + 1, " fps=", snappedf(fps, 0.01), " p50_ms=", snappedf(p50, 0.01), " p95_ms=", snappedf(p95, 0.01), " frames=", frame_ms.size())
	var fps_arr := [float(runs[0]["fps"]), float(runs[1]["fps"]), float(runs[2]["fps"])]
	var p95_arr := [float(runs[0]["p95_ms"]), float(runs[1]["p95_ms"]), float(runs[2]["p95_ms"])]
	fps_arr.sort(); p95_arr.sort()
	return {"resolution": "1280x720", "vsync": false, "runs": runs, "median_fps": fps_arr[1], "median_p95_ms": p95_arr[1]}

func _run() -> void:
	var uargs := OS.get_cmdline_user_args()
	var skip_fps := false
	for i in range(uargs.size()):
		if uargs[i] == "--out-dir" and i + 1 < uargs.size():
			_out_root = uargs[i + 1]
		elif uargs[i] == "--effect" and i + 1 < uargs.size():
			_effect_path = uargs[i + 1]
		elif uargs[i] == "--keyframes-only":
			_keyframes_only = true
		elif uargs[i] == "--skip-fps":
			skip_fps = true

	DisplayServer.window_set_size(Vector2i(960, 540))
	var packed: PackedScene = ResourceLoader.load("res://redefinefx_water.tscn") as PackedScene
	if packed != null:
		_scene = packed.instantiate() as Node3D
	else:
		_scene = SceneCtrl.new()
	_scene.set("auto_run_f6", false)
	_scene.set("effect_path", _effect_path)
	root.add_child(_scene)
	await process_frame

	var report := {"shots": [], "fps_benchmark_1280x720": {}}
	for sname in ["A", "B", "C", "D", "E"]:
		report["shots"].append(await _run_shot(sname, 101, ["beauty", "water_only", "foam_locked", "spray_locked", "background"]))
		report["shots"].append(await _run_shot(sname, 202, ["beauty"]))
		report["shots"].append(await _run_shot(sname, 303, ["beauty"]))

	report["shots"].append(await _run_shot("StaticTest", 101, ["beauty"]))
	report["shots"].append(await _run_shot("StopTest", 101, ["beauty"]))
	report["shots"].append(await _run_shot("UnderwaterTest", 101, ["beauty", "background"], 0.0, ""))

	if not skip_fps:
		report["fps_benchmark_1280x720"] = await _run_fps_benchmark()

	DirAccess.make_dir_recursive_absolute(_out_root)
	var f := FileAccess.open(_out_root + "/godot_iter4_summary.json", FileAccess.WRITE)
	f.store_string(JSON.stringify(report, "\t"))
	f.close()
	print("REDEFINEFX_GODOT_DONE -> ", _out_root + "/godot_iter4_summary.json")
	quit(0)
