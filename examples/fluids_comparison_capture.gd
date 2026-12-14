extends SceneTree
## Fluids Comparison Stage 2 — Neutral scene-linear EXR capture runner for Godot.
## Follows ue/shot_manifest.json strictly (camera, basis, light, backdrop, ticks, QC).
## Usage:
##   godot --path <testangara> --script <this_script> -- --mode qc|beauty|all [--shots Hose,Pool2D,...]

const MANIFEST_PATH := "C:/Users/maxte/Documents/gaara/.godot/fluids_comparison_v1/ue/shot_manifest.json"
const BACKDROP_PATH := "C:/Users/maxte/Documents/gaara/.godot/fluids_comparison_v1/ue/studio_backdrop.png"
const OUT_ROOT := "C:/Users/maxte/Documents/gaara/.godot/fluids_comparison_v1/godot"
const HDR_HELPER_PATH := "C:/Users/maxte/Documents/gaara/tools/godot_hdr_capture.gd"
const PLAYER_SCRIPT = preload("res://addons/angara_fx/runtime/effect_player.gd")

const EFFECT_PATHS := {
	"Hose": "res://.godot/fluids_comparison_v1/godot_import_dest/Hose/_mounted/NiagaraFluids/Templates/Liquid/3D/Systems/Grid3D_Flip_Hose/effect.tres",
	"Pool2D": "res://.godot/fluids_comparison_v1/godot_import_dest/Pool2D/_mounted/NiagaraFluids/Templates/Liquid/2D/Systems/Grid2D_FLIP_Pool/effect.tres",
	"Drop": "res://.godot/fluids_comparison_v1/godot_import_dest/Drop/_mounted/NiagaraFluids/Templates/Liquid/2D/Systems/ShallowWater/Grid2D_SW_Drop/effect.tres",
	"Collide": "res://.godot/fluids_comparison_v1/godot_import_dest/Collide/_mounted/NiagaraFluids/Templates/Liquid/2D/Systems/ShallowWater/Grid2D_SW_ParticleCollisions/effect.tres",
	"Splash": "res://.godot/fluids_comparison_v1/godot_import_dest/Splash/_mounted/NiagaraFluids/Templates/Liquid/3D/Systems/Grid3D_Flip_Splash/effect.tres",
}

var hdr
var stage: Node3D
var cam: Camera3D
var sun: DirectionalLight3D
var bg_mesh: MeshInstance3D
var studio_mat: ShaderMaterial
var checker_mat: ShaderMaterial

func _initialize() -> void:
	call_deferred("_run")

func _parse_args() -> Dictionary:
	var cfg := {"mode": "all", "shots": []}
	var args := OS.get_cmdline_user_args()
	var i := 0
	while i < args.size():
		if args[i] == "--mode" and i + 1 < args.size():
			cfg["mode"] = args[i + 1]
			i += 2
		elif args[i] == "--shots" and i + 1 < args.size():
			for s in args[i + 1].split(","):
				var t := s.strip_edges()
				if not t.is_empty():
					cfg["shots"].append(t)
			i += 2
		else:
			i += 1
	return cfg

func _vec3(arr: Array) -> Vector3:
	return Vector3(float(arr[0]), float(arr[1]), float(arr[2]))

func _ensure_dir(path: String) -> void:
	DirAccess.make_dir_recursive_absolute(path)

func _capture_exr(out_path: String, label: String) -> bool:
	_ensure_dir(out_path.get_base_dir())
	await RenderingServer.frame_post_draw
	var rid: int = hdr.request_frame(label)
	if rid < 0:
		printerr("HDR request_frame failed for ", label)
		return false
	for _w in range(90):
		await process_frame
		if hdr.is_ready(rid):
			break
	if not hdr.is_ready(rid):
		printerr("HDR readback timed out for ", label)
		return false
	var res: Dictionary = hdr.take_frame(rid)
	var img: Image = res.get("image")
	if img == null:
		printerr("HDR readback error for ", label, ": ", res.get("error"))
		return false
	img.convert(Image.FORMAT_RGBH)
	var err := img.save_exr(out_path, false)
	if err != OK:
		printerr("save_exr failed for ", out_path, ": ", error_string(err))
		return false
	return true

