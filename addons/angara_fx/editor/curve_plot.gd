@tool
extends Control
## Shared interactive curve editor for inline inputs and the Curves panel.

signal curve_committed(value: Dictionary)
signal key_selected(index: int, key_data: Dictionary)
signal open_in_editor_requested

@export var compact_mode: bool = true

const Studio = preload("res://addons/angara_fx/editor/niagara_theme.gd")
const Scale = preload("res://addons/angara_fx/editor/plot_scale.gd")
const HANDLE_PX: float = 38.0

var curve_value: Dictionary = {}
var _drag_mode: String = "" # "", "key", "arrive", "leave"
var _drag_key: int = -1
var _selected_key: int = 0
var _hover_key: int = -1
var _hover_handle: String = ""
var _hover_pos := Vector2.ZERO
var _hovering_chart: bool = false
var _range := Rect2(0.0, 0.0, 1.0, 1.0)
var _dragged: bool = false
var _menu: PopupMenu
var _menu_pos := Vector2.ZERO

func _ready() -> void:
	clip_contents = true
	focus_mode = Control.FOCUS_CLICK
	mouse_default_cursor_shape = Control.CURSOR_CROSS

func set_curve(value: Dictionary) -> void:
	curve_value = value.duplicate(true) if value is Dictionary else {}
	var keys: Array = curve_value.get("keys", [])
	if keys.is_empty():
		_selected_key = -1
	else:
		_selected_key = clampi(_selected_key, 0, keys.size() - 1)
	_update_range()
	queue_redraw()
	if _selected_key >= 0 and _selected_key < keys.size():
		key_selected.emit(_selected_key, keys[_selected_key].duplicate(true))

func get_selected_key_index() -> int:
	return _selected_key

func get_selected_key_data() -> Dictionary:
	var keys: Array = curve_value.get("keys", [])
	if _selected_key >= 0 and _selected_key < keys.size():
		return keys[_selected_key].duplicate(true)
	return {}

func fit_view() -> void:
	_update_range()
	queue_redraw()

func _update_range() -> void:
	var keys: Array = curve_value.get("keys", [])
	if keys.is_empty():
		_range = Rect2(0.0, 0.0, 1.0, 1.0)
		return
	var min_time: float = float(keys[0].get("time", 0.0))
	var max_time: float = min_time
	var min_value: float = float(keys[0].get("value", 0.0))
	var max_value: float = min_value
	for key in keys:
		min_time = minf(min_time, float(key.get("time", 0.0)))
		max_time = maxf(max_time, float(key.get("time", 0.0)))
		min_value = minf(min_value, float(key.get("value", 0.0)))
		max_value = maxf(max_value, float(key.get("value", 0.0)))
	# The extrema of an authored cubic can extend beyond both endpoint values.
	for i in keys.size() - 1:
		if keys[i].get("interp") == "Cubic":
			for index in range(1, 33):
				var value := _sample_segment(keys[i], keys[i + 1], index / 33.0)
				min_value = minf(min_value, value)
				max_value = maxf(max_value, value)
	min_time = minf(min_time, 0.0)
	max_time = maxf(max_time, 1.0)
	if is_equal_approx(min_value, max_value):
		min_value -= 0.5
		max_value += 0.5
	var padding: float = maxf((max_value - min_value) * 0.14, 0.0001)
	_range = Rect2(min_time, min_value - padding, maxf(max_time - min_time, 0.01), (max_value - min_value) + padding * 2.0)

func _chart_rect() -> Rect2:
	var left := minf(size.x * 0.32, 54.0 if compact_mode else 62.0)
	return Rect2(left, 14, maxf(size.x - left - 18.0, 1.0), maxf(size.y - 40.0, 1.0))

func _to_screen(time: float, value: float) -> Vector2:
	var chart := _chart_rect()
	return Vector2(
		chart.position.x + (time - _range.position.x) / _range.size.x * chart.size.x,
		chart.end.y - (value - _range.position.y) / _range.size.y * chart.size.y
	)

