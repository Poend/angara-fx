@tool
extends PanelContainer

signal document_state_changed

const Effect = preload("res://addons/angara_fx/document/nb_effect.gd")
const SavedEffects = preload("res://addons/angara_fx/runtime/saved_effects.gd")
const Emitter = preload("res://addons/angara_fx/document/nb_emitter.gd")
const EmitterAsset = preload("res://addons/angara_fx/document/nb_emitter_asset.gd")
const Stage = preload("res://addons/angara_fx/document/nb_stage.gd")
const Renderer = preload("res://addons/angara_fx/document/nb_renderer.gd")
const InputResource = preload("res://addons/angara_fx/document/nb_input.gd")
const Registry = preload("res://addons/angara_fx/modules/module_registry.gd")
const InputRow = preload("res://addons/angara_fx/editor/input_row.tscn")
const EmitterCard = preload("res://addons/angara_fx/editor/emitter_card.tscn")
const SystemCard = preload("res://addons/angara_fx/editor/system_card.tscn")
const GraphStage = preload("res://addons/angara_fx/editor/graph_stage.tscn")
const GraphProperty = preload("res://addons/angara_fx/editor/graph_property_row.tscn")
const StackRow = preload("res://addons/angara_fx/editor/stack_row.tscn")
const ModuleClipboard = preload("res://addons/angara_fx/editor/module_clipboard.gd")
const EmitterClipboard = preload("res://addons/angara_fx/editor/emitter_clipboard.gd")
const Fingerprint = preload("res://addons/angara_fx/editor/document_fingerprint.gd")
const TimelineModel = preload("res://addons/angara_fx/editor/timeline_model.gd")
const PreviewFraming = preload("res://addons/angara_fx/editor/preview_framing.gd")
const DocumentCopy = preload("res://addons/angara_fx/document/document_copy.gd")
const ResourceSummary = preload("res://addons/angara_fx/editor/resource_summary.tscn")
const RendererAssets = preload("res://addons/angara_fx/editor/renderer_assets.tscn")
const MeshEntry = preload("res://addons/angara_fx/document/nb_mesh_entry.gd")
const MeshEntryEditor = preload("res://addons/angara_fx/editor/mesh_entry_editor.tscn")
const ResourceAssignment = preload("res://addons/angara_fx/editor/resource_assignment.tscn")
const DetailsFoldout = preload("res://addons/angara_fx/editor/details_foldout.tscn")
const NiagaraTheme = preload("res://addons/angara_fx/editor/niagara_theme.gd")
const Metadata = preload("res://addons/angara_fx/editor/module_metadata.gd")
const AssetField = preload("res://addons/angara_fx/editor/asset_field.gd")
const DetailsBuilder = preload("res://addons/angara_fx/editor/details_builder.gd")
const MeshPickerPopup = preload("res://addons/angara_fx/editor/mesh_picker_popup.gd")

const DOCUMENT_SCHEMAS := {"effect": Effect, "emitter": Emitter, "stage": Stage, "renderer": Renderer, "input": InputResource, "mesh_entry": MeshEntry}
const PARAMETER_TYPES := ["float", "int", "bool", "Vector2", "Vector3", "Vector4", "Color"]
const PLAYBACK_SPEEDS := [0.1, 0.25, 0.5, 1.0, 2.0]
const BG_PRESETS := ["Dark", "Grid", "Checkerboard"]
const SESSION_PATH := "res://.godot/angara_fx/session.cfg"
const RECOVERY_PATH := "res://.godot/angara_fx/recovery.tres"
const RECOVERY_MEMORY_KEY := "angara_fx_unsaved_document"

var effect: Resource
var document_path: String = ""
var selected_emitter: Resource
var selected_module: Resource
var selected_stage: Resource
var selected_renderer: Resource
var _selection_kind: String = "properties"
var _graph_module_rows: Array[Dictionary] = []
var _emitter_count_labels: Dictionary = {}
var selected_emitters: Array[Resource] = []
var _isolated_emitters: Array[Resource] = []
var _hidden_emitters: Array[Resource] = []
var _graph_owners: Dictionary = {}
var _stage_headers: Array[Dictionary] = []
var _collapsed_stages: Dictionary = {}
var _collapsed_sections: Dictionary = {}
var _active_details_category: String = ""
var _last_details_context: String = ""
var _current_details_categories: Array[String] = []
var _details_category_wrappers: Dictionary = {}
var _details_selection_id := 0
var _bounds_material: StandardMaterial3D = null
var _mesh_picker: PopupPanel = null
var _mesh_picker_callback: Callable = Callable()
var _module_menu_stage_built: String = ""
var _module_menu_rows: Array[Dictionary] = []
var _module_menu_cat_labels: Dictionary = {}
var _module_menu_empty_label: Label = null
var history := UndoRedo.new()
var saved_version: int = 1
var _saved_fingerprint: String = ""
var _current_fingerprint: String = ""
var _fingerprint_invalid: bool = true
var _tracked_effect: Resource
var player: Node3D
var is_playing: bool = false
var preview_time: float = 0.0
var _playback_speed: float = 1.0
var pending_action: Callable
var editor_mode: bool = false
var _refreshing: bool = false
var module_stage: Resource
var material_renderer: Resource
var material_slot: int = -1
var mesh_renderer: Resource
var mesh_entry: Resource
var _mesh_entry_expanded: Dictionary = {}
var _renderer_advanced: Dictionary = {}
var _curve_plots: Array[Dictionary] = []
var _clipboard_text: String = ""
var _recovery_file: String = ""
var _recovery_version: int = -999
var _recovery_fingerprint: String = ""
var _restoring: bool = false
var recovery_error: String = ""
var _workspace_extensions: Array[Control] = []
var _last_import_plan: String = ""
var _editor_scale: float = 1.0
var _timeline_rows: Array[Dictionary] = []
var _preview_target := Vector3(0.0, 0.35, 0.0)
var _bg_preset_idx := 1
var _checkerboard: TextureRect
var _background_menu: PopupMenu
var _picker_lists: Dictionary = {}
var _picker_signatures: Dictionary = {}
var _session_layout: Dictionary = {"columns": 0, "work": -30, "main": -40, "zoom": 1.0, "pan": Vector2(24, 24)}
var _context_menu: PopupMenu
var _context_actions: Dictionary = {}
var _log_filter: String = "all"
var _active_curve_entry: Resource = null
var _active_curve_path: Array = []
var _active_curve_label: String = ""
var _syncing_curve_toolbar: bool = false
var _pending_bind_target: Resource = null
var _emitter_to_save: Resource = null

# Multi-system tabs (zero-overhead: only the active tab uses the shared SubViewport & EffectPlayer)
var _tabs: Array[Dictionary] = []
var _active_tab_index: int = -1
var _next_tab_id: int = 1
var _preview_refresh_generation: int = 0
var _pending_preview_refresh: Dictionary = {}
var _preview_rebuild_count: int = 0

# Separate OS window undocking state & global modal tracking
var _floating_window: Window = null
var _dock_parent: Node = null
var _dock_index: int = -1
var _open_modals: Dictionary = {}

func _ready() -> void:
	minimum_size_changed.connect(_fit_window_bounds, CONNECT_DEFERRED)
	_apply_niagara_theme()
	_setup_preview_helpers()
	_setup_menus()
	_connect_signals()
	%Layout.setup()
	document_state_changed.connect(%Layout.refresh)
	_restore_session()
	_cache_session_layout()
	_refresh_all()

func _fit_window_bounds() -> void:
	# A temporary minimum while the toolbar reflows can leave full-rect offsets
	# outside an undocked window. A docked parent container handles its own sizing.
	if not is_inside_tree() or not get_parent() is Window or anchor_right != 1.0 or anchor_bottom != 1.0:
		return
	var available := Vector2(get_window().size)
	var required := get_combined_minimum_size()
	if (size.x > available.x or size.y > available.y) and required.x <= available.x and required.y <= available.y:
		set_anchors_and_offsets_preset(Control.PRESET_FULL_RECT)

func _connect_signals() -> void:
	%NewEffect.pressed.connect(_new_effect)
	%OpenEffect.pressed.connect(func(): %OpenDialog.popup_centered_ratio(0.8))
	%SaveEffect.pressed.connect(save_document)
	%SaveAsEffect.pressed.connect(_show_save_dialog)
	%SavePlayerScene.pressed.connect(_show_player_scene_dialog)
	%PlayerSceneDialog.file_selected.connect(_save_player_scene)
	%UndockWindow.pressed.connect(toggle_separate_window)
	%FocusWorkspace.pressed.connect(_toggle_workspace_focus)
	%NewTabBtn.pressed.connect(_new_effect)
	%UndoEdit.pressed.connect(func(): history.undo(); _refresh_all())
	%RedoEdit.pressed.connect(func(): history.redo(); _refresh_all())
	%CompileBadge.pressed.connect(func(): %Layout._view_action(12))

	%SelectSystem.pressed.connect(func():
		_select_emitter(null)
		%Overview.reveal("system")
	)
	%AddEmitter.pressed.connect(_add_emitter)
	%AddSpriteEmitter.pressed.connect(_add_emitter.bind(true))
	%StackSearch.text_changed.connect(func(_text): _build_overview())
	%DetailsSearch.text_changed.connect(func(_text): _build_details())
	%ToggleAllSections.pressed.connect(_toggle_all_details_sections)
	%DetailsCategories.get_popup().id_pressed.connect(func(id: int):
		_apply_details_category_filter("" if id == 0 else _current_details_categories[id - 1])
		%DetailsScroll.scroll_vertical = 0
	)
	for button in [%ToggleAllSections, %DetailsCategories]:
		NiagaraTheme.apply_ghost_button(button, NiagaraTheme.BG_HOVER, 6, 5)
	%DetailsCategories.icon = NiagaraTheme.icon("sliders")
	%AutoArrange.pressed.connect(%Overview.auto_arrange)
	%FrameOverview.pressed.connect(%Overview.frame_all)
	%Overview.page_changed.connect(func(previous: bool, following: bool):
		%CardPrev.disabled = not previous
		%CardNext.disabled = not following
	)
	%Overview.navigation_changed.connect(func(value): %OverviewZoom.text = "%d%%" % int(round(value * 100.0)))
	%Overview.navigation_changed.connect(func(_value): _cache_session_layout())
	%Overview.canvas_context_menu_requested.connect(_show_canvas_context_menu)
	%Overview.canvas_background_clicked.connect(func(): _select_emitter(null))
	%Overview.emitter_file_dropped.connect(func(path: String): load_emitter_from_file(path))

	%OpenDialog.file_selected.connect(func(path): _open_file(path))
	%SaveDialog.file_selected.connect(_save_to)
	%SaveEmitterDialog.file_selected.connect(_on_save_emitter_selected)
	%LoadEmitterDialog.file_selected.connect(func(path: String): load_emitter_from_file(path))
	%DiscardDialog.confirmed.connect(func(): if preserve_session() and pending_action.is_valid(): pending_action.call())

	%PlayPause.pressed.connect(_toggle_play)
	%Restart.pressed.connect(_restart)
	%Step.pressed.connect(_step)
	%PlaySpeed.item_selected.connect(func(idx: int): _playback_speed = PLAYBACK_SPEEDS[clampi(idx, 0, PLAYBACK_SPEEDS.size() - 1)])
	%TimeSlider.value_changed.connect(_seek)
	%Duration.value_changed.connect(_set_preview_range)

	%PreviewContainer.gui_input.connect(_preview_input)
	%FrameEffect.pressed.connect(frame_effect)
	%ResetCamera.pressed.connect(_reset_preview_camera)
	%ToggleGrid.toggled.connect(func(on: bool):
		%Ground.visible = on
		if _bg_preset_idx != 2:
			_bg_preset_idx = 1 if on else 0
			%CycleBackground.text = BG_PRESETS[_bg_preset_idx]
		_request_preview_redraw()
	)
	%ToggleAxes.toggled.connect(func(on: bool):
		%OriginAxes.visible = on
		_request_preview_redraw()
	)
	%ToggleBounds.toggled.connect(func(on: bool):
		%BoundsWireframe.visible = on
		if on:
			_update_bounds_wireframe()
		_request_preview_redraw()
	)
	%ToggleTurntable.toggled.connect(func(_on: bool): _sync_preview_update_mode())
	%CycleBackground.pressed.connect(_show_background_menu)

	var timeline := %"Emitter Tracks".get_node("Scroll/Timeline")
	timeline.emitter_selected.connect(_select_and_reveal)
	timeline.emitter_toggle_requested.connect(func(em: Resource, on: bool): _edit_property(em, "enabled", on, "Toggle emitter"))
	timeline.emitter_isolate_requested.connect(_toggle_isolate_emitter)
	timeline.loop_duration_committed.connect(_commit_emitter_loop_duration)
	timeline.seek_started.connect(func(): is_playing = false; _update_transport())
	timeline.seek_requested.connect(_seek)
	var loop_spin: SpinBox = %"Emitter Tracks".get_node("TopBar/DurationControls/LoopDuration")
	loop_spin.value_changed.connect(func(val: float):
		if not _refreshing:
			_apply_loop_duration_value(val)
	)
	%"Emitter Tracks".get_node("TopBar/DurationControls/Apply").pressed.connect(_apply_loop_duration)

	%ToggleParamCreator.pressed.connect(func():
		%ParamCreatorWrap.visible = not %ParamCreatorWrap.visible
		if %ParamCreatorWrap.visible:
			%NewParamName.grab_focus()
		else:
			_pending_bind_target = null
	)
	for label: String in PARAMETER_TYPES:
		%NewParamType.add_item(label)
	var add_param := func():
		var created := _create_user_parameter(%NewParamName.text, %NewParamType.get_item_text(%NewParamType.selected))
		if created != null:
			%NewParamName.text = ""
			%ParamCreatorWrap.visible = false
			if _pending_bind_target != null:
				var target := _pending_bind_target
				_pending_bind_target = null
				var qual: String = "User." + created.input_name.trim_prefix("User.")
				_edit_properties(target, {"value": {"kind": "reference", "name": qual, "local_value": target.value}, "has_default": true}, "Bind " + target.input_name)
	%NewParamAdd.pressed.connect(add_param)
	%NewParamName.text_submitted.connect(func(_t): add_param.call())

	%ModuleSearch.text_changed.connect(func(_value): _filter_module_menu())
	%ModuleSearch.text_submitted.connect(func(_value): _add_first_matching_module())
	%MaterialDialog.file_selected.connect(_set_material)
	%MeshDialog.file_selected.connect(_set_mesh)

	for splitter: SplitContainer in [%Columns, %WorkSplit, %CenterSplit]:
		splitter.dragged.connect(func(_offset): _cache_session_layout())
	%RenameEmitterDialog.confirmed.connect(_commit_emitter_name)
	%RenameEmitterDialog.get_node("Name").text_submitted.connect(func(_value): _commit_emitter_name(); %RenameEmitterDialog.hide())
	%RecoveryTimer.timeout.connect(preserve_session)
	%PickerTooltipTimer.timeout.connect(_refresh_picker_tooltips)
	for picker: FileDialog in _owned_file_dialogs():
		picker.about_to_popup.connect(_picker_opening.bind(picker))
	for dlg: Window in [%OpenDialog, %SaveDialog, %DiscardDialog, %PlayerSceneDialog, %ModuleDialog, %MaterialDialog, %MeshDialog, %SaveEmitterDialog, %LoadEmitterDialog, %RenameEmitterDialog]:
		_register_modal_window(dlg)

	# Curves tab signals
	%MainCurvePlot.curve_committed.connect(_on_main_curve_committed)
	%MainCurvePlot.key_selected.connect(_on_main_curve_key_selected)
	%CurveKeyTime.value_changed.connect(func(_v): _on_curve_toolbar_edited())
	%CurveKeyValue.value_changed.connect(func(_v): _on_curve_toolbar_edited())
	%CurveKeyInterp.item_selected.connect(func(_idx): _on_curve_toolbar_edited())
	%CurveDeleteKey.pressed.connect(func(): %MainCurvePlot.delete_selected_key())
	%CurveFit.pressed.connect(func(): %MainCurvePlot.fit_view())

	# Log filters
	%LogFilterAll.pressed.connect(func(): _set_log_filter("all"))
	%LogFilterErrors.pressed.connect(func(): _set_log_filter("error"))
	%LogFilterWarnings.pressed.connect(func(): _set_log_filter("warning"))
	%LogFilterInfo.pressed.connect(func(): _set_log_filter("info"))

func _apply_niagara_theme() -> void:
	theme = NiagaraTheme.build_workspace_theme(_editor_scale)
	add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.BG_DEEP, 0, 0, Color.TRANSPARENT, 4.0, 4.0))
	for bar: PanelContainer in [%ToolbarBar, %OverviewHeaderBar, %TransportBar, %SelectionHeaderCard, %StatusBar]:
		var pad_y := 4 if bar == %StatusBar else 8
		var bg := NiagaraTheme.BG_RECESSED if bar == %StatusBar else NiagaraTheme.BG_PANEL
		bar.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(bg, 5, 0, Color.TRANSPARENT, 12, pad_y))
	%DocumentTabBar.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.BG_RECESSED, 4, 0, Color.TRANSPARENT, 8, 2))
	%ParamCreatorWrap.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.BG_HEADER, 4, 0, Color.TRANSPARENT, 8, 8))
	%Right.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.BG_PANEL, 5, 0, Color.TRANSPARENT, 8, 4))
	%PreviewPanel.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.BG_CANVAS, 5, 0, Color.TRANSPARENT, 0, 0))
	for overlay in [%PreviewToolbar, %PreviewHudTopLeft]:
		overlay.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(Color(NiagaraTheme.BG_DEEP, 0.84), 5, 1, Color(NiagaraTheme.BORDER_NORMAL, 0.65), 4, 3))

	%BrandIcon.texture = NiagaraTheme.icon("brand", NiagaraTheme.SELECT_ACCENT, 22)
	%NewEffect.icon = NiagaraTheme.icon("new", NiagaraTheme.TEXT_PRIMARY, 14)
	%OpenEffect.icon = NiagaraTheme.icon("open", NiagaraTheme.TEXT_PRIMARY, 14)
	%SaveEffect.icon = NiagaraTheme.icon("save", NiagaraTheme.TEXT_PRIMARY, 14)
	%SaveAsEffect.icon = NiagaraTheme.icon("save", NiagaraTheme.TEXT_SECONDARY, 14)
	%SavePlayerScene.icon = NiagaraTheme.icon("export", NiagaraTheme.TEXT_PRIMARY, 14)
	%UndockWindow.icon = NiagaraTheme.icon("window", NiagaraTheme.TEXT_PRIMARY, 14)
	%UndoEdit.icon = NiagaraTheme.icon("undo", NiagaraTheme.TEXT_PRIMARY, 14)
	%RedoEdit.icon = NiagaraTheme.icon("redo", NiagaraTheme.TEXT_PRIMARY, 14)
	%SelectSystem.icon = NiagaraTheme.icon("system", NiagaraTheme.TEXT_SECONDARY, 14)
	%AutoArrange.icon = NiagaraTheme.icon("layout", NiagaraTheme.TEXT_PRIMARY, 14)
	%FrameOverview.icon = NiagaraTheme.icon("focus", NiagaraTheme.TEXT_PRIMARY, 14)
	%Restart.icon = NiagaraTheme.icon("restart", NiagaraTheme.TEXT_PRIMARY, 14)
	%PlayPause.icon = NiagaraTheme.icon("play", NiagaraTheme.TEXT_PRIMARY, 14)
	%Step.icon = NiagaraTheme.icon("step", NiagaraTheme.TEXT_PRIMARY, 14)
	%FrameEffect.icon = NiagaraTheme.icon("focus", NiagaraTheme.TEXT_PRIMARY, 13)
	%ResetCamera.icon = NiagaraTheme.icon("camera", NiagaraTheme.TEXT_PRIMARY, 13)
	%ToggleGrid.icon = NiagaraTheme.icon("grid", NiagaraTheme.TEXT_PRIMARY, 13)
	%ToggleAxes.icon = NiagaraTheme.icon("axis", NiagaraTheme.TEXT_PRIMARY, 13)
	%ToggleBounds.icon = NiagaraTheme.icon("bounds", NiagaraTheme.TEXT_PRIMARY, 13)
	%ToggleTurntable.icon = NiagaraTheme.icon("turntable", NiagaraTheme.TEXT_PRIMARY, 13)
	%CycleBackground.icon = NiagaraTheme.icon("chevron_down", NiagaraTheme.TEXT_SECONDARY, 14)

	for btn: Button in [%FrameEffect, %ResetCamera, %ToggleGrid, %ToggleAxes, %ToggleBounds, %ToggleTurntable, %CycleBackground]:
		btn.text = ""
		btn.flat = false
		btn.custom_minimum_size = Vector2(28, 26)
		NiagaraTheme.apply_ghost_button(btn, Color(1, 1, 1, 0.12), 5, 4)
	%CycleBackground.text = BG_PRESETS[_bg_preset_idx]
	%CycleBackground.accessibility_name = "Choose a preview background"
	%CycleBackground.icon_alignment = HORIZONTAL_ALIGNMENT_RIGHT
	%AddEmitterMenu.icon = NiagaraTheme.icon("plus", NiagaraTheme.SELECT_ACCENT, 15)
	%AddEmitterMenu.add_theme_color_override("font_color", NiagaraTheme.SELECT_ACCENT)
	NiagaraTheme.apply_pill_button(%AddEmitterMenu, NiagaraTheme.CAT_SYSTEM_BG, Color.TRANSPARENT, 8, 5)
	NiagaraTheme.apply_ghost_button(%SelectSystem)
	NiagaraTheme.apply_pill_button(%PlayPause, NiagaraTheme.SELECT_BG, Color.TRANSPARENT, 8, 5)

