@tool
extends Control
## Emitter tracks with a sticky time ruler, inline controls and draggable cycle boundaries.

signal emitter_selected(emitter: Resource)
signal emitter_toggle_requested(emitter: Resource, enabled: bool)
signal emitter_isolate_requested(emitter: Resource)
signal loop_duration_committed(emitter: Resource, new_duration: float)
signal seek_started
signal seek_requested(time: float)

const Studio = preload("res://addons/angara_fx/editor/niagara_theme.gd")
const Scale = preload("res://addons/angara_fx/editor/plot_scale.gd")
const WRAP := TextServer.BREAK_MANDATORY | TextServer.BREAK_WORD_BOUND | TextServer.BREAK_ADAPTIVE
const RULER_HEIGHT: float = 30.0
const ROW_HEIGHT: float = 28.0

var rows: Array[Dictionary] = []
var range_end: float = 5.0
var playhead: float = 0.0
var selection: Array[Resource] = []
var isolated_emitters: Array[Resource] = []
var particle_counts: Dictionary = {}

var _tops := PackedFloat32Array()
var _label_extent := 0.0
var _scroll: ScrollContainer
var _scrubbing: bool = false
var _drag_duration_idx: int = -1
var _drag_duration_value: float = 1.0
var _hover_handle_idx: int = -1
var _hover_row_idx: int = -1

func _ready() -> void:
	_scroll = get_parent() as ScrollContainer
	if _scroll != null:
		_scroll.get_v_scroll_bar().value_changed.connect(func(_offset): queue_redraw())
		_scroll.get_v_scroll_bar().changed.connect(_show_selection, CONNECT_DEFERRED)
		_scroll.resized.connect(_measure_rows)
		_scroll.resized.connect(_show_selection, CONNECT_DEFERRED)
	resized.connect(_measure_rows)
	visibility_changed.connect(_show_selection, CONNECT_DEFERRED)
	_measure_rows()

func set_rows(value: Array[Dictionary]) -> void:
	rows = value
	_drag_duration_idx = -1
	_measure_rows()

func _font_size() -> int:
	return maxi(Studio.CAPTION, get_theme_default_font_size() - 1)

func _name_width() -> float:
	return maxf(16.0, label_width() - 96.0)

func _measure_rows() -> void:
	var height := ROW_HEIGHT
	if is_instance_valid(_scroll):
		var room := _scroll.size.y - RULER_HEIGHT
		if room >= ROW_HEIGHT:
			height = minf(36.0, floorf(room / floorf(room / ROW_HEIGHT)))
	var font := get_theme_default_font()
	# A long imported name can borrow width from the track without squeezing out its ruler.
	_label_extent = 0.0
	for row in rows:
		var width := font.get_string_size(row.emitter.display_name, HORIZONTAL_ALIGNMENT_LEFT, -1, _font_size()).x
		_label_extent = maxf(_label_extent, ceilf(width / 3.0) + 108)
	var y := RULER_HEIGHT
	var largest_name := 0.0
	_tops.clear()
	_tops.append(y)
	for row in rows:
		var extent := font.get_multiline_string_size(row.emitter.display_name, HORIZONTAL_ALIGNMENT_LEFT, _name_width(), _font_size(), -1, WRAP)
		var name_height := ceilf(extent.y) + 8.0
		largest_name = maxf(largest_name, name_height)
		y += maxf(height, name_height)
		_tops.append(y)
	if is_instance_valid(_scroll):
		_scroll.custom_minimum_size.y = clampf(RULER_HEIGHT + largest_name, 94.0, 156.0)
	custom_minimum_size.y = maxf(y, RULER_HEIGHT + ROW_HEIGHT)
	queue_redraw()

func _ruler_top() -> float:
	return float(_scroll.scroll_vertical) if is_instance_valid(_scroll) else 0.0

func _row_at(y: float) -> int:
	if y < _ruler_top() + RULER_HEIGHT:
		return -1
	for index in rows.size():
		if y < _tops[index + 1]:
			return index
	return -1

