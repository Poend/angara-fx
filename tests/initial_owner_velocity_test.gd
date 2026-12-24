extends SceneTree
## First-tick owner motion is independent of transform interpolation.
const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const KEY := "source_initial_owner_velocity_from_actor"
const DT := 1.0 / 60.0
const STEP := Vector3(0.01, 0.02, -0.03)
const VELOCITY := Vector3(180.0, 60.0, 120.0)
var checks := 0
var failures := 0

class Probe extends Player:
	var samples: Array[Dictionary] = []

	func _step(delta: float) -> void:
		var state: Dictionary = _emitters[0]
		var values := _native_vm_frame(state, delta, simulation_time)
		super._step(delta)
		samples.append({
			"velocity": values["Engine.Owner.Velocity"],
			"position": values["Engine.Owner.Position"],
			"distance": state["_step_distance_cm"],
			"from": _step_source_start.origin,
			"to": _step_source_end.origin
		})

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, message: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", message)

func exercise(setting: Variant, label: String) -> void:
	var player := Probe.new()
	player.autoplay = false
	player.effect = load("res://examples/embers/embers.tres").duplicate(true)
	if setting != null:
		player.effect.source_execution[KEY] = setting
	root.add_child(player)
	player.restart()
	for i in 2:
		player.position += STEP
		player.advance(DT)
	var first: Dictionary = player.samples[0]
	var second: Dictionary = player.samples[1]
	var suppress := setting != null and not bool(setting)
	var initial: Vector3 = Vector3.ZERO if suppress else VELOCITY
	check(first.velocity.is_equal_approx(initial), label + " first owner velocity")
	check(is_equal_approx(first.distance, 0.0 if suppress else STEP.length() * 100.0),
		label + " first distance")
	check(first.position.is_equal_approx(VELOCITY * DT) and first.from == Vector3.ZERO and
		first.to.is_equal_approx(STEP), label + " retains the real owner transforms")
	check(second.velocity.is_equal_approx(VELOCITY) and
		is_equal_approx(second.distance, STEP.length() * 100.0), label + " next tick measures motion")
	player.restart()
	player.position += STEP
	player.advance(DT)
	check(player.samples[2].velocity.is_equal_approx(initial), label + " reapplied after restart")
	player.free()

func run() -> void:
	exercise(false, "Disabled")
	exercise(true, "Enabled")
	exercise(null, "Earlier bundles")
	print("Owner velocity checks ", checks, " failures ", failures)
	quit(1 if failures else 0)
