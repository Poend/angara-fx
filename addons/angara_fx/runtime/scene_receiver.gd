@tool
extends MeshInstance3D
## Bind imported receiver surfaces to the active view and its directional lights.
const MaskedOcclusion = preload("masked_occlusion.gd")
const MAX_DIRECTIONS := 8
var _materials: Array[ShaderMaterial] = []
var _directions := PackedVector3Array()
var _lights: Array[Node] = []
var _lights_dirty := true
var _texture: Texture2D
const DECAL_RECEIVERS := &"_angara_decal_receivers"
static var _empty_projection: Texture2D

## Sample the source graph at the receiver fragment. A second lookup through
## the stock decal atlas changes texture derivatives and the selected mip.
static func _projector_material(source: ShaderMaterial, recipe: Dictionary) -> ShaderMaterial:
	if not source or not source.shader or not source.has_meta("angara_fx_material_program"):
		return null
	var program: Dictionary = source.get_meta("angara_fx_material_program")
	if program.get("shader_sha256", "") != NBNativeMaterialPrograms.shader_code_sha256(source.shader):
		return null
	if recipe.get("blend_mode", "") != "BLEND_Translucent":
		return null
	for key in ["upper_fade", "lower_fade", "normal_fade"]:
		if float(recipe.get(key, 0.0)) > 0.0:
			return null
	for output in recipe.get("outputs", {}):
		if output not in ["MP_BaseColor", "MP_Opacity", "MP_EmissiveColor"]:
			return null
	var code := source.shader.code
	# DeferredDecal.usf writes straight emissive and opacity to a floating
	# point target. The blend unit accepts the entire finite half range.
	code = code.replace("vec3(32256.0));", "vec3(65504.0));")
	# Surface projection uses the receiver normal for directional lights.
	# A volume's spherical average is inappropriate on a resolved surface.
	code = code.replace("LIGHT_COLOR * ATTENUATION * (0.25 / PI)",
		"LIGHT_COLOR * ATTENUATION * (max(dot(NORMAL, LIGHT), 0.0) / PI)")
	const VERTEX := "void vertex() {"
	const FRAGMENT := "void fragment() {"
	if code.count(VERTEX) != 1 or code.count(FRAGMENT) != 1 or not code.contains("nb_decal_color"):
		return null
	code = code.replace(VERTEX, """
uniform mat4 nb_world_to_projector;
uniform vec3 nb_projector_axes;
varying vec3 nb_box_coordinate;
void vertex() {
	nb_box_coordinate = (nb_world_to_projector * MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	vec2 axes = nb_projector_axes.x > 0.0 ? nb_box_coordinate.zx : nb_box_coordinate.xz;
	UV = vec2(0.5) + axes * nb_projector_axes.yz;
""")
	code = code.replace(FRAGMENT, FRAGMENT + "\n\tif (any(greaterThan(abs(nb_box_coordinate),vec3(0.5)))) { discard; }")
	var shader := Shader.new()
	shader.code = code
	var result := ShaderMaterial.new()
	result.shader = shader
	result.render_priority = source.render_priority
	for entry: Dictionary in source.shader.get_shader_uniform_list():
		var value: Variant = source.get_shader_parameter(entry.name)
		if value != null:
			result.set_shader_parameter(entry.name, value)
	return result

static func project(decal: Decal, source: ShaderMaterial, recipe: Dictionary, transform: Transform3D,
		size: Vector3, axes: Vector3, color: Color, fade: float, time: float, parameters: Dictionary, mask: int) -> ShaderMaterial:
	var state: Dictionary = decal.get_meta("_nb_surface_projection", {})
	var receivers: Array[MeshInstance3D] = []
	var box := Transform3D(transform.basis.scaled_local(size), transform.origin)
	if source and source.shader and decal.is_inside_tree() and box.is_finite() and box.basis.determinant() != 0.0:
		var bounds := box * AABB(-Vector3.ONE * 0.5, Vector3.ONE)
		for receiver: Node in decal.get_tree().get_nodes_in_group(DECAL_RECEIVERS):
			if receiver is MeshInstance3D and receiver.mesh and receiver.get_world_3d() == decal.get_world_3d() \
					and receiver.is_visible_in_tree() and (receiver.layers & mask) != 0 \
					and bounds.intersects(receiver.global_transform * receiver.get_aabb()):
				receivers.append(receiver)
		# Keep the stock projector when the same volume also reaches geometry
		# outside the imported receiver set. A layer mask cannot split it.
		if not receivers.is_empty():
			for id: int in RenderingServer.instances_cull_aabb(bounds, decal.get_world_3d().scenario):
				var other := instance_from_id(id) as GeometryInstance3D
				if other and other.is_visible_in_tree() and (other.layers & mask) != 0 \
						and not other.is_in_group(DECAL_RECEIVERS) and not other.has_meta("_nb_surface_overlay"):
					receivers.clear()
					break
	var overlays: Array = state.get("overlays", [])
	if not receivers.is_empty() and (state.get("source") != source or state.get("shader") != source.shader \
			or state.get("code") != source.shader.code):
		state = {"source":source, "shader":source.shader, "code":source.shader.code,
			"overlays":overlays, "material":_projector_material(source, recipe)}
		decal.set_meta("_nb_surface_projection", state)
	var material: ShaderMaterial = state.get("material")
	if receivers.is_empty() or not material:
		for overlay: MeshInstance3D in overlays:
			overlay.hide()
		return null
	# An empty texture slot breaks the clustered decal list for adjacent native projectors.
	if not _empty_projection:
		_empty_projection = ImageTexture.create_from_image(Image.create(1, 1, false, Image.FORMAT_RGBA8))
	decal.texture_albedo = _empty_projection
	material.set_shader_parameter("nb_world_to_projector", box.affine_inverse())
	material.set_shader_parameter("nb_projector_axes", axes)
	material.set_shader_parameter("nb_decal_color", Vector4(color.r, color.g, color.b, color.a))
	material.set_shader_parameter("nb_decal_lifetime_opacity", fade)
	material.set_shader_parameter("simulation_time", time)
	for binding: Dictionary in source.get_meta("angara_fx_material_program").get("bindings", []):
		if binding.has("parameter") and binding.has("uniform"):
			var value: Variant = parameters.get(binding.parameter, source.get_shader_parameter(binding.uniform))
			var bound: Variant = material.get_shader_parameter(binding.uniform)
			if bound is Texture2D and bound.has_meta("_nb_view_source") and bound.get_meta("_nb_view_source") == value:
				continue
			material.set_shader_parameter(binding.uniform, value)
	for index in maxi(overlays.size(), receivers.size()):
		if index >= receivers.size():
			overlays[index].hide()
			continue
		if index == overlays.size():
			var overlay := MeshInstance3D.new()
			overlay.top_level = true
			overlay.set_meta("_nb_surface_overlay", true)
			overlay.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
			overlay.gi_mode = GeometryInstance3D.GI_MODE_DISABLED
			decal.add_child(overlay)
			overlays.append(overlay)
		var surface: MeshInstance3D = overlays[index]
		var receiver := receivers[index]
		surface.mesh = receiver.mesh
		surface.material_override = material
		surface.layers = receiver.layers & mask
		surface.global_transform = receiver.global_transform
		surface.show()
	return material

