extends SceneTree
## Exercise sequential trigger, rewind, float track, mesh selection and force solver semantics.
const Compiler = preload("res://addons/angara_fx/compiler/effect_compiler.gd")
const Module = preload("res://addons/angara_fx/document/nb_module.gd")
const Pin = preload("res://addons/angara_fx/document/nb_input.gd")
const Renderer = preload("res://addons/angara_fx/document/nb_renderer.gd")
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, message: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", message)

func op(label: String, pins: Dictionary) -> Resource:
	var item := Module.new()
	item.module_name = label
	item.stable_id = label
	for key in pins:
		var pin := Pin.new()
		pin.input_name = key
		pin.value = pins[key]
		item.inputs.append(pin)
	return item

func link(label: String) -> Dictionary:
	return {"kind":"reference","name":label}

func input_call(label: String, args: Dictionary) -> Dictionary:
	var terms := []
	for pin in args:
		terms.append({"name":pin,"value":args[pin]})
	return {"kind":"call","name":label,"arguments":terms}

func check_subuv_clock() -> void:
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var emitter: Resource = effect.emitters[0]
	var grid := Pin.new()
	grid.input_name = "SubImageSize"
	grid.value = [4,2]
	var sprite: Resource = emitter.renderers[0]
	var shader := Shader.new()
	shader.code = """shader_type spatial;
uniform sampler2D nb_particle_attributes : filter_nearest;
void fragment() { ALBEDO = texture(nb_particle_attributes, UV).rgb; }"""
	var material := ShaderMaterial.new()
	material.shader = shader
	sprite.material = material
	for prop in sprite.properties.duplicate():
		if prop.input_name == grid.input_name:
			sprite.properties.erase(prop)
	sprite.properties.append(grid)
	var renderer := {"SpriteRenderer":{"refPath":"dfxself://renderer/%s/0" % emitter.display_name}}
	var clock := op("V2/SubUVAnimation",{"SubUVAnimationMode":link("InfiniteLoop"),"PlaybackMode":link("LoopsPerSecond"),
		"DefineSubUVSetupManually":link("Automatic"),"SpriteRenderer":JSON.stringify(renderer),"RendererType":link("Sprite"),
		"PlayRate":1.5,"PlaybackTime":link("Engine.DeltaTime"),"StartTimeOffset":0.125,"StartFrameOffset":1})
	clock.stable_id = "loop"
	var ops: Array = emitter.get_stage("ParticleUpdate").operations
	ops.clear()
	ops.append(clock)
	var result: Dictionary = Compiler.compile_effect(effect,{},{"prefer_gpu_simulation":true})
	var plan: Dictionary = result.emitters[0]
	check(plan.runnable and plan.get("subuv_end_frames",{}).get("loop",-1)==7,"Read the selected sprite atlas dimensions")
	var legacy: Resource = effect.duplicate(true)
	var prev: Resource = legacy.emitters[0].get_stage("ParticleUpdate").operations[0]
	for input in prev.inputs:
		if input.input_name == "SpriteRenderer":
			input.value = JSON.stringify({"SpriteRenderer":"/Script/Niagara.NiagaraSpriteRendererProperties'%s'" % renderer.SpriteRenderer.refPath})
	var old_plan: Dictionary = Compiler.compile_effect(legacy,{},{"prefer_gpu_simulation":true}).emitters[0]
	check(old_plan.runnable and old_plan.get("subuv_end_frames",{}).get("loop",-1)==7,"Read a class-qualified renderer reference")
	if not plan.has("gpu_program"):
		check(false, "SubUV program missing. %s" % [result.get("diagnostics",[])])
		return
	var backend := NBNativeGPUBackend.new()
	if not backend.initialize(plan.gpu_program):
		check(false,"Failed to compile the playback clock. "+backend.error_message)
		return
	var cpu := {"id":1,"position":Vector3.ZERO,"velocity":Vector3.ZERO,"normalized_age":0.2,"age":0.2,
		"lifetime":1.0,"attributes":{},"alive":true}
	var group := [cpu.duplicate(true)]
	var ctx := {"Engine.DeltaTime":0.125,"_nb_subuv_end_frames":{"loop":7.0}}
	for i in 6:
		var expected := 1.0+7.0*(0.125+float(i+1)*1.5*0.125)
		var ok := NBNativeParticleModules.execute(clock,cpu,ctx,0.125,{})
		check(ok and absf(float(cpu.get("subimage_index",-1))-expected)<0.0001,
			"CPU loop clock %d expected %f, got %s" % [i,expected,cpu.get("subimage_index",-1)])
		ok = backend.run(group,0.125,0.125*(i+1),1.0,true,Transform3D.IDENTITY,{})
		check(ok and absf(float(group[0].get("subimage_index",-1))-expected)<0.0001,
			"GPU loop clock %d expected %f, got %s" % [i,expected,group[0].get("subimage_index",-1)])

