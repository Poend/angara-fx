extends SceneTree
## Branches evaluated by the source shader must retain their RNG slots.
const Compiler = preload("res://addons/angara_fx/compiler/effect_compiler.gd")
const Module = preload("res://addons/angara_fx/document/nb_module.gd")
const Pin = preload("res://addons/angara_fx/document/nb_input.gd")
const SOURCE = """
void RandomRangeFloat_A_Func(out float2 Sample, inout FSimulationContext Context)
{
	float2 Limits = float2(1,1);
	float2 Draw = rand_float(Limits);
	Sample = Draw;
}
void RandomizeCollisionNormals_A_Func(float3 Normal, out float3 Candidate, inout FSimulationContext Context)
{
	float2 Value;
	RandomRangeFloat_A_Func(Value, Context);
	Candidate = float3(Value,1);
}
void Collision_CollisionQueryAndResponse_Emitter_Func(inout FSimulationContext Context)
{
	bool Gate = Hit && Context.MapUpdate.Collision.CollisionQueryAndResponse.RandomizeCollisionNormal;
	float3 RandomizeCollisionNormals_A_FuncOutput_Vector;
	RandomizeCollisionNormals_A_Func(Context.MapUpdate.Transient.CollisionNormal, RandomizeCollisionNormals_A_FuncOutput_Vector, Context);
	float3 Choice;
	if(Gate)
	{
	Choice = RandomizeCollisionNormals_A_FuncOutput_Vector;
	}
	else
	{
	Choice = Context.MapUpdate.Transient.CollisionNormal;
	}
}
void Collision_Emitter_Func(inout FSimulationContext Context)
{
	Context.MapUpdate.Collision.CollisionQueryAndResponse.RandomizeCollisionNormal = Context.MapUpdate.Collision.RandomizeCollisionNormalVector;
	Collision_CollisionQueryAndResponse_Emitter_Func(Context);
}
void SimulateMapUpdate(inout FSimulationContext Context)
{
	bool Constant8 = false;
	Context.MapUpdate.Collision.RandomizeCollisionNormalVector = Constant8;
	Collision_Emitter_Func(Context);
}
"""
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, message: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", message)

func program(settings: Dictionary) -> Dictionary:
	var op := Module.new()
	op.module_name = "Collision"
	op.alias_name = "Collision@1.1"
	op.stable_id = "Collision"
	for key in settings:
		var pin := Pin.new()
		pin.input_name = key
		pin.value = settings[key]
		op.inputs.append(pin)
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	effect.emitters[0].get_stage("ParticleUpdate").operations.insert(0,op)
	var plan: Dictionary = Compiler.compile_effect(effect, {}, {"prefer_gpu_simulation":true}).emitters[0]
	check(plan.runnable, "Compilable collision operation")
	return plan.get("gpu_program", {})

func run() -> void:
	var rng := NBNativeRNGContract.new()
	var draws := rng.extract(SOURCE, "SimulateMapUpdate")
	check(draws.complete and draws.calls.size() == 1, "Disabled selection keeps its draw")
	check(draws.calls.size() == 1 and draws.calls[0].get("unused_collision_normal_draw",false),
		"Recorded selection proof")
	for changed in [SOURCE.replace("= false;", "= true;"),
			SOURCE.replace("Gate = Hit &&", "Gate = Hit ||"),
			SOURCE.replace("float3 Choice;", "float3 Choice = RandomizeCollisionNormals_A_FuncOutput_Vector;"),
			SOURCE.replace("Choice = Context.MapUpdate.Transient.CollisionNormal;", "Choice = Other;")]:
		var other := rng.extract(changed, "SimulateMapUpdate")
		check(not other.complete and other.calls.size() == 1, "Unknown normal selection stays unbound")
	var settings := {"GPUCollisionType":{"kind":"reference","name":"GPUDepthBuffer"},
		"ZDepthQueryType":{"kind":"reference","name":"SceneDepth"}, "CollisionEnabled":true,
		"Maximumtimeoffscreen":1.0, "KillOffscreenParticles":true, "Restitution":0.3, "Friction":0.7}
	var gpu := program(settings)
	var collision: Dictionary = gpu.get("scene_collision",{})
	var source: String = gpu.get("source","")
	check(collision.get("needs_view", false) and is_equal_approx(collision.get("restitution",0.0),0.3)
		and is_equal_approx(collision.get("friction",0.0),0.7), "Pass source response to the depth compositor")
	check("abs(clipXY)" in source and "abs(clipW)" in source and "visibleInView?0.0:" in source,
		"Absolute projected bounds and reset on reentry")
	check("p.cache[" in source and "p.first_frame?0.0:" in source and "if(outside>=" in source,
		"Time outside the view belongs to each particle")
	check("vec3 c_n=" not in source, "Scene depth omits the analytical plane")
	settings.KillOffscreenParticles = false
	var no_timer := program(settings)
	check(no_timer.has("scene_collision") and "visibleInView" not in no_timer.get("source",""),
		"Depth remains enabled without the timer")
	settings.CollisionEnabled = false
	settings.AllowOffscreenDepthBufferCollisionParticlesToLiveAfteraBounce = false
	settings.RadiusCalculationType = {"kind":"reference","name":"Sprite"}
	var bounce := program(settings.merged({"CollisionEnabled":true},true))
	check("world.z+delta.z<=radius" in bounce.get("source","") and not "float outside=" in bounce.get("source",""),
		"Track the source depth query after an offscreen bounce without starting an expiry timer")
	check(not program(settings).has("scene_collision"), "Disabled source collision has no depth dependency")
	var plane := program({"GPUCollisionType":"AnalyticalPlane"})
	check(not plane.has("scene_collision") and "vec3 c_n=" in plane.get("source",""),
		"Explicit analytical collision keeps the plane")
	print("Collision visibility | checks ", checks, " | failures ", failures)
	quit(1 if failures else 0)
