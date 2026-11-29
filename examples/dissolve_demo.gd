extends Node3D
## Dissolve Demo — UE NS_Dissolve_Main + M_Dissolve_Main parity scene in Godot.

@export var effect_path: String = "res://dissolve_imported/Dissolve/NS_Dissolve_Main/effect.tres"
@export var assets_dir: String = "res://dissolve_assets"
@export var auto_orbit: bool = true

var _effect_player: Node3D = null
var _sphere_mat: ShaderMaterial = null
var _cam: Camera3D = null
var _sim_time: float = 0.0
var _contract_frames: Array = []

static func _find_first(node: Node, cls_name: String) -> Node:
	if node == null:
		return null
	if node.is_class(cls_name):
		return node
	for ch in node.get_children():
		var hit := _find_first(ch, cls_name)
		if hit != null:
			return hit
	return null

static func eval_alpha_curve(t: float) -> float:
	# Exact contract: 0..0.8s: 0.30; 0.8..7.2s: smoothstep 0.30->0.72;
	# 7.2..7.8s: 0.72; 7.8..14.2s: smoothstep 0.72->0.30; 14.2..15.0s: 0.30
	var lt := fposmod(t, 15.0)
	if lt < 0.8:
		return 0.30
	if lt < 7.2:
		return lerpf(0.30, 0.72, smoothstep(0.8, 7.2, lt))
	if lt < 7.8:
		return 0.72
	if lt < 14.2:
		return lerpf(0.72, 0.30, smoothstep(7.8, 14.2, lt))
	return 0.30

func _ready() -> void:
	DisplayServer.window_set_title("Dissolve Demo — Angara FX")
	_load_contract()
	_setup_environment()
	_setup_floor()
	var sphere_mesh := _setup_sphere()
	_setup_effect(sphere_mesh)
	_setup_camera()
	apply_frame_state(0, 0.0, 0.30)

func _load_contract() -> void:
	var cpath := assets_dir.path_join("camera_and_scene_contract.json")
	if not FileAccess.file_exists(cpath):
		return
	var parsed = JSON.parse_string(FileAccess.get_file_as_string(cpath))
	if parsed is Dictionary and parsed.has("frames") and parsed["frames"] is Array:
		_contract_frames = parsed["frames"]

func _setup_environment() -> void:
	var we := WorldEnvironment.new()
	we.name = "WorldEnvironment"
	var env := Environment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color(0.001, 0.001, 0.002)
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color(0.04, 0.05, 0.07)
	env.ambient_light_energy = 0.20
	env.tonemap_mode = Environment.TONE_MAPPER_ACES
	env.tonemap_exposure = 1.0
	env.glow_enabled = true
	env.glow_normalized = true
	env.glow_intensity = 0.42
	env.glow_strength = 0.92
	env.glow_bloom = 0.07
	env.glow_hdr_threshold = 1.4
	env.glow_hdr_scale = 2.0
	env.set_glow_level(0, 0.6)
	env.set_glow_level(1, 0.8)
	env.set_glow_level(2, 0.5)
	env.set_glow_level(3, 0.2)
	env.set_glow_level(4, 0.05)
	env.set_glow_level(5, 0.0)
	env.set_glow_level(6, 0.0)
	we.environment = env
	add_child(we)

	# Key directional light matching UE (-38, -35, 0) P/Y/R
	var key := DirectionalLight3D.new()
	key.name = "KeyLight"
	var dir_ue := Vector3(
		cos(deg_to_rad(-38.0)) * cos(deg_to_rad(-35.0)),
		cos(deg_to_rad(-38.0)) * sin(deg_to_rad(-35.0)),
		sin(deg_to_rad(-38.0))
	)
	var dir_godot := Vector3(dir_ue.y, dir_ue.z, -dir_ue.x).normalized()
	key.look_at_from_position(Vector3.ZERO, dir_godot, Vector3.UP)
	key.light_color = Color(1.0, 0.96, 0.90)
	key.light_energy = 1.5
	key.shadow_enabled = false
	add_child(key)

func _setup_floor() -> void:
	var floor_mi := MeshInstance3D.new()
	floor_mi.name = "StudioFloor"
	var pmesh := PlaneMesh.new()
	pmesh.size = Vector2(30.0, 30.0)
	floor_mi.mesh = pmesh
	var mat := StandardMaterial3D.new()
	mat.albedo_color = Color(0.0005, 0.0006, 0.001)
	mat.roughness = 1.0
	mat.metallic = 0.0
	mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	floor_mi.material_override = mat
	add_child(floor_mi)

