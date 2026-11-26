extends SceneTree
## godot --path ... --fullscreen --resolution 1920x1080 --disable-vsync --script res://examples/dissolve/benchmark_starts.gd -- --case=stagger --seconds=8
## Cases: walk, idle, sphere, ring, five, stagger, twenty, twenty_stagger. Add --history or --load-on-trigger. --stream measures the standalone threaded gallery.

var scenario := "five"
var history := false
var on_demand := false
var seconds := 8.0
var host_world := false
var host_runtime: Resource
var parallel_dependencies := false
var streamed := false
var loader: Node3D
var first_packet_ms := -1.0
var appearance_ms := -1.0
var loading_frames := PackedInt64Array()
var scene: Node3D
var initialized := false
var trigger_at: int
var triggered := false
var event_time: int
var last_tick: int
var draws := 0
var baseline_memory := PackedFloat64Array()
var before_activation := PackedFloat64Array()
var preparation := {}
var data := PackedInt64Array()
var steady := PackedInt64Array()
var gpu := PackedFloat64Array()
var event_windows: Array[PackedInt64Array] = []
var offsets: Array[float] = []
var start_pipelines: Array = []
var actual_size := Vector2i.ZERO

func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--case="): scenario = arg.trim_prefix("--case=")
		elif arg == "--history": history = true
		elif arg == "--stream": streamed = true
		elif arg == "--parallel-load": parallel_dependencies = true
		elif arg == "--host-world": host_world = true
		elif arg == "--load-on-trigger": on_demand = true
		elif arg.begins_with("--seconds="): seconds = maxf(4.0, arg.trim_prefix("--seconds=").to_float())
	call_deferred("setup")

func setup() -> void:
	DisplayServer.window_set_vsync_mode(DisplayServer.VSYNC_DISABLED)
	RenderingServer.viewport_set_measure_render_time(root.get_viewport_rid(), true)
	RenderingServer.frame_post_draw.connect(_post_draw)
	await process_frame
	await RenderingServer.frame_post_draw
	if host_world:
		add_host()
		await create_timer(1.0).timeout
	actual_size = root.get_texture().get_image().get_size()
	baseline_memory = memory_mib()
	if streamed:
		loader = load("res://examples/dissolve/dissolve_streamed.tscn").instantiate()
		loader.set("auto_start",false)
		loader.set("parallel_dependencies",parallel_dependencies)
		root.add_child(loader)
		loader.connect("started", _stream_started)
		loader.connect("loading_failed", func(error): push_error(error_string(error)); quit(1))
		offsets.append(0.0)
		event_windows.append(PackedInt64Array())
	elif not on_demand:
		prepare()
	trigger_at = Time.get_ticks_usec() + 1500000
	initialized = true

# Model an existing Forward+ level that has already used the Angara runtime.
func add_host() -> void:
	var world := Node3D.new()
	root.add_child(world)
	var file := "res://addons/angara_fx/runtime/effect_player.gd"
	if not ResourceLoader.exists(file):
		file = "res://addons/niagara_bridge/runtime/effect_player.gd"
	host_runtime=load(file)
	var camera := Camera3D.new()
	world.add_child(camera)
	camera.position=Vector3(0,2,6)
	camera.look_at(Vector3.ZERO)
	var environment := Environment.new()
	environment.glow_enabled=true
	camera.environment=environment
	var ground := MeshInstance3D.new()
	ground.mesh=BoxMesh.new()
	ground.position=Vector3(0,-0.2,0)
	ground.scale=Vector3(10,0.15,10)
	world.add_child(ground)
	var sun := DirectionalLight3D.new()
	sun.shadow_enabled=true
	sun.rotation_degrees=Vector3(-55,15,0)
	world.add_child(sun)

func _stream_started() -> void:
	scene=loader.get("gallery")
	appearance_ms=(Time.get_ticks_usec()-event_time)*0.001

func _post_draw() -> void:
	draws += 1

func memory_mib() -> PackedFloat64Array:
	const MIB := 1048576.0
	return PackedFloat64Array([Performance.get_monitor(Performance.MEMORY_STATIC)/MIB,
		RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_TEXTURE_MEM_USED)/MIB,
		RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_BUFFER_MEM_USED)/MIB])

func pipelines() -> Array:
	return [int(Performance.get_monitor(Performance.PIPELINE_COMPILATIONS_MESH)),
		int(Performance.get_monitor(Performance.PIPELINE_COMPILATIONS_SURFACE)),
		int(Performance.get_monitor(Performance.PIPELINE_COMPILATIONS_DRAW)),
		int(Performance.get_monitor(Performance.PIPELINE_COMPILATIONS_SPECIALIZATION))]

