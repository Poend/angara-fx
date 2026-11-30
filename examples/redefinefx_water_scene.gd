extends Node3D
## Playable F6 scene & reusable controller for RedefineFX Water UE->Godot parity.
## Loads imported SKM_Manny_Simple + MM_Walk_Fwd, DaylightAmbientCubemap HDR sky,
## studio geometry (StudioFloor, ChannelPlinth, ChannelReturnWall, StudioBackdrop),
## overhead/far strip lights, UnderwaterTargets, and replays per-tick 1/60s tracks
## against the ImportPipeline-generated NS_RedefineFX_Water effect.tres.

const FlipRuntime = preload("res://addons/angara_fx/runtime/flip3d_runtime.gd")

@export var effect_path: String = "res://redefinefx_imported/RedefineFXWater/NS_RedefineFX_Water/effect.tres"
@export var assets_dir: String = "res://redefinefx_assets/scene_assets"
@export var contract_dir: String = "res://redefinefx_assets/contract"
@export var auto_run_f6: bool = true
@export var initial_shot: String = "A"
@export var seed_value: int = 101

var env_node: WorldEnvironment = null
var key_light: DirectionalLight3D = null
var fill_light: DirectionalLight3D = null
var overhead_light: SpotLight3D = null
var far_strip_light: SpotLight3D = null
var floor_mesh: MeshInstance3D = null
var plinth_mesh: MeshInstance3D = null
var return_wall_mesh: MeshInstance3D = null
var backdrop_mesh: MeshInstance3D = null
var sphere_mesh: MeshInstance3D = null
var uw_targets: Node3D = null
var cam: Camera3D = null
var player: Node3D = null
var mannequins: Array[Node3D] = []
var mannequin_aps: Array[AnimationPlayer] = []
var mannequin_meshes: Array[MeshInstance3D] = []
var mannequin_skels: Array[Skeleton3D] = []
var _poses_cache: Dictionary = {}
var _bone_map_cache: Dictionary = {}

var mat_dark: StandardMaterial3D = null
var mat_silver: StandardMaterial3D = null
var mat_sphere: StandardMaterial3D = null
var mat_floor: StandardMaterial3D = null
var mat_backdrop: StandardMaterial3D = null

var _effect: Resource = null
var _domain_origin_cm: Array = [0.0, 0.0, -14.0]
var _domain_origin_godot: Vector3 = Vector3(0.0, -0.14, 0.0)
var _walk_anim: Animation = null
var _f6_shots := ["A", "B", "C", "D", "E"]
var _f6_shot_idx := 0
var _f6_track: Dictionary = {}
var _f6_step_idx := 0
var _f6_accum := 0.0
var _f6_ready := false

static func ue_pos_to_godot(arr: Array) -> Vector3:
	return Vector3(float(arr[1]), float(arr[2]), -float(arr[0])) * 0.01

static func ue_vec_to_godot(arr: Array) -> Vector3:
	return Vector3(float(arr[1]), float(arr[2]), -float(arr[0]))

static func ue_size_to_godot(arr: Array) -> Vector3:
	return Vector3(float(arr[1]), float(arr[2]), float(arr[0])) * 0.01

static func ue_rot_to_godot_basis(rot_deg: Array) -> Basis:
	if rot_deg.size() < 3:
		return Basis.IDENTITY
	var p := deg_to_rad(float(rot_deg[0]))
	var y := deg_to_rad(float(rot_deg[1]))
	var r := deg_to_rad(float(rot_deg[2]))
	var sp := sin(p); var cp := cos(p)
	var sy := sin(y); var cy := cos(y)
	var sr := sin(r); var cr := cos(r)
	var fwd_ue := Vector3(cp * cy, cp * sy, sp)
	var right_ue := Vector3(sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp)
	var up_ue := Vector3(-cr * sp * cy - sr * sy, -cr * sp * sy + sr * cy, cr * cp)
	var fwd_g := Vector3(fwd_ue.y, fwd_ue.z, -fwd_ue.x)
	var right_g := Vector3(right_ue.y, right_ue.z, -right_ue.x)
	var up_g := Vector3(up_ue.y, up_ue.z, -up_ue.x)
	return Basis(right_g, up_g, -fwd_g).orthonormalized()

