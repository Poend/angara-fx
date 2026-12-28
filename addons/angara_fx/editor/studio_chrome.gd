@tool
extends VBoxContainer
## Owns workspace navigation and responsive presentation. Document actions stay in Workspace.

const Studio = preload("res://addons/angara_fx/editor/niagara_theme.gd")
const HINT := "Space  Play     R  Restart     F  Frame"
const SECTIONS := ["Preview", "Overview", "Inspector"]

@onready var workspace = get_parent()
var _narrow_panel := 1
var _panels := [true, true, true]
var _compact := false
var _single_panel := false
var _fps_clock := 0.0
var _diagnostic_label := "Ready"
var _diagnostic_count := 0
var _last_hover: WeakRef
var _initialized := false

func setup() -> void:
	%Welcome.create_requested.connect(workspace._new_effect)
	%Welcome.open_requested.connect(func(): %OpenEffect.pressed.emit())
	%Welcome.import_requested.connect(_import)
	%ToolbarPlay.pressed.connect(workspace._toggle_play)
	%ToolbarRestart.pressed.connect(workspace._restart)
	%ToolbarFrame.pressed.connect(workspace.frame_effect)
	%FileMenu.get_popup().about_to_popup.connect(_file_actions)
	%FileMenu.get_popup().id_pressed.connect(_file_action)
	%ViewMenu.get_popup().about_to_popup.connect(_view_actions)
	%ViewMenu.get_popup().id_pressed.connect(_view_action)
	%StepBack.pressed.connect(workspace._step_back)
	%CardPrev.pressed.connect(func(): %Overview.browse(-1))
	%CardNext.pressed.connect(func(): %Overview.browse(1))
	%OverviewZoom.pressed.connect(func(): %Overview.reset_view())
	for index in SECTIONS.size():
		var button := Button.new()
		button.text = SECTIONS[index]
		button.toggle_mode = true
		button.pressed.connect(select_panel.bind(index))
		Studio.apply_ghost_button(button)
		%PanelSwitcher.add_child(button)
	for divider: VSeparator in [%Sep1, %Sep2, %HistorySeparator, %PlaybackSeparator]:
		divider.custom_minimum_size = Vector2(8, 20)
		divider.size_flags_vertical = Control.SIZE_SHRINK_CENTER
	for button: Button in [%ToolbarPlay, %ToolbarFrame, %ToolbarRestart, %UndoEdit, %RedoEdit, %NewEffect, %SaveEffect, %OpenEffect, %FileMenu, %ViewMenu, %UndockWindow, %FocusWorkspace, %AutoArrange, %FrameOverview, %CardNext, %CardPrev, %OverviewZoom, %Restart, %Step, %StepBack, %NewTabBtn, %CurveDeleteKey, %CurveFit]:
		button.flat = false
		button.custom_minimum_size = Vector2(28, 28)
		button.size_flags_vertical = Control.SIZE_SHRINK_CENTER
		Studio.apply_ghost_button(button, Studio.BG_HOVER, 6, 5)
	%ToolbarRight.size_flags_vertical = Control.SIZE_SHRINK_CENTER
	%Brand.size_flags_vertical = Control.SIZE_SHRINK_CENTER
	%BrandIcon.size_flags_vertical = Control.SIZE_SHRINK_CENTER
	%ImportDock.size_flags_vertical = Control.SIZE_SHRINK_CENTER
	%ToolbarFrame.icon = Studio.icon("focus")
	%ToolbarFrame.accessibility_name = "Frame live particles (F)"
	%ToolbarPlay.accessibility_name = "Play or pause (Space)"
	%ToolbarRestart.accessibility_name = "Restart preview (R)"
	%ToolbarRestart.icon = Studio.icon("restart")
	%StepBack.icon = Studio.icon("step_back")
	%FileMenu.icon = Studio.icon("chevron_down")
	%ViewMenu.icon = Studio.icon("sliders")
	%FocusWorkspace.icon = Studio.icon("focus")
	%CardPrev.icon = Studio.icon("chevron_left")
	%CardNext.icon = Studio.icon("chevron_right")
	%NewTabBtn.icon = Studio.icon("plus")
	%CurveDeleteKey.icon = Studio.icon("trash")
	%CurveFit.icon = Studio.icon("focus")
	%StackSearch.right_icon = Studio.icon("search", Studio.TEXT_MUTED, 14)
	%OverviewHint.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	%OverviewHint.add_theme_color_override("font_color", Studio.STATUS_WARN)
	%DetailsSearch.right_icon = Studio.icon("search", Studio.TEXT_MUTED, 14)
	Studio.heading(%Brand, 15)
	Studio.heading(%OverviewTitle, 14)
	Studio.heading(%DetailsTitle, 16)
	%SelectionTitle.add_theme_color_override("font_color", Studio.TEXT_SECONDARY)
	%ShortcutHint.add_theme_color_override("font_color", Studio.TEXT_MUTED)
	%Status.add_theme_color_override("font_color", Studio.TEXT_SECONDARY)
	%TimeLabel.add_theme_stylebox_override("normal", StyleBoxEmpty.new())
	%TimeLabel.add_theme_color_override("font_color", Studio.SELECT_ACCENT)
	%OverviewZoom.add_theme_color_override("font_color", Studio.TEXT_SECONDARY)
	for control in [%CurveKeyTime, %CurveKeyValue, %TimeLabel, %Duration, %OverviewZoom, %"Emitter Tracks".get_node("TopBar/DurationControls/LoopDuration")]:
		Studio.numeric(control, Studio.CAPTION)
	for label: Label in [%EmitterCount, %ParticleCount, %Backend, %FrameRate]:
		Studio.badge(label, Studio.TEXT_SECONDARY, Studio.BG_HEADER)
		Studio.numeric(label, Studio.CAPTION)
	Studio.badge(%Backend, Studio.SELECT_ACCENT, Studio.CAT_SYSTEM_BG)
	%FrameRate.text = "— fps"
	%ShortcutHint.text = HINT
	%ShortcutHint.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	%ShortcutHint.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	%ShortcutHint.horizontal_alignment = HORIZONTAL_ALIGNMENT_RIGHT
	%ShortcutHint.size_flags_stretch_ratio = 0.82
	%LeftTabs.set_tab_title(0, "User Parameters")
	%LeftTabs.set_tab_title(1, "System")
	%BottomSplit.set_tab_title(0, "Timeline")
	%BottomSplit.set_tab_title(2, "Log")
	for title in ["Timeline", "Curves", "Log"]:
		%CompactSection.add_item(title)
	# The host editor's OptionButton adds extra arrow margins on docked screens.
	for selector: OptionButton in [%CompactSection, %PlaySpeed]:
		selector.fit_to_longest_item = false
		selector.add_theme_constant_override("arrow_margin", 4)
		selector.add_theme_constant_override("h_separation", 4)
		selector.add_theme_font_size_override("font_size", Studio.CAPTION)
		Studio.apply_pill_button(selector, Studio.BG_INPUT, Color.TRANSPARENT, 6, 5)
	%CompactSection.item_selected.connect(func(index: int): %BottomSplit.current_tab = index)
	%Center.resized.connect(_layout_center)
	%Overview.resized.connect(_layout_center)
	%PreviewContainer.resized.connect(workspace._request_preview_redraw)
	%BottomSplit.tab_changed.connect(_bottom_tab_changed)
	resized.connect(refresh)
	_initialized = true
	refresh()

