@tool
extends RefCounted
## Manages NBNativeFLIPFluid GPU solvers and ballistic spray droplets for translated Grid3D FLIP emitters.

const MAX_SPRAY_DROPLETS := 900

static func _seed_tank(cfg: Dictionary) -> PackedFloat32Array:
	var h_m: float = float(cfg.get("water_height_m", 0.0))
	if h_m <= 0.005:
		return PackedFloat32Array()
	var bmin: Vector3 = cfg.get("bounds_min", Vector3(-2, 0, -2))
	var bmax: Vector3 = cfg.get("bounds_max", Vector3(2, 2, 2))
	var nx: int = int(cfg.get("nx", 32))
	var ny: int = int(cfg.get("ny", 32))
	var nz: int = int(cfg.get("nz", 32))
	var ext: Vector3 = bmax - bmin
	var dx: float = ext.x / float(nx)
	var dy: float = ext.y / float(ny)
	var dz: float = ext.z / float(nz)
	var max_y: float = minf(bmin.y + h_m, bmax.y - dy)
	var ppc: int = clampi(int(cfg.get("particles_per_cell", 6)), 1, 8)
	var cell_x := maxi(1, nx - 2)
	var cell_z := maxi(1, nz - 2)
	var ny_fill := 0
	for iy in range(1, ny - 1):
		if bmin.y + float(iy) * dy < max_y:
			ny_fill += 1
	var total_cells := maxi(1, cell_x * cell_z * maxi(1, ny_fill))
	var max_parts: int = int(cfg.get("max_particles", 120000))
	# Reserve room for continuous nozzle emission in Hose so seeded tank leaves buffer headroom.
	var tank_budget := mini(max_parts, total_cells * ppc)
	if float(cfg.get("emit_rate", 0.0)) > 0.0:
		tank_budget = mini(tank_budget, int(float(max_parts) * 0.78))
	var ppc_float := minf(float(ppc), float(tank_budget) / float(total_cells))
	# Ensure every cell inside the water volume gets at least 1 particle unless total_cells > tank_budget.
	var out := PackedFloat32Array()
	var rng := RandomNumberGenerator.new()
	rng.seed = 1337
	# 2x2x2 stratified sub-cell offsets so ppc 1..8 spreads evenly without clumping or grid aliasing.
	const SUB_OFF := [
		Vector3(0.25, 0.25, 0.25), Vector3(0.75, 0.25, 0.75),
		Vector3(0.75, 0.75, 0.25), Vector3(0.25, 0.75, 0.75),
		Vector3(0.75, 0.25, 0.25), Vector3(0.25, 0.75, 0.25),
		Vector3(0.25, 0.25, 0.75), Vector3(0.75, 0.75, 0.75),
	]
	var carry := 0.0
	for iy in range(1, ny - 1):
		var y0 := bmin.y + float(iy) * dy
		if y0 >= max_y:
			break
		for iz in range(1, nz - 1):
			var z0 := bmin.z + float(iz) * dz
			for ix in range(1, nx - 1):
				var x0 := bmin.x + float(ix) * dx
				carry += ppc_float
				var count_here := clampi(int(floor(carry + 1e-4)), 0, 8)
				carry -= float(count_here)
				for pi in range(count_here):
					if out.size() / 6 >= tank_budget:
						return out
					var base: Vector3 = SUB_OFF[pi]
					var px := x0 + clampf(base.x + (rng.randf() - 0.5) * 0.35, 0.05, 0.95) * dx
					var py := y0 + clampf(base.y + (rng.randf() - 0.5) * 0.35, 0.05, 0.95) * dy
					var pz := z0 + clampf(base.z + (rng.randf() - 0.5) * 0.35, 0.05, 0.95) * dz
					if py > max_y:
						continue
					out.append(px)
					out.append(py)
					out.append(pz)
					out.append(0.0)
					out.append(0.0)
					out.append(0.0)
	return out