static func ue_quat_to_godot_basis(q_xyzw: Array) -> Basis:
	if q_xyzw.size() < 4:
		return Basis.IDENTITY
	var q := Quaternion(float(q_xyzw[0]), float(q_xyzw[1]), float(q_xyzw[2]), float(q_xyzw[3])).normalized()
	var r := Basis(q)
	var c0 := r.x; var c1 := r.y; var c2 := r.z
	var gx := Vector3(c1.y, c1.z, -c1.x)
	var gy := Vector3(c2.y, c2.z, -c2.x)
	var gz := Vector3(-c0.y, -c0.z, c0.x)
	return Basis(gx, gy, gz).orthonormalized()

static func _make_studio_mat(col_lin: Color, rough: float, metal: float) -> StandardMaterial3D:
	var m := StandardMaterial3D.new()
	m.albedo_color = col_lin.linear_to_srgb()
	m.roughness = rough
	m.metallic = metal
	return m

func _find_first(root_n: Node, cls_name: String) -> Node:
	if root_n.is_class(cls_name):
		return root_n
	for ch in root_n.get_children():
		var hit := _find_first(ch, cls_name)
		if hit != null:
			return hit
	return null

func _load_walk_animation() -> Animation:
	if _walk_anim != null:
		return _walk_anim
	var anim_path := assets_dir.path_join("MM_Walk_Fwd.fbx")
	if not ResourceLoader.exists(anim_path):
		return null
	var scn: PackedScene = ResourceLoader.load(anim_path)
	if scn == null:
		return null
	var inst := scn.instantiate()
	var ap := _find_first(inst, "AnimationPlayer") as AnimationPlayer
	var out: Animation = null
	if ap != null:
		var names := ap.get_animation_list()
		if not names.is_empty():
			var src := ap.get_animation(names[0])
			if src != null:
				out = src.duplicate(true)
				out.loop_mode = Animation.LOOP_LINEAR
				for ti in range(out.get_track_count() - 1, -1, -1):
					var np := String(out.track_get_path(ti))
					if (np.ends_with(":root") or np.ends_with(":Root")) and out.track_get_type(ti) == Animation.TYPE_POSITION_3D:
						out.remove_track(ti)
						continue
					if np.begins_with("Skeleton3D:"):
						out.track_set_path(ti, NodePath("SKM_Manny_Simple/Skeleton3D:" + np.substr(11)))
	inst.free()
	_walk_anim = out
	return _walk_anim

func _build_mannequin_instance(mat: Material) -> Node3D:
	var holder := Node3D.new()
	var manny_path := assets_dir.path_join("SKM_Manny_Simple.fbx")
	if ResourceLoader.exists(manny_path):
		var scn: PackedScene = ResourceLoader.load(manny_path)
		if scn != null:
			var inst := scn.instantiate() as Node3D
			# Exact FBX->Godot alignment: skel parent maps (x_ue,-y_ue,z_ue) -> (x_ue,z_ue,y_ue); +90 deg Y maps -> (y_ue,z_ue,-x_ue)
			inst.basis = Basis(Vector3(0.0, 0.0, -1.0), Vector3(0.0, 1.0, 0.0), Vector3(1.0, 0.0, 0.0))
			holder.add_child(inst)
			var mi := _find_first(inst, "MeshInstance3D") as MeshInstance3D
			var sk := _find_first(inst, "Skeleton3D") as Skeleton3D
			var ap := _find_first(inst, "AnimationPlayer") as AnimationPlayer
			if mi != null:
				mi.material_override = mat
			if ap != null:
				var walk := _load_walk_animation()
				if walk != null:
					var lib := AnimationLibrary.new()
					lib.add_animation(&"walk", walk)
					if ap.has_animation_library(&"rfx"):
						ap.remove_animation_library(&"rfx")
					ap.add_animation_library(&"rfx", lib)
					ap.assigned_animation = &"rfx/walk"
					ap.pause()
			mannequin_aps.append(ap)
			mannequin_meshes.append(mi)
			mannequin_skels.append(sk)
			return holder
	# Fallback if FBX unavailable
	var mi_fb := MeshInstance3D.new()
	var cap := CapsuleMesh.new()
	cap.radius = 0.18; cap.height = 1.75
	mi_fb.mesh = cap; mi_fb.position = Vector3(0, 0.88, 0); mi_fb.material_override = mat
	holder.add_child(mi_fb)
	mannequin_aps.append(null)
	mannequin_meshes.append(mi_fb)
	mannequin_skels.append(null)
	return holder

