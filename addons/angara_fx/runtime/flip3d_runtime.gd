@tool
extends RefCounted
## Manages NBNativeFLIPFluid GPU solvers and authored secondary whitewater particles
## (spray in air, surface foam advected by flow, underwater bubbles) for Grid3D FLIP emitters.

const TO_NIAGARA := Basis(Vector3(0.0, 1.0, 0.0), Vector3(0.0, 0.0, 1.0), Vector3(-1.0, 0.0, 0.0))
const WhitewaterShader = preload("../materials/flip3d_whitewater.gdshader")

static func _to_vec3_ue(v: Variant, fallback: Vector3) -> Vector3:
	if v is Vector3:
		return v
	if v is Array and (v as Array).size() >= 3:
		var a := v as Array
		return Vector3(float(a[0]), float(a[1]), float(a[2]))
	return fallback

static func _seed_tank(cfg: Dictionary) -> PackedFloat32Array:
	var h_m: float = float(cfg.get("water_height_m", 0.0))
	var layers := int(cfg.get("tank_height_cells", -1))
	if layers == 0 or (layers < 0 and h_m <= 0.005):
		return PackedFloat32Array()
	var bmin: Vector3 = cfg.get("bounds_min", Vector3(-2, 0, -2))
	var bmax: Vector3 = cfg.get("bounds_max", Vector3(2, 2, 2))
	var nx: int = int(cfg.get("nx", 32))
	var ny: int = int(cfg.get("ny", 32))
	var nz: int = int(cfg.get("nz", 32))
	var bw: int = clampi(int(cfg.get("boundary_width", 2)), 1, 4)
	var open_faces: int = int(cfg.get("open_faces", 8))
	var ext: Vector3 = bmax - bmin
	var dx: float = ext.x / float(nx)
	var dy: float = ext.y / float(ny)
	var dz: float = ext.z / float(nz)

	var ix_min: int = 0 if (open_faces & 1) != 0 else bw
	var ix_max: int = nx if (open_faces & 2) != 0 else (nx - bw)
	var iy_min: int = 0 if (open_faces & 4) != 0 else bw
	var iy_max: int = ny if (open_faces & 8) != 0 else (ny - bw)
	var iz_min: int = 0 if (open_faces & 16) != 0 else bw
	var iz_max: int = nz if (open_faces & 32) != 0 else (nz - bw)

	var max_y: float = minf(bmin.y + h_m, bmax.y - (0.0 if (open_faces & 8) != 0 else float(bw) * dy))
	if layers >= 0:
		iy_max = mini(iy_max, layers)
		max_y = bmax.y
	var draw: Dictionary = cfg.get("tank_random", {})
	var ppc: int = clampi(int(cfg.get("particles_per_cell", 8)), 1, 16)
	var oversamp: int = maxi(0, int(cfg.get("tank_oversampling", 0)))
	var eff_ppc: int = clampi(maxi(ppc, oversamp + 1) if oversamp > 0 else ppc, 1, 16)
	var max_parts: int = int(cfg.get("max_particles", 320000))

	var out := PackedFloat32Array()
	var rng := RandomNumberGenerator.new()
	rng.seed = 1337
	const SUB_OFF := [
		Vector3(0.25, 0.25, 0.25), Vector3(0.75, 0.25, 0.75),
		Vector3(0.75, 0.75, 0.25), Vector3(0.25, 0.75, 0.75),
		Vector3(0.75, 0.25, 0.25), Vector3(0.25, 0.75, 0.25),
		Vector3(0.25, 0.25, 0.75), Vector3(0.75, 0.75, 0.75),
	]
	for iy in range(iy_min, iy_max):
		var y0 := bmin.y + float(iy) * dy
		if y0 >= max_y:
			break
		for iz in range(iz_min, iz_max):
			var z0 := bmin.z + float(iz) * dz
			for ix in range(ix_min, ix_max):
				var x0 := bmin.x + float(ix) * dx
				for pi in range(eff_ppc):
					if out.size() / 6 >= max_parts:
						return out
					var offset := Vector3(0.5, 0.5, 0.5)
					if layers > 0 and not draw.is_empty():
						if pi > 0:
							var id := nz - 1 - iz + nz * (ix + nx * (iy + layers * pi))
							var sample := NBNativeNiagaraRNG.rand3(id, draw.call_id, draw.emitter_seed, draw.counter)
							offset = Vector3(sample.y, sample.z, 1.0 - sample.x)
					else:
						var base: Vector3 = SUB_OFF[pi & 7]
						var jit := 0.35 if pi < 8 else 0.75
						for axis in 3:
							offset[axis] = clampf(base[axis] + (rng.randf() - 0.5) * jit, 0.04, 0.96)
					var px := x0 + offset.x * dx
					var py := y0 + offset.y * dy
					var pz := z0 + offset.z * dz
					if py > max_y:
						continue
					out.append(px)
					out.append(py)
					out.append(pz)
					out.append(0.0)
					out.append(0.0)
					out.append(0.0)
	return out

