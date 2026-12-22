extends SceneTree
## Recovery must prove which data was missing, preserve all other bytes and retain package identity.
const SOURCE := "/Game/Test/Checker.Checker"
const PRODUCER := "NiagaraBridgeSourceLibrary.ReadBuiltTextureMips"
var checks := 0
var failures := 0
var folder := "res://payload_test_%d" % OS.get_process_id()
var descriptor: Dictionary
var sample: Dictionary

func check(ok: bool, message: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		push_error(message)

func write_json(name: String, data: Dictionary) -> String:
	var path := folder.path_join(name)
	var file := FileAccess.open(path, FileAccess.WRITE)
	file.store_string(JSON.stringify(data))
	file.close()
	return path

func verify(changes: Dictionary, expected: bool, label: String, detached: bool = false) -> void:
	var body := sample.duplicate(true)
	body.merge(changes, true)
	var payload := write_json("payload.json", body)
	var entry: Dictionary = JSON.parse_string(JSON.stringify(body))
	entry.merge({"path":SOURCE, "payload":payload, "payload_sha256":FileAccess.get_sha256(payload),
		"mip_count":2, "errors":[]}, true)
	if detached:
		entry.before_recovery_mip_sha1 = [entry.mips[0].encoded_sha1, ""]
	var manifest := {"schema_version":body.schema_version, "producer_schema_version":body.schema_version,
		"producer":PRODUCER, "source_packages_saved":false, "force_rebuild_invoked":body.force_rebuild_invoked, "textures":[entry]}
	var path := write_json("manifest.json", manifest)
	var indexed := NBNativeTextureBuilder.index_sources(PackedStringArray([path]), {SOURCE:descriptor})
	var ok: bool = indexed.diagnostics.is_empty() and indexed.entries.has(SOURCE)
	if ok:
		var result := NBNativeTextureBuilder.build(indexed.entries[SOURCE], descriptor)
		ok = result.diagnostics.is_empty() and result.texture is ImageTexture
		if ok and body.schema_version == 2:
			ok = result.provenance.get("before_recovery_mip_sha1") == body.before_recovery_mip_sha1
	check(ok == expected, label)

func _initialize() -> void:
	if DirAccess.make_dir_absolute(ProjectSettings.globalize_path(folder)) != OK:
		quit(2)
		return
	var raw_path := folder.path_join("pixels.bin")
	var raw := PackedByteArray()
	for i in range(20):
		raw.append(27 + 9 * i)
	var output := FileAccess.open(raw_path, FileAccess.WRITE)
	output.store_buffer(raw)
	output.close()
	var package := FileAccess.get_sha256(raw_path)
	var levels := []
	for i in range(2):
		var offset := 16 * i
		var bytes := raw.slice(offset, 16 if i == 0 else 20)
		levels.append({"level":i, "size_x":2-i, "size_y":2-i, "size_z":1, "byte_offset":offset,
			"encoded_bytes":bytes.size(), "size_matches_block_layout":true,
			"encoded_sha1":NBNativeTextureBuilder.hash_bytes(bytes, HashingContext.HASH_SHA1),
			"encoded_sha256":NBNativeTextureBuilder.hash_bytes(bytes, HashingContext.HASH_SHA256)})
	var props := {"srgb":false, "normalize_normals":false, "flip_green_channel":false, "use_new_mip_filter":false,
		"compression_settings":"TC_Default", "mip_gen_settings":"TMGS_FromTextureGroup"}
	descriptor = {"object_path":SOURCE, "package_sha256":package, "class":"Texture2D", "status":"exported",
		"file":raw_path, "sha256":package, "package_unchanged":true, "package_hash_phase":"before_and_after_readonly_texture_export"}
	descriptor.merge(props)
	sample = {"schema_version":2, "producer":PRODUCER, "status":"exported", "object_path":SOURCE,
		"byte_encoding":"raw_mip_stream_v1", "encoded_file":raw_path, "encoded_bytes":raw.size(),
		"expected_encoded_bytes":raw.size(), "encoded_sha256":package, "source_packages_saved":false,
		"source_package_unchanged":true, "source_package_sha256":package, "source_package_sha256_before":package,
		"source_package_sha256_after":package, "pixel_format":"PF_R8G8B8A8", "rhi":"D3D12", "capture_evidence":[],
		"block_size_x":1, "block_size_y":1, "block_size_z":1, "block_bytes":4, "mips":levels,
		"force_rebuild_invoked":true, "requested_mip_count":2, "available_mip_count":2, "previously_loaded_mips":1,
		"unchanged_mips_after_recovery":1, "before_recovery_mip_sha1":["", levels[1].encoded_sha1]}
	sample.merge(props)
	verify({}, true, "Verified missing top level")
	verify({"schema_version":1}, false, "Schema 1 cannot represent recovery")
	verify({"schema_version":1, "force_rebuild_invoked":false}, true, "Legacy read-only payload")
	verify({"before_recovery_mip_sha1":["", ""]}, false, "No original level")
	verify({"before_recovery_mip_sha1":[levels[0].encoded_sha1, levels[1].encoded_sha1]}, false, "No missing level")
	verify({"before_recovery_mip_sha1":["", "a".repeat(40)]}, false, "Changed level")
	verify({"source_package_sha256_after":"0".repeat(64)}, false, "Changed source package")
	verify({"unchanged_mips_after_recovery":0}, false, "Inconsistent recovery counts")
	verify({}, false, "Detached manifest evidence", true)
	for file in ["pixels.bin", "payload.json", "manifest.json"]:
		DirAccess.remove_absolute(ProjectSettings.globalize_path(folder.path_join(file)))
	DirAccess.remove_absolute(ProjectSettings.globalize_path(folder))
	print("Texture cache recovery | checks %d | failures %d" % [checks, failures])
	quit(1 if failures else 0)
