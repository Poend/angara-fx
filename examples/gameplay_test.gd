extends Node3D
## Геймплейный тест — большая водная арена (12x12 м), интерактивная сфера и контроллер Manny от 3-го лица сверху под углом.

const ARENA_SIZE := 10.0
const ARENA_HALF := ARENA_SIZE * 0.5
const WALL_HEIGHT := 1.15
const WALL_THICKNESS := 0.40
const WATER_DEPTH := 0.48
const WATER_DOMAIN_HEIGHT := 2.4
const SPHERE_RADIUS := 0.52

const PLAYER_SPEED := 5.2
const PLAYER_WATER_SPEED := 4.5
const PLAYER_ACCEL := 26.0
const PLAYER_DECEL := 22.0
const PLAYER_JUMP_VEL := 6.4
const PLAYER_GRAVITY := 17.5
const PLAYER_PUSH_IMPULSE := 6.5

@export var effect_path: String = "res://redefinefx_imported/RedefineFXWater/NS_RedefineFX_Water/effect.tres"
@export var assets_dir: String = "res://redefinefx_assets/scene_assets"
@export var anims_dir: String = "res://redefinefx_assets/gameplay_anims"

var _water_player: Node3D = null
var _effect: Resource = null
var _player_body: CharacterBody3D = null
var _player_visual: Node3D = null
var _player_skel: Skeleton3D = null
var _player_ap: AnimationPlayer = null
var _bone_foot_l: int = -1
var _bone_foot_r: int = -1
var _prev_foot_l := Vector3.ZERO
var _prev_foot_r := Vector3.ZERO
var _prev_feet_valid := false
var _anim_state: String = ""
var _has_idle_anim := false
var _has_run_anim := false
var _has_jump_anim := false
var _has_fall_anim := false
var _has_land_anim := false
var _was_on_floor := true
var _land_timer := 0.0

var _sphere_body: RigidBody3D = null
var _cam: Camera3D = null
var _cam_pivot := Vector3.ZERO
var _cam_zoom := 1.0
var _cam_yaw := 0.0
var _hud_label: Label = null
var _sim_time := 0.0
var _fps_smooth := 60.0

static func _find_first(root: Node, cls_name: String) -> Node:
	if root.is_class(cls_name):
		return root
	for ch in root.get_children():
		var hit := _find_first(ch, cls_name)
		if hit != null:
			return hit
	return null

static func _make_mat(col: Color, rough: float, metal: float = 0.0) -> StandardMaterial3D:
	var m := StandardMaterial3D.new()
	m.albedo_color = col
	m.roughness = rough
	m.metallic = metal
	return m

func _ready() -> void:
	DisplayServer.window_set_title("Геймплейный тест — Angara FX")
	_build_environment_and_lights()
	_build_arena()
	_build_water()
	_build_sphere()
	_build_player()
	_build_camera()
	_build_hud()
	_cam_pivot = _player_body.global_position
	_update_camera(1.0)

