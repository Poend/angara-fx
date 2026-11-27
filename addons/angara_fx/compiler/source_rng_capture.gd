@tool
extends RefCounted
## Builds a temporary deterministic comparison document from verified capture files.
## Read-only: neither original effect nor any source/capture file is modified.
const Execution=preload("source_execution_contracts.gd")
const Program=preload("source_rng_program.gd")
const DocumentCopy=preload("../document/document_copy.gd")
## The three-way import baseline belongs to the optional importer add-on; the core works without it.
const REIMPORT_PATH="res://addons/niagara_importer/import/effect_reimport.gd"
const SourceClock=preload("../runtime/source_clock.gd")
const CaptureInput=preload("../document/nb_input.gd")

static func build(effect: Resource, capture_directory: String, emitter_filter: PackedStringArray=PackedStringArray(), bind_rng: bool=true) -> Dictionary:
	var result: Dictionary={"effect":null,"errors":[],"warnings":[],"provenance":{}}
	if effect==null:
		result.errors.append("A source effect is required.")
		return result
	var directory: String=capture_directory.trim_suffix("/").trim_suffix("\\")
	var manifest: Dictionary=_read_json(directory.path_join("manifest.json"),result.errors)
	var run: Dictionary=_read_json(directory.path_join("run.json"),result.errors)
	if not result.errors.is_empty(): return result
	if int(run.get("exit_code",-1))!=0 or int(manifest.get("failures",-1))!=0:
		result.errors.append("The source capture did not complete successfully.")
	if bool(manifest.get("original_packages_saved",true)):
		result.errors.append("Capture must explicitly leave original packages unsaved.")
	if not _hash_matches(directory.path_join("manifest.json"),str(run.get("manifest_sha256",""))):
		result.errors.append("Capture manifest hash does not match run.json.")
	if not _hash_matches(directory.path_join("input.json"),str(run.get("config_sha256",""))):
		result.errors.append("Frozen capture configuration hash does not match run.json.")
	var package_hash: String=str(run.get("source_sha256_before",""))
	if package_hash.length()!=64 or not bool(run.get("source_file_unchanged",false)) or package_hash!=str(run.get("source_sha256_after","")):
		result.errors.append("Capture has no verified unchanged source package revision.")
	if not _hash_matches(effect.source_path,effect.source_hash):
		result.errors.append("Imported source DFS is missing or differs from the document source hash.")
	var reimport: Script=load(REIMPORT_PATH) if ResourceLoader.exists(REIMPORT_PATH) else null
	if reimport==null:
		result.errors.append("Source comparison needs the importer add-on (effect_reimport.gd) for the accepted import baseline.")
		return result
	var baseline: Dictionary=reimport.capture_baseline(effect)
	if effect.source_baseline.is_empty() or baseline!=effect.source_baseline:
		result.errors.append("Authored effect differs from its accepted import baseline; source comparison requires an unchanged import.")
	var source_system: String=str(manifest.get("source_system",""))
	var evidence: Array=[]
	for record: Variant in effect.source_snapshot.get("native_metadata",[]):
		if not record is Dictionary or not record.get("data") is Dictionary: continue
		var metadata: Dictionary=record.data
		if str(metadata.get("system",""))!=source_system: continue
		var pairing: Dictionary=record.get("pairing",{})
		if not bool(pairing.get("verified",false)) or str(pairing.get("file_sha256",""))!=effect.source_hash: continue
		if not _hash_matches(str(record.get("file","")),str(record.get("sha256",""))): continue
		if not bool(metadata.get("source_package_unchanged",false)) or str(metadata.get("source_package_sha256_before",""))!=package_hash or str(metadata.get("source_package_sha256_after",""))!=package_hash or str(metadata.get("source_package_sha256",""))!=package_hash: continue
		evidence.append(record)
	if evidence.size()!=1:
		result.errors.append("Exactly one verified native metadata export must bind this DFS and capture to the same unchanged source package hash.")
	if not bind_rng:
		if not effect.source_execution.is_empty():
			_verify_imported_execution(effect,manifest,run,directory,result.errors)
		if not result.errors.is_empty():return result
		result.effect=DocumentCopy.copy(effect)
		result.provenance={"capture_directory":directory,"capture_manifest_sha256":run.manifest_sha256,"source_system":source_system,"source_package_sha256":package_hash,"source_dfs_sha256":effect.source_hash,"original_effect_modified":false,"mode":"ordinary seeded playback; verified source identity without compiled RNG binding","visual_equivalence":"unverified"}
		if not effect.source_execution.is_empty():
			result.provenance.mode="ordinary imported native execution; original source settings and compiled programs matched"
			result.provenance["independent_runtime_entropy"]=true
		return result
	var cvars_value: Variant=manifest.get("source_execution_cvars",{})
	var cvars: Dictionary=cvars_value if cvars_value is Dictionary else {}
	var spawn_mode: String=str(cvars.get("fx.Niagara.SystemSimulation.UpdateOnSpawn",""))
	if spawn_mode not in ["0","1","2"]:
		result.errors.append("Capture must record the source SystemSimulation.UpdateOnSpawn CVar (0/1/2).")
	if str(cvars.get("fx.Niagara.SystemSimulation.SkipTickDeltaSeconds",""))!="0":
		result.errors.append("Source comparison currently requires recorded SkipTickDeltaSeconds=0.")
	var source_clock: Dictionary=SourceClock.configuration(effect)
	result.errors.append_array(source_clock.errors)
	if manifest.has("source_system_fixed_tick_enabled") and manifest.source_system_fixed_tick_enabled != source_clock.enabled:
		result.errors.append("Native fixed-tick getter differs from the imported system setting.")
	if source_clock.enabled:
		if manifest.get("source_system_fixed_tick_enabled") != true or SourceClock.f32(float(manifest.get("source_system_fixed_tick_delta_time_seconds",-1.0))) != float(source_clock.delta):
			result.errors.append("Native fixed-tick comparison requires matching recorded system getters.")
		var cap: String=str(cvars.get(SourceClock.MAX_SUBSTEPS_CVAR,""))
		if not cap.is_valid_int() or int(cap)<1:
			result.errors.append("Native fixed-tick comparison requires a recorded positive MaxTickSubsteps CVar.")
		else: source_clock.max_substeps=int(cap)
	var seed_mode: String=str(manifest.get("seed_mode",""))
	if seed_mode not in ["source","transient_deterministic"]:
		result.errors.append("Unknown source seed variant.")
	if not manifest.get("compiled_scripts") is Array or not run.get("compiled_file_sha256") is Dictionary:
		result.errors.append("Capture lacks hashed emitted script artifacts.")
	if not result.errors.is_empty(): return result
	var copy: Resource=DocumentCopy.copy(effect)
	var native_system: bool = effect.source_execution.has("system_programs")
	if native_system:
		# A determinism switch can recompile both the system and its emitters.
		# Keep the matched VM bytecode together on the temporary document.
		var stages := Execution.system_stages(manifest,run.compiled_file_sha256,directory,result.errors)
		if stages.is_empty(): result.errors.append("Paired capture is missing system VM programs.")
		var deterministic: bool = seed_mode=="transient_deterministic" or manifest.get("source_system_deterministic",false)
		var system_seed := int(manifest.requested_config.get("seed",0) if seed_mode=="transient_deterministic" else manifest.get("source_system_seed",0))
		copy.source_execution={"system_programs":stages,"source_system_deterministic":deterministic,"source_system_seed":system_seed,"source_platform_rand_max":manifest.get("source_platform_rand_max",0),"source_settings_overridden":seed_mode=="transient_deterministic"}
		if seed_mode=="transient_deterministic":
			_capture_setting(copy,"RandomSeed",system_seed)
			_capture_setting(copy,"Determinism",true)
	for name: String in emitter_filter:
		if copy.emitters.filter(func(emitter):return emitter.enabled and emitter.display_name==name).size()!=1:
			result.errors.append("Comparison emitter filter has no unique enabled source match: "+name)
	if not result.errors.is_empty():return result
	var emitter_names: Dictionary={}
	var excluded: Array[String]=[]
	for emitter: Resource in copy.emitters:
		emitter.source_rng_contracts={}
		if not emitter.enabled: continue
		if emitter_names.has(emitter.display_name):
			result.errors.append("Duplicate emitter names prevent source script pairing: "+emitter.display_name)
			continue
		emitter_names[emitter.display_name]=true
		if not emitter_filter.is_empty() and not emitter_filter.has(emitter.display_name):
			excluded.append(emitter.display_name)
			# Preserve shared clock provenance, but attach no executable RNG stages.
			# The strict compiler blocks this emitter rather than silently disabling it.
			emitter.source_rng_contracts={"comparison_excluded":true,"source_clock":{"enabled":source_clock.enabled,"delta":source_clock.delta,"max_substeps":source_clock.max_substeps}}
			continue
		var seed: Variant=_capture_seed(manifest,emitter.display_name,seed_mode,result.errors)
		if native_system and seed_mode=="transient_deterministic" and seed!=null:
			_capture_setting(emitter,"RandomSeed",int(seed))
			_capture_setting(emitter,"Determinism",true)
		var packet: Dictionary={"source_hash":effect.source_hash,"document_fingerprint":Program.fingerprint(emitter),"seed_mode":"transient_deterministic" if seed_mode=="transient_deterministic" else "source_deterministic","emitter_seed":int(seed) if seed!=null else 0,"system_update_on_spawn":int(spawn_mode),"capture_manifest_sha256":str(run.manifest_sha256),"source_package_sha256":package_hash,"source_system":source_system,"capture_directory":directory}
		packet["source_clock"]={"enabled":source_clock.enabled,"delta":source_clock.delta,"max_substeps":source_clock.max_substeps}
		packet["instance_seed_max"]=int(manifest.get("source_platform_rand_max",0))
		var analysis_errors: Array = []
		var stages := Execution.stages(emitter,manifest,run.compiled_file_sha256,directory,result.errors,analysis_errors)
		# CPU VectorVM executes the dynamic RNG inputs directly. GPU/curated
		# paths still require successful expression analysis.
		if native_system and stages.get("ParticleSpawn",{}).get("vm_program",{}).get("complete",false) and stages.get("ParticleUpdate",{}).get("vm_program",{}).get("complete",false):
			result.warnings.append_array(analysis_errors)
		else:
			result.errors.append_array(analysis_errors)
		packet.merge(stages)
		emitter.source_rng_contracts=packet
	if not result.errors.is_empty(): return result
	result.effect=copy
	result.provenance={"capture_directory":directory,"capture_manifest_sha256":run.manifest_sha256,"source_system":source_system,"source_package_sha256":package_hash,"source_dfs_sha256":effect.source_hash,"seed_mode":seed_mode,"system_update_on_spawn":int(spawn_mode),"fixed_dt":manifest.get("requested_config",{}).get("fixed_dt"),"original_effect_modified":false,"visual_equivalence":"unverified"}
	result.provenance["source_clock"]={"enabled":source_clock.enabled,"delta":source_clock.delta,"max_substeps":source_clock.max_substeps}
	result.provenance["uses_captured_system_vm"]=native_system
	result.provenance["emitter_filter"]=Array(emitter_filter)
	result.provenance["excluded_emitters"]=excluded
	if not excluded.is_empty():result.warnings.append("Explicit comparison scope excludes some emitters; their execution stays blocked without source contracts.")
	result.warnings.append("This temporary effect uses the capture's explicit seed variant. RNG/population, portable VM arithmetic, material and image parity require separate validation.")
	return result

