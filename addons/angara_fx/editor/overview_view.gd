@tool
extends Control
## Free-positioned, zoomable cards with responsive automatic columns and per-card stack scrolling.

signal page_changed(has_previous: bool, has_next: bool)
signal navigation_changed(zoom: float)
signal canvas_context_menu_requested(global_pos: Vector2)
signal canvas_background_clicked
signal node_moved(card_key: String, pos: Vector2)
signal emitter_file_dropped(path: String)

const Studio = preload("res://addons/angara_fx/editor/niagara_theme.gd")
const MARGIN := 12.0
const GAP := 16.0
const COLUMN_MIN := 264.0
const MIN_ZOOM: float = 0.12
const MAX_ZOOM: float = 1.80
const MINOR_GRID: float = 24.0
const MAJOR_GRID_EVERY: int = 5
const PAN_DRAG_THRESHOLD: float = 5.0

var zoom: float = 1.0
var pan := Vector2.ZERO
var ui_scale := 1.0
var _layout_pending := false
var _arranging := false
var _manual := false
var _at_home := true
var _fit_all := false
var _last_width := 0.0
var _focused_key := ""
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
	resized.connect(queue_layout)
	_apply_transform()

func watch_card(card: Control) -> void:
	card.get_node("Content/HeaderPanel").minimum_size_changed.connect(queue_layout)
	card.get_node("Content/Body/Inner").minimum_size_changed.connect(queue_layout)
	card.get_node("Content/Body/Inner").resized.connect(queue_layout)
	card.get_node("Content/Body").visibility_changed.connect(queue_layout)

func queue_layout() -> void:
	if not _layout_pending and not _arranging:
		_layout_pending = true
		place_cards.call_deferred()

func _apply_transform() -> void:
	if has_node("Canvas"):
		$Canvas.position = pan
		$Canvas.scale = Vector2.ONE * zoom
	navigation_changed.emit(zoom)
	_update_paging()
	queue_redraw()

func reset_view() -> void:
	_fit_all = false
	_at_home = true
	_focused_key = ""
	zoom = 1.0
	pan = Vector2.ZERO
	_apply_transform()

func set_navigation(new_zoom: float, new_pan: Vector2) -> void:
	_fit_all = false
	zoom = clampf(new_zoom, MIN_ZOOM, MAX_ZOOM)
	pan = new_pan
	_at_home = pan.is_zero_approx() and is_equal_approx(zoom, 1.0)
	_focused_key = ""
	_apply_transform()

func clear_positions() -> void:
	_manual = false
	node_positions.clear()
	_dragging_card = null

func saved_positions() -> Dictionary:
	return node_positions.duplicate() if _manual else {}

func set_node_positions(positions: Dictionary) -> void:
	# The outgoing tab's cards may still be in the tree at this point.
	node_positions = positions.duplicate()
	_manual = not positions.is_empty()
	_dragging_card = null
	queue_layout()

func _cards_container() -> Control:
	return get_node_or_null("Canvas/EmitterCards") as Control

func _card_size(card: Control) -> Vector2:
	var s: Vector2 = card.size
	var min_s: Vector2 = card.get_combined_minimum_size()
	return Vector2(maxf(s.x, min_s.x), maxf(s.y, min_s.y))

func auto_arrange() -> void:
	clear_positions()
	reset_view()
	place_cards()

func _card_inset() -> Vector2:
	var margin := roundf(MARGIN * ui_scale)
	# Short windows still need the full selected module below a wrapped emitter title.
	return Vector2(margin, clampf(roundf((size.y - 170.0 * ui_scale) * 0.5), 4.0, margin))