func _build_environment_and_lights() -> void:
	# Match RedefineFX studio lighting (examples/redefinefx_water_scene.gd):
	# DaylightAmbientCubemap.hdr + linear tonemap + Key/Fill + OverheadCard + FarStrip rim glints.
	var env_node := WorldEnvironment.new()
	env_node.name = "WorldEnvironment"
	var env := Environment.new()
	var hdr_path := assets_dir.path_join("DaylightAmbientCubemap.hdr")
	if ResourceLoader.exists(hdr_path):
		var sky := Sky.new()
		var smat := PanoramaSkyMaterial.new()
		smat.panorama = ResourceLoader.load(hdr_path)
		sky.sky_material = smat
		env.background_mode = Environment.BG_SKY
		env.sky = sky
		env.background_energy_multiplier = 0.28
		env.ambient_light_source = Environment.AMBIENT_SOURCE_SKY
		env.ambient_light_sky_contribution = 1.0
		env.ambient_light_energy = 0.46
		env.reflected_light_source = Environment.REFLECTION_SOURCE_SKY
	else:
		env.background_mode = Environment.BG_COLOR
		env.background_color = Color(0.06, 0.08, 0.11)
		env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
		env.ambient_light_color = Color(0.45, 0.52, 0.60)
		env.ambient_light_energy = 0.46
	env.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	env.tonemap_exposure = 1.05
	env.glow_enabled = false
	env_node.environment = env
	add_child(env_node)

	# KeyDirectionalLight (RedefineFX studio key)
	var key := DirectionalLight3D.new()
	key.name = "KeyDirectionalLight"
	key.look_at_from_position(Vector3.ZERO, Vector3(0.65, -0.78, -0.35).normalized(), Vector3.UP)
	key.light_color = Color(1.0, 0.98, 0.95)
	key.light_energy = 2.15
	key.shadow_enabled = true
	key.directional_shadow_max_distance = 32.0
	add_child(key)

	# FillDirectionalLight (RedefineFX cool studio fill)
	var fill := DirectionalLight3D.new()
	fill.name = "FillDirectionalLight"
	fill.look_at_from_position(Vector3.ZERO, Vector3(-0.60, -0.50, 0.40).normalized(), Vector3.UP)
	fill.light_color = Color(0.80, 0.88, 0.96)
	fill.light_energy = 0.62
	fill.shadow_enabled = false
	add_child(fill)

	# OverheadCard softbox (creates signature RedefineFX bright overhead specular glints on ripples)
	var overhead := SpotLight3D.new()
	overhead.name = "OverheadCard"
	overhead.look_at_from_position(Vector3(-2.5, 6.2, -3.5), Vector3(0.5, 0.4, 0.5), Vector3.UP)
	overhead.light_color = Color(1.0, 0.96, 0.88)
	overhead.light_energy = 5.4
	overhead.spot_range = 24.0
	overhead.spot_angle = 72.0
	overhead.spot_attenuation = 1.2
	overhead.shadow_enabled = false
	add_child(overhead)

	# FarStrip rim/glint light (RedefineFX rear studio strip reflection)
	var far_strip := SpotLight3D.new()
	far_strip.name = "FarStrip"
	far_strip.look_at_from_position(Vector3(3.8, 3.6, -4.8), Vector3(-0.6, 0.3, 1.2), Vector3.UP)
	far_strip.light_color = Color(0.89, 0.96, 1.0)
	far_strip.light_energy = 4.2
	far_strip.spot_range = 22.0
	far_strip.spot_angle = 74.0
	far_strip.spot_attenuation = 1.2
	far_strip.shadow_enabled = false
	add_child(far_strip)

