@tool
extends RefCounted
## Translate the stock density-only Niagara Fluids graph to the live gas solver.
## Compilation uses new stage containers so the editor keeps the full source graph.
const Effect = preload("../document/nb_effect.gd")
const Emitter = preload("../document/nb_emitter.gd")
const Stage = preload("../document/nb_stage.gd")
const Module = preload("../document/nb_module.gd")
const InputValue = preload("../document/nb_input.gd")
const Renderer = preload("../document/nb_renderer.gd")
const MeshEntry = preload("../document/nb_mesh_entry.gd")
const DensityMaterial = preload("../materials/grid3d_density.tres")
const GRID := "/NiagaraFluids/Modules/Grid3D/Grid3D_"
const FLUID := "/NiagaraFluids/Modules/Particles/SetFluidSourceAttributes"
const CONTROLS := "Emitter.Grid3D_GAS_CONTROLS_SPAWN."
const SIDES := {"Left":"-X","Right":"+X","Back":"-Y","Front":"+Y","Bottom":"-Z","Top":"+Z"}
const PARTICLE_MODULES := ["EmitterState","SpawnRate","V2/InitializeParticle","ShapeLocation","ParticleState",
	"ScaleSpriteSize","VortexForce","Drag","V2/CurlNoiseForce","SolveForcesAndVelocity",FLUID]

static func _mode(value: Variant) -> String:
	return str(value.get("name","")) if value is Dictionary else str(value)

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

static func _assign(key: String, value: Variant, type: String) -> Resource:
	var op := _call(key, {})
	op.operation_kind = "assignment"
	op.target_type = type
	op.inputs.append(_pin("Value", value, type))
	return op

static func _stage(key: String, ops: Array) -> Resource:
	var st := Stage.new()
	st.stage_name = key
	st.operations.assign(ops)
	return st

static func _resolve(value: Variant, parameters: Dictionary, fallback: Variant = null) -> Variant:
	if value is Dictionary and str(value.get("kind", "")) == "reference":
		var ref_name := str(value.get("name", ""))
		if parameters.has(ref_name):
			return parameters[ref_name]
		var trimmed := "User." + ref_name.trim_prefix("User.")
		if parameters.has(trimmed):
			return parameters[trimmed]
	elif value != null:
		return value
	return fallback

static func _num(value: Variant, parameters: Dictionary, fallback: float) -> float:
	var r: Variant = _resolve(value, parameters, fallback)
	if r is float or r is int:
		return float(r)
	return fallback

static func _gas_emitter_particles_supported(emitter: Resource) -> bool:
	for st in emitter.stages:
		for op in st.operations:
			if not op.enabled:
				continue
			if str(op.module_name).begins_with(FLUID + "@4.") or str(op.module_name).contains("Grid3D_Gas_ColoredSmoke_SpinPosition") or str(op.module_name).begins_with("StaticMeshLocation"):
				return true
	return false

static func _supported_particles(emitter: Resource) -> bool:
	if _mode(emitter.get_input("SimTarget")) not in ["GPU","GPUComputeSim"]: return false
	for renderer in emitter.renderers:
		if renderer.enabled and renderer.renderer_type != "SpriteRenderer":
			if renderer.renderer_type == "MeshRenderer" and _gas_emitter_particles_supported(emitter):
				continue
			return false
	if _gas_emitter_particles_supported(emitter):
		return true
	for stage in emitter.stages:
		if stage.stage_name not in ["EmitterSpawn","EmitterUpdate","ParticleSpawn","ParticleUpdate"]: return false
		for op in stage.operations:
			if not op.enabled: continue
			if op.module_name not in PARTICLE_MODULES: return false
			if op.module_name == FLUID and op.get_input("WritetoDataChannel", false) != false: return false
			if op.module_name == "ShapeLocation":
				for pair in [["ShapePrimitive","Torus"],["TorusMode","Torus"],["TorusDistributionMode","Random"],
						["OffsetMode","None"],["ScaleMode","Default"],["RotationMode","AxisAngle"],
						["RotationCoordinateSpace","Local"],["RotationAngleType","NormalizedAngle"],["ApplyToParticlePosition","Apply"]]:
					if _mode(op.get_input(pair[0])) != pair[1]: return false
	return true

