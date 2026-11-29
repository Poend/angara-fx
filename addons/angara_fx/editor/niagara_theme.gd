@tool
extends RefCounted
## Visual tokens, SVG icon cache, and Godot 4 dark graphite theme with minimal Niagara-only color indicators.

# Godot 4 native dark graphite/slate palette
const BG_DEEP := Color("#1a1e24")
const BG_CANVAS := Color("#1d2229")
const BG_RECESSED := Color("#21262e")
const BG_PANEL := Color("#282d36")
const BG_HEADER := Color("#252a33")
const BG_ELEVATED := Color("#2e3440")
const BG_HOVER := Color("#323842")
const BG_PRESSED := Color("#263a4f")
const BG_INPUT := Color("#1b2027")

const BORDER_SUBTLE := Color("#323844")
const BORDER_NORMAL := Color("#3c434f")
const BORDER_STRONG := Color("#4c5566")
const BORDER_FOCUS := Color("#478cbf")

const TEXT_PRIMARY := Color("#d8dee9")
const TEXT_SECONDARY := Color("#8e98a8")
const TEXT_MUTED := Color("#646e7e")

# Muted UE5 Niagara stage section colors (used ONLY on System Overview stage headers)
const CAT_SYSTEM := Color("#4b9fb8")
const CAT_SYSTEM_BG := Color("#232d35")
const CAT_SYSTEM_BORDER := Color("#3b6475")

const CAT_EMITTER := Color("#c47842")
const CAT_EMITTER_BG := Color("#2d2723")
const CAT_EMITTER_BORDER := Color("#73523b")

const CAT_PARTICLE := Color("#78a65a")
const CAT_PARTICLE_BG := Color("#252d24")
const CAT_PARTICLE_BORDER := Color("#4e6640")

const CAT_RENDER := Color("#b8646a")
const CAT_RENDER_BG := Color("#2e2426")
const CAT_RENDER_BORDER := Color("#6e4548")

# Godot 4 calm selection and semantic colors
const SELECT_BG := Color("#2a4763")
const SELECT_BORDER := Color("#478cbf")
const SELECT_ACCENT := Color("#5a9fd4")
const ISOLATED := Color("#c4a04e")
const STATUS_WARN := Color("#c49a45")
const STATUS_ERROR := Color("#c45c5c")
const STATUS_OK := Color("#5f9e7a")

const AXIS_X := Color("#c46262")
const AXIS_Y := Color("#6ea862")
const AXIS_Z := Color("#5a9fd4")
const AXIS_W := Color("#8e98a8")

# Muted UE5 Niagara parameter type pin colors (used ONLY on parameter type pin markers)
const PIN_COLORS := {
	"float": Color("#6ea862"),
	"int": Color("#4aa896"),
	"bool": Color("#b85858"),
	"vec2": Color("#c9a84c"),
	"vec3": Color("#c9a84c"),
	"vec4": Color("#c9a84c"),
	"position": Color("#c9a84c"),
	"color": Color("#5a9fd4"),
	"enum": Color("#5c92a8"),
	"curve": Color("#c48a47"),
	"call": Color("#5a9fd4"),
	"reference": Color("#8f7db8"),
	"static_mesh": Color("#5a9fd4"),
	"skeletal_mesh": Color("#5a9fd4"),
	"string": Color("#8e98a8"),
	"unknown": Color("#646e7e"),
}

