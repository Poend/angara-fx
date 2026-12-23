extends SceneTree
## Surface wind contributes advection velocity. Legacy wind contributes a force.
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
	var wind := operation("WindForce", {"WindSpeed":[20.0,0.0,-10.0],"WindSpeedScale":2.0,
		"SurfaceAlignmentMode":"SurfaceDistance","FrictionMode":"SurfaceDistance",
		"FrictionDistanceMode":"DistanceLimit","FrictionDistanceLimit":10.0,
		"Friction":0.5,"NormalFrictionMask":0.0,"AlignmentFalloffStart/End":[0.0,100.0]})
	for row in [[false,0.0,Vector3(40,0,-20)], [true,0.0,Vector3(30,0,0)],
				[true,10.0,Vector3(40,0,-2)], [true,50.0,Vector3(40,0,-10)],
				[true,160.0,Vector3(40,0,-20)]]:
		var p := {"position":Vector3(0,0,row[1]),"force":Vector3.ONE,"advection_velocity":Vector3.ZERO}
		var ctx := {}
		if row[0]:
			ctx["User.ScenePlane"] = Plane(Vector3.UP,0.0)
		NBNativeParticleModules.execute(wind,p,ctx,0.1,{})
		check(p.advection_velocity.distance_to(row[2]) < 0.0001, "Predicted air velocity %s, got %s" % [row[2],p.advection_velocity])
		check(p.force == Vector3.ONE, "Wind must preserve other force inputs")
	var particle := {"advection_velocity":Vector3(10,0,0),"velocity":Vector3.ZERO,"force":Vector3.ZERO,"mass":4.0,"drag":2.0}
	NBNativeParticleModules.execute(wind,particle,{},0.5,{})
	NBNativeParticleModules.execute(operation("SolveForcesAndVelocity",{}),particle,{},0.5,{})
	check(particle.velocity.distance_to(Vector3(25,0,-10)) < 0.001, "Drag acts on velocity relative to moving air")
	var legacy := operation("WindForce@1.0", {"WindSpeed":[30.0,0.0,0.0],"AirResistance":0.2})
	var still := {"velocity":Vector3.ZERO,"force":Vector3.ZERO}
	NBNativeParticleModules.execute(legacy,still,{},0.1,{})
	check(still.force.is_equal_approx(Vector3(24,0,0)), "Legacy wind retains the force path")
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	effect.emitters[0].get_stage("ParticleUpdate").operations.insert(0,wind)
	var plan: Dictionary = Compiler.compile_effect(effect, {}, {"prefer_gpu_simulation":true}).emitters[0]
	var shader: String = plan.get("gpu_program",{}).get("source","")
	check(plan.runnable and "p.advection=flow" in shader and "cross(cross(n,flow),n)" in shader, "GPU aligns wind with the surface")
	check("float friction=clamp(" in shader, "GPU applies the friction mask")
	print("Wind advection | checks ", checks, " | failures ", failures)
	quit(1 if failures else 0)
