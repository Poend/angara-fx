@tool
extends RefCounted
## Editor-only metadata, enum catalogs, conditional visibility, dynamic-input templates, and emitter presets.

const Registry = preload("res://addons/angara_fx/modules/module_registry.gd")
const Module = preload("res://addons/angara_fx/document/nb_module.gd")
const InputResource = preload("res://addons/angara_fx/document/nb_input.gd")
const Stage = preload("res://addons/angara_fx/document/nb_stage.gd")
const Renderer = preload("res://addons/angara_fx/document/nb_renderer.gd")

static var _camel_regex: RegEx
static var _acronym_regex: RegEx

static func _get_camel_regex() -> RegEx:
	if _camel_regex == null:
		_camel_regex = RegEx.new()
		_camel_regex.compile("([a-z0-9])([A-Z])")
	return _camel_regex

static func human_module_name(value: String) -> String:
	var clean: String = value.get_file().get_slice("@", 0).replace("_", " ")
	if clean.begins_with("Particles."):
		clean = "Set " + clean.trim_prefix("Particles.")
	return _split_words(clean)

static func human_input_name(value: String) -> String:
	var clean: String = value.replace("_", " ").replace("/", " / ")
	return _split_words(clean)

static func _split_words(clean: String) -> String:
	if _acronym_regex == null:
		_acronym_regex = RegEx.new()
		_acronym_regex.compile("([A-Z])([A-Z][a-z]+)")
	# Some Niagara names concatenate the acronym and the preposition.
	clean = clean.replace("RGBAto", "RGBA to").replace("RGBto", "RGB to")
	clean = _get_camel_regex().sub(clean, "$1 $2", true)
	return _acronym_regex.sub(clean, "$1 $2", true)

const MODULE_META := {
	"SystemState": {
		"category": "Lifecycle",
		"description": "Controls system-wide loop duration, inactive response, and lifecycle state.",
		"gpu": true,
	},
	"EmitterState": {
		"category": "Lifecycle",
		"description": "Controls emitter loop behavior, cycle duration, and inactive handling.",
		"gpu": true,
	},
	"ParticleState@1.0": {
		"category": "Lifecycle",
		"description": "Updates particle age, normalized age, and kills expired particles.",
		"gpu": true,
	},
	"ParticleState@1.1": {
		"category": "Lifecycle",
		"description": "Updates particle age, normalized age, and kills expired particles.",
		"gpu": true,
	},
	"SpawnRate": {
		"category": "Spawning",
		"description": "Spawns particles continuously at a constant or user-bound rate per second.",
		"gpu": true,
	},
	"SpawnBurst_Instantaneous": {
		"category": "Spawning",
		"description": "Spawns an instantaneous burst of particles at a specified loop time.",
		"gpu": true,
	},
	"SpawnBurst_Instantaneous@1.0": {
		"category": "Spawning",
		"description": "Spawns an instantaneous burst of particles at a specified loop time.",
		"gpu": true,
	},
	"V2/InitializeParticle": {
		"category": "Initialization",
		"description": "Sets initial lifetime, color, sprite size, mass, and spawn position.",
		"gpu": true,
	},
	"BoxLocation": {
		"category": "Location",
		"description": "Places spawned particles inside or on the surface of an oriented box.",
		"gpu": true,
	},
	"V2/SphereLocation": {
		"category": "Location",
		"description": "Places spawned particles inside or on the surface of a sphere.",
		"gpu": true,
	},
	"ShapeLocation": {
		"category": "Location",
		"description": "Distributes spawned particles over sphere or cylinder geometry.",
		"gpu": true,
	},
	"TorusLocation": {
		"category": "Location",
		"description": "Distributes spawned particles along a torus, ring, or torus knot.",
		"gpu": true,
	},
	"AddVelocity": {
		"category": "Velocity",
		"description": "Adds linear or cone velocity to particles.",
		"gpu": true,
	},
	"AddVelocity@1.0": {
		"category": "Velocity",
		"description": "Adds scaled vector velocity in local or world space.",
		"gpu": true,
	},
	"AddVelocityFromPoint": {
		"category": "Velocity",
		"description": "Pushes or pulls particles radially relative to an origin point.",
		"gpu": true,
	},
	"GravityForce": {
		"category": "Forces",
		"description": "Applies constant gravitational acceleration to transient physics force.",
		"gpu": true,
	},
	"WindForce@1.0": {
		"category": "Forces",
		"description": "Accelerates particles toward a target wind velocity using air resistance.",
		"gpu": true,
	},
	"Drag@1.0": {
		"category": "Forces",
		"description": "Applies linear aerodynamic drag to slow particle motion over time.",
		"gpu": true,
	},
	"V2/CurlNoiseForce@1.0": {
		"category": "Forces",
		"description": "Applies divergence-free 3D curl noise turbulence.",
		"gpu": true,
	},
	"V2/CurlNoiseForce@1.1": {
		"category": "Forces",
		"description": "Applies divergence-free 3D curl noise turbulence.",
		"gpu": true,
	},
	"V2/CurlNoiseForce@1.2": {
		"category": "Forces",
		"description": "Applies divergence-free 3D curl noise turbulence.",
		"gpu": true,
	},
	"VortexForce": {
		"category": "Forces",
		"description": "Applies tangential swirl and axial pull forces around an axis.",
		"gpu": true,
	},
	"VortexForce@1.1": {
		"category": "Forces",
		"description": "Applies tangential swirl and axial pull forces around an axis.",
		"gpu": true,
	},
	"LineAttractionForce": {
		"category": "Forces",
		"description": "Pulls particles toward a line segment.",
		"gpu": true,
	},
	"LineAttractionForce@1.0": {
		"category": "Forces",
		"description": "Pulls particles toward a line segment.",
		"gpu": true,
	},
	"Color": {
		"category": "Appearance",
		"description": "Sets and scales particle RGBA color and alpha.",
		"gpu": true,
	},
	"ScaleColor@1.0": {
		"category": "Appearance",
		"description": "Multiplies particle RGB and alpha channels independently.",
		"gpu": true,
	},
	"ScaleSpriteSize": {
		"category": "Appearance",
		"description": "Scales particle sprite size over normalized age via curve.",
		"gpu": true,
	},
	"ScaleSpriteSize@1.0": {
		"category": "Appearance",
		"description": "Scales particle sprite size over normalized age.",
		"gpu": true,
	},
	"ScaleSpriteSizeBySpeed": {
		"category": "Appearance",
		"description": "Stretches sprite size between min and max factors based on particle speed.",
		"gpu": true,
	},
	"ScaleMeshSize": {
		"category": "Appearance",
		"description": "Scales mesh particle dimensions over time.",
		"gpu": true,
	},
	"SpriteRotationRate": {
		"category": "Appearance",
		"description": "Spins sprite rotation continuously over time.",
		"gpu": true,
	},
	"V2/SubUVAnimation@1.0": {
		"category": "Appearance",
		"description": "Advances sprite flipbook sub-image index over particle lifetime.",
		"gpu": true,
	},
	"V3/InitialMeshOrientation": {
		"category": "Orientation",
		"description": "Initializes 3D mesh orientation randomly or toward a vector.",
		"gpu": true,
	},
	"V3/UpdateMeshOrientation": {
		"category": "Orientation",
		"description": "Updates 3D mesh rotation by angular velocity or target alignment.",
		"gpu": true,
	},
	"DynamicMaterialParameters@1.1": {
		"category": "Materials",
		"description": "Writes up to 4 dynamic scalar parameters per particle for shader materials.",
		"gpu": true,
	},
	"SolveForcesAndVelocity": {
		"category": "Solving & Control",
		"description": "Integrates accumulated forces, drag, and velocity into particle position.",
		"gpu": true,
	},
	"KillParticles": {
		"category": "Solving & Control",
		"description": "Terminates particles when a boolean condition evaluates true.",
		"gpu": true,
	},
	"KillParticlesInVolume": {
		"category": "Solving & Control",
		"description": "Terminates particles entering or leaving a box, sphere, plane, slab, or cone.",
		"gpu": true,
	},
}

