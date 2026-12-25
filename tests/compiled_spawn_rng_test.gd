extends SceneTree
## Match a composed vector and the legacy cone to their compiled spawn draws.
const Program = preload("res://addons/angara_fx/compiler/gpu_program.gd")
const Module = preload("res://addons/angara_fx/document/nb_module.gd")
const Pin = preload("res://addons/angara_fx/document/nb_input.gd")
const PARAMETERS = {"Emitter.RandomSeed":19, "Engine.System.TickCount":23}
const CONE = "AddVelocityInCone"
const VECTOR_PIN = "Multiply_VectorByFloat.VECTOR_VAR"
var failures := 0
var checks := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", label)

func operation(name: String, values: Dictionary) -> Resource:
	var op := Module.new()
	op.stable_id = "spawn"
	op.module_name = name
	for key in values:
		var pin := Pin.new()
		pin.input_name = key
		pin.value = values[key]
		op.inputs.append(pin)
	return op

func site(index: int, targets: Array) -> Dictionary:
	return {"counter":index, "components":1, "primitive":"rand_float", "call_id":31,
		"seed1_expression":"Map.Particles.UniqueID", "seed3_expression":"Map.Emitter.RandomSeed",
		"semantic_targets":targets}

func bind_spawn(op: Resource, calls: Array) -> Dictionary:
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var emitter: Resource = effect.emitters[0]
	var stage := {"hlsl_sha256":"1".repeat(64), "complete":true, "calls":[]}
	var spawn := stage.duplicate(true)
	spawn.calls = calls
	var packet := {"source_hash":effect.source_hash, "seed_mode":"source_deterministic", "emitter_seed":19,
		"document_fingerprint":NBNativeSourceProgram.fingerprint(emitter), "system_update_on_spawn":1,
		"ParticleSpawn":spawn, "ParticleUpdate":stage}
	var plan := {"source":emitter, "native_system":true, "backend":"gpu_compute", "comparison_rng_packet":packet,
		"stages":{"ParticleSpawn":[op], "ParticleUpdate":[]}}
	return NBNativeSourceProgram.build(effect, plan, {})

func draw(call_site: Dictionary, uid: int) -> float:
	return NBNativeSourceRandom.sample(call_site, 0.0, 1.0, uid, 19, false, PARAMETERS)

func spawn(op: Resource, bindings: Dictionary) -> Array:
	var plan := {"stages":{"ParticleSpawn":[op], "ParticleUpdate":[]},
		"source_rng":{"supported":true, "stages":{"ParticleSpawn":bindings, "ParticleUpdate":{}}}}
	var program: Dictionary = Program.build(plan, PARAMETERS)
	var gpu := NBNativeGPUBackend.new()
	if not program.supported or not gpu.initialize(program):
		check(false, "Build the spawn shader " + str(program.errors) + gpu.error_message)
		return []
	var particles := []
	for uid in [2, 47, 158]:
		particles.append({"id":uid,"position":Vector3.ZERO,"velocity":Vector3.ZERO,
			"age":0.0,"birth_time":0.0,"normalized_age":0.0,"lifetime":1.0,
			"color":Color.WHITE,"attributes":{},"alive":true,"gpu_needs_spawn":true})
	check(gpu.run(particles, 1.0/60.0, 1.0/60.0, 1.0, true, Transform3D.IDENTITY, PARAMETERS),
		"Dispatch the source-bound spawn shader")
	return particles

func vector_inputs() -> void:
	var args := []
	var calls := []
	var bindings := {}
	for lane in ["Z","X","Y"]:
		args.append({"name":lane,"value":{"kind":"call","name":"RandomRangeFloat","enabled":true,
			"arguments":[{"name":"Minimum","value":0.0},{"name":"Maximum","value":1.0}]}})
		var call_site := site(calls.size()+2, ["AddVelocity.Velocity", "Particles.Velocity",
			"MakeVector."+lane, VECTOR_PIN, VECTOR_PIN+"."+lane.to_lower()])
		bindings["spawn/Velocity/0/vector/"+lane.to_lower()] = call_site
		calls.push_front(call_site)
	var vector := {"kind":"call","name":"MakeVector","enabled":true,"arguments":args}
	var value := {"kind":"call","name":"Multiply_VectorByFloat","enabled":true,"arguments":[
		{"name":"Vector","value":vector},{"name":"Float","value":2.0}]}
	var op := operation("AddVelocity", {"Velocity":value})
	var result := bind_spawn(op, calls)
	check(result.supported and result.stages.ParticleSpawn == bindings,
		"Match the signed axis of the vector before multiplication even when only the whole result survives")
	for missing in [VECTOR_PIN+".y", VECTOR_PIN, "AddVelocity.Velocity"]:
		var partial := calls.duplicate(true)
		partial[0].semantic_targets.erase(missing)
		check(not bind_spawn(op,partial).supported, "Reject missing pin " + missing)
	var duplicate := calls.duplicate(true)
	duplicate[1].semantic_targets.append(VECTOR_PIN+".y")
	check(not bind_spawn(op,duplicate).supported, "Reject a second candidate for one axis")
	for particle in spawn(op, bindings):
		var expected := Vector3.ZERO
		for k in ["x","y","z"]:
			expected[k] = draw(bindings["spawn/Velocity/0/vector/"+k], particle.id) * 2.0
		check(particle.velocity.distance_to(expected) < 0.00001, "Keep each random lane on GPU")

