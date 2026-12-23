extends SceneTree
## AccelerationForce adds a vector to PhysicsForce. Only the solver applies inverse mass.
const Compiler = preload("res://addons/angara_fx/compiler/effect_compiler.gd")
const Module = preload("res://addons/angara_fx/document/nb_module.gd")
const Pin = preload("res://addons/angara_fx/document/nb_input.gd")
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, message: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", message)

func operation(label: String, values: Dictionary) -> Resource:
	var op := Module.new()
	op.module_name = label
	op.stable_id = label
	for key in values:
		var pin := Pin.new()
		pin.input_name = key
		pin.value = values[key]
		op.inputs.append(pin)
	return op

func run() -> void:
	var acceleration := operation("AccelerationForce", {"CoordinateSpace":"World", "Acceleration":[0.0,0.0,-200.0]})
	var gravity := operation("GravityForce", {"CoordinateSpace":"World", "Gravity":[0.0,0.0,-20.0]})
	var solver := operation("SolveForcesAndVelocity", {})
	for mass in [0.25, 1.0, 10.0]:
		var p := {"mass":mass, "velocity":Vector3.ZERO, "position":Vector3.ZERO, "force":Vector3(1,2,0)}
		NBNativeParticleModules.execute(acceleration,p,{},0.25,{})
		check(p.force == Vector3(1,2,-200), "Direct force accumulation for mass %s" % [mass])
		NBNativeParticleModules.execute(gravity,p,{},0.25,{})
		var expected := Vector3(1,2,-200 - mass * 20)
		check(p.force == expected, "Gravity applies mass separately for %s" % [mass])
		NBNativeParticleModules.execute(solver,p,{},0.25,{})
		check(p.presolve_force == expected, "Presolve stores the force before division")
		var vm_inverse := NBNativeCPUMath.reciprocal(mass)
		check(p.velocity.distance_to(expected * vm_inverse * 0.25) < 0.001, "Use the source reciprocal once for mass %s" % [mass])
		var folded := {"position":Vector3.ZERO,"velocity":Vector3.ZERO,"mass":mass,"force":expected}
		NBNativeParticleModules.execute(solver,folded,{"source_cpu_math":{solver.stable_id:{}}},0.25,{})
		check(folded.velocity.distance_to(expected * (0.25/mass)) < 0.001, "Folded inverse mass %s" % [mass])
	var basis := Basis(Vector3.UP, PI * 0.5).scaled(Vector3(2,3,2))
	var context := {"source_transform":Transform3D(basis,Vector3(30,40,50)), "local_space":false}
	var local := operation("AccelerationForce", {"CoordinateSpace":"Local", "Acceleration":[20.0,0.0,0.0]})
	var p := {"mass":8.0, "force":Vector3.ZERO}
	NBNativeParticleModules.execute(local,p,context,1.0/60.0,{})
	check(p.force.distance_to(Vector3(0,-20,0)) < 0.0001, "Local force rotates without owner scale or translation")
	context.local_space = true
	var world := operation("AccelerationForce", {"CoordinateSpace":"World", "Acceleration":[0.0,-20.0,0.0]})
	p.force = Vector3.ZERO
	NBNativeParticleModules.execute(world,p,context,1.0/60.0,{})
	check(p.force.distance_to(Vector3(20,0,0)) < 0.0001, "World force uses the inverse local basis")
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var ops: Array = effect.emitters[0].get_stage("ParticleUpdate").operations
	ops.insert(0,local)
	var plan: Dictionary = Compiler.compile_effect(effect, {}, {"prefer_gpu_simulation":true}).emitters[0]
	var shader: String = plan.get("gpu_program",{}).get("source","")
	var body := shader.get_slice("// AccelerationForce",1).get_slice("}",0)
	check(plan.runnable and "nb_transform(" in body and "p.force+=" in body, "GPU transforms into simulation space")
	check(not body.is_empty() and "p.mass" not in body, "GPU leaves inverse mass to Solve Forces")
	print("Acceleration Force | checks ", checks, " | failures ", failures)
	quit(1 if failures else 0)