const SVG_ICONS := {
	"play": '<path d="M4.5 2.8v10.4l8.8-5.2z" fill="%COLOR%"/>',
	"pause": '<rect x="3.5" y="3" width="3" height="10" rx="0.6" fill="%COLOR%"/><rect x="9.5" y="3" width="3" height="10" rx="0.6" fill="%COLOR%"/>',
	"restart": '<path d="M3 4v4h4M3.8 7.5A5 5 0 1 1 5 11.7" fill="none" stroke="%COLOR%" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"/>',
	"step": '<rect x="3" y="3.2" width="2.2" height="9.6" rx="0.5" fill="%COLOR%"/><path d="M6.8 3.2v9.6l6.7-4.8z" fill="%COLOR%"/>',
	"loop": '<path d="M12.5 5.5A4.8 4.8 0 0 0 4.2 5M3.5 10.5A4.8 4.8 0 0 0 11.8 11" fill="none" stroke="%COLOR%" stroke-width="1.5" stroke-linecap="round"/><path d="M10.5 3.2l2.4 2.2-2.8 0.9zM5.5 12.8l-2.4-2.2 2.8-0.9z" fill="%COLOR%"/>',
	"plus": '<path d="M8 3v10M3 8h10" stroke="%COLOR%" stroke-width="1.8" stroke-linecap="round"/>',
	"trash": '<path d="M3 4.5h10M6 4.5V3h4v1.5M4.5 4.5l0.7 8.5h5.6l0.7-8.5" fill="none" stroke="%COLOR%" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"/>',
	"copy": '<rect x="5.5" y="5.5" width="7.5" height="8" rx="1" fill="none" stroke="%COLOR%" stroke-width="1.4"/><path d="M10.5 5.5V3.5a1 1 0 0 0-1-1h-6a1 1 0 0 0-1 1v7a1 1 0 0 0 1 1h2" fill="none" stroke="%COLOR%" stroke-width="1.4"/>',
	"duplicate": '<rect x="5.5" y="5.5" width="7.5" height="8" rx="1" fill="none" stroke="%COLOR%" stroke-width="1.4"/><path d="M3.5 10.5V3.5h6.5M9.2 8v3M7.7 9.5h3" fill="none" stroke="%COLOR%" stroke-width="1.3" stroke-linecap="round"/>',
	"reset": '<path d="M3.5 5.5A4.8 4.8 0 1 1 4 10.5M3.5 2.5v3.2h3.2" fill="none" stroke="%COLOR%" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"/>',
	"search": '<circle cx="6.8" cy="6.8" r="4.1" fill="none" stroke="%COLOR%" stroke-width="1.5"/><path d="M10 10l3.5 3.5" stroke="%COLOR%" stroke-width="1.7" stroke-linecap="round"/>',
	"eye": '<path d="M1.5 8s2.4-4.2 6.5-4.2S14.5 8 14.5 8s-2.4 4.2-6.5 4.2S1.5 8 1.5 8z" fill="none" stroke="%COLOR%" stroke-width="1.4"/><circle cx="8" cy="8" r="1.9" fill="%COLOR%"/>',
	"bounds": '<path d="M2.5 5V2.5H5M11 2.5h2.5V5M13.5 11v2.5H11M5 13.5H2.5V11" fill="none" stroke="%COLOR%" stroke-width="1.5" stroke-linecap="round"/><rect x="5" y="5" width="6" height="6" fill="none" stroke="%COLOR%" stroke-width="1.2" stroke-opacity="0.7"/>',
	"grid": '<path d="M2 5.5h12M2 10.5h12M5.5 2v12M10.5 2v12" stroke="%COLOR%" stroke-width="1.3" stroke-linecap="round"/>',
	"axis": '<path d="M5 11V3M5 11l6 2M5 11L2.2 13.5" fill="none" stroke="%COLOR%" stroke-width="1.6" stroke-linecap="round"/>',
	"camera": '<rect x="2" y="4.5" width="8.5" height="7" rx="1.2" fill="none" stroke="%COLOR%" stroke-width="1.4"/><path d="M10.5 6.8l3.5-1.8v6l-3.5-1.8z" fill="%COLOR%"/>',
	"chevron_down": '<path d="M4 6l4 4 4-4" fill="none" stroke="%COLOR%" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round"/>',
	"chevron_right": '<path d="M6 4l4 4-4 4" fill="none" stroke="%COLOR%" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round"/>',
	"link": '<path d="M6.5 9.5l3-3M5.3 7.2L3.8 8.7a2.4 2.4 0 0 0 3.4 3.4l1.5-1.5M10.7 8.8l1.5-1.5a2.4 2.4 0 0 0-3.4-3.4L7.3 5.4" fill="none" stroke="%COLOR%" stroke-width="1.5" stroke-linecap="round"/>',
	"dynamic": '<path d="M9 2L4.2 8.8h3.6L7 14l4.8-6.8H8.2z" fill="%COLOR%"/>',
	"curve": '<path d="M2 12.5C4.8 12.5 5 3.5 8 3.5s3.2 9 6 9" fill="none" stroke="%COLOR%" stroke-width="1.7" stroke-linecap="round"/><circle cx="2.5" cy="12.5" r="1.4" fill="%COLOR%"/><circle cx="8" cy="3.5" r="1.4" fill="%COLOR%"/><circle cx="13.5" cy="12.5" r="1.4" fill="%COLOR%"/>',
	"warning": '<path d="M8 2.2L1.5 13.5h13z" fill="none" stroke="%COLOR%" stroke-width="1.5" stroke-linejoin="round"/><path d="M8 6.4v3.4" stroke="%COLOR%" stroke-width="1.6" stroke-linecap="round"/><circle cx="8" cy="11.7" r="0.9" fill="%COLOR%"/>',
	"error": '<circle cx="8" cy="8" r="5.8" fill="none" stroke="%COLOR%" stroke-width="1.5"/><path d="M5.6 5.6l4.8 4.8M10.4 5.6l-4.8 4.8" stroke="%COLOR%" stroke-width="1.6" stroke-linecap="round"/>',
	"ok": '<circle cx="8" cy="8" r="5.8" fill="none" stroke="%COLOR%" stroke-width="1.5"/><path d="M5.2 8.2l2 2 3.8-4.2" fill="none" stroke="%COLOR%" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"/>',
	"cpu": '<rect x="4" y="4" width="8" height="8" rx="1" fill="none" stroke="%COLOR%" stroke-width="1.4"/><path d="M6 2v2M10 2v2M6 12v2M10 12v2M2 6h2M2 10h2M12 6h2M12 10h2" stroke="%COLOR%" stroke-width="1.4" stroke-linecap="round"/>',
	"gpu": '<rect x="2.2" y="4" width="11.6" height="8" rx="1.2" fill="none" stroke="%COLOR%" stroke-width="1.4"/><circle cx="6" cy="8" r="1.8" fill="none" stroke="%COLOR%" stroke-width="1.3"/><path d="M10 6.2h2.2M10 9.8h2.2" stroke="%COLOR%" stroke-width="1.3" stroke-linecap="round"/>',
	"layout": '<rect x="2.2" y="2.5" width="4.4" height="4.8" rx="0.8" fill="%COLOR%"/><rect x="9.4" y="2.5" width="4.4" height="4.8" rx="0.8" fill="%COLOR%"/><rect x="9.4" y="9" width="4.4" height="4.5" rx="0.8" fill="%COLOR%"/><path d="M6.6 5h2.8M8 5v6.2h1.4" fill="none" stroke="%COLOR%" stroke-width="1.4"/>',
	"sprite": '<rect x="3" y="3" width="10" height="10" rx="1.4" fill="none" stroke="%COLOR%" stroke-width="1.4"/><circle cx="8" cy="8" r="2.2" fill="%COLOR%"/>',
	"mesh": '<path d="M8 2l5 3v6l-5 3-5-3V5z" fill="none" stroke="%COLOR%" stroke-width="1.4" stroke-linejoin="round"/><path d="M3 5l5 3 5-3M8 8v6" fill="none" stroke="%COLOR%" stroke-width="1.3"/>',
	"ribbon": '<path d="M2.5 11.5c2.5-5 4-5.5 5.5-2s3 2 5.5-5" fill="none" stroke="%COLOR%" stroke-width="2" stroke-linecap="round"/>',
	"system": '<circle cx="8" cy="8" r="2.2" fill="%COLOR%"/><circle cx="8" cy="8" r="5.5" fill="none" stroke="%COLOR%" stroke-width="1.4" stroke-dasharray="2.4 1.6"/>',
	"emitter": '<path d="M8 2.2v4.2M4.8 4.4L7 7M11.2 4.4L9 7M3.5 13h9" fill="none" stroke="%COLOR%" stroke-width="1.5" stroke-linecap="round"/><circle cx="8" cy="10" r="2" fill="%COLOR%"/>',
	"undo": '<path d="M4.5 6.5H10a3.5 3.5 0 1 1 0 7H7.5M6.2 4L3.5 6.5 6.2 9" fill="none" stroke="%COLOR%" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"/>',
	"redo": '<path d="M11.5 6.5H6a3.5 3.5 0 1 0 0 7h2.5M9.8 4l2.7 2.5L9.8 9" fill="none" stroke="%COLOR%" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"/>',
	"save": '<path d="M3 2.5h8l2.5 2.5v8.5a1 1 0 0 1-1 1H3a1 1 0 0 1-1-1V3.5a1 1 0 0 1 1-1z" fill="none" stroke="%COLOR%" stroke-width="1.4"/><rect x="5" y="2.5" width="5" height="3.5" fill="none" stroke="%COLOR%" stroke-width="1.2"/><rect x="5" y="9.2" width="6" height="4.2" fill="none" stroke="%COLOR%" stroke-width="1.2"/>',
	"open": '<path d="M2 4.5a1 1 0 0 1 1-1h3.2l1.3 1.5H13a1 1 0 0 1 1 1v6.5a1 1 0 0 1-1 1H3a1 1 0 0 1-1-1z" fill="none" stroke="%COLOR%" stroke-width="1.4"/>',
	"new": '<path d="M4 2.2h5.2L12.5 5.5V13a1 1 0 0 1-1 1H4a1 1 0 0 1-1-1V3.2a1 1 0 0 1 1-1z" fill="none" stroke="%COLOR%" stroke-width="1.4"/><path d="M8 6.8v4.2M5.9 8.9h4.2" stroke="%COLOR%" stroke-width="1.4" stroke-linecap="round"/>',
	"export": '<path d="M8 10V2.5M5.3 5.2L8 2.5l2.7 2.7M3 10.5v2.5h10v-2.5" fill="none" stroke="%COLOR%" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"/>',
	"turntable": '<ellipse cx="8" cy="10.2" rx="5.5" ry="2.4" fill="none" stroke="%COLOR%" stroke-width="1.4"/><path d="M8 2.5v4M6 4.5l2-2 2 2" fill="none" stroke="%COLOR%" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"/>',
	"focus": '<path d="M2.5 5.5V2.5h3M10.5 2.5h3v3M13.5 10.5v3h-3M5.5 13.5h-3v-3" fill="none" stroke="%COLOR%" stroke-width="1.6" stroke-linecap="round"/>',
	"isolate": '<circle cx="8" cy="8" r="5" fill="none" stroke="%COLOR%" stroke-width="1.5"/><circle cx="8" cy="8" r="2.2" fill="%COLOR%"/>',
	"window": '<rect x="2" y="3" width="12" height="10" rx="1.2" fill="none" stroke="%COLOR%" stroke-width="1.4"/><path d="M2 6h12" stroke="%COLOR%" stroke-width="1.3"/>',
	"close": '<path d="M4.5 4.5l7 7M11.5 4.5l-7 7" stroke="%COLOR%" stroke-width="1.6" stroke-linecap="round"/>',
}

