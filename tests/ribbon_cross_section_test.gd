extends SceneTree
## Build the expected cross-section in source space, then convert its points and normals to Godot.
const Renderer = preload("res://addons/angara_fx/document/nb_renderer.gd")
const EffectInput = preload("res://addons/angara_fx/document/nb_input.gd")
var checks := 0
var failures := 0

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", label)

func engine_axes(v: Vector3) -> Vector3:
	return Vector3(v.y, v.z, -v.x)

func inspect(shape: String, count: int, twist := 0.0, custom := false, accurate := false) -> void:
	var source := Renderer.new()
	source.renderer_type = "RibbonRenderer"
	var label := "%s %d twist %.3f custom %s accurate %s " % [shape, count, twist, custom, accurate]
	var properties := {
		"Shape":{"kind":"reference", "name":shape}, "TubeSubdivisions":count,
		"MultiPlaneCount":count, "bEnableAccurateGeometry":accurate,
		"WidthSegmentationCount":2, "TessellationMode":"Disabled",
		"FacingMode":"Custom" if custom else "Screen", "bLinkOrderUseUniqueID":true,
	}
	for name in properties:
		var pin := EffectInput.new()
		pin.input_name = name
		pin.value = properties[name]
		source.properties.append(pin)

	var direction := Vector3(0, 0, 1)
	var facing := Vector3(-0.8, 0, 0.6) if custom else Vector3(-1, 0, 0)
	var points := []
	for i in 2:
		points.append({"id":2 - i, "normalized_age":0.2 + 0.4 * i, "position":direction * (i * 100.0),
			"ribbon_width":100.0, "ribbon_facing":facing, "ribbon_twist":twist, "color":Color.WHITE,
			"dynamic":Color.BLACK, "attributes":{}})
	var data: Dictionary = NBNativeRibbonGeometry.build(points, source, Transform3D.IDENTITY, null, {}, false)
	check(data.points == 2 and data.segments == 1 and data.subdivisions == 1, label + "source line")
	var arrays: Array = data.arrays
	var positions: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX]
	var normals: PackedVector3Array = arrays[Mesh.ARRAY_NORMAL]
	var tangents: PackedFloat32Array = arrays[Mesh.ARRAY_TANGENT]
	var uv: PackedVector2Array = arrays[Mesh.ARRAY_TEX_UV]
	var uv2: PackedVector2Array = arrays[Mesh.ARRAY_TEX_UV2]
	var indices: PackedInt32Array = arrays[Mesh.ARRAY_INDEX]
	var tube := shape == "Tube"
	var multi := shape == "MultiPlane"
	var planes := count if multi else 1
	var sides := planes * (2 if multi and accurate else 1)
	var intervals := count if tube else 2
	var stride := (intervals + 1) * sides
	var enough := positions.size() == stride * 2 and indices.size() == 6 * intervals * sides
	check(enough, label + "slice layout")
	# Check every available face even if a renderer omitted the reverse slices.
	var actual_stride := positions.size() >> 1
	var actual_sides := actual_stride / (intervals + 1)

	var right := facing.cross(direction).normalized() * cos(twist) + facing * sin(twist)
	var up := direction.cross(right)
	var vertices_ok := true
	var normals_ok := true
	var tangent_ok := true
	var uv_ok := true
	for side in actual_sides:
		var angle := PI * (side % planes) / planes
		var reverse := side >= planes
		for across in intervals + 1:
			var v := float(across) / intervals
			var point := Vector2(v - 0.5, 0.0).rotated(angle)
			var n := Vector2(0.0, -1.0 if reverse else 1.0).rotated(angle)
			if tube:
				n = Vector2(-1.0, 0.0).rotated(-TAU * v)
				point = n * 0.5
			var offset := engine_axes(right * point.x + up * point.y)
			var expected := engine_axes(right * n.x + up * n.y).normalized()
			if multi and not accurate and expected.dot(Vector3.BACK) < -0.00001:
				expected = -expected
			var vertex := (intervals + 1) * side + across
			for slice in 2:
				var idx := vertex + slice * actual_stride
				var coord := Vector2(slice, v)
				vertices_ok = vertices_ok and positions[idx].distance_to(offset + Vector3.UP * slice) < 0.00001
				normals_ok = normals_ok and normals[idx].distance_to(expected) < 0.00001
				uv_ok = uv_ok and uv[idx].is_equal_approx(coord) and uv2[idx].is_equal_approx(coord)
				tangent_ok = tangent_ok and Vector3(tangents[4 * idx], tangents[4 * idx + 1],
					tangents[4 * idx + 2]).is_equal_approx(Vector3.UP) and tangents[4 * idx + 3] == -1.0
	# Assemble source edge pairs in draw order. Accurate sections place the
	# reverse face immediately after each front in the index stream.
	var edges := PackedInt32Array()
	for plane in planes:
		var first := plane * (intervals + 1)
		for i in intervals:
			edges.append_array(PackedInt32Array([first + i, first + i + 1]))
		if multi and accurate:
			var back := first + planes * (intervals + 1)
			for i in intervals:
				edges.append_array(PackedInt32Array([back + i + 1, back + i]))
	var expected_indices := PackedInt32Array()
	for i in range(0, edges.size(), 2):
		var a := edges[i]
		var b := edges[i + 1]
		var c := a + stride
		var d := b + stride
		if i * 2 < edges.size():
			expected_indices.append_array(PackedInt32Array([a, c, b, b, c, d]))
		else:
			expected_indices.append_array(PackedInt32Array([a, d, b, a, c, d]))
	check(vertices_ok, label + "offsets including the seam")
	check(normals_ok, label + "shading normals")
	check(tangent_ok, label + "tangent axis and sign")
	check(uv_ok, label + "both UV channels from zero through one")
	check(indices == expected_indices, label + "face order, winding and diagonal")