static func _sample_nozzle(cfg: Dictionary, count: int, rng: RandomNumberGenerator) -> PackedFloat32Array:
	var out := PackedFloat32Array()
	if count <= 0:
		return out
	var center: Vector3 = cfg.get("nozzle_pos", Vector3(0, 1.5, 0))
	var rad: float = maxf(0.05, float(cfg.get("nozzle_radius", 0.4)))
	var bmin: Vector3 = cfg.get("bounds_min", Vector3(-2, 0, -2))
	var bmax: Vector3 = cfg.get("bounds_max", Vector3(2, 2, 2))
	var base_vel: Vector3 = cfg.get("emit_vel", Vector3.ZERO)
	var cone_deg: float = float(cfg.get("cone_angle_deg", 0.0))
	var use_cone: bool = cone_deg > 0.5 and base_vel.length() > 0.01
	var axis := base_vel.normalized() if base_vel.length() > 0.001 else Vector3.UP
	var tan1 := axis.cross(Vector3.UP if absf(axis.y) < 0.9 else Vector3.RIGHT).normalized()
	var tan2 := axis.cross(tan1).normalized()
	var sin_max := sin(deg_to_rad(clampf(cone_deg * 0.5, 1.0, 85.0)))
	var spd_min: float = float(cfg.get("cone_speed_min", base_vel.length() * 0.7))
	var spd_max: float = float(cfg.get("cone_speed_max", base_vel.length() * 1.2))
	for i in range(count):
		var u := rng.randf() * 2.0 - 1.0
		var phi := rng.randf() * TAU
		var s := sqrt(maxf(0.0, 1.0 - u * u))
		var r := pow(rng.randf(), 0.3333) * rad
		var p := center + Vector3(s * cos(phi), u, s * sin(phi)) * r
		var v := base_vel
		if use_cone:
			var a2 := rng.randf() * TAU
			var spread := rng.randf() * sin_max
			var d := (axis + (tan1 * cos(a2) + tan2 * sin(a2)) * spread).normalized()
			v = d * lerpf(spd_min, spd_max, rng.randf())
		# Sub-tick trajectory jitter prevents periodic density banding along continuous streams.
		p += v * (rng.randf() * (1.0 / 60.0))
		p = p.clamp(bmin + Vector3(0.08, 0.08, 0.08), bmax - Vector3(0.08, 0.08, 0.08))
		out.append(p.x)
		out.append(p.y)
		out.append(p.z)
		out.append(v.x)
		out.append(v.y)
		out.append(v.z)
	return out

static func _bind_sdf_to_emitter(emitter: Dictionary, sdf_tex: Texture3D, vel_tex: Texture3D) -> void:
	for renderer: Dictionary in emitter.get("renderers", []):
		for mat in renderer.get("materials", []):
			if mat is ShaderMaterial:
				var sm := mat as ShaderMaterial
				if sdf_tex != null:
					sm.set_shader_parameter("surface_sdf", sdf_tex)
				if vel_tex != null:
					sm.set_shader_parameter("velocity_field", vel_tex)

static func _create_spray_mmi(emitter: Dictionary) -> MultiMeshInstance3D:
	var host: Node = null
	for renderer: Dictionary in emitter.get("renderers", []):
		var inst: Variant = renderer.get("instance")
		if inst is Node and is_instance_valid(inst) and (inst as Node).get_parent() != null:
			host = (inst as Node).get_parent()
			break
	if host == null:
		return null
	var mesh := SphereMesh.new()
	mesh.radius = 0.026
	mesh.height = 0.052
	mesh.radial_segments = 8
	mesh.rings = 4
	var mat := StandardMaterial3D.new()
	mat.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	mat.albedo_color = Color(0.88, 0.96, 1.0, 0.72)
	mat.roughness = 0.12
	mat.specular_mode = BaseMaterial3D.SPECULAR_SCHLICK_GGX
	mat.emission_enabled = true
	mat.emission = Color(0.22, 0.30, 0.38)
	mat.emission_energy_multiplier = 0.65
	mesh.material = mat
	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_3D
	mm.instance_count = MAX_SPRAY_DROPLETS
	mm.visible_instance_count = 0
	mm.mesh = mesh
	var mmi := MultiMeshInstance3D.new()
	mmi.name = "FLIPSprayDroplets"
	mmi.multimesh = mm
	mmi.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	host.add_child(mmi)
	return mmi