static var _icon_cache: Dictionary = {}

static func icon(icon_name: String, color: Color = TEXT_PRIMARY, size_px: int = 16) -> ImageTexture:
	var hex := "#" + color.to_html(false)
	var key := "%s|%s|%d" % [icon_name, hex, size_px]
	if _icon_cache.has(key):
		return _icon_cache[key]
	var body: String = SVG_ICONS.get(icon_name, "")
	if body.is_empty():
		return null
	var svg := '<svg width="16" height="16" viewBox="0 0 16 16" xmlns="http://www.w3.org/2000/svg">%s</svg>' % body.replace("%COLOR%", hex)
	var image := Image.new()
	var err := image.load_svg_from_string(svg, maxf(float(size_px) / 16.0, 0.5))
	if err != OK:
		return null
	var tex := ImageTexture.create_from_image(image)
	_icon_cache[key] = tex
	return tex

static func pin_color(pin_type: String) -> Color:
	return PIN_COLORS.get(pin_type, PIN_COLORS["unknown"])

static func category_color(stage_name: String) -> Color:
	if stage_name.begins_with("System"):
		return CAT_SYSTEM
	if stage_name.begins_with("Emitter"):
		return CAT_EMITTER
	if stage_name.begins_with("Particle"):
		return CAT_PARTICLE
	if stage_name.begins_with("Render"):
		return CAT_RENDER
	return TEXT_SECONDARY

