@tool
extends RefCounted
## Translate stock & custom Grid2D Fluid graphs (Gas 2D, Shallow Water 2D, FLIP 2D)
## into 1-particle carrier MeshRenderers backed by NBNativeGrid2D GPU compute solvers.

const Effect = preload("../document/nb_effect.gd")
const Emitter = preload("../document/nb_emitter.gd")
const Stage = preload("../document/nb_stage.gd")
const Module = preload("../document/nb_module.gd")
const InputValue = preload("../document/nb_input.gd")
const Renderer = preload("../document/nb_renderer.gd")
const MeshEntry = preload("../document/nb_mesh_entry.gd")
const Grid2DMaterial = preload("../materials/grid2d_fluid.tres")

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

static func _vec2(v: Variant, fallback: Vector2) -> Vector2:
	if v is Vector2:
		return v
	if v is Vector3:
		return Vector2(v.x, v.y)
	if v is Array and v.size() >= 2:
		return Vector2(float(v[0]), float(v[1]))
	return fallback

static func _vec3(v: Variant, fallback: Vector3) -> Vector3:
	if v is Vector3:
		return v
	if v is Array and v.size() >= 3:
		return Vector3(float(v[0]), float(v[1]), float(v[2]))
	return fallback

static func _resolve(val: Variant, params: Dictionary, fallback: Variant = null) -> Variant:
	if val is Dictionary:
		var kind := str(val.get("kind", ""))
		if kind == "reference":
			var rname := str(val.get("name", ""))
			if params.has(rname):
				return params[rname]
			var ukey := "User." + rname.trim_prefix("User.")
			if rname.begins_with("User.") and params.has(ukey):
				return params[ukey]
			if val.has("local_value") and val.get("local_value") != null:
				return val.get("local_value")
		elif kind == "call":
			var cname := str(val.get("name", ""))
			var args: Array = val.get("arguments", [])
			if cname == "Multiply_Float" or cname == "Multiply_FloatByInt":
				var prod := 1.0
				var ok := false
				for a in args:
					if a is Dictionary:
						var av: Variant = _resolve(a.get("value"), params, null)
						if av is float or av is int:
							prod *= float(av)
							ok = true
				if ok:
					return prod
			if cname == "ConvertIntToFloat" and not args.is_empty():
				return _num(_resolve(args[0].get("value"), params, fallback), _num(fallback, 0.0))
			if cname == "Vector2DFromFloat" and not args.is_empty():
				var fv := _num(_resolve(args[0].get("value"), params, 0.0), 0.0)
				return Vector2(fv, fv)
			if cname == "MakeVector2D":
				var vx := 0.0
				var vy := 0.0
				for a in args:
					if a is Dictionary:
						if str(a.get("name", "")) == "X": vx = _num(_resolve(a.get("value"), params, 0.0), 0.0)
						elif str(a.get("name", "")) == "Y": vy = _num(_resolve(a.get("value"), params, 0.0), 0.0)
				return Vector2(vx, vy)
	elif val != null:
		return val
	return fallback

static func _get_ci(op: Resource, keys: Array, fallback: Variant = null) -> Variant:
	if op == null:
		return fallback
	for k in keys:
		var v: Variant = op.get_input(str(k), null)
		if v != null:
			return v
	for pin in op.inputs:
		if pin == null:
			continue
		var pn := str(pin.input_name).to_lower()
		for k in keys:
			if pn == str(k).to_lower():
				return pin.value
	return fallback

static func _find_cosine_spec(val: Variant, params: Dictionary) -> Dictionary:
	if not (val is Dictionary):
		return {}
	var d := val as Dictionary
	if str(d.get("kind", "")) == "call":
		var cname := str(d.get("name", ""))
		var args: Array = d.get("arguments", [])
		if cname == "Cosine":
			var period := 8.0
			var scale := 800.0
			var bias := 0.0
			for a in args:
				if a is Dictionary:
					var an := str(a.get("name", ""))
					if an == "Period": period = _num(_resolve(a.get("value"), params, 8.0), 8.0)
					elif an == "Scale": scale = _num(_resolve(a.get("value"), params, 800.0), 800.0)
					elif an == "Bias": bias = _num(_resolve(a.get("value"), params, 0.0), 0.0)
			return {"enabled": true, "period": maxf(0.1, period), "scale_cm": scale, "bias_cm": bias}
		for a in args:
			if a is Dictionary:
				var sub := _find_cosine_spec(a.get("value"), params)
				if not sub.is_empty():
					return sub
	return {}

