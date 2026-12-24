extends SceneTree
## Compile synthetic gas sources against a real volume material without changing the imported document.
const Gas = preload("res://addons/angara_fx/compiler/grid3d_density.gd")
const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(value: bool, label: String) -> void:
	checks += 1
	if not value:
		failures += 1
		printerr("FAIL ", label)

func imported_volume() -> Resource:
	var effect: Resource = load("res://gas_proof/effect.tres")
	for emitter in effect.emitters:
		for renderer in emitter.renderers:
			if renderer.renderer_type == "VolumeRenderer" and renderer.material is ShaderMaterial:
				return renderer
	return null

func source_graph(renderer: Resource, thermal: bool) -> Resource:
	var emitter := Gas.Emitter.new()
	emitter.renderers.assign([renderer])
	var settings := {
		"Gas_InitializeEmitter": {"Density":true, "Temperature":thermal, "DebugSliceAttribute":"Off", "WorldSize":[100.0, 200.0, 300.0]},
		"Gas_QualityOverrides": {"ResolutionMaxAxis":64},
		"Gas_InitializeBakerTools": {"BakerMode":0},
		"Gas_InitializeMaterialControls": {"RenderTemperature":"BlackBody" if thermal else "None", "RenderDensity":"Linear"},
		"Gas_MaterialControls": {"DensityRange":[0.125,0.625], "DensityGain":2.0, "SmokeColor":[0.2,0.3,0.4,1.0], "DensityAlbedo":0.25},
		"Gas_InitializeParticleSource": {"UseEmitterSource":not thermal, "UseDataChannelSource":false, "UseRadiusFalloff":false},
		"Gas_UpdateEmitter": {"LocalPivot":[0.25, -0.5, 0.125], "PivotSpace":"Unit", "CompensateForActorMotion":false},
		"Gas_Buoyancy": {}, "VorticityConfinementForce": {}, "ComputeBoundary": {},
		"Gas_SplatParticleDataIntoRasterGrid": {"ParticleSourceType":0},
		"Gas_SphereSource": {"Enable":true, "Velocity":[0.0,-1.5,0.0], "EmitRadius":17.0, "Temperature":3.0},
		"Turbulence": {"CalculateTurbulence":false}
	}
	var ops := []
	for key in settings:
		ops.append(Gas._call(Gas.GRID + key,settings[key]))
	emitter.stages.assign([Gas._stage("SimulationStage:Source",ops)])
	return emitter

func assigned(gas: Resource) -> Dictionary:
	var result := {}
	for op in gas.get_stage("EmitterSpawn").operations:
		if op.operation_kind == "assignment":
			result[op.module_name] = op.get_input("Value")
	return result

func check_capture_sampling(host: Node, renderer: Resource) -> void:
	var profile := {
		"producer":"NiagaraBridgeCapture.ExecutionProfile",
		"schema_version":1, "capture_revision":33,
		"requested_config":{"unit_pre_exposure":true}
	}
	var slot := {"volume_sampler_schema":1, "volume_targets":{"VolumeTex":{"variable":"Emitter.SimRT"}}}
	var slots := {renderer.get_instance_id():slot}
	var selected := {"verified":true, "profile":profile, "volume_renderer_overrides":slots}
	for variant in ["stock", "persistent", "unverified", "other_producer", "future_revision", "other_slot", "no_target", "old_sampler"]:
		var context: Dictionary = selected.duplicate(true)
		var bound: Dictionary = context.volume_renderer_overrides[renderer.get_instance_id()]
		match variant:
			"persistent": context.profile.requested_config.unit_pre_exposure = false
			"unverified": context.verified = false
			"other_producer": context.profile.producer = "Other"
			"future_revision": context.profile.capture_revision = 34
			"other_slot": context.volume_renderer_overrides.clear()
			"no_target": bound.volume_targets.clear()
			"old_sampler": bound.erase("volume_sampler_schema")
		host.set_meta("_nb_execution_profile", context)
		var draw: Dictionary = NBNativeRendererGeometry.create_renderer(host, renderer, 0, {}, 0)
		var material: ShaderMaterial = draw.materials[0]
		var entry: bool = material.get_shader_parameter("nb_volume_entry_sample") == true
		check(entry == (variant in ["stock", "persistent"]), "Volume sampling follows the verified runtime slot for " + variant)
	host.remove_meta("_nb_execution_profile")
	var live: Dictionary = NBNativeRendererGeometry.create_renderer(host, renderer, 0, {}, 0)
	check(live.materials[0].get_shader_parameter("nb_volume_entry_sample") != true, "Capture sampling stays on the private draw material")

