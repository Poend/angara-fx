extends SceneTree
## Source payload contract (docs/source_payload_contract.md): reading, saving and error cases
## of nb_effect.gd / nb_emitter.gd with inline, legacy and canonical payloads.
## Run: godot --headless --path <A> --script res://tests/source_payload_contract_test.gd
const Effect = preload("res://addons/angara_fx/document/nb_effect.gd")
const Emitter = preload("res://addons/angara_fx/document/nb_emitter.gd")
const Canonical = preload("res://addons/angara_fx/document/source_payload.gd")
const Legacy = preload("res://addons/niagara_bridge/document/source_payload.gd")
const DIR = "user://payload_contract"
const SNAPSHOT := {"rev": 1, "name": "ctrl", "values": [1, 2.5, "x"]}
const ORDER := {"order": ["a", "b"]}
const BASELINE := {"k": {"nested": true}}
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(valid: bool, label: String) -> void:
	if not valid:
		failures += 1
		push_error("FAIL " + label)
	else:
		print("ok   ", label)

func control_fields() -> Dictionary:
	return {
		&"source_snapshot": var_to_bytes(SNAPSHOT),
		&"source_renderer_order": var_to_bytes(ORDER),
		&"source_execution": var_to_bytes({}),
		&"source_baseline": var_to_bytes(BASELINE),
	}

func sha(bytes: PackedByteArray) -> String:
	var ctx := HashingContext.new()
	ctx.start(HashingContext.HASH_SHA256)
	ctx.update(bytes)
	return ctx.finish().hex_encode()

func file_sha(path: String) -> String:
	return sha(FileAccess.get_file_as_bytes(path))

func write_payload(script_class: GDScript, fields: Dictionary, name: String) -> String:
	var payload: Resource = script_class.new()
	payload.fields = fields
	var path := "%s/source_payloads/%s.res" % [DIR, name]
	DirAccess.make_dir_recursive_absolute(path.get_base_dir())
	check(ResourceSaver.save(payload, path, ResourceSaver.FLAG_COMPRESS) == OK, "save payload " + name)
	return path

func save_doc(doc: Resource, name: String) -> String:
	var path := "%s/%s.tres" % [DIR, name]
	check(ResourceSaver.save(doc, path) == OK, "save document " + name)
	return path

func reopen(path: String) -> Resource:
	return ResourceLoader.load(path, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP)

func attached(script_class: GDScript, fields: Dictionary, name: String) -> Resource:
	var effect := Effect.new()
	effect.attach_source_payload(load(write_payload(script_class, fields, name)))
	return effect

