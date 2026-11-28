@tool
extends RefCounted
## Lossless emitter clipboard supporting copy/paste within a system and across open system tabs.

const DocumentCopy = preload("res://addons/angara_fx/document/document_copy.gd")
const Emitter = preload("res://addons/angara_fx/document/nb_emitter.gd")

const MARKER_PREFIX := "angara_fx.emitter/1:"

static var _stored_emitters: Array[Resource] = []
static var _stored_marker: String = ""

static func copy_emitters(emitters: Array[Resource]) -> bool:
	var copies: Array[Resource] = []
	for em in emitters:
		if em != null and em.get_script() == Emitter:
			copies.append(DocumentCopy.copy(em, true))
	if copies.is_empty():
		return false
	_stored_emitters = copies
	var names := PackedStringArray()
	for em in copies:
		names.append(str(em.display_name))
	_stored_marker = MARKER_PREFIX + ",".join(names)
	if DisplayServer.has_feature(DisplayServer.FEATURE_CLIPBOARD):
		DisplayServer.clipboard_set(_stored_marker)
	return true

static func has_emitters() -> bool:
	return not _stored_emitters.is_empty()

static func is_active_clipboard() -> bool:
	if _stored_emitters.is_empty():
		return false
	if DisplayServer.has_feature(DisplayServer.FEATURE_CLIPBOARD):
		var clip := DisplayServer.clipboard_get()
		if not clip.is_empty() and not clip.begins_with(MARKER_PREFIX):
			return false
	return true

static func paste_copies() -> Array[Resource]:
	var result: Array[Resource] = []
	for em in _stored_emitters:
		if em != null:
			result.append(DocumentCopy.copy(em, true))
	return result

static func clear() -> void:
	_stored_emitters.clear()
	_stored_marker = ""
