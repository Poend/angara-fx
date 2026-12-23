extends SceneTree
## Gas selection follows the authored stages and enabled volume renderer.
const Gas = preload("res://addons/angara_fx/compiler/grid3d_density.gd")
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
var checks := 0
var failed := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failed += 1
		push_error(label)

func density_source(material_reference: String) -> Resource:
	var effect := Gas.Effect.new()
	var emitter := Gas.Emitter.new()
	var renderer := Gas.Renderer.new()
	renderer.stable_id = "volume"
	renderer.renderer_type = "VolumeRenderer"
	renderer.properties.append(Gas._pin("Material", material_reference))
	var graph := Graph.new()
	graph.material_properties = {"MaterialDomain": "MD_Volume"}
	renderer.material = ShaderMaterial.new()
	renderer.material.set_meta("angara_fx_material_program", {"graph": graph})
	emitter.renderers.append(renderer)
	var stages := {
		"Gas_InitializeEmitter": {"Density": true, "DebugSliceAttribute": "Off", "WorldSize": [120.0, 80.0, 40.0]},
		"Gas_QualityOverrides": {"ResolutionMaxAxis": 64},
		"Gas_InitializeBakerTools": {"BakerMode": 0},
		"Gas_InitializeMaterialControls": {"RenderTemperature": "None", "RenderDensity": "Linear"},
		"Gas_MaterialControls": {},
		"Gas_InitializeParticleSource": {"UseDataChannelSource": false, "UseEmitterSource": true},
		"Gas_UpdateEmitter": {"LocalPivot": [0.5, 0.5, 0.5], "PivotSpace": "Unit"},
		"Gas_Buoyancy": {}, "VorticityConfinementForce": {}, "ComputeBoundary": {},
		"Gas_SplatParticleDataIntoRasterGrid": {"ParticleSourceType": 0}
	}
	var operations := []
	for key in stages:
		operations.append(Gas._call(Gas.GRID + key, stages[key]))
	emitter.stages.append(Gas._stage("EmitterSpawn", operations))
	effect.emitters.append(emitter)
	return effect

func run() -> void:
	for representation in ["/Game/Volumes/Arbitrary", "/Script/Engine.MaterialInstanceConstant'/Game/Volumes/Arbitrary.Arbitrary'"]:
		var effect := density_source(representation)
		var original = effect.emitters[0]
		var result := Gas.playback(effect)
		check(result != effect, "Recognize a complete gas graph for " + representation)
		if result == effect:
			continue
		var carrier = result.emitters[0]
		check(carrier.get_meta("host_volume_carrier", false), "Compile a live gas carrier")
		check(carrier.get_meta("gas_domain").size.is_equal_approx(Vector3(0.8, 0.4, 1.2)), "Retain the authored simulation domain")
		check(carrier.renderers[0] == original.renderers[0], "Preserve the volume material graph")
		check(original.stages.size() == 1 and original.stages[0].operations.size() == 11, "Keep the source stack unchanged")
	var missing := density_source("/Game/Volumes/Arbitrary")
	missing.emitters[0].stages[0].operations.pop_back()
	check(Gas.playback(missing) == missing, "A missing emitter splat must keep the source stack")
	var disabled := density_source("/Game/Volumes/Arbitrary")
	disabled.emitters[0].renderers[0].set_meta("source_compiled_static_enabled", false)
	check(Gas.playback(disabled) == disabled, "A disabled volume cannot create a live carrier")
	var unrelated := density_source("/Game/Volumes/Arbitrary")
	unrelated.emitters[0].stages.clear()
	check(Gas.playback(unrelated) == unrelated, "A volume renderer alone does not identify a gas simulation")
	print("Gas graph selection | checks %d | failures %d" % [checks, failed])
	quit(1 if failed else 0)