static func _ue_stage0_tick_counter(cfg: Dictionary, tick_index_1based: int) -> int:
	var k := maxi(0, tick_index_1based - 1)
	if k <= 0:
		return 1
	var reset_d := int(cfg.get("ue_reset_dispatches", 10))
	var tick_d := int(cfg.get("ue_tick_dispatches", 12 + int(cfg.get("pressure_iterations", 40))))
	return reset_d + (k - 1) * tick_d + 1

static func _nozzle_params(cfg: Dictionary, subtick_dt: float, tick_index_1based: int = 1) -> Dictionary:
	return {
		"shape": str(cfg.get("nozzle_shape", "sphere")),
		"nozzle_pos": cfg.get("nozzle_pos", Vector3(0.0, 1.5, 0.0)),
		"nozzle_radius": float(cfg.get("nozzle_radius", 0.5)),
		"nozzle_scale": cfg.get("nozzle_scale", Vector3.ONE),
		"box_extents": cfg.get("box_extents", Vector3(0.5, 0.5, 0.5)),
		"emit_vel": cfg.get("emit_vel", Vector3.ZERO),
		"subtick_dt": maxf(0.0, subtick_dt),
		"use_cone": bool(cfg.get("use_cone", false)),
		"cone_axis": cfg.get("cone_axis", Vector3.UP),
		"cone_angle_deg": float(cfg.get("cone_angle_deg", 0.0)),
		"cone_speed_min": float(cfg.get("cone_speed_min", 0.0)),
		"cone_speed_max": float(cfg.get("cone_speed_max", 0.0)),
		"cone_falloff": float(cfg.get("cone_falloff", 0.0)),
		"cone_dist_exp": float(cfg.get("cone_dist_exp", 0.5)),
		"no_interp": not bool(cfg.get("interpolated_spawning", false)),
		"kill_inside_sdf": bool(cfg.get("kill_spawn_inside_sdf", false)),
		"emitter_tick_counter": _ue_stage0_tick_counter(cfg, tick_index_1based),
	}

static func _bind_sdf_to_emitter(emitter: Dictionary, sdf_tex: Texture3D, vel_tex: Texture3D, coarse_tex: Texture3D = null) -> void:
	for renderer: Dictionary in emitter.get("renderers", []):
		for mat in renderer.get("materials", []):
			if mat is ShaderMaterial:
				var sm := mat as ShaderMaterial
				if sdf_tex != null and sm.get_shader_parameter("surface_sdf") != sdf_tex:
					sm.set_shader_parameter("surface_sdf", sdf_tex)
				if coarse_tex != null:
					if sm.get_shader_parameter("surface_sdf_coarse") != coarse_tex:
						sm.set_shader_parameter("surface_sdf_coarse", coarse_tex)
					if sm.get_shader_parameter("has_coarse_sdf") != true:
						sm.set_shader_parameter("has_coarse_sdf", true)
				else:
					sm.set_shader_parameter("has_coarse_sdf", false)
				if vel_tex != null and sm.get_shader_parameter("velocity_field") != vel_tex:
					sm.set_shader_parameter("velocity_field", vel_tex)

