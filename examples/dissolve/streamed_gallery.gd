extends Node3D
## prepare() can be called during a level transition. start_effects() can also be called first.
signal prepared
signal started
signal loading_failed(error: Error)

@export_file("*.tscn") var scene_path := "res://examples/dissolve/dissolve_starts.tscn"
@export var auto_start := true
# The benchmark also measures dependency fan-out. One worker has the lower frame-time peak.
var parallel_dependencies := false
var gallery: Node3D
var _packed: PackedScene
var _requested := false
var _pending_start := false
var _history := false
var _ready_to_start := false

func _ready() -> void:
	set_process(_requested)
	if auto_start and not _pending_start:
		start_effects(false)

func prepare() -> void:
	if _requested:
		return
	var error := ResourceLoader.load_threaded_request(scene_path, "PackedScene", parallel_dependencies)
	if error != OK:
		loading_failed.emit(error)
		return
	_requested = true
	set_process(true)

func start_effects(with_history := false) -> void:
	_history = with_history
	if _ready_to_start:
		_pending_start = false
		gallery.start_effects(_history)
		started.emit()
	else:
		_pending_start = true
		prepare()

func stop_effects() -> void:
	_pending_start = false
	if _ready_to_start:
		gallery.stop_effects()

func _process(_delta: float) -> void:
	if _packed:
		# Resource loading, construction and entry into the world have separate frame budgets.
		gallery = _packed.instantiate() as Node3D
		gallery.auto_start_effects = false
		_packed = null
		return
	if gallery:
		set_process(false)
		add_child(gallery)
		await RenderingServer.frame_post_draw
		if not is_inside_tree():
			return
		_ready_to_start = true
		prepared.emit()
		if _pending_start:
			_pending_start = false
			start_effects(_history)
		return
	var status := ResourceLoader.load_threaded_get_status(scene_path)
	if status == ResourceLoader.THREAD_LOAD_LOADED:
		_packed = ResourceLoader.load_threaded_get(scene_path)
	elif status != ResourceLoader.THREAD_LOAD_IN_PROGRESS:
		set_process(false)
		_requested = false
		loading_failed.emit(ERR_CANT_OPEN)


func _exit_tree() -> void:
	if is_instance_valid(gallery) and not gallery.get_parent():
		gallery.free()
