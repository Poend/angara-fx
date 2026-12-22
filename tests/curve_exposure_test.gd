extends SceneTree
## Validate textures exposed by Niagara data interfaces through actual renderer bindings.
const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const EffectInput = preload("res://addons/angara_fx/document/nb_input.gd")
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error("FAIL " + label)

func curve(first: float, last: float, method: String = "Linear") -> Dictionary:
	return {"keys": [
		{"time": 3.0, "value": first, "interpMode": "RCIM_" + method, "leaveTangent": 0.0},
		{"time": 5.0, "value": last, "interpMode": "RCIM_Linear", "arriveTangent": 0.0}]}

func site(parameter: String, child: String) -> Dictionary:
	return {"materialParameterName": parameter, "niagaraVariable": {"name": "Emitter." + parameter},
		"resolvedNiagaraVariable": {"name": "Shell." + parameter}, "niagaraChildVariable": {"name": child}}

func check_texel(texture: Texture2D, x: int, expected: Color, label: String) -> void:
	if not texture or texture.get_width() != 256 or texture.get_height() != 1:
		check(false, label + " requires a 256 by 1 texture")
		return
	var image := texture.get_image()
	check(image.get_format() == Image.FORMAT_RGBAH and not image.has_mipmaps(), label + " uses one RGBA16F level")
	var value := image.get_pixel(x, 0)
	var error := Vector4(value.r, value.g, value.b, value.a) - Vector4(expected.r, expected.g, expected.b, expected.a)
	check(error.length() < 0.0015, "%s expected %s, got %s" % [label, expected, value])

