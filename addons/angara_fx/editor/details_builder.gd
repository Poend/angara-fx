@tool
extends RefCounted
## Builds the shared inspector and user-parameter fields, including nested inputs and pin menus.

const NiagaraTheme = preload("res://addons/angara_fx/editor/niagara_theme.gd")
const Metadata = preload("res://addons/angara_fx/editor/module_metadata.gd")
const Registry = preload("res://addons/angara_fx/modules/module_registry.gd")
const AssetField = preload("res://addons/angara_fx/editor/asset_field.gd")
const CurvePlot = preload("res://addons/angara_fx/editor/curve_plot.tscn")
const COLLECTION_PAGE_SIZE := 12

static func build_section_header(parent: Node, title: String, expanded: bool, on_toggle: Callable, item_count: int = -1) -> VBoxContainer:
	var wrapper := VBoxContainer.new()
	wrapper.add_theme_constant_override("separation", 4)
	parent.add_child(wrapper)

	var header_panel := PanelContainer.new()
	header_panel.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.BG_HEADER, 5, 0, Color.TRANSPARENT, 8, 4))
	wrapper.add_child(header_panel)

	var header_row := HBoxContainer.new()
	header_row.add_theme_constant_override("separation", 4)
	header_panel.add_child(header_row)

	var btn := Button.new()
	btn.flat = true
	btn.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	btn.alignment = HORIZONTAL_ALIGNMENT_LEFT
	btn.text = title
	btn.icon = NiagaraTheme.icon("chevron_down" if expanded else "chevron_right", NiagaraTheme.TEXT_SECONDARY, 12)
	btn.add_theme_color_override("font_color", NiagaraTheme.TEXT_PRIMARY)
	btn.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	NiagaraTheme.heading(btn, NiagaraTheme.BODY)
	NiagaraTheme.apply_ghost_button(btn, Color(1, 1, 1, 0.05), 2.0, 1.0)
	header_row.add_child(btn)

	if item_count >= 0:
		var cnt := Label.new()
		cnt.text = str(item_count)
		cnt.add_theme_color_override("font_color", NiagaraTheme.TEXT_MUTED)
		NiagaraTheme.numeric(cnt, NiagaraTheme.CAPTION)
		header_row.add_child(cnt)

	var body := VBoxContainer.new()
	body.visible = expanded
	body.add_theme_constant_override("separation", 4)
	wrapper.add_child(body)
	wrapper.set_meta("section_body", body)
	wrapper.set_meta("section_btn", btn)
	body.set_meta("section_wrapper", wrapper)

	btn.pressed.connect(func():
		body.visible = not body.visible
		btn.icon = NiagaraTheme.icon("chevron_down" if body.visible else "chevron_right", NiagaraTheme.TEXT_SECONDARY, 12)
		if on_toggle.is_valid():
			on_toggle.call(body.visible)
	)
	return body


# Imported renderer metadata can contain an entire material expression graph.
# Allocate editors only for the visible level, once per inspector selection.
static func build_on_show(body: Control, populate: Callable) -> void:
	if body.is_visible_in_tree():
		populate.call()
		return
	body.visibility_changed.connect(func():
		if body.is_visible_in_tree() and not body.has_meta("populated"):
			body.set_meta("populated", true)
			populate.call()
	)

static func _collection(body: VBoxContainer, count: int, add_item: Callable) -> void:
	if count <= COLLECTION_PAGE_SIZE:
		for i in count:
			add_item.call(body, i)
		return
	var navigation := HBoxContainer.new()
	body.add_child(navigation)
	var previous := Button.new()
	previous.name = "PreviousPage"
	previous.icon = NiagaraTheme.icon("chevron_left")
	previous.accessibility_name = "Previous group of properties"
	navigation.add_child(previous)
	var summary := Label.new()
	summary.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	summary.horizontal_alignment = HORIZONTAL_ALIGNMENT_CENTER
	summary.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	NiagaraTheme.numeric(summary, NiagaraTheme.CAPTION)
	navigation.add_child(summary)
	var next := Button.new()
	next.name = "NextPage"
	next.icon = NiagaraTheme.icon("chevron_right")
	next.accessibility_name = "Next group of properties"
	navigation.add_child(next)
	var rows := VBoxContainer.new()
	rows.add_theme_constant_override("separation", 4)
	body.add_child(rows)
	var show_page := func(start: int):
		for row in rows.get_children():
			rows.remove_child(row)
			row.queue_free()
		rows.set_meta("first_index", start)
		var end := mini(start + COLLECTION_PAGE_SIZE, count)
		previous.disabled = start == 0
		next.disabled = end >= count
		summary.text = "%d–%d of %d" % [start + 1, end, count]
		for i in range(start, end):
			add_item.call(rows, i)
	previous.pressed.connect(func(): show_page.call(int(rows.get_meta("first_index")) - COLLECTION_PAGE_SIZE))
	next.pressed.connect(func(): show_page.call(int(rows.get_meta("first_index")) + COLLECTION_PAGE_SIZE))
	show_page.call(0)

