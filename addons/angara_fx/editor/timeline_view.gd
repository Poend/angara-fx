@tool
extends Control
## UE5 Niagara-inspired Sequencer Timeline: gutter toggles (Enable/Isolate/Count), cycle blocks, draggable duration handle, and scrubbing.

signal emitter_selected(emitter: Resource)
signal emitter_toggle_requested(emitter: Resource, enabled: bool)
signal emitter_isolate_requested(emitter: Resource)
signal loop_duration_committed(emitter: Resource, new_duration: float)
signal seek_started
signal seek_requested(time: float)

const RULER_HEIGHT: float = 28.0
const ROW_HEIGHT: float = 28.0

var rows: Array[Dictionary] = []
var range_end: float = 5.0
var playhead: float = 0.0
var selection: Array[Resource] = []
var isolated_emitters: Array[Resource] = []
var particle_counts: Dictionary = {}

var _scrubbing: bool = false
var _drag_duration_idx: int = -1
var _drag_duration_value: float = 1.0
var _hover_handle_idx: int = -1
var _hover_row_idx: int = -1

func set_rows(value: Array[Dictionary]) -> void:
	rows = value
	custom_minimum_size.y = RULER_HEIGHT + ROW_HEIGHT * maxi(rows.size(), 1)
	queue_redraw()

func set_selection(value: Array[Resource]) -> void:
	selection = value
	queue_redraw()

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
	return clampf(size.x * 0.28, 156.0, 224.0)

func time_to_x(value: float) -> float:
	return label_width() + clampf(value / range_end, 0.0, 1.0) * maxf(size.x - label_width() - 8.0, 1.0)

func x_to_time(value: float) -> float:
	return clampf((value - label_width()) / maxf(size.x - label_width() - 8.0, 1.0), 0.0, 1.0) * range_end

func _enable_rect(row_y: float) -> Rect2:
	return Rect2(8.0, row_y + 8.0, 12.0, 12.0)

func _isolate_rect(row_y: float) -> Rect2:
	return Rect2(24.0, row_y + 6.0, 16.0, 16.0)

func _first_cycle_handle_x(row_index: int) -> float:
	if row_index < 0 or row_index >= rows.size():
		return -1.0
	var row: Dictionary = rows[row_index]
	if not row.get("known", false) or not row.get("editable", false):
		return -1.0
	var dur: float = _drag_duration_value if _drag_duration_idx == row_index else float(row.get("duration", 1.0))
	if dur > range_end:
		return -1.0
	return time_to_x(dur)

func _hit_duration_handle(pos: Vector2) -> int:
	if pos.y < RULER_HEIGHT:
		return -1
	var idx := int(floor((pos.y - RULER_HEIGHT) / ROW_HEIGHT))
	if idx < 0 or idx >= rows.size():
		return -1
	var hx := _first_cycle_handle_x(idx)
	if hx > label_width() and absf(pos.x - hx) <= 6.0:
		return idx
	return -1

