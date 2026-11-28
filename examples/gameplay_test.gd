extends Node3D
## Геймплейный тест — водная арена RedefineFX (10x10 м), интерактивная сфера, контроллер Manny и 3 режима волн.
## Все узлы сцены расположены напрямую в gameplay_test.tscn (без процедурного спавна в _ready).

const ARENA_SIZE := 10.0
const ARENA_HALF := ARENA_SIZE * 0.5
const WATER_DEPTH := 0.48
const SPHERE_RADIUS := 0.52

const PLAYER_SPEED := 5.2
const PLAYER_WATER_SPEED := 4.5
const PLAYER_ACCEL := 26.0
const PLAYER_DECEL := 22.0
const PLAYER_JUMP_VEL := 6.4
const PLAYER_GRAVITY := 17.5
const PLAYER_PUSH_IMPULSE := 6.5

const WAVE_NAMES := ["Штиль", "Слабые волны", "Сильные волны"]

@export_enum("Calm", "Light", "Strong") var wave_mode: int = 0:
	set(value):
		wave_mode = clampi(value, 0, 2)
		_refresh_wave_buttons()

@onready var _water_player: Node3D = get_node_or_null("ArenaWaterPlayer")
@onready var _sphere_body: RigidBody3D = get_node_or_null("InteractiveSphere") as RigidBody3D
@onready var _player_body: CharacterBody3D = get_node_or_null("PlayerManny") as CharacterBody3D
@onready var _player_visual: Node3D = get_node_or_null("PlayerManny/VisualRoot") as Node3D
@onready var _player_ap: AnimationPlayer = get_node_or_null("PlayerManny/VisualRoot/MannyAnimPlayer") as AnimationPlayer
@onready var _cam: Camera3D = get_node_or_null("TopDownAngledCamera") as Camera3D
@onready var _hud_label: Label = get_node_or_null("HUD/Panel/VBox/HudLabel") as Label
@onready var _btn_calm: Button = get_node_or_null("HUD/Panel/VBox/WaveRow/BtnCalm") as Button
@onready var _btn_light: Button = get_node_or_null("HUD/Panel/VBox/WaveRow/BtnLight") as Button
@onready var _btn_strong: Button = get_node_or_null("HUD/Panel/VBox/WaveRow/BtnStrong") as Button

var _player_skel: Skeleton3D = null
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

var _cam_pivot := Vector3.ZERO
var _cam_zoom := 1.0
var _cam_yaw := 0.0
var _sim_time := 0.0
var _fps_smooth := 60.0

static func _find_first(root: Node, cls_name: String) -> Node:
	if root == null:
		return null
	if root.is_class(cls_name):
		return root
	for ch in root.get_children():
		var hit := _find_first(ch, cls_name)
		if hit != null:
			return hit
	return null

func _ready() -> void:
	DisplayServer.window_set_title("Геймплейный тест — Angara FX (RedefineFX)")

	if _water_player != null:
		_water_player.call("restart")
		_water_player.set_process(false)
		_water_player.set_physics_process(false)

	if _player_visual != null:
		_player_skel = _find_first(_player_visual, "Skeleton3D") as Skeleton3D
		if _player_skel != null:
			_bone_foot_l = _player_skel.find_bone("foot_l")
			if _bone_foot_l < 0:
				_bone_foot_l = _player_skel.find_bone("calf_l")
			_bone_foot_r = _player_skel.find_bone("foot_r")
			if _bone_foot_r < 0:
				_bone_foot_r = _player_skel.find_bone("calf_r")
		if _player_ap == null:
			_player_ap = _find_first(_player_visual, "AnimationPlayer") as AnimationPlayer
		if _player_ap != null:
			_has_idle_anim = _player_ap.has_animation(&"gp/idle")
			_has_run_anim = _player_ap.has_animation(&"gp/run")
			_has_jump_anim = _player_ap.has_animation(&"gp/jump")
			_has_fall_anim = _player_ap.has_animation(&"gp/fall")
			_has_land_anim = _player_ap.has_animation(&"gp/land")
			if _has_idle_anim:
				_set_anim_state("idle")
			elif _has_run_anim:
				_player_ap.assigned_animation = &"gp/run"
				_player_ap.seek(0.0, true)
				_player_ap.pause()

	if _btn_calm != null:
		_btn_calm.pressed.connect(func(): set_wave_mode(0))
	if _btn_light != null:
		_btn_light.pressed.connect(func(): set_wave_mode(1))
	if _btn_strong != null:
		_btn_strong.pressed.connect(func(): set_wave_mode(2))
	_refresh_wave_buttons()

	if _player_body != null:
		_cam_pivot = _player_body.global_position
	_update_camera(1.0)