func inspect_twisted_triangle() -> void:
	var source := Renderer.new()
	source.renderer_type = "RibbonRenderer"
	for pair in [["Shape", "Tube"], ["TubeSubdivisions", 3], ["TessellationMode", "Disabled"],
			["bLinkOrderUseUniqueID", true]]:
		var pin := EffectInput.new()
		pin.input_name = pair[0]
		pin.value = pair[1]
		source.properties.append(pin)
	var points := []
	for i in 3:
		points.append({"id":3 - i, "normalized_age":0.3 * i, "position":Vector3(0, 0, 100 * i),
			"ribbon_width":100.0, "ribbon_twist":0.7 * i, "color":Color.WHITE,
			"dynamic":Color.BLACK, "attributes":{}})
	var data: Dictionary = NBNativeRibbonGeometry.build(points, source, Transform3D.IDENTITY, null, {}, false)
	var arrays: Array = data.arrays
	var p: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX]
	var indices: PackedInt32Array = arrays[Mesh.ARRAY_INDEX]
	var valid := p.size() == 12 and indices.size() == 36
	check(valid, "Twisted tube has three triangular slices with a duplicated seam")
	if not valid:
		return
	check((p[2] + p[7]).distance_to(p[3] + p[6]) > 0.1, "Twisted tube diagonal midpoints are distinct")
	check(indices == PackedInt32Array([
		0, 4, 1, 1, 4, 5, 1, 5, 2, 2, 5, 6, 2, 7, 3, 2, 6, 7,
		4, 8, 5, 5, 8, 9, 5, 9, 6, 6, 9, 10, 6, 11, 7, 6, 10, 11]),
		"Three-sided tubes switch the last diagonal independently on every segment")

	# Runtime playback caches the centerline before the renderer resolves twist
	# and width. That prepass must not suppress the live subdivision requirement.
	for pin in source.properties:
		if pin.input_name == "TessellationMode":
			pin.value = "Automatic"
	var history := {}
	NBNativeRibbonGeometry.update_history(NBNativeRibbonGeometry.topology(points, true, 0.0), history)
	var fresh: Dictionary = NBNativeRibbonGeometry.build(points, source, Transform3D.IDENTITY, null, {}, false)
	var cached: Dictionary = NBNativeRibbonGeometry.build(points, source, Transform3D.IDENTITY, null, history, false)
	check(fresh.subdivisions == 7, "Twist and width determine tessellation on a straight centerline")
	check(cached.subdivisions == fresh.subdivisions, "The centerline prepass preserves live twist tessellation")
	history.twist_angle = PI
	history.twist_curvature = 100.0
	var smoothed: Dictionary = NBNativeRibbonGeometry.build(points, source, Transform3D.IDENTITY, null, history, false)
	check(smoothed.subdivisions == 16, "Smoothing retains a larger prior twist requirement")

func _initialize() -> void:
	inspect("Plane", 1)
	for count in [3, 4, 7, 16]:
		inspect("Tube", count)
	inspect("Tube", 5, 0.51)
	inspect("Tube", 8, -0.36, true)
	inspect("MultiPlane", 3)
	inspect("MultiPlane", 5, 0.32, true)
	inspect("MultiPlane", 3, -0.14, false, true)
	inspect_twisted_triangle()
	print("Ribbon cross-section checks %d/%d" % [checks - failures, checks])
	quit(1 if failures else 0)