func _setup_menus() -> void:
	var add_popup: PopupMenu = %AddEmitterMenu.get_popup()
	add_popup.clear()
	var presets := Metadata.emitter_presets()
	for i in range(presets.size()):
		var p: Dictionary = presets[i]
		add_popup.add_icon_item(NiagaraTheme.icon("emitter", NiagaraTheme.TEXT_SECONDARY, 14), p.label, i)
	add_popup.add_separator()
	add_popup.add_icon_item(NiagaraTheme.icon("open", NiagaraTheme.TEXT_PRIMARY, 14), "From File…", 1000)
	add_popup.id_pressed.connect(func(id: int):
		if id == 1000:
			_show_load_emitter_dialog()
		elif id >= 0 and id < presets.size():
			_add_preset_emitter(presets[id].id)
	)

	var preset_popup: PopupMenu = %CurvePresetMenu.get_popup()
	preset_popup.clear()
	var curve_presets := [
		["linear_up", "Linear Up (0 -> 1)"],
		["linear_down", "Linear Down (1 -> 0)"],
		["bell", "Bell (Fade In / Out)"],
		["ease_out", "Ease Out (1 -> 0)"],
		["pulse", "Pulse"],
		["flat", "Constant 1.0"],
	]
	for i in range(curve_presets.size()):
		preset_popup.add_item(curve_presets[i][1], i)
	preset_popup.id_pressed.connect(func(id: int):
		if id >= 0 and id < curve_presets.size():
			%MainCurvePlot.apply_preset(curve_presets[id][0])
	)

func _setup_preview_helpers() -> void:
	# Composite the backdrop before 3D. Additive effects can produce RGB with zero alpha,
	# which would vanish when blending a transparent viewport over a sibling texture.
	var cells := Image.create(32, 32, false, Image.FORMAT_RGB8)
	cells.fill(Color("#27313f"))
	for origin in [Vector2i.ZERO, Vector2i(16, 16)]:
		cells.fill_rect(Rect2i(origin, Vector2i(16, 16)), Color("#394455"))
	_checkerboard = TextureRect.new()
	_checkerboard.name = "Checkerboard"
	_checkerboard.texture = ImageTexture.create_from_image(cells)
	_checkerboard.stretch_mode = TextureRect.STRETCH_TILE
	_checkerboard.mouse_filter = Control.MOUSE_FILTER_IGNORE
	_checkerboard.hide()
	var backdrop := CanvasLayer.new()
	backdrop.name = "PreviewBackground"
	backdrop.layer = %Environment.environment.background_canvas_max_layer
	%PreviewViewport.add_child(backdrop)
	backdrop.add_child(_checkerboard)
	_checkerboard.set_anchors_and_offsets_preset(Control.PRESET_FULL_RECT)
	%CycleBackground.reparent(%PreviewContainer.get_parent())
	%CycleBackground.set_anchors_and_offsets_preset(Control.PRESET_TOP_RIGHT)
	%CycleBackground.grow_horizontal = Control.GROW_DIRECTION_BEGIN
	%CycleBackground.offset_right = -8
	%CycleBackground.offset_left = -8
	%CycleBackground.offset_top = 8
	%CycleBackground.offset_bottom = 8
	NiagaraTheme.apply_pill_button(%CycleBackground, Color(NiagaraTheme.BG_DEEP, 0.85), NiagaraTheme.BORDER_SUBTLE)
	_background_menu = PopupMenu.new()
	%CycleBackground.add_child(_background_menu)
	for i in BG_PRESETS.size():
		_background_menu.add_radio_check_item(BG_PRESETS[i], i)
	_background_menu.id_pressed.connect(_set_preview_background)
	# The scene materials draw the grid and axes before transparent VFX without writing depth.
	var mesh := ImmediateMesh.new()
	mesh.surface_begin(Mesh.PRIMITIVE_LINES)
	mesh.surface_set_color(NiagaraTheme.AXIS_X)
	mesh.surface_add_vertex(Vector3.ZERO)
	mesh.surface_add_vertex(Vector3(0.55, 0.0, 0.0))
	mesh.surface_set_color(NiagaraTheme.AXIS_Y)
	mesh.surface_add_vertex(Vector3.ZERO)
	mesh.surface_add_vertex(Vector3(0.0, 0.55, 0.0))
	mesh.surface_set_color(NiagaraTheme.AXIS_Z)
	mesh.surface_add_vertex(Vector3.ZERO)
	mesh.surface_add_vertex(Vector3(0.0, 0.0, 0.55))
	mesh.surface_end()
	%OriginAxes.mesh = mesh
	%OriginAxes.visible = %ToggleAxes.button_pressed

	var bounds_mesh := ImmediateMesh.new()
	%BoundsWireframe.mesh = bounds_mesh
	%BoundsWireframe.visible = false
	_bounds_material = StandardMaterial3D.new()
	_bounds_material.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	_bounds_material.albedo_color = NiagaraTheme.ISOLATED
	_reset_preview_camera()
	_sync_preview_update_mode()

func _is_any_modal_open() -> bool:
	return not _open_modals.is_empty()

func _register_modal_window(win: Window) -> void:
	if win == null:
		return
	win.disable_3d = true
	win.msaa_2d = Viewport.MSAA_DISABLED
	win.msaa_3d = Viewport.MSAA_DISABLED
	win.screen_space_aa = Viewport.SCREEN_SPACE_AA_DISABLED
	win.gui_snap_controls_to_pixels = true
	if not win.has_meta("_angara_modal_tracked"):
		win.set_meta("_angara_modal_tracked", true)
		win.visibility_changed.connect(_on_modal_visibility_changed.bind(win))

func _on_modal_visibility_changed(win: Window) -> void:
	if not is_instance_valid(win):
		return
	var id := win.get_instance_id()
	if win.visible:
		var was_empty := _open_modals.is_empty()
		_open_modals[id] = true
		if was_empty:
			if has_node("%PreviewViewport"):
				%PreviewViewport.render_target_update_mode = SubViewport.UPDATE_DISABLED
			if has_node("%Overview"):
				%Overview.set_process_input(false)
	else:
		_open_modals.erase(id)
		if _open_modals.is_empty():
			if has_node("%Overview"):
				%Overview.set_process_input(true)
			_sync_preview_update_mode()
			_request_preview_redraw()

func _notification(what: int) -> void:
	if what == NOTIFICATION_VISIBILITY_CHANGED and is_node_ready():
		_sync_preview_update_mode()

func _sync_preview_update_mode() -> void:
	if not has_node("%PreviewViewport"):
		return
	if _is_any_modal_open() or effect == null or not %PreviewContainer.is_visible_in_tree():
		%PreviewViewport.render_target_update_mode = SubViewport.UPDATE_DISABLED
		return
	var continuous: bool = is_playing or (has_node("%ToggleTurntable") and bool(%ToggleTurntable.button_pressed))
	%PreviewViewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS if continuous else SubViewport.UPDATE_ONCE

func _request_preview_redraw() -> void:
	if not has_node("%PreviewViewport"):
		return
	if _is_any_modal_open() or effect == null or not %PreviewContainer.is_visible_in_tree():
		%PreviewViewport.render_target_update_mode = SubViewport.UPDATE_DISABLED
		return
	if is_playing or (has_node("%ToggleTurntable") and %ToggleTurntable.button_pressed):
		%PreviewViewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	else:
		%PreviewViewport.render_target_update_mode = SubViewport.UPDATE_ONCE

func _update_bounds_wireframe() -> void:
	if not %BoundsWireframe.visible or not is_instance_valid(player):
		return
	var mesh := %BoundsWireframe.mesh as ImmediateMesh
	if mesh == null:
		return
	mesh.clear_surfaces()
	var snap: Array = player.get_particle_snapshot()
	var res := PreviewFraming.snapshot_bounds(snap)
	if not res.valid:
		return
	var b: AABB = res.bounds
	var p0 := b.position
	var p1 := b.end
	var corners := [
		Vector3(p0.x, p0.y, p0.z), Vector3(p1.x, p0.y, p0.z),
		Vector3(p1.x, p0.y, p1.z), Vector3(p0.x, p0.y, p1.z),
		Vector3(p0.x, p1.y, p0.z), Vector3(p1.x, p1.y, p0.z),
		Vector3(p1.x, p1.y, p1.z), Vector3(p0.x, p1.y, p1.z),
	]
	var edges := [[0,1],[1,2],[2,3],[3,0],[4,5],[5,6],[6,7],[7,4],[0,4],[1,5],[2,6],[3,7]]
	mesh.surface_begin(Mesh.PRIMITIVE_LINES, _bounds_material)
	for e in edges:
		mesh.surface_add_vertex(corners[e[0]])
		mesh.surface_add_vertex(corners[e[1]])
	mesh.surface_end()

func _reset_preview_camera() -> void:
	_preview_target = Vector3(0.0, 0.35, 0.0)
	%PreviewCamera.position = Vector3(1.5, 0.95, 1.5)
	%PreviewCamera.look_at(_preview_target, Vector3.UP)
	_request_preview_redraw()

func _show_background_menu() -> void:
	for i in BG_PRESETS.size():
		_background_menu.set_item_checked(i, _bg_preset_idx == i)
	var rect: Rect2 = %CycleBackground.get_screen_transform() * Rect2(Vector2.ZERO, %CycleBackground.size)
	_background_menu.popup(Rect2i(Vector2i(rect.position.x, rect.end.y + 4), Vector2i(rect.size.x, 0)))

func _cycle_preview_background() -> void:
	_set_preview_background((_bg_preset_idx + 1) % BG_PRESETS.size())

func _set_preview_background(index: int) -> void:
	_bg_preset_idx = clampi(index, 0, BG_PRESETS.size() - 1)
	%CycleBackground.text = BG_PRESETS[_bg_preset_idx]
	_checkerboard.visible = _bg_preset_idx == 2
	%Environment.environment.background_mode = Environment.BG_CANVAS if _checkerboard.visible else Environment.BG_COLOR
	%ToggleGrid.set_pressed_no_signal(_bg_preset_idx == 1)
	%Ground.visible = %ToggleGrid.button_pressed
	_request_preview_redraw()

func _exit_tree() -> void:
	if _reparenting_window:
		return
	if editor_mode and is_node_ready():
		preserve_session()
	var freed_histories := {}
	for tab in _tabs:
		var h: UndoRedo = tab.get("history")
		if is_instance_valid(h) and not freed_histories.has(h.get_instance_id()):
			freed_histories[h.get_instance_id()] = true
			h.free()
	_tabs.clear()
	_active_tab_index = -1
	if is_instance_valid(history) and not freed_histories.has(history.get_instance_id()):
		history.free()
	history = null
	if is_instance_valid(_floating_window):
		_floating_window.queue_free()
		_floating_window = null

var _reparenting_window: bool = false

func is_floating_window() -> bool:
	return is_instance_valid(_floating_window) and get_parent() == _floating_window

func focus_floating_window() -> void:
	if is_instance_valid(_floating_window):
		_floating_window.show()
		_floating_window.grab_focus()

func _floating_window_title() -> String:
	if effect == null:
		return "Angara FX"
	return "Angara FX — " + effect.display_name + (" *" if is_dirty() else "")

func _update_floating_window_title() -> void:
	if is_instance_valid(_floating_window):
		_floating_window.title = _floating_window_title()

func toggle_separate_window() -> void:
	if is_floating_window():
		dock_back_to_editor()
	else:
		undock_to_separate_window()

func undock_to_separate_window() -> bool:
	if is_floating_window() or not is_inside_tree():
		return false
	var tree := get_tree()
	if tree == null or tree.root == null:
		return false
	_dock_parent = get_parent()
	_dock_index = get_index()
	if _dock_parent == null:
		return false

	var win := Window.new()
	win.name = "AngaraFXFloatingWindow"
	win.title = _floating_window_title()
	win.disable_3d = true
	win.msaa_2d = Viewport.MSAA_DISABLED
	win.msaa_3d = Viewport.MSAA_DISABLED
	win.screen_space_aa = Viewport.SCREEN_SPACE_AA_DISABLED
	win.borderless = false
	win.unresizable = false
	win.transient = false
	win.wrap_controls = false
	win.min_size = Vector2i(960, 600)
	var start_w := maxi(int(size.x), 1280)
	var start_h := maxi(int(size.y), 800)
	win.size = Vector2i(start_w, start_h)
	win.close_requested.connect(dock_back_to_editor)
	tree.root.add_child(win)

	_reparenting_window = true
	reparent(win, false)
	_reparenting_window = false
	set_anchors_and_offsets_preset(Control.PRESET_FULL_RECT)
	visible = true
	_floating_window = win
	win.popup_centered(Vector2i(start_w, start_h))
	%Layout.refresh()
	%UndockWindow.accessibility_name = "Return Angara FX to the Godot editor main screen"
	%Status.text = "Detached to separate OS window (drag freely, maximize, or press F11 for fullscreen)."
	return true

func dock_back_to_editor() -> bool:
	if not is_instance_valid(_floating_window):
		return false
	var win := _floating_window
	_floating_window = null
	if is_instance_valid(_dock_parent):
		_reparenting_window = true
		reparent(_dock_parent, false)
		_reparenting_window = false
		if _dock_index >= 0 and _dock_index < _dock_parent.get_child_count():
			_dock_parent.move_child(self, _dock_index)
		set_anchors_and_offsets_preset(Control.PRESET_FULL_RECT)
		visible = true
	win.hide()
	win.queue_free()
	%Layout.refresh()
	%UndockWindow.accessibility_name = "Move Angara FX into a separate resizable OS window (F11 toggles fullscreen)"
	%Status.text = "Docked back to editor."
	return true

func set_editor_mode(value: bool) -> void:
	editor_mode = value
	if value and Engine.is_editor_hint():
		_editor_scale = maxf(EditorInterface.get_editor_scale(), 1.0)
		_apply_niagara_theme()
		_scale_control_tree(self)
		_fit_graph_card_widths()
	%Layout.refresh()

func add_workspace_extension(extension: Control) -> void:
	extension.workspace = self
	_workspace_extensions.append(extension)
	%ImportDock.add_child(extension)
	%Layout.refresh()
	if extension.has_method("get_modal_windows"):
		for modal: Window in extension.get_modal_windows():
			_register_modal_window(modal)
	var picker_ids := PackedInt64Array()
	for picker: FileDialog in extension.get_file_dialogs():
		picker_ids.append(picker.get_instance_id())
		picker.about_to_popup.connect(_picker_opening.bind(picker))
		_register_modal_window(picker)
	extension.tree_exiting.connect(_remove_workspace_extension.bind(extension, picker_ids), CONNECT_ONE_SHOT)

func _remove_workspace_extension(extension: Control, picker_ids: PackedInt64Array) -> void:
	if _reparenting_window:
		return
	_workspace_extensions.erase(extension)
	if is_inside_tree() and not is_queued_for_deletion():
		%Layout.refresh.call_deferred()
	for id in picker_ids:
		_picker_lists.erase(id)
		_picker_signatures.erase(id)

func _toggle_workspace_focus() -> void:
	if not editor_mode or not Engine.is_editor_hint():
		return
	EditorInterface.set_distraction_free_mode(not EditorInterface.is_distraction_free_mode_enabled())
	%FocusWorkspace.accessibility_name = "Restore sidebars" if EditorInterface.is_distraction_free_mode_enabled() else "Focus workspace"

func _scale_control_tree(node: Node) -> void:
	if not editor_mode or is_equal_approx(_editor_scale, 1.0):
		return
	if node is Control and node.has_theme_font_size_override("font_size"):
		if not node.has_meta("niagara_base_font_size"):
			node.set_meta("niagara_base_font_size", node.get_theme_font_size("font_size"))
		var base: int = maxi(11, int(node.get_meta("niagara_base_font_size")))
		node.add_theme_font_size_override("font_size", roundi(base * _editor_scale))
	if node is SpinBox:
		# SpinBox's LineEdit is internal, so get_children() omits the numeric face.
		_scale_control_tree(node.get_line_edit())
	for child in node.get_children():
		_scale_control_tree(child)

func is_dirty() -> bool:
	if effect == null:
		return false
	return _saved_fingerprint.is_empty() or _document_fingerprint() != _saved_fingerprint

func _document_fingerprint() -> String:
	if _fingerprint_invalid:
		_current_fingerprint = Fingerprint.compute(effect) if effect != null else ""
		_fingerprint_invalid = false
	return _current_fingerprint

func _invalidate_fingerprint() -> void:
	_fingerprint_invalid = true

func _track_document() -> void:
	if _tracked_effect != null and _tracked_effect.changed.is_connected(_invalidate_fingerprint):
		_tracked_effect.changed.disconnect(_invalidate_fingerprint)
	_tracked_effect = effect
	if _tracked_effect != null:
		_tracked_effect.changed.connect(_invalidate_fingerprint)
	_invalidate_fingerprint()

func _request_action(action: Callable) -> void:
	if is_dirty():
		pending_action = action
		%DiscardDialog.popup_centered()
	else:
		action.call()

func _new_effect() -> void:
	var resource: Resource = NBNativeWorkspaceDocument.new_effect(DOCUMENT_SCHEMAS)
	open_unsaved_effect(resource)

func open_unsaved_effect(resource: Resource) -> void:
	_open_in_tab(resource, "", true)
	%RecoveryTimer.start()

func _open_file(path: String) -> void:
	var resource: Resource
	if ResourceLoader.exists(path):
		resource = NBNativeWorkspaceDocument.load_effect(path, Effect)
	if resource == null:
		%Status.text = "Open failed: choose an Angara FX effect .tres."
		return
	# If this exact path is already open in a non-active tab, switch to it; if it's the active tab, reload it cleanly.
	for i in range(_tabs.size()):
		if str(_tabs[i].document_path) == path and not path.is_empty():
			if i == _active_tab_index:
				_load_document(resource, path)
			else:
				_activate_tab(i)
			return
	_open_in_tab(resource, path, false)

func request_open_resource(resource: Resource) -> void:
	if resource == null:
		return
	var path: String = resource.resource_path
	if not path.is_empty():
		for i in range(_tabs.size()):
			if str(_tabs[i].document_path) == path:
				_activate_tab(i)
				return
	_open_in_tab(resource, path, path.is_empty())

func _tab_is_dirty(tab: Dictionary) -> bool:
	return bool(tab.get("dirty", false))

func has_any_dirty_tab() -> bool:
	if _tabs.is_empty():
		return is_dirty()
	_snapshot_active_tab()
	for tab in _tabs:
		if _tab_is_dirty(tab):
			return true
	return false

func get_tab_count() -> int:
	return _tabs.size()

func get_active_tab_index() -> int:
	return _active_tab_index

func get_tab_sim_ticks(index: int) -> int:
	if index < 0 or index >= _tabs.size():
		return 0
	return int(_tabs[index].get("sim_ticks", 0))

func get_live_player_count() -> int:
	var count := 0
	if has_node("%World"):
		for c in %World.get_children():
			if c.has_method("get_particle_snapshot") or c.has_method("advance"):
				count += 1
	return count

func get_live_subviewport_count() -> int:
	return _count_subviewports(self)

func _count_subviewports(node: Node) -> int:
	var total := 1 if node is SubViewport else 0
	for c in node.get_children():
		total += _count_subviewports(c)
	return total

func _snapshot_active_tab() -> void:
	if _active_tab_index < 0 or _active_tab_index >= _tabs.size():
		return
	var tab: Dictionary = _tabs[_active_tab_index]
	tab.effect = effect
	tab.document_path = document_path
	tab.history = history
	tab.saved_version = saved_version
	tab.saved_fingerprint = _saved_fingerprint
	tab.dirty = is_dirty()
	tab.selected_emitter = selected_emitter
	tab.selected_emitters = selected_emitters.duplicate()
	tab.selected_stage = selected_stage
	tab.selected_module = selected_module
	tab.selected_renderer = selected_renderer
	tab.selection_kind = _selection_kind
	tab.isolated_emitters = _isolated_emitters.duplicate()
	tab.hidden_emitters = _hidden_emitters.duplicate()
	tab.collapsed_stages = _collapsed_stages.duplicate()
	tab.collapsed_sections = _collapsed_sections.duplicate()
	tab.active_details_category = _active_details_category
	tab.preview_time = preview_time
	tab.is_playing = false
	if has_node("%PreviewCamera"):
		tab.camera_pos = %PreviewCamera.position
	tab.preview_target = _preview_target
	if has_node("%Overview"):
		tab.overview_zoom = %Overview.zoom
		tab.overview_pan = %Overview.pan
		tab.overview_positions = %Overview.saved_positions()

func _open_in_tab(resource: Resource, path: String, make_dirty: bool) -> void:
	_snapshot_active_tab()
	var tab_history: UndoRedo
	if _tabs.is_empty() and is_instance_valid(history):
		tab_history = history
		tab_history.clear_history()
	else:
		tab_history = UndoRedo.new()
	var fp := "" if make_dirty else (Fingerprint.compute(resource) if (resource != null and not path.is_empty()) else "")
	var tab: Dictionary = {
		"id": _next_tab_id,
		"effect": resource,
		"document_path": path,
		"history": tab_history,
		"saved_version": -1 if make_dirty else tab_history.get_version(),
		"saved_fingerprint": fp,
		"dirty": make_dirty or path.is_empty(),
		"selected_emitter": null,
		"selected_emitters": [],
		"selected_stage": null,
		"selected_module": null,
		"selected_renderer": null,
		"selection_kind": "properties",
		"isolated_emitters": [],
		"collapsed_stages": {},
		"collapsed_sections": {},
		"active_details_category": "",
		"preview_time": 0.0,
		"is_playing": false,
		"camera_pos": Vector3(1.5, 0.95, 1.5),
		"preview_target": Vector3(0.0, 0.35, 0.0),
		"overview_zoom": 1.0,
		"overview_pan": Vector2.ZERO,
		"overview_positions": {},
		"sim_ticks": 0,
	}
	_next_tab_id += 1
	_tabs.append(tab)
	_activate_tab(_tabs.size() - 1)

func _activate_tab(index: int) -> void:
	if index < 0 or index >= _tabs.size():
		return
	_cancel_pending_preview_refresh()
	if _active_tab_index >= 0 and _active_tab_index < _tabs.size() and _active_tab_index != index:
		# Stop playback cleanly on outgoing tab so it consumes 0 CPU/GPU ticks in background.
		is_playing = false
		_snapshot_active_tab()
	_active_tab_index = index
	var tab: Dictionary = _tabs[index]
	effect = tab.effect
	_track_document()
	document_path = str(tab.document_path)
	history = tab.history
	saved_version = int(tab.saved_version)
	_saved_fingerprint = str(tab.saved_fingerprint)
	selected_emitter = tab.selected_emitter
	selected_emitters.clear()
	for em in tab.selected_emitters:
		selected_emitters.append(em)
	selected_stage = tab.selected_stage
	selected_module = tab.selected_module
	selected_renderer = tab.selected_renderer
	_selection_kind = str(tab.selection_kind)
	_isolated_emitters.clear()
	_hidden_emitters.assign(tab.get("hidden_emitters", []))
	for em in tab.isolated_emitters:
		_isolated_emitters.append(em)
	_collapsed_stages = tab.collapsed_stages.duplicate()
	_collapsed_sections = tab.collapsed_sections.duplicate()
	_active_details_category = str(tab.active_details_category)
	_last_details_context = ""
	material_renderer = null
	mesh_renderer = null
	mesh_entry = null
	_mesh_entry_expanded.clear()
	_renderer_advanced.clear()
	_active_curve_entry = null
	_active_curve_path = []
	_recovery_file = ""
	_recovery_version = -999
	_recovery_fingerprint = ""
	preview_time = float(tab.preview_time)
	is_playing = false
	_preview_target = tab.preview_target
	if has_node("%PreviewCamera"):
		%PreviewCamera.position = tab.camera_pos
		%PreviewCamera.look_at(_preview_target, Vector3.UP)
	if has_node("%Overview"):
		%Overview.set_node_positions(tab.overview_positions)
		%Overview.set_navigation(float(tab.overview_zoom), tab.overview_pan)
	_refresh_all()
	# Rebind single shared EffectPlayer to the active tab's document (0 players for inactive tabs).
	_apply_preview_at_time(preview_time, false)
	_update_floating_window_title()

