@tool
extends Control
## UE5 Niagara-inspired System Overview canvas: free node positioning, Bezier wires, dual grid, pan/zoom.

signal navigation_changed(zoom: float)
signal canvas_context_menu_requested(global_pos: Vector2)
signal canvas_background_clicked
signal node_moved(card_key: String, pos: Vector2)
signal emitter_file_dropped(path: String)

const MIN_ZOOM: float = 0.30
const MAX_ZOOM: float = 1.80
const MINOR_GRID: float = 24.0
const MAJOR_GRID_EVERY: int = 5
const PAN_DRAG_THRESHOLD: float = 5.0

var zoom: float = 1.0
var pan := Vector2(24.0, 24.0)
var node_positions: Dictionary = {}

var _mmb_panning: bool = false
var _rmb_down: bool = false
var _rmb_panning: bool = false
var _rmb_start := Vector2.ZERO
var _dragging_card: Control = null
var _drag_card_key: String = ""
var _drag_accum := Vector2.ZERO
var _drag_start_pos := Vector2.ZERO

func _ready() -> void:
	_apply_transform()

func _apply_transform() -> void:
	if has_node("Canvas"):
		$Canvas.position = pan
		$Canvas.scale = Vector2.ONE * zoom
	navigation_changed.emit(zoom)
	queue_redraw()

func reset_view() -> void:
	zoom = 1.0
	pan = Vector2(24.0, 24.0)
	_apply_transform()

func set_navigation(new_zoom: float, new_pan: Vector2) -> void:
	zoom = clampf(new_zoom, MIN_ZOOM, MAX_ZOOM)
	pan = new_pan
	_apply_transform()

func clear_positions() -> void:
	node_positions.clear()

func set_node_positions(positions: Dictionary) -> void:
	node_positions = positions.duplicate()
	place_cards()

func _cards_container() -> Control:
	return get_node_or_null("Canvas/EmitterCards") as Control

func _card_size(card: Control) -> Vector2:
	var s: Vector2 = card.size
	var min_s: Vector2 = card.get_combined_minimum_size()
	return Vector2(maxf(s.x, min_s.x), maxf(s.y, min_s.y))

func auto_arrange() -> void:
	var container := _cards_container()
	if container == null:
		return
	var cards := container.get_children()
	if cards.is_empty():
		return
	var x_cursor: float = 24.0
	var y_cursor: float = 24.0
	var row_height: float = 0.0
	var col_index: int = 0
	for child in cards:
		var card := child as Control
		if card == null:
			continue
		var key: String = str(card.get_meta("card_key", ""))
		var sz := _card_size(card)
		var is_system: bool = bool(card.get_meta("system", false))
		if is_system:
			node_positions[key] = Vector2(24.0, 24.0)
			x_cursor = 24.0 + sz.x + 76.0
		else:
			if col_index > 0 and col_index % 5 == 0:
				x_cursor = 24.0 + 360.0
				y_cursor += row_height + 40.0
				row_height = 0.0
			node_positions[key] = Vector2(x_cursor, y_cursor)
			x_cursor += sz.x + 36.0
			row_height = maxf(row_height, sz.y)
			col_index += 1
	place_cards()
	queue_redraw()

func place_cards() -> void:
	var container := _cards_container()
	if container == null:
		return
	var cards := container.get_children()
	var max_x: float = 24.0
	var has_system := false
	for child in cards:
		var card := child as Control
		if card == null:
			continue
		var key: String = str(card.get_meta("card_key", ""))
		var sz := _card_size(card)
		card.size = sz
		if bool(card.get_meta("system", false)):
			has_system = true
			if not node_positions.has(key):
				node_positions[key] = Vector2(24.0, 24.0)
			var pos: Vector2 = node_positions[key]
			card.position = pos
			max_x = maxf(max_x, pos.x + sz.x + 76.0)
	if not has_system:
		max_x = 24.0
	for child in cards:
		var card := child as Control
		if card == null or bool(card.get_meta("system", false)):
			continue
		var key: String = str(card.get_meta("card_key", ""))
		var sz := _card_size(card)
		card.size = sz
		if not node_positions.has(key):
			node_positions[key] = Vector2(max_x, 24.0)
			max_x += sz.x + 36.0
		else:
			max_x = maxf(max_x, float(node_positions[key].x) + sz.x + 36.0)
		card.position = node_positions[key]
	queue_redraw()

func start_card_drag(card: Control, card_key: String) -> void:
	if card == null or card_key.is_empty():
		return
	_dragging_card = card
	_drag_card_key = card_key
	_drag_start_pos = card.position
	_drag_accum = Vector2.ZERO