func cone_sites() -> Array:
	var calls := []
	for key in ["In_Radius","","In_Theta"]:
		var item := site(calls.size()+7,["Local."+CONE+".ConeVector","Local."+CONE+".DotBetweenConeVectorAndAxis","Particles.Velocity"])
		item.call_id = null
		item.random_mode = "seeded"
		item.seed2_expression = "Map.Engine.System.TickCount"
		item.verified_tick_seed = true
		item.legacy_helper_shapes = ["2".repeat(64),"3".repeat(64)]
		item.call_stack = ["SimulateMapSpawn", CONE+"_Emitter_Func", "RandomVectorInCone_ABC_Func", "RandomRangeFloat_DEF_Func"]
		item.parameter_uses = [{"function":"DirectionAndLengthSafe_v1_0_ABC_Func","parameter":"In_V"},
			{"function":"RemapValueRange_ABC_Func","parameter":"In_INPUT_VAR"},
			{"function":"MultiplyVectorWithQuaternion_ABC_Func","parameter":"In_VECTOR_VAR"}]
		if not key.is_empty():
			item.parameter_uses.append({"function":"PolarToCartesianCoordinates_ABC_Func","parameter":key})
		calls.append(item)
	return calls

func cone_inputs() -> void:
	var calls := cone_sites()
	var bindings := {"spawn/$ConeRadius":calls[0],"spawn/$ConeDistribution":calls[1],"spawn/$ConeTheta":calls[2]}
	var op := operation(CONE, {"ConeAxis":Vector3.RIGHT,"ConeAngle":90.0, "VelocityStrength":12.0})
	var result := bind_spawn(op,calls)
	check(result.supported and result.stages.ParticleSpawn == bindings, "Bind all three cone draws by their compiled uses")
	var wrong := cone_sites()
	wrong[2].parameter_uses.back().parameter = "In_Radius"
	var other := cone_sites()
	other[0].call_stack[1] = "Other_Emitter_Func"
	var split := cone_sites()
	split[1].call_stack[2] = "RandomVectorInCone_DEF_Func"
	var missing := cone_sites()
	missing[1].parameter_uses.clear()
	for invalid in [calls.slice(1), calls+[calls[0]], wrong, other, split, missing]:
		check(not bind_spawn(op,invalid).supported, "Reject an incomplete, ambiguous or unrelated cone invocation")
	for falloff in [false,true]:
		var axis := Vector3.UP if falloff else Vector3.RIGHT
		var distribution := 0.3 if falloff else 0.5
		op = operation(CONE, {"ConeAxis":axis, "ConeAxisCoordinateSpace":"Local", "ConeAngle":90.0,
			"VelocityStrength":12.0, "VelocityDistributionAlongConeAxis":distribution,
			"UseVelocityFalloffOnConeAxis":falloff,"VelocityFalloffAwayFromConeAxis":1.25})
		for particle in spawn(op,bindings):
			var radius := draw(calls[0],particle.id)
			var spread := pow(draw(calls[1],particle.id),distribution)
			var theta := draw(calls[2],particle.id)*TAU
			var unit := Vector3(radius,radius*spread*cos(theta),radius*spread*sin(theta)).normalized()
			var amount := 12.0
			if falloff:
				amount *= pow(clampf(inverse_lerp(cos(PI/4.0),1.0,unit.x),0.0,1.0),1.25)
			var expected := Quaternion(Vector3.RIGHT,axis) * unit * amount
			check(particle.velocity.distance_to(expected) < 0.0001,
				"GPU cone rotation and falloff %s yielded %s, expected %s" % [falloff,particle.velocity,expected])

func run() -> void:
	vector_inputs()
	cone_inputs()
	print("Compiled spawn RNG checks %d/%d" % [checks - failures,checks])
	quit(1 if failures else 0)