static func module_info(module_name: String) -> Dictionary:
	var meta: Dictionary = MODULE_META.get(module_name, {})
	return {
		"title": human_module_name(module_name),
		"category": meta.get("category", "Modules"),
		"description": meta.get("description", "Executes module logic during this stage."),
		"gpu_supported": bool(meta.get("gpu", false)),
	}

static func module_default_value(module_name: String, input_name: String, occurrence: int = 0) -> Dictionary:
	for entry in Registry.ENTRIES:
		if entry.name == module_name:
			var seen := 0
			for item in entry.defaults:
				if item.name == input_name:
					if seen == occurrence:
						var val: Variant = item.value
						if val is Dictionary or val is Array:
							val = val.duplicate(true)
						return {"found": true, "value": val}
					seen += 1
	return {"found": false, "value": null}

static func _enum_items(pairs: Array) -> Array[Dictionary]:
	var result: Array[Dictionary] = []
	for item in pairs:
		if item is Array and item.size() >= 2:
			result.append({"value": str(item[0]), "label": str(item[1])})
		else:
			result.append({"value": str(item), "label": human_input_name(str(item))})
	return result

static func enum_options(module_name: String, input_name: String, current_value: Variant = null) -> Array[Dictionary]:
	var list: Array[Dictionary] = []
	if input_name == "SimTarget":
		list = _enum_items([["CPU", "CPU Sim"], ["GPUComputeSim", "GPU Compute Sim"]])
	elif input_name == "LoopBehavior":
		list = _enum_items([["Infinite", "Infinite"], ["Once", "Once"], ["Multiple", "Multiple"]])
	elif input_name == "LoopDurationMode":
		list = _enum_items([["Fixed", "Fixed"], ["Infinite", "Infinite"]])
	elif input_name == "InactiveResponse":
		if module_name == "SystemState":
			list = _enum_items([["Complete", "Complete"], ["Kill", "Kill"]])
		else:
			list = _enum_items([["Complete", "Complete"], ["Kill", "Kill"], ["Continue", "Continue"]])
	elif input_name == "VelocityMode":
		list = _enum_items([["Linear", "Linear"], ["InCone", "In Cone"]])
	elif input_name in ["CoordinateSpace", "OriginOffsetCoordinateSpace", "RotationCoordinateSpace", "SphereCoordinateSpace", "OffsetCoordinateSpace", "VortexAxisCoordinateSpace", "VortexOriginOffsetCoordinateSpace"]:
		if input_name == "RotationCoordinateSpace" and module_name.contains("MeshOrientation"):
			list = _enum_items([["Mesh", "Mesh"], ["Local", "Local"], ["World", "World"], ["Simulation", "Simulation"]])
		else:
			list = _enum_items([["Local", "Local"], ["World", "World"], ["Simulation", "Simulation"]])
	elif input_name == "SpriteSizeMode":
		list = _enum_items([["Uniform", "Uniform"], ["RandomUniform", "Random Uniform"], ["RandomNonUniform", "Random Non-Uniform"], ["NonUniform", "Non-Uniform"], ["DirectSet", "Direct Set"], ["Unset", "Unset"]])
	elif input_name == "ColorMode":
		list = _enum_items([["DirectSet", "Direct Set"], ["RandomHue/Saturation/Value", "Random HSV"], ["Unset", "Unset"]])
	elif input_name == "PositionMode":
		list = _enum_items([["SimulationPosition", "Simulation Position"]])
	elif input_name == "LifetimeMode":
		list = _enum_items([["DirectSet", "Direct Set"], ["Random", "Random"]])
	elif input_name == "MassMode":
		list = _enum_items([["NewEnumerator0", "Default (Mass of 1)"], ["DirectSet", "Direct Set"], ["Random", "Random"], ["Unset", "Unset"]])
	elif input_name == "SpriteRotationMode":
		list = _enum_items([["Unset", "Unset"], ["Random", "Random"]])
	elif input_name == "SpriteUVMode":
		list = _enum_items([["Unset", "Unset"], ["RandomX", "Random X"], ["RandomY", "Random Y"], ["RandomX/Y", "Random X / Y"], ["Custom", "Custom"]])
	elif input_name == "MeshScaleMode":
		list = _enum_items([["Unset", "Unset"], ["Uniform", "Uniform"], ["NonUniform", "Non-Uniform"], ["RandomUniform", "Random Uniform"], ["RandomNonUniform", "Random Non-Uniform"]])
	elif input_name == "KillShape":
		list = _enum_items([["Box", "Box"], ["Sphere", "Sphere"], ["Plane", "Plane"], ["Slab", "Slab"], ["Cone", "Cone"]])
	elif input_name == "SurfaceExpansionMode":
		list = _enum_items([["Inside", "Inside"], ["Centered", "Centered"], ["Outside", "Outside"]])
	elif input_name == "RandomnessMode":
		list = _enum_items([["SimulationDefaults", "Simulation Defaults"], ["Deterministic", "Deterministic"]])
	elif input_name == "ScaleSpriteSizeMode":
		list = _enum_items([["UniformCurve", "Uniform Curve"]])
	elif input_name == "NoiseQuality/Cost":
		list = _enum_items([["NewEnumerator0", "Low (16^3)"], ["NewEnumerator1", "Medium (32^3)"], ["NewEnumerator2", "High (64^3)"]])
	elif input_name == "EvaluationType":
		list = _enum_items([["SpawnOnly", "Spawn Only"], ["EveryFrame", "Every Frame"]])
	elif input_name == "FacingMode":
		list = _enum_items([["FaceCamera", "Face Camera"], ["FaceCameraPlane", "Face Camera Plane"], ["FaceCameraPosition", "Face Camera Position"], ["FaceCameraDistanceBlend", "Distance Blend"], ["CustomFacingVector", "Custom Vector"]])
	elif input_name == "Alignment":
		list = _enum_items([["Unaligned", "Unaligned"], ["VelocityAligned", "Velocity Aligned"], ["CustomAlignment", "Custom Alignment"]])
	elif input_name == "SortMode":
		list = _enum_items([["None", "None"], ["ViewDepth", "View Depth"], ["ViewDistance", "View Distance"], ["CustomAscending", "Custom Ascending"], ["CustomDescending", "Custom Descending"]])
	elif input_name == "SourceMode":
		list = _enum_items([["Particles", "Particles"], ["Emitter", "Emitter"]])
	elif input_name == "SubUVAnimationMode":
		list = _enum_items([["Linear", "Linear"]])
	elif input_name == "TorusMode":
		list = _enum_items([["Torus", "Torus"], ["Ring", "Ring"], ["TorusKnot", "Torus Knot"]])
	elif input_name == "TorusDistributionMode":
		list = _enum_items([["Random", "Random"], ["Direct", "Direct"]])

	if not list.is_empty() and current_value is String:
		var current := str(current_value)
		var found := false
		for opt in list:
			if opt.value == current:
				found = true
				break
		if not found and not current.is_empty():
			list.append({"value": current, "label": current})
	return list

