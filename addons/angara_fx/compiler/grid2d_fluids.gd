@tool
extends RefCounted
## Translate stock Grid2D Fluid templates (Gas 2D, Shallow Water 2D, FLIP 2D)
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

static func _vec2(v: Variant, fallback: Vector2) -> Vector2:
	if v is Vector2:
		return v
	if v is Array and v.size() >= 2:
		return Vector2(float(v[0]), float(v[1]))
	return fallback

static func _detect_kind(effect: Resource) -> Dictionary:
	var info := {"kind": "", "modules": {}, "has_spawn_rate": false, "has_spawn_burst": false, "emitter_count": effect.emitters.size()}
	for em in effect.emitters:
		for st in em.stages:
			for op in st.operations:
				if not op.enabled:
					continue
				var mn := str(op.module_name)
				info.modules[mn] = op
				if mn.begins_with("SpawnRate"):
					info["has_spawn_rate"] = true
				elif mn.begins_with("SpawnBurst_Instantaneous"):
					info["has_spawn_burst"] = true
				if mn.contains("Grid2D_SW_Init") or mn.contains("Grid2D_SW_UpdateSimAttributes"):
					info["kind"] = "shallow_water"
				elif mn.contains("Grid2D_FLIP_RasterizeParticles") or mn.contains("Grid2D_FLIP_ParticleUpdate"):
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

	var mods: Dictionary = info["modules"]
	var name_str := str(effect.display_name)
	var mat := Grid2DMaterial.duplicate(false) as ShaderMaterial
	var mesh: Mesh
	var center_m := Vector3.ZERO
	var scale_arr := [1.0, 1.0, 1.0]
	var cfg := {}

	if kind == "gas":
		var gas_mgr: Resource = mods.get("/NiagaraFluids/Functions/General/Fluids_Gas_Manager")
		var use_fire := name_str.to_lower().contains("fire")
		mat.set_shader_parameter("fluid_mode", 0)
		mat.set_shader_parameter("use_fire", use_fire)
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
			"buoyancy_temperature": 32.0 if use_fire else 24.0,
			"buoyancy_density": 2.0 if not use_fire else 0.4,
			"density_dissipation": 0.38 if not use_fire else 0.65,
			"temperature_dissipation": 1.15 if use_fire else 0.9,
			"velocity_dissipation": 0.05,
			"use_fire": use_fire,
		}
	elif kind == "shallow_water":
		var sw_init: Resource = mods.get("/NiagaraFluids/Modules/Grid2D/ShallowWater/Grid2D_SW_Init")
		var drop_uv := _vec2(sw_init.get_input("InitialWaterDrop", [0.5, 0.5]) if sw_init else [0.5, 0.5], Vector2(0.5, 0.5))
		var drop_h := _num(sw_init.get_input("InitialWaterDropHeight", 100.0) if sw_init else 100.0, 100.0)
		var drop_sz := _num(sw_init.get_input("InitialWaterDropSize", 100.0) if sw_init else 100.0, 100.0)
		var has_coll := int(info.get("emitter_count", 1)) > 1 or name_str.contains("Collisions") or drop_sz <= 0.1
		mat.set_shader_parameter("fluid_mode", 1)
		mat.set_shader_parameter("use_fire", false)
		var pm := PlaneMesh.new()
		pm.size = Vector2(6.0, 6.0)
		pm.material = mat
		mesh = pm
		center_m = Vector3(0.0, 0.05, 0.0)
		cfg = {
			"mode": "shallow_water",
			"width": 256,
			"height": 256,
			"dx": 0.15,
			"gravity": 9.81,
			"damping": 0.32,
			"rest_height": 1.0,
			"foam_decay": 1.2,
			"has_particle_collisions": has_coll,
			"drop_uv": drop_uv,
			"drop_height": clampf(drop_h * 0.008, 0.35, 1.4),
			"drop_radius_uv": clampf(drop_sz * 0.0008, 0.06, 0.14),
		}
	else:
		# FLIP 2D (Pool or Hose)
		var is_hose := bool(info.get("has_spawn_rate", false)) and not bool(info.get("has_spawn_burst", false))
		if name_str.to_lower().contains("hose"):
			is_hose = true
		elif name_str.to_lower().contains("pool"):
			is_hose = false
		mat.set_shader_parameter("fluid_mode", 2)
		mat.set_shader_parameter("use_fire", false)
		var qm := QuadMesh.new()
		qm.size = Vector2(8.0, 4.0)
		qm.material = mat
		mesh = qm
		center_m = Vector3(0.0, 2.0, 0.0)
		cfg = {
			"mode": "flip",
			"width": 256,
			"height": 128,
			"pressure_iterations": 20,
			"world_w": 10.24,
			"world_h": 5.12,
			"flip_ratio": 0.85,
			"gravity": 9.81,
			"max_particles": 65536,
			"open_faces": 0,
			"water_height_uv": 0.0 if is_hose else 0.48,
			"is_hose": is_hose,
			"emit_uv": Vector2(0.14, 0.72),
			"emit_radius_uv": 0.05,
			"emit_vel": Vector2(5.5, 0.2),
		}

	var entry := MeshEntry.new()
	entry.mesh = mesh
	entry.pivot_offset = center_m

	var renderer := Renderer.new()
	renderer.stable_id = name_str + "_Grid2DFluidRenderer"
	renderer.renderer_type = "MeshRenderer"
	renderer.material = mat
	renderer.mesh_entries = [entry]
	renderer.surface_materials = [mat]

	var em_out := Emitter.new()
	em_out.stable_id = name_str + "_Grid2D"
	em_out.display_name = name_str + "_Grid2D"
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
	out.source_hash = effect.source_hash
	out.user_parameters = effect.user_parameters
	out.stages = [
		_stage("SystemSpawn", []),
		_stage("SystemUpdate", [_call("SystemState", {"LifeCycleMode": "Self", "LoopBehavior": "Infinite", "LoopDurationMode": "Infinite"})]),
	]
	out.diagnostics = effect.diagnostics.duplicate()
	out.diagnostics.append({
		"severity": "warning",
		"code": "grid2d_fluid",
		"message": "Live Grid2D Fluid translation uses NBNativeGrid2D GPU compute simulation (%s)." % kind,
	})
	out.emitters = [em_out]
	return out
