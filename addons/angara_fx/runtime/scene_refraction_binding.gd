@tool
extends Node
## Supply Niagara's distortion pass in a game viewport with no authored compositor.
## Cameras and WorldEnvironment nodes with an explicit compositor own their render setup.
const PassTemplate = preload("scene_refraction.tres")
const LEASE = &"_angara_scene_refraction"
var users := 0
var target_camera: WeakRef
var installed: Compositor

static func acquire(player: Node3D, effect: Resource) -> Node:
	if Engine.is_editor_hint() or not player.is_inside_tree() or effect == null:
		return null
	var needed := false
	for em in effect.emitters:
		if not em.enabled: continue
		for renderer in em.renderers:
			if not renderer.enabled: continue
			if _uses_distortion(renderer.material) or renderer.surface_materials.any(_uses_distortion):
				needed = true
				break
		if needed: break
	if not needed: return null
	var viewport := player.get_viewport()
	var lease: Node = viewport.get_meta(LEASE, null) if viewport.has_meta(LEASE) else null
	if not is_instance_valid(lease):
		lease = new()
		viewport.set_meta(LEASE, lease)
		viewport.add_child.call_deferred(lease, false, Node.INTERNAL_MODE_BACK)
	lease.users += 1
	return lease

static func _uses_distortion(material: Material) -> bool:
	return material is ShaderMaterial and material.get_shader_parameter("nb_deferred_refraction") != null

func release() -> void:
	users -= 1
	if users == 0: _detach()

func _ready() -> void:
	process_priority = -100
	_process(0.0)

func _process(_delta: float) -> void:
	var viewport := get_viewport()
	if users == 0:
		if viewport.get_meta(LEASE, null) == self: viewport.remove_meta(LEASE)
		queue_free()
		return
	var camera := viewport.get_camera_3d()
	var previous: Camera3D = target_camera.get_ref() if target_camera else null
	if previous != camera: _detach()
	if not camera: return
	var world := camera.get_world_3d()
	var group := "_world_compositor_%d" % world.scenario.get_id()
	if get_tree().has_group(group) or (camera.compositor != null and camera.compositor != installed):
		_detach()
	elif not camera.compositor:
		installed = PassTemplate.duplicate(true)
		target_camera = weakref(camera)
		camera.compositor = installed

func _detach() -> void:
	var camera: Camera3D = target_camera.get_ref() if target_camera else null
	if camera and camera.compositor == installed:
		camera.compositor = null
	target_camera = null
	installed = null

func _exit_tree() -> void:
	_detach()
