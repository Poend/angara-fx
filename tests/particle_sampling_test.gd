extends SceneTree
## Exercise real-time curl evaluation and texture view selection independently of material shading.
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

func operation(key: String, label: String, inputs: Dictionary) -> Resource:
	var op := Module.new()
	op.module_name = label
	op.stable_id = key
	for name in inputs:
		var pin := Pin.new()
		pin.input_name = name
		pin.value = inputs[name]
		op.inputs.append(pin)
	return op

func run() -> void:
	var origin := NBNativeCurlNoise.evaluated_curl(Vector3.ZERO)
	# At a tie the skewed cell and the (-1,-1,-1)/6 corner both contribute.
	check(origin.is_equal_approx(Vector3(-0.88204143,0.42938087,-0.19399738)), "Lattice derivative and sign")
	var probe := Vector3(-1.125, 4.125, 0.25)
	var flow := NBNativeCurlNoise.evaluated_curl(probe)
	check(flow.is_finite() and flow.length() <= 1.00001 and flow.length() > 0.0, "Bounded signed lattice")
	check(flow.distance_to(NBNativeCurlNoise.evaluated_curl(probe + Vector3.RIGHT * 0.00001)) < 0.001,
		"Continuous flow between nearby positions")
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var ops: Array = effect.emitters[0].get_stage("ParticleUpdate").operations
	var settings := {"NoiseQuality/Cost":"Evaluated", "CurlNoise":'{"Seed":0}', "PanNoise":true}
	ops.insert(0, operation("flow_a","V2/CurlNoiseForce@1.2",settings))
	settings.CurlNoise = '{"Seed":-7}'
	ops.insert(1, operation("flow_b","V2/CurlNoiseForce@1.2",settings))
	var image := Image.create(8,8,true,Image.FORMAT_RGBA8)
	image.fill(Color(0.25,0.5,0.75))
	image.generate_mipmaps()
	var texture := ImageTexture.create_from_image(image)
	texture.set_meta("angara_fx_native_texture", {"srgb":true,
		"descriptor_contract":{"address_x":"tawrap","address_y":"taclamp"}})
	var sample := operation("sample","SampleTexture",{"Texture":texture,"MipLevel":1.5,"UV":[0.25,0.125]})
	ops.insert(2, sample)
	var plan: Dictionary = Compiler.compile_effect(effect,{},{"prefer_gpu_simulation":true}).emitters[0]
	var program: Dictionary = plan.get("gpu_program",{})
	var code: String = program.get("source","")
	check(plan.runnable and program.get("supported",false), "Compile combined sampling program")
	check(code.count("vec3 nb_evaluated_curl(") == 1 and code.count("nb_curl_sample=nb_evaluated_curl(") == 2,
		"Share one derivative helper across separate curl calls")
	var samplers: Array = program.get("vector_fields",[])
	var images := samplers.filter(func(field): return field.has("mip_parameter"))
	check(images.size() == 1 and images[0].resource == texture, "Bind the image independently of cached fields")
	check(images.size() == 1 and images[0].tiling == Vector3i(1,0,0), "Resolve per-axis wrap settings")
	check(samplers.size() == 2 and "nb_sample_vector_field(" in code, "Preserve the original baked flow")
	check("textureLod(nb_tex_" in code and ".x+max(0.0,1.5)" in code,
		"Resolve authored mip relative to current residency")
	print("Particle sampling | checks ",checks," | failures ",failures)
	quit(1 if failures else 0)
