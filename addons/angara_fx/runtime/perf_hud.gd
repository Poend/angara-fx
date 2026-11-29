extends CanvasLayer
## Angara FX Performance HUD (autoload AngaraPerfHud).
## Hidden by default (zero overhead when off). Toggle with key [1].

const UPDATE_INTERVAL := 0.25
const RING_SIZE := 120

var _panel: PanelContainer = null
var _label: RichTextLabel = null
var _accum_time := 0.0
var _frame_times_ms := PackedFloat32Array()
var _ring_idx := 0
var _ring_count := 0

var _spec_cpu := ""
var _spec_gpu := ""
var _spec_ram := ""
var _spec_os := ""
var _has_native_perf := false

func _ready() -> void:
	layer = 120
	visible = false
	set_process(false)
	if Engine.is_editor_hint():
		set_process_input(false)
		return
	_has_native_perf = ClassDB.class_exists(&"NBNativePerfMonitor")
	_frame_times_ms.resize(RING_SIZE)
	_cache_specs()
	_build_ui()

func _cache_specs() -> void:
	var cpu_name := OS.get_processor_name().strip_edges()
	if cpu_name.is_empty():
		cpu_name = "Unknown CPU"
	_spec_cpu = "%s (%d threads)" % [cpu_name, OS.get_processor_count()]

	var gpu_name := RenderingServer.get_video_adapter_name().strip_edges()
	var api_ver := RenderingServer.get_video_adapter_api_version().strip_edges()
	if gpu_name.is_empty():
		gpu_name = "Unknown GPU"
	_spec_gpu = "%s (Vulkan %s)" % [gpu_name, api_ver] if not api_ver.is_empty() else gpu_name

	var mem_info: Dictionary = OS.get_memory_info()
	var phys_bytes := float(mem_info.get("physical", 0.0))
	_spec_ram = "%.1f GB" % (phys_bytes / 1073741824.0) if phys_bytes > 0.0 else "N/A"
	_spec_os = "%s %s" % [OS.get_name(), OS.get_version()]

func _build_ui() -> void:
	var root_ctrl := Control.new()
	root_ctrl.name = "PerfHudRoot"
	root_ctrl.set_anchors_preset(Control.PRESET_FULL_RECT)
	root_ctrl.mouse_filter = Control.MOUSE_FILTER_IGNORE
	add_child(root_ctrl)

	_panel = PanelContainer.new()
	_panel.name = "PerfPanel"
	_panel.mouse_filter = Control.MOUSE_FILTER_IGNORE
	_panel.anchor_left = 1.0
	_panel.anchor_right = 1.0
	_panel.anchor_top = 0.0
	_panel.anchor_bottom = 0.0
	_panel.offset_left = -456.0
	_panel.offset_right = -14.0
	_panel.offset_top = 14.0
	_panel.offset_bottom = 14.0
	_panel.grow_horizontal = Control.GROW_DIRECTION_BEGIN
	_panel.grow_vertical = Control.GROW_DIRECTION_END

	var style := StyleBoxFlat.new()
	style.bg_color = Color(0.04, 0.055, 0.08, 0.84)
	style.border_color = Color(0.28, 0.72, 0.92, 0.55)
	style.border_width_left = 1
	style.border_width_top = 1
	style.border_width_right = 1
	style.border_width_bottom = 1
	style.corner_radius_top_left = 8
	style.corner_radius_top_right = 8
	style.corner_radius_bottom_left = 8
	style.corner_radius_bottom_right = 8
	style.content_margin_left = 12
	style.content_margin_right = 12
	style.content_margin_top = 10
	style.content_margin_bottom = 10
	_panel.add_theme_stylebox_override("panel", style)
	root_ctrl.add_child(_panel)

	_label = RichTextLabel.new()
	_label.name = "PerfText"
	_label.bbcode_enabled = true
	_label.fit_content = true
	_label.scroll_active = false
	_label.autowrap_mode = TextServer.AUTOWRAP_OFF
	_label.custom_minimum_size = Vector2(420, 0)
	_label.mouse_filter = Control.MOUSE_FILTER_IGNORE
	_label.add_theme_font_size_override("normal_font_size", 13)
	_label.add_theme_font_size_override("mono_font_size", 13)
	_label.add_theme_font_size_override("bold_font_size", 13)
	_label.add_theme_color_override("default_color", Color(0.90, 0.94, 0.98))
	_panel.add_child(_label)

