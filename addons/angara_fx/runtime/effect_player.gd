@tool
class_name AngaraEffect3D
extends Node3D
const CurlNoise = preload("res://addons/angara_fx/runtime/curl_noise.gd")
const CPUMath = preload("res://addons/angara_fx/runtime/niagara_cpu_math.gd")
const MeshOrientation = preload("res://addons/angara_fx/runtime/mesh_orientation.gd")
const MeshFacing = preload("res://addons/angara_fx/runtime/mesh_facing.gd")
const NativeSystem = preload("res://addons/angara_fx/runtime/native_system_vm.gd")
## Shared preview/game CPU and native compute player. Effects are ordinary Resources.
## Simulation is per-instance; the effect resource is never mutated by playback.
const Compiler = preload("res://addons/angara_fx/compiler/effect_compiler.gd")
const RendererFilter=preload("renderer_filter.gd")
const RendererAttributes=preload("renderer_attributes.gd")
const RuntimeOperation=preload("runtime_operation.gd")
const PARTICLE_ATTRIBUTE_STRIDE: int=6 # SubUV, dynamic1..3, relative time, signed/HDR particle color.
const Values = preload("res://addons/angara_fx/runtime/value_evaluator.gd")
const GPUBackend = preload("res://addons/angara_fx/runtime/gpu_backend.gd")
const Ribbons = preload("res://addons/angara_fx/runtime/ribbon_geometry.gd")
const VertexColors = preload("res://addons/angara_fx/runtime/vertex_color_texture.gd")
const SourceRNG = preload("res://addons/angara_fx/runtime/source_rng.gd")
const SourceClock = preload("res://addons/angara_fx/runtime/source_clock.gd")
const Lifecycle = preload("res://addons/angara_fx/runtime/lifecycle.gd")
const LifecycleModule = preload("res://addons/angara_fx/document/nb_module.gd")
const LinearColor = preload("res://addons/angara_fx/runtime/linear_color.gd")
const Attributes = preload("res://addons/angara_fx/compiler/attribute_layout.gd")
const CompositeSprites = preload("res://addons/angara_fx/runtime/composite_sprite_renderer.gd")
const ViewExposure = preload("res://addons/angara_fx/runtime/material_view_exposure.gd")
const SystemMaterialComposer = preload("res://addons/angara_fx/materials/conversion/system_material_composer.gd")
const MaterialProgram = preload("res://addons/angara_fx/materials/conversion/material_program.gd")
const NativeBounds = preload("res://addons/angara_fx/runtime/native_component_bounds.gd")
const AttractionForces = preload("res://addons/angara_fx/runtime/attraction_forces.gd")
const PixelCoverage = preload("res://addons/angara_fx/runtime/sprite_pixel_coverage.gd")
const RefractionPass = preload("res://addons/angara_fx/runtime/refraction_pass.gd")
const NativeSurfacePass = preload("res://addons/angara_fx/runtime/native_surface_pass.gd")
const NativeParticles = preload("native_vm_particles.gd")
const NativeIDs = preload("native_vm_ids.gd")
const NativeEvents = preload("native_vm_events.gd")
const ParticleReaders = preload("native_vm_particle_readers.gd")
const SpriteFacing = preload("sprite_facing.gd")
const ParticleLights = preload("particle_lights.gd")
const NativeParameters = preload("native_vm_parameters.gd")
const SavedEffects = preload("saved_effects.gd")
const SharedEffectBank = preload("shared_effect_bank.gd")
const Scalability = preload("scalability.gd")
const Grid2D = preload("grid2d_simulation.gd")
const Flip3D = preload("flip3d_runtime.gd")
const Grid2DFluid = preload("grid2d_fluid_runtime.gd")

## Emitted each tick when an emitter runs an ExportParticleData module.
signal particle_data_exported(emitter_name: String, records: Array[Dictionary])

var _saved_path := ""
var _applying_save := false
var _authoring_preview := false
var _scene_refraction_binding: Node
var _scene_refraction_effect: Resource
var _saved_revision: NBNativeEffectRevision
var _needs_rd_reinit: bool = false

@export var effect: Resource:
	set(value):
		if not _applying_save:
			SavedEffects.unwatch(self, _saved_path)
			_saved_path = SavedEffects.document_path(value)
		effect = value
		if is_inside_tree() and not _applying_save:
			restart()

func assign_effect_no_restart(value: Resource) -> void:
	SavedEffects.unwatch(self, _saved_path)
	_saved_path = SavedEffects.document_path(value)
	_applying_save = true
	effect = value
	_applying_save = false
@export var autoplay: bool = true
@export var seed: int = 1
@export_range(0.001, 0.1, 0.001) var fixed_step: float = 0.0166666666667
var _explicit_particle_limit := false
## The exported Niagara maximum and explicit player limits apply in every profile.
## Verified comparisons grow on demand up to the native VM execution limit.
@export_range(0, 100000, 1, "or_greater") var max_particles_per_emitter: int = 100000:
	set(value):
		_explicit_particle_limit = true
		max_particles_per_emitter = value
	get:
		if not _explicit_particle_limit and has_meta("_nb_execution_profile"):
			var profile: Variant = get_meta("_nb_execution_profile")
			if profile is Dictionary and profile.get("verified", false) == true:
				return 1000000
		return max_particles_per_emitter
@export var playing: bool = true
@export_group("Data Interfaces & Fluids")
@export var skeleton_override: Skeleton3D
@export var spline_override: Path3D
@export var heightfield_texture: Texture2D
@export var fluid_collider_nodes: Array[Node3D] = []
var _fluid_domain := preload("fluid_collision_domain.gd").new()
var _fluid_frame_colliders: Array = []
var _fluid_needs_scene_step: bool:
	get: return not _flip3d_solvers.is_empty() or not _grid2d_fluid_solvers.is_empty() or not fluid_collider_nodes.is_empty() or not _fluid_domain.overlaps.is_empty() or not _fluid_frame_colliders.is_empty()
@export_group("")
var _attached_volume_sequences: Array[Dictionary] = []
## Instance-only parameter values, keyed by their full Niagara name (User.Name).
@export var user_parameters: Dictionary = {}:
	set(values):
		# Exported scenes and game code may supply the same Dictionary to several players.
		user_parameters = values.duplicate(true)
		if _shared_follower_active and is_inside_tree():
			_resync_shared_registration()
## Scene scalability inputs for original System/Emitter programs.
@export var source_lod_distance_fraction: float = 0.0
@export var source_spawn_count_scale: float = 1.0
## Niagara's global quality level. Unreal's default scalability level is 3 (Epic).
@export_range(0, 31, 1) var source_quality_level: int = 3
## Explicit opt-in; keeps source GPU requirements and emits a fallback diagnostic.
@export var allow_gpu_cpu_fallback: bool = false
## Explicit source comparison mode. Missing/stale/partial compiled contracts block.
## A transient deterministic capture contract does not change authored source flags.
@export var use_compiled_source_rng: bool = false
## Source trace channels map to this world's collider layers. Complex traces
## require explicit complex_channel_masks. Ordinary Godot bodies block all source
## channels; niagara_trace_channels metadata preserves imported response masks.
@export var collision_settings: Dictionary = {}
## A verified native order and compatible sealed material programs are required.
@export var use_scoped_sprite_rendering: bool = true:
	set(value):
		use_scoped_sprite_rendering = value
		NBNativeEffectController.set_scoped_sig_locked(self, false)
@export_group("Scalability & Culling")
## Optional distance culling in meters (0.0 disables culling, preserving default behavior).
@export_range(0.0, 10000.0, 0.5, "or_greater") var max_simulation_distance: float = 0.0
## Optional near-LOD throttling distance in meters: steps every 2nd frame (~30 Hz) beyond this distance
## while preserving exact accumulated simulation time (0.0 disables throttling).
@export_range(0.0, 10000.0, 0.5, "or_greater") var lod_throttle_distance: float = 0.0
## Optional far-LOD throttling distance in meters: steps every 4th frame (~15 Hz) beyond this distance
## while preserving exact accumulated simulation time (0.0 disables far throttling).
@export_range(0.0, 10000.0, 0.5, "or_greater") var lod_far_throttle_distance: float = 0.0
## When true and max_simulation_distance > 0, automatically updates source_lod_distance_fraction (0..1)
## from the active camera distance for Niagara LOD curves and spawn-rate scaling.
@export var auto_update_lod_distance_fraction: bool = false
## When true and max_simulation_distance > 0, hides the effect while beyond max_simulation_distance.
@export var cull_visibility_beyond_distance: bool = true
## Camera frustum culling policy when the effect's world bounds are outside the active Camera3D frustum.
@export_enum("Disabled", "Skip Render Offscreen", "Pause Offscreen", "Throttle Offscreen (15 Hz)") var frustum_cull_mode: int = 1
## World-space margin in meters added around the effect bounds before frustum culling triggers.
@export_range(0.0, 50.0, 0.5, "or_greater") var frustum_cull_margin: float = 4.0
## When true, promotes compatible CPU emitters (without CPU VM/events/ribbons) to persistent GPU compute automatically.
@export var prefer_gpu_simulation: bool = false
## Controls whether simulation continues advancing age while hidden in the scene tree (renderer sync is always skipped while hidden).
@export_enum("Simulate When Hidden", "Pause When Hidden") var hidden_simulation_mode: int = 0
## Distance in meters where spawn-rate LOD scaling begins (0.0 disables spawn-rate LOD).
@export_range(0.0, 10000.0, 0.5, "or_greater") var lod_spawn_scale_start_distance: float = 0.0
## Distance in meters where spawn-rate reaches lod_min_spawn_scale.
@export_range(0.0, 10000.0, 0.5, "or_greater") var lod_spawn_scale_end_distance: float = 0.0
## Minimum spawn count multiplier applied at and beyond lod_spawn_scale_end_distance.
@export_range(0.0, 1.0, 0.05) var lod_min_spawn_scale: float = 0.25
## Maximum camera distance in meters for deferred refraction pass (0.0 disables distance culling of refraction).
@export_range(0.0, 10000.0, 0.5, "or_greater") var refraction_max_distance: float = 0.0
## Automatically apply project-wide NiagaraScalability quality tier overrides (spawn scale, distance culling, LOD bias, refraction).
@export var follow_project_scalability: bool = true
@export_group("Data Interfaces & Collections")
## Shared NiagaraParameterCollection resources whose parameters sync live into this effect.
@export var parameter_collections: Array[Resource] = []:
	set(value):
		_disconnect_parameter_collections()
		parameter_collections = value
		_connect_parameter_collections()
## AudioServer bus name to sample for AudioSpectrum modules (requires AudioEffectSpectrumAnalyzer on that bus).
@export var audio_spectrum_bus: String = "Master"
@export_group("Rendering & Layers")
## 3D render layers bitmask applied to all particle meshes, sprites, ribbons, decals and lights.
@export_flags_3d_render var render_layers: int = 1:
	set(value):
		render_layers = value
		if is_inside_tree():
			_apply_render_settings()
## Shadow casting mode applied to all particle GeometryInstance3D renderers.
@export var cast_shadow: GeometryInstance3D.ShadowCastingSetting = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF:
	set(value):
		cast_shadow = value
		if is_inside_tree():
			_apply_render_settings()
## Offset added to the render_priority of all particle materials in this player.
@export_range(-128, 127, 1) var render_priority_offset: int = 0:
	set(value):
		render_priority_offset = clampi(value, -128, 127)
		if is_inside_tree():
			_apply_render_settings()
## LOD bias multiplier applied to auto-LOD mesh renderers (<1.0 prefers lower-poly LODs earlier for higher FPS).
@export_range(0.05, 4.0, 0.05) var mesh_lod_bias: float = 1.0:
	set(value):
		mesh_lod_bias = clampf(value, 0.05, 4.0)
		if is_inside_tree():
			_apply_render_settings()
@export_group("Simulation Instancing")
## Shares particle simulation across repeated copies via K phase-offset masters and batched MultiMesh rendering.
@export var shared_simulation_enabled: bool = false:
	set(value):
		if shared_simulation_enabled == value:
			return
		shared_simulation_enabled = value
		if is_inside_tree() and not _shared_master_role:
			restart()
