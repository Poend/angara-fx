extends SceneTree
## Compare Shape Location's box draw with Box Location, including zero-width axes and noncentral pivots.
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

func operation(name: String, values: Dictionary) -> Resource:
	var op := Module.new()
	op.module_name = name
	op.stable_id = "box"
	for key in values:
		var pin := Pin.new()
		pin.input_name = key
		pin.value = values[key]
		op.inputs.append(pin)
	return op

func point(op: Resource, seed_value: int) -> Vector3:
	var rng := RandomNumberGenerator.new()
	rng.seed = seed_value
	var p := {"rng":rng, "id":seed_value, "position":Vector3.ZERO, "attributes":{}, "alive":true}
	NBNativeParticleModules.execute(op, p, {"rng":rng}, 1.0/60.0, {})
	return p.position

func run() -> void:
	for shell in [false,true]:
		for size in [Vector3(0,250,100),Vector3(40,75,25)]:
			var midpoint := Vector3(0.5,0.25,0.2)
			var opts := {"BoxSize":size, "SurfaceOnly":shell, "SurfaceOnlyBandThickness":0.0}
			var box := operation("BoxLocation", opts)
			opts.merge({"ShapePrimitive":"Box/Plane","Box/PlaneMode":"Box","BoxMidpoint":midpoint})
			var shape := operation("ShapeLocation", opts)
			var error := 0.0
			var support := AABB()
			for i in range(1,65):
				var expect: Vector3 = point(box,i) + size * (Vector3.ONE*0.5 - midpoint)
				var v := point(shape,i)
				error = maxf(error, v.distance_to(expect))
				support = support.expand(v)
			check(error < 0.0001, "Shape and box use the same random draw and midpoint for %s, shell %s, error %f" % [size,shell,error])
			check(support.size.y > 0.75 * size.y and support.size.z > 0.75 * size.z, "Seeded samples span the domain")
			check(support.size.x <= size.x + 0.0001, "Zero-width axes stay planar")
			var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
			var emitter: Resource = effect.emitters[0]
			var spawn: Resource = emitter.get_stage("ParticleSpawn")
			spawn.operations.append(shape)
			var plan: Dictionary = Compiler.compile_effect(effect, {}, {"prefer_gpu_simulation":true}).emitters[0]
			var source: String = plan.get("gpu_program",{}).get("source","")
			check("vec3 point=" in source and "v=point" in source, "GPU box uses the same primitive as Box Location")
			check(("roundEven(draw.x)" in source) == shell, "Shell face selection is conditional")
			check("0.25" in source and "0.2" in source, "GPU program includes the authored box midpoint")
			opts.merge({"OverrideRandomness":true,"RandomnessMode":"Deterministic","OverrideSeed":true,"RandomSeed":42,"FixedRandomSeed":true})
			var seeded := operation("ShapeLocation", opts)
			var seeded_box := operation("BoxLocation", opts)
			var prediction: Vector3 = point(seeded_box, 9) + size * (Vector3.ONE*0.5 - midpoint)
			check(prediction.distance_to(point(seeded, 7)) < 0.0001, "A fixed module seed reuses the box generator")
			check(point(seeded, 1) == point(seeded, 99), "A fixed module seed is independent of particle ID")
			spawn.operations[spawn.operations.size()-1] = seeded
			var seeded_plan: Dictionary = Compiler.compile_effect(effect, {}, {"prefer_gpu_simulation":true}).emitters[0]
			var seeded_shader: String = seeded_plan.get("gpu_program",{}).get("source","")
			check(seeded_plan.runnable and not seeded_shader.is_empty(), "A deterministic box compiles with the GPU backend")
			check("nb_ue_rand" in seeded_shader and "uint(42)" in seeded_shader, "GPU uses the fixed module seed")
			for invalid in [{"RandomnessMode":"Unknown"}, {"RandomSeed":2147483648}, {"BoxMidpoint":"Unknown"}, {"ShapePrimitive":"Sphere"}]:
				var invalid_inputs := opts.duplicate()
				invalid_inputs.merge(invalid, true)
				spawn.operations[spawn.operations.size()-1] = operation("ShapeLocation", invalid_inputs)
				var blocked: Dictionary = Compiler.compile_effect(effect, {}, {"prefer_gpu_simulation":true}).emitters[0]
				check(not blocked.runnable, "Reject invalid box pins or another shape with an unsupported seed override " + str(invalid))
	print("Shape box ", checks-failures, "/", checks)
	quit(int(failures>0))
