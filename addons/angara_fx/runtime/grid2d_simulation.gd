@tool
class_name NiagaraGrid2D
extends RefCounted
## Lightweight 2D simulation grid (Wave ripples & Diffusion/Trails) that outputs a live
## Godot ImageTexture (RG = normal/gradient, B = height/density, A = 1) for surface shaders.

enum SimMode {
	WAVE = 0,
	DIFFUSION = 1,
	LOCATION_STAMP = 2,
}

var resolution: Vector2i = Vector2i(64, 64)
var world_size: Vector2 = Vector2(4.0, 4.0)
var mode: int = SimMode.WAVE
var damping: float = 0.96
var wave_speed: float = 0.45
var diffusion_rate: float = 0.15
var stamp_blend_rate: float = 5.0
var update_hz: float = 30.0
var _step_accum: float = 0.0

var _curr: PackedFloat32Array = PackedFloat32Array()
var _prev: PackedFloat32Array = PackedFloat32Array()
var _scratch: PackedFloat32Array = PackedFloat32Array()
var _rgba: PackedByteArray = PackedByteArray()
var _image: Image = null
var _texture: ImageTexture = null
var _dirty: bool = true

func _init(res: Vector2i = Vector2i(64, 64), size_m: Vector2 = Vector2(4.0, 4.0), sim_mode: int = SimMode.WAVE) -> void:
	configure(res, size_m, sim_mode)

func configure(res: Vector2i, size_m: Vector2, sim_mode: int = SimMode.WAVE) -> void:
	resolution = Vector2i(clampi(res.x, 8, 256), clampi(res.y, 8, 256))
	world_size = Vector2(maxf(size_m.x, 0.1), maxf(size_m.y, 0.1))
	mode = sim_mode
	var n := resolution.x * resolution.y
	_curr.resize(n)
	_prev.resize(n)
	_scratch.resize(n)
	_curr.fill(0.0)
	_prev.fill(0.0)
	_scratch.fill(0.0)
	_rgba.resize(n * 4)
	_rgba.fill(128)
	_image = Image.create_from_data(resolution.x, resolution.y, false, Image.FORMAT_RGBA8, _rgba)
	_texture = ImageTexture.create_from_image(_image)
	_dirty = true

func clear() -> void:
	_curr.fill(0.0)
	_prev.fill(0.0)
	_dirty = true

func splat_uv(uv: Vector2, radius_uv: float, strength: float) -> void:
	if uv.x < 0.0 or uv.x > 1.0 or uv.y < 0.0 or uv.y > 1.0:
		return
	var w := resolution.x
	var h := resolution.y
	var cx := uv.x * float(w - 1)
	var cy := uv.y * float(h - 1)
	var rx := maxi(1, int(ceilf(radius_uv * float(w))))
	var ry := maxi(1, int(ceilf(radius_uv * float(h))))
	var x0 := maxi(1, int(cx) - rx)
	var x1 := mini(w - 2, int(cx) + rx)
	var y0 := maxi(1, int(cy) - ry)
	var y1 := mini(h - 2, int(cy) + ry)
	var r_px := maxf(radius_uv * float(maxi(w, h)), 1.0)
	var inv_r2 := 1.0 / (r_px * r_px)
	for y in range(y0, y1 + 1):
		var dy := float(y) - cy
		var row := y * w
		for x in range(x0, x1 + 1):
			var dx := float(x) - cx
			var d2 := (dx * dx + dy * dy) * inv_r2
			if d2 < 1.0:
				var falloff := (1.0 - d2)
				falloff *= falloff
				var idx := row + x
				_curr[idx] = clampf(_curr[idx] + strength * falloff, -2.0, 2.0)
	_dirty = true

func splat_world(world_pos: Vector3, grid_origin: Vector3, radius_m: float, strength: float) -> void:
	var rel := world_pos - grid_origin
	var uv := Vector2(rel.x / world_size.x + 0.5, rel.z / world_size.y + 0.5)
	var r_uv := radius_m / maxf(world_size.x, world_size.y)
	splat_uv(uv, r_uv, strength)