func _from_screen(point: Vector2) -> Vector2:
	var chart := _chart_rect()
	return Vector2(
		_range.position.x + (point.x - chart.position.x) / chart.size.x * _range.size.x,
		_range.position.y + (chart.end.y - point.y) / chart.size.y * _range.size.y
	)

func _sample_segment(a: Dictionary, b: Dictionary, t: float) -> float:
	var interp: String = str(a.get("interp", "Linear"))
	if interp == "Constant":
		return float(a.get("value", 0.0))
	if interp == "Cubic":
		var span: float = float(b.get("time", 1.0)) - float(a.get("time", 0.0))
		var v0: float = float(a.get("value", 0.0))
		var v1: float = float(b.get("value", 0.0))
		var m0: float = float(a.get("leave", 0.0)) * span
		var m1: float = float(b.get("arrive", 0.0)) * span
		var t2 := t * t
		var t3 := t2 * t
		return (2.0 * t3 - 3.0 * t2 + 1.0) * v0 + (t3 - 2.0 * t2 + t) * m0 + (-2.0 * t3 + 3.0 * t2) * v1 + (t3 - t2) * m1
	return lerpf(float(a.get("value", 0.0)), float(b.get("value", 0.0)), t)

func _tangent_handle_pos(key: Dictionary, is_leave: bool) -> Vector2:
	var chart := _chart_rect()
	var origin := _to_screen(float(key.get("time", 0.0)), float(key.get("value", 0.0)))
	var slope: float = float(key.get("leave" if is_leave else "arrive", 0.0))
	var dir := Vector2(chart.size.x / _range.size.x, -slope * chart.size.y / _range.size.y).normalized()
	var handle := origin + dir * (HANDLE_PX if is_leave else -HANDLE_PX)
	return handle.clamp(chart.position - Vector2(4, 6), chart.end + Vector2(4, 6))

func _draw_grid(chart: Rect2) -> void:
	var font := Studio.numbers()
	var fs := Studio.CAPTION
	var x_step := Scale.interval(_range.size.x, chart.size.x, 56.0)
	var y_step := Scale.interval(_range.size.y, chart.size.y, 24.0)
	var line := Studio.BG_CANVAS.lerp(Studio.BORDER_NORMAL, 0.65)
	var x_min := ceili(_range.position.x / x_step - 0.00001)
	var x_max := floori(_range.end.x / x_step + 0.00001)
	var previous_end := 0.0
	for i in range(x_min, x_max + 1):
		var t := i * x_step
		var x := roundf(_to_screen(t, 0.0).x)
		draw_line(Vector2(x, chart.position.y), Vector2(x, chart.end.y + 4), line)
		var tick := Scale.label(t, x_step)
		var span := Scale.width(font, tick, fs)
		var start := minf(x - span * 0.5, size.x - span - 4.0)
		if start > previous_end:
			draw_string(font, Vector2(start, size.y - 7), tick, HORIZONTAL_ALIGNMENT_LEFT, -1, fs, Studio.TEXT_SECONDARY)
			previous_end = start + span + 8
	var y_min := ceili(_range.position.y / y_step - 0.00001)
	var y_max := floori(_range.end.y / y_step + 0.00001)
	for i in range(y_min, y_max + 1):
		var value := i * y_step
		var y := roundf(_to_screen(0.0, value).y)
		draw_line(Vector2(chart.position.x - 3, y), Vector2(chart.end.x, y), Studio.BORDER_STRONG if i == 0 else line)
		var tick := Scale.label(value, y_step)
		var pixels := fs
		while pixels > 9 and Scale.width(font, tick, pixels) > chart.position.x - 10:
			pixels -= 1
		if Scale.width(font, tick, pixels) <= chart.position.x - 10:
			draw_string(font, Vector2(4, y + 4), tick, HORIZONTAL_ALIGNMENT_RIGHT, chart.position.x - 12.0, pixels, Studio.TEXT_SECONDARY)