func _request_close_tab(index: int) -> void:
	if index < 0 or index >= _tabs.size():
		return
	_cancel_pending_preview_refresh()
	if index == _active_tab_index:
		_snapshot_active_tab()
	if _tab_is_dirty(_tabs[index]):
		pending_action = _close_tab_now.bind(index)
		%DiscardDialog.popup_centered()
	else:
		_close_tab_now(index)

func _close_tab_now(index: int) -> void:
	if index < 0 or index >= _tabs.size():
		return
	var closing: Dictionary = _tabs[index]
	var h: UndoRedo = closing.get("history")
	_tabs.remove_at(index)
	if is_instance_valid(h):
		if h == history:
			history = UndoRedo.new()
		h.free()
	if _tabs.is_empty():
		_active_tab_index = -1
		effect = null
		_track_document()
		document_path = ""
		selected_emitter = null
		selected_emitters.clear()
		selected_stage = null
		selected_module = null
		selected_renderer = null
		is_playing = false
		if is_instance_valid(player):
			player.effect = null
		_refresh_all()
		_rebuild_tab_bar()
		_update_floating_window_title()
		return
	var next_idx := clampi(index if index < _tabs.size() else _tabs.size() - 1, 0, _tabs.size() - 1)
	_active_tab_index = -1
	_activate_tab(next_idx)

func _rebuild_tab_bar() -> void:
	if not has_node("%TabStrip"):
		return
	_clear(%TabStrip)
	%DocumentTabBar.visible = not _tabs.is_empty()
	for i in range(_tabs.size()):
		var tab: Dictionary = _tabs[i]
		var is_active := (i == _active_tab_index)
		var eff: Resource = tab.get("effect")
		var tab_dirty := is_dirty() if is_active else _tab_is_dirty(tab)
		var label_text: String = (str(eff.display_name) if eff != null else "Untitled") + (" *" if tab_dirty else "")

		var pill := PanelContainer.new()
		var bg := NiagaraTheme.BG_PANEL if is_active else NiagaraTheme.BG_DEEP
		var border := NiagaraTheme.SELECT_BORDER if is_active else NiagaraTheme.BORDER_SUBTLE
		var sb := NiagaraTheme.flat_box(bg, 3, 1, border, 6.0, 2.0)
		if is_active:
			sb.border_width_top = 2
		pill.add_theme_stylebox_override("panel", sb)
		%TabStrip.add_child(pill)

		var row := HBoxContainer.new()
		row.add_theme_constant_override("separation", 4)
		pill.add_child(row)

		var btn := Button.new()
		btn.flat = true
		btn.text = label_text
		btn.accessibility_name = str(tab.document_path) if not str(tab.document_path).is_empty() else "Unsaved system"
		btn.add_theme_font_size_override("font_size", NiagaraTheme.CAPTION)
		btn.add_theme_color_override("font_color", NiagaraTheme.TEXT_PRIMARY if is_active else NiagaraTheme.TEXT_SECONDARY)
		NiagaraTheme.apply_ghost_button(btn, Color(1, 1, 1, 0.05), 3.0, 1.0)
		btn.pressed.connect(_activate_tab.bind(i))
		row.add_child(btn)

		var close_btn := Button.new()
		close_btn.flat = true
		close_btn.icon = NiagaraTheme.icon("close", NiagaraTheme.TEXT_MUTED, 11)
		close_btn.accessibility_name = "Close tab"
		close_btn.custom_minimum_size = Vector2(18, 18)
		NiagaraTheme.apply_ghost_button(close_btn, NiagaraTheme.BG_HOVER, 1.0, 1.0)
		close_btn.pressed.connect(_request_close_tab.bind(i))
		row.add_child(close_btn)
		if is_active and %TabStrip.get_parent() is ScrollContainer:
			_scroll_to_control.call_deferred(pill)

func _scroll_to_control(control: Control) -> void:
	# A second refresh in the same frame can already have rebuilt tabs or channels.
	if is_instance_valid(control) and control.is_inside_tree() and control.get_parent().get_parent() is ScrollContainer:
		control.get_parent().get_parent().ensure_control_visible(control)

func _capture_selection() -> Dictionary:
	return NBNativeEditorActions.capture_selection(selected_emitters, selected_emitter, selected_stage, selected_module)

func _swap_document(resource: Resource, selection: Dictionary) -> void:
	effect = resource
	_track_document()
	var restored: Dictionary = NBNativeEditorActions.resolve_selection(effect, selection)
	selected_emitters = restored.emitters
	selected_emitter = restored.primary
	selected_stage = restored.stage
	selected_module = restored.module
	_recovery_version = -999
	_recovery_fingerprint = ""
	_document_changed()

func _load_document(resource: Resource, path: String) -> void:
	effect = resource
	_track_document()
	document_path = path
	selected_emitter = null
	selected_module = null
	selected_stage = null
	selected_renderer = null
	material_renderer = null
	mesh_renderer = null
	mesh_entry = null
	_mesh_entry_expanded.clear()
	_renderer_advanced.clear()
	_isolated_emitters.clear()
	_hidden_emitters.clear()
	_collapsed_stages.clear()
	_active_curve_entry = null
	_active_curve_path = []
	_selection_kind = "properties"
	selected_emitters.clear()
	%Overview.clear_positions()
	_recovery_file = ""
	_recovery_version = -999
	_recovery_fingerprint = ""
	history.clear_history()
	saved_version = history.get_version()
	_saved_fingerprint = _document_fingerprint() if not path.is_empty() else ""
	_refresh_all()
	_restart()
	%Overview.reset_view()
	if _active_tab_index < 0 or _active_tab_index >= _tabs.size():
		var tab_hist := history
		_tabs.append({
			"id": _next_tab_id,
			"effect": effect,
			"document_path": document_path,
			"history": tab_hist,
			"saved_version": saved_version,
			"saved_fingerprint": _saved_fingerprint,
			"selected_emitter": null,
			"selected_emitters": [],
			"selected_stage": null,
			"selected_module": null,
			"selected_renderer": null,
			"selection_kind": "properties",
			"isolated_emitters": [],
			"collapsed_stages": {},
			"collapsed_sections": {},
			"active_details_category": "",
			"preview_time": 0.0,
			"is_playing": false,
			"camera_pos": %PreviewCamera.position if has_node("%PreviewCamera") else Vector3(1.5, 0.95, 1.5),
			"preview_target": _preview_target,
			"overview_zoom": 1.0,
			"overview_pan": Vector2.ZERO,
			"overview_positions": {},
			"sim_ticks": 0,
		})
		_next_tab_id += 1
		_active_tab_index = _tabs.size() - 1
	else:
		_snapshot_active_tab()
	_rebuild_tab_bar()
	_update_floating_window_title()

func _show_save_dialog() -> void:
	if effect == null:
		return
	%SaveDialog.current_file = (effect.display_name.validate_filename() + ".tres") if document_path.is_empty() else document_path.get_file()
	%SaveDialog.popup_centered_ratio(0.8)

func save_document() -> void:
	if effect == null:
		return
	if document_path.is_empty():
		_show_save_dialog()
	else:
		_save_to(document_path)

func _show_player_scene_dialog() -> void:
	if document_path.is_empty() or is_dirty():
		%Status.text = "Save the effect before creating a player scene."
		return
	%PlayerSceneDialog.current_path = document_path.get_basename() + ".tscn"
	%PlayerSceneDialog.popup_centered_ratio(0.8)

func _save_player_scene(path: String) -> void:
	if document_path.is_empty() or is_dirty() or not path.begins_with("res://") or path.get_extension().to_lower() != "tscn":
		%Status.text = "Save the effect first and choose a .tscn inside the project."
		return
	var saved := ResourceLoader.load(document_path, "", ResourceLoader.CACHE_MODE_IGNORE)
	if saved == null or saved.get_script() != Effect:
		%Status.text = "The saved effect could not be loaded."
		return
	var instance := AngaraEffect3D.new()
	instance.name = "ParticleEffect"
	instance.effect = saved
	var scene := PackedScene.new()
	var error := scene.pack(instance)
	instance.free()
	if error == OK:
		error = ResourceSaver.save(scene, path)
	%Status.text = "Created player scene: " + path if error == OK else "Scene save failed: " + error_string(error)

func _save_to(path: String) -> void:
	var saved: Dictionary = NBNativeWorkspaceDocument.save_effect(effect, path)
	path = saved.path
	var result: Error = saved.error
	if result != OK:
		%Status.text = "Save failed (%s). Changes remain in memory." % error_string(result)
		return
	document_path = path
	saved_version = history.get_version()
	_invalidate_fingerprint()
	_saved_fingerprint = _document_fingerprint()
	_update_title()
	preserve_session()
	var problem := SavedEffects.publish(effect, path)
	%Status.text = "Saved text resource: " + path if problem.is_empty() else "Saved %s. %s" % [path, problem]

func _update_title() -> void:
	%DocumentTitle.text = "No effect open" if effect == null else effect.display_name + (" *" if is_dirty() else "")
	%UndoEdit.disabled = not history.has_undo()
	%RedoEdit.disabled = not history.has_redo()
	%SaveEffect.disabled = effect == null
	%SaveAsEffect.disabled = effect == null
	%SavePlayerScene.disabled = effect == null
	%AddEmitter.disabled = effect == null
	%AddSpriteEmitter.disabled = effect == null
	%AddEmitterMenu.disabled = effect == null
	%SelectSystem.disabled = effect == null
	%ToggleParamCreator.disabled = effect == null
	_rebuild_tab_bar()
	_update_floating_window_title()
	document_state_changed.emit()

func _clear(container: Node) -> void:
	var previous_refreshing: bool = _refreshing
	_refreshing = true
	for child in container.get_children():
		child.queue_free()
		container.remove_child(child)
	_refreshing = previous_refreshing

func _refresh_all() -> void:
	_validate_selection()
	_prune_isolation()
	_build_overview()
	_build_stack()
	_build_parameters()
	_build_system_panel()
	_build_details()
	_build_tracks()
	_build_curves_list()
	_update_title()
	_update_diagnostics()
	_scale_control_tree(self)

func _prune_isolation() -> void:
	for group in [_isolated_emitters, _hidden_emitters]:
		for index in range(group.size() - 1, -1, -1):
			if effect == null or group[index] not in effect.emitters:
				group.remove_at(index)

func _toggle_preview_visibility(emitter: Resource) -> void:
	if effect == null or emitter not in effect.emitters:
		return
	if emitter in _hidden_emitters:
		_hidden_emitters.erase(emitter)
	else:
		_hidden_emitters.append(emitter)
	_apply_isolation_filter()
	_refresh_selection_highlight()
	_update_transport()

func _toggle_isolate_emitter(emitter: Resource) -> void:
	if emitter == null or effect == null:
		return
	if emitter in _isolated_emitters:
		_isolated_emitters.erase(emitter)
	else:
		_isolated_emitters.append(emitter)
	_apply_isolation_filter()
	_refresh_selection_highlight()
	_build_system_panel()
	_update_transport()

func _apply_isolation_filter() -> void:
	if not is_instance_valid(player):
		return
	var names := PackedStringArray()
	var filtering := effect != null and (not _isolated_emitters.is_empty() or not _hidden_emitters.is_empty())
	if filtering:
		for em in effect.emitters:
			if em not in _hidden_emitters and (_isolated_emitters.is_empty() or em in _isolated_emitters):
				names.append(em.display_name)
	player.set_render_emitter_filter(names, filtering)
	_request_preview_redraw()

func _collect_diagnostic_map() -> Dictionary:
	# Returns {emitter_name: {worst: "error"|"warning", by_module: {module_name: "error"|"warning"}}}
	var map := {}
	var entries := []
	if effect != null:
		entries.append_array(effect.diagnostics)
	if is_instance_valid(player):
		entries.append_array(player.diagnostics)
	for d in entries:
		var sev: String = str(d.get("severity", "info")).to_lower()
		if sev not in ["error", "warning"]:
			continue
		var em: String = str(d.get("emitter", ""))
		var mod: String = str(d.get("module", ""))
		if not map.has(em):
			map[em] = {"worst": sev, "by_module": {}}
		elif sev == "error":
			map[em]["worst"] = "error"
		if not mod.is_empty():
			var prev: String = map[em]["by_module"].get(mod, "")
			if prev.is_empty() or sev == "error":
				map[em]["by_module"][mod] = sev
	return map

func _build_overview() -> void:
	var offsets := {}
	for old in %EmitterCards.get_children():
		if old.get_meta("owner_id", 0) == (effect.get_instance_id() if effect != null else 0):
			offsets[old.get_meta("card_key")] = old.body.scroll_vertical
	_clear(%EmitterCards)
	_graph_module_rows.clear()
	_graph_owners.clear()
	_stage_headers.clear()
	_emitter_count_labels.clear()
	if effect == null:
		return
	var diag_map := _collect_diagnostic_map()
	_append_graph_card(effect, true, diag_map)
	for emitter in effect.emitters:
		_append_graph_card(emitter, false, diag_map)
	_refresh_selection_highlight()
	_scale_control_tree(%EmitterCards)
	_fit_graph_card_widths()
	for card in %EmitterCards.get_children():
		var key: String = card.get_meta("card_key")
		if offsets.has(key) and %StackSearch.text.is_empty():
			card.restore_scroll.call_deferred(offsets[key])
	if not %StackSearch.text.strip_edges().is_empty():
		%OverviewHint.visible = _graph_module_rows.is_empty()
		%OverviewHint.text = "No modules found. Try a different name."
		if not _graph_module_rows.is_empty():
			_reveal_graph_row.call_deferred(_graph_module_rows[0])
	else:
		%OverviewHint.visible = false

func _reveal_graph_row(item: Dictionary) -> void:
	if not is_instance_valid(item.get("panel")) or not item.panel.is_inside_tree():
		return
	var card: Control = _graph_owners.get(item.owner)
	if is_instance_valid(card):
		%Overview.reveal(card.get_meta("card_key"))
		card.reveal_row(item.panel)

func _attach_card_drag_and_menu(btn: Button, card: Control, card_key: String, owner: Resource, is_system: bool) -> void:
	var state := {"down": false, "start": Vector2.ZERO, "dragging": false}
	btn.gui_input.connect(func(event: InputEvent):
		if event is InputEventMouseButton:
			if event.button_index == MOUSE_BUTTON_RIGHT and not event.pressed:
				if not is_system:
					_show_emitter_context_menu(owner, get_global_mouse_position())
				else:
					_show_canvas_context_menu(get_global_mouse_position())
				btn.accept_event()
			elif event.button_index == MOUSE_BUTTON_LEFT:
				if event.pressed:
					if event.double_click and not is_system:
						_select_emitter(owner)
						_show_emitter_rename()
						btn.accept_event()
						return
					state.down = true
					state.start = event.global_position
					state.dragging = false
				else:
					state.down = false
					state.dragging = false
		elif event is InputEventMouseMotion and state.down:
			if not (event.button_mask & MOUSE_BUTTON_MASK_LEFT):
				state.down = false
				state.dragging = false
				return
			if not state.dragging and event.global_position.distance_to(state.start) > 5.0:
				state.dragging = true
				state.down = false
				%Overview.start_card_drag(card, card_key)
				btn.accept_event()
	)

func _append_graph_card(owner: Resource, is_system: bool, diag_map: Dictionary) -> void:
	var card = SystemCard.instantiate() if is_system else EmitterCard.instantiate()
	%EmitterCards.add_child(card)
	var card_key: String = "system" if is_system else owner.stable_id
	if card_key.is_empty() or (not is_system and card_key == "system"):
		card_key = "owner_%d" % owner.get_instance_id()
	card.set_meta("card_key", card_key)
	card.set_meta("owner_id", effect.get_instance_id())
	_graph_owners[owner] = card
	card.configure_fold(card_key + "|Card", _collapsed_stages, not %StackSearch.text.is_empty())
	%Overview.watch_card(card)
	if not is_system and owner != null:
		card.set_meta("emitter", owner)
	card.set_meta("system", is_system)
	card.set_meta("enabled", true if is_system else owner.enabled)

	var title_btn: Button = card.get_node("Content/HeaderPanel/Header/Title")
	title_btn.text = owner.display_name
	title_btn.accessibility_name = "Select " + owner.display_name + ". Drag to move the card."
	_attach_card_drag_and_menu(title_btn, card, card_key, owner, is_system)

	var issue_btn: Button = card.get_node("Content/HeaderPanel/Header/IssueBtn")
	var em_diag: Dictionary = diag_map.get("" if is_system else owner.display_name, {})
	if not em_diag.is_empty():
		var worst: String = str(em_diag.get("worst", "warning"))
		issue_btn.visible = true
		issue_btn.text = ""
		issue_btn.icon = NiagaraTheme.icon("error" if worst == "error" else "warning", NiagaraTheme.STATUS_ERROR if worst == "error" else NiagaraTheme.STATUS_WARN, 14)
		issue_btn.accessibility_name = "Click to open diagnostics log"
		issue_btn.pressed.connect(func(): %BottomSplit.current_tab = 2)

	var body_inner := card.get_node("Content/Body/Inner")
	if is_system:
		title_btn.icon = NiagaraTheme.icon("system", NiagaraTheme.TEXT_SECONDARY, 14)
		title_btn.pressed.connect(_select_emitter.bind(null))
		var props_btn: Button = body_inner.get_node("Properties")
		props_btn.icon = NiagaraTheme.icon("layout", NiagaraTheme.TEXT_SECONDARY, 13)
		props_btn.pressed.connect(_select_emitter.bind(null))
		NiagaraTheme.apply_ghost_button(props_btn, NiagaraTheme.BG_HOVER, 5.0, 2.0)

		var params_btn: Button = body_inner.get_node("Summary")
		params_btn.icon = NiagaraTheme.icon("link", NiagaraTheme.TEXT_SECONDARY, 13)
		params_btn.text = "User Parameters (%d)" % effect.user_parameters.size()
		params_btn.pressed.connect(_show_user_parameters)
		NiagaraTheme.apply_ghost_button(params_btn, NiagaraTheme.BG_HOVER, 5.0, 2.0)
	else:
		title_btn.pressed.connect(_card_selected.bind(owner))
		var quick_bar := card.get_node("Content/QuickBar")
		var enabled_cb: Button = quick_bar.get_node("Enabled")
		enabled_cb.toggled.connect(func(muted): _edit_property(owner, "enabled", not muted, "Toggle emitter"))
		var isolate_btn: Button = quick_bar.get_node("IsolateBtn")
		isolate_btn.pressed.connect(_toggle_isolate_emitter.bind(owner))
		var eye: Button = card.get_node("Content/HeaderPanel/Header/VisibleInPreview")
		eye.pressed.connect(_toggle_preview_visibility.bind(owner))
		var props_btn: Button = quick_bar.get_node("Properties")
		props_btn.pressed.connect(_select_and_reveal.bind(owner))
		NiagaraTheme.apply_ghost_button(props_btn, NiagaraTheme.BG_HOVER, 5.0, 2.0)

		var is_local: bool = bool(owner.get_input("LocalSpace", false))
		var local_btn: Button = quick_bar.get_node("LocalSpaceToggle")
		local_btn.text = "Local" if is_local else "World"
		NiagaraTheme.apply_pill_button(local_btn, NiagaraTheme.BG_ELEVATED if is_local else NiagaraTheme.BG_RECESSED, NiagaraTheme.BORDER_NORMAL if is_local else NiagaraTheme.BORDER_SUBTLE, 5.0, 1.0)
		local_btn.add_theme_font_size_override("font_size", NiagaraTheme.CAPTION)
		local_btn.pressed.connect(func(): _set_emitter_setting(owner, "LocalSpace", not is_local, "Toggle Local Space"))

		var raw_target: Variant = owner.get_input("SimTarget", "CPU")
		var target_name: String = str(raw_target.get("name", "CPU")) if raw_target is Dictionary else str(raw_target)
		var is_gpu: bool = (target_name == "GPUComputeSim")
		var target_btn: Button = card.get_node("Content/HeaderPanel/Header/SimTargetToggle")
		target_btn.text = "GPU" if is_gpu else "CPU"
		NiagaraTheme.apply_pill_button(target_btn, NiagaraTheme.CAT_PARTICLE_BG if is_gpu else NiagaraTheme.CAT_SYSTEM_BG, Color.TRANSPARENT, 6, 2)
		target_btn.add_theme_color_override("font_color", NiagaraTheme.STATUS_OK if is_gpu else NiagaraTheme.SELECT_ACCENT)
		target_btn.add_theme_font_size_override("font_size", NiagaraTheme.CAPTION)
		target_btn.pressed.connect(func(): _set_emitter_setting(owner, "SimTarget", "CPU" if is_gpu else "GPUComputeSim", "Toggle Sim Target"))

		var cnt_lbl: Label = quick_bar.get_node("CountLabel")
		_emitter_count_labels[owner.stable_id] = cnt_lbl

	var names: Array = ["SystemSpawn", "SystemUpdate"] if is_system else ["EmitterSpawn", "EmitterUpdate", "ParticleSpawn", "ParticleUpdate"]
	for stage in owner.stages:
		if stage.stage_name not in names:
			names.append(stage.stage_name)
	for stage_name in names:
		_append_graph_stage(body_inner.get_node("Stages"), owner, stage_name, em_diag.get("by_module", {}))

	if not is_system:
		var render_section := body_inner.get_node("RenderSection")
		var render_header: PanelContainer = render_section.get_node("RenderHeader")
		render_header.get_node("Row/Title").add_theme_color_override("font_color", NiagaraTheme.CAT_RENDER)
		render_header.add_theme_stylebox_override("panel", NiagaraTheme.stage_header_style(NiagaraTheme.CAT_RENDER, false))
		var render_key: String = owner.stable_id + "|Render"
		var r_collapsed: bool = _collapsed_stages.get(render_key, false)
		var r_collapse_btn: Button = render_header.get_node("Row/Collapse")
		r_collapse_btn.accessibility_name = "Collapse or expand renderers"
		r_collapse_btn.icon = NiagaraTheme.icon("chevron_right" if r_collapsed else "chevron_down", NiagaraTheme.TEXT_SECONDARY, 11)
		NiagaraTheme.apply_ghost_button(r_collapse_btn, Color(1, 1, 1, 0.08), 1.0, 1.0)
		var renderers_box: VBoxContainer = render_section.get_node("Renderers")
		renderers_box.visible = not r_collapsed
		r_collapse_btn.pressed.connect(func():
			_collapsed_stages[render_key] = not _collapsed_stages.get(render_key, false)
			renderers_box.visible = not _collapsed_stages[render_key]
			r_collapse_btn.icon = NiagaraTheme.icon("chevron_right" if not renderers_box.visible else "chevron_down", NiagaraTheme.TEXT_SECONDARY, 11)
		)

		var add_menu: MenuButton = render_header.get_node("Row/AddRendererMenu")
		NiagaraTheme.apply_ghost_button(add_menu, Color(1, 1, 1, 0.1), 5.0, 1.0)
		add_menu.icon = NiagaraTheme.icon("plus", NiagaraTheme.TEXT_SECONDARY, 14)
		var r_popup := add_menu.get_popup()
		r_popup.clear()
		r_popup.add_icon_item(NiagaraTheme.icon("sprite", NiagaraTheme.CAT_RENDER, 14), "Sprite Renderer", 0)
		r_popup.add_icon_item(NiagaraTheme.icon("mesh", NiagaraTheme.CAT_RENDER, 14), "Mesh Renderer", 1)
		r_popup.add_icon_item(NiagaraTheme.icon("ribbon", NiagaraTheme.CAT_RENDER, 14), "Ribbon Renderer", 2)
		r_popup.id_pressed.connect(func(id: int):
			var types := ["SpriteRenderer", "MeshRenderer", "RibbonRenderer"]
			if id >= 0 and id < types.size():
				_graph_add_renderer(owner, types[id])
		)

		var query := str(%StackSearch.text).strip_edges().to_lower()
		if not query.is_empty():
			renderers_box.visible = true
		for renderer in owner.renderers:
			if not query.is_empty() and not renderer.renderer_type.to_lower().contains(query) and not Metadata.human_module_name(renderer.renderer_type).to_lower().contains(query):
				continue
			var r_panel := PanelContainer.new()
			var r_sel: bool = (renderer == selected_renderer)
			r_panel.add_theme_stylebox_override("panel", NiagaraTheme.module_row_style(NiagaraTheme.CAT_RENDER, r_sel))
			renderers_box.add_child(r_panel)

			var r_hbox := HBoxContainer.new()
			r_hbox.add_theme_constant_override("separation", 4)
			r_panel.add_child(r_hbox)

			var r_en := CheckBox.new()
			r_en.set_pressed_no_signal(renderer.enabled)
			r_en.toggled.connect(func(v: bool): _edit_property(renderer, "enabled", v, "Toggle renderer"))
			r_hbox.add_child(r_en)

			var r_btn := Button.new()
			r_btn.flat = true
			r_btn.size_flags_horizontal = Control.SIZE_EXPAND_FILL
			r_btn.alignment = HORIZONTAL_ALIGNMENT_LEFT
			r_btn.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
			r_btn.text = Metadata.human_module_name(renderer.renderer_type)
			var r_icon := "mesh" if renderer.renderer_type == "MeshRenderer" else ("ribbon" if renderer.renderer_type == "RibbonRenderer" else "sprite")
			r_btn.icon = NiagaraTheme.icon(r_icon, NiagaraTheme.CAT_RENDER, 13)
			NiagaraTheme.apply_ghost_button(r_btn, Color(1, 1, 1, 0.06), 3.0, 2.0)
			r_btn.pressed.connect(_graph_renderer_selected.bind(owner, renderer))
			r_btn.gui_input.connect(func(ev: InputEvent):
				if ev is InputEventMouseButton and ev.button_index == MOUSE_BUTTON_RIGHT and not ev.pressed:
					_show_renderer_context_menu(owner, renderer, get_global_mouse_position())
					r_btn.accept_event()
			)
			r_hbox.add_child(r_btn)
			_graph_module_rows.append({"panel": r_panel, "button": r_btn, "module": renderer, "owner": owner, "accent": NiagaraTheme.CAT_RENDER})
		render_section.visible = query.is_empty() or renderers_box.get_child_count() > 0