## Number of independent phase-offset master simulations shared across instanced copies (1..8).
@export_range(1, 8, 1) var shared_simulation_variants: int = 3
## When true with shared_simulation_enabled, keeps the shared master group warm even if all instances despawn.
@export var prewarm_on_ready: bool = false
@export_group("Collisions")
## Enables GPU Scene Depth-Buffer collision on GPU-simulated emitters (requires Forward+/Mobile + NBNativeRasterPass).
@export var gpu_depth_collision_enabled: bool = false:
	set(value):
		gpu_depth_collision_enabled = value
		if is_inside_tree() and not _shared_follower_active:
			set_gpu_depth_collision(gpu_depth_collision_enabled, gpu_depth_collision_restitution, gpu_depth_collision_friction, gpu_depth_collision_thickness)
@export_range(0.0, 1.0, 0.05) var gpu_depth_collision_restitution: float = 0.5:
	set(value):
		gpu_depth_collision_restitution = clampf(value, 0.0, 1.0)
		if is_inside_tree() and gpu_depth_collision_enabled and not _shared_follower_active:
			set_gpu_depth_collision(true, gpu_depth_collision_restitution, gpu_depth_collision_friction, gpu_depth_collision_thickness)
@export_range(0.0, 1.0, 0.05) var gpu_depth_collision_friction: float = 0.2:
	set(value):
		gpu_depth_collision_friction = clampf(value, 0.0, 1.0)
		if is_inside_tree() and gpu_depth_collision_enabled and not _shared_follower_active:
			set_gpu_depth_collision(true, gpu_depth_collision_restitution, gpu_depth_collision_friction, gpu_depth_collision_thickness)
@export_range(0.02, 2.0, 0.02) var gpu_depth_collision_thickness: float = 0.25:
	set(value):
		gpu_depth_collision_thickness = maxf(value, 0.01)
		if is_inside_tree() and gpu_depth_collision_enabled and not _shared_follower_active:
			set_gpu_depth_collision(true, gpu_depth_collision_restitution, gpu_depth_collision_friction, gpu_depth_collision_thickness)
@export_group("")

var simulation_time: float = 0.0
var diagnostics: Array[Dictionary] = []
var _emitters: Array[Dictionary] = []
var _accumulator: float = 0.0
var _tick: int = 0
var _native_system: RefCounted
var _native_debug_boxes: MeshInstance3D
var _collision_world: RefCounted
var _collision_initialization_errors: Array[String]=[]
var _uses_collision: bool = false
var _last_physics_render_frame: int = -1
var _physics_pending_delta: float = 0.0
var _native_system_seed: int=0
var _capacity_reported: bool = false
var _source_transform: Transform3D = Transform3D.IDENTITY
var _step_source_start: Transform3D = Transform3D.IDENTITY
var _step_source_end: Transform3D = Transform3D.IDENTITY
var _run_step: float = 1.0 / 60.0
var _instance_parameters: Dictionary = {}
var _source_clock: RefCounted
var _source_variable_tick: bool=false
var _simulation_started: bool = false
var _composite: RefCounted
var _composite_contexts: Array[Dictionary] = []
var _scoped_signature: int = 0
var _scoped_status: Dictionary = {}
var _render_filter_enabled: bool = false
var _render_emitter_filter: PackedStringArray = []
var _native_bounds: RefCounted
var _native_bounds_signature: int = 0
var _native_bounds_result: Dictionary = {}
var _native_bounds_omitted: Array[String] = []
var _system_lifecycle: Dictionary = {}
var _system_state: Dictionary = {}
var _system_updated: bool = false
var _system_update_on_spawn: int = 1
var _lifecycle_delta: float = 0.0
var _owner_execution_state: int = Lifecycle.ACTIVE
var _lifecycle_failed: bool = false
var _refraction_pass: WeakRef
var _native_surface_pass: WeakRef
var _native_surface_status: Dictionary = {"active":false}
var _temporal_view_reported: bool = false
var _native_events: NBNativeVMEvents=NBNativeVMEvents.new()
var _event_execution_order: Array=[]
var _particle_readers: NBNativeVMReaders=NBNativeVMReaders.new()
var _particle_light_pass: WeakRef
var _particle_light_status: Dictionary={"active":false,"records":0}
var _particle_light_error_key: int=0
var _context_batch_active: bool=false
var _context_epoch: int=0
var _lod_culled: bool = false
var _lod_skip_toggle: bool = false
var _lod_frame_counter: int = 0
var _lod_accum_delta: float = 0.0
var _frustum_culled: bool = false
var _skip_render_sync: bool = false
var _refraction_distance_culled: bool = false
var _base_spawn_count_scale: float = -1.0
var _pool_reparenting: bool = false
var _dropped_realtime_seconds: float = 0.0
## Whole fixed ticks dropped by the per-frame budget of the player's own accumulator.
var _dropped_substeps: int = 0
## Collision players step from _physics_process; its queue holds at most 0.1 s.
var _physics_input_seconds: float = 0.0
var _dropped_physics_seconds: float = 0.0
var _missing_camera_reported: bool = false
var _hidden_effect_reported: bool = false
var _shared_master_role: bool = false
var _shared_follower_active: bool = false
var _last_scalability_rev: int = -1
var _grid2d_map: Dictionary = {}
var _flip3d_solvers: Array = []
var _grid2d_fluid_solvers: Array = []
var _connected_collections: Array[Resource] = []
var _audio_bands_cache: PackedFloat32Array = PackedFloat32Array()

# Only established intrinsic writes are specialized. Unknown/new modules retain
# the complete context refresh, including arbitrary typed attributes.
const OPERATION_WRITES={
	"ParticleState@1.0":["Particles.Age","Particles.NormalizedAge","Particles.Alive","Particles.Lifetime"],
	"ParticleState@1.1":["Particles.Age","Particles.NormalizedAge","Particles.Alive","Particles.Lifetime"],
	"Color":["Particles.Color"],"ScaleColor@1.0":["Particles.Color"],
	"GravityForce":["Transient.PhysicsForce"],"NeighborGrid3D":["Transient.PhysicsForce"],"AudioSpectrum":["Transient.PhysicsForce","Particles.SpriteSize","Particles.Color"],"CameraQuery":["Particles.Alive","Particles.Color"],"SampleTexture2D":["Particles.Color","Particles.Position","Particles.Alive"],"SetRibbonID":[],"ExportParticleData":[],"Grid2DWrite":[],"VortexForce":["Transient.PhysicsForce"],"VortexForce@1.1":["Transient.PhysicsForce"],
	"WindForce@1.0":["Transient.PhysicsForce"],"KillParticlesInVolume":["Particles.Alive"],
	"BoxLocation":["Particles.Position","StackContext.Position"],
	"CylinderLocation":["Particles.Position","StackContext.Position"],
	"GridLocation":["Particles.Position","StackContext.Position"],
	"StaticMeshLocation":["Particles.Position","StackContext.Position","Particles.Velocity","Particles.StaticMeshLocation.SampledUV"],"DissolveMask":["Particles.Alive"],
	"SplineLocation":["Particles.Position","StackContext.Position","Particles.Velocity"],
	"SkeletalMeshLocation":["Particles.Position","StackContext.Position","Particles.Velocity"],
	"BeamSetup":["Particles.Position","StackContext.Position"],
	"V2/CurlNoiseForce@1.0":["Transient.PhysicsForce"],"V2/CurlNoiseForce@1.1":["Transient.PhysicsForce"],"V2/CurlNoiseForce@1.2":["Transient.PhysicsForce"],
	"LineAttractionForce":["Transient.PhysicsForce"],"LineAttractionForce@1.0":["Transient.PhysicsForce"],
	"PointAttractionForce":["Transient.PhysicsForce","Particles.Alive"],
	"AddVelocity":["Particles.Velocity"],"AddVelocity@1.0":["Particles.Velocity"],"AddVelocityFromPoint":["Particles.Velocity"],"AddVelocityInCone":["Particles.Velocity"],
	"ScaleVelocity":["Particles.Velocity"],
	"RotateAroundPoint":["Particles.Position","StackContext.Position"],
	"ScaleRibbonWidth":["Particles.RibbonWidth"],
	"ScaleMeshSizeBySpeed":["Particles.Scale","Transient.MeshScaleFactor"],
	"Collision":["Particles.Position","StackContext.Position","Particles.Velocity","Particles.Alive"],
	"GenerateLocationEvent":[],
	"GenerateDeathEvent":[],
	"GenerateCollisionEvent":[],
	"Drag":["Transient.PhysicsDrag","Transient.PhysicsRotationalDrag","Transient.DragIgnoreMass"],
	"Drag@1.0":["Transient.PhysicsDrag","Transient.PhysicsRotationalDrag","Transient.DragIgnoreMass"],
	"Drag@1.1":["Transient.PhysicsDrag","Transient.PhysicsRotationalDrag","Transient.DragIgnoreMass"],
	"ScaleSpriteSize":["Particles.SpriteSize","Transient.SpriteSizeScaleFactor"],"ScaleSpriteSize@1.0":["Particles.SpriteSize","Transient.SpriteSizeScaleFactor"],
	"ScaleSpriteSizeBySpeed":["Particles.SpriteSize","Transient.SpriteSizeScaleFactor"],"ScaleMeshSize":["Particles.Scale","Transient.MeshScaleFactor"],
	"CameraOffset":["Particles.CameraOffset"],"KillParticles":["Particles.Alive"],"SpriteRotationRate":["Particles.SpriteRotation"],
	"V2/SubUVAnimation@1.0":["Particles.SubImageIndex"],
	"V2/SubUVAnimation@1.1":["Particles.SubImageIndex"],
	"V2/SubUVAnimation":["Particles.SubImageIndex"],
	"DynamicMaterialParameters@1.0":["Particles.DynamicMaterialParameter","Particles.DynamicMaterialParameter1","Particles.DynamicMaterialParameter2","Particles.DynamicMaterialParameter3"],
	"DynamicMaterialParameters@1.1":["Particles.DynamicMaterialParameter","Particles.DynamicMaterialParameter1","Particles.DynamicMaterialParameter2","Particles.DynamicMaterialParameter3"],
	"DynamicMaterialParameters@1.2":["Particles.DynamicMaterialParameter","Particles.DynamicMaterialParameter1","Particles.DynamicMaterialParameter2","Particles.DynamicMaterialParameter3"],
	"SolveForcesAndVelocity":["Particles.Position","StackContext.Position","Particles.Velocity","Particles.Previous.Velocity","Particles.Presolve.Position","Particles.Presolve.Velocity","Particles.Presolve.PhysicsForce","Transient.PhysicsForce","Transient.PhysicsDrag","Transient.AdvectionVelocity"]}
const EXTRA_CONTEXT_FIELDS={"StackContext.Position":"position","Particles.Previous.Velocity":"previous_velocity","Transient.PhysicsForce":"force","Transient.PhysicsDrag":"drag","Transient.PhysicsRotationalDrag":"rotational_drag","Transient.DragIgnoreMass":"drag_ignore_mass","Transient.AdvectionVelocity":"advection_velocity","Transient.SpriteSizeScaleFactor":"size_scale_factor","Transient.MeshScaleFactor":"mesh_scale_factor","Particles.Presolve.Position":"presolve_position","Particles.Presolve.Velocity":"presolve_velocity","Particles.Presolve.PhysicsForce":"presolve_force","Particles.Initial.Color":"initial_color","Particles.Initial.SpriteSize":"initial_size","Particles.Initial.Scale":"initial_mesh_scale","Particles.Initial.MeshOrientation":"initial_mesh_orientation","Particles.InitialRotation":"initial_rotation","Particles.Initial.Position":"initial_position","Transient.FirstFrame":"first_frame"}

func _enter_tree() -> void:
	if not _shared_follower_active:
		NBNativeEffectController.register_player(self)

func _wants_shared_simulation() -> bool:
	if _shared_master_role or _authoring_preview or (Engine.is_editor_hint() and not shared_simulation_enabled):
		return false
	if effect == null:
		return false
	if not _flip3d_solvers.is_empty() or not _grid2d_fluid_solvers.is_empty():
		return false
	for em: Resource in effect.get("emitters") if effect.get("emitters") is Array else []:
		if em == null:
			continue
		if em.has_meta("flip3d_config") or em.has_meta("grid2d_fluid_config"):
			return false
		for st: Resource in em.get("stages") if em.get("stages") is Array else []:
			for op: Resource in st.get("operations") if st.get("operations") is Array else []:
				var mn := str(op.get("module_name"))
				if mn.contains("Grid3D_FLIP_") or mn.contains("Grid2D_"):
					return false
	if not shared_simulation_enabled and not SharedEffectBank.is_auto_instancing_enabled():
		return false
	if not fluid_collider_nodes.is_empty() or not _attached_volume_sequences.is_empty():
		return false
	if skeleton_override != null or spline_override != null or heightfield_texture != null:
		return false
	return true