static func is_color_array(input_name: String, value: Variant, target_type: String = "") -> bool:
	if value is Color or target_type == "Color":
		return true
	if value is Array and value.size() == 4:
		var lower := input_name.to_lower()
		return lower.contains("color") or lower.contains("tint") or lower.contains("rgba")
	return false

static func is_numeric_array(value: Variant) -> bool:
	if not value is Array or value.size() < 2 or value.size() > 4:
		return false
	for item in value:
		if not (item is float or item is int):
			return false
	return true

const INTEGER_PARAM_NAMES := {
	"numcellsmaxaxis": true,
	"numcells": true,
	"cellcount": true,
	"gridresolution": true,
	"resolutionx": true,
	"resolutiony": true,
	"resolutionz": true,
	"pressureiterations": true,
	"iterations": true,
	"substeps": true,
	"maxsubsteps": true,
	"solveriterations": true,
	"relaxationiterations": true,
	"particlespercell": true,
	"maxparticles": true,
	"maxparticlecount": true,
	"preallocationcount": true,
	"allocationcount": true,
	"spawncount": true,
	"loopcount": true,
	"burstcount": true,
	"emittercount": true,
	"rngseed": true,
	"randomseed": true,
	"seed": true,
	"fixedseed": true,
	"spawngroup": true,
	"spawngroupmask": true,
	"sortorder": true,
	"sortorderhint": true,
	"lodindex": true,
	"materialindex": true,
	"meshindex": true,
	"rendererindex": true,
	"stageindex": true,
	"parameterindex": true,
	"subuvcolumns": true,
	"subuvrows": true,
	"columns": true,
	"rows": true,
	"frame": true,
	"startframe": true,
	"endframe": true,
	"frameindex": true,
	"tile": true,
	"tilex": true,
	"tiley": true,
	"tiles": true,
	"sdfsmoothingradius": true,
	"smoothingradius": true,
	"smoothingiterations": true,
	"kernelradius": true,
	"kernelsize": true,
	"poolsizex": true,
	"poolsizey": true,
	"maxneighbors": true,
	"neighborcount": true,
	"executionorder": true,
	"priority": true,
	"channel": true,
	"bitmask": true,
	"mask": true,
}