func place_cards() -> void:
	_layout_pending = false
	var container := _cards_container()
	if container == null or _arranging or size.x <= 0.0 or size.y <= 0.0:
		return
	_arranging = true
	var cards := container.get_children()
	var inset := _card_inset()
	var margin := inset.x
	var gap := roundf(GAP * ui_scale)
	var available := size.x - margin * 2.0
	var columns := maxi(1, floori((available + gap) / (COLUMN_MIN * ui_scale + gap)))
	var width := maxf(1.0, floorf((available + gap) / columns) - gap)
	var left := margin
	if cards.size() < columns:
		left += floorf((columns - cards.size()) * (width + gap) / 2.0)
	elif cards.size() > columns and cards[0].get_meta("system", false):
		# The System button or previous arrow reveals the system when emitters fill the view.
		left -= width + gap
	var occupied: Array[Rect2] = []
	var next_positions := {}
	for card in cards:
		var key: String = card.get_meta("card_key", "")
		card.fit_stack(width, size.y - 2.0 * inset.y)
		var target := Vector2(left, inset.y)
		if _manual and node_positions.has(key):
			target = node_positions[key]
		# A folded or resized stack must never grow through a neighbour.
		target = _free_location(target, card.size, occupied, gap)
		card.position = target
		next_positions[key] = target
		occupied.append(Rect2(target, card.size))
		left = maxf(left, target.x) + card.size.x + gap
	node_positions = next_positions
	_arranging = false
	var resized_columns := not is_equal_approx(_last_width, size.x)
	_last_width = size.x
	if _fit_all:
		frame_all()
		return
	if _at_home:
		pan = Vector2.ZERO
	elif not _focused_key.is_empty():
		if not node_positions.has(_focused_key):
			reset_view()
			return
		if resized_columns and not _manual and zoom == 1.0:
			pan = Vector2.ZERO
			$Canvas.position = pan
		reveal(_focused_key)
	_update_paging()
	queue_redraw()

func _free_location(point: Vector2, extent: Vector2, occupied: Array[Rect2], gap: float) -> Vector2:
	var next := point
	for attempt in occupied.size() + 1:
		var blocked := false
		for bounds in occupied:
			if bounds.grow(gap * 0.5).intersects(Rect2(next, extent)):
				next.x = bounds.end.x + gap
				blocked = true
				break
		if not blocked:
			break
	return next

func _update_paging() -> void:
	var container := _cards_container()
	if container == null:
		return
	var previous := false
	var following := false
	for card: Control in container.get_children():
		var screen := Rect2(pan + card.position * zoom, card.size * zoom)
		previous = previous or screen.position.x < -0.5
		following = following or screen.end.x > size.x + 0.5
	page_changed.emit(previous, following)

func browse(direction: int) -> void:
	var container := _cards_container()
	if container == null:
		return
	var nearest := INF
	var key := ""
	for card: Control in container.get_children():
		var screen := Rect2(pan + card.position * zoom, card.size * zoom)
		var distance := -screen.position.x if direction < 0 else screen.end.x - size.x
		if distance > 0.5 and distance < nearest:
			nearest = distance
			key = card.get_meta("card_key", "")
	if not key.is_empty():
		reveal(key)

func reveal(key: String) -> void:
	var container := _cards_container()
	if container == null:
		return
	for card: Control in container.get_children():
		if card.get_meta("card_key", "") != key:
			continue
		var inset := _card_inset()
		var region := Rect2(pan + card.position * zoom, card.size * zoom)
		var delta := Vector2.ZERO
		for axis in [0, 1]:
			if region.position[axis] < 0.0 or region.size[axis] > size[axis]:
				delta[axis] = inset[axis] - region.position[axis]
			elif region.end[axis] > size[axis]:
				delta[axis] = size[axis] - inset[axis] - region.end[axis]
		# A visible third column may move offscreen on the next resize.
		_at_home = false
		_fit_all = false
		_focused_key = key
		if not delta.is_zero_approx():
			pan += delta.round()
			_apply_transform()
		return

func _zoom_around(cursor: Vector2, factor: float) -> void:
	_fit_all = false
	var point := (cursor - pan) / zoom
	zoom = clampf(zoom * factor, MIN_ZOOM, MAX_ZOOM)
	pan = cursor - point * zoom
	_at_home = false
	_focused_key = ""
	_apply_transform()

