extends SceneTree
## A directly addressed Shape Location cylinder has no intrinsic random draws.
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

func cylinder(distribution: String, height_fraction := 0.5) -> Resource:
	var op := Module.new()
	op.module_name = "ShapeLocation"
	op.stable_id = "shape"
	var pins := {"ShapePrimitive":"Cylinder", "CylinderDistribution":distribution, "CylinderRadius":3.0,
		"CylinderHeight":8.0, "CylinderHeightMidpoint":0.25, "UPosition":0.25, "VPosition":height_fraction}
	for key in pins:
		var pin := Pin.new()
		pin.input_name = key
		pin.value = pins[key]
		op.inputs.append(pin)
	return op

func compiled(op: Resource, calls: Array, backend: String) -> Dictionary:
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var emitter: Resource = effect.emitters[0]
	var stage := {"hlsl_sha256":"a".repeat(64), "complete":true, "calls":[]}
	var spawn := stage.duplicate(true)
	spawn.calls = calls
	var packet := {"source_hash":effect.source_hash, "seed_mode":"source_deterministic", "emitter_seed":9,
		"document_fingerprint":NBNativeSourceProgram.fingerprint(emitter), "system_update_on_spawn":1,
		"ParticleSpawn":spawn, "ParticleUpdate":stage}
	var plan := {"source":emitter, "native_system":true, "backend":backend, "comparison_rng_packet":packet,
		"stages":{"ParticleSpawn":[op], "ParticleUpdate":[]}}
	return NBNativeSourceProgram.build(effect, plan, {})

func run() -> void:
	var draws: Array = []
	for target in ["RandomVector01", "Random0to1Float_01", "RandomBool", "Random0to2Float_01"]:
		draws.append({"primitive":"rand_int" if target == "RandomBool" else "rand",
			"semantic_targets":["Local.ShapeLocation." + target], "components":3 if draws.is_empty() else 1,
			"seed1_expression":"Map.Particles.UniqueID", "seed3_expression":"Map.Emitter.RandomSeed",
			"call_id":draws.size(), "counter":1})
	for backend in ["cpu", "gpu_compute"]:
		var direct := compiled(cylinder("Direct"), [], backend)
		check(direct.supported and direct.stages.ParticleSpawn.is_empty(), "%s direct cylinder needs no sites %s" % [backend, direct.errors])
		check(not compiled(cylinder("Direct"), draws, backend).supported, "Unexpected draws stay unbound on " + backend)
		var random := compiled(cylinder("Random"), draws, backend)
		check(random.supported and random.stages.ParticleSpawn.size() == 4, "%s random cylinder consumes four sites %s" % [backend, random.errors])
		check(not compiled(cylinder("Random"), draws.slice(1), backend).supported, "Missing point draw is rejected on " + backend)
	var rng := RandomNumberGenerator.new()
	rng.seed = 31
	for row in [[0.0,0.0], [0.125,0.125], [-0.25,0.25], [1.0,1.0], [1.5,0.5], [2.0,1.0], [-3.0,1.0], [-3.75,0.75]]:
		var particle := {"rng":rng, "id":19, "position":Vector3.ZERO, "attributes":{}, "alive":true}
		var state := rng.state
		NBNativeParticleModules.execute(cylinder("Direct",row[0]), particle, {"rng":rng}, 1.0/60.0, {})
		var expected := Vector3(0, 3, (row[1] - 0.25) * 8.0)
		check(particle.position.distance_to(expected) < 0.0001, "Direct cylinder V %s gave %s instead of %s" % [row[0],particle.position,expected])
		check(state == rng.state, "No random state change on direct cylinder")
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	effect.emitters[0].get_stage("ParticleSpawn").operations.append(cylinder("Direct", -1.25))
	var plan: Dictionary = Compiler.compile_effect(effect, {}, {"prefer_gpu_simulation":true}).emitters[0]
	var shader: String = plan.get("gpu_program",{}).get("source","")
	check(plan.runnable and "abs(v_pos)" in shader and "fract(" in shader, "GPU folds the direct height before scaling")
	var legacy := Module.new()
	legacy.module_name = "CylinderLocation"
	legacy.stable_id = "cylinder"
	legacy.alias_name = "Side"
	var center := Vector3(100,-50,25)
	var pins := {"CylinderRadius":8.0,"CylinderHeight":6.0,"CylinderHeightMidpoint":0.0,"CylinderOrigin":center,
		"CylinderAxis":Vector3.RIGHT,"RotationCoordinateSpace":"Simulation","RotationMode":"AxisAngle",
		"RotationAngle":0.25,"SurfaceOnly":true,"UseEndcapsInSurfaceOnlyMode":false}
	for key in pins:
		var pin := Pin.new()
		pin.input_name = key
		pin.value = pins[key]
		legacy.inputs.append(pin)
	for n in 8:
		var p := {"rng":rng,"id":n,"position":Vector3(4,5,6),"attributes":{},"alive":true}
		NBNativeParticleModules.execute(legacy,p,{"rng":rng},1.0/60.0,{})
		var v: Vector3 = p.position - center
		var normal: Vector3 = p.attributes.get("Particles.Side.CylinderNormal",Vector3.ZERO)
		check(v.x >= 0.0 and v.x <= 6.0,"Cylinder height follows its authored axis")
		check(Vector3(0.0,v.y,v.z).distance_to(8.0*normal)<0.0001 and normal.is_normalized(),"The normal is radial about the shifted origin")
		check(p.attributes.get("Particles.Side.CylinderPosition") == p.position,"Expose the final position")
		check(v.distance_to(p.attributes.get("Particles.Side.CylinderVector",Vector3.ZERO))<0.0001,"Expose the relative vector")
	var sites: Array = []
	for target in ["RandomVector01","RandomFloat01"]:
		sites.append({"primitive":"rand","semantic_targets":["Local.Side."+target],"components":3 if sites.is_empty() else 1,
			"seed1_expression":"Map.Particles.UniqueID","seed3_expression":"Map.Emitter.RandomSeed",
			"call_id":sites.size(),"counter":1})
	var surface := compiled(legacy,sites,"gpu_compute")
	check(surface.supported and surface.stages.ParticleSpawn.size() == 2,"Bind the lateral surface random sites %s" % [surface.errors])
	check(not compiled(legacy,sites.slice(0,1),"gpu_compute").supported,"A missing endcap draw cannot be silently reassigned")
	print("Shape Location cylinder | checks ", checks, " | failures ", failures)
	quit(1 if failures else 0)