func _append_graph_stage(parent: Node, owner: Resource, stage_name: String, module_diags: Dictionary) -> void:
	var stage: Resource = owner.get_stage(stage_name)
	var group = GraphStage.instantiate()
	parent.add_child(group)
	var header_panel: PanelContainer = group.get_node("Header")
	var accent: Color = NiagaraTheme.category_color(stage_name)
	var is_stage_sel := (_selection_kind == "stage" and selected_stage == stage and stage != null)
	header_panel.add_theme_stylebox_override("panel", NiagaraTheme.stage_header_style(accent, is_stage_sel))
	_stage_headers.append({"panel": header_panel, "stage": stage, "accent": accent})

	var stage_key: String = owner.stable_id + "|" + stage_name
	var collapsed: bool = _collapsed_stages.get(stage_key, false) and %StackSearch.text.is_empty()
	var collapse_btn: Button = header_panel.get_node("Row/Collapse")
	collapse_btn.accessibility_name = "Collapse or expand " + _stage_title(stage_name)
	collapse_btn.icon = NiagaraTheme.icon("chevron_right" if collapsed else "chevron_down", NiagaraTheme.TEXT_SECONDARY, 11)
	NiagaraTheme.apply_ghost_button(collapse_btn, Color(1, 1, 1, 0.08), 1.0, 1.0)
	var modules_box: VBoxContainer = group.get_node("Modules")
	modules_box.visible = not collapsed
	collapse_btn.pressed.connect(func():
		_collapsed_stages[stage_key] = not _collapsed_stages.get(stage_key, false)
		modules_box.visible = not _collapsed_stages[stage_key]
		collapse_btn.icon = NiagaraTheme.icon("chevron_right" if not modules_box.visible else "chevron_down", NiagaraTheme.TEXT_SECONDARY, 11)
		%Overview.call_deferred("place_cards")
	)

	var title = header_panel.get_node("Row/Title")
	title.text = _stage_title(stage_name)
	title.workspace = self
	title.stage = stage
	title.add_theme_color_override("font_color", accent)
	NiagaraTheme.heading(title, NiagaraTheme.CAPTION)
	NiagaraTheme.apply_ghost_button(title, Color(1, 1, 1, 0.06), 2.0, 1.0)
	title.pressed.connect(_graph_stage_selected.bind(owner, stage_name))
	title.gui_input.connect(func(ev: InputEvent):
		if ev is InputEventMouseButton and ev.button_index == MOUSE_BUTTON_RIGHT and not ev.pressed:
			_show_stage_context_menu(owner, stage_name, stage, get_global_mouse_position())
			title.accept_event()
	)

	var add_btn: Button = header_panel.get_node("Row/Add")
	add_btn.visible = not Registry.list_for_stage(stage_name).is_empty()
	add_btn.text = ""
	add_btn.icon = NiagaraTheme.icon("plus", NiagaraTheme.TEXT_SECONDARY, 14)
	add_btn.accessibility_name = "Add a module to " + _stage_title(stage_name)
	NiagaraTheme.apply_ghost_button(add_btn, Color(1, 1, 1, 0.12), 3.0, 2.0)
	add_btn.pressed.connect(_graph_add_module.bind(owner, stage_name))

	var paste_btn: Button = header_panel.get_node("Row/Paste")
	paste_btn.visible = stage != null and not _clipboard_text.is_empty()
	paste_btn.text = "Paste"
	NiagaraTheme.apply_ghost_button(paste_btn, Color(1, 1, 1, 0.1), 4.0, 1.0)
	paste_btn.pressed.connect(_graph_paste_module.bind(owner, stage))

	var query: String = %StackSearch.text.to_lower().strip_edges()
	if stage == null:
		group.visible = query.is_empty()
		return
	for module in stage.operations:
		var human := Metadata.human_module_name(module.module_name)
		if not query.is_empty() and not module.module_name.to_lower().contains(query) and not human.to_lower().contains(query):
			continue
		var row: PanelContainer = StackRow.instantiate()
		modules_box.add_child(row)
		row.add_theme_stylebox_override("panel", NiagaraTheme.module_row_style(accent, module == selected_module))

		var button = row.get_node("Row/Select")
		button.text = human
		button.accessibility_name = module.module_name
		button.workspace = self
		button.stage = stage
		button.module = module
		NiagaraTheme.apply_ghost_button(button, Color(1, 1, 1, 0.05), 3.0, 2.0)
		button.pressed.connect(_graph_module_selected.bind(owner, stage, module))
		button.gui_input.connect(func(ev: InputEvent):
			if ev is InputEventMouseButton and ev.button_index == MOUSE_BUTTON_RIGHT and not ev.pressed:
				_graph_module_selected(owner, stage, module)
				_show_module_context_menu(owner, stage, module, get_global_mouse_position())
				button.accept_event()
		)

		var enabled_cb: CheckBox = row.get_node("Row/Enabled")
		enabled_cb.set_pressed_no_signal(module.enabled)
		enabled_cb.toggled.connect(func(value): _edit_property(module, "enabled", value, "Toggle module"))

		_populate_module_badges(row.get_node("Row/Badges"), module, module_diags.get(module.module_name, ""))
		_graph_module_rows.append({"panel": row, "button": button, "module": module, "owner": owner, "accent": accent})
	group.visible = query.is_empty() or modules_box.get_child_count() > 0

func _populate_module_badges(container: HBoxContainer, module: Resource, diag_sev: String) -> void:
	var has_ref := false
	var has_call := false
	var has_curve := false
	for inp: Resource in module.inputs:
		if inp.value is Dictionary:
			var kind := str(inp.value.get("kind", ""))
			if kind == "reference":
				has_ref = true
			elif kind == "curve":
				has_curve = true
			elif kind == "call":
				has_call = true
				if str(inp.value.get("name", "")).contains("Curve"):
					has_curve = true
	if has_ref:
		var r_ic := TextureRect.new()
		r_ic.texture = NiagaraTheme.icon("link", NiagaraTheme.TEXT_SECONDARY, 12)
		r_ic.stretch_mode = TextureRect.STRETCH_KEEP_CENTERED
		r_ic.accessibility_name = "Uses parameter or attribute binding"
		container.add_child(r_ic)
	if has_call:
		var d_ic := TextureRect.new()
		d_ic.texture = NiagaraTheme.icon("dynamic", NiagaraTheme.TEXT_SECONDARY, 12)
		d_ic.stretch_mode = TextureRect.STRETCH_KEEP_CENTERED
		d_ic.accessibility_name = "Uses dynamic input"
		container.add_child(d_ic)
	if has_curve:
		var c_ic := TextureRect.new()
		c_ic.texture = NiagaraTheme.icon("curve", NiagaraTheme.TEXT_SECONDARY, 12)
		c_ic.stretch_mode = TextureRect.STRETCH_KEEP_CENTERED
		c_ic.accessibility_name = "Uses curve"
		container.add_child(c_ic)
	if not diag_sev.is_empty():
		var s_ic := TextureRect.new()
		s_ic.texture = NiagaraTheme.icon("error" if diag_sev == "error" else "warning", NiagaraTheme.STATUS_ERROR if diag_sev == "error" else NiagaraTheme.STATUS_WARN, 12)
		s_ic.stretch_mode = TextureRect.STRETCH_KEEP_CENTERED
		s_ic.accessibility_name = "Has %s in Log" % diag_sev
		container.add_child(s_ic)

func _human_title(value: String) -> String:
	return Metadata.human_module_name(value)

func _fit_graph_card_widths() -> void:
	%Overview.ui_scale = _editor_scale
	%Overview.place_cards()
	%Overview.queue_layout()

func _graph_owner_selected(owner: Resource) -> void:
	selected_emitter = null if owner == effect else owner
	selected_emitters.clear()
	if selected_emitter != null:
		selected_emitters.append(selected_emitter)
	selected_module = null
	selected_stage = null
	selected_renderer = null
	_selection_kind = "properties"
	_build_stack()
	_refresh_selection_highlight()

func _graph_module_selected(owner: Resource, stage: Resource, module: Resource) -> void:
	_graph_owner_selected(owner)
	selected_stage = stage
	_select_module(module)
	_refresh_selection_highlight()
	_reveal_selected_row()

func _graph_stage_selected(owner: Resource, stage_name: String) -> void:
	_graph_owner_selected(owner)
	selected_stage = owner.get_stage(stage_name)
	_selection_kind = "stage"
	_build_details()
	%DetailsTitle.text = _stage_title(stage_name)
	_refresh_selection_highlight()

func _graph_add_module(owner: Resource, stage_name: String) -> void:
	_graph_owner_selected(owner)
	var stage: Resource = owner.get_stage(stage_name)
	if stage == null:
		stage = Stage.new()
		stage.stable_id = _new_id()
		stage.stage_name = stage_name
		var stages: Array[Resource] = owner.stages.duplicate()
		stages.append(stage)
		_edit_property(owner, "stages", stages, "Add " + stage_name)
	_show_module_menu(stage)

func _graph_paste_module(owner: Resource, stage: Resource) -> void:
	_graph_owner_selected(owner)
	selected_stage = stage
	paste_module(stage)
	_refresh_selection_highlight()

func _graph_renderer_selected(owner: Resource, renderer: Resource) -> void:
	_graph_owner_selected(owner)
	_show_renderer(renderer)
	_refresh_selection_highlight()
	_reveal_selected_row()

func _graph_add_renderer(owner: Resource, renderer_type: String = "SpriteRenderer") -> void:
	_graph_owner_selected(owner)
	_add_renderer(renderer_type)

func _show_user_parameters() -> void:
	_graph_owner_selected(effect)
	_selection_kind = "parameters"
	_build_details()
	_refresh_selection_highlight()

func _card_selected(emitter: Resource) -> void:
	var additive: bool = Input.is_key_pressed(KEY_CTRL) or Input.is_key_pressed(KEY_META) or Input.is_key_pressed(KEY_SHIFT)
	if additive:
		if emitter in selected_emitters:
			selected_emitters.erase(emitter)
		else:
			selected_emitters.append(emitter)
		selected_emitter = selected_emitters.back() if not selected_emitters.is_empty() else null
		selected_module = null
		selected_stage = null
		selected_renderer = null
		_selection_kind = "properties"
		_build_stack()
		_build_details()
		_refresh_selection_highlight()
	else:
		_select_and_reveal(emitter)

func _refresh_selection_highlight() -> void:
	for card in %EmitterCards.get_children():
		var system: bool = card.get_meta("system", false)
		var em: Resource = card.get_meta("emitter") if card.has_meta("emitter") else null
		var selected: bool = (selected_emitter == null) if system else (em in selected_emitters)
		var isolated: bool = not system and em in _isolated_emitters
		var disabled: bool = not system and not em.enabled
		card.set_meta("selected", selected)
		card.set_meta("isolated", isolated)
		card.add_theme_stylebox_override("panel", NiagaraTheme.node_card_style(system, selected, isolated, disabled))
		var hp: PanelContainer = card.get_node("Content/HeaderPanel")
		hp.add_theme_stylebox_override("panel", NiagaraTheme.node_header_style(system, selected, disabled))
		card.set_preview_state(disabled, isolated, em in _hidden_emitters)
		card.reveal_row(null)

	for item in _stage_headers:
		if is_instance_valid(item.panel):
			var active: bool = _selection_kind == "stage" and item.stage != null and selected_stage == item.stage
			item.panel.add_theme_stylebox_override("panel", NiagaraTheme.stage_header_style(item.accent, active))

	for item in _graph_module_rows:
		if is_instance_valid(item.panel) and is_instance_valid(item.button):
			var is_sel: bool = item.module == selected_module or item.module == selected_renderer
			if is_sel and _graph_owners.has(item.owner):
				_graph_owners[item.owner].reveal_row(item.panel)
			item.panel.add_theme_stylebox_override("panel", NiagaraTheme.module_row_style(item.accent, is_sel))
			item.button.add_theme_color_override("font_color", Color.WHITE if is_sel else (NiagaraTheme.TEXT_PRIMARY if item.module.enabled else NiagaraTheme.TEXT_MUTED))

	%Overview.queue_redraw()
	_update_timeline_selection()

func _reveal_selected_row() -> void:
	for item in _graph_module_rows:
		if item.module == selected_module or item.module == selected_renderer:
			_reveal_graph_row(item)
			break
	if %PanelSwitcher.visible and not %Right.visible:
		%Layout.select_panel(2)

func _validate_selection() -> void:
	var state: Dictionary = NBNativeEditorActions.validate_selection(effect, {"emitters": selected_emitters, "primary": selected_emitter, "stage": selected_stage, "module": selected_module, "renderer": selected_renderer})
	selected_emitters = state.emitters
	selected_emitter = state.primary
	selected_stage = state.stage
	selected_module = state.module
	selected_renderer = state.renderer

func _select_emitter(emitter: Resource) -> void:
	selected_renderer = null
	_selection_kind = "properties"
	selected_emitter = emitter
	selected_module = null
	selected_stage = null
	selected_emitters.clear()
	if emitter != null:
		selected_emitters.append(emitter)
	_build_stack()
	_build_details()
	_refresh_selection_highlight()

func _build_stack() -> void:
	if effect == null:
		%SelectionTitle.text = "SELECTION"
		return
	var owner: Resource = selected_emitter if selected_emitter != null else effect
	%SelectionTitle.text = owner.display_name.to_upper()

func _stage_title(stage_name: String) -> String:
	return stage_name.replace("System", "System ").replace("Emitter", "Emitter ").replace("Particle", "Particle ").strip_edges()

func _select_module(module: Resource) -> void:
	_selection_kind = "module"
	selected_renderer = null
	selected_module = module
	selected_stage = _selected_stage()
	_build_details()
	_refresh_selection_highlight()

func _populate_selection_actions(kind: String) -> void:
	_clear(%SelectionActions)
	if kind == "module" and selected_module != null:
		var en := CheckBox.new()
		en.button_pressed = selected_module.enabled
		en.accessibility_name = "Enable/disable module"
		en.toggled.connect(func(v: bool): _edit_property(selected_module, "enabled", v, "Toggle module"))
		%SelectionActions.add_child(en)

		for pair in [
			["copy", "Copy module (Ctrl+C)", copy_module],
			["duplicate", "Duplicate module (Ctrl+D)", _duplicate_module],
			["trash", "Remove module (Delete)", _remove_module],
		]:
			var b := Button.new()
			b.icon = NiagaraTheme.icon(pair[0], NiagaraTheme.STATUS_ERROR if pair[0] == "trash" else NiagaraTheme.TEXT_PRIMARY, 14)
			b.accessibility_name = pair[1]
			NiagaraTheme.apply_ghost_button(b, NiagaraTheme.BG_HOVER, 4.0, 3.0)
			b.pressed.connect(pair[2])
			%SelectionActions.add_child(b)
	elif kind == "emitter" and selected_emitter != null:
		for pair in [
			["save", "Save emitter to file…", _show_save_emitter_dialog.bind(selected_emitter)],
			["copy", "Copy emitter (Ctrl+C)", copy_emitter],
			["duplicate", "Duplicate emitter (Ctrl+D)", duplicate_emitters],
			["trash", "Remove emitter (Delete)", remove_emitters],
		]:
			var b := Button.new()
			b.icon = NiagaraTheme.icon(pair[0], NiagaraTheme.STATUS_ERROR if pair[0] == "trash" else NiagaraTheme.TEXT_PRIMARY, 14)
			b.accessibility_name = pair[1]
			NiagaraTheme.apply_ghost_button(b, NiagaraTheme.BG_HOVER, 4.0, 3.0)
			b.pressed.connect(pair[2])
			%SelectionActions.add_child(b)
	elif kind == "renderer" and selected_renderer != null:
		var en := CheckBox.new()
		en.button_pressed = selected_renderer.enabled
		en.accessibility_name = "Enable/disable renderer"
		en.toggled.connect(func(v: bool): _edit_property(selected_renderer, "enabled", v, "Toggle renderer"))
		%SelectionActions.add_child(en)

		var rm := Button.new()
		rm.icon = NiagaraTheme.icon("trash", NiagaraTheme.STATUS_ERROR, 14)
		rm.accessibility_name = "Remove renderer"
		NiagaraTheme.apply_ghost_button(rm, NiagaraTheme.BG_HOVER, 4.0, 3.0)
		rm.pressed.connect(func(): _remove_renderer(selected_emitter, selected_renderer))
		%SelectionActions.add_child(rm)

func _toggle_all_details_sections() -> void:
	var open_all := not _any_section_open()
	for cat in _current_details_categories:
		_collapsed_sections[_last_details_context + "|" + cat] = open_all
		_set_section_open(cat, open_all)
	_update_fold_button()

func _any_section_open() -> bool:
	for wrapper: Control in _details_category_wrappers.values():
		if is_instance_valid(wrapper) and wrapper.get_meta("section_body").visible:
			return true
	return false

func _update_fold_button() -> void:
	var is_open := _any_section_open()
	%ToggleAllSections.icon = NiagaraTheme.icon("chevron_down" if is_open else "chevron_right")
	%ToggleAllSections.accessibility_name = "Collapse all sections" if is_open else "Expand all sections"

func _set_section_open(category: String, expanded: bool) -> void:
	var wrapper: Control = _details_category_wrappers[category]
	wrapper.get_meta("section_body").visible = expanded
	wrapper.get_meta("section_btn").icon = NiagaraTheme.icon("chevron_down" if expanded else "chevron_right", NiagaraTheme.TEXT_SECONDARY, 12)

func _section_open(category: String) -> bool:
	if not _active_details_category.is_empty() or not %DetailsSearch.text.strip_edges().is_empty():
		return true
	var primary := category not in ["Advanced", "Source info", "Randomness & Masking", "Mesh Attributes", "Ribbon Attributes"]
	return _collapsed_sections.get(_last_details_context + "|" + category, primary)

