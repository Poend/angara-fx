@tool
extends RefCounted
## Translate Grid3D FLIP Liquid graphs into a 1-particle unit-cube raymarch carrier
## paired with NBNativeFLIPFluid GPU simulation, optional secondary whitewater emitter,
## and Single Layer Water Surface SDF rendering without template-name hardcoding.
const Effect = preload("../document/nb_effect.gd")
const Emitter = preload("../document/nb_emitter.gd")
const Stage = preload("../document/nb_stage.gd")
const Module = preload("../document/nb_module.gd")
const InputValue = preload("../document/nb_input.gd")
const Renderer = preload("../document/nb_renderer.gd")
const MeshEntry = preload("../document/nb_mesh_entry.gd")
const WaterSurfaceMaterial = preload("../materials/grid3d_water_surface.tres")

static func _pin(key: String, value: Variant, type: String = "") -> Resource:
	var pin := InputValue.new()
	pin.input_name = key
	pin.value = value
	pin.target_type = type
	return pin

static func _call(key: String, values: Dictionary) -> Resource:
	var op := Module.new()
	op.module_name = key
	op.stable_id = key
	for k in values:
		op.inputs.append(_pin(k, values[k]))
	return op

static func _stage(key: String, ops: Array) -> Resource:
	var st := Stage.new()
	st.stage_name = key
	st.operations.assign(ops)
	return st

static func _vec3(v: Variant, fallback: Vector3) -> Vector3:
	if v is Vector3:
		return v
	if v is Vector4:
		return Vector3(v.x, v.y, v.z)
	if v is Color:
		return Vector3(v.r, v.g, v.b)
	if v is Array and v.size() >= 3:
		return Vector3(float(v[0]), float(v[1]), float(v[2]))
	return fallback

static func _vec4(v: Variant, fallback: Vector4) -> Vector4:
	if v is Vector4:
		return v
	if v is Color:
		return Vector4(v.r, v.g, v.b, v.a)
	if v is Array and v.size() >= 4:
		return Vector4(float(v[0]), float(v[1]), float(v[2]), float(v[3]))
	if v is Array and v.size() == 3:
		return Vector4(float(v[0]), float(v[1]), float(v[2]), fallback.w)
	return fallback

static func _num(v: Variant, fallback: float) -> float:
	if v is float or v is int:
		return float(v)
	return fallback

static func _bool_val(v: Variant, fallback: bool) -> bool:
	if v is bool:
		return v
	if v is int or v is float:
		return float(v) != 0.0
	return fallback

static func _enum_name(v: Variant) -> String:
	if v is Dictionary:
		var d := v as Dictionary
		if d.has("name"):
			return str(d["name"])
		if d.has("value"):
			return str(d["value"])
	return str(v)

static func _arg_val(args: Array, arg_name: String, params: Dictionary, fallback: Variant = null) -> Variant:
	for a in args:
		if a is Dictionary and str(a.get("name", "")) == arg_name:
			return _resolve_value(a.get("value"), params, fallback)
	return fallback

static func _resolve_value(val: Variant, params: Dictionary, fallback: Variant) -> Variant:
	if val is Dictionary:
		var kind := str(val.get("kind", ""))
		if kind == "reference":
			var rname := str(val.get("name", ""))
			if params.has(rname):
				return params[rname]
			var user_key := "User." + rname.trim_prefix("User.")
			if rname.begins_with("User.") and params.has(user_key):
				return params[user_key]
			if rname == "Engine.Owner.Scale":
				return params.get("Engine.Owner.Scale", Vector3.ONE)
			if val.has("local_value") and val.get("local_value") != null:
				return val.get("local_value")
		elif kind == "call":
			var cname := str(val.get("name", ""))
			var args: Array = val.get("arguments", [])
			if cname == "UniformRangedFloat" or cname == "RandomRangeFloat":
				var mn := _num(_arg_val(args, "Minimum", params, 0.0), 0.0)
				var mx := _num(_arg_val(args, "Maximum", params, mn), mn)
				return 0.5 * (mn + mx)
			if cname == "Multiply_Float" or cname == "Multiply_FloatByInt":
				var prod := 1.0
				var ok := false
				for a in args:
					if a is Dictionary:
						var av: Variant = _resolve_value(a.get("value"), params, null)
						if av is float or av is int:
							prod *= float(av)
							ok = true
				if ok:
					return prod
			if cname == "Divide_Float":
				var na := _num(_arg_val(args, "A", params, 0.0), 0.0)
				var nb := _num(_arg_val(args, "B", params, 1.0), 1.0)
				return na / nb if absf(nb) > 1e-8 else fallback
			if cname == "Add_Float":
				return _num(_arg_val(args, "A", params, 0.0), 0.0) + _num(_arg_val(args, "B", params, 0.0), 0.0)
			if cname == "Subtract_Float":
				return _num(_arg_val(args, "A", params, 0.0), 0.0) - _num(_arg_val(args, "B", params, 0.0), 0.0)
			if cname == "ConvertIntToFloat" and not args.is_empty():
				var av: Variant = _resolve_value(args[0].get("value"), params, fallback)
				return _num(av, _num(fallback, 0.0))
			if cname == "InvertBool" and not args.is_empty():
				var bv: Variant = _resolve_value(args[0].get("value"), params, false)
				return not _bool_val(bv, false)
			if cname == "VectorFromFloat" and not args.is_empty():
				var fv := _num(_resolve_value(args[0].get("value"), params, 0.0), 0.0)
				return Vector3(fv, fv, fv)
			if cname == "MakeVector":
				return Vector3(
					_num(_arg_val(args, "X", params, 0.0), 0.0),
					_num(_arg_val(args, "Y", params, 0.0), 0.0),
					_num(_arg_val(args, "Z", params, 0.0), 0.0)
				)
			if cname == "Multiply_Vector":
				var va := _vec3(_arg_val(args, "A", params, Vector3.ONE), Vector3.ONE)
				var vb := _vec3(_arg_val(args, "B", params, Vector3.ONE), Vector3.ONE)
				return va * vb
			if cname == "Multiply_VectorByFloat":
				var va := _vec3(_arg_val(args, "Vector", params, _arg_val(args, "A", params, Vector3.ZERO)), Vector3.ZERO)
				var fb := _num(_arg_val(args, "ScaleFactor", params, _arg_val(args, "B", params, 1.0)), 1.0)
				return va * fb
			if cname == "Add_Vector" or cname == "AddVectorToPosition":
				var va := _vec3(_arg_val(args, "A", params, Vector3.ZERO), Vector3.ZERO)
				var vb := _vec3(_arg_val(args, "B", params, Vector3.ZERO), Vector3.ZERO)
				return va + vb
	elif val != null:
		return val
	return fallback

static func _get_op_input_ci(op: Resource, keys: Array, fallback: Variant = null) -> Variant:
	if op == null:
		return fallback
	for k in keys:
		var v: Variant = op.get_input(str(k), null)
		if v != null:
			return v
	for pin in op.inputs:
		if pin == null:
			continue
		var pname := str(pin.input_name).to_lower()
		for k in keys:
			if pname == str(k).to_lower():
				return pin.value
	return fallback

static func is_flip_emitter(emitter: Resource) -> bool:
	for st in emitter.stages:
		for op in st.operations:
			if op.enabled and str(op.module_name).contains("Grid3D_FLIP_FLUID_CONTROLS"):
				return true
	return false

static func _is_secondary_flip_emitter(emitter: Resource) -> bool:
	for st in emitter.stages:
		for op in st.operations:
			if not op.enabled:
				continue
			var mn := str(op.module_name)
			if mn.contains("Grid3D_Secondary") or mn.contains("Secondary_Emitter") or mn.contains("Flip_Secondary") or mn.contains("EmitFromVorticity"):
				return true
		if str(st.stage_name).contains("Secondary"):
			return true
	var nm := str(emitter.display_name).to_lower()
	return nm.contains("flip_secondary") or nm.contains("secondary_emitter")