func _update_scene_refraction() -> void:
	if not is_inside_tree() or _authoring_preview or effect == _scene_refraction_effect:
		return
	if _scene_refraction_binding:
		_scene_refraction_binding.release()
	_scene_refraction_effect = effect
	_scene_refraction_binding = preload("scene_refraction_binding.gd").acquire(self, effect)

func _ready() -> void:
	restart()

# A newly registered preview camera may not have its compositor resources
# until the first frame. Refresh the selected draw bindings once at that boundary.
func _refresh_selected_view() -> void:
	if not RenderingServer.frame_pre_draw.is_connected(_bind_selected_view):
		RenderingServer.frame_pre_draw.connect(_bind_selected_view, CONNECT_ONE_SHOT)

func _bind_selected_view() -> void:
	if is_inside_tree() and _authoring_preview and has_meta("_nb_preview_renderers") and get_viewport().get_camera_3d():
		invalidate_render_cache()
		_sync_renderers()

func _set_skip_render_sync(skip: bool) -> void:
	if _skip_render_sync != skip:
		_skip_render_sync = skip
		NBNativeEffectController.set_skip_render_sync(self, skip)

func _evaluate_scalability(delta: float) -> float:
	var g_spawn_scale := 1.0
	var g_dist_scale := 1.0
	var g_refr_allowed := true
	if follow_project_scalability:
		g_spawn_scale = Scalability.get_spawn_rate_scale()
		g_dist_scale = Scalability.get_distance_scale()
		g_refr_allowed = Scalability.is_refraction_enabled()
		var cur_rev := Scalability.get_revision()
		if _last_scalability_rev != cur_rev:
			_last_scalability_rev = cur_rev
			if _base_spawn_count_scale < 0.0:
				_base_spawn_count_scale = source_spawn_count_scale
			source_spawn_count_scale = _base_spawn_count_scale * g_spawn_scale
			if not _emitters.is_empty():
				_apply_render_settings()
	var use_frustum := frustum_cull_mode > 0 and not _authoring_preview
	var use_spawn_lod := lod_spawn_scale_start_distance > 0.0 and lod_spawn_scale_end_distance > lod_spawn_scale_start_distance
	var use_refr_dist := refraction_max_distance > 0.0 and not _authoring_preview
	var use_dist := max_simulation_distance > 0.0 or lod_throttle_distance > 0.0 or lod_far_throttle_distance > 0.0 or use_spawn_lod or use_refr_dist
	if not use_frustum and not use_dist:
		_set_skip_render_sync(false)
		_frustum_culled = false
		_refraction_distance_culled = not g_refr_allowed
		if _lod_accum_delta > 0.0:
			delta += _lod_accum_delta
			_lod_accum_delta = 0.0
		_lod_frame_counter = 0
		return delta
	var cam := NBNativeRendererGeometry.render_camera(self)
	if cam == null:
		_set_skip_render_sync(false)
		_frustum_culled = false
		_refraction_distance_culled = not g_refr_allowed
		return delta
	var dist_sq := 0.0
	if use_dist:
		dist_sq = global_position.distance_squared_to(cam.global_position)
		if not g_refr_allowed:
			_refraction_distance_culled = true
		elif use_refr_dist:
			var eff_refr_dist := refraction_max_distance * g_dist_scale
			_refraction_distance_culled = dist_sq > (eff_refr_dist * eff_refr_dist)
		else:
			_refraction_distance_culled = false
		if use_spawn_lod:
			if _base_spawn_count_scale < 0.0:
				_base_spawn_count_scale = source_spawn_count_scale
			var dist_m := sqrt(dist_sq)
			var eff_start := lod_spawn_scale_start_distance * g_dist_scale
			var eff_end := lod_spawn_scale_end_distance * g_dist_scale
			var t := clampf((dist_m - eff_start) / maxf(eff_end - eff_start, 0.001), 0.0, 1.0)
			source_spawn_count_scale = lerpf(_base_spawn_count_scale, _base_spawn_count_scale * lod_min_spawn_scale, t) * g_spawn_scale
		if max_simulation_distance > 0.0:
			var eff_max_dist := max_simulation_distance * g_dist_scale
			if dist_sq > eff_max_dist * eff_max_dist:
				if not _lod_culled:
					_lod_culled = true
					if cull_visibility_beyond_distance:
						visible = false
				_set_skip_render_sync(true)
				return -1.0
			if _lod_culled:
				_lod_culled = false
				if cull_visibility_beyond_distance:
					visible = true
			if auto_update_lod_distance_fraction:
				source_lod_distance_fraction = clampf(sqrt(dist_sq) / maxf(eff_max_dist, 0.001), 0.0, 1.0)
	var was_frustum_culled := _frustum_culled
	if use_frustum:
		var in_frustum := NBNativeRendererGeometry.is_player_in_frustum(self, cam, frustum_cull_margin)
		_frustum_culled = not in_frustum
		if not in_frustum:
			_set_skip_render_sync(true)
			if frustum_cull_mode == 2:
				return -1.0
			if frustum_cull_mode == 3:
				_lod_accum_delta += delta
				_lod_frame_counter = (_lod_frame_counter + 1) & 3
				if _lod_frame_counter != 0:
					return -1.0
				var off_step := _lod_accum_delta
				_lod_accum_delta = 0.0
				return off_step
		else:
			_set_skip_render_sync(false)
	else:
		_frustum_culled = false
		_set_skip_render_sync(false)
	var throttle_stride := 1
	if use_dist:
		if lod_far_throttle_distance > 0.0 and dist_sq > lod_far_throttle_distance * lod_far_throttle_distance:
			throttle_stride = 4
		elif lod_throttle_distance > 0.0 and dist_sq > lod_throttle_distance * lod_throttle_distance:
			throttle_stride = 2
	if throttle_stride > 1:
		if was_frustum_culled and not _frustum_culled:
			_lod_frame_counter = throttle_stride - 1
		_lod_accum_delta += delta
		_lod_frame_counter = (_lod_frame_counter + 1) % throttle_stride
		if _lod_frame_counter != 0:
			return -1.0
		var stepped := _lod_accum_delta
		_lod_accum_delta = 0.0
		return stepped
	if _lod_accum_delta > 0.0:
		delta += _lod_accum_delta
		_lod_accum_delta = 0.0
	_lod_frame_counter = 0
	return delta

func _evaluate_distance_lod(delta: float) -> float:
	return _evaluate_scalability(delta)

func _prepare_batch_step(delta: float) -> float:
	_update_scene_visibility_diagnostics()
	var vis := _is_effectively_visible_on_screen()
	if Engine.is_editor_hint() and not _authoring_preview:
		if not vis:
			return -1.0
		var ed_win := get_window()
		if ed_win != null and not ed_win.has_focus():
			return -1.0
	if not vis and hidden_simulation_mode == 1:
		_sync_renderers()
		return -1.0
	var clamped := minf(delta, 0.25)
	if delta > clamped:
		_dropped_realtime_seconds += delta - clamped
	return _evaluate_scalability(clamped)

func _update_scene_visibility_diagnostics() -> void:
	if Engine.is_editor_hint() or _authoring_preview or not is_inside_tree():
		return
	var vp := get_viewport()
	var missing_cam := vp == null or vp.get_camera_3d() == null
	if missing_cam != _missing_camera_reported:
		_missing_camera_reported = missing_cam
		diagnostics = diagnostics.filter(func(d: Dictionary) -> bool: return str(d.get("code", "")) != "missing_camera")
		if missing_cam:
			diagnostics.append({"severity": "warning", "code": "missing_camera", "message": "Active Viewport has no Camera3D; 3D Niagara effects cannot be rendered on screen."})
	var hidden_node := (not is_visible_in_tree()) and (not _lod_culled)
	if hidden_node != _hidden_effect_reported:
		_hidden_effect_reported = hidden_node
		diagnostics = diagnostics.filter(func(d: Dictionary) -> bool: return str(d.get("code", "")) != "hidden_effect")
		if hidden_node:
			diagnostics.append({"severity": "warning", "code": "hidden_effect", "message": "AngaraEffect3D is hidden in the scene tree (visible=false); renderer geometry updates are skipped."})

func _is_effectively_visible_on_screen() -> bool:
	if not is_visible_in_tree():
		return false
	var vp := get_viewport()
	while vp != null:
		if vp is SubViewport:
			if vp.render_target_update_mode == SubViewport.UPDATE_DISABLED:
				return false
			var parent := vp.get_parent()
			if parent is CanvasItem and not (parent as CanvasItem).is_visible_in_tree():
				return false
			vp = parent.get_viewport() if parent != null else null
		else:
			break
	return true

func _process(delta: float) -> void:
	if _needs_rd_reinit and RenderingServer.get_rendering_device() != null:
		_needs_rd_reinit = false
		restart()
	if _uses_collision and autoplay and playing: return
	if autoplay and playing and not _authoring_preview and not _fluid_needs_scene_step and _attached_volume_sequences.is_empty():
		_sync_audio_spectrum_if_needed()
		if NBNativeEffectController.process_frame_batch(self, delta, Compiler):
			_flush_post_step_interfaces(delta)
			return
	_update_scene_visibility_diagnostics()
	var vis := _is_effectively_visible_on_screen()
	if Engine.is_editor_hint() and not _authoring_preview:
		if not vis:
			return
		var ed_win := get_window()
		if ed_win != null and not ed_win.has_focus():
			return
	if autoplay and playing:
		if not vis and hidden_simulation_mode == 1:
			_sync_renderers()
			return
		var clamped := minf(delta, 0.25)
		if delta > clamped:
			_dropped_realtime_seconds += delta - clamped
		var eff_delta := _evaluate_scalability(clamped)
		if eff_delta >= 0.0:
			advance(eff_delta)
	elif vis and not _shared_master_role:
		_sync_renderers()

func _physics_process(delta: float) -> void:
	if _uses_collision and autoplay and playing:
		var queued_before := _physics_pending_delta
		var queued := queued_before + delta
		_physics_pending_delta = minf(queued, 0.1)
		_dropped_physics_seconds += queued - _physics_pending_delta
		_physics_input_seconds += _physics_pending_delta - queued_before
		var cur_frame := Engine.get_process_frames()
		if cur_frame == _last_physics_render_frame:
			return
		_last_physics_render_frame = cur_frame
		var step_delta := _physics_pending_delta
		_physics_pending_delta = 0.0
		_update_scene_visibility_diagnostics()
		var vis := _is_effectively_visible_on_screen()
		if Engine.is_editor_hint() and not _authoring_preview:
			if not vis:
				return
			var ed_win := get_window()
			if ed_win != null and not ed_win.has_focus():
				return
		if not vis and hidden_simulation_mode == 1:
			_sync_renderers()
			return
		var clamped := minf(step_delta, 0.25)
		if step_delta > clamped:
			_dropped_realtime_seconds += step_delta - clamped
		var eff_delta := _evaluate_scalability(clamped)
		if eff_delta >= 0.0:
			advance(eff_delta)

