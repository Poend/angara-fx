@tool
extends RefCounted

# Godot metres (right, up, back) to Niagara's axis order (forward, right, up).
const TO_NIAGARA := Basis(Vector3(0,1,0),Vector3(0,0,1),Vector3(-1,0,0))
const STILL := Basis(Vector3.ZERO,Vector3.ZERO,Vector3.ZERO)
var areas: Array[Area3D] = []
var queries := {}
var explicit_only: Array[Dictionary] = []
var overlaps := {}
var contacts := {}
var previous := {}
var stable_frame := false
var last_player_transform := Transform3D.IDENTITY
var last_result := []
var mesh_fields := {}
var mesh_motion := {}
var used_fields := {}
var mesh_bodies := {}

func clear(detach := true) -> void:
	for area in areas:
		if is_instance_valid(area):
			if detach and area.get_parent(): area.get_parent().remove_child(area)
			area.queue_free()
	areas.clear()
	queries.clear()
	explicit_only.clear()
	overlaps.clear()
	contacts.clear()
	previous.clear()
	stable_frame = false
	last_result = []
	mesh_fields.clear()
	mesh_motion.clear()
	used_fields.clear()
	for id in mesh_bodies:
		var body: Node = mesh_bodies[id].node.get_ref()
		if is_instance_valid(body): body.child_order_changed.disconnect(_mesh_children_changed.bind(id))
	mesh_bodies.clear()

func monitor(player: Node3D, emitters: Array) -> void:
	for state in emitters:
		var source: Resource = state.plan.source
		if not source.has_meta("fluid_collision_query"):
			if state.plan.get("grid_stages",{}).get("gas3d",false): explicit_only.append(state)
			continue
		var domain: AABB = source.get_meta("gas_domain")
		var config: Dictionary = source.get_meta("fluid_collision_query")
		var area := Area3D.new()
		area.collision_layer = 0
		area.collision_mask = 0xffffffff
		area.monitorable = false
		area.position = domain.get_center()
		var volume := CollisionShape3D.new()
		var box := BoxShape3D.new()
		box.size = domain.size
		volume.shape = box
		area.add_child(volume)
		area.body_shape_entered.connect(_overlap.bind(area.get_instance_id(),config,true))
		area.body_shape_exited.connect(_overlap.bind(area.get_instance_id(),config,false))
		queries[area.get_instance_id()] = {"state":state, "members":{}, "selected":{}, "snapshot":{}, "published":{},
			"live_mesh_transforms":source.get_meta("collision_uses_mesh_distance_fields",false), "mesh_nodes":{},
			"capacity":int(config.get("MaxNumPrimitives",100))}
		player.add_child(area,false,Node.INTERNAL_MODE_BACK)
		areas.append(area)

func _matches(node: Node, tags: Array) -> bool:
	if tags.is_empty(): return true
	for tag in tags:
		if node.is_in_group(str(tag)): return true
	return false

func _overlap(rid: RID, body: Node3D, index: int, _area_shape: int, area_id: int, config: Dictionary, entered: bool) -> void:
	if not queries.has(area_id): return
	stable_frame = false
	var members: Dictionary = queries[area_id].members
	var key := [area_id,rid,index]
	if not entered:
		var old: int = contacts.get(key,0)
		contacts.erase(key)
		if overlaps.has(old):
			if queries[area_id].live_mesh_transforms:
				_release_mesh_body(overlaps[old].body_id)
			overlaps[old].count -= 1
			if overlaps[old].count <= 0: overlaps.erase(old)
			if members.has(old):
				members[old] -= 1
				if members[old] <= 0: members.erase(old)
		return
	if contacts.has(key) or not body is PhysicsBody3D: return
	var object := body as PhysicsBody3D
	var owner_id := object.shape_find_owner(index)
	var node := object.shape_owner_get_owner(owner_id) as CollisionShape3D
	if not is_instance_valid(node): return
	var id := node.get_instance_id()
	if config.get("OnlyUseMoveable",false) and object is StaticBody3D and not object is AnimatableBody3D: return
	if not _matches(object,config.get("ActorTags",[])) or not _matches(node,config.get("ComponentTags",[])): return
	if node.disabled: return
	if queries[area_id].live_mesh_transforms:
		_watch_mesh_body(object)
		var geometry := _mesh_source(node,object.get_instance_id())
		if geometry != null: queries[area_id].mesh_nodes[id] = weakref(geometry)
		elif not _supported(node):
			_release_mesh_body(object.get_instance_id())
			return
	elif not _supported(node): return
	contacts[key] = id
	members[id] = int(members.get(id,0)) + 1
	if overlaps.has(id):
		overlaps[id].count += 1
	else:
		overlaps[id] = {"node":weakref(node),"count":1,"body_id":object.get_instance_id()}