func build_scene() -> void:
	if env_node != null:
		return
	# Exact linear studio materials from scene_assets_manifest.json
	mat_dark = _make_studio_mat(Color(0.012, 0.013, 0.016), 0.18, 0.83)
	mat_silver = _make_studio_mat(Color(0.24, 0.27, 0.30), 0.21, 0.90)
	mat_sphere = _make_studio_mat(Color(0.42, 0.45, 0.49), 0.27, 0.26)
	mat_floor = _make_studio_mat(Color(0.031, 0.031, 0.034), 0.38, 0.40)
	mat_backdrop = _make_studio_mat(Color(0.009, 0.014, 0.028), 0.90, 0.0)

	# WorldEnvironment with UE DaylightAmbientCubemap.hdr (SkyLight intensity 0.38)
	env_node = WorldEnvironment.new()
	env_node.name = "WorldEnvironment"
	var env := Environment.new()
	var hdr_path := assets_dir.path_join("DaylightAmbientCubemap.hdr")
	if ResourceLoader.exists(hdr_path):
		var sky := Sky.new()
		var smat := PanoramaSkyMaterial.new()
		smat.panorama = ResourceLoader.load(hdr_path)
		sky.sky_material = smat
		env.background_mode = Environment.BG_SKY
		env.sky = sky
		env.background_energy_multiplier = 0.22
		env.ambient_light_source = Environment.AMBIENT_SOURCE_SKY
		env.ambient_light_sky_contribution = 1.0
		env.ambient_light_energy = 0.38
		env.reflected_light_source = Environment.REFLECTION_SOURCE_SKY
	else:
		env.background_mode = Environment.BG_COLOR
		env.background_color = Color(0.06, 0.07, 0.09)
		env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
		env.ambient_light_color = Color(0.40, 0.45, 0.52)
		env.ambient_light_energy = 0.38
	env.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	env.tonemap_exposure = 1.0
	env.glow_enabled = false
	env_node.environment = env
	add_child(env_node)

	# KeyDirectionalLight (UE intensity 6.5 -> Godot ~2.1 linear match)
	key_light = DirectionalLight3D.new()
	key_light.name = "KeyDirectionalLight"
	var kdir := ue_vec_to_godot([0.35, 0.65, -0.78]).normalized()
	key_light.look_at_from_position(Vector3.ZERO, kdir, Vector3.UP)
	key_light.light_color = Color(1.0, 0.98, 0.95)
	key_light.light_energy = 2.05
	key_light.shadow_enabled = true
	add_child(key_light)

	# FillDirectionalLight (UE intensity 1.8 -> Godot ~0.58)
	fill_light = DirectionalLight3D.new()
	fill_light.name = "FillDirectionalLight"
	var fdir := ue_vec_to_godot([-0.4, -0.6, -0.5]).normalized()
	fill_light.look_at_from_position(Vector3.ZERO, fdir, Vector3.UP)
	fill_light.light_color = Color(0.80, 0.88, 0.95)
	fill_light.light_energy = 0.56
	fill_light.shadow_enabled = false
	add_child(fill_light)

	# OverheadCard RectLight proxy
	overhead_light = SpotLight3D.new()
	overhead_light.name = "OverheadCard"
	var op := ue_pos_to_godot([388.0, -196.0, 408.0])
	var od := ue_vec_to_godot([-0.52, 0.26, -0.80]).normalized()
	overhead_light.look_at_from_position(op, op + od, Vector3.UP)
	overhead_light.light_color = Color(1.0, 0.95, 0.85)
	overhead_light.light_energy = 4.2
	overhead_light.spot_range = 14.0
	overhead_light.spot_angle = 65.0
	overhead_light.spot_attenuation = 1.5
	overhead_light.shadow_enabled = false
	add_child(overhead_light)

	# FarStrip RectLight proxy (rim/glint strip)
	far_strip_light = SpotLight3D.new()
	far_strip_light.name = "FarStrip"
	var fp := ue_pos_to_godot([147.0, 296.0, 219.0])
	var fd := ue_vec_to_godot([-0.12, -0.84, -0.48]).normalized()
	far_strip_light.look_at_from_position(fp, fp + fd, Vector3.UP)
	far_strip_light.light_color = Color(0.89, 0.96, 1.0)
	far_strip_light.light_energy = 3.2
	far_strip_light.spot_range = 11.7
	far_strip_light.spot_angle = 70.0
	far_strip_light.spot_attenuation = 1.4
	far_strip_light.shadow_enabled = false
	add_child(far_strip_light)

	# StudioFloor
	floor_mesh = MeshInstance3D.new()
	floor_mesh.name = "StudioFloor"
	var fbox := BoxMesh.new()
	fbox.size = ue_size_to_godot([4000.0, 4000.0, 50.0])
	floor_mesh.mesh = fbox
	floor_mesh.material_override = mat_floor
	floor_mesh.position = ue_pos_to_godot([0.0, 0.0, -83.0])
	add_child(floor_mesh)

	# ChannelPlinth
	plinth_mesh = MeshInstance3D.new()
	plinth_mesh.name = "ChannelPlinth"
	var pbox := BoxMesh.new()
	pbox.size = ue_size_to_godot([865.0, 222.0, 14.0])
	plinth_mesh.mesh = pbox
	plinth_mesh.material_override = _make_studio_mat(Color(0.022, 0.024, 0.028), 0.55, 0.20)
	plinth_mesh.position = ue_pos_to_godot([0.0, 0.0, -20.0])
	add_child(plinth_mesh)

	# ChannelReturnWall (hidden in Shot B)
	return_wall_mesh = MeshInstance3D.new()
	return_wall_mesh.name = "ChannelReturnWall"
	var rbox := BoxMesh.new()
	rbox.size = ue_size_to_godot([10.0, 520.0, 356.0])
	return_wall_mesh.mesh = rbox
	return_wall_mesh.material_override = mat_backdrop
	return_wall_mesh.position = ue_pos_to_godot([441.0, 0.0, 160.0])
	add_child(return_wall_mesh)

	# StudioBackdrop
	backdrop_mesh = MeshInstance3D.new()
	backdrop_mesh.name = "StudioBackdrop"
	var bbox := BoxMesh.new()
	bbox.size = ue_size_to_godot([4000.0, 50.0, 1600.0])
	backdrop_mesh.mesh = bbox
	backdrop_mesh.material_override = mat_backdrop
	backdrop_mesh.position = ue_pos_to_godot([0.0, 420.0, 260.0])
	add_child(backdrop_mesh)

	# Sphere collider visual (radius 50 cm)
	sphere_mesh = MeshInstance3D.new()
	sphere_mesh.name = "SphereMain"
	var sm := SphereMesh.new()
	sm.radius = 0.5; sm.height = 1.0; sm.radial_segments = 48; sm.rings = 24
	sphere_mesh.mesh = sm
	sphere_mesh.material_override = mat_sphere
	sphere_mesh.visible = false
	add_child(sphere_mesh)

	# 3 Imported Manny Skeletal Meshes (0, 1 Dark; 2 Silver)
	for i in range(3):
		var m := _build_mannequin_instance(mat_silver if i == 2 else mat_dark)
		m.name = "Mannequin_%d" % i
		m.visible = false
		add_child(m)
		mannequins.append(m)

	# UnderwaterTargets (0.28 linear grey, 90x90x8 cm, shallow (-70,0,32), deep (70,0,8))
	uw_targets = Node3D.new()
	uw_targets.name = "UnderwaterTargets"
	uw_targets.visible = false
	var wmat := _make_studio_mat(Color(0.28, 0.28, 0.28), 0.27, 0.26)
	for cfg_t in [
		{"name": "Shallow", "pos": ue_pos_to_godot([-70.0, 0.0, 32.0])},
		{"name": "Deep", "pos": ue_pos_to_godot([70.0, 0.0, 8.0])},
	]:
		var tm := MeshInstance3D.new()
		tm.name = cfg_t["name"]
		var box := BoxMesh.new()
		box.size = ue_size_to_godot([90.0, 90.0, 8.0])
		tm.mesh = box
		tm.material_override = wmat
		tm.position = cfg_t["pos"]
		uw_targets.add_child(tm)
	add_child(uw_targets)

	cam = Camera3D.new()
	cam.name = "MainCamera"
	cam.keep_aspect = Camera3D.KEEP_WIDTH
	cam.near = 0.05
	cam.far = 100.0
	cam.current = true
	add_child(cam)