func _curve_points(keys: Array, chart: Rect2) -> PackedVector2Array:
	var points := PackedVector2Array()
	if keys.is_empty():
		return points
	if keys.size() == 1:
		var y := _to_screen(0.0, float(keys[0].get("value", 0.0))).y
		return PackedVector2Array([Vector2(chart.position.x, y), Vector2(chart.end.x, y)])
	for i in keys.size() - 1:
		var a: Dictionary = keys[i]
		var b: Dictionary = keys[i + 1]
		var t0 := float(a.get("time", 0.0))
		var t1 := float(b.get("time", 0.0))
		var v0 := float(a.get("value", 0.0))
		if i == 0:
			points.append(_to_screen(t0, v0))
		if a.get("interp") == "Constant":
			points.append(_to_screen(t1, v0))
		elif a.get("interp") == "Cubic":
			var samples := clampi(ceili(absf(t1 - t0) * chart.size.x / _range.size.x / 3.0), 8, 192)
			for j in range(1, samples):
				var fraction := float(j) / samples
				var point := _to_screen(lerpf(t0, t1, fraction), _sample_segment(a, b, fraction))
				points.append(point.clamp(chart.position, chart.end))
		points.append(_to_screen(t1, float(b.get("value", 0.0))))
	return points

func _draw_readout(keys: Array, chart: Rect2) -> void:
	var index := _drag_key if _drag_key >= 0 else _hover_key
	if not _hovering_chart and _drag_key < 0:
		return
	if index < 0 and not chart.has_point(_hover_pos):
		return
	var coords := _from_screen(_hover_pos)
	if index >= 0 and index < keys.size():
		coords = Vector2(keys[index].get("time", 0), keys[index].get("value", 0))
	var font := Studio.numbers()
	var fs := Studio.CAPTION
	var text := "Time %s   Value %s" % [Scale.label(coords.x, 0.001), Scale.label(coords.y, 0.001)]
	var width := Scale.width(font, text, fs) + 16.0
	if width > size.x - 8:
		text = "%s, %s" % [Scale.label(coords.x, 0.001), Scale.label(coords.y, 0.001)]
		width = Scale.width(font, text, fs) + 16.0
	var start := Vector2(chart.end.x - width - 4, chart.position.y + 4)
	if _hover_pos.x > chart.get_center().x:
		start.x = chart.position.x + 4
	if _hover_pos.y < chart.get_center().y:
		start.y = chart.end.y - 28
	start.x = clampf(start.x, 4.0, maxf(4.0, size.x - width - 4.0))
	var pill := Rect2(start, Vector2(width, 24))
	draw_style_box(Studio.flat_box(Studio.BG_DEEP, 5, 1, Studio.SELECT_BORDER), pill)
	draw_string(font, start + Vector2(8, 16), text, HORIZONTAL_ALIGNMENT_LEFT, -1, fs, Studio.TEXT_PRIMARY)

func _draw() -> void:
	var chart := _chart_rect()
	draw_style_box(Studio.flat_box(Studio.BG_CANVAS, Studio.RADIUS), Rect2(Vector2.ZERO, size))
	_draw_grid(chart)
	var keys: Array = curve_value.get("keys", [])
	if keys.is_empty():
		var prompt := "Double-click to add a key" if not curve_value.is_empty() else "Select a curve"
		draw_string(get_theme_default_font(), Vector2(8, chart.get_center().y), prompt, HORIZONTAL_ALIGNMENT_CENTER, size.x - 16, Studio.CAPTION, Studio.TEXT_SECONDARY)
		return
	if _hovering_chart and chart.has_point(_hover_pos):
		draw_dashed_line(Vector2(_hover_pos.x, chart.position.y), Vector2(_hover_pos.x, chart.end.y), Studio.BORDER_STRONG, 1, 3)
		draw_dashed_line(Vector2(chart.position.x, _hover_pos.y), Vector2(chart.end.x, _hover_pos.y), Studio.BORDER_STRONG, 1, 3)
	var path := _curve_points(keys, chart)
	if path.size() >= 2:
		draw_polyline(path, Color(Studio.SELECT_ACCENT, 0.1), 5.0, true)
		draw_polyline(path, Studio.SELECT_ACCENT, 2.0, true)
	if _selected_key >= 0 and _selected_key < keys.size() and keys[_selected_key].get("interp") == "Cubic":
		var sel: Dictionary = keys[_selected_key]
		var center := _to_screen(sel.get("time", 0.0), sel.get("value", 0.0))
		for leave in [false, true]:
			if (leave and _selected_key == keys.size() - 1) or (not leave and _selected_key == 0):
				continue
			var point := _tangent_handle_pos(sel, leave)
			var hot := _hover_handle == ("leave" if leave else "arrive")
			draw_line(center, point, Studio.CAT_PARTICLE, 1.2, true)
			draw_circle(point, 4 if hot else 3, Studio.CAT_PARTICLE, true, -1, true)
	for i in keys.size():
		var pt := _to_screen(keys[i].get("time", 0.0), keys[i].get("value", 0.0))
		var active := i == _selected_key or i == _hover_key
		if active:
			draw_circle(pt, 8, Color(Studio.SELECT_ACCENT, 0.28), true, -1, true)
		draw_circle(pt, 5.0, Studio.BG_DEEP, true, -1, true)
		draw_circle(pt, 4.0, Color.WHITE if active else Studio.SELECT_ACCENT, true, -1, true)
		if i == _selected_key:
			draw_circle(pt, 2.2, Studio.SELECT_BORDER, true, -1, true)
	_draw_readout(keys, chart)

