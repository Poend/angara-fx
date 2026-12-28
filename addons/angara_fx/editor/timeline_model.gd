@tool
extends RefCounted

const Compiler = preload("res://addons/angara_fx/compiler/effect_compiler.gd")

static func build(effect: Resource) -> Array[Dictionary]:
	var rows: Array[Dictionary] = NBNativeEditorOperations.timeline(effect, Compiler.NATIVE_DEPENDENCIES, Compiler.NATIVE_CONTRACTS)
	for row in rows:
		# The compiler may supply a preview default. The editable grip represents the
		# same authored LoopDuration value as the inspector and duration SpinBox.
		var value: Variant = row.state.get_input("LoopDuration", row.duration) if row.state != null else row.duration
		if row.known and row.editable and (value is float or value is int) and is_finite(value) and value > 0.0:
			row["authored_duration"] = float(value)
	return rows
