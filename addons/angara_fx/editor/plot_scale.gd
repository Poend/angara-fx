@tool
extends RefCounted
## Shared scale for the timeline ruler and curve axes.

static func interval(span: float, pixels: float, spacing: float) -> float:
	var raw := maxf(absf(span), 0.000001) / maxf(1.0, floorf(pixels / spacing))
	var unit := pow(10.0, floorf(log(raw) / log(10.0)))
	for factor in [1.0, 2.0, 5.0]:
		if unit * factor >= raw:
			return unit * factor
	return unit * 10.0

static func label(value: float, step: float) -> String:
	if absf(value) < step * 0.00001:
		return "0"
	if absf(value) >= 1000000.0 or absf(value) < 0.0001:
		var scale := floori(log(absf(value)) / log(10.0))
		return "%se%d" % [String.num(value / pow(10.0, scale), 2), scale]
	return String.num(value, clampi(ceili(-log(step) / log(10.0)), 0, 5))

static func width(font: Font, value: String, pixels: int) -> float:
	return ceilf(font.get_string_size(value, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels).x)
