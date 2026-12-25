extends SceneTree
## Exercise the per-instance particle executor with a shared compiled spawn program.
var checks := 0
var failures := 0

func check(ok: bool, message: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", message)

func program() -> Dictionary:
	var constants := [{
		"register":0, "constant_word":0, "buffer":"literals", "parameter":"Keep",
		"previous":false, "type":"int32", "component":0, "value":-1}]
	var outputs := []
	var variables := []
	var fields := ["SpARk.SpawnInterval", "SPARK.interpSpawnStartDT", "Sparkle.SpawnInterval",
		"SpARk.Extra.SpawnInterval", "SpARk.Other", "SpARk.SpawnGroup"]
	for i in fields.size():
		var group := i == fields.size() - 1
		var type := "int32" if group else "float32"
		constants.append({"register":1+i, "constant_word":1+i, "parameter":fields[i], "buffer":"external",
			"previous":i == 1, "type":type, "component":0})
		outputs.append({"register":7+i, "dataset":0, "type":type, "component":0 if group else i})
		variables.append({"name":"Observed%d" % i, "type":"NiagaraInt32" if group else "NiagaraFloat",
			"float32_start":i, "float32_components":0 if group else 1, "int32_start":0,
			"int32_components":1 if group else 0, "float16_start":0, "float16_components":0})
	var ops := [
		{"op":"acquireindex", "dataset":0, "inputs":[0], "outputs":[], "source_size":4},
		{"op":"outputdata_float", "dataset":0, "inputs":range(1,6), "outputs":range(7,12), "source_size":23},
		{"op":"outputdata_int32", "dataset":0, "inputs":[6], "outputs":[12], "source_size":7},
		{"op":"done", "inputs":[], "outputs":[], "source_size":1}]
	var offset := 0
	for op in ops:
		op.source_offset = offset
		offset += op.source_size
	return {"schema_version":1, "available":true, "complete":true, "errors":[], "semantic_roundtrip_matches":true,
		"temporary_register_count":0, "constant_register_count":7, "input_register_count":0,
		"output_register_count":6, "register_count":13, "input_dataset_count":0, "output_dataset_count":1,
		"constant_table_byte_size":28, "source_byte_count":offset+8, "trailing_done_padding":8,
		"batch_layout":{"overhead_bytes":1024, "page_size_bytes":65536, "register_bytes":16,
			"vector_width":4, "loop_count_alignment":4, "has_random_instructions":false},
		"constant_buffers":[], "constants":constants, "inputs":[], "outputs":outputs, "instructions":ops,
		"external_functions":[], "particle_dataset":{"variables":variables}}

func exercise(adapter: NBNativeVMParticles, original: Dictionary, scope: String, multiplier: int) -> void:
	var contract := {"spawn_emitter":scope} if not scope.is_empty() else {}
	var errors := adapter.configure(original, [], {}, contract)
	check(errors.is_empty(), "Valid shared program %s" % [errors])
	if not errors.is_empty():
		return
	var frame := {"SpARk.SpawnInterval":-2.0, "SPARK.interpSpawnStartDT":-3.0, "SpARk.SpawnGroup":-4,
		"Sparkle.SpawnInterval":3.0, "SpARk.Extra.SpawnInterval":4.0, "SpARk.Other":5.0,
		"Spark.Extra.SpawnInterval":-6.0, "Spark.Other":-7.0}
	for n in [1, 7]:
		var current := NBNativeVMParameters.spawn(frame, "Spark", 91, n, 0.125*multiplier, 0.75, 6*multiplier)
		var previous := NBNativeVMParameters.spawn(frame, "Spark", 90, n, 0.375, 0.25*multiplier, 8)
		var result: Dictionary = adapter.get_executor().execute({"current":current,"previous":previous}, [{}], n)
		check(result.errors.is_empty(), "Executable spawn batch %s" % [result.errors])
		if not result.errors.is_empty():
			continue
		var data: Dictionary = result.datasets[0]
		var match_scope := scope == "Spark"
		check(data.float32[0][n-1] == (0.125*multiplier if match_scope else -2.0), "Current batch interval")
		check(data.float32[1][n-1] == (0.25*multiplier if match_scope else -3.0), "Previous batch start time")
		check(data.int32[0][n-1] == (6*multiplier if match_scope else -4), "Integer batch group")
		check(data.float32[2][n-1] == 3.0, "A longer emitter name remains independent")
		check(data.float32[3][n-1] == 4.0, "Nested module keys remain exact")
		check(data.float32[4][n-1] == 5.0, "Other fields keep their original names")

func _initialize() -> void:
	var shared := program()
	var untouched := shared.duplicate(true)
	var first := NBNativeVMParticles.new()
	exercise(first, shared, "Spark", 1)
	exercise(NBNativeVMParticles.new(), shared, "Another", 2)
	exercise(first, shared, "", 3)
	exercise(first, shared, "Spark", 4)
	check(shared == untouched, "The serialized program and its cached bindings are reusable")
	print("VM spawn aliases | checks ", checks, " | failures ", failures)
	quit(1 if failures else 0)
