extends SceneTree
## Run against a fresh Godot project containing the packaged Angara FX add-on.
## A windowed renderer also exercises embedded popup placement, including its footer.
## Pass an optional effect path after -- to inspect every imported module and renderer.
## Use --editor-scale=1.5 and --bridge after -- for a large-font integration pass.

const Workspace = preload("res://addons/angara_fx/editor/workspace.tscn")
const Studio = preload("res://addons/angara_fx/editor/niagara_theme.gd")
const Metadata = preload("res://addons/angara_fx/editor/module_metadata.gd")
const Details = preload("res://addons/angara_fx/editor/details_builder.gd")
const Entry = preload("res://addons/angara_fx/document/nb_input.gd")
const CurvePlot = preload("res://addons/angara_fx/editor/curve_plot.gd")
const SIZES := [Vector2i(1920, 1080), Vector2i(1440, 900), Vector2i(1366, 768)]
var editor
var checks := 0
var failures := PackedStringArray()
var state := ""

func _initialize() -> void:
	_run.call_deferred()

func _settle(frames := 6) -> void:
	for frame in frames:
		await process_frame

func _check(pass_condition: bool, message: String) -> void:
	checks += 1
	if not pass_condition:
		var failure := state + " " + message
		if failure not in failures:
			failures.append(failure)
			printerr("FAIL: ", failure)

func _ui(id: String) -> Control:
	return editor.get_node("%" + id)

func _contrast(a: Color, b: Color) -> float:
	var high := a.srgb_to_linear().get_luminance() + 0.05
	var low := b.srgb_to_linear().get_luminance() + 0.05
	return maxf(high, low) / minf(high, low)

func _check_layout(parent: Node) -> void:
	if parent is Window or parent is SubViewport:
		return
	if parent is Control and not parent.is_visible_in_tree():
		return
	var check_bounds := parent is BoxContainer or parent is GridContainer or parent is FlowContainer or parent is SplitContainer or parent is MarginContainer or parent is PanelContainer or parent is CenterContainer
	var siblings: Array[Control] = []
	for child in parent.get_children():
		if not child is Control or not child.is_visible_in_tree() or child.is_queued_for_deletion():
			continue
		if check_bounds:
			var rect: Rect2 = child.get_rect()
			var bounds := Rect2(Vector2.ZERO, parent.size).grow(1)
			_check(bounds.encloses(rect), "%s escapes %s. %s in %s" % [child.name, parent.get_path(), rect, bounds])
			for sibling in siblings:
				_check(not rect.intersects(sibling.get_rect()), "%s overlaps %s in %s" % [child.name, sibling.name, parent.name])
			siblings.append(child)
		if child is Button or child is Label:
			_check(child.tooltip_text.is_empty(), "Unexpected stock tooltip on " + str(child.name))
			if not child.text.is_empty() and child.clip_text:
				var width: float = child.get_theme_font("font").get_string_size(child.text, HORIZONTAL_ALIGNMENT_LEFT, -1, child.get_theme_font_size("font_size")).x
				_check(width <= child.size.x + 1.0, "Clipped label " + str(child.text))
		_check_layout(child)

func _bounds(name: String) -> void:
	state = "%s %s" % [name, root.size]
	_check(editor.size.x <= root.size.x and editor.size.y <= root.size.y, "workspace exceeds root " + str(editor.size))
	_check_layout(editor)
	var cards := _ui("EmitterCards").get_children()
	var seen := 0
	var graph := _ui("Overview")
	if graph.is_visible_in_tree():
		for i in cards.size():
			for j in range(i):
				_check(not cards[i].get_rect().intersects(cards[j].get_rect()), "two emitter cards overlap")
			if graph.get_global_rect().grow(1).encloses(cards[i].get_global_rect()):
				seen += 1
			_check(not cards[i].body.get_h_scroll_bar().visible, "horizontal stack scrollbar")
			var selected: Control = cards[i]._selected
			if is_instance_valid(selected) and selected.is_visible_in_tree():
				var view: Rect2 = cards[i].body.get_global_rect()
				var row: Rect2 = selected.get_global_rect()
				_check(view.grow(1).encloses(row), "selected stack row offscreen %s in %s" % [row, view])
		if not cards.is_empty():
			_check(seen >= 1, "no complete card in view")
	if _ui("DetailsScroll").is_visible_in_tree():
		_check(_ui("Details").size.x <= _ui("DetailsScroll").size.x + 1.0, "inspector contents overflow")
	if _ui("PreviewPanel").is_visible_in_tree():
		var area := _ui("PreviewPanel").get_global_rect().grow(1)
		for name_in_preview in ["PreviewToolbar", "PreviewHudTopLeft", "CycleBackground"]:
			_check(area.encloses(_ui(name_in_preview).get_global_rect()), "preview overlay escapes viewport " + name_in_preview)
		_check(not _ui("PreviewHudTopLeft").get_global_rect().intersects(_ui("CycleBackground").get_global_rect()), "preview status overlaps background menu")

