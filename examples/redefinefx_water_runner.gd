extends SceneTree
## RedefineFX Water Iteration 1 Godot runner & capture harness.
## Replays shot_manifest.json against the imported NS_RedefineFX_Water effect.tres,
## captures beauty / water_only / secondary_only / background passes across seeds 101/202/303,
## runs UnderwaterTest (with/without refraction), StaticTest, and 1280x720 FPS benchmark.

const FlipRuntime = preload("res://addons/angara_fx/runtime/flip3d_runtime.gd")

var _manifest_path := "C:/Users/maxte/Documents/gaara/.godot/redefinefx_iter1/shot_manifest.json"
var _ue_root := "C:/Users/maxte/Documents/gaara/.godot/redefinefx_iter1"
var _out_root := "C:/Users/maxte/Documents/gaara/.godot/redefinefx_iter1/godot"
var _effect_path := "res://imported/redefinefx_iter1/NS_RedefineFX_Water/effect.tres"
var _keyframes_only := false

var _manifest: Dictionary = {}
var _domain_origin_cm: Array = [0.0, 0.0, 0.0]
var _domain_origin_godot: Vector3 = Vector3.ZERO
var _effect: Resource = null
var _world_root: Node3D = null
var _cam: Camera3D = null
var _env_node: WorldEnvironment = null
var _key_light: DirectionalLight3D = null
var _fill_light: DirectionalLight3D = null
var _floor_mesh: MeshInstance3D = null
var _backdrop_mesh: MeshInstance3D = null
var _sphere_mesh: MeshInstance3D = null
var _mannequins: Array[Node3D] = []
var _uw_targets: Node3D = null
var _player: Node3D = null

static func _ue_pos_to_godot(arr: Array) -> Vector3:
	return Vector3(float(arr[1]), float(arr[2]), -float(arr[0])) * 0.01

static func _ue_vec_to_godot(arr: Array) -> Vector3:
	return Vector3(float(arr[1]), float(arr[2]), -float(arr[0]))

static func _ue_vel_to_godot(arr: Array) -> Vector3:
	return Vector3(float(arr[1]), float(arr[2]), -float(arr[0])) * 0.01

static func _ue_rot_to_godot_basis(rot_deg: Array) -> Basis:
	if rot_deg.size() < 3:
		return Basis.IDENTITY
	var p := deg_to_rad(float(rot_deg[0]))
	var y := deg_to_rad(float(rot_deg[1]))
	var r := deg_to_rad(float(rot_deg[2]))
	var sp := sin(p); var cp := cos(p)
	var sy := sin(y); var cy := cos(y)
	var sr := sin(r); var cr := cos(r)
	var fwd_ue := Vector3(cp * cy, cp * sy, sp)
	var right_ue := Vector3(sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp)
	var up_ue := Vector3(-cr * sp * cy - sr * sy, -cr * sp * sy + sr * cy, cr * cp)
	var fwd_g := Vector3(fwd_ue.y, fwd_ue.z, -fwd_ue.x)
	var right_g := Vector3(right_ue.y, right_ue.z, -right_ue.x)
	var up_g := Vector3(up_ue.y, up_ue.z, -up_ue.x)
	return Basis(right_g, up_g, -fwd_g).orthonormalized()

static func _smoothstep(e0: float, e1: float, x: float) -> float:
	var t := clampf((x - e0) / maxf(e1 - e0, 1e-6), 0.0, 1.0)
	return t * t * (3.0 - 2.0 * t)

static func _release_flow_at(local_sec: float) -> Vector3:
	var up := _smoothstep(0.01, 0.29, local_sec)
	var down := 1.0 - _smoothstep(0.68, 1.16, local_sec)
	return Vector3(-101.0, 7.0, 0.0) * (up * down)

func _initialize() -> void:
	_run.call_deferred()

func _make_std_mat(col: Color, rough: float = 0.65, metal: float = 0.0) -> StandardMaterial3D:
	var m := StandardMaterial3D.new()
	m.albedo_color = col
	m.roughness = rough
	m.metallic = metal
	return m