func _build_arena() -> void:
	var arena := StaticBody3D.new()
	arena.name = "WaterArena"
	add_child(arena)

	# Bright studio floor so RedefineFX turquoise transmission, depth shadows & glints pop cleanly
	var mat_floor := _make_mat(Color(0.24, 0.27, 0.30), 0.34, 0.16)
	var mat_tile := _make_mat(Color(0.32, 0.36, 0.40), 0.30, 0.20)
	var mat_wall := _make_mat(Color(0.16, 0.19, 0.23), 0.45, 0.15)
	var mat_rim := _make_mat(Color(0.30, 0.34, 0.39), 0.28, 0.32)

	# Arena floor (top surface at y = 0.0)
	var floor_thickness := 0.4
	var floor_mesh := MeshInstance3D.new()
	floor_mesh.name = "ArenaFloor"
	var fbox := BoxMesh.new()
	fbox.size = Vector3(ARENA_SIZE + WALL_THICKNESS * 2.0, floor_thickness, ARENA_SIZE + WALL_THICKNESS * 2.0)
	floor_mesh.mesh = fbox
	floor_mesh.material_override = mat_floor
	floor_mesh.position = Vector3(0.0, -floor_thickness * 0.5, 0.0)
	arena.add_child(floor_mesh)

	var floor_col := CollisionShape3D.new()
	var fshape := BoxShape3D.new()
	fshape.size = fbox.size
	floor_col.shape = fshape
	floor_col.position = floor_mesh.position
	arena.add_child(floor_col)

	# Subtle underwater reference strips so refraction & waves read clearly
	for ix in [-3.0, 0.0, 3.0]:
		var strip := MeshInstance3D.new()
		var sbox := BoxMesh.new()
		sbox.size = Vector3(0.12, 0.006, ARENA_SIZE - 0.6)
		strip.mesh = sbox
		strip.material_override = mat_tile
		strip.position = Vector3(ix, 0.003, 0.0)
		arena.add_child(strip)
	for iz in [-3.0, 0.0, 3.0]:
		var strip_z := MeshInstance3D.new()
		var sbox_z := BoxMesh.new()
		sbox_z.size = Vector3(ARENA_SIZE - 0.6, 0.006, 0.12)
		strip_z.mesh = sbox_z
		strip_z.material_override = mat_tile
		strip_z.position = Vector3(0.0, 0.003, iz)
		arena.add_child(strip_z)

	# 4 enclosing basin walls
	var wall_defs := [
		{"name": "WallNorth", "pos": Vector3(0.0, WALL_HEIGHT * 0.5, -ARENA_HALF - WALL_THICKNESS * 0.5), "size": Vector3(ARENA_SIZE + WALL_THICKNESS * 2.0, WALL_HEIGHT, WALL_THICKNESS)},
		{"name": "WallSouth", "pos": Vector3(0.0, WALL_HEIGHT * 0.5, ARENA_HALF + WALL_THICKNESS * 0.5), "size": Vector3(ARENA_SIZE + WALL_THICKNESS * 2.0, WALL_HEIGHT, WALL_THICKNESS)},
		{"name": "WallWest", "pos": Vector3(-ARENA_HALF - WALL_THICKNESS * 0.5, WALL_HEIGHT * 0.5, 0.0), "size": Vector3(WALL_THICKNESS, WALL_HEIGHT, ARENA_SIZE)},
		{"name": "WallEast", "pos": Vector3(ARENA_HALF + WALL_THICKNESS * 0.5, WALL_HEIGHT * 0.5, 0.0), "size": Vector3(WALL_THICKNESS, WALL_HEIGHT, ARENA_SIZE)},
	]
	for wd in wall_defs:
		var wm := MeshInstance3D.new()
		wm.name = wd["name"]
		var wb := BoxMesh.new()
		wb.size = wd["size"]
		wm.mesh = wb
		wm.material_override = mat_wall
		wm.position = wd["pos"]
		arena.add_child(wm)

		var rim := MeshInstance3D.new()
		var rb := BoxMesh.new()
		var sz: Vector3 = wd["size"]
		rb.size = Vector3(sz.x + 0.04, 0.08, sz.z + 0.04)
		rim.mesh = rb
		rim.material_override = mat_rim
		rim.position = Vector3(wd["pos"].x, WALL_HEIGHT + 0.04, wd["pos"].z)
		arena.add_child(rim)

		var wc := CollisionShape3D.new()
		var ws := BoxShape3D.new()
		ws.size = Vector3(sz.x, WALL_HEIGHT + 2.5, sz.z)
		wc.shape = ws
		wc.position = Vector3(wd["pos"].x, (WALL_HEIGHT + 2.5) * 0.5, wd["pos"].z)
		arena.add_child(wc)

	# Outer dark studio apron
	var apron := MeshInstance3D.new()
	apron.name = "OuterApron"
	var abox := BoxMesh.new()
	abox.size = Vector3(48.0, 0.1, 48.0)
	apron.mesh = abox
	apron.material_override = _make_mat(Color(0.035, 0.040, 0.048), 0.70, 0.05)
	apron.position = Vector3(0.0, -0.45, 0.0)
	arena.add_child(apron)

