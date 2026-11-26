@tool
class_name AngaraSharedEffectBank
extends Node3D

## Manages shared master simulations and hardware-instanced MultiMesh rendering
## for AngaraEffect3D nodes with `shared_simulation_enabled = true`.
## Simulates only K phase-offset master copies per (effect, user_parameters, render settings)
## and renders 100+ followers in a handful of batched MultiMesh draw calls.

const BANK_NODE_NAME := "_AngaraSharedEffectBank"
const MAX_SHARED_REFRACTION_PER_SLOT := 2
const DEFAULT_CROWD_REFRACTION_DISTANCE := 40.0
const PHASE_WARMUP_BUDGET_SEC := 0.034

static var _auto_instancing_enabled: bool = false
static var _auto_instancing_variants: int = 3
static var _idle_group_ttl_seconds: float = 0.0
static var _bank_by_host: Dictionary = {} # host instance ID -> WeakRef
static var _opt_comp_shader_cache: Dictionary = {} # String key -> Shader

var _groups: Dictionary = {} # key: String -> Dictionary
var _follower_to_entry: Dictionary = {} # instance_id: int -> Dictionary {"key": String, "slot": int}
var _host_id: int = 0
var _last_refr_pass: WeakRef = null

static func set_idle_group_ttl(seconds: float) -> void:
	_idle_group_ttl_seconds = maxf(0.0, seconds)

static func get_idle_group_ttl() -> float:
	return _idle_group_ttl_seconds

func flush_idle_groups() -> void:
	var dead: Array[String] = []
	for key_var: Variant in _groups.keys():
		var key: String = str(key_var)
		var group: Dictionary = _groups[key]
		var any_left := false
		for s: Dictionary in group["slots"]:
			for f_var: Variant in (s["followers"] as Array):
				if is_instance_valid(f_var):
					any_left = true
					break
			if any_left:
				break
		if not any_left and not bool(group.get("prewarmed", false)):
			dead.append(key)
	for dk: String in dead:
		_dispose_group(_groups[dk])
		_groups.erase(dk)

static func prewarm(tree: SceneTree, effect_res: Resource, variants: int = 3, user_parameters: Dictionary = {}, render_layers: int = 1, cast_shadow: int = 0, render_priority_offset: int = 0, mesh_lod_bias: float = 0.5, prefer_gpu_simulation: bool = false) -> void:
	if tree == null or effect_res == null:
		return
	var bank := get_or_create(tree, true)
	if bank == null:
		return
	bank.call("_prewarm_group", effect_res, clampi(variants, 1, 8), user_parameters, render_layers, cast_shadow, render_priority_offset, mesh_lod_bias, prefer_gpu_simulation)

static func clear_prewarmed(tree: SceneTree, effect_res: Resource = null) -> void:
	var bank := find_existing(tree)
	if bank == null:
		return
	bank.call("_clear_prewarmed_groups", effect_res)

## Declarative batch prewarm (ideal for loading screens).
## Each entry can be a Resource, a "res://..." path String, or a Dictionary with keys:
## "effect" (Resource or path), "variants", "user_parameters", "render_layers",
## "cast_shadow", "render_priority_offset", "mesh_lod_bias", "prefer_gpu_simulation".
static func prewarm_batch(tree: SceneTree, entries: Array) -> int:
	if tree == null or entries.is_empty():
		return 0
	var count := 0
	for item: Variant in entries:
		var eff_res: Resource = null
		var variants: int = 3
		var params: Dictionary = {}
		var layers: int = 1
		var shadow: int = 0
		var prio: int = 0
		var lod: float = 0.5
		var prefer_gpu: bool = false
		if item is Resource:
			eff_res = item as Resource
		elif item is String:
			eff_res = load(item as String) as Resource
		elif item is Dictionary:
			var d: Dictionary = item as Dictionary
			var ev: Variant = d.get("effect")
			eff_res = (ev as Resource) if ev is Resource else (load(str(ev)) as Resource if ev is String else null)
			variants = int(d.get("variants", 3))
			params = d.get("user_parameters", {}) as Dictionary
			layers = int(d.get("render_layers", 1))
			shadow = int(d.get("cast_shadow", 0))
			prio = int(d.get("render_priority_offset", 0))
			lod = float(d.get("mesh_lod_bias", 0.5))
			prefer_gpu = bool(d.get("prefer_gpu_simulation", false))
		if eff_res != null:
			prewarm(tree, eff_res, variants, params, layers, shadow, prio, lod, prefer_gpu)
			count += 1
	return count

## Prewarms all effects declared in ProjectSettings["angara_fx/prewarm_effects"].
static func prewarm_from_project_settings(tree: SceneTree) -> int:
	if tree == null or not ProjectSettings.has_setting("angara_fx/prewarm_effects"):
		return 0
	var setting: Variant = ProjectSettings.get_setting("angara_fx/prewarm_effects", [])
	if setting is Array:
		return prewarm_batch(tree, setting as Array)
	return 0

## Seamlessly re-buckets a shared follower if its user_parameters or render settings changed.
static func resync_follower(follower: Node3D) -> void:
	if follower == null or not is_instance_valid(follower) or not follower.is_inside_tree():
		return
	var bank := for_player(follower)
	if bank != null:
		bank.call("_resync_follower", follower)