static func _extract_secondary_config(emitter: Resource, params: Dictionary) -> Dictionary:
	var cfg := {
		"enabled": bool(emitter.enabled),
		"emitter_name": str(emitter.display_name),
		"emit_from_vorticity": true,
		"min_vorticity": 5.0,
		"max_vorticity": 20.0,
		"vorticity_emission_mult": 1.0,
		"emit_from_velocity": false,
		"min_velocity": 1.5,
		"max_velocity": 6.0,
		"velocity_emission_mult": 0.0,
		"emission_mult": 1.0,
		"sdf_min_cm": -15.0,
		"sdf_max_cm": 8.0,
		"fluid_velocity_fraction": 1.0,
		"velocity_mult": 1.0,
		"random_position_m": 0.02,
		"random_velocity_m": 0.25,
		"max_speed_m": 10.0,
		"foam_thickness": 1.0,
		"spray_aging_rate": 1.0,
		"foam_aging_rate": 1.0,
		"bubble_aging_rate": 1.0,
		"bubble_buoyancy": Vector3(0.0, 9.8, 0.0),
		"life_min": 2.0,
		"life_max": 3.0,
		"sprite_size_m": 0.032,
		"one_way_state_change": false,
		"max_per_frame": 512,
		"max_secondary_particles": 16384,
		"spray_color": Vector3(0.90, 0.96, 1.0),
		"foam_color": Vector3(0.86, 0.94, 0.98),
		"foam_brightness": 1.0,
		"spray_brightness": 1.0,
		"bubbles_brightness": 0.35,
	}
	for st in emitter.stages:
		for op in st.operations:
			if not op.enabled:
				continue
			var mn := str(op.module_name)
			var in_name := mn.trim_prefix("Emitter.")
			if op.operation_kind == "assignment":
				var av: Variant = _resolve_value(_get_op_input_ci(op, ["value", "Value"]), params, null)
				if in_name == "EmitFromVorticity" and av != null:
					cfg["emit_from_vorticity"] = _bool_val(av, true)
				elif in_name == "MinEmitVorticity" and av != null:
					cfg["min_vorticity"] = maxf(0.1, _num(av, 5.0))
				elif in_name == "MaxEmitVorticity" and av != null:
					cfg["max_vorticity"] = maxf(0.5, _num(av, 20.0))
				elif in_name == "FoamAgingRate" and av != null:
					cfg["foam_aging_rate"] = maxf(0.05, _num(av, 0.65))
				elif in_name == "SprayAgingRate" and av != null:
					cfg["spray_aging_rate"] = maxf(0.05, _num(av, 1.0))
				elif in_name == "BubbleAgingRate" and av != null:
					cfg["bubble_aging_rate"] = maxf(0.05, _num(av, 0.85))
				elif in_name == "MaxSecondaryParticlesPerFrame" and av != null:
					var mpf := clampi(int(_num(av, 512.0)), 16, 4096)
					cfg["max_per_frame"] = mpf
					cfg["max_secondary_particles"] = clampi(mpf * 32, 4096, 65536)
			for key_pair in [
				["EmitFromVorticity", "emit_from_vorticity", "bool"],
				["MinEmitVorticity", "min_vorticity", "float"],
				["MaxEmitVorticity", "max_vorticity", "float"],
				["MinVorticity", "min_vorticity", "float"],
				["MaxVorticity", "max_vorticity", "float"],
				["VorticityEmissionMult", "vorticity_emission_mult", "float"],
				["EmitFromVelocity", "emit_from_velocity", "bool"],
				["MinEmitVelocityMagnitude", "min_velocity", "cm_to_m"],
				["MaxEmitVelocityMagnitude", "max_velocity", "cm_to_m"],
				["VelocityEmissionMult", "velocity_emission_mult", "float"],
				["EmissionMult", "emission_mult", "float"],
				["SDFMinValue", "sdf_min_cm", "float"],
				["SDFMaxValue", "sdf_max_cm", "float"],
				["FluidVelocityFraction", "fluid_velocity_fraction", "float"],
				["VelocityMult", "velocity_mult", "float"],
				["RandomPosition", "random_position_m", "cm_to_m"],
				["RandomVelocityMagnitude", "random_velocity_m", "cm_to_m"],
				["MaxSpeed", "max_speed_m", "cm_to_m"],
				["FoamThickness", "foam_thickness", "float"],
				["FoamAgingRate", "foam_aging_rate", "float"],
				["SprayAgingRate", "spray_aging_rate", "float"],
				["BubbleAgingRate", "bubble_aging_rate", "float"],
				["OneWayStateChange", "one_way_state_change", "bool"],
			]:
				var pv: Variant = _get_op_input_ci(op, [key_pair[0]])
				if pv != null:
					var rv: Variant = _resolve_value(pv, params, null)
					if rv != null:
						var kind: String = key_pair[2]
						if kind == "bool":
							cfg[key_pair[1]] = _bool_val(rv, bool(cfg[key_pair[1]]))
						elif kind == "cm_to_m":
							var mv := _num(rv, float(cfg[key_pair[1]]) * 100.0) * 0.01
							if mv > 0.0 or key_pair[1] in ["random_position_m", "random_velocity_m"]:
								cfg[key_pair[1]] = mv
						else:
							cfg[key_pair[1]] = _num(rv, float(cfg[key_pair[1]]))
			var buoy_v: Variant = _get_op_input_ci(op, ["BubbleBounancy", "BubbleBuoyancy"])
			if buoy_v != null:
				var b_ue := _vec3(_resolve_value(buoy_v, params, [0.0, 0.0, 980.0]), Vector3(0.0, 0.0, 980.0))
				cfg["bubble_buoyancy"] = Vector3(b_ue.y, b_ue.z, -b_ue.x) * 0.01
			if mn.contains("InitializeParticle") or mn.contains("ScratchModule"):
				var lraw: Variant = _get_op_input_ci(op, ["Lifetime", "LifetimeMin"])
				if lraw is Dictionary and str((lraw as Dictionary).get("kind", "")) == "call" and str((lraw as Dictionary).get("name", "")) in ["UniformRangedFloat", "RandomRangeFloat"]:
					var largs: Array = (lraw as Dictionary).get("arguments", [])
					cfg["life_min"] = maxf(0.15, _num(_arg_val(largs, "Minimum", params, 2.0), 2.0))
					cfg["life_max"] = maxf(float(cfg["life_min"]), _num(_arg_val(largs, "Maximum", params, 3.0), 3.0))
				elif lraw != null:
					var lv := maxf(0.15, _num(_resolve_value(lraw, params, 2.5), 2.5))
					cfg["life_min"] = lv * 0.80
					cfg["life_max"] = lv * 1.20
				var sraw: Variant = _get_op_input_ci(op, ["UniformSpriteSize", "SpriteSize"])
				if sraw != null:
					var sv: Variant = _resolve_value(sraw, params, null)
					if sv is float or sv is int:
						cfg["sprite_size_m"] = clampf(float(sv) * 0.01, 0.006, 0.25)
					elif sv is Vector2:
						cfg["sprite_size_m"] = clampf(0.5 * ((sv as Vector2).x + (sv as Vector2).y) * 0.01, 0.006, 0.25)
	# Extract base tint from authored secondary sprite material if available
	for r in emitter.renderers:
		if r == null or not bool(r.enabled):
			continue
		if r.material is ShaderMaterial:
			var sm := r.material as ShaderMaterial
			var c_param: Variant = sm.get_shader_parameter("p0")
			if c_param is Vector4 or c_param is Color:
				var col := _vec3(c_param, Vector3(0.90, 0.96, 1.0))
				if col.length() > 0.1:
					cfg["spray_color"] = col.lerp(Vector3(0.95, 0.98, 1.0), 0.35)
					cfg["foam_color"] = col.lerp(Vector3(0.92, 0.96, 0.99), 0.25)
	return cfg

static func _load_json_dict(path: String) -> Dictionary:
	if path.is_empty() or not FileAccess.file_exists(path):
		return {}
	var txt := FileAccess.get_file_as_string(path)
	if txt.is_empty():
		return {}
	var parsed: Variant = JSON.parse_string(txt)
	return parsed as Dictionary if parsed is Dictionary else {}