func _control_top(index: int) -> float:
	return roundf((_tops[index] + _tops[index + 1] - ROW_HEIGHT) * 0.5)

func set_selection(value: Array[Resource]) -> void:
	var changed := selection != value
	selection = value.duplicate()
	if changed and not selection.is_empty():
		_show_selection.call_deferred()
	queue_redraw()

func _show_selection() -> void:
	if not is_instance_valid(_scroll) or selection.is_empty() or not is_visible_in_tree():
		return
	for index in rows.size():
		if rows[index].emitter == selection.back():
			var too_tall := _tops[index + 1] - _tops[index] > _scroll.size.y - RULER_HEIGHT
			if too_tall or _tops[index] < _ruler_top() + RULER_HEIGHT:
				_scroll.scroll_vertical = roundi(_tops[index] - RULER_HEIGHT)
			elif _tops[index + 1] > _ruler_top() + _scroll.size.y:
				_scroll.scroll_vertical = ceili(_tops[index + 1] - _scroll.size.y)
			break

func set_isolated_emitters(value: Array[Resource]) -> void:
	isolated_emitters = value
	queue_redraw()

func set_particle_counts(counts: Dictionary) -> void:
	if counts != particle_counts:
		particle_counts = counts.duplicate()
		queue_redraw()

func set_time(value: float) -> void:
	if not is_equal_approx(value, playhead):
		playhead = value
		queue_redraw()

func set_range(value: float) -> void:
	range_end = maxf(value, 0.1)
	queue_redraw()

func label_width() -> float:
	var base := clampf(roundf(size.x * 0.32), minf(size.x * 0.55, 176.0), 268.0)
	return maxf(base, minf(_label_extent, floorf(size.x * 0.60)))

func time_to_x(value: float) -> float:
	return label_width() + clampf(value / range_end, 0.0, 1.0) * maxf(size.x - label_width() - 8.0, 1.0)

func x_to_time(value: float) -> float:
	return clampf((value - label_width()) / maxf(size.x - label_width() - 8.0, 1.0), 0.0, 1.0) * range_end

func _enable_rect(row_y: float) -> Rect2:
	return Rect2(6.0, row_y + 6.0, 16.0, 16.0)

func _isolate_rect(row_y: float) -> Rect2:
	return Rect2(26.0, row_y + 4.0, 20.0, 20.0)

func _duration(row: Dictionary) -> float:
	return float(row.get("authored_duration", row.get("duration", 1.0)))

func _first_cycle_handle_x(row_index: int) -> float:
	if row_index < 0 or row_index >= rows.size():
		return -1.0
	var row: Dictionary = rows[row_index]
	if not row.get("known", false) or not row.get("editable", false):
		return -1.0
	var dur: float = _drag_duration_value if _drag_duration_idx == row_index else _duration(row)
	if dur > range_end:
		return -1.0
	return time_to_x(dur)

func _hit_duration_handle(pos: Vector2) -> int:
	var idx := _row_at(pos.y)
	var hx := _first_cycle_handle_x(idx)
	return idx if pos.x >= label_width() and hx > label_width() and absf(pos.x - hx) <= 5.0 else -1

