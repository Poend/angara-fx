@tool
class_name NiagaraEffectPool
extends Node3D

## Lightweight reusable object pool for AngaraEffect3D instances.
## Avoids scene-tree allocation & shader/GPU pipeline teardown during rapid spawn/despawn.
## Works seamlessly with both standalone effects (via fast_reset_for_pool) and shared_simulation_enabled effects.

const EffectPlayerScript = preload("res://addons/angara_fx/runtime/effect_player.gd")
const SharedEffectBank = preload("res://addons/angara_fx/runtime/shared_effect_bank.gd")

@export var effect: Resource
@export var effect_scene: PackedScene
@export_range(0, 512, 1) var initial_pool_size: int = 0
@export_range(1, 1024, 1) var max_pool_size: int = 128
@export var shared_simulation_enabled: bool = false
@export_range(1, 8, 1) var shared_simulation_variants: int = 3
@export var prewarm_shared_bank: bool = true
@export_range(0.05, 4.0, 0.05) var mesh_lod_bias: float = 0.5

var _idle: Array[Node3D] = []
var _active: Array[Node3D] = []
var _total_acquired: int = 0
var _total_created: int = 0

func _ready() -> void:
	if Engine.is_editor_hint():
		return
	if initial_pool_size > 0:
		prewarm(initial_pool_size)

func prewarm(count: int) -> void:
	if shared_simulation_enabled and prewarm_shared_bank and is_inside_tree():
		var eff_res := _resolve_effect_resource()
		if eff_res != null:
			SharedEffectBank.prewarm(get_tree(), eff_res, shared_simulation_variants, {}, 1, 0, 0, mesh_lod_bias, false)
	var target := mini(count, max_pool_size)
	while (_idle.size() + _active.size()) < target:
		var inst := _create_instance()
		if inst == null:
			break
		inst.visible = false
		inst.set("playing", false)
		_idle.append(inst)

func acquire(global_xform: Transform3D, user_params: Dictionary = {}) -> Node3D:
	var inst: Node3D = null
	while not _idle.is_empty():
		var cand: Node3D = _idle.pop_back()
		if is_instance_valid(cand):
			inst = cand
			break
	if inst == null:
		inst = _create_instance()
		if inst == null:
			return null
	if not user_params.is_empty():
		inst.set("user_parameters", user_params.duplicate(true))
	inst.global_transform = global_xform
	inst.visible = true
	inst.set("playing", true)
	if not bool(inst.get("_shared_follower_active")):
		if inst.has_method("fast_reset_for_pool"):
			inst.call("fast_reset_for_pool")
		else:
			inst.call("restart")
	_active.append(inst)
	_total_acquired += 1
	return inst

func release(inst: Node3D) -> void:
	if inst == null or not is_instance_valid(inst):
		return
	var idx := _active.find(inst)
	if idx >= 0:
		_active.remove_at(idx)
	inst.visible = false
	inst.set("playing", false)
	if (_idle.size() + _active.size()) < max_pool_size:
		_idle.append(inst)
	else:
		inst.queue_free()

func release_all() -> void:
	var copy := _active.duplicate()
	for inst: Node3D in copy:
		release(inst)

func get_statistics() -> Dictionary:
	return {
		"active": _active.size(),
		"idle": _idle.size(),
		"total_created": _total_created,
		"total_acquired": _total_acquired,
		"shared_simulation_enabled": shared_simulation_enabled,
	}

func _resolve_effect_resource() -> Resource:
	if effect != null:
		return effect
	if effect_scene != null:
		var probe := effect_scene.instantiate()
		var res: Resource = probe.get("effect") as Resource if probe != null else null
		if probe != null:
			probe.free()
		return res
	return null

func _create_instance() -> Node3D:
	var inst: Node3D = null
	if effect_scene != null:
		inst = effect_scene.instantiate() as Node3D
	elif effect != null:
		inst = EffectPlayerScript.new() as Node3D
		inst.set("effect", effect)
	if inst == null:
		return null
	inst.set("shared_simulation_enabled", shared_simulation_enabled)
	inst.set("shared_simulation_variants", shared_simulation_variants)
	inst.set("mesh_lod_bias", mesh_lod_bias)
	inst.set("autoplay", true)
	inst.set("playing", false)
	inst.visible = false
	add_child(inst)
	_total_created += 1
	return inst