static func _capture_setting(resource: Resource, key: String, value: Variant) -> void:
	for setting in resource.settings:
		if setting.input_name==key:
			setting.value=value
			return
	var setting:=CaptureInput.new()
	setting.input_name=key
	setting.value=value
	resource.settings.append(setting)

static func _verify_imported_execution(effect: Resource, manifest: Dictionary, run: Dictionary, directory: String, errors: Array) -> void:
	if manifest.get("seed_mode")!="source" or not manifest.get("seed_overrides",[]).is_empty() or effect.source_execution.get("source_settings_overridden")!=false:
		errors.append("Ordinary imported execution requires a capture with unchanged original source seed settings."); return
	if effect.source_execution.get("source_system")!=manifest.get("source_system") or effect.source_execution.get("source_package_sha256")!=run.get("source_sha256_before"):
		errors.append("Imported execution source revision differs from the captured system."); return
	for emitter: Resource in effect.emitters:
		if not emitter.enabled: continue
		var packet: Dictionary = emitter.source_rng_contracts
		if packet.get("document_fingerprint")!=Program.fingerprint(emitter) or packet.get("system_fingerprint")!=Program.system_fingerprint(effect):
			errors.append("Imported native execution is stale after document edits: "+emitter.display_name); continue
		for stage_name: String in ["ParticleSpawn","ParticleUpdate"]:
			var contract: Dictionary = packet.get(stage_name,{})
			var field: String = "gpu_hlsl" if contract.get("source_backend")=="gpu_compute" else "hlsl"
			var matches: Array = manifest.get("compiled_scripts",[]).filter(func(row):return row.get("emitter")==emitter.display_name and row.get(field)==contract.get("compiled_script_path"))
			if matches.size()!=1:
				errors.append("Captured script does not match imported stage: "+emitter.display_name+"/"+stage_name); continue
			var script: Dictionary = matches[0]
			var path: String = _relative_file(directory,script[field],errors)
			if path.is_empty() or not _hash_matches(path,str(run.get("compiled_file_sha256",{}).get(script[field],""))) or FileAccess.get_file_as_string(path).sha256_text()!=contract.get("hlsl_sha256"):
				errors.append("Captured emitted program differs from ordinary imported execution: "+emitter.display_name+"/"+stage_name)
			if contract.has("vm_program"):
				var analysis: Array = []
				var program: Dictionary = Execution.vm_program(script,run.get("compiled_file_sha256",{}),directory,errors,analysis)
				errors.append_array(analysis)
				for name: String in ["instructions","constants","inputs","outputs","external_functions","batch_layout","particle_dataset"]:
					var equal: bool = preload("native_vm_program.gd").same_constants(program.get(name,[]),contract.vm_program.get(name,[])) if name=="constants" else program.get(name)==contract.vm_program.get(name)
					if not equal: errors.append("Captured optimized program differs from import: "+stage_name+"/"+name)

