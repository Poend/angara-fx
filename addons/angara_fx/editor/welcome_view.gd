@tool
extends CenterContainer
## The editor's first page. Import is offered only when a bridge is attached.

signal create_requested
signal open_requested
signal import_requested

const Studio = preload("res://addons/angara_fx/editor/niagara_theme.gd")

var _import_action: Button
var _card: PanelContainer

func _ready() -> void:
	_card = PanelContainer.new()
	_card.name = "StartCard"
	var surface := Studio.flat_box(Studio.BG_PANEL, 6, 1, Studio.BORDER_NORMAL, 24, 24)
	surface.shadow_color = Color(0, 0, 0, 0.22)
	surface.shadow_size = 16
	surface.shadow_offset = Vector2(0, 6)
	_card.add_theme_stylebox_override("panel", surface)
	add_child(_card)

	var column := VBoxContainer.new()
	column.add_theme_constant_override("separation", 8)
	_card.add_child(column)

	var title := Label.new()
	title.text = "Welcome to Angara FX"
	Studio.heading(title, 24)
	column.add_child(title)
	var lead := Label.new()
	lead.text = "Choose a starting point for your particle system."
	lead.add_theme_color_override("font_color", Studio.TEXT_SECONDARY)
	column.add_child(lead)
	var space := Control.new()
	space.custom_minimum_size.y = 8
	column.add_child(space)
	_action(column, "Create", "new", "Create New Effect", "Start with an empty system and add emitters.", create_requested)
	_action(column, "Open", "open", "Open Existing Effect", "Continue editing an Angara FX resource (.tres).", open_requested)
	_import_action = _action(column, "Import", "import", "Import from Unreal Niagara", "Choose a Niagara asset, bundle, import plan or DFS file.", import_requested)
	_import_action.hide()
	resized.connect(_resize_card)
	_resize_card()

func set_import_available(available: bool) -> void:
	_import_action.visible = available

func _resize_card() -> void:
	_card.custom_minimum_size.x = clampf(size.x - 32, 320, 512)
	queue_redraw()

func _action(parent: Control, key: String, glyph: String, title: String, detail: String, request: Signal) -> Button:
	var button := Button.new()
	button.name = key
	button.accessibility_name = title
	button.accessibility_description = detail
	button.mouse_default_cursor_shape = Control.CURSOR_POINTING_HAND
	button.pressed.connect(request.emit)
	Studio.apply_pill_button(button, Studio.BG_HEADER, Studio.BORDER_SUBTLE)
	parent.add_child(button)

	var line := HBoxContainer.new()
	line.set_anchors_and_offsets_preset(Control.PRESET_FULL_RECT)
	line.offset_left = 16
	line.offset_right = -16
	line.add_theme_constant_override("separation", 14)
	line.mouse_filter = Control.MOUSE_FILTER_IGNORE
	button.add_child(line)
	var mark := TextureRect.new()
	mark.texture = Studio.icon(glyph, Studio.SELECT_ACCENT, 22)
	mark.stretch_mode = TextureRect.STRETCH_KEEP_CENTERED
	mark.mouse_filter = Control.MOUSE_FILTER_IGNORE
	line.add_child(mark)
	var copy := VBoxContainer.new()
	copy.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	copy.alignment = BoxContainer.ALIGNMENT_CENTER
	copy.add_theme_constant_override("separation", 3)
	copy.mouse_filter = Control.MOUSE_FILTER_IGNORE
	line.add_child(copy)
	var caption := Label.new()
	caption.text = title
	caption.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	Studio.heading(caption)
	copy.add_child(caption)
	var explanation := Label.new()
	explanation.text = detail
	explanation.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	explanation.add_theme_color_override("font_color", Studio.TEXT_SECONDARY)
	explanation.add_theme_font_size_override("font_size", Studio.CAPTION)
	copy.add_child(explanation)
	var arrow := TextureRect.new()
	arrow.texture = Studio.icon("chevron_right", Studio.TEXT_MUTED, 16)
	arrow.stretch_mode = TextureRect.STRETCH_KEEP_CENTERED
	arrow.mouse_filter = Control.MOUSE_FILTER_IGNORE
	line.add_child(arrow)
	line.minimum_size_changed.connect(func():
		button.custom_minimum_size.y = maxf(72, line.get_combined_minimum_size().y + 20)
	)
	button.custom_minimum_size.y = 72
	return button

func _draw() -> void:
	draw_rect(Rect2(Vector2.ZERO, size), Studio.BG_CANVAS)
	# A deterministic spray of particles, painted only when the page resizes.
	var rng := RandomNumberGenerator.new()
	rng.seed = 6389
	var height := minf(size.y, 900.0)
	for i in range(760):
		var t := rng.randf()
		var x := t * size.x
		var spread := 0.026 + absf(t - 0.5) * 0.17
		var y := size.y * 0.5 + height * (0.21 * sin(t * TAU + 0.2) + rng.randfn(0, spread))
		var alpha := rng.randf_range(0.05, 0.46)
		var color := Studio.SELECT_ACCENT.lerp(Studio.CAT_PARTICLE, t)
		color.a = alpha
		var radius := rng.randf_range(0.45, 1.9)
		if i % 19 == 0:
			draw_circle(Vector2(x, y), radius * 4.5, Color(color, alpha * 0.16), true, -1, true)
			radius *= 1.7
		draw_circle(Vector2(x, y), radius, color, true, -1, true)
