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

func sample_mip(filter: String, expected: Color) -> void:
	# Supply contrasting levels to distinguish nearest mip selection from a blend.
	var data := PackedByteArray([255,0,0,255, 0,255,0,255, 255,0,0,255, 0,255,0,255, 0,0,255,255])
	var texture := ImageTexture.create_from_image(Image.create_from_data(2,2,true,Image.FORMAT_RGBA8,data))
	texture.set_meta("angara_fx_native_texture", {"srgb":false, "effective_sampler_filter":filter,
		"descriptor_contract":{"filter":"tfdefault"}})
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var ops: Array = effect.emitters[0].get_stage("ParticleUpdate").operations
	ops.clear()
	ops.append(operation("sample","SampleTexture",{"Texture":texture,"MipLevel":0.25,"UV":[0.375,0.25],
		"ApplySampledRGBAtoParticleColor":true}))
	var plan: Dictionary = Compiler.compile_effect(effect,{},{"prefer_gpu_simulation":true}).emitters[0]
	var backend := NBNativeGPUBackend.new()
	if not backend.initialize(plan.gpu_program):
		check(false, "Failed to initialize %s sampler. %s" % [filter, backend.error_message])
		return
	var group := [{"id":1,"position":Vector3.ZERO,"age":0.2,"velocity":Vector3.ZERO,
		"normalized_age":0.2,"lifetime":1.0,"color":Color.WHITE,"attributes":{},"alive":true}]
	var ok := backend.run(group, 1.0/60, 0.2, 1.0, true, Transform3D.IDENTITY, {})
	var got: Color = group[0].color
	check(ok and Vector3(got.r, got.g, got.b).distance_to(Vector3(expected.r, expected.g, expected.b)) < 0.005,
		"%s sampler expected %s, got %s" % [filter, expected, got])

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
	sample_mip("ETextureSamplerFilter::Point", Color.RED)
	sample_mip("ETextureSamplerFilter::AnisotropicPoint", Color(0.75,0.25,0))
	sample_mip("ETextureSamplerFilter::Bilinear", Color(0.75,0.25,0))
	sample_mip("ETextureSamplerFilter::Trilinear", Color(0.5625,0.1875,0.25))
	print("Particle sampling | checks ",checks," | failures ",failures)
	quit(1 if failures else 0)
