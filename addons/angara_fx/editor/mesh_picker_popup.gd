@tool
extends PopupPanel
## Fast, cached, searchable project mesh/skeleton dropdown picker for StaticMesh, SkeletalMesh, and MeshRenderer inputs.

signal mesh_selected(path: String)
signal browse_requested

const NiagaraTheme = preload("res://addons/angara_fx/editor/niagara_theme.gd")

const DIRECT_MESH_EXTS := {"mesh": true, "fbx": true, "glb": true, "gltf": true, "obj": true, "dae": true}
const SKIP_DIRS := {
	".godot": true, ".git": true, ".import": true, "addons": true,
	"textures": true, "native_textures": true, "materials": true,
	"plan_dependencies": true, "source_payloads": true, "shaders": true,
}

static var _cached_entries: Array[Dictionary] = []
static var _cache_valid: bool = false

var _search: LineEdit
var _list: ItemList
var _count_label: Label
var _path: Label
var _mode: String = "any" # "any", "static_mesh", "skeletal_mesh"
var _current_path: String = ""
var _filtered: Array[Dictionary] = []

func _ready() -> void:
	disable_3d = true
	msaa_2d = Viewport.MSAA_DISABLED
	msaa_3d = Viewport.MSAA_DISABLED
	screen_space_aa = Viewport.SCREEN_SPACE_AA_DISABLED
	gui_snap_controls_to_pixels = true
	transparent_bg = false
	wrap_controls = false
	theme = NiagaraTheme.build_workspace_theme()
	size = Vector2i(480, 376)
	add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.BG_PANEL, 4, 1, NiagaraTheme.BORDER_NORMAL, 8.0, 8.0))

	var root_box := VBoxContainer.new()
	root_box.name = "Content"
	root_box.add_theme_constant_override("separation", 8)
	add_child(root_box)

	var top_row := HBoxContainer.new()
	top_row.add_theme_constant_override("separation", 4)
	root_box.add_child(top_row)

	_search = LineEdit.new()
	_search.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	_search.placeholder_text = "Search project meshes…"
	_search.clear_button_enabled = true
	_search.text_changed.connect(func(_t: String): _apply_filter())
	_search.text_submitted.connect(func(_t: String): _commit_selected_or_first())
	_search.gui_input.connect(_search_input)
	top_row.add_child(_search)

	var refresh_btn := Button.new()
	refresh_btn.icon = NiagaraTheme.icon("reset", NiagaraTheme.TEXT_PRIMARY, 13)
	refresh_btn.accessibility_name = "Rescan project meshes"
	refresh_btn.pressed.connect(func():
		invalidate_cache()
		_ensure_index()
		_apply_filter()
	)
	top_row.add_child(refresh_btn)

	_list = ItemList.new()
	_list.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	_list.size_flags_vertical = Control.SIZE_EXPAND_FILL
	_list.allow_reselect = true
	_list.same_column_width = false
	_list.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.BG_INPUT, 3, 1, NiagaraTheme.BORDER_SUBTLE, 4.0, 4.0))
	_list.add_theme_color_override("font_color", NiagaraTheme.TEXT_PRIMARY)
	_list.add_theme_color_override("font_selected_color", Color("#eef2f8"))
	_list.add_theme_font_size_override("font_size", NiagaraTheme.BODY)
	_list.add_theme_constant_override("v_separation", 8)
	_list.item_selected.connect(_show_path)
	_list.gui_input.connect(_list_input)
	_list.item_activated.connect(_on_item_chosen)
	_list.item_clicked.connect(func(idx: int, _pos: Vector2, btn: int):
		if btn == MOUSE_BUTTON_LEFT:
			_on_item_chosen(idx)
	)
	root_box.add_child(_list)

	var path_scroll := ScrollContainer.new()
	path_scroll.custom_minimum_size.y = 54
	path_scroll.horizontal_scroll_mode = ScrollContainer.SCROLL_MODE_DISABLED
	root_box.add_child(path_scroll)
	_path = Label.new()
	_path.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	_path.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	_path.custom_minimum_size.y = 36
	_path.add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY)
	NiagaraTheme.numeric(_path, NiagaraTheme.CAPTION)
	path_scroll.add_child(_path)

	var bottom_row := HBoxContainer.new()
	bottom_row.add_theme_constant_override("separation", 6)
	root_box.add_child(bottom_row)

	_count_label = Label.new()
	_count_label.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	_count_label.add_theme_color_override("font_color", NiagaraTheme.TEXT_MUTED)
	_count_label.add_theme_font_size_override("font_size", NiagaraTheme.CAPTION)
	_count_label.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	_count_label.custom_minimum_size.x = 100
	bottom_row.add_child(_count_label)

	var clear_btn := Button.new()
	clear_btn.text = "Clear"
	NiagaraTheme.apply_ghost_button(clear_btn)
	clear_btn.pressed.connect(func():
		hide()
		mesh_selected.emit("")
	)
	bottom_row.add_child(clear_btn)

	var browse_btn := Button.new()
	browse_btn.text = "Browse…"
	browse_btn.icon = NiagaraTheme.icon("open", NiagaraTheme.SELECT_ACCENT)
	browse_btn.pressed.connect(func():
		hide()
		browse_requested.emit()
	)
	bottom_row.add_child(browse_btn)