## Fast in-place simulation reset for object pooling (NBEffectPool).
## Reuses compiled VM executors, GPU persistent pipelines/buffers, and composite shaders
## instead of recompiling or reallocating RenderingDevice resources.
func fast_reset_for_pool() -> bool:
	if effect == null or _emitters.is_empty() or not is_inside_tree():
		restart()
		return false
	simulation_time = 0.0
	_accumulator = 0.0
	_tick = 0
	_capacity_reported = false
	_lod_culled = false
	_lod_skip_toggle = false
	_lod_frame_counter = 0
	_lod_accum_delta = 0.0
	_frustum_culled = false
	_set_skip_render_sync(false)
	_dropped_realtime_seconds = 0.0
	_dropped_substeps = 0
	_physics_input_seconds = 0.0
	_dropped_physics_seconds = 0.0
	_missing_camera_reported = false
	_hidden_effect_reported = false
	var xform := global_transform
	_source_transform = xform
	_step_source_start = xform
	_step_source_end = xform
	_system_state = NBNativeLifecycle.initial()
	_system_updated = false
	_owner_execution_state = Lifecycle.ACTIVE
	_lifecycle_failed = false
	if _native_events != null:
		_native_events.begin_frame()
	if _particle_readers != null:
		_particle_readers.begin_frame()
	if _source_clock != null:
		_source_clock.engine_age = 0.0
		_source_clock.simulation_age = 0.0
		_source_clock.dropped_substeps = 0
	for emitter: Dictionary in _emitters:
		emitter["particles"].clear()
		emitter.erase("particle_view")
		emitter.erase("particle_projection_pending")
		emitter.erase("vm_buffer")
		emitter.erase("vm_births_only")
		emitter.erase("gpu_births_only")
		emitter.erase("vm_previous_parameters")
		emitter["emitted"] = 0
		emitter["rate_carry"] = {}
		emitter["lifecycle"] = NBNativeLifecycle.initial()
		emitter["variables"] = {}
		emitter["variable_cache"] = {}
		emitter["light_records"] = []
		emitter.erase("source_particle_age")
		emitter.erase("source_previous_particle_age")
		emitter.erase("source_particle_delta")
		emitter.erase("gpu_failed")
		emitter.erase("vm_failed")
		emitter.erase("curve_parameters_invalid")
		if emitter.has("rng"):
			emitter["rng"].seed = seed + hash(str(emitter.plan.source.stable_id))
		if emitter.has("vm_spawn_batches"):
			emitter["vm_spawn_batches"].clear()
		if emitter.has("vm_ids"):
			emitter["vm_ids"] = NBNativeVMIDs.new()
		if emitter.has("gpu") and emitter["gpu"] != null:
			emitter["gpu"].reset_persistent()
			emitter.erase("gpu_buffer")
			emitter.erase("_gas3d_carrier_seeded")
		for renderer: Dictionary in emitter.get("renderers", []):
			if renderer.has("history"):
				renderer["history"] = {}
		if not bool(emitter.plan.get("native_system", false)):
			for assignment in emitter.plan.get("emitter_assignments", []):
				_execute_emitter_assignment(assignment, emitter, 0.0, 0.0, "EmitterSpawn")
		emitter["curve_parameters"] = _curve_parameter_values(emitter.plan)
		if emitter.has("native_vm"):
			emitter["vm_previous_parameters"] = _native_vm_frame(emitter, 0.0, 0.0)
		if _source_clock == null:
			_schedule_spawn(emitter, 0.0, true)
			if emitter.has("gpu"):
				_run_gpu(emitter, 0.0, 0.0)
	_simulation_started = (_source_clock == null)
	if _native_system != null:
		if _native_system.has_method("reset_state"):
			_native_system.reset_state()
		_run_native_system("SystemSpawn", 0.0)
	if _saved_revision != null:
		_reset_saved_revision()
	_prepare_native_bounds()
	_flip3d_solvers = Flip3D.setup(_emitters, _flip3d_solvers)
	_grid2d_fluid_solvers = Grid2DFluid.setup(_emitters, _grid2d_fluid_solvers)
	_sync_renderers()
	return true

func invalidate_authoring_caches() -> void:
	_reset_saved_revision()
	NBNativeEffectController.invalidate_authoring_caches(self)

func restart_with_compiled_plan(target_effect: Resource, prepared_plan: Dictionary) -> void:
	_fluid_domain.clear()
	_fluid_frame_colliders.clear()
	if _shared_follower_active:
		var old_bank := SharedEffectBank.for_player(self)
		if old_bank != null:
			old_bank.unregister_follower(self)
		_shared_follower_active = false
	_applying_save = true
	effect = target_effect
	_applying_save = false
	_update_scene_refraction()
	_saved_revision = null
	_lod_culled = false
	_lod_frame_counter = 0
	_lod_accum_delta = 0.0
	_frustum_culled = false
	_set_skip_render_sync(false)
	_dropped_realtime_seconds = 0.0
	_dropped_substeps = 0
	_physics_input_seconds = 0.0
	_dropped_physics_seconds = 0.0
	_missing_camera_reported = false
	_hidden_effect_reported = false
	NBNativeEffectController.invalidate_authoring_caches(self)
	_reset_saved_revision()
	if not _authoring_preview:
		set_process(true)
		set_physics_process(true)
	if is_inside_tree():
		NBNativeEffectController.register_player(self)
	NBNativeEffectController.restart(self, Compiler, LifecycleModule, prepared_plan)
	if is_inside_tree() and not _shared_master_role: _fluid_domain.monitor(self,_emitters)
	_flip3d_solvers = Flip3D.setup(_emitters, _flip3d_solvers)
	_grid2d_fluid_solvers = Grid2DFluid.setup(_emitters, _grid2d_fluid_solvers)
	if gpu_depth_collision_enabled:
		set_gpu_depth_collision(true, gpu_depth_collision_restitution, gpu_depth_collision_friction, gpu_depth_collision_thickness)
	if render_layers != 1 or cast_shadow != GeometryInstance3D.SHADOW_CASTING_SETTING_OFF or render_priority_offset != 0 or not is_equal_approx(mesh_lod_bias, 1.0):
		_apply_render_settings()

func restart() -> void:
	_needs_rd_reinit = (RenderingServer.get_rendering_device() == null)
	_fluid_domain.clear()
	_fluid_frame_colliders.clear()
	_update_scene_refraction()
	if _shared_follower_active:
		var old_bank := SharedEffectBank.for_player(self)
		if old_bank != null:
			old_bank.unregister_follower(self)
		_shared_follower_active = false
	_saved_revision = null
	_lod_culled = false
	_lod_frame_counter = 0
	_lod_accum_delta = 0.0
	_frustum_culled = false
	_set_skip_render_sync(false)
	_dropped_realtime_seconds = 0.0
	_dropped_substeps = 0
	_physics_input_seconds = 0.0
	_dropped_physics_seconds = 0.0
	_missing_camera_reported = false
	_hidden_effect_reported = false
	NBNativeEffectController.invalidate_authoring_caches(self)
	if is_inside_tree() and _wants_shared_simulation():
		NBNativeEffectController.unregister_player(self)
		NBNativeEffectController.release(self)
		var bank := SharedEffectBank.for_player(self, true)
		if bank != null:
			if prewarm_on_ready and effect != null:
				bank._prewarm_group(effect, clampi(shared_simulation_variants, 1, 8), user_parameters, render_layers, cast_shadow, render_priority_offset, mesh_lod_bias, prefer_gpu_simulation)
			bank.register_follower(self)
			_shared_follower_active = true
			set_process(false)
			set_physics_process(false)
			return
	_reset_saved_revision()
	set_process(true)
	set_physics_process(true)
	if is_inside_tree():
		NBNativeEffectController.register_player(self)
	if not _authoring_preview and not _saved_path.is_empty():
		if not Engine.is_editor_hint() and is_inside_tree():
			var latest := SavedEffects.watch(self, _saved_path)
			if latest != null and latest != effect and _apply_saved_effect(latest, _saved_path):
				return
	NBNativeEffectController.restart(self,Compiler,LifecycleModule)
	if is_inside_tree() and not _shared_master_role: _fluid_domain.monitor(self,_emitters)
	_flip3d_solvers = Flip3D.setup(_emitters, _flip3d_solvers)
	_grid2d_fluid_solvers = Grid2DFluid.setup(_emitters, _grid2d_fluid_solvers)
	_connect_parameter_collections()
	if gpu_depth_collision_enabled:
		set_gpu_depth_collision(true, gpu_depth_collision_restitution, gpu_depth_collision_friction, gpu_depth_collision_thickness)
	if render_layers != 1 or cast_shadow != GeometryInstance3D.SHADOW_CASTING_SETTING_OFF or render_priority_offset != 0 or not is_equal_approx(mesh_lod_bias, 1.0):
		_apply_render_settings()

func _reset_saved_revision() -> void:
	var stock_player: bool = get_script().resource_path == "res://addons/angara_fx/runtime/effect_player.gd"
	_saved_revision = NBNativeEffectRevision.new() if effect != null and stock_player and SavedEffects.has_static_renderer_layout(effect) else null

func _apply_saved_effect(candidate: Resource, path: String) -> bool:
	if path != _saved_path:
		return false
	var plan := Compiler.compile_effect(candidate, user_parameters, {
		"allow_gpu_cpu_fallback": allow_gpu_cpu_fallback, "use_compiled_source_rng": use_compiled_source_rng,
		"enabled_emitters_only": true, "prefer_gpu_simulation": prefer_gpu_simulation})
	var problem := SavedEffects.first_error(plan)
	if not problem.is_empty():
		push_warning("Angara FX kept the running effect for %s: %s" % [path, problem])
		return false
	_applying_save = true
	effect = candidate
	_applying_save = false
	_update_scene_refraction()
	_reset_saved_revision()
	_fluid_domain.clear()
	_fluid_frame_colliders.clear()
	NBNativeEffectController.restart(self, Compiler, LifecycleModule, plan)
	if is_inside_tree() and not _shared_master_role: _fluid_domain.monitor(self,_emitters)
	_flip3d_solvers = Flip3D.setup(_emitters, _flip3d_solvers)
	_grid2d_fluid_solvers = Grid2DFluid.setup(_emitters, _grid2d_fluid_solvers)
	return true

func _exit_tree() -> void:
	_fluid_domain.clear(false)
	_fluid_frame_colliders.clear()
	if _scene_refraction_binding:
		_scene_refraction_binding.release()
	_scene_refraction_binding = null
	_scene_refraction_effect = null
	_disconnect_parameter_collections()
	if _shared_follower_active:
		var bank := SharedEffectBank.for_player(self)
		if bank != null:
			bank.unregister_follower(self)
		_shared_follower_active = false
	NBNativeEffectController.unregister_player(self)
	if _pool_reparenting:
		return
	SavedEffects.unwatch(self, _saved_path)
	Flip3D.dispose(_flip3d_solvers)
	Grid2DFluid.dispose(_grid2d_fluid_solvers)
	NBNativeEffectController.release(self)
	if not _authoring_preview and (not _saved_path.is_empty() or shared_simulation_enabled):
		request_ready()

func get_preview_profiler_stats() -> Dictionary:
	var draw_calls := 0
	var gpu_emitters := 0
	var cpu_emitters := 0
	var total_particles := 0
	var translucent_renderers := 0
	var has_refraction := false
	for emitter: Dictionary in _emitters:
		var plan: Dictionary = emitter.get("plan", {})
		var bk := str(plan.get("backend", "cpu"))
		if bk == "gpu_compute":
			gpu_emitters += 1
		else:
			cpu_emitters += 1
		var pc := int(NBNativeParticleView.particle_count(emitter))
		total_particles += pc
		var renderers: Array = emitter.get("renderers", [])
		for r in renderers:
			if r is Dictionary:
				var inst = r.get("instance")
				if is_instance_valid(inst) and inst is Node3D and inst.visible:
					draw_calls += 1
				var src: Resource = r.get("source")
				if src != null:
					var rt := str(src.get("renderer_type"))
					if rt in ["SpriteRenderer", "RibbonRenderer"]:
						translucent_renderers += 1
	if _composite != null:
		var comp_mi = _composite.get("instance")
		if is_instance_valid(comp_mi) and comp_mi is MeshInstance3D and comp_mi.visible and comp_mi.mesh != null:
			draw_calls += maxi(1, comp_mi.mesh.get_surface_count())
	if _refraction_pass != null and _refraction_pass.get_ref() != null:
		has_refraction = true
	var warnings: PackedStringArray = []
	if has_refraction and not _refraction_distance_culled:
		warnings.append("Refraction pass active (set refraction_max_distance for far LOD)")
	if total_particles > 2000 and translucent_renderers >= 4:
		warnings.append("High translucent overdraw risk (%d particles across %d renderers)" % [total_particles, translucent_renderers])
	if draw_calls >= 12:
		warnings.append("High draw call count (%d) — consider shared_simulation_enabled" % draw_calls)
	return {
		"draw_calls": draw_calls,
		"particles": total_particles,
		"emitters": _emitters.size(),
		"gpu_emitters": gpu_emitters,
		"cpu_emitters": cpu_emitters,
		"has_refraction": has_refraction,
		"warnings": warnings,
		"scalability_tier": Scalability.get_tier_name(),
	}