func _curve_checks() -> void:
	var plot := CurvePlot.new()
	root.add_child(plot)
	plot.size = Vector2(370, 180)
	var curve := {"kind": "curve", "keys": [
		{"time": 0.0, "value": 0.0, "interp": "Cubic", "leave": 12.0},
		{"time": 1.0, "value": 0.0, "interp": "Constant", "arrive": -12.0},
		{"time": 2.0, "value": -1.0, "interp": "Linear"},
	]}
	plot.set_curve(curve)
	_check(plot._range.end.y > 3.0, "fitting crops a cubic extremum")
	var points := plot._curve_points(curve.keys, plot._chart_rect())
	_check(is_equal_approx(points[-1].x, points[-2].x) and points[-1].y != points[-2].y, "step curve has no vertical transition")
	var key := plot._to_screen(1.0, 0.0)
	_check(plot._from_screen(key).distance_to(Vector2(1, 0)) < 0.0001, "plot transforms do not round-trip")
	var hover := InputEventMouseMotion.new()
	hover.position = key
	plot._gui_input(hover)
	_check(plot._hover_key == 1 and plot.tooltip_text.is_empty(), "hover misses the key")
	plot.queue_free()

func _collection_checks() -> void:
	state = "Nested inspector"
	var field := Entry.new()
	field.input_name = "ProjectionMetadata"
	field.value = {"Inputs": range(31)}
	var section := VBoxContainer.new()
	section.size = Vector2(300, 580)
	root.add_child(section)
	Details.add_value_control(section, field, [], field.input_name, field.value, editor)
	var toggle := section.find_children("*", "Button", true, false)[0] as Button
	_check(toggle.text == "1 field" and section.find_children("*", "SpinBox", true, false).is_empty(), "eager metadata editors")
	toggle.button_pressed = true
	await _settle(2)
	var array_toggle: Button
	for button in section.find_children("*", "Button", true, false):
		if button.text == "31 items":
			array_toggle = button
	_check(array_toggle != null, "missing array disclosure")
	if array_toggle != null:
		array_toggle.button_pressed = true
		await _settle()
		_check_layout(section)
		_check(section.find_children("*", "SpinBox", true, false).size() == Details.COLLECTION_PAGE_SIZE, "initial page size")
		var next := section.find_child("NextPage", true, false)
		var previous := section.find_child("PreviousPage", true, false)
		_check(next != null and previous != null, "missing page controls")
		if next != null and previous != null:
			next.pressed.emit()
			next.pressed.emit()
			await _settle()
			var spins := section.find_children("*", "SpinBox", true, false)
			_check(spins.size() == 7 and spins[0].value == 24 and spins[6].value == 30 and next.disabled, "last page values")
			field.value.Inputs[12] = 102
			previous.pressed.emit()
			toggle.button_pressed = false
			toggle.button_pressed = true
			await _settle()
			spins = section.find_children("*", "SpinBox", true, false)
			_check(spins.size() == Details.COLLECTION_PAGE_SIZE and spins[0].value == 102, "stale or duplicated metadata after paging")
	section.queue_free()

