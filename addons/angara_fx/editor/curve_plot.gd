@tool
extends Control
## Interactive UE5-style curve editor supporting compact inline preview and full Curves tab editing.

signal curve_committed(value: Dictionary)
signal key_selected(index: int, key_data: Dictionary)
signal open_in_editor_requested

@export var compact_mode: bool = true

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
	min_time = minf(min_time, 0.0)
	max_time = maxf(max_time, 1.0)
	if is_equal_approx(min_value, max_value):
		min_value -= 0.5
		max_value += 0.5
	var padding: float = maxf((max_value - min_value) * 0.16, 0.08)
	_range = Rect2(min_time, min_value - padding, maxf(max_time - min_time, 0.01), (max_value - min_value) + padding * 2.0)

func _chart_rect() -> Rect2:
	var left_pad: float = 42.0 if not compact_mode else 36.0
	var right_pad: float = 12.0
	var top_pad: float = 10.0
	var bottom_pad: float = 22.0
	return Rect2(left_pad, top_pad, maxf(size.x - left_pad - right_pad, 1.0), maxf(size.y - top_pad - bottom_pad, 1.0))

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
	return origin + (dir * HANDLE_PX if is_leave else -dir * HANDLE_PX)

func _format_num(v: float) -> String:
	if absf(v) >= 100.0:
		return "%.0f" % v
	if absf(v) >= 10.0:
		return "%.1f" % v
	return "%.2f" % v

