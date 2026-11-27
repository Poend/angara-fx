@tool
extends RefCounted
## Manages NBNativeGrid2D GPU solvers for translated Grid2D fluid systems (Gas 2D, ShallowWater 2D, FLIP 2D).

static func _bind_tex(emitter: Dictionary, tex: Texture2D) -> void:
	if tex == null:
		return
	for renderer: Dictionary in emitter.get("renderers", []):
		for mat in renderer.get("materials", []):
			if mat is ShaderMaterial:
				var sm := mat as ShaderMaterial
				if sm.get_shader_parameter("sim_tex") != tex:
					sm.set_shader_parameter("sim_tex", tex)

static func _create_osc_sphere(emitter: Dictionary, osc: Dictionary) -> MeshInstance3D:
	if not bool(osc.get("enabled", false)):
		return null
	var host: Node = null
	for renderer: Dictionary in emitter.get("renderers", []):
		var inst: Variant = renderer.get("instance")
		if inst is Node and is_instance_valid(inst) and (inst as Node).get_parent() != null:
			host = (inst as Node).get_parent()
			break
	if host == null:
		return null
	var rad := maxf(0.05, float(osc.get("radius_m", 1.0)))
	var sm := SphereMesh.new()
	sm.radius = rad
	sm.height = rad * 2.0
	var mat := StandardMaterial3D.new()
	mat.albedo_color = Color(0.46, 0.44, 0.40, 1.0)
	mat.roughness = 0.68
	mat.metallic = 0.0
	sm.material = mat
	var mi := MeshInstance3D.new()
	mi.name = "SWCollisionSphere"
	mi.mesh = sm
	var scale_m := float(osc.get("scale_cm", 800.0)) * 0.01
	var bias_m := float(osc.get("bias_cm", 0.0)) * 0.01
	var waterline_y := float(osc.get("rest_height_m", 0.5)) * 0.5 - rad * 0.12
	# UE +X maps to Godot -Z (or UV.y along PlaneMesh Z); seated slightly submerged for UE-like meniscus.
	mi.position = Vector3(0.0, waterline_y, -(bias_m + scale_m))
	host.add_child(mi)
	return mi

static func setup(emitters: Array, existing: Array) -> Array:
	dispose(existing)
	var out: Array = []
	for emitter: Dictionary in emitters:
		var src: Resource = emitter.get("plan", {}).get("source")
		if src == null or not src.has_meta("grid2d_fluid_config"):
			continue
		var cfg: Dictionary = (src.get_meta("grid2d_fluid_config") as Dictionary).duplicate(true)
		var grid := NBNativeGrid2D.new()
		var err: String = grid.initialize(cfg, false)
		if not err.is_empty():
			push_warning("Grid2D Fluid init failed: %s" % err)
			continue
		var mode := str(cfg.get("mode", "gas"))
		if mode == "gas":
			grid.step(0.008, {
				"position_uv": Vector2(0.5, 0.12),
				"radius_uv": 0.075,
				"density": 2.6,
				"temperature": 4.0 if bool(cfg.get("use_fire", false)) else 1.4,
				"velocity": Vector2(0.0, 6.5),
			})
		_bind_tex(emitter, grid.get_texture())
		var osc: Dictionary = cfg.get("oscillating_collider", {"enabled": false})
		out.append({
			"emitter": emitter,
			"grid": grid,
			"cfg": cfg,
			"age": 0.0,
			"rate_carry": 0.0,
			"osc_mesh": _create_osc_sphere(emitter, osc),
		})
	return out