func _prewarm_group(effect_res: Resource, variants: int, params: Dictionary, render_layers: int, cast_shadow: int, render_priority_offset: int, mesh_lod_bias: float, prefer_gpu_simulation: bool) -> void:
	var eff_id: int = effect_res.get_instance_id()
	var lod_val: int = int(round(mesh_lod_bias * 20.0))
	var prefer_gpu: int = 1 if prefer_gpu_simulation else 0
	var key := "%d|%d|%d|%d|%d|%d|%d|%d" % [eff_id, params.hash(), variants, render_layers, cast_shadow, render_priority_offset, lod_val, prefer_gpu]
	var group: Dictionary
	if _groups.has(key):
		group = _groups[key]
	else:
		group = {
			"key": key,
			"effect": effect_res,
			"user_parameters": params.duplicate(true),
			"variants": variants,
			"render_layers": render_layers,
			"cast_shadow": cast_shadow,
			"render_priority_offset": render_priority_offset,
			"mesh_lod_bias": mesh_lod_bias,
			"prefer_gpu_simulation": prefer_gpu_simulation,
			"next_slot": 0,
			"slots": [],
			"idle_since": -1.0,
			"prewarmed": true,
		}
		_groups[key] = group
	group["prewarmed"] = true
	var player_script: Script = load("res://addons/angara_fx/runtime/effect_player.gd") as Script
	var slots: Array = group["slots"]
	while slots.size() < variants:
		var slot: Dictionary = _create_slot_with_script(group, slots.size(), player_script)
		var m: Node3D = slot["master"] as Node3D
		if float(slot.get("phase_remaining", 0.0)) > 0.001 and m.is_inside_tree():
			m.call("advance", float(slot["phase_remaining"]))
			slot["phase_remaining"] = 0.0
			m.call("_apply_render_settings")
		m.set("playing", false)
		slots.append(slot)

func _clear_prewarmed_groups(effect_res: Resource = null) -> void:
	var dead: Array[String] = []
	for key_var: Variant in _groups.keys():
		var key: String = str(key_var)
		var group: Dictionary = _groups[key]
		if not bool(group.get("prewarmed", false)):
			continue
		if effect_res != null and group.get("effect") != effect_res:
			continue
		group["prewarmed"] = false
		var any_left := false
		for s: Dictionary in group["slots"]:
			if not (s["followers"] as Array).is_empty():
				any_left = true
				break
		if not any_left:
			dead.append(key)
	for dk: String in dead:
		_dispose_group(_groups[dk])
		_groups.erase(dk)

static func configure_auto_instancing(enabled: bool, variants: int = 3) -> void:
	_auto_instancing_enabled = enabled
	_auto_instancing_variants = clampi(variants, 1, 8)

static func is_auto_instancing_enabled() -> bool:
	return _auto_instancing_enabled

static func get_auto_instancing_variants() -> int:
	return _auto_instancing_variants

static func get_or_create(tree: SceneTree, immediate: bool = false) -> Node3D:
	return _bank_for_host(tree.root, true, immediate) if tree != null else null

static func find_existing(tree: SceneTree) -> Node3D:
	return _bank_for_host(tree.root, false) if tree != null else null

static func for_player(player: Node3D, create: bool = false) -> Node3D:
	if not player.is_inside_tree():
		return null
	if Engine.is_editor_hint():
		# An edited scene can leave the tree and return when switching tabs.
		# Its bank belongs to that scene and must never be packed into it.
		var host: Node = player.owner if player.owner != null else player
		while host.owner != null:
			host = host.owner
		return _bank_for_host(host, create)
	return _bank_for_host(player.get_tree().root, create)

static func _bank_for_host(host: Node, create: bool, immediate: bool = false) -> Node3D:
	if host == null:
		return null
	var id := host.get_instance_id()
	var reference: WeakRef = _bank_by_host.get(id)
	var bank: Node3D = reference.get_ref() as Node3D if reference != null else null
	if is_instance_valid(bank):
		return bank
	bank = host.get_node_or_null(BANK_NODE_NAME) as Node3D
	if bank != null and bank.has_method("register_follower"):
		_bank_by_host[id] = weakref(bank)
		return bank
	if not create:
		return null
	var script_res: Script = load("res://addons/angara_fx/runtime/shared_effect_bank.gd")
	bank = script_res.new()
	bank.name = BANK_NODE_NAME
	bank.top_level = true
	bank.set("_host_id", id)
	bank.process_priority = 100
	_bank_by_host[id] = weakref(bank)
	if immediate:
		host.add_child(bank, false, Node.INTERNAL_MODE_BACK if Engine.is_editor_hint() else Node.INTERNAL_MODE_DISABLED)
	else:
		_attach_bank.call_deferred(weakref(host), bank)
	return bank

static func _attach_bank(host_ref: WeakRef, bank: Node3D) -> void:
	var host: Node = host_ref.get_ref()
	if host != null:
		host.add_child(bank, false, Node.INTERNAL_MODE_BACK if Engine.is_editor_hint() else Node.INTERNAL_MODE_DISABLED)
	else:
		_bank_by_host.erase(bank.get("_host_id"))
		bank.free()

func _ready() -> void:
	process_priority = 100
	set_process(true)

func _exit_tree() -> void:
	if _last_refr_pass != null:
		var rp: Variant = _last_refr_pass.get_ref()
		if rp != null:
			rp.call("remove_player", self)
			for group: Dictionary in _groups.values():
				for slot: Dictionary in group["slots"]:
					var m: Variant = slot.get("master")
					if is_instance_valid(m):
						rp.call("remove_player", m)
		_last_refr_pass = null
	_bank_by_host.erase(_host_id)
	if _bank_by_host.is_empty():
		_opt_comp_shader_cache.clear()

static func _make_key(follower: Node3D) -> String:
	var eff: Variant = follower.get("effect")
	var eff_id: int = eff.get_instance_id() if eff is Object else 0
	var params: Dictionary = follower.get("user_parameters")
	var variants: int = clampi(int(follower.get("shared_simulation_variants")), 1, 8)
	if _auto_instancing_enabled and not bool(follower.get("shared_simulation_enabled")):
		variants = _auto_instancing_variants
	var layers_val: int = int(follower.get("render_layers"))
	var shadow_val: int = int(follower.get("cast_shadow"))
	var prio_val: int = int(follower.get("render_priority_offset"))
	var lod_val: int = int(round(float(follower.get("mesh_lod_bias")) * 20.0))
	var prefer_gpu: int = 1 if bool(follower.get("prefer_gpu_simulation")) else 0
	return "%d|%d|%d|%d|%d|%d|%d|%d" % [eff_id, params.hash(), variants, layers_val, shadow_val, prio_val, lod_val, prefer_gpu]