func _gui_input(event: InputEvent) -> void:
	if event is InputEventMouseButton and event.button_index == MOUSE_BUTTON_LEFT:
		if event.pressed:
			var handle_idx := _hit_duration_handle(event.position)
			if handle_idx >= 0:
				_drag_duration_idx = handle_idx
				_drag_duration_value = _duration(rows[handle_idx])
				emitter_selected.emit(rows[handle_idx].emitter)
				queue_redraw()
				accept_event()
				return

			var index := _row_at(event.position.y)
			if event.position.y >= RULER_HEIGHT and index >= 0 and index < rows.size():
				var row: Dictionary = rows[index]
				var row_y := _control_top(index)
				if _enable_rect(row_y).grow(3.0).has_point(event.position):
					emitter_toggle_requested.emit(row.emitter, not bool(row.enabled))
					accept_event()
					return
				if _isolate_rect(row_y).grow(2.0).has_point(event.position):
					emitter_isolate_requested.emit(row.emitter)
					accept_event()
					return
				emitter_selected.emit(row.emitter)
			if event.position.x >= label_width():
				_scrubbing = true
				seek_started.emit()
				seek_requested.emit(x_to_time(event.position.x))
		else:
			if _drag_duration_idx >= 0 and _drag_duration_idx < rows.size():
				var row: Dictionary = rows[_drag_duration_idx]
				loop_duration_committed.emit(row.emitter, snappedf(_drag_duration_value, 0.01))
			_drag_duration_idx = -1
			_scrubbing = false
			queue_redraw()
		accept_event()
	elif event is InputEventMouseMotion:
		if _drag_duration_idx >= 0:
			if not (event.button_mask & MOUSE_BUTTON_MASK_LEFT):
				_drag_duration_idx = -1
				queue_redraw()
				return
			_drag_duration_value = maxf(0.05, x_to_time(event.position.x))
			queue_redraw()
			accept_event()
		elif _scrubbing:
			if not (event.button_mask & MOUSE_BUTTON_MASK_LEFT):
				_scrubbing = false
				queue_redraw()
				return
			seek_requested.emit(x_to_time(event.position.x))
			accept_event()
		else:
			var next_handle := _hit_duration_handle(event.position)
			var next_row := _row_at(event.position.y)
			mouse_default_cursor_shape = Control.CURSOR_HSIZE if next_handle >= 0 else (Control.CURSOR_POINTING_HAND if next_row >= 0 else Control.CURSOR_ARROW)
			if next_handle != _hover_handle_idx or next_row != _hover_row_idx:
				_hover_handle_idx = next_handle
				_hover_row_idx = next_row
				queue_redraw()

func _notification(what: int) -> void:
	if what == NOTIFICATION_MOUSE_EXIT:
		_hover_handle_idx = -1
		_hover_row_idx = -1
		mouse_default_cursor_shape = Control.CURSOR_ARROW
		queue_redraw()

func _draw() -> void:
	if _tops.size() != rows.size() + 1:
		return
	var left := label_width()
	var w := time_to_x(range_end) - left
	var offset := _ruler_top()
	var bottom := minf(size.y, offset + _scroll.size.y) if is_instance_valid(_scroll) else size.y
	var cursor := roundf(time_to_x(playhead))
	draw_rect(Rect2(Vector2.ZERO, size), Studio.BG_RECESSED)
	draw_rect(Rect2(0.0, 0.0, left, size.y), Studio.BG_HEADER)
	var step := Scale.interval(range_end, w, 60.0)
	var ticks := floori(range_end / step + 0.00001)
	for tick in range(ticks + 1):
		var x := roundf(time_to_x(tick * step))
		draw_line(Vector2(x, offset), Vector2(x, bottom), Studio.BORDER_SUBTLE, 1.0)
	if rows.is_empty():
		draw_string(get_theme_default_font(), Vector2(8, RULER_HEIGHT + 20), "No emitters yet", HORIZONTAL_ALIGNMENT_LEFT, left - 12, _font_size(), Studio.TEXT_MUTED)
	for index in rows.size():
		if _tops[index + 1] <= offset + RULER_HEIGHT or _tops[index] >= bottom:
			continue
		_draw_row(index, cursor)
	draw_line(Vector2(left, offset), Vector2(left, bottom), Studio.BORDER_NORMAL)
	draw_line(Vector2(cursor, offset + RULER_HEIGHT), Vector2(cursor, bottom), Studio.SELECT_ACCENT, 1.5)
	_draw_ruler(offset, step, ticks, cursor)

