extends SceneTree

# Supply a sealed Niagara volume .tres with renderer-selectable smoke and
# transform branches. The old FireOpacityGain ordinal becomes extinction.
func _initialize() -> void:
	var args := OS.get_cmdline_user_args()
	if args.size() != 1:
		quit(1)
		return
	var mat := load(args[0]) as ShaderMaterial
	var program: Dictionary = mat.get_meta("angara_fx_material_program")
	var values := {}
	var named := {}
	var volumes := {}
	for slot in program.bindings:
		var value = mat.get_shader_parameter(slot.uniform)
		values[slot.uniform] = value
		if slot.kind == "volume_texture":
			volumes[slot.source_path] = value
		elif slot.kind in ["scalar", "vector"]:
			named[slot.kind + ":" + slot.parameter] = value
	named["scalar:FireOpacityGain"] = 0.8125
	named["vector:Fire Color"] = Vector4(0.2, 0.4, 0.6, 1.0)
	named.erase("scalar:ConstantExtinction")
	named["vector:ConstantExtinction"] = Vector4.ONE
	var options := {
		"embedded": true, "values": values, "renderer_volumes": volumes,
		"renderer_named_parameters": named,
		"renderer_switches": {
			"Color To Emissive": false, "Multiply Color With Extinction": false,
			"Use Blackbody Curve": true, "Use Colored Fire": false, "Use Colored Smoke": true,
			"Use Density Curve": false, "Use Legacy Transform": false, "Use Scatter": false,
			"Use Scatter Mask": false, "Use Temperature Opacity Curve": false,
			"UseLegacyVolumeSample": false
		},
		"native_texture_formats": program.get("native_texture_formats", {})
	}
	var result: Dictionary = NBNativeMaterialCompiler.compile(program.graph, {}, options, {})
	if not result.diagnostics.is_empty():
		printerr(result.diagnostics)
		quit(2)
		return
	var found := {}
	for binding in result.parameter_bindings:
		if binding.parameter in ["FireOpacityGain", "Fire Color", "ConstantExtinction"]:
			found[binding.parameter] = result.uniforms[binding.uniform]
	print("Reordered volume parameters ", found)
	if found.get("FireOpacityGain") != 0.8125 or found.get("Fire Color") != named["vector:Fire Color"] or found.get("ConstantExtinction") != 0.0:
		quit(3)
		return
	quit(0)