func check_hue_inputs() -> void:
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var emitter: Resource = effect.emitters[0]
	emitter.get_stage("ParticleSpawn").operations.assign([op("V2/InitializeParticle", {
		"ColorMode":{"kind":"reference","name":"RandomHue/Saturation/Value"},
		"AdjustHue":true, "HueShiftRange":[0.1,0.5], "WriteMaterialRandom":true})])
	emitter.get_stage("ParticleUpdate").operations.clear()
	var result: Dictionary = Compiler.compile_effect(effect,{},{"prefer_gpu_simulation":true})
	var plan: Dictionary = result.emitters[0]
	var code: String = plan.get("gpu_program",{}).get("source","")
	var material := code.find("p.material_random=nb_range(")
	var hue := code.find("p.color=nb_hue_shift(")
	check(plan.runnable and material >= 0 and material < hue and code.find("p.initial_color=p.color;", hue) > hue,
		"Bind material input before drawing hue and recording initial color")

func check_ribbon_spawn() -> void:
	var setup := op("InitializeRibbon@1.0",{"WriteLifetime":true, "Lifetime":0.75,
		"WritePosition":true, "Position":[4, 5, 6], "WriteMass":true, "Mass":2.0,
		"Color":[0.5, 0.75, 1.5, 0.25], "MaterialRandom":0.625,
		"RibbonWidth":8.5, "WriteRibbonTwist":true, "RibbonTwist":0.375})
	var keep := op("InitializeRibbon@1.0",{"WritePosition":false, "WriteColor":false,
		"WriteMass":false, "WriteLifetime":false, "WriteRibbonWidth":false, "WriteMaterialRandom":false})
	keep.stable_id = "preserve"
	var particle := {"id":1, "position":Vector3.ZERO, "velocity":Vector3.ZERO, "age":0.0,
		"lifetime":1.0, "normalized_age":0.0, "attributes":{}, "color":Color.WHITE, "alive":true}
	var cpu := particle.duplicate(true)
	for step in [setup, keep]:
		check(NBNativeParticleModules.execute(step, cpu, {}, 0.0, {}), "Run ribbon initializer")
	var rng := RandomNumberGenerator.new()
	rng.seed = 12345
	var expected := rng.randf_range(0.0, 1.0)
	rng.seed = 12345
	var defaults := op("InitializeRibbon@1.0",{"WritePosition":true})
	var generated := cpu.duplicate(true)
	var ctx := {"rng":rng, "Engine.Emitter.SimulationPosition":Vector3(7, 8, 9)}
	check(NBNativeParticleModules.execute(defaults, generated, ctx, 0.0, {}), "Run ribbon graph defaults")
	check(generated.position == Vector3(7, 8, 9) and generated.ribbon_width == 5.0 and generated.color == Color.WHITE,
		"Read simulation position and default width and color")
	check(is_equal_approx(generated.material_random, expected), "Randomize only the unconnected material input")
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var emitter: Resource = effect.emitters[0]
	emitter.get_stage("ParticleSpawn").operations.assign([setup,keep])
	emitter.get_stage("ParticleUpdate").operations.clear()
	var result: Dictionary = Compiler.compile_effect(effect,{},{"prefer_gpu_simulation":true})
	var plan: Dictionary = result.emitters[0]
	check(plan.runnable and plan.has("gpu_program"), "Compile ribbon initializer %s" % [result.diagnostics])
	if not plan.runnable or not plan.has("gpu_program"):
		return
	var backend := NBNativeGPUBackend.new()
	if not backend.initialize(plan.gpu_program):
		check(false, "GPU ribbon program failed. " + backend.error_message)
		return
	particle.gpu_needs_spawn = true
	var rows := [particle]
	check(backend.run(rows,1.0/60.0,1.0/60.0,1.0,true,Transform3D.IDENTITY,{}), "Run GPU ribbon initializer")
	for row in [cpu, rows[0]]:
		check(row.position == Vector3(4, 5, 6) and row.lifetime == 0.75 and row.mass == 2.0, "Preserve position, lifetime and mass")
		check(row.color == Color(0.5, 0.75, 1.5, 0.25) and row.material_random == 0.625, "Preserve explicit color and material random")
		check(row.ribbon_width == 8.5 and row.attributes.get("Particles.RibbonTwist") == 0.375, "Preserve width and twist")