static func _spawn_spray_batch(entry: Dictionary, count: int, origin: Vector3, radius: float, base_vel: Vector3, speed_spread: float, radial_speed: float, min_life: float, max_life: float) -> void:
	if count <= 0:
		return
	var droplets: Array = entry.get("droplets", [])
	var rng: RandomNumberGenerator = entry.get("rng")
	for _i in range(count):
		if droplets.size() >= MAX_SPRAY_DROPLETS:
			break
		var theta := rng.randf() * TAU
		var r := sqrt(rng.randf()) * radius
		var p := origin + Vector3(cos(theta) * r, (rng.randf() - 0.35) * radius * 0.6, sin(theta) * r)
		var out_dir := Vector3(cos(theta), rng.randf_range(0.35, 1.25), sin(theta)).normalized()
		var jitter := Vector3(rng.randf_range(-1.0, 1.0), rng.randf_range(-0.3, 1.0), rng.randf_range(-1.0, 1.0)) * speed_spread
		var v := base_vel + out_dir * rng.randf_range(radial_speed * 0.4, radial_speed * 1.25) + jitter
		droplets.append({
			"pos": p,
			"vel": v,
			"age": 0.0,
			"life": rng.randf_range(min_life, max_life),
		})

static func _step_spray(entry: Dictionary, cfg: Dictionary, flip_cols: Array, dt: float) -> void:
	var mmi: MultiMeshInstance3D = entry.get("spray_mmi")
	if mmi == null or not is_instance_valid(mmi):
		return
	var droplets: Array = entry.get("droplets", [])
	var rng: RandomNumberGenerator = entry.get("rng")
	var bmin: Vector3 = cfg.get("bounds_min", Vector3(-2, 0, -2))
	var bmax: Vector3 = cfg.get("bounds_max", Vector3(2, 2, 2))
	var water_h: float = float(cfg.get("water_height_m", 0.0))
	var kill_y: float = bmin.y + maxf(0.02, water_h - 0.05)

	# 1. Continuous nozzle spray + pool impact splash for Hose.
	var erate: float = float(cfg.get("emit_rate", 0.0))
	if erate > 0.0:
		var nozzle_pos: Vector3 = cfg.get("nozzle_pos", Vector3(0, 2.5, 0))
		var nozzle_rad: float = maxf(0.08, float(cfg.get("nozzle_radius", 0.35)))
		var emit_vel: Vector3 = cfg.get("emit_vel", Vector3(0, -3.0, 0))
		var sc: float = float(entry.get("spray_carry", 0.0)) + 115.0 * dt
		var n_jet := clampi(int(floor(sc)), 0, 24)
		entry["spray_carry"] = sc - float(n_jet)
		if n_jet > 0:
			_spawn_spray_batch(entry, n_jet / 2, nozzle_pos, nozzle_rad * 1.15, emit_vel * 0.92, 1.35, 1.1, 0.35, 0.85)
			if water_h > 0.05:
				var impact_pos := Vector3(nozzle_pos.x, bmin.y + water_h + 0.06, nozzle_pos.z)
				_spawn_spray_batch(entry, (n_jet + 1) / 2, impact_pos, nozzle_rad * 1.9, Vector3(0.0, 2.4, 0.0), 0.9, 2.8, 0.4, 0.95)

	# 2. Bow-wave splash droplets kicked up by moving colliders near water level.
	for c_var in flip_cols:
		if not (c_var is Dictionary):
			continue
		var c := c_var as Dictionary
		var cpos: Vector3 = c.get("position", Vector3.ZERO)
		var cvel: Vector3 = c.get("velocity", Vector3.ZERO)
		var cspd := cvel.length()
		var crad := maxf(0.25, float(c.get("radius", 0.5)))
		if cspd > 0.9 and absf(cpos.y - (bmin.y + water_h)) < crad + 0.8:
			var wake_n := clampi(int(round(cspd * 18.0 * dt)), 1, 8)
			_spawn_spray_batch(entry, wake_n, Vector3(cpos.x, bmin.y + water_h + 0.08, cpos.z), crad * 0.9, cvel * 0.35 + Vector3(0.0, 1.9, 0.0), 0.75, 2.2, 0.32, 0.75)

	# 3. Integrate active droplets & pack MultiMesh transforms.
	var kept: Array = []
	var mm := mmi.multimesh
	var vis := 0
	for d_var in droplets:
		var d := d_var as Dictionary
		var age: float = float(d["age"]) + dt
		var life: float = float(d["life"])
		if age >= life:
			continue
		var vel: Vector3 = (d["vel"] as Vector3) + Vector3(0.0, -9.81, 0.0) * dt
		vel *= exp(-0.45 * dt)
		var pos: Vector3 = (d["pos"] as Vector3) + vel * dt
		if pos.x < bmin.x or pos.x > bmax.x or pos.z < bmin.z or pos.z > bmax.z:
			continue
		if vel.y < 0.0 and pos.y < kill_y:
			continue
		d["pos"] = pos
		d["vel"] = vel
		d["age"] = age
		kept.append(d)

		var spd := vel.length()
		var life_fade := sin(clampf(age / maxf(life, 0.01), 0.0, 1.0) * PI)
		var rad_scale := (0.65 + 0.45 * rng.randf() * 0.0) * clampf(0.45 + life_fade * 0.75, 0.35, 1.15)
		var stretch := clampf(1.0 + spd * 0.14, 1.0, 2.2)
		var basis := Basis.IDENTITY
		if spd > 0.15:
			var up_dir := vel / spd
			var side := up_dir.cross(Vector3.UP if absf(up_dir.y) < 0.9 else Vector3.RIGHT).normalized()
			var fwd := side.cross(up_dir).normalized()
			basis = Basis(side * rad_scale, up_dir * (rad_scale * stretch), fwd * rad_scale)
		else:
			basis = Basis.IDENTITY.scaled(Vector3.ONE * rad_scale)
		mm.set_instance_transform(vis, Transform3D(basis, pos))
		vis += 1

	entry["droplets"] = kept
	mm.visible_instance_count = vis