func _clear_details_categories() -> void:
	%DetailsCategories.get_popup().clear()
	_current_details_categories.clear()
	_details_category_wrappers.clear()
	%DetailsCategories.visible = false
	%ToggleAllSections.visible = false



func _apply_details_category_filter(cat: String) -> void:
	_active_details_category = cat if cat in _current_details_categories else ""
	var menu: PopupMenu = %DetailsCategories.get_popup()
	for i in menu.item_count:
		menu.set_item_checked(i, i == _current_details_categories.find(_active_details_category) + 1)
	for c in _current_details_categories:
		var wrapper: Control = _details_category_wrappers[c]
		wrapper.visible = _active_details_category.is_empty() or _active_details_category == c
		_set_section_open(c, _section_open(c))
	var filtered := not _active_details_category.is_empty()
	%DetailsCategories.text = "1" if filtered else ""
	%DetailsCategories.accessibility_name = "Filter sections" if not filtered else "Showing only " + _active_details_category
	%ToggleAllSections.visible = not filtered and not _current_details_categories.is_empty()
	_update_fold_button()

func _source_fields() -> Dictionary:
	var fields := {}
	if _selection_kind == "parameters" or effect == null:
		return fields
	if selected_renderer != null:
		fields["Renderer"] = selected_renderer.renderer_type
		fields["Bindings"] = str(selected_renderer.bindings.size())
	elif selected_module != null:
		fields["Module"] = selected_module.module_name
		fields["Alias"] = selected_module.alias_name
		fields["ID"] = selected_module.stable_id
		if selected_module.line > 0:
			fields["Source line"] = str(selected_module.line)
	elif selected_emitter != null:
		fields["ID"] = selected_emitter.stable_id
		fields["Parent"] = selected_emitter.parent_emitter_source
		fields["Version"] = selected_emitter.parent_emitter_version
	else:
		fields["Effect"] = document_path
		fields["ID"] = effect.stable_id
		fields["Source"] = effect.source_path
		fields["Exporter"] = effect.exporter_revision
		fields["SHA-256"] = effect.source_hash
	return fields

func _matches_input(entry: Resource, query: String) -> bool:
	return query.is_empty() or query in entry.input_name.to_lower() or query in Metadata.human_input_name(entry.input_name).to_lower()

func _render_categorized_details(context_key: String, items: Array[Dictionary], row_builder: Callable) -> void:
	if context_key != _last_details_context:
		_last_details_context = context_key
		_active_details_category = ""
	var buckets := {}
	var query := str(%DetailsSearch.text).strip_edges().to_lower()
	for item in items:
		var category := str(item.get("category", "General"))
		if not buckets.has(category):
			buckets[category] = []
		buckets[category].append(item)
	var source := _source_fields()
	for field: String in source:
		var value := str(source[field])
		if value.is_empty() or (not query.is_empty() and not query in (field + " " + value).to_lower()):
			continue
		if not buckets.has("Source info"):
			buckets["Source info"] = []
		buckets["Source info"].append({"field": field, "value": value})
	if buckets.is_empty():
		_detail_note("No matching properties. Try a different name." if not query.is_empty() else "No editable inputs.")
		return
	_current_details_categories.assign(buckets.keys())
	_current_details_categories.sort_custom(func(a: String, b: String) -> bool:
		var ia := Metadata.category_sort_index(a)
		var ib := Metadata.category_sort_index(b)
		return ia < ib if ia != ib else a.naturalnocasecmp_to(b) < 0
	)
	if _active_details_category not in _current_details_categories or not query.is_empty():
		_active_details_category = ""
	var menu: PopupMenu = %DetailsCategories.get_popup()
	menu.add_radio_check_item("All sections", 0)
	%DetailsCategories.visible = _current_details_categories.size() > 1
	for category in _current_details_categories:
		var rows: Array = buckets[category]
		menu.add_radio_check_item("%s (%d)" % [category, rows.size()], menu.item_count)
		var sec_key := context_key + "|" + category
		var on_fold := func(open: bool):
			_collapsed_sections[sec_key] = open
			_update_fold_button()
		var body := DetailsBuilder.build_section_header(%Details, category, _section_open(category), on_fold, rows.size())
		_details_category_wrappers[category] = body.get_meta("section_wrapper")
		var lazy := not body.is_visible_in_tree()
		DetailsBuilder.build_on_show(body, func():
			for item in rows:
				if item.has("field"):
					DetailsBuilder.add_setting_row(body, item.field, "string", AssetField.path_label(item.value))
				else:
					row_builder.call(body, item)
			if lazy:
				_scale_control_tree(body)
		)
	_scale_control_tree(%Details)
	_apply_details_category_filter(_active_details_category)

func _reset_inspector_scroll(subject: Resource) -> void:
	var next_id := subject.get_instance_id() if subject != null else 0
	if next_id != _details_selection_id:
		_details_selection_id = next_id
		%DetailsScroll.scroll_vertical = 0

func _build_details() -> void:
	_clear(%Details)
	_clear_details_categories()
	_reset_inspector_scroll(selected_module if selected_module != null else (selected_emitter if selected_emitter != null else effect))
	_populate_selection_actions("")
	if effect == null:
		%SelectionTitle.text = "SELECTION"
		%DetailsTitle.text = "No Effect Open"
		_detail_note("Create a New effect or Open an existing .tres resource from the top toolbar.")
		return

	if selected_renderer != null:
		_show_renderer(selected_renderer)
		return

	var filter_q: String = %DetailsSearch.text.to_lower().strip_edges()

	if _selection_kind == "parameters":
		%SelectionTitle.text = effect.display_name
		%DetailsTitle.text = "User Parameters"
		var items: Array[Dictionary] = []
		for entry in _user_parameter_entries():
			if not _matches_input(entry, filter_q):
				continue
			items.append({
				"entry": entry,
				"category": Metadata.parameter_category("UserParameters", entry.input_name),
			})
		if items.is_empty():
			_detail_note("No matching parameters." if not filter_q.is_empty() else "Click Add in User Parameters to expose controls.")
			return
		_render_categorized_details("user_parameters", items, func(body: Node, item: Dictionary):
			_add_user_parameter_card(body, item.entry)
		)
		return

	if _selection_kind == "stage":
		var st_name: String = selected_stage.stage_name if selected_stage != null else "Stage"
		%SelectionTitle.text = selected_emitter.display_name if selected_emitter != null else effect.display_name
		%DetailsTitle.text = _stage_title(st_name)
		var count: int = selected_stage.operations.size() if selected_stage != null else 0
		_detail_note("%d modules in execution order. Select a module card row to edit its inputs, or click + on the stage header." % count)
		return

	if selected_module != null:
		var owner: Resource = selected_emitter if selected_emitter != null else effect
		var st_name: String = selected_stage.stage_name if selected_stage != null else ""
		%SelectionTitle.text = "%s  ›  %s" % [owner.display_name, _stage_title(st_name)]
		%DetailsTitle.text = Metadata.human_module_name(selected_module.module_name)
		_populate_selection_actions("module")

		var info := Metadata.module_info(selected_module.module_name)
		if info.description != "Executes module logic during this stage.":
			_detail_note(info.description)

		var items: Array[Dictionary] = []
		for entry in selected_module.inputs:
			var raw_name: String = entry.input_name
			var human := Metadata.human_input_name(raw_name)
			if not filter_q.is_empty():
				if not raw_name.to_lower().contains(filter_q) and not human.to_lower().contains(filter_q):
					continue
			elif not Metadata.input_visible_for_module(selected_module, raw_name):
				continue
			items.append({
				"entry": entry,
				"raw_name": raw_name,
				"category": Metadata.input_group_for_module(selected_module.module_name, raw_name),
			})
		_render_categorized_details("module:" + selected_module.module_name, items, func(body: Node, item: Dictionary):
			DetailsBuilder.add_value_control(body, item.entry, [], item.raw_name, item.entry.value, self, 0, selected_module, st_name)
		)
		return

	# System or Emitter Properties
	var owner: Resource = selected_emitter if selected_emitter != null else effect
	if selected_emitter != null:
		%SelectionTitle.text = effect.display_name + "  ›  Emitter"
		%DetailsTitle.text = owner.display_name
		_populate_selection_actions("emitter")
	else:
		%SelectionTitle.text = "System"
		%DetailsTitle.text = owner.display_name

	var name_edit := LineEdit.new()
	name_edit.text = owner.display_name
	name_edit.text_submitted.connect(func(v): _edit_property(owner, "display_name", v, "Rename"))
	name_edit.focus_exited.connect(func():
		if not _refreshing and is_instance_valid(name_edit) and not name_edit.is_queued_for_deletion():
			_edit_property(owner, "display_name", name_edit.text, "Rename")
	)
	DetailsBuilder.add_setting_row(%Details, "Name", "string", name_edit)

	if selected_emitter != null:
		var en_cb := CheckBox.new()
		en_cb.button_pressed = owner.enabled
		en_cb.text = "Enabled" if owner.enabled else "Disabled"
		en_cb.toggled.connect(func(v: bool): _edit_property(owner, "enabled", v, "Toggle emitter"))
		DetailsBuilder.add_setting_row(%Details, "State", "bool", en_cb)

		var sim_target := OptionButton.new()
		var raw_target: Variant = owner.get_input("SimTarget", "CPU")
		var cur_target := str(raw_target.get("name", "CPU")) if raw_target is Dictionary else str(raw_target)
		var targets := Metadata.enum_options("", "SimTarget", cur_target)
		var sel_idx := 0
		for i in range(targets.size()):
			sim_target.add_item(targets[i].label)
			sim_target.set_item_metadata(i, targets[i].value)
			if targets[i].value == cur_target:
				sel_idx = i
		sim_target.select(sel_idx)
		sim_target.item_selected.connect(func(idx: int):
			_set_emitter_setting(owner, "SimTarget", str(sim_target.get_item_metadata(idx)), "Change Sim Target")
		)
		DetailsBuilder.add_setting_row(%Details, "Simulation", "enum", sim_target)

		var ls_cb := CheckBox.new()
		var is_local: bool = bool(owner.get_input("LocalSpace", false))
		ls_cb.button_pressed = is_local
		ls_cb.text = "Local Space" if is_local else "World Space"
		ls_cb.toggled.connect(func(v: bool): _set_emitter_setting(owner, "LocalSpace", v, "Toggle Local Space"))
		DetailsBuilder.add_setting_row(%Details, "Space", "bool", ls_cb)
	elif filter_q.is_empty():
		_add_system_links()

	var setting_items: Array[Dictionary] = []
	for entry in owner.settings:
		if selected_emitter != null and entry.input_name in ["SimTarget", "LocalSpace"]:
			continue
		if not _matches_input(entry, filter_q):
			continue
		setting_items.append({
			"entry": entry,
			"category": Metadata.parameter_category("EmitterSettings", entry.input_name),
		})
	var ctx: String = ("emitter:" + str(owner.stable_id)) if selected_emitter != null else "system:settings"
	_render_categorized_details(ctx, setting_items, func(body: Node, item: Dictionary):
		DetailsBuilder.add_value_control(body, item.entry, [], item.entry.input_name, item.entry.value, self)
	)

func _add_system_links() -> void:
	var parameters := Button.new()
	parameters.alignment = HORIZONTAL_ALIGNMENT_LEFT
	parameters.icon = NiagaraTheme.icon("link", NiagaraTheme.SELECT_ACCENT)
	parameters.text = "User parameters (%d)" % effect.user_parameters.size()
	parameters.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	parameters.pressed.connect(_show_user_parameters)
	NiagaraTheme.apply_ghost_button(parameters)
	%Details.add_child(parameters)
	if effect.emitters.is_empty():
		_detail_note("Add an emitter in Overview to start the preview.")
		return
	var key := "system:settings|emitters"
	var body := DetailsBuilder.build_section_header(%Details, "Emitters", _collapsed_sections.get(key, true), func(open: bool): _collapsed_sections[key] = open, effect.emitters.size())
	for emitter in effect.emitters:
		var b := Button.new()
		b.text = emitter.display_name
		b.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
		b.icon = NiagaraTheme.icon("emitter", NiagaraTheme.CAT_EMITTER if emitter.enabled else NiagaraTheme.TEXT_MUTED)
		b.alignment = HORIZONTAL_ALIGNMENT_LEFT
		NiagaraTheme.apply_ghost_button(b, NiagaraTheme.BG_HOVER, 8, 4)
		b.pressed.connect(_select_and_reveal.bind(emitter))
		body.add_child(b)

func _select_and_reveal(emitter: Resource) -> void:
	_select_emitter(emitter)
	if _graph_owners.has(emitter):
		%Overview.reveal.call_deferred(_graph_owners[emitter].get_meta("card_key"))

func _detail_note(text: String) -> void:
	var note := Label.new()
	note.text = text
	note.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	note.add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY)
	note.add_theme_font_size_override("font_size", NiagaraTheme.CAPTION)
	note.add_theme_stylebox_override("normal", NiagaraTheme.flat_box(Color.TRANSPARENT, 0, 0, Color.TRANSPARENT, 6, 2))
	%Details.add_child(note)
	_scale_control_tree(note)

func _show_renderer(renderer: Resource) -> void:
	_reset_inspector_scroll(renderer)
	selected_renderer = renderer
	_selection_kind = "renderer"
	selected_module = null
	_clear(%Details)
	_clear_details_categories()
	var owner: Resource = selected_emitter if selected_emitter != null else effect
	%SelectionTitle.text = (owner.display_name if owner != null else "Emitter") + "  ›  Render"
	%DetailsTitle.text = Metadata.human_module_name(renderer.renderer_type)
	_populate_selection_actions("renderer")

	var filter_q := str(%DetailsSearch.text).to_lower().strip_edges()
	var has_mesh: bool = renderer.renderer_type == "MeshRenderer" or not renderer.mesh_entries.is_empty()
	var show_assets := filter_q.is_empty() or filter_q in "mesh material user binding surface transform pivot rotation scale"
	if has_mesh and show_assets:
		_show_mesh_assets(renderer)
	if show_assets:
		var target: Control = %Details
		if has_mesh:
			var key := renderer.get_instance_id()
			var start_open: bool = _renderer_advanced.get(key, renderer.material != null)
			target = DetailsBuilder.build_section_header(%Details, "All-surface override", start_open, func(open: bool): _renderer_advanced[key] = open)
		var assignment = ResourceAssignment.instantiate()
		target.add_child(assignment)
		AssetField.style_assignment(assignment, "Material", renderer.material, _resource_label(renderer.material))
		assignment.get_node("Actions/Choose").pressed.connect(_choose_material.bind(renderer, -1))
		assignment.get_node("Actions/Clear").pressed.connect(_assign_material.bind(renderer, -1, null))
	var prop_items: Array[Dictionary] = []
	for entry in renderer.properties:
		if not _matches_input(entry, filter_q):
			continue
		prop_items.append({
			"entry": entry,
			"category": Metadata.parameter_category("Renderer", entry.input_name),
		})
	_render_categorized_details("renderer:" + renderer.renderer_type, prop_items, func(body: Node, item: Dictionary):
		DetailsBuilder.add_value_control(body, item.entry, [], item.entry.input_name, item.entry.value, self)
	)

func _remove_renderer(emitter: Resource, renderer: Resource) -> void:
	if emitter == null or renderer == null or renderer not in emitter.renderers:
		return
	var next: Array[Resource] = emitter.renderers.duplicate()
	next.erase(renderer)
	selected_renderer = null
	_selection_kind = "properties"
	_edit_property(emitter, "renderers", next, "Remove renderer")

func _set_emitter_setting(emitter: Resource, key: String, value: Variant, action_label: String) -> void:
	if emitter == null:
		return
	for entry: Resource in emitter.settings:
		if entry.input_name == key:
			_edit_property(entry, "value", value, action_label)
			return
	var entry := InputResource.new()
	entry.input_name = key
	entry.value = value
	entry.provenance = "authored"
	var settings: Array[Resource] = emitter.settings.duplicate()
	settings.append(entry)
	_edit_property(emitter, "settings", settings, action_label)

func _resource_label(resource: Resource) -> String:
	if resource == null:
		return "none"
	if not resource.resource_name.is_empty():
		return resource.resource_name
	if not resource.resource_path.is_empty() and not resource.resource_path.contains("::"):
		return resource.resource_path.get_file()
	return resource.get_class() + " (embedded)"

func _show_mesh_assets(renderer: Resource) -> void:
	var assets = RendererAssets.instantiate()
	%Details.add_child(assets)
	for heading in ["MeshHeader/Title", "SlotHeader/SlotsTitle"]:
		NiagaraTheme.heading(assets.get_node(heading), NiagaraTheme.BODY)
		assets.get_node(heading).add_theme_color_override("font_color", NiagaraTheme.CAT_RENDER)
	for path in ["MeshHeader/AddEntry", "SlotHeader/AddSlot"]:
		var button: Button = assets.get_node(path)
		button.icon = NiagaraTheme.icon("plus", NiagaraTheme.SELECT_ACCENT, 14)
		NiagaraTheme.apply_ghost_button(button, NiagaraTheme.BG_HOVER, 6, 3)
	assets.get_node("MeshHeader/AddEntry").pressed.connect(_add_mesh_entry.bind(renderer))
	assets.get_node("SlotHeader/AddSlot").pressed.connect(_add_material_slot.bind(renderer))
	assets.get_node("Note").add_theme_color_override("font_color", NiagaraTheme.TEXT_MUTED)
	for index in range(renderer.mesh_entries.size()):
		var entry: Resource = renderer.mesh_entries[index]
		if entry == null:
			var remove = GraphProperty.instantiate()
			assets.get_node("Entries").add_child(remove)
			remove.text = "Remove unresolved mesh entry %s" % index
			remove.pressed.connect(_remove_mesh_entry.bind(renderer, index))
			continue
		var form = MeshEntryEditor.instantiate()
		assets.get_node("Entries").add_child(form)
		form.configure(entry, index, _resource_label(entry.mesh))
		form.get_node("Expand").button_pressed = _mesh_entry_expanded.get(entry.get_instance_id(), false)
		form.get_node("Expand").toggled.connect(func(expanded): _mesh_entry_expanded[entry.get_instance_id()] = expanded)
		form.mesh_requested.connect(_choose_mesh.bind(renderer, entry, form.get_node("Actions/Choose")))
		form.mesh_cleared.connect(_assign_mesh.bind(renderer, entry, null))
		form.remove_requested.connect(_remove_mesh_entry.bind(renderer, index))
		form.settings_committed.connect(_edit_mesh_entry.bind(renderer, entry))
	for index in range(_material_slot_count(renderer)):
		var assignment = ResourceAssignment.instantiate()
		assets.get_node("Slots").add_child(assignment)
		var material: Material = renderer.surface_materials[index] if index < renderer.surface_materials.size() else null
		var parameter: String = renderer.material_parameter_names[index] if index < renderer.material_parameter_names.size() else ""
		AssetField.style_assignment(assignment, "Surface %s" % index, material, _resource_label(material))
		assignment.get_node("Actions/Choose").pressed.connect(_choose_material.bind(renderer, index))
		assignment.get_node("Actions/Clear").pressed.connect(_assign_material.bind(renderer, index, null))
		var binding: Button = assignment.get_node("ParameterLabel")
		binding.show()
		NiagaraTheme.apply_ghost_button(binding, NiagaraTheme.BG_HOVER, 4, 4)
		assignment.get_node("Parameter").text = parameter
		var expand_binding := func(open: bool):
			binding.icon = NiagaraTheme.icon("chevron_down" if open else "chevron_right", NiagaraTheme.TEXT_SECONDARY, 14)
			assignment.get_node("Parameter").visible = open
			assignment.get_node("ApplyBinding").visible = open
		binding.toggled.connect(expand_binding)
		binding.set_pressed_no_signal(not parameter.is_empty())
		expand_binding.call(binding.button_pressed)
		assignment.get_node("ApplyBinding").pressed.connect(func(): _set_material_binding(renderer, index, assignment.get_node("Parameter").text))
	if renderer.mesh_entries.is_empty():
		var summary = ResourceSummary.instantiate()
		assets.get_node("Entries").add_child(summary)
		summary.text = "No authored mesh entries."

func _contains_renderer(renderer: Resource) -> bool:
	return NBNativeEditorActions.contains_renderer(effect, renderer)

func _material_slot_count(renderer: Resource) -> int:
	return NBNativeEditorActions.material_slot_count(renderer)

func _add_mesh_entry(renderer: Resource) -> void:
	if not _contains_renderer(renderer):
		return
	var entries: Array[Resource] = renderer.mesh_entries.duplicate()
	entries.append(MeshEntry.new())
	_edit_property(renderer, "mesh_entries", entries, "Add mesh entry")

func _remove_mesh_entry(renderer: Resource, index: int) -> void:
	if not _contains_renderer(renderer) or index < 0 or index >= renderer.mesh_entries.size():
		return
	var entries: Array[Resource] = renderer.mesh_entries.duplicate()
	entries.remove_at(index)
	_edit_property(renderer, "mesh_entries", entries, "Remove mesh entry")

func _ensure_mesh_picker() -> PopupPanel:
	if not is_instance_valid(_mesh_picker):
		_mesh_picker = MeshPickerPopup.new()
		add_child(_mesh_picker)
		_register_modal_window(_mesh_picker)
		_mesh_picker.mesh_selected.connect(func(path: String):
			if _mesh_picker_callback.is_valid():
				_mesh_picker_callback.call(path)
		)
		_mesh_picker.browse_requested.connect(func():
			%MeshDialog.popup_centered_ratio(0.8)
		)
	return _mesh_picker

func open_mesh_picker(anchor: Control, mode: String, current_path: String, on_picked: Callable) -> PopupPanel:
	var picker := _ensure_mesh_picker()
	_mesh_picker_callback = on_picked
	picker.open_for(anchor, mode, current_path)
	return picker

func _choose_mesh(renderer: Resource, entry: Resource, anchor: Control = null) -> void:
	if not _contains_renderer(renderer) or entry not in renderer.mesh_entries:
		return
	mesh_renderer = renderer
	mesh_entry = entry
	var target_anchor := anchor if anchor != null else self
	var cur_path: String = str(entry.mesh.resource_path) if entry.mesh != null else ""
	open_mesh_picker(target_anchor, "static_mesh", cur_path, func(path: String):
		if path.is_empty():
			_assign_mesh(mesh_renderer, mesh_entry, null)
		else:
			_set_mesh(path)
	)

func _set_mesh(path: String) -> void:
	var resource: Resource = _load_text_asset(path)
	if not resource is Mesh:
		%Status.text = "Choose a Mesh saved as a project .tres resource."
		return
	_assign_mesh(mesh_renderer, mesh_entry, resource)