func _supported(node: CollisionShape3D) -> bool:
	return not node.disabled and (node.shape is SphereShape3D or node.shape is BoxShape3D or node.shape is CapsuleShape3D)

func _body_visual(body: Node) -> WeakRef:
	if body.get_parent() is MeshInstance3D: return weakref(body.get_parent())
	var found: MeshInstance3D
	for child in body.get_children():
		if child is MeshInstance3D:
			if found != null: return null
			found = child
	return weakref(found) if found else null

func _watch_mesh_body(body: PhysicsBody3D) -> void:
	var id := body.get_instance_id()
	if mesh_bodies.has(id):
		mesh_bodies[id].count += 1
		return
	mesh_bodies[id] = {"node":weakref(body),"visual":_body_visual(body),"count":1}
	body.child_order_changed.connect(_mesh_children_changed.bind(id))

func _release_mesh_body(id: int) -> void:
	if not mesh_bodies.has(id): return
	mesh_bodies[id].count -= 1
	if mesh_bodies[id].count > 0: return
	var body: Node = mesh_bodies[id].node.get_ref()
	if is_instance_valid(body): body.child_order_changed.disconnect(_mesh_children_changed.bind(id))
	mesh_bodies.erase(id)

func _mesh_children_changed(id: int) -> void:
	if not mesh_bodies.has(id): return
	var body: Node = mesh_bodies[id].node.get_ref()
	if not is_instance_valid(body): return
	mesh_bodies[id].visual = _body_visual(body)
	stable_frame = false
	for query: Dictionary in queries.values():
		if not query.live_mesh_transforms: continue
		for member in query.members:
			if overlaps[member].body_id != id: continue
			var shape: CollisionShape3D = overlaps[member].node.get_ref()
			var geometry := _mesh_source(shape,id) if is_instance_valid(shape) else null
			if geometry: query.mesh_nodes[member] = weakref(geometry)
			else: query.mesh_nodes.erase(member)

func _mesh_source(shape: CollisionShape3D, body_id: int) -> Node3D:
	var source: WeakRef = mesh_bodies[body_id].visual
	if source != null: return source.get_ref()
	return shape if shape.shape is ConcavePolygonShape3D else null

func _invalidate_field(id: int) -> void:
	mesh_fields.erase(id)