static func _make_label_cell(label_text: String, raw_name: String, pin_type: String) -> HBoxContainer:
	var box := HBoxContainer.new()
	box.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	box.size_flags_stretch_ratio = 0.41
	var label := Label.new()
	label.text = label_text if not label_text.strip_edges().is_empty() else "Value"
	label.accessibility_name = "%s (%s)" % [raw_name, pin_type]
	label.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	label.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	label.add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY)
	label.add_theme_font_size_override("font_size", NiagaraTheme.BODY)
	box.add_child(label)
	return box

static func _argument_name(call_name: String, args: Array, index: int) -> String:
	var label := str(args[index].get("name", "")).strip_edges()
	if not label.is_empty():
		return label
	if call_name.to_lower() == "box" and args.size() == 6:
		return ["Minimum X", "Minimum Y", "Minimum Z", "Maximum X", "Maximum Y", "Maximum Z"][index]
	return "Value %d" % (index + 1)

static func _expand_data(right: HBoxContainer, body: Control, name: String, expanded: bool) -> void:
	var button := Button.new()
	button.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	button.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	button.text = name
	button.alignment = HORIZONTAL_ALIGNMENT_LEFT
	button.toggle_mode = true
	var update := func(on: bool):
		body.visible = on
		button.icon = NiagaraTheme.icon("chevron_down" if on else "chevron_right", NiagaraTheme.TEXT_SECONDARY, 14)
	button.toggled.connect(update)
	button.set_pressed_no_signal(expanded)
	update.call(expanded)
	right.add_child(button)

static func _entry_occurrence(module: Resource, entry: Resource) -> int:
	if module == null or entry == null:
		return 0
	var occ := 0
	for other in module.inputs:
		if other == entry:
			break
		if other.input_name == entry.input_name:
			occ += 1
	return occ

static func _value_at(root_val: Variant, path: Array) -> Variant:
	var cur: Variant = root_val
	for k in path:
		if cur is Dictionary and cur.has(k):
			cur = cur[k]
		elif cur is Array and k is int and k >= 0 and k < cur.size():
			cur = cur[k]
		else:
			return null
	return cur

static func _color_label(color: Color) -> String:
	return "R %.2f   G %.2f   B %.2f   A %.2f" % [color.r, color.g, color.b, color.a]

static func _color_from_variant(v: Variant) -> Color:
	if v is Color:
		return v
	if v is Array and v.size() >= 3:
		var a: float = float(v[3]) if v.size() >= 4 else 1.0
		return Color(float(v[0]), float(v[1]), float(v[2]), a)
	return Color.WHITE

static func _variant_from_color(original: Variant, c: Color) -> Variant:
	if original is Array:
		return [c.r, c.g, c.b, c.a]
	return c

static func _sanitize_int_text(raw: String, allow_negative: bool) -> String:
	var out := ""
	for i in range(raw.length()):
		var ch := raw[i]
		if ch >= "0" and ch <= "9":
			out += ch
		elif ch == "-" and allow_negative and out.is_empty():
			out += ch
		elif ch == "." or ch == ",":
			break
	return out