func _hit_test(pos: Vector2) -> Dictionary:
	var keys: Array = curve_value.get("keys", [])
	if _selected_key >= 0 and _selected_key < keys.size() and str(keys[_selected_key].get("interp", "Linear")) == "Cubic":
		var sel: Dictionary = keys[_selected_key]
		if _selected_key > 0 and _tangent_handle_pos(sel, false).distance_to(pos) < 9.0:
			return {"mode": "arrive", "index": _selected_key}
		if _selected_key < keys.size() - 1 and _tangent_handle_pos(sel, true).distance_to(pos) < 9.0:
			return {"mode": "leave", "index": _selected_key}
	for i in range(keys.size()):
		if _to_screen(float(keys[i].get("time", 0.0)), float(keys[i].get("value", 0.0))).distance_to(pos) < 10.0:
			return {"mode": "key", "index": i}
	return {"mode": "", "index": -1}

func _gui_input(event: InputEvent) -> void:
	var keys: Array = curve_value.get("keys", [])
	if event is InputEventKey and event.pressed and not event.echo:
		if event.keycode in [KEY_DELETE, KEY_BACKSPACE]:
			delete_selected_key()
			accept_event()
			return
	elif event is InputEventMouseButton:
		if event.button_index == MOUSE_BUTTON_RIGHT and event.pressed:
			var hit := _hit_test(event.position)
			if hit.index >= 0:
				_select_key(hit.index)
			_show_context_menu(event.position, get_global_mouse_position())
			accept_event()
			return
		elif event.button_index == MOUSE_BUTTON_LEFT:
			if event.pressed:
				grab_focus()
				if event.double_click and _chart_rect().has_point(event.position):
					_insert_key_at(_from_screen(event.position))
					accept_event()
					return
				var hit := _hit_test(event.position)
				_drag_mode = hit.mode
				_drag_key = hit.index
				_dragged = false
				if _drag_key >= 0:
					_select_key(_drag_key)
					accept_event()
			else:
				if _drag_key >= 0 and _dragged:
					_update_range()
					curve_committed.emit(curve_value.duplicate(true))
				_drag_mode = ""
				_drag_key = -1
				queue_redraw()
	elif event is InputEventMouseMotion:
		_hover_pos = event.position
		_hovering_chart = true
		if _drag_key >= 0 and _drag_key < keys.size():
			if _drag_mode == "key":
				var val := _from_screen(event.position)
				var prev_t: float = float(keys[_drag_key - 1].get("time", 0.0)) + 0.001 if _drag_key > 0 else minf(_range.position.x, 0.0)
				var next_t: float = float(keys[_drag_key + 1].get("time", 1.0)) - 0.001 if _drag_key < keys.size() - 1 else maxf(_range.end.x, 1.0)
				keys[_drag_key]["time"] = clampf(val.x, prev_t, next_t)
				keys[_drag_key]["value"] = val.y
				_dragged = true
				key_selected.emit(_drag_key, keys[_drag_key].duplicate(true))
				queue_redraw()
				accept_event()
			elif _drag_mode in ["arrive", "leave"]:
				var chart := _chart_rect()
				var key: Dictionary = keys[_drag_key]
				var origin := _to_screen(float(key.get("time", 0.0)), float(key.get("value", 0.0)))
				var d: Vector2 = event.position - origin
				if _drag_mode == "leave":
					d.x = maxf(d.x, 4.0)
				else:
					d.x = minf(d.x, -4.0)
				var dt: float = d.x * (_range.size.x / chart.size.x)
				var dv: float = -d.y * (_range.size.y / chart.size.y)
				var slope: float = clampf(dv / dt, -50.0, 50.0)
				key[_drag_mode] = slope
				_dragged = true
				key_selected.emit(_drag_key, key.duplicate(true))
				queue_redraw()
				accept_event()
		else:
			var hit := _hit_test(event.position)
			var next_hov_key: int = hit.index if hit.mode == "key" else -1
			var next_hov_handle: String = hit.mode if hit.mode in ["arrive", "leave"] else ""
			if next_hov_key != _hover_key or next_hov_handle != _hover_handle:
				_hover_key = next_hov_key
				_hover_handle = next_hov_handle
			queue_redraw()