func _assign_mesh(renderer: Resource, entry: Resource, mesh: Mesh) -> void:
	if not _contains_renderer(renderer) or entry == null or entry not in renderer.mesh_entries:
		%Status.text = "The mesh entry no longer belongs to this document."
		return
	_edit_property(entry, "mesh", mesh, "Assign mesh" if mesh != null else "Clear mesh")
	%Status.text = "Mesh assigned. Source reference preserved." if mesh != null else "Mesh cleared. Runtime diagnostics show any unresolved binding."

func _edit_mesh_entry(changes: Dictionary, renderer: Resource, entry: Resource) -> void:
	if _contains_renderer(renderer) and entry in renderer.mesh_entries:
		_edit_properties(entry, changes, "Edit mesh entry settings")

func _choose_material(renderer: Resource, slot: int = -1) -> void:
	if not _contains_renderer(renderer):
		return
	material_renderer = renderer
	material_slot = slot
	%MaterialDialog.title = "Assign surface %s material" % slot if slot >= 0 else "Assign material override"
	%MaterialDialog.popup_centered_ratio(0.8)

func _set_material(path: String) -> void:
	var resource: Resource = _load_text_asset(path)
	if not resource is Material:
		%Status.text = "Choose a Material saved as a project .tres resource."
		return
	_assign_material(material_renderer, material_slot, resource)

func _assign_material(renderer: Resource, slot: int, material: Material) -> void:
	if not _contains_renderer(renderer):
		%Status.text = "The renderer no longer belongs to this document."
		return
	if slot < 0:
		_edit_property(renderer, "material", material, "Assign material" if material != null else "Clear material")
		return
	var materials: Array[Material] = renderer.surface_materials.duplicate()
	if slot >= materials.size():
		materials.resize(slot + 1)
	materials[slot] = material
	_edit_property(renderer, "surface_materials", materials, "Assign surface %s material" % slot)

func _set_material_binding(renderer: Resource, slot: int, name: String) -> void:
	if not _contains_renderer(renderer):
		return
	name = name.strip_edges()
	if not name.is_empty() and (not name.begins_with("User.") or name.length() <= 5):
		%Status.text = "Use the full User.* material parameter name, or leave it empty."
		return
	var names: Array[String] = renderer.material_parameter_names.duplicate()
	if slot >= names.size():
		names.resize(slot + 1)
	names[slot] = name
	_edit_property(renderer, "material_parameter_names", names, "Edit surface %s material binding" % slot)

func _add_material_slot(renderer: Resource) -> void:
	if not _contains_renderer(renderer):
		return
	var materials: Array[Material] = renderer.surface_materials.duplicate()
	materials.resize(_material_slot_count(renderer) + 1)
	_edit_property(renderer, "surface_materials", materials, "Add material slot")

func _load_text_asset(path: String) -> Resource:
	return NBNativeWorkspaceDocument.load_asset(path)

func _user_parameter_entries() -> Array[Resource]:
	return NBNativeEditorActions.user_entries(effect)

func _add_user_parameter_card(parent: Node, entry: Resource) -> void:
	var card := VBoxContainer.new()
	card.add_theme_constant_override("separation", 2)
	parent.add_child(card)
	DetailsBuilder.add_value_control(card, entry, [], entry.input_name, entry.value, self)
	if entry in effect.user_parameters:
		var row_panel := card.get_child(card.get_child_count() - 1)
		row_panel.set_meta("parameter_default", entry)
		var top_hbox := row_panel.get_child(0).get_child(0) as HBoxContainer
		if top_hbox != null:
			var rm := Button.new()
			rm.icon = NiagaraTheme.icon("trash", NiagaraTheme.TEXT_MUTED, 12)
			rm.accessibility_name = "Remove " + entry.input_name
			NiagaraTheme.apply_ghost_button(rm, NiagaraTheme.BG_HOVER, 3.0, 2.0)
			rm.pressed.connect(func(): _remove_user_parameter(entry))
			top_hbox.get_child(1).add_child(rm)

func _build_parameters() -> void:
	_clear(%Parameters)
	if effect == null:
		return
	if effect.user_parameters.is_empty():
		var empty := Label.new()
		empty.text = "Use Add to expose a value for the whole system."
		empty.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
		empty.add_theme_color_override("font_color", NiagaraTheme.TEXT_MUTED)
		empty.add_theme_font_size_override("font_size", NiagaraTheme.CAPTION)
		%Parameters.add_child(empty)
		return
	var buckets: Dictionary = {}
	for entry in effect.user_parameters:
		var cat := Metadata.parameter_category("UserParameters", entry.input_name)
		if not buckets.has(cat):
			buckets[cat] = []
		buckets[cat].append(entry)
	var cats: Array[String] = []
	for k in buckets.keys():
		cats.append(str(k))
	cats.sort_custom(func(a: String, b: String) -> bool:
		var ia := Metadata.category_sort_index(a)
		var ib := Metadata.category_sort_index(b)
		if ia != ib:
			return ia < ib
		return a.naturalnocasecmp_to(b) < 0
	)
	if cats.size() <= 1:
		for entry in effect.user_parameters:
			_add_user_parameter_card(%Parameters, entry)
		return
	for cat in cats:
		var entries_in_cat: Array = buckets[cat]
		var sec_key := "left_params|" + cat
		var expanded: bool = bool(_collapsed_sections.get(sec_key, true))
		var body := DetailsBuilder.build_section_header(
			%Parameters,
			cat,
			expanded,
			func(on: bool): _collapsed_sections[sec_key] = on,
			entries_in_cat.size()
		)
		for entry in entries_in_cat:
			_add_user_parameter_card(body, entry)

func _build_system_panel() -> void:
	_clear(%SystemPanel)
	if effect == null:
		return
	var key := "left|system"
	var settings := DetailsBuilder.build_section_header(%SystemPanel, "System settings", _collapsed_sections.get(key, false), func(open: bool): _collapsed_sections[key] = open, effect.settings.size())
	if effect.settings.is_empty():
		var none := Label.new()
		none.text = "No system settings authored."
		none.add_theme_color_override("font_color", NiagaraTheme.TEXT_MUTED)
		settings.add_child(none)
	else:
		for entry in effect.settings:
			DetailsBuilder.add_value_control(settings, entry, [], entry.input_name, entry.value, self)
	var out_title := Label.new()
	out_title.text = "Emitters"
	NiagaraTheme.heading(out_title, NiagaraTheme.BODY)
	%SystemPanel.add_child(out_title)

	for em in effect.emitters:
		var row := PanelContainer.new()
		row.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.BG_PANEL, 3, 1, NiagaraTheme.BORDER_SUBTLE, 6.0, 3.0))
		%SystemPanel.add_child(row)
		var hbox := HBoxContainer.new()
		hbox.add_theme_constant_override("separation", 4)
		row.add_child(hbox)
		var cb := CheckBox.new()
		cb.set_pressed_no_signal(em.enabled)
		cb.toggled.connect(func(v: bool): _edit_property(em, "enabled", v, "Toggle emitter"))
		hbox.add_child(cb)
		var btn := Button.new()
		btn.flat = true
		btn.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		btn.alignment = HORIZONTAL_ALIGNMENT_LEFT
		btn.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
		btn.text = em.display_name
		NiagaraTheme.apply_ghost_button(btn, NiagaraTheme.BG_HOVER, 3.0, 1.0)
		btn.pressed.connect(_select_and_reveal.bind(em))
		hbox.add_child(btn)
		var iso := Button.new()
		iso.text = "Solo"
		iso.toggle_mode = true
		iso.set_pressed_no_signal(em in _isolated_emitters)
		NiagaraTheme.apply_ghost_button(iso, NiagaraTheme.BG_HOVER, 6, 3)
		iso.add_theme_color_override("font_pressed_color", NiagaraTheme.ISOLATED)
		iso.toggled.connect(func(_v): _toggle_isolate_emitter(em))
		hbox.add_child(iso)

func focus_user_parameter(param_name: String) -> void:
	%Layout.select_panel(0)
	%LeftTabs.current_tab = 0
	%Status.text = "Bound to " + param_name

func _prompt_user_param_for_input(entry: Resource, pin_type: String) -> void:
	_pending_bind_target = entry
	%Layout.select_panel(0)
	%LeftTabs.current_tab = 0
	%ParamCreatorWrap.visible = true
	var type_map := {"float": "float", "int": "int", "bool": "bool", "vec2": "Vector2", "vec3": "Vector3", "vec4": "Vector4", "color": "Color"}
	var want: String = type_map.get(pin_type, "float")
	for i in range(%NewParamType.item_count):
		if %NewParamType.get_item_text(i) == want:
			%NewParamType.select(i)
			break
	%NewParamName.text = entry.input_name.get_file()
	%NewParamName.grab_focus()
	%NewParamName.select_all()

func _create_user_parameter(raw_name: String, type: String) -> Resource:
	var name_key := NBNativeUserParameters.qualified_name(raw_name)
	if name_key.is_empty() or not type in PARAMETER_TYPES:
		%Status.text = "Enter a parameter name such as Speed or User.Speed."
		return null
	for existing in _user_parameter_entries():
		if name_key == "User." + existing.input_name.trim_prefix("User."):
			%Status.text = "Parameter already exists: " + name_key
			return null
	var entry := InputResource.new()
	entry.input_name = name_key
	entry.target_type = type
	entry.value = Color.WHITE if type == "Color" else NBNativeAttributeValues.zero(NBNativeAttributeValues.type_name(type))
	entry.provenance = "authored"
	var declarations: Array[Resource] = effect.user_parameters.duplicate()
	declarations.append(entry)
	_edit_property(effect, "user_parameters", declarations, "Add " + name_key)
	return entry

func _remove_user_parameter(entry: Resource) -> void:
	if effect == null or not entry in effect.user_parameters:
		return
	var declarations: Array[Resource] = effect.user_parameters.duplicate()
	declarations.erase(entry)
	_edit_property(effect, "user_parameters", declarations, "Remove " + entry.input_name)

func _edit_value(entry: Resource, path: Array, new_value: Variant) -> void:
	var coerced: Variant = new_value
	if path.is_empty() and (new_value is float or new_value is int):
		var mod_name: String = selected_module.module_name if selected_module != null else ""
		if Metadata.is_integer_param(mod_name, entry.input_name, entry.target_type):
			var snapped_i: int = int(round(float(new_value)))
			if Metadata.is_non_negative_int_param(entry.input_name) and snapped_i < 0:
				snapped_i = 0
			coerced = snapped_i
	var edited: Variant = NBNativeEditorActions.edited_value(entry.value, path, coerced)
	if entry in effect.user_parameters and entry.target_type in PARAMETER_TYPES and NBNativeUserParameters.typed_value(entry.target_type, edited) == null:
		%Status.text = "Invalid %s default for %s." % [entry.target_type, entry.input_name]
		_sync_parameter_default(entry)
		return
	_edit_property(entry, "value", edited, "Edit " + entry.input_name, false)

func _edit_value_and_rebuild(entry: Resource, path: Array, new_value: Variant) -> void:
	var edited: Variant = NBNativeEditorActions.edited_value(entry.value, path, new_value)
	_edit_property(entry, "value", edited, "Edit " + entry.input_name, true)

func _sync_parameter_default(entry: Resource) -> void:
	for container: Node in [%Parameters, %Details]:
		for row in container.find_children("*", "PanelContainer", true, false):
			if not row.has_meta("parameter_default") or row.get_meta("parameter_default") != entry:
				continue
			var value: Variant = entry.value
			if row.has_meta("value_widget") and (value is int or value is float):
				row.get_meta("value_widget").set_value_no_signal(float(value))
			elif row.has_meta("bool_widget") and value is bool:
				var cb: CheckBox = row.get_meta("bool_widget")
				cb.set_pressed_no_signal(value)
				cb.text = "Enabled" if value else "Disabled"
			elif row.has_meta("color_picker") and value is Color:
				row.get_meta("color_picker").color = value
				row.get_meta("color_label").text = DetailsBuilder._color_label(value)
			elif row.has_meta("vector_strip") and (value is Vector2 or value is Vector3 or value is Vector4):
				var strip: GridContainer = row.get_meta("vector_strip")
				var axis := 0
				for child in strip.get_children():
					if child is SpinBox:
						child.set_value_no_signal(float(value[axis]))
						axis += 1

func _parameter_default_changed(entry: Resource) -> void:
	_sync_parameter_default(entry)
	_document_changed(false)

func _edit_property(target: Resource, property: String, value: Variant, action: String, rebuild: bool = true) -> void:
	if property == "display_name" and value is String:
		value = value.strip_edges()
		if value.is_empty():
			%Status.text = "Names cannot be empty."
			return
	_edit_properties(target, {property: value}, action, rebuild)

func _edit_properties(target: Resource, changes: Dictionary, action: String, rebuild: bool = true) -> void:
	var changed := _document_changed.bind(rebuild)
	if not rebuild and effect != null and target in effect.user_parameters and changes.has("value"):
		changed = _parameter_default_changed.bind(target)
	if NBNativeEditorActions.edit_properties(history, target, changes, action, changed):
		_update_title()

func _document_changed(rebuild: bool = true) -> void:
	_invalidate_fingerprint()
	if effect != null:
		effect.emit_changed()
	if rebuild:
		_cancel_pending_preview_refresh()
		_refresh_all()
	else:
		_update_title()
		_refresh_curve_plots()
		_build_tracks()
		_update_diagnostics()
	_schedule_preview_refresh_for_edit()
	if not _restoring:
		%RecoveryTimer.start()

func _register_curve_plot(plot: Control, entry: Resource, path: Array) -> void:
	_curve_plots.append({"plot": plot, "entry": entry, "path": path.duplicate()})

func _refresh_curve_plots() -> void:
	var remaining: Array[Dictionary] = []
	for info in _curve_plots:
		if not is_instance_valid(info.plot) or info.plot.is_queued_for_deletion():
			continue
		var value: Variant = info.entry.value
		for key in info.path:
			value = value[key]
		if value is Dictionary:
			info.plot.set_curve(value)
		remaining.append(info)
	_curve_plots = remaining

func _scan_curves_in_value(found: Array[Dictionary], em_name: String, mod_name: String, entry: Resource, path: Array, val: Variant, label_base: String) -> void:
	if val is Dictionary:
		var kind := str(val.get("kind", ""))
		if kind == "curve":
			found.append({
				"label": "%s › %s › %s" % [em_name, Metadata.human_module_name(mod_name), Metadata.human_input_name(label_base)],
				"entry": entry,
				"path": path.duplicate(),
			})
		elif kind == "call":
			var args: Array = val.get("arguments", [])
			for i in range(args.size()):
				var arg_name := str(args[i].get("name", ""))
				_scan_curves_in_value(found, em_name, mod_name, entry, path + ["arguments", i, "value"], args[i].get("value"), label_base + " · " + arg_name)

func _collect_effect_curves() -> Array[Dictionary]:
	var found: Array[Dictionary] = []
	if effect == null:
		return found
	for em in effect.emitters:
		for st in em.stages:
			for mod in st.operations:
				for inp in mod.inputs:
					_scan_curves_in_value(found, em.display_name, mod.module_name, inp, [], inp.value, inp.input_name)
	return found

func _build_curves_list() -> void:
	_clear(%CurveList)
	var curves := _collect_effect_curves()
	%CurveToolbar.visible = not curves.is_empty()
	if curves.is_empty():
		_active_curve_entry = null
		_active_curve_path = []
		var empty := Label.new()
		empty.text = "Add a curve to a module to edit its keys here."
		empty.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
		empty.add_theme_color_override("font_color", NiagaraTheme.TEXT_MUTED)
		empty.add_theme_font_size_override("font_size", NiagaraTheme.CAPTION)
		%CurveList.add_child(empty)
		%CurveTargetLabel.text = "No curve selected"
		%MainCurvePlot.set_curve({})
		%MainCurvePlot.mouse_filter = Control.MOUSE_FILTER_IGNORE
		return
	%MainCurvePlot.mouse_filter = Control.MOUSE_FILTER_STOP
	var current: Dictionary = curves[0]
	for item in curves:
		if _active_curve_entry == item.entry and _active_curve_path == item.path:
			current = item
		var button := Button.new()
		button.alignment = HORIZONTAL_ALIGNMENT_LEFT
		button.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
		button.text = str(item.label).replace(" › ", "\n")
		button.accessibility_name = item.label
		button.toggle_mode = true
		button.add_theme_font_size_override("font_size", NiagaraTheme.CAPTION)
		NiagaraTheme.apply_ghost_button(button, NiagaraTheme.BG_HOVER, 8, 6)
		button.add_theme_stylebox_override("pressed", NiagaraTheme.flat_box(NiagaraTheme.SELECT_BG, 4, 0, Color.TRANSPARENT, 8, 6))
		button.set_meta("channel", item)
		button.pressed.connect(_select_curve.bind(item.entry, item.path, item.label))
		%CurveList.add_child(button)
	_select_curve(current.entry, current.path, current.label)

func _select_curve(entry: Resource, path: Array, label: String) -> void:
	_active_curve_entry = entry
	_active_curve_path = path.duplicate()
	_active_curve_label = label
	%CurveTargetLabel.text = label
	for button in %CurveList.get_children():
		if button.has_meta("channel"):
			var channel: Dictionary = button.get_meta("channel")
			var selected: bool = channel.entry == entry and channel.path == path
			button.set_pressed_no_signal(selected)
			if selected and %CurveList.is_visible_in_tree():
				_scroll_to_control.call_deferred(button)
	var val: Variant = DetailsBuilder._value_at(entry.value, path) if entry != null else null
	%MainCurvePlot.set_curve(val if val is Dictionary else {})

func _open_curve_in_tab(entry: Resource, path: Array, label: String) -> void:
	_active_curve_entry = entry
	_active_curve_path = path.duplicate()
	_active_curve_label = label
	%Layout.select_panel(1)
	%BottomSplit.current_tab = 1
	_build_curves_list()

func _sync_main_curve_plot(entry: Resource, path: Array, new_value: Dictionary) -> void:
	if _active_curve_entry == entry and _active_curve_path == path:
		%MainCurvePlot.set_curve(new_value)

func _on_main_curve_committed(new_value: Dictionary) -> void:
	if _active_curve_entry == null:
		return
	_edit_value(_active_curve_entry, _active_curve_path, new_value)
	_build_details()

func _on_main_curve_key_selected(_index: int, key_data: Dictionary) -> void:
	_syncing_curve_toolbar = true
	%CurveKeyTime.set_value_no_signal(float(key_data.get("time", 0.0)))
	%CurveKeyValue.set_value_no_signal(float(key_data.get("value", 0.0)))
	var interp := str(key_data.get("interp", "Linear"))
	for i in range(%CurveKeyInterp.item_count):
		if %CurveKeyInterp.get_item_text(i) == interp:
			%CurveKeyInterp.select(i)
			break
	_syncing_curve_toolbar = false

func _on_curve_toolbar_edited() -> void:
	if _syncing_curve_toolbar or _active_curve_entry == null:
		return
	var interp: String = %CurveKeyInterp.get_item_text(%CurveKeyInterp.selected)
	%MainCurvePlot.set_selected_key_fields(%CurveKeyTime.value, %CurveKeyValue.value, interp)

func _show_module_menu(stage: Resource) -> void:
	module_stage = stage
	selected_stage = stage
	%ModuleDialog.title = "Add Module  ·  " + _stage_title(stage.stage_name)
	%ModuleSearch.text = ""
	if _module_menu_stage_built != stage.stage_name:
		_populate_module_menu()
	else:
		_filter_module_menu()
	%ModuleDialog.popup_centered(Vector2i(520, 480))
	%ModuleSearch.grab_focus()

func _populate_module_menu() -> void:
	_clear(%ModuleOptions)
	_module_menu_rows.clear()
	_module_menu_cat_labels.clear()
	_module_menu_empty_label = null
	if module_stage == null:
		_module_menu_stage_built = ""
		return
	_module_menu_stage_built = module_stage.stage_name

	var grouped := {}
	for descriptor in Registry.list_for_stage(module_stage.stage_name):
		var info := Metadata.module_info(descriptor.name)
		if not grouped.has(info.category):
			grouped[info.category] = []
		grouped[info.category].append({"descriptor": descriptor, "info": info})

	_module_menu_empty_label = Label.new()
	_module_menu_empty_label.text = "No matching modules for this stage."
	_module_menu_empty_label.add_theme_color_override("font_color", NiagaraTheme.TEXT_MUTED)
	_module_menu_empty_label.visible = grouped.is_empty()
	%ModuleOptions.add_child(_module_menu_empty_label)
	if grouped.is_empty():
		return

	# Shared StyleBoxes across all module rows (0 per-row StyleBox allocations)
	var row_sb := NiagaraTheme.flat_box(NiagaraTheme.BG_PANEL, 3, 1, NiagaraTheme.BORDER_SUBTLE, 6.0, 4.0)
	var btn_norm := NiagaraTheme.flat_box(Color.TRANSPARENT, 3, 0, Color.TRANSPARENT, 6.0, 4.0)
	var btn_hov := NiagaraTheme.flat_box(NiagaraTheme.SELECT_BG, 3, 0, Color.TRANSPARENT, 6.0, 4.0)
	var btn_focus := StyleBoxEmpty.new()

	var categories := grouped.keys()
	categories.sort()
	for cat: String in categories:
		var cat_lbl := Label.new()
		cat_lbl.text = cat.to_upper()
		cat_lbl.add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY)
		cat_lbl.add_theme_font_size_override("font_size", 11)
		%ModuleOptions.add_child(cat_lbl)
		_module_menu_cat_labels[cat] = cat_lbl

		for item in grouped[cat]:
			var desc: Dictionary = item.descriptor
			var info: Dictionary = item.info
			var row_panel := PanelContainer.new()
			row_panel.add_theme_stylebox_override("panel", row_sb)
			%ModuleOptions.add_child(row_panel)

			var btn := Button.new()
			btn.flat = true
			btn.alignment = HORIZONTAL_ALIGNMENT_LEFT
			btn.text = info.title
			btn.accessibility_name = "%s\n\n%s" % [desc.name, info.description]
			btn.set_meta("module_name", desc.name)
			btn.add_theme_stylebox_override("normal", btn_norm)
			btn.add_theme_stylebox_override("hover", btn_hov)
			btn.add_theme_stylebox_override("pressed", btn_hov)
			btn.add_theme_stylebox_override("disabled", btn_norm)
			btn.add_theme_stylebox_override("focus", btn_focus)
			btn.pressed.connect(_add_module.bind(desc.name))

			var hbox := HBoxContainer.new()
			hbox.add_theme_constant_override("separation", 6)
			row_panel.add_child(hbox)
			btn.size_flags_horizontal = Control.SIZE_EXPAND_FILL
			hbox.add_child(btn)

			var tech := Label.new()
			tech.text = desc.name
			tech.add_theme_color_override("font_color", NiagaraTheme.TEXT_MUTED)
			tech.add_theme_font_size_override("font_size", 10)
			hbox.add_child(tech)

			var sub := Label.new()
			sub.text = "GPU" if info.gpu_supported else "CPU"
			sub.add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY if info.gpu_supported else NiagaraTheme.TEXT_MUTED)
			sub.add_theme_font_size_override("font_size", 10)
			hbox.add_child(sub)

			_module_menu_rows.append({
				"panel": row_panel,
				"category": cat,
				"module_name": desc.name,
				"search": (desc.name + " " + info.title + " " + info.category).to_lower(),
			})
	_filter_module_menu()