func _build_mannequin(silver: bool) -> Node3D:
	var root_n := Node3D.new()
	var mat := _make_std_mat(Color(0.76, 0.78, 0.82) if silver else Color(0.24, 0.24, 0.26), 0.28 if silver else 0.58, 0.75 if silver else 0.05)

	# Torso + head + arms proxy (aligned so legs connect to foot/calf capsules at y=0..0.75m)
	var torso := MeshInstance3D.new()
	var tm := CapsuleMesh.new()
	tm.radius = 0.16; tm.height = 0.68
	torso.mesh = tm; torso.material_override = mat; torso.position = Vector3(0.0, 1.18, 0.0)
	root_n.add_child(torso)

	var head := MeshInstance3D.new()
	var hm := SphereMesh.new()
	hm.radius = 0.115; hm.height = 0.25
	head.mesh = hm; head.material_override = mat; head.position = Vector3(0.0, 1.66, 0.0)
	root_n.add_child(head)

	for side in [-1.0, 1.0]:
		var thigh := MeshInstance3D.new()
		var thm := CapsuleMesh.new()
		thm.radius = 0.095; thm.height = 0.48
		thigh.mesh = thm; thigh.material_override = mat; thigh.position = Vector3(side * 0.12, 0.72, 0.0)
		root_n.add_child(thigh)

		var arm := MeshInstance3D.new()
		var am := CapsuleMesh.new()
		am.radius = 0.055; am.height = 0.56
		arm.mesh = am; arm.material_override = mat
		arm.position = Vector3(side * 0.25, 1.12, 0.0)
		arm.rotation_degrees = Vector3(0.0, 0.0, side * -12.0)
		root_n.add_child(arm)

	# Dynamic leg parts driven per frame by manifest foot/calf capsules
	for part_name in ["foot_l", "calf_l", "foot_r", "calf_r"]:
		var mi := MeshInstance3D.new()
		mi.name = part_name
		var cm := CapsuleMesh.new()
		if part_name.begins_with("foot"):
			cm.radius = 0.09; cm.height = 0.26
		else:
			cm.radius = 0.075; cm.height = 0.44
		mi.mesh = cm
		mi.material_override = mat
		root_n.add_child(mi)
	return root_n