func _build_water() -> void:
	if not ResourceLoader.exists(effect_path):
		push_warning("GameplayTest: water effect not found at %s" % effect_path)
		return
	_effect = ResourceLoader.load(effect_path, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP)
	if _effect == null:
		return
	var player_cls: GDScript = load("res://addons/angara_fx/runtime/effect_player.gd")
	_water_player = player_cls.new()
	_water_player.name = "ArenaWaterPlayer"
	_water_player.set("effect", _effect)
	_water_player.set("autoplay", false)
	_water_player.set("simulation_clock", 1)
	_water_player.position = Vector3.ZERO

	# 10x10 m high-res RedefineFX studio water domain (7.8 cm cells, 256x56x256 SDF, exact RedefineFX optics)
	var up := {
		"quality_profile": "source",
		"rng_seed": 2026,
		"refraction_strength": 0.0,
		"User.World Grid Extents": [ARENA_SIZE * 100.0, ARENA_SIZE * 100.0, WATER_DOMAIN_HEIGHT * 100.0],
		"User.Num Cells Max Axis": 128,
		"User.Pressure Iterations": 48,
		"User.Particles Per Cell": 8,
		"User.Water Height": WATER_DEPTH * 100.0,
		"User.RFX Initial Flow": [0.0, 0.0, 0.0],
		"User.RFX Bow Centre": Vector3(0.0, 0.0, -500.0),
		"User.RFX Bow Motion": Vector3.ZERO,
		"User.RFX Release Flow": Vector3.ZERO,
	}
	_water_player.set("user_parameters", up)
	add_child(_water_player)
	_water_player.call("restart")
	_water_player.set_process(false)
	_water_player.set_physics_process(false)

func _build_sphere() -> void:
	_sphere_body = RigidBody3D.new()
	_sphere_body.name = "InteractiveSphere"
	_sphere_body.mass = 12.0
	_sphere_body.can_sleep = false
	_sphere_body.linear_damp = 0.85
	_sphere_body.angular_damp = 0.75
	_sphere_body.position = Vector3(2.6, SPHERE_RADIUS + 0.05, -1.4)

	var sm := MeshInstance3D.new()
	var sph := SphereMesh.new()
	sph.radius = SPHERE_RADIUS
	sph.height = SPHERE_RADIUS * 2.0
	sph.radial_segments = 48
	sph.rings = 24
	sm.mesh = sph
	sm.material_override = _make_mat(Color(0.46, 0.50, 0.55), 0.24, 0.30)
	_sphere_body.add_child(sm)

	var sc := CollisionShape3D.new()
	var cs := SphereShape3D.new()
	cs.radius = SPHERE_RADIUS
	sc.shape = cs
	_sphere_body.add_child(sc)

	var pmat := PhysicsMaterial.new()
	pmat.bounce = 0.32
	pmat.friction = 0.45
	_sphere_body.physics_material_override = pmat
	add_child(_sphere_body)

func _load_animation_from_fbx(path: String, loop_anim: bool) -> Animation:
	if not ResourceLoader.exists(path):
		return null
	var scn: PackedScene = ResourceLoader.load(path)
	if scn == null:
		return null
	var inst := scn.instantiate()
	var ap := _find_first(inst, "AnimationPlayer") as AnimationPlayer
	var out: Animation = null
	if ap != null:
		var names := ap.get_animation_list()
		if not names.is_empty():
			var src := ap.get_animation(names[0])
			if src != null:
				out = src.duplicate(true)
				out.loop_mode = Animation.LOOP_LINEAR if loop_anim else Animation.LOOP_NONE
				for ti in range(out.get_track_count() - 1, -1, -1):
					var np := String(out.track_get_path(ti))
					if (np.ends_with(":root") or np.ends_with(":Root")) and out.track_get_type(ti) == Animation.TYPE_POSITION_3D:
						out.remove_track(ti)
						continue
					if np.begins_with("Skeleton3D:"):
						out.track_set_path(ti, NodePath("SKM_Manny_Simple/Skeleton3D:" + np.substr(11)))
	inst.free()
	return out

func _find_anim_file(candidates: Array[String]) -> String:
	var dirs: Array[String] = [anims_dir, assets_dir]
	for dir_path: String in dirs:
		for fname: String in candidates:
			var full: String = dir_path.path_join(fname)
			if ResourceLoader.exists(full):
				return full
	return ""