static func flat_box(
	bg: Color,
	radius: int = 3,
	border_w: int = 0,
	border_col: Color = Color.TRANSPARENT,
	pad_x: float = 6.0,
	pad_y: float = 4.0
) -> StyleBoxFlat:
	var sb := StyleBoxFlat.new()
	sb.bg_color = bg
	sb.corner_radius_top_left = radius
	sb.corner_radius_top_right = radius
	sb.corner_radius_bottom_left = radius
	sb.corner_radius_bottom_right = radius
	sb.border_width_left = border_w
	sb.border_width_top = border_w
	sb.border_width_right = border_w
	sb.border_width_bottom = border_w
	sb.border_color = border_col
	sb.content_margin_left = pad_x
	sb.content_margin_right = pad_x
	sb.content_margin_top = pad_y
	sb.content_margin_bottom = pad_y
	return sb

static func node_card_style(is_system: bool, is_selected: bool, is_isolated: bool, is_disabled: bool) -> StyleBoxFlat:
	var sb := StyleBoxFlat.new()
	sb.bg_color = BG_PANEL if not is_disabled else BG_RECESSED
	sb.corner_radius_top_left = 4
	sb.corner_radius_top_right = 4
	sb.corner_radius_bottom_left = 4
	sb.corner_radius_bottom_right = 4
	sb.border_width_left = 1
	sb.border_width_top = 1
	sb.border_width_right = 1
	sb.border_width_bottom = 1
	if is_isolated:
		sb.border_color = ISOLATED
	elif is_selected:
		sb.border_color = SELECT_BORDER
	else:
		sb.border_color = BORDER_SUBTLE if is_disabled else BORDER_NORMAL
	sb.shadow_color = Color(0, 0, 0, 0.28)
	sb.shadow_size = 4 if is_selected else 2
	sb.shadow_offset = Vector2(0, 1)
	sb.content_margin_left = 0.0
	sb.content_margin_right = 0.0
	sb.content_margin_top = 0.0
	sb.content_margin_bottom = 6.0
	return sb