func _setup_sphere() -> Mesh:
	var sphere_root := Node3D.new()
	sphere_root.name = "DissolveSphere"
	sphere_root.position = Vector3(0.0, 0.60, 0.0)
	add_child(sphere_root)

	var shader: Shader = ResourceLoader.load("res://examples/dissolve_sphere.gdshader")
	_sphere_mat = ShaderMaterial.new()
	_sphere_mat.shader = shader
	_sphere_mat.set_shader_parameter("dissolve_noise", ResourceLoader.load(assets_dir.path_join("LowResBlurredNoise.png")))
	_sphere_mat.set_shader_parameter("water_normal", ResourceLoader.load(assets_dir.path_join("T_Water_N.png")))
	_sphere_mat.set_shader_parameter("hex_tex", ResourceLoader.load(assets_dir.path_join("T_TilingHexagon.png")))
	_sphere_mat.set_shader_parameter("alpha_val", 0.30)

	var fbx_path := assets_dir.path_join("MaterialSphere.fbx")
	var extracted_mesh: Mesh = null
	if ResourceLoader.exists(fbx_path):
		var scn: PackedScene = ResourceLoader.load(fbx_path)
		if scn != null:
			var inst := scn.instantiate() as Node3D
			sphere_root.add_child(inst)
			var mi := _find_first(inst, "MeshInstance3D") as MeshInstance3D
			if mi != null:
				mi.material_override = _sphere_mat
				extracted_mesh = mi.mesh
	if extracted_mesh == null:
		var sm := SphereMesh.new()
		sm.radius = 0.50
		sm.height = 1.00
		sm.radial_segments = 64
		sm.rings = 32
		var mi := MeshInstance3D.new()
		mi.mesh = sm
		mi.material_override = _sphere_mat
		sphere_root.add_child(mi)
		extracted_mesh = sm
	return extracted_mesh

func _setup_effect(sphere_mesh: Mesh) -> void:
	if not ResourceLoader.exists(effect_path):
		push_warning("DissolveDemo: effect not found at %s" % effect_path)
		return
	var eff := ResourceLoader.load(effect_path, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP)
	var player_cls: GDScript = ResourceLoader.load("res://addons/angara_fx/runtime/effect_player.gd")
	_effect_player = player_cls.new() as Node3D
	_effect_player.name = "DissolveEffectPlayer"
	_effect_player.position = Vector3(0.0, 0.60, 0.0)
	_effect_player.set("effect", eff)
	_effect_player.set("autoplay", false)
	_effect_player.set("simulation_clock", 1)
	_effect_player.set("user_parameters", {
		"User.StaticMesh": sphere_mesh,
		"User.Texture Sample": ResourceLoader.load(assets_dir.path_join("LowResBlurredNoise.png")),
		"User.Alpha": 0.30,
		"User.EdgeColor": Color(20.0, 2.2, 0.0, 1.0),
	})
	add_child(_effect_player)
	_effect_player.call("restart")
	_effect_player.set_process(false)
	_effect_player.set_physics_process(false)

func _setup_camera() -> void:
	_cam = Camera3D.new()
	_cam.name = "OrbitCamera"
	_cam.keep_aspect = Camera3D.KEEP_WIDTH
	_cam.fov = 45.0
	_cam.near = 0.05
	_cam.far = 100.0
	_cam.current = true
	add_child(_cam)

func apply_frame_state(frame_idx: int, time_sec: float, alpha_val: float) -> void:
	if _sphere_mat != null:
		_sphere_mat.set_shader_parameter("alpha_val", alpha_val)
		_sphere_mat.set_shader_parameter("time_override", time_sec)
	if _effect_player != null:
		var up: Dictionary = _effect_player.get("user_parameters")
		up["User.Alpha"] = alpha_val
		_effect_player.set("user_parameters", up)
	if _cam != null:
		if frame_idx >= 0 and frame_idx < _contract_frames.size():
			var fr: Dictionary = _contract_frames[frame_idx]
			var cp: Array = fr["camera_pos_godot_m"]
			var lp: Array = fr["look_at_godot_m"]
			_cam.look_at_from_position(Vector3(cp[0], cp[1], cp[2]), Vector3(lp[0], lp[1], lp[2]), Vector3.UP)
		else:
			var ang := deg_to_rad(fposmod(time_sec / 15.0 * 360.0, 360.0))
			var cam_pos := Vector3(sin(ang) * 3.10, 1.30, -cos(ang) * 3.10)
			_cam.look_at_from_position(cam_pos, Vector3(0.0, 0.65, 0.0), Vector3.UP)

func step_dissolve(dt: float, frame_idx: int = -1) -> void:
	_sim_time += dt
	var alpha_val: float
	if frame_idx >= 0 and frame_idx < _contract_frames.size():
		var fr: Dictionary = _contract_frames[frame_idx]
		alpha_val = float(fr["alpha"])
		apply_frame_state(frame_idx, float(fr["time_sec"]), alpha_val)
	else:
		alpha_val = eval_alpha_curve(_sim_time)
		apply_frame_state(-1, _sim_time, alpha_val)
	if _effect_player != null:
		_effect_player.call("advance", dt)

func _physics_process(delta: float) -> void:
	if auto_orbit:
		step_dissolve(delta)