func set_wave_mode(mode: int) -> void:
	wave_mode = clampi(mode, 0, 2)

func _refresh_wave_buttons() -> void:
	var btns: Array[Button] = [_btn_calm, _btn_light, _btn_strong]
	for i in range(btns.size()):
		var b := btns[i]
		if b != null:
			b.button_pressed = (i == wave_mode)
			b.modulate = Color(0.55, 0.94, 1.0) if (i == wave_mode) else Color(0.85, 0.88, 0.92)

func _unhandled_input(event: InputEvent) -> void:
	if event is InputEventMouseButton:
		var mb := event as InputEventMouseButton
		if mb.pressed and mb.button_index == MOUSE_BUTTON_WHEEL_UP:
			_cam_zoom = clampf(_cam_zoom - 0.08, 0.25, 1.60)
		elif mb.pressed and mb.button_index == MOUSE_BUTTON_WHEEL_DOWN:
			_cam_zoom = clampf(_cam_zoom + 0.08, 0.25, 1.60)
	elif event is InputEventKey:
		var ke := event as InputEventKey
		if ke.pressed and not ke.echo:
			if ke.keycode == KEY_R:
				_reset_sphere()
			elif ke.keycode == KEY_1:
				set_wave_mode(0)
			elif ke.keycode == KEY_2:
				set_wave_mode(1)
			elif ke.keycode == KEY_3:
				set_wave_mode(2)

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
	if _player_body == null:
		return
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
	if _player_visual != null and hv.length() > 0.15:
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
	var wave_lift := 0.0
	var wave_push := Vector3.ZERO
	if wave_mode == 1:
		wave_lift = 0.03 * sin(_sim_time * 2.4 + p.x * 0.8)
		wave_push = Vector3(cos(_sim_time * 2.4 + p.x * 0.6) * 1.4, 0.0, sin(_sim_time * 1.9 + p.z * 0.6) * 0.9)
	elif wave_mode == 2:
		wave_lift = 0.09 * sin(_sim_time * 3.1 + p.x * 0.9)
		wave_push = Vector3(cos(_sim_time * 3.1 + p.x * 0.7) * 5.2, 0.0, sin(_sim_time * 2.5 + p.z * 0.7) * 3.6)

	var sub := clampf(((WATER_DEPTH + wave_lift) - (p.y - SPHERE_RADIUS)) / (SPHERE_RADIUS * 2.0), 0.0, 1.0)
	if sub > 0.0:
		var buoy := Vector3(0.0, _sphere_body.mass * 12.2 * sub, 0.0) + wave_push * sub
		_sphere_body.apply_central_force(buoy)
		_sphere_body.linear_velocity *= exp(-0.9 * sub * delta)
		_sphere_body.angular_velocity *= exp(-0.7 * sub * delta)

func _bone_world_pos(bone_idx: int, fallback: Vector3) -> Vector3:
	if _player_skel == null or bone_idx < 0:
		return fallback
	return _player_skel.global_transform * _player_skel.get_bone_global_pose(bone_idx).origin