func _filter_module_menu() -> void:
	var q: String = %ModuleSearch.text.to_lower().strip_edges()
	var cat_visible := {}
	var any_visible := false
	for row in _module_menu_rows:
		var matched: bool = q.is_empty() or str(row.search).contains(q)
		var panel: Control = row.panel
		if is_instance_valid(panel):
			panel.visible = matched
		if matched:
			cat_visible[row.category] = true
			any_visible = true
	for cat in _module_menu_cat_labels.keys():
		var lbl: Control = _module_menu_cat_labels[cat]
		if is_instance_valid(lbl):
			lbl.visible = cat_visible.has(cat)
	if is_instance_valid(_module_menu_empty_label):
		_module_menu_empty_label.visible = not any_visible

func _add_first_matching_module() -> void:
	for row in _module_menu_rows:
		var panel: Control = row.panel
		if is_instance_valid(panel) and panel.visible:
			_add_module(str(row.module_name))
			return

func _add_module(name: String) -> void:
	var module = Registry.create_module(name)
	if module == null or module_stage == null or not _contains_stage(module_stage):
		return
	var operations: Array[Resource] = module_stage.operations.duplicate()
	operations.append(module)
	_edit_property(module_stage, "operations", operations, "Add " + name)
	%ModuleDialog.hide()
	_select_module(module)

func _selected_stage() -> Resource:
	return NBNativeEditorActions.selected_module_stage(selected_emitter if selected_emitter != null else effect, selected_module)

func _duplicate_module() -> void:
	var stage := _selected_stage()
	if stage == null or selected_module == null:
		return
	var copy: Resource = _clone_authored(selected_module)
	var operations: Array[Resource] = stage.operations.duplicate()
	operations.insert(operations.find(selected_module) + 1, copy)
	_edit_property(stage, "operations", operations, "Duplicate module")
	_select_module(copy)

func _remove_module() -> void:
	var stage := _selected_stage()
	if stage == null or selected_module == null:
		return
	var operations: Array[Resource] = stage.operations.duplicate()
	operations.erase(selected_module)
	selected_module = null
	_selection_kind = "properties"
	_edit_property(stage, "operations", operations, "Remove module")

func _add_renderer(renderer_type: String = "SpriteRenderer") -> void:
	if selected_emitter == null:
		return
	var renderer: Resource = NBNativeWorkspaceDocument.new_renderer(renderer_type, DOCUMENT_SCHEMAS)
	var renderers: Array[Resource] = selected_emitter.renderers.duplicate()
	renderers.append(renderer)
	_edit_property(selected_emitter, "renderers", renderers, "Add " + Metadata.human_module_name(renderer_type))
	_show_renderer(renderer)

func _move_module(stage: Resource, index: int, offset: int) -> void:
	var target := index + offset
	if target < 0 or target >= stage.operations.size():
		return
	var next: Array[Resource] = stage.operations.duplicate()
	var module: Resource = next[index]
	next.remove_at(index)
	next.insert(target, module)
	_edit_property(stage, "operations", next, "Move module")

func can_drop_module(data: Variant, target_stage: Resource) -> bool:
	if not data is Dictionary or data.get("type") != "niagara_module" or data.get("workspace") != self or target_stage == null:
		return false
	var source_stage: Resource = data.get("stage")
	var module: Resource = data.get("module")
	if source_stage == null or module == null or module not in source_stage.operations or not _contains_stage(source_stage) or not _contains_stage(target_stage):
		return false
	var reason: String = Registry.validate_stage(module, target_stage.stage_name, source_stage.stage_name)
	if not reason.is_empty():
		%Status.text = reason
		return false
	return true

func _contains_stage(stage: Resource) -> bool:
	return NBNativeEditorActions.owner_of_stage(effect, stage) != null

func move_module_to(module: Resource, source_stage: Resource, target_stage: Resource, index: int) -> bool:
	var data := {"type": "niagara_module", "workspace": self, "stage": source_stage, "module": module}
	if not can_drop_module(data, target_stage):
		return false
	var moved: Dictionary = NBNativeEditorActions.move_module(history, source_stage, target_stage, module, index, _document_changed)
	if not moved.changed:
		return true
	selected_stage = target_stage
	selected_module = module
	var owner: Resource = _owner_of_stage(target_stage)
	if owner != null:
		_graph_owner_selected(owner)
		selected_stage = target_stage
		selected_module = module
		_selection_kind = "module"
	_build_details()
	_refresh_selection_highlight()
	_update_title()
	%Status.text = "Moved " + Metadata.human_module_name(module.module_name) + " to " + _stage_title(target_stage.stage_name)
	return true

func _owner_of_stage(stage: Resource) -> Resource:
	return NBNativeEditorActions.owner_of_stage(effect, stage)

func copy_module() -> void:
	var stage := _selected_stage()
	if selected_module == null or stage == null:
		return
	_clipboard_text = ModuleClipboard.encode(selected_module, stage.stage_name)
	if DisplayServer.has_feature(DisplayServer.FEATURE_CLIPBOARD):
		DisplayServer.clipboard_set(_clipboard_text)
	_build_overview()
	%Status.text = "Copied " + Metadata.human_module_name(selected_module.module_name) + ". Paste into a compatible stage."

func paste_module(stage: Resource = null) -> bool:
	if stage == null:
		stage = selected_stage if selected_stage != null else _selected_stage()
	if stage == null or not _contains_stage(stage):
		%Status.text = "Select a target stage before pasting a module."
		return false
	var text: String = DisplayServer.clipboard_get() if DisplayServer.has_feature(DisplayServer.FEATURE_CLIPBOARD) else _clipboard_text
	if text.is_empty():
		text = _clipboard_text
	var decoded: Dictionary = ModuleClipboard.decode(text)
	if decoded.has("error"):
		%Status.text = str(decoded.error)
		return false
	var module: Resource = decoded.module
	var reason: String = Registry.validate_stage(module, stage.stage_name, decoded.stage)
	if not reason.is_empty():
		%Status.text = reason
		return false
	module.stable_id = _new_id()
	var operations: Array[Resource] = stage.operations.duplicate()
	var index: int = operations.find(selected_module) + 1 if selected_module in operations else operations.size()
	operations.insert(index, module)
	_edit_property(stage, "operations", operations, "Paste module")
	_select_module(module)
	%Status.text = "Pasted " + Metadata.human_module_name(module.module_name)
	return true

func _clone_authored(source: Resource) -> Resource:
	return DocumentCopy.copy(source, true)

func _unique_emitter_name(base_name: String, existing: Array = []) -> String:
	var clean := base_name.strip_edges()
	if clean.is_empty():
		clean = "Emitter"
	var used := {}
	if effect != null:
		for em in effect.emitters:
			used[str(em.display_name)] = true
	for name_item in existing:
		used[str(name_item)] = true
	if not used.has(clean):
		return clean
	var idx := 2
	while used.has("%s_%d" % [clean, idx]):
		idx += 1
	return "%s_%d" % [clean, idx]

func copy_emitter() -> bool:
	if effect == null:
		return false
	var targets: Array[Resource] = []
	if not selected_emitters.is_empty():
		targets = selected_emitters.duplicate()
	elif selected_emitter != null:
		targets = [selected_emitter]
	if targets.is_empty():
		return false
	if EmitterClipboard.copy_emitters(targets):
		%Status.text = "Copied %d emitter%s. Press Ctrl+V to paste into any open system." % [targets.size(), "s" if targets.size() > 1 else ""]
		return true
	return false

func paste_emitter() -> bool:
	if effect == null:
		return false
	var copies: Array[Resource] = EmitterClipboard.paste_copies()
	if copies.is_empty():
		%Status.text = "No emitter in clipboard."
		return false
	var emitters: Array[Resource] = effect.emitters.duplicate()
	var added_names: Array[String] = []
	for em in copies:
		var unique := _unique_emitter_name(str(em.display_name), added_names)
		em.display_name = unique
		added_names.append(unique)
		emitters.append(em)
	_edit_property(effect, "emitters", emitters, "Paste emitter" if copies.size() == 1 else "Paste emitters")
	selected_emitters = copies
	selected_emitter = copies.back()
	selected_module = null
	selected_stage = null
	selected_renderer = null
	_selection_kind = "properties"
	_refresh_all()
	%Status.text = "Pasted %s" % ", ".join(PackedStringArray(added_names))
	return true

func _show_save_emitter_dialog(emitter: Resource = null) -> void:
	var target: Resource = emitter if emitter != null else selected_emitter
	if target == null:
		return
	_emitter_to_save = target
	%SaveEmitterDialog.current_file = str(target.display_name).validate_filename() + ".emitter.tres"
	%SaveEmitterDialog.popup_centered_ratio(0.75)

func _on_save_emitter_selected(path: String) -> void:
	if _emitter_to_save == null:
		return
	save_emitter_to_file(_emitter_to_save, path)
	_emitter_to_save = null

func save_emitter_to_file(emitter: Resource, path: String) -> Error:
	if emitter == null or path.is_empty():
		return ERR_INVALID_PARAMETER
	var out_path := path if path.to_lower().ends_with(".tres") else (path + ".tres")
	var asset := EmitterAsset.new()
	asset.emitter_name = str(emitter.display_name)
	asset.emitter = DocumentCopy.copy(emitter, false)
	var err := ResourceSaver.save(asset, out_path)
	if err == OK:
		%Status.text = "Saved emitter asset: " + out_path
	else:
		%Status.text = "Save emitter failed: " + error_string(err)
	return err

func _show_load_emitter_dialog() -> void:
	if effect == null:
		return
	%LoadEmitterDialog.popup_centered_ratio(0.75)

func load_emitter_from_file(path: String) -> Resource:
	if effect == null or path.is_empty():
		return null
	var loaded := ResourceLoader.load(path, "", ResourceLoader.CACHE_MODE_IGNORE)
	if loaded == null:
		%Status.text = "Could not load emitter file: " + path
		return null
	var src_emitter: Resource = null
	if loaded.get_script() == EmitterAsset:
		src_emitter = loaded.emitter
	elif loaded.get_script() == Emitter:
		src_emitter = loaded
	if src_emitter == null:
		%Status.text = "Not an Angara FX emitter resource: " + path
		return null
	var copy: Resource = DocumentCopy.copy(src_emitter, true)
	copy.display_name = _unique_emitter_name(str(copy.display_name))
	var emitters: Array[Resource] = effect.emitters.duplicate()
	emitters.append(copy)
	_edit_property(effect, "emitters", emitters, "Load emitter from file")
	_select_emitter(copy)
	%Status.text = "Loaded emitter '%s' from %s" % [copy.display_name, path.get_file()]
	return copy

func duplicate_emitters() -> void:
	if effect == null or selected_emitters.is_empty():
		return
	var duplicated: Dictionary = NBNativeEditorActions.duplicate_emitters(effect, selected_emitters)
	_edit_property(effect, "emitters", duplicated.emitters, "Duplicate emitters")
	selected_emitters = duplicated.copies
	selected_emitter = selected_emitters.back()
	selected_module = null
	selected_stage = null
	_refresh_all()

func remove_emitters() -> void:
	if effect == null or selected_emitters.is_empty():
		return
	var emitters: Array[Resource] = effect.emitters.duplicate()
	for emitter in selected_emitters:
		emitters.erase(emitter)
	_edit_property(effect, "emitters", emitters, "Remove emitters")

func _show_emitter_rename() -> void:
	if selected_emitter == null:
		return
	%RenameEmitterDialog.get_node("Name").text = selected_emitter.display_name
	%RenameEmitterDialog.popup_centered()
	%RenameEmitterDialog.get_node("Name").grab_focus()
	%RenameEmitterDialog.get_node("Name").select_all()

func _commit_emitter_name() -> void:
	if selected_emitter == null:
		return
	var name: String = %RenameEmitterDialog.get_node("Name").text.strip_edges()
	if name.is_empty():
		%Status.text = "Emitter name cannot be empty."
		return
	_edit_property(selected_emitter, "display_name", name, "Rename emitter")

func _add_emitter(with_sprites: bool = false) -> void:
	_add_preset_emitter("sprite_basic" if with_sprites else "empty")

func _add_preset_emitter(preset_id: String) -> void:
	if effect == null:
		return
	var emitter := Metadata.build_preset_emitter(preset_id, effect.emitters.size(), DOCUMENT_SCHEMAS)
	var emitters: Array[Resource] = effect.emitters.duplicate()
	emitters.append(emitter)
	_edit_property(effect, "emitters", emitters, "Add emitter")
	_select_and_reveal(emitter)

func _new_id() -> String:
	return NBNativeWorkspaceDocument.new_id()

func _build_tracks() -> void:
	_timeline_rows = TimelineModel.build(effect)
	var timeline := %"Emitter Tracks".get_node("Scroll/Timeline")
	timeline.set_rows(_timeline_rows)
	timeline.set_range(%Duration.value)
	timeline.set_isolated_emitters(_isolated_emitters)
	_update_timeline_selection()

func _selected_timeline_row() -> Dictionary:
	for row in _timeline_rows:
		if row.emitter == selected_emitter:
			return row
	return {}

func _update_timeline_selection() -> void:
	var timeline := %"Emitter Tracks".get_node("Scroll/Timeline")
	timeline.set_selection(selected_emitters)
	timeline.set_isolated_emitters(_isolated_emitters)
	var row: Dictionary = _selected_timeline_row()
	var editable := not row.is_empty() and bool(row.editable)
	%"Emitter Tracks".get_node("TopBar").visible = editable
	%"Emitter Tracks".get_node("TopBar/DurationControls").visible = editable
	var duration: SpinBox = %"Emitter Tracks".get_node("TopBar/DurationControls/LoopDuration")
	duration.editable = editable
	%"Emitter Tracks".get_node("TopBar/DurationControls/Apply").disabled = not duration.editable
	if row.is_empty():
		%"Emitter Tracks".get_node("TopBar/Lifecycle").text = "Click the ruler to seek. Drag the first bar edge to resize a loop."
		return
	var authored: Variant = row.state.get_input("LoopDuration", 1.0) if row.state != null else 1.0
	if authored is int or authored is float:
		var prev_ref := _refreshing
		_refreshing = true
		duration.set_value_no_signal(float(authored))
		_refreshing = prev_ref
	%"Emitter Tracks".get_node("TopBar/Lifecycle").text = row.emitter.display_name + " · " + row.caption
	%"Emitter Tracks".get_node("TopBar/Lifecycle").add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY)

func _commit_emitter_loop_duration(emitter: Resource, value: float) -> void:
	_select_emitter(emitter)
	_apply_loop_duration_value(value)

func _apply_loop_duration() -> void:
	_apply_loop_duration_value(%"Emitter Tracks".get_node("TopBar/DurationControls/LoopDuration").value)

func _apply_loop_duration_value(value: float) -> void:
	var row: Dictionary = _selected_timeline_row()
	if row.is_empty() or not row.editable:
		return
	if row.duration_input != null:
		_edit_property(row.duration_input, "value", value, "Change emitter loop duration")
	else:
		var entry = InputResource.new()
		entry.input_name = "LoopDuration"
		entry.value = value
		entry.provenance = "authored"
		var inputs: Array[Resource] = row.state.inputs.duplicate()
		inputs.append(entry)
		_edit_property(row.state, "inputs", inputs, "Set emitter loop duration")

func _set_preview_range(value: float) -> void:
	%TimeSlider.max_value = value
	%"Emitter Tracks".get_node("Scroll/Timeline").set_range(value)

func _ensure_player() -> void:
	if is_instance_valid(player):
		return
	var path := "res://addons/angara_fx/runtime/effect_player.gd"
	if not ResourceLoader.exists(path):
		%PreviewStatus.text = "Runtime unavailable"
		return
	var script = load(path)
	if script == null or not script.can_instantiate():
		return
	player = script.new()
	player._authoring_preview = true
	player.autoplay = false
	%World.add_child(player)

func _cancel_pending_preview_refresh() -> void:
	_preview_refresh_generation += 1
	_pending_preview_refresh.clear()

func _schedule_preview_refresh_for_edit() -> void:
	_preview_refresh_generation += 1
	var gen := _preview_refresh_generation
	var preserve_time := preview_time
	var preserve_playing := is_playing
	if not _pending_preview_refresh.is_empty() and _pending_preview_refresh.get("effect") == effect and int(_pending_preview_refresh.get("tab_index", -1)) == _active_tab_index:
		preserve_time = float(_pending_preview_refresh.get("target_time", preview_time))
		preserve_playing = bool(_pending_preview_refresh.get("was_playing", is_playing))
	_pending_preview_refresh = {
		"generation": gen,
		"tab_index": _active_tab_index,
		"effect": effect,
		"target_time": preserve_time,
		"was_playing": preserve_playing,
	}
	call_deferred("_flush_pending_preview_refresh", gen)

func _flush_pending_preview_refresh(gen: int) -> void:
	if gen != _preview_refresh_generation or _pending_preview_refresh.is_empty():
		return
	var req := _pending_preview_refresh
	_pending_preview_refresh = {}
	if int(req.get("tab_index", -1)) != _active_tab_index or req.get("effect") != effect:
		return
	_apply_preview_at_time(float(req.get("target_time", preview_time)), bool(req.get("was_playing", is_playing)))

func _apply_preview_at_time(target_time: float, restore_playing: bool) -> void:
	_ensure_player()
	if is_instance_valid(player):
		player.assign_effect_no_restart(effect)
		var clamped := maxf(0.0, target_time)
		if clamped > 0.0 and effect != null and not effect.emitters.is_empty():
			var step := maxf(player.fixed_step, 0.001)
			player.seek(snappedf(clamped, step))
			preview_time = player.simulation_time
		else:
			player.restart()
			preview_time = 0.0
		_preview_rebuild_count += 1
		_apply_isolation_filter()
	else:
		preview_time = maxf(0.0, target_time)
	is_playing = restore_playing
	_sync_preview_update_mode()
	_update_transport()
	_update_diagnostics()
	_request_preview_redraw()

func _restart() -> void:
	_cancel_pending_preview_refresh()
	_apply_preview_at_time(0.0, is_playing)

func _toggle_play() -> void:
	if effect == null:
		return
	is_playing = not is_playing
	_sync_preview_update_mode()
	_update_transport()

func _step_back() -> void:
	if effect == null or not is_instance_valid(player):
		return
	is_playing = false
	_sync_preview_update_mode()
	_seek(maxf(0.0, preview_time - maxf(player.fixed_step, 0.001)))

func _step() -> void:
	is_playing = false
	_sync_preview_update_mode()
	if is_instance_valid(player):
		player.advance(1.0 / 60.0)
		preview_time = player.simulation_time
	_update_transport()
	_request_preview_redraw()

func _seek(value: float) -> void:
	if _refreshing:
		return
	preview_time = value
	if is_instance_valid(player):
		player.seek(snappedf(value, maxf(player.fixed_step, 0.001)))
		preview_time = player.simulation_time
	_update_transport()
	_update_diagnostics()
	_request_preview_redraw()

func _process(delta: float) -> void:
	if not is_visible_in_tree() or _is_any_modal_open() or effect == null or not is_instance_valid(player):
		return
	var turntable_on: bool = bool(%ToggleTurntable.button_pressed)
	if not is_playing and not turntable_on:
		return
	if turntable_on:
		var cam: Camera3D = %PreviewCamera
		var offset: Vector3 = (cam.global_position - _preview_target).rotated(Vector3.UP, delta * 0.45)
		cam.global_position = _preview_target + offset
		cam.look_at(_preview_target, Vector3.UP)
	if is_playing:
		player.advance(minf(delta * _playback_speed, 0.1))
		if _active_tab_index >= 0 and _active_tab_index < _tabs.size():
			_tabs[_active_tab_index].sim_ticks = int(_tabs[_active_tab_index].get("sim_ticks", 0)) + 1
		preview_time = player.simulation_time
		if preview_time >= %Duration.value:
			if %Loop.button_pressed:
				_restart()
			else:
				is_playing = false
				_sync_preview_update_mode()
		_update_transport()

func _update_transport() -> void:
	%Layout.update_transport_text()
	%ToolbarPlay.icon = NiagaraTheme.icon("pause" if is_playing else "play", NiagaraTheme.SELECT_ACCENT, 15)
	%StepBack.disabled = preview_time <= 0.0001
	%PlayPause.icon = NiagaraTheme.icon("pause" if is_playing else "play", NiagaraTheme.TEXT_PRIMARY, 14)
	%TimeSlider.set_value_no_signal(preview_time)
	var timeline := %"Emitter Tracks".get_node("Scroll/Timeline")
	timeline.set_time(preview_time)
	if is_instance_valid(player):
		var counts: Dictionary = player.get_emitter_particle_counts()
		var stable_counts := {}
		if effect != null:
			for em in effect.emitters:
				var c: int = int(counts.get(em.display_name, 0))
				stable_counts[em.stable_id] = c
				if _emitter_count_labels.has(em.stable_id) and is_instance_valid(_emitter_count_labels[em.stable_id]):
					_emitter_count_labels[em.stable_id].text = str(c)
		timeline.set_particle_counts(stable_counts)
		var emitter_total: int = effect.emitters.size() if effect != null else 0
		var particles: int = player.get_particle_count()
		%EmitterCount.text = "%d emitter%s" % [emitter_total, "" if emitter_total == 1 else "s"]
		%ParticleCount.text = "%d particle%s" % [particles, "" if particles == 1 else "s"]
		%Backend.text = _preview_backend_label()
		%PreviewStatus.text = "Playing" if is_playing else "Paused"
		if not _isolated_emitters.is_empty():
			%PreviewStatus.text += "   ·   Solo %d" % _isolated_emitters.size()
		if not _hidden_emitters.is_empty():
			%PreviewStatus.text += "   ·   Hidden %d" % _hidden_emitters.size()
		%PreviewStatus.add_theme_color_override("font_color", NiagaraTheme.ISOLATED if not _isolated_emitters.is_empty() else NiagaraTheme.TEXT_SECONDARY)
		_update_bounds_wireframe()