func load_effect() -> bool:
	if _effect == null:
		if not ResourceLoader.exists(effect_path):
			return false
		_effect = ResourceLoader.load(effect_path, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP)
	return _effect != null

func _get_shot_poses(shot_name: String) -> Dictionary:
	if _poses_cache.has(shot_name):
		return _poses_cache[shot_name] as Dictionary
	var p := contract_dir.path_join("poses_%s.json" % shot_name)
	var entry := {"bone_names": [], "by_step": {}}
	if FileAccess.file_exists(p):
		var parsed: Variant = JSON.parse_string(FileAccess.get_file_as_string(p))
		if parsed is Dictionary:
			var d := parsed as Dictionary
			entry["bone_names"] = d.get("bone_names", [])
			var by_step := {}
			for st_var in d.get("steps", []):
				if st_var is Dictionary:
					by_step[int((st_var as Dictionary).get("sim_step", -1))] = (st_var as Dictionary).get("figures", [])
			entry["by_step"] = by_step
	_poses_cache[shot_name] = entry
	return entry

func _apply_exact_pose(sk: Skeleton3D, bone_names: Array, bones_local: Array) -> void:
	var sk_id := sk.get_instance_id()
	var bmap: PackedInt32Array
	if _bone_map_cache.has(sk_id):
		bmap = _bone_map_cache[sk_id]
	else:
		bmap = PackedInt32Array()
		bmap.resize(bone_names.size())
		for bi in range(bone_names.size()):
			bmap[bi] = sk.find_bone(str(bone_names[bi]))
		_bone_map_cache[sk_id] = bmap
	var n := mini(bmap.size(), bones_local.size())
	for bi in range(n):
		var idx := bmap[bi]
		if idx < 0:
			continue
		var t: Array = bones_local[bi]
		sk.set_bone_pose_position(idx, Vector3(float(t[0]), -float(t[1]), float(t[2])) * 0.01)
		sk.set_bone_pose_rotation(idx, Quaternion(-float(t[3]), float(t[4]), -float(t[5]), float(t[6])).normalized())
	sk.force_update_all_bone_transforms()

