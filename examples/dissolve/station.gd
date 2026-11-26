@tool
extends Node3D

const LIGHT_COLORS := [Color("#ff690f"), Color("#a129ff"), Color("#19e6cd"), Color("#c5ff13"), Color("#ff8109")]

@export_enum("Furnace", "Amethyst sectors", "Ion", "Sulfur islands", "Polar caps") var finish := 0:
	set(value):
		finish = value
		_refresh_preview()
@export_range(1.5, 30.0, 0.05, "suffix:s") var period := 6.8:
	set(value):
		period = value
		_refresh_preview()
@export_range(0.0, 1.0, 0.005) var phase := 0.25:
	set(value):
		phase = value
		_refresh_preview()
@export_range(0.0, 60.0, 0.05, "suffix:s") var start_delay := 0.0
@export_enum("Idle", "Walk") var motion := 0:
	set(value):
		motion = value
		_refresh_preview()
@export_range(0.1, 2.0, 0.05) var motion_speed := 1.0:
	set(value):
		motion_speed = value
		_refresh_preview()

@onready var sparks: MultiMeshInstance3D = $Sparks
@onready var warm_tail: MultiMeshInstance3D = $WarmTail
@onready var light_pool: MeshInstance3D = $LightPool
@onready var bounce: OmniLight3D = $Firelight
var surface: MeshInstance3D
var corona: Array[MeshInstance3D] = []
var idle: AnimationPlayer
var waiting := false
var tail_until := 0.0
var effect_clock := 0.0
var live_pose := Vector4(0, 8, 1, 0)
var previous_switch := -1000000.0
var birth_floor := 0.0
var initialized := false
var configuring_motion := false

func _ready() -> void:
	var subject := get_node("Subject")
	surface = subject as MeshInstance3D
	if not surface:
		surface = subject.find_child("Armor", true, false) as MeshInstance3D
		idle = subject.get_node("AnimationPlayer") as AnimationPlayer
		idle.callback_mode_process = AnimationMixer.ANIMATION_CALLBACK_MODE_PROCESS_MANUAL
	else:
		for shell in subject.get_children():
			if shell is MeshInstance3D:
				corona.append(shell)
	var ring := surface.mesh is TorusMesh
	surface.set_instance_shader_parameter(&"ring_shape", ring)
	warm_tail.transform = sparks.transform
	for particles in [sparks, warm_tail]:
		particles.set_instance_shader_parameter(&"ring_shape", ring)
		particles.set_instance_shader_parameter(&"on_sphere", idle == null)
		particles.set_instance_shader_parameter(&"station_clock", true)
	for shell in corona:
		shell.set_instance_shader_parameter(&"ring_shape", ring)
	_refresh_preview()
	initialized = true
	if idle:
		idle.animation_started.connect(_on_clip_started)

func _refresh_preview() -> void:
	if not surface or not bounce:
		return
	bounce.light_color = LIGHT_COLORS[finish]
	if idle:
		var name_ := &"Walk" if motion == 1 else &"Idle"
		configuring_motion = true
		if not initialized or Engine.is_editor_hint():
			idle.play(name_)
			idle.seek(fposmod(phase * period * motion_speed, idle.get_animation(name_).length), true)
		elif idle.current_animation != name_:
			idle.play(name_)
			idle.advance(0.0)
		configuring_motion = false
	if not initialized or Engine.is_editor_hint():
		schedule(0.0, true)
		show_time(0.0)
	elif idle:
		_on_clip_started(idle.current_animation)

func _pose_at(time_in_effect: float) -> Vector4:
	var frequency := motion_speed * idle.get_playing_speed() / idle.current_animation_length
	var phase_at_zero := idle.current_animation_position / idle.current_animation_length - time_in_effect * frequency
	return Vector4(8, 46, frequency, phase_at_zero) if idle.current_animation == &"Walk" else Vector4(0, 8, frequency, phase_at_zero)

func _on_clip_started(_name: StringName) -> void:
	if configuring_motion or not initialized or Engine.is_editor_hint():
		return
	var local_time := effect_clock - start_delay
	var next_pose := _pose_at(local_time)
	if next_pose.is_equal_approx(live_pose):
		return
	# A released spark keeps the outgoing clip. Retire older history if another
	# transition interrupts it before the maximum particle lifetime.
	for particles in [sparks, warm_tail]:
		particles.set_instance_shader_parameter(&"previous_pose", live_pose)
		particles.set_instance_shader_parameter(&"pose_change_time", local_time)
		particles.set_instance_shader_parameter(&"pose_clip", next_pose)
		particles.set_instance_shader_parameter(&"earliest_birth", maxf(birth_floor, previous_switch))
	previous_switch = local_time
	live_pose = next_pose

func advance_pose(delta: float) -> void:
	if idle and delta > 0.0:
		idle.advance(delta * motion_speed)

func schedule(origin: float, has_history: bool, native_age := 1.5) -> void:
	# Angara emits new births normally. Only the missing negative-time births
	# come from the read-only packet buffer already used for the editor preview.
	tail_until = 0.0
	if has_history and start_delay == 0.0 and native_age < 1.5:
		tail_until = 1.5 - native_age
		warm_tail.set_instance_shader_parameter(&"last_birth", 0.1 if native_age == 0.0 else -native_age)
	sparks.set_instance_shader_parameter(&"time_origin", origin + start_delay)
	effect_clock = 0.0
	birth_floor = -1.5 if has_history and start_delay == 0.0 else 0.0
	previous_switch = -1000000.0
	sparks.set_instance_shader_parameter(&"earliest_birth", birth_floor)
	if idle:
		live_pose = _pose_at(-start_delay)
		for particles in [sparks, warm_tail]:
			particles.set_instance_shader_parameter(&"pose_change_time", previous_switch)
			particles.set_instance_shader_parameter(&"earliest_birth", birth_floor)
			particles.set_instance_shader_parameter(&"pose_clip", live_pose)
	hold()

func hold() -> void:
	waiting = true
	warm_tail.hide()
	sparks.hide()
	light_pool.hide()
	bounce.hide()
	for shell in corona:
		shell.hide()
	surface.set_instance_shader_parameter(&"playback", Vector4(0, period, 0, finish))

func show_time(seconds: float) -> void:
	effect_clock = seconds
	var local_time := seconds - start_delay
	if local_time < 0.0:
		return
	if waiting:
		waiting = false
		sparks.show()
		light_pool.show()
		bounce.show()
		for shell in corona:
			shell.show()
	if local_time < tail_until:
		warm_tail.show()
		warm_tail.set_instance_shader_parameter(&"playback", Vector4(local_time, period, phase, finish))
	elif warm_tail.visible:
		warm_tail.hide()
	var settings := Vector4(local_time, period, phase, finish)
	surface.set_instance_shader_parameter(&"playback", settings)
	sparks.set_instance_shader_parameter(&"playback", settings)
	light_pool.set_instance_shader_parameter(&"playback", settings)
	for shell in corona:
		shell.set_instance_shader_parameter(&"playback", settings)
	var cycle := fposmod(local_time / period + phase, 1.0)
	var sweep := smoothstep(0.07, 0.54, cycle) * (1.0 - smoothstep(0.57, 0.96, cycle))
	var flame := smoothstep(0.06, 0.40, sweep) * (1.0 - smoothstep(0.65, 1.0, sweep))
	var flicker := 0.95 + 0.035 * sin(13.7 * local_time + finish) + 0.015 * sin(21.4 * local_time)
	bounce.light_energy = (5.8 if idle else 8.8) * flame * flicker

