@tool
extends RefCounted
## Builds UE5 Niagara-style 2-column property rows, category foldouts, pin-mode menus, and dynamic-input cards.

const NiagaraTheme = preload("res://addons/angara_fx/editor/niagara_theme.gd")
const Metadata = preload("res://addons/angara_fx/editor/module_metadata.gd")
const Registry = preload("res://addons/angara_fx/modules/module_registry.gd")
const CurvePlot = preload("res://addons/angara_fx/editor/curve_plot.tscn")

static func build_section_header(parent: Node, title: String, expanded: bool, on_toggle: Callable, item_count: int = -1) -> VBoxContainer:
	var wrapper := VBoxContainer.new()
	wrapper.add_theme_constant_override("separation", 3)
	parent.add_child(wrapper)

	var header_panel := PanelContainer.new()
	header_panel.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.BG_HEADER, 3, 1, NiagaraTheme.BORDER_SUBTLE, 6.0, 4.0))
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
	btn.add_theme_font_size_override("font_size", 11)
	NiagaraTheme.apply_ghost_button(btn, Color(1, 1, 1, 0.05), 2.0, 1.0)
	header_row.add_child(btn)

	if item_count >= 0:
		var cnt := Label.new()
		cnt.text = str(item_count)
		cnt.add_theme_color_override("font_color", NiagaraTheme.TEXT_MUTED)
		cnt.add_theme_font_size_override("font_size", 10)
		header_row.add_child(cnt)

	var body := VBoxContainer.new()
	body.visible = expanded
	body.add_theme_constant_override("separation", 3)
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

static func _make_type_pill(pin_type: String) -> PanelContainer:
	var dot := PanelContainer.new()
	dot.custom_minimum_size = Vector2(6, 12)
	dot.size_flags_vertical = Control.SIZE_SHRINK_CENTER
	dot.tooltip_text = "Type: " + pin_type
	dot.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.pin_color(pin_type), 2, 0, Color.TRANSPARENT, 0.0, 0.0))
	return dot