func _append_wave_maker_colliders(cols: Array) -> void:
	if wave_mode == 0:
		return
	if wave_mode == 1:
		# Light waves: gentle submerged wavemaker paddles along East & South edges
		var t1 := _sim_time * 2.4
		var dx1 := 0.16 * sin(t1)
		var vx1 := 0.16 * 2.4 * cos(t1) * 2.4
		cols.append({
			"godot_meters": true,
			"id": "wave_paddle_east",
			"type": "box",
			"position": Vector3(ARENA_HALF - 0.16 + dx1, 0.28, 0.0),
			"velocity": Vector3(vx1, 0.0, 0.0),
			"extents": Vector3(0.14, 0.28, ARENA_HALF - 0.25),
			"inv_basis": Basis.IDENTITY,
		})
		var t2 := _sim_time * 1.9 + 1.1
		var dz2 := 0.10 * sin(t2)
		var vz2 := 0.10 * 1.9 * cos(t2) * 2.0
		cols.append({
			"godot_meters": true,
			"id": "wave_paddle_south",
			"type": "box",
			"position": Vector3(0.0, 0.26, ARENA_HALF - 0.14 + dz2),
			"velocity": Vector3(0.0, 0.0, vz2),
			"extents": Vector3(ARENA_HALF - 0.25, 0.26, 0.12),
			"inv_basis": Basis.IDENTITY,
		})
	else:
		# Strong waves: energetic submerged wavemaker paddles driving rolling arena swells
		var t1 := _sim_time * 3.1
		var dx1 := 0.36 * sin(t1)
		var vx1 := 0.36 * 3.1 * cos(t1) * 3.2
		cols.append({
			"godot_meters": true,
			"id": "wave_paddle_east",
			"type": "box",
			"position": Vector3(ARENA_HALF - 0.36 + dx1, 0.32, 0.0),
			"velocity": Vector3(vx1, 0.0, 0.0),
			"extents": Vector3(0.22, 0.34, ARENA_HALF - 0.25),
			"inv_basis": Basis.IDENTITY,
		})
		var t2 := _sim_time * 2.5 + 1.4
		var dz2 := 0.24 * sin(t2)
		var vz2 := 0.24 * 2.5 * cos(t2) * 2.8
		cols.append({
			"godot_meters": true,
			"id": "wave_paddle_south",
			"type": "box",
			"position": Vector3(0.0, 0.30, ARENA_HALF - 0.26 + dz2),
			"velocity": Vector3(0.0, 0.0, vz2),
			"extents": Vector3(ARENA_HALF - 0.25, 0.32, 0.18),
			"inv_basis": Basis.IDENTITY,
		})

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

	# 2. Player Manny colliders:
	# - Torso sits above standing water (bottom at y=0.82m) so it never carves a gap between legs
	# - Foot/shin colliders match Manny's anatomical shin radius when standing (0.055m -> zero air gap)
	#   and expand slightly during running/jumping for responsive splashes and wakes.
	if _player_body != null:
		var ppos := _player_body.global_position - _water_player.global_position
		var pvel := _player_body.velocity
		cols.append({
			"godot_meters": true,
			"id": "player_torso",
			"type": "cylinder",
			"position": ppos + Vector3(0.0, 1.24, 0.0),
			"velocity": pvel * 1.15,
			"radius": 0.20,
			"extents": Vector3(0.20, 0.42, 0.20),
			"inv_basis": Basis.IDENTITY,
		})

		var fl_pos := _bone_world_pos(_bone_foot_l, _player_body.global_position + Vector3(-0.14, 0.10, 0.0)) - _water_player.global_position
		var fr_pos := _bone_world_pos(_bone_foot_r, _player_body.global_position + Vector3(0.14, 0.10, 0.0)) - _water_player.global_position
		var fl_vel := (fl_pos - _prev_foot_l) / maxf(delta, 0.004) if _prev_feet_valid else pvel
		var fr_vel := (fr_pos - _prev_foot_r) / maxf(delta, 0.004) if _prev_feet_valid else pvel
		fl_vel = (fl_vel * 1.45).limit_length(15.0)
		fr_vel = (fr_vel * 1.45).limit_length(15.0)
		_prev_foot_l = fl_pos
		_prev_foot_r = fr_pos
		_prev_feet_valid = true

		var fl_rad := lerpf(0.055, 0.105, clampf(fl_vel.length() / 2.2, 0.0, 1.0))
		var fr_rad := lerpf(0.055, 0.105, clampf(fr_vel.length() / 2.2, 0.0, 1.0))

		cols.append({
			"godot_meters": true,
			"id": "player_foot_l",
			"type": "cylinder",
			"position": fl_pos + Vector3(0.0, 0.18, 0.0),
			"velocity": fl_vel,
			"radius": fl_rad,
			"extents": Vector3(fl_rad, 0.24, fl_rad),
			"inv_basis": Basis.IDENTITY,
		})
		cols.append({
			"godot_meters": true,
			"id": "player_foot_r",
			"type": "cylinder",
			"position": fr_pos + Vector3(0.0, 0.18, 0.0),
			"velocity": fr_vel,
			"radius": fr_rad,
			"extents": Vector3(fr_rad, 0.24, fr_rad),
			"inv_basis": Basis.IDENTITY,
		})

	# 3. Optional physical wave-maker paddles (Light / Strong wave modes)
	_append_wave_maker_colliders(cols)

	_water_player.call("set_fluid_colliders", cols)
	_water_player.call("advance", minf(delta, 1.0 / 30.0))

func _update_camera(delta: float) -> void:
	if _cam == null or _player_body == null:
		return
	var target := _player_body.global_position + Vector3(0.0, 0.9, 0.0)
	_cam_pivot = _cam_pivot.lerp(target, clampf(7.5 * delta, 0.0, 1.0))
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
		var wname: String = WAVE_NAMES[clampi(wave_mode, 0, WAVE_NAMES.size() - 1)]
		_hud_label.text = (
			"Геймплейный тест  |  %.0f FPS  |  Волны: %s  |  Состояние: %s (%s)\n" % [_fps_smooth, wname, anim_tag, anim_avail]
			+ "WASD: бег  |  Space: прыжок  |  1/2/3: волны  |  R: сфера  |  Q/E: поворот  |  Колесо: зум"
		)