static func _find_source_material_json(effect: Resource, keywords: Array) -> Dictionary:
	if effect == null:
		return {}
	var dirs: Array[String] = []
	var sp := str(effect.get("source_path") if effect.get("source_path") != null else "")
	if not sp.is_empty():
		var sb := sp.get_base_dir()
		dirs.append(sb.path_join("source/materials"))
		dirs.append(sb.path_join("materials"))
	var rp := effect.resource_path
	if not rp.is_empty():
		var rb := ProjectSettings.globalize_path(rp).get_base_dir()
		dirs.append(rb.path_join("source/materials"))
		dirs.append(rb.path_join("materials"))
	for dpath in dirs:
		var dir := DirAccess.open(dpath)
		if dir == null:
			continue
		dir.list_dir_begin()
		var fname := dir.get_next()
		while not fname.is_empty():
			if not dir.current_is_dir() and fname.ends_with("_parameters.json"):
				var low := fname.to_lower()
				var matched := true
				for kw in keywords:
					if not low.contains(str(kw).to_lower()):
						matched = false
						break
				if matched:
					dir.list_dir_end()
					return _load_json_dict(dpath.path_join(fname))
			fname = dir.get_next()
		dir.list_dir_end()
	return {}

static func _translate_secondary_emitter(source: Resource, sec_cfg: Dictionary) -> Resource:
	var out := Emitter.new()
	out.stable_id = source.stable_id
	out.display_name = source.display_name
	out.enabled = source.enabled
	out.settings = [_pin("SimTarget", "CPUSim"), _pin("LocalSpace", true)]
	out.renderers = []
	out.set_meta("flip3d_secondary_config", sec_cfg)
	out.stages = [
		_stage("EmitterSpawn", []),
		_stage("EmitterUpdate", [
			_call("EmitterState", {"LifeCycleMode": "Self", "LoopBehavior": "Once", "LoopDurationMode": "Infinite"}),
		]),
		_stage("ParticleSpawn", []),
		_stage("ParticleUpdate", []),
	]
	return out

static func _extract_water_material_params(source: Resource, effect: Resource) -> Dictionary:
	var mp := {
		"source_material": "",
		"base_color": Vector3(0.381193, 0.697917, 0.649109),
		"absorption": Vector4(0.60, 0.05, 0.02, 0.056),
		"scattering": Vector4(1.0, 1.0, 1.0, 0.0001),
		"phase_g": 0.0,
		"surface_opacity": 0.0,
		"water_specular": 0.255,
		"surface_metallic": 0.0,
		"surface_roughness": 0.02,
		"whitewater": 0.0,
		"refraction_strength": 0.0,
		"sky_scatter_radiance": Vector3.ZERO,
		"capillary_strength": 0.0,
		"capillary_frequency": 0.018,
		"glint_radiance": 1.0,
		"sdf_tolerance": 0.005,
		"max_steps": 300,
	}
	var chosen_mat: ShaderMaterial = null
	var best_score := -1
	for r in source.renderers:
		if r == null or not bool(r.enabled):
			continue
		var candidates: Array = []
		if r.surface_materials is Array:
			candidates.append_array(r.surface_materials)
		if r.material != null:
			candidates.append(r.material)
		var is_mesh := str(r.renderer_type) == "MeshRenderer"
		for cand in candidates:
			if not (cand is ShaderMaterial):
				continue
			var sm := cand as ShaderMaterial
			var cmeta: Variant = sm.get_meta("angara_fx_conversion", {})
			var src_mat_str := str((cmeta as Dictionary).get("source_material", "")).to_lower() if cmeta is Dictionary else ""
			var rname := sm.resource_name.to_lower()
			var rpath := sm.resource_path.to_lower()
			if rname.contains("debug") or rpath.contains("debug") or src_mat_str.contains("debug"):
				continue
			var score := 10 if is_mesh else 1
			if rname.contains("watersurface") or rpath.contains("watersurface") or src_mat_str.contains("watersurface") or rname.contains("redefinefx_water") or src_mat_str.contains("redefinefx_water"):
				score += 120
			elif rname.contains("watersdf") or rpath.contains("watersdf") or src_mat_str.contains("watersdf"):
				score += 100
			elif rname.contains("watermesh") or rpath.contains("watermesh") or src_mat_str.contains("watermesh"):
				score += 50
			if score > best_score:
				best_score = score
				chosen_mat = sm
	if chosen_mat == null and effect != null and effect.get("import_profile") != null:
		var prof: Resource = effect.get("import_profile")
		var mbindings: Variant = prof.get("material_bindings")
		if mbindings is Array:
			for b in mbindings:
				if b != null and str(b.get("source_path")).contains("WaterSDF") and b.get("material") is ShaderMaterial:
					chosen_mat = b.get("material") as ShaderMaterial
					break
	if chosen_mat == null:
		var fallback_json := _find_source_material_json(effect, ["water"])
		if not fallback_json.is_empty():
			_apply_water_json_params(mp, fallback_json)
		return mp

	var meta: Variant = chosen_mat.get_meta("angara_fx_conversion", {})
	if meta is Dictionary:
		mp["source_material"] = str((meta as Dictionary).get("source_material", chosen_mat.resource_name))

	# 1. Load exact Single Layer Water parameters from the sibling .graph.tres if available.
	var mpath := chosen_mat.resource_path
	var gpath := ""
	if mpath.ends_with(".tres"):
		gpath = mpath.trim_suffix(".tres") + ".graph.tres"
	elif effect != null and not effect.resource_path.is_empty():
		var mat_name := chosen_mat.resource_name
		if mat_name.is_empty() and meta is Dictionary:
			mat_name = str((meta as Dictionary).get("source_material", "")).get_file().get_basename()
		if not mat_name.is_empty():
			var cand_g := effect.resource_path.get_base_dir().path_join("materials/" + mat_name + ".graph.tres")
			if ResourceLoader.exists(cand_g):
				gpath = cand_g
	if not gpath.is_empty() and ResourceLoader.exists(gpath):
			var gres := ResourceLoader.load(gpath)
			var gparams: Variant = gres.get("parameters") if gres != null else null
			if gparams is Dictionary:
				var scalars: Variant = (gparams as Dictionary).get("scalar", {})
				var vectors: Variant = (gparams as Dictionary).get("vector", {})
				if scalars is Dictionary:
					var sd := scalars as Dictionary
					if sd.has("Opacity"): mp["surface_opacity"] = clampf(_num(sd["Opacity"], 0.0), 0.0, 1.0)
					if sd.has("Specular"): mp["water_specular"] = clampf(_num(sd["Specular"], 0.255), 0.0, 1.0)
					if sd.has("Metallic"): mp["surface_metallic"] = clampf(_num(sd["Metallic"], 0.0), 0.0, 1.0)
					if sd.has("Roughness"): mp["surface_roughness"] = clampf(_num(sd["Roughness"], 0.02), 0.0, 1.0)
					if sd.has("Phase"): mp["phase_g"] = clampf(_num(sd["Phase"], 0.0), -0.95, 0.95)
					if sd.has("Whitewater"): mp["whitewater"] = maxf(0.0, _num(sd["Whitewater"], 0.0))
					if sd.has("Capillary strength"): mp["capillary_strength"] = clampf(_num(sd["Capillary strength"], 0.0), 0.0, 2.0)
					if sd.has("Capillary frequency"): mp["capillary_frequency"] = clampf(_num(sd["Capillary frequency"], 0.018), 0.001, 1.0)
					if sd.has("Glint radiance"): mp["glint_radiance"] = clampf(_num(sd["Glint radiance"], 1.0), 0.0, 5.0)
					if sd.has("Tolerance"): mp["sdf_tolerance"] = clampf(_num(sd["Tolerance"], 0.005), 0.0001, 0.2)
					if sd.has("NumSteps"): mp["max_steps"] = clampi(int(round(_num(sd["NumSteps"], 300.0))), 16, 512)
					if sd.has("RefractionStrength"):
						mp["refraction_strength"] = clampf(_num(sd["RefractionStrength"], 0.0), 0.0, 0.2)
					elif sd.has("Refraction") or sd.has("IOR") or sd.has("IndexOfRefraction"):
						var ior := _num(sd.get("Refraction", sd.get("IOR", sd.get("IndexOfRefraction", 1.0))), 1.0)
						mp["refraction_strength"] = clampf(maxf(ior - 1.0, 0.0) * 0.12, 0.0, 0.2)
				if vectors is Dictionary:
					var vd := vectors as Dictionary
					if vd.has("Base Color"): mp["base_color"] = _vec3(vd["Base Color"], mp["base_color"])
					if vd.has("Absorption"): mp["absorption"] = _vec4(vd["Absorption"], mp["absorption"])
					if vd.has("Scattering"): mp["scattering"] = _vec4(vd["Scattering"], mp["scattering"])
					if vd.has("Sky scatter radiance"): mp["sky_scatter_radiance"] = _vec3(vd["Sky scatter radiance"], mp["sky_scatter_radiance"])
					if vd.has("ColorScaleBehindWater"): mp["color_scale_behind_water"] = _vec3(vd["ColorScaleBehindWater"], Vector3.ONE)

	# 2. Apply any live uniform overrides stored directly on the ShaderMaterial.
	if meta is Dictionary and (meta as Dictionary).get("parameter_bindings") is Array:
		for bind in (meta as Dictionary)["parameter_bindings"]:
			if not (bind is Dictionary):
				continue
			var pname := str(bind.get("parameter", ""))
			var uname := str(bind.get("uniform", ""))
			if uname.is_empty():
				continue
			var uval: Variant = chosen_mat.get_shader_parameter(uname)
			if uval == null:
				continue
			match pname:
				"Base Color": mp["base_color"] = _vec3(uval, mp["base_color"])
				"Absorption": mp["absorption"] = _vec4(uval, mp["absorption"])
				"Scattering": mp["scattering"] = _vec4(uval, mp["scattering"])
				"Opacity": mp["surface_opacity"] = clampf(_num(uval, mp["surface_opacity"]), 0.0, 1.0)
				"Specular": mp["water_specular"] = clampf(_num(uval, mp["water_specular"]), 0.0, 1.0)
				"Metallic": mp["surface_metallic"] = clampf(_num(uval, mp["surface_metallic"]), 0.0, 1.0)
				"Roughness": mp["surface_roughness"] = clampf(_num(uval, mp["surface_roughness"]), 0.0, 1.0)
				"Phase": mp["phase_g"] = clampf(_num(uval, mp["phase_g"]), -0.95, 0.95)
				"Whitewater": mp["whitewater"] = maxf(0.0, _num(uval, mp["whitewater"]))
				"Tolerance": mp["sdf_tolerance"] = clampf(_num(uval, mp["sdf_tolerance"]), 0.0001, 0.2)
				"NumSteps": mp["max_steps"] = clampi(int(round(_num(uval, float(mp["max_steps"])))), 16, 512)
	var mat_json := _find_source_material_json(effect, ["water"])
	if not mat_json.is_empty():
		_apply_water_json_params(mp, mat_json)
	return mp