func check_ribbon_order() -> void:
	var renderer := Renderer.new()
	renderer.renderer_type = "RibbonRenderer"
	var unique := Pin.new()
	unique.input_name = "bLinkOrderUseUniqueID"
	unique.value = true
	renderer.properties.append(unique)
	var parts := []
	for i in 3:
		parts.append({"position":Vector3(i*100,0,0),"id":i,"normalized_age":0.5,"color":Color.WHITE,
			"dynamic":Color.BLACK,"ribbon_width":10.0,"attributes":{"Particles.RibbonLinkOrder":float(i)}})
	var ordered: Dictionary = NBNativeRibbonGeometry.build(parts,renderer,Transform3D.IDENTITY,null,{},false)
	unique.value = false
	var explicit: Dictionary = NBNativeRibbonGeometry.build(parts,renderer,Transform3D.IDENTITY,null,{},false)
	unique.value = true
	for p in parts:
		p.attributes.clear()
	var fallback: Dictionary = NBNativeRibbonGeometry.build(parts,renderer,Transform3D.IDENTITY,null,{},false)
	var vertices: PackedVector3Array = ordered.arrays[Mesh.ARRAY_VERTEX]
	check(vertices.size()>=6 and vertices==explicit.arrays[Mesh.ARRAY_VERTEX],"Prefer the authored float ribbon order")
	check(vertices!=fallback.arrays[Mesh.ARRAY_VERTEX],"Use descending ID only when the binding is absent")

func check_grid_jitter_draws() -> void:
	var shader := """
void Cells_Emitter_Func(inout FSimulationContext Context)
{
	float2 Draw = rand_float(float2(1,1));
	float3 Candidate = float3(Draw,0);
	float3 Result;
	if(Context.MapSpawn.Cells.JitterInsideGridCells)
	{
		Result = Candidate;
	}
	else
	{
		Result = float3(1,1,1);
	}
	Context.MapSpawn.Particles.Position = Result;
	float Value = rand_float(1.0);
	Context.MapSpawn.Particles.MaterialRandom = Value;
}
void SimulateMapSpawn(inout FSimulationContext Context)
{
	bool Enabled = false;
	Context.MapSpawn.Cells.JitterInsideGridCells = Enabled;
	Cells_Emitter_Func(Context);
}
"""
	var rng := NBNativeRNGContract.new()
	var fixed := rng.extract(shader,"SimulateMapSpawn")
	check(fixed.complete and fixed.calls.size()==2,"Keep the draws before a disabled grid choice")
	check(fixed.calls[0].get("unused_grid_jitter_draw",false),"Recognize only a statically disabled candidate")
	check(fixed.calls[1].unseeded_call_index==3 and fixed.unseeded_draw_count==3,"Advance both vector lanes before material random")
	var enabled := rng.extract(shader.replace("Enabled = false","Enabled = true"),"SimulateMapSpawn")
	check(not enabled.calls[0].get("unused_grid_jitter_draw",false) and
		"Particles.Position" in enabled.calls[0].semantic_targets,"Preserve active jitter dataflow")
	var escaped := rng.extract(shader.replace("float3 Result;","Context.MapSpawn.Particles.Velocity = Candidate;\n\tfloat3 Result;"),"SimulateMapSpawn")
	check(not escaped.calls[0].get("unused_grid_jitter_draw",false) and
		"Particles.Velocity" in escaped.calls[0].semantic_targets,"Preserve a second consumer outside the grid selection")
	var stray := rng.extract(shader.replace("Result = Candidate;","Result = float3(0,0,0);"),"SimulateMapSpawn")
	check(not stray.complete and not stray.calls[0].get("unused_grid_jitter_draw",false),
		"An unrelated orphan draw still fails the source contract")

