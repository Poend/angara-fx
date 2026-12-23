extends SceneTree
## Execute actual VM external calls, including the instance pointer and unused output lanes.
var failures := 0
var checks := 0

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, message: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", message)

func program() -> Dictionary:
	var constants := []
	var outputs := []
	for value in [-1, 9, 13, 19, 0.25]:
		var n := constants.size()
		constants.append({"register":14+n, "constant_word":n, "buffer":"literals", "parameter":"Input",
			"previous":false, "type":"int32" if n < 4 else "float32", "component":0, "value":value})
	for n in 14:
		outputs.append({"register":19+n, "dataset":0, "type":"int32" if n == 0 else "float32",
			"component":maxi(0,n-1)})
	var ops := [
		{"op":"acquireindex","dataset":0,"inputs":[14],"outputs":[],"source_size":4},
		{"op":"external_func_call","function":0,"inputs":[14,15,16,17],"outputs":[0],"source_size":13},
		{"op":"external_func_call","function":1,"inputs":[14,0,18],"outputs":range(1,14),"source_size":35},
		{"op":"outputdata_int32","dataset":0,"inputs":[0],"outputs":[19],"source_size":7},
		{"op":"outputdata_float","dataset":0,"inputs":range(1,14),"outputs":range(20,33),"source_size":55},
		{"op":"done","inputs":[],"outputs":[],"source_size":1}]
	var offset := 0
	for op in ops:
		op.source_offset = offset
		offset += op.source_size
	return {"schema_version":1, "available":true, "complete":true, "errors":[], "semantic_roundtrip_matches":true,
		"temporary_register_count":14, "constant_register_count":5, "input_register_count":0,
		"output_register_count":14, "register_count":33, "input_dataset_count":0, "output_dataset_count":1,
		"constant_table_byte_size":20, "source_byte_count":offset+8, "trailing_done_padding":8,
		"batch_layout":{"overhead_bytes":1024,"page_size_bytes":65536,"register_bytes":16,
			"vector_width":4,"loop_count_alignment":4,"has_random_instructions":false},
		"constant_buffers":[], "constants":constants,"inputs":[],"outputs":outputs,"instructions":ops,
		"external_functions":[{"name":"RandomFilteredBone","index":0,"num_inputs":4,"num_outputs":1,"owner_name":"Bones"},
			{"name":"GetSkinnedBoneDataWSInterpolated","index":1,"num_inputs":3,"num_outputs":13,"owner_name":"Bones"}]}

func read_pose(host: Skeleton3D, settings: Dictionary, filters: String) -> Array:
	var vm := NBNativeVMExecutor.new()
	var di := {"name":"Bones", "type":"NiagaraDataInterfaceSkeletalMesh",
		"instance_properties":{"FilteredBones":{"type":"TArray","value":filters}}}
	var errors := vm.configure(program(), [di], {"__angara_skeleton_override":host})
	check(errors.is_empty(), "Bind bone functions %s" % [errors])
	if not errors.is_empty():
		return []
	var result := vm.execute(settings, [{}], 3)
	check(result.errors.is_empty(), "Execute bone program %s" % [result.errors])
	if not result.errors.is_empty():
		return []
	var data: Dictionary = result.datasets[0]
	var values := [data.int32[0][0]]
	for column in data.float32:
		values.append(column[0])
	return values

func run() -> void:
	var frames := {"current":{"Engine.Owner.Position":Vector3(30,50,70),"Engine.DeltaTime":0.5},
		"previous":{"Engine.Owner.Position":Vector3(10,10,10)}}
	var names := '("missing","Finger")'
	var unbound := read_pose(null,frames,names)
	check(unbound == [-1,15.0,20.0,25.0,0.0,0.0,0.0,1.0,0.0,0.0,0.0,10.0,20.0,30.0],
		"Missing skeleton returns the interpolated owner transform %s" % [unbound])
	var rig := Skeleton3D.new()
	rig.add_bone("Palm")
	rig.add_bone("finger")
	rig.set_bone_pose_position(1,Vector3(1,2,-3))
	rig.position = Vector3(4,5,-6)
	var bound := read_pose(rig,frames,names)
	check(bound == [1,900.0,500.0,700.0,0.0,0.0,0.0,1.0,1.0,1.0,1.0,0.0,0.0,0.0],
		"Filtered bone in world centimetres %s" % [bound])
	var absent := read_pose(rig,frames,'("Other")')
	check(absent == [-1,600.0,400.0,500.0,0.0,0.0,0.0,1.0,0.0,0.0,0.0,0.0,0.0,0.0],
		"Invalid index uses component origin and identity rotation %s" % [absent])
	var previous := {"host":rig.get_instance_id(), "indices":{"palm":0,"finger":1},
		"component":Transform3D.IDENTITY, "bones":[Transform3D.IDENTITY,Transform3D.IDENTITY]}
	var current: Dictionary = previous.duplicate(true)
	current.bones[1] = Transform3D(Basis(Vector3.UP,PI * 0.5),Vector3(100,200,300))
	frames.current["@nb_skeleton_frame"] = current
	frames.previous["@nb_skeleton_frame"] = previous
	var moving := read_pose(rig,frames,names)
	check(moving.size() == 14 and moving.slice(1,4) == [25.0,50.0,75.0]
		and moving.slice(11) == [50.0,100.0,150.0] and is_equal_approx(moving[5],sin(PI/16.0)),
		"Position, slerp rotation and interpolated velocity %s" % [moving])
	var both := read_pose(rig,frames,'("finger","Palm")')
	var pick := int(NBNativeNiagaraRNG.rand3(9,13,19,0).x * 2.0)
	check(not both.is_empty() and both[0] == [1,0][pick], "Filtered random uses source order and the three seeds")
	rig.free()
	print("Skeletal VM | checks ", checks, " | failures ", failures)
	quit(1 if failures else 0)
