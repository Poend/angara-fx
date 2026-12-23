extends SceneTree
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

func polar(reverse: bool, height_per_turn: bool, rotation: Quaternion) -> Resource:
	var op := Module.new()
	op.module_name = "/Game/Modules/PolarCoordinates"
	op.stable_id = "polar"
	var pins := {"X(U)Radius":4.0, "Y(V)Thinkness":1.25, "Z(C)Height":8.0,
		"SpiralorLine":false, "DirectionThincness":false, "HeightDirection":height_per_turn,
		"InvertDirestion":reverse,"ShapeOrigin":[10,20,30],
		"Quaternion":[rotation.x,rotation.y,rotation.z,rotation.w]}
	for key in pins:
		var pin := Pin.new()
		pin.input_name = key
		pin.value = pins[key]
		op.inputs.append(pin)
	return op

func position(op: Resource) -> Vector3:
	var p := {"position":Vector3(70,80,90)}
	check(NBNativeParticleModules.execute(op,p,{},1.0/60.0,{}), "Run custom polar module")
	return p.position

func run() -> void:
	var op := polar(false,true,Quaternion.IDENTITY)
	check(position(op).distance_to(Vector3(10,24,40)) < 0.0001, "Height follows full and fractional turns")
	check(position(polar(true,true,Quaternion.IDENTITY)).distance_to(Vector3(10,16,20)) < 0.0001,
		"Signed turns reverse both winding and vertical travel")
	var rotated := polar(false,false,Quaternion(Vector3.RIGHT,PI/2))
	check(position(rotated).distance_to(Vector3(10,12,34)) < 0.0001, "Fixed span and rotation precede translation")
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var operations: Array = effect.emitters[0].get_stage("ParticleSpawn").operations
	operations.append(op)
	var plan: Dictionary = Compiler.compile_effect(effect, {}, {"prefer_gpu_simulation":true}).emitters[0]
	var shader: String = plan.get("gpu_program",{}).get("source","")
	check(plan.runnable and "cos(phi)*r" in shader and "height*u" in shader,
		"GPU program evaluates angle and per-turn height")
	var mode := Pin.new()
	mode.input_name = "InterpolatedSpawnMode"
	mode.value = "Interpolation"
	effect.emitters[0].settings.push_front(mode)
	op.inputs[0].value = {"kind":"reference","name":"Emitter.NormalizedLoopAge"}
	op.inputs[1].value = {"kind":"reference","name":"Emitter.LoopedAge"}
	plan = Compiler.compile_effect(effect, {}, {"prefer_gpu_simulation":true}).emitters[0]
	var program: Dictionary = plan.get("gpu_program",{})
	var uniforms: Array = program.get("parameters", [])
	shader = program.get("source","")
	for clock in ["LoopedAge","NormalizedLoopAge"]:
		var previous := uniforms.find({"name":"_NB.PreviousEmitter"+clock,"type":"float"})
		check(plan.runnable and previous >= 0 and ("mix(params.data[%d].x," % (8+previous)) in shader,
			"Sample the emitter's prior "+clock+" at each birth")
	for keys in [["A","B"],["Position1","Position2"]]:
		var distance := {"kind":"call","name":"DistanceBetweenPositions","arguments":[
			{"name":keys[0],"value":{"kind":"reference","name":"Engine.Emitter.SimulationPosition"}},
			{"name":keys[1],"value":{"kind":"reference","name":"Particles.Position"}}]}
		var ctx := {"Engine.Emitter.SimulationPosition":Vector3(2,4,8), "Particles.Position":Vector3(2,7,12)}
		check(NBNativeValues.evaluate(distance,ctx,"distance")==5.0, "Compute source-space distance from "+keys[0])
		op.inputs[0].value = distance
		plan = Compiler.compile_effect(effect, {}, {"prefer_gpu_simulation":true}).emitters[0]
		shader = plan.get("gpu_program",{}).get("source","")
		check(plan.runnable and "float radius=length((" in shader and ")-(p.position))" in shader,
			"Read particle position through "+keys[1])
	print("Polar shape | checks ", checks, " | failures ", failures)
	quit(1 if failures else 0)