func _draw_ruler(y: float, step: float, ticks: int, cursor: float) -> void:
	var font := Studio.numbers()
	var left := label_width()
	var fs := _font_size()
	var base := y + RULER_HEIGHT
	draw_rect(Rect2(0, y, size.x, RULER_HEIGHT), Studio.BG_HEADER)
	draw_string(get_theme_default_font(), Vector2(8, y + 19), "Emitters", HORIZONTAL_ALIGNMENT_LEFT, left - 12, fs, Studio.TEXT_SECONDARY)
	draw_line(Vector2(0, base), Vector2(size.x, base), Studio.BORDER_NORMAL)
	var prev_end := left
	for tick in range((ticks + 1) * 4):
		var time := tick * step * 0.25
		if time > range_end + 0.00001:
			break
		var x := roundf(time_to_x(time))
		var major := tick % 4 == 0
		draw_line(Vector2(x, base - (9.0 if major else 4.0)), Vector2(x, base), Studio.BORDER_STRONG if major else Studio.BORDER_NORMAL)
		if not major:
			continue
		var value := Scale.label(time, step) + "s"
		var span := Scale.width(font, value, fs)
		var start := clampf(x - span * 0.5, left + 2, size.x - 4 - span)
		if start >= prev_end:
			draw_string(font, Vector2(start, y + 15), value, HORIZONTAL_ALIGNMENT_LEFT, -1, fs, Studio.TEXT_SECONDARY)
			prev_end = start + span + 8
	draw_colored_polygon(PackedVector2Array([
		Vector2(cursor - 5, base - 12), Vector2(cursor + 5, base - 12),
		Vector2(cursor + 5, base - 5), Vector2(cursor, base + 1), Vector2(cursor - 5, base - 5)
	]), Studio.SELECT_ACCENT)
	if _scrubbing or _drag_duration_idx >= 0:
		var reading := "%.3f s" % (_drag_duration_value if _drag_duration_idx >= 0 else playhead)
		draw_rect(Rect2(0, y, left, RULER_HEIGHT - 1), Studio.CAT_SYSTEM_BG)
		draw_string(font, Vector2(8, y + 19), reading, HORIZONTAL_ALIGNMENT_LEFT, -1, fs, Studio.SELECT_ACCENT)

func _draw_row(index: int, cursor: float) -> void:
	var row: Dictionary = rows[index]
	var top := _tops[index]
	var height := _tops[index + 1] - top
	var mid := _control_top(index)
	var left := label_width()
	var selected: bool = row.emitter in selection
	var solo: bool = row.emitter in isolated_emitters
	var font := get_theme_default_font()
	var fs := _font_size()
	if selected or index == _hover_row_idx:
		draw_rect(Rect2(0, top, size.x, height), Studio.SELECT_BG if selected else Studio.BG_HOVER)
	var ink := Studio.TEXT_PRIMARY if row.enabled else Studio.TEXT_MUTED
	var toggle := Studio.icon("check" if row.enabled else "unchecked", Studio.SELECT_ACCENT if row.enabled else Studio.TEXT_MUTED)
	draw_texture(toggle, _enable_rect(mid).position)
	var solo_area := _isolate_rect(mid)
	draw_style_box(Studio.flat_box(Studio.ISOLATED if solo else Studio.BG_PANEL, 4), solo_area)
	draw_string(Studio.numbers(), solo_area.position + Vector2(0, 14), "S", HORIZONTAL_ALIGNMENT_CENTER, solo_area.size.x, Studio.CAPTION, Studio.ON_PRIMARY if solo else Studio.TEXT_SECONDARY)
	var caption: String = row.emitter.display_name
	var extent := font.get_multiline_string_size(caption, HORIZONTAL_ALIGNMENT_LEFT, _name_width(), fs, -1, WRAP)
	var name_y := top + floorf((height - extent.y) * 0.5) + font.get_ascent(fs)
	draw_multiline_string(font, Vector2(52, name_y), caption, HORIZONTAL_ALIGNMENT_LEFT, _name_width(), fs, -1, ink, WRAP)
	var count := int(particle_counts.get(row.emitter.stable_id, particle_counts.get(row.emitter.display_name, -1)))
	if count >= 0:
		var count_text := str(count) if count < 100000 else "%dk" % int(round(count / 1000.0))
		draw_string(Studio.numbers(), Vector2(left - 42, mid + 18), count_text, HORIZONTAL_ALIGNMENT_RIGHT, 36, Studio.CAPTION, Studio.TEXT_SECONDARY)
	_draw_duration(index, mid, cursor)
	draw_line(Vector2(0, top + height), Vector2(size.x, top + height), Studio.BORDER_SUBTLE)