func recreate_player(seed_val: int, first_step: Dictionary, refraction_strength: float = 0.0) -> void:
	if player != null and is_instance_valid(player):
		player.queue_free()
		player = null
	load_effect()
	var script_cls: GDScript = load("res://addons/angara_fx/runtime/effect_player.gd")
	player = script_cls.new()
	player.name = "RedefineFXWaterPlayer"
	player.set("effect", _effect)
	player.set("autoplay", false)
	player.set("simulation_clock", 1)
	player.set_process(false)
	player.set_physics_process(false)
	player.position = _domain_origin_godot

	var ctrls: Dictionary = first_step.get("controls", {})
	var init_fill_cm := float(ctrls.get("User.Water Height", 50.0))
	var water_h_cm := init_fill_cm + maxf(0.0, -float(_domain_origin_cm[2]))
	var init_flow: Array = ctrls.get("User.RFX Initial Flow", [0.0, 0.0, 0.0])
	var up := {
		"quality_profile": "source",
		"rng_seed": seed_val,
		"refraction_strength": refraction_strength,
		"User.Water Height": water_h_cm,
		"User.RFX Initial Flow": init_flow,
		"User.RFX Bow Centre": Vector3(0.0, 0.0, -500.0),
		"User.RFX Bow Motion": Vector3.ZERO,
		"User.RFX Release Flow": Vector3.ZERO,
		"domain_origin_cm": _domain_origin_cm,
	}
	player.set("user_parameters", up)
	add_child(player)
	player.call("restart")
	player.set_process(false)
	player.set_physics_process(false)