static func _detect_kind(effect: Resource) -> Dictionary:
	var info := {"kind": "", "modules": {}, "ops": []}
	for em in effect.emitters:
		if not em.enabled:
			continue
		for st in em.stages:
			for op in st.operations:
				if not op.enabled:
					continue
				var mn := str(op.module_name)
				if not info.modules.has(mn):
					info.modules[mn] = op
				info.ops.append({"emitter": em, "stage": st, "op": op})
				if mn.contains("Grid2D_SW_Init") or mn.contains("Grid2D_SW_UpdateSimAttributes"):
					info["kind"] = "shallow_water"
				elif mn.contains("Grid2D_FLIP_RasterizeParticles") or mn.contains("Grid2D_FLIP_ParticleUpdate") or mn.contains("Grid2D_FLIP_Controls"):
					info["kind"] = "flip"
				elif mn.contains("Grid2D_Gas_SetResolution") or mn.contains("Fluids_Gas_Manager"):
					if str(info.get("kind", "")).is_empty():
						info["kind"] = "gas"
	return info

static func playback(effect: Resource, overrides: Dictionary = {}) -> Resource:
	if not effect:
		return effect
	var info := _detect_kind(effect)
	var kind := str(info.get("kind", ""))
	if kind.is_empty():
		return effect

	var params := {}
	for p in effect.user_parameters:
		var raw_n := str(p.input_name).trim_prefix("User.")
		params["User." + raw_n] = p.value
		params[raw_n] = p.value
	params.merge(overrides, true)

	var mods: Dictionary = info["modules"]
	var all_ops: Array = info["ops"]
	var name_str := str(effect.display_name)
	var mat := Grid2DMaterial.duplicate(false) as ShaderMaterial
	var mesh: Mesh
	var center_m := Vector3.ZERO
	var scale_arr := [1.0, 1.0, 1.0]
	var cfg := {}

	if kind == "gas":
		var gas_mgr: Resource = mods.get("/NiagaraFluids/Functions/General/Fluids_Gas_Manager")
		var temp_enabled := false
		for item in all_ops:
			var op: Resource = item["op"]
			var tv: Variant = _get_ci(op, ["Temperature", "FireGain"])
			if tv != null and _num(_resolve(tv, params, 0.0), 0.0) > 0.05:
				temp_enabled = true
		if name_str.to_lower().contains("fire"):
			temp_enabled = true
		mat.set_shader_parameter("fluid_mode", 0)
		mat.set_shader_parameter("use_fire", temp_enabled)
		mat.set_shader_parameter("density_gain", _num(gas_mgr.get_input("DensityGain", 1.5) if gas_mgr else 1.5, 1.5) * 1.4)
		mat.set_shader_parameter("fire_gain", _num(gas_mgr.get_input("FireGain", 1.8) if gas_mgr else 1.8, 1.8) * 1.2)
		var qm := QuadMesh.new()
		qm.size = Vector2(6.0, 6.0)
		qm.material = mat
		mesh = qm
		center_m = Vector3(0.0, 3.0, 0.0)
		cfg = {
			"mode": "gas",
			"width": 256,
			"height": 256,
			"pressure_iterations": 16,
			"dx": 0.025,
			"relaxation": 0.9,
			"vorticity": 15.0,
			"buoyancy_temperature": 32.0 if temp_enabled else 24.0,
			"buoyancy_density": 2.0 if not temp_enabled else 0.4,
			"density_dissipation": 0.38 if not temp_enabled else 0.65,
			"temperature_dissipation": 1.15 if temp_enabled else 0.9,
			"velocity_dissipation": 0.05,
			"use_fire": temp_enabled,
		}
	elif kind == "shallow_water":
		var sw_init: Resource = mods.get("/NiagaraFluids/Modules/Grid2D/ShallowWater/Grid2D_SW_Init")
		var sw_upd: Resource = mods.get("/NiagaraFluids/Modules/Grid2D/ShallowWater/Grid2D_SW_UpdateSimAttributes")
		var sw_col: Resource = mods.get("/NiagaraFluids/Modules/Grid2D/ShallowWater/Grid2D_SW_UpdateCollisions")
		var set_res: Resource = mods.get("/NiagaraFluids/Modules/Grid2D/Grid2D_SetResolution")
		var use_wh_col := _bool_val(_resolve(_get_ci(sw_col, ["UseWaterHeightForCollision"], false), params, false), false)

		var grid_cm := _vec2(params.get("User.WorldGridSize", params.get("User.World Grid Extents", [1000.0, 1000.0])), Vector2(1000.0, 1000.0))
		if set_res != null:
			var sr_cm := _vec2(_resolve(_get_ci(set_res, ["WorldGridExtents"]), params, grid_cm), grid_cm)
			if sr_cm.x >= 10.0 and sr_cm.y >= 10.0:
				grid_cm = sr_cm
		var size_m := Vector2(maxf(1.0, grid_cm.x * 0.01), maxf(1.0, grid_cm.y * 0.01))

		var max_axis := int(round(_num(params.get("User.ResolutionMaxAxis", params.get("User.NumCellsMaxAxis", 64.0)), 64.0)))
		if set_res != null:
			max_axis = int(round(_num(_resolve(_get_ci(set_res, ["NumCellsMaxAxis", "NumCellsX"]), params, float(max_axis)), float(max_axis))))
		max_axis = clampi(max_axis, 16, 512)
		var max_ext_m := maxf(size_m.x, size_m.y)
		var nx := clampi(int(round(size_m.x / max_ext_m * float(max_axis))), 16, 512)
		var ny := clampi(int(round(size_m.y / max_ext_m * float(max_axis))), 16, 512)
		var dx_m := max_ext_m / float(max_axis)

		var bottom_cm := _num(_resolve(_get_ci(sw_init, ["BottomDepth"], -50.0), params, -50.0), -50.0)
		var rest_h_m := maxf(0.05, absf(bottom_cm) * 0.01)
		var grav_cm := _num(_resolve(_get_ci(sw_upd, ["Gravity"], 980.0), params, 980.0), 980.0)
		var grav_m := maxf(0.1, absf(grav_cm) * 0.01)

		var drop_uv := _vec2(_resolve(_get_ci(sw_init, ["InitialWaterDrop"], [0.5, 0.5]), params, [0.5, 0.5]), Vector2(0.5, 0.5))
		var drop_h_cm := _num(_resolve(_get_ci(sw_init, ["InitialWaterDropHeight"], 100.0), params, 100.0), 100.0)
		var drop_sz_cm := _num(_resolve(_get_ci(sw_init, ["InitialWaterDropSize"], 100.0), params, 100.0), 100.0)
		var init_drop_h_m := (drop_h_cm * 0.01) if drop_sz_cm > 0.1 else 0.0
		var init_drop_rad_uv := ((drop_sz_cm * 0.01) / maxf(max_ext_m, 0.01)) if drop_sz_cm > 0.1 else 0.0

		# Inspect secondary particle collision emitter (e.g. ShallowWaterCollisionParticles) from authored graph.
		var osc_collider := {"enabled": false}
		var osc_emitter: Resource = null
		var part_rad_cm := 100.0
		for item in all_ops:
			var op: Resource = item["op"]
			var mn := str(op.module_name)
			if op.operation_kind == "assignment" and mn == "Particles.ParticleRadius":
				part_rad_cm = _num(_resolve(_get_ci(op, ["value", "Value"], 100.0), params, 100.0), 100.0)
			elif op.operation_kind == "assignment" and mn == "Particles.Position":
				var cspec := _find_cosine_spec(_get_ci(op, ["value", "Value"]), params)
				if bool(cspec.get("enabled", false)):
					osc_collider = cspec
					osc_emitter = item["emitter"]
		if bool(osc_collider.get("enabled", false)):
			osc_collider["radius_m"] = maxf(0.05, part_rad_cm * 0.01)
			osc_collider["world_size_m"] = size_m
			osc_collider["rest_height_m"] = rest_h_m
			if osc_emitter != null:
				for r in osc_emitter.renderers:
					if r != null and str(r.renderer_type) == "MeshRenderer" and not r.mesh_entries.is_empty():
						var me: Resource = r.mesh_entries[0]
						if me != null and me.mesh != null:
							osc_collider["mesh"] = me.mesh
							osc_collider["mesh_scale"] = me.scale if me.get("scale") is Vector3 else Vector3.ONE
							osc_collider["mesh_rotation"] = me.rotation if me.get("rotation") is Vector3 else Vector3.ZERO
							osc_collider["surface_materials"] = r.surface_materials.duplicate()
							if r.material != null:
								osc_collider["override_material"] = r.material
							break

		mat.set_shader_parameter("fluid_mode", 1)
		mat.set_shader_parameter("use_fire", false)
		mat.set_shader_parameter("height_scale", 1.0)
		mat.set_shader_parameter("sw_rest_depth", rest_h_m)
		var pm := PlaneMesh.new()
		pm.size = size_m
		pm.subdivide_width = clampi(nx - 1, 16, 192)
		pm.subdivide_depth = clampi(ny - 1, 16, 192)
		pm.material = mat
		mesh = pm
		# UE Shallow Water plane rests at Z = 0.0 (BottomDepth = -50 cm is below Z = 0).
		center_m = Vector3.ZERO
		cfg = {
			"mode": "shallow_water",
			"width": nx,
			"height": ny,
			"world_size_m": size_m,
			"dx": dx_m,
			"gravity": grav_m,
			"damping": 0.0,
			"friction": 0.001,
			"velocity_dissipation": 0.0,
			"max_velocity": 50.0,
			"use_water_height_for_collision": use_wh_col,
			"rest_height": rest_h_m,
			"foam_decay": 1.2,
			"initial_drop_uv": drop_uv,
			"initial_drop_height_m": init_drop_h_m,
			"initial_drop_radius_uv": init_drop_rad_uv,
			"oscillating_collider": osc_collider,
		}
	else:
		# 2D FLIP (graph-driven domain, resolution, spawn rate, burst box, or nozzle sphere)
		var world_cm := _vec2(params.get("User.WorldGridExtents", params.get("User.World Grid Extents", [1024.0, 512.0])), Vector2(1024.0, 512.0))
		var max_axis := int(round(_num(params.get("User.NumCellsMaxAxis", params.get("User.Num Cells Max Axis", 256.0)), 256.0)))
		var p_iters := int(round(_num(params.get("User.PressureIterations", params.get("User.NumPressureIterations", 15.0)), 15.0)))
		var flip_ratio := 0.85
		var open_faces := 0
		var emit_rate := 0.0
		var burst_count := 0
		var has_box_loc := false
		var box_size_ue := Vector3(500.0, 0.0, 256.0)
		var box_off_ue := Vector3(0.0, 0.0, 150.0)
		var sphere_rad_cm := 50.0
		var sphere_off_ue := Vector3(0.0, 0.0, 200.0)
		var emit_vel_ue := Vector3.ZERO

		for item in all_ops:
			var op: Resource = item["op"]
			var st: Resource = item["stage"]
			var mn := str(op.module_name)
			if mn.contains("Grid2D_SetResolution") or mn.contains("Grid2D_FLIP"):
				var we: Variant = _get_ci(op, ["WorldGridExtents"])
				if we != null:
					world_cm = _vec2(_resolve(we, params, world_cm), world_cm)
				var ma: Variant = _get_ci(op, ["NumCellsMaxAxis"])
				if ma != null:
					max_axis = int(round(_num(_resolve(ma, params, float(max_axis)), float(max_axis))))
				var pi_v: Variant = _get_ci(op, ["NumPressureIterations", "PressureIterations"])
				if pi_v != null:
					p_iters = int(round(_num(_resolve(pi_v, params, float(p_iters)), float(p_iters))))
				var fr_v: Variant = _get_ci(op, ["PICFLIPRatio"])
				if fr_v != null:
					flip_ratio = clampf(_num(_resolve(fr_v, params, flip_ratio), flip_ratio), 0.0, 1.0)
				for bf in [["OpenBoundaryLeft", 1], ["OpenBoundaryRight", 2], ["OpenBoundaryDown", 4], ["OpenBoundaryUp", 8]]:
					var bv: Variant = _get_ci(op, [bf[0]])
					if bv != null and _bool_val(_resolve(bv, params, false), false):
						open_faces |= int(bf[1])
			elif mn.begins_with("SpawnRate"):
				emit_rate = maxf(0.0, _num(_resolve(_get_ci(op, ["SpawnRate"], 0.0), params, 0.0), 0.0))
			elif mn.begins_with("SpawnBurst_Instantaneous"):
				burst_count = maxi(0, int(round(_num(_resolve(_get_ci(op, ["SpawnCount"], 0.0), params, 0.0), 0.0))))
			elif mn.contains("BoxLocation"):
				has_box_loc = true
				box_size_ue = _vec3(_resolve(_get_ci(op, ["BoxSize"], box_size_ue), params, box_size_ue), box_size_ue)
				box_off_ue = _vec3(_resolve(_get_ci(op, ["BoxOffset", "Offset"], box_off_ue), params, box_off_ue), box_off_ue)
			elif mn.contains("SphereLocation"):
				sphere_rad_cm = _num(_resolve(_get_ci(op, ["SphereRadius"], sphere_rad_cm), params, sphere_rad_cm), sphere_rad_cm)
				sphere_off_ue = _vec3(_resolve(_get_ci(op, ["Offset"], sphere_off_ue), params, sphere_off_ue), sphere_off_ue)
			elif op.operation_kind == "assignment" and st.stage_name == "ParticleSpawn" and (mn == "Particles.Velocity" or mn.ends_with(".Velocity")):
				emit_vel_ue = _vec3(_resolve(_get_ci(op, ["value", "Value"], [0.0, 0.0, 0.0]), params, [0.0, 0.0, 0.0]), Vector3.ZERO)
			elif mn.begins_with("AddVelocity"):
				emit_vel_ue += _vec3(_resolve(_get_ci(op, ["Velocity"], [0.0, 0.0, 0.0]), params, [0.0, 0.0, 0.0]), Vector3.ZERO)

		var world_w := maxf(1.0, world_cm.x * 0.01)
		var world_h := maxf(1.0, world_cm.y * 0.01)
		max_axis = clampi(max_axis, 32, 512)
		var max_wh := maxf(world_w, world_h)
		var nx := clampi(int(round(world_w / max_wh * float(max_axis))), 16, 512)
		var ny := clampi(int(round(world_h / max_wh * float(max_axis))), 16, 512)
		p_iters = clampi(p_iters, 4, 128)
		flip_ratio = clampf(flip_ratio, 0.0, 1.0)

		# UE 2D FLIP lies in X (horizontal, +X points screen-left from +Y camera) x Z (vertical, bottom at 0).
		var init_box_min := Vector2.ZERO
		var init_box_max := Vector2.ZERO
		if burst_count > 0 and has_box_loc:
			var cx := world_w * 0.5 - box_off_ue.x * 0.01
			var cy := box_off_ue.z * 0.01
			var hx := absf(box_size_ue.x) * 0.005
			var hy := absf(box_size_ue.z) * 0.005
			init_box_min = Vector2(clampf(cx - hx, 0.02, world_w - 0.02), clampf(cy - hy, 0.02, world_h - 0.02))
			init_box_max = Vector2(clampf(cx + hx, 0.02, world_w - 0.02), clampf(cy + hy, 0.02, world_h - 0.02))

		var emit_pos_m := Vector2(clampf(world_w * 0.5 - sphere_off_ue.x * 0.01, 0.05, world_w - 0.05), clampf(sphere_off_ue.z * 0.01, 0.05, world_h - 0.05))
		var emit_rad_m := maxf(0.02, sphere_rad_cm * 0.01)
		var emit_vel_2d := Vector2(-emit_vel_ue.x * 0.01, emit_vel_ue.z * 0.01)
		var max_parts := clampi(maxi(65536, burst_count + int(ceil(emit_rate * 8.0))), 65536, 262144)

		mat.set_shader_parameter("fluid_mode", 2)
		mat.set_shader_parameter("use_fire", false)
		mat.set_shader_parameter("height_scale", 0.0)
		mat.set_shader_parameter("use_sprite_renderer", true)
		var qm := QuadMesh.new()
		qm.size = Vector2(world_w, world_h)
		qm.material = mat
		mesh = qm
		center_m = Vector3(0.0, world_h * 0.5, 0.0)
		cfg = {
			"mode": "flip",
			"width": nx,
			"height": ny,
			"dx": max_wh / float(max_axis),
			"pressure_iterations": p_iters,
			"world_w": world_w,
			"world_h": world_h,
			"flip_ratio": flip_ratio,
			"gravity": 9.8,
			"max_particles": max_parts,
			"open_faces": open_faces,
			"water_height_uv": 0.0,
			"init_burst_count": burst_count,
			"init_box_min_m": init_box_min,
			"init_box_max_m": init_box_max,
			"emit_rate": emit_rate,
			"emit_pos_m": emit_pos_m,
			"emit_radius_m": emit_rad_m,
			"emit_vel": emit_vel_2d,
		}

	var entry := MeshEntry.new()
	entry.mesh = mesh
	entry.pivot_offset = center_m

	var renderer := Renderer.new()
	renderer.stable_id = name_str + "_Grid2DFluidRenderer"
	renderer.renderer_type = "MeshRenderer"
	renderer.properties.append(_pin("MotionVectorSetting", "Disable"))
	renderer.material = mat
	renderer.mesh_entries = [entry]
	renderer.surface_materials = [mat]

	var em_out := Emitter.new()
	em_out.stable_id = effect.emitters[0].stable_id if not effect.emitters.is_empty() else (name_str + "_Grid2D")
	em_out.display_name = effect.emitters[0].display_name if not effect.emitters.is_empty() else (name_str + "_Grid2D")
	em_out.enabled = true
	em_out.settings = [_pin("SimTarget", "CPUSim"), _pin("LocalSpace", true)]
	em_out.renderers = [renderer]
	em_out.set_meta("grid2d_fluid_config", cfg)
	em_out.stages = [
		_stage("EmitterSpawn", []),
		_stage("EmitterUpdate", [
			_call("EmitterState", {"LifeCycleMode": "Self", "LoopBehavior": "Once", "LoopDurationMode": "Infinite"}),
			_call("SpawnBurst_Instantaneous", {"SpawnCount": 1, "SpawnTime": 0.0, "SpawnGroup": 0}),
		]),
		_stage("ParticleSpawn", [
			_call("V2/InitializeParticle", {"LifetimeMode": "DirectSet", "Lifetime": 1e20, "MeshScaleMode": "NonUniform", "MeshScale": scale_arr}),
		]),
		_stage("ParticleUpdate", []),
	]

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
		if code in ["unsupported_syntax", "simulation_stage", "material_context"]:
			d["severity"] = "info"
		cleaned_diags.append(d)
	cleaned_diags.append({
		"severity": "info",
		"code": "grid2d_fluid",
		"message": "Live Grid2D Fluid translation active (%s)." % kind,
	})
	out.diagnostics = cleaned_diags
	out.emitters = [em_out]
	for idx in range(1, effect.emitters.size()):
		var extra_em: Resource = effect.emitters[idx]
		if not extra_em.enabled:
			out.emitters.append(extra_em)
		else:
			var helper := Emitter.new()
			helper.stable_id = extra_em.stable_id
			helper.display_name = extra_em.display_name
			helper.enabled = true
			helper.settings = [_pin("SimTarget", "CPUSim"), _pin("LocalSpace", true)]
			helper.stages = [
				_stage("EmitterSpawn", []),
				_stage("EmitterUpdate", [_call("EmitterState", {"LifeCycleMode": "Self", "LoopBehavior": "Once", "LoopDurationMode": "Infinite"})]),
				_stage("ParticleSpawn", []),
				_stage("ParticleUpdate", []),
			]
			out.emitters.append(helper)
	return out