static func invalidate_cache() -> void:
	_cache_valid = false
	_cached_entries.clear()

static func get_project_meshes() -> Array[Dictionary]:
	if not _cache_valid:
		_scan_project_meshes()
	return _cached_entries

static func _scan_project_meshes() -> void:
	_cached_entries.clear()
	_scan_dir("res://", 0)
	_cached_entries.sort_custom(func(a: Dictionary, b: Dictionary) -> bool:
		return str(a.name).naturalnocasecmp_to(str(b.name)) < 0
	)
	_cache_valid = true

static func _scan_dir(dir_path: String, depth: int) -> void:
	if depth > 10:
		return
	var da := DirAccess.open(dir_path)
	if da == null:
		return
	da.list_dir_begin()
	var entry := da.get_next()
	while not entry.is_empty():
		if entry.begins_with("."):
			entry = da.get_next()
			continue
		var full := (dir_path + entry) if dir_path.ends_with("/") else (dir_path + "/" + entry)
		if da.current_is_dir():
			if not SKIP_DIRS.has(entry):
				_scan_dir(full, depth + 1)
		else:
			var ext := entry.get_extension().to_lower()
			var kind := ""
			if DIRECT_MESH_EXTS.has(ext):
				kind = "skeletal" if _looks_skeletal(full) else "static"
			elif ext == "tres" or ext == "res":
				kind = _classify_resource_mesh(full, ext)
			if not kind.is_empty():
				_cached_entries.append({
					"path": full,
					"name": entry.get_basename(),
					"file": entry,
					"kind": kind,
					"search": (entry + " " + full).to_lower(),
				})
		entry = da.get_next()
	da.list_dir_end()

static func _looks_skeletal(path: String) -> bool:
	var low := path.to_lower()
	return low.contains("skel") or low.contains("skm_") or low.contains("mannequin") or low.contains("character") or low.contains("rig") or low.contains("bone")

static func _classify_resource_mesh(path: String, ext: String) -> String:
	if ext == "tres":
		var f := FileAccess.open(path, FileAccess.READ)
		if f == null:
			return ""
		var head := f.get_buffer(220).get_string_from_utf8()
		f.close()
		if head.contains('type="ArrayMesh"') or head.contains('type="PrimitiveMesh"') or head.contains('type="BoxMesh"') or head.contains('type="SphereMesh"') or head.contains('type="CylinderMesh"') or head.contains('type="CapsuleMesh"') or head.contains('type="PlaneMesh"') or head.contains('type="TorusMesh"') or head.contains('type="PrismMesh"') or head.contains('type="ImmediateMesh"') or head.contains('type="Mesh"'):
			return "skeletal" if _looks_skeletal(path) else "static"
		if head.contains('type="SkeletonProfile"') or head.contains('type="Skin"'):
			return "skeletal"
		return ""
	# Binary .res: only include if path clearly looks like a mesh/skeleton asset
	var low := path.to_lower()
	if low.contains("/meshes/") or low.contains("mesh") or low.contains("skel"):
		return "skeletal" if _looks_skeletal(path) else "static"
	return ""