func _build_player() -> void:
	_player_body = CharacterBody3D.new()
	_player_body.name = "PlayerManny"
	_player_body.position = Vector3(-1.8, 0.02, 1.8)
	_player_body.floor_max_angle = deg_to_rad(46.0)
	add_child(_player_body)

	var col := CollisionShape3D.new()
	var cap := CapsuleShape3D.new()
	cap.radius = 0.30
	cap.height = 1.76
	col.shape = cap
	col.position = Vector3(0.0, 0.88, 0.0)
	_player_body.add_child(col)

	_player_visual = Node3D.new()
	_player_visual.name = "VisualRoot"
	_player_body.add_child(_player_visual)

	var manny_path := assets_dir.path_join("SKM_Manny_Simple.fbx")
	var mat_manny := _make_mat(Color(0.06, 0.07, 0.09), 0.22, 0.82)
	if ResourceLoader.exists(manny_path):
		var scn: PackedScene = ResourceLoader.load(manny_path)
		if scn != null:
			var inst := scn.instantiate() as Node3D
			# SKM_Manny_Simple.fbx faces +Z natively, matching atan2(hv.x, hv.z)
			inst.basis = Basis.IDENTITY
			_player_visual.add_child(inst)
			var mi := _find_first(inst, "MeshInstance3D") as MeshInstance3D
			if mi != null:
				mi.material_override = mat_manny
			_player_skel = _find_first(inst, "Skeleton3D") as Skeleton3D
			_player_ap = _find_first(inst, "AnimationPlayer") as AnimationPlayer
			if _player_skel != null:
				_bone_foot_l = _player_skel.find_bone("foot_l")
				if _bone_foot_l < 0:
					_bone_foot_l = _player_skel.find_bone("calf_l")
				_bone_foot_r = _player_skel.find_bone("foot_r")
				if _bone_foot_r < 0:
					_bone_foot_r = _player_skel.find_bone("calf_r")
			if _player_ap != null:
				var lib := AnimationLibrary.new()
				var idle_path := _find_anim_file(["MM_Idle.fbx", "Manny_Idle.fbx", "Idle.fbx", "MF_Idle.fbx"])
				var run_path := _find_anim_file(["MM_Run_Fwd.fbx", "Manny_Run.fbx", "Run.fbx", "MF_Run_Fwd.fbx", "MM_Walk_Fwd.fbx"])
				var jump_path := _find_anim_file(["MM_Jump.fbx", "Manny_Jump.fbx", "Jump.fbx", "MF_Jump.fbx"])
				var fall_path := _find_anim_file(["MM_Fall_Loop.fbx", "Fall_Loop.fbx"])
				var land_path := _find_anim_file(["MM_Land.fbx", "Land.fbx"])
				var idle_anim := _load_animation_from_fbx(idle_path, true) if not idle_path.is_empty() else null
				var run_anim := _load_animation_from_fbx(run_path, true) if not run_path.is_empty() else null
				var jump_anim := _load_animation_from_fbx(jump_path, false) if not jump_path.is_empty() else null
				var fall_anim := _load_animation_from_fbx(fall_path, true) if not fall_path.is_empty() else null
				var land_anim := _load_animation_from_fbx(land_path, false) if not land_path.is_empty() else null
				if idle_anim != null:
					lib.add_animation(&"idle", idle_anim)
					_has_idle_anim = true
				if run_anim != null:
					lib.add_animation(&"run", run_anim)
					_has_run_anim = true
				if jump_anim != null:
					lib.add_animation(&"jump", jump_anim)
					_has_jump_anim = true
				if fall_anim != null:
					lib.add_animation(&"fall", fall_anim)
					_has_fall_anim = true
				if land_anim != null:
					lib.add_animation(&"land", land_anim)
					_has_land_anim = true
				if _player_ap.has_animation_library(&"gp"):
					_player_ap.remove_animation_library(&"gp")
				_player_ap.add_animation_library(&"gp", lib)
				if _has_idle_anim:
					_set_anim_state("idle")
				elif _has_run_anim:
					_player_ap.assigned_animation = &"gp/run"
					_player_ap.seek(0.0, true)
					_player_ap.pause()
	else:
		var fb := MeshInstance3D.new()
		var cm := CapsuleMesh.new()
		cm.radius = 0.26; cm.height = 1.76
		fb.mesh = cm; fb.position = Vector3(0.0, 0.88, 0.0)
		fb.material_override = mat_manny
		_player_visual.add_child(fb)

func _build_camera() -> void:
	_cam = Camera3D.new()
	_cam.name = "TopDownAngledCamera"
	_cam.fov = 52.0
	_cam.near = 0.1
	_cam.far = 120.0
	_cam.current = true
	add_child(_cam)

