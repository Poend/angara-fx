extends SceneTree
## Fixed-step clock policy of EffectPlayer: water players get up to 16 ticks per real frame,
## every other effect keeps 1-2. Run: godot --headless --script res://tests/clock_policy_test.gd
const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const DEMO = "res://examples/embers/embers.tres"
const DT = 1.0 / 60.0
var failures := 0

class ClockProbe extends Player:
	var observed: Array[float] = []

	func _step(delta: float) -> void:
		observed.append(NBNativeWorldClock.values(self)["Engine.Time"])
		super._step(delta)

func _initialize() -> void:
	run.call_deferred()

func check(valid: bool, label: String) -> void:
	if not valid:
		failures += 1
		push_error("FAIL " + label)
	else:
		print("ok   ", label)

func make(fluid: bool) -> Node:
	var player := Player.new()
	player.autoplay = false
	player.effect = ResourceLoader.load(DEMO, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	root.add_child(player)
	if fluid:
		# A solver record without a solver object marks the player as water without stepping anything.
		player._flip3d_solvers = [{}]
	return player

func ticks_for(fluid: bool, frames: int, dt: float) -> int:
	var player := make(fluid)
	for i in frames:
		player.advance(dt)
	var ticks: int = player._tick
	player.free()
	return ticks

func run() -> void:
	var probe := ClockProbe.new()
	probe.autoplay = false
	probe.effect = load(DEMO)
	root.add_child(probe)
	probe.restart()
	var shared: float = NBNativeWorldClock.values(probe)["Engine.Time"]
	probe.advance(DT)
	probe.advance(DT)
	check(probe.observed.size() == 2 and is_equal_approx(probe.observed[0], DT)
		and is_equal_approx(probe.observed[1], 2.0 * DT), "Manual VM steps see the advancing timeline")
	check(is_equal_approx(shared, NBNativeWorldClock.values(probe)["Engine.Time"]),
		"A manual step leaves the shared world clock unchanged")
	probe.free()
	check(ticks_for(true, 60, 1.0 / 60.0) == 60, "water 60 x 1/60 gives 60 ticks")
	check(ticks_for(true, 30, 1.0 / 30.0) == 60, "water 30 x 1/30 gives 60 ticks")
	check(ticks_for(true, 20, 1.0 / 20.0) == 60, "water 20 x 1/20 gives 60 ticks")
	check(ticks_for(false, 60, 1.0 / 60.0) == 60, "plain 60 x 1/60 gives 60 ticks")
	check(ticks_for(false, 30, 1.0 / 30.0) == 30, "plain 30 x 1/30 keeps the 1 tick per frame policy")
	check(ticks_for(false, 120, 1.0 / 120.0) == 60, "plain 120 x 1/120 gives 60 ticks")

	var player := make(true)
	player.advance(DT * 0.5)
	var first: int = player._tick
	player.advance(DT * 0.5)
	check(first == 0 and player._tick == 1, "two half steps give ticks 0 then 1")
	player.free()

	player = make(true)
	player.advance(0.10)
	var stats: Dictionary = player.get_clock_statistics()
	check(player._tick == 6 and stats.dropped_substeps == 0, "dt 0.10 gives 6 ticks, nothing dropped (%d)" % player._tick)
	player.free()

	# Budget overflow: 0.25 s is the largest realtime input, 15 ticks fit into 16.
	player = make(true)
	player.playing = true
	player.autoplay = true
	player._process(1.0)
	stats = player.get_clock_statistics()
	check(player._tick == 15, "hang of 1 s is cut to 0.25 s: 15 ticks (%d)" % player._tick)
	check(is_equal_approx(stats.dropped_realtime_seconds, 0.75), "0.75 s of real time reported lost (%f)" % stats.dropped_realtime_seconds)
	var before: int = player._tick
	player.advance(DT)
	check(player._tick == before + 1, "no catch-up jump after the hang")
	player.free()

	# More whole ticks than the budget: dropped ticks are counted, the fraction survives.
	player = make(true)
	player.advance(0.25 + 0.0)
	check(player._tick == 15, "0.25 s runs 15 ticks")
	player.free()
	player = make(true)
	player._run_step = 1.0 / 240.0
	player.advance(0.2)
	stats = player.get_clock_statistics()
	check(player._tick == 16 and stats.dropped_substeps == 48 - 16 + 0 and player._accumulator < 1.0 / 240.0 + 1e-9,
		"budget overflow keeps 16 ticks, counts the rest, no queue (%d / %d)" % [player._tick, stats.dropped_substeps])
	player.free()

	# Pause: nothing moves, three manual steps advance exactly three ticks.
	player = make(true)
	player.advance(DT)
	player.playing = false
	player.autoplay = true
	var tick0: int = player._tick
	var time0: float = player.simulation_time
	for i in 30:
		player._process(DT)
	check(player._tick == tick0 and player.simulation_time == time0, "paused player has zero drift")
	for i in 3:
		player.advance(DT)
	check(player._tick == tick0 + 3 and absf(player.simulation_time - time0 - 0.05) < 1e-5, "three manual steps give three ticks and +0.05 s")
	player.playing = true
	player._process(DT)
	check(player._tick == tick0 + 4, "paused wall time is not caught up after resuming")
	player.free()

	# Source clock: the authored tick budget limits fluid players too; excess ticks are counted.
	var clock := NBNativeSourceClock.new()
	clock.configure({"delta": DT, "max_substeps": 100})
	check(clock.take_steps(0.10, 16) == 6, "source clock: 6 ticks for 0.10 s")
	clock = NBNativeSourceClock.new()
	clock.configure({"delta": DT, "max_substeps": 3})
	check(clock.take_steps(0.10, 16) == 3 and clock.dropped_substeps == 3, "source clock: max_substeps 3 runs 3, drops 3")
	clock = NBNativeSourceClock.new()
	clock.configure({"delta": DT, "max_substeps": 100})
	check(clock.take_steps(DT * 0.5, 16) == 0 and clock.take_steps(DT * 0.5, 16) == 1, "source clock: halves give 0 then 1")
	clock = NBNativeSourceClock.new()
	clock.configure({"delta": DT, "max_substeps": 100})
	check(clock.take_steps(1.0 / 30.0, 0) == 1 and clock.take_steps(1.0 / 30.0, 16) == 2, "source clock: default cap stays 1, water cap allows 2")

	# Collision players step from _physics_process, whose queue holds 0.1 s.
	player = make(true)
	player._uses_collision = true
	player.playing = true
	player.autoplay = true
	await process_frame
	player._physics_pending_delta = 0.0
	player._physics_input_seconds = 0.0
	player._dropped_physics_seconds = 0.0
	player._last_physics_render_frame = -1
	var physics_tick0: int = player._tick
	player._physics_process(0.3)
	stats = player.get_clock_statistics()
	check(is_equal_approx(stats.physics_input_seconds, 0.1) and is_equal_approx(stats.dropped_physics_seconds, 0.2),
		"physics queue loss recorded (input %f, lost %f)" % [stats.physics_input_seconds, stats.dropped_physics_seconds])
	check(player._tick - physics_tick0 == 6, "physics path ran the accepted 0.1 s as 6 ticks (%d)" % (player._tick - physics_tick0))
	player.free()
	print("clock policy | failures ", failures)
	quit(1 if failures else 0)
