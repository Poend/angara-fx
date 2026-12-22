extends SceneTree
## Exercise finite receiver faces, world-space distances and spatial backend priority.

const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const Compiler = preload("res://addons/angara_fx/compiler/effect_compiler.gd")
const Operation = preload("res://addons/angara_fx/document/nb_module.gd")
const EffectInput = preload("res://addons/angara_fx/document/nb_input.gd")

const DT := 1.0 / 60.0
var failures := 0
var checks := 0

func _initialize() -> void:
	run.call_deferred()

func check(condition: bool, label: String) -> void:
	checks += 1
	if not condition:
		failures += 1
		push_error("FAIL " + label)

func compile_plan(operation: Resource) -> Dictionary:
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var emitter: Resource = effect.emitters[0]
	var target := EffectInput.new()
	target.input_name = "SimTarget"
	target.value = "GPUComputeSim"
	emitter.settings.append(target)
	emitter.get_stage("ParticleUpdate").operations.clear()
	emitter.get_stage("ParticleUpdate").operations.append(operation)
	var compiled: Dictionary = Compiler.compile_effect(effect, {}, {"prefer_gpu_simulation": true})
	return compiled.emitters[0]

func prepare_program(operation: Resource) -> NBNativeGPUBackend:
	var plan := compile_plan(operation)
	var backend := NBNativeGPUBackend.new()
	if not backend.initialize(plan.gpu_program):
		check(false, "GPU program failed to initialize. " + backend.error_message)
		return null
	return backend

func sample(backend: NBNativeGPUBackend, operation: Resource, position: Vector3, expected: Vector3, context: Dictionary, label: String, cpu := true, gpu := true) -> void:
	var particle := {"id": 1, "position": position, "velocity": Vector3.ONE, "age": 0.2, "normalized_age": 0.2, "lifetime": 1.0, "alive": true, "attributes": {}}
	var velocity := Vector3(1, 1, 0) if context.has("User.DistanceFieldPlane") else Vector3.ONE
	if cpu:
		var row := particle.duplicate(true)
		NBNativeParticleModules.execute(operation, row, context.duplicate(true), DT, {})
		check(row.position.distance_to(expected) < 0.002, "CPU %s expected %s, got %s" % [label, expected, row.position])
		check(velocity.distance_to(row.velocity) < 0.002, "CPU velocity after %s expected %s, got %s" % [label, velocity, row.velocity])
	if gpu and backend != null:
		var group := [particle]
		var ok := backend.run(group, DT, 0.2, 1.0, true, Transform3D.IDENTITY, context.duplicate(true))
		check(ok and group[0].position.distance_to(expected) < 0.002, "GPU %s expected %s, got %s" % [label, expected, group[0].position])
		check(ok and velocity.distance_to(group[0].velocity) < 0.002, "GPU velocity after %s expected %s, got %s" % [label, velocity, group[0].velocity])

func face(center: Vector3, normal: Vector3, u: Vector3, v: Vector3) -> Dictionary:
	return {"User.DistanceFieldSurfaceNormal": normal, "User.DistanceFieldSurfaceOffset": center.dot(normal),
		"User.DistanceFieldFaceCenter": center, "User.DistanceFieldFaceU": u, "User.DistanceFieldFaceV": v}