static func _create_number_spin(val: Variant, is_int: bool, on_change: Callable, non_negative: bool = false) -> SpinBox:
	var spin := SpinBox.new()
	NiagaraTheme.numeric(spin)
	spin.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	spin.max_value = 1000000000.0
	spin.allow_greater = true
	if is_int:
		spin.min_value = 0.0 if non_negative else -1000000000.0
		spin.allow_lesser = not non_negative
		spin.step = 1.0
		spin.rounded = true
		spin.update_on_text_changed = false
		var init_i: int = int(round(float(val)))
		if non_negative and init_i < 0:
			init_i = 0
		spin.set_value_no_signal(init_i)
		var le := spin.get_line_edit()
		if le != null:
			le.text = str(init_i)
			le.text_changed.connect(func(new_text: String):
				var cleaned := _sanitize_int_text(new_text, not non_negative)
				if cleaned != new_text:
					var caret := le.caret_column
					le.text = cleaned
					le.caret_column = mini(caret, cleaned.length())
			)
		spin.value_changed.connect(func(n: float):
			var snapped_i: int = int(round(n))
			if non_negative and snapped_i < 0:
				snapped_i = 0
			if not is_equal_approx(spin.value, float(snapped_i)):
				spin.set_value_no_signal(snapped_i)
			if le != null and le.text != str(snapped_i):
				le.text = str(snapped_i)
			on_change.call(snapped_i)
		)
	else:
		spin.min_value = -1000000000.0
		spin.allow_lesser = true
		spin.step = 0.01
		spin.rounded = false
		spin.update_on_text_changed = false
		spin.set_value_no_signal(float(val))
		spin.value_changed.connect(func(n: float): on_change.call(n))
	return spin

static func _create_vector_strip(
	entry: Resource,
	path: Array,
	val: Variant,
	vtype: String,
	workspace: Control
) -> GridContainer:
	var strip := GridContainer.new()
	strip.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	strip.add_theme_constant_override("h_separation", 4)
	strip.add_theme_constant_override("v_separation", 4)
	var axes: Array = [["X", NiagaraTheme.AXIS_X], ["Y", NiagaraTheme.AXIS_Y], ["Z", NiagaraTheme.AXIS_Z], ["W", NiagaraTheme.AXIS_W]]
	var count := 2 if vtype == "vec2" else (3 if vtype == "vec3" else 4)
	var layout := func():
		var columns := 2 if count == 4 else count
		var axis_width := 94.0 * maxf(1.0, strip.get_theme_default_base_scale())
		if strip.size.x < columns * axis_width:
			columns = maxi(1, floori(strip.size.x / axis_width))
		strip.columns = 2 * columns
	strip.columns = 2
	strip.resized.connect(layout)
	for axis in range(count):
		var tag := Label.new()
		tag.text = axes[axis][0]
		tag.add_theme_color_override("font_color", axes[axis][1])
		NiagaraTheme.numeric(tag, NiagaraTheme.CAPTION)
		strip.add_child(tag)

		var spin := SpinBox.new()
		spin.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		NiagaraTheme.numeric(spin)
		spin.accessibility_name = "%s %s" % [entry.input_name, tag.text]
		spin.custom_minimum_size = Vector2(56, 0)
		spin.min_value = -1000000.0
		spin.max_value = 1000000.0
		spin.allow_greater = true
		spin.allow_lesser = true
		spin.step = 0.01
		spin.update_on_text_changed = false
		spin.set_value_no_signal(float(val[axis]))
		strip.add_child(spin)

		spin.value_changed.connect(func(number: float):
			var current := _value_at(entry.value, path)
			if current == null:
				return
			if current is Array:
				var copy: Array = current.duplicate()
				copy[axis] = number
				workspace._edit_value(entry, path, copy)
			elif current is Vector2 or current is Vector3 or current is Vector4:
				var vec = current
				vec[axis] = number
				workspace._edit_value(entry, path, vec)
		)
	return strip