static func _normalize_param_key(input_name: String) -> String:
	var s := input_name.strip_edges()
	if s.begins_with("User."):
		s = s.trim_prefix("User.")
	return s.to_lower().replace(" ", "").replace("_", "").replace("-", "").replace("/", "").replace(".", "")

static func is_integer_param(module_name: String, input_name: String, target_type: String = "") -> bool:
	var tt := target_type.strip_edges().to_lower()
	if tt in ["int", "int32", "int64", "uint", "uint32", "integer"]:
		return true
	if not module_name.is_empty():
		var live_map: Dictionary = Registry.LIVE_INPUTS.get(module_name, {})
		if live_map.get(input_name, "") == "int":
			return true
	var key := _normalize_param_key(input_name)
	if INTEGER_PARAM_NAMES.has(key):
		return true
	# Do not coerce explicit float multipliers/scales/rates
	if key.ends_with("mult") or key.ends_with("scale") or key.ends_with("ratio") or key.ends_with("factor") or key.ends_with("rate") or key.ends_with("time") or key.ends_with("duration"):
		return false
	for suffix: String in ["iterations", "count", "seed", "index", "columns", "rows", "percell", "maxaxis", "substeps", "groupmask", "spawngroup"]:
		if key.ends_with(suffix):
			return true
	return false

static func is_non_negative_int_param(input_name: String) -> bool:
	var key := _normalize_param_key(input_name)
	if key.contains("seed") or key.contains("sortorder") or key.contains("offset"):
		return false
	return true

static func mesh_param_kind(module_name: String, input_name: String, value: Variant, target_type: String = "") -> String:
	var tt := target_type.strip_edges().to_lower()
	if tt.contains("skeletalmesh") or tt.contains("skeleton"):
		return "skeletal_mesh"
	if tt.contains("staticmesh") or tt == "mesh" or tt == "di<mesh>":
		return "static_mesh"
	var key := _normalize_param_key(input_name)
	if key in ["skeletalmesh", "skeleton", "skeletalmeshasset", "skeletalmeshparameter"]:
		return "skeletal_mesh"
	if key in ["staticmesh", "staticmeshasset", "meshasset", "defaultmesh", "previewmesh", "meshparameter"]:
		return "static_mesh"
	if module_name.contains("SkeletalMesh") and key.contains("mesh") and not key.contains("mode") and not key.contains("type") and not key.contains("index") and not key.contains("scale") and not key.contains("lod"):
		if value is String or value is Mesh or value == null:
			return "skeletal_mesh"
	if module_name.contains("StaticMesh") and key.contains("mesh") and not key.contains("mode") and not key.contains("type") and not key.contains("index") and not key.contains("scale") and not key.contains("lod"):
		if value is String or value is Mesh or value == null:
			return "static_mesh"
	if value is String:
		var trimmed: String = str(value).strip_edges()
		if trimmed.begins_with("{") and (trimmed.contains('"PreviewMesh"') or trimmed.contains('"DefaultMesh"') or trimmed.contains('"SkinningMode"')):
			return "skeletal_mesh" if (trimmed.contains('"SkinningMode"') or key.contains("skel")) else "static_mesh"
	return ""

