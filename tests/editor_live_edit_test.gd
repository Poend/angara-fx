extends SceneTree
## Regression test for live editing in Angara FX workspace, cache isolation,
## playhead preservation, curve LUT refresh, and imported Niagara execution sources.

const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const Compiler = preload("res://addons/angara_fx/compiler/effect_compiler.gd")
const EffectInput = preload("res://addons/angara_fx/document/nb_input.gd")
const Workspace = preload("res://addons/angara_fx/editor/workspace.tscn")
const STEP := 1.0 / 60.0

var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(valid: bool, label: String) -> void:
	if not valid:
		failures += 1
		push_error("FAIL: " + label)
	else:
		print("PASS: " + label)

func _find_spinboxes(node: Node, out: Array[SpinBox]) -> void:
	if node is SpinBox:
		out.append(node)
	for child in node.get_children():
		_find_spinboxes(child, out)

func _find_color_pickers(node: Node, out: Array[ColorPickerButton]) -> void:
	if node is ColorPickerButton:
		out.append(node)
	for child in node.get_children():
		_find_color_pickers(child, out)

func _find_module(emitter: Resource, stage_name: String, module_name: String) -> Resource:
	var stage: Resource = emitter.get_stage(stage_name)
	if stage == null:
		return null
	for op: Resource in stage.operations:
		if op.module_name == module_name:
			return op
	return null

func _find_input(op: Resource, input_name: String) -> Resource:
	for entry: Resource in op.inputs:
		if entry.input_name == input_name:
			return entry
	return null

func _sim_fresh_control(effect: Resource, steps: int = 30) -> Dictionary:
	var p := Player.new()
	p.autoplay = false
	root.add_child(p)
	p.effect = effect
	for i in steps:
		p.advance(STEP)
	var snap: Array = p.get_particle_snapshot()
	var count := p.get_particle_count()
	var first_vel := Vector3.ZERO
	var first_color := Color.WHITE
	if not snap.is_empty():
		first_vel = snap[0].get("world_velocity", Vector3.ZERO)
		first_color = snap[0].get("color", Color.WHITE)
	p.queue_free()
	return {"count": count, "vel": first_vel, "color": first_color, "snap": snap}

