extends SceneTree
## Dispatch the shipped incident-light kernel on a 40 cm cube using the runtime std140 layout.
const SIDE := 4
const CELLS := SIDE * SIDE * SIDE
var checks := 0
var failures := 0

func check(value: bool, text: String) -> void:
	checks += 1
	if not value:
		failures += 1
		printerr("FAIL ", text)

func binding(index: int, kind: int, resources: Array) -> RDUniform:
	var slot := RDUniform.new()
	slot.binding = index
	slot.uniform_type = kind
	for rid in resources:
		slot.add_id(rid)
	return slot

func texture(rd: RenderingDevice, volume: bool, output: bool = false) -> RID:
	var fmt := RDTextureFormat.new()
	fmt.width = SIDE
	fmt.height = SIDE
	fmt.depth = SIDE if volume else 1
	fmt.texture_type = RenderingDevice.TEXTURE_TYPE_3D if volume else RenderingDevice.TEXTURE_TYPE_2D
	fmt.format = RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT if output else RenderingDevice.DATA_FORMAT_R16_SFLOAT
	fmt.usage_bits = RenderingDevice.TEXTURE_USAGE_STORAGE_BIT | RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT if output else RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
	return rd.texture_create(fmt, RDTextureView.new())

func run(rd: RenderingDevice) -> void:
	var source := RDShaderSource.new()
	for kernel in NBNativeGPUBackend.builtin_kernel_sources():
		if "float march_scene_shadow(" in kernel:
			source.source_compute = kernel
			break
	check(not source.source_compute.is_empty(), "Shipped density-lighting shader")
	if source.source_compute.is_empty():
		return
	var spirv := rd.shader_compile_spirv_from_source(source)
	check(spirv.compile_error_compute.is_empty(), spirv.compile_error_compute)
	if not spirv.compile_error_compute.is_empty():
		return
	var shader := rd.shader_create_from_spirv(spirv)
	var pipeline := rd.compute_pipeline_create(shader)
	var sampler_state := RDSamplerState.new()
	sampler_state.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	sampler_state.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	var sampler := rd.sampler_create(sampler_state)
	var scalar := texture(rd, true)
	var occupancy := texture(rd, true)
	var projector := texture(rd, false)
	var output := texture(rd, true, true)
	var frame := PackedByteArray()
	frame.resize(141 * 16)
	for i in 3:
		frame.encode_float(8 * 16 + i * 4, 40.0)
		frame.encode_s32(21 * 16 + i * 4, SIDE)
		frame.encode_s32(23 * 16 + i * 4, SIDE)
	frame.encode_float(16 * 16 + 8, 1.0)
	frame.encode_float(16 * 16 + 12, 0.5)
	frame.encode_s32(23 * 16 + 12, 256)
	frame.encode_s32(111 * 16, 1)
	frame.encode_s32(111 * 16 + 4, -1)
	frame.encode_s32(111 * 16 + 8, 1)
	frame.encode_s32(111 * 16 + 12, 16384)
	frame.encode_float(112 * 16 + 12, 0.01)
	frame.encode_float(117 * 16 + 8, 1.0)
	frame.encode_float(121 * 16, 1.0)
	var buffer := rd.uniform_buffer_create(frame.size(), frame)
	var slots: Array[RDUniform] = [
		binding(0, RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, [sampler,scalar]),
		binding(1, RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, [sampler,occupancy]),
		binding(2, RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, [sampler,projector]),
		binding(3, RenderingDevice.UNIFORM_TYPE_IMAGE, [output]),
		binding(6, RenderingDevice.UNIFORM_TYPE_UNIFORM_BUFFER, [buffer])
	]
	var bindings := rd.uniform_set_create(slots, shader, 0)
	for mode in ["empty", "constant", "shifted", "shadow"]:
		var density := PackedByteArray()
		density.resize(CELLS * 2)
		for i in CELLS:
			density.encode_half(i * 2, 0.0 if mode == "empty" else 1.0)
		rd.texture_update(scalar, 0, density)
		# A half-width translation along local -Z shifts the grid by two X cells.
		for axis in 3:
			frame.encode_float(135 * 16 + axis * 4, 0.4)
			frame.encode_float((137 + axis) * 16 + axis * 4, 1.0)
		frame.encode_float(135 * 16 + 12, 1.0 if mode == "shifted" else 0.0)
		frame.encode_float(140 * 16 + 8, -0.5)
		frame.encode_float(121 * 16 + 12, 1.0 if mode == "shadow" else 0.0)
		rd.buffer_update(buffer, 0, frame.size(), frame)
		var list := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(list, pipeline)
		rd.compute_list_bind_uniform_set(list, bindings, 0)
		rd.compute_list_dispatch(list, 1, 1, 2)
		rd.compute_list_end()
		rd.submit()
		rd.sync()
		var pixels := rd.texture_get_data(output, 0)
		for i in CELLS:
			var x := i % SIDE
			var expected := 0.0 if mode == "empty" or (mode == "shifted" and x >= 2) else 1.0
			if mode == "shadow":
				# Each full voxel along +X adds 10 cm of optical path.
				expected = exp(-0.1 * (SIDE - 1 - x))
			var actual := pixels.decode_half(8 * i)
			check(abs(actual-expected) < 0.001, "%s cell %d expected %f got %f" % [mode,i,expected,actual])
	for resource in [bindings,buffer,output,projector,occupancy,scalar,sampler,pipeline,shader]:
		rd.free_rid(resource)

func _initialize() -> void:
	var rd := RenderingServer.create_local_rendering_device()
	if not rd:
		quit(1)
		return
	run(rd)
	rd.free()
	print("Volume cache %d/%d" % [checks-failures,checks])
	quit(int(failures > 0))