func _setup_scene() -> void:
	_world_root = Node3D.new()
	_world_root.name = "RedefineFXWorld"
	root.add_child(_world_root)

	_env_node = WorldEnvironment.new()
	var env := Environment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color(0.11, 0.12, 0.14)
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color(0.40, 0.45, 0.52)
	env.ambient_light_energy = 0.35
	env.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	env.tonemap_exposure = 1.0
	env.glow_enabled = false
	_env_node.environment = env
	_world_root.add_child(_env_node)

	var lcfg: Dictionary = _manifest.get("lighting", {})
	_key_light = DirectionalLight3D.new()
	var kdir := _ue_vec_to_godot(lcfg.get("key_direction_ue", [0.35, 0.65, -0.78])).normalized()
	_key_light.look_at_from_position(Vector3.ZERO, kdir, Vector3.UP)
	var kcol: Array = lcfg.get("key_color_linear", [1.0, 0.98, 0.95])
	_key_light.light_color = Color(float(kcol[0]), float(kcol[1]), float(kcol[2]))
	_key_light.light_energy = 1.65
	_key_light.shadow_enabled = true
	_world_root.add_child(_key_light)

	_fill_light = DirectionalLight3D.new()
	var fdir := _ue_vec_to_godot(lcfg.get("fill_direction_ue", [-0.4, -0.6, -0.5])).normalized()
	_fill_light.look_at_from_position(Vector3.ZERO, fdir, Vector3.UP)
	var fcol: Array = lcfg.get("fill_color_linear", [0.75, 0.85, 0.95])
	_fill_light.light_color = Color(float(fcol[0]), float(fcol[1]), float(fcol[2]))
	_fill_light.light_energy = 0.45
	_fill_light.shadow_enabled = false
	_world_root.add_child(_fill_light)

	# Studio floor & backdrop
	_floor_mesh = MeshInstance3D.new()
	var fm := PlaneMesh.new()
	fm.size = Vector2(30.0, 30.0)
	_floor_mesh.mesh = fm
	_floor_mesh.material_override = _make_std_mat(Color(0.16, 0.17, 0.18), 0.85)
	_floor_mesh.position = Vector3(0.0, -0.005, 0.0)
	_world_root.add_child(_floor_mesh)

	_backdrop_mesh = MeshInstance3D.new()
	var bm := BoxMesh.new()
	bm.size = Vector3(0.2, 12.0, 30.0)
	_backdrop_mesh.mesh = bm
	_backdrop_mesh.material_override = _make_std_mat(Color(0.12, 0.13, 0.15), 0.90)
	_backdrop_mesh.position = Vector3(6.5, 5.5, 0.0)
	_world_root.add_child(_backdrop_mesh)

	# Sphere collider visual
	_sphere_mesh = MeshInstance3D.new()
	var sm := SphereMesh.new()
	sm.radius = 0.5; sm.height = 1.0; sm.radial_segments = 32; sm.rings = 16
	_sphere_mesh.mesh = sm
	_sphere_mesh.material_override = _make_std_mat(Color(0.92, 0.92, 0.92), 0.25)
	_sphere_mesh.visible = false
	_world_root.add_child(_sphere_mesh)

	# 3 Mannequins (0, 1 dark; 2 silver)
	for i in range(3):
		var m := _build_mannequin(i == 2)
		m.visible = false
		_world_root.add_child(m)
		_mannequins.append(m)

	# UnderwaterTest neutral white targets at two depths (deep left, shallow right)
	_uw_targets = Node3D.new()
	_uw_targets.visible = false
	var wmat := _make_std_mat(Color(0.92, 0.92, 0.92), 0.85)
	for cfg_t in [
		{"pos": Vector3(0.0, 0.06, -0.72), "sz": Vector3(0.85, 0.08, 0.85)},
		{"pos": Vector3(0.0, 0.30, 0.72), "sz": Vector3(0.85, 0.08, 0.85)},
	]:
		var tm := MeshInstance3D.new()
		var box := BoxMesh.new()
		box.size = cfg_t["sz"]
		tm.mesh = box
		tm.material_override = wmat
		tm.position = cfg_t["pos"]
		_uw_targets.add_child(tm)
	_world_root.add_child(_uw_targets)

	_cam = Camera3D.new()
	_cam.keep_aspect = Camera3D.KEEP_WIDTH
	_cam.near = 0.05
	_cam.far = 100.0
	_cam.current = true
	_world_root.add_child(_cam)

func _build_flip_colliders(frame_cols: Array) -> Array:
	var out: Array = []
	for c_var in frame_cols:
		if not (c_var is Dictionary):
			continue
		var c := c_var as Dictionary
		if not bool(c.get("active", true)):
			continue
		var shape := str(c.get("shape", "sphere")).to_lower()
		var pos := _ue_pos_to_godot(c.get("position_cm", [0, 0, 0])) - _domain_origin_godot
		var vel := _ue_vel_to_godot(c.get("velocity_cm_s", [0, 0, 0]))
		var rad := float(c.get("radius_cm", 50.0)) * 0.01
		var hl := float(c.get("half_length_cm", 0.0)) * 0.01
		var rot_b := _ue_rot_to_godot_basis(c.get("rotation_deg", [0, 0, 0]))
		var row := {
			"godot_meters": true,
			"id": str(c.get("id", "")),
			"type": shape if shape in ["sphere", "box", "capsule"] else "sphere",
			"position": pos,
			"velocity": vel,
			"radius": rad,
			"extents": Vector3(rad, hl, rad) if shape == "capsule" else (Vector3(hl, 0.75, rad) if shape == "box" else Vector3(rad, rad, rad)),
			"inv_basis": rot_b.inverse(),
		}
		out.append(row)
	return out

