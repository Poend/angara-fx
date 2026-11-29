@tool
extends EditorPlugin

const Workspace = preload("res://addons/angara_fx/editor/workspace.tscn")
const SavedEffects = preload("res://addons/angara_fx/runtime/saved_effects.gd")
const PERF_HUD_AUTOLOAD := "AngaraPerfHud"
const PERF_HUD_PATH := "res://addons/angara_fx/runtime/perf_hud.gd"
var workspace: Control

func _ensure_perf_hud_autoload() -> void:
	if not ProjectSettings.has_setting("autoload/" + PERF_HUD_AUTOLOAD):
		add_autoload_singleton(PERF_HUD_AUTOLOAD, PERF_HUD_PATH)
		ProjectSettings.save()

func _enable_plugin() -> void:
	_ensure_perf_hud_autoload()

func _disable_plugin() -> void:
	remove_autoload_singleton(PERF_HUD_AUTOLOAD)
	ProjectSettings.save()

func _enter_tree() -> void:
	_ensure_perf_hud_autoload.call_deferred()
	resource_saved.connect(_resource_saved)
	workspace = Workspace.instantiate()
	EditorInterface.get_editor_main_screen().add_child(workspace)
	workspace.hide()
	workspace.set_editor_mode(true)

func _resource_saved(resource: Resource) -> void:
	var path := SavedEffects.document_path(resource)
	if not path.is_empty():
		var problem := SavedEffects.publish(resource, path)
		if not problem.is_empty():
			push_warning("Angara FX: %s: %s" % [path, problem])

func _exit_tree() -> void:
	resource_saved.disconnect(_resource_saved)
	if is_instance_valid(workspace):
		if workspace.has_method("dock_back_to_editor"):
			workspace.dock_back_to_editor()
		workspace.preserve_session()
		workspace.queue_free()
	workspace = null

func _has_main_screen() -> bool:
	return true

func _get_plugin_name() -> String:
	return "Angara FX"

func _get_plugin_icon() -> Texture2D:
	return EditorInterface.get_editor_theme().get_icon("GPUParticles3D", "EditorIcons")

func _make_visible(visible: bool) -> void:
	if not is_instance_valid(workspace):
		return
	if workspace.has_method("is_floating_window") and workspace.is_floating_window():
		if visible and workspace.has_method("focus_floating_window"):
			workspace.focus_floating_window()
		return
	workspace.visible = visible

func _handles(object: Object) -> bool:
	return object is Resource and object.get_script() == load("res://addons/angara_fx/document/nb_effect.gd")

func _edit(object: Object) -> void:
	if is_instance_valid(workspace) and _handles(object):
		workspace.request_open_resource(object)

func _save_external_data() -> void:
	if is_instance_valid(workspace):
		workspace.preserve_session()

func _get_unsaved_status(_for_scene: String) -> String:
	if is_instance_valid(workspace):
		var dirty: bool = bool(workspace.has_any_dirty_tab()) if workspace.has_method("has_any_dirty_tab") else bool(workspace.is_dirty())
		if dirty:
			if not workspace.recovery_error.is_empty():
				return "Angara FX has unsaved changes and draft recovery failed. Save the effect to a writable location before closing: " + workspace.recovery_error
			return "Angara FX has unsaved effect changes. Save the effect, or restore its text recovery draft on the next plugin activation."
	return ""