func _test_workspace_minimal_sprite() -> void:
	print("--- Test 1: Workspace Minimal Sprite Emitter (Pause & Play, Details controls, Undo/Redo, Save/Reload) ---")
	var editor := Workspace.instantiate()
	root.add_child(editor)
	await process_frame
	editor._new_effect()
	editor._add_emitter(true)
	await process_frame
	await process_frame

	var eff: Resource = editor.effect
	check(eff != null and eff.emitters.size() == 1, "minimal sprite emitter created")
	var em: Resource = eff.emitters[0]
	var spawn_rate_mod: Resource = _find_module(em, "EmitterUpdate", "SpawnRate")
	var add_vel_mod: Resource = _find_module(em, "ParticleSpawn", "AddVelocity")
	var init_mod: Resource = _find_module(em, "ParticleSpawn", "V2/InitializeParticle")
	check(spawn_rate_mod != null and add_vel_mod != null and init_mod != null, "starter modules present")

	# Seek to 0.5s while paused
	editor.is_playing = false
	editor._seek(0.5)
	await process_frame
	check(is_equal_approx(editor.preview_time, 0.5), "paused playhead at 0.5s")
	var base_count: int = editor.player.get_particle_count()
	var base_snap: Array = editor.player.get_particle_snapshot()
	check(base_count > 0 and base_count <= 10, "baseline SpawnRate=10 count (%d)" % base_count)
	var base_vel: Vector3 = base_snap[0].world_velocity if not base_snap.is_empty() else Vector3.ZERO
	check(base_vel.distance_to(Vector3(0, 0, -1)) < 0.05, "baseline velocity ~(0,0,-1), got %s" % str(base_vel))

	# Select SpawnRate module and edit via real Details SpinBox (10 -> 100)
	editor.selected_emitter = em
	editor._select_module(spawn_rate_mod)
	await process_frame
	var spins: Array[SpinBox] = []
	_find_spinboxes(editor.get_node("%Details"), spins)
	check(not spins.is_empty(), "SpawnRate Details has SpinBox")
	var rebuilds_before: int = editor._preview_rebuild_count
	spins[0].value = 100.0
	await process_frame
	await process_frame

	check(editor._preview_rebuild_count - rebuilds_before == 1,
		"single edit triggers exactly 1 preview rebuild (got %d)" % (editor._preview_rebuild_count - rebuilds_before))
	check(is_equal_approx(editor.preview_time, 0.5), "playhead preserved at 0.5s after SpawnRate edit (got %.3f)" % editor.preview_time)
	check(not editor.is_playing, "pause state preserved after edit")
	check(editor.selected_module == spawn_rate_mod, "selected module preserved after edit")
	var count_100: int = editor.player.get_particle_count()
	var ctrl_100 := _sim_fresh_control(eff, 30)
	check(count_100 == ctrl_100.count and count_100 >= 40,
		"SpawnRate=100 live preview matches fresh control (%d vs %d)" % [count_100, ctrl_100.count])

	# Select AddVelocity and edit Velocity [100,0,0] -> [0,1000,0] via real Details SpinBoxes
	editor._select_module(add_vel_mod)
	await process_frame
	var vspins: Array[SpinBox] = []
	_find_spinboxes(editor.get_node("%Details"), vspins)
	check(vspins.size() >= 3, "AddVelocity Details has 3 vector SpinBoxes (got %d)" % vspins.size())
	var rebuilds_v: int = editor._preview_rebuild_count
	# Coalesced multi-component edit in same frame
	vspins[0].value = 0.0
	vspins[1].value = 1000.0
	vspins[2].value = 0.0
	await process_frame
	await process_frame
	check(editor._preview_rebuild_count - rebuilds_v == 1,
		"same-frame multi-axis vector edit coalesces to 1 rebuild (got %d)" % (editor._preview_rebuild_count - rebuilds_v))
	check(is_equal_approx(editor.preview_time, 0.5), "playhead preserved at 0.5s after Velocity edit")
	var snap_v: Array = editor.player.get_particle_snapshot()
	var new_vel: Vector3 = snap_v[0].world_velocity if not snap_v.is_empty() else Vector3.ZERO
	check(new_vel.distance_to(Vector3(10, 0, 0)) < 0.05,
		"Velocity [0,1000,0] UE -> (10,0,0) Godot m/s, got %s" % str(new_vel))

	# Edit Color on InitializeParticle (DirectSet) via real ColorPickerButton
	editor._select_module(init_mod)
	await process_frame
	var pickers: Array[ColorPickerButton] = []
	_find_color_pickers(editor.get_node("%Details"), pickers)
	if not pickers.is_empty():
		pickers[0].color = Color(0.2, 0.9, 0.3, 1.0)
		pickers[0].color_changed.emit(Color(0.2, 0.9, 0.3, 1.0))
		await process_frame
		await process_frame
		var snap_c: Array = editor.player.get_particle_snapshot()
		var pcol: Color = snap_c[0].color if not snap_c.is_empty() else Color.BLACK
		check(absf(pcol.g - 0.9) < 0.05 and absf(pcol.r - 0.2) < 0.05,
			"Color live edit reflected in particle color (%s)" % str(pcol))

	# Save -> independent load with CACHE_MODE_IGNORE -> standalone AngaraEffect3D
	DirAccess.make_dir_recursive_absolute(ProjectSettings.globalize_path("user://angara-live-qa"))
	var save_path := "user://angara-live-qa/minimal_edited.tres"
	var save_res: Dictionary = NBNativeWorkspaceDocument.save_effect(eff, save_path)
	check(int(save_res.get("error", ERR_CANT_CREATE)) == OK, "saved edited effect to disk (res=%s)" % str(save_res))
	var reloaded: Resource = ResourceLoader.load(save_path, "", ResourceLoader.CACHE_MODE_IGNORE)
	check(reloaded != null, "reloaded saved effect with CACHE_MODE_IGNORE")
	var standalone := _sim_fresh_control(reloaded, 30)
	check(standalone.count == count_100 and standalone.vel.distance_to(Vector3(10, 0, 0)) < 0.05,
		"standalone AngaraEffect3D matches workspace before Save (count=%d vel=%s)" % [standalone.count, str(standalone.vel)])

	# Test Play mode preservation + SpawnRate -> 0
	editor._select_module(spawn_rate_mod)
	await process_frame
	editor.is_playing = true
	spins.clear()
	_find_spinboxes(editor.get_node("%Details"), spins)
	spins[0].value = 0.0
	await process_frame
	await process_frame
	check(editor.is_playing, "Play state preserved after SpawnRate=0 edit")
	check(editor.player.get_particle_count() == 0, "SpawnRate=0 produces 0 particles (got %d)" % editor.player.get_particle_count())

	# Test Undo / Redo
	editor.history.undo()
	await process_frame
	await process_frame
	check(editor.player.get_particle_count() >= 40, "Undo restores SpawnRate=100 particles (got %d)" % editor.player.get_particle_count())
	editor.history.redo()
	await process_frame
	await process_frame
	check(editor.player.get_particle_count() == 0, "Redo restores SpawnRate=0 particles (got %d)" % editor.player.get_particle_count())

	# Test two tabs: pending deferred refresh cancelled on tab switch
	editor._new_effect()
	await process_frame
	editor._activate_tab(0)
	await process_frame
	var tab1_rebuilds_before: int = editor._preview_rebuild_count
	editor._schedule_preview_refresh_for_edit()
	editor._activate_tab(1)
	await process_frame
	await process_frame
	check(editor._active_tab_index == 1 and editor._preview_rebuild_count == tab1_rebuilds_before + 1,
		"tab switch cancels stale deferred refresh (only 1 rebuild for new tab)")

	editor.queue_free()
	await process_frame