static func extract_mesh_path(value: Variant) -> String:
	if value is Resource:
		return value.resource_path if not value.resource_path.is_empty() else value.resource_name
	if value is String:
		var trimmed: String = str(value).strip_edges()
		if trimmed.begins_with("{"):
			var parsed: Variant = JSON.parse_string(trimmed)
			if parsed is Dictionary:
				var def_m := str(parsed.get("DefaultMesh", ""))
				if not def_m.is_empty() and def_m != "None":
					return def_m
				var prev_m := str(parsed.get("PreviewMesh", ""))
				if not prev_m.is_empty() and prev_m != "None":
					return prev_m
			return ""
		return trimmed
	return ""

static func apply_mesh_path_to_value(original: Variant, new_path: String) -> Variant:
	if original is String and original.strip_edges().begins_with("{"):
		var parsed: Variant = JSON.parse_string(original)
		if parsed is Dictionary:
			var copy: Dictionary = parsed.duplicate(true)
			var stored := new_path if not new_path.is_empty() else "None"
			if copy.has("DefaultMesh"):
				copy["DefaultMesh"] = stored
			if copy.has("PreviewMesh"):
				copy["PreviewMesh"] = stored
			return JSON.stringify(copy)
	return new_path

static func infer_value_type(module_name: String, input_name: String, value: Variant, target_type: String = "") -> String:
	var mesh_kind := mesh_param_kind(module_name, input_name, value, target_type)
	if not mesh_kind.is_empty():
		return mesh_kind
	if value is bool:
		return "bool"
	if value is int:
		return "int"
	if value is float:
		if is_integer_param(module_name, input_name, target_type):
			return "int"
		return "float"
	if value is Color or is_color_array(input_name, value, target_type):
		return "color"
	if value is Vector2 or (is_numeric_array(value) and value.size() == 2):
		return "vec2"
	if value is Vector3 or (is_numeric_array(value) and value.size() == 3):
		return "vec3"
	if value is Vector4 or (is_numeric_array(value) and value.size() == 4):
		return "vec4"
	if value is String:
		if not enum_options(module_name, input_name, value).is_empty():
			return "enum"
		return "string"
	if value is Dictionary:
		var kind := str(value.get("kind", ""))
		if not kind.is_empty():
			return kind
	return "unknown"

static func input_visible_for_module(module: Resource, input_name: String) -> bool:
	if module == null:
		return true
	var name: String = module.module_name
	if name == "KillParticlesInVolume":
		var shape: String = str(module.get_input("KillShape", "Box"))
		if input_name == "BoxSize":
			return shape == "Box"
		if input_name == "SphereRadius":
			return shape == "Sphere"
		if input_name == "PlaneNormal":
			return shape == "Plane"
		if input_name in ["SlabAxis", "SlabWidth"]:
			return shape == "Slab"
		if input_name in ["ConeAxis", "ConeAngle", "ConeLength"]:
			return shape == "Cone"
	elif name == "V2/InitializeParticle":
		var lt_mode: String = str(module.get_input("LifetimeMode", "Random"))
		if input_name == "Lifetime" and lt_mode == "Random":
			return false
		if input_name in ["LifetimeMin", "LifetimeMax"] and lt_mode == "DirectSet":
			return false
		var size_mode: String = str(module.get_input("SpriteSizeMode", "RandomNonUniform"))
		if size_mode == "Unset" and input_name in ["SpriteSizeMin", "SpriteSizeMax", "UniformSpriteSize", "SpriteSize"]:
			return false
		if size_mode == "Uniform" and input_name in ["SpriteSizeMin", "SpriteSizeMax"]:
			return false
		if size_mode in ["RandomUniform", "RandomNonUniform"] and input_name == "UniformSpriteSize":
			return false
		var color_mode: String = str(module.get_input("ColorMode", "DirectSet"))
		if color_mode == "Unset" and input_name == "Color":
			return false
	elif name == "BoxLocation":
		if input_name in ["SurfaceOnlyBandThickness", "SurfaceExpansionMode"] and not bool(module.get_input("SurfaceOnly", false)):
			return false
		if input_name in ["RotateBoxOnAxis", "NormalizedBoxRotationAngle"] and not bool(module.get_input("RotateBox", false)):
			return false
		if input_name == "SpawnGroupMask" and not bool(module.get_input("MaskSpawnGroup", false)):
			return false
		if input_name in ["RandomSeed", "FixedRandomSeed"] and not bool(module.get_input("OverrideSeed", false)):
			return false
	elif name == "AddVelocityFromPoint":
		if input_name in ["VelocityFalloffDistance", "InvertVelocityFalloff"] and not bool(module.get_input("UseFalloffDistance", false)):
			return false
	elif name == "Drag@1.0":
		if input_name == "Drag" and not bool(module.get_input("UseLinearDrag", true)):
			return false
		if input_name == "RotationalDrag" and not bool(module.get_input("UseRotationalDrag", false)):
			return false
	return true

const CATEGORY_ORDER := [
	"Texture",
	"Lifetime",
	"Color",
	"Sprite Attributes",
	"Simulation & Grid",
	"Solver & Pressure",
	"Emission & Spawn",
	"Forces & Collision",
	"Bounds & Boundaries",
	"Whitewater & Secondary",
	"Rendering & Material",
	"Lifecycle & Looping",
	"Position & Mass",
	"Mesh Attributes",
	"Ribbon Attributes",
	"Box Dimensions",
	"Surface",
	"Rotation",
	"Randomness & Masking",
	"Looping",
	"Lifecycle",
	"Parameter Index 0",
	"General",
	"Advanced",
	"Source info",
]