func _apply_frame_visuals(shot_cfg: Dictionary, frame: Dictionary) -> void:
	var cam_pos := _ue_pos_to_godot(frame["camera_location_cm"])
	var cam_tgt := _ue_pos_to_godot(frame["camera_target_cm"])
	_cam.fov = float(frame.get("camera_hfov_deg", 64.0))
	_cam.look_at_from_position(cam_pos, cam_tgt, Vector3.UP)

	var nm := int(shot_cfg.get("num_mannequins", 0))
	for i in range(3):
		_mannequins[i].visible = (i < nm)
	_sphere_mesh.visible = bool(shot_cfg.get("has_sphere", false))
	_uw_targets.visible = (str(shot_cfg.get("shot", "")) == "UnderwaterTest")

	# Track per-mannequin mean foot/calf XZ to place upper body consistently with UE
	var m_acc := [Vector3.ZERO, Vector3.ZERO, Vector3.ZERO]
	var m_cnt := [0, 0, 0]
	var leg_pos := [{}, {}, {}]
	for c_var in frame.get("colliders", []):
		if not (c_var is Dictionary):
			continue
		var c := c_var as Dictionary
		var cid := str(c.get("id", ""))
		var pos := _ue_pos_to_godot(c.get("position_cm", [0, 0, 0]))
		if cid == "sphere_main":
			_sphere_mesh.position = pos
		elif cid.begins_with("mannequin_"):
			var parts := cid.split("_")
			if parts.size() >= 4:
				var mi := clampi(int(parts[1]), 0, 2)
				var bname := parts[2] + "_" + parts[3]
				m_acc[mi] += pos
				m_cnt[mi] += 1
				leg_pos[mi][bname] = pos
	for i in range(nm):
		if m_cnt[i] > 0:
			var center: Vector3 = m_acc[i] / float(m_cnt[i])
			_mannequins[i].position = Vector3(center.x, 0.0, center.z)
			for bname in leg_pos[i].keys():
				var child := _mannequins[i].get_node_or_null(bname)
				if child is Node3D:
					(child as Node3D).global_position = leg_pos[i][bname]

func _recreate_player(seed_val: int, shot_cfg: Dictionary = {}, refraction_strength: float = 0.0) -> void:
	if _player != null and is_instance_valid(_player):
		_player.queue_free()
		await process_frame
	var script_cls: GDScript = load("res://addons/angara_fx/runtime/effect_player.gd")
	_player = script_cls.new()
	_player.set("effect", _effect)
	_player.set("auto_play", false)
	_player.set("simulation_clock", 1) # Fixed step controlled by runner
	_player.position = _domain_origin_godot
	var sname := str(shot_cfg.get("shot", ""))
	var init_fill_cm := float(shot_cfg.get("initial_fill_cm", _manifest.get("water_height_cm", 50.0)))
	var water_h_cm := init_fill_cm + maxf(0.0, -float(_domain_origin_cm[2]))
	var init_flow := [-237.0, 15.0, 0.0] if sname == "C" else [0.0, 0.0, 0.0]
	var up := {
		"quality_profile": "source",
		"rng_seed": seed_val,
		"refraction_strength": refraction_strength,
		"User.Water Height": water_h_cm,
		"User.RFX Initial Flow": init_flow,
		"User.RFX Bow Centre": Vector3(0.0, 0.0, -500.0),
		"User.RFX Bow Motion": Vector3.ZERO,
		"User.RFX Release Flow": Vector3.ZERO,
		"domain_origin_cm": _domain_origin_cm,
	}
	_player.set("user_parameters", up)
	_world_root.add_child(_player)
	_player.call("restart")
	await process_frame
	var solvers: Array = _player.get("_flip3d_solvers") if _player.get("_flip3d_solvers") is Array else []
	if solvers.is_empty():
		push_error("FLIP3D solvers failed to initialize! diagnostics=" + str(_player.get("last_diagnostics")))
		quit(2)
	else:
		var scfg: Dictionary = solvers[0].get("cfg", {})
		var sflip: NBNativeFLIPFluid = solvers[0].get("flip")
		print("SHOT_INIT ", sname, " water_h=", scfg.get("water_height_m"), " rfx_tank=", scfg.get("rfx_tank_profile"), " init_flow=", scfg.get("rfx_initial_flow"), " particles=", sflip.get_particle_count())

