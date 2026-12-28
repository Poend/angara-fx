@tool
extends RefCounted
## Compact readouts for asset references. Paths and original import descriptors remain editable.

const Studio = preload("res://addons/angara_fx/editor/niagara_theme.gd")

static func needs_expander(value: String) -> bool:
	return value.length() > 36 or value.contains("/") or value.contains("\\") or value.begins_with("{")

static func path_label(value: String) -> Label:
	var label := Label.new()
	label.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	label.text = value
	label.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	label.add_theme_color_override("font_color", Studio.TEXT_SECONDARY)
	Studio.numeric(label, Studio.CAPTION)
	return label

static func _texture_path(raw: String) -> String:
	if not raw.strip_edges().begins_with("{"):
		return ""
	var descriptor := JSON.new()
	if descriptor.parse(raw) == OK and descriptor.data is Dictionary:
		var path := str(descriptor.data.get("Texture", ""))
		if path.contains("'"):
			path = path.get_slice("'", 1)
		return path
	return ""

static func _preview(workspace: Control, name: String) -> Texture2D:
	# Only use a matching local asset already loaded by the document.
	var root := str(workspace.document_path).get_base_dir()
	if root.begins_with("res://") and name.is_valid_filename():
		var path := root.path_join("textures").path_join(name + ".tres")
		if ResourceLoader.has_cached(path):
			return ResourceLoader.load(path) as Texture2D
	return null

static func add_text_field(right: HBoxContainer, extra: VBoxContainer, raw: String, workspace: Control, edit: Callable) -> void:
	var texture_path := _texture_path(raw)
	var is_texture := not texture_path.is_empty()
	var button := Button.new()
	button.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	button.alignment = HORIZONTAL_ALIGNMENT_LEFT
	button.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	button.toggle_mode = true
	button.accessibility_name = "Show or edit the full source value"
	button.icon = Studio.icon("texture" if is_texture else "link", Studio.SELECT_ACCENT)
	if is_texture:
		var asset_name := texture_path.get_file().get_slice(".", 0)
		# Let an identifier wrap between tokens. Keep the source path verbatim below.
		button.text = asset_name.replace("_", "_\u200b")
		var preview := _preview(workspace, asset_name)
		if preview != null:
			button.icon = preview
			button.add_theme_constant_override("icon_max_width", 36)
	elif raw.begins_with("{") or raw.begins_with("["):
		button.text = "Source data"
	else:
		button.text = raw.replace("\\", "/").get_file() if raw.contains("/") or raw.contains("\\") else "Edit value"
		if button.text.is_empty():
			button.text = "Edit path"
	right.add_child(button)
	button.toggled.connect(func(expanded: bool): extra.visible = expanded)
	if is_texture:
		extra.add_child(path_label(texture_path))
	var value := TextEdit.new()
	value.text = raw
	value.custom_minimum_size.y = 104
	value.wrap_mode = TextEdit.LINE_WRAPPING_BOUNDARY
	value.accessibility_name = "Source value"
	Studio.numeric(value, Studio.CAPTION)
	extra.add_child(value)
	var actions := HBoxContainer.new()
	actions.alignment = BoxContainer.ALIGNMENT_END
	extra.add_child(actions)
	var revert := Button.new()
	revert.text = "Revert"
	revert.pressed.connect(func(): value.text = raw)
	actions.add_child(revert)
	var apply := Button.new()
	apply.text = "Apply"
	Studio.apply_primary(apply, 10, 4)
	apply.pressed.connect(func(): edit.call(value.text))
	actions.add_child(apply)

static func style_assignment(block: Control, title: String, resource: Resource, label_text: String, mesh := false) -> void:
	var title_label: Label = block.get_node("Header/Title" if mesh else "Title")
	title_label.text = title
	Studio.heading(title_label, Studio.BODY)
	var label: Label = block.get_node("Resource")
	label.text = label_text if resource != null else "Unassigned"
	label.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	label.clip_text = false
	label.add_theme_color_override("font_color", Studio.TEXT_PRIMARY if resource != null else Studio.TEXT_MUTED)
	label.add_theme_stylebox_override("normal", Studio.flat_box(Studio.BG_RECESSED, 5, 0, Color.TRANSPARENT, 8, 6))
	var choose: Button = block.get_node("Actions/Choose")
	choose.text = "Choose mesh…" if mesh else "Choose material…"
	choose.icon = Studio.icon("mesh" if mesh else "texture", Studio.CAT_RENDER)
	choose.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	var clear: Button = block.get_node("Actions/Clear")
	clear.disabled = resource == null
	clear.accessibility_name = "Clear " + title.to_lower()
	Studio.apply_ghost_button(clear)
	if not mesh and resource != null and not resource.resource_path.is_empty():
		var path := path_label(resource.resource_path)
		block.add_child(path)
		block.move_child(path, label.get_index() + 1)
		path.hide()
		var details := Button.new()
		details.icon = Studio.icon("link", Studio.TEXT_SECONDARY)
		details.toggle_mode = true
		details.accessibility_name = "Show the full material path"
		Studio.apply_ghost_button(details, Studio.BG_HOVER, 5, 5)
		block.get_node("Actions").add_child(details)
		details.toggled.connect(func(expanded: bool): path.visible = expanded)
