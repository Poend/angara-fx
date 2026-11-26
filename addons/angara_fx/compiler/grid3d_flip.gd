@tool
extends RefCounted
## Translate stock Grid3D FLIP Liquid systems into a 1-particle unit-cube raymarch carrier
## paired with NBNativeFLIPFluid GPU simulation and smooth Surface SDF rendering.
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

static func _mode(value: Variant) -> String:
	return str(value.get("name", "")) if value is Dictionary else str(value)

static func _vec3(v: Variant, fallback: Vector3) -> Vector3:
	if v is Vector3:
		return v
	if v is Array and v.size() >= 3:
		return Vector3(float(v[0]), float(v[1]), float(v[2]))
	return fallback

static func _num(v: Variant, fallback: float) -> float:
	if v is float or v is int:
		return float(v)
	return fallback

static func _resolve_value(val: Variant, params: Dictionary, fallback: Variant) -> Variant:
	if val is Dictionary:
		var kind := str(val.get("kind", ""))
		if kind == "reference":
			var rname := str(val.get("name", ""))
			if params.has(rname):
				return params[rname]
		elif kind == "call":
			var cname := str(val.get("name", ""))
			var args: Array = val.get("arguments", [])
			if cname == "UniformRangedFloat" or cname == "RandomRangeFloat":
				var mn := -300.0
				var mx := 1500.0
				for a in args:
					if a is Dictionary:
						var an := str(a.get("name", ""))
						if an == "Minimum" and (a.get("value") is float or a.get("value") is int):
							mn = float(a.get("value"))
						elif an == "Maximum" and (a.get("value") is float or a.get("value") is int):
							mx = float(a.get("value"))
				return 0.5 * (mn + mx)
			if cname == "Multiply_Float":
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
			if cname == "ConvertIntToFloat" and not args.is_empty():
				var av: Variant = _resolve_value(args[0].get("value"), params, fallback)
				return _num(av, _num(fallback, 0.0))
	elif val != null:
		return val
	return fallback

static func is_flip_emitter(emitter: Resource) -> bool:
	for st in emitter.stages:
		for op in st.operations:
			if op.enabled and str(op.module_name).contains("Grid3D_FLIP_FLUID_CONTROLS"):
				return true
	return false

static func _is_secondary_flip_emitter(emitter: Resource) -> bool:
	var nm := str(emitter.display_name).to_lower()
	if nm.contains("flip_secondary"):
		return true
	for st in emitter.stages:
		for op in st.operations:
			if op.enabled and str(op.module_name).contains("Grid3D_Secondary"):
				return true
	return false