static func category_sort_index(category: String) -> int:
	var idx := CATEGORY_ORDER.find(category)
	return idx if idx >= 0 else CATEGORY_ORDER.find("General")

static func input_group_for_module(module_name: String, input_name: String) -> String:
	if module_name == "V2/InitializeParticle":
		if input_name.contains("Lifetime"):
			return "Lifetime"
		if input_name.contains("Color") or input_name.contains("Hue") or input_name.contains("Saturation") or input_name in ["AdjustAlpha", "AdjustValue", "AlphaRange", "ValueRange"]:
			return "Color"
		if input_name.contains("Sprite"):
			return "Sprite Attributes"
		if input_name.contains("Mesh"):
			return "Mesh Attributes"
		if input_name.contains("Ribbon"):
			return "Ribbon Attributes"
		return "Position & Mass"
	if module_name == "BoxLocation":
		if input_name.begins_with("Surface"):
			return "Surface"
		if input_name.contains("Rotate"):
			return "Rotation"
		if input_name.contains("Random") or input_name.contains("Seed") or input_name.contains("SpawnGroup"):
			return "Randomness & Masking"
		return "Box Dimensions"
	if module_name in ["EmitterState", "SystemState"]:
		if input_name.begins_with("Loop") or input_name.contains("Loop"):
			return "Looping"
		return "Lifecycle"
	if module_name.begins_with("DynamicMaterialParameters"):
		if input_name.contains("Index0") or input_name.begins_with("Param") or input_name == "WriteParameterIndex0":
			return "Parameter Index 0"
	return parameter_category(module_name, input_name)

static func parameter_category(context_name: String, input_name: String) -> String:
	var key := _normalize_param_key(input_name)
	if key in ["texture", "texture2d", "textureobject", "miplevel"]:
		return "Texture"
	if context_name != "UserParameters":
		for token in ["sourcepath", "exporter", "versionid", "metadat", "sourcehash"]:
			if key.contains(token):
				return "Source info"
		for token in ["binding", "debug", "diagnostic", "platform", "execution", "determinism", "culling", "scalability", "interpolatedspawn", "randomseed", "warmup", "fixedbounds", "initialownervelocity"]:
			if key.contains(token):
				return "Advanced"
	if context_name == "Renderer" and key not in ["alignment", "facingmode", "subimagesize", "material", "sortmode", "pivotinuvspace", "uvscale", "motionvectorsetting", "sourcemode"]:
		return "Advanced"
	if key.contains("whitewater") or key.contains("foam") or key.contains("spray") or key.contains("bubble") or key.contains("splash") or key.contains("secondary"):
		return "Whitewater & Secondary"
	if key.contains("pressure") or key.contains("picflip") or key.contains("solver") or key.contains("substep") or key.contains("relaxation") or key.contains("viscosity") or key.contains("divergence") or key.contains("rasterizationgridforvelocity"):
		return "Solver & Pressure"
	if key.contains("openboundary") or key.contains("showbounds") or key.contains("bounds") or key.contains("waterheight") or key.contains("killshape") or key.contains("boxsize") or key.contains("sphereradius") or key.contains("planenormal") or key.contains("slab") or key.contains("cone"):
		return "Bounds & Boundaries"
	if key.contains("collision") or key.contains("collide") or key.contains("gravity") or key.contains("wind") or key.contains("drag") or key.contains("noise") or key.contains("vortex") or key.contains("velocity") or key.contains("flow") or key.contains("bow") or key.contains("force") or key.contains("attract"):
		return "Forces & Collision"
	if key.contains("render") or key.contains("sdf") or key.contains("material") or key.contains("subuv") or key.contains("subimage") or key.contains("sprite") or key.contains("mesh") or key.contains("ribbon") or key.contains("color") or key.contains("alpha") or key.contains("facing") or key.contains("alignment") or key.contains("sort") or key.contains("smooth"):
		return "Rendering & Material"
	if key.contains("spawn") or key.contains("particlespercell") or key.contains("preallocation") or key.contains("allocation") or key.contains("maxparticles") or key.contains("burst"):
		return "Emission & Spawn"
	if key.contains("grid") or key.contains("cells") or key.contains("resolution") or key.contains("simtarget") or key.contains("localspace") or key.contains("poolsize") or key.contains("kernel") or key.contains("extents"):
		return "Simulation & Grid"
	if key.contains("lifetime") or key.contains("loop") or key.contains("inactive") or key.contains("age") or key.contains("kill") or key.contains("seed") or key.contains("random") or key.contains("determinis"):
		return "Lifecycle & Looping"
	return "General"