func _setup_stage(manifest: Dictionary) -> void:
	root.size = Vector2i(960, 540)
	stage = Node3D.new()
	root.add_child(stage)

	var world := WorldEnvironment.new()
	var env := Environment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color(0.0, 0.0, 0.0)
	env.ambient_light_source = Environment.AMBIENT_SOURCE_DISABLED
	env.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
	env.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	env.tonemap_exposure = 1.0
	env.glow_enabled = false
	env.ssao_enabled = false
	env.ssil_enabled = false
	env.sdfgi_enabled = false
	world.environment = env
	stage.add_child(world)

	sun = DirectionalLight3D.new()
	sun.shadow_enabled = false
	sun.light_energy = 2.0
	sun.light_color = Color(1.0, 0.97, 0.91)
	stage.add_child(sun)

	cam = Camera3D.new()
	cam.keep_aspect = Camera3D.KEEP_HEIGHT
	cam.fov = 48.0
	cam.near = 0.05
	cam.far = 100.0
	cam.current = true
	stage.add_child(cam)

	hdr = load(HDR_HELPER_PATH).new()
	var err_msg: String = hdr.attach_camera(cam)
	if not err_msg.is_empty():
		printerr("HDR attach failed: ", err_msg)
		quit(1)
		return

	# Backdrop plane at z = -12.0 m in camera space
	var bd_cfg: Dictionary = manifest.get("backdrop", {})
	var bd_w := float(bd_cfg.get("plane_width_m", 18.996))
	var bd_h := float(bd_cfg.get("plane_height_m", 10.685))
	var bd_d := float(bd_cfg.get("plane_depth_m", 12.0))

	var bd_img := Image.load_from_file(BACKDROP_PATH)
	var bd_tex := ImageTexture.create_from_image(bd_img)

	studio_mat = ShaderMaterial.new()
	var studio_sh := Shader.new()
	studio_sh.code = """shader_type spatial;
render_mode unshaded, cull_disabled;
uniform sampler2D backdrop_tex : source_color, filter_linear, repeat_disable;
void fragment() {
	ALBEDO = texture(backdrop_tex, UV).rgb;
}
"""
	studio_mat.shader = studio_sh
	studio_mat.set_shader_parameter("backdrop_tex", bd_tex)

	checker_mat = ShaderMaterial.new()
	var checker_sh := Shader.new()
	checker_sh.code = """shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() {
	float k = mod(floor(UV.x * 32.0) + floor(UV.y * 18.0), 2.0);
	ALBEDO = vec3(mix(0.125, 0.5, k));
}
"""
	checker_mat.shader = checker_sh

	var quad := QuadMesh.new()
	quad.size = Vector2(bd_w, bd_h)
	bg_mesh = MeshInstance3D.new()
	bg_mesh.mesh = quad
	bg_mesh.material_override = studio_mat
	cam.add_child(bg_mesh)
	bg_mesh.position = Vector3(0.0, 0.0, -bd_d)

func _configure_shot_rig(shot: Dictionary) -> void:
	var c_loc := _vec3(shot["camera_godot_m"]["location"])
	var c_tgt := _vec3(shot["camera_godot_m"]["target"])
	cam.look_at_from_position(c_loc, c_tgt, Vector3.UP)
	var l_dir := _vec3(shot["light_direction_godot"]).normalized()
	var up := Vector3.RIGHT if absf(l_dir.dot(Vector3.UP)) > 0.999 else Vector3.UP
	sun.basis = Basis.looking_at(l_dir, up)

func _build_markers_node(shot: Dictionary) -> Node3D:
	var grp := Node3D.new()
	for m in shot.get("qc_markers", []):
		var mi := MeshInstance3D.new()
		var sp := SphereMesh.new()
		sp.radius = float(m["radius_m"])
		sp.height = float(m["radius_m"]) * 2.0
		sp.radial_segments = 32
		sp.rings = 16
		mi.mesh = sp
		var sm := ShaderMaterial.new()
		var sh := Shader.new()
		var col: Array = m["color_linear"]
		sh.code = "shader_type spatial; render_mode unshaded; void fragment() { ALBEDO = vec3(%f, %f, %f); }" % [float(col[0]), float(col[1]), float(col[2])]
		sm.shader = sh
		mi.material_override = sm
		mi.position = _vec3(m["position_godot_m"])
		grp.add_child(mi)
	return grp

func _basis_from_normal(n: Vector3) -> Basis:
	var z_axis := n.normalized()
	var ref_up := Vector3.RIGHT if absf(z_axis.dot(Vector3.UP)) > 0.99 else Vector3.UP
	var x_axis := ref_up.cross(z_axis).normalized()
	var y_axis := z_axis.cross(x_axis).normalized()
	return Basis(x_axis, y_axis, z_axis)

func _build_gray_panels_node(shot: Dictionary) -> Node3D:
	var grp := Node3D.new()
	for p in shot.get("qc_gray_panels", []):
		var mi := MeshInstance3D.new()
		var q := QuadMesh.new()
		var s := float(p["size_m"])
		q.size = Vector2(s, s)
		mi.mesh = q
		var mat := StandardMaterial3D.new()
		var alb := float(p.get("albedo_linear", 0.18))
		mat.albedo_color = Color(alb, alb, alb).linear_to_srgb()
		mat.diffuse_mode = BaseMaterial3D.DIFFUSE_LAMBERT
		mat.roughness = 1.0
		mat.metallic = 0.0
		mat.metallic_specular = 0.0
		mat.cull_mode = BaseMaterial3D.CULL_DISABLED
		mi.material_override = mat
		mi.position = _vec3(p["position_godot_m"])
		mi.basis = _basis_from_normal(_vec3(p["normal_godot"]))
		grp.add_child(mi)
	return grp