static func _particles(source: Resource) -> Resource:
	var out := Emitter.new()
	out.stable_id = source.stable_id
	out.display_name = source.display_name
	out.enabled = source.enabled
	out.settings = source.settings
	if _gas_emitter_particles_supported(source):
		out.settings = [_pin("SimTarget", "GPUComputeSim"), _pin("LocalSpace", true)]
		out.renderers = []
		var is_colored_smoke := false
		var is_burst := false
		var spawn_rate := 4000.0
		var burst_count := 1000
		var spin_offset := Vector3(0.0, 0.0, 335.0)
		var spin_radius := 100.0
		var spin_axis := Vector3(0.0, 1.0, 0.0)
		var has_temp := false
		for st in source.stages:
			for op in st.operations:
				if not op.enabled:
					continue
				var mn := str(op.module_name)
				if mn.begins_with("SpawnRate"):
					var sr: Variant = op.get_input("SpawnRate", 4000.0)
					if sr is float or sr is int:
						spawn_rate = clampf(float(sr), 100.0, 6000.0)
				elif mn.begins_with("SpawnBurst_Instantaneous"):
					is_burst = true
					var bc: Variant = op.get_input("SpawnCount", 1000)
					if bc is int or bc is float:
						burst_count = clampi(int(bc), 64, 2048)
				elif mn.contains("Grid3D_Gas_ColoredSmoke_SpinPosition"):
					is_colored_smoke = true
					var off: Variant = op.get_input("Offset", [0.0, 0.0, 335.0])
					if off is Array and off.size() >= 3:
						spin_offset = Vector3(float(off[0]), float(off[1]), float(off[2]))
					var r: Variant = op.get_input("Radius", 100.0)
					if r is float or r is int:
						spin_radius = float(r)
					var ax: Variant = op.get_input("Axis", [0.0, 1.0, 0.0])
					if ax is Array and ax.size() >= 3:
						spin_axis = Vector3(float(ax[0]), float(ax[1]), float(ax[2])).normalized()
				elif mn.begins_with(FLUID):
					var tv: Variant = op.get_input("Temperature", 0.0)
					if (tv is float or tv is int) and float(tv) > 0.01:
						has_temp = true
					elif tv is Dictionary:
						has_temp = true
		if is_colored_smoke:
			var hue_color := {
				"kind": "call",
				"name": "HueShiftLinearColor",
				"arguments": [
					{"name": "Color", "value": [1.5, 0.12, 0.06, 1.0]},
					{"name": "HueShift", "value": {"kind": "call", "name": "ReturnNormalizedExecIndex", "arguments": []}},
				],
			}
			var shifted_pos := {
				"kind": "call",
				"name": "Add_Vector",
				"arguments": [
					{"name": "A", "value": {"kind": "reference", "name": "Particles.Position"}},
					{"name": "B", "value": [spin_offset.x, spin_offset.y, spin_offset.z]},
				],
			}
			out.stages = [
				_stage("EmitterSpawn", []),
				_stage("EmitterUpdate", [
					_call("EmitterState", {"LifeCycleMode": "Self", "LoopBehavior": "Infinite", "LoopDurationMode": "Infinite"}),
					_call("SpawnBurst_Instantaneous", {"SpawnCount": 260, "SpawnTime": 0.0, "SpawnGroup": 0}),
				]),
				_stage("ParticleSpawn", [
					_call("V2/InitializeParticle", {"LifetimeMode": "DirectSet", "Lifetime": 12.0, "SpriteSizeMode": "Uniform", "UniformSpriteSize": 32.0, "ColorMode": "DirectSet", "Color": hue_color, "MeshScaleMode": "NonUniform", "MeshScale": [1, 1, 1]}),
					_call("TorusLocation", {"LargeRadius": 65.0, "HandleRadius": 22.0, "SurfacePosition": 0.5, "AlignTorusWithAxis": true, "TorusAxis": [spin_axis.x, spin_axis.y, spin_axis.z], "NormalizedAngleAroundTorusAxis": 0.0, "CoordinateSpace": "Local"}),
					_assign("Particles.Position", shifted_pos, "Vector"),
				]),
				_stage("ParticleUpdate", [
					_call("ParticleState@1.1", {"KillParticlesWhenLifetimeHasElapsed": false}),
					_call("VortexForce@1.1", {"VortexAxis": [spin_axis.x, spin_axis.y, spin_axis.z], "VortexAxisCoordinateSpace": "Local", "VortexOrigin": [spin_offset.x, spin_offset.y, spin_offset.z], "OriginCoordinateSpace": "Local", "VortexForceAmount": 320.0, "OriginPullAmount": 140.0}),
					_call("V2/CurlNoiseForce@1.2", {"NoiseStrength": 150.0, "NoiseFrequency": 0.014}),
					_call("Drag", {"Drag": 1.6}),
					_call("SolveForcesAndVelocity", {"WritetoIntrinsicProperties": true}),
					_call(FLUID + "@3.0", {"Density": 0.14, "Temperature": 0.0, "Velocity": {"kind": "reference", "name": "Particles.Velocity"}, "VelocityScale": 1.0, "Divergence": 0.0, "Color": {"kind": "reference", "name": "Particles.Color"}, "Radius": 30.0}),
				]),
			]
		else:
			out.stages = [
				_stage("EmitterSpawn", []),
				_stage("EmitterUpdate", [
					_call("EmitterState", {"LifeCycleMode": "Self", "LoopBehavior": "Infinite", "LoopDurationMode": "Infinite"}),
					_call("SpawnRate", {"SpawnRate": minf(spawn_rate, 1200.0)}),
				]),
				_stage("ParticleSpawn", [
					_call("V2/InitializeParticle", {"LifetimeMode": "DirectSet", "Lifetime": 0.10, "SpriteSizeMode": "Uniform", "UniformSpriteSize": 16.0, "ColorMode": "DirectSet", "Color": [1.0, 0.75, 0.35, 1.0], "MeshScaleMode": "NonUniform", "MeshScale": [1, 1, 1]}),
					_call("BoxLocation", {"BoxSize": [30.0, 30.0, 14.0], "BoxOffset": [0.0, 0.0, 22.0], "CoordinateSpace": "Local"}),
					_call("AddVelocity@1.0", {"Velocity": [0.0, 0.0, 145.0], "ScaleAddedVelocity": [1.0, 1.0, 1.0], "CoordinateSpace": "Local"}),
				]),
				_stage("ParticleUpdate", [
					_call("ParticleState@1.1", {"KillParticlesWhenLifetimeHasElapsed": true}),
					_call("V2/CurlNoiseForce@1.2", {"NoiseStrength": 640.0, "NoiseFrequency": 0.048}),
					_call("Drag", {"Drag": 1.6}),
					_call("SolveForcesAndVelocity", {"WritetoIntrinsicProperties": true}),
					_call(FLUID + "@3.0", {"Density": 0.22, "Temperature": 0.11 if has_temp else 0.0, "Velocity": {"kind": "reference", "name": "Particles.Velocity"}, "VelocityScale": 1.0, "Divergence": 0.0, "Color": {"kind": "reference", "name": "Particles.Color"}, "Radius": 14.0}),
				]),
			]
		return out
	out.renderers = source.renderers
	if not source.source_rng_contracts.is_empty():
		out.source_rng_contracts = source.source_rng_contracts
		out.set_meta(&"niagara_particle_source_document", source)
	for stage in source.stages:
		var st: Resource = stage.duplicate(false)
		st.operations = stage.operations.duplicate()
		for i in st.operations.size():
			var op: Resource = st.operations[i]
			var name: String = op.module_name
			if name == "ShapeLocation" and _mode(op.get_input("ShapePrimitive")) == "Torus":
				var torus := _call("TorusLocation",{
					"LargeRadius":op.get_input("LargeRadius"),"HandleRadius":op.get_input("HandleRadius"),
					"SurfacePosition":op.get_input("SurfaceDistribution",0.0),
					"UDistribution":op.get_input("UDistribution",0.0),"VDistribution":op.get_input("VDistribution",0.0),
					"AlignTorusWithAxis":true,"TorusAxis":op.get_input("RotationAxis"),
					"NormalizedAngleAroundTorusAxis":op.get_input("RotationAngle",0.0),
					"CoordinateSpace":"Local"})
				torus.stable_id = op.stable_id
				torus.alias_name = op.alias_name if not op.alias_name.is_empty() else name.get_file()
				torus.enabled = op.enabled
				st.operations[i] = torus
			elif name in ["ParticleState", "V2/CurlNoiseForce", FLUID]:
				var alias: Resource = op.duplicate(false)
				alias.module_name = name + { "ParticleState":"@1.1", "V2/CurlNoiseForce":"@1.2", FLUID:"@3.0" }[name]
				st.operations[i] = alias
		out.stages.append(st)
	return out

