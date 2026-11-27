extends SceneTree
## Build or verify the fixed Vulkan kernel cache offline. Needs a Vulkan RenderingDevice
## and the built angara_fx_native library.
##   godot --rendering-driver vulkan --script res://tools/build_builtin_compute.gd
##   godot --rendering-driver vulkan --script res://tools/build_builtin_compute.gd -- --check
const OUTPUT := "res://addons/angara_fx/native/builtin_compute.res"

func _initialize() -> void:
	var check_only := "--check" in OS.get_cmdline_user_args()
	var rd := RenderingServer.get_rendering_device()
	if rd == null or RenderingServer.get_current_rendering_driver_name() != "vulkan":
		push_error("A Vulkan rendering device is required.")
		quit(1)
		return
	var sources: PackedStringArray = NBNativeGPUBackend.builtin_kernel_sources()
	if check_only:
		var library := ResourceLoader.load(OUTPUT, "", ResourceLoader.CACHE_MODE_IGNORE) if ResourceLoader.exists(OUTPUT) else null
		if library == null:
			push_error("Missing kernel cache %s" % OUTPUT)
			quit(1)
			return
		var cached: Dictionary = library.get_meta("spirv", {})
		var missing := 0
		for text in sources:
			if not cached.has(text.sha256_text()) or (cached[text.sha256_text()] as PackedByteArray).is_empty():
				missing += 1
		print("Kernel cache: %d sources, %d cached entries, %d missing" % [sources.size(), cached.size(), missing])
		quit(1 if missing > 0 else 0)
		return
	var bytecode := {}
	for text in sources:
		var source := RDShaderSource.new()
		source.source_compute = text
		var spirv := rd.shader_compile_spirv_from_source(source, false)
		if not spirv.compile_error_compute.is_empty():
			push_error(spirv.compile_error_compute)
			quit(1)
			return
		bytecode[text.sha256_text()] = spirv.bytecode_compute
	var library := Resource.new()
	library.set_meta("spirv", bytecode)
	print("Vulkan kernels ", bytecode.size(), " -> ", OUTPUT)
	quit(1 if ResourceSaver.save(library, OUTPUT, ResourceSaver.FLAG_COMPRESS) != OK else 0)