func _ensure_index() -> void:
	if not _cache_valid:
		_scan_project_meshes()

func open_for(anchor: Control, mode: String, current_path: String) -> void:
	_mode = mode
	_current_path = current_path
	_ensure_index()
	_search.text = ""
	_apply_filter()

	var viewport := anchor.get_viewport()
	var embedded := viewport.gui_embed_subwindows and not force_native
	var rect := Rect2i(anchor.get_global_rect()) if embedded else Rect2i(Vector2i(anchor.get_screen_position()), Vector2i(anchor.size))
	var bounds := Rect2i(viewport.get_visible_rect())
	if not embedded:
		bounds = DisplayServer.screen_get_usable_rect(anchor.get_window().current_screen)
	bounds = bounds.grow(-8)
	var extent := Vector2i(mini(maxi(rect.size.x, 480), bounds.size.x), mini(376, bounds.size.y))
	var start := Vector2i(rect.position.x, rect.end.y + 4)
	if start.y + extent.y > bounds.end.y:
		start.y = rect.position.y - extent.y - 4
	start = start.clamp(bounds.position, bounds.end - extent)
	popup(Rect2i(start, extent))
	# A hidden PopupPanel measures wrapped text before the embedded window has a width.
	# Fit it again using the final viewport so the action row can never end up below the list.
	_fit_content.call_deferred()
	_search.grab_focus()

func _fit_content() -> void:
	if visible:
		$Content.position = Vector2(8, 8)
		$Content.size = Vector2(size) - Vector2(16, 16)

func _list_input(event: InputEvent) -> void:
	if event is InputEventMouseMotion:
		_show_path(_list.get_item_at_position(event.position, true))

func _show_path(index: int) -> void:
	if index >= 0 and index < _filtered.size():
		_path.text = get_filtered_path(index)

func _search_input(event: InputEvent) -> void:
	if event is InputEventKey and event.pressed and event.keycode in [KEY_DOWN, KEY_UP] and not _filtered.is_empty():
		var selected := _list.get_selected_items()
		var index := selected[0] if not selected.is_empty() else -1
		index = clampi(index + (1 if event.keycode == KEY_DOWN else -1), 0, _filtered.size() - 1)
		_list.select(index)
		_list.ensure_current_is_visible()
		_show_path(index)
		_search.accept_event()

func set_search_query(query: String) -> void:
	_search.text = query
	_apply_filter()

func get_filtered_count() -> int:
	return _filtered.size()

func get_filtered_path(index: int) -> String:
	if index < 0 or index >= _filtered.size():
		return ""
	return str(_filtered[index].path)

func _apply_filter() -> void:
	_list.clear()
	_filtered.clear()
	var q := _search.text.to_lower().strip_edges()
	var tokens := q.split(" ", false)
	var mesh_icon := NiagaraTheme.icon("mesh", NiagaraTheme.TEXT_SECONDARY, 13)
	var selected_idx := -1

	for item in _cached_entries:
		var hay: String = item.search
		var matched := true
		for tok in tokens:
			if not hay.contains(tok):
				matched = false
				break
		if not matched:
			continue
		_filtered.append(item)
		var idx := _list.add_item(str(item.file), mesh_icon)
		_list.set_item_tooltip_enabled(idx, false)
		if str(item.path) == _current_path:
			selected_idx = idx

	_path.text = "No matching meshes. Try a different search or browse the project." if _filtered.is_empty() else get_filtered_path(maxi(0, selected_idx))
	if selected_idx >= 0:
		_list.select(selected_idx)
		_list.ensure_current_is_visible()
	var mode_tag := "Skeletal / Mesh" if _mode == "skeletal_mesh" else ("Static / Mesh" if _mode == "static_mesh" else "Meshes")
	_count_label.text = "%d of %d %s" % [_filtered.size(), _cached_entries.size(), mode_tag]

func _commit_selected_or_first() -> void:
	var sel := _list.get_selected_items()
	if not sel.is_empty():
		_on_item_chosen(sel[0])
	elif not _filtered.is_empty():
		_on_item_chosen(0)

func _on_item_chosen(index: int) -> void:
	if index < 0 or index >= _filtered.size():
		return
	var path := str(_filtered[index].path)
	hide()
	mesh_selected.emit(path)