static func _make_label_cell(label_text: String, raw_name: String, pin_type: String) -> HBoxContainer:
	var box := HBoxContainer.new()
	box.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	box.size_flags_stretch_ratio = 0.46
	box.add_theme_constant_override("separation", 5)

	box.add_child(_make_type_pill(pin_type))

	var lbl := Label.new()
	lbl.text = label_text
	lbl.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	lbl.clip_text = true
	lbl.text_overrun_behavior = TextServer.OVERRUN_TRIM_ELLIPSIS
	lbl.tooltip_text = "%s (%s)" % [raw_name, pin_type]
	lbl.add_theme_color_override("font_color", NiagaraTheme.TEXT_PRIMARY)
	lbl.add_theme_font_size_override("font_size", 11)
	box.add_child(lbl)

	if pin_type == "int":
		var int_tag := Label.new()
		int_tag.text = "INT"
		int_tag.tooltip_text = "Integer parameter (whole numbers only)"
		int_tag.add_theme_color_override("font_color", NiagaraTheme.pin_color("int"))
		int_tag.add_theme_font_size_override("font_size", 9)
		box.add_child(int_tag)

	return box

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
) -> HBoxContainer:
	var strip := HBoxContainer.new()
	strip.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	strip.add_theme_constant_override("separation", 4)
	var axes: Array = [["X", NiagaraTheme.AXIS_X], ["Y", NiagaraTheme.AXIS_Y], ["Z", NiagaraTheme.AXIS_Z], ["W", NiagaraTheme.AXIS_W]]
	var count := 2 if vtype == "vec2" else (3 if vtype == "vec3" else 4)
	for axis in range(count):
		var tag := Label.new()
		tag.text = axes[axis][0]
		tag.add_theme_color_override("font_color", axes[axis][1])
		tag.add_theme_font_size_override("font_size", 11)
		strip.add_child(tag)

		var spin := SpinBox.new()
		spin.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		spin.custom_minimum_size = Vector2(46, 0)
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
	btn.tooltip_text = "Change input mode, bind parameter, or reset to default"
	btn.custom_minimum_size = Vector2(22, 22)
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
	row_panel.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(row_bg, 3, 1, NiagaraTheme.BORDER_SUBTLE, 7.0, 4.0))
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
	right.size_flags_stretch_ratio = 0.54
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
		none_lbl.add_theme_font_size_override("font_size", 11)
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
		right.add_child(spin)
		row_panel.set_meta("value_widget", spin)
	elif vtype == "enum":
		var opts := Metadata.enum_options(mod_name, label, value)
		var ob := OptionButton.new()
		ob.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		ob.clip_text = true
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
		btn.clip_text = true
		btn.text_overrun_behavior = TextServer.OVERRUN_TRIM_ELLIPSIS
		btn.icon = NiagaraTheme.icon("mesh", NiagaraTheme.TEXT_SECONDARY, 13)
		var disp := cur_path.get_file() if not cur_path.is_empty() else "<Select Mesh…>"
		btn.text = disp + " ▾"
		btn.tooltip_text = cur_path if not cur_path.is_empty() else "Click to search and select a project mesh"
		NiagaraTheme.apply_pill_button(btn, NiagaraTheme.BG_INPUT, NiagaraTheme.BORDER_NORMAL, 7.0, 3.0)
		btn.pressed.connect(func():
			workspace.open_mesh_picker(btn, vtype, cur_path, func(chosen_path: String):
				var current_val: Variant = _value_at(entry.value, path) if not path.is_empty() else entry.value
				var updated: Variant = Metadata.apply_mesh_path_to_value(current_val, chosen_path)
				workspace._edit_value(entry, path, updated)
				var next_disp := chosen_path.get_file() if not chosen_path.is_empty() else "<Select Mesh…>"
				btn.text = next_disp + " ▾"
				btn.tooltip_text = chosen_path if not chosen_path.is_empty() else "Click to search and select a project mesh"
			)
		)
		right.add_child(btn)
		row_panel.set_meta("mesh_picker_button", btn)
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
		picker.custom_minimum_size = Vector2(56, 22)
		picker.color = col
		picker.edit_alpha = true
		picker.edit_intensity = true
		var readout := Label.new()
		readout.text = "%.2f %.2f %.2f" % [col.r, col.g, col.b]
		readout.add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY)
		readout.add_theme_font_size_override("font_size", 10)
		picker.color_changed.connect(func(new_col: Color):
			readout.text = "%.2f %.2f %.2f" % [new_col.r, new_col.g, new_col.b]
			var current := _value_at(entry.value, path)
			workspace._edit_value(entry, path, _variant_from_color(current, new_col))
		)
		right.add_child(picker)
		right.add_child(readout)
		row_panel.set_meta("color_picker", picker)
	elif vtype in ["vec2", "vec3", "vec4"]:
		var summary := Label.new()
		summary.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		summary.text = "(%s)" % ", ".join(PackedStringArray([
			"%.2f" % float(value[0]),
			"%.2f" % float(value[1]),
		] + (["%.2f" % float(value[2])] if vtype in ["vec3", "vec4"] else []) + (["%.2f" % float(value[3])] if vtype == "vec4" else [])))
		summary.add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY)
		summary.add_theme_font_size_override("font_size", 11)
		right.add_child(summary)
		children_box.visible = true
		var strip := _create_vector_strip(entry, path, value, vtype, workspace)
		children_box.add_child(strip)
		row_panel.set_meta("vector_strip", strip)
	elif value is Dictionary and depth < 10:
		var kind := str(value.get("kind", ""))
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
			pill_btn.clip_text = true
			pill_btn.text_overrun_behavior = TextServer.OVERRUN_TRIM_ELLIPSIS
			pill_btn.icon = NiagaraTheme.icon("link", NiagaraTheme.TEXT_SECONDARY, 13)
			pill_btn.add_theme_color_override("font_color", NiagaraTheme.TEXT_PRIMARY)
			pill_btn.add_theme_font_size_override("font_size", 11)
			NiagaraTheme.apply_ghost_button(pill_btn, Color(1, 1, 1, 0.05), 2.0, 1.0)
			if is_user:
				pill_btn.tooltip_text = "Bound to %s (click to highlight in User Parameters)" % ref_name
				pill_btn.pressed.connect(func(): workspace.focus_user_parameter(ref_name))
			pill.add_child(pill_btn)
			right.add_child(pill)
		elif kind == "curve":
			var open_btn := Button.new()
			open_btn.size_flags_horizontal = Control.SIZE_EXPAND_FILL
			open_btn.text = "Edit in Curves"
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
			call_badge.clip_text = true
			call_badge.text_overrun_behavior = TextServer.OVERRUN_TRIM_ELLIPSIS
			call_badge.text = Metadata.human_module_name(call_name)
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
			var arguments: Array = value.get("arguments", [])
			for i in range(arguments.size()):
				add_value_control(
					arg_col,
					entry,
					path + ["arguments", i, "value"],
					str(arguments[i].get("name", "Input")),
					arguments[i].get("value"),
					workspace,
					depth + 1,
					null,
					stage_name
				)
		else:
			var dict_lbl := Label.new()
			dict_lbl.size_flags_horizontal = Control.SIZE_EXPAND_FILL
			dict_lbl.text = str(value.get("name", kind))
			dict_lbl.add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY)
			dict_lbl.add_theme_font_size_override("font_size", 11)
			right.add_child(dict_lbl)
			children_box.visible = true
			for key in value:
				if key in ["kind", "line", "column", "source", "raw"]:
					continue
				add_value_control(children_box, entry, path + [key], str(key), value[key], workspace, depth + 1, null, stage_name)
	elif value is Array and depth < 10:
		var arr_lbl := Label.new()
		arr_lbl.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		arr_lbl.text = "Array (%d)" % value.size()
		arr_lbl.add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY)
		arr_lbl.add_theme_font_size_override("font_size", 11)
		right.add_child(arr_lbl)
		children_box.visible = true
		for i in range(value.size()):
			add_value_control(children_box, entry, path + [i], "[%s]" % i, value[i], workspace, depth + 1, null, stage_name)
	else:
		var fallback_lbl := Label.new()
		fallback_lbl.size_flags_horizontal = Control.SIZE_EXPAND_FILL
		fallback_lbl.text = workspace._resource_label(value) if value is Resource else str(value)
		fallback_lbl.clip_text = true
		fallback_lbl.text_overrun_behavior = TextServer.OVERRUN_TRIM_ELLIPSIS
		fallback_lbl.add_theme_color_override("font_color", NiagaraTheme.TEXT_SECONDARY)
		fallback_lbl.add_theme_font_size_override("font_size", 11)
		right.add_child(fallback_lbl)

	_add_pin_mode_button(right, workspace, module, entry, path, value, vtype, stage_name, occ)

static func add_setting_row(parent: Node, label_text: String, pin_type: String, control: Control) -> void:
	var row_panel := PanelContainer.new()
	row_panel.add_theme_stylebox_override("panel", NiagaraTheme.flat_box(NiagaraTheme.BG_PANEL, 3, 1, NiagaraTheme.BORDER_SUBTLE, 7.0, 4.0))
	parent.add_child(row_panel)

	var hbox := HBoxContainer.new()
	hbox.add_theme_constant_override("separation", 6)
	row_panel.add_child(hbox)
	hbox.add_child(_make_label_cell(label_text, label_text, pin_type))

	control.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	control.size_flags_stretch_ratio = 0.56
	hbox.add_child(control)
