@tool
extends RefCounted
## Common studio surfaces, text, controls and semantic icons for both editor plugins.

const SPACE_XS := 4
const SPACE_SM := 8
const SPACE_MD := 12
const SPACE_LG := 16
const RADIUS := 5
const BODY := 13
const CAPTION := 12
const HEADING := 15

const BG_DEEP := Color("#10141b")
const BG_CANVAS := Color("#141922")
const BG_RECESSED := Color("#1a202a")
const BG_PANEL := Color("#1e2530")
const BG_HEADER := Color("#232c39")
const BG_ELEVATED := Color("#2a3544")
const BG_INPUT := Color("#2b3645")
const BG_HOVER := Color("#334255")
const BG_PRESSED := Color("#263f59")

const BORDER_SUBTLE := Color("#303b4b")
const BORDER_NORMAL := Color("#3c4a5e")
const BORDER_STRONG := Color("#53667f")
const BORDER_FOCUS := Color("#7abeff")
const TEXT_PRIMARY := Color("#edf2fa")
const TEXT_SECONDARY := Color("#b9c6d9")
const TEXT_MUTED := Color("#9baec6")

const CAT_SYSTEM := Color("#75c6ff")
const CAT_SYSTEM_BG := Color("#20344b")
const CAT_SYSTEM_BORDER := Color("#426488")
const CAT_EMITTER := Color("#9cb6e7")
const CAT_EMITTER_BG := Color("#222d41")
const CAT_EMITTER_BORDER := Color("#465677")
const CAT_PARTICLE := Color("#81cfbe")
const CAT_PARTICLE_BG := Color("#1d3539")
const CAT_PARTICLE_BORDER := Color("#34645e")
const CAT_RENDER := Color("#c3aff5")
const CAT_RENDER_BG := Color("#302d45")
const CAT_RENDER_BORDER := Color("#635786")

const SELECT_BG := Color("#25476b")
const SELECT_BORDER := Color("#529fe9")
const SELECT_ACCENT := Color("#7ac4ff")
const PRIMARY := Color("#72baff")
const ON_PRIMARY := Color("#0e2035")
const ISOLATED := Color("#ffd18b")
const STATUS_WARN := Color("#ffcc81")
const STATUS_ERROR := Color("#ff939b")
const STATUS_OK := Color("#78dfb3")

const AXIS_X := Color("#f8999d")
const AXIS_Y := Color("#8cd9af")
const AXIS_Z := Color("#8ec7ff")
const AXIS_W := TEXT_SECONDARY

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
	"brand": '<path d="M1 13Q7 13 10.5 2.5M5 14Q10 14 13.5 6.5" fill="none" stroke="%COLOR%" stroke-width="1.5" stroke-linecap="round"/><path d="M4.5 1.5L5.4 4.2 8 5 5.4 5.9 4.5 8.5 3.7 5.9 1 5 3.7 4.2Z" fill="%COLOR%"/><circle cx="13.5" cy="2" r="1.35" fill="%COLOR%"/><circle cx="13.5" cy="12.5" r="1.2" fill="%COLOR%"/>',
	"import": '<path d="M8 1.8v8.7m-3.5-3.4L8 10.6l3.5-3.5M2.3 10v3a1 1 0 0 0 1 1h9.4a1 1 0 0 0 1-1v-3" fill="none" stroke="%COLOR%" stroke-width="1.6" stroke-linejoin="round" stroke-linecap="round"/>',
	"step_back": '<rect x="10.8" y="3.2" width="2.2" height="9.6" rx="0.5" fill="%COLOR%"/><path d="M9.2 3.2v9.6L2.5 8z" fill="%COLOR%"/>',
	"hidden": '<path d="M2 2l12 12M3.8 5.3A9 9 0 0 0 1.5 8s2.3 4.2 6.5 4.2c.9 0 1.7-.2 2.5-.5M6.5 4A8.1 8.1 0 0 1 14.5 8L13 10" fill="none" stroke="%COLOR%" stroke-width="1.5" stroke-linecap="round"/>',
	"chevron_left": '<path d="M10 4L6 8l4 4" fill="none" stroke="%COLOR%" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round"/>',
	"more": '<g fill="%COLOR%"><circle cx="3" cy="8" r="1.4"/><circle cx="8" cy="8" r="1.4"/><circle cx="13" cy="8" r="1.4"/></g>',
	"sliders": '<path d="M2 4.5h12M2 11.5h12" stroke="%COLOR%" stroke-width="1.4" stroke-linecap="round"/><circle cx="6" cy="4.5" r="2.3" fill="%COLOR%"/><circle cx="10" cy="11.5" r="2.3" fill="%COLOR%"/>',
	"texture": '<rect x="1.5" y="2" width="13" height="12" rx="2" fill="none" stroke="%COLOR%" stroke-width="1.3"/><path d="M2 11l3-3 3 3 3-4 3 4" fill="none" stroke="%COLOR%" stroke-width="1.4"/><circle cx="6" cy="5.5" r="1.4" fill="%COLOR%"/>',
	"check": '<rect x="1" y="1" width="14" height="14" rx="4" fill="%COLOR%" fill-opacity=".18"/><path d="m4.4 8 2.3 2.35L11.7 5.5" fill="none" stroke="%COLOR%" stroke-width="1.65" stroke-linecap="round" stroke-linejoin="round"/>',
	"unchecked": '<rect x="1.8" y="1.8" width="12.4" height="12.4" rx="3.3" fill="none" stroke="%COLOR%" stroke-width="1.25"/>',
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
	radius: int = RADIUS,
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

