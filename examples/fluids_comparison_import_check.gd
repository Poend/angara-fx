extends SceneTree
## Cold import & re-import verification for the 5 NiagaraFluids bundles.
## Usage: godot --headless --path <project> --script <this_script> -- <res://.../bundle.json>
const Bundle = preload("res://addons/niagara_importer/import/effect_bundle.gd")
const Pipeline = preload("res://addons/niagara_importer/import/import_pipeline.gd")
const Plan = preload("res://addons/angara_fx/document/nb_import_plan.gd")

func _initialize() -> void:
	run.call_deferred()

func _error_diagnostics(summary: Dictionary) -> Array:
	var out := []
	for d in summary.get("diagnostics", []):
		if d is Dictionary and (str(d.get("severity", "")) == "error" or bool(d.get("blocks_execution", false))):
			out.append(d)
	return out

func _material_identity(mat: Variant) -> String:
	if not (mat is Resource):
		return ""
	var cls: String = mat.get_class()
	var nm: String = str(mat.resource_name)
	var sh: String = ""
	if mat is ShaderMaterial and mat.shader != null:
		sh = str(mat.shader.resource_path)
	return "%s:%s:%s" % [cls, nm, sh]

func _mesh_identity(mesh: Variant) -> String:
	if not (mesh is Resource):
		return ""
	return "%s:%s:%s" % [mesh.get_class(), str(mesh.resource_name), str(mesh.resource_path)]

func _extract_grid_info(em: Resource) -> Dictionary:
	var info := {}
	if em.get("properties") is Dictionary:
		for k in em.get("properties").keys():
			var ks := str(k)
			if ks.contains("Grid") or ks.contains("Cell") or ks.contains("World") or ks.contains("Resolution") or ks.contains("NumCells") or ks.contains("Domain"):
				info[ks] = str(em.get("properties")[k])
	for st in em.get("stages"):
		if st == null:
			continue
		var sname := str(st.get("stage_name")) if st.get("stage_name") != null else str(st.get_class())
		if st.get("properties") is Dictionary:
			for k in st.get("properties").keys():
				var ks := str(k)
				if ks.contains("Grid") or ks.contains("Cell") or ks.contains("Resolution") or ks.contains("NumCells") or ks.contains("World"):
					info[sname + "." + ks] = str(st.get("properties")[k])
	return info

func _binding_snapshot(effect: Resource) -> Array:
	var out := []
	for em in effect.get("emitters"):
		var rends := []
		for r in em.get("renderers"):
			var mat = r.get("material")
			var smats := []
			for sm in r.get("surface_materials"):
				smats.append(_material_identity(sm))
			var mesh_id := ""
			if r.get("mesh") != null:
				mesh_id = _mesh_identity(r.get("mesh"))
			rends.append({
				"type": str(r.get("renderer_type")),
				"enabled": bool(r.get("enabled")),
				"material": _material_identity(mat),
				"surface_materials": smats,
				"mesh": mesh_id,
			})
		out.append({
			"name": str(em.get("display_name")),
			"enabled": bool(em.get("enabled")),
			"stages": Array(em.get("stages")).size(),
			"renderers": rends,
			"grid_info": _extract_grid_info(em),
		})
	return out

func run() -> void:
	var args := OS.get_cmdline_user_args()
	if args.size() != 1:
		printerr("Expected one res:// path to a bundle.json")
		quit(2)
		return
	var bundle_path: String = args[0]
	var bundle_dir: String = bundle_path.get_base_dir()
	var bundle := Bundle.read(bundle_path)
	if not bundle.errors.is_empty() or bundle.plans.size() != 1:
		printerr("Bundle validation failed: ", bundle.errors)
		quit(1)
		return

	var raw = JSON.parse_string(FileAccess.get_file_as_string(bundle_path))
	if raw is Dictionary:
		var sm_rel: String = Bundle.project_path(raw.get("source_manifest", ""))
		if not sm_rel.begins_with(bundle_dir + "/"):
			printerr("Bundle source_manifest escapes bundle_dir: ", sm_rel)
			quit(1)
			return

	var plan: Resource = ResourceLoader.load(bundle.plans[0].plan, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP)
	if plan == null or not NiagaraBridgeSource.normalize_plan(plan, Plan):
		printerr("Failed to load/normalize plan: ", bundle.plans[0].plan)
		quit(1)
		return
	var output: String = str(plan.get("output_directory")).path_join(str(plan.get("effect_filename")))
	if FileAccess.file_exists(output):
		printerr("Expected a fresh output path for cold import: ", output)
		quit(1)
		return

	var pipe := Pipeline.new()
	var clean_res: Dictionary = pipe.execute(plan, false)
	var clean_sum: Dictionary = Pipeline.summary_native(clean_res)
	var clean_errs := _error_diagnostics(clean_sum)
	if str(clean_sum.get("status", "")) != "generated" or not clean_errs.is_empty():
		printerr("Cold import failed: ", JSON.stringify(clean_errs))
		quit(1)
		return

	var effect := ResourceLoader.load(output, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP)
	if effect == null or effect.emitters.is_empty():
		printerr("Cold effect.tres load failed: ", output)
		quit(1)
		return
	var snap_clean := _binding_snapshot(effect)

	var reimp_res: Dictionary = pipe.execute(plan, true)
	var reimp_sum: Dictionary = Pipeline.summary_native(reimp_res)
	var reimp_errs := _error_diagnostics(reimp_sum)
	if str(reimp_sum.get("status", "")) != "generated" or not reimp_errs.is_empty():
		printerr("Reimport failed: ", JSON.stringify(reimp_errs))
		quit(1)
		return

	var effect2 := ResourceLoader.load(output, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP)
	if effect2 == null:
		printerr("Reimported effect.tres load failed: ", output)
		quit(1)
		return
	var snap_reimp := _binding_snapshot(effect2)
	if snap_clean != snap_reimp:
		printerr("Reimport changed bindings!")
		quit(1)
		return

	var report := {
		"bundle": bundle_path,
		"output": output,
		"cold_status": clean_sum.get("status"),
		"reimport_status": reimp_sum.get("status"),
		"cold_errors": clean_errs.size(),
		"reimport_errors": reimp_errs.size(),
		"material_count": clean_sum.get("material_count"),
		"mesh_count": clean_sum.get("mesh_count"),
		"texture_count": clean_sum.get("texture_count"),
		"emitters": snap_clean,
	}
	print("IMPORT_REPORT_JSON:" + JSON.stringify(report))
	quit(0)
