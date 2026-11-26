@tool
class_name NiagaraParameterCollection
extends Resource
## Shared global parameter collection (like UE5 NiagaraParameterCollection).
## Assign this Resource to any number of AngaraEffect3D nodes via `parameter_collections`;
## calling `set_parameter()` updates every subscribed effect live with zero recompilation.

signal parameter_changed(param_name: String, value: Variant)

@export var parameters: Dictionary = {}

func _normalize_name(raw_name: String) -> String:
	var n := raw_name.strip_edges()
	if n.is_empty():
		return ""
	return n if n.begins_with("User.") else ("User." + n)

func set_parameter(param_name: String, value: Variant) -> void:
	var key := _normalize_name(param_name)
	if key.is_empty():
		return
	parameters[key] = value
	parameter_changed.emit(key, value)

func get_parameter(param_name: String, fallback: Variant = null) -> Variant:
	var key := _normalize_name(param_name)
	return parameters.get(key, fallback)

func has_parameter(param_name: String) -> bool:
	var key := _normalize_name(param_name)
	return parameters.has(key)

func erase_parameter(param_name: String) -> void:
	var key := _normalize_name(param_name)
	if parameters.erase(key):
		parameter_changed.emit(key, null)

func apply_to_player(player: Node) -> void:
	if not is_instance_valid(player):
		return
	for k in parameters:
		var key := _normalize_name(str(k))
		if not key.is_empty():
			player.set_user_parameter_live(key, parameters[k])