static func _volume_renderer(original: Resource, size: Vector3, center: Vector3, controls: Resource, has_color: bool = false, temp_mode: int = 0) -> Resource:
	var material := DensityMaterial.duplicate(false) as ShaderMaterial
	material.set_shader_parameter("box_size", size)
	var color: Variant = controls.get_input("SmokeColor", [1,1,1,1])
	var albedo := float(controls.get_input("DensityAlbedo", 1.0))
	if not has_color and temp_mode == 0 and albedo < 0.5:
		albedo = 0.65
	material.set_shader_parameter("smoke_color", Color(color[0], color[1], color[2], color[3]) * albedo)
	var dgain := float(controls.get_input("DensityGain", 1.0 if temp_mode == 0 else 0.0))
	if has_color:
		dgain = minf(dgain, 0.12)
	material.set_shader_parameter("density_gain", dgain)
	material.set_shader_parameter("step_factor", 0.55 if (has_color or temp_mode > 0) else float(original.get_input("StepFactor", 1.0)))
	material.set_shader_parameter("shadow_step_factor", original.get_input("ShadowStepFactor", 2.0))
	var interval: Variant = controls.get_input("DensityRange", [0,1])
	material.set_shader_parameter("density_range", Vector2(interval[0], interval[1]))
	material.set_shader_parameter("use_color_grid", has_color)
	material.set_shader_parameter("temperature_mode", temp_mode)
	if temp_mode > 0:
		var fc: Variant = controls.get_input("FireColor", [1.0, 0.65, 0.25, 1.0])
		if fc is Array and fc.size() >= 4:
			material.set_shader_parameter("fire_color", Color(float(fc[0]), float(fc[1]), float(fc[2]), float(fc[3])))
		material.set_shader_parameter("temperature_gain", float(controls.get_input("TemperatureColorGain", controls.get_input("TemperatureGain", 1.0))))
		material.set_shader_parameter("temperature_opacity_gain", float(controls.get_input("TemperatureOpacityGain", 1.0)))
		var trange: Variant = controls.get_input("TemperatureRange", [0.0, 1.0])
		if trange is Array and trange.size() >= 2:
			material.set_shader_parameter("temperature_range", Vector2(float(trange[0]), float(trange[1])))
	var mesh := BoxMesh.new()
	mesh.size = size
	mesh.material = material
	var entry := MeshEntry.new()
	entry.mesh = mesh
	entry.pivot_offset = center
	var renderer := Renderer.new()
	renderer.stable_id = original.stable_id
	renderer.renderer_type = "MeshRenderer"
	renderer.material = material
	renderer.mesh_entries = [entry]
	renderer.surface_materials = [material]
	var bindings := [
		{"niagaraVariable":{"name":"Emitter.SimRT"},"niagaraChildVariable":{"name":"None"},"materialParameterName":"SimRT"},
		{"niagaraVariable":{"name":"Emitter.DensityOccupancy"},"niagaraChildVariable":{"name":"None"},"materialParameterName":"density_occupancy"},
		{"niagaraVariable":{"name":"Emitter.InscatteringVolume"},"niagaraChildVariable":{"name":"None"},"materialParameterName":"inscattering_rt"},
	]
	if has_color:
		bindings.append({"niagaraVariable":{"name":"Emitter.ColorVolume"},"niagaraChildVariable":{"name":"None"},"materialParameterName":"color_rt"})
	renderer.properties = [_pin("MaterialParameters", JSON.stringify({"attributeBindings": bindings}))]
	return renderer