func _build_hud() -> void:
	var layer := CanvasLayer.new()
	layer.name = "HUD"
	add_child(layer)

	var panel := PanelContainer.new()
	panel.position = Vector2(14, 14)
	var style := StyleBoxFlat.new()
	style.bg_color = Color(0.04, 0.06, 0.09, 0.72)
	style.corner_radius_top_left = 8
	style.corner_radius_top_right = 8
	style.corner_radius_bottom_left = 8
	style.corner_radius_bottom_right = 8
	style.content_margin_left = 12
	style.content_margin_right = 12
	style.content_margin_top = 8
	style.content_margin_bottom = 8
	panel.add_theme_stylebox_override("panel", style)
	layer.add_child(panel)

	_hud_label = Label.new()
	_hud_label.add_theme_color_override("font_color", Color(0.92, 0.96, 1.0))
	_hud_label.add_theme_font_size_override("font_size", 14)
	panel.add_child(_hud_label)

func _unhandled_input(event: InputEvent) -> void:
	if event is InputEventMouseButton:
		var mb := event as InputEventMouseButton
		if mb.pressed and mb.button_index == MOUSE_BUTTON_WHEEL_UP:
			_cam_zoom = clampf(_cam_zoom - 0.08, 0.65, 1.60)
		elif mb.pressed and mb.button_index == MOUSE_BUTTON_WHEEL_DOWN:
			_cam_zoom = clampf(_cam_zoom + 0.08, 0.65, 1.60)
	elif event is InputEventKey:
		var ke := event as InputEventKey
		if ke.pressed and not ke.echo and ke.keycode == KEY_R:
			_reset_sphere()

func _reset_sphere() -> void:
	if _sphere_body == null:
		return
	_sphere_body.global_position = Vector3(0.0, 1.65, 0.0)
	_sphere_body.linear_velocity = Vector3(0.0, -0.5, 0.0)
	_sphere_body.angular_velocity = Vector3.ZERO

func _set_anim_state(state: String) -> void:
	if _player_ap == null or state == _anim_state:
		return
	_anim_state = state
	match state:
		"jump":
			if _has_jump_anim:
				_player_ap.play(&"gp/jump", 0.08, 1.0)
			elif _has_fall_anim:
				_player_ap.play(&"gp/fall", 0.08, 1.0)
			elif _has_run_anim:
				_player_ap.play(&"gp/run", 0.12, 0.35)
		"fall":
			if _has_fall_anim:
				_player_ap.play(&"gp/fall", 0.12, 1.0)
			elif _has_jump_anim:
				_player_ap.play(&"gp/jump", 0.10, 1.0)
		"land":
			if _has_land_anim:
				_player_ap.play(&"gp/land", 0.06, 1.2)
		"run":
			if _has_run_anim:
				_player_ap.play(&"gp/run", 0.12, 1.15)
		_:
			if _has_idle_anim:
				_player_ap.play(&"gp/idle", 0.16, 1.0)
			elif _has_run_anim:
				_player_ap.assigned_animation = &"gp/run"
				_player_ap.seek(0.0, true)
				_player_ap.pause()

func _get_move_input() -> Vector2:
	var ix := 0.0
	var iz := 0.0
	if Input.is_key_pressed(KEY_D) or Input.is_key_pressed(KEY_RIGHT):
		ix += 1.0
	if Input.is_key_pressed(KEY_A) or Input.is_key_pressed(KEY_LEFT):
		ix -= 1.0
	if Input.is_key_pressed(KEY_S) or Input.is_key_pressed(KEY_DOWN):
		iz += 1.0
	if Input.is_key_pressed(KEY_W) or Input.is_key_pressed(KEY_UP):
		iz -= 1.0
	var v := Vector2(ix, iz)
	if v.length_squared() > 1.0:
		v = v.normalized()
	return v