func register_follower(follower: Node3D) -> void:
	if follower == null or not is_instance_valid(follower):
		return
	var fid: int = follower.get_instance_id()
	if _follower_to_entry.has(fid):
		unregister_follower(follower)
	var eff: Variant = follower.get("effect")
	if eff == null:
		return
	var key := _make_key(follower)
	var variants: int = clampi(int(follower.get("shared_simulation_variants")), 1, 8)
	if _auto_instancing_enabled and not bool(follower.get("shared_simulation_enabled")):
		variants = _auto_instancing_variants
	var group: Dictionary
	if _groups.has(key):
		group = _groups[key]
	else:
		group = {
			"key": key,
			"effect": eff,
			"user_parameters": (follower.get("user_parameters") as Dictionary).duplicate(true),
			"variants": variants,
			"render_layers": int(follower.get("render_layers")),
			"cast_shadow": int(follower.get("cast_shadow")),
			"render_priority_offset": int(follower.get("render_priority_offset")),
			"mesh_lod_bias": float(follower.get("mesh_lod_bias")),
			"prefer_gpu_simulation": bool(follower.get("prefer_gpu_simulation")),
			"next_slot": 0,
			"slots": [],
			"idle_since": -1.0,
		}
		_groups[key] = group
	group["idle_since"] = -1.0
	var slots: Array = group["slots"]
	var slot_idx: int = int(group["next_slot"]) % variants
	group["next_slot"] = int(group["next_slot"]) + 1
	while slots.size() <= slot_idx:
		slots.append(_create_slot(group, slots.size(), follower))
	var slot: Dictionary = slots[slot_idx]
	(slot["followers"] as Array).append(follower)
	_follower_to_entry[fid] = {"key": key, "slot": slot_idx}

func _resync_follower(follower: Node3D) -> void:
	if follower == null or not is_instance_valid(follower):
		return
	var fid: int = follower.get_instance_id()
	if not _follower_to_entry.has(fid):
		return
	var new_key := _make_key(follower)
	var old_key: String = str((_follower_to_entry[fid] as Dictionary).get("key", ""))
	if new_key == old_key:
		return
	unregister_follower(follower)
	register_follower(follower)

func unregister_follower(follower: Node3D) -> void:
	if follower == null:
		return
	var fid: int = follower.get_instance_id()
	if not _follower_to_entry.has(fid):
		return
	var entry: Dictionary = _follower_to_entry[fid]
	_follower_to_entry.erase(fid)
	var key: String = str(entry["key"])
	if not _groups.has(key):
		return
	var group: Dictionary = _groups[key]
	var slots: Array = group["slots"]
	var slot_idx: int = int(entry["slot"])
	if slot_idx >= 0 and slot_idx < slots.size():
		var slot: Dictionary = slots[slot_idx]
		var flist: Array = slot["followers"]
		flist.erase(follower)
	var any_left := false
	for s: Dictionary in slots:
		if not (s["followers"] as Array).is_empty():
			any_left = true
			break
	if not any_left and not bool(group.get("prewarmed", false)):
		if _idle_group_ttl_seconds <= 0.0:
			_dispose_group(group)
			_groups.erase(key)
		elif float(group.get("idle_since", -1.0)) < 0.0:
			group["idle_since"] = float(Time.get_ticks_msec()) * 0.001

func _create_slot(group: Dictionary, slot_idx: int, template_follower: Node3D) -> Dictionary:
	return _create_slot_with_script(group, slot_idx, template_follower.get_script() as Script)

func _create_slot_with_script(group: Dictionary, slot_idx: int, player_script: Script) -> Dictionary:
	var master: Node3D = player_script.new() as Node3D
	master.name = "Master_%s_%d" % [str(group["key"].hash()), slot_idx]
	master.set("_shared_master_role", true)
	master.set("shared_simulation_enabled", false)
	master.set("autoplay", true)
	master.set("playing", true)
	master.set("seed", 1001 + slot_idx * 7919)
	master.set("frustum_cull_mode", 0)
	master.set("max_simulation_distance", 0.0)
	master.set("lod_throttle_distance", 0.0)
	master.set("lod_far_throttle_distance", 0.0)
	master.set("render_layers", 0)
	master.set("cast_shadow", GeometryInstance3D.SHADOW_CASTING_SETTING_OFF)
	master.set("render_priority_offset", int(group["render_priority_offset"]))
	master.set("mesh_lod_bias", float(group["mesh_lod_bias"]))
	master.set("prefer_gpu_simulation", bool(group["prefer_gpu_simulation"]))
	master.set("user_parameters", (group["user_parameters"] as Dictionary).duplicate(true))
	master.set("effect", group["effect"])
	master.transform = Transform3D.IDENTITY
	add_child(master)

	var comp_mmi := MultiMeshInstance3D.new()
	comp_mmi.name = "SharedComp_%d" % slot_idx
	var comp_mm := MultiMesh.new()
	comp_mm.transform_format = MultiMesh.TRANSFORM_3D
	comp_mmi.multimesh = comp_mm
	comp_mmi.layers = int(group["render_layers"])
	comp_mmi.cast_shadow = int(group["cast_shadow"]) as GeometryInstance3D.ShadowCastingSetting
	comp_mmi.lod_bias = float(group["mesh_lod_bias"])
	comp_mmi.ignore_occlusion_culling = true
	comp_mmi.visible = false
	add_child(comp_mmi)

	var refr_mmi := MultiMeshInstance3D.new()
	refr_mmi.name = "SharedRefr_%d" % slot_idx
	var refr_mm := MultiMesh.new()
	refr_mm.transform_format = MultiMesh.TRANSFORM_3D
	refr_mmi.multimesh = refr_mm
	refr_mmi.layers = 0
	refr_mmi.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	refr_mmi.ignore_occlusion_culling = true
	refr_mmi.visible = false
	add_child(refr_mmi)

	return {
		"master": master,
		"followers": [],
		"comp_mmi": comp_mmi,
		"refr_mmi": refr_mmi,
		"comp_src_mat": null,
		"comp_opt_mat": null,
		"comp_opt_def_refr": false,
		"indiv_mmis": {}, # src_instance_id: int -> MultiMeshInstance3D
		"ribbon_mmis": {}, # src_instance_id: int -> MultiMeshInstance3D
		"visible_count": 0,
		"phase_offset": float(slot_idx) * 0.67,
		"phase_remaining": float(slot_idx) * 0.67,
		"settings_applied": false,
	}