func get_backend_statistics() -> Array[Dictionary]:
	var statistics: Array[Dictionary] = []
	for emitter: Dictionary in _emitters:
		var entry: Dictionary = {"emitter": emitter.plan.source.display_name, "backend": emitter.plan.backend, "particles": NBNativeParticleView.particle_count(emitter),"rng_backend":emitter.plan.rng_backend}
		entry["system_backend"]="ue_native_vm" if _native_system!=null else "shared_modules"
		if emitter.has("native_vm"):
			entry["execution_language"]="C++"
			entry["native_vm_statistics"]={}
			for stage: String in emitter.native_vm:
				entry.native_vm_statistics[stage]=emitter.native_vm[stage].executor.get_statistics()
		if emitter.plan.has("source_rng"): entry.merge({"rng_seed_mode":emitter.plan.source_rng.seed_mode,"rng_emitter_seed":emitter.plan.source_rng.seed})
		if emitter.has("gpu"):
			entry.merge({"dispatches": emitter.gpu.dispatch_count, "last_dispatch_and_readback_usec": emitter.gpu.last_dispatch_usec, "bytes_transferred": emitter.gpu.bytes_transferred})
			entry["source_gpu_dispatch_counter"]=emitter.gpu.last_source_dispatch_counter
		if emitter.has("source_instance_seed"):entry["source_instance_seed"]=emitter.source_instance_seed
		statistics.append(entry)
	return statistics

## Invalidate renderer sync cache (e.g. after external particle snapshot injection,
## material swap, or manual time override on a frozen tick).
func invalidate_render_cache() -> void:
	NBNativeEffectController.invalidate_render_cache(self)

## Render-only filtering never changes simulation or source cached rank.
## An enabled empty list hides every emitter, including a composite system.
func set_render_emitter_filter(names: PackedStringArray, enabled: bool = true) -> void:
	_render_emitter_filter = names.duplicate()
	_render_filter_enabled = enabled
	if _saved_revision != null:
		_reset_saved_revision()
	invalidate_render_cache()
	if is_inside_tree(): _sync_renderers()

func get_render_statistics() -> Dictionary:
	var result: Dictionary = _scoped_status.duplicate(true)
	result["native_surface"] = _native_surface_status.duplicate(true)
	result["particle_lights"]=_particle_light_status.duplicate(true)
	result["render_filter_enabled"] = _render_filter_enabled
	result["render_emitters"] = _render_emitter_filter
	result["native_bounds"] = _native_bounds_result.duplicate(true)
	result["sprite_pixel_coverage"] = []
	for emitter: Dictionary in _emitters:
		for renderer: Dictionary in emitter.renderers:
			if renderer.source.renderer_type == "SpriteRenderer":
				result.sprite_pixel_coverage.append({"emitter":emitter.plan.source.display_name,"renderer":renderer.source.stable_id,"policy":renderer.get("pixel_coverage", {})})
	if _composite != null: result["geometry"] = _composite.statistics.duplicate(true)
	return result

func _render_emitter_visible(emitter: Dictionary) -> bool:
	return bool(emitter.plan.source.enabled) and (not _render_filter_enabled or str(emitter.plan.source.display_name) in _render_emitter_filter)

func set_paused(paused: bool) -> void:
	playing = not paused

## Owner deactivation follows SystemState's response on the next simulation tick.
func deactivate(immediate: bool = false) -> void:
	_owner_execution_state = Lifecycle.COMPLETE if immediate else Lifecycle.INACTIVE

func get_lifecycle_snapshot() -> Dictionary:
	var emitters: Dictionary = {}
	for emitter: Dictionary in _emitters:
		emitters[emitter.plan.source.display_name] = emitter.lifecycle.duplicate(true)
	return {"system": _system_state.duplicate(true), "emitters": emitters, "failed": _lifecycle_failed}

func get_clock_statistics() -> Dictionary:
	return {"source_fixed_tick": _source_clock != null, "source_variable_tick":_source_variable_tick, "simulation_step": _run_step, "simulation_age": simulation_time, "simulation_ticks": _tick, "engine_age": _source_clock.engine_age if _source_clock != null else simulation_time + _accumulator, "max_substeps": _source_clock.max_substeps if _source_clock != null else (1 if _source_variable_tick else 3600), "dropped_substeps": (_source_clock.dropped_substeps if _source_clock != null else 0) + _dropped_substeps, "dropped_realtime_seconds": _dropped_realtime_seconds, "physics_input_seconds": _physics_input_seconds, "dropped_physics_seconds": _dropped_physics_seconds}

func _resync_shared_registration() -> void:
	if _shared_follower_active and is_inside_tree():
		SharedEffectBank.resync_follower(self)

func set_user_parameter(parameter_name: String, value: Variant, restart_simulation: bool = true) -> void:
	var qualified_name: String = parameter_name if parameter_name.begins_with("User.") else "User." + parameter_name
	user_parameters[qualified_name] = value
	if _shared_follower_active and is_inside_tree():
		_resync_shared_registration()
		return
	if restart_simulation and is_inside_tree():
		restart()

## Set a declared parameter on this instance. The next simulation step sees the
## value and existing particles keep their age and stage history.
func set_user_parameter_live(parameter_name: String, value: Variant) -> Error:
	var declaration := NBNativeUserParameters.declaration(effect, parameter_name)
	if declaration == null:
		return ERR_DOES_NOT_EXIST
	var typed: Variant = NBNativeUserParameters.typed_value(declaration.target_type, value)
	if typed == null:
		return ERR_INVALID_PARAMETER
	var key := parameter_name if parameter_name.begins_with("User.") else "User." + parameter_name
	user_parameters[key] = typed
	if _shared_follower_active and is_inside_tree():
		_resync_shared_registration()
	return OK

## Remove this instance's override so subsequent steps use the saved default.
func reset_user_parameter(parameter_name: String) -> bool:
	var key := parameter_name if parameter_name.begins_with("User.") else "User." + parameter_name
	var erased := user_parameters.erase(key)
	if erased and _shared_follower_active and is_inside_tree():
		_resync_shared_registration()
	return erased

## Returns collision events emitted during the most recent simulation tick.
func get_last_collision_events() -> Array[Dictionary]:
	var out: Array[Dictionary] = []
	for emitter: Dictionary in _emitters:
		var evs: Variant = emitter.get("collision_events")
		if evs is Array:
			for ev: Variant in (evs as Array):
				if ev is Dictionary:
					out.append(ev as Dictionary)
	return out

func get_user_parameter(parameter_name: String) -> Variant:
	var key := parameter_name if parameter_name.begins_with("User.") else "User." + parameter_name
	var declaration := NBNativeUserParameters.declaration(effect, key)
	var value: Variant
	if user_parameters.has(key):
		value = user_parameters[key]
	elif declaration != null and declaration.has_default:
		value = declaration.value
	if declaration != null:
		value = NBNativeCurves.prepare(value, declaration.target_type)
	return value.duplicate(true) if value is Array or value is Dictionary else value

## Explicit advancement is allowed while paused (timeline single-step).
func advance(seconds: float) -> void:
	if _needs_rd_reinit and RenderingServer.get_rendering_device() != null:
		_needs_rd_reinit = false
		restart()
	if _fluid_needs_scene_step:
		_fluid_frame_colliders = _fluid_domain.collect(self,fluid_collider_nodes,seconds)
	_sync_scene_distance_field_plane()
	_sync_audio_spectrum_if_needed()
	for emitter: Dictionary in _emitters:
		if emitter.has("_exported_data"):
			emitter["_exported_data"].clear()
		if emitter.has("_grid2d_splats"):
			emitter["_grid2d_splats"].clear()
	var prev_tick := _tick
	NBNativeEffectController.advance(self,seconds,Compiler)
	var ticks_advanced := 1 if _source_variable_tick else maxi(0, _tick - prev_tick)
	var step_dt := seconds if _source_variable_tick else _run_step
	_flush_post_step_interfaces(seconds, ticks_advanced, step_dt)
	if not _attached_volume_sequences.is_empty():
		for entry: Dictionary in _attached_volume_sequences:
			var seq: NBNativeVolumeSequence = entry.get("sequence")
			var mat: ShaderMaterial = entry.get("material")
			if seq != null and seq.set_time(simulation_time) and mat != null:
				mat.set_shader_parameter("volume_texture", seq.get_texture())

func set_fluid_colliders(colliders: Array) -> void:
	user_parameters["Emitter.SceneColliders"] = colliders

## Enables or configures GPU Scene Depth-Buffer collision on all GPU-simulated emitters.
func set_gpu_depth_collision(enabled: bool, restitution: float = 0.5, friction: float = 0.2, thickness_m: float = 0.25) -> void:
	for emitter: Dictionary in _emitters:
		var gpu: Variant = emitter.get("gpu")
		if gpu != null and gpu.has_method("set_depth_collision"):
			gpu.set_depth_collision(enabled, restitution, friction, thickness_m)

func sync_scene_fluid_colliders() -> void:
	_fluid_frame_colliders = _fluid_domain.collect(self,fluid_collider_nodes,0.0)
	set_fluid_colliders(_fluid_frame_colliders)

func attach_volume_sequence(seq: NBNativeVolumeSequence, target_size: Vector3 = Vector3(4.0, 4.0, 4.0)) -> MeshInstance3D:
	var mi := MeshInstance3D.new()
	mi.name = "NBVolumeSequence_%d" % _attached_volume_sequences.size()
	var box := BoxMesh.new()
	box.size = target_size
	mi.mesh = box
	var sh := Shader.new()
	sh.code = NBNativeVolumeSequence.get_default_raymarch_shader_code()
	var mat := ShaderMaterial.new()
	mat.shader = sh
	if seq != null and seq.get_frame_count() > 0:
		seq.set_time(simulation_time)
		mat.set_shader_parameter("volume_texture", seq.get_texture())
	mi.material_override = mat
	add_child(mi)
	_attached_volume_sequences.append({"sequence": seq, "mesh": mi, "material": mat})
	return mi

func get_grid3d_volume_textures() -> Dictionary:
	var out := {}
	for emitter: Dictionary in _emitters:
		var gpu = emitter.get("gpu")
		if gpu != null and gpu.has_method("get_volume_textures"):
			var vols: Dictionary = gpu.get_volume_textures()
			for k in vols:
				out[k] = vols[k]
	return out

func seek(time: float) -> void:
	NBNativeEffectController.seek(self,time)

## Applies render_layers, cast_shadow and render_priority_offset to all active renderers.
func _apply_render_settings() -> void:
	if _shared_follower_active and is_inside_tree():
		var bank := SharedEffectBank.for_player(self, true)
		if bank != null:
			bank.register_follower(self)
		return
	var eff_lod_bias := clampf(mesh_lod_bias + (Scalability.get_mesh_lod_bias_offset() if follow_project_scalability else 0.0), 0.05, 4.0)
	var apply_node := func(node: Variant) -> void:
		if not is_instance_valid(node):
			return
		if node is VisualInstance3D:
			(node as VisualInstance3D).layers = render_layers
		if node is GeometryInstance3D:
			(node as GeometryInstance3D).cast_shadow = cast_shadow
			(node as GeometryInstance3D).lod_bias = eff_lod_bias
	var apply_mat := func(mat: Variant) -> void:
		if mat is Material:
			var m := mat as Material
			var base_p: int = int(m.get_meta("_nb_base_render_priority", m.render_priority))
			if not m.has_meta("_nb_base_render_priority"):
				m.set_meta("_nb_base_render_priority", base_p)
			m.render_priority = clampi(base_p + render_priority_offset, -128, 127)
	if _composite != null:
		apply_node.call(_composite.get("instance"))
		apply_mat.call(_composite.get("material"))
	for emitter: Dictionary in _emitters:
		for renderer: Dictionary in emitter.get("renderers", []):
			apply_node.call(renderer.get("instance"))
			for m in renderer.get("materials", []):
				apply_mat.call(m)
	for entry: Dictionary in _attached_volume_sequences:
		apply_node.call(entry.get("mesh"))
		apply_mat.call(entry.get("material"))

## AnimationPlayer-friendly triggers and typed live User.* parameter setters.
func trigger_restart() -> void:
	playing = true
	restart()