static func _create_gpu_whitewater_mmi(emitter: Dictionary, flip: NBNativeFLIPFluid, cfg: Dictionary, sec_cfg: Dictionary, tex: Texture2D = null, max_count: int = -1, tex_width: int = -1, node_name: String = "FLIPSecondaryWhitewater") -> MultiMeshInstance3D:
	var sec_tex: Texture2D = tex if tex != null else flip.get_secondary_texture()
	var count: int = max_count if max_count > 0 else flip.get_secondary_max_count()
	var tw: int = tex_width if tex_width > 0 else flip.get_secondary_tex_width()
	if sec_tex == null or count <= 0:
		return null
	var host: Node = null
	for renderer: Dictionary in emitter.get("renderers", []):
		var inst: Variant = renderer.get("instance")
		if inst is Node and is_instance_valid(inst) and (inst as Node).get_parent() != null:
			host = (inst as Node).get_parent()
			break
	if host == null:
		return null
	var quad := QuadMesh.new()
	quad.size = Vector2(2.0, 2.0)
	var mat := ShaderMaterial.new()
	mat.shader = WhitewaterShader
	mat.set_shader_parameter("particle_data", sec_tex)
	mat.set_shader_parameter("tex_width", tw)
	mat.set_shader_parameter("base_sprite_size", float(sec_cfg.get("sprite_size_m", 0.032)))
	mat.set_shader_parameter("spray_color", sec_cfg.get("spray_color", Vector3(0.90, 0.96, 1.0)))
	mat.set_shader_parameter("foam_color", sec_cfg.get("foam_color", Vector3(0.86, 0.94, 0.98)))
	quad.material = mat
	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_3D
	mm.instance_count = count
	mm.visible_instance_count = count
	mm.mesh = quad
	# Initialize all instance transforms to Identity so MODEL_MATRIX is valid in vertex()
	var id_buf := PackedFloat32Array()
	id_buf.resize(count * 12)
	for i in range(count):
		var o := i * 12
		id_buf[o + 0] = 1.0
		id_buf[o + 5] = 1.0
		id_buf[o + 10] = 1.0
	mm.buffer = id_buf
	var bmin: Vector3 = cfg.get("bounds_min", Vector3(-4, 0, -4))
	var bmax: Vector3 = cfg.get("bounds_max", Vector3(4, 4, 4))
	var mmi := MultiMeshInstance3D.new()
	mmi.name = node_name
	mmi.multimesh = mm
	mmi.custom_aabb = AABB(bmin - Vector3(1.0, 1.0, 1.0), (bmax - bmin) + Vector3(2.0, 3.0, 2.0))
	mmi.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	host.add_child(mmi)
	return mmi

static func set_secondary_visibility(solvers: Array, spray_opacity: float = 0.88, foam_opacity: float = 0.82, bubble_opacity: float = 0.35) -> void:
	for entry: Dictionary in solvers:
		for key in ["spray_mmi", "primary_ww_mmi"]:
			var mmi: Variant = entry.get(key)
			if mmi is MultiMeshInstance3D and is_instance_valid(mmi):
				var mm := (mmi as MultiMeshInstance3D).multimesh
				if mm != null and mm.mesh != null and mm.mesh.material is ShaderMaterial:
					var sm := mm.mesh.material as ShaderMaterial
					sm.set_shader_parameter("spray_opacity", spray_opacity)
					sm.set_shader_parameter("foam_opacity", foam_opacity)
					sm.set_shader_parameter("bubble_opacity", 0.0 if key == "primary_ww_mmi" else bubble_opacity)
				(mmi as MultiMeshInstance3D).visible = (spray_opacity > 1e-4 or foam_opacity > 1e-4 or (key != "primary_ww_mmi" and bubble_opacity > 1e-4))

static func _create_spray_mmi(emitter: Dictionary, max_count: int) -> MultiMeshInstance3D:
	if max_count <= 0:
		return null
	var host: Node = null
	for renderer: Dictionary in emitter.get("renderers", []):
		var inst: Variant = renderer.get("instance")
		if inst is Node and is_instance_valid(inst) and (inst as Node).get_parent() != null:
			host = (inst as Node).get_parent()
			break
	if host == null:
		return null
	var mesh := SphereMesh.new()
	mesh.radius = 0.024
	mesh.height = 0.048
	mesh.radial_segments = 8
	mesh.rings = 4
	var mat := StandardMaterial3D.new()
	mat.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	mat.vertex_color_use_as_albedo = true
	mat.albedo_color = Color(0.92, 0.97, 1.0, 0.78)
	mat.roughness = 0.14
	mat.specular_mode = BaseMaterial3D.SPECULAR_SCHLICK_GGX
	mesh.material = mat
	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_3D
	mm.use_colors = true
	mm.instance_count = max_count
	mm.visible_instance_count = 0
	mm.mesh = mesh
	var mmi := MultiMeshInstance3D.new()
	mmi.name = "FLIPSecondaryWhitewater"
	mmi.multimesh = mm
	mmi.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	host.add_child(mmi)
	return mmi