func _set_water_visible(vis: bool) -> void:
	if _player == null or not is_instance_valid(_player):
		return
	if vis:
		_player.visible = true
		_player.call("set_render_emitter_filter", PackedStringArray(), false)
	else:
		_player.call("set_render_emitter_filter", PackedStringArray(["__none__"]), true)
		_player.visible = true
		for ch in _player.get_children(true):
			if ch is Node3D and ch.name != "FLIPSecondaryWhitewater":
				(ch as Node3D).visible = false

func _set_pass_mode(mode: String) -> void:
	var solvers: Array = _player.get("_flip3d_solvers") if (_player != null and _player.get("_flip3d_solvers") is Array) else []
	if mode == "beauty":
		_env_node.environment.background_color = Color(0.16, 0.17, 0.19)
		_floor_mesh.visible = true
		_backdrop_mesh.visible = true
		_set_water_visible(true)
		FlipRuntime.set_secondary_visibility(solvers, 1.0, 1.0, 0.18)
	elif mode == "water_only":
		_env_node.environment.background_color = Color(0.16, 0.17, 0.19)
		_floor_mesh.visible = true
		_backdrop_mesh.visible = true
		_set_water_visible(true)
		FlipRuntime.set_secondary_visibility(solvers, 0.0, 0.0, 0.0)
	elif mode in ["secondary_only", "foam_only", "spray_only"]:
		_env_node.environment.background_color = Color(0.0, 0.0, 0.0)
		_floor_mesh.visible = false
		_backdrop_mesh.visible = false
		_sphere_mesh.visible = false
		for m in _mannequins:
			m.visible = false
		_uw_targets.visible = false
		_set_water_visible(false)
		if mode == "foam_only":
			FlipRuntime.set_secondary_visibility(solvers, 0.0, 1.0, 0.0)
		elif mode == "spray_only":
			FlipRuntime.set_secondary_visibility(solvers, 1.0, 0.0, 0.0)
		else:
			FlipRuntime.set_secondary_visibility(solvers, 1.0, 1.0, 0.18)
	elif mode == "background":
		_env_node.environment.background_color = Color(0.16, 0.17, 0.19)
		_floor_mesh.visible = true
		_backdrop_mesh.visible = true
		_set_water_visible(false)
		FlipRuntime.set_secondary_visibility(solvers, 0.0, 0.0, 0.0)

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
			var num := int(fn.substr(6, 4))
			out[num] = true
		fn = da.get_next()
	return out

func _count_secondary_states() -> Dictionary:
	var solvers: Array = _player.get("_flip3d_solvers") if (_player != null and _player.get("_flip3d_solvers") is Array) else []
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
	var airborne := 0
	var surface := 0
	var spray := 0
	var foam := 0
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

func _save_capture(dir_path: String, vframe: int) -> void:
	DirAccess.make_dir_recursive_absolute(dir_path)
	await RenderingServer.frame_post_draw
	var img: Image = root.get_viewport().get_texture().get_image()
	var tag := "frame_%04d" % vframe
	# Linear HDR EXR at 960x540 (decode sRGB viewport to linear float!)
	var hdr := img.duplicate()
	if hdr.get_width() != 960 or hdr.get_height() != 540:
		hdr.resize(960, 540, Image.INTERPOLATE_BILINEAR)
	if hdr.get_format() != Image.FORMAT_RGBAF and hdr.get_format() != Image.FORMAT_RGBAH:
		hdr.srgb_to_linear()
		hdr.convert(Image.FORMAT_RGBAF)
	hdr.save_exr(dir_path + "/" + tag + ".exr")
	# sRGB PNG at 768x432
	var sdr := img.duplicate()
	if sdr.get_width() != 768 or sdr.get_height() != 432:
		sdr.resize(768, 432, Image.INTERPOLATE_BILINEAR)
	sdr.save_png(dir_path + "/" + tag + ".png")