func _step_player(delta: float) -> void:
	if Input.is_key_pressed(KEY_Q):
		_cam_yaw -= 1.4 * delta
	if Input.is_key_pressed(KEY_E):
		_cam_yaw += 1.4 * delta

	var inp := _get_move_input()
	var fwd := Vector3(-sin(_cam_yaw), 0.0, -cos(_cam_yaw)).normalized()
	var right := Vector3(cos(_cam_yaw), 0.0, -sin(_cam_yaw)).normalized()
	var wish_dir := (right * inp.x - fwd * inp.y)
	if wish_dir.length_squared() > 1e-4:
		wish_dir = wish_dir.normalized()

	var in_water := _player_body.global_position.y < WATER_DEPTH
	var max_spd := PLAYER_WATER_SPEED if in_water else PLAYER_SPEED
	var target_vel := wish_dir * max_spd
	var hv := Vector3(_player_body.velocity.x, 0.0, _player_body.velocity.z)
	var rate := PLAYER_ACCEL if wish_dir.length_squared() > 1e-4 else PLAYER_DECEL
	hv = hv.move_toward(target_vel, rate * delta)
	_player_body.velocity.x = hv.x
	_player_body.velocity.z = hv.z

	if not _player_body.is_on_floor():
		_player_body.velocity.y -= PLAYER_GRAVITY * delta
	elif Input.is_key_pressed(KEY_SPACE):
		_player_body.velocity.y = PLAYER_JUMP_VEL

	_player_body.move_and_slide()

	# Push interactive sphere when player runs into it
	for i in range(_player_body.get_slide_collision_count()):
		var col := _player_body.get_slide_collision(i)
		if col.get_collider() == _sphere_body:
			var push_dir := -col.get_normal()
			push_dir.y = 0.08
			if push_dir.length_squared() > 1e-4:
				_sphere_body.apply_central_impulse(push_dir.normalized() * PLAYER_PUSH_IMPULSE * (0.6 + hv.length() * 0.25))

	# Smoothly face movement direction
	if hv.length() > 0.15:
		var target_yaw := atan2(hv.x, hv.z)
		_player_visual.rotation.y = lerp_angle(_player_visual.rotation.y, target_yaw, clampf(12.0 * delta, 0.0, 1.0))

	# Animation state (Idle / Run / Jump / Fall / Land)
	var on_floor := _player_body.is_on_floor()
	if on_floor and not _was_on_floor and _has_land_anim and hv.length() < 1.2:
		_land_timer = 0.22
	_was_on_floor = on_floor
	if _land_timer > 0.0:
		_land_timer = maxf(0.0, _land_timer - delta)
	if not on_floor:
		if _player_body.velocity.y < -0.8 and _has_fall_anim:
			_set_anim_state("fall")
		else:
			_set_anim_state("jump")
	elif _land_timer > 0.0 and hv.length() < 1.0:
		_set_anim_state("land")
	elif hv.length() > 0.25:
		_set_anim_state("run")
	else:
		_set_anim_state("idle")

func _step_sphere_buoyancy(delta: float) -> void:
	if _sphere_body == null:
		return
	var p := _sphere_body.global_position
	var sub := clampf((WATER_DEPTH - (p.y - SPHERE_RADIUS)) / (SPHERE_RADIUS * 2.0), 0.0, 1.0)
	if sub > 0.0:
		# Buoyant lift + gentle water damping so the sphere floats and bobs naturally
		var buoy := Vector3(0.0, _sphere_body.mass * 12.2 * sub, 0.0)
		_sphere_body.apply_central_force(buoy)
		_sphere_body.linear_velocity *= exp(-0.9 * sub * delta)
		_sphere_body.angular_velocity *= exp(-0.7 * sub * delta)

func _bone_world_pos(bone_idx: int, fallback: Vector3) -> Vector3:
	if _player_skel == null or bone_idx < 0:
		return fallback
	return _player_skel.global_transform * _player_skel.get_bone_global_pose(bone_idx).origin