static func _apply_water_json_params(mp: Dictionary, data: Dictionary) -> void:
	var scalars: Variant = data.get("scalar_parameters", data.get("scalar", {}))
	var vectors: Variant = data.get("vector_parameters", data.get("vector", {}))
	if scalars is Dictionary:
		var sd := scalars as Dictionary
		if sd.has("Opacity"): mp["surface_opacity"] = clampf(_num(sd["Opacity"], mp["surface_opacity"]), 0.0, 1.0)
		if sd.has("Specular"): mp["water_specular"] = clampf(_num(sd["Specular"], mp["water_specular"]), 0.0, 1.0)
		if sd.has("Metallic"): mp["surface_metallic"] = clampf(_num(sd["Metallic"], mp["surface_metallic"]), 0.0, 1.0)
		if sd.has("Roughness"): mp["surface_roughness"] = clampf(_num(sd["Roughness"], mp["surface_roughness"]), 0.0, 1.0)
		if sd.has("Phase"): mp["phase_g"] = clampf(_num(sd["Phase"], mp["phase_g"]), -0.95, 0.95)
		if sd.has("Whitewater"): mp["whitewater"] = maxf(0.0, _num(sd["Whitewater"], mp["whitewater"]))
		if sd.has("Capillary strength"): mp["capillary_strength"] = clampf(_num(sd["Capillary strength"], mp["capillary_strength"]), 0.0, 2.0)
		if sd.has("Capillary frequency"): mp["capillary_frequency"] = clampf(_num(sd["Capillary frequency"], mp["capillary_frequency"]), 0.001, 1.0)
		if sd.has("Glint radiance"): mp["glint_radiance"] = clampf(_num(sd["Glint radiance"], mp["glint_radiance"]), 0.0, 5.0)
	if vectors is Dictionary:
		var vd := vectors as Dictionary
		if vd.has("Base Color"): mp["base_color"] = _vec3(vd["Base Color"], mp["base_color"])
		if vd.has("Absorption"): mp["absorption"] = _vec4(vd["Absorption"], mp["absorption"])
		if vd.has("Scattering"): mp["scattering"] = _vec4(vd["Scattering"], mp["scattering"])
		if vd.has("Sky scatter radiance"): mp["sky_scatter_radiance"] = _vec3(vd["Sky scatter radiance"], mp["sky_scatter_radiance"])
		if vd.has("ColorScaleBehindWater"): mp["color_scale_behind_water"] = _vec3(vd["ColorScaleBehindWater"], Vector3.ONE)

