extends SceneTree
## The mesh seed is a compiled integer draw feeding one triangle data interface.
const Module = preload("res://addons/angara_fx/document/nb_module.gd")
const Pin = preload("res://addons/angara_fx/document/nb_input.gd")
const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const SOURCE = """
void CalculateRandomRangeInteger_A_Func(int In_IntegerMin, int In_IntegerMax, out int Out_RandomValue, inout FSimulationContext Context)
{
	int Result0 = In_IntegerMax - In_IntegerMin;
	int Result1 = Result0 + 1;
	int Constant1 = 104;
	int Draw = rand_int(Result1, Context.MapSpawn.Particles.UniqueID, Constant1, Context.MapSpawn.Emitter.RandomSeed);
	Out_RandomValue = In_IntegerMin + Draw;
}
void RandomTriangle_Emitter_StaticMeshLocation_StaticMesh(NiagaraRandInfo RandInfo, out int Triangle)
{
	Triangle = RandInfo.Seed3;
}
void StaticMeshLocation_Emitter_Func(inout FSimulationContext Context)
{
	int Constant0 = 103;
	int Seed2 = Constant0 + Context.MapSpawn.Emitter.RandomSeed;
	int Lo = 2;
	int Hi = 31;
	int Result;
	CalculateRandomRangeInteger_A_Func(Lo, Hi, Result, Context);
	NiagaraRandInfo Output1;
	Output1.Seed1 = Context.MapSpawn.Particles.UniqueID;
	Output1.Seed2 = Seed2;
	Output1.Seed3 = Result;
	Context.MapSpawn.Local.StaticMeshLocation.RandomInfo = Output1;
	int Triangle;
	RandomTriangle_Emitter_StaticMeshLocation_StaticMesh(Context.MapSpawn.Local.StaticMeshLocation.RandomInfo, Triangle);
	Context.MapSpawn.Particles.Sample = Triangle;
}
void SimulateMapSpawn(inout FSimulationContext Context)
{
	StaticMeshLocation_Emitter_Func(Context);
}
"""
var checks := 0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", label)

func location() -> Resource:
	var op := Module.new()
	op.stable_id = "surface"
	op.module_name = "StaticMeshLocation@1.1"
	var values := {"MeshSamplingType":"Triangles", "TriangleSamplingMode":"Random",
		"PositionSampling":"Apply", "OrientationSampling":"Apply", "WriteToParticlePosition":true}
	for key in values:
		var pin := Pin.new()
		pin.input_name = key
		pin.value = values[key]
		op.inputs.append(pin)
	return op

func compile_draw(source: String, backend := "gpu_compute", repeat := false) -> Dictionary:
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var emitter: Resource = effect.emitters[0]
	var spawn := NBNativeRNGContract.new().extract(source, "SimulateMapSpawn")
	if repeat:
		spawn.calls.append(spawn.calls[0].duplicate(true))
	var packet := {"source_hash":effect.source_hash, "seed_mode":"source_deterministic",
		"document_fingerprint":NBNativeSourceProgram.fingerprint(emitter), "system_update_on_spawn":1,
		"emitter_seed":9, "ParticleSpawn":spawn, "ParticleUpdate":{"hlsl_sha256":"1".repeat(64), "complete":true, "calls":[]}}
	var plan := {"source":emitter, "native_system":true, "backend":backend, "comparison_rng_packet":packet,
		"stages":{"ParticleSpawn":[location()], "ParticleUpdate":[]}}
	return NBNativeSourceProgram.build(effect, plan, {})

func compiled_seed() -> void:
	for seeded in [true,false]:
		var shader := SOURCE if seeded else SOURCE.replace("rand_int(Result1, Context.MapSpawn.Particles.UniqueID, Constant1, Context.MapSpawn.Emitter.RandomSeed)", "rand_int(Result1)")
		var result := compile_draw(shader)
		var site: Dictionary = result.stages.ParticleSpawn.get("surface/$TriangleSeed",{})
		check(result.supported, "Accept verified triangle seed %s %s" % [seeded,result.errors])
		check(site.get("triangle_seed_offset") == 103 and site.get("range_minimum") == 2 and site.get("range_maximum") == 31, "Compile integer limits and the emitter offset")
		check(site.get("triangle_seed_counter") == int(seeded), "DI starts at the deterministic counter after evaluating the integer")
		check(not compile_draw(shader, "gpu_compute", true).supported, "Ambiguous triangle seed")
		check(not compile_draw(shader, "cpu").supported, "GPU-only sampling proof is not accepted on CPU")
		for edit in [["Output1.Seed1 = Context.MapSpawn.Particles.UniqueID", "Output1.Seed1 = Lo"],
				["Output1.Seed2 = Seed2", "Output1.Seed2 = Hi"], ["int Hi = 31", "int Hi = 1"],
				["RandomTriangle_Emitter_", "RandomVertex_Emitter_"]]:
			check(not compile_draw(shader.replace(edit[0],edit[1])).supported, "Reject altered seed assembly %s" % edit[1])