func start_card_drag(card: Control, card_key: String) -> void:
	if card == null or card_key.is_empty():
		return
	_fit_all = false
	_focused_key = ""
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
	_at_home = false
	_focused_key = ""
	_fit_all = true
	var margin := Vector2(24.0, 24.0)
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

	if event is InputEventGesture and get_global_rect().has_point(event.position):
		if event is InputEventMagnifyGesture:
			_zoom_around(get_local_mouse_position(), event.factor)
		elif event is InputEventPanGesture:
			if _has_scroll_ancestor(get_viewport().gui_get_hovered_control()) and absf(event.delta.y) > absf(event.delta.x):
				return
			set_navigation(zoom, pan - event.delta * 18.0)
		get_viewport().set_input_as_handled()
		return
	if is_instance_valid(_dragging_card):
		if event is InputEventMouseMotion:
			if not (event.button_mask & MOUSE_BUTTON_MASK_LEFT):
				_finish_card_drag()
				return
			_drag_accum += event.relative / zoom
			var target := _drag_start_pos + _drag_accum
			if not Input.is_key_pressed(KEY_SHIFT):
				target = (target / 8.0).round() * 8.0
			var occupied: Array[Rect2] = []
			for card: Control in _cards_container().get_children():
				if card != _dragging_card:
					occupied.append(card.get_rect())
			if _free_location(target, _dragging_card.size, occupied, GAP) == target:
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
			if not event.ctrl_pressed and _has_scroll_ancestor(hovered):
				return
			var direction := 1.0 if event.button_index == MOUSE_BUTTON_WHEEL_UP else -1.0
			_zoom_around(get_local_mouse_position(), pow(1.12, direction * maxf(event.factor, 0.1)))
			get_viewport().set_input_as_handled()
	elif event is InputEventMouseMotion:
		if _mmb_panning:
			set_navigation(zoom, pan + event.relative)
			get_viewport().set_input_as_handled()
		elif _rmb_down:
			if not (event.button_mask & MOUSE_BUTTON_MASK_RIGHT):
				_rmb_down = false
				_rmb_panning = false
				return
			if not _rmb_panning and event.position.distance_to(_rmb_start) > PAN_DRAG_THRESHOLD:
				_rmb_panning = true
			if _rmb_panning:
				set_navigation(zoom, pan + event.relative)
				get_viewport().set_input_as_handled()

func _finish_card_drag() -> void:
	if is_instance_valid(_dragging_card) and not _drag_card_key.is_empty():
		_manual = true
		node_moved.emit(_drag_card_key, _dragging_card.position)
	_dragging_card = null
	_drag_card_key = ""
	_update_paging()

func _has_scroll_ancestor(node: Control) -> bool:
	var cur: Node = node
	while cur != null and cur != self:
		if cur is ScrollContainer and cur.get_v_scroll_bar().visible:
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
	draw_rect(Rect2(Vector2.ZERO, size), Studio.BG_CANVAS)
	var step := MINOR_GRID * zoom
	if step < 16.0:
		step *= MAJOR_GRID_EVERY
	var origin := Vector2(fposmod(pan.x, step), fposmod(pan.y, step))
	var color := Studio.BG_CANVAS.lerp(Studio.BORDER_STRONG, 0.35)
	for ix in ceili(size.x / step):
		for iy in ceili(size.y / step):
			var point := (origin + Vector2(ix, iy) * step).round()
			draw_rect(Rect2(point, Vector2.ONE * 1.5), color)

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
	if system_card == null or (not _manual and zoom >= 0.85):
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
		var wire_col := Studio.ISOLATED if isolated else (Studio.SELECT_BORDER if selected else (Studio.BORDER_STRONG if enabled else Studio.BORDER_SUBTLE))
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
		draw_circle(src, 3.0 * zoom, Studio.BORDER_STRONG)
		draw_circle(dst, 3.0 * zoom, wire_col)