func sample_world(world_pos: Vector3, grid_origin: Vector3) -> Vector3:
	var rel := world_pos - grid_origin
	var u := clampf(rel.x / world_size.x + 0.5, 0.0, 1.0)
	var v := clampf(rel.z / world_size.y + 0.5, 0.0, 1.0)
	var w := resolution.x
	var h := resolution.y
	var x := clampi(int(roundf(u * float(w - 1))), 1, w - 2)
	var y := clampi(int(roundf(v * float(h - 1))), 1, h - 2)
	var idx := y * w + x
	var val := _curr[idx]
	var gx := (_curr[idx + 1] - _curr[idx - 1]) * 0.5
	var gy := (_curr[idx + w] - _curr[idx - w]) * 0.5
	return Vector3(gx, gy, val)

func clear_stamps() -> void:
	_scratch.fill(0.0)

func stamp_uv(uv: Vector2, radius_uv: float, strength: float = 1.0) -> void:
	if uv.x < 0.0 or uv.x > 1.0 or uv.y < 0.0 or uv.y > 1.0:
		return
	var w := resolution.x
	var h := resolution.y
	var cx := uv.x * float(w - 1)
	var cy := uv.y * float(h - 1)
	var rx := maxi(1, int(ceilf(radius_uv * float(w))))
	var ry := maxi(1, int(ceilf(radius_uv * float(h))))
	var x0 := maxi(1, int(cx) - rx)
	var x1 := mini(w - 2, int(cx) + rx)
	var y0 := maxi(1, int(cy) - ry)
	var y1 := mini(h - 2, int(cy) + ry)
	var r_px := maxf(radius_uv * float(maxi(w, h)), 1.0)
	var inv_r := 1.0 / r_px
	for y in range(y0, y1 + 1):
		var dy := float(y) - cy
		var row := y * w
		for x in range(x0, x1 + 1):
			var dx := float(x) - cx
			var dist := sqrt(dx * dx + dy * dy) * inv_r
			if dist < 1.0:
				var falloff := smoothstep(1.0, 0.0, dist)
				var idx := row + x
				_scratch[idx] = clampf(_scratch[idx] + strength * falloff, 0.0, 1.5)

func stamp_world(world_pos: Vector3, grid_origin: Vector3, radius_m: float, strength: float = 1.0) -> void:
	var rel := world_pos - grid_origin
	var uv := Vector2(rel.x / world_size.x + 0.5, rel.z / world_size.y + 0.5)
	var r_uv := radius_m / maxf(world_size.x, world_size.y)
	stamp_uv(uv, r_uv, strength)

func step(dt: float = 0.016667) -> void:
	if mode == SimMode.LOCATION_STAMP:
		var interval_dt := (1.0 / update_hz) if update_hz > 0.0 else dt
		if update_hz > 0.0:
			_step_accum += maxf(dt, 0.0)
			if _step_accum < interval_dt:
				return
			_step_accum = fmod(_step_accum, interval_dt)
		var alpha := clampf(interval_dt * maxf(stamp_blend_rate, 0.5), 0.0, 1.0)
		_curr = NBNativeRuntimeOperations.grid2d_step_stamp(_prev, _scratch, alpha)
		_prev = _curr
		_dirty = true
		_upload_texture()
		return
	if update_hz > 0.0:
		_step_accum += maxf(dt, 0.0)
		var interval := 1.0 / update_hz
		if _step_accum < interval:
			return
		_step_accum = fmod(_step_accum, interval)
	var w := resolution.x
	var h := resolution.y
	if mode == SimMode.WAVE:
		var c2 := clampf(wave_speed, 0.05, 0.49)
		var damp := clampf(damping, 0.5, 0.999)
		var nxt := NBNativeRuntimeOperations.grid2d_step_wave(_curr, _prev, w, h, c2, damp)
		_prev = _curr
		_curr = nxt
	else:
		var diff := clampf(diffusion_rate, 0.0, 0.24)
		var damp := clampf(damping, 0.5, 0.999)
		_curr = NBNativeRuntimeOperations.grid2d_step_diffusion(_curr, w, h, diff, damp)
	_dirty = true
	_upload_texture()

func _upload_texture() -> void:
	if not _dirty or _texture == null:
		return
	var w := resolution.x
	var h := resolution.y
	_rgba = NBNativeRuntimeOperations.grid2d_pack_rgba(_curr, w, h)
	_image.set_data(w, h, false, Image.FORMAT_RGBA8, _rgba)
	_texture.update(_image)
	_dirty = false

func get_texture() -> ImageTexture:
	if _dirty:
		_upload_texture()
	return _texture

func get_peak_amplitude() -> float:
	var m := 0.0
	for v in _curr:
		var a := absf(v)
		if a > m:
			m = a
	return m