static func _translate_flip_emitter(source: Resource, effect: Resource, params: Dictionary, sec_cfg: Dictionary) -> Resource:
	var controls: Resource = null
	var spawn_rate_op: Resource = null
	var spawn_burst_op: Resource = null
	var sphere_loc_op: Resource = null
	var box_loc_op: Resource = null
	var add_vel_ops: Array[Resource] = []
	var add_cone_op: Resource = null
	var vel_assign_op: Resource = null
	var collider_finder_op: Resource = null
	var tank_spawn_op: Resource = null
	var integrate_vel_op: Resource = null
	var kernel_op: Resource = null
	var boundary_ops: Array[Resource] = []
	var has_nq_raster := false
	var has_rfx_tank_profile := false
	var has_rfx_transport := false
	var interp_spawning := false
	var spawn_reads_sdf := false
	var spawn_has_kill := false
	for sp in source.settings:
		if sp != null and str(sp.get("input_name")) == "InterpolatedSpawning":
			interp_spawning = _enum_name(sp.get("value")) != "NoInterpolation"

	for st in source.stages:
		var is_pspawn := str(st.stage_name) == "ParticleSpawn"
		for op in st.operations:
			if not op.enabled:
				continue
			var mn := str(op.module_name)
			if is_pspawn:
				if mn == "KillParticles" or mn.ends_with("/KillParticles"):
					spawn_has_kill = true
				for pin in op.inputs:
					if pin == null:
						continue
					if str(pin.input_name) == "SDFGrid":
						spawn_reads_sdf = true
					elif pin.value is Dictionary and str((pin.value as Dictionary).get("name", "")).contains("SDFGrid"):
						spawn_reads_sdf = true
			if mn.contains("Grid3D_FLIP_FLUID_CONTROLS"):
				controls = op
			elif mn.begins_with("SpawnRate"):
				spawn_rate_op = op
			elif mn.begins_with("SpawnBurst_Instantaneous"):
				spawn_burst_op = op
			elif mn.contains("SphereLocation"):
				sphere_loc_op = op
			elif mn.contains("BoxLocation"):
				box_loc_op = op
			elif mn.begins_with("AddVelocityInCone"):
				add_cone_op = op
			elif mn.begins_with("AddVelocity"):
				add_vel_ops.append(op)
			elif mn.contains("Grid3D_RigidMesh_FindColliders"):
				collider_finder_op = op
			elif mn.contains("Grid3D_FLIP_Tank_Spawn"):
				tank_spawn_op = op
			elif mn.contains("Grid3D_FLIP_IntegrateParticleVelocity"):
				integrate_vel_op = op
			elif mn.contains("Grid3D_CreateConvolutionKernel"):
				kernel_op = op
			elif mn.contains("Grid3D_ComputeHighPrecisionBoundary") or mn.contains("Grid3D_ComputeBoundary"):
				boundary_ops.append(op)
			elif mn.contains("Grid3D_FLIP_RasterizeNQParticles"):
				has_nq_raster = true
			elif mn.contains("RFX_TankInitialProfile"):
				has_rfx_tank_profile = true
			elif mn.contains("RFX_FreeSurfaceTransport"):
				has_rfx_transport = true
			elif op.operation_kind == "assignment" and st.stage_name == "ParticleSpawn":
				if mn == "Particles.Velocity" or mn.ends_with(".Velocity"):
					vel_assign_op = op
	if controls == null:
		return null

	var quality_profile := str(params.get("quality_profile", params.get("User.QualityProfile", "source"))).to_lower()
	if quality_profile not in ["source", "balanced", "fast"]:
		quality_profile = "source"
	var profile_adjustments: Array[String] = []

	var ext_ue := _vec3(_resolve_value(controls.get_input("WorldGridExtents"), params, params.get("User.World Grid Extents", [400.0, 400.0, 400.0])), Vector3(400.0, 400.0, 400.0))
	ext_ue = Vector3(maxf(ext_ue.x, 10.0), maxf(ext_ue.y, 10.0), maxf(ext_ue.z, 10.0))
	var size_m := Vector3(ext_ue.y, ext_ue.z, ext_ue.x) * 0.01
	var bmin := Vector3(-size_m.x * 0.5, 0.0, -size_m.z * 0.5)
	var bmax := Vector3(size_m.x * 0.5, size_m.y, size_m.z * 0.5)

	var authored_max_axis := int(round(_num(_resolve_value(controls.get_input("NumCellsMaxAxis"), params, params.get("User.Num Cells Max Axis", 64)), 64.0)))
	var max_axis := clampi(authored_max_axis, 8, 256)
	if quality_profile == "balanced" and max_axis > 96:
		max_axis = 96
		profile_adjustments.append("NumCellsMaxAxis clamped %d -> 96 (balanced profile)" % authored_max_axis)
	elif quality_profile == "fast" and max_axis > 64:
		max_axis = 64
		profile_adjustments.append("NumCellsMaxAxis clamped %d -> 64 (fast profile)" % authored_max_axis)

	var max_ext_m := maxf(size_m.x, maxf(size_m.y, size_m.z))
	var nx := maxi(4, int(round(size_m.x / max_ext_m * float(max_axis))))
	var ny := maxi(4, int(round(size_m.y / max_ext_m * float(max_axis))))
	var nz := maxi(4, int(round(size_m.z / max_ext_m * float(max_axis))))

	var authored_render_mult := _num(_resolve_value(controls.get_input("RenderGridResolutionMult"), params, 2.0), 2.0)
	var render_mult := clampf(authored_render_mult, 0.5, 4.0)
	if quality_profile == "fast" and render_mult > 1.5:
		render_mult = 1.5
		profile_adjustments.append("RenderGridResolutionMult %.2f -> 1.50 (fast profile)" % authored_render_mult)
	var sdf_nx := clampi(int(round(float(nx) * render_mult)), 8, 512)
	var sdf_ny := clampi(int(round(float(ny) * render_mult)), 8, 512)
	var sdf_nz := clampi(int(round(float(nz) * render_mult)), 8, 512)

	var authored_smooth_r := int(round(_num(_resolve_value(controls.get_input("SDFSmoothingRadius"), params, 1.0), 1.0)))
	var smooth_r := clampi(authored_smooth_r, 0, 6)
	var half_bw := maxi(2, smooth_r + 1)
	var authored_psize_mult := _num(_resolve_value(controls.get_input("SDFParticleSizeMult"), params, 1.0), 1.0)
	var psize_mult := clampf(authored_psize_mult, 0.1, 4.0)
	var smoothing_kernel := "gaussian"
	if kernel_op != null:
		var raw_sk: Variant = _get_op_input_ci(kernel_op, ["SmoothingKernel"], "Gaussian")
		var resolved_sk: Variant = _resolve_value(raw_sk, params, null)
		var sk_raw: String = _enum_name(resolved_sk if resolved_sk != null else raw_sk).to_lower()
		if sk_raw.contains("triangle"):
			smoothing_kernel = "triangle"

	var use_rast_vel := _bool_val(_resolve_value(controls.get_input("UseRasterizationGridForVelocity"), params, not has_nq_raster), not has_nq_raster)
	var neighbor_transfer := (not use_rast_vel) or has_nq_raster
	var use_high_prec := _bool_val(_resolve_value(controls.get_input("UseHighPrecisionCollisions"), params, false), false)

	var boundary_width := 2
	for bop in boundary_ops:
		var bw_v: Variant = _get_op_input_ci(bop, ["BoundaryWidth"])
		if bw_v != null:
			boundary_width = clampi(int(round(_num(_resolve_value(bw_v, params, 2.0), 2.0))), 1, 4)

	# Map all 6 open boundary faces from UE (X=Fwd, Y=Right, Z=Up) to Godot (X=Right, Y=Up, Z=-Fwd):
	# Back (-Y UE -> -X Godot, bit 1), Front (+Y UE -> +X Godot, bit 2),
	# Down (-Z UE -> -Y Godot, bit 4), Up (+Z UE -> +Y Godot, bit 8),
	# Right (+X UE -> -Z Godot, bit 16), Left (-X UE -> +Z Godot, bit 32).
	var open_back := _bool_val(_resolve_value(controls.get_input("OpenBoundaryBack"), params, false), false)
	var open_front := _bool_val(_resolve_value(controls.get_input("OpenBoundaryFront"), params, false), false)
	var open_down := _bool_val(_resolve_value(controls.get_input("OpenBoundaryDown"), params, false), false)
	var open_up := _bool_val(_resolve_value(controls.get_input("OpenBoundaryUp"), params, true), true)
	var open_right := _bool_val(_resolve_value(controls.get_input("OpenBoundaryRight"), params, false), false)
	var open_left := _bool_val(_resolve_value(controls.get_input("OpenBoundaryLeft"), params, false), false)
	for bop in boundary_ops:
		for pair in [
			["OpenBoundary-Y", "back"], ["OpenBoundary+Y", "front"],
			["OpenBoundary-Z", "down"], ["OpenBoundary+Z", "up"],
			["OpenBoundary+X", "right"], ["OpenBoundary-X", "left"],
		]:
			var raw_b: Variant = bop.get_input(pair[0], null)
			if raw_b is bool:
				match pair[1]:
					"back": open_back = open_back or bool(raw_b)
					"front": open_front = open_front or bool(raw_b)
					"down": open_down = open_down or bool(raw_b)
					"up": open_up = open_up or bool(raw_b)
					"right": open_right = open_right or bool(raw_b)
					"left": open_left = open_left or bool(raw_b)
	var open_faces := (1 if open_back else 0) | (2 if open_front else 0) | (4 if open_down else 0) | (8 if open_up else 0) | (16 if open_right else 0) | (32 if open_left else 0)

	var water_height_cm := maxf(0.0, _num(_resolve_value(controls.get_input("WaterHeight"), params, params.get("User.Water Height", 0.0)), 0.0))
	var water_height_m := clampf(water_height_cm * 0.01, 0.0, size_m.y)
	var flip_ratio := clampf(_num(_resolve_value(controls.get_input("PICFLIPRatio"), params, 0.75), 0.75), 0.0, 1.0)
	var relaxation_mult := clampf(_num(_resolve_value(controls.get_input("PressureRelaxationMult"), params, 1.0), 1.0), 0.0, 1.5)
	var sor_mu := (cos(PI / float(maxi(nx, 2))) + cos(PI / float(maxi(ny, 2))) + cos(PI / float(maxi(nz, 2)))) / 3.0
	var base_relax := 2.0 / (1.0 + sqrt(maxf(1.0e-6, 1.0 - sor_mu * sor_mu))) - 1.0
	var relaxation := clampf(base_relax * relaxation_mult, 0.0, 0.97)
	var collision_vel_mult := clampf(_num(_resolve_value(controls.get_input("CollisionVelocityMult"), params, params.get("User.Collision Velocity Mult", 1.0)), 1.0), 0.0, 4.0)

	var authored_p_iters := int(round(_num(_resolve_value(controls.get_input("PressureIterations"), params, params.get("User.Pressure Iterations", 40)), 40.0)))
	var p_iters := clampi(authored_p_iters, 1, 512)
	if quality_profile == "balanced" and p_iters > 96:
		p_iters = 96
		profile_adjustments.append("PressureIterations %d -> 96 (balanced profile)" % authored_p_iters)
	elif quality_profile == "fast" and p_iters > 48:
		p_iters = 48
		profile_adjustments.append("PressureIterations %d -> 48 (fast profile)" % authored_p_iters)

	var authored_ppc := int(round(_num(_resolve_value(controls.get_input("ParticlesPerCell"), params, params.get("User.Particles Per Cell", 8)), 8.0)))
	var particles_per_cell := clampi(authored_ppc, 1, 16)
	var authored_oversampling := 0
	if tank_spawn_op != null:
		authored_oversampling = maxi(0, int(round(_num(_resolve_value(_get_op_input_ci(tank_spawn_op, ["Oversampling"], 0), params, 0.0), 0.0))))
	var tank_oversampling := authored_oversampling
	if quality_profile != "source" and tank_oversampling > 0:
		tank_oversampling = 0
		profile_adjustments.append("Tank Oversampling %d -> 0 (%s profile)" % [authored_oversampling, quality_profile])

	var gravity_m := Vector3(0.0, -9.8, 0.0)
	if integrate_vel_op != null:
		var g_raw: Variant = _get_op_input_ci(integrate_vel_op, ["Gravity"])
		if g_raw != null:
			var g_ue := _vec3(_resolve_value(g_raw, params, [0.0, 0.0, -980.0]), Vector3(0.0, 0.0, -980.0))
			gravity_m = Vector3(g_ue.y, g_ue.z, -g_ue.x) * 0.01

	var nozzle_shape := "sphere"
	var nozzle_pos_m := Vector3(0.0, size_m.y * 0.6, 0.0)
	var nozzle_radius_m := 0.5
	var nozzle_scale := Vector3.ONE
	var box_extents_m := Vector3(0.5, 0.5, 0.5)
	if sphere_loc_op != null:
		nozzle_shape = "sphere"
		nozzle_radius_m = maxf(0.001, _num(_resolve_value(_get_op_input_ci(sphere_loc_op, ["SphereRadius"], 50.0), params, 50.0), 50.0) * 0.01)
		var off_ue := _vec3(_resolve_value(_get_op_input_ci(sphere_loc_op, ["Offset"], [0.0, 0.0, 0.0]), params, [0.0, 0.0, 0.0]), Vector3.ZERO)
		nozzle_pos_m = Vector3(off_ue.y, off_ue.z, -off_ue.x) * 0.01
		var nscale_ue := _vec3(_resolve_value(_get_op_input_ci(sphere_loc_op, ["NonUniformScale"], [1.0, 1.0, 1.0]), params, [1.0, 1.0, 1.0]), Vector3.ONE)
		nozzle_scale = Vector3(absf(nscale_ue.y), absf(nscale_ue.z), absf(nscale_ue.x))
	elif box_loc_op != null:
		nozzle_shape = "box"
		var bsz_ue := _vec3(_resolve_value(_get_op_input_ci(box_loc_op, ["BoxSize"], [100.0, 100.0, 100.0]), params, [100.0, 100.0, 100.0]), Vector3(100.0, 100.0, 100.0))
		box_extents_m = Vector3(absf(bsz_ue.y), absf(bsz_ue.z), absf(bsz_ue.x)) * 0.005
		var boff_ue := _vec3(_resolve_value(_get_op_input_ci(box_loc_op, ["BoxOffset", "Offset"], [0.0, 0.0, 0.0]), params, [0.0, 0.0, 0.0]), Vector3.ZERO)
		nozzle_pos_m = Vector3(boff_ue.y, boff_ue.z, -boff_ue.x) * 0.01

	var authored_emit_rate := 0.0
	var spawn_rate_param_key := ""
	if spawn_rate_op != null:
		var sr_in: Variant = _get_op_input_ci(spawn_rate_op, ["SpawnRate"], 0.0)
		if sr_in is Dictionary and str((sr_in as Dictionary).get("kind", "")) == "reference":
			spawn_rate_param_key = str((sr_in as Dictionary).get("name", ""))
		authored_emit_rate = maxf(0.0, _num(_resolve_value(sr_in, params, 0.0), 0.0))
		var prob := clampf(_num(_resolve_value(_get_op_input_ci(spawn_rate_op, ["SpawnProbability"], 1.0), params, 1.0), 1.0), 0.0, 1.0)
		if _bool_val(_resolve_value(_get_op_input_ci(spawn_rate_op, ["UseSpawnProbability"], false), params, false), false):
			authored_emit_rate *= prob
	var emit_rate := authored_emit_rate
	if quality_profile == "balanced" and emit_rate > 12000.0:
		emit_rate = 12000.0
		profile_adjustments.append("SpawnRate %.0f -> 12000/s (balanced profile)" % authored_emit_rate)
	elif quality_profile == "fast" and emit_rate > 8000.0:
		emit_rate = 8000.0
		profile_adjustments.append("SpawnRate %.0f -> 8000/s (fast profile)" % authored_emit_rate)

	var burst_count := 0
	var burst_time := 0.0
	if spawn_burst_op != null:
		burst_count = clampi(int(round(_num(_resolve_value(_get_op_input_ci(spawn_burst_op, ["SpawnCount"], 0), params, 0.0), 0.0))), 0, 500000)
		burst_time = maxf(0.0, _num(_resolve_value(_get_op_input_ci(spawn_burst_op, ["SpawnTime"], 0.0), params, 0.0), 0.0))

	var authored_vel_ue := Vector3.ZERO
	var emit_vel_m := Vector3.ZERO
	if vel_assign_op != null:
		var vval: Variant = _get_op_input_ci(vel_assign_op, ["value", "Value"], [0.0, 0.0, 0.0])
		authored_vel_ue = _vec3(_resolve_value(vval, params, [0.0, 0.0, 0.0]), Vector3.ZERO)
		emit_vel_m = Vector3(authored_vel_ue.y, authored_vel_ue.z, -authored_vel_ue.x) * 0.01
	for av_op in add_vel_ops:
		var v_ue := _vec3(_resolve_value(_get_op_input_ci(av_op, ["Velocity"], [0.0, 0.0, 0.0]), params, [0.0, 0.0, 0.0]), Vector3.ZERO)
		var sc_ue := _vec3(_resolve_value(_get_op_input_ci(av_op, ["ScaleAddedVelocity"], [1.0, 1.0, 1.0]), params, [1.0, 1.0, 1.0]), Vector3.ONE)
		var eff_ue := v_ue * sc_ue
		authored_vel_ue += eff_ue
		emit_vel_m += Vector3(eff_ue.y, eff_ue.z, -eff_ue.x) * 0.01

	var use_cone := false
	var cone_axis_m := Vector3.UP
	var cone_angle_deg := 0.0
	var cone_speed_min := 0.0
	var cone_speed_max := 0.0
	var cone_falloff := 0.0
	var cone_dist_exp := 1.0
	if add_cone_op != null:
		use_cone = true
		var axis_ue := _vec3(_resolve_value(_get_op_input_ci(add_cone_op, ["ConeAxis"], [1.0, 0.0, 0.0]), params, [1.0, 0.0, 0.0]), Vector3(1.0, 0.0, 0.0))
		cone_axis_m = Vector3(axis_ue.y, axis_ue.z, -axis_ue.x)
		cone_axis_m = cone_axis_m.normalized() if cone_axis_m.length() > 1e-4 else Vector3.UP
		cone_angle_deg = _num(_resolve_value(_get_op_input_ci(add_cone_op, ["ConeAngle"], 60.0), params, 60.0), 60.0)
		var vraw: Variant = _get_op_input_ci(add_cone_op, ["VelocityStrength"], 600.0)
		if vraw is Dictionary and str((vraw as Dictionary).get("kind", "")) == "call" and str((vraw as Dictionary).get("name", "")) in ["UniformRangedFloat", "RandomRangeFloat"]:
			var cargs: Array = (vraw as Dictionary).get("arguments", [])
			var mn_cm := _num(_arg_val(cargs, "Minimum", params, 0.0), 0.0)
			var mx_cm := _num(_arg_val(cargs, "Maximum", params, mn_cm), mn_cm)
			cone_speed_min = mn_cm * 0.01
			cone_speed_max = mx_cm * 0.01
		else:
			var sc_cm := _num(_resolve_value(vraw, params, 600.0), 600.0)
			cone_speed_min = sc_cm * 0.01
			cone_speed_max = sc_cm * 0.01
		var use_falloff := _bool_val(_resolve_value(_get_op_input_ci(add_cone_op, ["UseVelocityFalloffOnConeAxis", "UseConeFalloff"], false), params, false), false)
		if use_falloff:
			cone_falloff = clampf(_num(_resolve_value(_get_op_input_ci(add_cone_op, ["VelocityFalloffAwayFromConeAxis"], 0.0), params, 0.0), 0.0), 0.0, 4.0)
		var use_vel_dist_raw: Variant = _get_op_input_ci(add_cone_op, ["UseVelDistribution"])
		var use_vel_dist := true if use_vel_dist_raw == null else _bool_val(_resolve_value(use_vel_dist_raw, params, true), true)
		if use_vel_dist:
			cone_dist_exp = maxf(0.05, _num(_resolve_value(_get_op_input_ci(add_cone_op, ["VelocityDistributionAlongConeAxis"], 0.5), params, 0.5), 0.5))

	# Compute required particle buffer budget before GPU allocation.
	var dy_m := size_m.y / float(ny)
	var ix_cells := maxi(0, nx - (0 if open_back else boundary_width) - (0 if open_front else boundary_width))
	var iz_cells := maxi(0, nz - (0 if open_right else boundary_width) - (0 if open_left else boundary_width))
	var iy_min := 0 if open_down else boundary_width
	var iy_max_tank := mini(ny - (0 if open_up else boundary_width), int(ceil(water_height_m / maxf(dy_m, 1e-4))))
	var iy_cells := maxi(0, iy_max_tank - iy_min)
	var eff_ppc := maxi(particles_per_cell, tank_oversampling + 1) if tank_oversampling > 0 else particles_per_cell
	var tank_est := ix_cells * iy_cells * iz_cells * eff_ppc if water_height_m > 0.005 else 0
	var stream_horizon_s := 12.0 if quality_profile == "source" else 6.0
	var stream_est := int(ceil(emit_rate * stream_horizon_s))
	var max_particles := clampi(tank_est + stream_est + burst_count + 16384, 65536, 2200000)
	if quality_profile == "balanced":
		max_particles = mini(max_particles, 450000)
	elif quality_profile == "fast":
		max_particles = mini(max_particles, 200000)

	var mat_params := _extract_water_material_params(source, effect)
	if params.has("User.RefractionStrength") or params.has("refraction_strength"):
		mat_params["refraction_strength"] = clampf(_num(params.get("refraction_strength", params.get("User.RefractionStrength", 0.0)), 0.0), 0.0, 0.2)
	var mat := WaterSurfaceMaterial.duplicate(false) as ShaderMaterial
	mat.set_shader_parameter("base_color", mat_params["base_color"])
	mat.set_shader_parameter("absorption", mat_params["absorption"])
	mat.set_shader_parameter("scattering", mat_params["scattering"])
	mat.set_shader_parameter("phase_g", mat_params["phase_g"])
	mat.set_shader_parameter("surface_opacity", mat_params["surface_opacity"])
	mat.set_shader_parameter("water_specular", mat_params["water_specular"])
	mat.set_shader_parameter("surface_metallic", mat_params["surface_metallic"])
	mat.set_shader_parameter("surface_roughness", mat_params["surface_roughness"])
	mat.set_shader_parameter("whitewater", mat_params["whitewater"])
	mat.set_shader_parameter("refraction_strength", mat_params["refraction_strength"])
	mat.set_shader_parameter("sky_scatter_radiance", mat_params.get("sky_scatter_radiance", Vector3.ZERO))
	mat.set_shader_parameter("capillary_strength", mat_params.get("capillary_strength", 0.0))
	mat.set_shader_parameter("capillary_frequency", mat_params.get("capillary_frequency", 0.018))
	mat.set_shader_parameter("glint_radiance", mat_params.get("glint_radiance", 1.0))
	if mat_params.has("color_scale_behind_water"):
		mat.set_shader_parameter("color_scale_behind_water", mat_params["color_scale_behind_water"])
	mat.set_shader_parameter("sdf_tolerance", mat_params["sdf_tolerance"])
	mat.set_shader_parameter("max_steps", mat_params["max_steps"])

	var box := BoxMesh.new()
	box.size = Vector3.ONE
	box.material = mat

	var entry := MeshEntry.new()
	entry.mesh = box
	entry.pivot_offset = Vector3(0.0, 0.5, 0.0)

	var renderer := Renderer.new()
	renderer.stable_id = source.display_name + "_FLIPSurface"
	renderer.renderer_type = "MeshRenderer"
	renderer.properties.append(_pin("MotionVectorSetting", "Disable"))
	renderer.material = mat
	renderer.mesh_entries = [entry]
	renderer.surface_materials = [mat]

	var kill_spawn_inside_sdf := spawn_reads_sdf and spawn_has_kill
	var authored_record := {
		"world_grid_extents_cm": [ext_ue.x, ext_ue.y, ext_ue.z],
		"num_cells_max_axis": authored_max_axis,
		"render_grid_resolution_mult": authored_render_mult,
		"sdf_smoothing_radius": authored_smooth_r,
		"sdf_smoothing_kernel": smoothing_kernel,
		"sdf_particle_size_mult": authored_psize_mult,
		"interpolated_spawning": interp_spawning,
		"kill_spawn_inside_sdf": kill_spawn_inside_sdf,
		"use_rasterization_grid_for_velocity": use_rast_vel,
		"pressure_iterations": authored_p_iters,
		"pressure_relaxation_mult": relaxation_mult,
		"pic_flip_ratio": flip_ratio,
		"water_height_cm": water_height_cm,
		"particles_per_cell": authored_ppc,
		"tank_oversampling": authored_oversampling,
		"open_boundaries_ue": {
			"Back_-Y": open_back, "Front_+Y": open_front,
			"Down_-Z": open_down, "Up_+Z": open_up,
			"Right_+X": open_right, "Left_-X": open_left,
		},
		"spawn_rate_per_s": authored_emit_rate,
		"spawn_burst_count": burst_count,
		"spawn_burst_time_s": burst_time,
		"initial_velocity_ue_cm_s": [authored_vel_ue.x, authored_vel_ue.y, authored_vel_ue.z],
		"cone": {
			"enabled": use_cone,
			"angle_deg": cone_angle_deg,
			"speed_min_m_s": cone_speed_min,
			"speed_max_m_s": cone_speed_max,
			"falloff": cone_falloff,
		},
		"secondary_emitter_enabled": bool(sec_cfg.get("enabled", false)),
	}
	var effective_record := {
		"quality_profile": quality_profile,
		"profile_adjustments": profile_adjustments,
		"sim_grid": [nx, ny, nz],
		"sdf_grid": [sdf_nx, sdf_ny, sdf_nz],
		"domain_size_m": [size_m.x, size_m.y, size_m.z],
		"neighbor_grid_transfer": neighbor_transfer,
		"boundary_width": boundary_width,
		"open_faces_mask": open_faces,
		"pressure_iterations": p_iters,
		"relaxation": relaxation,
		"flip_ratio": flip_ratio,
		"max_particles": max_particles,
		"estimated_tank_particles": tank_est,
		"emit_rate_per_s": emit_rate,
		"emit_vel_godot_m_s": [emit_vel_m.x, emit_vel_m.y, emit_vel_m.z],
		"material": mat_params,
	}

	var rfx_init_ue := _vec3(params.get("User.RFX Initial Flow", params.get("RFX Initial Flow", [0.0, 0.0, 0.0])), Vector3.ZERO)
	var rfx_init_m := Vector3(rfx_init_ue.y, rfx_init_ue.z, -rfx_init_ue.x) * 0.01
	var rfx_dom_orig_ue := _vec3(params.get("domain_origin_cm", [0.0, 0.0, 0.0]), Vector3.ZERO)

	var out := Emitter.new()
	out.stable_id = source.stable_id
	out.display_name = source.display_name
	out.enabled = source.enabled
	out.settings = [_pin("SimTarget", "CPUSim"), _pin("LocalSpace", true)]
	out.renderers = [renderer]
	out.set_meta("host_volume_carrier", true)
	out.set_meta("gas_domain", AABB(bmin, size_m))
	out.set_meta("flip3d_config", {
		"quality_profile": quality_profile,
		"rng_seed": int(_num(params.get("rng_seed", params.get("User.RandomSeed", 4242)), 4242.0)),
		"nx": nx, "ny": ny, "nz": nz,
		"bounds_min": bmin, "bounds_max": bmax,
		"gravity": gravity_m,
		"flip_ratio": flip_ratio,
		"pressure_iterations": p_iters,
		"extrapolate_iterations": 2,
		"relaxation": relaxation,
		"collision_velocity_mult": float(_num(params.get("collision_velocity_mult", 1.0), 1.0)) if bool(params.get("preserve_volume", false)) else collision_vel_mult,
		"preserve_volume": bool(params.get("preserve_volume", false)),
		"neighbor_grid_transfer": neighbor_transfer,
		"boundary_width": boundary_width,
		"open_faces": open_faces,
		"water_height_m": water_height_m,
		"particles_per_cell": particles_per_cell,
		"tank_oversampling": tank_oversampling,
		"seed_tank_gpu": true,
		"rfx_tank_profile": has_rfx_tank_profile and water_height_m > 1.0,
		"rfx_free_surface_transport": has_rfx_transport,
		"rfx_initial_flow": rfx_init_m,
		"rfx_domain_origin_ue": rfx_dom_orig_ue,
		"interpolated_spawning": interp_spawning,
		"kill_spawn_inside_sdf": kill_spawn_inside_sdf,
		"ue_reset_dispatches": 10,
		"ue_tick_dispatches": 12 + (1 if use_high_prec else 0) + authored_p_iters,
		"max_particles": max_particles,
		"emit_rate": emit_rate,
		"spawn_rate_param_key": spawn_rate_param_key,
		"burst_count": burst_count,
		"burst_time": burst_time,
		"nozzle_shape": nozzle_shape,
		"nozzle_pos": nozzle_pos_m,
		"nozzle_radius": nozzle_radius_m,
		"nozzle_scale": nozzle_scale,
		"box_extents": box_extents_m,
		"emit_vel": emit_vel_m,
		"use_cone": use_cone,
		"cone_axis": cone_axis_m,
		"cone_angle_deg": cone_angle_deg,
		"cone_speed_min": cone_speed_min,
		"cone_speed_max": cone_speed_max,
		"cone_falloff": cone_falloff,
		"cone_dist_exp": cone_dist_exp,
		"secondary": sec_cfg,
		"material_parameters": mat_params,
		"authored_parameters": authored_record,
		"effective_parameters": effective_record,
		"surface_sdf": {
			"size": Vector3i(sdf_nx, sdf_ny, sdf_nz),
			"smoothing_radius": smooth_r,
			"smoothing_kernel": smoothing_kernel,
			"half_bandwidth": half_bw,
			"particle_size_multiplier": psize_mult,
			"axis_order": Vector3i(2, 0, 1),
		},
	})

	if collider_finder_op != null and _bool_val(_resolve_value(collider_finder_op.get_input("FindColliders"), params, true), true):
		var qraw: Variant = _resolve_value(collider_finder_op.get_input("CollisionQuery"), params, params.get("User.Collide_Meshes", {}))
		if qraw is String and not (qraw as String).is_empty():
			qraw = JSON.parse_string(qraw as String)
		if qraw is Dictionary:
			out.set_meta("fluid_collision_query", qraw)

	out.stages = [
		_stage("EmitterSpawn", []),
		_stage("EmitterUpdate", [
			_call("EmitterState", {"LifeCycleMode": "Self", "LoopBehavior": "Once", "LoopDurationMode": "Infinite"}),
			_call("SpawnBurst_Instantaneous", {"SpawnCount": 1, "SpawnTime": 0.0, "SpawnGroup": 0}),
		]),
		_stage("ParticleSpawn", [
			_call("V2/InitializeParticle", {"LifetimeMode": "DirectSet", "Lifetime": 1e20, "MeshScaleMode": "NonUniform", "MeshScale": [ext_ue.x * 0.01, ext_ue.y * 0.01, ext_ue.z * 0.01]}),
		]),
		_stage("ParticleUpdate", []),
	]
	return out

