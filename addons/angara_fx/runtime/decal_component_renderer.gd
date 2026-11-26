@tool
class_name NBDecalComponentRenderer
extends RefCounted
## Phase 2C & 2D: Godot-native DecalRenderer, ComponentRenderer, and AudioPlayer pool for Niagara emitters.

static func _ue_to_godot_pos(p: Vector3) -> Vector3:
	return Vector3(p.y, p.z, -p.x) * 0.01

static func sync_decals(parent: Node3D, pool: Array, particles: Array, config: Dictionary = {}) -> void:
	var max_count: int = mini(particles.size(), int(config.get("max_decals", 128)))
	var albedo_tex: Texture2D = config.get("albedo_texture", null)
	var normal_tex: Texture2D = config.get("normal_texture", null)
	var default_size: Vector3 = config.get("default_size", Vector3(1.0, 1.0, 1.0))
	while pool.size() < max_count:
		var dec := Decal.new()
		dec.name = "NBDecal_%d" % pool.size()
		if albedo_tex != null:
			dec.texture_albedo = albedo_tex
		if normal_tex != null:
			dec.texture_normal = normal_tex
		parent.add_child(dec)
		pool.append(dec)
	for i in range(pool.size()):
		var dec: Decal = pool[i]
		if i >= max_count:
			dec.visible = false
			continue
		var p: Dictionary = particles[i]
		dec.visible = true
		dec.position = _ue_to_godot_pos(p.get("position", Vector3.ZERO))
		var sc: Vector3 = p.get("mesh_scale", default_size)
		dec.size = Vector3(maxf(0.05, absf(sc.x)), maxf(0.05, absf(sc.y)), maxf(0.05, absf(sc.z)))
		var col: Color = p.get("color", Color.WHITE)
		dec.modulate = col

static func sync_components(parent: Node3D, pool: Array, particles: Array, template_scene: PackedScene, max_count: int = 64) -> void:
	if template_scene == null:
		return
	var count: int = mini(particles.size(), max_count)
	while pool.size() < count:
		var inst := template_scene.instantiate()
		if inst is Node3D:
			parent.add_child(inst)
			pool.append(inst)
		else:
			if inst != null:
				inst.queue_free()
			break
	for i in range(pool.size()):
		var n3: Node3D = pool[i]
		if i >= count:
			n3.visible = false
			continue
		var p: Dictionary = particles[i]
		n3.visible = true
		n3.position = _ue_to_godot_pos(p.get("position", Vector3.ZERO))
		var q = p.get("mesh_orientation", Quaternion.IDENTITY)
		if q is Quaternion:
			n3.quaternion = q
		var sc = p.get("mesh_scale", Vector3.ONE)
		if sc is Vector3:
			n3.scale = sc

static func sync_audio_players(parent: Node3D, pool: Array, particles: Array, stream: AudioStream, max_voices: int = 8) -> void:
	if stream == null:
		return
	var count: int = mini(particles.size(), max_voices)
	while pool.size() < count:
		var ap := AudioStreamPlayer3D.new()
		ap.stream = stream
		parent.add_child(ap)
		pool.append(ap)
	for i in range(pool.size()):
		var ap: AudioStreamPlayer3D = pool[i]
		if i >= count:
			if ap.playing:
				ap.stop()
			continue
		var p: Dictionary = particles[i]
		ap.position = _ue_to_godot_pos(p.get("position", Vector3.ZERO))
		if ap.is_inside_tree() and not ap.playing and float(p.get("age", 0.0)) < 0.05:
			ap.play()