func run() -> void:
	var shader := Shader.new()
	shader.code = """shader_type spatial;
uniform sampler2D spectrum : repeat_disable, filter_linear;
uniform sampler2D density : repeat_disable, filter_linear;
void fragment() { ALBEDO = texture(spectrum, UV).rgb * texture(density, UV).r; }
"""
	var material := ShaderMaterial.new()
	material.shader = shader
	var defaults := Image.create(4, 1, false, Image.FORMAT_RGBAH)
	defaults.fill(Color(0.25,0.5,0.75,1))
	var fallback := ImageTexture.create_from_image(defaults)
	material.set_shader_parameter("spectrum", fallback)
	material.set_shader_parameter("density", fallback)
	material.set_meta("angara_fx_material_program", {"bindings": [
		{"kind":"texture", "parameter":"Spectrum", "uniform":"spectrum"},
		{"kind":"texture", "parameter":"Density", "uniform":"density"}]})
	var effect: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var renderer: Resource = effect.emitters[0].renderers[0]
	renderer.material = material
	var input := EffectInput.new()
	input.input_name = "MaterialParameters"
	input.value = JSON.stringify({"attributeBindings":[site("Spectrum", "Color Curve"), site("Density", "Coverage ramp")]})
	renderer.properties.append(input)
	var player := Player.new()
	player.autoplay = false
	player.effect = effect
	root.add_child(player)
	player.restart()
	player.advance(1.0/60.0)
	var em: Dictionary = player._emitters[0]
	var draw: Dictionary = em.renderers[0]
	var live: ShaderMaterial = draw.materials[0]
	var default_texture := live.get_shader_parameter("spectrum") as Texture2D
	check(is_instance_valid(default_texture) and default_texture.get_width() == 4, "Missing interface preserves the material texture")
	var rgba := {"RedCurve":curve(0.0, 1.0, "Cubic"), "GreenCurve":curve(0.25, 0.75, "Constant"),
		"BlueCurve":curve(1.0, 0.0), "AlphaCurve":{"keys": [], "defaultValue":0.625}, "bExposeCurve":true}
	var scalar := {"Curve":curve(0.0,0.125), "bExposeCurve":true, "ExposedName":"Coverage ramp"}
	var params: Dictionary = em.get("variables", {})
	params["Shell.Spectrum"] = JSON.stringify(rgba)
	params["Emitter.Density"] = scalar
	em["variables"] = params
	player.advance(1.0/60.0)
	var first := live.get_shader_parameter("spectrum") as Texture2D
	var initial := live.get_shader_parameter("density") as Texture2D
	check_texel(first, 85, Color(7.0/27.0, 0.25, 2.0/3.0, 0.625), "Nonunit time range, cubic and constant channels")
	check_texel(first, 255, Color(1,0.75,0,0.625), "Last key")
	check_texel(initial, 255, Color(0.125,1,1,1), "Named scalar child fills unused channels with one")
	player.advance(1.0/60.0)
	check(first == live.get_shader_parameter("spectrum"), "Unchanged curve reuses the exposed texture")
	scalar.Curve.keys[1].value = 0.625
	params["Shell.Spectrum"] = NBNativeCurves.prepare(rgba, "DI<ColorCurve>")
	player.advance(1.0/60.0)
	check_texel(live.get_shader_parameter("density"), 255, Color(0.625,1,1,1), "Mutating an existing key refreshes the binding")
	check_texel(live.get_shader_parameter("spectrum"), 85, Color(7.0/27.0,0.25,2.0/3.0,0.625), "Normalized interface retains cubic interpolation")
	# Exercise both sides of zero and both even halfway cases in FP16.
	var rounding := {"RedCurve":curve(1.0 + 0.75/1024.0, 1.0), "GreenCurve":curve(-1.0 - 0.75/1024.0, -1.0),
		"BlueCurve":curve(1.0 + 0.5/1024.0, 1.0), "AlphaCurve":curve(1.0 + 1.5/1024.0, 1.0), "bExposeCurve":true}
	params["Shell.Spectrum"] = rounding
	player.advance(1.0/60.0)
	var rounded := live.get_shader_parameter("spectrum") as Texture2D
	if rounded:
		var data := rounded.get_image().get_data()
		check(data.decode_u16(0) == 0x3c01 and data.decode_u16(2) == 0xbc01, "Exposed curve rounds both signs to nearest half")
		check(data.decode_u16(4) == 0x3c00 and data.decode_u16(6) == 0x3c02, "Halfway values round to even")
	else:
		check(false, "Missing exposed curve texture for half conversion")
	params.erase("Shell.Spectrum")
	player.advance(1.0/60.0)
	check(default_texture == live.get_shader_parameter("spectrum"), "Detaching the interface restores the authored material default")
	player.free()
	# Emitter assignments survive compilation even if the VM does not keep
	# their data interfaces in its scalar parameter store.
	var spawn: Resource
	for stage in effect.emitters[0].stages:
		if stage.stage_name == "EmitterSpawn":
			spawn = stage
	var operation := preload("res://addons/angara_fx/document/nb_module.gd").new()
	operation.stable_id = "curve_assignment"
	operation.module_name = "Emitter.Spectrum"
	operation.operation_kind = "assignment"
	operation.target_type = "DI<ColorCurve>"
	var definition := EffectInput.new()
	definition.input_name = "value"
	definition.value = JSON.stringify(rgba)
	operation.inputs.append(definition)
	spawn.operations.append(operation)
	effect.emit_changed()
	var assigned := Player.new()
	assigned.autoplay = false
	assigned.effect = effect
	root.add_child(assigned)
	assigned.restart()
	assigned.advance(1.0/60.0)
	var state: Dictionary = assigned._emitters[0]
	var bound: ShaderMaterial = state.renderers[0].materials[0]
	check_texel(bound.get_shader_parameter("spectrum"), 255, Color(1,0.75,0,0.625), "Authored emitter assignment")
	var override: Dictionary = rgba.duplicate(true)
	override.RedCurve.keys[1].value = 0.375
	var variables: Dictionary = state.get("variables", {})
	variables["Shell.Spectrum"] = override
	state["variables"] = variables
	assigned.advance(1.0/60.0)
	check_texel(bound.get_shader_parameter("spectrum"), 255, Color(0.375,0.75,0,0.625), "Resolved override precedes assignment")
	variables.erase("Shell.Spectrum")
	assigned.advance(1.0/60.0)
	check_texel(bound.get_shader_parameter("spectrum"), 255, Color(1,0.75,0,0.625), "Removing override restores the assignment")
	assigned.free()
	print("Exposed curve textures | checks %d | failures %d" % [checks, failures])
	quit(1 if failures else 0)