func _check_checkerboard(require_particles: bool) -> void:
	if DisplayServer.get_name() == "headless":
		return
	state = "Checkerboard"
	_ui("Layout").select_panel(0)
	await _settle()
	editor._seek(0.6)
	await _settle()
	editor.frame_effect()
	editor._set_preview_background(2)
	await _settle()
	await RenderingServer.frame_post_draw
	var viewport: SubViewport = editor.get_node("%PreviewViewport")
	var area := Rect2i(_ui("PreviewContainer").get_global_rect())
	var rendered := viewport.get_texture().get_image()
	var visible := root.get_texture().get_image().get_region(area)
	_check(not viewport.transparent_bg, "zero-alpha additive effects require an opaque preview")
	_check(rendered.get_size() == visible.get_size(), "preview capture dimensions")
	var bright := 0
	var retained := 0
	var tiled := 0
	# Ignore the HUD. Compare the final screen with the viewport, including RGB-only effects.
	for y in range(52, mini(rendered.get_height(), visible.get_height()) - 52, 2):
		for x in range(0, mini(rendered.get_width(), visible.get_width()), 2):
			var pixel := rendered.get_pixel(x, y)
			if pixel.v > 0.65:
				bright += 1
				if visible.get_pixel(x, y).v > 0.6:
					retained += 1
			if x + 32 < visible.get_width() and pixel == visible.get_pixel(x + 32, y) and absf(pixel.v - visible.get_pixel(x + 16, y).v) > 0.04:
				tiled += 1
	_check(tiled > 0, "checkerboard missing from preview")
	_check(not require_particles or bright > 0, "no preset particles in the preview")
	_check(retained >= bright * 0.98, "lost additive pixels when compositing the editor")
	print("Checkerboard visible bright samples %d of %d" % [retained, bright])
	editor._set_preview_background(1)
	_ui("Layout").select_panel(1)
	await _settle()

func _docked_checks(first: Resource, stage: Resource, module: Resource) -> void:
	# Main-screen space left by the default Godot docks at a 125% editor scale.
	for dim in [Vector2i(1204, 921), Vector2i(724, 741), Vector2i(650, 609), Vector2i(1356, 609)]:
		root.size = dim
		_ui("Layout").select_panel(1)
		await _settle()
		editor._graph_module_selected(first, stage, module)
		await _settle()
		_bounds("Docked inspector")
		_check(_ui("Right").is_visible_in_tree(), "docked inspection is hidden")
		if dim.x >= 1204:
			_check(_ui("LeftColumn").visible and _ui("Center").visible, "wide dock hides the preview")
		_ui("Layout").select_panel(1)
		await _settle()
		_bounds("Docked overview")
		var card = editor._graph_owners[first]
		_check(is_instance_valid(card._selected) and card._selected.is_visible_in_tree(), "lost module on returning from inspector")
		_check(_ui("Toolbar").get_line_count() == 1, "docked toolbar wraps")
		_check(_ui("Transport").get_line_count() == 1, "docked transport wraps")
		if _ui("CompactSection").visible:
			var speed: OptionButton = _ui("PlaySpeed")
			var original := speed.selected
			speed.select(1)
			await _settle()
			_check(_ui("Transport").get_line_count() == 1, "fractional speed wraps transport")
			speed.select(original)
	root.size = SIZES.back()
	await _settle()

func _walk_effect(path: String) -> void:
	root.size = SIZES.back()
	editor._open_file(path)
	await _settle()
	_check(editor.document_path == path, "failed to open the requested effect")
	if editor.document_path != path:
		return
	await _check_checkerboard(false)
	_bounds("Imported system")
	var modules := 0
	var renderers := 0
	for emitter in editor.effect.emitters:
		editor._select_emitter(emitter)
		_ui("Overview").reveal(editor._graph_owners[emitter].get_meta("card_key"))
		await _settle()
		_bounds(emitter.display_name)
		for stage in emitter.stages:
			for operation in stage.operations:
				editor._graph_module_selected(emitter, stage, operation)
				await _settle(4)
				_bounds(emitter.display_name + " " + operation.module_name)
				_check(editor.selected_module == operation, "selected a different operation")
				modules += 1
		for renderer in emitter.renderers:
			editor._graph_renderer_selected(emitter, renderer)
			await _settle()
			_bounds(emitter.display_name + " " + renderer.renderer_type)
			_check(editor.selected_renderer == renderer, "selected a different renderer")
			if editor._details_category_wrappers.has("Advanced"):
				var wrapper: Control = editor._details_category_wrappers["Advanced"]
				var details: Control = wrapper.get_meta("section_body")
				_check(not details.visible and details.get_child_count() == 0, "built folded renderer metadata")
				wrapper.get_meta("section_btn").pressed.emit()
				await _settle()
				_check(details.visible and details.get_child_count() > 0, "missing advanced fields")
				_bounds(emitter.display_name + " advanced " + renderer.renderer_type)
				wrapper.get_meta("section_btn").pressed.emit()
			renderers += 1
	print("Inspected %d emitters, %d modules and %d renderers" % [editor.effect.emitters.size(), modules, renderers])