static var _numbers: SystemFont
static var _heading: FontVariation

static func numbers() -> Font:
	if _numbers == null:
		_numbers = SystemFont.new()
		_numbers.font_names = PackedStringArray(["JetBrains Mono", "Cascadia Mono", "Consolas", "Menlo", "DejaVu Sans Mono", "monospace"])
	return _numbers

static func semibold() -> Font:
	if _heading == null:
		_heading = FontVariation.new()
		_heading.base_font = ThemeDB.fallback_font
		_heading.variation_embolden = 0.45
	return _heading

static func heading(control: Control, pixels: int = HEADING) -> void:
	control.add_theme_font_override("font", semibold())
	control.add_theme_font_size_override("font_size", pixels)

static func numeric(control: Control, pixels: int = BODY) -> void:
	var input: Control = control.get_line_edit() if control is SpinBox else control
	input.add_theme_font_override("font", numbers())
	input.add_theme_font_size_override("font_size", pixels)

static func node_card_style(_is_system: bool, is_selected: bool, is_isolated: bool, is_disabled: bool) -> StyleBoxFlat:
	var edge := ISOLATED if is_isolated else (SELECT_BORDER if is_selected else BORDER_NORMAL)
	var sb := flat_box(BG_RECESSED if is_disabled else BG_PANEL, 6, 1, edge, 1, 1)
	sb.content_margin_bottom = 5
	sb.shadow_color = Color(0, 0, 0, 0.16)
	sb.shadow_size = 4
	sb.shadow_offset = Vector2(0, 2)
	return sb

static func node_header_style(is_system: bool, is_selected: bool, is_disabled: bool) -> StyleBoxFlat:
	var bg := BG_RECESSED if is_disabled else (CAT_SYSTEM_BG if is_system else BG_ELEVATED)
	var sb := flat_box(SELECT_BG if is_selected else bg, RADIUS, 0, Color.TRANSPARENT, 8, 6)
	sb.corner_radius_bottom_left = 0
	sb.corner_radius_bottom_right = 0
	return sb

static func stage_header_style(_accent: Color, selected: bool) -> StyleBoxFlat:
	var sb := flat_box(SELECT_BG if selected else BG_HEADER, 4, 0, Color.TRANSPARENT, 4, 2)
	sb.border_width_top = 1
	sb.border_color = SELECT_BORDER if selected else BORDER_SUBTLE
	return sb

static func module_row_style(_accent: Color, selected: bool, hovered: bool = false) -> StyleBoxFlat:
	var bg := SELECT_BG if selected else (BG_HOVER if hovered else Color.TRANSPARENT)
	var sb := flat_box(bg, 4, 0, Color.TRANSPARENT, 6, 2)
	if selected:
		sb.border_width_left = 3
		sb.border_color = SELECT_ACCENT
	return sb

static func badge_style(bg: Color, border_col: Color = Color.TRANSPARENT, radius: int = 4, pad_x: float = 8, pad_y: float = 3) -> StyleBoxFlat:
	return flat_box(bg, radius, 1 if border_col.a > 0 else 0, border_col, pad_x, pad_y)

static func badge(label: Label, ink: Color = TEXT_SECONDARY, bg: Color = BG_ELEVATED) -> void:
	label.add_theme_stylebox_override("normal", badge_style(bg))
	label.add_theme_color_override("font_color", ink)
	label.add_theme_font_size_override("font_size", CAPTION)
	label.vertical_alignment = VERTICAL_ALIGNMENT_CENTER

static func focus_ring() -> StyleBoxFlat:
	return flat_box(Color.TRANSPARENT, RADIUS, 1, BORDER_FOCUS, 0, 0)

