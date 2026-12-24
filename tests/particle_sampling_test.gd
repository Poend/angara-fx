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

func sample_mip(filter: String, expected: Color, rhi: String = "", level: float = 0.25, limit: int = 0) -> void:
	# Supply contrasting levels to distinguish nearest mip selection from a blend.
	var data := PackedByteArray([255,0,0,255, 0,255,0,255, 255,0,0,255, 0,255,0,255, 0,0,255,255])
	var texture := ImageTexture.create_from_image(Image.create_from_data(2,2,true,Image.FORMAT_RGBA8,data))
	var metadata := {"srgb":false, "effective_sampler_filter":filter, "descriptor_contract":{"filter":"tfdefault"}}
	if not rhi.is_empty():
		metadata.rhi = rhi
	if limit > 0:
		metadata.source_max_anisotropy = limit
	texture.set_meta("angara_fx_native_texture", metadata)
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var ops: Array = effect.emitters[0].get_stage("ParticleUpdate").operations
	ops.clear()
	ops.append(operation("sample","SampleTexture",{"Texture":texture,"MipLevel":level,"UV":[0.375,0.25],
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
		"%s %s limit %s level %s expected %s, got %s" % [rhi, filter, limit, level, expected, got])

func mask_case(level: float, low: float, high: float, override_texture: bool, expected: bool) -> void:
	var data := PackedByteArray([255,0,0,255, 255,0,0,255, 255,0,0,255, 255,0,0,255, 0,255,0,255])
	var texture := ImageTexture.create_from_image(Image.create_from_data(2,2,true,Image.FORMAT_RGBA8,data))
	var mask := operation("survive","DissolveMask",{
		"DissolveTexture":{"kind":"reference","name":"User.Pattern"},"UV":[0.5,0.5],
		"Alpha":0.75,"MipLevel":level,"innerEdge":low,"outerEdge":high})
	mask.set_meta("niagara_texture_input","User.Pattern")
	mask.set_meta("niagara_texture_parameter","User.Pattern")
	mask.set_meta("niagara_texture_resource",texture)
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var param := Pin.new()
	param.input_name = "User.Pattern"
	param.target_type = "DI<Texture>"
	param.value = '{"Texture":{"refPath":"/Example/Pattern.Pattern"}}'
	effect.user_parameters.append(param)
	var ops: Array = effect.emitters[0].get_stage("ParticleUpdate").operations
	ops.clear()
	ops.append(mask)
	var params := {}
	if override_texture:
		var black := Image.create(2,2,false,Image.FORMAT_RGBA8)
		black.fill(Color.BLACK)
		params["User.Pattern"] = ImageTexture.create_from_image(black)
	var compiled: Dictionary = Compiler.compile_effect(effect,params,{"prefer_gpu_simulation":true})
	var plan: Dictionary = compiled.emitters[0]
	var backend := NBNativeGPUBackend.new()
	if not plan.runnable or not backend.initialize(plan.gpu_program):
		check(false,"Compile GPU texture mask with a parameter binding. " + backend.error_message + str(compiled.diagnostics))
		return
	var group := [{"id":1,"position":Vector3.ZERO,"age":0.2,"velocity":Vector3.ZERO,
		"normalized_age":0.2,"lifetime":1.0,"color":Color.WHITE,"attributes":{},"alive":true}]
	var ok := backend.run(group,1.0/60,0.2,1.0,true,Transform3D.IDENTITY,params)
	check(ok and bool(group[0].alive)==expected,
		"GPU texture mask level %s edges (%s, %s) override %s" % [level,low,high,override_texture])

func check_birth_parameters() -> void:
	var image := Image.create(2,2,false,Image.FORMAT_RGBA8)
	image.fill(Color.WHITE)
	var texture := ImageTexture.create_from_image(image)
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var emitter: Resource = effect.emitters[0]
	var mode := Pin.new()
	mode.input_name = "InterpolatedSpawnMode"
	mode.value = "Interpolation"
	emitter.settings.push_front(mode)
	var alpha := Pin.new()
	alpha.input_name = "User.Progress"
	alpha.target_type = "float"
	alpha.value = 0.75
	effect.user_parameters.append(alpha)
	var phase: Array = emitter.get_stage("ParticleSpawn").operations
	phase.clear()
	emitter.get_stage("ParticleUpdate").operations.clear()
	phase.append(operation("threshold","DissolveMask",{"DissolveTexture":texture,"UV":[0.5,0.5],
		"Alpha":{"kind":"reference","name":"User.Progress"},"innerEdge":0.25,"outerEdge":0.75}))
	var compiled: Dictionary = Compiler.compile_effect(effect,{},{"prefer_gpu_simulation":true})
	var plan: Dictionary = compiled.emitters[0]
	var gpu := NBNativeGPUBackend.new()
	if not plan.runnable or not gpu.initialize(plan.gpu_program):
		check(false,"Compile interpolated threshold. " + gpu.error_message + str(compiled.diagnostics))
		return
	check(plan.gpu_program.get("interpolated_users",[]) == ["User.Progress"],"Keep only sampled spawn parameters")
	var births := []
	for t in [0.125,0.5,0.875]:
		births.append({"id":births.size()+1,"position":Vector3.ZERO,"age":0.0,"birth_time":t,
			"normalized_age":0.0,"lifetime":4.0,"color":Color.WHITE,"attributes":{},"alive":true,"gpu_needs_spawn":true})
	var first := births.duplicate(true)
	var ok := gpu.run(first,1.0,1.0,4.0,true,Transform3D.IDENTITY,{"User.Progress":0.75})
	check(ok and first[0].alive and first[1].alive and first[2].alive,"No artificial ramp on the first dispatch")
	ok = gpu.run(births,1.0,1.0,4.0,true,Transform3D.IDENTITY,{"User.Progress":1.0,"_NB.Previous.User.Progress":0.5})
	check(ok and not births[0].alive and births[1].alive and not births[2].alive,"Interpolate the threshold at each birth")

func run() -> void:
	check_birth_parameters()
	mask_case(0.0,0.25,0.75,false,true)
	mask_case(1.0,0.25,0.75,false,false)
	mask_case(0.0,0.5,0.75,false,false)
	mask_case(0.0,0.25,0.5,false,false)
	mask_case(0.0,0.25,0.75,true,false)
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
	# D3D12 uses the anisotropic sampler for both filter names. Compare
	# fractional levels to independent SampleLevel readbacks of two solid mips.
	for limit in [2,4,8,16]:
		var weight: float = {2:51.0/256, 4:38.0/256, 8:24.0/256, 16:24.0/256}[limit]
		var color := Color(0.75,0.25,0).lerp(Color.BLUE, weight)
		sample_mip("ETextureSamplerFilter::AnisotropicPoint", color, "D3D12", 0.3, limit)
		sample_mip("AnisotropicLinear", color, "D3D12", 0.3, limit)
	sample_mip("AnisotropicPoint", Color(0.75,0.25,0), "D3D12", 0.25, 8)
	sample_mip("AnisotropicPoint", Color(0.375,0.125,0.5), "D3D12", 0.5, 8)
	sample_mip("AnisotropicPoint", Color.BLUE, "D3D12", 0.75, 8)
	sample_mip("AnisotropicPoint", Color(0.5625,0.1875,0.25), "D3D12", 0.25, 1)
	sample_mip("AnisotropicPoint", Color(0.75,0.25,0), "D3D12", 0.3)
	sample_mip("AnisotropicPoint", Color(0.75,0.25,0), "Vulkan", 0.3, 8)
	sample_mip("Bilinear", Color(0.75,0.25,0), "D3D12", 0.25, 8)
	sample_mip("Point", Color.RED, "D3D12", 0.25, 8)
	sample_mip("ETextureSamplerFilter::Bilinear", Color(0.75,0.25,0))
	sample_mip("ETextureSamplerFilter::Trilinear", Color(0.5625,0.1875,0.25))
	print("Particle sampling | checks ",checks," | failures ",failures)
	quit(1 if failures else 0)