static func _spawn_secondary_batch(entry: Dictionary, count: int, origin: Vector3, radius: float, base_vel: Vector3, spread: float, aging_rate: float, kind: int) -> void:
	if count <= 0:
		return
	var sec_cfg: Dictionary = entry.get("sec_cfg", {})
	var max_sec: int = int(sec_cfg.get("max_secondary_particles", 900))
	var droplets: Array = entry.get("droplets", [])
	var rng: RandomNumberGenerator = entry.get("rng")
	for _i in range(count):
		if droplets.size() >= max_sec:
			break
		var theta := rng.randf() * TAU
		var r := sqrt(rng.randf()) * radius
		var p := origin + Vector3(cos(theta) * r, (rng.randf() - 0.5) * radius * 0.4, sin(theta) * r)
		var out_dir := Vector3(cos(theta), rng.randf_range(0.15, 0.95), sin(theta)).normalized()
		var v := base_vel + out_dir * rng.randf_range(spread * 0.35, spread)
		droplets.append({
			"pos": p,
			"vel": v,
			"age": 0.0,
			"life": clampf(1.0 / maxf(aging_rate, 0.1), 0.25, 3.5) * rng.randf_range(0.75, 1.25),
			"kind": kind, # 0 = spray, 1 = surface foam, 2 = underwater bubble
		})