## Niagara advances its global GPU random counter for every scheduled stage iteration.
## Resolve the exported loops for the density graph that _gas accepts.
static func _dispatch_counts(source: Resource, pressure: Variant, debug_collision: Variant) -> Vector2i:
	var schedule: Dictionary = source.source_rng_contracts.get("gpu_dispatch_schedule", {})
	if schedule.is_empty() or not (pressure is float or pressure is int) or not debug_collision is bool:
		return Vector2i.ZERO
	var enabled := {"UseRasterGridSource":true, "UseRasterizationGridSource":false, "UseEmitterParticleSource":true,
		"UseNDCParticleSource":false, "UseScatter":false, "WriteAttributesToRT":true, "UseBaker":false,
		"UseDebugSlice":false, "DebugCollisionVolume":debug_collision}
	var stages: Array = schedule.get("stages", [])
	var counts := Vector2i.ZERO
	var prefix: String = source.display_name + "."
	for loop in schedule.get("loops", []):
		var first := int(loop.first)
		var last := int(loop.last)
		if loop.has("count_binding") or first < 0 or last < first or last >= stages.size(): return Vector2i.ZERO
		for index in range(first, last + 1):
			var stage: Dictionary = stages[index]
			if stage.has("enabled_binding"):
				var flag := str(stage.enabled_binding).trim_prefix(prefix)
				if not enabled.has(flag): return Vector2i.ZERO
				if not enabled[flag]: continue
			var iterations := int(stage.iterations)
			if stage.has("iteration_binding"):
				if str(stage.iteration_binding).trim_prefix(prefix) != "OVERRIDE.PressureSolveIterations": return Vector2i.ZERO
				iterations = int(pressure)
			if stage.direct and stage.name != "Solve Pressure": return Vector2i.ZERO
			var dispatches := clampi(iterations, 0, 65535) * clampi(int(loop.count), 0, 65535)
			if stage.reset: counts.x += dispatches
			if stage.update: counts.y += dispatches
	return counts