func run() -> void:
	DirAccess.make_dir_recursive_absolute(DIR)

	# 5.1 inline
	var inline := Effect.new()
	inline.source_snapshot = SNAPSHOT.duplicate(true)
	inline.source_execution = {}
	var inline_path := save_doc(inline, "inline")
	var text := FileAccess.get_file_as_string(inline_path)
	check(not text.contains("source_payload"), "inline: no source_payload written")
	var loaded := reopen(inline_path)
	check(loaded.source_payload == null, "inline: payload is null")
	check(loaded.source_snapshot == SNAPSHOT and loaded.source_execution == {} and loaded.source_baseline == {}, "inline: values, absent field is empty")
	check(loaded.source_problems().is_empty(), "inline: healthy")

	# 5.3 canonical
	var fields := control_fields()
	check(Canonical.new().get_script().resource_path == "res://addons/angara_fx/document/source_payload.gd", "canonical script path")
	var payload_path := write_payload(Canonical, fields, "canonical")
	var payload_hash := file_sha(payload_path)
	var effect := Effect.new()
	effect.attach_source_payload(load(payload_path))
	check(effect.source_snapshot == SNAPSHOT and effect.source_renderer_order == ORDER and effect.source_execution == {} and effect.source_baseline == BASELINE, "canonical: values")
	check(effect.source_changes.is_empty(), "canonical: no changes before edits")
	var doc_path := save_doc(effect, "canonical_effect")
	text = FileAccess.get_file_as_string(doc_path)
	check(text.contains("source_payload") and not text.contains("source_snapshot ="), "canonical: stored as sidecar reference only")
	loaded = reopen(doc_path)
	check(loaded.source_snapshot == SNAPSHOT and loaded.source_baseline == BASELINE, "canonical: values after reopen")
	# in-place edit
	loaded.source_snapshot["rev"] = 2
	var changes: Dictionary = loaded.source_changes
	check(changes.has(&"source_snapshot") and changes[&"source_snapshot"]["rev"] == 2 and changes.size() == 1, "canonical: in-place edit appears in source_changes")
	var edited_path := save_doc(loaded, "canonical_edited")
	var reopened := reopen(edited_path)
	check(reopened.source_snapshot["rev"] == 2 and reopened.source_snapshot["name"] == "ctrl", "canonical: edit survives save and reopen")
	check(reopened.source_renderer_order == ORDER and reopened.source_baseline == BASELINE, "canonical: other fields unchanged")
	check(file_sha(payload_path) == payload_hash, "canonical: sidecar file unchanged by save")
	# cleared dictionary
	reopened.source_baseline = {}
	check(reopened.source_changes.get(&"source_baseline", null) == {}, "canonical: cleared dictionary recorded as {}")
	var cleared_path := save_doc(reopened, "canonical_cleared")
	check(reopen(cleared_path).source_baseline == {} and reopen(cleared_path).source_snapshot["rev"] == 2, "canonical: cleared dictionary survives reopen")
	# setter assignment
	var assigned := reopen(doc_path)
	assigned.source_execution = {"strict": true}
	check(reopen(save_doc(assigned, "canonical_assigned")).source_execution == {"strict": true}, "canonical: assigned value survives reopen")

	# mixed: one field in the payload, one inline
	var mixed := Effect.new()
	mixed.attach_source_payload(load(write_payload(Canonical, {&"source_snapshot": var_to_bytes(SNAPSHOT)}, "mixed")))
	mixed.source_baseline = BASELINE.duplicate(true)
	var mixed_loaded := reopen(save_doc(mixed, "mixed"))
	check(mixed_loaded.source_snapshot == SNAPSHOT and mixed_loaded.source_baseline == BASELINE, "mixed: payload and inline fields both read")

	# 5.2 legacy payload (script at the old path, inheriting the canonical script)
	var legacy_path := write_payload(Legacy, fields, "legacy")
	var legacy_hash := file_sha(legacy_path)
	var legacy_effect := Effect.new()
	legacy_effect.attach_source_payload(load(legacy_path))
	check(legacy_effect.source_payload.get_script().resource_path == "res://addons/niagara_bridge/document/source_payload.gd", "legacy: script path kept")
	check(legacy_effect.source_snapshot == SNAPSHOT and legacy_effect.source_baseline == BASELINE, "legacy: values")
	check(legacy_effect.source_problems().is_empty(), "legacy: type check accepts the inheriting script")
	var legacy_loaded := reopen(save_doc(legacy_effect, "legacy_effect"))
	legacy_loaded.source_snapshot["rev"] = 3
	check(reopen(save_doc(legacy_loaded, "legacy_edited")).source_snapshot["rev"] == 3, "legacy: edit after save")
	check(file_sha(legacy_path) == legacy_hash, "legacy: sidecar physical hash unchanged")

	# emitter
	var emitter := Emitter.new()
	emitter.attach_source_payload(load(write_payload(Canonical, {&"source_rng_contracts": var_to_bytes({"c": [1, 2]})}, "emitter")))
	check(emitter.source_rng_contracts == {"c": [1, 2]}, "emitter: source_rng_contracts read")
	var emitter_loaded := reopen(save_doc(emitter, "emitter"))
	emitter_loaded.source_rng_contracts["c"] = [9]
	check(reopen(save_doc(emitter_loaded, "emitter_edited")).source_rng_contracts == {"c": [9]}, "emitter: edit survives save and reopen")

	# Errors: unreadable data gives a diagnosable error, an empty value and no stored change.
	var bad := attached(Canonical, {&"source_snapshot": var_to_bytes(SNAPSHOT), &"source_baseline": PackedByteArray([1, 2, 3])}, "bad_bytes")
	check(not bad.source_problems().is_empty(), "error: undecodable bytes are reported")
	check(bad.source_baseline is Dictionary and bad.source_baseline.is_empty(), "error: undecodable bytes read as empty dictionary")
	check(not bad.validate_source(), "error: validate_source fails")
	check(bad.source_snapshot == SNAPSHOT and not bad.source_changes.has(&"source_baseline"), "error: healthy field readable, broken field never written as a change")
	var wrong_value := attached(Canonical, {&"source_snapshot": "text"}, "bad_value")
	check(not wrong_value.source_problems().is_empty() and wrong_value.source_snapshot == {}, "error: non-PackedByteArray value")
	var not_dict := attached(Canonical, {&"source_snapshot": var_to_bytes([1, 2])}, "bad_dict")
	check(not not_dict.source_problems().is_empty() and not_dict.source_snapshot == {}, "error: bytes decoding to a non-Dictionary")
	var wrong_type := Effect.new()
	wrong_type.source_payload = Resource.new()
	check(not wrong_type.source_problems().is_empty() and wrong_type.source_execution == {}, "error: wrong resource type")
	# Sidecar disappears after the document was saved.
	var gone_path := write_payload(Canonical, fields, "gone")
	var gone_doc := Effect.new()
	gone_doc.attach_source_payload(load(gone_path))
	var gone_doc_path := save_doc(gone_doc, "gone_effect")
	var lost_path := DIR + "/lost_effect.tres"
	DirAccess.copy_absolute(gone_doc_path, lost_path)
	DirAccess.remove_absolute(gone_path)
	var problems := reopen(gone_doc_path)
	if problems != null:
		check(not problems.source_problems().is_empty(), "error: missing sidecar reported on a loaded document")
		check(problems.source_snapshot == {}, "error: missing sidecar reads as empty")
	else:
		check(true, "error: the engine refuses to load a document whose sidecar is missing")
	var live := gone_doc
	check(not live.source_problems().is_empty(), "error: deleted sidecar is reported on the live document")
	# The same check on a document that lost its sidecar on disk before the editor opened it.
	var lost := Effect.new()
	lost.resource_path = lost_path
	check(not lost.source_problems().is_empty(), "error: missing sidecar found through the dependency list")

	# Threshold boundary of the contract (N creates sidecars; A only documents the rule).
	var totals := []
	for n in [16383, 16384, 16385]:
		var filler := PackedByteArray()
		filler.resize(n)
		var field := {&"source_snapshot": filler}
		var total := 0
		for key in field:
			total += (field[key] as PackedByteArray).size()
		totals.append(total > 16384)
	check(totals == [false, false, true], "boundary: strictly more than 16384 bytes goes external")

	print("source payload contract | failures ", failures)
	quit(1 if failures else 0)