func _test_shared_plan_isolation_and_curve_lut() -> void:
	print("--- Test 2: Shared Plan Isolation, Instance Overrides, & Curve LUT Refresh ---")
	var embers: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE)
	check(embers != null, "loaded embers.tres")
	var orig_ops_size: int = embers.emitters[0].get_stage("ParticleSpawn").operations.size()

	var p1 := Player.new()
	var p2 := Player.new()
	p1.autoplay = false
	p2.autoplay = false
	p1.user_parameters = {"User.EmissionRate": 20.0}
	p2.user_parameters = {"User.EmissionRate": 120.0}
	root.add_child(p1)
	root.add_child(p2)
	p1.effect = embers
	p2.effect = embers
	for i in 30:
		p1.advance(STEP)
		p2.advance(STEP)
	check(p2.get_particle_count() > p1.get_particle_count() * 2,
		"two players with different instance overrides stay isolated (%d vs %d)" % [p1.get_particle_count(), p2.get_particle_count()])
	check(embers.emitters[0].get_stage("ParticleSpawn").operations.size() == orig_ops_size,
		"original effect stage operations array not mutated by players")
	p1.queue_free()
	p2.queue_free()

	# Test Curve LUT refresh when keys change on an existing curve_di with uses_lut=true
	var raw_curve := {
		"bUseLUT": true,
		"bOptimizeLUT": true,
		"Curve": {
			"keys": [
				{"time": 0.0, "value": 1.0, "interp_mode": 0},
				{"time": 1.0, "value": 1.0, "interp_mode": 0},
			]
		}
	}
	var prepared_a: Dictionary = NBNativeCurves.prepare(raw_curve, "DI<Curve>")
	check(bool(prepared_a.get("uses_lut", false)), "prepared curve uses LUT")
	check(absf(NBNativeCurves.sample(prepared_a, 0.5) - 1.0) < 0.02, "initial LUT sample at t=0.5 is 1.0")
	# Simulate in-place key edit on already-prepared curve_di (leaving stale lut intact!)
	var edited_di: Dictionary = prepared_a.duplicate(true)
	edited_di["channels"][0]["keys"][0]["value"] = 5.0
	edited_di["channels"][0]["keys"][1]["value"] = 9.0
	var prepared_b: Dictionary = NBNativeCurves.prepare(edited_di, "DI<Curve>")
	var s0: float = NBNativeCurves.sample(prepared_b, 0.0)
	var s1: float = NBNativeCurves.sample(prepared_b, 1.0)
	check(absf(s0 - 5.0) < 0.05 and absf(s1 - 9.0) < 0.05,
		"re-preparing edited curve_di rebuilds LUT (t=0: %.2f, t=1: %.2f)" % [s0, s1])

	# Test GPU emitter live edit (RenderingDevice)
	if RenderingServer.get_rendering_device() != null:
		var gpu_eff: Resource = embers.duplicate(true)
		var sim_t := EffectInput.new()
		sim_t.input_name = "SimTarget"
		sim_t.value = "GPUComputeSim"
		gpu_eff.emitters[0].settings.append(sim_t)
		var gp := Player.new()
		gp.autoplay = false
		gp._authoring_preview = true
		root.add_child(gp)
		gp.effect = gpu_eff
		for i in 30:
			gp.advance(STEP)
		var gpu_base := gp.get_particle_count()
		# Edit User.EmissionRate default on GPU effect
		for up: Resource in gpu_eff.user_parameters:
			if up.input_name == "EmissionRate" or up.input_name == "User.EmissionRate":
				up.value = 10.0
		gpu_eff.emit_changed()
		gp.restart()
		for i in 30:
			gp.advance(STEP)
		var gpu_low := gp.get_particle_count()
		check(gpu_base > 25 and gpu_low < gpu_base / 2,
			"GPU emitter live edit updates particle count (%d -> %d)" % [gpu_base, gpu_low])
		gp.queue_free()