func play_effect() -> void:
	playing = true

func pause_effect() -> void:
	playing = false

func stop_and_clear() -> void:
	playing = false
	fast_reset_for_pool()

func set_user_float(param_name: String, value: float) -> void:
	set_user_parameter_live(param_name, value)

func set_user_int(param_name: String, value: int) -> void:
	set_user_parameter_live(param_name, value)

func set_user_bool(param_name: String, value: bool) -> void:
	set_user_parameter_live(param_name, value)

func set_user_vec3(param_name: String, value: Vector3) -> void:
	set_user_parameter_live(param_name, value)

func set_user_color(param_name: String, value: Color) -> void:
	set_user_parameter_live(param_name, value)

func get_particle_count() -> int:
	var total: int = 0
	for emitter: Dictionary in _emitters:
		total += NBNativeParticleView.particle_count(emitter)
	return total

func get_emitter_particle_counts() -> Dictionary:
	var counts: Dictionary = {}
	for emitter: Dictionary in _emitters:
		counts[emitter.plan.source.display_name] = NBNativeParticleView.particle_count(emitter)
	return counts

## Read-only numeric snapshot for the editor and comparison tools.
func get_particle_snapshot() -> Array[Dictionary]:
	var snapshot: Array[Dictionary] = []
	var camera := NBNativeRendererGeometry.render_camera(self)
	var stock: bool = get_script().resource_path == "res://addons/angara_fx/runtime/effect_player.gd"
	for state: Dictionary in _emitters:
		# Project a numerical buffer for this reader without changing how the
		# next game tick consumes it. Particle arrays are assigned by materialize.
		var emitter: Dictionary = state.duplicate() if stock and state.get("particle_projection_pending", false) else state
		var renderer_views: Dictionary={}
		NBNativeParticleView.materialize(emitter)
		for draw: Dictionary in emitter.renderers:
			if not renderer_views.has(draw.source):renderer_views[draw.source]=_renderer_particle_view(emitter,draw.source)
		for particle_index: int in NBNativeParticleView.particle_count(emitter):
			var particle: Dictionary=emitter.particles[particle_index]
			var world_position: Vector3 = Values.unreal_to_godot(particle.position)
			var world_velocity: Vector3 = Values.unreal_to_godot(particle.velocity)
			if emitter.plan.local_space:
				world_position = global_transform * world_position
				world_velocity = global_basis * world_velocity
			var entry: Dictionary = {"emitter": emitter.plan.source.display_name, "id": particle.id, "birth_time": particle.birth_time, "age": particle.age, "normalized_age": particle.normalized_age, "lifetime": particle.lifetime, "world_position": world_position, "world_velocity": world_velocity, "size_cm": particle.size, "color": particle.color, "dynamic": particle.dynamic, "subimage_index": particle.subimage_index, "material_random": particle.material_random, "uv_scale": Vector2(particle.uv_flip, particle.uv_flip_y)}
			entry.merge({"mesh_scale":particle.mesh_scale,"mesh_orientation_ue":particle.mesh_orientation,"initial_mesh_scale":particle.initial_mesh_scale,"initial_rotation_ue":particle.initial_rotation,"mesh_index":particle.mesh_index})
			entry["attributes"]=particle.get("attributes",{}).duplicate(true)
			entry["camera_offset_cm"]=particle.get("camera_offset",0.0)
			for renderer: Dictionary in emitter.renderers:
				if not renderer_views[renderer.source].all_visible and not renderer_views[renderer.source].visible_indices.has(particle_index):continue
				var rendered: Dictionary=renderer_views[renderer.source].get("projected",{}).get(particle_index,particle)
				var camera_offset: float=_renderer_camera_offset(renderer.source,rendered,emitter)
				if renderer.source.renderer_type=="SpriteRenderer":
					var space: Transform3D=global_transform if emitter.plan.local_space else Transform3D.IDENTITY
					var coverage: Dictionary = _sprite_coverage(renderer,rendered,camera,space)
					var sprite_transform: Transform3D=_sprite_particle_transform(renderer,rendered,camera,space,camera_offset,coverage.size_ratio)
					var sprite_bounds: AABB=sprite_transform*renderer.mesh_aabb
					entry["world_bounds"]=entry.world_bounds.merge(sprite_bounds) if entry.has("world_bounds") else sprite_bounds
				if renderer.source.renderer_type == "RibbonRenderer":
					var radius: Vector3 = Vector3.ONE * absf(float(particle.get("ribbon_width", 1.0))) * 0.005
					var ribbon_bounds: AABB = AABB(world_position - radius, radius * 2.0)
					entry["world_bounds"] = entry.world_bounds.merge(ribbon_bounds) if entry.has("world_bounds") else ribbon_bounds
				if renderer.source.renderer_type == "MeshRenderer" and _mesh_particle_selected(renderer,rendered):
					var mesh_bounds: AABB = _mesh_particle_transform(renderer.mesh_binding.entry, rendered, emitter.plan.local_space,camera,camera_offset,renderer.mesh_binding.facing) * renderer.mesh_aabb
					entry["world_bounds"] = entry.world_bounds.merge(mesh_bounds) if entry.has("world_bounds") else mesh_bounds
			snapshot.append(entry)
	return snapshot

func _step(delta: float) -> void:
	NBNativeEffectController.step(self,delta)

func _collision_failure(errors: Array) -> void:
	NBNativeEffectController.collision_failure(self,errors)

func get_collision_statistics() -> Dictionary:
	return _collision_world.get_statistics() if _collision_world!=null else {}

func _bind_native_world(executor: RefCounted, scope: String) -> Array[String]:
	return NBNativeEffectController.bind_world(self,executor,scope)

func _simulate_step(delta: float) -> void:
	NBNativeEffectController.simulate(self,delta)

func _update_ribbon_history(emitter: Dictionary) -> void:
	NBNativeEffectController.ribbon_history(emitter)

func _native_vm_frame(emitter: Dictionary, delta: float, time: float) -> Dictionary:
	return NBNativeEffectController.frame(self,emitter,delta,time)

func _run_native_system(stage: String, delta: float) -> bool:
	return NBNativeEffectController.run_system(self,stage,delta)

func _native_vm_failure(emitter: Dictionary, errors: Array) -> void:
	NBNativeEffectController.vm_failure(self,emitter,errors)

func _publish_native_events(emitter: Dictionary, events: Dictionary) -> bool:
	return NBNativeEffectController.publish_events(self,emitter,events)

func _run_native_vm(emitter: Dictionary, delta: float, time: float) -> void:
	NBNativeEffectController.run_vm(self,emitter,delta,time)

func _run_gpu(emitter: Dictionary, delta: float, time: float) -> void:
	NBNativeEffectController.run_gpu(self,emitter,delta,time)

func _curve_parameter_values(plan: Dictionary) -> Dictionary:
	return NBNativeEffectController.curve_parameters(self,plan)

func _collect_curve_parameters(value: Variant, result: Dictionary) -> void:
	NBNativeEffectController.collect_curve_parameters(self,value,result)

func _refresh_curve_parameters() -> void:
	NBNativeEffectController.refresh_curves(self,Compiler.GPUProgram)

func _schedule_spawn(emitter: Dictionary, delta: float, include_initial: bool = false) -> void:
	NBNativeEffectController.schedule_spawn(self,emitter,delta,include_initial)

func _burst_10_event(operation: Resource,age: float,delta: float) -> Dictionary:
	return NBNativeSpawnScheduler.burst_10(operation,age,delta)

func _schedule_source_spawn(emitter: Dictionary, delta: float) -> void:
	NBNativeEffectController.schedule_source(self,emitter,delta)

func _spawn_events(emitter: Dictionary, events: Array, delta: float) -> void:
	NBNativeEffectController.spawn_events(self,emitter,events,delta)

func _particle_schema() -> Dictionary:
	return {"builtins":Attributes.BUILTINS,"extra":EXTRA_CONTEXT_FIELDS,"writes":OPERATION_WRITES}

func _spawn_particle(emitter: Dictionary, birth_time: float, birth_transform: Transform3D, execution_index: int=0, execution_count: int=1) -> void:
	NBNativeParticleModules.spawn(emitter,birth_time,birth_transform,execution_index,execution_count,_context_frame(),_particle_schema())

func _disconnect_parameter_collections() -> void:
	for col in _connected_collections:
		if is_instance_valid(col) and col.has_signal("parameter_changed") and col.is_connected("parameter_changed", _on_collection_param_changed):
			col.disconnect("parameter_changed", _on_collection_param_changed)
	_connected_collections.clear()

func _connect_parameter_collections() -> void:
	_disconnect_parameter_collections()
	for col in parameter_collections:
		if col == null or not col.has_signal("parameter_changed"):
			continue
		if not col.is_connected("parameter_changed", _on_collection_param_changed):
			col.connect("parameter_changed", _on_collection_param_changed)
		_connected_collections.append(col)
		if col.has_method("apply_to_player"):
			col.apply_to_player(self)

func _on_collection_param_changed(param_name: String, value: Variant) -> void:
	if value == null:
		reset_user_parameter(param_name)
	else:
		set_user_parameter_live(param_name, value)

func attach_grid2d(grid_name: String = "default", resolution: Vector2i = Vector2i(64, 64), world_size: Vector2 = Vector2(4.0, 4.0), sim_mode: int = 0) -> Grid2D:
	var g := Grid2D.new(resolution, world_size, sim_mode)
	_grid2d_map[grid_name] = g
	return g

func get_grid2d(grid_name: String = "default") -> Grid2D:
	return _grid2d_map.get(grid_name, null)

func get_grid2d_textures() -> Dictionary:
	var out := {}
	for k in _grid2d_map:
		var g: Grid2D = _grid2d_map[k]
		if g != null:
			out[k] = g.get_texture()
	return out

func get_fluid_telemetry() -> Array[Dictionary]:
	var out: Array[Dictionary] = []
	for emitter: Dictionary in _emitters:
		var src: Resource = emitter.get("plan", {}).get("source")
		if src == null or not src.has_meta("gas_domain") or src.has_meta("flip3d_config"):
			continue
		var aabb: AABB = src.get_meta("gas_domain")
		var res := Vector3i.ZERO
		var vol_count := 0
		var gpu: Variant = emitter.get("gpu")
		if gpu != null and gpu.has_method("get_volume_textures"):
			var vols: Dictionary = gpu.get_volume_textures()
			vol_count = vols.size()
			var sim_rt: Variant = vols.get("Emitter.SimRT")
			if sim_rt is Texture3D:
				res = Vector3i((sim_rt as Texture3D).get_width(), (sim_rt as Texture3D).get_height(), (sim_rt as Texture3D).get_depth())
		var kind := "3D Gas"
		if src.has_meta("gas_has_color"):
			kind = "3D Gas (Color)"
		elif src.has_meta("gas_has_temperature"):
			kind = "3D Gas (Fire/Temp)"
		var cell_cm := (aabb.size.z * 100.0) / maxf(1.0, float(maxi(1, res.x)))
		out.append({
			"type": kind,
			"resolution": "%dx%dx%d" % [res.x, res.y, res.z],
			"domain_m": "%.2fx%.2fx%.2fm" % [aabb.size.x, aabb.size.y, aabb.size.z],
			"cell_cm": "%.2f cm" % cell_cm,
			"particles": "%d volumes" % vol_count,
			"summary": "%dx%dx%d %s" % [res.x, res.y, res.z, kind],
		})
	for entry: Dictionary in _flip3d_solvers:
		var flip: NBNativeFLIPFluid = entry.get("flip")
		if flip == null:
			continue
		var cfg: Dictionary = entry.get("cfg", {})
		var gs: Vector3i = flip.get_grid_size()
		var pc: int = flip.get_particle_count()
		var bmin: Vector3 = cfg.get("bounds_min", Vector3.ZERO)
		var bmax: Vector3 = cfg.get("bounds_max", Vector3.ONE)
		var sz := bmax - bmin
		var cell_cm := (sz.x * 100.0) / maxf(1.0, float(maxi(1, gs.x)))
		out.append({
			"type": "3D FLIP Liquid",
			"resolution": "%dx%dx%d" % [gs.x, gs.y, gs.z],
			"domain_m": "%.2fx%.2fx%.2fm" % [sz.x, sz.y, sz.z],
			"cell_cm": "%.2f cm" % cell_cm,
			"particles": "%d particles" % pc,
			"particle_count": pc,
			"total_births": flip.get_total_emitted_births(),
			"vram_bytes": flip.get_allocated_vram_bytes(),
			"solver_age_s": float(entry.get("age", 0.0)),
			"solver_ticks": int(entry.get("ticks", 0)),
			"spray_droplets": (entry.get("droplets", []) as Array).size(),
			"spray_cpu_us": float(entry.get("last_spray_cpu_us", 0.0)),
			"stage_timings": flip.get_stage_timings(),
			"quality_profile": str(cfg.get("quality_profile", "source")),
			"authored_parameters": cfg.get("authored_parameters", {}),
			"effective_parameters": cfg.get("effective_parameters", {}),
			"summary": "%dx%dx%d FLIP (%dk)" % [gs.x, gs.y, gs.z, pc / 1000],
		})
	for entry: Dictionary in _grid2d_fluid_solvers:
		var cfg: Dictionary = entry.get("cfg", {})
		var w := int(cfg.get("width", 256))
		var h := int(cfg.get("height", 256))
		var m := str(cfg.get("mode", "gas"))
		var cell_cm := float(cfg.get("dx", 0.025)) * 100.0
		out.append({
			"type": "2D Fluid (%s)" % m,
			"resolution": "%dx%d" % [w, h],
			"domain_m": "2D Grid",
			"cell_cm": "%.2f cm" % cell_cm,
			"solver_age_s": float(entry.get("age", 0.0)),
			"particles": "GPU 2D Compute",
			"summary": "%dx%d 2D (%s)" % [w, h, m],
		})
	return out