func mesh_fixture() -> ArrayMesh:
	var mesh := ArrayMesh.new()
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = PackedVector3Array([Vector3(2,4,6), Vector3(3,4,6), Vector3(2,5,6),
		Vector3(8,4,6), Vector3(9,4,6), Vector3(8,5,6)])
	arrays[Mesh.ARRAY_INDEX] = PackedInt32Array([0,2,1,3,5,4])
	arrays[Mesh.ARRAY_NORMAL] = PackedVector3Array([Vector3.FORWARD,Vector3.FORWARD,Vector3.FORWARD,
		Vector3.FORWARD,Vector3.FORWARD,Vector3.FORWARD])
	arrays[Mesh.ARRAY_TANGENT] = PackedFloat32Array([1,0,0,1, 1,0,0,1, 1,0,0,1, 1,0,0,1, 1,0,0,1, 1,0,0,1])
	arrays[Mesh.ARRAY_TEX_UV] = PackedVector2Array([Vector2.ZERO, Vector2.RIGHT, Vector2.DOWN,
		Vector2.ZERO, Vector2.RIGHT, Vector2.DOWN])
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
	mesh.set_meta("source_render_attributes", {"gpu_uniform_samplers":[{"probability":1.0,"alias":0,"triangle_prob_alias":[0.0,1,1.0,1]}]})
	return mesh

func mesh_host() -> void:
	var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
	var emitter: Resource = effect.emitters[0]
	var gpu := Pin.new()
	gpu.input_name = "SimTarget"
	gpu.value = "GPUComputeSim"
	emitter.settings.append(gpu)
	emitter.get_stage("ParticleSpawn").operations.resize(1)
	emitter.get_stage("ParticleSpawn").operations.append(location())
	emitter.get_stage("ParticleUpdate").operations.resize(1)
	var host := MeshInstance3D.new()
	host.mesh = mesh_fixture()
	root.add_child(host)
	var player := Player.new()
	player.autoplay = false
	player.prefer_gpu_simulation = true
	player.effect = effect
	host.add_child(player)
	for i in 12:
		player.advance(1.0/60.0)
	var errors := player.diagnostics.filter(func(d):return d.get("severity","") == "error")
	var records := player.get_particle_snapshot()
	check(errors.is_empty() and records.size() > 10, "Live particles on a mesh host %s" % [errors])
	var gpu_sample := false
	for state in player.get("_emitters"):
		gpu_sample = gpu_sample or (state.plan.backend == "gpu_compute" and state.plan.gpu_program.get("mesh_basis",false))
	check(gpu_sample, "Compute shader consumes the host mesh basis")
	var coordinates := true
	var basis := true
	var different := {}
	for record in records:
		var point: Vector3 = record.world_position
		var uv: Vector2 = record.attributes.get("Particles.StaticMeshLocation.SampledUV",Vector2(-1,-1))
		var normal: Vector3 = record.attributes.get("Particles.StaticMeshLocation.SampledNormal",Vector3.ZERO)
		coordinates = coordinates and uv.x >= 0.0 and uv.y >= 0.0 and uv.x + uv.y <= 1.00001
		coordinates = coordinates and point.distance_to(Vector3(8+uv.x,4+uv.y,6)) < 0.0001
		basis = basis and normal.distance_to(Vector3.RIGHT) < 0.0002
		different[uv] = true
	check(coordinates, "Position and UV share the alias-selected triangle and barycentrics")
	check(basis, "Mesh normal uses the source coordinate system")
	check(different.size() > 5, "Barycentrics vary across births")
	host.free()

func run() -> void:
	compiled_seed()
	mesh_host()
	print("Static mesh triangle sampling %d/%d" % [checks-failures,checks])
	quit(1 if failures else 0)