func _input(event: InputEvent) -> void:
	if Engine.is_editor_hint():
		return
	if event is InputEventKey:
		var ke := event as InputEventKey
		if ke.pressed and not ke.echo and ke.keycode == KEY_1:
			set_hud_enabled(not visible)

func set_hud_enabled(enabled: bool) -> void:
	visible = enabled
	set_process(enabled)
	var vp := get_viewport()
	if vp != null:
		RenderingServer.viewport_set_measure_render_time(vp.get_viewport_rid(), enabled)
	if enabled:
		_accum_time = UPDATE_INTERVAL
		_ring_idx = 0
		_ring_count = 0
		if _has_native_perf:
			ClassDB.class_call_static(&"NBNativePerfMonitor", &"sample")
		_refresh_text()

func _process(delta: float) -> void:
	if not visible:
		return
	var dt_ms := clampf(delta * 1000.0, 0.01, 500.0)
	_frame_times_ms[_ring_idx] = dt_ms
	_ring_idx = (_ring_idx + 1) % RING_SIZE
	if _ring_count < RING_SIZE:
		_ring_count += 1
	_accum_time += delta
	if _accum_time >= UPDATE_INTERVAL:
		_accum_time = 0.0
		_refresh_text()

static func _msaa_label(m: Viewport.MSAA) -> String:
	match m:
		Viewport.MSAA_2X: return "2x"
		Viewport.MSAA_4X: return "4x"
		Viewport.MSAA_8X: return "8x"
		_: return "Off"

static func _vsync_label(v: DisplayServer.VSyncMode) -> String:
	match v:
		DisplayServer.VSYNC_ENABLED: return "On"
		DisplayServer.VSYNC_ADAPTIVE: return "Adaptive"
		DisplayServer.VSYNC_MAILBOX: return "Mailbox"
		_: return "Off"