func check_diagnostic_activity() -> void:
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var emitter: Resource = effect.emitters[0]
	var bad := op("UnsupportedDiagnosticProbe",{})
	emitter.get_stage("ParticleUpdate").operations.append(bad)
	emitter.enabled = false
	var all: Dictionary = Compiler.compile_effect(effect)
	var errors := func(row: Dictionary) -> bool:
		return row.get("module","")==bad.module_name and row.get("severity","")=="error"
	var dormant: Array = all.diagnostics.filter(errors)
	check(dormant.size()==1 and not dormant[0].active and not all.fully_supported,"Retain dormant errors for authoring without activating them")
	var playing: Dictionary = Compiler.compile_effect(effect,{},{"enabled_emitters_only":true})
	check(playing.diagnostics.filter(errors).is_empty(),"Skip the disabled emitter in playback")
	var enabled_copy: Resource = emitter.duplicate(true)
	enabled_copy.enabled = true
	enabled_copy.stable_id += "_second"
	effect.emitters.append(enabled_copy)
	var both: Dictionary = Compiler.compile_effect(effect)
	var found: Array = both.diagnostics.filter(errors)
	check(found.size()==2 and not found[0].active and found[1].active,"A matching dormant finding cannot hide an active error")
	playing = Compiler.compile_effect(effect,{},{"enabled_emitters_only":true})
	var running: Array = playing.diagnostics.filter(errors)
	check(running.size()==1 and running[0].active and not playing.emitters.back().runnable,"Reject the same unknown module when enabled")

func check_cone_distribution() -> void:
	for distributed in [false, true]:
		for reduced in [false, true]:
			var cone := op("AddVelocity", {"VelocityMode":"InCone", "VelocitySpeed":50.0,
				"ConeAngle":120.0, "InnerConeAngle":0.0, "ConeAxis":Vector3.BACK,
				"UseVelDistribution":distributed, "DistributionAlongConeAxis":0.25,
				"UseConeFalloff":reduced, "SpeedFalloffFromConeAxis":0.5})
			var rng := RandomNumberGenerator.new()
			rng.seed=159
			var angle := deg_to_rad(60.0) * (rng.randf_range(0.625, 1.0) if distributed else 1.0)
			var cosine := rng.randf_range(cos(angle), 1.0)
			var azimuth := rng.randf_range(0.0, TAU)
			var speed := 50.0 * (lerpf(1.0, pow(cosine, 5.0), 0.5) if reduced else 1.0)
			var sine := sqrt(maxf(1.0-cosine*cosine, 0.0))
			var expected := Vector3(cos(azimuth)*sine, sin(azimuth)*sine, cosine)*speed
			var end_state := rng.state
			rng.seed=159
			var particle := {"rng":rng, "velocity":Vector3.ZERO, "position":Vector3.ZERO, "attributes":{}}
			check(NBNativeParticleModules.execute(cone, particle, {"rng":rng}, 1.0/60.0, {}), "Apply cone velocity")
			check(particle.velocity.distance_to(expected)<0.001,
				"Cone distribution %s and speed falloff %s give %s, expected %s" % [distributed,reduced,particle.velocity,expected])
			check(rng.state==end_state, "Only the enabled distribution consumes an additional random draw")

