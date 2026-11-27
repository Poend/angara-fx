extends SceneTree
## Reproducible control examples for docs/source_payload_contract.md.
## Run: godot --headless --path <A> --script res://docs/source_payload_contract_examples.gd
## Prints the logical id (sha256 of var_to_bytes(fields) in canonical order) per example.

const FIELD_ORDER: Array[StringName] = [
	&"source_snapshot", &"source_renderer_order", &"source_execution", &"source_baseline",
]

static func control_fields() -> Dictionary:
	# Insertion order is the canonical order of writing.
	return {
		&"source_snapshot": var_to_bytes({"rev": 1, "name": "ctrl", "values": [1, 2.5, "x"]}),
		&"source_renderer_order": var_to_bytes({"order": ["a", "b"]}),
		&"source_execution": var_to_bytes({}),
		&"source_baseline": var_to_bytes({"k": {"nested": true}}),
	}

static func logical_id(fields: Dictionary) -> String:
	return _sha(var_to_bytes(fields))

static func _sha(bytes: PackedByteArray) -> String:
	var ctx := HashingContext.new()
	ctx.start(HashingContext.HASH_SHA256)
	ctx.update(bytes)
	return ctx.finish().hex_encode()

const EXTERNAL_THRESHOLD := 16384

## Size-only fixture: the value of one field is `size` filler bytes.
static func boundary_fields(size: int) -> Dictionary:
	var b := PackedByteArray()
	b.resize(size)
	return {&"source_snapshot": b}

## Strict rule: external only when total encoded bytes of all fields > threshold.
static func needs_external(fields: Dictionary) -> bool:
	var total := 0
	for k in fields:
		total += (fields[k] as PackedByteArray).size()
	return total > EXTERNAL_THRESHOLD

func _init() -> void:
	for n in [16383, 16384, 16385]:
		print("boundary total=", n, " external=", needs_external(boundary_fields(n)))
	var fields := control_fields()
	for k in fields:
		print("field ", k, " bytes=", fields[k].size(), " sha256=", _sha(fields[k]))
	print("fields order=", fields.keys())
	print("logical_id=", _sha(var_to_bytes(fields)))
	print("sidecar_name=source_payloads/", _sha(var_to_bytes(fields)), ".res")
	quit()
