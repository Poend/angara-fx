extends SceneTree
## Loads and compiles every script and shader of the add-on; any parse error fails the run.
## Run: godot --headless --path <A> --script res://tests/script_load_check.gd
var failures := 0

func _initialize() -> void:
	var count := 0
	for path in _files("res://addons/angara_fx"):
		if path.get_extension() == "gd":
			var script := ResourceLoader.load(path, "", ResourceLoader.CACHE_MODE_IGNORE) as GDScript
			if script == null or (not script.can_instantiate() and not script.is_tool() and script.get_instance_base_type() == &""):
				failures += 1
				push_error("Script does not load: " + path)
			elif script.reload(true) != OK:
				failures += 1
				push_error("Script does not compile: " + path)
			count += 1
		elif path.get_extension() == "gdshader":
			var shader := ResourceLoader.load(path, "", ResourceLoader.CACHE_MODE_IGNORE) as Shader
			if shader == null or shader.code.is_empty():
				failures += 1
				push_error("Shader does not load: " + path)
			count += 1
	print("checked ", count, " files | failures ", failures)
	quit(1 if failures else 0)

func _files(dir_path: String) -> PackedStringArray:
	var out := PackedStringArray()
	for name in DirAccess.get_files_at(dir_path):
		out.append(dir_path.path_join(name))
	for sub in DirAccess.get_directories_at(dir_path):
		if sub != "bin":
			out.append_array(_files(dir_path.path_join(sub)))
	return out