func run() -> void:
	var renderer := imported_volume()
	check(renderer != null, "Fixture supplies a volume renderer")
	if renderer == null:
		quit(1)
		return
	var host := Player.new()
	host.autoplay = false
	root.add_child(host)
	host.set_process(false)
	renderer.set_meta("source_material_static_switches", {"Use Legacy Transform":false})
	var graph: Resource = renderer.material.get_meta("angara_fx_material_program").graph
	var properties: Dictionary = graph.material_properties.duplicate(true)
	for order in [0,1]:
		properties["volume_sampling"] = {"composition":order}
		graph.material_properties = properties.duplicate(true)
		var draw: Dictionary = NBNativeRendererGeometry.create_renderer(host, renderer, 0, {}, 0)
		var material: ShaderMaterial = draw.materials[0]
		var code := material.shader.code
		check("nb_volume_world_to_box" in code, "Emitter has a live volume pass")
		check("nb_volume_component_to_world" in code and "inverse(nb_material_matrix)" in code, "Material local coordinates use the component transform")
		check("inverse(MODEL_MATRIX);" not in code or "nb_transported_instance_matrix = inverse(MODEL_MATRIX);" not in code, "The scaled ray box stays outside the material transform")
		check(material.render_priority == (-128 if order == 0 else 127), "Volume pass follows the project composition setting")
	properties.erase("volume_sampling")
	graph.material_properties = properties.duplicate(true)
	var legacy_draw: Dictionary = NBNativeRendererGeometry.create_renderer(host, renderer, 0, {}, 0)
	check(legacy_draw.materials[0].render_priority == 127, "UE composites after translucency when the optional project setting is off")
	check("nb_volume_world_to_cache" in legacy_draw.materials[0].shader.code, "Light lookup retains the transform of the published cache")
	check_capture_sampling(host, renderer)
	var source := source_graph(renderer, false)
	var density := Gas._gas(source, renderer, {})
	check(density != null, "Density source translated")
	if density != null:
		var pins := assigned(density)
		check(density.renderers[0] == renderer, "An available volume graph keeps its renderer, bindings and identity")
		check(pins.get("Emitter.LocalPivot") == [0.25,1.0,0.375], "Unit pivot matches the origin of the material volume")
		check(pins.get("Emitter.WorldToLocal3") == [0.0,0.0,0.0,1.0], "Domain pivot is applied once")
		check(pins.get("Emitter.RenderDensityGain") == 2.0 and pins.get("Emitter.RenderDensityAlbedo") == 0.25, "Gain and albedo follow material controls")
		check(pins.get("Emitter.RenderDensityRange") == 0.5 and pins.get("Emitter.RenderDensityOffset") == 0.125, "Density interval binds to the active graph")
		check(pins.get("Emitter.RenderTempColorGain") == 0.0 and pins.get("Emitter.RenderTempOpacityGain") == 0.0, "Disabled temperature contributes no emission or extinction")
		check(pins.get("Emitter.RenderSmokeColor") == [0.2,0.3,0.4,1.0], "Smoke tint preserves linear channels")
		check(source.renderers[0] == renderer and source.stages.size() == 1, "Translation leaves the authored graph intact")
	var diagnostic := Gas.Renderer.new()
	diagnostic.renderer_type = "MeshRenderer"
	diagnostic.enabled = true
	diagnostic.set_meta("source_compiled_static_enabled", false)
	source.renderers.append(diagnostic)
	check(Gas._gas(source, renderer, {}) != null, "A compiled-out auxiliary draw cannot veto a volume")
	diagnostic.set_meta("source_compiled_static_enabled", true)
	check(Gas._gas(source, renderer, {}) == null, "An active auxiliary draw cannot be discarded")
	diagnostic.remove_meta("source_compiled_static_enabled")
	check(Gas._gas(source, renderer, {}) == null, "Unknown auxiliary draws stay visible")
	var thermal := Gas._gas(source_graph(renderer,true),renderer,{})
	check(thermal != null, "Thermal source translated")
	if thermal != null:
		var pins := assigned(thermal)
		check(pins.get("Emitter.SphereSourceVelocity") == [0.0,-1.5,0.0], "Zero axial velocity remains zero")
		check(pins.get("Emitter.SphereSourceRadius") == 17.0 and pins.get("Emitter.SphereSourceTemperature") == 3.0, "Sphere attributes use authored values")
		check(not pins.has("Emitter.MovingGridWorldSpace"), "A stationary source remains local")
		check(not pins.get("Emitter.Grid3D_GAS_CONTROLS_UPDATE.UseTurbulence1",false), "A disabled noise stage stays disabled")
		check(thermal.renderers[0].material.get_shader_parameter("temperature_mode") == 1, "Blackbody follows the temperature mode")
	host.free()
	print("Volume coordinates ", checks - failures, "/", checks)
	quit(int(failures != 0))