func _file_actions() -> void:
	var menu: PopupMenu = %FileMenu.get_popup()
	menu.clear()
	if not %NewEffect.visible:
		menu.add_icon_item(Studio.icon("new"), "New effect", 0)
		menu.add_icon_item(Studio.icon("open"), "Open effect…", 1)
		menu.add_separator()
	menu.add_icon_item(Studio.icon("save"), "Save", 2)
	menu.add_item("Save as…", 3)
	menu.add_icon_item(Studio.icon("export"), "Create player scene…", 4)
	for id in [2, 3, 4]:
		menu.set_item_disabled(menu.get_item_index(id), workspace.effect == null)

func _file_action(id: int) -> void:
	var buttons := [%NewEffect, %OpenEffect, %SaveEffect, %SaveAsEffect, %SavePlayerScene]
	if id >= 0 and id < buttons.size() and not buttons[id].disabled:
		buttons[id].pressed.emit()

func _view_actions() -> void:
	var menu: PopupMenu = %ViewMenu.get_popup()
	menu.clear()
	if workspace.effect != null:
		for i in SECTIONS.size():
			menu.add_check_item(SECTIONS[i], i)
			menu.set_item_checked(menu.get_item_index(i), [%LeftColumn, %Center, %Right][i].visible)
		menu.add_separator()
		menu.add_item("Timeline", 10)
		menu.add_item("Curves", 11)
		menu.add_item("Diagnostics", 12)
		menu.add_separator()
		menu.add_item("Reset workspace layout", 20)
		menu.add_separator()
	if workspace.editor_mode and not workspace.is_floating_window():
		menu.add_item("Restore sidebars" if Engine.is_editor_hint() and EditorInterface.is_distraction_free_mode_enabled() else "Focus workspace", 21)
	menu.add_item("Dock back" if workspace.is_floating_window() else "Open in separate window", 22)