func check_lowered_curve_owner() -> void:
	var leaf := {"function":"SampleCurve_Emitter_FloatFromCurve_FloatCurve",
		"semantic_targets":["LerpPosition.Alpha","Particles.Position"],
		"call_stack":["SimulateMapUpdate","FloatFromCurve_Emitter_Func"]}
	var writers := [
		{"function":"LerpPosition_Emitter_Func","semantic_targets":["Particles.Position"]},
		{"function":"TransformPosition_Emitter_Func","semantic_targets":["Particles.Position"]},
		{"function":"FloatFromCurve_Emitter_Func","semantic_targets":["LerpPosition.Alpha","Particles.Position"]}]
	var lookup := [{"value_calls":writers,"curve_samples":[leaf]}, "Particles.Position", ["Alpha"],
		["LerpPosition","FloatFromCurve"]]
	check(NBNativeSourceProgram.invoke("_curve_sample_for_path", lookup) == leaf,
		"The authored call identifies the curve when independent writers share a particle field")
	writers.append({"function":"LerpPosition002_Emitter_Func","semantic_targets":["Particles.Position"]})
	check(NBNativeSourceProgram.invoke("_curve_sample_for_path", lookup).is_empty(),
		"Reject multiple matching curve owners")
	var item := op("ScaleColor@1.0", {"ScaleAlpha":input_call("FloatFromCurve", {})})
	var receipt := {"canonical_module":item.module_name, "source_call":{"enabled":true, "function_name":"Fade003"}}
	item.set_meta("niagara_custom_module_lowering", receipt)
	var sample := {"function":"SampleCurve_Opacity", "semantic_targets":["Fade003.ScaleAlpha"]}
	var contract := {"curve_samples":[sample], "cached_default_data_interfaces":[
		{"compile_name":"Opacity", "source_emitter":"Test", "use_lut":true, "elements_per_sample":1,
			"shader_lut":[1.0, 0.0], "time_min":0.0, "time_max":1.0, "inv_time_range":1.0}]}
	var errors := []
	var args := [[item], contract, "Test", errors]
	var bindings: Dictionary = NBNativeSourceProgram.invoke("_bind_curves", args)
	check(errors.is_empty() and bindings.has(item.stable_id + "/ScaleAlpha/0/FloatCurve"),
		"Read the emitted curve from the original module owner %s" % str(errors))
	item.alias_name = "Explicit"
	check(NBNativeSourceProgram.invoke("_bind_curves", args).is_empty() and not errors.is_empty(),
		"An explicit alias takes precedence over the lowering receipt")
	errors.clear()
	item.alias_name = ""
	receipt.canonical_module = "ScaleSpriteSize"
	check(NBNativeSourceProgram.invoke("_bind_curves", args).is_empty() and not errors.is_empty(),
		"A mismatched lowering receipt cannot redirect the emitted curve")
	errors.clear()
	receipt.canonical_module = item.module_name
	contract.curve_samples.append(sample.duplicate(true))
	check(NBNativeSourceProgram.invoke("_bind_curves", args).is_empty() and not errors.is_empty(),
		"An ambiguous emitted curve remains unsupported")

func check_indexed_reads() -> void:
	var shader := """
void Attach_Emitter_Func(inout FSimulationContext Context)
{
	int Lane = ExecIndex();
	int Index = ModuloPrecise(Lane, Context.MapSpawn.Attach.Count);
	bool Valid;
	float3 Point;
	GetPositionByIndex_Emitter_Attach_Reader_AttributePosition(Index, Valid, Point);
	float3 Shifted = Point + Context.MapSpawn.Attach.Offset;
	float4 Identity = float4(0,0,0,1);
	bool ValidOrientation;
	float4 Orientation;
	GetQuaternionByIndex_Emitter_Attach_Reader_AttributeMeshOrientation(Index, ValidOrientation, Orientation);
	bool ValidVelocity;
	float3 Speed;
	GetVectorByIndex_Emitter_Attach_Reader_AttributeVelocity(Index, ValidVelocity, Speed);
	Context.MapSpawn.Particles.Position = Shifted;
	Context.MapSpawn.Particles.MeshOrientation = Identity;
	Context.MapSpawn.Particles.InheritedRotation = Orientation;
	Context.MapSpawn.Particles.InheritedMotion = Speed;
}
void SimulateMapSpawn(inout FSimulationContext Context)
{
	Attach_Emitter_Func(Context);
}
"""
	var rng := NBNativeRNGContract.new()
	var lowered: Dictionary = rng.extract(shader, "SimulateMapSpawn").get("indexed_reader_modules", {}).get("Attach", {})
	check(lowered.get("reads", []).size() == 3, "Keep three indexed columns from a shared particle reader")
	check(lowered.get("outputs", {}) == {"InheritedRotation":"vec4", "InheritedMotion":"vec3"},
		"Expose typed scratch writes to the remaining spawn modules")
	check(lowered.get("pins", {}) == {"Count":"int", "Offset":"vec3"}, "Preserve the integer divisor and vector offset")
	var mixed := shader.replace("Reader_AttributeVelocity", "Other_AttributeVelocity")
	check(not rng.extract(mixed, "SimulateMapSpawn").has("indexed_reader_modules"), "Reject a mixed source in a single-reader module")
	var invalid := shader.replace("float4 Orientation;", "float3 Orientation;")
	check(not rng.extract(invalid, "SimulateMapSpawn").has("indexed_reader_modules"), "Reject a mismatched quaternion output")
	var fraction := input_call("Frac_Float", {"Float":-1.25})
	check(NBNativeValues.evaluate(fraction, {}, "fraction") == 0.75, "Frac uses the floor for negative coordinates")
	var position := input_call("LerpPosition", {"A":Vector3(10,20,30), "B":Vector3(14,12,34), "Alpha":1.25})
	check(NBNativeValues.evaluate(position, {}, "position") == Vector3(15,10,35), "Position lerp permits extrapolation")