func _run() -> void:
	root.gui_embed_subwindows = true
	root.size = SIZES[0]
	editor = Workspace.instantiate()
	root.add_child(editor)
	editor.set_editor_mode(true)
	var args := OS.get_cmdline_user_args()
	var effect_path := ""
	for arg in args:
		if arg.begins_with("--editor-scale="):
			editor._editor_scale = float(arg.get_slice("=", 1))
			editor._apply_niagara_theme()
			editor._scale_control_tree(editor)
		elif arg != "--bridge":
			effect_path = arg
	if "--bridge" in args:
		editor.add_workspace_extension(load("res://addons/niagara_importer/workspace_import.tscn").instantiate())
	print("Workspace scale %s, bridge %s" % [editor._editor_scale, "--bridge" in args])
	editor.get_node("%RecoveryTimer").wait_time = 3600
	state = "Theme"
	_check(_contrast(Studio.TEXT_PRIMARY, Studio.BG_INPUT) >= 4.5, "field contrast")
	_check(_contrast(Studio.TEXT_MUTED, Studio.BG_PANEL) >= 4.5, "metadata contrast")
	_check(_contrast(Studio.ON_PRIMARY, Studio.PRIMARY) >= 4.5, "primary button contrast")
	_check(Studio.BG_CANVAS.get_luminance() < Studio.BG_PANEL.get_luminance() and Studio.BG_PANEL.get_luminance() < Studio.BG_INPUT.get_luminance(), "surface hierarchy")
	_check(Metadata.human_input_name("GenerateUVUsingImportanceSampling") == "Generate UV Using Importance Sampling", "UV name spacing")
	_check(Metadata.human_input_name("ApplySampledRGBAtoParticleColor") == "Apply Sampled RGBA to Particle Color", "RGBA name spacing")
	_curve_checks()
	for dim in SIZES:
		root.size = dim
		await _settle()
		_bounds("Welcome")
		_check(_ui("Welcome").visible and not _ui("MainSplit").visible, "welcome requires a fresh project")
		_check(_ui("Welcome").find_child("Import", true, false).visible == ("--bridge" in args), "bridge action visibility")
	_ui("Welcome").find_child("Create", true, false).pressed.emit()
	await _settle()
	_check(editor.effect != null and _ui("MainSplit").visible, "welcome creation")
	editor._add_preset_emitter("sprite_fountain")
	editor._add_preset_emitter("sprite_burst")
	editor._add_preset_emitter("sprite_burst")
	editor.effect.emitters[2].display_name = "LongEmitterName_ForAComplexImportedNiagaraSystem_WithAnUnbrokenIdentifier_0123456789"
	editor._refresh_all()
	await _settle()
	var first: Resource = editor.effect.emitters[0]
	var stage: Resource = first.get_stage("ParticleSpawn")
	var module: Resource = stage.operations[0]
	editor._graph_module_selected(first, stage, module)
	for dim in SIZES:
		root.size = dim
		await _settle()
		_bounds("Module")
		_check(editor.selected_module == module and not _ui("Details").find_children("*", "SpinBox", true, false).is_empty(), "selected module has no numeric inputs")
		_check(not _ui("Details").find_children("*", "ColorPickerButton", true, false).is_empty(), "color input missing")
		var number := _ui("Details").find_child("Number", true, false) as SpinBox
		_check(number != null and number.get_line_edit().get_theme_font_size("font_size") >= Studio.CAPTION * editor._editor_scale, "numeric input ignores editor scale")
		_check(_ui("Overview").get_global_rect().grow(1).encloses(editor._graph_owners[first].get_global_rect()), "selected card is offscreen")
		_check(not editor._details_category_wrappers["Source info"].get_meta("section_body").visible, "source metadata should start closed")

	var last: Resource = editor.effect.emitters.back()
	root.size = SIZES.front()
	await _settle()
	editor._graph_renderer_selected(last, last.renderers[0])
	for dim in SIZES + [Vector2i(1152, 648)]:
		root.size = dim
		await _settle()
		_bounds("Selected renderer")
		_check(_ui("Overview").get_global_rect().grow(1).encloses(editor._graph_owners[last].get_global_rect()), "resize lost the selected renderer card")
		var tracks = _ui("Emitter Tracks").get_node("Scroll/Timeline")
		_check(tracks._tops[-1] <= tracks._ruler_top() + tracks.get_parent().size.y + 1.0, "resize lost the selected track")
		_check(tracks._tops[-2] >= tracks._ruler_top() + tracks.RULER_HEIGHT - 1.0, "ruler covers selected track")
	root.size = SIZES.back()
	await _settle()
	editor._graph_module_selected(first, stage, module)
	await _settle()
	var card = editor._graph_owners[first]
	var fold = card.header.get_node("CollapseCard")
	fold.pressed.emit()
	await _settle()
	_check(not card.body.visible, "card did not collapse")
	fold.pressed.emit()
	await _settle()
	_check(card.body.visible, "card did not reopen")
	var version: int = editor.history.get_version()
	card.header.get_node("VisibleInPreview").pressed.emit()
	_check(first in editor._hidden_emitters and first.enabled, "preview hide changed emitter authoring")
	card.header.get_node("VisibleInPreview").pressed.emit()
	card.quick.get_node("IsolateBtn").pressed.emit()
	_check(first in editor._isolated_emitters and editor.history.get_version() == version, "solo or hide changed history")
	card.quick.get_node("IsolateBtn").pressed.emit()
	card.quick.get_node("Enabled").button_pressed = true
	await _settle()
	_check(not first.enabled and editor.history.has_undo(), "mute should be undoable")
	_ui("UndoEdit").pressed.emit()
	await _settle()
	_check(first.enabled, "mute undo")
	_ui("RedoEdit").pressed.emit()
	await _settle()
	_check(not first.enabled, "mute redo")
	_ui("UndoEdit").pressed.emit()
	await _settle()
	_ui("CardNext").pressed.emit()
	await _settle()
	_bounds("Next card")
	_ui("Overview").auto_arrange()
	_ui("FrameOverview").pressed.emit()
	for dim in SIZES:
		root.size = dim
		await _settle()
		for c in _ui("EmitterCards").get_children():
			_check(_ui("Overview").get_global_rect().grow(1).encloses(c.get_global_rect()), "fit crops a card")
	_ui("OverviewZoom").pressed.emit()
	_ui("StackSearch").text = "initialize particle"
	_ui("StackSearch").text_changed.emit(_ui("StackSearch").text)
	await _settle()
	_check(editor._graph_module_rows.size() == 3, "module search")
	_ui("StackSearch").text = ""
	_ui("StackSearch").text_changed.emit("")
	editor._graph_module_selected(first, stage, module)
	_ui("DetailsSearch").text = "lifetime"
	_ui("DetailsSearch").text_changed.emit("lifetime")
	await _settle()
	_check(editor._current_details_categories == ["Lifetime"], "property filter")
	_ui("DetailsSearch").text = ""
	_ui("DetailsSearch").text_changed.emit("")
	_ui("ToggleAllSections").pressed.emit()
	_check(not editor._any_section_open(), "collapse all")
	_ui("ToggleAllSections").pressed.emit()
	_check(editor._any_section_open(), "expand all")

	state = "Playback"
	_ui("ToolbarRestart").pressed.emit()
	_ui("Step").pressed.emit()
	_check(editor.preview_time > 0.0 and not editor.is_playing, "step forward")
	_ui("StepBack").pressed.emit()
	_check(is_zero_approx(editor.preview_time), "step back")
	_ui("ToolbarPlay").pressed.emit()
	_check(editor.is_playing, "play")
	_ui("PlayPause").pressed.emit()
	_check(not editor.is_playing, "pause")
	for mode in [0, 2, 1]:
		editor._set_preview_background(mode)
		_check(editor._checkerboard.visible == (mode == 2) and editor.get_node("%Ground").visible == (mode == 1), "background switch")
	await _check_checkerboard(true)
	var timeline = _ui("Emitter Tracks").get_node("Scroll/Timeline")
	var authored: float = first.get_stage("EmitterUpdate").operations[0].get_input("LoopDuration")
	_check(is_equal_approx(timeline._first_cycle_handle_x(0), timeline.time_to_x(authored)), "duration grip differs from loop input")
	for span in [0.1, 5.0, 60.0]:
		timeline.set_range(span)
		_check(is_equal_approx(timeline.x_to_time(timeline.time_to_x(span * 0.42)), span * 0.42), "ruler conversion")
	timeline.set_range(5.0)
	var click := InputEventMouseButton.new()
	click.button_index = MOUSE_BUTTON_LEFT
	click.pressed = true
	click.position = Vector2(timeline.time_to_x(0.5), timeline._ruler_top() + 10.0)
	timeline._gui_input(click)
	click.pressed = false
	timeline._gui_input(click)
	_check(absf(editor.preview_time - 0.5) < 0.02, "ruler seek")
	var curves: Array = editor._collect_effect_curves()
	_check(not curves.is_empty(), "expected curves in fountain")
	if not curves.is_empty():
		editor._open_curve_in_tab(curves[0].entry, curves[0].path, curves[0].label)
		await _settle()
		_bounds("Curves")
		_check(_ui("CurveList").get_child(0).button_pressed, "selected channel highlight")
	_ui("BottomSplit").current_tab = 2
	await _settle()
	_bounds("Log")
	_ui("BottomSplit").current_tab = 0
	if DisplayServer.get_name() != "headless":
		var picker = editor.open_mesh_picker(_ui("DetailsSearch"), "static_mesh", "", func(_path): pass)
		await _settle()
		_check(Rect2i(Vector2i.ZERO, root.size).encloses(Rect2i(picker.position, picker.size)), "mesh picker leaves window")
		_check(Rect2(Vector2.ZERO, Vector2(picker.size)).encloses(picker.get_node("Content").get_rect()), "mesh picker footer clipped")
		picker.hide()
	var compact_sizes := [Vector2i(1050, 680), Vector2i(840, 620), Vector2i(640, 560)]
	if editor._editor_scale > 1.0:
		compact_sizes = [Vector2i(1512, 926), Vector2i(1280, 720), Vector2i(1152, 648)]
	for dim in compact_sizes:
		root.size = dim
		await _settle()
		_bounds("Compact")
		if _ui("CompactSection").is_visible_in_tree():
			_check(not _ui("BottomSplit").tabs_visible, "duplicated compact tabs")
			for index in [1, 2, 0]:
				_ui("CompactSection").item_selected.emit(index)
				await _settle()
				_check(_ui("BottomSplit").current_tab == index and _ui("CompactSection").selected == index, "compact tab selection")
				_bounds("Compact tab %d" % index)
		if dim.x < 1030 * editor._editor_scale:
			for index in 3:
				_ui("Layout").select_panel(index)
				await _settle()
				_check(_ui(["LeftColumn", "Center", "Right"][index]).is_visible_in_tree(), "panel switch")
				_bounds("Compact panel %d" % index)
	if is_equal_approx(editor._editor_scale, 1.25):
		await _docked_checks(first, stage, module)
	await _collection_checks()
	if not effect_path.is_empty():
		await _walk_effect(effect_path)
	editor.set_editor_mode(false)
	editor.queue_free()
	await _settle(2)
	print("%s editor_workspace_ui checks=%d failures=%d" % ["PASS" if failures.is_empty() else "FAIL", checks, failures.size()])
	quit(0 if failures.is_empty() else 1)