func _mesh_row(node: Node3D, inverse_player: Transform3D, seconds: float, next: Dictionary) -> Dictionary:
	var id := node.get_instance_id()
	if next.has(id): return next[id].row
	var resource: Resource
	if node is MeshInstance3D: resource = node.mesh
	elif node is CollisionShape3D and not node.disabled and node.shape is ConcavePolygonShape3D: resource = node.shape
	if resource == null: return {}
	var key := resource.get_instance_id()
	used_fields[key] = true
	if not mesh_fields.has(key):
		var faces: PackedVector3Array
		if node is MeshInstance3D: faces = node.mesh.get_faces()
		else: faces = node.shape.get_faces()
		mesh_fields[key] = NBNativeEffectController.bake_fluid_mesh(faces)
		var invalidate := _invalidate_field.bind(key)
		if not resource.changed.is_connected(invalidate): resource.changed.connect(invalidate, CONNECT_ONE_SHOT)
	var field: Dictionary = mesh_fields[key]
	if field.is_empty(): return {}
	var xf := inverse_player * node.global_transform if node.is_inside_tree() else node.transform
	xf.origin = xf * Vector3(field.center)
	var old: Dictionary = mesh_motion.get(id,{})
	if not old.is_empty() and old.resting and old.xf == xf and is_same(old.field,field):
		next[id] = old
		return old.row
	if is_zero_approx(xf.basis.determinant()): return {}
	var row := _motion_row(xf,old,seconds)
	row.merge({"type":"mesh","mesh_mask":field.mask,"mesh_dims":field.dims,"extents":field.extents})
	row.make_read_only()
	next[id] = {"row":row,"xf":xf,"field":field,"resting":row.velocity == Vector3.ZERO and row.velocity_gradient == STILL}
	return row

func _motion_row(xf: Transform3D, last: Dictionary, seconds: float) -> Dictionary:
	var to_shape := xf.basis.inverse() * TO_NIAGARA.transposed()
	var entry := {"position": TO_NIAGARA * xf.origin * 100., "world_space":true,
		"shape_basis":to_shape, "velocity":Vector3.ZERO, "velocity_gradient":STILL}
	if not last.is_empty() and seconds > 0.0:
		var old: Transform3D = last.xf
		entry.velocity = TO_NIAGARA * (xf.origin-old.origin) * (100./seconds)
		if not old.basis.is_equal_approx(xf.basis):
			var back := TO_NIAGARA * old.basis * to_shape
			entry.velocity_gradient = Basis(Vector3.RIGHT-back.x,Vector3.UP-back.y,Vector3.BACK-back.z)*(1./seconds)
	return entry

func _append_shape(node: Node3D, inverse_player: Transform3D, seconds: float, out: Dictionary, next: Dictionary) -> void:
	var id := node.get_instance_id()
	if out.has(id): return
	var shape: Shape3D
	if node is CollisionShape3D:
		if not _supported(node): return
		shape = node.shape
	var xf := inverse_player * node.global_transform if node.is_inside_tree() else node.transform
	var size := Vector3(50.,0.,0.)
	if shape is BoxShape3D: size = shape.size * 50.
	elif shape is SphereShape3D: size.x = shape.radius * 100.
	elif shape is CapsuleShape3D: size = Vector3(shape.radius*100.,shape.height*50.,0.)
	var last: Dictionary = previous.get(id,{})
	if not last.is_empty() and last.resting and last.xf == xf and last.shape == shape and last.size == size:
		next[id] = last
		out[id] = last.row
		return
	if is_zero_approx(xf.basis.determinant()): return
	var entry := _motion_row(xf,last,seconds)
	if shape == null or shape is SphereShape3D:
		entry.type = "sphere"
		entry.radius = size.x
	elif shape is BoxShape3D:
		entry.type = "box"
		entry.extents = size
	else:
		entry.type = "capsule"
		entry.radius = size.x
		entry.extents = Vector3(0,maxf(0.,size.y-size.x),0)
	entry.make_read_only()
	next[id] = {"xf":xf,"shape":shape,"size":size,"kind":entry.type,"row":entry,
		"resting":entry.velocity == Vector3.ZERO and entry.velocity_gradient == STILL}
	out[id] = entry

func _publish(query: Dictionary, entries: Dictionary) -> void:
	var old: Dictionary = query.published
	# Identity and order both matter when two moving colliders occupy the same cell.
	if old.size() == entries.size():
		var unchanged := true
		var ids := old.keys()
		var index := 0
		for id in entries:
			if id != ids[index] or not is_same(entries[id],old[id]):
				unchanged = false
				break
			index += 1
		if unchanged and query.state.has("scene_collider_rows"): return
	var rows := entries.values()
	rows.make_read_only()
	query.state.scene_collider_rows = rows
	query.published = entries

