@tool
extends Resource
## Shared storage for documents whose large authored dictionaries may live in an
## external source payload resource. See docs/source_payload_contract.md.
##
## A document reads a field from, in order: an explicit change, the payload,
## its own inline value. Anything unreadable gives an empty Dictionary and a
## diagnosable push_error naming the document and the field.

const PAYLOAD_SCRIPT := "res://addons/angara_fx/document/source_payload.gd"

var _source_values: Dictionary = {}
var _pending_changes: Dictionary = {}
## field -> reason, for payload fields that could not be decoded.
var _broken_fields: Dictionary = {}

@export_storage var source_payload: Resource:
	set(value):
		source_payload = value
		_broken_fields.clear()
		if value != null and _is_payload(value):
			for field: Variant in (value.get("fields") as Dictionary):
				_source_values.erase(StringName(field))
			_apply_source_changes()

## Serialize only edits to the immutable imported defaults. This also records
## clearing a dictionary or changing it in place without a setter call.
@export_storage var source_changes: Dictionary:
	get:
		var changes := {}
		if source_payload != null and _is_payload(source_payload):
			var fields: Dictionary = source_payload.get("fields")
			for field: StringName in _source_values:
				if _broken_fields.has(field):
					continue
				var key: Variant = _payload_key(fields, field)
				if key != null and typeof(fields[key]) == TYPE_PACKED_BYTE_ARRAY \
						and var_to_bytes(_source_values[field]) != fields[key]:
					changes[field] = _source_values[field]
		return changes
	set(value):
		_pending_changes = value
		_apply_source_changes()

func attach_source_payload(payload: Resource) -> void:
	# Preserve live Dictionary references held by the authoring UI and undo history.
	var live_values := _source_values.duplicate()
	source_payload = payload
	_source_values.merge(live_values, true)

## Problems that make the external payload unusable. Empty means healthy.
## Call before saving or reimporting a document.
func source_problems() -> PackedStringArray:
	var problems := PackedStringArray()
	if source_payload == null:
		for dependency: String in (ResourceLoader.get_dependencies(resource_path) if not resource_path.is_empty() else PackedStringArray()):
			var path := dependency.get_slice("::", 2) if dependency.count("::") >= 2 else dependency
			if path.contains("source_payloads/") and not FileAccess.file_exists(path):
				problems.append("%s: source payload file is missing: %s" % [_label(), path])
		return problems
	if not _is_payload(source_payload):
		problems.append("%s: source_payload is not an Angara source payload (script %s)" % [_label(), _script_path(source_payload)])
		return problems
	var payload_path := source_payload.resource_path
	if not payload_path.is_empty() and not FileAccess.file_exists(payload_path):
		problems.append("%s: source payload file is missing: %s" % [_label(), payload_path])
	var fields: Dictionary = source_payload.get("fields")
	for field: Variant in fields:
		var reason := _decode_problem(fields[field])
		if not reason.is_empty():
			problems.append("%s: field '%s': %s" % [_label(), field, reason])
	return problems

## push_error for every problem; returns true when the document is healthy.
func validate_source() -> bool:
	var problems := source_problems()
	for problem in problems:
		push_error("Angara FX: " + problem)
	return problems.is_empty()

func _apply_source_changes() -> void:
	if source_payload != null and not _pending_changes.is_empty():
		for field: Variant in _pending_changes:
			_broken_fields.erase(StringName(field))
		_source_values.merge(_pending_changes, true)
		_pending_changes = {}

func _source_field(field: StringName) -> Dictionary:
	if not _source_values.has(field):
		_source_values[field] = _decode_field(field)
	return _source_values[field]

func _set_source_field(field: StringName, value: Dictionary) -> void:
	_broken_fields.erase(field)
	_source_values[field] = value

func _decode_field(field: StringName) -> Dictionary:
	if source_payload == null:
		return {}
	if not _is_payload(source_payload):
		_fail(field, "source_payload is not an Angara source payload (script %s)" % _script_path(source_payload))
		return {}
	var fields: Dictionary = source_payload.get("fields")
	var key: Variant = _payload_key(fields, field)
	if key == null:
		return {}
	var reason := _decode_problem(fields[key])
	if not reason.is_empty():
		_fail(field, reason)
		return {}
	return bytes_to_var(fields[key])

func _fail(field: StringName, reason: String) -> void:
	_broken_fields[field] = reason
	push_error("Angara FX: %s: field '%s': %s" % [_label(), field, reason])

static func _decode_problem(raw: Variant) -> String:
	if typeof(raw) != TYPE_PACKED_BYTE_ARRAY:
		return "payload value is %s, expected PackedByteArray" % type_string(typeof(raw))
	if (raw as PackedByteArray).is_empty():
		return "payload value is empty"
	var decoded: Variant = bytes_to_var(raw)
	if typeof(decoded) != TYPE_DICTIONARY:
		return "payload bytes do not decode to a Dictionary"
	return ""

static func _payload_key(fields: Dictionary, field: StringName) -> Variant:
	if fields.has(field):
		return field
	if fields.has(String(field)):
		return String(field)
	return null

## Accepts the canonical script and any script inheriting it (the legacy one).
static func _is_payload(resource: Resource) -> bool:
	var script: Script = resource.get_script()
	while script != null:
		if script.resource_path == PAYLOAD_SCRIPT:
			return true
		script = script.get_base_script()
	return false

static func _script_path(resource: Resource) -> String:
	var script: Script = resource.get_script()
	return script.resource_path if script != null else "none"

func _label() -> String:
	return resource_path if not resource_path.is_empty() else "<unsaved document>"

func _validate_property(property: Dictionary) -> void:
	if source_payload != null and _is_payload(source_payload) \
			and _payload_key(source_payload.get("fields"), StringName(property.name)) != null:
		property.usage = int(property.usage) & ~PROPERTY_USAGE_STORAGE