static func dynamic_input_presets(pin_type: String, stage_name: String, input_name: String) -> Array[Dictionary]:
	var presets: Array[Dictionary] = []
	var is_particle_stage := stage_name in ["ParticleSpawn", "ParticleUpdate"]
	if not is_particle_stage or input_name == "SpawnRate":
		return presets
	if pin_type == "float":
		presets.append({
			"label": "Random Range Float",
			"value": {"kind": "call", "name": "RandomRangeFloat", "arguments": [{"name": "Minimum", "value": 0.0}, {"name": "Maximum", "value": 1.0}]},
		})
		presets.append({
			"label": "Float from Curve (Normalized Age)",
			"value": {"kind": "call", "name": "FloatFromCurve", "arguments": [{"name": "FloatCurve", "value": {"kind": "curve", "keys": [{"time": 0.0, "value": 0.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0}, {"time": 1.0, "value": 1.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0}]}}, {"name": "CurveIndex", "value": {"kind": "reference", "name": "Particles.NormalizedAge"}}, {"name": "ScaleCurve", "value": 1.0}]},
		})
		presets.append({
			"label": "Lerp Float",
			"value": {"kind": "call", "name": "Lerp_Float", "arguments": [{"name": "A", "value": 0.0}, {"name": "B", "value": 1.0}, {"name": "Alpha", "value": {"kind": "reference", "name": "Particles.NormalizedAge"}}]},
		})
	elif pin_type == "int":
		presets.append({
			"label": "Random Range Int",
			"value": {"kind": "call", "name": "RandomRangeInt", "arguments": [{"name": "Minimum", "value": 0}, {"name": "Maximum", "value": 10}]},
		})
	elif pin_type == "vec3":
		presets.append({
			"label": "Random Range Vector",
			"value": {"kind": "call", "name": "RandomRangeVector", "arguments": [{"name": "Minimum", "value": [-50.0, -50.0, 50.0]}, {"name": "Maximum", "value": [50.0, 50.0, 150.0]}]},
		})
		presets.append({
			"label": "Uniform Vector from Float",
			"value": {"kind": "call", "name": "VectorFromFloat", "arguments": [{"name": "Value", "value": 1.0}]},
		})
	elif pin_type == "vec2":
		presets.append({
			"label": "Uniform Vector2D from Float",
			"value": {"kind": "call", "name": "Vector2DFromFloat", "arguments": [{"name": "Value", "value": 1.0}]},
		})
	return presets

static func attribute_references(pin_type: String, stage_name: String) -> Array[String]:
	var refs: Array[String] = []
	var is_particle_stage := stage_name in ["ParticleSpawn", "ParticleUpdate"]
	if pin_type == "float":
		if is_particle_stage:
			refs.append_array(["Particles.NormalizedAge", "Particles.Age", "Particles.Lifetime"])
		refs.append_array(["Emitter.NormalizedLoopAge", "Emitter.LoopedAge", "Emitter.Age", "System.Age"])
	elif pin_type == "vec3" and is_particle_stage:
		refs.append_array(["Particles.Velocity", "Particles.Position"])
	elif pin_type == "color" and is_particle_stage:
		refs.append_array(["Particles.Color", "Particles.Initial.Color"])
	return refs

static func emitter_presets() -> Array[Dictionary]:
	return [
		{"id": "sprite_fountain", "label": "Fountain (Sprite)", "description": "Continuous upward plume with gravity, drag, and size curve"},
		{"id": "sprite_burst", "label": "Simple Sprite Burst", "description": "Periodic radial particle burst with drag and fade-out size"},
		{"id": "sprite_basic", "label": "Minimal Sprite Emitter", "description": "Starter spawn rate, initialization, velocity, and solver"},
		{"id": "mesh_basic", "label": "Mesh Emitter", "description": "3D mesh particle emitter with gravity and solver"},
		{"id": "empty", "label": "Empty Emitter", "description": "Blank emitter stack with no modules or renderers"},
	]

static func _set_module_input(module: Resource, input_name: String, value: Variant, occurrence: int = 0) -> void:
	var seen := 0
	for entry in module.inputs:
		if entry.input_name == input_name:
			if seen == occurrence:
				entry.value = value
				return
			seen += 1
	var created := InputResource.new()
	created.input_name = input_name
	created.value = value
	module.inputs.append(created)

static func _append_module(emitter: Resource, stage_name: String, module_name: String, overrides: Dictionary = {}) -> Resource:
	var stage: Resource = emitter.get_stage(stage_name)
	if stage == null:
		stage = Stage.new()
		stage.stable_id = NBNativeWorkspaceDocument.new_id()
		stage.stage_name = stage_name
		emitter.stages.append(stage)
	var module := Registry.create_module(module_name)
	if module == null:
		return null
	for key in overrides:
		_set_module_input(module, str(key), overrides[key])
	stage.operations.append(module)
	return module