func _dispose_group(group: Dictionary) -> void:
	var rp: Variant = _last_refr_pass.get_ref() if _last_refr_pass != null else null
	for slot: Dictionary in group["slots"]:
		var master: Variant = slot.get("master")
		if is_instance_valid(master):
			if rp != null:
				rp.call("remove_player", master)
			(master as Node).queue_free()
		var comp_mmi: Variant = slot.get("comp_mmi")
		if is_instance_valid(comp_mmi):
			(comp_mmi as Node).queue_free()
		var refr_mmi: Variant = slot.get("refr_mmi")
		if is_instance_valid(refr_mmi):
			(refr_mmi as Node).queue_free()
		for mmi_entry: Variant in (slot["indiv_mmis"] as Dictionary).values():
			var mmi_node: Variant = (mmi_entry as Dictionary).get("mmi") if mmi_entry is Dictionary else mmi_entry
			if is_instance_valid(mmi_node):
				(mmi_node as Node).queue_free()
		for mmi: Variant in (slot["ribbon_mmis"] as Dictionary).values():
			if is_instance_valid(mmi):
				(mmi as Node).queue_free()

static func _find_refraction_pass(cam: Camera3D) -> Object:
	if cam == null:
		return null
	var comp: Compositor = cam.compositor
	if comp == null:
		# WorldEnvironment maintains this per-scenario group in Godot 4.7.
		# The first node supplies the compositor for every viewport sharing the world.
		var world := cam.get_world_3d()
		if world != null:
			var group := "_world_compositor_%d" % world.scenario.get_id()
			var environment := cam.get_tree().get_first_node_in_group(group) as WorldEnvironment
			if environment != null:
				comp = environment.compositor
	if comp == null:
		return null
	for eff: CompositorEffect in comp.compositor_effects:
		if eff != null and eff.enabled and eff.get_script() == preload("refraction_pass.gd"):
			return eff
	return null

static func _expand_bounds_for_mesh(base_aabb: AABB, mesh_aabb: AABB) -> AABB:
	if mesh_aabb.size.length_squared() <= 1e-6:
		return base_aabb
	var lo := base_aabb.position + mesh_aabb.position
	var hi := base_aabb.end + mesh_aabb.end
	return AABB(lo, hi - lo).grow(1.0)

static func _is_zero_albedo_block(block: String) -> bool:
	if not block.contains("ALBEDO = clamp(vec3(0.0, 0.0, 0.0), vec3(0.0), vec3(1.0));"):
		return false
	# Ensure no other ALBEDO = assignment modifies ALBEDO away from zero.
	var pos := 0
	while true:
		var idx := block.find("ALBEDO =", pos)
		if idx == -1:
			break
		var eol := block.find("\n", idx)
		var line := block.substr(idx, (eol - idx) if eol != -1 else (block.length() - idx))
		if not line.contains("vec3(0.0, 0.0, 0.0)") and not line.contains("ALBEDO *= ALPHA"):
			return false
		pos = idx + 8
	return true