var _auto_scene_df: Dictionary = {}

static func _scene_face_normal(basis: Basis) -> Vector3:
	# The normal must be perpendicular to both half edges after a non-uniform parent scale.
	var axis := basis.z.cross(basis.x).normalized()
	return -axis if axis.dot(basis.y) < 0.0 else axis

func _sync_scene_distance_field_plane() -> void:
	for key: String in _auto_scene_df:
		if user_parameters.get(key) == _auto_scene_df[key]:
			user_parameters.erase(key)
	_auto_scene_df.clear()
	if not is_inside_tree() or _emitters.is_empty():
		return
	if user_parameters.has("User.DistanceFieldGrid") or user_parameters.has("User.DistanceFieldSphereRadius"):
		return
	var supplied: Variant = user_parameters.get("User.DistanceFieldSurfaceNormal", user_parameters.get("DistanceFieldSurfaceNormal"))
	var offset := float(user_parameters.get("User.DistanceFieldSurfaceOffset", user_parameters.get("DistanceFieldSurfaceOffset", 0.0)))
	var centimeters_per_unit := 100.0 if str(user_parameters.get("User.DistanceFieldUnits", "cm")).to_lower() == "m" else 1.0
	offset *= centimeters_per_unit
	var needs_df := false
	for emitter: Dictionary in _emitters:
		var plan: Dictionary = emitter.get("plan", {})
		var stages: Dictionary = plan.get("stages", {})
		for stage_key in ["ParticleSpawn", "ParticleUpdate"]:
			for op in stages.get(stage_key, []):
				if not op is Resource or not op.get("enabled"):
					continue
				var mname := str(op.get("module_name"))
				if mname.begins_with("MoveToNearestDistanceFieldSurface_GPU") or (
					stage_key == "ParticleUpdate" and mname.ends_with("_DF_Updater")
					and op.has_method("get_input") and op.get_input("CollisionQuery", null) != null
				):
					needs_df = true
					break
			if needs_df:
				break
		if needs_df:
			break
	if not needs_df:
		return
	var root := get_tree().current_scene
	if root == null or root.get_viewport() != get_viewport():
		# Offscreen hosts can parent the player under a mesh alongside the receiver.
		root = get_viewport()
	if root == null:
		return
	var receiver: Node3D = null
	var box_size := Vector3.ZERO
	var best_dist := INF
	var origin_g := global_position
	var stack: Array[Node] = [root]
	while not stack.is_empty():
		var cur: Node = stack.pop_back()
		if cur == self or (cur is Viewport and cur != get_viewport()):
			continue
		var candidate_size := Vector3.ZERO
		if cur is MeshInstance3D:
			var mi := cur as MeshInstance3D
			if mi.is_visible_in_tree() and mi.mesh is BoxMesh:
				candidate_size = (mi.mesh as BoxMesh).size
			elif supplied == null and mi.is_visible_in_tree() and (mi.mesh is PlaneMesh or mi.mesh is SphereMesh):
				var d := mi.global_position.distance_squared_to(origin_g)
				if d < best_dist:
					best_dist = d
					receiver = mi
					box_size = Vector3.ZERO
		elif cur is CollisionShape3D and cur.get_parent() is StaticBody3D:
			var collider := cur as CollisionShape3D
			if not collider.disabled and collider.shape is BoxShape3D:
				candidate_size = (collider.shape as BoxShape3D).size
		if candidate_size != Vector3.ZERO:
			var candidate := cur as Node3D
			var basis := candidate.global_basis
			var axis := _scene_face_normal(basis)
			var top := candidate.global_position + basis.y * (candidate_size.y * 0.5)
			var normal := Vector3(-axis.z, axis.x, axis.y)
			var matches: bool = supplied == null or (supplied is Vector3 and normal.dot(supplied.normalized()) > 0.99999 and absf(top.dot(axis) * 100.0 - offset) < 0.01)
			var distance := candidate.global_position.distance_squared_to(origin_g)
			if matches and distance < best_dist and not is_zero_approx(basis.determinant()):
				best_dist = distance
				receiver = candidate
				box_size = candidate_size
		for child in cur.get_children():
			stack.append(child)
	if receiver == null:
		return
	var xf := receiver.global_transform
	if receiver is MeshInstance3D and (receiver as MeshInstance3D).mesh is SphereMesh:
		var sphere := (receiver as MeshInstance3D).mesh as SphereMesh
		var scale_m := xf.basis.get_scale().abs()
		var radius := sphere.radius * scale_m.x
		if not is_equal_approx(radius, sphere.radius * scale_m.z) or not is_equal_approx(radius, sphere.height * scale_m.y * 0.5):
			return
		_auto_scene_df["User.DistanceFieldSphereCenter"] = Vector3(-xf.origin.z, xf.origin.x, xf.origin.y) * 100.0
		_auto_scene_df["User.DistanceFieldSphereRadius"] = radius * 100.0
		user_parameters.merge(_auto_scene_df, true)
		return
	if is_zero_approx(xf.basis.determinant()):
		return
	var n_g := _scene_face_normal(xf.basis)
	if n_g.length_squared() < 1e-6:
		return
	var surface_g := xf.origin
	if box_size != Vector3.ZERO:
		surface_g += xf.basis.y * (0.5 * box_size.y)
		# Half edges in UE world centimeters. A standalone plane stays unbounded.
		var u := xf.basis.x * (50.0 * box_size.x)
		var v := xf.basis.z * (50.0 * box_size.z)
		_auto_scene_df["User.DistanceFieldFaceCenter"] = Vector3(-surface_g.z, surface_g.x, surface_g.y) * 100.0
		_auto_scene_df["User.DistanceFieldFaceU"] = Vector3(-u.z, u.x, u.y)
		_auto_scene_df["User.DistanceFieldFaceV"] = Vector3(-v.z, v.x, v.y)
		# A solid receiver contributes its side and bottom surfaces too.
		var half_height := xf.basis.y * (50.0 * box_size.y)
		_auto_scene_df["User.DistanceFieldBoxW"] = Vector3(-half_height.z, half_height.x, half_height.y)
		if supplied != null:
			user_parameters.merge(_auto_scene_df, true)
			return
	var n_ue := Vector3(-n_g.z, n_g.x, n_g.y).normalized()
	var p_ue := Vector3(-surface_g.z, surface_g.x, surface_g.y) * 100.0
	_auto_scene_df["User.DistanceFieldSurfaceNormal"] = n_ue
	_auto_scene_df["User.DistanceFieldSurfaceOffset"] = n_ue.dot(p_ue) / centimeters_per_unit
	user_parameters.merge(_auto_scene_df, true)

func _sync_audio_spectrum_if_needed() -> void:
	var bus_idx := AudioServer.get_bus_index(audio_spectrum_bus)
	if bus_idx < 0:
		return
	var fx_cnt := AudioServer.get_bus_effect_count(bus_idx)
	var analyzer: AudioEffectSpectrumAnalyzerInstance = null
	for i in range(fx_cnt):
		var inst := AudioServer.get_bus_effect_instance(bus_idx, i)
		if inst is AudioEffectSpectrumAnalyzerInstance:
			analyzer = inst as AudioEffectSpectrumAnalyzerInstance
			break
	if analyzer == null:
		return
	if _audio_bands_cache.size() != 16:
		_audio_bands_cache.resize(16)
	var peak := 0.0
	for b in range(16):
		var f0 := 40.0 * pow(2.0, float(b) * 0.5)
		var f1 := 40.0 * pow(2.0, float(b + 1) * 0.5)
		var mag := analyzer.get_magnitude_for_frequency_range(f0, f1).length()
		_audio_bands_cache[b] = mag
		if mag > peak:
			peak = mag
	_instance_parameters["User.AudioSpectrum"] = _audio_bands_cache
	_instance_parameters["User.AudioAmplitude"] = peak

func _flush_post_step_interfaces(delta: float, substeps: int = -1, step_dt: float = 1.0 / 60.0) -> void:
	for emitter: Dictionary in _emitters:
		var exp: Array = emitter.get("_exported_data", [])
		if not exp.is_empty():
			var typed: Array[Dictionary] = []
			for rec in exp:
				if rec is Dictionary:
					typed.append(rec)
			var src: Resource = emitter.get("plan", {}).get("source")
			var em_name := str(src.get("display_name")) if src != null else ""
			if not typed.is_empty():
				particle_data_exported.emit(em_name, typed)
			exp.clear()
		var splats: Array = emitter.get("_grid2d_splats", [])
		if not splats.is_empty():
			for sp in splats:
				if sp is Dictionary:
					var gname := str(sp.get("grid_name", "default"))
					var g: Grid2D = _grid2d_map.get(gname)
					if g == null:
						g = attach_grid2d(gname)
					g.splat_world(sp.get("position", Vector3.ZERO), global_position, float(sp.get("radius", 0.15)), float(sp.get("strength", 0.5)))
			splats.clear()
	if not _grid2d_map.is_empty():
		for k in _grid2d_map:
			var g: Grid2D = _grid2d_map[k]
			if g != null:
				g.step(delta)
	var pbasis := global_transform.basis if is_inside_tree() else transform.basis
	if not _flip3d_solvers.is_empty():
		Flip3D.step_all(_flip3d_solvers, delta, _fluid_frame_colliders, user_parameters.get("Emitter.SceneColliders", []), substeps, step_dt, pbasis, user_parameters, source_spawn_count_scale)
	if not _grid2d_fluid_solvers.is_empty():
		Grid2DFluid.step_all(_grid2d_fluid_solvers, delta, _fluid_frame_colliders, substeps, step_dt, source_spawn_count_scale)

func _update_curated(emitter: Dictionary, delta: float) -> void:
	var frame := _context_frame()
	var schema := _particle_schema()
	NBNativeParticleModules.update(emitter, delta, simulation_time + delta, frame, schema)
	var src: Resource = emitter.get("plan", {}).get("source")
	if src != null:
		for st in src.stages:
			if st != null and str(st.stage_name).begins_with("SimulationStage") and not st.operations.is_empty():
				var iters := clampi(int(st.get_meta("num_iterations", 1)), 1, 16)
				var saved_ops: Array = emitter.plan.stages.get("ParticleUpdate", [])
				emitter.plan.stages["ParticleUpdate"] = st.operations
				for _it in range(iters):
					NBNativeParticleModules.update(emitter, delta / float(iters), simulation_time + delta, frame, schema)
				emitter.plan.stages["ParticleUpdate"] = saved_ops