static func setup(emitters: Array, existing: Array) -> Array:
	dispose(existing)
	var out: Array = []
	for emitter: Dictionary in emitters:
		var src: Resource = emitter.get("plan", {}).get("source")
		if src == null or not src.has_meta("flip3d_config"):
			continue
		var cfg: Dictionary = src.get_meta("flip3d_config")
		var flip := NBNativeFLIPFluid.new()
		var initial := _seed_tank(cfg)
		var err := flip.initialize(cfg, initial, false)
		if not err.is_empty():
			push_warning("FLIP3D init failed: %s" % err)
			continue
		var rng := RandomNumberGenerator.new()
		rng.seed = 4242
		var entry := {
			"emitter": emitter,
			"flip": flip,
			"cfg": cfg,
			"rng": rng,
			"rate_carry": 0.0,
			"spray_carry": 0.0,
			"burst_fired": false,
			"age": 0.0,
			"droplets": [],
			"spray_mmi": _create_spray_mmi(emitter),
		}
		_bind_sdf_to_emitter(emitter, flip.get_surface_sdf_texture(), flip.get_surface_texture())
		# Run one tiny settle pass on burst@0 so initial SDF is immediately populated.
		var bcount: int = int(cfg.get("burst_count", 0))
		var btime: float = float(cfg.get("burst_time", 0.0))
		if bcount > 0 and btime <= 0.001:
			var bp := _sample_nozzle(cfg, bcount, rng)
			flip.emit_particles(bp)
			entry["burst_fired"] = true
			_spawn_spray_batch(entry, 320, cfg.get("nozzle_pos", Vector3(0, 1.0, 0)), maxf(0.2, float(cfg.get("nozzle_radius", 0.4))), cfg.get("emit_vel", Vector3(0, 3.0, 0)) + Vector3(0.0, 2.6, 0.0), 1.6, 3.6, 0.45, 1.15)
		if initial.size() > 0 or entry["burst_fired"]:
			flip.step(0.004)
		out.append(entry)
	return out