static func _build_optimized_comp_shader(src_shader: Shader, def_refr_active: bool) -> Shader:
	if src_shader == null:
		return null
	var cache_key := "%d|%d" % [src_shader.get_instance_id(), 1 if def_refr_active else 0]
	if _opt_comp_shader_cache.has(cache_key):
		return _opt_comp_shader_cache[cache_key] as Shader
	var code: String = src_shader.code
	if code.is_empty():
		_opt_comp_shader_cache[cache_key] = src_shader
		return src_shader
	var changed := false

	# 1. Lossless unshaded promotion: if every lit slot in void light() has constant zero ALBEDO,
	#    DIFFUSE_LIGHT contributes 0.0, so removing void light() + adding unshaded is mathematically identical.
	var light_idx := code.find("void light()")
	var frag_idx := code.find("void fragment()")
	if light_idx != -1 and frag_idx != -1 and not code.contains("unshaded"):
		var light_body := code.substr(light_idx)
		var frag_body := code.substr(frag_idx, light_idx - frag_idx)
		var all_lit_zero_albedo := true
		var lpos := 0
		while true:
			var s_idx := light_body.find("nb_context_slot == ", lpos)
			if s_idx == -1:
				break
			var paren := light_body.find(")", s_idx)
			var brace_open := light_body.find("{", paren)
			var brace_close := light_body.find("}", brace_open)
			if paren == -1 or brace_open == -1 or brace_close == -1:
				all_lit_zero_albedo = false
				break
			var slot_str := light_body.substr(s_idx + 19, paren - (s_idx + 19)).strip_edges()
			var slot_light := light_body.substr(brace_open + 1, brace_close - brace_open - 1).strip_edges()
			lpos = brace_close + 1
			if slot_light.is_empty():
				continue
			# Find corresponding slot block in void fragment().
			var f_marker := "nb_context_slot == " + slot_str + ")"
			var f_idx := frag_body.find(f_marker)
			if f_idx == -1:
				all_lit_zero_albedo = false
				break
			var f_open := frag_body.find("{", f_idx)
			var f_next := frag_body.find("else if (nb_context_slot ==", f_open)
			var f_block := frag_body.substr(f_open, (f_next - f_open) if f_next != -1 else (frag_body.length() - f_open))
			if not _is_zero_albedo_block(f_block):
				all_lit_zero_albedo = false
				break
		if all_lit_zero_albedo:
			code = code.substr(0, light_idx)
			code = code.replace("render_mode ", "render_mode unshaded, ")
			code = code.replace(
				"EMISSION = ALBEDO * nb_unlit_emission_scale; ALBEDO = vec3(0.0); SPECULAR = 0.0; METALLIC = 0.0; ROUGHNESS = 1.0; AO = 1.0;",
				"ALBEDO = ALBEDO * nb_unlit_emission_scale;"
			)
			changed = true

	# 2. Lossless main-pass hint_screen_texture & dead refractive-slot elimination when deferred RefractionPass is active.
	if def_refr_active and code.contains("hint_screen_texture"):
		var lines := code.split("\n")
		var out_lines := PackedStringArray()
		for ln: String in lines:
			if ln.contains("hint_screen_texture"):
				continue
			if ln.contains("if (!nb_deferred_refraction"):
				continue
			out_lines.append(ln)
		code = "\n".join(out_lines)
		# Also early-discard purely refractive slots (zero albedo + zero emission + zero alpha) in the main pass.
		var fi2 := code.find("void fragment()")
		if fi2 != -1:
			var fpos := fi2
			while true:
				var s_idx := code.find("nb_context_slot == ", fpos)
				if s_idx == -1:
					break
				var f_open := code.find("{", s_idx)
				if f_open == -1:
					break
				var f_next := code.find("else if (nb_context_slot ==", f_open)
				var f_end := f_next if f_next != -1 else code.rfind("}")
				if f_end <= f_open:
					break
				var blk := code.substr(f_open, f_end - f_open)
				if _is_zero_albedo_block(blk) and blk.contains("EMISSION = max(vec3(0.0, 0.0, 0.0), vec3(0.0));") and blk.contains("ALPHA = clamp(0.0, 0.0, 1.0);"):
					code = code.substr(0, f_open + 1) + "\ndiscard;\n}\n" + code.substr(f_end)
					fpos = f_open + 12
				else:
					fpos = f_end
		changed = true

	var out_shader: Shader = src_shader
	if changed:
		var opt := Shader.new()
		opt.code = code
		out_shader = opt
	_opt_comp_shader_cache[cache_key] = out_shader
	return out_shader

static func _sphere_in_planes(center: Vector3, radius: float, planes: Array[Plane]) -> bool:
	for p: Plane in planes:
		if p.distance_to(center) > radius:
			return false
	return true