static func _translate_flip_emitter(source: Resource, params: Dictionary) -> Resource:
	var controls: Resource = null
	var spawn_rate_op: Resource = null
	var spawn_burst_op: Resource = null
	var sphere_loc_op: Resource = null
	var add_vel_op: Resource = null
	var add_cone_op: Resource = null
	var vel_assign_op: Resource = null
	var collider_finder_op: Resource = null
	for st in source.stages:
		for op in st.operations:
			if not op.enabled:
				continue
			var mn := str(op.module_name)
			if mn.contains("Grid3D_FLIP_FLUID_CONTROLS"):
				controls = op
			elif mn.begins_with("SpawnRate"):
				spawn_rate_op = op
			elif mn.begins_with("SpawnBurst_Instantaneous"):
				spawn_burst_op = op
			elif mn.contains("SphereLocation"):
				sphere_loc_op = op
			elif mn.begins_with("AddVelocityInCone"):
				add_cone_op = op
			elif mn.begins_with("AddVelocity"):
				add_vel_op = op
			elif mn.contains("Grid3D_RigidMesh_FindColliders"):
				collider_finder_op = op
			elif op.operation_kind == "assignment" and str(op.target_type).to_lower().contains("vector") and st.stage_name == "ParticleSpawn":
				if str(op.module_name).contains("Velocity"):
					vel_assign_op = op
	if controls == null:
		return null

	var ext_ue := _vec3(_resolve_value(controls.get_input("WorldGridExtents"), params, params.get("User.World Grid Extents", [400.0, 400.0, 400.0])), Vector3(400.0, 400.0, 400.0))
	ext_ue = Vector3(maxf(ext_ue.x, 50.0), maxf(ext_ue.y, 50.0), maxf(ext_ue.z, 50.0))
	var size_m := Vector3(ext_ue.y, ext_ue.z, ext_ue.x) * 0.01
	var center_m := Vector3(0.0, size_m.y * 0.5, 0.0)
	var bmin := Vector3(-size_m.x * 0.5, 0.0, -size_m.z * 0.5)
	var bmax := Vector3(size_m.x * 0.5, size_m.y, size_m.z * 0.5)

	var max_axis_raw := int(_num(_resolve_value(controls.get_input("NumCellsMaxAxis"), params, params.get("User.Num Cells Max Axis", 64)), 64.0))
	var max_axis := clampi(max_axis_raw, 16, 96)
	var max_ext_m := maxf(size_m.x, maxf(size_m.y, size_m.z))
	var nx := clampi(int(round(size_m.x / max_ext_m * float(max_axis))), 8, 96)
	var ny := clampi(int(round(size_m.y / max_ext_m * float(max_axis))), 8, 96)
	var nz := clampi(int(round(size_m.z / max_ext_m * float(max_axis))), 8, 96)

	var render_mult := clampf(_num(_resolve_value(controls.get_input("RenderGridResolutionMult"), params, 2.0), 2.0), 1.5, 2.5)
	var sdf_nx := clampi(int(round(float(nx) * render_mult)), 16, 160)
	var sdf_ny := clampi(int(round(float(ny) * render_mult)), 16, 160)
	var sdf_nz := clampi(int(round(float(nz) * render_mult)), 16, 160)
	var smooth_r := maxi(2, clampi(int(_num(_resolve_value(controls.get_input("SDFSmoothingRadius"), params, 2), 2.0)), 0, 4))

	var water_height_cm := maxf(0.0, _num(_resolve_value(controls.get_input("WaterHeight"), params, params.get("User.Water Height", 0.0)), 0.0))
	var water_height_m := minf(water_height_cm * 0.01, size_m.y * 0.92)
	var flip_ratio := clampf(_num(_resolve_value(controls.get_input("PICFLIPRatio"), params, 0.75), 0.75), 0.0, 1.0)
	var p_iters := clampi(int(_num(_resolve_value(controls.get_input("PressureIterations"), params, params.get("User.Pressure Iterations", 40)), 40.0)), 12, 48)
	var particles_per_cell := clampi(int(_num(params.get("User.Particles Per Cell", 6), 6.0)), 2, 8)

	var nozzle_pos_m := Vector3(0.0, size_m.y * 0.6, 0.0)
	var nozzle_radius_m := 0.5
	if sphere_loc_op != null:
		nozzle_radius_m = maxf(0.08, _num(_resolve_value(sphere_loc_op.get_input("SphereRadius"), params, 50.0), 50.0) * 0.01)
		var off_ue := _vec3(_resolve_value(sphere_loc_op.get_input("Offset"), params, [0.0, 0.0, 0.0]), Vector3.ZERO)
		nozzle_pos_m = Vector3(off_ue.y, off_ue.z, -off_ue.x) * 0.01

	var emit_rate := 0.0
	if spawn_rate_op != null:
		emit_rate = maxf(0.0, _num(_resolve_value(spawn_rate_op.get_input("SpawnRate"), params, 0.0), 0.0))
		# Keep continuous GPU hose particle budget fast and dense for interactive 60+ FPS.
		if emit_rate > 12000.0:
			emit_rate = 12000.0

	var burst_count := 0
	var burst_time := 0.0
	if spawn_burst_op != null:
		burst_count = clampi(int(_num(_resolve_value(spawn_burst_op.get_input("SpawnCount"), params, 0), 0.0)), 0, 45000)
		burst_time = maxf(0.0, _num(_resolve_value(spawn_burst_op.get_input("SpawnTime"), params, 0.0), 0.0))

	var emit_vel_m := Vector3.ZERO
	var cone_angle_deg := 0.0
	var cone_speed_min := 0.0
	var cone_speed_max := 0.0
	if vel_assign_op != null:
		var vval: Variant = vel_assign_op.get_input("Value")
		var v_ue := _vec3(_resolve_value(vval, params, [0.0, 0.0, 0.0]), Vector3.ZERO)
		emit_vel_m = Vector3(v_ue.y, v_ue.z, -v_ue.x) * 0.01
	elif add_vel_op != null:
		var v_ue := _vec3(_resolve_value(add_vel_op.get_input("Velocity"), params, [0.0, 0.0, 0.0]), Vector3.ZERO)
		emit_vel_m = Vector3(v_ue.y, v_ue.z, -v_ue.x) * 0.01
	if add_cone_op != null:
		var axis_ue := _vec3(_resolve_value(add_cone_op.get_input("ConeAxis"), params, [1.0, 0.0, 0.0]), Vector3(1, 0, 0))
		var axis_g := Vector3(axis_ue.y, axis_ue.z, -axis_ue.x)
		if axis_g.length() > 0.001:
			axis_g = axis_g.normalized()
		else:
			axis_g = Vector3(0.0, 0.6, -0.8).normalized()
		cone_angle_deg = _num(_resolve_value(add_cone_op.get_input("ConeAngle"), params, 35.0), 35.0)
		var vraw: Variant = add_cone_op.get_input("VelocityStrength")
		var vavg := _num(_resolve_value(vraw, params, 600.0), 600.0)
		cone_speed_min = vavg * 0.005
		cone_speed_max = vavg * 0.013
		if vraw is Dictionary and str(vraw.get("kind", "")) == "call" and str(vraw.get("name", "")) in ["UniformRangedFloat", "RandomRangeFloat"]:
			var mn_r := 0.0
			var mx_r := vavg
			for a in vraw.get("arguments", []):
				if a is Dictionary:
					var an := str(a.get("name", ""))
					if an == "Minimum" and (a.get("value") is float or a.get("value") is int):
						mn_r = float(a.get("value"))
					elif an == "Maximum" and (a.get("value") is float or a.get("value") is int):
						mx_r = float(a.get("value"))
			cone_speed_min = clampf(mn_r * 0.01, 1.0, 4.5)
			cone_speed_max = clampf(mx_r * 0.01, cone_speed_min + 1.5, 6.8)
		emit_vel_m = axis_g * (0.5 * (cone_speed_min + cone_speed_max))

	# Build a 1-particle unit-cube carrier mesh; MODEL_MATRIX scales BoxMesh(1,1,1) to size_m
	# and MeshEntry.pivot_offset positions it at center_m so grid3d_water_surface.gdshader raymarches [bmin, bmax].
	var mat := WaterSurfaceMaterial.duplicate(false) as ShaderMaterial
	mat.set_shader_parameter("surface_opacity", 0.04)
	mat.set_shader_parameter("base_color", Vector3(0.06, 0.44, 0.68))
	mat.set_shader_parameter("whitewater", 1.0)
	mat.set_shader_parameter("absorption", Vector4(0.78, 0.18, 0.045, 0.085))
	mat.set_shader_parameter("scattering", Vector4(0.10, 0.58, 0.76, 0.24))
	mat.set_shader_parameter("water_specular", 0.92)
	mat.set_shader_parameter("surface_roughness", 0.022)
	mat.set_shader_parameter("refraction_strength", 0.055)
	var box := BoxMesh.new()
	box.size = Vector3.ONE
	box.material = mat

	var entry := MeshEntry.new()
	entry.mesh = box
	# In MeshEntry pivot_space == 0, renderer_player multiplies pivot_offset by MeshScale (size_m).
	entry.pivot_offset = Vector3(0.0, 0.5, 0.0)

	var renderer := Renderer.new()
	renderer.stable_id = source.display_name + "_FLIPSurface"
	renderer.renderer_type = "MeshRenderer"
	renderer.material = mat
	renderer.mesh_entries = [entry]
	renderer.surface_materials = [mat]

	var out := Emitter.new()
	out.stable_id = source.stable_id
	out.display_name = source.display_name
	out.enabled = source.enabled
	out.settings = [_pin("SimTarget", "CPUSim"), _pin("LocalSpace", true)]
	out.renderers = [renderer]
	out.set_meta("host_volume_carrier", true)
	out.set_meta("gas_domain", AABB(bmin, size_m))
	out.set_meta("flip3d_config", {
		"nx": nx, "ny": ny, "nz": nz,
		"bounds_min": bmin, "bounds_max": bmax,
		"gravity": Vector3(0.0, -9.81, 0.0),
		"flip_ratio": flip_ratio,
		"pressure_iterations": p_iters,
		"extrapolate_iterations": 2,
		"relaxation": 0.9,
		"water_height_m": water_height_m,
		"particles_per_cell": particles_per_cell,
		"max_particles": 180000,
		"emit_rate": emit_rate,
		"burst_count": burst_count,
		"burst_time": burst_time,
		"nozzle_pos": nozzle_pos_m,
		"nozzle_radius": nozzle_radius_m,
		"emit_vel": emit_vel_m,
		"cone_angle_deg": cone_angle_deg,
		"cone_speed_min": cone_speed_min,
		"cone_speed_max": cone_speed_max,
		"surface_sdf": {
			"size": Vector3i(sdf_nx, sdf_ny, sdf_nz),
			"smoothing_radius": smooth_r,
			"half_bandwidth": 3,
			"particle_size_multiplier": maxf(1.38, _num(_resolve_value(controls.get_input("SDFParticleSizeMult"), params, 1.38), 1.38)),
			"axis_order": Vector3i(0, 1, 2),
		},
	})

	if collider_finder_op != null and _resolve_value(collider_finder_op.get_input("FindColliders"), params, true) == true:
		var qraw: Variant = _resolve_value(collider_finder_op.get_input("CollisionQuery"), params, params.get("User.Collide_Meshes", {}))
		if qraw is String:
			qraw = JSON.parse_string(qraw)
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
	out.diagnostics = effect.diagnostics.duplicate()
	out.diagnostics.append({
		"severity": "warning",
		"code": "grid3d_flip",
		"message": "Live Grid3D FLIP translation uses NBNativeFLIPFluid GPU P2G/SOR/G2P and Surface SDF single-layer water raymarching."
	})
	for emitter in effect.emitters:
		if not emitter.enabled:
			out.emitters.append(emitter)
		elif is_flip_emitter(emitter):
			var tr := _translate_flip_emitter(emitter, params)
			if tr == null:
				return effect
			out.emitters.append(tr)
		elif _is_secondary_flip_emitter(emitter):
			var off := Emitter.new()
			off.stable_id = emitter.stable_id
			off.display_name = emitter.display_name
			off.enabled = false
			off.settings = emitter.settings
			out.emitters.append(off)
		else:
			out.emitters.append(emitter)
	return out