static func _step_secondary(entry: Dictionary, cfg: Dictionary, flip_cols: Array, dt: float, local_grav: Vector3) -> void:
	var sec_cfg: Dictionary = entry.get("sec_cfg", {})
	var mmi: MultiMeshInstance3D = entry.get("spray_mmi")
	if not bool(sec_cfg.get("enabled", false)) or mmi == null or not is_instance_valid(mmi):
		if mmi != null and is_instance_valid(mmi):
			mmi.multimesh.visible_instance_count = 0
		entry["droplets"] = []
		return

	var min_vort: float = maxf(0.5, float(sec_cfg.get("min_vorticity", 5.0)))
	var max_vort: float = maxf(min_vort + 0.5, float(sec_cfg.get("max_vorticity", 20.0)))
	var foam_aging: float = maxf(0.1, float(sec_cfg.get("foam_aging_rate", 0.65)))
	var spray_aging: float = maxf(0.1, float(sec_cfg.get("spray_aging_rate", 1.0)))
	var bubble_aging: float = maxf(0.1, float(sec_cfg.get("bubble_aging_rate", 0.85)))

	var bmin: Vector3 = cfg.get("bounds_min", Vector3(-2, 0, -2))
	var bmax: Vector3 = cfg.get("bounds_max", Vector3(2, 2, 2))
	var nx: int = maxi(1, int(cfg.get("nx", 64)))
	var dx: float = (bmax.x - bmin.x) / float(nx)
	var water_h: float = float(cfg.get("water_height_m", 0.0))
	var surf_y: float = bmin.y + water_h

	# 1. Jet ballistic impact point when secondary emitter is enabled on a continuous stream.
	var erate: float = float(entry.get("live_emit_rate", cfg.get("emit_rate", 0.0)))
	if erate > 0.0 and water_h > 0.05:
		var npos: Vector3 = cfg.get("nozzle_pos", Vector3(0, 3.0, 0))
		var nvel: Vector3 = cfg.get("emit_vel", Vector3.ZERO)
		var g_down := maxf(0.5, -local_grav.y)
		var dy_fall := maxf(0.0, npos.y - surf_y)
		var disc := nvel.y * nvel.y + 2.0 * g_down * dy_fall
		var t_hit := (nvel.y + sqrt(maxf(0.0, disc))) / g_down
		var impact_pos := Vector3(npos.x + nvel.x * t_hit, surf_y + 0.02, npos.z + nvel.z * t_hit)
		var impact_vel := nvel + local_grav * t_hit
		var est_vort := impact_vel.length() / maxf(dx, 0.02)
		if impact_pos.x >= bmin.x and impact_pos.x <= bmax.x and impact_pos.z >= bmin.z and impact_pos.z <= bmax.z and est_vort >= min_vort:
			var intensity := clampf((est_vort - min_vort) / (max_vort - min_vort), 0.0, 1.0)
			var sc := float(entry.get("spray_carry", 0.0)) + 90.0 * intensity * dt
			var nb := clampi(int(floor(sc)), 0, 16)
			entry["spray_carry"] = sc - float(nb)
			if nb > 0:
				var horiz_flow := Vector3(impact_vel.x, 0.0, impact_vel.z) * 0.35
				_spawn_secondary_batch(entry, (nb + 1) / 2, impact_pos, float(cfg.get("nozzle_radius", 0.4)) * 0.85, horiz_flow, 1.1, foam_aging, 1)
				_spawn_secondary_batch(entry, nb / 2, impact_pos + Vector3(0, 0.03, 0), float(cfg.get("nozzle_radius", 0.4)) * 0.65, Vector3(0, 1.8, 0) + horiz_flow * 0.5, 1.8, spray_aging, 0)

	# 2. Moving/rotating collider contact vorticity -> spray + advected foam + bubbles.
	for c_var in flip_cols:
		if not (c_var is Dictionary):
			continue
		var c := c_var as Dictionary
		var cpos: Vector3 = c.get("position", Vector3.ZERO)
		var cvel: Vector3 = c.get("velocity", Vector3.ZERO)
		var vgrad: Basis = c.get("vel_grad", Basis(Vector3.ZERO, Vector3.ZERO, Vector3.ZERO))
		var crad := float(c.get("radius", 0.5))
		if str(c.get("type", "sphere")) == "box":
			var cext: Vector3 = c.get("extents", Vector3(0.5, 0.5, 0.5))
			crad = maxf(cext.x, maxf(cext.y, cext.z))
		var rot_rim_spd := Vector3(vgrad.x.length(), vgrad.y.length(), vgrad.z.length()).length() * crad
		var wall_spd := cvel.length() + rot_rim_spd
		var est_vort := wall_spd / maxf(dx, 0.02)
		if water_h > 0.05 and est_vort >= min_vort and (cpos.y - crad) <= surf_y + 0.15 and (cpos.y + crad) >= bmin.y:
			var intensity := clampf((est_vort - min_vort) / (max_vort - min_vort), 0.0, 1.0)
			var carry_key := "col_carry_%d" % flip_cols.find(c_var)
			var cc := float(entry.get(carry_key, 0.0)) + 110.0 * intensity * dt
			var nw := clampi(int(floor(cc)), 0, 16)
			entry[carry_key] = cc - float(nw)
			if nw > 0:
				var fwd := Vector3(cvel.x, 0.0, cvel.z)
				var bow_dir := fwd.normalized() if fwd.length() > 0.05 else Vector3.RIGHT
				var contact_pt := Vector3(cpos.x, surf_y + 0.02, cpos.z) + bow_dir * (crad * 0.82)
				if absf(cpos.y - surf_y) <= crad + 0.15:
					_spawn_secondary_batch(entry, (nw + 1) / 2, contact_pt, crad * 0.55, fwd * 0.45, 0.9, foam_aging, 1)
					_spawn_secondary_batch(entry, nw / 3, contact_pt + Vector3(0, 0.04, 0), crad * 0.45, fwd * 0.35 + Vector3(0, 1.6, 0), 1.6, spray_aging, 0)
				if cpos.y < surf_y - 0.1:
					_spawn_secondary_batch(entry, maxi(1, nw / 4), Vector3(cpos.x, minf(cpos.y, surf_y - 0.12), cpos.z), crad * 0.5, cvel * 0.25 + Vector3(0, 0.8, 0), 0.5, bubble_aging, 2)

	# 3. Classify & integrate spray (ballistic), foam (surface flow advection + decay), and bubbles (buoyant rise -> foam).
	var droplets: Array = entry.get("droplets", [])
	var kept: Array = []
	var mm := mmi.multimesh
	var vis := 0
	for d_var in droplets:
		var d := d_var as Dictionary
		var age: float = float(d["age"]) + dt
		var life: float = float(d["life"])
		if age >= life:
			continue
		var kind: int = int(d.get("kind", 0))
		var pos: Vector3 = d["pos"]
		var vel: Vector3 = d["vel"]
		if kind == 0:
			# Ballistic spray in air; transitions to surface foam on water re-entry!
			vel = (vel + local_grav * dt) * exp(-0.4 * dt)
			pos += vel * dt
			if water_h > 0.02 and pos.y <= surf_y and vel.y < 0.0:
				pos.y = surf_y + 0.015
				vel = Vector3(vel.x * 0.45, 0.0, vel.z * 0.45)
				kind = 1
		elif kind == 1:
			# Surface foam advected horizontally with viscous decay.
			vel.y = 0.0
			vel *= exp(-1.8 * dt)
			pos += vel * dt
			pos.y = lerpf(pos.y, surf_y + 0.015, clampf(10.0 * dt, 0.0, 1.0))
		else:
			# Underwater bubble rising by buoyancy; transitions to foam at surface.
			vel = (vel + Vector3(0.0, 3.2, 0.0) * dt) * exp(-2.2 * dt)
			pos += vel * dt
			if pos.y >= surf_y:
				pos.y = surf_y + 0.015
				vel.y = 0.0
				kind = 1
		if pos.x < bmin.x or pos.x > bmax.x or pos.z < bmin.z or pos.z > bmax.z or pos.y < bmin.y:
			continue
		d["pos"] = pos
		d["vel"] = vel
		d["age"] = age
		d["kind"] = kind
		kept.append(d)

		var rel := clampf(age / maxf(life, 0.01), 0.0, 1.0)
		var alpha := (1.0 - rel) * (0.85 if kind == 1 else (0.55 if kind == 2 else 0.78))
		var sc_base := 1.15 if kind == 1 else (0.65 if kind == 2 else 0.85)
		var spd := vel.length()
		var basis := Basis.IDENTITY.scaled(Vector3(sc_base, sc_base * (0.45 if kind == 1 else 1.0), sc_base))
		if kind == 0 and spd > 0.2:
			var up_dir := vel / spd
			var side := up_dir.cross(Vector3.UP if absf(up_dir.y) < 0.9 else Vector3.RIGHT).normalized()
			var fwd := side.cross(up_dir).normalized()
			basis = Basis(side * sc_base, up_dir * (sc_base * clampf(1.0 + spd * 0.12, 1.0, 2.0)), fwd * sc_base)
		mm.set_instance_transform(vis, Transform3D(basis, pos))
		mm.set_instance_color(vis, Color(0.95, 0.98, 1.0, alpha))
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
		var cfg: Dictionary = (src.get_meta("flip3d_config") as Dictionary).duplicate(true)
		if emitter.has("source_profile_seed") and not cfg.get("tank_random", {}).is_empty():
			cfg.tank_random.emitter_seed = emitter.source_profile_seed
		var flip := NBNativeFLIPFluid.new()
		var use_gpu_seed := bool(cfg.get("seed_tank_gpu", true))
		var initial := PackedFloat32Array() if use_gpu_seed else _seed_tank(cfg)
		var err := flip.initialize(cfg, initial, false)
		if not err.is_empty():
			push_warning("FLIP3D init failed: %s" % err)
			continue
		var sec_cfg: Dictionary = cfg.get("secondary", {"enabled": false})
		var rng := RandomNumberGenerator.new()
		rng.seed = int(cfg.get("rng_seed", 4242))
		var gpu_mmi := _create_gpu_whitewater_mmi(emitter, flip, cfg, sec_cfg) if bool(sec_cfg.get("enabled", false)) else null
		var primary_ww_mmi: MultiMeshInstance3D = null
		if flip.has_method("get_primary_whitewater_texture") and flip.get_primary_whitewater_max_count() > 0:
			primary_ww_mmi = _create_gpu_whitewater_mmi(
				emitter, flip, cfg, sec_cfg,
				flip.get_primary_whitewater_texture(),
				flip.get_primary_whitewater_max_count(),
				flip.get_primary_whitewater_tex_width(),
				"FLIPPrimaryWhitewater"
			)
		var sec_max := int(sec_cfg.get("max_secondary_particles", 900)) if (bool(sec_cfg.get("enabled", false)) and gpu_mmi == null) else 0
		var entry := {
			"emitter": emitter,
			"flip": flip,
			"cfg": cfg,
			"sec_cfg": sec_cfg,
			"gpu_secondary": gpu_mmi != null,
			"rng": rng,
			"rate_carry": 0.0,
			"spray_carry": 0.0,
			"burst_fired": false,
			"age": 0.0,
			"ticks": 0,
			"live_emit_rate": float(cfg.get("emit_rate", 0.0)),
			"droplets": [],
			"spray_mmi": gpu_mmi if gpu_mmi != null else _create_spray_mmi(emitter, sec_max),
			"primary_ww_mmi": primary_ww_mmi,
			"last_spray_cpu_us": 0.0,
		}
		var bcount: int = int(cfg.get("burst_count", 0))
		var btime: float = float(cfg.get("burst_time", 0.0))
		if bcount > 0 and btime <= 1e-6:
			flip.emit_nozzle(bcount, _nozzle_params(cfg, 0.0))
			entry["burst_fired"] = true
		if flip.get_particle_count() > 0:
			flip.rebuild_sdf_only()
		_bind_sdf_to_emitter(emitter, flip.get_surface_sdf_texture(), flip.get_surface_texture(), flip.get_surface_sdf_coarse_texture())
		out.append(entry)
	return out