static func node_header_style(is_system: bool, is_selected: bool, is_disabled: bool) -> StyleBoxFlat:
	var sb := StyleBoxFlat.new()
	if is_disabled:
		sb.bg_color = BG_RECESSED
	elif is_selected:
		sb.bg_color = BG_ELEVATED
	else:
		sb.bg_color = BG_HEADER
	sb.corner_radius_top_left = 3
	sb.corner_radius_top_right = 3
	sb.border_width_bottom = 2
	sb.border_color = CAT_SYSTEM if is_system else (TEXT_MUTED if is_disabled else CAT_EMITTER)
	sb.content_margin_left = 6.0
	sb.content_margin_right = 6.0
	sb.content_margin_top = 5.0
	sb.content_margin_bottom = 5.0
	return sb

static func stage_header_style(accent: Color, selected: bool) -> StyleBoxFlat:
	var sb := StyleBoxFlat.new()
	sb.bg_color = SELECT_BG if selected else BG_HEADER
	sb.border_width_left = 2
	sb.border_color = accent
	sb.corner_radius_top_left = 2
	sb.corner_radius_top_right = 2
	sb.corner_radius_bottom_left = 2
	sb.corner_radius_bottom_right = 2
	sb.content_margin_left = 6.0
	sb.content_margin_right = 4.0
	sb.content_margin_top = 3.0
	sb.content_margin_bottom = 3.0
	return sb

static func module_row_style(_accent: Color, selected: bool, hovered: bool = false) -> StyleBoxFlat:
	var sb := StyleBoxFlat.new()
	if selected:
		sb.bg_color = SELECT_BG
		sb.border_color = SELECT_BORDER
		sb.border_width_left = 1
		sb.border_width_right = 1
		sb.border_width_top = 1
		sb.border_width_bottom = 1
	elif hovered:
		sb.bg_color = BG_HOVER
		sb.border_color = BORDER_NORMAL
		sb.border_width_left = 1
		sb.border_width_right = 1
		sb.border_width_top = 1
		sb.border_width_bottom = 1
	else:
		sb.bg_color = BG_RECESSED
		sb.border_color = BORDER_SUBTLE
		sb.border_width_left = 1
		sb.border_width_right = 1
		sb.border_width_top = 1
		sb.border_width_bottom = 1
	sb.corner_radius_top_left = 2
	sb.corner_radius_top_right = 2
	sb.corner_radius_bottom_left = 2
	sb.corner_radius_bottom_right = 2
	sb.content_margin_left = 6.0
	sb.content_margin_right = 5.0
	sb.content_margin_top = 2.0
	sb.content_margin_bottom = 2.0
	return sb

