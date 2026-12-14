extends SceneTree
## Run under Forward+ with a compiled volume shader path after --.
## Keep the live compiler's ray/receiver code and replace only the varying medium.
func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var args := OS.get_cmdline_user_args()
	if args.size() != 1:
		quit(2)
		return
	var source := FileAccess.get_file_as_string(args[0])
	var begin := source.find("vec3 nb_world_sample =")
	var end := source.find("vec3 attenuation =", begin)
	if begin < 0 or end <= begin:
		quit(3)
		return
	var shader := Shader.new()
	shader.code = source.left(begin) + """
		vec3 nb_vol_ext = vec3(0.01);
		vec3 nb_emit = vec3(0.006);
		vec3 nb_scatter = vec3(0.0);
	""" + source.substr(end)
	var mat := ShaderMaterial.new()
	mat.shader = shader
	var medium := MeshInstance3D.new()
	medium.mesh = BoxMesh.new()
	medium.material_override = mat
	root.add_child(medium)
	var block := MeshInstance3D.new()
	var receiver := BoxMesh.new()
	receiver.size = Vector3(0.5,1.0,0.02)
	block.mesh = receiver
	var opaque := StandardMaterial3D.new()
	opaque.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	opaque.albedo_color = Color.BLACK
	block.material_override = opaque
	root.add_child(block)
	var camera := Camera3D.new()
	camera.near = 0.01
	camera.fov = 22
	root.add_child(camera)
	camera.make_current()
	var passed := true
	for transformed in [false,true]:
		if transformed:
			var instances := MultiMesh.new()
			instances.transform_format = MultiMesh.TRANSFORM_3D
			instances.mesh = medium.mesh
			instances.instance_count = 1
			var carrier := MultiMeshInstance3D.new()
			carrier.multimesh = instances
			carrier.material_override = mat
			root.add_child(carrier)
			medium.hide()
			carrier.position = Vector3(0.1,0,0)
			var local := Transform3D(Basis(Vector3.FORWARD,0.4).scaled(Vector3(1.2,0.9,0.8)),Vector3(-0.1,0,0))
			instances.set_instance_transform(0,local)
			mat.set_shader_parameter("nb_volume_has_box",true)
			mat.set_shader_parameter("nb_volume_world_to_box",(carrier.global_transform * local).affine_inverse())
		for outside in [true,false]:
			camera.position.z = 2.0 if outside else 0.0
			for front in [false,true]:
				block.position = Vector3(-0.25,0, (0.6 if front else 0.0) if outside else (-0.04 if front else -0.25))
				for frame in range(3):
					await RenderingServer.frame_post_draw
				var image := root.get_texture().get_image()
				var x := image.get_width()
				var y := image.get_height() >> 1
				var left := image.get_pixel(x*3 >> 3,y).r
				var right := image.get_pixel(x*5 >> 3,y).r
				print("receiver outside=",outside," front=",front," left=",left," right=",right)
				passed = passed and right > 0.0 and left < right and (front or left > 0.0)
				if outside and front:
					passed = passed and left == 0.0
	quit(0 if passed else 1)