func _draw() -> void:
	draw_rect(Rect2(Vector2.ZERO, size), Color("#11141a"))
	var chart := _chart_rect()
	draw_rect(chart, Color("#151921"))

	var font := get_theme_default_font()
	var label_size: int = maxi(10, roundi(get_theme_default_font_size() * 0.82))

	# Grid + axis labels
	for i in 5:
		var f: float = float(i) / 4.0
		var gy: float = chart.position.y + chart.size.y * f
		var gx: float = chart.position.x + chart.size.x * f
		draw_line(Vector2(chart.position.x, gy), Vector2(chart.end.x, gy), Color("#232934"), 1.0)
		draw_line(Vector2(gx, chart.position.y), Vector2(gx, chart.end.y), Color("#20252f"), 1.0)
		var val_at: float = _range.end.y - f * _range.size.y
		draw_string(font, Vector2(4.0, gy + 4.0), _format_num(val_at), HORIZONTAL_ALIGNMENT_RIGHT, chart.position.x - 8.0, label_size, Color("#7d8899"))
		var time_at: float = _range.position.x + f * _range.size.x
		var tx: float = clampf(gx - 14.0, chart.position.x, chart.end.x - 28.0)
		draw_string(font, Vector2(tx, size.y - 5.0), _format_num(time_at), HORIZONTAL_ALIGNMENT_LEFT, 36.0, label_size, Color("#7d8899"))

	# Zero axis line if inside range
	if _range.position.y < 0.0 and _range.end.y > 0.0:
		var zero_y := _to_screen(_range.position.x, 0.0).y
		draw_line(Vector2(chart.position.x, zero_y), Vector2(chart.end.x, zero_y), Color("#3b4454"), 1.0)

	draw_rect(chart, Color("#2b323e"), false, 1.0)

	var keys: Array = curve_value.get("keys", [])
	if keys.is_empty():
		draw_string(font, chart.position + Vector2(10.0, chart.size.y * 0.5), "Double-click to add keyframe", HORIZONTAL_ALIGNMENT_LEFT, chart.size.x - 20.0, label_size, Color("#687282"))
		return

	# Curve polyline + subtle gradient fill
	var curve_pts := PackedVector2Array()
	var base_y := clampf(_to_screen(_range.position.x, 0.0).y, chart.position.y, chart.end.y)
	for i in keys.size() - 1:
		var a: Dictionary = keys[i]
		var b: Dictionary = keys[i + 1]
		var t0 := float(a.get("time", 0.0))
		var t1 := float(b.get("time", 0.0))
		var v0 := float(a.get("value", 0.0))
		if i == 0:
			curve_pts.append(_to_screen(t0, v0))
		for step in range(1, 33):
			var frac: float = float(step) / 32.0
			var tt: float = lerpf(t0, t1, frac)
			var vv: float = _sample_segment(a, b, frac)
			curve_pts.append(_to_screen(tt, vv))
	if keys.size() == 1:
		var only_y := _to_screen(0.0, float(keys[0].get("value", 0.0))).y
		curve_pts.append(Vector2(chart.position.x, only_y))
		curve_pts.append(Vector2(chart.end.x, only_y))

	if curve_pts.size() >= 2:
		var fill_pts := PackedVector2Array()
		fill_pts.append(Vector2(curve_pts[0].x, base_y))
		fill_pts.append_array(curve_pts)
		fill_pts.append(Vector2(curve_pts[curve_pts.size() - 1].x, base_y))
		draw_colored_polygon(fill_pts, Color(0.92, 0.65, 0.25, 0.12))
		draw_polyline(curve_pts, Color("#efaa44"), 2.2, true)

	# Tangent handles for selected Cubic key
	if _selected_key >= 0 and _selected_key < keys.size():
		var sel: Dictionary = keys[_selected_key]
		if str(sel.get("interp", "Linear")) == "Cubic":
			var center := _to_screen(float(sel.get("time", 0.0)), float(sel.get("value", 0.0)))
			if _selected_key > 0:
				var arrive_pos := _tangent_handle_pos(sel, false)
				draw_line(center, arrive_pos, Color("#38c9b0"), 1.3, true)
				draw_circle(arrive_pos, 4.5 if _hover_handle == "arrive" else 3.5, Color("#60e5ce"))
			if _selected_key < keys.size() - 1:
				var leave_pos := _tangent_handle_pos(sel, true)
				draw_line(center, leave_pos, Color("#3898ff"), 1.3, true)
				draw_circle(leave_pos, 4.5 if _hover_handle == "leave" else 3.5, Color("#6bb5ff"))

	# Keyframe handles
	for i in range(keys.size()):
		var key: Dictionary = keys[i]
		var pt := _to_screen(float(key.get("time", 0.0)), float(key.get("value", 0.0)))
		var is_sel := (i == _selected_key)
		var is_hov := (i == _hover_key)
		if is_sel:
			draw_circle(pt, 7.0, Color(0.22, 0.60, 1.0, 0.35))
			draw_circle(pt, 5.0, Color("#ffffff"))
			draw_circle(pt, 3.0, Color("#3898ff"))
		elif is_hov:
			draw_circle(pt, 5.5, Color("#ffe3a8"))
		else:
			draw_circle(pt, 4.2, Color("#f2c26b"))

	# Live hover/drag coordinate pill
	if (_drag_mode == "key" and _drag_key >= 0 and _drag_key < keys.size()) or (_hovering_chart and chart.has_point(_hover_pos)):
		var info_t: float
		var info_v: float
		if _drag_mode == "key" and _drag_key >= 0 and _drag_key < keys.size():
			info_t = float(keys[_drag_key].get("time", 0.0))
			info_v = float(keys[_drag_key].get("value", 0.0))
		else:
			var coords := _from_screen(_hover_pos)
			info_t = coords.x
			info_v = coords.y
		var text := "t %.2f  v %.2f" % [info_t, info_v]
		var txt_w := font.get_string_size(text, HORIZONTAL_ALIGNMENT_LEFT, -1, label_size).x + 10.0
		var box := Rect2(chart.end.x - txt_w - 4.0, chart.position.y + 4.0, txt_w, 16.0)
		draw_rect(box, Color(0.06, 0.08, 0.11, 0.85))
		draw_rect(box, Color("#373f4e"), false, 1.0)
		draw_string(font, box.position + Vector2(5.0, 12.0), text, HORIZONTAL_ALIGNMENT_LEFT, txt_w, label_size, Color("#d4dde8"))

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