func _extract_bow_ue(frame_cols: Array) -> Array:
	for c_var in frame_cols:
		if c_var is Dictionary and str((c_var as Dictionary).get("id", "")) == "sphere_main":
			var c := c_var as Dictionary
			var p: Array = c.get("position_cm", [0.0, 0.0, -500.0])
			var v: Array = c.get("velocity_cm_s", [0.0, 0.0, 0.0])
			return [Vector3(float(p[0]), float(p[1]), float(p[2])), Vector3(float(v[0]), float(v[1]), float(v[2]))]
	return [Vector3(0.0, 0.0, -500.0), Vector3.ZERO]

func _step_sim(cols: Array, dt: float, bow_c_ue: Vector3 = Vector3(0.0, 0.0, -500.0), bow_m_ue: Vector3 = Vector3.ZERO, rel_flow_ue: Vector3 = Vector3.ZERO) -> void:
	var up: Dictionary = _player.get("user_parameters")
	up["User.RFX Bow Centre"] = bow_c_ue
	up["User.RFX Bow Motion"] = bow_m_ue
	up["User.RFX Release Flow"] = rel_flow_ue
	_player.call("set_fluid_colliders", cols)
	_player.call("advance", dt)

func _run_shot(shot_cfg: Dictionary, seed_val: int, passes: Array, refraction_strength: float = 0.0, tag_suffix: String = "") -> Dictionary:
	var sname := str(shot_cfg["shot"])
	var warmup := int(shot_cfg.get("warmup_steps", 24))
	var dt := float(_manifest.get("fixed_dt", 1.0 / 60.0))
	var frames: Array = shot_cfg.get("frames", [])
	var wanted := _ue_frame_set(sname)
	await _recreate_player(seed_val, shot_cfg, refraction_strength)

	var is_c := (sname == "C")
	var use_paddle := is_c and bool(shot_cfg.get("has_wave_paddle", false))
	var use_bow := bool(shot_cfg.get("has_sphere", false)) or sname in ["A", "StaticTest", "StopTest"]
	var base_cols := _build_flip_colliders(frames[0].get("colliders", [])) if not frames.is_empty() else []
	for bc in base_cols:
		if bc is Dictionary:
			(bc as Dictionary)["velocity"] = Vector3.ZERO
	var base_bow := _extract_bow_ue(frames[0].get("colliders", [])) if (use_bow and not frames.is_empty()) else [Vector3(0.0, 0.0, -500.0), Vector3.ZERO]
	base_bow[1] = Vector3.ZERO
	for w in range(warmup):
		var wcols: Array = base_cols.duplicate(true)
		if use_paddle and w >= 4 and w < 30:
			var t_p := float(w - 4) / 26.0
			var pz := lerpf(-4.25, -2.05, t_p)
			wcols.append({
				"godot_meters": true,
				"id": "wave_paddle_c_warmup",
				"type": "box",
				"position": Vector3(0.0, 0.45, pz) - _domain_origin_godot,
				"velocity": Vector3(0.0, 0.0, 5.1),
				"radius": 0.22,
				"extents": Vector3(1.25, 0.65, 0.22),
				"inv_basis": Basis.IDENTITY,
			})
		_step_sim(wcols, dt, base_bow[0], base_bow[1], Vector3.ZERO)

	var max_cols := 0
	var col_ids: Array = []
	var captured := 0
	var sim_steps := warmup
	for fi in range(frames.size()):
		var f: Dictionary = frames[fi]
		var target_step := int(f.get("sim_step", warmup + fi * 2))
		var cols := _build_flip_colliders(f.get("colliders", []))
		var bow := _extract_bow_ue(f.get("colliders", [])) if use_bow else [Vector3(0.0, 0.0, -500.0), Vector3.ZERO]
		if cols.size() > max_cols:
			max_cols = cols.size()
			col_ids = []
			for c in cols:
				col_ids.append(str(c.get("id", "")))
		while sim_steps < target_step:
			var lsec := maxf(0.0, float(sim_steps - warmup) * dt)
			var rel_f := _release_flow_at(lsec) if is_c else Vector3.ZERO
			_step_sim(cols, dt, bow[0], bow[1], rel_f)
			sim_steps += 1
		var vf := int(f.get("video_frame", fi))
		if wanted.has(vf):
			for pmode in passes:
				_apply_frame_visuals(shot_cfg, f)
				_set_pass_mode(pmode)
				await process_frame
				var dir_name := ("shot_%s_seed%d_%s" % [sname, seed_val, pmode]) if sname in ["A", "B", "C", "D", "E"] else ("shot_%s_%s%s" % [sname, pmode, tag_suffix])
				await _save_capture(_out_root + "/" + dir_name, vf)
			if sname == "StopTest":
				var st_cnt := _count_secondary_states()
				print("STOP_TEST f=", vf, " airborne=", st_cnt["airborne"], " surface=", st_cnt["surface"], " spray=", st_cnt["spray"], " foam=", st_cnt["foam"])
			captured += 1
	print("SHOT_DONE ", sname, " seed=", seed_val, " passes=", passes, " frames=", captured, " max_cols=", max_cols)
	return {"shot": sname, "seed": seed_val, "captured_frames": captured, "max_colliders": max_cols, "collider_ids": col_ids}

