extends SceneTree
## Follow the compiled Grid3D resolution and tank spawn rules through native readback.
const Flip = preload("res://addons/angara_fx/compiler/grid3d_flip.gd")
const Runtime = preload("res://addons/angara_fx/runtime/flip3d_runtime.gd")
var failures := 0
var checks := 0

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", label)

func packet() -> Dictionary:
	var draw := {"primitive":"rand", "components":3, "counter":1, "call_id":912337,
		"seed1_expression":"Context.MapSpawn.Particles.UniqueID", "seed3_expression":"Context.MapSpawn.Emitter.RandomSeed",
		"call_stack":["SimulateMapSpawn","Grid3D_Flip_GridParticles_Emitter_Func","CalculateRandomRange_1_Func"]}
	return {"emitter_seed":73, "ParticleSpawn":{"source_backend":"gpu_compute","calls":[draw]}}

func config(height: float, inputs: Dictionary, extents := Vector3(100,67,48)) -> Dictionary:
	var emitter := Flip.Emitter.new()
	emitter.display_name = "Domain"
	emitter.source_rng_contracts = inputs
	var controls := Flip._call("Grid3D_FLIP_FLUID_CONTROLS", {
		"WorldGridExtents":extents, "NumCellsMaxAxis":16, "ParticlesPerCell":3,
		"WaterHeight":height, "RenderGridResolutionMult":1.5, "UseRasterizationGridForVelocity":false})
	emitter.stages.assign([Flip._stage("EmitterSpawn",[controls]),
		Flip._stage("EmitterUpdate",[Flip._call("Grid3D_FLIP_Tank_Spawn", {"Oversampling":0})])])
	var translated := Flip._translate_flip_emitter(emitter, Flip.Effect.new(), {}, {"enabled":false})
	return translated.get_meta("flip3d_config")

func position(data: PackedFloat32Array, n: int) -> Vector3:
	if n * 6 + 2 >= data.size():
		return Vector3.INF
	return Vector3(data[n*6],data[n*6+1],data[n*6+2])

func run() -> void:
	var cfg := config(25.0,packet())
	check(cfg.effective_parameters.sim_grid == [11,8,16], "Number of simulation cells")
	check(cfg.surface_sdf.size == Vector3i(16,12,24), "Truncate half cells when binding the surface texture")
	check(cfg.effective_parameters.sdf_grid == [16,12,24], "Reported dimensions agree with the surface")
	check(cfg.get("tank_height_cells",-1) == 4, "A partially covered layer below its center stays empty")
	check(config(27.0,packet()).get("tank_height_cells",-1) == 4, "Exactly at a cell center")
	check(config(27.125,packet()).get("tank_height_cells",-1) == 5, "Above a cell center")
	check(config(100.0,packet()).get("tank_height_cells",-1) == 8, "The top of the domain caps the tank")
	check(Runtime._seed_tank(config(14.5,packet())).is_empty(), "Closed bottom cells consume the shallow fill")
	check(config(0.0,packet(),Vector3(100,64,48)).nx == 11, "Cover the shorter side of the simulation")
	check(config(0.0,packet(),Vector3(100,67,100)).nx == 10, "Tied axes use the floored cell count")
	check(cfg.get("tank_random",{}) == {"call_id":912337,"counter":1,"emitter_seed":73}, "Compiled tank draw")
	var ambiguous := packet()
	ambiguous.ParticleSpawn.calls.append(ambiguous.ParticleSpawn.calls[0].duplicate(true))
	check(config(25.0,ambiguous).get("tank_random",{}).is_empty(), "Reject ambiguous compiled calls")
	var unrelated := packet()
	unrelated.ParticleSpawn.calls[0].call_stack = ["SimulateMapSpawn","Unrelated_Func"]
	check(config(25.0,unrelated).get("tank_random",{}).is_empty(), "Leave unrelated draws untouched")
	var cpu := Runtime._seed_tank(cfg)
	const COUNT := 7 * 2 * 12 * 3
	check(cpu.size() == COUNT*6, "Skip closed faces and keep only complete layers")
	var cell := (Vector3(cfg.bounds_max)-Vector3(cfg.bounds_min)) / Vector3(11,8,16)
	var origin: Vector3 = cfg.bounds_min + Vector3(2,2,2) * cell
	var center := origin + 0.5 * cell
	# The first accepted cell is (13,2,2) in UE axes. Rejected faces also consume IDs.
	var id := 13 + 16 * (2 + 11 * (2 + 4))
	var sample := NBNativeNiagaraRNG.rand3(id,912337,73,1)
	var offset := origin + Vector3(sample.y,sample.z,1.0-sample.x) * cell
	check(position(cpu,0).distance_to(center) < 1.0e-6, "First pass uses the cell center")
	check(position(cpu,1).distance_to(offset) < 1.0e-6, "Second pass uses the uncompressed particle ID")
	var solver := NBNativeFLIPFluid.new()
	var err := solver.initialize(cfg, PackedFloat32Array(), false)
	check(err.is_empty(), "Initialize the GPU solver %s" % err)
	if err.is_empty():
		var gpu := solver.read_particles()
		check(solver.get_sdf_size() == Vector3i(16,12,24), "Allocated texture dimensions")
		check(solver.get_particle_count() == COUNT, "Live tank count")
		check(gpu.size() == COUNT*6, "All allocated particles are active")
		check(position(gpu,0).distance_to(center) < 1.0e-6, "GPU cell center")
		check(position(gpu,1).distance_to(offset) < 1.0e-6, "GPU seeded offset")
		var peak := 0.0
		for i in mini(cpu.size(),gpu.size()):
			peak = maxf(peak,absf(cpu[i]-gpu[i]))
		check(gpu.size() == cpu.size() and peak < 1.0e-6, "CPU and GPU positions throughout the tank")
	solver.dispose()
	print("FLIP grid and seed | checks ", checks, " | failures ", failures)
	quit(1 if failures else 0)

func _initialize() -> void:
	run.call_deferred()