static func _capture_seed(manifest: Dictionary,emitter_name: String,mode: String,errors: Array) -> Variant:
	var rows: Variant=manifest.get("seed_overrides",[]) if mode=="transient_deterministic" else manifest.get("source_emitter_seed_settings",[])
	var matches: Array=[]
	if rows is Array:
		for row: Variant in rows:
			if row is Dictionary and str(row.get("emitter",""))==emitter_name: matches.append(row)
	if matches.size()!=1:
		errors.append("Missing/ambiguous source emitter seed provenance: "+emitter_name)
		return null
	var row: Dictionary=matches[0]
	if mode=="source" and not bool(row.get("deterministic",false)):
		errors.append("Original nondeterministic source cannot use the seeded comparison backend: "+emitter_name)
		return null
	var seed: Variant=row.get("capture_seed") if mode=="transient_deterministic" else row.get("random_seed")
	if not (seed is int or seed is float) or not is_finite(float(seed)) or float(seed)!=float(int(seed)) or float(seed)<-2147483648.0 or float(seed)>2147483647.0:
		errors.append("Source emitter seed must be an explicit signed 32-bit integer: "+emitter_name)
		return null
	return int(seed)

static func _read_json(path: String,errors: Array) -> Dictionary:
	if not FileAccess.file_exists(path):
		errors.append("Missing source capture artifact: "+path)
		return {}
	var parsed: Variant=JSON.parse_string(FileAccess.get_file_as_string(path))
	if not parsed is Dictionary:
		errors.append("Invalid JSON capture object: "+path)
		return {}
	return parsed

static func _relative_file(directory: String,relative: String,errors: Array) -> String:
	var normalized: String=relative.replace("\\","/")
	if normalized.is_empty() or normalized.is_absolute_path() or normalized.contains(":") or normalized.split("/").has(".."):
		errors.append("Capture artifact path must stay inside its capture directory: "+relative)
		return ""
	return directory.path_join(normalized)

static func _hash_matches(path: String,expected: String) -> bool:
	return expected.length()==64 and FileAccess.file_exists(path) and FileAccess.get_sha256(path)==expected.to_lower()