func _test_imported_niagara_effects() -> void:
	print("--- Test 3: Imported Niagara Effects (NS_PoisonCannibalPlant/Rock001 & NS_DashMagma/Rock) ---")
	var plant_path := "res://niagara_imports/5ed5d111fc9b/Game/__GroundAttackVFX/NS/NS_PoisonCannibalPlant/effect.tres"
	var magma_path := "res://niagara_imports/5ed5d111fc9b/Game/__GroundAttackVFX/NS/NS_DashMagma/effect.tres"
	if not ResourceLoader.exists(plant_path) or not ResourceLoader.exists(magma_path):
		print("SKIP: imported reference effects not present in res://niagara_imports")
		return

	# 3A: NS_PoisonCannibalPlant / Rock001 SpawnRate 20 -> 200 -> 0 -> 20
	var plant: Resource = ResourceLoader.load(plant_path, "", ResourceLoader.CACHE_MODE_IGNORE)
	check(plant != null, "loaded NS_PoisonCannibalPlant (read-only)")
	var rock001: Resource = null
	for em: Resource in plant.emitters:
		if em.display_name == "Rock001":
			rock001 = em
			break
	check(rock001 != null, "found Rock001 emitter")
	var sr_mod: Resource = _find_module(rock001, "EmitterUpdate", "SpawnRate")
	var sr_in: Resource = _find_input(sr_mod, "SpawnRate")
	check(sr_in != null and is_equal_approx(float(sr_in.value), 20.0), "Rock001 SpawnRate starts at 20")

	var run_plant := func(strict_rng: bool = false) -> Dictionary:
		var p := Player.new()
		p.autoplay = false
		p._authoring_preview = true
		p.use_compiled_source_rng = strict_rng
		root.add_child(p)
		p.effect = plant
		var samples: Array[int] = []
		for i in 60:
			p.advance(STEP)
			if (i + 1) % 10 == 0:
				samples.append(int(p.get_emitter_particle_counts().get("Rock001", 0)))
		var errs := p.diagnostics.filter(func(d): return d.get("severity", "") == "error")
		var exec_src := {}
		for st in p._emitters:
			if st.plan.source == rock001:
				exec_src = st.plan.get("execution_sources", {})
		p.queue_free()
		return {"samples": samples, "errors": errs, "exec_src": exec_src}

	var base_res: Dictionary = run_plant.call(false)
	check(base_res.errors.is_empty(), "Rock001 baseline has 0 errors")
	print("Rock001 baseline (20): ", base_res.samples, " src=", base_res.exec_src)

	# Edit SpawnRate 20 -> 200
	sr_in.value = 200.0
	plant.emit_changed()
	var res_200: Dictionary = run_plant.call(false)
	check(res_200.errors.is_empty(), "Rock001 SpawnRate=200 has 0 errors: " + str(res_200.errors))
	check(res_200.samples[5] > base_res.samples[5] * 3,
		"Rock001 SpawnRate=200 significantly increases particle count (%s vs %s)" % [str(res_200.samples), str(base_res.samples)])
	check(res_200.exec_src.get("spawn_schedule", "") == "native_system+authored_override",
		"Rock001 uses native_system+authored_override schedule (%s)" % str(res_200.exec_src))
	check(res_200.exec_src.get("ParticleSpawn", "") == "ue_native_vm" and res_200.exec_src.get("ParticleUpdate", "") == "ue_native_vm",
		"Rock001 keeps ParticleSpawn/Update on ue_native_vm (%s)" % str(res_200.exec_src))

	# Verify strict mode still catches drift
	var strict_res: Dictionary = run_plant.call(true)
	check(not strict_res.errors.is_empty(), "strict mode still reports mismatch on edited source")

	# Edit SpawnRate 200 -> 0
	sr_in.value = 0.0
	plant.emit_changed()
	var res_0: Dictionary = run_plant.call(false)
	check(res_0.errors.is_empty(), "Rock001 SpawnRate=0 has 0 errors")
	check(res_0.samples[5] < base_res.samples[5] and res_0.samples[0] > 0,
		"Rock001 SpawnRate=0 keeps bursts but stops rate births (%s)" % str(res_0.samples))

	# Restore 0 -> 20 (Undo)
	sr_in.value = 20.0
	plant.emit_changed()
	var res_undo: Dictionary = run_plant.call(false)
	check(res_undo.samples == base_res.samples and res_undo.exec_src.get("spawn_schedule", "") == "native_system",
		"Rock001 undo restores exact baseline counts (%s) and native_system" % str(res_undo.samples))

	# 3B: NS_DashMagma / Rock ParticleSpawn.AddVelocity
	var magma: Resource = ResourceLoader.load(magma_path, "", ResourceLoader.CACHE_MODE_IGNORE)
	check(magma != null, "loaded NS_DashMagma (read-only)")
	var rock: Resource = null
	for em: Resource in magma.emitters:
		if em.display_name == "Rock":
			rock = em
			break
	check(rock != null, "found NS_DashMagma/Rock emitter")
	var av_mod: Resource = _find_module(rock, "ParticleSpawn", "AddVelocity")
	var av_vel: Resource = _find_input(av_mod, "Velocity")
	var av_scale: Resource = _find_input(av_mod, "VelocitySpeedScale")
	check(av_mod != null and av_vel != null, "found AddVelocity on NS_DashMagma/Rock")

	var run_magma := func(eff_res: Resource) -> Dictionary:
		var p := Player.new()
		p.autoplay = false
		p._authoring_preview = true
		root.add_child(p)
		p.effect = eff_res
		for i in 15:
			p.advance(STEP)
		var errs := p.diagnostics.filter(func(d): return d.get("severity", "") == "error" and str(d.get("emitter", "")) in ["", "Rock"])
		var avg_vel := Vector3.ZERO
		var rock_count := 0
		var exec_src := {}
		for st in p._emitters:
			if st.plan.source.display_name == "Rock":
				exec_src = st.plan.get("execution_sources", {})
		for pt in p.get_particle_snapshot():
			if str(pt.get("emitter", "")) == "Rock":
				avg_vel += pt.get("world_velocity", Vector3.ZERO)
				rock_count += 1
		if rock_count > 0:
			avg_vel /= float(rock_count)
		p.queue_free()
		return {"count": rock_count, "avg_vel": avg_vel, "errors": errs, "exec_src": exec_src}

	var magma_base: Dictionary = run_magma.call(magma)
	check(magma_base.errors.is_empty(), "NS_DashMagma baseline has 0 errors")
	print("NS_DashMagma/Rock baseline: count=%d avg_vel=%s src=%s" % [magma_base.count, str(magma_base.avg_vel), str(magma_base.exec_src)])

	# Replace expression Velocity with known vector [0, 2000, 0] UE (+X 20 m/s in Godot!)
	av_vel.value = [0.0, 2000.0, 0.0]
	if av_scale != null:
		av_scale.value = 1.0
	magma.emit_changed()
	var magma_edit: Dictionary = run_magma.call(magma)
	check(magma_edit.errors.is_empty(), "NS_DashMagma edited AddVelocity has 0 errors: " + str(magma_edit.errors))
	check(magma_edit.exec_src.get("ParticleSpawn", "") == "authored_cpu" and magma_edit.exec_src.get("ParticleUpdate", "") == "ue_native_vm",
		"NS_DashMagma/Rock uses hybrid authored_cpu spawn + ue_native_vm update (%s)" % str(magma_edit.exec_src))
	check(magma_edit.count > 0 and magma_edit.avg_vel.x > 5.0 and magma_edit.avg_vel.distance_to(magma_base.avg_vel) > 5.0,
		"NS_DashMagma/Rock edited Velocity shifts world_velocity to +X (before=%s after=%s)" % [str(magma_base.avg_vel), str(magma_edit.avg_vel)])

	# Save edited imported effect to user:// and verify standalone reload picks same hybrid path
	var saved_magma := "user://angara-live-qa/magma_edited.tres"
	var ms_res: Dictionary = NBNativeWorkspaceDocument.save_effect(magma, saved_magma)
	check(int(ms_res.get("error", ERR_CANT_CREATE)) == OK, "saved edited NS_DashMagma to temp path")
	var magma_reloaded: Resource = ResourceLoader.load(saved_magma, "", ResourceLoader.CACHE_MODE_IGNORE)
	var magma_stand: Dictionary = run_magma.call(magma_reloaded)
	check(magma_stand.errors.is_empty() and magma_stand.avg_vel.x > 5.0,
		"reloaded edited NS_DashMagma matches hybrid execution outside workspace (avg_vel=%s)" % str(magma_stand.avg_vel))

func run() -> void:
	await _test_workspace_minimal_sprite()
	await _test_shared_plan_isolation_and_curve_lut()
	await _test_imported_niagara_effects()
	print("editor_live_edit_test | failures %d" % failures)
	quit(1 if failures > 0 else 0)