func _notification(what: int) -> void:
	if what == NOTIFICATION_MOUSE_EXIT:
		_hovering_chart = false
		_hover_key = -1
		_hover_handle = ""
		queue_redraw()

func _select_key(index: int) -> void:
	var keys: Array = curve_value.get("keys", [])
	if index < 0 or index >= keys.size():
		return
	_selected_key = index
	key_selected.emit(_selected_key, keys[_selected_key].duplicate(true))
	queue_redraw()

func _insert_key_at(coords: Vector2) -> void:
	if curve_value.is_empty():
		curve_value = {"kind": "curve", "keys": []}
	var keys: Array = curve_value.get("keys", [])
	var new_key := {"time": clampf(coords.x, 0.0, 100.0), "value": coords.y, "interp": "Linear", "arrive": 0.0, "leave": 0.0}
	var insert_at: int = keys.size()
	for i in range(keys.size()):
		if float(keys[i].get("time", 0.0)) > new_key.time:
			insert_at = i
			break
	keys.insert(insert_at, new_key)
	curve_value["keys"] = keys
	_selected_key = insert_at
	_update_range()
	queue_redraw()
	key_selected.emit(_selected_key, new_key.duplicate(true))
	curve_committed.emit(curve_value.duplicate(true))

func delete_selected_key() -> void:
	var keys: Array = curve_value.get("keys", [])
	if keys.size() <= 1 or _selected_key < 0 or _selected_key >= keys.size():
		return
	keys.remove_at(_selected_key)
	_selected_key = clampi(_selected_key, 0, keys.size() - 1)
	_update_range()
	queue_redraw()
	key_selected.emit(_selected_key, keys[_selected_key].duplicate(true))
	curve_committed.emit(curve_value.duplicate(true))

func set_selected_key_fields(time_val: float, value_val: float, interp: String) -> void:
	var keys: Array = curve_value.get("keys", [])
	if _selected_key < 0 or _selected_key >= keys.size():
		return
	var prev_t: float = float(keys[_selected_key - 1].get("time", 0.0)) + 0.0001 if _selected_key > 0 else -1000.0
	var next_t: float = float(keys[_selected_key + 1].get("time", 1.0)) - 0.0001 if _selected_key < keys.size() - 1 else 1000.0
	keys[_selected_key]["time"] = clampf(time_val, prev_t, next_t)
	keys[_selected_key]["value"] = value_val
	if interp in ["Linear", "Cubic", "Constant"]:
		keys[_selected_key]["interp"] = interp
	_update_range()
	queue_redraw()
	curve_committed.emit(curve_value.duplicate(true))

