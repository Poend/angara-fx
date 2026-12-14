extends SceneTree

# Exercise the shipped divergence kernel, including the packed checkerboard
# address and the full-precision fallback for non-half-representable wall flux.
func _initialize() -> void:
	var rd := RenderingServer.create_local_rendering_device()
	if not rd:
		quit(1)
		return
	var src := RDShaderSource.new()
	for code in NBNativeGPUBackend.builtin_kernel_sources():
		if "#define PACK_DIVERGENCE" in code and "uimage3D rhs_out" in code and "binding=1,r32f)" in code:
			src.source_compute = code
			break
	if src.source_compute.is_empty():
		quit(2)
		return
	var spirv := rd.shader_compile_spirv_from_source(src)
	if not spirv.compile_error_compute.is_empty():
		printerr(spirv.compile_error_compute)
		quit(3)
		return
	var shader := rd.shader_create_from_spirv(spirv)
	var pipeline := rd.compute_pipeline_create(shader)
	var resources: Array[RID] = []
	var uniforms: Array[RDUniform] = []
	var ubo := PackedByteArray()
	ubo.resize(4096)
	ubo.encode_float(0, 1.0)
	ubo.encode_float(4, 1.0)
	ubo.encode_float(52, 0.9)
	for i in 3:
		ubo.encode_s32(22 * 16 + i * 4, 8)
	ubo.encode_float(52 * 16 + 12, 1.0)
	for i in 4:
		var u := RDUniform.new()
		if i < 3:
			var fmt := RDTextureFormat.new()
			fmt.width = 8
			fmt.height = 8
			fmt.depth = 8
			fmt.texture_type = RenderingDevice.TEXTURE_TYPE_3D
			fmt.format = [RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT, RenderingDevice.DATA_FORMAT_R32_SFLOAT, RenderingDevice.DATA_FORMAT_R32_UINT][i]
			fmt.usage_bits = RenderingDevice.TEXTURE_USAGE_STORAGE_BIT | RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT | RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
			resources.append(rd.texture_create(fmt, RDTextureView.new()))
			u.uniform_type = RenderingDevice.UNIFORM_TYPE_IMAGE
			u.binding = i
		else:
			resources.append(rd.uniform_buffer_create(ubo.size(), ubo))
			u.uniform_type = RenderingDevice.UNIFORM_TYPE_UNIFORM_BUFFER
			u.binding = 6
		u.add_id(resources[i])
		uniforms.append(u)
	var bindings := rd.uniform_set_create(uniforms, shader, 0)
	var failures := 0
	var count := 0
	for axis in 3:
		for face in [-1, 1]:
			for speed in [0.0, 2.0, -2.0, 1.0009765625]:
				var v := PackedByteArray()
				v.resize(512 * 8)
				for i in 512:
					v.encode_half(i * 8 + 6, 2.0)
				v.encode_half(146 * 8 + 6, 0.0)
				var wall: int = 146 + face * [1, 8, 64][axis]
				v.encode_half(wall * 8 + 6, 1.0)
				v.encode_half(wall * 8 + axis * 2, speed)
				rd.texture_update(resources[0], 0, v)
				var list := rd.compute_list_begin()
				rd.compute_list_bind_compute_pipeline(list, pipeline)
				rd.compute_list_bind_uniform_set(list, bindings, 0)
				rd.compute_list_dispatch(list, 1, 2, 4)
				rd.compute_list_end()
				rd.submit()
				rd.sync()
				var pressure := rd.texture_get_data(resources[1], 0).decode_float(145 * 4)
				var rhs := rd.texture_get_data(resources[2], 0)
				var word := rhs.decode_u32(145 * 4)
				var compact := (word & 0xfff80000) == 0x7fc00000
				var div := rhs.decode_half(145 * 4) if compact else rhs.decode_float(145 * 4)
				var expected: float = face * speed * 1.5
				if not is_finite(pressure) or div != expected or abs(pressure + expected * 1.9 / 5) > 0.000001 or (compact and ((word >> 16) & 7) != 5) or compact != (abs(speed) != 1.0009765625):
					failures += 1
					printerr(axis, " ", face, " ", speed, " ", pressure, " ", div)
				count += 1
	rd.free_rid(bindings)
	for rid in resources:
		rd.free_rid(rid)
	rd.free_rid(pipeline)
	rd.free_rid(shader)
	rd.free()
	print("Moving wall GPU cases ", count, " failures ", failures)
	quit(0 if failures == 0 else 4)
