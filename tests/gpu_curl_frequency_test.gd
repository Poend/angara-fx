extends SceneTree
## Niagara rounds static GPU float literals in HLSL. Live parameters keep their input precision.
const Program = preload("res://addons/angara_fx/compiler/gpu_program.gd")
const Module = preload("res://addons/angara_fx/document/nb_module.gd")
const Pin = preload("res://addons/angara_fx/document/nb_input.gd")
var failures := 0
var checks := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, message: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", message)

func compile_flow(value: Variant, native: bool = true) -> Dictionary:
	var curl := Module.new()
	curl.module_name = "V2/CurlNoiseForce@1.2"
	curl.stable_id = "flow"
	var pin := Pin.new()
	pin.input_name = "NoiseFrequency"
	pin.value = value
	curl.inputs.append(pin)
	var solver := Module.new()
	solver.module_name = "SolveForcesAndVelocity"
	solver.stable_id = "solve"
	var update := {"flow/$CurlOffset":{"components":1, "counter":1, "verified_seed1_constant":11,
		"verified_seed2_constant":41, "verified_seed3_constant":0}}
	var plan := {"stages":{"ParticleUpdate":[curl,solver]},
		"source_rng":{"supported":native,"stages":{"ParticleUpdate":update}}}
	var program := Program.build(plan, {"User.Frequency":12345.678})
	check(program.supported and program.errors.is_empty(), "Compile curl field " + str(program.errors))
	check(pin.value == value, "Source frequency remains unmodified")
	return program

func velocity(program: Dictionary, frequency: float) -> Vector3:
	var gpu := NBNativeGPUBackend.new()
	if not gpu.initialize(program):
		check(false, "Initialize GPU field " + gpu.error_message)
		return Vector3.ZERO
	var particles := [{"id":1,"position":Vector3(321.75,-97.0,476.25),"velocity":Vector3.ZERO,
		"mass":1.0,"age":0.25,"normalized_age":0.25,"lifetime":1.0,"color":Color.WHITE,
		"alive":true,"attributes":{}}]
	var ok := gpu.run(particles,1.0/60.0,0.25,1.0,true,Transform3D.IDENTITY,{"User.Frequency":frequency})
	var result: Vector3 = particles[0].velocity
	check(ok and result.is_finite() and result.length_squared() > 0.0, "GPU curl force produces finite motion")
	return result

func run() -> void:
	var raw := compile_flow(12345.678)
	var rounded := compile_flow(12345.7)
	check(velocity(raw,0.0) == velocity(rounded,0.0), "Static rounded frequencies sample the same field")
	var fractional := compile_flow(0.017654348)
	check("0.0176543/1000.0" in fractional.source, "Round significant digits for small values")
	var integral := compile_flow(22)
	check("22.0/1000.0" in integral.source, "Use floating-point division for integral frequencies")
	var local := compile_flow(12345.678,false)
	check("12345.678" in local.source, "Keep independent authored precision")
	var live := compile_flow({"kind":"reference","name":"User.Frequency"})
	check(velocity(live,12345.678) != velocity(live,12345.7), "Do not round a runtime parameter")
	print("GPU curl frequency | checks ", checks, " | failures ", failures)
	quit(1 if failures else 0)