func apply_preset(preset_id: String) -> void:
	var new_keys: Array = []
	if preset_id == "linear_up":
		new_keys = [
			{"time": 0.0, "value": 0.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
			{"time": 1.0, "value": 1.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
		]
	elif preset_id == "linear_down":
		new_keys = [
			{"time": 0.0, "value": 1.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
			{"time": 1.0, "value": 0.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
		]
	elif preset_id == "bell":
		new_keys = [
			{"time": 0.0, "value": 0.0, "interp": "Cubic", "arrive": 0.0, "leave": 2.5},
			{"time": 0.35, "value": 1.0, "interp": "Cubic", "arrive": 0.0, "leave": 0.0},
			{"time": 1.0, "value": 0.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
		]
	elif preset_id == "ease_out":
		new_keys = [
			{"time": 0.0, "value": 1.0, "interp": "Cubic", "arrive": 0.0, "leave": -2.0},
			{"time": 1.0, "value": 0.0, "interp": "Cubic", "arrive": 0.0, "leave": 0.0},
		]
	elif preset_id == "pulse":
		new_keys = [
			{"time": 0.0, "value": 0.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
			{"time": 0.15, "value": 1.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
			{"time": 0.45, "value": 1.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
			{"time": 1.0, "value": 0.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
		]
	else:
		new_keys = [
			{"time": 0.0, "value": 1.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
			{"time": 1.0, "value": 1.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
		]
	curve_value["kind"] = "curve"
	curve_value["keys"] = new_keys
	_selected_key = 0
	_update_range()
	queue_redraw()
	key_selected.emit(0, new_keys[0].duplicate(true))
	curve_committed.emit(curve_value.duplicate(true))

func _show_context_menu(local_pos: Vector2, global_pos: Vector2) -> void:
	_menu_pos = local_pos
	if _menu == null:
		_menu = PopupMenu.new()
		add_child(_menu)
		_menu.id_pressed.connect(_on_menu_id)
	_menu.clear()
	var keys: Array = curve_value.get("keys", [])
	_menu.add_item("Add Key Here", 1)
	_menu.add_item("Delete Key", 2)
	_menu.set_item_disabled(1, keys.size() <= 1 or _selected_key < 0)
	_menu.add_separator()
	var cur_interp := str(keys[_selected_key].get("interp", "Linear")) if (_selected_key >= 0 and _selected_key < keys.size()) else "Linear"
	for pair in [[10, "Linear"], [11, "Cubic"], [12, "Constant"]]:
		_menu.add_radio_check_item("Interp: " + pair[1], pair[0])
		_menu.set_item_checked(_menu.item_count - 1, cur_interp == pair[1])
		_menu.set_item_disabled(_menu.item_count - 1, _selected_key < 0)
	_menu.add_separator()
	_menu.add_item("Preset: Linear Up (0 -> 1)", 20)
	_menu.add_item("Preset: Linear Down (1 -> 0)", 21)
	_menu.add_item("Preset: Bell (Fade In / Out)", 22)
	_menu.add_item("Preset: Ease Out", 23)
	_menu.add_item("Preset: Pulse", 24)
	_menu.add_item("Preset: Flat 1.0", 25)
	_menu.add_separator()
	_menu.add_item("Fit View", 30)
	if compact_mode:
		_menu.add_item("Open in Curves Tab", 31)
	_menu.position = Vector2i(global_pos)
	_menu.popup()

func _on_menu_id(id: int) -> void:
	var keys: Array = curve_value.get("keys", [])
	if id == 1:
		_insert_key_at(_from_screen(_menu_pos))
	elif id == 2:
		delete_selected_key()
	elif id in [10, 11, 12] and _selected_key >= 0 and _selected_key < keys.size():
		var interp := "Linear" if id == 10 else ("Cubic" if id == 11 else "Constant")
		keys[_selected_key]["interp"] = interp
		queue_redraw()
		key_selected.emit(_selected_key, keys[_selected_key].duplicate(true))
		curve_committed.emit(curve_value.duplicate(true))
	elif id == 20:
		apply_preset("linear_up")
	elif id == 21:
		apply_preset("linear_down")
	elif id == 22:
		apply_preset("bell")
	elif id == 23:
		apply_preset("ease_out")
	elif id == 24:
		apply_preset("pulse")
	elif id == 25:
		apply_preset("flat")
	elif id == 30:
		fit_view()
	elif id == 31:
		open_in_editor_requested.emit()