func _capture_sequence(shot: Dictionary, ticks: Array, out_dir: String, use_checker: bool, record_collide: bool) -> Dictionary:
	bg_mesh.material_override = checker_mat if use_checker else studio_mat
	var shot_id: String = str(shot["id"])
	var effect_path: String = EFFECT_PATHS[shot_id]
	var player := PLAYER_SCRIPT.new()
	player.autoplay = false
	player.playing = false
	player.effect = ResourceLoader.load(effect_path, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP)
	stage.add_child(player)
	await process_frame

	var sorted_ticks: Array = ticks.duplicate()
	sorted_ticks.sort()
	var prior := 0
	var tel := {}
	for t_var in sorted_ticks:
		var tick := int(t_var)
		for _j in range(tick - prior):
			player.advance(1.0 / 60.0)
			await process_frame
		prior = tick
		var fname := "frame_%04d.exr" % tick
		var ok := await _capture_exr(out_dir.path_join(fname), "%s_%s_%04d" % [shot_id, "chk" if use_checker else "bty", tick])
		if not ok:
			quit(1)
			return {}
		if record_collide or tick in [14, 36, 58, 120]:
			var f_tel: Variant = player.call("get_fluid_telemetry") if player.has_method("get_fluid_telemetry") else {}
			var r_tel: Variant = player.call("get_render_statistics") if player.has_method("get_render_statistics") else {}
			tel[str(tick)] = {
				"simulation_time": player.simulation_time,
				"fluid": f_tel,
				"render": r_tel,
			}
		if tick % 20 == 0 or tick == int(sorted_ticks[-1]):
			print("CAPTURED ", shot_id, " (", "checker" if use_checker else "beauty", ") tick=", tick, " sim_t=", snapped(player.simulation_time, 0.0001))

	player.visible = false
	await process_frame
	await RenderingServer.frame_post_draw
	player.queue_free()
	await process_frame
	await process_frame
	return tel

func _run() -> void:
	var cfg := _parse_args()
	var manifest_txt := FileAccess.get_file_as_string(MANIFEST_PATH)
	var manifest: Dictionary = JSON.parse_string(manifest_txt)
	_setup_stage(manifest)
	await process_frame
	await process_frame

	var mode: String = str(cfg["mode"])
	var filter_shots: Array = cfg["shots"]
	var telemetry_all := {}

	for shot in manifest["shots"]:
		var shot_id: String = str(shot["id"])
		if not filter_shots.is_empty() and not (shot_id in filter_shots):
			continue
		_configure_shot_rig(shot)
		await process_frame
		var qc_dir := OUT_ROOT.path_join("qc").path_join(shot_id)

		if mode == "qc" or mode == "all":
			# 1. dry_studio
			bg_mesh.material_override = studio_mat
			await process_frame
			await _capture_exr(qc_dir.path_join("dry_studio.exr"), shot_id + "_dry_studio")

			# 2. dry_checker
			bg_mesh.material_override = checker_mat
			await process_frame
			await _capture_exr(qc_dir.path_join("dry_checker.exr"), shot_id + "_dry_checker")

			# 3. qc_markers
			bg_mesh.material_override = studio_mat
			var m_node := _build_markers_node(shot)
			stage.add_child(m_node)
			await process_frame
			await _capture_exr(qc_dir.path_join("qc_markers.exr"), shot_id + "_qc_markers")
			m_node.queue_free()
			await process_frame

			# 4. qc_gray_18
			var g_node := _build_gray_panels_node(shot)
			stage.add_child(g_node)
			await process_frame
			await _capture_exr(qc_dir.path_join("qc_gray_18.exr"), shot_id + "_qc_gray_18")
			g_node.queue_free()
			await process_frame

			# 5. water_checker
			var chk_steps: Array = shot.get("checker_qc_steps", [14, 36, 58, 120])
			var chk_tel := await _capture_sequence(shot, chk_steps, qc_dir.path_join("water_checker"), true, shot_id == "Collide")
			telemetry_all[shot_id + "_checker"] = chk_tel
			print("QC_DONE ", shot_id)

		if mode == "beauty" or mode == "all":
			var cap_steps: Array = shot["capture_steps"]
			var frames_dir := OUT_ROOT.path_join("frames").path_join(shot_id)
			var bty_tel := await _capture_sequence(shot, cap_steps, frames_dir, false, shot_id == "Collide")
			telemetry_all[shot_id + "_beauty"] = bty_tel
			print("BEAUTY_DONE ", shot_id, " frames=", cap_steps.size())

	hdr.detach_camera()
	_ensure_dir(OUT_ROOT.path_join("qc"))
	var tf := FileAccess.open(OUT_ROOT.path_join("qc").path_join("capture_telemetry_%s.json" % mode), FileAccess.WRITE)
	tf.store_string(JSON.stringify(telemetry_all, "\t"))
	tf.close()
	print("ALL_CAPTURE_OK mode=", mode)
	quit(0)