func check_scene(operation: Resource) -> void:
	var scene := Node3D.new()
	root.add_child(scene)
	var body := StaticBody3D.new()
	var box := CollisionShape3D.new()
	var shape := BoxShape3D.new()
	shape.size = Vector3(3.0, 0.5, 4.0)
	box.shape = shape
	body.add_child(box)
	scene.add_child(body)
	body.position = Vector3(0, -0.25, 0)
	var player := Player.new()
	player.autoplay = false
	var host := Node3D.new()
	scene.add_child(host)
	host.add_child(player)
	player._emitters.append({"plan": compile_plan(operation)})
	player._sync_scene_distance_field_plane()
	check(player.user_parameters.get("User.DistanceFieldFaceCenter") == Vector3.ZERO, "The collider top face is centered at the origin")
	check(player.user_parameters.get("User.DistanceFieldFaceU") == Vector3(0, 150, 0), "First half edge uses world centimeters")
	check(player.user_parameters.get("User.DistanceFieldFaceV") == Vector3(-200, 0, 0), "Second half edge uses world centimeters")
	check(player.user_parameters.get("User.DistanceFieldBoxW") == Vector3(0, 0, 25), "The box depth reaches the axis through the center")
	operation.enabled = false
	player._sync_scene_distance_field_plane()
	check(not player.user_parameters.has("User.DistanceFieldBoxW"), "A disabled query releases the solid receiver")
	operation.enabled = true
	box.disabled = true
	player._sync_scene_distance_field_plane()
	check(not player.user_parameters.has("User.DistanceFieldFaceCenter"), "Disabled colliders clear stale extents")
	check(not player.user_parameters.has("User.DistanceFieldBoxW"), "Disabled colliders release the solid receiver")
	player.user_parameters["User.DistanceFieldSurfaceNormal"] = Vector3.UP
	box.disabled = false
	player._sync_scene_distance_field_plane()
	check(not player.user_parameters.has("User.DistanceFieldFaceCenter"), "A different explicit plane remains unbounded")
	player.user_parameters["User.DistanceFieldSurfaceNormal"] = Vector3.BACK
	player._sync_scene_distance_field_plane()
	check(player.user_parameters.has("User.DistanceFieldFaceCenter"), "A matching explicit plane picks up the collider bounds")
	body.position = Vector3(0, 2, 0)
	player._sync_scene_distance_field_plane()
	check(not player.user_parameters.has("User.DistanceFieldFaceCenter"), "A moved collider releases the supplied plane")
	player._emitters.clear()
	scene.free()