func _draw_duration(index: int, y: float, cursor: float) -> void:
	var row: Dictionary = rows[index]
	var left := label_width()
	var end := time_to_x(range_end)
	var font := Studio.numbers()
	var handle := _first_cycle_handle_x(index)
	var text := "Timing unknown"
	var ink := Studio.TEXT_MUTED
	if row.known and _duration(row) > 0.0:
		var duration := _drag_duration_value if _drag_duration_idx == index else _duration(row)
		var active: bool = row.runnable and row.enabled
		var edge := Studio.SELECT_ACCENT if active else Studio.BORDER_STRONG
		var fill := Studio.CAT_SYSTEM_BG if active else Studio.BG_HEADER
		var loops := int(row.get("loop_count", 0 if row.loop else 1))
		var cycles := ceili(range_end / duration)
		if loops > 0:
			cycles = mini(cycles, loops)
		# Display a single continuous band for sub-pixel cycles.
		if cycles > 256 or (cycles > 1 and time_to_x(duration) - left < 4.0):
			var band_end := time_to_x(cycles * duration)
			draw_rect(Rect2(left, y + 4, band_end - left, 20), fill)
			draw_line(Vector2(left, y + 4), Vector2(band_end, y + 4), edge, 2)
		else:
			for i in cycles:
				var a := time_to_x(i * duration)
				var b := time_to_x((i + 1) * duration)
				var band := Rect2(a + 1, y + 3, maxf(1.0, b - a - 2), 22)
				draw_rect(band, fill.lightened(0.08) if i == 0 else fill)
				draw_rect(Rect2(band.position, Vector2(band.size.x, 2)), edge if i == 0 else edge.darkened(0.3))
		if handle > 0.0:
			var hot := index in [_drag_duration_idx, _hover_handle_idx]
			draw_line(Vector2(handle - 1, y + 3), Vector2(handle - 1, y + 25), Studio.STATUS_WARN if hot else Studio.SELECT_ACCENT, 3.0 if hot else 2.0)
		text = ("Loop " if loops == 0 else ("×%d " % loops if loops > 1 else "")) + String.num(duration, 2) + " s"
		if not row.runnable:
			text += " · inactive"
		ink = Studio.TEXT_PRIMARY if active else Studio.TEXT_SECONDARY
	else:
		var mode := str(row.get("caption", "")).get_slice(" · ", 1)
		if not mode.is_empty():
			text += " · " + mode
		draw_dashed_line(Vector2(left + 4, y + 14), Vector2(end, y + 14), Studio.BORDER_NORMAL, 1, 4)
	# Keep text out of the playhead and duration grip, even while scrubbing.
	var fs := _font_size()
	var width := Scale.width(font, text, fs)
	var x := left + 6
	for obstacle in [minf(cursor, handle), maxf(cursor, handle)]:
		if obstacle >= x - 4 and obstacle < x + width + 4:
			x = obstacle + 6
	if x + width > end - 2:
		return
	if not row.known:
		draw_rect(Rect2(x - 3, y + 2, width + 6, 24), Studio.SELECT_BG if row.emitter in selection else (Studio.BG_HOVER if index == _hover_row_idx else Studio.BG_RECESSED))
	draw_string(font, Vector2(x, y + 18), text, HORIZONTAL_ALIGNMENT_LEFT, -1, fs, ink)