func _process(_delta: float) -> void:
	if _groups.is_empty():
		return
	var cam := NBNativeRendererGeometry.render_camera(self)
	var refr_pass: Object = _find_refraction_pass(cam)
	var planes: Array[Plane] = []
	if cam != null:
		planes = cam.get_frustum()
	var cam_pos: Vector3 = cam.global_position if cam != null else Vector3.ZERO
	var dead_keys: Array[String] = []

	for key_var: Variant in _groups.keys():
		var key: String = str(key_var)
		var group: Dictionary = _groups[key]
		var slots: Array = group["slots"]
		var group_alive := false
		var g_layers: int = int(group["render_layers"])
		var g_shadow: GeometryInstance3D.ShadowCastingSetting = int(group["cast_shadow"]) as GeometryInstance3D.ShadowCastingSetting
		var g_lod_bias: float = float(group["mesh_lod_bias"])

		for slot: Dictionary in slots:
			var master: Node3D = slot["master"] as Node3D
			var flist: Array = slot["followers"]
			if not is_instance_valid(master):
				continue
			# Prune freed followers and collect visible transforms.
			var valid_flist: Array = []
			var transforms: Array = []
			var refr_candidates: Array = [] # [dist_sq: float, xform: Transform3D, refr_max: float]
			var bounds_started := false
			var group_aabb := AABB()
			var local_aabb := AABB(Vector3(-3.0, -3.0, -3.0), Vector3(6.0, 6.0, 6.0))
			var has_local_aabb := false
			var nb_res: Variant = master.get("_native_bounds_result")
			if nb_res is Dictionary and (nb_res as Dictionary).has("aabb"):
				var maabb: AABB = (nb_res as Dictionary)["aabb"]
				if maabb.size.length_squared() > 1e-6:
					local_aabb = maabb
					has_local_aabb = true
			var comp_obj_b: Variant = master.get("_composite")
			if comp_obj_b != null:
				var comp_inst_b: Variant = comp_obj_b.get("instance")
				if comp_inst_b is MeshInstance3D:
					var caabb: AABB = (comp_inst_b as MeshInstance3D).get_aabb()
					if caabb.size.length_squared() > 1e-6:
						local_aabb = local_aabb.merge(caabb) if has_local_aabb else caabb
						has_local_aabb = true
			for em_b: Dictionary in master.get("_emitters"):
				for ren_b: Dictionary in em_b.get("renderers", []):
					var ri_b: Variant = ren_b.get("instance")
					if ri_b is VisualInstance3D:
						var raabb: AABB = (ri_b as VisualInstance3D).get_aabb()
						if raabb.size.length_squared() > 1e-6:
							local_aabb = local_aabb.merge(raabb) if has_local_aabb else raabb
							has_local_aabb = true
			if has_local_aabb:
				slot["cached_local_aabb"] = local_aabb
			elif slot.has("cached_local_aabb"):
				local_aabb = slot["cached_local_aabb"]
			var local_center: Vector3 = local_aabb.get_center()
			var master_radius: float = maxf(4.0, local_aabb.size.length() * 0.55)

			for f_var: Variant in flist:
				if not is_instance_valid(f_var):
					continue
				var f: Node3D = f_var as Node3D
				valid_flist.append(f)
				if not f.is_inside_tree() or not f.is_visible_in_tree() or not bool(f.get("playing")):
					continue
				var fxform: Transform3D = f.global_transform
				var fpos: Vector3 = fxform.origin
				var dist_sq: float = fpos.distance_squared_to(cam_pos) if cam != null else 0.0
				var max_dist: float = float(f.get("max_simulation_distance"))
				if cam != null and max_dist > 0.0 and dist_sq > max_dist * max_dist:
					continue
				var fc_mode: int = int(f.get("frustum_cull_mode"))
				if cam != null and fc_mode > 0 and not planes.is_empty():
					var margin: float = float(f.get("frustum_cull_margin"))
					var world_center: Vector3 = fxform * local_center
					if not _sphere_in_planes(world_center, master_radius + margin, planes):
						continue
				transforms.append(fxform)
				if refr_pass != null:
					refr_candidates.append([dist_sq, fxform, float(f.get("refraction_max_distance"))])
				if not bounds_started:
					group_aabb = AABB(fpos, Vector3.ZERO)
					bounds_started = true
				else:
					group_aabb = group_aabb.expand(fpos)

			slot["followers"] = valid_flist
			if not valid_flist.is_empty():
				group_alive = true
			slot["visible_count"] = transforms.size()
			var comp_mmi: MultiMeshInstance3D = slot["comp_mmi"] as MultiMeshInstance3D
			var refr_mmi: MultiMeshInstance3D = slot["refr_mmi"] as MultiMeshInstance3D
			var indiv_mmis: Dictionary = slot["indiv_mmis"]
			var ribbon_mmis: Dictionary = slot["ribbon_mmis"]

			if transforms.is_empty():
				if bool(master.get("playing")):
					master.set("playing", false)
				comp_mmi.visible = false
				refr_mmi.visible = false
				if refr_pass != null:
					refr_pass.call("remove_player", master)
				for mmi_var: Variant in indiv_mmis.values():
					var mmi_node: Variant = (mmi_var as Dictionary).get("mmi") if mmi_var is Dictionary else mmi_var
					if is_instance_valid(mmi_node):
						(mmi_node as MultiMeshInstance3D).visible = false
				for mmi_var: Variant in ribbon_mmis.values():
					if is_instance_valid(mmi_var):
						(mmi_var as MultiMeshInstance3D).visible = false
				continue

			if not bool(master.get("playing")):
				master.set("playing", true)
			if not bool(slot.get("settings_applied", false)) and master.is_inside_tree():
				slot["settings_applied"] = true
				master.call("_apply_render_settings")
			var phase_rem: float = float(slot.get("phase_remaining", 0.0))
			if phase_rem > 0.001 and master.is_inside_tree():
				var step_adv: float = minf(phase_rem, PHASE_WARMUP_BUDGET_SEC)
				slot["phase_remaining"] = maxf(0.0, phase_rem - step_adv)
				master.call("advance", step_adv)
				master.call("_apply_render_settings")
			var raw_followers_aabb := group_aabb
			group_aabb = group_aabb.grow(master_radius + 2.0)

			# 1. Sync Composite Mesh (1 draw call for all followers in this slot).
			var comp_obj: Variant = master.get("_composite")
			var comp_synced := false
			var synced_comp_mesh: Mesh = null
			var synced_comp_mat: Material = null
			if comp_obj != null:
				var src_comp_inst: Variant = comp_obj.get("instance")
				if src_comp_inst is MeshInstance3D:
					var src_mi := src_comp_inst as MeshInstance3D
					if src_mi.layers != 0:
						src_mi.layers = 0
					if src_mi.visible and src_mi.mesh != null and src_mi.mesh.get_surface_count() > 0:
						comp_mmi.multimesh.mesh = src_mi.mesh
						var comp_mat: Material = src_mi.material_override
						comp_mmi.material_override = comp_mat
						comp_mmi.layers = g_layers
						comp_mmi.cast_shadow = g_shadow
						comp_mmi.lod_bias = g_lod_bias
						comp_mmi.sorting_offset = src_mi.sorting_offset
						comp_mmi.custom_aabb = _expand_bounds_for_mesh(raw_followers_aabb, src_mi.get_aabb())
						if NBNativeRendererGeometry.pack_shared_transforms(comp_mmi.multimesh, transforms):
							comp_mmi.visible = true
							comp_synced = true
							synced_comp_mesh = src_mi.mesh
							synced_comp_mat = comp_mat
			if not comp_synced:
				comp_mmi.visible = false
				refr_mmi.visible = false
				if refr_pass != null:
					refr_pass.call("remove_player", master)
			elif refr_pass != null:
				_last_refr_pass = weakref(refr_pass)
				var is_crowd: bool = transforms.size() > 8
				var near_candidates: Array = []
				for cand: Array in refr_candidates:
					var c_dist_sq: float = float(cand[0])
					var c_max: float = float(cand[2])
					if c_max <= 0.0 and is_crowd:
						c_max = DEFAULT_CROWD_REFRACTION_DISTANCE
					if cam != null and c_max > 0.0 and c_dist_sq > c_max * c_max:
						continue
					near_candidates.append(cand)
				if is_crowd and near_candidates.size() > MAX_SHARED_REFRACTION_PER_SLOT:
					near_candidates.sort_custom(func(a: Array, b: Array) -> bool: return float(a[0]) < float(b[0]))
					near_candidates.resize(MAX_SHARED_REFRACTION_PER_SLOT)
				var refr_transforms: Array = []
				for nc: Array in near_candidates:
					refr_transforms.append(nc[1])
				refr_mmi.multimesh.mesh = synced_comp_mesh
				refr_mmi.material_override = synced_comp_mat
				refr_mmi.layers = 0
				refr_mmi.visible = true
				if refr_transforms.is_empty():
					if refr_mmi.multimesh.instance_count > 0:
						refr_mmi.multimesh.visible_instance_count = 0
				else:
					NBNativeRendererGeometry.pack_shared_transforms(refr_mmi.multimesh, refr_transforms)
				refr_pass.call("submit_player", master, [refr_mmi])

			# Apply lossless optimized main-pass ShaderMaterial on comp_mmi (unshaded / no hint_screen_texture).
			if comp_synced and synced_comp_mat is ShaderMaterial:
				var src_cm := synced_comp_mat as ShaderMaterial
				var dr_v: Variant = src_cm.get_shader_parameter("nb_deferred_refraction")
				var def_refr_on: bool = (refr_pass != null and dr_v != null and bool(dr_v))
				if slot["comp_src_mat"] != src_cm or slot["comp_opt_mat"] == null or bool(slot["comp_opt_def_refr"]) != def_refr_on:
					var opt_sh := _build_optimized_comp_shader(src_cm.shader, def_refr_on)
					slot["comp_src_mat"] = src_cm
					slot["comp_opt_def_refr"] = def_refr_on
					if opt_sh != null and opt_sh != src_cm.shader:
						var opt_m := src_cm.duplicate(false) as ShaderMaterial
						opt_m.shader = opt_sh
						slot["comp_opt_mat"] = opt_m
					else:
						slot["comp_opt_mat"] = src_cm
				var active_cm := slot["comp_opt_mat"] as ShaderMaterial
				if active_cm != src_cm:
					active_cm.set_shader_parameter("simulation_time", float(master.get("simulation_time")))
					var emit_sc: Variant = src_cm.get_shader_parameter("nb_unlit_emission_scale")
					if emit_sc != null:
						active_cm.set_shader_parameter("nb_unlit_emission_scale", emit_sc)
					var attr_t: Variant = src_cm.get_shader_parameter("nb_particle_attributes")
					if attr_t != null:
						active_cm.set_shader_parameter("nb_particle_attributes", attr_t)
					active_cm.render_priority = src_cm.render_priority
				comp_mmi.material_override = active_cm

			# 2. Sync Individual Renderers (MeshRenderer / SpriteRenderer / RibbonRenderer).
			var seen_indiv: Dictionary = {}
			var seen_ribbon: Dictionary = {}
			var emitters: Array = master.get("_emitters")
			for em: Dictionary in emitters:
				for ren: Dictionary in em.get("renderers", []):
					var rinst: Variant = ren.get("instance")
					if rinst is MultiMeshInstance3D:
						var src_mmi := rinst as MultiMeshInstance3D
						if src_mmi.layers != 0:
							src_mmi.layers = 0
						var sid: int = src_mmi.get_instance_id()
						seen_indiv[sid] = true
						var src_mm := src_mmi.multimesh
						if not src_mmi.visible or src_mm == null or src_mm.mesh == null:
							if indiv_mmis.has(sid):
								var old_e: Dictionary = indiv_mmis[sid] as Dictionary
								if is_instance_valid(old_e.get("mmi")):
									(old_e["mmi"] as MultiMeshInstance3D).visible = false
							continue
						var entry: Dictionary
						if indiv_mmis.has(sid):
							entry = indiv_mmis[sid] as Dictionary
						else:
							var new_mmi := MultiMeshInstance3D.new()
							new_mmi.name = "SharedIndiv_%d" % sid
							new_mmi.multimesh = MultiMesh.new()
							new_mmi.ignore_occlusion_culling = true
							add_child(new_mmi)
							entry = {
								"mmi": new_mmi,
								"src_mat": null,
								"dst_mat": null,
								"attr_tex": ImageTexture.new(),
								"attr_img": null,
							}
							indiv_mmis[sid] = entry
						var dst_mmi: MultiMeshInstance3D = entry["mmi"] as MultiMeshInstance3D
						dst_mmi.multimesh.mesh = src_mm.mesh
						dst_mmi.layers = g_layers
						dst_mmi.cast_shadow = g_shadow
						dst_mmi.lod_bias = g_lod_bias
						dst_mmi.sorting_offset = src_mmi.sorting_offset
						dst_mmi.custom_aabb = _expand_bounds_for_mesh(raw_followers_aabb, src_mmi.get_aabb())
						var vcount: int = NBNativeRendererGeometry.pack_shared_multimesh(dst_mmi.multimesh, src_mm, transforms)
						if vcount > 0:
							var smat: Material = src_mmi.material_override
							var src_attr_img: Variant = ren.get("attributes_image")
							var uses_attr_tex: bool = smat is ShaderMaterial and src_attr_img is Image and (smat as ShaderMaterial).get_shader_parameter("nb_particle_attributes") != null
							if uses_attr_tex:
								var src_sh_mat := smat as ShaderMaterial
								if entry["src_mat"] != src_sh_mat or entry["dst_mat"] == null:
									entry["src_mat"] = src_sh_mat
									entry["dst_mat"] = src_sh_mat.duplicate(false)
								var dst_mat := entry["dst_mat"] as ShaderMaterial
								var stride_param: Variant = src_sh_mat.get_shader_parameter("nb_particle_attribute_stride")
								var stride_val: int = int(stride_param) if stride_param != null else 5
								if stride_val <= 0:
									stride_val = 5
								entry["attr_img"] = NBNativeRendererGeometry.pack_shared_attributes(
									entry["attr_tex"] as ImageTexture,
									entry["attr_img"] as Image,
									src_attr_img as Image,
									vcount,
									transforms.size(),
									stride_val
								)
								dst_mat.set_shader_parameter("nb_particle_attributes", entry["attr_tex"])
								dst_mat.set_shader_parameter("simulation_time", float(master.get("simulation_time")))
								dst_mat.render_priority = src_sh_mat.render_priority
								dst_mmi.material_override = dst_mat
							else:
								dst_mmi.material_override = smat
							dst_mmi.visible = true
						else:
							dst_mmi.visible = false
					elif rinst is MeshInstance3D:
						var src_rib := rinst as MeshInstance3D
						if src_rib.layers != 0:
							src_rib.layers = 0
						var rid: int = src_rib.get_instance_id()
						seen_ribbon[rid] = true
						if not src_rib.visible or src_rib.mesh == null or src_rib.mesh.get_surface_count() == 0:
							if ribbon_mmis.has(rid):
								(ribbon_mmis[rid] as MultiMeshInstance3D).visible = false
							continue
						var dst_rib: MultiMeshInstance3D
						if ribbon_mmis.has(rid):
							dst_rib = ribbon_mmis[rid] as MultiMeshInstance3D
						else:
							dst_rib = MultiMeshInstance3D.new()
							dst_rib.name = "SharedRibbon_%d" % rid
							dst_rib.multimesh = MultiMesh.new()
							dst_rib.ignore_occlusion_culling = true
							add_child(dst_rib)
							ribbon_mmis[rid] = dst_rib
						dst_rib.multimesh.mesh = src_rib.mesh
						dst_rib.material_override = src_rib.material_override
						dst_rib.layers = g_layers
						dst_rib.cast_shadow = g_shadow
						dst_rib.lod_bias = g_lod_bias
						dst_rib.sorting_offset = src_rib.sorting_offset
						dst_rib.custom_aabb = group_aabb
						if NBNativeRendererGeometry.pack_shared_transforms(dst_rib.multimesh, transforms):
							dst_rib.visible = true
						else:
							dst_rib.visible = false

			# 3. Sync Hybrid GPU Composite MeshInstance3D children (e.g. ScopedParticleSystem in gpu_quad_mode)
			#    that are attached directly to master instead of _composite / _emitters.
			var src_comp_id: int = 0
			if comp_obj != null:
				var sci: Variant = comp_obj.get("instance")
				if sci is Object:
					src_comp_id = (sci as Object).get_instance_id()
			for child: Node in master.get_children():
				if not (child is MeshInstance3D):
					continue
				var cid: int = child.get_instance_id()
				if cid == src_comp_id or seen_ribbon.has(cid):
					continue
				var src_hyb := child as MeshInstance3D
				if src_hyb.layers != 0:
					src_hyb.layers = 0
				seen_ribbon[cid] = true
				if not src_hyb.visible or src_hyb.mesh == null or src_hyb.mesh.get_surface_count() == 0:
					if ribbon_mmis.has(cid):
						(ribbon_mmis[cid] as MultiMeshInstance3D).visible = false
					continue
				var dst_hyb: MultiMeshInstance3D
				if ribbon_mmis.has(cid):
					dst_hyb = ribbon_mmis[cid] as MultiMeshInstance3D
				else:
					dst_hyb = MultiMeshInstance3D.new()
					dst_hyb.name = "SharedHybrid_%d" % cid
					dst_hyb.multimesh = MultiMesh.new()
					dst_hyb.ignore_occlusion_culling = true
					add_child(dst_hyb)
					ribbon_mmis[cid] = dst_hyb
				dst_hyb.multimesh.mesh = src_hyb.mesh
				dst_hyb.material_override = src_hyb.material_override
				dst_hyb.layers = g_layers
				dst_hyb.cast_shadow = g_shadow
				dst_hyb.lod_bias = g_lod_bias
				dst_hyb.sorting_offset = src_hyb.sorting_offset
				dst_hyb.custom_aabb = group_aabb.grow(6.0)
				if NBNativeRendererGeometry.pack_shared_transforms(dst_hyb.multimesh, transforms):
					if src_hyb.has_meta("niagara_empty_sprite_mesh"):
						dst_hyb.multimesh.visible_instance_count = 0
					dst_hyb.visible = true
				else:
					dst_hyb.visible = false

			# Hide stale individual/ribbon MultiMesh instances if master rebuilt renderers.
			for sid_var: Variant in indiv_mmis.keys():
				if not seen_indiv.has(sid_var):
					var stale_e: Dictionary = indiv_mmis[sid_var] as Dictionary
					if is_instance_valid(stale_e.get("mmi")):
						(stale_e["mmi"] as MultiMeshInstance3D).visible = false
			for rid_var: Variant in ribbon_mmis.keys():
				if not seen_ribbon.has(rid_var):
					(ribbon_mmis[rid_var] as MultiMeshInstance3D).visible = false

		if group_alive or bool(group.get("prewarmed", false)):
			group["idle_since"] = -1.0
		else:
			var now_sec: float = float(Time.get_ticks_msec()) * 0.001
			var idle_since: float = float(group.get("idle_since", -1.0))
			if idle_since < 0.0:
				group["idle_since"] = now_sec
				idle_since = now_sec
			if _idle_group_ttl_seconds <= 0.0 or (now_sec - idle_since) >= _idle_group_ttl_seconds:
				dead_keys.append(key)

	for dk: String in dead_keys:
		_dispose_group(_groups[dk])
		_groups.erase(dk)

func get_statistics() -> Dictionary:
	var masters := 0
	var followers := 0
	var visible_followers := 0
	for group: Dictionary in _groups.values():
		for slot: Dictionary in group["slots"]:
			masters += 1
			followers += (slot["followers"] as Array).size()
			visible_followers += int(slot.get("visible_count", 0))
	return {
		"groups": _groups.size(),
		"masters": masters,
		"followers": followers,
		"visible_followers": visible_followers,
	}