func _run_fps_benchmark(shot_a: Dictionary) -> Dictionary:
	DisplayServer.window_set_vsync_mode(DisplayServer.VSYNC_DISABLED)
	DisplayServer.window_set_size(Vector2i(1280, 720))
	await process_frame
	await process_frame
	var dt := 1.0 / 60.0
	var frames: Array = shot_a.get("frames", [])
	var runs: Array = []
	var grid_info := {}
	for r in range(3):
		await _recreate_player(101 + r, shot_a, 0.0)
		_set_pass_mode("beauty")
		# Warmup 24 frames
		var b0 := _extract_bow_ue(frames[0]["colliders"])
		for w in range(24):
			_step_sim(_build_flip_colliders(frames[0]["colliders"]), dt, b0[0], b0[1], Vector3.ZERO)
		var solvers: Array = _player.get("_flip3d_solvers") if _player.get("_flip3d_solvers") is Array else []
		if not solvers.is_empty():
			var flip: NBNativeFLIPFluid = solvers[0]["flip"]
			grid_info = {
				"sim_grid": [flip.get_grid_size().x, flip.get_grid_size().y, flip.get_grid_size().z],
				"sdf_grid": [flip.get_sdf_size().x, flip.get_sdf_size().y, flip.get_sdf_size().z],
				"flip_particles": flip.get_particle_count(),
				"secondary_max": flip.get_secondary_max_count(),
			}
		var frame_ms: Array[float] = []
		var t_start := Time.get_ticks_usec()
		var fi := 0
		while float(Time.get_ticks_usec() - t_start) < 10.0e6:
			var t0 := Time.get_ticks_usec()
			var f: Dictionary = frames[fi % frames.size()]
			_apply_frame_visuals(shot_a, f)
			var bow := _extract_bow_ue(f["colliders"])
			_step_sim(_build_flip_colliders(f["colliders"]), dt, bow[0], bow[1], Vector3.ZERO)
			await process_frame
			frame_ms.append(float(Time.get_ticks_usec() - t0) * 0.001)
			fi += 1
		var total_s := float(Time.get_ticks_usec() - t_start) * 1.0e-6
		frame_ms.sort()
		var p50 := frame_ms[frame_ms.size() / 2] if not frame_ms.is_empty() else 0.0
		var p95 := frame_ms[mini(frame_ms.size() - 1, int(floor(float(frame_ms.size()) * 0.95)))] if not frame_ms.is_empty() else 0.0
		var fps := float(frame_ms.size()) / maxf(total_s, 1e-4)
		runs.append({"run": r + 1, "frames": frame_ms.size(), "seconds": snappedf(total_s, 0.01), "fps": snappedf(fps, 0.01), "p50_ms": snappedf(p50, 0.01), "p95_ms": snappedf(p95, 0.01)})
		print("FPS_BENCH run=", r + 1, " fps=", snappedf(fps, 0.01), " p50_ms=", snappedf(p50, 0.01), " p95_ms=", snappedf(p95, 0.01), " frames=", frame_ms.size())
	var fps_arr := [float(runs[0]["fps"]), float(runs[1]["fps"]), float(runs[2]["fps"])]
	var p95_arr := [float(runs[0]["p95_ms"]), float(runs[1]["p95_ms"]), float(runs[2]["p95_ms"])]
	fps_arr.sort()
	p95_arr.sort()
	return {"resolution": "1280x720", "vsync": false, "runs": runs, "median_fps": fps_arr[1], "median_p95_ms": p95_arr[1], "grid": grid_info}