func _member_row(id: int, shape: CollisionShape3D, query: Dictionary, inverse_player: Transform3D,
		seconds: float, out: Dictionary, next: Dictionary, mesh_next: Dictionary) -> Dictionary:
	if not is_instance_valid(shape) or shape.disabled: return {}
	var ref: WeakRef = query.mesh_nodes.get(id)
	if ref != null:
		var mesh_node: Node3D = ref.get_ref()
		if is_instance_valid(mesh_node):
			var row := _mesh_row(mesh_node,inverse_player,seconds,mesh_next)
			if not row.is_empty(): return row
	_append_shape(shape,inverse_player,seconds,out,next)
	return out.get(id,{})

func collect(player: Node3D, explicit: Array[Node3D], seconds: float) -> Array:
	var out := {}
	var next := {}
	var mesh_next := {}
	used_fields.clear()
	var inverse_player := player.global_transform.affine_inverse() if player.is_inside_tree() else Transform3D.IDENTITY
	if stable_frame and explicit.is_empty() and inverse_player == last_player_transform and NBNativeEffectController.stationary_fluid_shapes_match(previous,inverse_player):
		return last_result
	stable_frame = false
	for node in explicit:
		if not is_instance_valid(node): continue
		if node is MeshInstance3D or (node is CollisionShape3D and node.shape is ConcavePolygonShape3D):
			var row := _mesh_row(node,inverse_player,seconds,mesh_next)
			if not row.is_empty(): out[node.get_instance_id()] = row
		elif node is CollisionShape3D:
			_append_shape(node,inverse_player,seconds,out,next)
		else:
			var has_shape := false
			for child in node.get_children():
				if child is CollisionShape3D:
					has_shape = true
					if child.shape is ConcavePolygonShape3D:
						var row := _mesh_row(child,inverse_player,seconds,mesh_next)
						if not row.is_empty(): out[child.get_instance_id()] = row
					else: _append_shape(child,inverse_player,seconds,out,next)
			if not has_shape: _append_shape(node,inverse_player,seconds,out,next)
	var assigned := out.duplicate()
	for state in explicit_only:
		state.scene_collider_rows = assigned.values()
	for query: Dictionary in queries.values():
		var members: Dictionary = query.members
		# UE 5.8 UpdateInternalArrays keeps the last published set when count >= capacity.
		if members.size() < query.capacity:
			var snapshot := {}
			var selected := {}
			for id in members:
				var shape: CollisionShape3D = overlaps[id].node.get_ref()
				var row := _member_row(id,shape,query,inverse_player,seconds,out,next,mesh_next)
				if not row.is_empty():
					snapshot[id] = row
					selected[id] = overlaps[id].node
			query.snapshot = snapshot
			query.selected = selected
			for id in query.mesh_nodes.keys():
				if not members.has(id): query.mesh_nodes.erase(id)
		elif query.live_mesh_transforms:
			# Distance fields in the UE scene continue to move while the query keeps its last member list.
			var updated := {}
			for id in query.selected:
				var shape: CollisionShape3D = query.selected[id].get_ref()
				var row := _member_row(id,shape,query,inverse_player,seconds,out,next,mesh_next)
				if not row.is_empty(): updated[id] = row
			query.snapshot = updated
		var local := assigned.duplicate()
		local.merge(query.snapshot)
		_publish(query,local)
	# Frozen snapshots belong to their own query. Merge them after evaluating live shapes.
	for query: Dictionary in queries.values(): out.merge(query.snapshot,true)
	for id in mesh_fields.keys():
		if not used_fields.has(id): mesh_fields.erase(id)
	mesh_motion = mesh_next
	previous = next
	last_result = out.values()
	if explicit.is_empty() and mesh_motion.is_empty() and previous.size() > 8 and queries.values().all(func(q: Dictionary) -> bool: return q.mesh_nodes.is_empty()):
		stable_frame = previous.values().all(func(state: Dictionary) -> bool: return state.resting)
		last_player_transform = inverse_player
	return last_result