static func playback(effect: Resource, overrides: Dictionary = {}) -> Resource:
	if not effect:
		return effect
	var has_any := false
	for emitter in effect.emitters:
		if emitter.enabled and is_flip_emitter(emitter):
			has_any = true
			break
	if not has_any:
		return effect

	var params := {}
	for p in effect.user_parameters:
		params["User." + str(p.input_name).trim_prefix("User.")] = p.value
	params.merge(overrides, true)

	var sec_cfg := {"enabled": false}
	var translated_names := {}
	for emitter in effect.emitters:
		if is_flip_emitter(emitter):
			translated_names[str(emitter.display_name)] = true
		elif _is_secondary_flip_emitter(emitter):
			translated_names[str(emitter.display_name)] = true
			if emitter.enabled:
				sec_cfg = _extract_secondary_config(emitter, params)
				var ww_json := _find_source_material_json(effect, ["whitewater"])
				if not ww_json.is_empty():
					var wvec: Variant = ww_json.get("vector_parameters", ww_json.get("vector", {}))
					var wsc: Variant = ww_json.get("scalar_parameters", ww_json.get("scalar", {}))
					if wvec is Dictionary and (wvec as Dictionary).has("Color"):
						var c := _vec3((wvec as Dictionary)["Color"], Vector3(0.95, 0.98, 1.0))
						sec_cfg["spray_color"] = c
						sec_cfg["foam_color"] = c
					if wsc is Dictionary:
						var sd := wsc as Dictionary
						if sd.has("Foam brightness"): sec_cfg["foam_brightness"] = clampf(_num(sd["Foam brightness"], 1.0), 0.05, 3.0)
						if sd.has("Spray brightness"): sec_cfg["spray_brightness"] = clampf(_num(sd["Spray brightness"], 1.0), 0.05, 3.0)
						if sd.has("Bubbles brightness"): sec_cfg["bubbles_brightness"] = clampf(_num(sd["Bubbles brightness"], 0.35), 0.0, 2.0)

	var out := Effect.new()
	out.stable_id = effect.stable_id
	out.display_name = effect.display_name
	out.settings = effect.settings
	out.source_hash = effect.source_hash
	out.user_parameters = effect.user_parameters
	out.source_renderer_order = effect.source_renderer_order
	out.stages = [
		_stage("SystemSpawn", []),
		_stage("SystemUpdate", [_call("SystemState", {"LifeCycleMode": "Self", "LoopBehavior": "Infinite", "LoopDurationMode": "Infinite"})]),
	]

	var cleaned_diags: Array[Dictionary] = []
	for d_var in effect.diagnostics:
		if not (d_var is Dictionary):
			continue
		var d := (d_var as Dictionary).duplicate(true)
		var code := str(d.get("code", ""))
		var em_name := str(d.get("emitter", ""))
		var loc := str(d.get("location", ""))
		if code in ["unsupported_syntax", "simulation_stage", "material_dependency_missing", "mesh_dependency_missing", "renderer_material_missing", "material_context"] and (em_name.is_empty() or translated_names.has(em_name)):
			d["severity"] = "info"
		elif code == "material_context" and loc.contains("S_Gnomon"):
			d["severity"] = "info"
		elif code.is_empty() and (not bool(d.get("blocks_execution", true)) or translated_names.has(em_name)):
			d["severity"] = "info"
		cleaned_diags.append(d)
	cleaned_diags.append({
		"severity": "info",
		"code": "grid3d_flip",
		"message": "Live Grid3D FLIP translation active (NBNativeFLIPFluid GPU + Single Layer Water Surface SDF).",
	})
	out.diagnostics = cleaned_diags

	for emitter in effect.emitters:
		if not emitter.enabled:
			out.emitters.append(emitter)
		elif is_flip_emitter(emitter):
			var tr := _translate_flip_emitter(emitter, effect, params, sec_cfg)
			if tr == null:
				return effect
			out.emitters.append(tr)
		elif _is_secondary_flip_emitter(emitter):
			out.emitters.append(_translate_secondary_emitter(emitter, sec_cfg))
		else:
			out.emitters.append(emitter)
	return out