static func step_all(solvers: Array, delta: float, frame_colliders: Array, substeps: int = -1, fixed_dt: float = 1.0 / 60.0, spawn_scale: float = 1.0) -> void:
	if solvers.is_empty():
		return
	var steps_to_run := substeps
	var step_dt := fixed_dt
	if steps_to_run < 0:
		if delta <= 0.0:
			return
		steps_to_run = maxi(1, int(round(delta / maxf(fixed_dt, 0.001))))
		step_dt = delta / float(steps_to_run)
	if steps_to_run <= 0 or step_dt <= 0.0:
		return

	for entry: Dictionary in solvers:
		var grid: NBNativeGrid2D = entry.get("grid")
		if grid == null:
			continue
		var cfg: Dictionary = entry.get("cfg", {})
		var mode := str(cfg.get("mode", "gas"))

		for _s in range(steps_to_run):
			var age: float = float(entry.get("age", 0.0)) + step_dt
			entry["age"] = age
			var impulse := {}

			if mode == "gas":
				var use_fire := bool(cfg.get("use_fire", false))
				var sway := sin(age * 4.2) * 0.06
				var vx := cos(age * 5.8) * 2.2
				impulse = {
					"position_uv": Vector2(0.5 + sway, 0.12),
					"radius_uv": 0.068,
					"density": 2.4 if not use_fire else 1.8,
					"temperature": 4.2 if use_fire else 1.4,
					"velocity": Vector2(vx, 6.8),
				}
			elif mode == "shallow_water":
				var imps: Array = []
				var osc: Dictionary = cfg.get("oscillating_collider", {"enabled": false})
				var wsz: Vector2 = cfg.get("world_size_m", Vector2(10.0, 10.0))
				if bool(osc.get("enabled", false)):
					var period := maxf(0.1, float(osc.get("period", 8.0)))
					var omega := TAU / period
					var amp_m := float(osc.get("scale_cm", 800.0)) * 0.01
					var bias_m := float(osc.get("bias_cm", 0.0)) * 0.01
					var rad_m := maxf(0.05, float(osc.get("radius_m", 1.0)))
					# Cosine(NormalizedAngle = Emitter.Age, Period = 8.0, Scale = 800.0) along UE +X (-> Godot -Z / UV.y).
					var x_ue_m := bias_m + amp_m * cos(omega * age)
					var vx_ue_m := -amp_m * omega * sin(omega * age)
					var z_godot := -x_ue_m
					var vz_godot := -vx_ue_m
					var waterline_y := float(osc.get("rest_height_m", float(cfg.get("rest_height", 0.5)))) * 0.5 - rad_m * 0.12
					var osc_mi: Variant = entry.get("osc_mesh")
					if is_instance_valid(osc_mi):
						(osc_mi as Node3D).position = Vector3(0.0, waterline_y, z_godot)
					var uv_y := 0.5 + z_godot / maxf(wsz.y, 0.01)
					if uv_y >= -0.05 and uv_y <= 1.05:
						var uv_pos := Vector2(0.5, clampf(uv_y, 0.02, 0.98))
						imps.append({
							"position_uv": uv_pos,
							"radius_uv": rad_m / maxf(maxf(wsz.x, wsz.y), 0.01),
							"height": -clampf(absf(vz_godot) * 1.15, 0.45, 6.5),
							"velocity": Vector2(0.0, vz_godot * 4.2),
						})
				for c_var in frame_colliders:
					if c_var is Dictionary:
						var cd := c_var as Dictionary
						var p_ue: Vector3 = cd.get("position", Vector3.ZERO)
						var v_ue: Vector3 = cd.get("velocity", Vector3.ZERO)
						var p_g := Vector3(p_ue.y, p_ue.z, -p_ue.x) * 0.01
						var v_g := Vector3(v_ue.y, v_ue.z, -v_ue.x) * 0.01
						var rad_m := maxf(0.05, float(cd.get("radius", 50.0)) * 0.01)
						if absf(p_g.y) <= rad_m + 0.6:
							imps.append({
								"position_uv": Vector2(clampf(0.5 + p_g.x / maxf(wsz.x, 0.01), 0.02, 0.98), clampf(0.5 + p_g.z / maxf(wsz.y, 0.01), 0.02, 0.98)),
								"radius_uv": rad_m / maxf(maxf(wsz.x, wsz.y), 0.01),
								"height": -1.8,
								"velocity": Vector2(v_g.x, v_g.z),
							})
				if not imps.is_empty():
					impulse["impulses"] = imps
			else:
				# 2D FLIP: exact per-second rate carry + scene colliders only (no fake sine collider in Pool!)
				var erate := float(cfg.get("emit_rate", 0.0)) * maxf(0.0, spawn_scale)
				if erate > 0.0:
					var rc := float(entry.get("rate_carry", 0.0)) + erate * step_dt
					var n_emit := clampi(int(floor(rc + 1e-6)), 0, 16384)
					entry["rate_carry"] = maxf(0.0, rc - float(n_emit))
					if n_emit > 0:
						impulse["emit_count"] = n_emit
						impulse["emit_pos_m"] = cfg.get("emit_pos_m", Vector2(5.12, 2.0))
						impulse["emit_radius_m"] = float(cfg.get("emit_radius_m", 0.5))
						impulse["emit_vel"] = cfg.get("emit_vel", Vector2(5.0, 0.0))
				if not frame_colliders.is_empty() and frame_colliders[0] is Dictionary:
					var c0 := frame_colliders[0] as Dictionary
					var ww := maxf(0.1, float(cfg.get("world_w", 10.24)))
					var wh := maxf(0.1, float(cfg.get("world_h", 5.12)))
					var p3: Vector3 = c0.get("position", Vector3.ZERO)
					var v3: Vector3 = c0.get("velocity", Vector3.ZERO)
					var pg := Vector3(p3.y, p3.z, -p3.x) * 0.01
					var vg := Vector3(v3.y, v3.z, -v3.x) * 0.01
					impulse["collider_uv"] = Vector2(clampf(0.5 + pg.x / ww, 0.02, 0.98), clampf(pg.y / wh, 0.02, 0.98))
					impulse["collider_radius_uv"] = clampf((float(c0.get("radius", 50.0)) * 0.01) / maxf(ww, wh), 0.02, 0.25)
					impulse["collider_vel"] = Vector2(vg.x, vg.y)

			grid.step(step_dt, impulse)

		_bind_tex(entry.get("emitter", {}), grid.get_texture())

static func dispose(solvers: Array) -> void:
	for entry: Dictionary in solvers:
		var omi: Variant = entry.get("osc_mesh")
		if is_instance_valid(omi):
			var node := omi as Node
			if node.get_parent() != null:
				node.get_parent().remove_child(node)
			node.queue_free()
		var grid: NBNativeGrid2D = entry.get("grid")
		if grid != null:
			grid.dispose()
	solvers.clear()
