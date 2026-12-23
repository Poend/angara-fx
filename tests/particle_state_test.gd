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

func run() -> void:
	check_diagnostic_activity()
	check_grid_jitter_draws()
	check_subuv_clock()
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
	check("float theta=" in code and "vec3 radial=" in code,"Compile the phased spawn path")
	print("Particle state | checks ",checks," | failures ",failures)
	quit(1 if failures else 0)