static func badge_style(bg: Color, border_col: Color = Color.TRANSPARENT, radius: int = 3, pad_x: float = 6.0, pad_y: float = 2.0) -> StyleBoxFlat:
	return flat_box(bg, radius, 1 if border_col.a > 0.0 else 0, border_col, pad_x, pad_y)

static func apply_ghost_button(button: Button, hover_bg: Color = BG_HOVER, pad_x: float = 5.0, pad_y: float = 3.0) -> void:
	button.add_theme_stylebox_override("normal", flat_box(Color.TRANSPARENT, 3, 0, Color.TRANSPARENT, pad_x, pad_y))
	button.add_theme_stylebox_override("hover", flat_box(hover_bg, 3, 0, Color.TRANSPARENT, pad_x, pad_y))
	button.add_theme_stylebox_override("pressed", flat_box(SELECT_BG, 3, 0, Color.TRANSPARENT, pad_x, pad_y))
	button.add_theme_stylebox_override("disabled", flat_box(Color.TRANSPARENT, 3, 0, Color.TRANSPARENT, pad_x, pad_y))
	button.add_theme_stylebox_override("focus", StyleBoxEmpty.new())

static func apply_pill_button(button: Button, bg: Color, border_col: Color = BORDER_NORMAL, pad_x: float = 7.0, pad_y: float = 3.0) -> void:
	button.add_theme_stylebox_override("normal", flat_box(bg, 3, 1, border_col, pad_x, pad_y))
	button.add_theme_stylebox_override("hover", flat_box(bg.lightened(0.08), 3, 1, border_col.lightened(0.12), pad_x, pad_y))
	button.add_theme_stylebox_override("pressed", flat_box(SELECT_BG, 3, 1, SELECT_BORDER, pad_x, pad_y))
	button.add_theme_stylebox_override("disabled", flat_box(BG_RECESSED, 3, 1, BORDER_SUBTLE, pad_x, pad_y))
	button.add_theme_stylebox_override("focus", flat_box(bg, 3, 1, BORDER_FOCUS, pad_x, pad_y))