static func _to_flip_colliders(raw: Array) -> Array:
	var out: Array = []
	for item in raw:
		if not (item is Dictionary):
			continue
		var c := item as Dictionary
		var ctype := str(c.get("type", "sphere")).to_lower()
		if ctype == "mesh":
			ctype = "box"
		elif ctype not in ["sphere", "box", "capsule", "cylinder"]:
			ctype = "sphere"

		# Support both Niagara-space rows from fluid_collision_domain.gd and direct Godot-meter test dicts.
		if bool(c.get("godot_meters", false)):
			var rot_b: Basis = c.get("basis", Basis.IDENTITY)
			var row_m := {
				"type": ctype,
				"position": c.get("position", Vector3.ZERO),
				"velocity": c.get("velocity", Vector3.ZERO),
				"radius": float(c.get("radius", 0.5)),
				"extents": c.get("extents", Vector3(0.5, 0.5, 0.5)),
				"inv_basis": c.get("inv_basis", rot_b.inverse()),
			}
			if c.has("angular_velocity"):
				row_m["angular_velocity"] = c["angular_velocity"]
			elif c.has("vel_grad"):
				row_m["vel_grad"] = c["vel_grad"]
			out.append(row_m)
			continue

		var p: Vector3 = c.get("position", Vector3.ZERO)
		var v: Vector3 = c.get("velocity", Vector3.ZERO)
		var ext: Vector3 = c.get("extents", Vector3(50.0, 50.0, 50.0))
		var has_sb := c.has("shape_basis") and (c["shape_basis"] is Basis)
		var inv_basis_g := ((c["shape_basis"] as Basis) * TO_NIAGARA) if has_sb else Basis.IDENTITY
		var ext_g := (ext * 0.01) if has_sb else (Vector3(ext.y, ext.z, ext.x) * 0.01)
		var vgrad_g := Basis(Vector3.ZERO, Vector3.ZERO, Vector3.ZERO)
		if c.has("velocity_gradient") and (c["velocity_gradient"] is Basis):
			vgrad_g = TO_NIAGARA.transposed() * (c["velocity_gradient"] as Basis) * TO_NIAGARA
		var row := {
			"type": ctype,
			"position": Vector3(p.y, p.z, -p.x) * 0.01,
			"velocity": Vector3(v.y, v.z, -v.x) * 0.01,
			"radius": float(c.get("radius", 50.0)) * 0.01,
			"extents": ext_g,
			"inv_basis": inv_basis_g,
			"vel_grad": vgrad_g,
		}
		if c.has("angular_velocity"):
			row["angular_velocity"] = c["angular_velocity"]
		out.append(row)
	return out