func _refresh_text() -> void:
	if _label == null:
		return
	var cur_fps := float(Engine.get_frames_per_second())
	var cur_ms := (1000.0 / cur_fps) if cur_fps > 0.0 else 0.0
	var avg_fps := cur_fps
	var min_fps := cur_fps
	var low1_fps := cur_fps
	if _ring_count > 0:
		var arr: Array[float] = []
		arr.resize(_ring_count)
		var sum_ms := 0.0
		var max_ms := 0.0
		for i in range(_ring_count):
			var v := _frame_times_ms[i]
			arr[i] = v
			sum_ms += v
			if v > max_ms:
				max_ms = v
		arr.sort()
		var p99_idx := mini(_ring_count - 1, int(ceil(float(_ring_count) * 0.99)) - 1)
		var p99_ms := maxf(arr[maxi(p99_idx, 0)], 0.01)
		avg_fps = 1000.0 / maxf(sum_ms / float(_ring_count), 0.01)
		min_fps = 1000.0 / maxf(max_ms, 0.01)
		low1_fps = 1000.0 / p99_ms
		cur_ms = arr[_ring_count - 1] if _ring_count == 1 else (sum_ms / float(_ring_count))

	var vp := get_viewport()
	var win_size := DisplayServer.window_get_size()
	var vp_size := vp.get_visible_rect().size if vp != null else Vector2(win_size)
	var res_str := "%dx%d" % [win_size.x, win_size.y] if (win_size.x > 0 and win_size.y > 0) else ("%dx%d" % [int(vp_size.x), int(vp_size.y)])
	var scale_3d := vp.scaling_3d_scale if vp != null else 1.0
	var msaa := _msaa_label(vp.msaa_3d) if vp != null else "Off"
	var vsync := _vsync_label(DisplayServer.window_get_vsync_mode())

	var gpu_ms := 0.0
	var cpu_render_ms := 0.0
	if vp != null:
		var rid := vp.get_viewport_rid()
		gpu_ms = RenderingServer.viewport_get_measured_render_time_gpu(rid)
		cpu_render_ms = RenderingServer.viewport_get_measured_render_time_cpu(rid)

	var proc_ms := Performance.get_monitor(Performance.TIME_PROCESS) * 1000.0
	var phys_ms := Performance.get_monitor(Performance.TIME_PHYSICS_PROCESS) * 1000.0
	var draw_calls := int(Performance.get_monitor(Performance.RENDER_TOTAL_DRAW_CALLS_IN_FRAME))
	var primitives := int(Performance.get_monitor(Performance.RENDER_TOTAL_PRIMITIVES_IN_FRAME))
	var godot_vram_mb := Performance.get_monitor(Performance.RENDER_VIDEO_MEM_USED) / 1048576.0

	var hw: Dictionary = {}
	if _has_native_perf:
		hw = ClassDB.class_call_static(&"NBNativePerfMonitor", &"sample")

	var gpu_pct := float(hw.get("gpu_util_pct", -1.0))
	if gpu_pct < 0.0 and cur_ms > 0.01 and gpu_ms > 0.0:
		gpu_pct = clampf((gpu_ms / cur_ms) * 100.0, 0.0, 100.0)
	var gpu_pct_str := ("%.0f%%" % gpu_pct) if gpu_pct >= 0.0 else "N/A"

	var cpu_sys := float(hw.get("cpu_system_pct", -1.0))
	var cpu_proc := float(hw.get("cpu_process_pct", -1.0))
	var cpu_pct_str := ""
	if cpu_proc >= 0.0 and cpu_sys >= 0.0:
		cpu_pct_str = "Proc %.0f%%  |  Sys %.0f%%" % [cpu_proc, cpu_sys]
	elif cpu_sys >= 0.0:
		cpu_pct_str = "Sys %.0f%%" % cpu_sys
	else:
		cpu_pct_str = "N/A"

	var vram_used := float(hw.get("vram_used_mb", -1.0))
	var vram_budget := float(hw.get("vram_budget_mb", -1.0))
	var vram_str := ""
	if vram_used >= 0.0 and vram_budget > 0.0:
		vram_str = "%.0f / %.0f MB (Godot %.0f MB)" % [vram_used, vram_budget, godot_vram_mb]
	else:
		vram_str = "%.0f MB (Godot)" % godot_vram_mb

	var disp_fps := cur_fps if (cur_fps > 0.0 and (_ring_count < 10 or absf(cur_fps - avg_fps) <= avg_fps * 0.5)) else avg_fps
	var fps_col := "#6BFF95" if disp_fps >= 60.0 else ("#FFD166" if disp_fps >= 30.0 else "#FF6B6B")
	var txt := "[b][color=#7FE8FF]PERFORMANCE HUD[/color][/b]  [color=#8A99AD](клавиша 1 — скрыть)[/color]\n"
	txt += "[code]"
	txt += "[color=#88C0D0]FPS   [/color] [b][color=%s]%5.0f[/color][/b]  (%5.2f ms)  avg %4.0f | min %4.0f | 1%% %4.0f\n" % [fps_col, disp_fps, cur_ms, avg_fps, min_fps, low1_fps]
	txt += "[color=#88C0D0]RES   [/color] %s  |  Scale %.0f%%  |  MSAA %s  |  VSync %s\n" % [res_str, scale_3d * 100.0, msaa, vsync]
	txt += "[color=#88C0D0]GPU   [/color] Load %s  |  Frame %5.2f ms  |  Draws %d  |  Tris %d\n" % [gpu_pct_str, gpu_ms, draw_calls, primitives]
	txt += "[color=#88C0D0]VRAM  [/color] %s\n" % vram_str
	txt += "[color=#88C0D0]CPU   [/color] %s\n" % cpu_pct_str
	txt += "       Render %4.2f ms  |  Proc %4.2f ms  |  Phys %4.2f ms\n" % [cpu_render_ms, proc_ms, phys_ms]
	txt += "[color=#4E5D70]------------------------------------------------------[/color]\n"
	txt += "[color=#88C0D0]SPECS [/color] %s\n" % _spec_gpu
	txt += "       %s\n" % _spec_cpu
	txt += "       RAM %s  |  OS %s" % [_spec_ram, _spec_os]
	txt += "[/code]"
	_label.text = txt