func frame_all() -> void:
	var container := _cards_container()
	if container == null or container.get_child_count() == 0:
		reset_view()
		return
	var initialized := false
	var bounds := Rect2()
	for child in container.get_children():
		var card := child as Control
		if card == null:
			continue
		var r := Rect2(card.position, _card_size(card))
		bounds = bounds.merge(r) if initialized else r
		initialized = true
	if not initialized or bounds.size.x <= 0.0 or bounds.size.y <= 0.0:
		reset_view()
		return
	var margin := Vector2(48.0, 48.0)
	var avail := Vector2(maxf(size.x - margin.x, 120.0), maxf(size.y - margin.y, 120.0))
	zoom = clampf(minf(avail.x / bounds.size.x, avail.y / bounds.size.y), MIN_ZOOM, 1.0)
	var scaled := bounds.size * zoom
	var center_offset := (size - scaled) * 0.5
	pan = center_offset - bounds.position * zoom
	_apply_transform()

func _input(event: InputEvent) -> void:
	if not is_visible_in_tree():
		_mmb_panning = false
		_rmb_down = false
		_rmb_panning = false
		_dragging_card = null
		return

	if _dragging_card != null:
		if event is InputEventMouseMotion:
			if not (event.button_mask & MOUSE_BUTTON_MASK_LEFT):
				_finish_card_drag()
				return
			_drag_accum += event.relative / zoom
			var target := _drag_start_pos + _drag_accum
			if not Input.is_key_pressed(KEY_SHIFT):
				target = (target / 8.0).round() * 8.0
			_dragging_card.position = target
			node_positions[_drag_card_key] = target
			queue_redraw()
			get_viewport().set_input_as_handled()
			return
		elif event is InputEventMouseButton and event.button_index == MOUSE_BUTTON_LEFT and not event.pressed:
			_finish_card_drag()
			get_viewport().set_input_as_handled()
			return

	if event is InputEventMouseButton:
		if event.button_index == MOUSE_BUTTON_MIDDLE and not event.pressed:
			_mmb_panning = false
		if event.button_index == MOUSE_BUTTON_RIGHT and not event.pressed:
			if _rmb_panning:
				_rmb_panning = false
				_rmb_down = false
				get_viewport().set_input_as_handled()
				return
			_rmb_down = false

		if not get_global_rect().has_point(event.position):
			return

		if event.button_index == MOUSE_BUTTON_MIDDLE:
			_mmb_panning = event.pressed
			get_viewport().set_input_as_handled()
		elif event.button_index == MOUSE_BUTTON_RIGHT and event.pressed:
			_rmb_down = true
			_rmb_panning = false
			_rmb_start = event.position
		elif event.pressed and event.button_index in [MOUSE_BUTTON_WHEEL_UP, MOUSE_BUTTON_WHEEL_DOWN]:
			# Do not intercept wheel if hovering an internal scrollable child or spinbox.
			var hovered := get_viewport().gui_get_hovered_control()
			if _has_scroll_ancestor(hovered):
				return
			var cursor := get_local_mouse_position()
			var point: Vector2 = (cursor - pan) / zoom
			var factor := 1.12 if event.button_index == MOUSE_BUTTON_WHEEL_UP else 1.0 / 1.12
			zoom = clampf(zoom * factor, MIN_ZOOM, MAX_ZOOM)
			pan = cursor - point * zoom
			_apply_transform()
			get_viewport().set_input_as_handled()
	elif event is InputEventMouseMotion:
		if _mmb_panning:
			pan += event.relative
			_apply_transform()
			get_viewport().set_input_as_handled()
		elif _rmb_down:
			if not (event.button_mask & MOUSE_BUTTON_MASK_RIGHT):
				_rmb_down = false
				_rmb_panning = false
				return
			if not _rmb_panning and event.position.distance_to(_rmb_start) > PAN_DRAG_THRESHOLD:
				_rmb_panning = true
			if _rmb_panning:
				pan += event.relative
				_apply_transform()
				get_viewport().set_input_as_handled()

func _finish_card_drag() -> void:
	if _dragging_card != null and not _drag_card_key.is_empty():
		node_moved.emit(_drag_card_key, _dragging_card.position)
	_dragging_card = null
	_drag_card_key = ""

func _has_scroll_ancestor(node: Control) -> bool:
	var cur: Node = node
	while cur != null and cur != self:
		if cur is ScrollContainer:
			return true
		cur = cur.get_parent()
	return false