func _view_action(id: int) -> void:
	if id >= 0 and id < 3:
		if _compact:
			select_panel(id)
		else:
			_panels[id] = not _panels[id]
			if true not in _panels:
				_panels[1] = true
			refresh()
	elif id in [10, 11, 12]:
		select_panel(1)
		%BottomSplit.current_tab = id - 10
	elif id == 20:
		_panels = [true, true, true]
		_narrow_panel = 1
		for splitter in [%Columns, %WorkSplit, %CenterSplit, %LeftSplit]:
			splitter.split_offset = 0
		%Overview.auto_arrange()
		%Overview.reset_view()
		refresh()
	elif id == 21:
		workspace._toggle_workspace_focus()
	elif id == 22:
		workspace.toggle_separate_window()

func select_panel(index: int) -> void:
	_narrow_panel = index
	_panels[index] = true
	refresh()

func _import() -> void:
	for extension in %ImportDock.get_children():
		if extension.has_method("open_import"):
			extension.open_import()
			return

func _bottom_tab_changed(index: int) -> void:
	%CompactSection.select(index)
	# Curves need room for the key fields, list and graph.
	%Bottom.size_flags_stretch_ratio = [0.31, 0.47, 0.43][index] if index in [0, 1, 2] else 0.31
	%GraphPane.size_flags_stretch_ratio = 1.0 - %Bottom.size_flags_stretch_ratio
	_layout_center()

func _layout_center() -> void:
	if not _initialized:
		return
	var width: float = %Center.size.x / workspace._editor_scale
	%OverviewTitle.visible = width >= 570
	%AutoArrange.text = "Arrange" if width >= 790 else ""
	%FrameOverview.text = "Fit" if width >= 790 else ""
	%SelectSystem.text = "System" if width >= 530 else ""
	%SelectSystem.accessibility_name = "Show the system card and properties"
	%AddEmitterMenu.text = "Emitter" if width >= 420 else ""
	%AddEmitterMenu.accessibility_name = "Add an emitter"
	# Recover a full row for the stack on short displays, especially at large editor scales.
	var short: bool = %Center.size.y / workspace._editor_scale < 440
	if short != %CompactSection.visible:
		%CompactSection.visible = short
		%BottomSplit.tabs_visible = not short
		for bar: PanelContainer in [%OverviewHeaderBar, %TransportBar]:
			bar.add_theme_stylebox_override("panel", Studio.flat_box(Studio.BG_PANEL, 5, 0, Color.TRANSPARENT, 12, 4 if short else 8))
	var transport_width := width - (96 if short else 0)
	%PlaySpeed.custom_minimum_size.x = ceilf(72 * workspace._editor_scale)
	%CompactSection.custom_minimum_size.x = ceilf(96 * workspace._editor_scale)
	%TimeSlider.visible = transport_width >= 585
	%TimeLabel.custom_minimum_size.x = 98 if transport_width >= 510 else 60
	%CurveListPanel.custom_minimum_size.x = 148 if width >= 560 else 96
	%TimeCaption.text = "Time" if width >= 625 else "T"
	%ValCaption.text = "Value" if width >= 625 else "V"
	%Duration.prefix = "End" if transport_width >= 540 else ""
	%Duration.custom_minimum_size.x = ceilf((114 if transport_width >= 540 else 84) * workspace._editor_scale)
	%"Emitter Tracks".get_node("TopBar/DurationControls/LoopDuration").custom_minimum_size.x = ceilf(112 * workspace._editor_scale)
	%PlayPause.custom_minimum_size.x = 76 if transport_width >= 480 else 34
	%PlayPause.accessibility_name = "Play or pause (Space)"
	%Loop.text = "Loop" if transport_width >= 410 else ""
	%Loop.accessibility_name = "Loop playback"
	update_transport_text()

func update_transport_text() -> void:
	var width: float = %Center.size.x / workspace._editor_scale - (96 if %CompactSection.visible else 0)
	var action := "Pause" if workspace.is_playing else "Play"
	%PlayPause.text = action if width >= 480 else ""
	%ToolbarPlay.text = action if size.x / workspace._editor_scale >= 1110 else ""
	var frame := roundi(workspace.preview_time * 60.0)
	%TimeLabel.text = "%.2f s  F%d" % [workspace.preview_time, frame] if width >= 510 else "%.2f s" % workspace.preview_time

