extends SceneTree
## A linked particle UV starts at zero. An unconnected sampler pin has its own default.
const Compiler = preload("res://addons/angara_fx/compiler/effect_compiler.gd")
const Module = preload("res://addons/angara_fx/document/nb_module.gd")
const Pin = preload("res://addons/angara_fx/document/nb_input.gd")
const COORD := "Particles.StaticMeshLocation.SampledUV"
const LINK := {"kind":"reference", "name":COORD}
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, message: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", message)

func operation(label: String, inputs: Dictionary) -> Resource:
	var module := Module.new()
	module.module_name = label
	module.stable_id = label
	for key in inputs:
		var pin := Pin.new()
		pin.input_name = key
		pin.value = inputs[key]
		module.inputs.append(pin)
	return module

func sample(texture: Texture2D, uv: Variant, expected: Color, writer := false) -> void:
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var emitter: Resource = effect.emitters[0]
	var gpu := Pin.new()
	gpu.input_name = "SimTarget"
	gpu.value = "GPUComputeSim"
	emitter.settings.append(gpu)
	var spawn: Array = emitter.get_stage("ParticleSpawn").operations
	var update: Array = emitter.get_stage("ParticleUpdate").operations
	spawn.resize(1)
	update.clear()
	if writer:
		spawn.append(operation("StaticMeshLocation@1.1", {
			"MeshSamplingType":"Triangles", "TriangleSamplingMode":"Random", "PositionSampling":"Apply"}))
	var pins := {"Texture":texture, "MipLevel":0.0, "ApplySampledRGBAtoParticleColor":true,
		"SampledRGBAMask":[1.0,1.0,1.0,0.0]}
	if uv != null:
		pins["UV"] = uv
	update.append(operation("SampleTexture", pins))
	var compilation: Dictionary = Compiler.compile_effect(effect, {}, {"prefer_gpu_simulation":true})
	var plan: Dictionary = compilation.emitters[0]
	if uv is Dictionary and uv.name != COORD:
		check(not plan.runnable or not plan.get("gpu_program",{}).get("supported",false),
			"Unknown mesh fields must not compile as zero")
		return
	var backend := NBNativeGPUBackend.new()
	if not plan.runnable or plan.get("backend") != "gpu_compute" or not backend.initialize(plan.get("gpu_program",{})):
		check(false, "Compile the sampled UV reference %s %s" % [compilation.diagnostics,backend.error_message])
		return
	var attributes := {}
	if writer:
		attributes[COORD] = Vector2(0.875,0.875)
	var particles := [{"id":1,"position":Vector3.ZERO,"age":0.2,"velocity":Vector3.ZERO,
		"normalized_age":0.2,"lifetime":1.0,"color":Color(1,1,1,0.25),"attributes":attributes,"alive":true}]
	var ok := backend.run(particles,1.0/60,0.2,1.0,true,Transform3D.IDENTITY,{})
	var color: Color = particles[0].color
	check(ok and color.is_equal_approx(expected),
		"Texture sample %s with writer %s expected %s and returned %s" % [uv,writer,expected,color])

func run() -> void:
	var missing: Variant = NBNativeValues.evaluate(LINK,{},"UV")
	check(missing is Vector2 and missing == Vector2.ZERO, "Unwritten mesh UV starts at zero")
	var values := {}
	values[COORD] = Vector2(0.75,0.375)
	check(NBNativeValues.evaluate(LINK,values,"UV") == values[COORD], "A real sample precedes initialization")
	var image := Image.create(4,4,false,Image.FORMAT_RGBA8)
	image.fill(Color(0,1,0))
	image.set_pixel(0,0,Color.RED)
	image.set_pixel(3,3,Color.BLUE)
	var texture := ImageTexture.create_from_image(image)
	texture.set_meta("angara_fx_native_texture", {"srgb":false, "effective_sampler_filter":"ETextureSamplerFilter::Point",
		"descriptor_contract":{"address_x":"taclamp","address_y":"taclamp"}})
	sample(texture, LINK, Color(1,0,0,0.25))
	sample(texture, null, Color(0,1,0,0.25))
	sample(texture, LINK, Color(0,0,1,0.25), true)
	sample(texture, {"kind":"reference","name":COORD + "Unknown"}, Color.WHITE)
	print("Particle mesh UV references | checks ",checks," | failures ",failures)
	quit(1 if failures else 0)