func build_flip_colliders(step_cols: Array) -> Array:
	var out: Array = []
	for c_var in step_cols:
		if not (c_var is Dictionary):
			continue
		var c := c_var as Dictionary
		if not bool(c.get("active", true)):
			continue
		var cid := str(c.get("id", ""))
		var shape := str(c.get("shape", "sphere")).to_lower()
		if cid.begins_with("mannequin_") and shape == "capsule":
			shape = "cylinder"
		var pos := ue_pos_to_godot(c.get("position_cm", [0, 0, 0])) - _domain_origin_godot
		var vel_raw: Array = c.get("linear_velocity_cm_s", c.get("velocity_cm_s", [0, 0, 0]))
		var vel := ue_pos_to_godot(vel_raw)
		var rad := float(c.get("radius_cm", 50.0)) * 0.01
		var hl := float(c.get("half_length_cm", 0.0)) * 0.01
		var rot_b := ue_rot_to_godot_basis(c.get("rotation_deg", [0, 0, 0]))
		var row := {
			"godot_meters": true,
			"id": cid,
			"type": shape if shape in ["sphere", "box", "capsule", "cylinder"] else "sphere",
			"position": pos,
			"velocity": vel,
			"radius": rad,
			"extents": Vector3(rad, hl, rad) if shape in ["capsule", "cylinder"] else (Vector3(hl, 0.75, rad) if shape == "box" else Vector3(rad, rad, rad)),
			"inv_basis": rot_b.inverse(),
		}
		if c.has("angular_velocity_rad_s"):
			var av: Array = c["angular_velocity_rad_s"]
			# UE->Godot axis map M has det(M) = -1 (reflection), so pseudovector omega maps via -M*omega
			row["angular_velocity"] = Vector3(-float(av[1]), -float(av[2]), float(av[0]))
		out.append(row)
	return out

func step_sim(step_data: Dictionary, dt: float) -> void:
	if player == null:
		return
	var ctrls: Dictionary = step_data.get("controls", {})
	var bc: Array = ctrls.get("User.RFX Bow Centre", [0.0, 0.0, -500.0])
	var bm: Array = ctrls.get("User.RFX Bow Motion", [0.0, 0.0, 0.0])
	var rf: Array = ctrls.get("User.RFX Release Flow", [0.0, 0.0, 0.0])
	var up: Dictionary = player.get("user_parameters")
	up["User.RFX Bow Centre"] = Vector3(float(bc[0]), float(bc[1]), float(bc[2]))
	up["User.RFX Bow Motion"] = Vector3(float(bm[0]), float(bm[1]), float(bm[2]))
	up["User.RFX Release Flow"] = Vector3(float(rf[0]), float(rf[1]), float(rf[2]))
	var cols := build_flip_colliders(step_data.get("colliders", []))
	player.call("set_fluid_colliders", cols)
	player.call("advance", dt)