func _run() -> void:
	var uargs := OS.get_cmdline_user_args()
	var skip_fps := false
	for i in range(uargs.size()):
		if uargs[i] == "--iter-dir" and i + 1 < uargs.size():
			_ue_root = uargs[i + 1]
			_manifest_path = _ue_root + "/shot_manifest.json"
			_out_root = _ue_root + "/godot"
		elif uargs[i] == "--effect" and i + 1 < uargs.size():
			_effect_path = uargs[i + 1]
		elif uargs[i] == "--keyframes-only":
			_keyframes_only = true
		elif uargs[i] == "--skip-fps":
			skip_fps = true
	_manifest = JSON.parse_string(FileAccess.get_file_as_string(_manifest_path))
	_domain_origin_cm = _manifest.get("domain_origin_cm", [0.0, 0.0, 0.0])
	_domain_origin_godot = _ue_pos_to_godot(_domain_origin_cm)
	_effect = ResourceLoader.load(_effect_path, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP)
	if _effect == null:
		push_error("Failed to load " + _effect_path)
		quit(1)
		return
	DisplayServer.window_set_size(Vector2i(960, 540))
	_setup_scene()
	await process_frame

	var shots_by_name := {}
	for s in _manifest.get("shots", []):
		shots_by_name[str(s["shot"])] = s

	var report := {"shots": [], "fps_benchmark_1280x720": {}}
	for sname in ["A", "B", "C", "D", "E"]:
		var sc: Dictionary = shots_by_name[sname]
		report["shots"].append(await _run_shot(sc, 101, ["beauty", "water_only", "secondary_only", "foam_only", "spray_only", "background"]))
		report["shots"].append(await _run_shot(sc, 202, ["beauty"]))
		report["shots"].append(await _run_shot(sc, 303, ["beauty"]))

	if shots_by_name.has("StaticTest"):
		report["shots"].append(await _run_shot(shots_by_name["StaticTest"], 101, ["beauty"]))
	if shots_by_name.has("StopTest"):
		report["shots"].append(await _run_shot(shots_by_name["StopTest"], 101, ["beauty"]))
	if shots_by_name.has("UnderwaterTest"):
		report["shots"].append(await _run_shot(shots_by_name["UnderwaterTest"], 101, ["beauty", "background"], 0.0, ""))
		report["shots"].append(await _run_shot(shots_by_name["UnderwaterTest"], 101, ["beauty"], 0.04, "_refraction_on"))

	if not skip_fps:
		report["fps_benchmark_1280x720"] = await _run_fps_benchmark(shots_by_name["A"])

	DirAccess.make_dir_recursive_absolute(_out_root)
	var f := FileAccess.open(_out_root + "/godot_iter_summary.json", FileAccess.WRITE)
	f.store_string(JSON.stringify(report, "\t"))
	f.close()
	print("REDEFINEFX_GODOT_DONE -> ", _out_root + "/godot_iter_summary.json")
	quit(0)