static func apply_ghost_button(button: Button, hover_bg: Color = BG_HOVER, pad_x: float = 8, pad_y: float = 5) -> void:
	for state in ["normal", "disabled", "hover", "pressed", "hover_pressed"]:
		var fill := hover_bg if state == "hover" else (SELECT_BG if state.ends_with("pressed") else Color.TRANSPARENT)
		button.add_theme_stylebox_override(state, flat_box(fill, RADIUS, 0, Color.TRANSPARENT, pad_x, pad_y))
	button.add_theme_stylebox_override("focus", focus_ring())

static func apply_pill_button(button: Button, bg: Color, border_col: Color = BORDER_NORMAL, pad_x: float = 8, pad_y: float = 4) -> void:
	var edge := 0 if border_col.a == 0 else 1
	button.add_theme_stylebox_override("normal", flat_box(bg, RADIUS, edge, border_col, pad_x, pad_y))
	button.add_theme_stylebox_override("hover", flat_box(bg.lightened(0.055), RADIUS, edge, border_col.lightened(0.08), pad_x, pad_y))
	button.add_theme_stylebox_override("pressed", flat_box(SELECT_BG, RADIUS, edge, SELECT_BORDER, pad_x, pad_y))
	button.add_theme_stylebox_override("hover_pressed", flat_box(SELECT_BG.lightened(0.05), RADIUS, edge, SELECT_BORDER, pad_x, pad_y))
	button.add_theme_stylebox_override("disabled", flat_box(BG_RECESSED, RADIUS, edge, BORDER_SUBTLE, pad_x, pad_y))
	button.add_theme_stylebox_override("focus", focus_ring())

static func apply_primary(button: Button, pad_x: float = 12, pad_y: float = 6) -> void:
	button.flat = false
	button.add_theme_font_override("font", semibold())
	for state in ["normal", "hover", "pressed", "hover_pressed", "disabled"]:
		var color := PRIMARY
		if state == "hover":
			color = PRIMARY.lightened(0.14)
		elif state.ends_with("pressed"):
			color = PRIMARY.darkened(0.12)
		elif state == "disabled":
			color = BG_ELEVATED
		button.add_theme_stylebox_override(state, flat_box(color, RADIUS, 0, Color.TRANSPARENT, pad_x, pad_y))
		var font_key: String = "font_color" if state == "normal" else "font_%s_color" % state
		button.add_theme_color_override(font_key, TEXT_MUTED if state == "disabled" else ON_PRIMARY)
	button.add_theme_color_override("font_focus_color", ON_PRIMARY)
	button.add_theme_stylebox_override("focus", flat_box(Color.TRANSPARENT, RADIUS, 2, Color.WHITE, 0, 0))