static func build_workspace_theme(editor_scale: float = 1.0) -> Theme:
	var t := Theme.new()
	var s := maxf(editor_scale, 1.0)
	t.default_font_size = roundi(13.0 * s)

	t.set_color("font_color", "Label", TEXT_PRIMARY)
	t.set_font_size("font_size", "Label", roundi(12.5 * s))

	# Buttons
	t.set_font_size("font_size", "Button", roundi(12.0 * s))
	t.set_color("font_color", "Button", TEXT_PRIMARY)
	t.set_color("font_hover_color", "Button", Color("#eef2f8"))
	t.set_color("font_pressed_color", "Button", Color("#eef2f8"))
	t.set_color("font_disabled_color", "Button", TEXT_MUTED)
	t.set_stylebox("normal", "Button", flat_box(BG_ELEVATED, 3, 1, BORDER_NORMAL, 8.0 * s, 4.0 * s))
	t.set_stylebox("hover", "Button", flat_box(BG_HOVER, 3, 1, BORDER_STRONG, 8.0 * s, 4.0 * s))
	t.set_stylebox("pressed", "Button", flat_box(SELECT_BG, 3, 1, SELECT_BORDER, 8.0 * s, 4.0 * s))
	t.set_stylebox("disabled", "Button", flat_box(BG_RECESSED, 3, 1, BORDER_SUBTLE, 8.0 * s, 4.0 * s))
	t.set_stylebox("focus", "Button", flat_box(BG_ELEVATED, 3, 1, BORDER_FOCUS, 8.0 * s, 4.0 * s))

	# OptionButton & MenuButton
	t.set_font_size("font_size", "OptionButton", roundi(12.0 * s))
	t.set_color("font_color", "OptionButton", TEXT_PRIMARY)
	t.set_stylebox("normal", "OptionButton", flat_box(BG_INPUT, 3, 1, BORDER_NORMAL, 7.0 * s, 3.0 * s))
	t.set_stylebox("hover", "OptionButton", flat_box(BG_HOVER, 3, 1, BORDER_STRONG, 7.0 * s, 3.0 * s))
	t.set_stylebox("pressed", "OptionButton", flat_box(SELECT_BG, 3, 1, SELECT_BORDER, 7.0 * s, 3.0 * s))
	t.set_stylebox("focus", "OptionButton", flat_box(BG_INPUT, 3, 1, BORDER_FOCUS, 7.0 * s, 3.0 * s))

	t.set_font_size("font_size", "MenuButton", roundi(12.0 * s))
	t.set_color("font_color", "MenuButton", TEXT_PRIMARY)
	t.set_stylebox("normal", "MenuButton", flat_box(BG_ELEVATED, 3, 1, BORDER_NORMAL, 8.0 * s, 4.0 * s))
	t.set_stylebox("hover", "MenuButton", flat_box(BG_HOVER, 3, 1, BORDER_STRONG, 8.0 * s, 4.0 * s))
	t.set_stylebox("pressed", "MenuButton", flat_box(SELECT_BG, 3, 1, SELECT_BORDER, 8.0 * s, 4.0 * s))

	# LineEdit
	t.set_font_size("font_size", "LineEdit", roundi(12.0 * s))
	t.set_color("font_color", "LineEdit", TEXT_PRIMARY)
	t.set_color("font_placeholder_color", "LineEdit", TEXT_MUTED)
	t.set_color("caret_color", "LineEdit", TEXT_PRIMARY)
	t.set_color("selection_color", "LineEdit", SELECT_BG)
	t.set_stylebox("normal", "LineEdit", flat_box(BG_INPUT, 3, 1, BORDER_NORMAL, 6.0 * s, 3.0 * s))
	t.set_stylebox("focus", "LineEdit", flat_box(BG_INPUT, 3, 1, BORDER_FOCUS, 6.0 * s, 3.0 * s))
	t.set_stylebox("read_only", "LineEdit", flat_box(BG_RECESSED, 3, 1, BORDER_SUBTLE, 6.0 * s, 3.0 * s))

	# CheckBox / CheckButton
	t.set_font_size("font_size", "CheckBox", roundi(12.0 * s))
	t.set_color("font_color", "CheckBox", TEXT_PRIMARY)
	t.set_stylebox("normal", "CheckBox", StyleBoxEmpty.new())
	t.set_stylebox("hover", "CheckBox", flat_box(Color(1, 1, 1, 0.04), 3, 0, Color.TRANSPARENT, 3.0, 2.0))
	t.set_stylebox("pressed", "CheckBox", flat_box(Color(1, 1, 1, 0.06), 3, 0, Color.TRANSPARENT, 3.0, 2.0))
	t.set_stylebox("hover_pressed", "CheckBox", flat_box(Color(1, 1, 1, 0.06), 3, 0, Color.TRANSPARENT, 3.0, 2.0))
	t.set_stylebox("focus", "CheckBox", StyleBoxEmpty.new())

	t.set_font_size("font_size", "CheckButton", roundi(12.0 * s))
	t.set_color("font_color", "CheckButton", TEXT_PRIMARY)
	t.set_stylebox("normal", "CheckButton", flat_box(BG_RECESSED, 3, 1, BORDER_SUBTLE, 6.0, 3.0))
	t.set_stylebox("hover", "CheckButton", flat_box(BG_HOVER, 3, 1, BORDER_NORMAL, 6.0, 3.0))
	t.set_stylebox("pressed", "CheckButton", flat_box(BG_RECESSED, 3, 1, BORDER_NORMAL, 6.0, 3.0))
	t.set_stylebox("hover_pressed", "CheckButton", flat_box(BG_HOVER, 3, 1, BORDER_NORMAL, 6.0, 3.0))

	# Panels
	t.set_stylebox("panel", "PanelContainer", flat_box(BG_RECESSED, 3, 1, BORDER_SUBTLE, 0.0, 0.0))
	t.set_stylebox("panel", "Panel", flat_box(BG_RECESSED, 3, 1, BORDER_SUBTLE, 4.0, 4.0))

	# TabContainer & TabBar
	t.set_font_size("font_size", "TabContainer", roundi(12.0 * s))
	t.set_color("font_selected_color", "TabContainer", TEXT_PRIMARY)
	t.set_color("font_unselected_color", "TabContainer", TEXT_SECONDARY)
	t.set_color("font_hovered_color", "TabContainer", TEXT_PRIMARY)
	t.set_stylebox("panel", "TabContainer", flat_box(BG_RECESSED, 0, 1, BORDER_SUBTLE, 6.0 * s, 6.0 * s))
	t.set_stylebox("tabbar_background", "TabContainer", flat_box(BG_CANVAS, 0, 0, Color.TRANSPARENT, 4.0, 0.0))
	var tab_active := flat_box(BG_RECESSED, 3, 0, Color.TRANSPARENT, 10.0 * s, 5.0 * s)
	tab_active.corner_radius_bottom_left = 0
	tab_active.corner_radius_bottom_right = 0
	tab_active.border_width_top = 2
	tab_active.border_color = SELECT_BORDER
	var tab_inactive := flat_box(BG_DEEP, 3, 0, Color.TRANSPARENT, 10.0 * s, 5.0 * s)
	tab_inactive.corner_radius_bottom_left = 0
	tab_inactive.corner_radius_bottom_right = 0
	var tab_hover := flat_box(BG_PANEL, 3, 0, Color.TRANSPARENT, 10.0 * s, 5.0 * s)
	tab_hover.corner_radius_bottom_left = 0
	tab_hover.corner_radius_bottom_right = 0
	t.set_stylebox("tab_selected", "TabContainer", tab_active)
	t.set_stylebox("tab_unselected", "TabContainer", tab_inactive)
	t.set_stylebox("tab_hovered", "TabContainer", tab_hover)
	t.set_stylebox("tab_focus", "TabContainer", tab_active)

	# Scrollbars
	var sb_track := flat_box(Color("#191d23"), 0, 0, Color.TRANSPARENT, 2.0, 2.0)
	var sb_grab := flat_box(Color("#3b424f"), 4, 0, Color.TRANSPARENT, 3.0, 3.0)
	var sb_grab_hl := flat_box(Color("#505a6b"), 4, 0, Color.TRANSPARENT, 3.0, 3.0)
	for sb_type in ["VScrollBar", "HScrollBar"]:
		t.set_stylebox("scroll", sb_type, sb_track)
		t.set_stylebox("grabber", sb_type, sb_grab)
		t.set_stylebox("grabber_highlight", sb_type, sb_grab_hl)
		t.set_stylebox("grabber_pressed", sb_type, sb_grab_hl)

	# Splitters
	t.set_constant("separation", "HSplitContainer", 5)
	t.set_constant("separation", "VSplitContainer", 5)

	# PopupMenu
	t.set_font_size("font_size", "PopupMenu", roundi(12.0 * s))
	t.set_color("font_color", "PopupMenu", TEXT_PRIMARY)
	t.set_color("font_hover_color", "PopupMenu", Color("#eef2f8"))
	t.set_color("font_disabled_color", "PopupMenu", TEXT_MUTED)
	t.set_color("font_separator_color", "PopupMenu", TEXT_SECONDARY)
	t.set_stylebox("panel", "PopupMenu", flat_box(BG_PANEL, 4, 1, BORDER_NORMAL, 4.0, 4.0))
	t.set_stylebox("hover", "PopupMenu", flat_box(SELECT_BG, 3, 0, Color.TRANSPARENT, 6.0, 4.0))

	# Tooltip
	t.set_font_size("font_size", "TooltipLabel", roundi(12.0 * s))
	t.set_color("font_color", "TooltipLabel", TEXT_PRIMARY)
	t.set_stylebox("panel", "TooltipPanel", flat_box(BG_HEADER, 4, 1, BORDER_STRONG, 8.0, 5.0))

	# Separators
	var hsep := StyleBoxLine.new()
	hsep.color = BORDER_SUBTLE
	hsep.thickness = 1
	t.set_stylebox("separator", "HSeparator", hsep)
	var vsep := StyleBoxLine.new()
	vsep.color = BORDER_SUBTLE
	vsep.thickness = 1
	vsep.vertical = true
	t.set_stylebox("separator", "VSeparator", vsep)

	# Dialogs
	t.set_stylebox("panel", "AcceptDialog", flat_box(BG_PANEL, 4, 1, BORDER_NORMAL, 10.0, 10.0))
	t.set_stylebox("panel", "ConfirmationDialog", flat_box(BG_PANEL, 4, 1, BORDER_NORMAL, 10.0, 10.0))

	return t