func prepare() -> void:
	var t := Time.get_ticks_usec()
	var packed := load("res://examples/dissolve/dissolve_starts.tscn") as PackedScene
	preparation.load_ms = (Time.get_ticks_usec()-t)*0.001
	t = Time.get_ticks_usec()
	scene = packed.instantiate()
	scene.set("auto_start_effects",false)
	var keep := {"walk":"Furnace", "idle":"Furnace", "sphere":"PolarCaps", "ring":"Amethyst"}
	var originals: Array[Node] = []
	for child in scene.get_children():
		if not child.has_method("schedule"): continue
		if keep.has(scenario) and child.name != StringName(keep[scenario]):
			child.free()
			continue
		originals.append(child)
		if scenario == "idle": child.set("motion",0)
		if not scenario.ends_with("stagger"): child.set("start_delay",0.0)
		# Start inside the burning band so simultaneous births are visible immediately.
		child.set("phase",0.285)
	if scenario.begins_with("twenty"):
		for row in range(1,4):
			for i in originals.size():
				var copy := originals[i].duplicate() as Node3D
				copy.position.y += row*2.10
				if scenario.ends_with("stagger"): copy.set("start_delay",0.14*(row*5+i))
				scene.add_child(copy)
		var cam := scene.get_node("Camera3D") as Camera3D
		cam.position=Vector3(0,4.68,16)
		cam.rotation_degrees=Vector3(-2.0,0,0)
	preparation.instantiate_ms = (Time.get_ticks_usec()-t)*0.001
	t=Time.get_ticks_usec()
	root.add_child(scene)
	current_scene=scene
	preparation.enter_ms=(Time.get_ticks_usec()-t)*0.001
	for station in scene.get("stations"):
		var delay: float=station.get("start_delay")
		if not offsets.has(delay):
			offsets.append(delay)
			event_windows.append(PackedInt64Array())

func _process(_dt: float) -> bool:
	if not initialized: return false
	var now := Time.get_ticks_usec()
	if not triggered and now >= trigger_at:
		triggered=true
		event_time=now
		last_tick=now
		start_pipelines=pipelines()
		before_activation=memory_mib()
		if on_demand and not streamed: prepare()
		var t:=Time.get_ticks_usec()
		if streamed:
			loader.call("start_effects",history)
		else:
			scene.call("start_effects",history)
		preparation.activate_ms=(Time.get_ticks_usec()-t)*0.001
		if scene:
			preparation.packets_at_start=scene.get_node("SparkSource").call("get_particle_count")
			preparation.preview_at_start=scene.get("stations")[0].warm_tail.visible
		draws=0
	elif triggered:
		var previous_age := (last_tick-event_time)*0.000001
		var age := (now-event_time)*0.000001
		var dt := now-last_tick
		data.append(dt)
		if streamed and (appearance_ms < 0.0 or previous_age * 1000.0 <= appearance_ms):
			loading_frames.append(dt)
		if scene and first_packet_ms < 0.0 and scene.get_node("SparkSource").call("get_particle_count") > 0:
			first_packet_ms=float(scene.get("elapsed"))*1000.0
		if previous_age>=3.0:
			steady.append(dt)
			gpu.append(RenderingServer.viewport_get_measured_render_time_gpu(root.get_viewport_rid()))
		for i in offsets.size():
			if age>=offsets[i] and previous_age<offsets[i]+0.15:
				event_windows[i].append(dt)
		last_tick=now
		if age>=seconds and scene:
			finish()
			quit()
	return false

func summarize(samples: PackedInt64Array) -> Dictionary:
	if samples.is_empty(): return {}
	var ordered := samples.duplicate()
	ordered.sort()
	var over:=0
	var total:=0
	for dt in ordered:
		total+=dt
		if dt>1000000.0/144.0: over+=1
	return {"n":ordered.size(),"fps":ordered.size()*1000000.0/total,"max_ms":ordered[-1]*0.001,
		"p99_ms":ordered[floori((ordered.size()-1)*0.99)]*0.001,"over":over}

func finish() -> void:
	var starts: Array = []
	for samples in event_windows: starts.append(summarize(samples))
	gpu.sort()
	var ram := memory_mib()
	var delta: Array = []
	for i in ram.size(): delta.append(ram[i]-baseline_memory[i])
	var first_use_delta: Array = []
	for i in ram.size(): first_use_delta.append(ram[i]-before_activation[i])
	var pipeline_delta := pipelines()
	for i in pipeline_delta.size(): pipeline_delta[i]-=start_pipelines[i]
	var mm := scene.get_node("SparkSource").find_children("*","MultiMeshInstance3D",true,false)
	var shared := not mm.is_empty()
	var in_view := 0
	var camera := root.get_camera_3d()
	for station in scene.get("stations"):
		if camera.is_position_in_frustum(station.global_position + Vector3.UP*0.85): in_view += 1
		shared = shared and station.sparks.multimesh == mm[0].multimesh and not station.waiting
	var result := {"case":scenario,"history":history,"load_on_trigger":on_demand,"seconds":seconds,
		"size":[actual_size.x,actual_size.y],"adapter":RenderingServer.get_video_adapter_name(),
		"stream":streamed,"parallel_load":parallel_dependencies,"host_world":host_world,"appearance_ms":appearance_ms,"load_frames":summarize(loading_frames),"first_native_ms":first_packet_ms,
		"stations":scene.get("stations").size(),"offsets":offsets,"first_ms":data[0]*0.001,
		"starts":starts,"whole":summarize(data),"steady":summarize(steady),"after_draw":draws,
		"gpu_p99_ms":gpu[floori((gpu.size()-1)*0.99)],"memory_delta_mib":delta,"activation_delta_mib":first_use_delta,
		"pipelines":pipeline_delta,"centers_in_view":in_view,"shared_and_active":shared,"timing":preparation}
	print("DISSOLVE_BENCH ",JSON.stringify(result))