static func _add_pin_mode_button(
	parent: HBoxContainer,
	workspace: Control,
	module: Resource,
	entry: Resource,
	path: Array,
	value: Variant,
	vtype: String,
	stage_name: String,
	occurrence: int
) -> void:
	var pin_type := ""
	if module != null and path.is_empty():
		pin_type = Registry.live_input_type(module, entry)
	if pin_type.is_empty():
		pin_type = vtype
	if pin_type in ["reference", "call"] and value is Dictionary:
		var nm := str(value.get("name", ""))
		if nm.contains("Vector") and not nm.contains("2D"):
			pin_type = "vec3"
		elif nm.contains("Vector2D"):
			pin_type = "vec2"
		elif nm.contains("Color"):
			pin_type = "color"
		elif nm.contains("Int"):
			pin_type = "int"
		else:
			pin_type = "float"

	var mod_name: String = module.module_name if module != null else ""
	var def_info := Metadata.module_default_value(mod_name, entry.input_name, occurrence) if (module != null and path.is_empty()) else {"found": false}
	var is_live := (module != null and path.is_empty() and not Registry.live_input_type(module, entry).is_empty())
	var dyn_presets: Array[Dictionary] = []
	var attr_refs: Array[String] = []
	if is_live or not path.is_empty():
		dyn_presets = Metadata.dynamic_input_presets(pin_type, stage_name, entry.input_name)
		attr_refs = Metadata.attribute_references(pin_type, stage_name)

	var user_choices: PackedStringArray = []
	if (is_live or not path.is_empty()) and workspace.effect != null:
		for decl: Resource in workspace.effect.user_parameters:
			var t := NBNativeAttributeValues.type_name(decl.target_type)
			if NBNativeAttributeValues.compatible(pin_type, t) or (pin_type == "float" and t == "int"):
				user_choices.append("User." + decl.input_name.trim_prefix("User."))

	if not is_live and dyn_presets.is_empty() and attr_refs.is_empty() and not def_info.found and not (value is Dictionary):
		return

	var btn := MenuButton.new()
	btn.flat = true
	btn.text = ""
	btn.icon = NiagaraTheme.icon("chevron_down", NiagaraTheme.TEXT_SECONDARY, 12)
	btn.accessibility_name = "Change input mode, bind parameter, or reset to default"
	btn.custom_minimum_size = Vector2(24, 24)
	btn.size_flags_vertical = Control.SIZE_SHRINK_CENTER
	NiagaraTheme.apply_ghost_button(btn, NiagaraTheme.BG_HOVER, 4, 4)
	parent.add_child(btn)

	var popup := btn.get_popup()
	popup.about_to_popup.connect(func():
		popup.clear()
		if value is Dictionary:
			popup.add_item("Switch to Local Value", 1)
		if is_live or not user_choices.is_empty():
			popup.add_separator("User Parameters")
			for idx in range(user_choices.size()):
				popup.add_icon_item(NiagaraTheme.icon("link", NiagaraTheme.PIN_COLORS["reference"], 14), user_choices[idx], 100 + idx)
			if is_live:
				popup.add_icon_item(NiagaraTheme.icon("plus", NiagaraTheme.CAT_SYSTEM, 14), "Create User Parameter…", 90)
		if not dyn_presets.is_empty():
			popup.add_separator("Dynamic Inputs")
			for idx in range(dyn_presets.size()):
				popup.add_icon_item(NiagaraTheme.icon("dynamic", NiagaraTheme.PIN_COLORS["call"], 14), dyn_presets[idx].label, 200 + idx)
		if not attr_refs.is_empty():
			popup.add_separator("Attributes")
			for idx in range(attr_refs.size()):
				popup.add_icon_item(NiagaraTheme.icon("link", NiagaraTheme.PIN_COLORS["enum"], 14), attr_refs[idx], 300 + idx)
		if def_info.found:
			popup.add_separator()
			popup.add_icon_item(NiagaraTheme.icon("reset", NiagaraTheme.TEXT_SECONDARY, 14), "Reset to Default", 2)
	)

	popup.id_pressed.connect(func(id: int):
		if id == 1:
			var fallback: Variant = NBNativeAttributeValues.zero(pin_type) if not pin_type.is_empty() else 0.0
			if fallback is Vector3:
				fallback = [fallback.x, fallback.y, fallback.z]
			elif fallback is Vector2:
				fallback = [fallback.x, fallback.y]
			elif fallback is Vector4:
				fallback = [fallback.x, fallback.y, fallback.z, fallback.w]
			elif fallback is Color:
				fallback = [fallback.r, fallback.g, fallback.b, fallback.a]
			if value is Dictionary and value.get("kind") == "reference":
				var cur_ref := str(value.get("name", ""))
				var prev := NBNativeUserParameters.declaration(workspace.effect, cur_ref)
				fallback = value.get("local_value", prev.value if prev != null and prev.has_default else fallback)
				var has_loc_def: bool = value.get("local_has_default", true)
				if path.is_empty():
					workspace._edit_properties(entry, {"value": fallback, "has_default": has_loc_def}, "Unlink " + entry.input_name)
					return
			elif def_info.found:
				fallback = def_info.value
			if path.is_empty():
				workspace._edit_property(entry, "value", fallback, "Switch to constant " + entry.input_name)
			else:
				workspace._edit_value_and_rebuild(entry, path, fallback)
		elif id == 2 and def_info.found:
			workspace._edit_properties(entry, {"value": def_info.value, "has_default": true}, "Reset " + entry.input_name)
		elif id == 90:
			workspace._prompt_user_param_for_input(entry, pin_type)
		elif id >= 100 and id < 200:
			var chosen: String = user_choices[id - 100]
			if path.is_empty():
				var raw_val: Variant = entry.value
				var has_loc: bool = entry.has_default
				var fallback_val: Variant = raw_val
				if raw_val is Dictionary and raw_val.get("kind") == "reference":
					has_loc = raw_val.get("local_has_default", true)
					fallback_val = raw_val.get("local_value", NBNativeAttributeValues.zero(pin_type))
				var next := {"kind": "reference", "name": chosen, "local_value": fallback_val}
				if not has_loc:
					next["local_has_default"] = false
				workspace._edit_properties(entry, {"value": next, "has_default": true}, "Bind " + entry.input_name)
			else:
				var fallback_nested: Variant = value
				if value is Dictionary and value.get("kind") == "reference":
					fallback_nested = value.get("local_value", 0.0)
				workspace._edit_value_and_rebuild(entry, path, {"kind": "reference", "name": chosen, "local_value": fallback_nested})
		elif id >= 200 and id < 300:
			var preset: Dictionary = dyn_presets[id - 200].value.duplicate(true)
			if path.is_empty():
				workspace._edit_properties(entry, {"value": preset, "has_default": true}, "Set dynamic input for " + entry.input_name)
			else:
				workspace._edit_value_and_rebuild(entry, path, preset)
		elif id >= 300 and id < 400:
			var ref_name: String = attr_refs[id - 300]
			var ref_dict := {"kind": "reference", "name": ref_name}
			if path.is_empty():
				workspace._edit_properties(entry, {"value": ref_dict, "has_default": true}, "Bind " + entry.input_name)
			else:
				workspace._edit_value_and_rebuild(entry, path, ref_dict)
	)