static func _resolve_live_emit_rate(cfg: Dictionary, user_params: Dictionary, spawn_scale: float) -> float:
	var erate := float(cfg.get("emit_rate", 0.0))
	var pkey := str(cfg.get("spawn_rate_param_key", ""))
	if not pkey.is_empty():
		var ukey := "User." + pkey.trim_prefix("User.")
		if user_params.has(ukey):
			erate = maxf(0.0, float(user_params[ukey]))
		elif user_params.has(pkey):
			erate = maxf(0.0, float(user_params[pkey]))
	if user_params.has("User.SpawnRate"):
		erate = maxf(0.0, float(user_params["User.SpawnRate"]))
	elif user_params.has("SpawnRate"):
		erate = maxf(0.0, float(user_params["SpawnRate"]))
	if user_params.has("User.SpawnRateScale"):
		erate *= maxf(0.0, float(user_params["User.SpawnRateScale"]))
	return maxf(0.0, erate * maxf(0.0, spawn_scale))

static func step_all(solvers: Array, delta: float, frame_colliders: Array, param_colliders: Variant, substeps: int = -1, fixed_dt: float = 1.0 / 60.0, player_basis: Basis = Basis.IDENTITY, user_params: Dictionary = {}, spawn_scale: float = 1.0) -> void:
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

	var raw_cols: Array = frame_colliders if not frame_colliders.is_empty() else (param_colliders if param_colliders is Array else [])
	var end_cols := _to_flip_colliders(raw_cols)
	var inv_pbasis := player_basis.orthonormalized().inverse() if absf(player_basis.determinant()) > 1e-5 else Basis.IDENTITY

	for entry: Dictionary in solvers:
		var flip: NBNativeFLIPFluid = entry.get("flip")
		if flip == null:
			continue
		var cfg: Dictionary = entry.get("cfg", {})
		var world_grav: Vector3 = cfg.get("gravity", Vector3(0.0, -9.8, 0.0))
		var local_grav := inv_pbasis * world_grav
		flip.set_gravity(local_grav)

		var erate := _resolve_live_emit_rate(cfg, user_params, spawn_scale)
		entry["live_emit_rate"] = erate
		var bcount: int = int(cfg.get("burst_count", 0))
		var btime: float = float(cfg.get("burst_time", 0.0))
		var total_span := float(steps_to_run) * step_dt
		if bool(cfg.get("rfx_free_surface_transport", false)):
			var bow_c := _to_vec3_ue(user_params.get("User.RFX Bow Centre", user_params.get("RFX Bow Centre", Vector3(0.0, 0.0, -500.0))), Vector3(0.0, 0.0, -500.0))
			var bow_m := _to_vec3_ue(user_params.get("User.RFX Bow Motion", user_params.get("RFX Bow Motion", Vector3.ZERO)), Vector3.ZERO)
			var rel_f := _to_vec3_ue(user_params.get("User.RFX Release Flow", user_params.get("RFX Release Flow", Vector3.ZERO)), Vector3.ZERO)
			var dom_o := _to_vec3_ue(user_params.get("domain_origin_cm", cfg.get("rfx_domain_origin_ue", Vector3.ZERO)), Vector3.ZERO)
			flip.set_rfx_transport(bow_c, bow_m, rel_f, dom_o)

		for s in range(steps_to_run):
			var prev_age: float = float(entry.get("age", 0.0))
			var cur_age: float = prev_age + step_dt
			entry["age"] = cur_age
			entry["ticks"] = int(entry.get("ticks", 0)) + 1

			# Interpolate collider positions across multi-tick frames so fast colliders never tunnel on 30 FPS / long frames.
			var sub_cols := end_cols
			if steps_to_run > 1 and not end_cols.is_empty():
				var back_t := float(steps_to_run - 1 - s) * step_dt
				sub_cols = []
				for c_var in end_cols:
					var cd := (c_var as Dictionary).duplicate(false)
					var cv: Vector3 = cd.get("velocity", Vector3.ZERO)
					if cv.length_squared() > 1e-8 and total_span > 1e-6:
						cd["position"] = (cd["position"] as Vector3) - cv * back_t
					sub_cols.append(cd)

			var cur_tick := int(entry.get("ticks", 0))
			var burst_check_age := prev_age if btime > 1e-6 else cur_age
			if bcount > 0 and not bool(entry.get("burst_fired", false)) and burst_check_age + 1e-6 >= btime:
				flip.emit_nozzle(bcount, _nozzle_params(cfg, 0.0, cur_tick))
				entry["burst_fired"] = true

			if erate > 0.0:
				var total_f: float = float(entry.get("rate_carry", 0.0)) + erate * step_dt
				var n := maxi(0, int(floor(total_f + 1e-6)))
				entry["rate_carry"] = maxf(0.0, total_f - float(n))
				if n > 0:
					flip.emit_nozzle(n, _nozzle_params(cfg, step_dt, cur_tick))

			flip.set_colliders(sub_cols)
			flip.step(step_dt)

			if not bool(entry.get("gpu_secondary", false)):
				var t_sp0 := Time.get_ticks_usec()
				_step_secondary(entry, cfg, sub_cols, step_dt, local_grav)
				entry["last_spray_cpu_us"] = float(Time.get_ticks_usec() - t_sp0)
			else:
				entry["last_spray_cpu_us"] = 0.0

		_bind_sdf_to_emitter(entry.get("emitter", {}), flip.get_surface_sdf_texture(), flip.get_surface_texture(), flip.get_surface_sdf_coarse_texture())

static func dispose(solvers: Array) -> void:
	for entry: Dictionary in solvers:
		for key in ["spray_mmi", "primary_ww_mmi"]:
			var mmi: Variant = entry.get(key)
			if is_instance_valid(mmi):
				var node := mmi as Node
				if node.get_parent() != null:
					node.get_parent().remove_child(node)
				node.queue_free()
		var flip: NBNativeFLIPFluid = entry.get("flip")
		if flip != null:
			flip.dispose()
	solvers.clear()