static func build_preset_emitter(preset_id: String, index: int, schemas: Dictionary) -> Resource:
	var emitter: Resource = NBNativeWorkspaceDocument.new_emitter(index, schemas)
	if preset_id == "empty":
		return emitter
	if preset_id == "sprite_fountain":
		emitter.display_name = "Fountain_%d" % (index + 1) if index > 0 else "Fountain"
		_append_module(emitter, "EmitterUpdate", "EmitterState", {"LoopBehavior": "Infinite", "LoopDuration": 2.0})
		_append_module(emitter, "EmitterUpdate", "SpawnRate", {"SpawnRate": 45.0})
		_append_module(emitter, "ParticleSpawn", "V2/InitializeParticle", {
			"LifetimeMin": 0.9,
			"LifetimeMax": 1.6,
			"Color": [1.0, 0.72, 0.32, 1.0],
			"SpriteSizeMin": [3.0, 3.0],
			"SpriteSizeMax": [6.5, 6.5],
		})
		_append_module(emitter, "ParticleSpawn", "AddVelocity", {
			"VelocityMode": "Linear",
			"Velocity": {"kind": "call", "name": "RandomRangeVector", "arguments": [{"name": "Minimum", "value": [-45.0, -45.0, 140.0]}, {"name": "Maximum", "value": [45.0, 45.0, 240.0]}]},
		})
		_append_module(emitter, "ParticleUpdate", "ParticleState@1.1")
		_append_module(emitter, "ParticleUpdate", "GravityForce", {"Gravity": [0.0, 0.0, -320.0]})
		_append_module(emitter, "ParticleUpdate", "Drag@1.0", {"Drag": 0.4})
		_append_module(emitter, "ParticleUpdate", "ScaleSpriteSize", {
			"UniformCurveSpriteScale": {"kind": "curve", "keys": [
				{"time": 0.0, "value": 0.2, "interp": "Cubic", "arrive": 0.0, "leave": 2.0},
				{"time": 0.25, "value": 1.0, "interp": "Cubic", "arrive": 0.0, "leave": 0.0},
				{"time": 1.0, "value": 0.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
			]},
		})
		_append_module(emitter, "ParticleUpdate", "SolveForcesAndVelocity")
		emitter.renderers.append(NBNativeWorkspaceDocument.new_renderer("SpriteRenderer", schemas))
		return emitter
	if preset_id == "sprite_burst":
		emitter.display_name = "Burst_%d" % (index + 1) if index > 0 else "Radial Burst"
		_append_module(emitter, "EmitterUpdate", "EmitterState", {"LoopBehavior": "Infinite", "LoopDuration": 1.5})
		_append_module(emitter, "EmitterUpdate", "SpawnBurst_Instantaneous", {"SpawnCount": 28, "SpawnTime": 0.0})
		_append_module(emitter, "ParticleSpawn", "V2/InitializeParticle", {
			"LifetimeMin": 0.6,
			"LifetimeMax": 1.1,
			"Color": [0.45, 0.82, 1.0, 1.0],
			"SpriteSizeMin": [3.5, 3.5],
			"SpriteSizeMax": [6.0, 6.0],
		})
		_append_module(emitter, "ParticleSpawn", "AddVelocity", {
			"VelocityMode": "Linear",
			"Velocity": {"kind": "call", "name": "RandomRangeVector", "arguments": [{"name": "Minimum", "value": [-150.0, -150.0, -60.0]}, {"name": "Maximum", "value": [150.0, 150.0, 180.0]}]},
		})
		_append_module(emitter, "ParticleUpdate", "ParticleState@1.1")
		_append_module(emitter, "ParticleUpdate", "GravityForce", {"Gravity": [0.0, 0.0, -240.0]})
		_append_module(emitter, "ParticleUpdate", "Drag@1.0", {"Drag": 1.4})
		_append_module(emitter, "ParticleUpdate", "ScaleSpriteSize", {
			"UniformCurveSpriteScale": {"kind": "curve", "keys": [
				{"time": 0.0, "value": 1.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
				{"time": 1.0, "value": 0.0, "interp": "Linear", "arrive": 0.0, "leave": 0.0},
			]},
		})
		_append_module(emitter, "ParticleUpdate", "SolveForcesAndVelocity")
		emitter.renderers.append(NBNativeWorkspaceDocument.new_renderer("SpriteRenderer", schemas))
		return emitter
	if preset_id == "mesh_basic":
		emitter.display_name = "MeshEmitter_%d" % (index + 1) if index > 0 else "Mesh Emitter"
		_append_module(emitter, "EmitterUpdate", "EmitterState")
		_append_module(emitter, "EmitterUpdate", "SpawnRate", {"SpawnRate": 12.0})
		_append_module(emitter, "ParticleSpawn", "V2/InitializeParticle", {"LifetimeMin": 0.8, "LifetimeMax": 1.4})
		_append_module(emitter, "ParticleSpawn", "AddVelocity", {"Velocity": [0.0, 0.0, 120.0]})
		_append_module(emitter, "ParticleUpdate", "ParticleState@1.1")
		_append_module(emitter, "ParticleUpdate", "GravityForce", {"Gravity": [0.0, 0.0, -220.0]})
		_append_module(emitter, "ParticleUpdate", "SolveForcesAndVelocity")
		emitter.renderers.append(NBNativeWorkspaceDocument.new_renderer("MeshRenderer", schemas))
		return emitter
	# sprite_basic
	_append_module(emitter, "EmitterUpdate", "EmitterState")
	_append_module(emitter, "EmitterUpdate", "SpawnRate")
	_append_module(emitter, "ParticleSpawn", "V2/InitializeParticle")
	_append_module(emitter, "ParticleSpawn", "AddVelocity")
	_append_module(emitter, "ParticleUpdate", "ParticleState@1.1")
	_append_module(emitter, "ParticleUpdate", "SolveForcesAndVelocity")
	emitter.renderers.append(NBNativeWorkspaceDocument.new_renderer("SpriteRenderer", schemas))
	return emitter