func apply_step_visuals(shot_name: String, step_data: Dictionary) -> void:
	var cam_pos := ue_pos_to_godot(step_data["camera_location_cm"])
	var cam_tgt := ue_pos_to_godot(step_data["camera_target_cm"])
	cam.fov = float(step_data.get("camera_hfov_deg", 64.0))
	cam.look_at_from_position(cam_pos, cam_tgt, Vector3.UP)

	return_wall_mesh.visible = (shot_name != "B")
	backdrop_mesh.position = ue_pos_to_godot([0.0, 260.0, 220.0] if shot_name == "E" else [0.0, 420.0, 260.0])
	uw_targets.visible = (shot_name == "UnderwaterTest")

	# Sphere
	var has_sph := false
	for c_var in step_data.get("colliders", []):
		if c_var is Dictionary and str((c_var as Dictionary).get("id", "")) == "sphere_main":
			sphere_mesh.position = ue_pos_to_godot((c_var as Dictionary)["position_cm"])
			has_sph = bool((c_var as Dictionary).get("active", true))
			break
	sphere_mesh.visible = has_sph

	# Figures (exact 89-bone UE poses when poses_<shot>.json is present; gait_cycle fallback otherwise)
	var figs: Array = step_data.get("figures", [])
	var pose_entry := _get_shot_poses(shot_name)
	var sim_step := int(step_data.get("sim_step", -1))
	var pose_by_step: Dictionary = pose_entry["by_step"]
	var pose_figs: Array = pose_by_step.get(sim_step, [])
	if pose_figs.is_empty() and shot_name == "StopTest" and not pose_by_step.is_empty():
		var last_step := -1
		for k in pose_by_step.keys():
			var ks := int(k)
			if ks <= sim_step and ks > last_step:
				last_step = ks
		if last_step >= 0:
			pose_figs = pose_by_step[last_step]
	var pose_bnames: Array = pose_entry["bone_names"]
	for i in range(mannequins.size()):
		if i < figs.size():
			var fg: Dictionary = figs[i]
			mannequins[i].visible = true
			var is_silver := str(fg.get("material", "")).contains("Silver")
			if mannequin_meshes[i] != null:
				mannequin_meshes[i].material_override = mat_silver if is_silver else mat_dark
			var sk := mannequin_skels[i]
			if sk != null and i < pose_figs.size() and pose_figs[i] is Dictionary:
				var pf: Dictionary = pose_figs[i]
				mannequins[i].position = ue_pos_to_godot(pf.get("root_cm", fg["root_cm"]))
				mannequins[i].basis = ue_quat_to_godot_basis(pf.get("root_quaternion_xyzw", [0.0, 0.0, 0.0, 1.0]))
				_apply_exact_pose(sk, pose_bnames, pf.get("bones_local", []))
			else:
				mannequins[i].position = ue_pos_to_godot(fg["root_cm"])
				var rot_d: Array = fg.get("rotation_deg", [0.0, 0.0, 0.0])
				mannequins[i].rotation_degrees = Vector3(0.0, -float(rot_d[1]) + 90.0, 0.0)
				var ap := mannequin_aps[i]
				if ap != null and ap.has_animation(&"rfx/walk"):
					var anim := ap.get_animation(&"rfx/walk")
					var norm_phase := float(fg["gait_cycle"]) if fg.has("gait_cycle") else (float(fg.get("gait_time_sec", 0.0)) * 1.05 + float(fg.get("phase", 0.0)))
					var t_anim := fposmod(norm_phase, 1.0) * anim.length
					ap.assigned_animation = &"rfx/walk"
					ap.seek(t_anim, true)
		else:
			mannequins[i].visible = false