func _gui_input(event: InputEvent) -> void:
	if event is InputEventMouseButton and event.button_index == MOUSE_BUTTON_LEFT:
		if event.pressed:
			var handle_idx := _hit_duration_handle(event.position)
			if handle_idx >= 0:
				_drag_duration_idx = handle_idx
				_drag_duration_value = float(rows[handle_idx].get("duration", 1.0))
				emitter_selected.emit(rows[handle_idx].emitter)
				queue_redraw()
				accept_event()
				return

			var index: int = int(floor((event.position.y - RULER_HEIGHT) / ROW_HEIGHT))
			if event.position.y >= RULER_HEIGHT and index >= 0 and index < rows.size():
				var row: Dictionary = rows[index]
				var row_y: float = RULER_HEIGHT + ROW_HEIGHT * float(index)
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
			var next_row := int(floor((event.position.y - RULER_HEIGHT) / ROW_HEIGHT)) if event.position.y >= RULER_HEIGHT else -1
			if next_row >= rows.size():
				next_row = -1
			mouse_default_cursor_shape = Control.CURSOR_HSIZE if next_handle >= 0 else Control.CURSOR_ARROW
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
	var font: Font = get_theme_default_font()
	var font_size: int = maxi(10, get_theme_default_font_size() - 2)
	var left: float = label_width()
	var width: float = maxf(size.x - left - 8.0, 1.0)

	# Backgrounds (Godot 4 dark graphite)
	draw_rect(Rect2(Vector2.ZERO, size), Color("#1d2229"))
	draw_rect(Rect2(0.0, 0.0, size.x, RULER_HEIGHT), Color("#252a33"))
	draw_rect(Rect2(0.0, RULER_HEIGHT, left, size.y - RULER_HEIGHT), Color("#21262e"))
	draw_line(Vector2(left, 0.0), Vector2(left, size.y), Color("#3c434f"), 1.0)
	draw_line(Vector2(0.0, RULER_HEIGHT), Vector2(size.x, RULER_HEIGHT), Color("#3c434f"), 1.0)

	draw_string(font, Vector2(10.0, 18.0), "TRACKS", HORIZONTAL_ALIGNMENT_LEFT, left - 14.0, font_size, Color("#8e98a8"))

	# Ruler major + minor ticks
	var tick_count: int = maxi(1, int(width / 72.0))
	var raw_step: float = range_end / float(tick_count)
	var magnitude: float = pow(10.0, floor(log(raw_step) / log(10.0)))
	var tick_step: float = magnitude
	for multiplier: float in [1.0, 2.0, 5.0, 10.0]:
		if magnitude * multiplier >= raw_step:
			tick_step = magnitude * multiplier
			break

	var minor_step: float = tick_step * 0.25
	var minor_steps_total: int = int(floor(range_end / minor_step)) + 1
	for m in range(minor_steps_total):
		var mt: float = float(m) * minor_step
		var mx: float = time_to_x(mt)
		if m % 4 == 0:
			draw_line(Vector2(mx, 16.0), Vector2(mx, RULER_HEIGHT), Color("#4c5566"), 1.0)
			draw_line(Vector2(mx, RULER_HEIGHT), Vector2(mx, size.y), Color("#282d36"), 1.0)
			var label: String = (("%.2f" % mt).trim_suffix("0").trim_suffix(".") if tick_step < 1.0 else str(int(round(mt)))) + "s"
			var label_w: float = font.get_string_size(label, HORIZONTAL_ALIGNMENT_LEFT, -1, font_size).x
			var label_x: float = clampf(mx + 3.0, left + 2.0, maxf(left + 2.0, size.x - label_w - 4.0))
			draw_string(font, Vector2(label_x, 14.0), label, HORIZONTAL_ALIGNMENT_LEFT, label_w + 2.0, font_size, Color("#8e98a8"))
		else:
			draw_line(Vector2(mx, 22.0), Vector2(mx, RULER_HEIGHT), Color("#323844"), 1.0)

	# Emitter rows
	for index in range(rows.size()):
		var row: Dictionary = rows[index]
		var y: float = RULER_HEIGHT + ROW_HEIGHT * float(index)
		var is_selected: bool = row.emitter in selection
		var is_isolated: bool = row.emitter in isolated_emitters
		var is_hovered: bool = (index == _hover_row_idx)
		if is_selected:
			draw_rect(Rect2(0.0, y, size.x, ROW_HEIGHT), Color(0.28, 0.55, 0.75, 0.22))
		elif is_hovered:
			draw_rect(Rect2(0.0, y, size.x, ROW_HEIGHT), Color(1.0, 1.0, 1.0, 0.03))

		# Enable box (neutral Godot blue when enabled)
		var en_r := _enable_rect(y)
		if bool(row.enabled):
			draw_rect(en_r, Color("#478cbf"))
			draw_rect(en_r, Color("#5a9fd4"), false, 1.0)
		else:
			draw_rect(en_r, Color("#1b2027"))
			draw_rect(en_r, Color("#4c5566"), false, 1.0)

		# Isolate 'S' pill
		var iso_r := _isolate_rect(y)
		draw_rect(iso_r, Color("#c4a04e") if is_isolated else Color("#282d36"))
		draw_rect(iso_r, Color("#d4b468") if is_isolated else Color("#3c434f"), false, 1.0)
		draw_string(font, Vector2(iso_r.position.x + 4.5, iso_r.position.y + 12.0), "S", HORIZONTAL_ALIGNMENT_LEFT, 12.0, font_size, Color("#1a1e24") if is_isolated else Color("#8e98a8"))

		# Emitter name + live count chip
		var count_val: int = int(particle_counts.get(row.emitter.stable_id, particle_counts.get(row.emitter.display_name, -1)))
		var name_end: float = left - (44.0 if count_val >= 0 else 8.0)
		var name_col: Color = Color("#d8dee9") if bool(row.enabled) else Color("#646e7e")
		draw_string(font, Vector2(46.0, y + 18.0), str(row.emitter.display_name), HORIZONTAL_ALIGNMENT_LEFT, maxf(name_end - 46.0, 20.0), font_size, name_col)
		if count_val >= 0:
			var cnt_txt := str(count_val)
			var chip_r := Rect2(left - 40.0, y + 6.0, 34.0, 16.0)
			draw_rect(chip_r, Color("#282d36"))
			draw_string(font, Vector2(chip_r.position.x + 2.0, chip_r.position.y + 12.0), cnt_txt, HORIZONTAL_ALIGNMENT_RIGHT, 30.0, font_size - 1, Color("#8e98a8"))

		# Track cycles
		if not bool(row.get("known", false)):
			draw_string(font, Vector2(left + 6.0, y + 18.0), str(row.caption), HORIZONTAL_ALIGNMENT_LEFT, width - 12.0, font_size, Color("#8e98a8"))
		else:
			var duration: float = _drag_duration_value if _drag_duration_idx == index else float(row.duration)
			var active_bar: bool = bool(row.runnable) and bool(row.enabled)
			var fill_col: Color = Color("#2a4763") if active_bar else Color("#2b303a")
			var top_col: Color = Color("#478cbf") if active_bar else Color("#4c5566")
			var cycles: int = int(ceil(range_end / duration)) if bool(row.loop) else 1
			if cycles > 256 or duration / range_end * width < 3.0:
				var band := Rect2(left, y + 4.0, width, ROW_HEIGHT - 8.0)
				draw_rect(band, fill_col)
				draw_rect(Rect2(band.position.x, band.position.y, band.size.x, 2.0), top_col)
			else:
				for cycle in range(cycles):
					var begin: float = time_to_x(float(cycle) * duration)
					var end: float = time_to_x(float(cycle + 1) * duration)
					var bw: float = maxf(end - begin - 2.0, 2.0)
					var bar := Rect2(begin + 1.0, y + 4.0, bw, ROW_HEIGHT - 8.0)
					var cycle_fill := fill_col if cycle == 0 else Color(fill_col.r, fill_col.g, fill_col.b, 0.58)
					draw_rect(bar, cycle_fill)
					draw_rect(Rect2(bar.position.x, bar.position.y, bar.size.x, 2.0), top_col)
					draw_rect(bar, Color(top_col.r, top_col.g, top_col.b, 0.35), false, 1.0)
					if cycle == 0 and bool(row.editable):
						var hx := end
						var hot := (_drag_duration_idx == index or _hover_handle_idx == index)
						draw_line(Vector2(hx - 1.0, y + 4.0), Vector2(hx - 1.0, y + ROW_HEIGHT - 4.0), Color("#ffd782") if hot else Color(1, 1, 1, 0.35), 3.0 if hot else 1.5)
			var caption: String = ("↻ " if bool(row.loop) else "1× ") + String.num(duration, 2) + " s"
			if not bool(row.runnable):
				caption += " · inactive"
			draw_string(font, Vector2(left + 7.0, y + 18.0), caption, HORIZONTAL_ALIGNMENT_LEFT, width - 14.0, font_size, Color("#d8dee9") if active_bar else Color("#8e98a8"))
		draw_line(Vector2(0.0, y + ROW_HEIGHT), Vector2(size.x, y + ROW_HEIGHT), Color("#282d36"), 1.0)

	# Playhead + top scrub cap (Godot blue)
	var cursor_x: float = time_to_x(playhead)
	draw_line(Vector2(cursor_x, 19.0), Vector2(cursor_x, size.y), Color("#5a9fd4"), 2.0)
	draw_colored_polygon(PackedVector2Array([
		Vector2(cursor_x - 5.0, 12.0),
		Vector2(cursor_x + 5.0, 12.0),
		Vector2(cursor_x + 5.0, 18.0),
		Vector2(cursor_x, 23.0),
		Vector2(cursor_x - 5.0, 18.0),
	]), Color("#5a9fd4"))

	if _scrubbing:
		var tip := "%.3f s" % playhead
		var tw := font.get_string_size(tip, HORIZONTAL_ALIGNMENT_LEFT, -1, font_size).x + 8.0
		var tx := clampf(cursor_x - tw * 0.5, left + 2.0, size.x - tw - 2.0)
		draw_rect(Rect2(tx, 2.0, tw, 15.0), Color("#1a1e24"))
		draw_rect(Rect2(tx, 2.0, tw, 15.0), Color("#5a9fd4"), false, 1.0)
		draw_string(font, Vector2(tx + 4.0, 13.0), tip, HORIZONTAL_ALIGNMENT_LEFT, tw, font_size, Color("#d8dee9"))