func run() -> void:
	check_hue_inputs()
	check_indexed_reads()
	check_cone_distribution()
	check_lowered_curve_owner()
	check_diagnostic_activity()
	check_grid_jitter_draws()
	check_subuv_clock()
	check_ribbon_spawn()
	check_ribbon_order()
	var grid := op("GridLocation",{"GridXCount":4,"GridYCount":3,"GridZCount":2,
		"GridOrigin":Vector3(3,2,1),"XYZDimensions":Vector3(10,20,30),
		"NormalizeOffsets":true,"Offset":Vector3(0.5,0.5,0.5),"CoordinateSpace":"Simulation"})
	var cell := {"position":Vector3.ZERO,"spawn_execution_index":17,"attributes":{}}
	var coords := {"_execution_index":17}
	check(NBNativeParticleModules.execute(grid,cell,coords,0.0,{}),"Run the indexed spawn grid")
	check(cell.position.is_equal_approx(Vector3(-2,2,16)),"Combine XYZ spacing with a normalized cell offset")
	var uvw := link("Output.GridLocation.GridUVW")
	var yy := input_call("MakeFloatFromVector",{"Vector":uvw,"Channel":"Y"})
	check(coords.get("Output.GridLocation.GridCellCoordinate")==Vector3(1,1,1),"Decode the linear spawn index")
	check(is_equal_approx(float(NBNativeValues.evaluate(yy,coords,"grid")),1.0/3.0),"Use the cell edge for sample UVs")
	var rotate := op("RotateAroundPoint",{"RotationPhase":link("Engine.Time"),"RotationRate":0.5,
		"DeltaTime":link("Engine.DeltaTime"),"SetParticlePosition":true,"Radius":10.0,"RotationCenter":[0,0,7]})
	var orbit := {"position":Vector3.ZERO,"attributes":{}}
	var motion := {"Engine.Time":0.125,"Engine.DeltaTime":0.25}
	check(NBNativeParticleModules.execute(rotate,orbit,motion,0.25,{}),"Rotate the new particle")
	check(orbit.position.distance_to(Vector3(0,10,7))<0.001,"Use both phase and rate")
	motion["Engine.Time"]=0.25
	check(NBNativeParticleModules.execute(rotate,orbit,motion,0.25,{}),"Advance the angular counter")
	check(orbit.position.distance_to(Vector3(-10,0,7))<0.001,"Keep angular state between ticks")
	var sprite := {"initial_size":Vector2(2,4),"size_scale_factor":Vector2.ONE}
	var table := {"kind":"vector2_curve_di","channels":[{},{}],"uses_lut":true,
		"lut":PackedFloat32Array([0,4,2,0]),"min_time":0.0,"max_time":1.0,"inv_range":1.0}
	var pair := op("ScaleSpriteSize",{"ScaleSpriteSizeMode":"NonUniformCurve",
		"Non-UniformCurveSpriteScale":{},"Non-UniformCurveIndex":0.25,"Non-UniformCurveScale":[3,2]})
	var sample_ctx := {"source_curves":{"ScaleSpriteSize/Non-UniformCurveSpriteScale/0":table}}
	check(NBNativeParticleModules.execute(pair,sprite,sample_ctx,0.1,{}),"Sample the paired size curve")
	check(sprite.size==Vector2(3,24),"Read both channels at the same index")
	var particle := {"position":Vector3(1,2,3),"velocity":Vector3(2,0,0),"mass":1.0,"force":Vector3(3,1,0),"attributes":{}}
	for row in [[false,false,false,false],[true,false,true,true],[true,false,false,true],[false,false,false,true],[true,true,true,true],[false,true,false,false]]:
		var gate := op("DoOnce",{"TriggerCondition":row[0],"Reset":row[1]})
		check(NBNativeParticleModules.execute(gate,particle,{},0.5,{}), "Run trigger")
		check(particle.attributes.get("Particles.DoOnce.Execute")==row[2],"Only fire when unlatched")
		check(particle.attributes.get("Particles.DoOnce.TriggeredOnce")==row[3],"Retain trigger state")
	var settings := {"RewindMode":"AutomaticRewind","TimelineEnd":2.0,"TimeIncrement":0.5,
		"AdditionalOutput":"Float","AdditionalOutputMode":"Array","InterpolateArrayOutput":true,
		"FloatArray":'{"FloatData":[0,1]}',"Play":true}
	for row in [[true,0.5,0.5],[true,1.0,1.0],[true,1.5,1.0],[true,2.0,1.0],[false,1.5,1.0],[false,1.0,1.0],[false,0.5,0.5]]:
		settings.Play = row[0]
		check(NBNativeParticleModules.execute(op("Timeline",settings),particle,{},0.5,{}), "Advance timeline")
		check(particle.attributes.get("Particles.Timeline.Time")==row[1] and particle.attributes.get("Particles.Timeline.Float")==row[2], "Track at %s" % row[1])
	var key := "StackContext.DoOnce.TriggeredOnce"
	var ctx: Dictionary = particle.attributes
	var channels := ["R","G","B","A"]
	var tint := Color(8,4,2,0.5)
	for i in 4:
		var extract := input_call("MakeFloatFromLinearColor@1.0",{"Channel":channels[i],"LinearColor":tint})
		check(NBNativeValues.evaluate(extract,ctx,"color")==tint[i],"Extract linear channel "+channels[i])
	for row in [[-0.1,0.0],[0.25,10.0],[0.5,20.0],[1.0,20.0]]:
		var ramp := input_call("SelectLinearColorFromArray",{"ArraySamplingMode":"Interpolate",
			"NormalizedInterpolation":true,"Interpolation":row[0],"ColorSelectionArray":[Color.BLACK,Color(20,0,0)]})
		check(NBNativeValues.evaluate(ramp,ctx,"color_ramp").r==row[1],"Interpolate across the full color array")
	ctx["Particles.DoOnce.TriggeredOnce"]=true
	var write := input_call("Boolean_NotOperation",{"Bool":link(key)})
	var spring_pins := {"ParticleEquilibriumPosition":Vector3.ZERO, "SpringTightness":4.0,
		"DesiredMinimumSeparationDistance":2.0, "DampeningCoefficient":2.0,
		"AttachmentPointVelocity":Vector3(1,1,0), "ForceStrength":-0.5, "WritetoIntrinsicParameters":true}
	var spring := op("SpringForce",spring_pins)
	var torque := op("V2/MeshRotationForce",{"Rotation":Vector3(0,0,4),"LeverRadius(cm)":50.0})
	var rotating := {"position":Vector3.ZERO,"velocity":Vector3.ZERO,"mesh_orientation":Quaternion.IDENTITY,
		"mass":2.0,"force":Vector3.ZERO}
	var advance_rotation := op("SolveForcesAndVelocity",{})
	check(NBNativeParticleModules.execute(torque,rotating,{},0.5,{}),"Accumulate mesh torque")
	NBNativeParticleModules.execute(advance_rotation,rotating,{},0.5,{})
	check(rotating.mesh_orientation == Quaternion.IDENTITY and rotating.rotational_velocity.is_equal_approx(Vector3(0,0,0.25)),
		"Convert the lever to metres and preserve the incoming angular velocity")
	NBNativeParticleModules.execute(advance_rotation,rotating,{},0.5,{})
	check(rotating.mesh_orientation.is_equal_approx(Quaternion(Vector3.BACK,0.125)),
		"Integrate mesh orientation in radians before the new torque update")
	var spring_particle := {"position":Vector3(4,3,0), "velocity":Vector3(5,-1,0), "force":Vector3(1,2,0)}
	var spring_context := {"Transient.PhysicsPotentialEnergy":3.0}
	check(NBNativeParticleModules.execute(spring,spring_particle,spring_context,0.1,{}),"Evaluate a signed spring")
	check(spring_particle.force.is_equal_approx(Vector3(9.8,3.6,0)) and
		spring_context["Output.SpringForce.SpringForce"].is_equal_approx(Vector3(8.8,1.6,0)),
		"Scale separation and relative damping together")
	check(is_equal_approx(spring_context["Output.SpringForce.PotentialEnergy"],18.0) and
		is_equal_approx(spring_context["Transient.PhysicsPotentialEnergy"],21.0),"Accumulate unscaled spring energy")
	spring_pins.WritetoIntrinsicParameters = false
	spring_particle.position = Vector3.ZERO
	NBNativeParticleModules.execute(op("SpringForce",spring_pins),spring_particle,spring_context,0.1,{})
	check(spring_particle.force.is_equal_approx(Vector3(9.8,3.6,0)) and
		spring_context["Output.SpringForce.SpringForce"].is_equal_approx(Vector3(4,-2,0)) and
		spring_context["Output.SpringForce.PotentialEnergy"]==0.0,"Zero length and output-only springs")
	var solver := op("SolveForcesAndVelocity",{"WritetoIntrinsicProperties":write,"WritetoPresolveProperties":true})
	check(NBNativeParticleModules.execute(solver,particle,ctx,0.5,{}), "Run solver")
	check(particle.presolve_force==Vector3(3,1,0) and particle.position==Vector3(1,2,3) and particle.velocity==Vector3(2,0,0), "Keep presolve data without writing intrinsic properties")
	var index := input_call("MakeCustomIntFromBool",{"Bool":link(key),"TrueINT":5,"FalseINT":8})
	check(NBNativeValues.evaluate(index,ctx,"index")==5,"Select integer through stack alias")
	var lerp_value := input_call("Lerp_Vector",{"A":[1,4,5],"B":[0,1,2],"Alpha":0.25})
	check(NBNativeValues.evaluate(lerp_value,ctx,"lerp")==Vector3(0.75,3.25,4.25),"Interpolate vector components")
	var selection := input_call("SelectFloatFromArray",{"ArraySamplingMode":"Random","EvaluationType":"SpawnOnly","FloatSelectionArray":'{"FloatData":[3,7,11]}'})
	var rng := RandomNumberGenerator.new()
	rng.seed=9
	ctx.rng=rng
	ctx.cache={}
	var sample: Variant = NBNativeValues.evaluate(selection,ctx,"select")
	var after := rng.state
	check(sample in [3.0,7.0,11.0] and NBNativeValues.evaluate(selection,ctx,"select")==sample and rng.state==after, "Cache the selected index for the particle")
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var ops: Array = effect.emitters[0].get_stage("ParticleUpdate").operations
	ops.insert(0,op("DoOnce",{"TriggerCondition":true}))
	settings.Play=link(key)
	ops.insert(1,op("Timeline",settings))
	ops.append(spring)
	ops.append(torque)
	ops.append(solver)
	effect.emitters[0].get_stage("ParticleSpawn").operations.append(grid)
	effect.emitters[0].get_stage("ParticleSpawn").operations.append(rotate)
	var result: Dictionary = Compiler.compile_effect(effect,{},{"prefer_gpu_simulation":true})
	var plan: Dictionary = result.emitters[0]
	if not plan.runnable:
		for row in result.get("diagnostics",[]):
			print(row.get("message",""))
		print("Program diagnostics ",plan.get("gpu_program",{}).get("errors",[]))
	var code: String = plan.get("gpu_program",{}).get("source","")
	check(plan.runnable and "bool prior=" in code and "float samples[2]" in code, "Compile persistent particle state")
	check("vec3 uvw=cell/vec3(dims)" in code,"Compile the GPU lattice")
	check("vec3 spring_stretch=" in code and "vec3 relative_velocity=" in code,"Compile signed spring inputs")
	check("float lever_m=" in code and "vec3 torque=p.angular_force" in code,"Compile the automatic angular solver")
	check("float theta=" in code and "vec3 radial=" in code,"Compile the phased spawn path")
	var disabled := {}
	for slot_index in 4:
		disabled["WriteParameterIndex%d" % slot_index] = {"kind":"reference","name":"Off"}
	var modes := op("DynamicMaterialParameters",disabled)
	var demo: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var update: Resource = demo.emitters[0].get_stage("ParticleUpdate")
	update.operations.append(modes)
	for gpu in [false,true]:
		var passive: Dictionary = Compiler.compile_effect(demo,{},{"prefer_gpu_simulation":gpu}).emitters[0]
		check(passive.runnable and not passive.stages.ParticleUpdate.has(modes),"Elide the empty material function")
		check(update.operations.has(modes) and modes.enabled,"Preserve authored enum selectors")
	modes.inputs[0].value = {"kind":"reference","name":"Float"}
	check(not Compiler.compile_effect(demo).emitters[0].runnable,"An active enum mode cannot be discarded")
	modes.inputs.remove_at(0)
	check(not Compiler.compile_effect(demo).emitters[0].runnable,"A missing selector may default to active")
	print("Particle state | checks ",checks," | failures ",failures)
	quit(1 if failures else 0)