func set_diagnostic_status(label: String, count: int) -> void:
	_diagnostic_label = label
	_diagnostic_count = count
	%CompileBadge.accessibility_name = label + " · Show log"
	_layout_badge()

func _layout_badge() -> void:
	var narrow: bool = size.x / workspace._editor_scale < 600
	var compact_label := str(_diagnostic_count) if _diagnostic_count > 0 else ""
	%CompileBadge.text = compact_label if narrow else _diagnostic_label

func refresh() -> void:
	if not _initialized:
		return
	var loaded: bool = workspace.effect != null
	var width: float = size.x / workspace._editor_scale
	var has_import := false
	for extension in %ImportDock.get_children():
		if extension.has_method("open_import") and not extension.is_queued_for_deletion():
			has_import = true
	%Welcome.set_import_available(has_import)
	%Welcome.visible = not loaded
	%MainSplit.visible = loaded
	%Brand.visible = width >= 1050 or not loaded
	%BrandIcon.visible = width >= 810 or not loaded
	%Sep1.visible = loaded and %BrandIcon.visible
	%Sep2.visible = %ImportDock.get_child_count() > 0 and (width >= 560 or not loaded)
	%HistorySeparator.visible = loaded and width >= 760
	%PlaybackSeparator.visible = loaded and width >= 760
	%ToolbarPlay.visible = loaded
	%ToolbarRestart.visible = loaded
	%ToolbarFrame.visible = loaded
	%ToolbarRestart.text = "Restart" if width >= 1190 else ""
	%ToolbarFrame.text = "Frame" if width >= 1190 else ""
	%UndoEdit.visible = loaded
	%RedoEdit.visible = loaded
	%NewEffect.visible = loaded and width >= 870
	%OpenEffect.visible = %NewEffect.visible
	%SaveEffect.visible = loaded and (width >= 600 or not has_import)
	%FileMenu.visible = loaded
	%FileMenu.text = "File" if not %NewEffect.visible else ""
	%CompileBadge.visible = loaded
	if loaded:
		_layout_badge()
	%UndockWindow.visible = width >= 920
	%FocusWorkspace.visible = workspace.editor_mode and not workspace.is_floating_window() and (width >= 960 or (loaded and width >= 500))
	%ViewMenu.text = "View" if width >= 540 else ""
	%ViewMenu.accessibility_name = "Panels and window options"
	%ShortcutHint.visible = loaded and width >= 1150
	%StatusBar.visible = loaded or %Status.text != "Ready"
	%EmitterCount.visible = loaded
	%ParticleCount.visible = loaded
	%FrameRate.visible = loaded and width >= 700
	%Backend.visible = loaded
	_compact = size.x < 1030 or width < 940
	_single_panel = width < 740
	%PanelSwitcher.visible = loaded and _compact
	for i in 3:
		var panel: Control = [%LeftColumn, %Center, %Right][i]
		var show_panel: bool = _panels[i]
		if _compact:
			show_panel = i == _narrow_panel or (not _single_panel and (i == 1 or (i == 2 and _narrow_panel == 1)))
		panel.visible = show_panel
		%PanelSwitcher.get_child(i).set_pressed_no_signal(show_panel)
	%WorkSplit.visible = %Center.visible or %Right.visible
	_layout_center()
	workspace._sync_preview_update_mode()

func _process(delta: float) -> void:
	if not _initialized or not is_visible_in_tree():
		return
	if workspace.effect == null:
		%StatusBar.visible = %Status.text != "Ready" and not %Status.text.is_empty()
	_fps_clock += delta
	if _fps_clock >= 0.5 and %FrameRate.visible:
		var fps := Engine.get_frames_per_second()
		%FrameRate.text = "%d fps  %.1f ms" % [fps, 1000.0 / fps] if fps > 0 else "— fps"
		_fps_clock = 0.0

func _input(event: InputEvent) -> void:
	if not _initialized or not event is InputEventMouseMotion or not %ShortcutHint.is_visible_in_tree():
		return
	var hovered := get_viewport().gui_get_hovered_control()
	if _last_hover != null and _last_hover.get_ref() == hovered:
		return
	_last_hover = weakref(hovered) if hovered != null else null
	var hint := ""
	if hovered != null and is_ancestor_of(hovered) and hovered is BaseButton:
		hint = hovered.accessibility_name
	%ShortcutHint.text = hint if not hint.is_empty() and hint.length() < 56 else HINT