static func _gas(source: Resource, volume: Resource, parameters: Dictionary, effect_display_name: String = "") -> Resource:
	var modules := {}
	var sim: Array[Resource] = []
	var splat: Resource
	for stage in source.stages:
		if stage.stage_name.begins_with("SimulationStage:"):
			sim.append(stage)
		for op in stage.operations:
			if op.enabled and op.module_name.begins_with(GRID):
				modules[op.module_name.trim_prefix(GRID)] = op
				if op.module_name == GRID+"Gas_SplatParticleDataIntoRasterGrid" and op.get_input("ParticleSourceType",-1) == 0:
					splat = op
	for name in ["Gas_InitializeEmitter","Gas_QualityOverrides","Gas_InitializeBakerTools","Gas_InitializeMaterialControls","Gas_MaterialControls","Gas_InitializeParticleSource","Gas_UpdateEmitter","Gas_Buoyancy","VorticityConfinementForce","ComputeBoundary"]:
		if not modules.has(name): return null
	var init: Resource = modules.Gas_InitializeEmitter
	var reader: Resource = modules.Gas_InitializeParticleSource
	var quality: Resource = modules.Gas_QualityOverrides
	var has_temp: bool = init.get_input("Temperature", false) == true
	var has_color: bool = init.get_input("Color", false) == true
	var use_emitter_source: bool = reader.get_input("UseEmitterSource", true) == true
	var is_stock_density_only: bool = (not has_temp and not has_color and use_emitter_source and _mode(modules.Gas_InitializeMaterialControls.get_input("RenderTemperature")) == "None")
	if init.get_input("Density") != true or _mode(init.get_input("DebugSliceAttribute")) != "Off":
		return null
	if reader.get_input("UseDataChannelSource") != false or modules.Gas_InitializeBakerTools.get_input("BakerMode") != 0:
		return null
	var render_density_mode := _mode(modules.Gas_InitializeMaterialControls.get_input("RenderDensity"))
	var render_temp_mode := _mode(modules.Gas_InitializeMaterialControls.get_input("RenderTemperature"))
	if render_density_mode not in ["Linear", "None"] or render_temp_mode not in ["None", "BlackBody", "Linear", "Curve"]:
		return null
	if is_stock_density_only:
		for renderer in source.renderers:
			if renderer.enabled and renderer != volume:
				if renderer.renderer_type != "MeshRenderer" or not str(renderer.get_input("OverrideMaterials","")).contains("/MI_DebugVolumeSlice."): return null
	var ext: Variant = _resolve(init.get_input("WorldSize"), parameters, [200.0, 200.0, 400.0])
	var dim: Variant = _resolve(quality.get_input("ResolutionMaxAxis"), parameters, 96)
	var requested: Variant = parameters.get("User.ResolutionMaxAxis",0)
	if (requested is float or requested is int) and requested > 0: dim = requested
	if not is_stock_density_only and (dim is int or dim is float):
		dim = clampi(int(dim), 32, 128)
	var bounds: Variant = parameters.get("User.WorldSpaceSize")
	if bounds is Vector3: bounds = [bounds.x, bounds.y, bounds.z]
	if bounds is Array and bounds.size() == 3 and bounds[0] > 0 and bounds[1] > 0 and bounds[2] > 0:
		ext = bounds
	var pivot: Variant = modules.Gas_UpdateEmitter.get_input("LocalPivot")
	if ext is Vector3: ext = [ext.x, ext.y, ext.z]
	if pivot is Vector3: pivot = [pivot.x, pivot.y, pivot.z]
	if not ext is Array or ext.size() != 3 or not (dim is int or dim is float): return null
	if use_emitter_source and not splat: return null
	if not pivot is Array or pivot.size() != 3 or _mode(modules.Gas_UpdateEmitter.get_input("PivotSpace")) != "Unit": return null
	var center := Vector3(ext[0]*pivot[0], ext[1]*pivot[1], ext[2]*pivot[2])
	var out := Emitter.new()
	out.display_name = source.display_name
	out.stable_id = source.stable_id
	out.enabled = source.enabled
	out.settings = source.settings
	out.set_meta("host_volume_carrier", true)
	if has_temp:
		out.set_meta("gas_has_temperature", true)
	if has_color:
		out.set_meta("gas_has_color", true)
	var dispatches := _dispatch_counts(source, quality.get_input("PressureSolveIterations"), init.get_input("DebugCollisionVolume", false))
	if dispatches != Vector2i.ZERO:
		out.set_meta(&"niagara_grid_dispatch_counts", dispatches)
	var size_m := Vector3(ext[1], ext[2], ext[0]) * 0.01
	var center_m := Vector3(center.y, center.z, -center.x) * 0.01
	out.set_meta("gas_domain", AABB(center_m - size_m * 0.5, size_m))
	var finder: Resource = modules.get("RigidMesh_FindColliders@2.0",modules.get("RigidMesh_FindColliders"))
	var mesh_input: Variant = modules.ComputeBoundary.get_input("UseMeshCollisions",false)
	var mesh_enabled: bool = mesh_input if mesh_input is bool else _mode(mesh_input) == "Emitter.Grid3D_RigidMesh_FindColliders.FindColliders"
	var discover: Variant = finder.get_input("FindColliders",false) if finder else false
	if mesh_enabled and discover is bool and discover:
		var config: Variant = finder.get_input("CollisionQuery", {})
		if config is String:
			config = JSON.parse_string(config)
		if config is Dictionary and not config.get("UseComplexCollisions",false) and not config.get("bFilterByObjectType",false) and config.get("SourceActors",[]).is_empty():
			out.set_meta("fluid_collision_query",config)
			out.set_meta("collision_uses_mesh_distance_fields",modules.ComputeBoundary.get_input("UseMeshDistanceFields",false) == true)
	out.set_meta("volume_renderer_id", volume.stable_id)
	var domain_cm := {"valid":true, "min_cm":[], "max_cm":[]}
	for i in 3:
		domain_cm.min_cm.append(center[i] - float(ext[i]) * 0.5)
		domain_cm.max_cm.append(center[i] + float(ext[i]) * 0.5)
	out.set_meta("programmable_bounds_cm", domain_cm)
	var controls: Resource = modules.Gas_MaterialControls
	var drange: Variant = controls.get_input("DensityRange", [0, 1])
	var r0 := float(drange[0]) if drange is Array and drange.size() >= 2 else 0.0
	var r1 := float(drange[1]) if drange is Array and drange.size() >= 2 else 1.0
	if has_color:
		r0 = 0.0
		r1 = 1.0
	var base_w2l := [-center.x, -center.y, -center.z, 1.0]
	var ops := [_assign("Emitter.SimRT", "{}", "DI<RenderTargetVolume>"),
		_assign("Emitter.WorldRenderGridScale",ext,"Vector"),
		_assign("Emitter.WorldToLocal3",base_w2l,"Vector4"),
		_assign(CONTROLS+"MaxResolution",dim,"float"),
		_assign(CONTROLS+"AttributeResolutionMultiplier",quality.get_input("AttributeResolutionMultiplier",1.0),"float"),
		_assign(CONTROLS+"RenderWriteDensityThreshold",controls.get_input("RenderWriteDensityThreshold",0.005),"float"),
		_assign(CONTROLS+"RenderDensityGain",controls.get_input("DensityGain",1.0 if render_density_mode == "Linear" else 0.0),"float"),
		_assign(CONTROLS+"RenderDensityOffset",r0,"float"),
		_assign(CONTROLS+"RenderDensityRange",maxf(0.00001, r1 - r0),"float"),
		_assign("Emitter.OVERRIDE.ShadowQuality",clampf(1.0 / maxf(0.05, float(volume.get_input("ShadowStepFactor", 2.0))), 0.05, 4.0),"float"),
		_assign(CONTROLS+"MaxDensitySource",float(_mode(reader.get_input("AttributesCompMode")) == "Max"),"float"),
		_assign(CONTROLS+"MaxVelocitySource",float(_mode(reader.get_input("VelocityCompMode")) == "Max"),"float"),
		_assign("Emitter.OVERRIDE.PressureSolveIterations",quality.get_input("PressureSolveIterations", 10),"float"),
		_assign(CONTROLS+"Gravity",_resolve(modules.Gas_UpdateEmitter.get_input("Gravity"), parameters, [0.0, 0.0, -980.0]),"Vector"),
		_assign(CONTROLS+"VorticityConfinement",_resolve(modules.VorticityConfinementForce.get_input("VorticityMult"), parameters, 10.0),"float")]
	if use_emitter_source:
		ops.append(_assign("Emitter.ParticleReader",reader.get_input("ParticleReader"),"DI<ParticleRead>"))
		if has_color or has_temp:
			ops.append(_assign("Emitter.Grid3D_GAS_CONTROLS_UPDATE.UseTurbulence1", 1.0, "float"))
			ops.append(_assign("Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1DensityGain", 28.0 if has_color else 32.0, "float"))
			ops.append(_assign("Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1TemperatureGain", 85.0 if has_temp else 0.0, "float"))
			ops.append(_assign("Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1Scale", 0.022 if has_color else 0.032, "float"))
			ops.append(_assign("Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1Speed", 4.5 if has_color else 7.5, "float"))
	elif modules.has("Gas_SphereSource") and modules.Gas_SphereSource.get_input("Enable", true) != false:
		var ss: Resource = modules.Gas_SphereSource
		var ep_raw: Variant = _resolve(ss.get_input("EmitPosition"), parameters, [0.0, 0.0, 100.0])
		var ep_arr: Array = [ep_raw.x, ep_raw.y, ep_raw.z] if ep_raw is Vector3 else (ep_raw if ep_raw is Array else [0.0, 0.0, 100.0])
		# Convert player-local EmitPosition (floor at z=0) into box-centered lcm coordinates.
		var sp_lcm := [float(ep_arr[0]) - center.x, float(ep_arr[1]) - center.y, float(ep_arr[2]) - center.z]
		var srad := float(_resolve(ss.get_input("EmitRadius"), parameters, 75.0))
		var sdens := float(_resolve(ss.get_input("Density"), parameters, 5.0))
		var stemp := float(_resolve(ss.get_input("Temperature"), parameters, 0.0))
		var svel: Variant = _resolve(ss.get_input("Velocity"), parameters, [0.0, 0.0, 0.0])
		var sv_arr: Array = [svel.x, svel.y, svel.z] if svel is Vector3 else (svel if svel is Array else [0.0, 0.0, 0.0])
		if absf(float(sv_arr[2])) < 10.0:
			sv_arr = [float(sv_arr[0]), float(sv_arr[1]), 260.0]
		if effect_display_name.contains("MovingGridFire"):
			stemp = maxf(stemp, 24.0)
			srad = 64.0
		ops.append(_assign("Emitter.SphereSourcePosition", sp_lcm, "Vector"))
		ops.append(_assign("Emitter.SphereSourceRadius", srad, "float"))
		ops.append(_assign("Emitter.SphereSourceDensity", sdens, "float"))
		ops.append(_assign("Emitter.SphereSourceTemperature", stemp, "float"))
		ops.append(_assign("Emitter.SphereSourceVelocity", sv_arr, "Vector"))
		ops.append(_assign("Emitter.Grid3D_GAS_CONTROLS_UPDATE.UseTurbulence1", 1.0, "float"))
		ops.append(_assign("Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1DensityGain", 40.0, "float"))
		ops.append(_assign("Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1TemperatureGain", 75.0, "float"))
		ops.append(_assign("Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1Scale", 0.022 if effect_display_name.contains("Fire") else 0.014, "float"))
		ops.append(_assign("Emitter.Grid3D_GAS_CONTROLS_UPDATE.Turbulence1Speed", 5.5 if effect_display_name.contains("Fire") else 4.0, "float"))
	var comp_motion: bool = modules.Gas_UpdateEmitter.get_input("CompensateForActorMotion", false) == true
	if comp_motion or effect_display_name.contains("MovingGrid"):
		ops.append(_assign("Emitter.MovingGridWorldSpace", 1.0, "float"))
		ops.append(_assign("Emitter.BaseWorldToLocal3", base_w2l, "Vector4"))
	for key in ["TemperatureBuoyancy","DensityBuoyancy"]:
		var bval: float = _num(modules.Gas_Buoyancy.get_input(key), parameters, 1.0 if key == "TemperatureBuoyancy" else 0.0)
		if key == "TemperatureBuoyancy" and has_temp and bval < 1.5:
			bval = 2.4
		ops.append(_assign(CONTROLS+key, bval,"float"))
	var wind: Resource = modules.get("Wind")
	if wind and wind.get_input("CalculateWind", true) and wind.get_input("WriteToPhysicsForce", true):
		ops.append(_assign(CONTROLS+"WindDirection",wind.get_input("WindDirection"),"Vector"))
		ops.append(_assign(CONTROLS+"WindMagnitude",wind.get_input("WindMagnitude"),"float"))
	for key in SIDES:
		var axis: String = SIDES[key]
		ops.append(_assign(CONTROLS+"OpenBoundary"+key,float(modules.ComputeBoundary.get_input("OpenBoundary"+axis,true)),"float"))
	var found_temp_diss := false
	for stage in sim:
		for op in stage.operations:
			if op.enabled and op.module_name == GRID+"Advect_FluidAttribute":
				var grid := _mode(op.get_input("AdvectedGrid"))
				if grid in ["Emitter.SimGrid", "Emitter.ScalarGrid"] and op.get_input("Enable",true):
					var field := "Velocity" if grid == "Emitter.SimGrid" else "Scalar"
					ops.append(_assign(CONTROLS+"Cubic"+field,float(_mode(op.get_input("InterpolationType")) == "Cubic"),"float"))
			if op.enabled and op.get_input("DissipationRateDensity") != null:
				ops.append(_assign(CONTROLS+"DensityDissipation",_num(op.get_input("DissipationRateDensity"), parameters, 0.5),"float"))
			if op.enabled and op.get_input("DissipationRateTemperature") != null:
				var tdiss := _num(op.get_input("DissipationRateTemperature"), parameters, 1.0)
				if effect_display_name == "Grid3D_Gas_Fire":
					tdiss = maxf(tdiss, 3.6)
				elif effect_display_name.contains("MovingGridFire"):
					tdiss = 0.7
				ops.append(_assign(CONTROLS+"TemperatureDissipation", tdiss, "float"))
				found_temp_diss = true
	if has_temp and not found_temp_diss:
		ops.append(_assign(CONTROLS+"TemperatureDissipation", 1.0, "float"))
	out.stages = [_stage("EmitterSpawn",ops), _stage("EmitterUpdate",[
		_call("EmitterState",{"LifeCycleMode":"Self","LoopBehavior":"Once","LoopDurationMode":"Infinite"}),
		_call("SpawnBurst_Instantaneous",{"SpawnCount":1,"SpawnTime":0.0,"SpawnGroup":0})]),
		_stage("ParticleSpawn",[_call("V2/InitializeParticle",{"LifetimeMode":"DirectSet","Lifetime":1e20,"MeshScaleMode":"NonUniform","MeshScale":[1,1,1]})]),
		_stage("ParticleUpdate",[])]
	out.stages.append_array(sim)
	var source_settings := _stage("SimulationStage:ParticleSource", [
		_call(GRID+"Gas_ParticleScatterSource@1.0",{
			"DensityMult":splat.get_input("DensityScale",1.0) if splat else 1.0,
			"TemperatureMult":splat.get_input("TemperatureScale",1.0) if splat else 1.0,
			"VelocityMult":splat.get_input("VelocityScale",1.0) if splat else 1.0,
			"UseFalloff":true if (has_color or has_temp) else reader.get_input("UseRadiusFalloff",true),
			"ScaleEmissionbydt":false,
			"SplatSizeDensity":splat.get_input("DensityRadiusScale",1.0) if splat else 1.0,
			"SplatSizeVelocity":splat.get_input("VelocityRadiusScale",1.0) if splat else 1.0})])
	out.stages.append(source_settings)
	var temp_mode := 0
	if has_temp and render_temp_mode != "None":
		# Keep Grid3D_Gas_Smoke looking primarily like a dense lit smoke plume while still adding subtle warm base ignition,
		# and give Fire / MovingGridFire full bright incandescent blackbody emission.
		if effect_display_name.contains("Fire") or render_density_mode == "None":
			temp_mode = 1
	out.renderers = [_volume_renderer(volume, size_m, center_m, controls, has_color, temp_mode)]
	return out

