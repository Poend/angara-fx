extends SceneTree
## Records every source payload sidecar of a project: path, physical SHA-256, field names and the
## SHA-256 of each encoded field plus of its decoded Dictionary re-encoded. Run it against the old
## installation and against a clean project with the core ZIP, then compare the two JSON files.
##   godot --headless --path <project> --script <A>/tests/verify_payload_sidecars.gd -- <out.json>
const FIELD_ORDER := ["source_snapshot", "source_renderer_order", "source_execution", "source_baseline", "source_rng_contracts"]

func _initialize() -> void:
	var args := OS.get_cmdline_user_args()
	if args.is_empty():
		push_error("Usage: -- <output.json>")
		quit(2)
		return
	var records := []
	var failures := 0
	for path in _sidecars("res://imported"):
		var record := {"path": path, "file_sha256": _sha(FileAccess.get_file_as_bytes(path))}
		var resource := ResourceLoader.load(path, "", ResourceLoader.CACHE_MODE_IGNORE)
		if resource == null:
			record["error"] = "load failed"
			failures += 1
			records.append(record)
			continue
		var script: Script = resource.get_script()
		record["script"] = script.resource_path if script != null else ""
		var fields: Variant = resource.get("fields")
		if not fields is Dictionary:
			record["error"] = "no fields"
			failures += 1
			records.append(record)
			continue
		var out := {}
		var names := []
		for key in fields:
			names.append(str(key))
		names.sort()
		for name in names:
			var raw: Variant = fields[StringName(name)] if fields.has(StringName(name)) else fields[name]
			var entry := {"type": type_string(typeof(raw))}
			if raw is PackedByteArray:
				var decoded: Variant = bytes_to_var(raw)
				entry["bytes"] = raw.size()
				entry["sha256"] = _sha(raw)
				entry["decoded_type"] = type_string(typeof(decoded))
				entry["decoded_sha256"] = _sha(var_to_bytes(decoded))
				entry["decoded_size"] = (decoded as Dictionary).size() if decoded is Dictionary else -1
			else:
				failures += 1
			out[name] = entry
		record["fields"] = out
		records.append(record)
	records.sort_custom(func(a, b): return a.path < b.path)
	var report := {"count": records.size(), "failures": failures, "records": records}
	var file := FileAccess.open(args[0], FileAccess.WRITE)
	file.store_string(JSON.stringify(report, "\t"))
	file.close()
	print("payload sidecars: ", records.size(), " | failures ", failures, " -> ", args[0])
	quit(1 if failures else 0)

func _sidecars(dir_path: String) -> PackedStringArray:
	var out := PackedStringArray()
	for name in DirAccess.get_files_at(dir_path):
		if name.get_extension() == "res" and dir_path.contains("source_payloads"):
			out.append(dir_path.path_join(name))
	for sub in DirAccess.get_directories_at(dir_path):
		out.append_array(_sidecars(dir_path.path_join(sub)))
	return out

func _sha(bytes: PackedByteArray) -> String:
	var ctx := HashingContext.new()
	ctx.start(HashingContext.HASH_SHA256)
	ctx.update(bytes)
	return ctx.finish().hex_encode()
