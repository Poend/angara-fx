@tool
extends RefCounted
## Manages NBNativeGrid2D GPU solvers for translated Grid2D fluid templates (Gas 2D, ShallowWater 2D, FLIP 2D).

static func _bind_tex(emitter: Dictionary, tex: Texture2D) -> void:
	if tex == null:
		return
	for renderer: Dictionary in emitter.get("renderers", []):
		for mat in renderer.get("materials", []):
			if mat is ShaderMaterial:
				(mat as ShaderMaterial).set_shader_parameter("sim_tex", tex)

static func _init_droplets() -> Array[Dictionary]:
	var drops: Array[Dictionary] = []
	for i in range(6):
		var a := float(i) * (TAU / 6.0) + 0.35
		var rad := 0.18 + 0.08 * float(i % 2)
		drops.append({
			"uv": Vector2(0.5 + cos(a) * rad, 0.5 + sin(a) * rad),
			"y": 0.45 + 0.35 * float(i),
			"vy": -0.8 - 0.3 * float(i % 3),
			"vx": cos(a + 1.2) * 0.08,
			"vz": sin(a + 1.2) * 0.08,
		})
	return drops

static func setup(emitters: Array, existing: Array) -> Array:
	dispose(existing)
	var out: Array = []
	for emitter: Dictionary in emitters:
		var src: Resource = emitter.get("plan", {}).get("source")
		if src == null or not src.has_meta("grid2d_fluid_config"):
			continue
		var cfg: Dictionary = src.get_meta("grid2d_fluid_config")
		var grid := NBNativeGrid2D.new()
		var err: String = grid.initialize(cfg, false)
		if not err.is_empty():
			push_warning("Grid2D Fluid init failed: %s" % err)
			continue
		var mode := str(cfg.get("mode", "gas"))
		if mode == "shallow_water" and not bool(cfg.get("has_particle_collisions", false)):
			# Inject smooth circular wave disturbance inside CFL stability limits.
			grid.step(0.016, {
				"position_uv": cfg.get("drop_uv", Vector2(0.5, 0.5)),
				"radius_uv": float(cfg.get("drop_radius_uv", 0.095)),
				"height": 8.5,
				"velocity": Vector2.ZERO,
			})
		elif mode == "flip" and not bool(cfg.get("is_hose", false)):
			# Nudge the settled 2D pool surface slightly so water waves visibly catch light.
			grid.step(0.008, {
				"collider_uv": Vector2(0.32, 0.44),
				"collider_radius_uv": 0.075,
				"collider_vel": Vector2(2.8, -0.5),
			})
		elif mode == "gas":
			grid.step(0.008, {
				"position_uv": Vector2(0.5, 0.12),
				"radius_uv": 0.075,
				"density": 2.6,
				"temperature": 4.0 if bool(cfg.get("use_fire", false)) else 1.4,
				"velocity": Vector2(0.0, 6.5),
			})
		_bind_tex(emitter, grid.get_texture())
		out.append({
			"emitter": emitter,
			"grid": grid,
			"cfg": cfg,
			"age": 0.0,
			"droplets": _init_droplets(),
			"secondary_drop": false,
		})
	return out

static func step_all(solvers: Array, delta: float, frame_colliders: Array) -> void:
	if solvers.is_empty() or delta <= 0.0:
		return
	var dt := minf(delta, 0.033333)
	for entry: Dictionary in solvers:
		var grid: NBNativeGrid2D = entry.get("grid")
		if grid == null:
			continue
		var cfg: Dictionary = entry.get("cfg", {})
		var age: float = float(entry.get("age", 0.0)) + dt
		entry["age"] = age
		var mode := str(cfg.get("mode", "gas"))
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
			if bool(cfg.get("has_particle_collisions", false)):
				var drops: Array = entry.get("droplets", [])
				var imps: Array = []
				for d: Dictionary in drops:
					d["vy"] = float(d["vy"]) - 5.5 * dt
					d["y"] = float(d["y"]) + float(d["vy"]) * dt
					var uvp: Vector2 = d["uv"] + Vector2(float(d["vx"]), float(d["vz"])) * dt
					if uvp.x < 0.12 or uvp.x > 0.88:
						d["vx"] = -float(d["vx"])
						uvp.x = clampf(uvp.x, 0.12, 0.88)
					if uvp.y < 0.12 or uvp.y > 0.88:
						d["vz"] = -float(d["vz"])
						uvp.y = clampf(uvp.y, 0.12, 0.88)
					d["uv"] = uvp
					if float(d["y"]) <= 0.0:
						d["y"] = 0.0
						d["vy"] = randf_range(1.6, 2.8)
						imps.append({
							"position_uv": uvp,
							"radius_uv": 0.075,
							"height": -7.5,
							"velocity": Vector2(float(d["vx"]) * 1.6, float(d["vz"]) * 1.6),
						})
				if not imps.is_empty():
					impulse["impulses"] = imps
			elif not bool(entry.get("secondary_drop", false)) and age >= 0.35:
				entry["secondary_drop"] = true
				impulse = {
					"position_uv": Vector2(0.36, 0.58),
					"radius_uv": 0.075,
					"height": -3.2,
					"velocity": Vector2.ZERO,
				}
		else:
			# flip 2D
			if bool(cfg.get("is_hose", false)):
				impulse = {
					"emit_count": 190,
					"emit_uv": cfg.get("emit_uv", Vector2(0.14, 0.72)),
					"emit_radius_uv": float(cfg.get("emit_radius_uv", 0.05)),
					"emit_vel": cfg.get("emit_vel", Vector2(5.5, 0.2)),
				}
			else:
				var sweep_x := 0.5 + 0.28 * sin(age * 2.6)
				var vx := 0.28 * 2.6 * cos(age * 2.6) * 4.2
				impulse = {
					"collider_uv": Vector2(sweep_x, 0.42),
					"collider_radius_uv": 0.065,
					"collider_vel": Vector2(vx, -0.35),
				}
		if not frame_colliders.is_empty():
			var c0: Variant = frame_colliders[0]
			if c0 is Dictionary and mode == "flip":
				var pos3: Vector3 = c0.get("position", Vector3.ZERO)
				impulse["collider_uv"] = Vector2(clampf(0.5 + pos3.y * 0.001, 0.1, 0.9), clampf(0.5 + pos3.z * 0.001, 0.1, 0.9))
				impulse["collider_radius_uv"] = clampf(float(c0.get("radius", 40.0)) * 0.0012, 0.04, 0.16)

		grid.step(dt, impulse)
		_bind_tex(entry.get("emitter", {}), grid.get_texture())

static func dispose(solvers: Array) -> void:
	for entry: Dictionary in solvers:
		var grid: NBNativeGrid2D = entry.get("grid")
		if grid != null:
			grid.dispose()
	solvers.clear()
