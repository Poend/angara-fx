extends SceneTree
## A particle's rotation acts on the velocity increment before any reader normalizes it.
const Program = preload("res://addons/angara_fx/compiler/gpu_program.gd")
const Module = preload("res://addons/angara_fx/document/nb_module.gd")
const Pin = preload("res://addons/angara_fx/document/nb_input.gd")
const LINK = {"kind":"reference","name":"Particles.InitialRotation"}
var failures := 0
var checks := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ",label)

func operation(values: Dictionary) -> Resource:
	var op := Module.new()
	op.module_name = "AddVelocity"
	op.stable_id = "velocity"
	for key in values:
		var pin := Pin.new()
		pin.input_name = key
		pin.value = values[key]
		op.inputs.append(pin)
	return op

func measure(source: Variant, initial: Quaternion, invert: bool, expected: Vector3,
		base := Vector3.ZERO, mode := "Quaternion") -> void:
	var op := operation({"VelocityMode":"Linear","Velocity":Vector3(0,0,0.00005),"VelocitySpeedScale":2.0,
		"RotationMode":mode,"RotationQuaternion":source,"InvertRotationQuaternion":invert})
	var particle := {"id":5,"position":Vector3.ZERO,"velocity":base,"age":0.25,"normalized_age":0.25,
		"lifetime":1.0,"color":Color.WHITE,"alive":true,"initial_rotation":initial,"attributes":{}}
	# Godot +Z rotates its +Y onto -X. In Niagara coordinates that maps +Z to -Y.
	var host := Transform3D(Basis(Vector3.BACK,PI*0.5),Vector3(100,-50,200))
	var cpu := particle.duplicate(true)
	var context := {"Particles.InitialRotation":initial, "local_space":false,"source_transform":host}
	check(NBNativeParticleModules.execute(op,cpu,context,1.0/60.0,{}), "CPU executes velocity input")
	var plan := {"stages":{"ParticleSpawn":[],"ParticleUpdate":[op]}}
	var program: Dictionary = Program.build(plan,{})
	var gpu := NBNativeGPUBackend.new()
	if not program.supported or not gpu.initialize(program):
		check(false, "Compile velocity " + str(program.errors) + gpu.error_message)
		return
	var particles := [particle]
	check(gpu.run(particles,1.0/60.0,0.25,1.0,false,host,{}), "GPU executes velocity input")
	for label in ["CPU","GPU"]:
		var delta: Vector3 = (cpu.velocity if label=="CPU" else particles[0].velocity) - base
		check(delta.distance_to(expected) < 0.00000001,
			"%s rotates the scaled increment once, got %s expected %s" % [label,delta,expected])
		check(delta.normalized().distance_to(expected.normalized()) < 0.00001,
			label + " retains the direction consumed by an orientation reader")

func run() -> void:
	var q := Quaternion(Vector3.UP,PI*0.5)
	measure(LINK, q, false, Vector3.RIGHT * 0.0001)
	measure(LINK, q, true, Vector3.LEFT * 0.0001, Vector3(0,0.002,0))
	measure([q.x,q.y,q.z,q.w], Quaternion.IDENTITY, false, Vector3.RIGHT * 0.0001)
	measure(q, Quaternion.IDENTITY, true, Vector3.LEFT * 0.0001)
	measure(Quaternion(0,0,0,2), Quaternion.IDENTITY, false, Vector3.BACK * 0.0004)
	measure(LINK, q, false, Vector3.DOWN * 0.0001, Vector3.ZERO, "Default")
	print("Quaternion velocity checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