static func build_workspace_theme(editor_scale: float = 1.0) -> Theme:
	var t := Theme.new()
	var s := maxf(editor_scale, 1.0)
	t.default_font_size = roundi(BODY * s)
	t.default_base_scale = s
	for type in ["Label", "LineEdit", "Button", "MenuButton", "OptionButton", "CheckBox", "CheckButton", "TextEdit", "TabContainer", "TabBar", "PopupMenu", "Tree", "ItemList"]:
		t.set_font_size("font_size", type, roundi(BODY * s))
		t.set_color("font_color", type, TEXT_PRIMARY)
		t.set_color("font_hover_color", type, Color.WHITE)
		t.set_color("font_focus_color", type, TEXT_PRIMARY)
		t.set_color("font_pressed_color", type, Color.WHITE)
		t.set_color("font_hover_pressed_color", type, Color.WHITE)
		t.set_color("font_disabled_color", type, Color("#8192a8"))
		t.set_color("font_selected_color", type, Color.WHITE)
		t.set_color("selection_color", type, SELECT_BG)
		t.set_stylebox("focus", type, focus_ring())

	for type in ["Button", "MenuButton", "OptionButton"]:
		t.set_constant("h_separation", type, roundi(6 * s))
		var px := 8 * s
		var py := 5 * s
		t.set_stylebox("normal", type, flat_box(BG_INPUT if type == "OptionButton" else BG_ELEVATED, RADIUS, 0, Color.TRANSPARENT, px, py))
		t.set_stylebox("hover", type, flat_box(BG_HOVER, RADIUS, 0, Color.TRANSPARENT, px, py))
		t.set_stylebox("pressed", type, flat_box(SELECT_BG, RADIUS, 0, Color.TRANSPARENT, px, py))
		t.set_stylebox("hover_pressed", type, flat_box(SELECT_BG.lightened(0.05), RADIUS, 0, Color.TRANSPARENT, px, py))
		t.set_stylebox("disabled", type, flat_box(BG_RECESSED, RADIUS, 0, Color.TRANSPARENT, px, py))
	t.set_icon("arrow", "OptionButton", icon("chevron_down", TEXT_SECONDARY, roundi(14 * s)))
	for type in ["CheckBox", "CheckButton"]:
		for state in ["normal", "pressed", "disabled", "hover", "hover_pressed"]:
			var fill := Color(1, 1, 1, 0.055) if state.begins_with("hover") else Color.TRANSPARENT
			t.set_stylebox(state, type, flat_box(fill, 4, 0, Color.TRANSPARENT, 2, 2))
		t.set_constant("h_separation", type, 6)
	for key in ["checked", "unchecked", "checked_disabled", "unchecked_disabled"]:
		var ink := TEXT_MUTED if key.ends_with("disabled") or key.begins_with("un") else SELECT_ACCENT
		t.set_icon(key, "CheckBox", icon("unchecked" if key.begins_with("un") else "check", ink, roundi(16 * s)))

	for type in ["LineEdit", "TextEdit"]:
		t.set_color("font_placeholder_color", type, TEXT_MUTED)
		t.set_color("font_readonly_color", type, TEXT_SECONDARY)
		t.set_color("caret_color", type, SELECT_ACCENT)
		t.set_color("background_color", type, Color.TRANSPARENT)
		t.set_stylebox("normal", type, flat_box(BG_INPUT, RADIUS, 1, BORDER_NORMAL, 8 * s, 5 * s))
		t.set_stylebox("read_only", type, flat_box(BG_RECESSED, RADIUS, 1, BORDER_SUBTLE, 8 * s, 5 * s))
	for type in ["PanelContainer", "Panel"]:
		t.set_stylebox("panel", type, flat_box(BG_PANEL, RADIUS, 0, Color.TRANSPARENT, 0, 0))

	for type in ["TabContainer", "TabBar"]:
		t.set_color("font_unselected_color", type, TEXT_SECONDARY)
		t.set_color("font_hovered_color", type, Color.WHITE)
		t.set_stylebox("panel", type, flat_box(BG_PANEL, 4, 0, Color.TRANSPARENT, 8 * s, 8 * s))
		t.set_stylebox("tabbar_background", type, flat_box(BG_RECESSED, 4, 0, Color.TRANSPARENT, 4, 0))
		for state in ["tab_selected", "tab_unselected", "tab_hovered", "tab_disabled"]:
			var fill := BG_HEADER if state == "tab_selected" else (BG_ELEVATED if state == "tab_hovered" else Color.TRANSPARENT)
			var tab := flat_box(fill, 0, 0, Color.TRANSPARENT, 12 * s, 7 * s)
			if state == "tab_selected":
				tab.border_width_bottom = 2
				tab.border_color = SELECT_ACCENT
			t.set_stylebox(state, type, tab)
		t.set_stylebox("tab_focus", type, focus_ring())

	for type in ["VScrollBar", "HScrollBar"]:
		t.set_stylebox("scroll", type, flat_box(BG_RECESSED, 4, 0, Color.TRANSPARENT, 4, 4))
		t.set_stylebox("grabber", type, flat_box(BORDER_STRONG, 4, 0, Color.TRANSPARENT, 4, 4))
		t.set_stylebox("grabber_highlight", type, flat_box(TEXT_MUTED, 4))
		t.set_stylebox("grabber_pressed", type, flat_box(SELECT_BORDER, 4))
	for type in ["HSplitContainer", "VSplitContainer", "SplitContainer"]:
		t.set_constant("separation", type, 6)
	for type in ["ItemList", "Tree"]:
		t.set_stylebox("panel", type, flat_box(BG_RECESSED, RADIUS, 0, Color.TRANSPARENT, 8, 8))
		t.set_stylebox("selected", type, flat_box(SELECT_BG, RADIUS))
		t.set_stylebox("selected_focus", type, flat_box(SELECT_BG, RADIUS))
		t.set_constant("v_separation", type, 6)
	t.set_color("font_separator_color", "PopupMenu", TEXT_MUTED)
	t.set_stylebox("panel", "PopupMenu", flat_box(BG_HEADER, 6, 1, BORDER_NORMAL, 6, 6))
	t.set_stylebox("hover", "PopupMenu", flat_box(SELECT_BG, 4, 0, Color.TRANSPARENT, 8, 4))
	t.set_constant("v_separation", "PopupMenu", 8)
	for type in ["HSeparator", "VSeparator"]:
		var separator := StyleBoxLine.new()
		separator.color = BORDER_NORMAL
		separator.thickness = 1
		separator.vertical = type == "VSeparator"
		t.set_stylebox("separator", type, separator)
	for type in ["AcceptDialog", "ConfirmationDialog"]:
		t.set_stylebox("panel", type, flat_box(BG_PANEL, 6, 1, BORDER_NORMAL, 12, 12))
	return t