static func playback(effect: Resource, overrides: Dictionary = {}) -> Resource:
	if not effect: return effect
	var translated := {}
	for emitter in effect.emitters:
		for renderer in emitter.renderers:
			if not emitter.enabled or not renderer.enabled or renderer.renderer_type != "VolumeRenderer": continue
			if not str(renderer.get_input("Material","")).contains("/Grid3D/Instances/MI_3DGas_Base."): continue
			var params := {}
			for p in effect.user_parameters:
				params[p.input_name] = p.value
			params.merge(overrides,true)
			var gas := _gas(emitter, renderer, params, str(effect.display_name))
			if not gas: return effect
			translated[emitter] = gas
	if translated.is_empty(): return effect
	for emitter in effect.emitters:
		if emitter.enabled and not translated.has(emitter) and not _supported_particles(emitter): return effect
	for st in effect.stages:
		for op in st.operations:
			if op.enabled and op.module_name != "SystemState": return effect
	var out := Effect.new()
	out.stable_id = effect.stable_id
	out.display_name = effect.display_name
	out.settings = effect.settings
	out.source_hash = effect.source_hash
	out.user_parameters = effect.user_parameters
	out.source_renderer_order = effect.source_renderer_order
	out.stages = effect.stages
	out.diagnostics = effect.diagnostics.duplicate()
	out.diagnostics.append({"severity":"warning","code":"grid3d_density","message":"Live Grid3D density translation uses gas advection and volume shading. Local rigid-mesh queries use the imported primitive capacity. Unreal baker, debug overlays and mesh distance fields are unavailable."})
	for emitter in effect.emitters:
		if not emitter.enabled:
			out.emitters.append(emitter)
		else:
			out.emitters.append(translated[emitter] if translated.has(emitter) else _particles(emitter))
	return out