func _step_water_simulation(delta: float) -> void:
	if _water_player == null:
		return
	var cols: Array = []

	# 1. Interactive Sphere collider (ctype == 0)
	if _sphere_body != null:
		cols.append({
			"godot_meters": true,
			"id": "arena_sphere",
			"type": "sphere",
			"position": _sphere_body.global_position - _water_player.global_position,
			"velocity": _sphere_body.linear_velocity * 1.20,
			"angular_velocity": _sphere_body.angular_velocity,
			"radius": SPHERE_RADIUS,
			"extents": Vector3(SPHERE_RADIUS, SPHERE_RADIUS, SPHERE_RADIUS),
			"inv_basis": _sphere_body.global_transform.basis.inverse(),
		})

	# 2. Player Manny colliders: body cylinder + left/right foot/shin cylinders (ctype == 3)
	var ppos := _player_body.global_position - _water_player.global_position
	var pvel := _player_body.velocity
	cols.append({
		"godot_meters": true,
		"id": "player_torso",
		"type": "cylinder",
		"position": ppos + Vector3(0.0, 0.65, 0.0),
		"velocity": pvel * 1.15,
		"radius": 0.26,
		"extents": Vector3(0.26, 0.52, 0.26),
		"inv_basis": Basis.IDENTITY,
	})

	var fl_pos := _bone_world_pos(_bone_foot_l, _player_body.global_position + Vector3(-0.15, 0.18, 0.0)) - _water_player.global_position
	var fr_pos := _bone_world_pos(_bone_foot_r, _player_body.global_position + Vector3(0.15, 0.18, 0.0)) - _water_player.global_position
	var fl_vel := (fl_pos - _prev_foot_l) / maxf(delta, 0.004) if _prev_feet_valid else pvel
	var fr_vel := (fr_pos - _prev_foot_r) / maxf(delta, 0.004) if _prev_feet_valid else pvel
	fl_vel = (fl_vel * 1.25).limit_length(14.0)
	fr_vel = (fr_vel * 1.25).limit_length(14.0)
	_prev_foot_l = fl_pos
	_prev_foot_r = fr_pos
	_prev_feet_valid = true

	cols.append({
		"godot_meters": true,
		"id": "player_foot_l",
		"type": "cylinder",
		"position": fl_pos + Vector3(0.0, 0.14, 0.0),
		"velocity": fl_vel,
		"radius": 0.16,
		"extents": Vector3(0.16, 0.26, 0.16),
		"inv_basis": Basis.IDENTITY,
	})
	cols.append({
		"godot_meters": true,
		"id": "player_foot_r",
		"type": "cylinder",
		"position": fr_pos + Vector3(0.0, 0.14, 0.0),
		"velocity": fr_vel,
		"radius": 0.16,
		"extents": Vector3(0.16, 0.26, 0.16),
		"inv_basis": Basis.IDENTITY,
	})

	_water_player.call("set_fluid_colliders", cols)
	_water_player.call("advance", minf(delta, 1.0 / 30.0))

func _update_camera(delta: float) -> void:
	if _cam == null or _player_body == null:
		return
	var target := _player_body.global_position + Vector3(0.0, 0.9, 0.0)
	_cam_pivot = _cam_pivot.lerp(target, clampf(7.5 * delta, 0.0, 1.0))
	# Top-down angled third-person camera (~50 deg pitch)
	var base_offset := Vector3(0.0, 7.6, 6.4) * _cam_zoom
	var rotated_offset := base_offset.rotated(Vector3.UP, _cam_yaw)
	_cam.look_at_from_position(_cam_pivot + rotated_offset, _cam_pivot, Vector3.UP)

func _physics_process(delta: float) -> void:
	_sim_time += delta
	_step_player(delta)
	_step_sphere_buoyancy(delta)
	_step_water_simulation(delta)
	_update_camera(delta)

func _process(delta: float) -> void:
	if delta > 0.0:
		_fps_smooth = lerpf(_fps_smooth, 1.0 / delta, 0.08)
	if _hud_label != null:
		var anim_tag := _anim_state.to_upper() if not _anim_state.is_empty() else "IDLE"
		var anim_avail := "%s/%s/%s" % ["I" if _has_idle_anim else "-", "R" if _has_run_anim else "-", "J" if _has_jump_anim else "-"]
		_hud_label.text = (
			"Геймплейный тест  |  %.0f FPS  |  Состояние: %s (%s)\n" % [_fps_smooth, anim_tag, anim_avail]
			+ "WASD / Стрелки: бег  |  Space: прыжок  |  R: сброс сферы  |  Q/E: поворот  |  Колесо: зум"
		)
