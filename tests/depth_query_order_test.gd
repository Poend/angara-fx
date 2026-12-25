extends SceneTree
## A second depth query in the same update can observe the force probe's collision.
const Program = preload("res://addons/angara_fx/compiler/gpu_program.gd")
const Module = preload("res://addons/angara_fx/document/nb_module.gd")
const Pin = preload("res://addons/angara_fx/document/nb_input.gd")
const DT := 1.0 / 60.0
const VIEW := {"_NB.ClipX":Vector4(1,0,0,0), "_NB.ClipY":Vector4(0,1,0,0), "_NB.ClipW":Vector4(0,0,0,1)}
var failures := 0
var checks := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, message: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", message)

func operation(name: String, fields: Dictionary) -> Resource:
	var op := Module.new()
	op.module_name = name
	op.stable_id = name
	for field in fields:
		var pin := Pin.new()
		pin.input_name = field
		pin.value = fields[field]
		op.inputs.append(pin)
	return op

func create_backend(allow_bounce := false, near_limit := 1000.0) -> NBNativeGPUBackend:
	var collision := operation("Collision", {
		"GPUCollisionType":{"kind":"reference","name":"GPUDepthBuffer"},
		"ZDepthQueryType":{"kind":"reference","name":"SceneDepth"},
		"RadiusCalculationType":{"kind":"reference","name":"Sprite"},
		"ParticleRadiusScale":1.0, "MaxDistanceToCollisionPlane":near_limit,
		"CollisionEnabled":true, "KillOffscreenParticles":true, "Maximumtimeoffscreen":1.0,
		"AllowOffscreenDepthBufferCollisionParticlesToLiveAfteraBounce":allow_bounce})
	var ops := [operation("GravityForce", {"Gravity":[0,0,-980]}), collision, operation("SolveForcesAndVelocity", {})]
	var program := Program.build({"stages":{"ParticleUpdate":ops}}, {})
	var gpu := NBNativeGPUBackend.new()
	if not program.supported or not gpu.initialize(program):
		check(false, "Compile offscreen collision queries " + gpu.error_message + str(program.errors))
		return null
	return gpu

func sample(gpu: NBNativeGPUBackend, height: float, speed: float, expected: bool, description: String,
		x := 20.0, view := VIEW) -> Array:
	var rows := [{"id":7, "position":Vector3(x,0,height), "velocity":Vector3(0,0,speed),
		"mass":1.0, "age":0.25, "normalized_age":0.25, "lifetime":1.0, "size":Vector2.ONE,
		"alive":true, "color":Color.WHITE, "attributes":{}}]
	var ok := gpu.run(rows, DT, 0.25, 1.0, false, Transform3D.IDENTITY, view)
	check(ok and rows[0].velocity.z < speed, "Integrated motion for " + description)
	check(ok and rows[0].alive == expected, description)
	return rows

func run() -> void:
	var gpu := create_backend()
	var enabled := create_backend(true)
	var limited := create_backend(false, 3.0)
	if gpu and enabled and limited:
		sample(gpu, 2.0, -180.0, false, "The movement query sees a hit from the force probe")
		sample(gpu, -0.1, -60.0, false, "Overlapping sphere on the near side of the plane")
		sample(gpu, 4.0, -20.0, true, "The integrated sphere stays above the plane")
		sample(gpu, -1.0, -60.0, true, "The sphere is already entirely behind the plane")
		sample(gpu, 2.0, -180.0, true, "Inside the view", 0.25)
		sample(gpu, 2.0, -180.0, true, "No simulation view", 20.0, {})
		sample(enabled, 2.0, -180.0, true, "Offscreen bounces are allowed")
		sample(limited, 2.0, -180.0, true, "Beyond the maximum plane distance")
		var late := sample(gpu, 22.0, -1500.0, true, "Only the movement query reaches the surface")
		var ok := gpu.run(late, DT, 0.25 + DT, 1.0, false, Transform3D.IDENTITY, VIEW)
		check(ok and not late[0].alive, "A movement-only hit survives until the next query")
	print("GPU depth query order | checks ", checks, " | failures ", failures)
	quit(1 if failures else 0)
