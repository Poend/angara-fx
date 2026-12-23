extends SceneTree
## Verify typed random inputs and the direction used when a particle overlaps a point force.
const Compiler = preload("res://addons/angara_fx/compiler/effect_compiler.gd")
const Module = preload("res://addons/angara_fx/document/nb_module.gd")
const Pin = preload("res://addons/angara_fx/document/nb_input.gd")
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ",label)

func operation(name: String, pins: Dictionary) -> Resource:
	var op := Module.new()
	op.module_name = name
	op.stable_id = "module"
	for key in pins:
		var pin := Pin.new()
		pin.input_name = key
		pin.value = pins[key]
		op.inputs.append(pin)
	return op

func site(target: String, width: int) -> Dictionary:
	return {"semantic_targets":[target], "components":width, "primitive":"rand", "call_id":7,
		"seed1_expression":"Map.Particles.UniqueID", "seed3_expression":"Map.Emitter.RandomSeed", "counter":1}

func compiled(op: Resource, calls: Array, backend: String) -> Dictionary:
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var emitter: Resource = effect.emitters[0]
	var stage := {"hlsl_sha256":"1".repeat(64), "complete":true, "calls":[]}
	var update := stage.duplicate(true)
	update.calls = calls
	var packet := {"source_hash":effect.source_hash, "seed_mode":"source_deterministic", "emitter_seed":9,
		"document_fingerprint":NBNativeSourceProgram.fingerprint(emitter), "system_update_on_spawn":1,
		"ParticleSpawn":stage, "ParticleUpdate":update}
	var plan := {"source":emitter, "native_system":true, "backend":backend, "comparison_rng_packet":packet,
		"stages":{"ParticleSpawn":[], "ParticleUpdate":[op]}}
	return NBNativeSourceProgram.build(effect, plan, {})

func vector_range() -> void:
	var path := "module/ScaleFactor/0"
	var field := "ScaleSpriteSize.ScaleFactor"
	var value := {"kind":"call", "name":"RandomRangeVector2D", "enabled":true, "arguments":[
		{"name":"Minimum", "value":Vector2(2,-3)}, {"name":"Maximum", "value":Vector2(1,9)},
		{"name":"EvaluationType", "value":{"kind":"reference", "name":"SpawnOnly"}}]}
	var op := operation("ScaleSpriteSize@1.0", {"ScaleFactor":value})
	var call := site(field, 2)
	for backend in ["cpu","gpu_compute"]:
		var result := compiled(op, [call], backend)
		check(result.supported and result.stages.ParticleUpdate.get(path) == call, "Match a two-component draw on " + backend)
		for draws in [[],[site(field,1)],[site(field,3)],[site("Other.ScaleFactor",2)],[call,call]]:
			check(not compiled(op, draws, backend).supported, "%s rejects ambiguous, missing or mismatched draws %s" % [backend,draws])
	var rng := RandomNumberGenerator.new()
	rng.seed = 42
	var ctx := {"rng":rng, "cache":{}}
	var sample: Variant = NBNativeValues.evaluate(value, ctx, path)
	check(sample is Vector2 and sample.x <= 2 and sample.x >= 1 and sample.y >= -3 and sample.y <= 9, "Evaluate two independent components")
	var state := rng.state
	check(ctx.cache.has(path) and NBNativeValues.evaluate(value,ctx,path)==sample and rng.state == state, "Cache the vector once at spawn")
	ctx.merge({"source_rng":{path:call},"source_seed":89,"source_unique_id":2})
	var expected: Variant = NBNativeSourceRandom.sample(call, Vector2(2,-3), Vector2(1,9), 2, 89)
	check(NBNativeValues.evaluate(value,ctx,path)==expected and rng.state == state, "Source program uses its compiled vector draw")
	var unit: Variant = NBNativeValues.evaluate({"kind":"call","name":"RandomRangeVector2D","arguments":[]},ctx,path)
	check(unit is Vector2 and unit == NBNativeSourceRandom.sample(call,Vector2.ZERO,Vector2.ONE,2,89), "Default range preserves both lanes")

func force(op: Resource, pos: Vector3, ctx: Dictionary) -> Vector3:
	var particle := {"id":2,"position":pos,"force":Vector3.ZERO,"attributes":{},"alive":true}
	NBNativeParticleModules.execute(op,particle,ctx,1.0/60.0,{})
	return particle.force

