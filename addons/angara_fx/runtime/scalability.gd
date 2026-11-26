@tool
class_name NiagaraScalability
extends RefCounted
## Project-wide scalability policy for AngaraEffect3D instances.
## Controls global spawn scaling, distance culling multiplier, mesh LOD bias offset,
## refraction toggle, and scene particle budget across quality tiers.

enum QualityTier {
	ULTRA = 0,
	HIGH = 1,
	MEDIUM = 2,
	LOW = 3,
}

const SETTING_TIER := "angara_fx/scalability/quality_tier"
const SETTING_SPAWN_SCALE := "angara_fx/scalability/spawn_rate_scale"
const SETTING_DISTANCE_SCALE := "angara_fx/scalability/distance_scale"
const SETTING_LOD_BIAS_OFFSET := "angara_fx/scalability/mesh_lod_bias_offset"
const SETTING_REFRACTION := "angara_fx/scalability/refraction_enabled"
const SETTING_PARTICLE_BUDGET := "angara_fx/scalability/max_particle_budget"

const TIER_PRESETS: Array[Dictionary] = [
	{
		"name": "Ultra",
		"spawn_rate_scale": 1.0,
		"distance_scale": 1.25,
		"mesh_lod_bias_offset": 0.0,
		"refraction_enabled": true,
		"max_particle_budget": 200000,
	},
	{
		"name": "High",
		"spawn_rate_scale": 1.0,
		"distance_scale": 1.0,
		"mesh_lod_bias_offset": 0.0,
		"refraction_enabled": true,
		"max_particle_budget": 100000,
	},
	{
		"name": "Medium",
		"spawn_rate_scale": 0.65,
		"distance_scale": 0.75,
		"mesh_lod_bias_offset": 0.5,
		"refraction_enabled": true,
		"max_particle_budget": 50000,
	},
	{
		"name": "Low",
		"spawn_rate_scale": 0.35,
		"distance_scale": 0.5,
		"mesh_lod_bias_offset": 1.25,
		"refraction_enabled": false,
		"max_particle_budget": 20000,
	},
]

static var _initialized: bool = false
static var _tier: int = QualityTier.HIGH
static var _spawn_rate_scale: float = 1.0
static var _distance_scale: float = 1.0
static var _mesh_lod_bias_offset: float = 0.0
static var _refraction_enabled: bool = true
static var _max_particle_budget: int = 100000
static var _revision: int = 0

static func _ensure_loaded() -> void:
	if _initialized:
		return
	_initialized = true
	var tier := int(ProjectSettings.get_setting(SETTING_TIER, QualityTier.HIGH))
	set_quality_tier(tier)
	if ProjectSettings.has_setting(SETTING_SPAWN_SCALE):
		_spawn_rate_scale = clampf(float(ProjectSettings.get_setting(SETTING_SPAWN_SCALE, _spawn_rate_scale)), 0.05, 2.0)
	if ProjectSettings.has_setting(SETTING_DISTANCE_SCALE):
		_distance_scale = clampf(float(ProjectSettings.get_setting(SETTING_DISTANCE_SCALE, _distance_scale)), 0.1, 4.0)
	if ProjectSettings.has_setting(SETTING_LOD_BIAS_OFFSET):
		_mesh_lod_bias_offset = maxf(float(ProjectSettings.get_setting(SETTING_LOD_BIAS_OFFSET, _mesh_lod_bias_offset)), 0.0)
	if ProjectSettings.has_setting(SETTING_REFRACTION):
		_refraction_enabled = bool(ProjectSettings.get_setting(SETTING_REFRACTION, _refraction_enabled))
	if ProjectSettings.has_setting(SETTING_PARTICLE_BUDGET):
		_max_particle_budget = maxi(int(ProjectSettings.get_setting(SETTING_PARTICLE_BUDGET, _max_particle_budget)), 1000)

static func set_quality_tier(tier: int) -> void:
	_initialized = true
	_tier = clampi(tier, QualityTier.ULTRA, QualityTier.LOW)
	var p: Dictionary = TIER_PRESETS[_tier]
	_spawn_rate_scale = float(p["spawn_rate_scale"])
	_distance_scale = float(p["distance_scale"])
	_mesh_lod_bias_offset = float(p["mesh_lod_bias_offset"])
	_refraction_enabled = bool(p["refraction_enabled"])
	_max_particle_budget = int(p["max_particle_budget"])
	_revision += 1

static func set_custom_overrides(spawn_scale: float, distance_scale: float, lod_bias_offset: float, refraction: bool, budget: int = -1) -> void:
	_initialized = true
	_spawn_rate_scale = clampf(spawn_scale, 0.05, 2.0)
	_distance_scale = clampf(distance_scale, 0.1, 4.0)
	_mesh_lod_bias_offset = maxf(lod_bias_offset, 0.0)
	_refraction_enabled = refraction
	if budget > 0:
		_max_particle_budget = maxi(budget, 1000)
	_revision += 1

static func get_quality_tier() -> int:
	_ensure_loaded()
	return _tier

static func get_tier_name(tier: int = -1) -> String:
	_ensure_loaded()
	var idx := _tier if tier < 0 else clampi(tier, QualityTier.ULTRA, QualityTier.LOW)
	return str(TIER_PRESETS[idx]["name"])

static func get_spawn_rate_scale() -> float:
	_ensure_loaded()
	return _spawn_rate_scale

static func get_distance_scale() -> float:
	_ensure_loaded()
	return _distance_scale

static func get_mesh_lod_bias_offset() -> float:
	_ensure_loaded()
	return _mesh_lod_bias_offset

static func is_refraction_enabled() -> bool:
	_ensure_loaded()
	return _refraction_enabled

static func get_max_particle_budget() -> int:
	_ensure_loaded()
	return _max_particle_budget

static func get_revision() -> int:
	_ensure_loaded()
	return _revision

static func get_profile() -> Dictionary:
	_ensure_loaded()
	return {
		"tier": _tier,
		"name": get_tier_name(),
		"spawn_rate_scale": _spawn_rate_scale,
		"distance_scale": _distance_scale,
		"mesh_lod_bias_offset": _mesh_lod_bias_offset,
		"refraction_enabled": _refraction_enabled,
		"max_particle_budget": _max_particle_budget,
		"revision": _revision,
	}