func set_water_visible(vis: bool) -> void:
	if player == null or not is_instance_valid(player):
		return
	if vis:
		player.visible = true
		player.call("set_render_emitter_filter", PackedStringArray(), false)
	else:
		player.call("set_render_emitter_filter", PackedStringArray(["__none__"]), true)
		player.visible = true
		for ch in player.get_children(true):
			if ch is Node3D and ch.name != "FLIPSecondaryWhitewater":
				(ch as Node3D).visible = false

func set_pass_mode(mode: String) -> void:
	var solvers: Array = player.get("_flip3d_solvers") if (player != null and player.get("_flip3d_solvers") is Array) else []
	if mode == "beauty":
		floor_mesh.visible = true; plinth_mesh.visible = true; backdrop_mesh.visible = true
		set_water_visible(true)
		FlipRuntime.set_secondary_visibility(solvers, 1.0, 1.0, 0.18)
	elif mode == "water_only":
		floor_mesh.visible = true; plinth_mesh.visible = true; backdrop_mesh.visible = true
		set_water_visible(true)
		FlipRuntime.set_secondary_visibility(solvers, 0.0, 0.0, 0.0)
	elif mode == "foam_locked":
		floor_mesh.visible = true; plinth_mesh.visible = true; backdrop_mesh.visible = true
		set_water_visible(true)
		FlipRuntime.set_secondary_visibility(solvers, 0.0, 1.0, 0.0)
	elif mode == "spray_locked":
		floor_mesh.visible = true; plinth_mesh.visible = true; backdrop_mesh.visible = true
		set_water_visible(true)
		FlipRuntime.set_secondary_visibility(solvers, 1.0, 0.0, 0.0)
	elif mode == "background":
		floor_mesh.visible = true; plinth_mesh.visible = true; backdrop_mesh.visible = true
		set_water_visible(false)
		FlipRuntime.set_secondary_visibility(solvers, 0.0, 0.0, 0.0)

func load_per_tick_shot(shot_name: String) -> Dictionary:
	var p := contract_dir.path_join("per_tick_%s.json" % shot_name)
	if not FileAccess.file_exists(p):
		return {}
	return JSON.parse_string(FileAccess.get_file_as_string(p)) as Dictionary

func _start_f6_shot(shot_name: String) -> void:
	_f6_track = load_per_tick_shot(shot_name)
	var steps: Array = _f6_track.get("steps", [])
	if steps.is_empty():
		return
	recreate_player(seed_value, steps[0], 0.0)
	var warmup := int(_f6_track.get("warmup_steps", 0))
	_f6_step_idx = mini(warmup, steps.size() - 1)
	for i in range(_f6_step_idx + 1):
		step_sim(steps[i], 1.0 / 60.0)
	apply_step_visuals(shot_name, steps[_f6_step_idx])
	set_pass_mode("beauty")

func _ready() -> void:
	build_scene()
	if auto_run_f6:
		_f6_shot_idx = maxi(0, _f6_shots.find(initial_shot))
		_start_f6_shot(_f6_shots[_f6_shot_idx])
		_f6_ready = true

func _process(delta: float) -> void:
	if not auto_run_f6 or not _f6_ready:
		return
	var steps: Array = _f6_track.get("steps", [])
	if steps.is_empty():
		return
	_f6_accum += minf(delta, 0.1)
	const DT := 1.0 / 60.0
	while _f6_accum >= DT:
		_f6_accum -= DT
		_f6_step_idx += 1
		if _f6_step_idx >= steps.size():
			_f6_shot_idx = (_f6_shot_idx + 1) % _f6_shots.size()
			_start_f6_shot(_f6_shots[_f6_shot_idx])
			return
		var st: Dictionary = steps[_f6_step_idx]
		step_sim(st, DT)
		apply_step_visuals(_f6_shots[_f6_shot_idx], st)