func _context_frame(spawning: bool=false, spawn_execution: bool=false) -> Dictionary:
	var f := {"system":_system_state,"parameters":_instance_parameters,"tick":_tick,"batch":_context_batch_active,"epoch":_context_epoch,"simulation_time":simulation_time,"source_transform":_step_source_end,"spawning":spawning,"spawn_execution":spawn_execution}
	var cam := NBNativeRendererGeometry.render_camera(self)
	if cam != null:
		f["camera_position"] = cam.global_position
		f["camera_forward"] = -cam.global_transform.basis.z
		f["camera_fov"] = cam.fov
	return f

func _context(particle: Dictionary, emitter: Dictionary, delta: float, time: float, source_transform: Transform3D, spawning: bool=false, spawn_execution: bool=false) -> Dictionary:
	return NBNativeParticleContext.for_particle(particle,emitter,delta,time,source_transform,_context_frame(spawning,spawn_execution),Attributes.BUILTINS,EXTRA_CONTEXT_FIELDS)

func _emitter_context(emitter: Dictionary,delta: float,time: float) -> Dictionary:
	return NBNativeParticleContext.for_emitter(emitter,delta,time,_context_frame())

func _execute_emitter_assignment(operation: Resource,emitter: Dictionary,delta: float,time: float,stage_name: String="EmitterUpdate") -> void:
	NBNativeParticleContext.assign_emitter(operation,emitter,delta,time,stage_name,_context_frame())

func _refresh_runtime_operations() -> void:
	NBNativeRuntimeOperations.refresh_emitters(_emitters,RuntimeOperation,RuntimeOperation.NBInput,OPERATION_WRITES)

func _refresh_operation_context(operation: Resource,context: Dictionary,particle: Dictionary) -> void:
	NBNativeParticleContext.refresh_operation(operation,context,particle,OPERATION_WRITES,Attributes.BUILTINS,EXTRA_CONTEXT_FIELDS)

func _refresh_context(context: Dictionary,particle: Dictionary) -> void:
	NBNativeParticleContext.refresh(context,particle,Attributes.BUILTINS,EXTRA_CONTEXT_FIELDS)

func _execute(operation: Resource, particle: Dictionary, context: Dictionary, delta: float) -> void:
	NBNativeParticleModules.execute(operation,particle,context,delta,Attributes.BUILTINS)

func _create_renderer(renderer: Resource, index: int, mesh_binding: Dictionary = {}, dynamic_parameter_mask: int = 0) -> Dictionary:
	return NBNativeRendererGeometry.create_renderer(self,renderer,index,mesh_binding,dynamic_parameter_mask)

func _mesh_resource_parameters(renderer: Resource) -> Dictionary:
	return NBNativeRendererGeometry.mesh_resource_parameters(self,renderer)

func _refresh_mesh_resource_bindings() -> void:
	NBNativeRendererGeometry.refresh_mesh_resources(self,Compiler)

func _diagnostic_material() -> StandardMaterial3D:
	return NBNativeRendererGeometry.diagnostic_material()

func _validate_temporal_view() -> bool:
	return NBNativeRendererGeometry.validate_temporal(self)

func _sync_renderers() -> void:
	NBNativeRendererGeometry.synchronize_player(self,Compiler,Attributes.BUILTINS)

func _release_particle_lights() -> void:
	NBNativeRendererGeometry.release_lights(self)

func _sync_particle_lights(camera: Camera3D) -> void:
	NBNativeRendererGeometry.synchronize_lights(self,camera,NativeSurfacePass)

func _release_native_surface() -> void:
	NBNativeRendererGeometry.release_surface(self)

func _sync_native_surface(camera: Camera3D) -> void:
	NBNativeRendererGeometry.synchronize_surface(self,camera,NativeSurfacePass)

func _sync_refraction(camera: Camera3D) -> void:
	NBNativeRendererGeometry.synchronize_refraction(self,camera,RefractionPass)

func _bounds_input_signature() -> int:
	return NBNativeEffectController.bounds_signature(self)

func _prepare_native_bounds() -> void:
	NBNativeEffectController.prepare_bounds(self)

func _check_native_bounds_inputs() -> void:
	if _saved_revision == null:
		NBNativeEffectController.check_bounds(self)

func _advance_native_bounds(world_delta_seconds: float) -> void:
	NBNativeEffectController.advance_bounds(self,world_delta_seconds)

func _mark_partial_bounds() -> void:
	NBNativeEffectController.mark_partial_bounds(self)

func _sync_primitive_material_bounds() -> void:
	NBNativeEffectController.sync_primitive_bounds(self)

func _stamp_player_diagnostic_id(row: Dictionary) -> Dictionary:
	var sys := ""
	if effect != null:
		var ex = effect.get("source_execution")
		if ex is Dictionary:
			sys = str(ex.get("source_system", "")).strip_edges()
		if sys.is_empty() and effect.has_meta("source_system"):
			sys = str(effect.get_meta("source_system", "")).strip_edges()
		if sys.is_empty():
			var eff_diags = effect.get("diagnostics")
			if eff_diags is Array:
				for d in eff_diags:
					if d is Dictionary:
						var cand := str(d.get("source_system", "")).strip_edges()
						if not cand.is_empty():
							sys = cand
							break
		if sys.is_empty():
			var sp = effect.get("source_path")
			if sp != null:
				var cand := str(sp).strip_edges()
				if cand.begins_with("/"):
					sys = cand
	if not sys.is_empty() and str(row.get("source_system", "")).strip_edges().is_empty():
		row["source_system"] = sys
	var em := str(row.get("source_emitter_guid", row.get("emitter_handle_guid", row.get("emitter", row.get("source_layer_guid", ""))))).strip_edges().to_lower()
	var stg := str(row.get("source_stage", row.get("stage", ""))).strip_edges().trim_suffix("Script").to_lower()
	var node := str(row.get("source_node_guid", row.get("node_guid", ""))).strip_edges().to_lower()
	var mod := str(row.get("source_module", row.get("module", ""))).strip_edges().to_lower()
	var ren := str(row.get("renderer_id", row.get("renderer_stable_id", row.get("source_renderer_guid", row.get("renderer_guid", row.get("source_renderer_object", "")))))).strip_edges().to_lower()
	var slot_v = row.get("renderer_index", row.get("renderer_slot", null))
	var slot: int = int(slot_v) if (typeof(slot_v) == TYPE_INT or typeof(slot_v) == TYPE_FLOAT) else -1
	var loc := str(row.get("location", row.get("source_material", row.get("source_path", "")))).strip_edges()
	var code := str(row.get("code", ""))
	var reason := str(row.get("message", "")) if code.is_empty() else code
	var mod_id := node if not node.is_empty() else mod
	var key := [str(row.get("source_system", "")).strip_edges().to_lower(), em, stg, mod_id, ren, slot, loc, reason, int(row.get("line", 0)), row.get("scope", null)]
	row["event_key"] = key
	row["event_id"] = JSON.stringify(key).sha256_text()
	return row

func _sync_renderer_primitive_bounds(renderer: Dictionary) -> void:
	for row: Dictionary in NBNativeRendererGeometry.primitive_bounds(renderer,_native_bounds_result):
		diagnostics.append(_stamp_player_diagnostic_id(row))

func _dispose_composite() -> void:
	NBNativeRendererGeometry.dispose_composite(self)

func _scoped_input_signature() -> int:
	return NBNativeRendererGeometry.composite_signature(self,ViewExposure)

func _composite_ribbon_material(source: Resource) -> Material:
	return NBNativeRendererGeometry.composite_ribbon_material(self,source)

static func _material_pass(material: Material) -> String:
	return NBNativeRendererGeometry.material_pass(material,MaterialProgram)

static func _opaque_mesh_sections(renderer: Dictionary,sections: Array[int]) -> ArrayMesh:
	return NBNativeRendererGeometry.opaque_sections(renderer,sections)

func _scoped_material_signature(material: Material) -> Variant:
	return NBNativeRasterBuffers.material_signature(material)

func _prepare_composite() -> void:
	NBNativeRendererGeometry.prepare_composite(self,SystemMaterialComposer,MaterialProgram,CompositeSprites)

func _scoped_unavailable(message: String) -> void:
	NBNativeRendererGeometry.composite_unavailable(self,message)

func _sync_composite(camera: Camera3D) -> void:
	NBNativeRendererGeometry.synchronize_composite(self,camera,Compiler,Attributes.BUILTINS)

func _refresh_host_dynamic_masks() -> void:
	NBNativeRendererGeometry.refresh_dynamic_masks(self)

func _renderer_camera_offset(renderer: Resource,particle: Dictionary,emitter: Dictionary) -> float:
	return NBNativeRendererGeometry.camera_offset(Compiler.renderer_camera_offset_reference(renderer),particle,emitter,_context_frame(),Attributes.BUILTINS)

func _renderer_particle_view(emitter: Dictionary,source: Resource) -> Dictionary:
	return NBNativeRendererGeometry.renderer_view(self,emitter,source,Attributes.BUILTINS)

func _refresh_sprite_coverage() -> void:
	NBNativeRendererGeometry.refresh_coverage(self,PixelCoverage)

func _sprite_coverage(renderer: Dictionary, particle: Dictionary, camera: Camera3D, space: Transform3D) -> Dictionary:
	return PixelCoverage.sample(renderer.get("pixel_coverage", {}), particle.size, space * Values.unreal_to_godot(particle.position), camera)

func _sprite_particle_transform(renderer: Dictionary,particle: Dictionary,camera: Camera3D,space: Transform3D,camera_offset: float, size_ratio: float = 1.0) -> Transform3D:
	return NBNativeRendererGeometry.sprite_transform(renderer,particle,camera,space,camera_offset,size_ratio)

func _sync_ribbon_renderer(emitter: Dictionary, renderer: Dictionary, particles: Array, camera: Camera3D, space: Transform3D) -> void:
	NBNativeRendererGeometry.synchronize_ribbon(self,emitter,renderer,particles,camera,space)

func _sync_ribbon_relative_times(renderer: Dictionary,times: PackedFloat32Array) -> void:
	NBNativeRendererGeometry.ribbon_relative_times(renderer,times)

func _sync_sprite_renderer(emitter: Dictionary, renderer: Dictionary, particles: Array, camera: Camera3D, _space: Transform3D) -> void:
	NBNativeRendererGeometry.synchronize(renderer,emitter,particles,camera,global_transform,_context_frame(),Attributes.BUILTINS,Compiler.renderer_camera_offset_reference(renderer.source),false)

func _sync_mesh_renderer(emitter: Dictionary, renderer: Dictionary, particles: Array, camera: Camera3D, _space: Transform3D) -> void:
	NBNativeRendererGeometry.synchronize(renderer,emitter,particles,camera,global_transform,_context_frame(),Attributes.BUILTINS,Compiler.renderer_camera_offset_reference(renderer.source),true)

func _mesh_particle_selected(renderer: Dictionary, particle: Dictionary) -> bool:
	return NBNativeRendererGeometry.mesh_selected(renderer,particle)

func _write_particle_attributes(renderer: Dictionary, index: int, particle: Dictionary, attributes: Color) -> void:
	NBNativeRendererGeometry.write_attributes(renderer.attributes_image,index,particle,attributes)

func _mesh_particle_transform(entry: Resource, particle: Dictionary, local_space: bool,camera: Camera3D=null,camera_offset: float=0.0,facing: Dictionary={}) -> Transform3D:
	return NBNativeRendererGeometry.mesh_transform(entry,particle,local_space,global_transform,camera,camera_offset,facing)

func _sorted_particles(particles: Array, renderer: Resource, camera: Camera3D, space_transform: Transform3D) -> Array:
	return NBNativeRendererGeometry.sorted_particles(particles,renderer,camera,space_transform)

const MaskedOcclusion = preload("masked_occlusion.gd")

func _bind_masked_occlusion(material: ShaderMaterial) -> void:
	if not is_inside_tree() or RenderingServer.get_current_rendering_method() != "forward_plus":
		return
	var camera := get_viewport().get_camera_3d()
	if not camera or not camera.compositor:
		return
	var effects := camera.compositor.compositor_effects
	for pass_effect in effects:
		if pass_effect is MaskedOcclusion:
			material.set_shader_parameter("nb_base_ao", pass_effect.texture)
			return
	var ao := MaskedOcclusion.new()
	ao.initialize_target(Vector2i(get_viewport().get_visible_rect().size))
	effects.append(ao)
	camera.compositor.compositor_effects = effects
	material.set_shader_parameter("nb_base_ao",ao.texture)
