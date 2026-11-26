@tool
extends Node3D

## Prepare this scene during level loading, then call start_effects() on the gameplay event.
@export var auto_start_effects := true
## Include births preceding time zero when a station starts partway through its cycle.
@export var prewarm_particles := true
@onready var source: Node = $SparkSource
@onready var gallery_camera: Camera3D = $Camera3D
@onready var wide_view := gallery_camera.transform
var stations: Array[Node3D] = []
var elapsed := 0.0
var simulation_origin := 0.0
var first_delay := 0.0
var running := false

func _ready() -> void:
	process_priority = 1
	for child in get_children():
		if child.has_method(&"schedule"):
			stations.append(child)
	if "render_layers" in source:
		source.set("render_layers", 0)
	source.child_entered_tree.connect(_on_renderer_added)
	_share_particles()
	set_process(not Engine.is_editor_hint())
	if not Engine.is_editor_hint():
		if auto_start_effects:
			start_effects(prewarm_particles)
		else:
			stop_effects()

func stop_effects() -> void:
	running = false
	source.set_process(false)
	for station in stations:
		station.hold()

func start_effects(with_history := false) -> void:
	if stations.is_empty():
		return
	first_delay = INF
	for station in stations:
		first_delay = minf(first_delay, station.start_delay)
	var sim := float(source.get("simulation_time"))
	simulation_origin = sim - first_delay
	elapsed = 0.0
	running = true
	source.set_process(first_delay == 0.0)
	for station in stations:
		station.schedule(simulation_origin, with_history, sim)
		station.show_time(0.0)

func _on_renderer_added(node: Node) -> void:
	if node is MultiMeshInstance3D:
		call_deferred("_share_particles")

func _share_particles() -> void:
	# Angara owns the particle buffer. Each station draws the same buffer with
	# its own transform, phase, mask and palette, including after an effect reload.
	for node in source.get_children():
		if node is MultiMeshInstance3D:
			node.layers = 0
			if Engine.is_editor_hint():
				return
			for station in stations:
				station.sparks.multimesh = node.multimesh
			return

func _process(delta: float) -> void:
	if not running:
		for station in stations:
			station.advance_pose(delta)
		return
	var next := elapsed + delta
	if not source.is_processing() and next >= first_delay:
		source.set_process(true)
		source.advance(next - first_delay)
	var sim := float(source.get("simulation_time")) - simulation_origin
	if source.is_processing():
		next = clampf(next, sim, sim + float(source.get("fixed_step")))
	for station in stations:
		station.advance_pose(next - elapsed)
		station.show_time(next)
	elapsed = next

func _unhandled_key_input(event: InputEvent) -> void:
	if Engine.is_editor_hint() or not (event is InputEventKey) or not event.pressed or event.echo:
		return
	if event.keycode == KEY_R:
		start_effects(prewarm_particles)
		get_viewport().set_input_as_handled()
		return
	var index: int = event.keycode - KEY_0
	if index < 0 or index > stations.size():
		return
	focus_station(index)
	get_viewport().set_input_as_handled()

func focus_station(index: int) -> void:
	if index == 0:
		gallery_camera.transform = wide_view
		gallery_camera.fov = 60.0
		return
	var station: Node3D = stations[index - 1]
	var target := station.position + Vector3(0, 1.00 if station.get("idle") else 0.88, 0)
	var offset := Vector3(2.0, 0.47, 3.03) if station.get("motion") == 1 else Vector3(0.44, 0.45, 3.64)
	gallery_camera.position = target + offset
	gallery_camera.look_at(to_global(target), Vector3.UP)
	gallery_camera.fov = 64.0