func _can_drop_data(_at_position: Vector2, data: Variant) -> bool:
	if data is Dictionary and str(data.get("type", "")) == "files":
		var files: Variant = data.get("files", [])
		if files is PackedStringArray or files is Array:
			for f in files:
				if str(f).get_extension().to_lower() == "tres":
					return true
	return false

func _drop_data(_at_position: Vector2, data: Variant) -> void:
	if data is Dictionary and str(data.get("type", "")) == "files":
		var files: Variant = data.get("files", [])
		if files is PackedStringArray or files is Array:
			for f in files:
				var p := str(f)
				if p.get_extension().to_lower() == "tres":
					emitter_file_dropped.emit(p)

func _gui_input(event: InputEvent) -> void:
	if event is InputEventMouseButton and not event.pressed:
		if event.button_index == MOUSE_BUTTON_RIGHT and not _rmb_panning:
			canvas_context_menu_requested.emit(event.global_position)
			accept_event()
		elif event.button_index == MOUSE_BUTTON_LEFT:
			canvas_background_clicked.emit()
			accept_event()

func _draw() -> void:
	draw_rect(Rect2(Vector2.ZERO, size), Color("#1d2229"))
	var step: float = MINOR_GRID * zoom
	if step >= 8.0:
		var minor_alpha := clampf((step - 8.0) / 14.0, 0.0, 0.35)
		var minor_col := Color(0.24, 0.28, 0.34, minor_alpha)
		var ox := fposmod(pan.x, step)
		var oy := fposmod(pan.y, step)
		var nx := int(size.x / step) + 2
		var ny := int(size.y / step) + 2
		for ix in range(nx):
			var x := ox + float(ix) * step
			draw_line(Vector2(x, 0.0), Vector2(x, size.y), minor_col, 1.0)
		for iy in range(ny):
			var y := oy + float(iy) * step
			draw_line(Vector2(0.0, y), Vector2(size.x, y), minor_col, 1.0)

	var major_step: float = MINOR_GRID * float(MAJOR_GRID_EVERY) * zoom
	if major_step >= 12.0:
		var major_col := Color("#272d37")
		var mox := fposmod(pan.x, major_step)
		var moy := fposmod(pan.y, major_step)
		for ix in range(int(size.x / major_step) + 2):
			var x := mox + float(ix) * major_step
			draw_line(Vector2(x, 0.0), Vector2(x, size.y), major_col, 1.0)
		for iy in range(int(size.y / major_step) + 2):
			var y := moy + float(iy) * major_step
			draw_line(Vector2(0.0, y), Vector2(size.x, y), major_col, 1.0)

	# Draw subtle Bezier connections from System card to each Emitter card.
	var container := _cards_container()
	if container == null:
		return
	var system_card: Control = null
	var emitter_cards: Array[Control] = []
	for child in container.get_children():
		var card := child as Control
		if card == null or not card.visible:
			continue
		if bool(card.get_meta("system", false)):
			system_card = card
		else:
			emitter_cards.append(card)
	if system_card == null:
		return

	var sys_sz := _card_size(system_card)
	var src_canvas := Vector2(system_card.position.x + sys_sz.x, system_card.position.y + 18.0)
	var src := pan + src_canvas * zoom
	for card in emitter_cards:
		var dst_canvas := Vector2(card.position.x, card.position.y + 18.0)
		var dst := pan + dst_canvas * zoom
		var selected := bool(card.get_meta("selected", false))
		var isolated := bool(card.get_meta("isolated", false))
		var enabled := bool(card.get_meta("enabled", true))
		var wire_col := Color("#c4a04e") if isolated else (Color("#478cbf") if selected else (Color("#4c5566") if enabled else Color("#323844")))
		var wire_width := 2.0 if (selected or isolated) else 1.4
		var tangent := clampf(absf(dst.x - src.x) * 0.45, 36.0 * zoom, 150.0 * zoom)
		var p1 := src + Vector2(tangent, 0.0)
		var p2 := dst - Vector2(tangent, 0.0)
		var pts := PackedVector2Array()
		var steps := 24
		for i in range(steps + 1):
			var t := float(i) / float(steps)
			var u := 1.0 - t
			var pt := (u * u * u) * src + (3.0 * u * u * t) * p1 + (3.0 * u * t * t) * p2 + (t * t * t) * dst
			pts.append(pt)
		draw_polyline(pts, wire_col, wire_width, true)
		draw_circle(src, 3.0 * zoom, Color("#646e7e"))
		draw_circle(dst, 3.0 * zoom, wire_col)