func point_direction() -> void:
	var op := operation("PointForce", {"UseFalloff":false,"ForceStrength":2.0})
	var field := "PointForce.FallbackVector"
	var path := "module/$PointFallback"
	var call := site(field,2)
	call.primitive = "rand_float"
	call.unit_sphere_draw = true
	for backend in ["cpu","gpu_compute"]:
		var result := compiled(op,[call],backend)
		check(result.supported and result.stages.ParticleUpdate.get(path) == call, "Match a verified sphere draw on " + backend)
		for draws in [[site(field,2)],[site(field,1)],[site(field,3)],[call,call]]:
			check(not compiled(op,draws,backend).supported, "Reject an unverified sphere draw on " + backend)
		check(compiled(op,[],backend).supported, "No intrinsic draw is required if absent from " + backend)
	var sphere := site(field, 2)
	sphere.primitive = "rand_float"
	sphere.random_mode = "seeded"
	sphere.legacy_helper_shapes = ["vector","info"]
	sphere.call_stack = ["SimulateMapUpdate", "RandomVector_1", "RandomUnitVector_2", "RandomRangeFloat_3"]
	var circle := sphere.duplicate(true)
	circle.components = 1
	circle.counter = 2
	circle.semantic_targets = []
	circle.unused_circle_draw = true
	circle.call_stack[3] = "RandomRangeFloat_4"
	circle.legacy_helper_shapes[0] = "scalar"
	check(compiled(op, [sphere, circle], "gpu_compute").supported, "Older imports prove the sphere through the unused circle")
	check(not sphere.has("unit_sphere_draw"), "Compilation leaves the stored contract intact")
	for change in [{"counter":3}, {"unused_circle_draw":false}, {"legacy_helper_shapes":["scalar","other"]},
			{"call_stack":["SimulateMapUpdate", "RandomVector_9", "RandomUnitVector_2", "RandomRangeFloat_4"]},
			{"semantic_targets":["Particles.Size"]}]:
		check(not compiled(op, [sphere,circle.merged(change,true)], "gpu_compute").supported, "Reject an unrelated or consumed circle")
	var ctx := {"source_rng":{path:call},"source_unique_id":2,"source_seed":89}
	var angles: Vector2 = NBNativeSourceRandom.sample(call, Vector2(0,-1), Vector2(6.28319,1), 2, 89)
	var radial := sqrt(1.0-angles.y*angles.y)
	var expected := Vector3(cos(angles.x)*radial,sin(angles.x)*radial,angles.y)*2.0
	check(force(op,Vector3.ZERO,ctx).is_equal_approx(expected), "Coincidence uses the source sphere draw")
	check(force(op,Vector3.RIGHT,ctx).is_equal_approx(Vector3(2,0,0)), "A regular offset uses its own direction")
	var pins := {"UseFalloff":false,"ForceStrength":2.0,"FallbackVector":Vector3(0,0,3)}
	check(force(operation("PointForce",pins),Vector3.ZERO,{}).is_equal_approx(Vector3(0,0,6)), "Authored fallback keeps its magnitude")
	check(force(operation("PointForce",pins),Vector3(0.00001,0,0),{}).is_equal_approx(Vector3(2,0,0)), "Threshold equality normalizes the offset")
	pins.UseFalloff = true
	pins.InvertFalloff = false
	check(force(operation("PointForce",pins),Vector3.ZERO,{}).is_zero_approx(), "The fallback's distance is zero")
	pins.ForceFalloffDistance = 4.0
	pins.ParticlePosition = Vector3(2,0,0)
	check(force(operation("PointForce",pins),Vector3.ZERO,{}).is_equal_approx(Vector3.RIGHT), "An authored position controls direction and normalized distance")
	pins.erase("ParticlePosition")
	pins.InvertFalloff = true
	check(force(operation("PointForce",pins),Vector3.ZERO,{}).is_equal_approx(Vector3(0,0,6)), "Inverted falloff gives full strength at the origin")
	pins.UseLinearForce = true
	pins.LinearForceVector = Vector3(0,-2,0)
	check(force(operation("PointForce",pins),Vector3.ZERO,{}).is_equal_approx(Vector3(0,-4,0)), "Linear force bypasses the radial direction")
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	effect.emitters[0].get_stage("ParticleUpdate").operations.append(operation("PointForce",pins))
	var plan: Dictionary = Compiler.compile_effect(effect, {}, {"prefer_gpu_simulation":true}).emitters[0]
	var shader: String = plan.get("gpu_program",{}).get("source","")
	check(plan.runnable and "pf_below" in shader and "pf_direction" in shader, "GPU handles the threshold and authored direction")

func run() -> void:
	vector_range()
	point_direction()
	print("Vector random and point force checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