static func camera_texture(view: Viewport) -> Texture2D:
	if not view or RenderingServer.get_current_rendering_method() != "forward_plus":
		return null
	var camera := view.get_camera_3d()
	if not camera or not camera.compositor or camera.projection != Camera3D.PROJECTION_PERSPECTIVE:
		return null
	var effects := camera.compositor.compositor_effects
	for pass_effect in effects:
		if pass_effect is MaskedOcclusion:
			return pass_effect.texture if pass_effect.enabled else null
	var size := Vector2i(view.get_visible_rect().size)
	if size.x <= 0 or size.y <= 0:
		return null
	var ao := MaskedOcclusion.new()
	ao.initialize_target(size)
	effects.append(ao)
	camera.compositor.compositor_effects = effects
	return ao.texture

func _enter_tree() -> void:
	set_process(false)
	if not mesh:
		return
	add_to_group(DECAL_RECEIVERS)
	var source_basis := {}
	for section: Dictionary in mesh.get_meta("surface_slot_mapping", []):
		if section.get("render_basis_preserved", false):
			source_basis[int(section.surface_index)] = true
	for index in mesh.get_surface_count():
		var material := get_active_material(index) as ShaderMaterial
		if not material or not material.shader:
			continue
		var code := material.shader.code
		var has_ao := code.contains("uniform sampler2D nb_receiver_ao ")
		var has_basis := code.contains("uniform bool nb_receiver_source_basis ")
		if not has_ao and not has_basis:
			continue
		# Geometry and its sealed source material may be shared across viewports.
		if get_surface_override_material(index) == null and not material_override:
			material = material.duplicate(false) as ShaderMaterial
			set_surface_override_material(index, material)
		if has_basis and not material_override:
			material.set_shader_parameter("nb_receiver_source_basis", source_basis.has(index))
		if has_ao and not _materials.has(material):
			_materials.append(material)
	if _materials.is_empty():
		return
	get_tree().node_added.connect(_light_changed)
	get_tree().node_removed.connect(_light_changed)
	_lights_dirty = true
	set_process(true)
	_process(0.0)

func _exit_tree() -> void:
	if _materials.is_empty():
		return
	get_tree().node_added.disconnect(_light_changed)
	get_tree().node_removed.disconnect(_light_changed)
	for material in _materials:
		material.set_shader_parameter("nb_receiver_ao", null)
	_materials.clear()
	_lights.clear()
	_directions.clear()
	_texture = null

func _light_changed(node: Node) -> void:
	if node is DirectionalLight3D:
		_lights_dirty = true

func _process(_delta: float) -> void:
	var view := get_viewport()
	var texture := camera_texture(view)
	if texture != _texture:
		_texture = texture
		for material in _materials:
			material.set_shader_parameter("nb_receiver_ao", texture)
	if _lights_dirty:
		_lights = view.find_children("*", "DirectionalLight3D", true, false)
		_lights_dirty = false
	var directions := PackedVector3Array()
	directions.resize(MAX_DIRECTIONS)
	var count := 0
	for node in _lights:
		if not is_instance_valid(node):
			continue
		var light := node as DirectionalLight3D
		if light.shadow_enabled or not light.is_visible_in_tree() or light.get_world_3d() != get_world_3d():
			continue
		if (light.light_cull_mask & layers) == 0:
			continue
		directions[count] = light.global_basis.z.normalized()
		count += 1
		if count == MAX_DIRECTIONS:
			break
	if directions != _directions:
		_directions = directions
		for material in _materials:
			material.set_shader_parameter("nb_unshadowed_directions", directions)