static func _to_flip_colliders(raw: Array) -> Array:
	var out: Array = []
	for item in raw:
		if not (item is Dictionary):
			continue
		var c := item as Dictionary
		var p: Vector3 = c.get("position", Vector3.ZERO)
		var v: Vector3 = c.get("velocity", Vector3.ZERO)
		var ext: Vector3 = c.get("extents", Vector3(50, 50, 50))
		var ctype := str(c.get("type", "sphere")).to_lower()
		if ctype == "mesh":
			ctype = "box"
		out.append({
			"type": "box" if ctype == "box" else "sphere",
			"position": Vector3(p.y, p.z, -p.x) * 0.01,
			"velocity": Vector3(v.y, v.z, -v.x) * 0.01,
			"radius": float(c.get("radius", 50.0)) * 0.01,
			"extents": Vector3(ext.y, ext.z, ext.x) * 0.01,
		})
	return out

static func step_all(solvers: Array, delta: float, frame_colliders: Array, param_colliders: Variant) -> void:
	if solvers.is_empty() or delta <= 0.0:
		return
	var raw_cols: Array = frame_colliders if not frame_colliders.is_empty() else (param_colliders if param_colliders is Array else [])
	var flip_cols := _to_flip_colliders(raw_cols)
	var dt := minf(delta, 0.033333)
	for entry: Dictionary in solvers:
		var flip: NBNativeFLIPFluid = entry.get("flip")
		if flip == null:
			continue
		var cfg: Dictionary = entry.get("cfg", {})
		var rng: RandomNumberGenerator = entry.get("rng")
		var prev_age: float = float(entry.get("age", 0.0))
		var cur_age: float = prev_age + dt
		entry["age"] = cur_age

		var bcount: int = int(cfg.get("burst_count", 0))
		var btime: float = float(cfg.get("burst_time", 0.0))
		if bcount > 0 and not bool(entry.get("burst_fired", false)) and cur_age >= btime:
			var bp := _sample_nozzle(cfg, bcount, rng)
			flip.emit_particles(bp)
			entry["burst_fired"] = true
			_spawn_spray_batch(entry, 320, cfg.get("nozzle_pos", Vector3(0, 1.0, 0)), maxf(0.2, float(cfg.get("nozzle_radius", 0.4))), cfg.get("emit_vel", Vector3(0, 3.0, 0)) + Vector3(0.0, 2.6, 0.0), 1.6, 3.6, 0.45, 1.15)

		var erate: float = float(cfg.get("emit_rate", 0.0))
		if erate > 0.0:
			var total_f: float = float(entry.get("rate_carry", 0.0)) + erate * dt
			var n := clampi(int(floor(total_f)), 0, 1500)
			entry["rate_carry"] = total_f - float(n)
			if n > 0:
				flip.emit_particles(_sample_nozzle(cfg, n, rng))

		flip.set_colliders(flip_cols)
		flip.step(dt)
		_bind_sdf_to_emitter(entry.get("emitter", {}), flip.get_surface_sdf_texture(), flip.get_surface_texture())
		_step_spray(entry, cfg, flip_cols, dt)

static func dispose(solvers: Array) -> void:
	for entry: Dictionary in solvers:
		var mmi: Variant = entry.get("spray_mmi")
		if is_instance_valid(mmi):
			(mmi as Node).queue_free()
		var flip: NBNativeFLIPFluid = entry.get("flip")
		if flip != null:
			flip.dispose()
	solvers.clear()
