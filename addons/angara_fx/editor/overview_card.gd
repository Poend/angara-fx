@tool
extends PanelContainer
## A fixed header keeps selection, preview and authoring actions in reach while the stack scrolls.

const Studio = preload("res://addons/angara_fx/editor/niagara_theme.gd")
@onready var header: HBoxContainer = $Content/HeaderPanel/Header
@onready var body: ScrollContainer = $Content/Body
@onready var inner: VBoxContainer = $Content/Body/Inner
@onready var quick: HBoxContainer = get_node_or_null("Content/QuickBar")

var _selected: Control

func _ready() -> void:
	# The scroll range is recalculated after the split and title finish wrapping.
	body.get_v_scroll_bar().changed.connect(_restore_row, CONNECT_DEFERRED)
	body.resized.connect(_restore_row, CONNECT_DEFERRED)
	body.visibility_changed.connect(_restore_row, CONNECT_DEFERRED)
	inner.resized.connect(_restore_row, CONNECT_DEFERRED)
	body.add_theme_stylebox_override("panel", Studio.flat_box(Color.TRANSPARENT, 0, 0, Color.TRANSPARENT, 6, 0))
	var title: Button = header.get_node("Title")
	Studio.heading(title, 14)
	Studio.apply_ghost_button(title, Studio.BG_HOVER, 2, 3)
	title.flat = false
	for action in header.get_children():
		if action is Button and action != title:
			action.size_flags_vertical = SIZE_SHRINK_CENTER
			Studio.apply_ghost_button(action, Studio.BG_HOVER, 3, 3)
	if quick != null:
		quick.get_node("Properties").icon = Studio.icon("sliders", Studio.TEXT_SECONDARY)
		var count: Label = quick.get_node("CountLabel")
		count.accessibility_name = "Live particle count"
		count.add_theme_color_override("font_color", Studio.TEXT_SECONDARY)
		Studio.numeric(count, Studio.CAPTION)
		for action in quick.get_children():
			if action is Button:
				action.add_theme_font_size_override("font_size", Studio.CAPTION)
				Studio.apply_ghost_button(action, Studio.BG_HOVER, 6, 3)

func configure_fold(key: String, state: Dictionary, filtering: bool) -> void:
	var button: Button = header.get_node("CollapseCard")
	var toggle := func():
		state[key] = body.visible
		_set_folded(state[key])
	button.pressed.connect(toggle)
	_set_folded(not filtering and state.get(key, false))

func _set_folded(folded: bool) -> void:
	body.visible = not folded
	if quick != null:
		quick.visible = not folded
	header.get_node("CollapseCard").icon = Studio.icon("chevron_right" if folded else "chevron_down", Studio.TEXT_SECONDARY, 14)
	reset_size()

func set_preview_state(muted: bool, isolated: bool, hidden: bool) -> void:
	if quick == null:
		return
	var mute: Button = quick.get_node("Enabled")
	mute.set_pressed_no_signal(muted)
	mute.text = "Muted" if muted else "Mute"
	_toggle_style(mute, muted, Studio.STATUS_ERROR)
	var solo: Button = quick.get_node("IsolateBtn")
	solo.set_pressed_no_signal(isolated)
	_toggle_style(solo, isolated, Studio.ISOLATED)
	var eye: Button = header.get_node("VisibleInPreview")
	eye.set_pressed_no_signal(hidden)
	eye.icon = Studio.icon("hidden" if hidden else "eye", Studio.STATUS_WARN if hidden else Studio.TEXT_SECONDARY)
	eye.accessibility_name = "Show this emitter in the preview" if hidden else "Hide this emitter in the preview"

func _toggle_style(button: Button, active: bool, ink: Color) -> void:
	var fill := Studio.BG_RECESSED.lerp(ink, 0.14)
	button.add_theme_stylebox_override("pressed", Studio.flat_box(fill, 4, 0, Color.TRANSPARENT, 6, 3))
	button.add_theme_stylebox_override("hover_pressed", Studio.flat_box(fill.lightened(0.08), 4, 0, Color.TRANSPARENT, 6, 3))
	for state in ["font_pressed_color", "font_hover_pressed_color", "font_focus_color", "font_color"]:
		button.add_theme_color_override(state, ink if active else Studio.TEXT_SECONDARY)

func fit_stack(width: float, max_height: float) -> void:
	# Keep the width independent of the longest module and let labels wrap.
	custom_minimum_size = Vector2(width, 0)
	var fixed_height := get_combined_minimum_size().y
	var natural_height := fixed_height + (inner.get_combined_minimum_size().y if body.visible else 0.0)
	var height := minf(natural_height, max_height)
	if body.visible and natural_height > max_height:
		# Keep the last visible module whole when the split changes height.
		var available := max_height - fixed_height
		var last := 0.0
		for row: Control in _stack_rows():
			var end := _stack_y(row) + row.size.y
			if end <= available:
				last = maxf(last, end)
		var needed := _selected.size.y if is_instance_valid(_selected) else 0.0
		if last > 0 and last >= needed and available - last < 36.0:
			height = fixed_height + last
	size = Vector2(width, height)

func _stack_rows() -> Array[Control]:
	var controls: Array[Control] = []
	for section in inner.get_children():
		if not section.visible:
			continue
		if section.name == "Stages":
			for stage in section.get_children():
				if stage.visible:
					controls.append(stage.get_node("Header"))
					if stage.get_node("Modules").visible:
						controls.append_array(stage.get_node("Modules").get_children())
		elif section.name == "RenderSection":
			controls.append(section.get_node("RenderHeader"))
			if section.get_node("Renderers").visible:
				controls.append_array(section.get_node("Renderers").get_children())
		else:
			controls.append(section)
	return controls

func _stack_y(row: Control) -> float:
	var value := 0.0
	var current := row
	while current != null and current != inner:
		value += current.position.y
		current = current.get_parent_control()
	return value

func reveal_row(row: Control) -> void:
	_selected = row
	_restore_row()

func restore_scroll(offset: int) -> void:
	body.scroll_vertical = offset
	_restore_row()

func _restore_row() -> void:
	if not is_instance_valid(_selected) or not _selected.is_visible_in_tree() or not inner.is_ancestor_of(_selected):
		return
	# When a dock reopens, canvas transforms can still refer to its hidden layout.
	# Compare local content offsets, including the current scrollbar value.
	var top := _stack_y(_selected)
	var bottom := top + _selected.size.y
	if top < body.scroll_vertical or _selected.size.y > body.size.y:
		body.scroll_vertical = floori(top)
	elif bottom > body.scroll_vertical + body.size.y:
		body.scroll_vertical = ceili(bottom - body.size.y)