func run() -> void:
	var op := Operation.new()
	op.module_name = "MoveToNearestDistanceFieldSurface_GPU"
	op.enabled = true
	var backend := prepare_program(op)
	sample(backend, op, Vector3(4, 5, 12), Vector3(4, 5, 2), {"User.DistanceFieldPlane": Plane(Vector3.UP, 0.02)}, "explicit Godot plane in metres")
	sample(backend, op, Vector3(4, 5, 12), Vector3(4, 5, 2), {"User.DistanceFieldSphereCenter": Vector3(4, 5, -8), "User.DistanceFieldSphereRadius": 10.0}, "surface sphere retains incoming velocity")
	var solid := face(Vector3.BACK * 5.5, Vector3.BACK, Vector3.RIGHT * 5.5, Vector3.UP * 5.5)
	solid["User.DistanceFieldBoxW"] = Vector3.BACK * 5.5
	solid["User.DistanceFieldVoxelSizeCm"] = 1.0
	for axis in [Vector3.LEFT, Vector3.RIGHT, Vector3.DOWN, Vector3.UP, Vector3.BACK, Vector3.FORWARD]:
		sample(backend, op, axis * 7.25, axis * 5.5, solid, "solid receiver projects outside to each nearest face")
		sample(backend, op, axis * 4.0, axis * 5.5, solid, "solid receiver projects interior points outward")
	sample(backend, op, Vector3(100, 0, 0), Vector3(100, 0, 0), solid, "outside the clipmap influence range")
	# The first distance encodes as 0.95. Keep its 3.6 cm distance and use
	# the next level's centered differences for the normal at this corner.
	sample(backend, op, Vector3(9, 6.25, 0.1), Vector3(5.355545, 5.199385, 0.1), solid, "independent gradient clipmap")
	sample(backend, op, Vector3(33.5, 0, 0), Vector3(33.5, 0, 0), solid, "no unsaturated gradient on the last level")
	var signed_override := solid.duplicate()
	signed_override["User.DistanceFieldValid"] = true
	signed_override["User.DistanceFieldSignedDistance"] = 1.0
	sample(backend, op, Vector3(7, 0, 1), Vector3(7, 0, 0), signed_override, "explicit signed distances precede solid boxes")
	var center := Vector3(11, -13, 4)
	var plane := face(center, Vector3.UP, Vector3(4, 0, 0), Vector3(0, 0, -2))
	var degenerate := face(center, Vector3.UP, Vector3.ZERO, Vector3.ZERO)
	sample(backend, op, center + Vector3.UP, center + Vector3.UP, degenerate, "a zero-area face cannot become an unbounded plane")
	var bad_offset := plane.duplicate()
	bad_offset["User.DistanceFieldSurfaceOffset"] = INF
	sample(backend, op, center + Vector3.UP, center + Vector3.UP, bad_offset, "an invalid offset cannot publish a nonfinite position")
	for axis in [Vector3.RIGHT, Vector3.LEFT, Vector3.BACK, Vector3.FORWARD]:
		var edge: Vector3 = center + axis * (2.0 if axis.x == 0 else 4.0)
		sample(backend, op, edge + 6.0 * Vector3.UP, edge, plane, "on the edge")
		var outside: Vector3 = edge + 0.1 * axis - 6.0 * Vector3.UP
		sample(backend, op, outside, outside, plane, "outside the edge")
	var tilt := Basis(Vector3.RIGHT, deg_to_rad(27.0))
	var normal := tilt * Vector3.UP
	var sloped := face(center, normal, tilt * Vector3(3, 0, 0), tilt * Vector3(0, 0, 5))
	var surface := center + tilt * Vector3(2, 0, 3)
	sample(backend, op, surface - 6.0 * normal, surface, sloped, "tilted face approached from below")
	var skewed := face(center, Vector3.UP, Vector3(4, 0, 0), Vector3(2, 0, 3))
	var inside := center + Vector3(4.5, 0, 1.5)
	sample(backend, op, inside + 2.0 * Vector3.UP, inside, skewed, "inside a sheared receiver")
	var away := center + Vector3(-3.5, 1, 1.5)
	sample(backend, op, away, away, skewed, "outside a sheared receiver")
	var valid := plane.duplicate()
	valid["User.DistanceFieldValid"] = true
	var beyond := center + Vector3(5, 3, 0)
	sample(backend, op, beyond, beyond, valid, "explicit validity preserves the finite face")
	var measured := valid.duplicate()
	measured["User.DistanceFieldSignedDistance"] = -0.07
	measured["User.DistanceFieldUnits"] = "m"
	sample(backend, op, beyond, beyond + Vector3.UP * 7.0, measured, "an explicit signed sample takes precedence over plane geometry")
	measured["User.DistanceFieldValid"] = false
	sample(backend, op, beyond, beyond, measured, "an invalid explicit sample does not move the particle")
	var metric := plane.duplicate()
	metric["User.DistanceFieldUnits"] = "m"
	metric["User.DistanceFieldSurfaceOffset"] = -0.13
	sample(backend, op, center + 7.0 * Vector3.UP, center, metric, "plane offset supplied in metres")
	var xf := Transform3D(Basis.from_scale(Vector3(1, 2, 0.5)), Vector3(15, -5, 2))
	var local := plane.duplicate()
	local["User.DistanceFieldWorldToSim"] = xf
	sample(backend, op, xf * (center + 2.0 * Vector3.UP), xf * center, local, "translated and scaled simulation", true, false)
	var grid := {"User.DistanceFieldGrid": {"dimensions": Vector3i(2, 2, 2), "origin_cm": Vector3.ZERO, "spacing_cm": Vector3(10, 10, 10),
		"distances_cm": PackedFloat32Array([3,3,3,3,3,3,3,3])}}
	var point := Vector3(5, 5, 5)
	sample(backend, op, point, point, grid, "invalid zero gradient")
	grid["User.DistanceFieldGrid"].distances_cm = PackedFloat32Array([2,2,12,12,2,2,12,12])
	sample(backend, op, point, Vector3(5, -2, 5), grid, "a subsequent missing cell preserves the first valid hit")
	grid["User.DistanceFieldGrid"].distances_cm = PackedFloat32Array([-2,-2,8,8,-2,-2,8,8])
	grid.merge(plane)
	sample(backend, op, point, Vector3(5, 2, 5), grid, "sampled grid takes precedence over the face")
	grid["User.DistanceFieldGrid"].distances_cm = PackedFloat32Array([-2,-2,8,5.5,-2,-2,8,5.5])
	var original := Vector3(6, 6, 5)
	var projected := original
	# Analytic distance and gradient of the bilinear cell y - 2 - x*y/40.
	for pass_index in 3:
		var delta := projected.y - 2.0 - projected.x * projected.y / 40.0
		var grad := Vector3(-projected.y / 40.0, 1.0 - projected.x / 40.0, 0)
		projected -= delta * grad.normalized()
	sample(backend, op, original, projected, grid, "successive samples with changing direction")
	grid["User.DistanceFieldGrid"].spacing_cm = Vector3(0, 10, 10)
	sample(backend, op, center + Vector3.UP, center + Vector3.UP, grid, "invalid grid has no fallback to the supplied plane")
	if backend != null:
		backend.dispose()
	check_scene(op)
	print("Distance field receivers | checks %d | failures %d" % [checks, failures])
	quit(1 if failures else 0)
