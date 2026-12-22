extends SceneTree
## Exercise both Gas3D scatter kernels with a linked color that differs from
## particle tint, an RGBA-only writer, and a missing GPU attribute.
const SIDE := 8
const CELLS := SIDE * SIDE * SIDE
const COLOR_BASE := 5 * CELLS
const GPU_STRIDE := 52
const COLORS := [Vector4(1.0, 0.25, 0.75, 0.0625), Vector4(0.25, 1.0, 0.5, 0.5)]
var checks := 0
var failures := 0

func check(condition: bool, label: String) -> void:
	checks += 1
	if not condition:
		failures += 1
		printerr("FAIL ", label)

func binding(index: int, rid: RID, uniform := false) -> RDUniform:
	var item := RDUniform.new()
	item.binding = index
	item.uniform_type = RenderingDevice.UNIFORM_TYPE_UNIFORM_BUFFER if uniform else RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
	item.add_id(rid)
	return item

func run_case(rd: RenderingDevice, gpu: bool, slot: int) -> void:
	var label := ("gpu" if gpu else "cpu") + " slot %d" % slot
	var stride := GPU_STRIDE if gpu else 4
	var particles := PackedByteArray()
	particles.resize(2 * stride * 16)
	for n in 2:
		var address := n * stride * 16
		for axis in 3:
			particles.encode_float(address + 4 * axis, 5.5 if n else 2.5)
		if gpu:
			particles.encode_float(address + 48 * 16, 1.0)
			particles.encode_float(address + 49 * 16, 0.0 if n else 0.25)
			particles.encode_float(address + 50 * 16, 0.0 if n else 0.5)
		else:
			particles.encode_float(address + 12, 1.0)
			particles.encode_float(address + 28, 0.0 if n else 0.25)
			particles.encode_float(address + 32, 0.0 if n else 0.5)
			particles.encode_float(address + 36, 0.125)
		for lane in 4:
			particles.encode_float(address + (stride - 1) * 16 + lane * 4, COLORS[n][lane])
	# Gas3DFrameUBO and the three raster regions use the runtime std140 layout.
	var data := PackedByteArray()
	data.resize(141 * 16) # Includes six vec4s for the scene-bound lighting cache.
	data.encode_float(4, 1.0)
	data.encode_float(8, 1.0)
	data.encode_float(18 * 16 + 8, 2.0)
	data.encode_float(20 * 16 + 12, -1.0)
	data.encode_float(52 * 16 + 12, -1.0)
	for i in 3:
		data.encode_float((4 + i) * 16 + i * 4, 1.0)
		data.encode_float(8 * 16 + i * 4, float(SIDE))
		data.encode_float(19 * 16 + i * 4, 1.0)
		data.encode_s32(21 * 16 + i * 4, SIDE)
		data.encode_s32(22 * 16 + i * 4, SIDE)
		data.encode_float(55 * 16 + i * 4, 1.0 / SIDE)
	for i in 4:
		data.encode_s32(54 * 16 + i * 4, [GPU_STRIDE, 48, 49, 50][i])
	data.encode_s32(60 * 16, slot)
	data.encode_s32(60 * 16 + 4, COLOR_BASE)
	data.encode_float(60 * 16 + 12, 1.0)
	var empty := PackedByteArray()
	empty.resize(CELLS * 8 * 4)
	var raster := rd.storage_buffer_create(empty.size(), empty)
	var ubo := rd.uniform_buffer_create(data.size(), data)
	var source := rd.storage_buffer_create(particles.size(), particles)
	var state := rd.storage_buffer_create(16, PackedInt32Array([2, 0, 2, GPU_STRIDE]).to_byte_array())
	for publish in [false, true]:
		var shader_source := RDShaderSource.new()
		var target := "readonly buffer SrcParticles" if gpu else "readonly buffer Parts"
		for kernel in NBNativeGPUBackend.builtin_kernel_sources():
			if not kernel.contains("void splat_source(") or not kernel.contains(target):
				continue
			if kernel.contains("const bool publish_source = true;") != publish:
				continue
			if not publish and not kernel.contains("#define HAS_COLOR"):
				continue
			shader_source.source_compute = kernel
			break
		check(not shader_source.source_compute.is_empty(), label + " shipped kernel")
		if shader_source.source_compute.is_empty():
			break
		var spirv := rd.shader_compile_spirv_from_source(shader_source)
		check(spirv.compile_error_compute.is_empty(), label + " " + spirv.compile_error_compute)
		if not spirv.compile_error_compute.is_empty():
			break
		var shader := rd.shader_create_from_spirv(spirv)
		var pipeline := rd.compute_pipeline_create(shader)
		var common := rd.uniform_set_create([binding(0, raster), binding(6, ubo, true)], shader, 0)
		var inputs: Array[RDUniform] = [binding(0, source)]
		if gpu:
			inputs.append(binding(1, state))
		var upstream := rd.uniform_set_create(inputs, shader, 1)
		var list := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(list, pipeline)
		rd.compute_list_bind_uniform_set(list, common, 0)
		rd.compute_list_bind_uniform_set(list, upstream, 1)
		rd.compute_list_dispatch(list, 1, 1, 1)
		rd.compute_list_end()
		rd.submit()
		rd.sync()
		for rid in [upstream, common, pipeline, shader]:
			rd.free_rid(rid)
	var output := rd.buffer_get_data(raster)
	for n in 2:
		var center := 365 if n else 146
		var address := center * 4
		check(output.decode_half(address) == (0.0 if n else 0.25) and output.decode_half(address + 2) == (0.0 if n else 0.5), label + " RG")
		var expected := Vector4.ONE if gpu and slot == 0 else Vector4(COLORS[n])
		var owned := 0
		var valid := 0
		for cell in CELLS:
			var offset := (COLOR_BASE + 3 * cell) * 4
			if output.decode_s32(offset) != n + 1:
				continue
			owned += 1
			var actual := Vector4(output.decode_half(offset+4), output.decode_half(offset+6), output.decode_half(offset+8), output.decode_half(offset+10))
			if expected == actual and abs(cell-center) in [0, 1, SIDE, SIDE * SIDE]:
				valid += 1
		check(owned == (0 if slot < 0 else 7) and valid == owned, "%s particle %d valid colors %d/%d" % [label,n,valid,owned])
	for rid in [state, source, ubo, raster]:
		rd.free_rid(rid)

func _initialize() -> void:
	var rd := RenderingServer.create_local_rendering_device()
	if not rd:
		quit(1)
		return
	run_case(rd, false, 0)
	run_case(rd, true, 51)
	run_case(rd, true, 0)
	run_case(rd, false, -1)
	rd.free()
	print("Paired gas colors %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