static func add_value_control(
	parent: Node,
	entry: Resource,
	path: Array,
	label: String,
	value: Variant,
	workspace: Control,
	depth: int = 0,
	module: Resource = null,
	stage_name: String = ""
) -> void:
	var mod_name: String = module.module_name if module != null else ""
	var occ := _entry_occurrence(module, entry) if (module != null and path.is_empty()) else 0
	var vtype := Metadata.infer_value_type(mod_name, label, value, entry.target_type if path.is_empty() else "")

	var row_panel := PanelContainer.new()
	var row_bg := NiagaraTheme.BG_PANEL if depth == 0 else NiagaraTheme.BG_RECESSED
	row_panel.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(row_bg, 4, 0, Color.TRANSPARENT, 6 if depth == 0 else 3, 2))
	parent.add_child(row_panel)

	if path.is_empty() and workspace.effect != null and entry in workspace.effect.user_parameters:
		row_panel.set_meta("parameter_default", entry)

	var vbox := VBoxContainer.new()
	vbox.add_theme_constant_override("separation", 5)
	row_panel.add_child(vbox)

	var top := HBoxContainer.new()
	top.add_theme_constant_override("separation", 6)
	vbox.add_child(top)

	var display_name := label.trim_prefix("User.") if label.begins_with("User.") else (label if label.begins_with("[") else Metadata.human_input_name(label))
	var pin_display_type := vtype
	if vtype == "reference" and value is Dictionary:
		var ref_nm := str(value.get("name", ""))
		if Metadata.is_integer_param(mod_name, label, "") or Metadata.is_integer_param(mod_name, ref_nm, ""):
			pin_display_type = "int"
	top.add_child(_make_label_cell(display_name, label, pin_display_type))

	var right := HBoxContainer.new()
	right.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	right.size_flags_stretch_ratio = 0.59
	right.add_theme_constant_override("separation", 4)
	top.add_child(right)

	var children_box := VBoxContainer.new()
	children_box.add_theme_constant_override("separation", 4)
	children_box.visible = false
	vbox.add_child(children_box)

	if path.is_empty() and not entry.has_default:
		var none_lbl := Label.new()
		none_lbl.text = "No authored default"
		none_lbl.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		none_lbl.add_theme_color_override("font_color", NiagaraTheme.TEXT_MUTED)
		none_lbl.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
		none_lbl.add_theme_font_size_override("font_size", NiagaraTheme.CAPTION)
		right.add_child(none_lbl)
		_add_pin_mode_button(right, workspace, module, entry, path, value, vtype, stage_name, occ)
		return

	if vtype == "bool":
		var cb := CheckBox.new()
		cb.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		cb.button_pressed = bool(value)
		cb.text = "Enabled" if bool(value) else "Disabled"
		cb.toggled.connect(func(v: bool):
			cb.text = "Enabled" if v else "Disabled"
			workspace._edit_value(entry, path, v)
			# Visibility of dependent pins may depend on boolean switches.
			if module != null:
				workspace.call_deferred("_build_details")
		)
		right.add_child(cb)
		row_panel.set_meta("bool_widget", cb)
	elif vtype in ["int", "float"]:
		var is_int := (vtype == "int")
		var non_neg := is_int and Metadata.is_non_negative_int_param(label)
		var spin := _create_number_spin(value, is_int, func(v): workspace._edit_value(entry, path, v), non_neg)
		spin.name = "Number"
		spin.accessibility_name = display_name + (" (integer)" if is_int else "")
		right.add_child(spin)
		row_panel.set_meta("value_widget", spin)
	elif vtype == "enum":
		var opts := Metadata.enum_options(mod_name, label, value)
		var ob := OptionButton.new()
		ob.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		ob.fit_to_longest_item = false
		ob.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
		# Reflow the property after the dropdown wraps in a newly visible inspector.
		ob.resized.connect(top.update_minimum_size)
		ob.resized.connect(row_panel.queue_sort, CONNECT_DEFERRED)
		var selected_idx := 0
		for i in range(opts.size()):
			ob.add_item(opts[i].label)
			ob.set_item_metadata(i, opts[i].value)
			if opts[i].value == str(value):
				selected_idx = i
		ob.select(selected_idx)
		ob.item_selected.connect(func(idx: int):
			var canonical := str(ob.get_item_metadata(idx))
			workspace._edit_value(entry, path, canonical)
			if module != null:
				workspace.call_deferred("_build_details")
		)
		right.add_child(ob)
	elif vtype in ["static_mesh", "skeletal_mesh"]:
		var cur_path := Metadata.extract_mesh_path(value)
		var btn := Button.new()
		btn.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		btn.alignment = HORIZONTAL_ALIGNMENT_LEFT
		btn.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
		btn.icon = NiagaraTheme.icon("mesh", NiagaraTheme.TEXT_SECONDARY, 13)
		var disp := cur_path.get_file() if not cur_path.is_empty() else "<Select Mesh…>"
		btn.text = disp
		var path_label := AssetField.path_label(cur_path)
		children_box.add_child(path_label)
		children_box.visible = not cur_path.is_empty() and cur_path != disp
		btn.accessibility_name = cur_path if not cur_path.is_empty() else "Click to search and select a project mesh"
		NiagaraTheme.apply_pill_button(btn, NiagaraTheme.BG_INPUT, NiagaraTheme.BORDER_NORMAL, 7.0, 3.0)
		btn.pressed.connect(func():
			workspace.open_mesh_picker(btn, vtype, path_label.text, func(chosen_path: String):
				var current_val: Variant = _value_at(entry.value, path) if not path.is_empty() else entry.value
				var updated: Variant = Metadata.apply_mesh_path_to_value(current_val, chosen_path)
				workspace._edit_value(entry, path, updated)
				var next_disp := chosen_path.get_file() if not chosen_path.is_empty() else "<Select Mesh…>"
				btn.text = next_disp
				path_label.text = chosen_path
				children_box.visible = not chosen_path.is_empty() and chosen_path != next_disp
				btn.accessibility_name = chosen_path if not chosen_path.is_empty() else "Click to search and select a project mesh"
			)
		)
		right.add_child(btn)
		row_panel.set_meta("mesh_picker_button", btn)
	elif vtype == "string" and AssetField.needs_expander(str(value)):
		AssetField.add_text_field(right, children_box, str(value), workspace, func(nv: String): workspace._edit_value_and_rebuild(entry, path, nv))
	elif vtype == "string":
		var le := LineEdit.new()
		le.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		le.text = str(value)
		le.text_submitted.connect(func(nv: String): workspace._edit_value(entry, path, nv))
		le.focus_exited.connect(func():
			if not workspace._refreshing and is_instance_valid(le) and not le.is_queued_for_deletion():
				workspace._edit_value(entry, path, le.text)
		)
		right.add_child(le)
	elif vtype == "color":
		var col := _color_from_variant(value)
		var picker := ColorPickerButton.new()
		picker.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		picker.custom_minimum_size = Vector2(56, 30)
		picker.color = col
		picker.edit_alpha = true
		picker.edit_intensity = true
		var readout := Label.new()
		readout.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
		readout.horizontal_alignment = HORIZONTAL_ALIGNMENT_RIGHT
		readout.text = _color_label(col)
		readout.add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY)
		NiagaraTheme.numeric(readout, NiagaraTheme.CAPTION)
		picker.color_changed.connect(func(new_col: Color):
			readout.text = _color_label(new_col)
			var current := _value_at(entry.value, path)
			workspace._edit_value(entry, path, _variant_from_color(current, new_col))
		)
		right.add_child(picker)
		children_box.visible = true
		children_box.add_child(readout)
		row_panel.set_meta("color_label", readout)
		row_panel.set_meta("color_picker", picker)
	elif vtype in ["vec2", "vec3", "vec4"]:
		var spacer := Control.new()
		spacer.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		right.add_child(spacer)
		children_box.visible = true
		var strip := _create_vector_strip(entry, path, value, vtype, workspace)
		children_box.add_child(strip)
		row_panel.set_meta("vector_strip", strip)
	elif value is Dictionary:
		var kind := str(value.get("kind", "")) if depth < 10 else ""
		if kind == "reference":
			var ref_name := str(value.get("name", ""))
			var pill := PanelContainer.new()
			pill.size_flags_horizontal = Control.SIZE_EXPAND_FILL
			var is_user := ref_name.begins_with("User.")
			pill.add_theme_stylebox_override("panel", NiagaraTheme.badge_style(NiagaraTheme.BG_ELEVATED, NiagaraTheme.BORDER_NORMAL, 3, 6.0, 2.0))
			var pill_btn := Button.new()
			pill_btn.flat = true
			pill_btn.alignment = HORIZONTAL_ALIGNMENT_LEFT
			pill_btn.text = ref_name
			pill_btn.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
			pill_btn.icon = NiagaraTheme.icon("link", NiagaraTheme.TEXT_SECONDARY, 13)
			pill_btn.add_theme_color_override("font_color", NiagaraTheme.TEXT_PRIMARY)
			pill_btn.add_theme_font_size_override("font_size", NiagaraTheme.CAPTION)
			NiagaraTheme.apply_ghost_button(pill_btn, Color(1, 1, 1, 0.05), 2.0, 1.0)
			if is_user:
				pill_btn.accessibility_name = "Bound to %s (click to highlight in User Parameters)" % ref_name
				pill_btn.pressed.connect(func(): workspace.focus_user_parameter(ref_name))
			pill.add_child(pill_btn)
			right.add_child(pill)
		elif kind == "curve":
			var open_btn := Button.new()
			open_btn.size_flags_horizontal = Control.SIZE_EXPAND_FILL
			open_btn.text = "Edit in Curves"
			open_btn.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
			open_btn.icon = NiagaraTheme.icon("curve", NiagaraTheme.TEXT_SECONDARY, 14)
			open_btn.pressed.connect(func(): workspace._open_curve_in_tab(entry, path, label))
			right.add_child(open_btn)
			children_box.visible = true
			var plot = CurvePlot.instantiate()
			plot.compact_mode = true
			children_box.add_child(plot)
			plot.set_curve(value)
			workspace._register_curve_plot(plot, entry, path)
			plot.curve_committed.connect(func(new_value: Dictionary):
				workspace._edit_value(entry, path, new_value)
				workspace._sync_main_curve_plot(entry, path, new_value)
			)
			plot.open_in_editor_requested.connect(func(): workspace._open_curve_in_tab(entry, path, label))
		elif kind == "call":
			var call_name := str(value.get("name", "Dynamic Input"))
			var call_badge := Button.new()
			call_badge.size_flags_horizontal = Control.SIZE_EXPAND_FILL
			call_badge.alignment = HORIZONTAL_ALIGNMENT_LEFT
			call_badge.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
			call_badge.text = Metadata.human_module_name(call_name).capitalize()
			call_badge.icon = NiagaraTheme.icon("dynamic", NiagaraTheme.TEXT_SECONDARY, 14)
			NiagaraTheme.apply_pill_button(call_badge, NiagaraTheme.BG_ELEVATED, NiagaraTheme.BORDER_NORMAL, 6.0, 2.0)
			right.add_child(call_badge)

			children_box.visible = true
			var indent := HBoxContainer.new()
			indent.add_theme_constant_override("separation", 6)
			children_box.add_child(indent)
			var guide := ColorRect.new()
			guide.custom_minimum_size = Vector2(2, 0)
			guide.color = NiagaraTheme.BORDER_NORMAL
			indent.add_child(guide)
			var arg_col := VBoxContainer.new()
			arg_col.size_flags_horizontal = Control.SIZE_EXPAND_FILL
			arg_col.add_theme_constant_override("separation", 3)
			indent.add_child(arg_col)

			call_badge.pressed.connect(func(): children_box.visible = not children_box.visible)
			if call_name.to_lower() == "box":
				children_box.visible = false
			var arguments: Array = value.get("arguments", [])
			build_on_show(arg_col, func():
				_collection(arg_col, arguments.size(), func(parent_rows: Node, i: int):
					var sub_path := path + ["arguments", i, "value"]
					add_value_control(parent_rows, entry, sub_path, _argument_name(call_name, arguments, i),
						_value_at(entry.value, sub_path), workspace, depth + 1, null, stage_name)
				)
			)
		else:
			var keys: Array = value.keys().filter(func(key): return key not in ["kind", "line", "column", "source", "raw"])
			var summary := str(value.get("name", kind))
			if summary.is_empty():
				summary = "%d field%s" % [keys.size(), "" if keys.size() == 1 else "s"]
			_expand_data(right, children_box, summary, false)
			build_on_show(children_box, func():
				_collection(children_box, keys.size(), func(parent_rows: Node, index: int):
					var sub_path := path + [keys[index]]
					add_value_control(parent_rows, entry, sub_path, str(keys[index]),
						_value_at(entry.value, sub_path), workspace, depth + 1, null, stage_name)
				)
			)
	elif value is Array:
		var count: int = value.size()
		_expand_data(right, children_box, "%d item%s" % [count, "" if count == 1 else "s"], count <= 3 and depth < 2)
		build_on_show(children_box, func():
			_collection(children_box, count, func(parent_rows: Node, index: int):
				var sub_path := path + [index]
				add_value_control(parent_rows, entry, sub_path, "[%d]" % index,
					_value_at(entry.value, sub_path), workspace, depth + 1, null, stage_name)
			)
		)
	else:
		var fallback_lbl := Label.new()
		fallback_lbl.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		fallback_lbl.text = workspace._resource_label(value) if value is Resource else str(value)
		fallback_lbl.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
		fallback_lbl.add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY)
		fallback_lbl.add_theme_font_size_override("font_size", NiagaraTheme.CAPTION)
		right.add_child(fallback_lbl)

	_add_pin_mode_button(right, workspace, module, entry, path, value, vtype, stage_name, occ)
	# A nested group or collection page can be opened long after the inspector was built.
	if depth > 0 and workspace.has_method("_scale_control_tree"):
		workspace._scale_control_tree(row_panel)

static func add_setting_row(parent: Node, label_text: String, pin_type: String, control: Control) -> void:
	var row_panel := PanelContainer.new()
	row_panel.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.BG_PANEL, 4, 0, Color.TRANSPARENT, 6, 2))
	parent.add_child(row_panel)

	var hbox := HBoxContainer.new()
	hbox.add_theme_constant_override("separation", 6)
	row_panel.add_child(hbox)
	hbox.add_child(_make_label_cell(label_text, label_text, pin_type))

	control.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	control.size_flags_stretch_ratio = 0.59
	if control is OptionButton:
		control.fit_to_longest_item = false
		control.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	hbox.add_child(control)