func _preview_backend_label() -> String:
	var backends: Array[String] = []
	if player.has_method("get_backend_statistics"):
		for entry: Dictionary in player.get_backend_statistics():
			var label: String = {"cpu": "CPU", "cpu_fallback": "CPU fallback", "gpu_compute": "GPU"}.get(entry.backend, str(entry.backend))
			if label not in backends:
				backends.append(label)
	return "/".join(backends) if not backends.is_empty() else "Idle"

func _picker_opening(picker: FileDialog) -> void:
	_picker_signatures.erase(picker.get_instance_id())
	_picker_lists[picker.get_instance_id()] = []
	_clear_picker_tooltips(picker, _picker_lists[picker.get_instance_id()])
	%PickerTooltipTimer.start()

func _owned_file_dialogs() -> Array[FileDialog]:
	var pickers: Array[FileDialog] = [%OpenDialog, %SaveDialog, %PlayerSceneDialog, %MaterialDialog, %MeshDialog, %SaveEmitterDialog, %LoadEmitterDialog]
	for extension in _workspace_extensions:
		pickers.append_array(extension.get_file_dialogs())
	return pickers

func _clear_picker_tooltips(node: Node, lists: Array) -> void:
	if node is Control:
		node.tooltip_text = ""
	if node is ItemList:
		lists.append(node)
		for index in range(node.item_count):
			node.set_item_tooltip_enabled(index, false)
	for child in node.get_children(true):
		_clear_picker_tooltips(child, lists)

func _refresh_picker_tooltips() -> void:
	var active: bool = false
	for picker: FileDialog in _owned_file_dialogs():
		if not picker.visible:
			continue
		active = true
		var id: int = picker.get_instance_id()
		var signature: String = picker.current_dir + "|" + picker.current_file
		for list: ItemList in _picker_lists.get(id, []):
			if not is_instance_valid(list):
				continue
			var hovered: int = list.get_item_at_position(list.get_local_mouse_position(), true)
			if hovered >= 0:
				list.set_item_tooltip_enabled(hovered, false)
			signature += "|" + str(list.item_count)
			if list.item_count > 0:
				signature += list.get_item_text(0) + list.get_item_text(list.item_count - 1)
		if signature != _picker_signatures.get(id, ""):
			_picker_signatures[id] = signature
			_picker_lists[id] = []
			_clear_picker_tooltips(picker, _picker_lists[id])
	if not active:
		%PickerTooltipTimer.stop()

func frame_effect() -> bool:
	if not is_instance_valid(player):
		return false
	var result: Dictionary = PreviewFraming.snapshot_bounds(player.get_particle_snapshot())
	if not result.valid:
		%Status.text = "Frame effect: no live particles at this time. Play or seek to a visible part of the effect."
		return false
	_preview_target = PreviewFraming.frame(%PreviewCamera, result.bounds, Vector2(%PreviewViewport.size))
	_request_preview_redraw()
	%Status.text = "Framed current particle bounds."
	return true

func _preview_input(event: InputEvent) -> void:
	var camera: Camera3D = %PreviewCamera
	var target: Vector3 = _preview_target
	if event is InputEventMouseMotion:
		var pan_drag: bool = (event.button_mask & MOUSE_BUTTON_MASK_MIDDLE) != 0 or ((event.button_mask & MOUSE_BUTTON_MASK_RIGHT) != 0 and Input.is_key_pressed(KEY_SHIFT))
		if pan_drag:
			var dist := maxf(camera.global_position.distance_to(target), 0.1)
			var delta_world: Vector3 = (-camera.global_basis.x * event.relative.x + camera.global_basis.y * event.relative.y) * dist * 0.0018
			_preview_target += delta_world
			camera.global_position += delta_world
			_request_preview_redraw()
		elif event.button_mask & MOUSE_BUTTON_MASK_RIGHT:
			var offset: Vector3 = (camera.global_position - target).rotated(Vector3.UP, -event.relative.x * 0.005)
			var pitched: Vector3 = offset.rotated(camera.global_basis.x.normalized(), -event.relative.y * 0.005)
			if absf(pitched.normalized().dot(Vector3.UP)) < 0.97:
				offset = pitched
			camera.global_position = target + offset
			camera.look_at(target, Vector3.UP)
			_request_preview_redraw()
	elif event is InputEventMouseButton and event.pressed:
		if event.button_index == MOUSE_BUTTON_WHEEL_UP:
			camera.global_position = target + (camera.global_position - target).normalized() * maxf(camera.global_position.distance_to(target) * 0.88, 0.02)
			_request_preview_redraw()
		elif event.button_index == MOUSE_BUTTON_WHEEL_DOWN:
			camera.global_position = target + (camera.global_position - target) * 1.12
			_request_preview_redraw()

func _set_log_filter(filter_name: String) -> void:
	_log_filter = filter_name
	%LogFilterAll.set_pressed_no_signal(filter_name == "all")
	%LogFilterErrors.set_pressed_no_signal(filter_name == "error")
	%LogFilterWarnings.set_pressed_no_signal(filter_name == "warning")
	%LogFilterInfo.set_pressed_no_signal(filter_name == "info")
	_update_diagnostics()

func _jump_to_diagnostic(emitter_name: String, module_name: String) -> void:
	if effect == null:
		return
	for em in effect.emitters:
		if em.display_name == emitter_name:
			for st in em.stages:
				for mod in st.operations:
					if mod.module_name == module_name:
						_graph_module_selected(em, st, mod)
						return
			_select_and_reveal(em)
			return

func _update_diagnostics() -> void:
	%Diagnostics.clear()
	_clear(%LogRows)
	if effect == null:
		%Diagnostics.append_text("Create or open an effect.")
		%CompileBadge.text = "No Effect"
		%CompileBadge.icon = null
		NiagaraTheme.apply_pill_button(%CompileBadge, NiagaraTheme.BG_RECESSED, NiagaraTheme.BORDER_SUBTLE, 7.0, 2.0)
		%LogCountLabel.text = "0 messages"
		return

	var entries: Array = effect.diagnostics.duplicate()
	if is_instance_valid(player):
		entries.append_array(player.diagnostics)

	var seen := {}
	var err_count := 0
	var warn_count := 0
	var info_count := 0
	var shown_count := 0

	for diagnostic in entries:
		var severity: String = str(diagnostic.get("severity", "info")).to_lower()
		var message: String = str(diagnostic.get("message", diagnostic.get("reason", diagnostic)))
		var emitter_name: String = str(diagnostic.get("emitter", ""))
		var module_name: String = str(diagnostic.get("module", ""))
		var line: int = int(diagnostic.get("line", 0))
		var context: String = emitter_name + (" / " + module_name if not module_name.is_empty() else "")
		var text := "%s  %s%s  %s\n" % [severity.to_upper(), context, (" :%s" % line) if line > 0 else "", message]
		if seen.has(text):
			continue
		seen[text] = true
		%Diagnostics.add_text(text)

		if severity == "error":
			err_count += 1
		elif severity == "warning":
			warn_count += 1
		else:
			info_count += 1

		if _log_filter != "all" and severity != _log_filter:
			continue
		shown_count += 1
		var row := PanelContainer.new()
		var col := NiagaraTheme.STATUS_ERROR if severity == "error" else (NiagaraTheme.STATUS_WARN if severity == "warning" else NiagaraTheme.TEXT_SECONDARY)
		row.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.BG_RECESSED, 5, 0, Color.TRANSPARENT, 8, 4))
		%LogRows.add_child(row)

		var btn := Button.new()
		btn.flat = true
		btn.alignment = HORIZONTAL_ALIGNMENT_LEFT
		btn.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
		btn.icon = NiagaraTheme.icon("error" if severity == "error" else ("warning" if severity == "warning" else "ok"), col, 13)
		btn.text = "%s%s\n%s" % [severity.capitalize(), ("   ·   " + context) if not context.is_empty() else "", message]
		btn.add_theme_font_size_override("font_size", NiagaraTheme.CAPTION)
		btn.accessibility_name = btn.text
		NiagaraTheme.apply_ghost_button(btn, NiagaraTheme.BG_HOVER, 3.0, 2.0)
		btn.pressed.connect(func(): _jump_to_diagnostic(emitter_name, module_name))
		row.add_child(btn)

	if shown_count == 0:
		if entries.is_empty():
			%Diagnostics.append_text("No reported diagnostics.")
		var ok_lbl := Label.new()
		ok_lbl.text = "No compiler or runtime diagnostics." if entries.is_empty() else "No messages match this filter."
		ok_lbl.add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY)
		ok_lbl.add_theme_font_size_override("font_size", 11)
		%LogRows.add_child(ok_lbl)

	var total := err_count + warn_count + info_count
	%LogCountLabel.text = "%d of %d messages" % [shown_count, total]
	if err_count > 0:
		%Layout.set_diagnostic_status("%d error%s" % [err_count, "s" if err_count > 1 else ""], err_count)
		%CompileBadge.icon = NiagaraTheme.icon("error", NiagaraTheme.STATUS_ERROR, 13)
		NiagaraTheme.apply_pill_button(%CompileBadge, NiagaraTheme.BG_ELEVATED, NiagaraTheme.BORDER_NORMAL, 7.0, 2.0)
	elif warn_count > 0:
		%Layout.set_diagnostic_status("%d warning%s" % [warn_count, "s" if warn_count != 1 else ""], warn_count)
		%CompileBadge.icon = NiagaraTheme.icon("warning", NiagaraTheme.STATUS_WARN, 13)
		NiagaraTheme.apply_pill_button(%CompileBadge, NiagaraTheme.BG_ELEVATED, NiagaraTheme.BORDER_NORMAL, 7.0, 2.0)
	else:
		%Layout.set_diagnostic_status("Ready", 0)
		%CompileBadge.icon = NiagaraTheme.icon("ok", NiagaraTheme.STATUS_OK, 14)
		NiagaraTheme.apply_pill_button(%CompileBadge, NiagaraTheme.BG_ELEVATED, NiagaraTheme.BORDER_SUBTLE, 7.0, 2.0)

	%BottomSplit.set_tab_title(2, "Log (%d)" % total if total > 0 else "Log")

func _ensure_context_menu() -> PopupMenu:
	if _context_menu == null:
		_context_menu = PopupMenu.new()
		add_child(_context_menu)
		_register_modal_window(_context_menu)
		_context_menu.id_pressed.connect(func(id: int):
			if _context_actions.has(id):
				var cb: Callable = _context_actions[id]
				if cb.is_valid():
					cb.call()
		)
	_context_menu.clear()
	_context_actions.clear()
	return _context_menu

func _add_ctx_item(menu: PopupMenu, id: int, label: String, cb: Callable, icon_name: String = "", color: Color = NiagaraTheme.TEXT_PRIMARY) -> void:
	if icon_name.is_empty():
		menu.add_item(label, id)
	else:
		menu.add_icon_item(NiagaraTheme.icon(icon_name, color, 14), label, id)
	_context_actions[id] = cb

func _show_canvas_context_menu(global_pos: Vector2) -> void:
	if effect == null:
		return
	var m := _ensure_context_menu()
	var presets := Metadata.emitter_presets()
	for i in range(presets.size()):
		_add_ctx_item(m, i, "Add Emitter: " + presets[i].label, _add_preset_emitter.bind(presets[i].id), "emitter", NiagaraTheme.TEXT_SECONDARY)
	_add_ctx_item(m, 90, "Add Emitter From File…", _show_load_emitter_dialog, "open")
	if EmitterClipboard.has_emitters():
		_add_ctx_item(m, 91, "Paste Emitter (Ctrl+V)", paste_emitter, "copy")
	m.add_separator()
	_add_ctx_item(m, 100, "Auto-Arrange Graph", %Overview.auto_arrange, "layout")
	_add_ctx_item(m, 101, "Frame All Nodes", %Overview.frame_all, "focus")
	_add_ctx_item(m, 102, "Reset Zoom (100%)", %Overview.reset_view, "reset")
	m.position = Vector2i(global_pos)
	m.popup()

func _show_emitter_context_menu(emitter: Resource, global_pos: Vector2) -> void:
	if emitter == null:
		return
	var m := _ensure_context_menu()
	_add_ctx_item(m, 1, "Enable / Disable Emitter", func(): _edit_property(emitter, "enabled", not emitter.enabled, "Toggle emitter"))
	_add_ctx_item(m, 2, "Un-isolate Emitter" if emitter in _isolated_emitters else "Isolate Emitter (Solo)", _toggle_isolate_emitter.bind(emitter), "isolate", NiagaraTheme.ISOLATED)
	m.add_separator()
	_add_ctx_item(m, 3, "Rename Emitter (F2)", func(): _select_emitter(emitter); _show_emitter_rename())
	_add_ctx_item(m, 6, "Copy Emitter (Ctrl+C)", func(): _select_emitter(emitter); copy_emitter(), "copy")
	if EmitterClipboard.has_emitters():
		_add_ctx_item(m, 7, "Paste Emitter (Ctrl+V)", paste_emitter, "copy")
	_add_ctx_item(m, 4, "Duplicate Emitter (Ctrl+D)", func(): _select_emitter(emitter); duplicate_emitters(), "duplicate")
	_add_ctx_item(m, 8, "Save Emitter As…", func(): _show_save_emitter_dialog(emitter), "save")
	m.add_separator()
	_add_ctx_item(m, 5, "Delete Emitter", func(): _select_emitter(emitter); remove_emitters(), "trash", NiagaraTheme.STATUS_ERROR)
	m.position = Vector2i(global_pos)
	m.popup()

func _show_stage_context_menu(owner: Resource, stage_name: String, stage: Resource, global_pos: Vector2) -> void:
	var m := _ensure_context_menu()
	if not Registry.list_for_stage(stage_name).is_empty():
		_add_ctx_item(m, 1, "Add Module…", _graph_add_module.bind(owner, stage_name), "plus", NiagaraTheme.category_color(stage_name))
	if stage != null:
		_add_ctx_item(m, 2, "Paste Module", _graph_paste_module.bind(owner, stage), "copy")
	var stage_key: String = owner.stable_id + "|" + stage_name
	var collapsed: bool = _collapsed_stages.get(stage_key, false)
	_add_ctx_item(m, 3, "Expand Stage" if collapsed else "Collapse Stage", func(): _collapsed_stages[stage_key] = not collapsed; _build_overview())
	m.position = Vector2i(global_pos)
	m.popup()

func _show_module_context_menu(_owner: Resource, stage: Resource, module: Resource, global_pos: Vector2) -> void:
	var m := _ensure_context_menu()
	var idx: int = stage.operations.find(module)
	_add_ctx_item(m, 1, "Disable Module" if module.enabled else "Enable Module", func(): _edit_property(module, "enabled", not module.enabled, "Toggle module"))
	m.add_separator()
	_add_ctx_item(m, 2, "Copy Module (Ctrl+C)", copy_module, "copy")
	_add_ctx_item(m, 3, "Duplicate Module (Ctrl+D)", _duplicate_module, "duplicate")
	if idx > 0:
		_add_ctx_item(m, 4, "Move Up", _move_module.bind(stage, idx, -1))
	if idx >= 0 and idx < stage.operations.size() - 1:
		_add_ctx_item(m, 5, "Move Down", _move_module.bind(stage, idx, 1))
	m.add_separator()
	_add_ctx_item(m, 6, "Remove Module (Delete)", _remove_module, "trash", NiagaraTheme.STATUS_ERROR)
	m.position = Vector2i(global_pos)
	m.popup()

func _show_renderer_context_menu(emitter: Resource, renderer: Resource, global_pos: Vector2) -> void:
	var m := _ensure_context_menu()
	_add_ctx_item(m, 1, "Disable Renderer" if renderer.enabled else "Enable Renderer", func(): _edit_property(renderer, "enabled", not renderer.enabled, "Toggle renderer"))
	_add_ctx_item(m, 2, "Remove Renderer", _remove_renderer.bind(emitter, renderer), "trash", NiagaraTheme.STATUS_ERROR)
	m.position = Vector2i(global_pos)
	m.popup()

func _cache_session_layout() -> void:
	for key: String in {"columns": "%Columns", "work": "%WorkSplit", "main": "%CenterSplit"}:
		var path: String = {"columns": "%Columns", "work": "%WorkSplit", "main": "%CenterSplit"}[key]
		var splitter: SplitContainer = get_node_or_null(path) as SplitContainer
		if is_instance_valid(splitter):
			_session_layout[key] = splitter.split_offset
	var overview = get_node_or_null("%Overview")
	if is_instance_valid(overview):
		_session_layout.zoom = overview.zoom
		_session_layout.pan = overview.pan

func preserve_session() -> bool:
	if not is_node_ready() or _restoring:
		return true
	_cache_session_layout()
	var saved: Dictionary = NBNativeWorkspaceDocument.preserve_session(effect, {"document_path": document_path, "dirty": is_dirty(), "last_import_plan": _last_import_plan, "recovery_file": _recovery_file, "recovery_version": _recovery_version, "recovery_fingerprint": _recovery_fingerprint, "current_fingerprint": _document_fingerprint(), "history_version": history.get_version()}, _session_layout, SESSION_PATH)
	_recovery_file = saved.recovery_file
	_recovery_version = saved.recovery_version
	_recovery_fingerprint = saved.recovery_fingerprint
	if not saved.ok:
		return _recovery_failed(saved.error)
	recovery_error = ""
	if Engine.has_meta(RECOVERY_MEMORY_KEY) and Engine.get_meta(RECOVERY_MEMORY_KEY).get("effect") == effect:
		Engine.remove_meta(RECOVERY_MEMORY_KEY)
	return true

func _recovery_failed(message: String) -> bool:
	recovery_error = message
	if effect != null and is_dirty():
		Engine.set_meta(RECOVERY_MEMORY_KEY, {"effect": effect, "path": document_path})
	var status: Label = get_node_or_null("%Status") as Label
	if is_instance_valid(status):
		status.text = "RECOVERY FAILED — " + message + ". Save the effect to another location before closing."
	push_error("Angara FX: " + message)
	return false

func _restore_session() -> void:
	var memory: Dictionary = Engine.get_meta(RECOVERY_MEMORY_KEY, {})
	var restored: Dictionary = NBNativeWorkspaceDocument.restore_session(SESSION_PATH, RECOVERY_PATH, Effect, memory)
	if not restored.available:
		return
	_restoring = true
	if restored.kind == "memory":
		_load_document(restored.effect, restored.path)
		saved_version = -1
		_saved_fingerprint = ""
		_restoring = false
		%Status.text = "Restored unsaved effect from this editor session after recovery write failure. Save to a writable location."
		return
	_last_import_plan = restored.last_import_plan
	%Columns.split_offset = restored.layout.columns
	%WorkSplit.split_offset = restored.layout.work
	%CenterSplit.split_offset = restored.layout.main
	if restored.kind in ["recovery", "saved"]:
		_load_document(restored.effect, restored.path)
		if restored.kind == "recovery":
			saved_version = -1
			_saved_fingerprint = ""
			_recovery_file = restored.recovery_file
			_recovery_version = history.get_version()
			_recovery_fingerprint = _document_fingerprint()
			%Status.text = "Recovered unsaved changes from a text resource. Save to keep them in the project."
	%Overview.set_navigation(restored.layout.zoom, restored.layout.pan)
	_restoring = false

func _unhandled_key_input(event: InputEvent) -> void:
	if _is_any_modal_open() or not is_visible_in_tree() or not event is InputEventKey or not event.pressed or event.echo:
		return
	if event.keycode == KEY_F11 and is_floating_window():
		if _floating_window.mode == Window.MODE_FULLSCREEN:
			_floating_window.mode = Window.MODE_WINDOWED
		else:
			_floating_window.mode = Window.MODE_FULLSCREEN
		get_viewport().set_input_as_handled()
		return
	if effect == null:
		return
	var focus: Control = get_viewport().gui_get_focus_owner()
	var typing := focus is LineEdit or focus is TextEdit or focus is SpinBox or (focus != null and focus.get_parent() is SpinBox)
	if event.ctrl_pressed or event.meta_pressed:
		if event.keycode == KEY_S:
			save_document()
			get_viewport().set_input_as_handled()
		elif event.keycode == KEY_Z:
			if event.shift_pressed:
				history.redo()
			else:
				history.undo()
			_refresh_all()
			get_viewport().set_input_as_handled()
		elif event.keycode == KEY_Y:
			history.redo()
			_refresh_all()
			get_viewport().set_input_as_handled()
		elif not typing and event.keycode in [KEY_C, KEY_V, KEY_D]:
			if event.keycode == KEY_C:
				if selected_module != null:
					copy_module()
				elif not selected_emitters.is_empty() or selected_emitter != null:
					copy_emitter()
			elif event.keycode == KEY_V:
				if EmitterClipboard.is_active_clipboard():
					paste_emitter()
				elif selected_stage != null or selected_module != null:
					if not paste_module() and EmitterClipboard.has_emitters():
						paste_emitter()
				elif EmitterClipboard.has_emitters():
					paste_emitter()
				else:
					paste_module()
			elif selected_module != null:
				_duplicate_module()
			else:
				duplicate_emitters()
			get_viewport().set_input_as_handled()
		return
	if typing:
		return
	if event.keycode == KEY_SPACE:
		_toggle_play()
		get_viewport().set_input_as_handled()
	elif event.keycode == KEY_R:
		_restart()
		get_viewport().set_input_as_handled()
	elif event.keycode == KEY_F:
		if %Overview.get_global_rect().has_point(get_global_mouse_position()):
			%Overview.frame_all()
		else:
			frame_effect()
		get_viewport().set_input_as_handled()
	elif event.keycode == KEY_F2 and selected_emitter != null:
		_show_emitter_rename()
		get_viewport().set_input_as_handled()
	elif event.keycode == KEY_DELETE:
		if selected_module != null:
			_remove_module()
		elif selected_renderer != null:
			_remove_renderer(selected_emitter, selected_renderer)
		elif not selected_emitters.is_empty():
			remove_emitters()
		get_viewport().set_input_as_handled()
