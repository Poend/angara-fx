extends SceneTree
## Measure an isolated particle and a still tank through the public native solver.
const Flip = preload("res://addons/angara_fx/compiler/grid3d_flip.gd")
var failures := 0
var checks := 0

func check(ok: bool, text: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", text)

func translate(reset_rule: String) -> Dictionary:
	var emitter := Flip.Emitter.new()
	var controls := Flip._call("Grid3D_FLIP_FLUID_CONTROLS", {
		"WorldGridExtents":Vector3(100,50,75), "NumCellsMaxAxis":8, "ParticlesPerCell":1,
		"WaterHeight":52.0, "RenderGridResolutionMult":1.5, "UseRasterizationGridForVelocity":false})
	var pressure := Flip._stage("SimulationStage:7",[Flip._call("Grid3D_PressureIteration",{})])
	pressure.simulation_settings = {"enabled":true, "arguments":[{"name":"ExecuteBehavior",
		"value":{"kind":"reference","name":reset_rule}}]}
	emitter.stages.assign([Flip._stage("EmitterSpawn",[controls]),
		Flip._stage("EmitterUpdate",[Flip._call("Grid3D_FLIP_Tank_Spawn",{})]), pressure])
	return Flip._translate_flip_emitter(emitter,Flip.Effect.new(),{},{"enabled":false}).get_meta("flip3d_config")

func shape() -> Dictionary:
	return {"bounds_min":Vector3.ZERO,"bounds_max":Vector3(1,1.5,2),"nx":8,"ny":8,"nz":8,
		"neighbor_grid_transfer":true,"boundary_width":2,"open_faces":8,"gravity":Vector3.ZERO,
		"pressure_iterations":6,"surface_sdf":{"size":Vector3i(12,12,12),"smoothing_radius":0,
			"particle_size_multiplier":1.0,"half_bandwidth":2,"raster_dx_cm":200.0/12.0,"sim_dx_cm":25.0}}

func source_spacing() -> void:
	var cfg := shape()
	var center := (5.5 / 12.0) * Vector3(cfg.bounds_max)
	var initial := PackedFloat32Array([center.x,center.y,center.z,0,0,0])
	var solver := NBNativeFLIPFluid.new()
	var err := solver.initialize(cfg,initial,false)
	check(err.is_empty(), "Initialize the isolated field %s" % err)
	if err.is_empty():
		solver.step(1.0/60.0)
		var values := solver.read_sdf_field()
		var index := 5 + 12 * (5 + 12 * 5)
		check(values.size() == 12*12*12, "Full field available")
		if values.size() == 12*12*12:
			check(absf(values[index]+12.5)<0.02, "Particle radius in centimeters")
			for stride in [1,12,144]:
				check(absf(values[index+stride] - (200.0/12.0-12.5))<0.02, "Single cell scale for stride %d" % stride)
	solver.dispose()

func boundary() -> void:
	var cfg := shape()
	cfg.tank_height_cells = 5
	cfg.pressure_on_reset = false
	var solver := NBNativeFLIPFluid.new()
	var initial := PackedFloat32Array([2.01/8.0,0.75,1.0,0,0,0])
	var err := solver.initialize(cfg,initial,false)
	check(err.is_empty(), "Initialize the boundary probe %s" % err)
	if err.is_empty():
		for tick in [1,2]:
			solver.step(1.0/60.0)
			var values := solver.read_particles()
			check(values.size() == 6 and absf(values[0]-initial[0])<1.0e-6, "Retain particles beside the wall on tick %d" % tick)
	solver.dispose()

func run() -> void:
	var cfg := translate("NotOnSimulationReset")
	check(not cfg.get("pressure_on_reset",true), "Deferred pressure on the source reset tick")
	check(translate("Always").get("pressure_on_reset",true), "Regular pressure remains active")
	check(is_equal_approx(cfg.surface_sdf.get("sim_dx_cm",0.0),12.5), "Simulation spacing follows UE X")
	check(is_equal_approx(cfg.surface_sdf.get("raster_dx_cm",0.0),100.0/12.0), "Source raster spacing")
	source_spacing()
	boundary()
	print("FLIP index-space distance | checks ", checks, " | failures ", failures)
	quit(1 if failures else 0)

func _initialize() -> void:
	run.call_deferred()
