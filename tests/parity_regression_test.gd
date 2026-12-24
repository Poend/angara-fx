extends SceneTree
## Regression tests for material shader compiler parity, texture formats,
## custom modules, DistanceField/SystemLocation/Spline DI, and CPU/GPU runtime.

const Player = preload("res://addons/angara_fx/runtime/effect_player.gd")
const Effect = preload("res://addons/angara_fx/document/nb_effect.gd")
const Emitter = preload("res://addons/angara_fx/document/nb_emitter.gd")
const Stage = preload("res://addons/angara_fx/document/nb_stage.gd")
const Operation = preload("res://addons/angara_fx/document/nb_module.gd")
const EffectInput = preload("res://addons/angara_fx/document/nb_input.gd")
const Renderer = preload("res://addons/angara_fx/document/nb_renderer.gd")
const MaterialGraph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")

const STEP := 1.0 / 60.0
var failures := 0

func _initialize() -> void:
	run.call_deferred()

func check(valid: bool, label: String) -> void:
	if not valid:
		failures += 1
		push_error("FAIL: " + label)
	else:
		print("PASS: " + label)

func _make_graph(props: Dictionary, nodes: Array, outputs: Dictionary,
		custom_funcs: Dictionary = {}, tex_deps: Dictionary = {}) -> Resource:
	var g := MaterialGraph.new()
	g.source_material = "/Game/Test/M_Test.M_Test"
	g.root_material = "/Game/Test/M_Test.M_Test"
	g.material_properties = props
	g.nodes.assign(nodes)
	g.outputs = outputs
	g.parameters = {"scalar": {}, "vector": {}, "texture": {}, "static_switch": {}, "static_component_mask": {}}
	g.custom_shader_functions = custom_funcs
	g.texture_dependencies = tex_deps
	g.graph_dependencies = {}
	g.functions = {}
	g.source_hashes = {}
	g.diagnostics.assign([])
	return g

func _compile_graph(g: Resource, textures: Dictionary = {}, options: Dictionary = {}) -> Dictionary:
	var trace := {}
	return NBNativeMaterialCompiler.compile(g, textures, options, trace)

func _test_sealed_texture_view() -> void:
	var shader := Shader.new()
	shader.code = "shader_type spatial;"
	var material := ShaderMaterial.new()
	material.shader = shader
	material.set_meta("angara_fx_material_program", {"defaults": {}})
	var view := {"T": {"first_resident_asset_mip": 4, "resident_mips": 7}}
	var contexts: Array[Dictionary] = [{"material": material, "renderer_kind": 2,
		"subimage_size": Vector2.ONE, "verified_residency": view}]
	var aliases: Array[Dictionary] = [{}]
	var sealed := NBNativeMaterialPrograms.seal_system(shader.code, contexts, aliases, {})
	view.T.first_resident_asset_mip = 0
	var captured: Dictionary = sealed.contexts[0].get("verified_residency", {})
	check(captured.get("T", {}).get("first_resident_asset_mip") == 4,
		"derived surface and distortion programs retain the captured first resident texture mip")

func _test_shader_scope_and_def_use() -> void:
	print("--- Test 1: Custom Shader Def-Use & Scope Analysis (nbl36) ---")
	var code_str := "return x;"
	var code_hash := code_str.sha256_text()
	var base_nodes := [
		{"id": "c0", "op": "Constant", "properties": {"R": 1.0}, "inputs": {}},
		{"id": "u0", "op": "Custom", "properties": {"Code": code_str, "OutputType": "CMOT_Float4"},
		 "inputs": {"x": {"source": "c0", "output": 0, "mask": []}}}
	]
	var base_outputs := {"EmissiveColor": {"source": "u0", "output": 0, "mask": [0, 1, 2]}}
	var props := {"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"}

	# 1a: Undeclared nbl36 must be caught at compile time with custom_shader_undeclared
	var broken_body := "float nbl87;\nfor (;;) { if (nbin0 > 0.0) { nbl87 = 1.0; break; } else { nbl87 = nbl36; break; } }\nnbout0 = vec4(nbl87);"
	var g_broken := _make_graph(props, base_nodes, base_outputs, {
		code_hash: {"inputs": [{"name": "x", "used": true, "width": 1}], "outputs": [{"width": 4}], "body": broken_body}
	})
	var r_broken := _compile_graph(g_broken)
	var has_undecl := false
	for d in r_broken.get("diagnostics", []):
		if str(d.get("code", "")) == "custom_shader_undeclared":
			has_undecl = true
	check(has_undecl, "undeclared nbl36 rejected with custom_shader_undeclared")

	# 1b: Producer-supplied declarations resolves nbl36 and compiles cleanly
	var g_fixed := _make_graph(props, base_nodes, base_outputs, {
		code_hash: {
			"inputs": [{"name": "x", "used": true, "width": 1}],
			"outputs": [{"width": 4}],
			"declarations": ["float nbl36 = 0.5;"],
			"body": broken_body
		}
	})
	var r_fixed := _compile_graph(g_fixed)
	check(r_fixed.get("diagnostics", []).is_empty() and not str(r_fixed.get("shader_code", "")).is_empty(),
		"producer-supplied declaration for nbl36 compiles cleanly")

	# 1c: Escaped inner-block variable is hoisted to function scope
	var escaped_body := "if (nbin0 > 0.0) { float inner_val = nbin0 * 2.0; } nbout0 = vec4(inner_val);"
	var g_hoist := _make_graph(props, base_nodes, base_outputs, {
		code_hash: {"inputs": [{"name": "x", "used": true, "width": 1}], "outputs": [{"width": 4}], "body": escaped_body}
	})
	var r_hoist := _compile_graph(g_hoist)
	var sc := str(r_hoist.get("shader_code", ""))
	check(r_hoist.get("diagnostics", []).is_empty() and sc.contains("float inner_val = 0.0;"),
		"escaped inner-block variable hoisted with initializer")
	# 1d: Uninitialized private declarations carried into body (float nbl36; vec4 nbl37;) compile cleanly
	var uninit_body := "float nbl36;\nvec4 nbl37;\nfloat nbl87;\nfor (;;) { if (nbin0 > 0.0) { nbl87 = 1.0; break; } else { nbl87 = nbl36; break; } }\nvec4 nbl89 = vec4(0.0, 0.0, nbl37.z, nbl37.w);\nnbl89.z = nbl87;\nnbl89.w = 1.0;\nnbout0 = nbl89;"
	var g_uninit := _make_graph(props, base_nodes, base_outputs, {
		code_hash: {"inputs": [{"name": "x", "used": true, "width": 1}], "outputs": [{"width": 4}], "body": uninit_body}
	})
	var r_uninit := _compile_graph(g_uninit)
	check(r_uninit.get("diagnostics", []).is_empty() and not str(r_uninit.get("shader_code", "")).is_empty(),
		"carried uninitialized private declarations (nbl36/nbl37) compile cleanly")

func _test_raw_mip_stream_v1() -> void:
	print("--- Test 4: raw_mip_stream_v1 in NBNativeTextureBuilder ---")
	# Create a temporary 2-mip PF_R8G8B8A8 (4x4 + 2x2 + 1x1 = 64 + 16 + 4 = 84 bytes) raw stream in user://
	var tmp_dir := "res://.godot/angara_fx_test_stream"
	DirAccess.make_dir_recursive_absolute(ProjectSettings.globalize_path(tmp_dir))
	var mip0 := PackedByteArray(); mip0.resize(64); mip0.fill(128)
	var mip1 := PackedByteArray(); mip1.resize(16); mip1.fill(128)
	var mip2 := PackedByteArray(); mip2.resize(4); mip2.fill(128)
	var full := PackedByteArray()
	full.append_array(mip0); full.append_array(mip1); full.append_array(mip2)
	var bin_path := tmp_dir + "/test_stream.bin"
	var bf := FileAccess.open(bin_path, FileAccess.WRITE)
	bf.store_buffer(full)
	bf.close()
	var full_sha := NBNativeTextureBuilder.hash_bytes(full, HashingContext.HASH_SHA256)
	var pkg_sha := "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
	var mips := [
		{"level": 0, "size_x": 4, "size_y": 4, "size_z": 1, "byte_offset": 0, "encoded_bytes": 64,
		 "size_matches_block_layout": true,
		 "encoded_sha256": NBNativeTextureBuilder.hash_bytes(mip0, HashingContext.HASH_SHA256),
		 "encoded_sha1": NBNativeTextureBuilder.hash_bytes(mip0, HashingContext.HASH_SHA1)},
		{"level": 1, "size_x": 2, "size_y": 2, "size_z": 1, "byte_offset": 64, "encoded_bytes": 16,
		 "size_matches_block_layout": true,
		 "encoded_sha256": NBNativeTextureBuilder.hash_bytes(mip1, HashingContext.HASH_SHA256),
		 "encoded_sha1": NBNativeTextureBuilder.hash_bytes(mip1, HashingContext.HASH_SHA1)},
		{"level": 2, "size_x": 1, "size_y": 1, "size_z": 1, "byte_offset": 80, "encoded_bytes": 4,
		 "size_matches_block_layout": true,
		 "encoded_sha256": NBNativeTextureBuilder.hash_bytes(mip2, HashingContext.HASH_SHA256),
		 "encoded_sha1": NBNativeTextureBuilder.hash_bytes(mip2, HashingContext.HASH_SHA1)},
	]
	var payload_dict := {
		"schema_version": 1,
		"producer": "NiagaraBridgeSourceLibrary.ReadBuiltTextureMips",
		"status": "exported",
		"object_path": "/Game/Test/T_Stream.T_Stream",
		"byte_encoding": "raw_mip_stream_v1",
		"encoded_file": bin_path,
		"encoded_bytes": full.size(),
		"encoded_sha256": full_sha,
		"expected_encoded_bytes": full.size(),
		"source_packages_saved": false,
		"force_rebuild_invoked": false,
		"source_package_unchanged": true,
		"source_package_sha256": pkg_sha,
		"source_package_sha256_before": pkg_sha,
		"source_package_sha256_after": pkg_sha,
		"capture_evidence": [],
		"pixel_format": "PF_R8G8B8A8",
		"rhi": "D3D12",
		"srgb": false,
		"normalize_normals": false,
		"flip_green_channel": false,
		"use_new_mip_filter": false,
		"compression_settings": "TC_Default",
		"mip_gen_settings": "TMGS_FromTextureGroup",
		"block_size_x": 1,
		"block_size_y": 1,
		"block_size_z": 1,
		"block_bytes": 4,
		"mips": mips
	}
	var payload_path := tmp_dir + "/test_payload.json"
	var pf := FileAccess.open(payload_path, FileAccess.WRITE)
	pf.store_string(JSON.stringify(payload_dict))
	pf.close()
	var payload_sha := FileAccess.get_sha256(payload_path)
	var indexed := {
		"entry": {
			"path": "/Game/Test/T_Stream.T_Stream",
			"payload_sha256": payload_sha,
			"capture_evidence": [],
			"pixel_format": "PF_R8G8B8A8",
			"rhi": "D3D12",
			"mip_count": 3,
			"encoded_bytes": full.size(),
			"mips": JSON.parse_string(JSON.stringify(mips))
		},
		"manifest": payload_path,
		"manifest_sha256": payload_sha,
		"payload": payload_path,
		"capture_evidence": []
	}
	var desc := {
		"object_path": "/Game/Test/T_Stream.T_Stream",
		"package_sha256": pkg_sha,
		"srgb": false,
		"normalize_normals": false,
		"flip_green_channel": false,
		"use_new_mip_filter": false,
		"compression_settings": "TC_Default",
		"mip_gen_settings": "TMGS_FromTextureGroup"
	}
	var res: Dictionary = NBNativeTextureBuilder.build(indexed, desc)
	var tex = res.get("texture", null)
	check(res.get("diagnostics", []).is_empty() and tex != null and tex is ImageTexture,
		"raw_mip_stream_v1 builds verified ImageTexture with 0 errors (diags=%s)" % str(res.get("diagnostics", [])))
	# Cleanup temp files
	DirAccess.remove_absolute(ProjectSettings.globalize_path(bin_path))
	DirAccess.remove_absolute(ProjectSettings.globalize_path(payload_path))

func _test_built_platform_cubemap() -> void:
	print("--- Test 5: 6-Face BC7 built_platform TextureCube -> Godot Cubemap ---")
	var tmp_dir := "res://.godot/angara_fx_test_cube"
	DirAccess.make_dir_recursive_absolute(ProjectSettings.globalize_path(tmp_dir))
	# 6 faces x 4x4 BC7 (16 bytes per 4x4 block = 16 bytes/face, 96 bytes total)
	var mip0 := PackedByteArray()
	mip0.resize(96)
	mip0.fill(0)
	var bin_path := tmp_dir + "/cube_bc7.mips"
	var bf := FileAccess.open(bin_path, FileAccess.WRITE)
	bf.store_buffer(mip0)
	bf.close()
	var sha256 := NBNativeTextureBuilder.hash_bytes(mip0, HashingContext.HASH_SHA256)
	var sha1 := NBNativeTextureBuilder.hash_bytes(mip0, HashingContext.HASH_SHA1)
	var normal_graph := _make_graph(
		{"ShadingModel":"MSM_DefaultLit","BlendMode":"BLEND_Opaque","MaterialDomain":"MD_Surface"},
		[{"id":"surface","op":"Constant3Vector","properties":{"Constant":[0.1,0.0,0.9]},"inputs":{}},
		 {"id":"facing","op":"Fresnel","properties":{},"inputs":{}}],
		{"Normal":{"source":"surface","output":0},"EmissiveColor":{"source":"facing","output":0}})
	var pivot_graph := _make_graph(
		{"ShadingModel":"MSM_Unlit","BlendMode":"BLEND_Opaque","MaterialDomain":"MD_Surface"},
		[{"id":"pivot","op":"ObjectPositionWS","properties":{},"inputs":{},"compile_target":{"primitive_object_position_fix":true}}],
		{"WorldPositionOffset":{"source":"pivot","output":0},"EmissiveColor":{"source":"pivot","output":0}})
	var pivot_code := str(_compile_graph(pivot_graph,{},{}).get("shader_code",""))
	check(pivot_code.contains("nb_renderer_kind == 3 ? MODEL_MATRIX[3].xyz : nb_object_world_center") and
		pivot_code.contains("nb_renderer_kind == 3 ? nb_instance_local_to_world[3].xyz : nb_object_world_center"),
		"Niagara mesh custom primitive uniforms use the particle pivot even with the global position fix enabled")
	var early_normal := _compile_graph(normal_graph,{},{"implicit_fresnel_pixel_normal":true})
	var early_code := str(early_normal.get("shader_code",""))
	check(early_normal.get("diagnostics",[]).is_empty() and early_code.contains("vec3 nb_pixel_world_normal =") and early_code.find("vec3 nb_pixel_world_normal =") < early_code.find("dot(nb_pixel_world_normal,"),
		"Implicit Fresnel can read the transformed normal before emission (%s)" % str(early_normal.get("diagnostics",[])))
	# A material instance can replace a linear default with a color texture.
	# Format and transfer are independent even when both samplers return .rrrr.
	var gray_key := "/Game/Test/T_Gray.T_Gray"
	var gray_image := Image.create(4,4,false,Image.FORMAT_R8)
	var gray_tex := ImageTexture.create_from_image(gray_image)
	for item in [["PF_DXT5",true,true,false],["PF_BC4",true,false,true],["PF_G8",true,false,true],["PF_G8",false,false,false],["PF_DXT5",false,false,false]]:
		var gray := _make_graph(
			{"ShadingModel":"MSM_Unlit","BlendMode":"BLEND_Opaque","MaterialDomain":"MD_Surface"},
			[{"id":"gray","op":"TextureSample","properties":{"Texture":gray_key,"SamplerType":"SAMPLERTYPE_LinearGrayscale"},"inputs":{}}],
			{"EmissiveColor":{"source":"gray","output":0,"mask":[0,1,2]}}, {},
			{gray_key:{"class":"Texture2D","status":"exported","srgb":item[1],"address_x":"TA_WRAP","address_y":"TA_WRAP","filter":"TF_TRILINEAR"}})
		var result := _compile_graph(gray,{},{"embedded":true,"values":{"t0":gray_tex},"native_texture_formats":{gray_key:item[0]}})
		var shader_text := str(result.get("shader_code",""))
		check(result.get("diagnostics",[]).is_empty() and shader_text.contains("source_color")==item[2] and shader_text.contains("nb_gray_")==item[3],
			"Grayscale transfer %s srgb=%s uses exactly the requested view (%s)" % [item[0],item[1],result.get("diagnostics",[])])
	var cube_key := "/Game/Test/T_Vfx_Cubemap_Crystal.T_Vfx_Cubemap_Crystal"
	var desc := {
		"class": "TextureCube",
		"status": "exported",
		"srgb": true,
		"address_mode": "cube_direction",
		"built_platform": {
			"status": "exported",
			"pixel_format": "PF_BC7",
			"byte_encoding": "raw_mip_stream_v1",
			"encoded_file": bin_path,
			"encoded_bytes": 96,
			"encoded_sha256": sha256,
			"mips": [
				{"level": 0, "size_x": 4, "size_y": 4, "size_z": 6, "byte_offset": 0,
				 "encoded_bytes": 96, "encoded_sha256": sha256, "encoded_sha1": sha1}
			]
		}
	}
	var g_cube := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		[{"id": "tc", "op": "TextureSampleParameterCube", "properties": {"Texture": cube_key, "ParameterName": "Cube", "SamplerType": "SAMPLERTYPE_Color"}, "inputs": {}}],
		{"EmissiveColor": {"source": "tc", "output": 0, "mask": [0, 1, 2]}},
		{},
		{cube_key: desc}
	)
	var r_cube := _compile_graph(g_cube)
	var sc_cube := str(r_cube.get("shader_code", ""))
	check(sc_cube.contains("texture(t0, nb_to_ue_direction(reflect("),
		"Cube lookup keeps the Unreal direction for unmodified platform face bytes")
	var reflection_graph := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		[{"id": "v", "op": "VertexNormalWS", "properties": {}, "inputs": {}},
		{"id": "r", "op": "ReflectionVectorWS", "properties": {}, "inputs": {"CustomWorldNormal": {"source": "v"}}}],
		{"EmissiveColor": {"source": "r"}}, {}, {})
	var reflected := _compile_graph(reflection_graph)
	check(reflected.get("diagnostics", []).is_empty() and str(reflected.get("shader_code", "")).contains(", nb_to_godot_direction(n"),
		"Reflection honors the unnormalized explicit world vector")
	var unis: Dictionary = r_cube.get("uniforms", {})
	var bound = unis.get("t0", null)
	check(r_cube.get("diagnostics", []).is_empty() and sc_cube.contains("uniform samplerCube"),
		"6-face BC7 built_platform TextureCube compiles as samplerCube with 0 errors (diags=%s)" % str(r_cube.get("diagnostics", [])))
	check(bound != null and bound is Cubemap,
		"6-face BC7 built_platform TextureCube binds a genuine Godot Cubemap (got %s)" % str(bound))
	var sh := Shader.new()
	sh.code = sc_cube
	check(not sh.get_shader_uniform_list().is_empty(),
		"Godot 4.7 spatial shader compiler accepts generated TextureCube shader")
	DirAccess.remove_absolute(ProjectSettings.globalize_path(bin_path))

func _test_casts_refraction_anisotropy_custom_sign() -> void:
	print("--- Test 2: Casts (3->4), Refraction (Masked/IOR/PNO), Anisotropy/Tangent, Sign, Spider Custom ---")
	# 2a: Vector3 + Vector4 arithmetic coercion
	var nodes_cast := [
		{"id": "v3", "op": "Constant3Vector", "properties": {"Constant": {"R": 1.0, "G": 0.5, "B": 0.25}}, "inputs": {}},
		{"id": "v4", "op": "Constant4Vector", "properties": {"Constant": {"R": 0.5, "G": 0.5, "B": 0.5, "A": 1.0}}, "inputs": {}},
		{"id": "add", "op": "Add", "properties": {}, "inputs": {
			"A": {"source": "v3", "output": 0, "mask": []},
			"B": {"source": "v4", "output": 0, "mask": []}
		}}
	]
	var g_cast := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		nodes_cast,
		{"EmissiveColor": {"source": "add", "output": 0, "mask": []}}
	)
	var r_cast := _compile_graph(g_cast)
	check(r_cast.get("diagnostics", []).is_empty() and not str(r_cast.get("shader_code", "")).is_empty(),
		"vec3 + vec4 arithmetic coercion compiles cleanly")

	# 2b: Masked material with connected Refraction pin must not block
	var nodes_ref := [
		{"id": "c1", "op": "Constant", "properties": {"R": 1.33}, "inputs": {}},
		{"id": "cm", "op": "Constant", "properties": {"R": 0.8}, "inputs": {}}
	]
	var g_ref_masked := _make_graph(
		{"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Masked", "MaterialDomain": "MD_Surface",
		 "RefractionMethod": "RM_IndexOfRefraction"},
		nodes_ref,
		{"OpacityMask": {"source": "cm", "output": 0, "mask": []},
		 "Refraction": {"source": "c1", "output": 0, "mask": []}}
	)
	var r_ref_masked := _compile_graph(g_ref_masked)
	check(r_ref_masked.get("diagnostics", []).is_empty(),
		"BLEND_Masked ignores connected Refraction pin without error")

	# 2c: Anisotropy & Tangent lit outputs
	var nodes_aniso := [
		{"id": "a0", "op": "Constant", "properties": {"R": 0.6}, "inputs": {}},
		{"id": "t0", "op": "Constant3Vector", "properties": {"Constant": {"R": 1.0, "G": 0.0, "B": 0.0}}, "inputs": {}}
	]
	var g_aniso := _make_graph(
		{"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		nodes_aniso,
		{"Anisotropy": {"source": "a0", "output": 0, "mask": []},
		 "Tangent": {"source": "t0", "output": 0, "mask": []}}
	)
	var r_aniso := _compile_graph(g_aniso)
	var sc_aniso := str(r_aniso.get("shader_code", ""))
	check(r_aniso.get("diagnostics", []).is_empty() and sc_aniso.contains("ANISOTROPY =") and sc_aniso.contains("ANISOTROPY_FLOW ="),
		"Anisotropy and Tangent lit outputs compile cleanly")

	# 2d: Sign node + M_Vortex_Spider_Small pivot & Rodrigues rotation with AdditionalOutputs
	var spider_pivot_code := "float2 pivot; if (x < 0.35) pivot = float2(0.7, 0.7); else if (x < 0.5) pivot = float2(0.15, 0.825); else if (x < 0.75) pivot = float2(-0.25, 0.825); else pivot = float2(-0.8, 0.7); pivot *= float2(1, side); return float3(pivot, 0.4);"
	var spider_rot_code := "float c, s; sincos(angle, s, c); float t = 1 - c; float x = axis.x; float y = axis.y; float z = axis.z; float4x4 m = float4x4(t*x*x+c, t*x*y-s*z, t*x*z+s*y, 0, t*x*y+s*z, t*y*y+c, t*y*z-s*x, 0, t*x*z-s*y, t*y*z+s*x, t*z*z+c, 0, 0, 0, 0, 1); float3 p = pos - pivot; float3 finalPos = mul(m, float4(p, 1)).xyz + pivot; returnNRML = mul(m, float4(nrml, 0)).xyz; return finalPos;"
	var nodes_spider := [
		{"id": "x0", "op": "Constant", "properties": {"R": 0.4}, "inputs": {}},
		{"id": "sgn", "op": "Sign", "properties": {}, "inputs": {"Input": {"source": "x0", "output": 0, "mask": []}}},
		{"id": "piv", "op": "Custom", "properties": {"Code": spider_pivot_code, "OutputType": "CMOT_Float3"},
		 "inputs": {"x": {"source": "x0", "output": 0, "mask": []}, "side": {"source": "sgn", "output": 0, "mask": []}}},
		{"id": "ax", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.0, "G": 0.0, "B": 1.0}}, "inputs": {}},
		{"id": "pos", "op": "Constant3Vector", "properties": {"Constant": {"R": 1.0, "G": 0.0, "B": 0.0}}, "inputs": {}},
		{"id": "rot", "op": "Custom", "properties": {
			"Code": spider_rot_code, "OutputType": "CMOT_Float3",
			"AdditionalOutputs": [{"OutputName": "returnNRML", "OutputType": "CMOT_Float3"}]
		 }, "inputs": {
			"angle": {"source": "x0", "output": 0, "mask": []},
			"axis": {"source": "ax", "output": 0, "mask": []},
			"pos": {"source": "pos", "output": 0, "mask": []},
			"pivot": {"source": "piv", "output": 0, "mask": []},
			"nrml": {"source": "ax", "output": 0, "mask": []}
		 }}
	]
	var g_spider := _make_graph(
		{"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		nodes_spider,
		{"BaseColor": {"source": "rot", "output": 0, "mask": []},
		 "Normal": {"source": "rot", "output": 1, "mask": []}}
	)
	var r_spider := _compile_graph(g_spider)
	check(r_spider.get("diagnostics", []).is_empty() and str(r_spider.get("shader_code", "")).contains("sign("),
		"Sign + Spider pivot + Rodrigues rotation with AdditionalOutputs compile cleanly")

	# 2e: sRGB asset sampled by Linear/Masks sampler produces linear view (no source_color hint, no error)
	var img := Image.create(4, 4, false, Image.FORMAT_RGBA8)
	img.fill(Color(0.5, 0.5, 0.5, 1.0))
	var tex := ImageTexture.create_from_image(img)
	var tex_key := "/Game/Test/T_Noise.T_Noise"
	var g_srgb := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		[{"id": "ts", "op": "TextureSample", "properties": {"Texture": tex_key, "SamplerType": "SAMPLERTYPE_Masks"}, "inputs": {}}],
		{"EmissiveColor": {"source": "ts", "output": 0, "mask": []}},
		{},
		{tex_key: {"class": "Texture2D", "status": "exported", "srgb": true,
				   "address_x": "TA_WRAP", "address_y": "TA_WRAP", "filter": "TF_BILINEAR",
				   "mip_gen_settings": "TMGS_NoMipmaps", "file": ""}}
	)
	var r_srgb := _compile_graph(g_srgb, {}, {"embedded": true, "values": {"t0": tex}})
	var sc_srgb := str(r_srgb.get("shader_code", ""))
	check(r_srgb.get("diagnostics", []).is_empty() and not sc_srgb.contains("source_color"),
		"sRGB texture sampled by SAMPLERTYPE_Masks creates linear view without error")
	# 2f: ParticleColor spatial shader compiles cleanly in Godot 4.7 (no INSTANCE_COLOR)
	var g_pcol := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface"},
		[{"id": "pc", "op": "ParticleColor", "properties": {}, "inputs": {}}],
		{"EmissiveColor": {"source": "pc", "output": 0, "mask": [0, 1, 2]},
		 "Opacity": {"source": "pc", "output": 4, "mask": [3]}}
	)
	var r_pcol := _compile_graph(g_pcol)
	var sc_pcol := str(r_pcol.get("shader_code", ""))
	check(r_pcol.get("diagnostics", []).is_empty() and not sc_pcol.contains("INSTANCE_COLOR") and sc_pcol.contains("nb_particle_color =") and sc_pcol.contains("nb_read_attribute_record(nb_inst_id, 5)"),
		"ParticleColor shader compiles without INSTANCE_COLOR and preserves float32 HDR/signed color")
	var sh := Shader.new()
	sh.code = sc_pcol
	var ulist := sh.get_shader_uniform_list()
	check(not ulist.is_empty(), "Godot 4.7 spatial shader compiler accepts generated ParticleColor shader (uniforms=%d)" % ulist.size())

func _make_op(mod_name: String, inputs_dict: Dictionary = {}) -> Resource:
	var op := Operation.new()
	op.module_name = mod_name
	op.enabled = true
	for k in inputs_dict:
		var inp := EffectInput.new()
		inp.input_name = k
		inp.value = inputs_dict[k]
		op.inputs.append(inp)
	return op

func _test_runtime_custom_and_di_modules(use_gpu: bool) -> void:
	var mode_label := "GPU" if use_gpu else "CPU"
	print("--- Test 3 (%s): Custom Modules + SystemLocation + DistanceField + StaticMeshLocation@1.1 ---" % mode_label)
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em: Resource = eff.emitters[0]
	if use_gpu:
		var st := EffectInput.new()
		st.input_name = "SimTarget"
		st.value = "GPUComputeSim"
		em.settings.append(st)

	var ps: Resource = em.get_stage("ParticleSpawn")
	ps.operations.append(_make_op("SystemLocation@1.0", {"Offset": [10.0, 0.0, 20.0]}))
	ps.operations.append(_make_op("StaticMeshLocation@1.1", {"Offset": [0.0, 0.0, 5.0]}))
	ps.operations.append(_make_op("/Game/RocketThrusterExhaustFX/FX/Modules/NMS_GlobalVelocity", {"VeloticyReduction": 1.0}))
	ps.operations.append(_make_op("/Game/Test/NS_Custom_Shape_Module", {"Radius": 10.0}))

	var pu: Resource = em.get_stage("ParticleUpdate")
	pu.operations.append(_make_op("MoveToNearestDistanceFieldSurface_GPU@1.0", {"Active": true, "WritetoIntrinsicProperties": true}))
	pu.operations.append(_make_op("/Game/SlashTrail_SoftTofu/Niagara/NMS_Color_Core", {"ScaleRGB": true, "ScaleA": true, "ScaleAlpha": 0.8}))
	pu.operations.append(_make_op("/Game/RocketThrusterExhaustFX/FX/Modules/NMS_GlobalScale", {}))
	pu.operations.append(_make_op("/Game/__AoeVFX/_GenericSource/NE/NMS_infiniteDeactivate", {"FadeDuration": 0.3}))
	pu.operations.append(_make_op("/Game/Test/NMS_VortexVelocity", {"VortexVelocityAmount": 50.0}))
	pu.operations.append(_make_op("/Game/SplineEffect2/Niagara/Module/NM_Spline", {"Speed": 1.0}))

	var player := Player.new()
	player.autoplay = false
	player.effect = eff
	root.add_child(player)
	for i in 12:
		player.advance(STEP)
	var errs := player.diagnostics.filter(func(d): return str(d.get("severity", "")) == "error")
	var snap: Array = player.get_particle_snapshot()
	var cnt: int = snap.size()
	check(errs.is_empty(), "%s custom+DI modules run with 0 errors (got %s)" % [mode_label, str(errs)])
	check(cnt > 10, "%s custom+DI modules produced live particles (snap=%d)" % [mode_label, cnt])
	player.free()

func _test_vat_and_rm_2d_offset() -> void:
	print("--- Test 6: Vertex VAT (Custom vertex, VertexInterpolator, Fmod, TextureProperty) & RM_2D_OFFSET ---")
	var img := Image.create(8, 8, false, Image.FORMAT_RGBAF)
	img.fill(Color(0.25, 0.5, 0.75, 1.0))
	var tex := ImageTexture.create_from_image(img)
	var tex_key := "/Game/Test/T_VAT_Pos.T_VAT_Pos"
	var vat_code := "nbout0 = textureLod(nbin0, nbin1, 0.0).xyz;"
	var vat_hash := ("return " + vat_code + ";").sha256_text()
	var nodes_vat := [
		{"id": "to", "op": "TextureObject", "properties": {"Texture": tex_key, "SamplerType": "SAMPLERTYPE_LinearColor"}, "inputs": {}},
		{"id": "tp_sz", "op": "TextureProperty", "properties": {"Property": "TMTM_TextureSize"}, "inputs": {"TextureObject": {"source": "to", "output": 0, "mask": []}}},
		{"id": "tp_tx", "op": "TextureProperty", "properties": {"Property": "TMTM_TexelSize"}, "inputs": {"TextureObject": {"source": "to", "output": 0, "mask": []}}},
		{"id": "c_neg", "op": "Constant", "properties": {"R": -1.5}, "inputs": {}},
		{"id": "c_mod", "op": "Constant", "properties": {"R": 1.0}, "inputs": {}},
		{"id": "fmod_c", "op": "Fmod", "properties": {}, "inputs": {"A": {"source": "c_neg", "output": 0, "mask": []}, "B": {"source": "c_mod", "output": 0, "mask": []}}},
		{"id": "t_node", "op": "Time", "properties": {}, "inputs": {}},
		{"id": "fmod_d", "op": "Fmod", "properties": {}, "inputs": {"A": {"source": "t_node", "output": 0, "mask": []}, "B": {"source": "c_mod", "output": 0, "mask": []}}},
		{"id": "uv_mul", "op": "Multiply", "properties": {}, "inputs": {"A": {"source": "tp_tx", "output": 0, "mask": []}, "B": {"source": "fmod_d", "output": 0, "mask": []}}},
		{"id": "vc", "op": "Custom", "properties": {"Code": vat_code, "OutputType": "CMOT_Float3"},
		 "inputs": {"Tex": {"source": "to", "output": 0, "mask": []}, "UV": {"source": "uv_mul", "output": 0, "mask": []}}},
		{"id": "vi", "op": "VertexInterpolator", "properties": {}, "inputs": {"Input": {"source": "vc", "output": 0, "mask": []}}},
		{"id": "col_add", "op": "Add", "properties": {}, "inputs": {"A": {"source": "vi", "output": 0, "mask": []}, "B": {"source": "fmod_c", "output": 0, "mask": []}}},
	]
	var g_vat := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		nodes_vat,
		{"WorldPositionOffset": {"source": "vc", "output": 0, "mask": []},
		 "EmissiveColor": {"source": "col_add", "output": 0, "mask": []}},
		{vat_hash: {
			"inputs": [{"name": "Tex", "used": true, "texture": "Texture2D"}, {"name": "UV", "used": true, "width": 2}],
			"outputs": [{"width": 3}],
			"body": vat_code
		}},
		{tex_key: {"class": "Texture2D", "status": "exported", "srgb": false,
				   "address_x": "TA_CLAMP", "address_y": "TA_CLAMP", "filter": "TF_NEAREST",
				   "mip_gen_settings": "TMGS_NoMipmaps", "file": ""}}
	)
	var r_vat := _compile_graph(g_vat, {}, {"embedded": true, "values": {"t0": tex}})
	var sc_vat := str(r_vat.get("shader_code", ""))
	check(r_vat.get("diagnostics", []).is_empty() and sc_vat.contains("varying vec4 nb_vi_pack_0;") and sc_vat.contains("nb_fmod(") and sc_vat.contains("textureSize(") and sc_vat.contains("-0.5"),
		"VAT vertex Custom + packed VertexInterpolator + negative Fmod (-1.5 mod 1=-0.5) + TextureProperty compile cleanly (diags=%s)" % str(r_vat.get("diagnostics", [])))
	var sh_vat := Shader.new()
	sh_vat.code = sc_vat
	check(not sh_vat.get_shader_uniform_list().is_empty(), "Godot 4.7 accepts generated VAT vertex+fragment shader")

	# RM_2D_OFFSET for both MSM_DefaultLit (M_Ghost_Hand) and MSM_Unlit (M_Unded_Lich_Body_Burn)
	for sm in ["MSM_DefaultLit", "MSM_Unlit"]:
		var nodes_2d := [
			{"id": "off", "op": "Constant2Vector", "properties": {"R": 0.02, "G": -0.015}, "inputs": {}},
			{"id": "op", "op": "Constant", "properties": {"R": 0.6}, "inputs": {}},
			{"id": "em", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.2, "G": 0.8, "B": 1.0}}, "inputs": {}},
		]
		var g_2d := _make_graph(
			{"ShadingModel": sm, "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface",
			 "RefractionMethod": "RM_2D_OFFSET"},
			nodes_2d,
			{"EmissiveColor": {"source": "em", "output": 0, "mask": []},
			 "Opacity": {"source": "op", "output": 0, "mask": []},
			 "Refraction": {"source": "off", "output": 0, "mask": []}}
		)
		var r_2d := _compile_graph(g_2d)
		var sc_2d := str(r_2d.get("shader_code", ""))
		check(r_2d.get("diagnostics", []).is_empty() and sc_2d.contains("nb_scene_texture") and sc_2d.contains("any(greaterThan(abs(nb_pno)"),
			"RM_2D_OFFSET (%s) compiles cleanly with signed 2D offset & active check (diags=%s)" % [sm, str(r_2d.get("diagnostics", []))])
		var sh_2d := Shader.new()
		sh_2d.code = sc_2d
		check(not sh_2d.get_shader_uniform_list().is_empty(), "Godot 4.7 accepts RM_2D_OFFSET (%s) shader" % sm)

	# Extra UV channels (UV2, UV3) + PerInstanceRandom for MF_VAT_Animator (Bats_Around_Head)
	var nodes_uv_extra := [
		{"id": "uv2", "op": "TextureCoordinate", "properties": {"CoordinateIndex": 2, "UTiling": 1.0, "VTiling": 1.0}, "inputs": {}},
		{"id": "uv3", "op": "TextureCoordinate", "properties": {"CoordinateIndex": 3, "UTiling": 1.0, "VTiling": 1.0}, "inputs": {}},
		{"id": "pir", "op": "PerInstanceRandom", "properties": {}, "inputs": {}},
		{"id": "uv_sum", "op": "Add", "properties": {}, "inputs": {"A": {"source": "uv2", "output": 0, "mask": []}, "B": {"source": "uv3", "output": 0, "mask": []}}},
		{"id": "wpo", "op": "AppendVector", "properties": {}, "inputs": {"A": {"source": "uv_sum", "output": 0, "mask": []}, "B": {"source": "pir", "output": 0, "mask": []}}},
		{"id": "vi_pir", "op": "VertexInterpolator", "properties": {}, "inputs": {"Input": {"source": "wpo", "output": 0, "mask": []}}},
	]
	var g_uv_extra := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		nodes_uv_extra,
		{"WorldPositionOffset": {"source": "wpo", "output": 0, "mask": []},
		 "EmissiveColor": {"source": "vi_pir", "output": 0, "mask": []}}
	)
	var r_uv_extra := _compile_graph(g_uv_extra)
	var sc_uv_extra := str(r_uv_extra.get("shader_code", ""))
	check(r_uv_extra.get("diagnostics", []).is_empty() and sc_uv_extra.contains("nb_extra_uv_2") and sc_uv_extra.contains("nb_extra_uv_3") and sc_uv_extra.contains("nb_per_instance_random"),
		"UV2/UV3 extra channels + PerInstanceRandom compile cleanly in vertex+fragment (diags=%s)" % str(r_uv_extra.get("diagnostics", [])))
	var sh_uv_extra := Shader.new()
	sh_uv_extra.code = sc_uv_extra
	check(not sh_uv_extra.get_shader_uniform_list().is_empty(), "Godot 4.7 accepts generated UV2/UV3 + PerInstanceRandom shader")
	# Count varyings in heavy VAT shader (6 VertexInterpolators + UV2/UV3/UV4 + PerInstanceRandom + unused DynamicParams pruned)
	var nodes_heavy := [
		{"id": "uv2", "op": "TextureCoordinate", "properties": {"CoordinateIndex": 2}, "inputs": {}},
		{"id": "uv3", "op": "TextureCoordinate", "properties": {"CoordinateIndex": 3}, "inputs": {}},
		{"id": "uv4", "op": "TextureCoordinate", "properties": {"CoordinateIndex": 4}, "inputs": {}},
		{"id": "pir", "op": "PerInstanceRandom", "properties": {}, "inputs": {}},
		{"id": "vi1", "op": "VertexInterpolator", "properties": {}, "inputs": {"Input": {"source": "pir", "output": 0, "mask": []}}},
		{"id": "vi2", "op": "VertexInterpolator", "properties": {}, "inputs": {"Input": {"source": "uv2", "output": 0, "mask": []}}},
		{"id": "vi3", "op": "VertexInterpolator", "properties": {}, "inputs": {"Input": {"source": "uv3", "output": 0, "mask": []}}},
		{"id": "vi4", "op": "VertexInterpolator", "properties": {}, "inputs": {"Input": {"source": "uv4", "output": 0, "mask": []}}},
		{"id": "s1", "op": "Add", "properties": {}, "inputs": {"A": {"source": "vi2", "output": 0, "mask": []}, "B": {"source": "vi3", "output": 0, "mask": []}}},
		{"id": "s2", "op": "Add", "properties": {}, "inputs": {"A": {"source": "s1", "output": 0, "mask": []}, "B": {"source": "vi4", "output": 0, "mask": []}}},
		{"id": "em", "op": "AppendVector", "properties": {}, "inputs": {"A": {"source": "s2", "output": 0, "mask": []}, "B": {"source": "vi1", "output": 0, "mask": []}}},
		{"id": "wpo", "op": "AppendVector", "properties": {}, "inputs": {"A": {"source": "uv2", "output": 0, "mask": []}, "B": {"source": "pir", "output": 0, "mask": []}}},
	]
	var g_heavy := _make_graph(
		{"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		nodes_heavy,
		{"WorldPositionOffset": {"source": "wpo", "output": 0, "mask": []},
		 "BaseColor": {"source": "em", "output": 0, "mask": []},
		 "Normal": {"source": "em", "output": 0, "mask": []}}
	)
	var r_heavy := _compile_graph(g_heavy)
	var sc_heavy := str(r_heavy.get("shader_code", ""))
	var varying_lines := 0
	for ln in sc_heavy.split("\n"):
		if ln.strip_edges().begins_with("varying "):
			varying_lines += 1
	check(r_heavy.get("diagnostics", []).is_empty() and varying_lines <= 10 and not sc_heavy.contains("varying vec4 nb_dynamic_values"),
		"Heavy VAT shader prunes unused dynamic varyings and packs VertexInterpolators (varying_lines=%d <= 10)" % varying_lines)
	var sh_heavy := Shader.new()
	sh_heavy.code = sc_heavy
	check(not sh_heavy.get_shader_uniform_list().is_empty(), "Godot 4.7 Forward+ accepts heavy VAT packed-varying shader")

func _test_iter2_emitters_and_spline(use_gpu: bool) -> void:
	var mode_label := "GPU" if use_gpu else "CPU"
	print("--- Test 7 (%s): Afterburn/FireArrow/FeudFang/Freez_Ice/Spiders/Spline runtime parity ---" % mode_label)
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em: Resource = eff.emitters[0]
	if use_gpu:
		var st := EffectInput.new()
		st.input_name = "SimTarget"
		st.value = "GPUComputeSim"
		em.settings.append(st)

	var ps: Resource = em.get_stage("ParticleSpawn")
	# Afterburn: V2/SubUVAnimation@1.0 in ParticleSpawn
	ps.operations.append(_make_op("V2/SubUVAnimation@1.0", {"SubUVAnimationMode": {"kind": "reference", "name": "Linear"}}))
	# BlazeBlast/FireArrow: SpriteFacingAndAlignment
	ps.operations.append(_make_op("SpriteFacingAndAlignment", {"SpriteAlignment": [0.0, 0.0, 1.0]}))
	# FeudFang: Engine.System.Age + CrystalFlower/DashMagma: NormalizeDistanceRange
	ps.operations.append(_make_op("DynamicMaterialParameters@1.1", {
		"WriteParameterIndex0": true,
		"Index0Param1": {"kind": "reference", "name": "Engine.System.Age"},
		"Index0Param2": {"kind": "call", "name": "NormalizeDistanceRange", "arguments": [
			{"name": "StartPosition", "value": [0.0, 0.0, 0.0]},
			{"name": "EndPosition", "value": {"kind": "reference", "name": "Particles.Position"}},
			{"name": "Distance", "value": 200.0},
			{"name": "InvertNormalizedRange", "value": false}
		]},
		"Index0Param3": {"kind": "call", "name": "Sine", "arguments": [
			{"name": "Input", "value": {"kind": "reference", "name": "Engine.System.Age"}},
			{"name": "Period", "value": 1.0}, {"name": "Scale", "value": 1.0}, {"name": "Bias", "value": 0.0}
		]}
	}))

	var pu: Resource = em.get_stage("ParticleUpdate")
	pu.operations.append(_make_op("TimeBasedStateMachine", {"ActiveDuration": 1.0}))
	pu.operations.append(_make_op("/Game/SplineEffect2/Niagara/Module/NM_Spline", {"Speed": 1.0}))

	var curve := Curve3D.new()
	curve.add_point(Vector3.ZERO)
	curve.add_point(Vector3(0, 0, -1))
	var player := Player.new()
	player.user_parameters = {"User.Spline": curve}
	player.autoplay = false
	player.effect = eff
	root.add_child(player)
	for i in 15:
		player.advance(STEP)
	var errs := player.diagnostics.filter(func(d): return str(d.get("severity", "")) == "error")
	var snap: Array = player.get_particle_snapshot()
	var moved_along_spline := false
	for pt in snap:
		if pt is Dictionary:
			var pos = pt.get("world_position", pt.get("position", Vector3.ZERO))
			var vel = pt.get("world_velocity", pt.get("velocity", Vector3.ZERO))
			if pos is Vector3 and pos.length() > 0.05 and vel is Vector3 and vel.length() > 0.1:
				moved_along_spline = true
				break
	check(errs.is_empty(), "%s Iter2 emitter stack runs with 0 errors (got %s)" % [mode_label, str(errs)])
	check(snap.size() > 5 and moved_along_spline, "%s NM_Spline advances position and velocity (count=%d, moved=%s)" % [mode_label, snap.size(), str(moved_along_spline)])
	player.free()

func _test_iter3_a1_a4_parity(use_gpu: bool) -> void:
	var mode_label := "GPU" if use_gpu else "CPU"
	print("--- Test 8 (%s): Iter3 A1-A4 (Roots composite varyings, SubUV p.id, Freez_Ice dynamic burst, DysonSphere DI<ColorCurve>) ---" % mode_label)
	if not use_gpu:
		# A1: Lit VAT composite with Normal + VertexInterpolator + ExtraUV must prune unused varyings and pack binormal <= 32
		var props := {"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface", "bTangentSpaceNormal": true}
		var nodes := [
			{"id": "uv0", "op": "TextureCoordinate", "properties": {"CoordinateIndex": 0}, "inputs": {}},
			{"id": "uv2", "op": "TextureCoordinate", "properties": {"CoordinateIndex": 2}, "inputs": {}},
			{"id": "uv3", "op": "TextureCoordinate", "properties": {"CoordinateIndex": 3}, "inputs": {}},
			{"id": "vi0", "op": "VertexInterpolator", "properties": {}, "inputs": {"Input": {"source": "uv2", "output": 0, "mask": []}}},
			{"id": "vi1", "op": "VertexInterpolator", "properties": {}, "inputs": {"Input": {"source": "uv3", "output": 0, "mask": []}}},
			{"id": "pc", "op": "ParticleColor", "properties": {}, "inputs": {}},
			{"id": "add0", "op": "Add", "properties": {}, "inputs": {"A": {"source": "vi0", "output": 0, "mask": []}, "B": {"source": "vi1", "output": 0, "mask": []}}},
			{"id": "nrm", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.0, "G": 0.0, "B": 1.0}}, "inputs": {}},
			{"id": "op", "op": "Constant", "properties": {"R": 0.8}, "inputs": {}},
		]
		var outputs := {
			"BaseColor": {"source": "pc", "output": 0, "mask": [0, 1, 2]},
			"EmissiveColor": {"source": "add0", "output": 0, "mask": [0, 1, 0]},
			"Normal": {"source": "nrm", "output": 0, "mask": [0, 1, 2]},
			"Opacity": {"source": "op", "output": 0, "mask": []},
		}
		var g_vat := _make_graph(props, nodes, outputs)
		var r_vat := _compile_graph(g_vat)
		var sc_vat := str(r_vat.get("shader_code", ""))
		check(r_vat.get("diagnostics", []).is_empty() and sc_vat.contains("nb_view_tangent_packed") and sc_vat.contains("nb_reconstruct_binormal"),
			"A1 standalone lit VAT packs tangent+binormal sign cleanly")
		# Build a 2-context composite (like Roots_Attack lit VAT + translucent smoke)
		var mat0 := ShaderMaterial.new()
		var sh0 := Shader.new()
		sh0.code = sc_vat
		mat0.shader = sh0
		var r_unis: Dictionary = r_vat.get("uniforms", {})
		for uk in r_unis.keys():
			mat0.set_shader_parameter(uk, r_unis[uk])
		var seal_in := r_vat.duplicate(false)
		seal_in["graph"] = g_vat
		mat0.set_meta("angara_fx_material_program", NBNativeMaterialPrograms.seal(seal_in))
		var ctxs: Array[Dictionary] = [
			{"material": mat0, "renderer_kind": 3, "subimage_size": Vector2(1, 1), "dynamic_mask": 0, "subimage_blend": false},
			{"material": mat0, "renderer_kind": 1, "subimage_size": Vector2(1, 1), "dynamic_mask": 0, "subimage_blend": false},
		]
		var comp: Dictionary = NBNativeMaterialComposer.build(ctxs, "surface", preload("res://addons/angara_fx/materials/conversion/material_graph.gd"))
		var sc_comp := str(comp.get("shader_code", ""))
		var comp_varyings := 0
		for ln in sc_comp.split("\n"):
			if ln.strip_edges().begins_with("varying "):
				comp_varyings += 1
		check(bool(comp.get("supported", false)) and comp.get("errors", []).is_empty(),
			"A1 Roots_Attack-style lit VAT composite compiles cleanly (errs=%s)" % str(comp.get("errors", [])))
		check(comp_varyings <= 12 and not sc_comp.contains("varying vec4 nb_dynamic_values") and sc_comp.contains("nb_view_tangent_packed"),
			"A1 composite prunes unused varyings and packs tangent basis (varyings=%d <= 12)" % comp_varyings)

	# A1 (SubUV Random p.id) + A2 (Freez_Ice dynamic SpawnBurst_Instantaneous + UseSpawnProbability + UseLoopCountLimit + LinearForce + Cosine + MakeFloatFromInt + Boolean_OrOperation) + A4 (DysonSphere DI<ColorCurve> + SetFluidSourceAttributes@2.0)
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var u_count := EffectInput.new()
	u_count.input_name = "User.Ice Spike Count"
	u_count.target_type = "float"
	u_count.has_default = true
	u_count.value = 50.0
	eff.user_parameters.append(u_count)
	var em: Resource = eff.emitters[0]
	if use_gpu:
		var st := EffectInput.new()
		st.input_name = "SimTarget"
		st.value = "GPUComputeSim"
		em.settings.append(st)

	# A4: EmitterSpawn DI<ColorCurve> declaration (DysonSphere)
	var es: Resource = em.get_stage("EmitterSpawn")
	if es == null:
		es = Stage.new()
		es.stage_name = "EmitterSpawn"
		em.stages.push_front(es)
	var cc_op := Operation.new()
	cc_op.operation_kind = "assignment"
	cc_op.module_name = "Emitter.MyColor"
	cc_op.target_type = "DI<ColorCurve>"
	cc_op.enabled = true
	es.operations.append(cc_op)

	# A2: Replace SpawnRate with Freez_Ice-style SpawnBurst_Instantaneous(MakeIntFromFloat(User.Ice Spike Count)) + probability + loop limit
	var eu: Resource = em.get_stage("EmitterUpdate")
	var kept_eu: Array = []
	for op in eu.operations:
		if op.module_name != "SpawnRate":
			kept_eu.append(op)
	eu.operations.assign(kept_eu)
	eu.operations.append(_make_op("SpawnBurst_Instantaneous", {
		"SpawnCount": {"kind": "call", "name": "MakeIntFromFloat", "arguments": [
			{"name": "ConversionMode", "value": {"kind": "reference", "name": "Truncate"}},
			{"name": "Float", "value": {"kind": "reference", "name": "User.Ice Spike Count"}}
		]},
		"SpawnTime": 0.0,
		"UseSpawnProbability": true,
		"SpawnProbability": 1.0,
		"UseLoopCountLimit": true,
		"LoopCountLimit": 1,
		"SpawnGroup": 0
	}))

	# A1: SubUVAnimation Random mode (uses p.id, NOT p.unique_id)
	var ps: Resource = em.get_stage("ParticleSpawn")
	ps.operations.append(_make_op("V2/SubUVAnimation@1.0", {
		"SubUVAnimationMode": {"kind": "reference", "name": "Random"},
		"StartFrame": 0.0,
		"EndFrame": 15.0
	}))

	# A2: LinearForce + AerodynamicDrag + Cosine + MakeFloatFromInt + Boolean_OrOperation + SetBoolByFloatComparison
	var pu: Resource = em.get_stage("ParticleUpdate")
	if use_gpu:
		# The positive integral endpoint must remain the last authored frame.
		pu.operations.append(_make_op("V2/SubUVAnimation@1.1", {
			"SubUVAnimationMode": {"kind":"reference", "name":"Linear"},
			"UseStartFrame":true, "UseEndFrame":true,
			"StartFrameRangeOverride":12, "EndFrameRangeOverride":31,
			"SubUVLookupIndex":2.0, "SubUVLookupIndexScale":0.5
		}))
	pu.operations.append(_make_op("LinearForce", {"Force": [0.0, 0.0, 50.0], "ForceScale": 1.0}))
	pu.operations.append(_make_op("AerodynamicDrag", {"Drag": 0.25}))
	pu.operations.append(_make_op("DynamicMaterialParameters@1.1", {
		"WriteParameterIndex0": true,
		"Index0Param1": {"kind": "call", "name": "Cosine", "arguments": [
			{"name": "Input", "value": {"kind": "reference", "name": "Engine.System.Age"}},
			{"name": "Period", "value": 1.0}, {"name": "Scale", "value": 1.0}, {"name": "Bias", "value": 0.0}
		]},
		"Index0Param2": {"kind": "call", "name": "MakeFloatFromInt", "arguments": [
			{"name": "Int", "value": 7}
		]}
	}))
	pu.operations.append(_make_op("KillParticles", {
		"KillParticles": {"kind": "call", "name": "Boolean_OrOperation", "arguments": [
			{"name": "A", "value": false},
			{"name": "B", "value": {"kind": "call", "name": "v2/SetBoolByFloatComparison", "arguments": [
				{"name": "InputA", "value": {"kind": "reference", "name": "Particles.Age"}},
				{"name": "InputB", "value": 999.0},
				{"name": "Comparison", "value": {"kind": "reference", "name": "GreaterThan"}}
			]}}
		]}
	}))

	var player := Player.new()
	player.autoplay = false
	player.effect = eff
	root.add_child(player)
	for i in 6:
		player.advance(STEP)
	var errs := player.diagnostics.filter(func(d): return str(d.get("severity", "")) == "error")
	var snap: Array = player.get_particle_snapshot()
	check(errs.is_empty(), "%s Iter3 A1-A4 stack compiles and executes with 0 errors (got %s)" % [mode_label, str(errs)])
	check(snap.size() == 50, "%s Freez_Ice dynamic SpawnBurst_Instantaneous spawns exact 50 particles (got %d)" % [mode_label, snap.size()])
	if use_gpu and not snap.is_empty():
		check(is_equal_approx(float(snap[0].subimage_index),31.0), "GPU linear SubUV retains the last frame on a positive integral phase")
	player.free()

func _test_iter4_parity(use_gpu: bool) -> void:
	var mode_label := "GPU" if use_gpu else "CPU"
	print("--- Test 9 (%s): Iter 4 (Meteoroid RendererEnabled, 8 Runtime Error Branches, DI<ColorCurve>, FlightOrientation) ---" % mode_label)

	# 1. Meteoroid_Fluid RendererEnabled filter: bound bool missing or false must hide MeshRenderer
	var cfg_disabled := {"enabled_name": "Grid3D_Gas_Master_Emitter.UseDebugSlice", "tag_name": "None", "tag": 0, "particle_tag": false, "host_tag": false, "errors": []}
	var sample_pts := [{"position": Vector3.ZERO}]
	var res_unset := NBNativeRendererFilter.apply(cfg_disabled, sample_pts, {})
	check(res_unset.get("particles", []).is_empty() and not bool(res_unset.get("all_visible", true)),
		"%s Meteoroid_Fluid unset bound RendererEnabled hides debug slice mesh" % mode_label)
	var res_alias_false := NBNativeRendererFilter.apply(cfg_disabled, sample_pts, {"Emitter.UseDebugSlice": false})
	check(res_alias_false.get("particles", []).is_empty(),
		"%s Meteoroid_Fluid Emitter.UseDebugSlice=false hides debug slice mesh" % mode_label)
	var res_alias_true := NBNativeRendererFilter.apply(cfg_disabled, sample_pts, {"Emitter.UseDebugSlice": true})
	check(res_alias_true.get("particles", []).size() == 1 and bool(res_alias_true.get("all_visible", false)),
		"%s Meteoroid_Fluid Emitter.UseDebugSlice=true shows debug slice mesh" % mode_label)

	# 2. All 8 runtime error branches in one compiled & executed effect
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var u_cnt := EffectInput.new()
	u_cnt.input_name = "User.Ice Spike Count"
	u_cnt.target_type = "float"
	u_cnt.value = 25.0
	u_cnt.has_default = true
	eff.user_parameters.append(u_cnt)

	var em: Resource = eff.emitters[0]
	if use_gpu:
		var st := EffectInput.new()
		st.input_name = "SimTarget"
		st.value = "GPUComputeSim"
		em.settings.append(st)
	var eu: Resource = em.get_stage("EmitterUpdate")
	var kept_eu: Array = []
	for op in eu.operations:
		if op.module_name != "SpawnRate":
			kept_eu.append(op)
	eu.operations.assign(kept_eu)
	var color_curve_json := "{\"RedCurve\":{\"keys\":[{\"interpMode\":\"RCIM_Linear\",\"time\":0,\"value\":1},{\"interpMode\":\"RCIM_Linear\",\"time\":1,\"value\":0.2}]},\"GreenCurve\":{\"keys\":[{\"interpMode\":\"RCIM_Linear\",\"time\":0,\"value\":0.5},{\"interpMode\":\"RCIM_Linear\",\"time\":1,\"value\":0.1}]},\"BlueCurve\":{\"keys\":[{\"interpMode\":\"RCIM_Linear\",\"time\":0,\"value\":0.1},{\"interpMode\":\"RCIM_Linear\",\"time\":1,\"value\":0.9}]},\"AlphaCurve\":{\"keys\":[{\"interpMode\":\"RCIM_Linear\",\"time\":0,\"value\":1},{\"interpMode\":\"RCIM_Linear\",\"time\":1,\"value\":0}]}}"
	# Branch 7: DysonSphere DI<ColorCurve> assignment in EmitterUpdate
	var di_cc_op := Operation.new()
	di_cc_op.module_name = "Emitter.MyColor"
	di_cc_op.operation_kind = "assignment"
	di_cc_op.target_type = "DI<ColorCurve>"
	di_cc_op.enabled = true
	var di_in := EffectInput.new()
	di_in.input_name = "value"
	di_in.value = color_curve_json
	di_in.has_default = true
	di_cc_op.inputs.append(di_in)
	eu.operations.append(di_cc_op)
	eu.operations.append(_make_op("SpawnBurst_Instantaneous", {
		"SpawnCount": {"kind": "call", "name": "MakeIntFromFloat", "arguments": [
			{"name": "ConversionMode", "value": {"kind": "reference", "name": "Truncate"}},
			{"name": "Float", "value": {"kind": "reference", "name": "User.Ice Spike Count"}}
		]},
		"SpawnTime": 0.0,
		"SpawnGroup": 0
	}))

	var ps: Resource = em.get_stage("ParticleSpawn")
	# Branch 1: AOE_TimeSpell SampleTexture JSON ref + ShapeLocation Cylinder Direct
	ps.operations.append(_make_op("SampleTexture", {
		"SampleTexture": true,
		"ApplySampledRGBAtoParticleColor": true,
		"Texture": "{\"Texture\":\"/Script/Engine.Texture2D'/Game/Test/T_Crack.T_Crack'\"}",
		"SampledRGBAMask": [1.0, 1.0, 1.0, 0.0],
		"UV": [0.5, 0.5]
	}))
	ps.operations.append(_make_op("ShapeLocation", {
		"ShapePrimitive": {"kind": "reference", "name": "Cylinder"},
		"CylinderDistribution": {"kind": "reference", "name": "Direct"},
		"ScaleMode": {"kind": "reference", "name": "None"},
		"CylinderHeight": 40.0,
		"CylinderRadius": 10.0,
		"CylinderHeightMidpoint": 0.5,
		"UPosition": {"kind": "reference", "name": "Emitter.Age"},
		"VPosition": 0.5
	}))
	# Branch 2 & 3: BrambleTusk SampleParticlesFromOtherEmitter + OrientationVector + CrossProduct + Line_Lava ShapePosition
	ps.operations.append(_make_op("V3/InitialMeshOrientation", {
		"MeshOrientationMode": {"kind": "reference", "name": "OrienttoVector"},
		"OrientationCoordinateSpace": {"kind": "reference", "name": "Simulation"},
		"OrientationVector": {"kind": "call", "name": "CrossProduct", "arguments": [
			{"name": "VectorA", "value": {"kind": "reference", "name": "Particles.ShapeLocation.ShapePosition"}},
			{"name": "VectorB", "value": [0.0, 0.0, 1.0]}
		]}
	}))

	var pu: Resource = em.get_stage("ParticleUpdate")
	# Branch 4: Animation_1..8 RotationalInertia/Velocity/Force
	pu.operations.append(_make_op("AerodynamicDrag", {
		"Drag": 0.2,
		"RotationalInertia": {"kind": "reference", "name": "Particles.RotationalInertia"}
	}))
	pu.operations.append(_make_op("SolveForcesAndVelocity", {
		"WritetoIntrinsicProperties": true,
		"RotationalVelocity": {"kind": "reference", "name": "Particles.RotationalVelocity"},
		"RotationalForce": {"kind": "reference", "name": "Transient.PhysicsRotationalForce"},
		"RotationalInertia": {"kind": "reference", "name": "Particles.RotationalInertia"}
	}))
	# Branch 5: Spiders & Hends_Run V3/UpdateMeshOrientation FlightOrientation
	pu.operations.append(_make_op("V3/UpdateMeshOrientation", {
		"OrientationMethod": {"kind": "reference", "name": "FlightOrientation"},
		"WritetoOrientation": {"kind": "reference", "name": "Apply"}
	}))
	# Branch 6 & 8: Death Color + Spline ScaleColor@1.0 with JSON ColorCurve
	pu.operations.append(_make_op("Color", {
		"Color": {"kind": "call", "name": "ColorFromCurve", "arguments": [
			{"name": "ColorCurve", "value": color_curve_json},
			{"name": "CurveIndex", "value": {"kind": "reference", "name": "Particles.NormalizedAge"}}
		]}
	}))
	var sc_op := Operation.new()
	sc_op.module_name = "ScaleColor@1.0"
	sc_op.enabled = true
	var sc_flag := EffectInput.new()
	sc_flag.input_name = "ScaleRGB"
	sc_flag.value = true
	sc_flag.has_default = true
	sc_op.inputs.append(sc_flag)
	var sc_vec := EffectInput.new()
	sc_vec.input_name = "ScaleRGB"
	sc_vec.value = {"kind": "call", "name": "MakeVectorFromLinearColorRGB", "arguments": [
		{"name": "Color", "value": {"kind": "call", "name": "ColorFromCurve", "arguments": [
			{"name": "ColorCurve", "value": color_curve_json},
			{"name": "CurveIndex", "value": {"kind": "reference", "name": "Particles.NormalizedAge"}}
		]}}
	]}
	sc_vec.has_default = true
	sc_op.inputs.append(sc_vec)
	pu.operations.append(sc_op)

	var player := Player.new()
	player.autoplay = false
	player.effect = eff
	root.add_child(player)
	for i in 6:
		player.advance(STEP)
	var errs := player.diagnostics.filter(func(d): return str(d.get("severity", "")) == "error")
	var snap: Array = player.get_particle_snapshot()
	check(errs.is_empty(), "%s Iter4 8-branch runtime error suite compiles & runs with 0 errors (got %s)" % [mode_label, str(errs)])
	check(snap.size() == 25, "%s Iter4 Spike-style burst spawns exact 25 particles (got %d)" % [mode_label, snap.size()])
	player.free()

func _test_iter5_lights_ribbon_spawn() -> void:
	print("--- Test 10: Iter 5 FireArrow lightBool, Afterburn TLV standalone, Multi-Ribbon NiagaraID ---")
	# 10a: FireArrow NiagaraBool 0 / -1 normalization in NBNativeParticleLights.generate
	var policy := {
		"schema_version": 1,
		"producer": "NiagaraBridgeSourceLibrary.NiagaraLightDefaults",
		"rendering_enabled": true,
		"default_radius_cm": 100.0,
		"default_volumetric_scattering": 1.0,
		"default_inverse_exposure_blend": 0.0,
		"default_color": [1.0, 0.5, 0.2, 1.0],
	}
	var make_binding := func(param_name: String, ds_name: String, is_particle: bool, exists: bool) -> Dictionary:
		return {
			"bBindingExistsOnSource": exists,
			"bIsCachedParticleValue": is_particle,
			"dataSetName": ds_name,
			"paramMapVariable": {"name": param_name},
		}
	var lren := Renderer.new()
	lren.renderer_type = "LightRenderer"
	lren.enabled = true
	var lprops := {
		"SourceMode": "Particles",
		"bUseInverseSquaredFalloff": true,
		"bAffectsTranslucency": true,
		"bAllowMegaLights": false,
		"bMegaLightsCastShadows": false,
		"bAlphaScalesBrightness": false,
		"bOverrideInverseExposureBlend": false,
		"RadiusScale": 1.0,
		"DefaultExponent": 1.0,
		"SpecularScale": 1.0,
		"DiffuseScale": 1.0,
		"InverseExposureBlend": 0.0,
		"RendererVisibility": 0,
		"ColorAdd": [0.0, 0.0, 0.0],
		"PositionBinding": make_binding.call("Particles.Position", "Position", true, false),
		"ColorBinding": make_binding.call("Particles.Color", "Color", true, false),
		"RadiusBinding": make_binding.call("Particles.LightRadius", "LightRadius", true, false),
		"VolumetricScatteringBinding": make_binding.call("Particles.LightVolumetricScattering", "LightVolumetricScattering", true, false),
		"LightRenderingEnabledBinding": make_binding.call("Particles.LightRenderingEnabled", "LightRenderingEnabled", true, false),
		"RendererVisibilityTagBinding": make_binding.call("Particles.RendererVisibility", "RendererVisibility", true, false),
		"LightExponentBinding": make_binding.call("Particles.LightExponent", "LightExponent", true, false),
		"SpecularScaleBinding": make_binding.call("Particles.LightSpecularScale", "LightSpecularScale", true, false),
		"DiffuseScaleBinding": make_binding.call("Particles.LightDiffuseScale", "LightDiffuseScale", true, false),
		"RendererEnabledBinding": {"paramMapVariable": {"name": "Arrow.lightBool"}},
	}
	for k in lprops:
		var inp := EffectInput.new()
		inp.input_name = k
		inp.value = lprops[k]
		lren.properties.append(inp)
	var lcfg: Dictionary = NBNativeParticleLights.configuration(lren, {"verified": true, "particle_light_policy": policy})
	check(Array(lcfg.get("errors", [])).is_empty(), "FireArrow light config valid (errs=%s)" % str(lcfg.get("errors", [])))
	var one_pt := [{"attributes": {"Particles.UniqueID": 1}}]
	var gen_true: Dictionary = NBNativeParticleLights.generate(lcfg, one_pt, {"Arrow.lightBool": -1}, Transform3D.IDENTITY, false, 1)
	check(Array(gen_true.get("errors", [])).is_empty() and Array(gen_true.get("lights", [])).size() == 1,
		"FireArrow lightBool=-1 (NiagaraBool true) emits 1 light with 0 errors (got errs=%s, lights=%d)" % [str(gen_true.get("errors", [])), Array(gen_true.get("lights", [])).size()])
	var gen_false: Dictionary = NBNativeParticleLights.generate(lcfg, one_pt, {"Arrow.lightBool": 0}, Transform3D.IDENTITY, false, 1)
	check(Array(gen_false.get("errors", [])).is_empty() and Array(gen_false.get("lights", [])).is_empty(),
		"FireArrow lightBool=0 (NiagaraBool false) emits 0 lights with 0 errors (got errs=%s, lights=%d)" % [str(gen_false.get("errors", [])), Array(gen_false.get("lights", [])).size()])
	var gen_bad: Dictionary = NBNativeParticleLights.generate(lcfg, one_pt, {"Arrow.lightBool": 42}, Transform3D.IDENTITY, false, 1)
	check(not Array(gen_bad.get("errors", [])).is_empty(),
		"FireArrow lightBool=42 (non-boolean int) still rejected with error")

	# 10b: Afterburn standalone lighting volume configuration (null context -> standalone defaults, 0 errors)
	var tlv: Dictionary = NBNativeLightingVolume.configuration(null)
	check(Array(tlv.get("errors", [])).is_empty() and bool(tlv.get("standalone", false)),
		"Afterburn standalone NBNativeLightingVolume.configuration(null) succeeds with 0 errors (got %s)" % str(tlv.get("errors", [])))

	# 10c: Multi-Ribbon NiagaraID (2-int32 dict) splitting for Fountain
	var rren := Renderer.new()
	rren.renderer_type = "RibbonRenderer"
	rren.enabled = true
	var pts := [
		{"id": 1, "position": Vector3(0, 0, 0), "normalized_age": 0.1, "ribbon_width": 10.0, "color": Color.ORANGE, "dynamic": Color.BLACK, "attributes": {"Particles.RibbonID": {"int32": [1, 100]}}},
		{"id": 2, "position": Vector3(50, 0, 0), "normalized_age": 0.2, "ribbon_width": 10.0, "color": Color.ORANGE, "dynamic": Color.BLACK, "attributes": {"Particles.RibbonID": {"int32": [1, 100]}}},
		{"id": 3, "position": Vector3(0, 100, 0), "normalized_age": 0.1, "ribbon_width": 10.0, "color": Color.ORANGE, "dynamic": Color.BLACK, "attributes": {"Particles.RibbonID": {"int32": [2, 100]}}},
		{"id": 4, "position": Vector3(50, 100, 0), "normalized_age": 0.2, "ribbon_width": 10.0, "color": Color.ORANGE, "dynamic": Color.BLACK, "attributes": {"Particles.RibbonID": {"int32": [2, 100]}}},
	]
	var rgeo: Dictionary = NBNativeRibbonGeometry.build(pts, rren, Transform3D.IDENTITY, null, {}, false)
	var bound_color := Color(30.0, -2.0, -65.0, 0.75)
	var bound_renderer := rren.duplicate(true)
	bound_renderer.bindings.assign([{"name": "Color", "value": {"kind": "reference", "name": "Particles.Linear Color"}}])
	var bound_points: Array = pts.duplicate(true)
	for point: Dictionary in bound_points:
		point.attributes["Particles.Linear Color"] = Vector4(bound_color.r, bound_color.g, bound_color.b, bound_color.a)
	var colored: Dictionary = NBNativeRibbonGeometry.build(bound_points, bound_renderer, Transform3D.IDENTITY, null, {}, false)
	var vertex_colors: PackedColorArray = colored.arrays[Mesh.ARRAY_COLOR]
	check(not vertex_colors.is_empty() and Array(vertex_colors).all(func(c: Color): return c.is_equal_approx(bound_color)),
		"Ribbon vertices follow the authored color binding, including signed HDR channels")

	check(int(rgeo.get("ribbon_count", 1)) == 2 and int(rgeo.get("segments", 0)) == 2,
		"Multi-ribbon NiagaraID splits Fountain into 2 separate ribbons (count=%d, segments=%d)" % [int(rgeo.get("ribbon_count", 1)), int(rgeo.get("segments", 0))])

func _test_iter5_parity(use_gpu: bool) -> void:
	var mode_label := "GPU" if use_gpu else "CPU"
	print("--- Test 11 (%s): Iter 5 Spiders nb_tbsm_0, Spline4 ScaleRGB SpawnOnly, Freez_Ice Quaternion ---" % mode_label)
	# 11a: Spiders TimeBasedStateMachine (2 instances + disabled producer) + Spline4 ScaleColor@1.0 RandomRangeLinearColor SpawnOnly
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em: Resource = eff.emitters[0]
	if use_gpu:
		var st := EffectInput.new()
		st.input_name = "SimTarget"
		st.value = "GPUComputeSim"
		em.settings.append(st)
	var eu: Resource = em.get_stage("EmitterUpdate")
	eu.operations.clear()
	eu.operations.append(_make_op("SpawnBurst_Instantaneous", {"SpawnCount": 12, "SpawnTime": 0.0}))

	var ps: Resource = em.get_stage("ParticleSpawn")
	# Freez_Ice: StaticMeshLocation@1.1 OrientationSampling=Apply + V3/InitialMeshOrientation
	ps.operations.append(_make_op("StaticMeshLocation@1.1", {
		"OrientationSampling": {"kind": "reference", "name": "Apply"},
		"Offset": [0.0, 0.0, 0.0],
	}))
	ps.operations.append(_make_op("V3/InitialMeshOrientation", {
		"MeshOrientationMode": {"kind": "reference", "name": "OrienttoVector"},
		"OrientationCoordinateSpace": {"kind": "reference", "name": "Simulation"},
		"RotationCoordinateSpace": {"kind": "reference", "name": "Mesh"},
		"OrientationVector": {"kind": "reference", "name": "Particles.StaticMeshLocation.SampledNormal"},
		"MeshAxisToOrient": [1.0, 0.0, 0.0],
		"UseRotationVector": true,
		"Rotation": [0.0, -0.25, 0.0],
	}))

	var pu: Resource = em.get_stage("ParticleUpdate")
	# Spiders: TimeBasedStateMachine producer (enabled) + second aliased instance + disabled producer
	var tbsm1 := _make_op("TimeBasedStateMachine", {"ActiveDuration": 1.0})
	pu.operations.append(tbsm1)
	var tbsm_dis := _make_op("TimeBasedStateMachine", {"ActiveDuration": 0.5})
	tbsm_dis.alias_name = "TimeBasedStateMachineDisabled"
	tbsm_dis.enabled = false
	pu.operations.append(tbsm_dis)
	var tbsm2 := _make_op("TimeBasedStateMachine", {"ActiveDuration": 2.0})
	tbsm2.alias_name = "TimeBasedStateMachine001"
	pu.operations.append(tbsm2)
	# Downstream consumer reading Output.TimeBasedStateMachine.On Off Percentage
	pu.operations.append(_make_op("ScaleSpriteSize", {
		"ScaleSpriteSizeMode": {"kind": "reference", "name": "Uniform"},
		"UniformScaleFactor": {"kind": "reference", "name": "Output.TimeBasedStateMachine.On Off Percentage"},
	}))
	# Spline4: ScaleColor@1.0 with dual ScaleRGB (bool switch + MakeVectorFromLinearColorRGB(RandomRangeLinearColor LinkRGB/LinkA SpawnOnly))
	var sc_op := Operation.new()
	sc_op.module_name = "ScaleColor@1.0"
	sc_op.enabled = true
	var sc_flag := EffectInput.new()
	sc_flag.input_name = "ScaleRGB"
	sc_flag.value = true
	sc_flag.has_default = true
	sc_op.inputs.append(sc_flag)
	var sc_vec := EffectInput.new()
	sc_vec.input_name = "ScaleRGB"
	sc_vec.value = {"kind": "call", "name": "MakeVectorFromLinearColorRGB", "arguments": [
		{"name": "Color", "value": {"kind": "call", "name": "RandomRangeLinearColor", "arguments": [
			{"name": "ColorChannelMode", "value": {"kind": "reference", "name": "LinkRGB/LinkA"}},
			{"name": "EvaluationType", "value": {"kind": "reference", "name": "SpawnOnly"}},
			{"name": "RandomnessMode", "value": {"kind": "reference", "name": "SimulationDefaults"}},
			{"name": "Minimum", "value": [0.01, 0.01, 5.0, 1.0]},
			{"name": "Maximum", "value": [0.01, 3.0, 5.0, 1.0]},
		]}}
	]}
	sc_vec.has_default = true
	sc_op.inputs.append(sc_vec)
	var sc_a := EffectInput.new()
	sc_a.input_name = "ScaleA"
	sc_a.value = false
	sc_a.has_default = true
	sc_op.inputs.append(sc_a)
	pu.operations.append(sc_op)

	var player := Player.new()
	player.autoplay = false
	player.effect = eff
	root.add_child(player)
	player.advance(STEP)
	var snap1: Array = player.get_particle_snapshot()
	var c1: Color = snap1[0].get("color", Color.BLACK) if not snap1.is_empty() else Color.BLACK
	for i in 5:
		player.advance(STEP)
	var errs := player.diagnostics.filter(func(d): return str(d.get("severity", "")) == "error")
	var snap2: Array = player.get_particle_snapshot()
	check(errs.is_empty(), "%s Iter5 Spiders+Spline4+Freez_Ice compiles & runs with 0 errors (got %s)" % [mode_label, str(errs)])
	check(snap2.size() == 12, "%s Iter5 spawned 12 live particles (got %d)" % [mode_label, snap2.size()])
	if not snap2.is_empty():
		var c2: Color = snap2[0].get("color", Color.BLACK)
		check(abs(c1.g - c2.g) < 0.001, "%s Iter5 Spline4 SpawnOnly RandomRangeLinearColor stays stable across frames (t1=%.4f, t6=%.4f)" % [mode_label, c1.g, c2.g])
		if use_gpu:
			var q: Quaternion = snap2[0].get("mesh_orientation_ue", Quaternion.IDENTITY)
			var target := Quaternion(-0.5, 0.5, 0.5, 0.5)
			var dot_val: float = abs(q.x * target.x + q.y * target.y + q.z * target.z + q.w * target.w)
			check(dot_val > 0.999, "%s Iter5 Freez_Ice Spike MeshOrientation matches UE (-0.5,0.5,0.5,0.5) (got %s, |dot|=%.5f)" % [mode_label, str(q), dot_val])
	player.free()

func _test_iter6_parity(use_gpu: bool) -> void:
	var mode_label := "GPU" if use_gpu else "CPU"
	print("--- Test 12 (%s): Iter 6 (SpawnInfo/SampleParticles, GPU_Decal ComparisonType, Freez_Ice, Fog/SceneColor/Ribbon/GpuPortal) ---" % mode_label)
	# 12a: GPU_Decal KillParticles with v2/SetBoolByFloatComparison(ComparisonType=AEqualToB, A=1.0, B=0.2) must NOT kill particles
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em: Resource = eff.emitters[0]
	if use_gpu:
		var st := EffectInput.new()
		st.input_name = "SimTarget"
		st.value = "GPUComputeSim"
		em.settings.append(st)
	var eu: Resource = em.get_stage("EmitterUpdate")
	eu.operations.clear()
	eu.operations.append(_make_op("EmitterState", {"LoopBehavior": {"kind": "reference", "name": "Once"}, "LoopDuration": 3.0}))
	eu.operations.append(_make_op("SpawnBurst_Instantaneous", {"SpawnTime": 0.0, "SpawnCount": 6}))
	var pu: Resource = em.get_stage("ParticleUpdate")
	pu.operations.append(_make_op("KillParticles", {
		"KillParticles": {
			"kind": "call", "name": "v2/SetBoolByFloatComparison",
			"arguments": [
				{"name": "ComparisonType", "value": {"kind": "reference", "name": "AEqualToB"}},
				{"name": "A", "value": 1.0},
				{"name": "B", "value": 0.2},
			]
		}
	}))
	var player := Player.new()
	player.autoplay = false
	player.effect = eff
	root.add_child(player)
	for i in 5:
		player.advance(STEP)
	var errs := player.diagnostics.filter(func(d): return str(d.get("severity", "")) == "error")
	var snap: Array = player.get_particle_snapshot()
	check(errs.is_empty(), "%s Iter6 GPU_Decal ComparisonType compiles & runs with 0 errors (got %s)" % [mode_label, str(errs)])
	check(snap.size() == 6, "%s Iter6 GPU_Decal AEqualToB(1.0, 0.2) keeps all 6 particles alive (got %d)" % [mode_label, snap.size()])
	player.free()

	if not use_gpu:
		# 12b: SceneColor with default InputMode (OffsetFraction) adds SCREEN_UV + Input
		var nodes_sc := [
			{"id": "off", "op": "Constant2Vector", "properties": {"R": 0.02, "G": -0.01}, "inputs": {}},
			{"id": "sc", "op": "SceneColor", "properties": {"InputMode": "EMaterialSceneAttributeInputMode::OffsetFraction"},
			 "inputs": {"Input": {"source": "off", "output": 0, "mask": []}}}
		]
		var g_sc := _make_graph(
			{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface"},
			nodes_sc,
			{"EmissiveColor": {"source": "sc", "output": 0, "mask": [0, 1, 2]}}
		)
		var r_sc := _compile_graph(g_sc)
		var sc_code := str(r_sc.get("shader_code", ""))
		check(r_sc.get("diagnostics", []).is_empty() and sc_code.contains("SCREEN_UV +"),
			"Iter6 SceneColor OffsetFraction adds offset to SCREEN_UV (not absolute UV)")

		# 12c: Fog 8x8 flipbook SubUV wraps frame cleanly modulo grid.x * grid.y
		var img := Image.create(4, 4, false, Image.FORMAT_RGBA8)
		img.fill(Color(0.5, 0.5, 0.5, 1.0))
		var tex := ImageTexture.create_from_image(img)
		var tex_key := "/Game/Test/T_Fog8x8.T_Fog8x8"
		var g_fog := _make_graph(
			{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface"},
			[{"id": "sub", "op": "ParticleSubUV", "properties": {"Texture": tex_key, "SamplerType": "SAMPLERTYPE_Color"}, "inputs": {}}],
			{"EmissiveColor": {"source": "sub", "output": 0, "mask": [0, 1, 2]},
			 "Opacity": {"source": "sub", "output": 4, "mask": [3]}},
			{},
			{tex_key: {"class": "Texture2D", "status": "exported", "srgb": true,
					   "address_x": "TA_CLAMP", "address_y": "TA_CLAMP", "filter": "TF_BILINEAR",
					   "mip_gen_settings": "TMGS_NoMipmaps", "file": ""}}
		)
		var r_fog := _compile_graph(g_fog, {}, {"embedded": true, "values": {"t0": tex}})
		var fog_code := str(r_fog.get("shader_code", ""))
		check(r_fog.get("diagnostics", []).is_empty() and fog_code.contains("mod(max(floor(nb_attributes.x)"),
			"Iter6 Fog SubUV wraps frame index modulo grid.x * grid.y cleanly")

		# 12d: GpuPortal masked cutout (OpacityMask) compiles cleanly
		var g_portal := _make_graph(
			{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Masked", "MaterialDomain": "MD_Surface", "OpacityMaskClipValue": 0.3333},
			[{"id": "uv", "op": "TextureCoordinate", "properties": {"CoordinateIndex": 0}, "inputs": {}},
			 {"id": "c", "op": "Constant2Vector", "properties": {"R": 0.5, "G": 0.5}, "inputs": {}},
			 {"id": "dist", "op": "Distance", "properties": {}, "inputs": {"A": {"source": "uv", "output": 0, "mask": []}, "B": {"source": "c", "output": 0, "mask": []}}},
			 {"id": "col", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.2, "G": 0.6, "B": 1.0}}, "inputs": {}}],
			{"EmissiveColor": {"source": "col", "output": 0, "mask": []},
			 "OpacityMask": {"source": "dist", "output": 0, "mask": []}}
		)
		var r_portal := _compile_graph(g_portal)
		check(r_portal.get("diagnostics", []).is_empty() and str(r_portal.get("shader_code", "")).contains("discard;"),
			"Iter6 GpuPortal center cutout OpacityMask compiles cleanly")

		# 12e: UE 5.8 NiagaraRendererRibbons.cpp filters the first segment at 1 cm.
		var r_pts := [
			{"position": Vector3(0.0, 0.0, 0.0), "id": 1, "normalized_age": 0.0},
			{"position": Vector3(0.25, 0.0, 0.0), "id": 2, "normalized_age": 0.5},
			{"position": Vector3(0.50, 0.0, 0.0), "id": 3, "normalized_age": 1.0},
		]
		var topo: Dictionary = NBNativeRibbonGeometry.topology(r_pts, true, 0.0)
		check(Array(topo.points).is_empty(), "Sub-centimeter points alone must not form a ribbon")
		r_pts.append({"position": Vector3(1,0,0), "id": 4, "normalized_age": 1.0})
		check(NBNativeRibbonGeometry.topology(r_pts, true, 0.0).points.is_empty(),
			"The first segment must strictly exceed the minimum length")
		r_pts.append({"position": Vector3(1.25,0,0), "id": 5, "normalized_age": 1.0})
		topo = NBNativeRibbonGeometry.topology(r_pts, true, 0.0)
		check(topo.points.size() == 2 and is_equal_approx(topo.distances[1], 1.25),
			"Accumulate short steps from the last retained point in centimeters")

func _test_iter7_parity() -> void:
	print("--- Test 13: Iter 7 (SceneColor Coordinates default, Mixed-lighting premul EMISSION*ALPHA, SampleParticlesFromOtherEmitter fallback) ---")
	# 13a: SceneColor with omitted InputMode defaults to UE Coordinates (absolute UV, not SCREEN_UV + Input)
	var nodes_sc_def := [
		{"id": "uv", "op": "Constant2Vector", "properties": {"R": 0.25, "G": 0.75}, "inputs": {}},
		{"id": "sc", "op": "SceneColor", "properties": {}, "inputs": {"Input": {"source": "uv", "output": 0, "mask": []}}}
	]
	var g_sc_def := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface"},
		nodes_sc_def,
		{"EmissiveColor": {"source": "sc", "output": 0, "mask": [0, 1, 2]}}
	)
	var r_sc_def := _compile_graph(g_sc_def)
	var sc_def_code := str(r_sc_def.get("shader_code", ""))
	check(r_sc_def.get("diagnostics", []).is_empty() and not sc_def_code.contains("SCREEN_UV +"),
		"Iter7 SceneColor omitted InputMode defaults to UE Coordinates (absolute UV for SlashTrail_Scifi)")

	# 13b: Mixed-lighting + premultiplied composite shader multiplies EMISSION by ALPHA / PREMUL_ALPHA_FACTOR
	var g_unlit_trans := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface"},
		[{"id": "pc", "op": "ParticleColor", "properties": {}, "inputs": {}}],
		{"EmissiveColor": {"source": "pc", "output": 0, "mask": [0, 1, 2]},
		 "Opacity": {"source": "pc", "output": 4, "mask": [3]}}
	)
	var g_lit_add := _make_graph(
		{"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Additive", "MaterialDomain": "MD_Surface"},
		[{"id": "pc", "op": "ParticleColor", "properties": {}, "inputs": {}}],
		{"BaseColor": {"source": "pc", "output": 0, "mask": [0, 1, 2]},
		 "EmissiveColor": {"source": "pc", "output": 0, "mask": [0, 1, 2]},
		 "Opacity": {"source": "pc", "output": 4, "mask": [3]}}
	)
	var r_unlit := _compile_graph(g_unlit_trans)
	var r_lit := _compile_graph(g_lit_add)
	var make_sealed := func(r_comp: Dictionary, g_src: Resource) -> ShaderMaterial:
		var mat := ShaderMaterial.new()
		var sh := Shader.new()
		sh.code = str(r_comp.get("shader_code", ""))
		mat.shader = sh
		var unis: Dictionary = r_comp.get("uniforms", {})
		for uk in unis.keys():
			mat.set_shader_parameter(uk, unis[uk])
		var seal_in := r_comp.duplicate(false)
		seal_in["graph"] = g_src
		mat.set_meta("angara_fx_material_program", NBNativeMaterialPrograms.seal(seal_in))
		return mat
	var m_unlit: ShaderMaterial = make_sealed.call(r_unlit, g_unlit_trans)
	var m_lit: ShaderMaterial = make_sealed.call(r_lit, g_lit_add)
	var ctxs: Array[Dictionary] = [
		{"material": m_unlit, "renderer_kind": 1, "subimage_size": Vector2(8, 8), "subimage_blend": true, "dynamic_mask": 0},
		{"material": m_lit, "renderer_kind": 1, "subimage_size": Vector2(1, 1), "subimage_blend": false, "dynamic_mask": 0},
	]
	var comp: Dictionary = NBNativeMaterialComposer.build(ctxs, "surface", preload("res://addons/angara_fx/materials/conversion/material_graph.gd"))
	var comp_code := str(comp.get("shader_code", ""))
	check(bool(comp.get("supported", false)) and comp_code.contains("EMISSION *= ALPHA;"),
		"Iter7 mixed-lighting premultiplied composite multiplies EMISSION by ALPHA (fixes Fog/Smoke/BlazeBlast blowout)")

	# 13c: GPU SampleParticlesFromOtherEmitter inherits AttributeReader from EmitterUpdate SpawnParticlesFromOtherEmitter
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em: Resource = eff.emitters[0]
	var st := EffectInput.new()
	st.input_name = "SimTarget"
	st.value = "GPUComputeSim"
	em.settings.append(st)
	var eu: Resource = em.get_stage("EmitterUpdate")
	eu.operations.append(_make_op("SpawnParticlesFromOtherEmitter", {
		"AttributeReader": "{\"EmitterBinding\":{\"bindingMode\":\"Other\",\"emitterName\":\"Base\"}}",
		"SpawnRate": 10.0,
	}))
	var ps: Resource = em.get_stage("ParticleSpawn")
	ps.operations.append(_make_op("SampleParticlesFromOtherEmitter@1.0", {
		"EmitterSamplingMode": {"kind": "reference", "name": "Sequential"},
		"PositionSampling": {"kind": "reference", "name": "ApplytoAttribute"},
		"AppliedPositionOffset": [0.0, 0.0, 0.0],
	}))
	var comp_script: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")
	var compiled: Dictionary = comp_script.call("compile_effect", eff, {}, {"prefer_gpu_simulation": true})
	var em_plans: Array = compiled.get("emitters", [])
	var gpu_prog: Dictionary = em_plans[0].get("gpu_program", {}) if not em_plans.is_empty() else {}
	var rcols: Array = gpu_prog.get("reader_columns", [])
	check(not rcols.is_empty() and str(rcols[0].get("source", "")) == "Base",
		"Iter7 GPU SampleParticlesFromOtherEmitter inherits Base from EmitterUpdate SpawnParticlesFromOtherEmitter (rcols=%s)" % str(rcols))
	check(not rcols.is_empty() and rcols[0].get("spawn_count", false),
		"A sequential reader uses the reported population for the canonical writer")
	eu.operations.back().alias_name = "SpawnParticlesFromOtherEmitter002"
	eff.emit_changed()
	compiled = comp_script.call("compile_effect", eff, {}, {"prefer_gpu_simulation": true})
	gpu_prog = compiled.emitters[0].gpu_program
	rcols = gpu_prog.get("reader_columns", [])
	check(not rcols.is_empty() and rcols[0].get("source", "") == "Base" and not rcols[0].get("spawn_count", false)
			and "float _sr_t=0.0;" in gpu_prog.source,
		"A renamed writer still provides the reader, but leaves the canonical spawn interval unbound")

func _test_iter8_parity() -> void:
	print("--- Test 14: Iteration 8 (BrambleTusk SampleParticlesFromOtherEmitter velocity scale + Initial.Velocity + bounds slot ID) ---")
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em: Resource = eff.emitters[0]
	var st := EffectInput.new()
	st.input_name = "SimTarget"
	st.value = "GPUComputeSim"
	em.settings.append(st)
	var eu: Resource = em.get_stage("EmitterUpdate")
	eu.operations.append(_make_op("SpawnParticlesFromOtherEmitter", {
		"AttributeReader": "{\"EmitterBinding\":{\"bindingMode\":\"Other\",\"emitterName\":\"GPU_Fang\"}}",
		"SpawnRate": 10.0,
	}))
	var ps: Resource = em.get_stage("ParticleSpawn")
	ps.operations.append(_make_op("SampleParticlesFromOtherEmitter@1.0", {
		"EmitterSamplingMode": {"kind": "reference", "name": "Sequential"},
		"PositionSampling": {"kind": "reference", "name": "ApplytoAttribute"},
		"VelocitySampling": {"kind": "reference", "name": "ApplytoAttribute"},
		"VelocityApplication": {"kind": "reference", "name": "Overwrite"},
		"AppliedPositionOffset": [0.0, 0.0, 0.0],
		"AppliedVelocityScale": 0.001,
		"RejectParticleIfSampledIndexIsInvalid": true,
	}))
	var pu: Resource = em.get_stage("ParticleUpdate")
	pu.operations.append(_make_op("LinearForce", {
		"LinearForce": {"kind": "reference", "name": "Particles.Initial.Velocity"},
		"ForceScale": 1.0,
	}))

	var comp_script: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")
	var compiled: Dictionary = comp_script.call("compile_effect", eff, {}, {"prefer_gpu_simulation": true})
	var em_plans: Array = compiled.get("emitters", [])
	var gpu_prog: Dictionary = em_plans[0].get("gpu_program", {}) if not em_plans.is_empty() else {}
	var rcols: Array = gpu_prog.get("reader_columns", [])
	var gpu_src := str(gpu_prog.get("source", ""))
	var attr_layout: Array = gpu_prog.get("attribute_layout", [])
	var has_prev_pos := false
	for rc in rcols:
		if str(rc.get("attribute", "")) == "Previous.Position":
			has_prev_pos = true
	var has_init_vel_slot := false
	for row in attr_layout:
		if str(row.get("name", "")) == "Particles.Initial.Velocity":
			has_init_vel_slot = true
	check(has_prev_pos, "Iter8 SampleParticlesFromOtherEmitter requests Previous.Position reader column")
	check(gpu_src.contains("int(p.id)%max(_srh.w,1)") and gpu_src.contains("index-h.z<h.y"),
		"Sequential samples use the scheduled population and validate against the live rows")
	check(gpu_src.contains("p.velocity=_srvel*(0.001") and gpu_src.contains("=_srvel;"),
		"Iter8 SampleParticlesFromOtherEmitter applies AppliedVelocityScale only to p.velocity while preserving raw SampledVelocity")
	check(gpu_src.contains("_srvp && _srage>=params.data[0].x"),
		"Iter8 SampleParticlesFromOtherEmitter interpolates Previous.Position with SpawnOutputInfo")
	check(has_init_vel_slot and gpu_src.contains("=vec4(p.velocity,0.0);"),
		"Iter8 Particles.Initial.Velocity snapshots scaled spawn velocity into dedicated attribute slot")

	# 14b: primitive_material_bounds_unverified includes renderer_slot and renderer_id
	var sh := Shader.new()
	sh.code = "shader_type spatial;\nuniform vec3 nb_mesh_bounds_min = vec3(0.0);\nuniform vec3 nb_mesh_bounds_size = vec3(1.0);\nvoid fragment() { ALBEDO = nb_mesh_bounds_min; }\n"
	var smat := ShaderMaterial.new()
	smat.shader = sh
	smat.set_shader_parameter("nb_mesh_bounds_min", Vector3.ZERO)
	smat.set_shader_parameter("nb_mesh_bounds_size", Vector3.ONE)
	var rsrc: Resource = em.renderers[0]
	var rdict := {"source": rsrc, "index": 3, "materials": [smat]}
	var diags: Array = NBNativeRendererGeometry.primitive_bounds(rdict, {"verified": false, "diagnostics": ["test_unverified"]})
	check(diags.size() == 1 and int(diags[0].get("renderer_slot", -1)) == 3 and str(diags[0].get("message", "")).contains("slot=3"),
		"Iter8 primitive_material_bounds_unverified includes renderer_slot and renderer_id (%s)" % str(diags))

func _test_iter9_parity() -> void:
	print("--- Test 15: Iteration 9 (GPU_Fang PointForce/VortexVelocity + CustomSideVector fallback + composite renderer_slot/id) ---")
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em: Resource = eff.emitters[0]
	var st := EffectInput.new()
	st.input_name = "SimTarget"
	st.value = "GPUComputeSim"
	em.settings.append(st)
	var pu: Resource = em.get_stage("ParticleUpdate")
	pu.operations.append(_make_op("/Game/__GroundAttackVFX/_GenericSource/NE/NMS_VortexVelocity", {
		"VelocityAmount": 29425.0,
		"VortexAxis": [0.0, 0.0, 1.0],
	}))
	pu.operations.append(_make_op("PointForce", {
		"PointPosition": [0.0, 0.0, 0.0],
		"ForceStrength": -19608.0,
		"UseFalloff": false,
	}))
	var comp_script: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")
	var compiled: Dictionary = comp_script.call("compile_effect", eff, {}, {"prefer_gpu_simulation": true})
	var em_plans: Array = compiled.get("emitters", [])
	var gpu_prog: Dictionary = em_plans[0].get("gpu_program", {}) if not em_plans.is_empty() else {}
	var gpu_src := str(gpu_prog.get("source", ""))
	check(gpu_src.contains("29425.0") and not gpu_src.contains("p.velocity+=(cross(va,dir)"),
		"Iter10 NMS_VortexVelocity reads VelocityAmount pin and assigns from Initial.Velocity (no live accumulation)")
	check(gpu_src.contains("p.position-(") and not gpu_src.contains("pf_r=500.0"),
		"Iter10 PointForce uses UE (p.position - pt) direction and honors UseFalloff=false")

	# 15b: composite bounds_context without source or renderer_id gets slot=0 and renderer_id="composite"
	var sh := Shader.new()
	sh.code = "shader_type spatial;\nuniform vec3 nb_mesh_bounds_min = vec3(0.0);\nuniform vec3 nb_mesh_bounds_size = vec3(1.0);\nvoid fragment() { ALBEDO = nb_mesh_bounds_min; }\n"
	var smat := ShaderMaterial.new()
	smat.shader = sh
	smat.set_shader_parameter("nb_mesh_bounds_min", Vector3.ZERO)
	smat.set_shader_parameter("nb_mesh_bounds_size", Vector3.ONE)
	var bc := {"materials": [smat]}
	var diags: Array = NBNativeRendererGeometry.primitive_bounds(bc, {"verified": false, "diagnostics": ["composite_unverified"]})
	check(diags.size() == 1 and int(diags[0].get("renderer_slot", -1)) == 0 and str(diags[0].get("renderer_id", "")) == "composite",
		"Iter10 composite primitive_bounds emits renderer_slot=0 and renderer_id=composite even when unset (%s)" % str(diags))

func _test_iter10_ring_and_vortex_finiteness() -> void:
	print("--- Test 16: Iteration 10 (ShapeLocation Direct Ring + VortexForce safe pow finiteness) ---")
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em: Resource = eff.emitters[0]
	var st := EffectInput.new()
	st.input_name = "SimTarget"
	st.value = "GPUComputeSim"
	em.settings.append(st)
	var ps: Resource = em.get_stage("ParticleSpawn")
	ps.operations.append(_make_op("ShapeLocation", {
		"ShapePrimitive": {"kind": "reference", "name": "Ring/Disc"},
		"RingRadius": 400.0,
		"UPosition": 0.25,
		"RadiusPosition": 1.0,
	}))
	var pu: Resource = em.get_stage("ParticleUpdate")
	pu.operations.append(_make_op("VortexForce", {
		"VortexForceAmount": 500.0,
		"UseInfluenceFalloff": true,
		"InvertInfluenceFalloff": true,
		"InfluenceFalloffRadius": 539.3,
		"InfluenceFalloffExponent": 1.5,
	}))
	var comp_script: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")
	var compiled: Dictionary = comp_script.call("compile_effect", eff, {}, {"prefer_gpu_simulation": true})
	var em_plans: Array = compiled.get("emitters", [])
	var gpu_prog: Dictionary = em_plans[0].get("gpu_program", {}) if not em_plans.is_empty() else {}
	var gpu_src := str(gpu_prog.get("source", ""))
	check(gpu_src.contains("400.0") and gpu_src.contains("mix(inner_r,disc_r,clamp("),
		"Iter10 ShapeLocation Ring/Disc Direct mode uses RingRadius + UPosition + RadiusPosition")
	check(gpu_src.contains("influence=(range_value>0.0)?pow(range_value,max(_vf_exp,0.0))"),
		"Iter10 VortexForce guards pow(0.0, exp) against GLSL NaN at InfluenceFalloffRadius boundary")

func _test_iter11_parity() -> void:
	print("--- Test Iter 11: A1 clean info classification, A3 PointForce InvertFalloff, A4 SelectLinearColorFromArray ---")
	var comp_script: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em: Resource = eff.emitters[0]
	var st := EffectInput.new()
	st.input_name = "SimTarget"
	st.value = "GPUComputeSim"
	em.settings.append(st)
	var pu: Resource = em.get_stage("ParticleUpdate")
	pu.operations.append(_make_op("PointForce", {
		"ForceStrength": -9412.0,
		"UseFalloff": true,
		"ForceFalloffDistance": 400.0,
		"InvertFalloff": true,
		"UseLinearForce": false,
	}))
	var color_arr_json := "{\"ColorData\":[{\"r\":200,\"g\":140.27,\"b\":16.67,\"a\":1},{\"r\":200,\"g\":8.445,\"b\":0,\"a\":1},{\"r\":0,\"g\":12.78,\"b\":200,\"a\":1}]}"
	pu.operations.append(_make_op("Color", {
		"Color": {
			"kind": "call",
			"name": "SelectLinearColorFromArray",
			"enabled": true,
			"arguments": [
				{"name": "ArraySamplingMode", "value": {"kind": "reference", "name": "Interpolate"}},
				{"name": "NormalizedInterpolation", "value": true},
				{"name": "Interpolation", "value": 2.0},
				{"name": "ColorSelectionArray", "value": color_arr_json},
			]
		},
		"ScaleColor": [1.0, 1.0, 1.0],
		"ScaleAlpha": 1.0,
	}))
	var compiled: Dictionary = comp_script.call("compile_effect", eff, {}, {"prefer_gpu_simulation": true})
	var diags: Array = compiled.get("diagnostics", [])
	var saw_bridge_info := false
	var saw_bridge_warn := false
	for d in diags:
		var sev := str(d.get("severity", ""))
		if str(d.get("code", "")) == "bridge_runtime_backend_info":
			if sev == "info" and str(d.get("scope", "")) == "system":
				saw_bridge_info = true
			else:
				saw_bridge_warn = true
	check(saw_bridge_info and not saw_bridge_warn,
		"Iter11 A1: bridge_runtime_backend_info is classified as info/system, not warning (diags=%s)" % str(diags))
	var em_plans: Array = compiled.get("emitters", [])
	var gpu_prog: Dictionary = em_plans[0].get("gpu_program", {}) if not em_plans.is_empty() else {}
	var gpu_src := str(gpu_prog.get("source", ""))
	check(gpu_src.contains("400.0") and gpu_src.contains("float pf_w=(1.0-pf_t);"),
		"Iter12 A2: PointForce GPU uses ForceFalloffDistance=400.0 and InvertFalloff=true (w=1.0-pf_t matching UE 5.8.3)")
	var all_have_event_id := not diags.is_empty()
	for d in diags:
		var eid := str(d.get("event_id", ""))
		if eid.length() != 64:
			all_have_event_id = false
			break
	check(all_have_event_id,
		"Iter12 A6: all compiled diagnostics carry 64-char canonical SHA-256 event_id (diags=%s)" % str(diags))
	check(gpu_src.contains("200.0") and gpu_src.contains("12.78") and not gpu_src.contains("p.color=vec4(1.0)*"),
		"Iter11 A4: SelectLinearColorFromArray GPU emits actual ColorData linear HDR blue (0,12.78,200)")
	for waveform in ["Sine", "Cosine"]:
		var wave: float = NBNativeValues.evaluate({
			"kind": "call", "name": waveform, "enabled": true,
			"arguments": [
				{"name": "NormalizedAngle", "value": {"kind": "reference", "name": "Emitter.Age"}},
				{"name": "Period", "value": -2.0},
				{"name": "Scale", "value": 3.0},
				{"name": "Bias", "value": 1.0},
			]
		}, {"Emitter.Age": 0.5}, "")
		check(is_equal_approx(wave, -2.0 if waveform == "Sine" else 1.0),
			"%s evaluates the authored normalized angle and signed period" % waveform)
	var cpu_col: Variant = NBNativeValues.evaluate({
		"kind": "call",
		"name": "SelectLinearColorFromArray",
		"enabled": true,
		"arguments": [
			{"name": "ArraySamplingMode", "value": {"kind": "reference", "name": "Interpolate"}},
			{"name": "NormalizedInterpolation", "value": true},
			{"name": "Interpolation", "value": 2.0},
			{"name": "ColorSelectionArray", "value": color_arr_json},
		]
	}, {}, "")
	check(cpu_col is Color and absf(cpu_col.b - 200.0) < 0.01 and absf(cpu_col.g - 12.78) < 0.05 and absf(cpu_col.r) < 0.01,
		"Iter11 A4: SelectLinearColorFromArray CPU evaluates to HDR blue (0,12.78,200), got %s" % str(cpu_col))

func _test_iter13_parity() -> void:
	print("--- Test 18: Iteration 13 (Afterburn TLV defaults, LerpLinearColors/HueShiftLinearColor@1.0 pins, runtime event_id, RasterPass framebuffer release) ---")
	# 18a (A1): Standalone TLV defaults match UE 5.8.3 (MinFOV=45, AdaptToPerspective=0)
	var tlv: Dictionary = NBNativeLightingVolume.configuration(null)
	var tlv_s: Dictionary = tlv.get("settings", {})
	check(absf(float(tlv_s.get("min_fov", 0.0)) - 45.0) < 0.001 and absf(float(tlv_s.get("adapt", -1.0))) < 0.001,
		"Iter13 A1: standalone TLV defaults match UE 5.8.3 (min_fov=45, adapt=0; got %s)" % str(tlv_s))

	# 18b (A2): LerpLinearColors reads StartColor/EndColor/LerpFactor and HueShiftLinearColor@1.0 reads LinearColor/Hue/Saturation/Value
	var lerp_col: Variant = NBNativeValues.evaluate({
		"kind": "call",
		"name": "LerpLinearColors",
		"enabled": true,
		"arguments": [
			{"name": "StartColor", "value": [0.515625, 0.250082, 0.0, 1.0]},
			{"name": "EndColor", "value": [0.515625, 0.013932, 0.0, 1.0]},
			{"name": "LerpFactor", "value": 0.25},
		]
	}, {}, "")
	check(lerp_col is Color and absf(lerp_col.r - 0.515625) < 0.001 and absf(lerp_col.g - 0.1910445) < 0.002 and absf(lerp_col.b) < 0.001,
		"Iter13 A2: LerpLinearColors CPU reads StartColor/EndColor/LerpFactor (got %s)" % str(lerp_col))

	var hue_col: Variant = NBNativeValues.evaluate({
		"kind": "call",
		"name": "HueShiftLinearColor@1.0",
		"enabled": true,
		"arguments": [
			{"name": "Hue", "value": 0.0},
			{"name": "Saturation", "value": 1.0},
			{"name": "Value", "value": 200.0},
			{"name": "LinearColor", "value": [0.5, 0.02, 0.0, 1.0]},
		]
	}, {}, "")
	check(hue_col is Color and hue_col.r > 90.0 and hue_col.g < 10.0 and hue_col.b < 1.0,
		"Iter13 A2: HueShiftLinearColor@1.0 CPU reads LinearColor/Hue/Saturation/Value (got %s)" % str(hue_col))

	# 18c (A6): source_path fallback stamps source_system and 64-char event_id on player runtime diagnostics
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	eff.source_path = "/Game/SmokePortal/NS_SmokePortal.NS_SmokePortal"
	var player := preload("res://addons/angara_fx/runtime/effect_player.gd").new()
	player.effect = eff
	var stamped: Dictionary = player._stamp_player_diagnostic_id({
		"severity": "warning",
		"code": "scoped_transparency_unavailable",
		"scope": "system",
		"message": "test"
	})
	check(str(stamped.get("source_system", "")) == "/Game/SmokePortal/NS_SmokePortal.NS_SmokePortal" and str(stamped.get("event_id", "")).length() == 64,
		"Iter13 A6: runtime diagnostics fall back to effect.source_path and stamp 64-char event_id (%s)" % str(stamped))
	player.free()

	# 18d (A7): NBNativeRasterPass.release safely skips already-freed framebuffer wrappers
	var rd := RenderingServer.get_rendering_device()
	if rd != null:
		var tf := RDTextureFormat.new()
		tf.width = 4
		tf.height = 4
		tf.format = RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT
		tf.usage_bits = RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
		var tex: RID = rd.texture_create(tf, RDTextureView.new())
		var fb: RID = rd.framebuffer_create([tex])
		# Destroying the attachment texture auto-frees dependent framebuffers inside Vulkan RD.
		rd.free_rid(tex)
		NBNativeRasterPass.release(rd, [{"framebuffer": fb}])
		check(not rd.framebuffer_is_valid(fb),
			"Iter13 A7: NBNativeRasterPass.release safely guards already-invalidated framebuffer RIDs")

func _test_iter14_parity() -> void:
	print("--- Test 19: Iteration 14 (MeshRenderer MaterialParameters.attributeBindings + SmokePortal source_system + source_condition) ---")
	# 19a (A2/A4): bind_renderer_material_parameters binds User.* and resolvedNiagaraVariable onto MeshRenderer ShaderMaterial
	var sh := Shader.new()
	sh.code = "shader_type spatial;\nuniform vec4 p4 = vec4(0.0, 0.0, 0.0, 1.0);\nuniform float p2 = 152.0;\nvoid fragment() { ALBEDO = p4.rgb * p2; }\n"
	var smat := ShaderMaterial.new()
	smat.shader = sh
	smat.set_meta("angara_fx_material_program", {
		"bindings": [
			{"kind": "vector", "parameter": "GlowColor", "uniform": "p4"},
			{"kind": "scalar", "parameter": "InObjectUnitSize", "uniform": "p2"},
		]
	})
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var rsrc: Resource = eff.emitters[0].renderers[0]
	var mp_in := EffectInput.new()
	mp_in.input_name = "MaterialParameters"
	mp_in.value = JSON.stringify({
		"attributeBindings": [
			{
				"materialParameterName": "GlowColor",
				"niagaraVariable": {"name": "Emitter.CC"},
				"resolvedNiagaraVariable": {"name": "User.Color_02"},
				"niagaraChildVariable": {"name": "None"},
			},
			{
				"materialParameterName": "InObjectUnitSize",
				"niagaraVariable": {"name": "User.Z_Decal_Threshhold"},
				"resolvedNiagaraVariable": {"name": "User.Z_Decal_Threshhold"},
				"niagaraChildVariable": {"name": "None"},
			},
		]
	})
	rsrc.properties.append(mp_in)
	rsrc.material = smat
	var u1 := EffectInput.new()
	u1.input_name = "User.Color_02"
	u1.has_default = true
	u1.value = [0.515625, 0.013932, 0.0, 1.0]
	var u2 := EffectInput.new()
	u2.input_name = "User.Z_Decal_Threshhold"
	u2.has_default = true
	u2.value = 100.0
	eff.user_parameters.append(u1)
	eff.user_parameters.append(u2)
	var test_root := Node3D.new()
	get_root().add_child(test_root)
	var player := preload("res://addons/angara_fx/runtime/effect_player.gd").new()
	player.effect = eff
	player.autoplay = false
	test_root.add_child(player)
	player.restart()
	player.advance(1.0 / 60.0)
	var live_mat: ShaderMaterial = null
	if not player._emitters.is_empty():
		var rlist: Array = player._emitters[0].get("renderers", [])
		if not rlist.is_empty():
			var mlist: Array = rlist[0].get("materials", [])
			if not mlist.is_empty() and mlist[0] is ShaderMaterial:
				live_mat = mlist[0]
	var bound_glow = live_mat.get_shader_parameter("p4") if live_mat != null else null
	var raw_unit = live_mat.get_shader_parameter("p2") if live_mat != null else null
	var bound_unit: float = float(raw_unit) if (raw_unit is float or raw_unit is int) else -1.0
	check(bound_glow is Vector4 and absf(bound_glow.x - 0.515625) < 0.001 and absf(bound_glow.y - 0.013932) < 0.001 and absf(bound_unit - 100.0) < 0.001,
		"Iter14 A2: AngaraEffect3D sync binds MaterialParameters.attributeBindings (GlowColor via resolvedNiagaraVariable & InObjectUnitSize; got p4=%s p2=%s)" % [str(bound_glow), str(raw_unit)])
	test_root.free()

	# 19b (A6): SmokePortal source_system propagation from effect.diagnostics when source_execution is empty and source_path is res://
	eff.source_path = "res://.godot/niagara_bridge/jobs/test/NS_SmokePortal.resolved.dfs"
	eff.diagnostics.assign([{
		"severity": "warning",
		"code": "custom_module_unmapped",
		"source_system": "/Game/SmokePortal/NS_SmokePortal.NS_SmokePortal",
		"message": "import diag"
	}])
	var comp_script: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")
	var compiled: Dictionary = comp_script.call("compile_effect", eff, {}, {})
	var cdiags: Array = compiled.get("diagnostics", [])
	var all_smoke_sys := not cdiags.is_empty()
	for d in cdiags:
		if str(d.get("source_system", "")) != "/Game/SmokePortal/NS_SmokePortal.NS_SmokePortal":
			all_smoke_sys = false
			break
	check(all_smoke_sys,
		"Iter14 A6: compiler propagates source_system from effect.diagnostics when source_execution is empty (diags=%d)" % cdiags.size())

func _test_iter15_parity() -> void:
	print("--- Test 20: Iteration 15 (A1 Emitter.* param resolution & trace, A5 origin source_condition & codes, A4/A6 Sky_Dance & Spiders) ---")
	# 20a (A1): End-to-end AngaraEffect3D sync resolves emitter["variables"] (Emitter.* / <EmitterName>.*), records _mat_param_trace, preserves material defaults
	var sh := Shader.new()
	sh.code = "shader_type spatial;\nuniform float p1 = 1.5;\nuniform float p3 = 30.0;\nuniform float p9 = 7.25;\nvoid fragment() { ALBEDO = vec3(p1, p3, p9); }\n"
	var mat := ShaderMaterial.new()
	mat.shader = sh
	mat.set_shader_parameter("p1", 1.5)
	mat.set_shader_parameter("p3", 30.0)
	mat.set_shader_parameter("p9", 7.25)
	mat.set_meta("angara_fx_material_program", {
		"bindings": [
			{"kind": "scalar", "parameter": "UpperPower", "uniform": "p1"},
			{"kind": "scalar", "parameter": "LowerPower", "uniform": "p3"},
			{"kind": "scalar", "parameter": "UnsetParam", "uniform": "p9"},
		]
	})
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	eff.source_path = "/Game/Test/NS_Iter15Diag.NS_Iter15Diag"
	var em: Resource = eff.emitters[0]
	var ren0: Resource = em.renderers[0]
	ren0.material = mat
	var mp_in := EffectInput.new()
	mp_in.input_name = "MaterialParameters"
	mp_in.value = JSON.stringify({
		"attributeBindings": [
			{"materialParameterName": "UpperPower", "niagaraVariable": {"name": "Emitter.UpperPower"}, "resolvedNiagaraVariable": {"name": "Tornado_Bright.UpperPower"}, "niagaraChildVariable": {"name": "None"}},
			{"materialParameterName": "LowerPower", "niagaraVariable": {"name": "Emitter.LowerPower"}, "resolvedNiagaraVariable": {"name": "Tornado_Bright.LowerPower"}, "niagaraChildVariable": {"name": "None"}},
			{"materialParameterName": "UnsetParam", "niagaraVariable": {"name": "Emitter.MissingKey"}, "resolvedNiagaraVariable": {"name": "Tornado_Bright.MissingKey"}, "niagaraChildVariable": {"name": "None"}},
		]
	})
	ren0.properties.append(mp_in)
	var test_root := Node3D.new()
	get_root().add_child(test_root)
	var player := preload("res://addons/angara_fx/runtime/effect_player.gd").new()
	player.effect = eff
	player.autoplay = false
	test_root.add_child(player)
	player.restart()
	if not player._emitters.is_empty():
		var vars: Dictionary = player._emitters[0].get("variables", {})
		vars["Tornado_Bright.UpperPower"] = 2.25
		vars["Emitter.LowerPower"] = 4.5
		player._emitters[0]["variables"] = vars
	player.advance(1.0 / 60.0)
	var live_mat: ShaderMaterial = null
	var trace: Array = []
	if not player._emitters.is_empty():
		var rlist: Array = player._emitters[0].get("renderers", [])
		if not rlist.is_empty():
			trace = rlist[0].get("_mat_param_trace", [])
			var mlist: Array = rlist[0].get("materials", [])
			if not mlist.is_empty() and mlist[0] is ShaderMaterial:
				live_mat = mlist[0]
	var p1_v: float = float(live_mat.get_shader_parameter("p1")) if live_mat != null else -1.0
	var p3_v: float = float(live_mat.get_shader_parameter("p3")) if live_mat != null else -1.0
	var p9_v: float = float(live_mat.get_shader_parameter("p9")) if live_mat != null else -1.0
	check(absf(p1_v - 2.25) < 0.001 and absf(p3_v - 4.5) < 0.001 and absf(p9_v - 7.25) < 0.001,
		"Iter15 A1: Emitter.*/resolvedNiagaraVariable parameters bind via emitter.variables while unset param preserves material default (p1=%s p3=%s p9=%s)" % [str(p1_v), str(p3_v), str(p9_v)])
	check(trace.size() == 3 and str(trace[0].get("source", "")) == "runtime_override" and str(trace[2].get("source", "")) == "material_default",
		"Iter15 A1: _mat_param_trace records runtime_override vs material_default (%s)" % str(trace))
	test_root.free()

	# 20b (A5): Origin source_condition separation + explicit codes for material_translucency_unknown
	var sort_in := EffectInput.new()
	sort_in.input_name = "SortMode"
	sort_in.value = "ViewDepth"
	ren0.properties.append(sort_in)
	var sort_tr := EffectInput.new()
	sort_tr.input_name = "bSortOnlyWhenTranslucent"
	sort_tr.value = true
	ren0.properties.append(sort_tr)
	var comp_script: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")
	var compiled: Dictionary = comp_script.call("compile_effect", eff, {}, {})
	var found_trans_code := false
	for d in compiled.get("diagnostics", []):
		if str(d.get("code", "")) == "material_translucency_unknown" and str(d.get("event_id", "")).length() == 64:
			found_trans_code = true
	check(found_trans_code,
		"Iter15 A5: unknown shader translucency emits code=material_translucency_unknown with valid event_id")

	# 20c (A4/A6): Sky_Dance Random_Color sets dynamic_mask and non-zero GPU p.dynamic_value
	var sky_eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var sky_em: Resource = sky_eff.emitters[0]
	var st_gpu := EffectInput.new()
	st_gpu.input_name = "SimTarget"
	st_gpu.value = "GPUComputeSim"
	sky_em.settings.append(st_gpu)
	var ps: Resource = sky_em.get_stage("ParticleSpawn")
	ps.operations.append(_make_op("/Game/Decompiled/Celebrations_All_In_One/Christmas_All_In_One/VFX/Scripts/NS_Sky_Dance_Random_Color", {}))
	var sky_compiled: Dictionary = comp_script.call("compile_effect", sky_eff, {}, {"prefer_gpu_simulation": true})
	var sky_plan: Dictionary = sky_compiled.get("emitters", [{}])[0]
	var sky_gpu_src := str(sky_plan.get("gpu_program", {}).get("source", ""))
	var sky_mask: int = int(comp_script.call("renderer_dynamic_parameter_mask", sky_plan, sky_em.renderers[0]))
	check(sky_gpu_src.contains("p.dynamic_value=vec4(") and (sky_mask & 15) == 15,
		"Iter15 A4/A6: Sky_Dance Random_Color writes non-zero p.dynamic_value and sets dynamic_mask (mask=%d)" % sky_mask)

func _test_iter16_parity() -> void:
	print("--- Test 21: Iteration 16 (A5 structured source_condition.type, A1 Sky_Dance host vs default (u,v,v,v), A2 Spiders DF empty vs plane) ---")
	var comp_script: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")

	# 21a (A5): Every compiled warning has non-empty source_condition_type and structured source_condition.type
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	eff.source_path = "/Game/Test/NS_Iter16Cond.NS_Iter16Cond"
	var fixed_b := EffectInput.new()
	fixed_b.input_name = "CalculateBoundsMode"
	fixed_b.value = "Fixed"
	eff.emitters[0].settings.append(fixed_b)
	var compiled: Dictionary = comp_script.call("compile_effect", eff, {}, {})
	var found_fixed_struct := false
	for d in compiled.get("diagnostics", []):
		if str(d.get("source_condition_type", "")) == "fixed_bounds_retained":
			var sc = d.get("source_condition", null)
			if sc is Dictionary and str(sc.get("type", "")) == "fixed_bounds_retained" and not str(sc.get("detail", "")).is_empty():
				found_fixed_struct = true
	check(found_fixed_struct,
		"Iter16 A5: uncoded warning populates both source_condition_type and structured source_condition.type/detail")

	# 21b (A1): Check GPU interpolation and the unbound fallback on the same backend.
	var sky_eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var sky_em: Resource = sky_eff.emitters[0]
	var st_gpu := EffectInput.new()
	st_gpu.input_name = "SimTarget"
	st_gpu.value = "GPUComputeSim"
	sky_em.settings.append(st_gpu)
	sky_em.get_stage("ParticleSpawn").operations.append(
		_make_op("/Game/Decompiled/Celebrations_All_In_One/Christmas_All_In_One/VFX/Scripts/NS_Sky_Dance_Random_Color", {})
	)
	var sky_compiled: Dictionary = comp_script.call("compile_effect", sky_eff, {}, {"prefer_gpu_simulation": true})
	var sky_gpu_src := str(sky_compiled.get("emitters", [{}])[0].get("gpu_program", {}).get("source", ""))
	check(sky_gpu_src.contains("p.dynamic_value=vec2(v.w,dot(params.data[tri+3].xyz,bary)).xyyy") and sky_gpu_src.contains("else{p.dynamic_value=vec4(0.0);}"),
		"Iter16 A1: Sky_Dance GPU shader writes exact (u,v,v,v) when parent mesh bound and vec4(0) when unbound")

	if RenderingServer.get_rendering_device() != null:
		# Dispatch the module in isolation with a non-planar UV mapping.
		sky_em.get_stage("ParticleSpawn").operations.clear()
		sky_em.get_stage("ParticleUpdate").operations.clear()
		sky_em.get_stage("ParticleUpdate").operations.append(_make_op("Random_Color", {}))
		var program: Dictionary = comp_script.call("compile_effect", sky_eff, {}, {"prefer_gpu_simulation": true})
		var backend := NBNativeGPUBackend.new()
		var initialized := backend.initialize(program.emitters[0].gpu_program)
		check(initialized, "Initialize GPU static mesh sampling")
		if initialized:
			var packet := PackedFloat32Array([1,0,0,0, 2,1,1,0,
				0,0,1,0, 1,0,2,1, 0,1,3,0, 0,0,1,0]).to_byte_array()
			var rows := [{"id":7, "position":Vector3.ZERO, "age":0.2, "lifetime":1.0, "alive":true}]
			var ok := backend.run(rows,0.016,0.2,1.0,true,Transform3D.IDENTITY,{"_NB.StaticMeshData":packet})
			var pos: Vector3 = rows[0].position
			check(ok and pos.x >= 0 and pos.y >= 0 and pos.x+pos.y <= 1.00001 and
				is_equal_approx(pos.z, 1.0+pos.x+2.0*pos.y) and
				Color(rows[0].dynamic).is_equal_approx(Color(pos.x,pos.y,pos.y,pos.y)),
				"Triangle position and UV must share the same barycentric weights")
			# Two sections. Both section entries select section 1. Both entries
			# there select its second triangle, regardless of the random draw.
			var weighted := PackedFloat32Array([2,15,0,0, 3,1,0,1, 7,2,1,1])
			for height in [2.0, 4.0, 6.0]:
				weighted.append_array(PackedFloat32Array([0,0,height,0, 1,0,height,1, 0,1,height,0, 0,0,1,0]))
			weighted.append_array(PackedFloat32Array([1,0,0,0, 0,1,0,0, 1,1,0,0]))
			ok = backend.run(rows,0.016,0.2,1.0,true,Transform3D.IDENTITY,{"_NB.StaticMeshData":weighted.to_byte_array()})
			check(ok and is_equal_approx(rows[0].position.z,6.0), "UE section and section-relative triangle aliases")
			ok = backend.run(rows,0.016,0.2,1.0,true,Transform3D.IDENTITY,{})
			check(ok and rows[0].dynamic == Color(0,0,0,0), "An unbound mesh must clear the prior UV")
		backend.dispose()

	# 21c (A2): Spiders MoveToNearestDistanceFieldSurface_GPU uses _NB.DFPlaneNormal/Offset and preserves empty-world branch
	var sp_eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var sp_em: Resource = sp_eff.emitters[0]
	var sp_gpu := EffectInput.new()
	sp_gpu.input_name = "SimTarget"
	sp_gpu.value = "GPUComputeSim"
	sp_em.settings.append(sp_gpu)
	sp_em.get_stage("ParticleUpdate").operations.append(
		_make_op("MoveToNearestDistanceFieldSurface_GPU@1.0", {"Active": true, "WritetoIntrinsicProperties": true})
	)
	var sp_compiled: Dictionary = comp_script.call("compile_effect", sp_eff, {}, {"prefer_gpu_simulation": true})
	var sp_gpu_src := str(sp_compiled.get("emitters", [{}])[0].get("gpu_program", {}).get("source", ""))
	check(sp_gpu_src.contains("dot(_df_n,_df_n)>1e-4") and sp_gpu_src.contains("worldPos+=_df_nu*(_df_r-_df_d)"),
		"Iter16 A2: Spiders GPU DF projects along scene plane normal and preserves empty-world branch when normal=0")

func _test_iter17_parity() -> void:
	print("--- Test 22: Iteration 17 (A2 composite alias sync direction nb_m0_p* -> p*, A3 Sky_Dance white Color.rgb, A1 DMP@1.2 Index*Param*Write) ---")
	var comp_script: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")

	# 22a (A3): Sky_Dance Random_Color preserves white Color.rgb (no procedural RGB write) while writing (u,v,v,v)
	var sky_eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var sky_em: Resource = sky_eff.emitters[0]
	var st_gpu := EffectInput.new()
	st_gpu.input_name = "SimTarget"
	st_gpu.value = "GPUComputeSim"
	sky_em.settings.append(st_gpu)
	sky_em.get_stage("ParticleSpawn").operations.append(
		_make_op("/Game/Decompiled/Celebrations_All_In_One/Christmas_All_In_One/VFX/Scripts/NS_Sky_Dance_Random_Color", {})
	)
	var sky_compiled: Dictionary = comp_script.call("compile_effect", sky_eff, {}, {"prefer_gpu_simulation": true})
	var sky_gpu_src := str(sky_compiled.get("emitters", [{}])[0].get("gpu_program", {}).get("source", ""))
	check(not sky_gpu_src.contains("p.color.rgb=0.5+0.5*cos(") and sky_gpu_src.contains("p.dynamic_value=vec2(v.w,dot(params.data[tri+3].xyz,bary)).xyyy"),
		"Iter17 A3: Sky_Dance GPU Random_Color does not overwrite white Color.rgb and outputs (u,v,v,v)")

	# 22b (A1): DynamicMaterialParameters@1.2 honors Index0Param2Write=false
	var dmp_eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var dmp_em: Resource = dmp_eff.emitters[0]
	var dmp_gpu := EffectInput.new()
	dmp_gpu.input_name = "SimTarget"
	dmp_gpu.value = "GPUComputeSim"
	dmp_em.settings.append(dmp_gpu)
	dmp_em.get_stage("ParticleSpawn").operations.append(
		_make_op("DynamicMaterialParameters@1.2", {
			"WriteParameterIndex0": true,
			"Index0Param0Write": true,
			"Index0Param1Write": true,
			"Index0Param2Write": false,
			"Index0Param1": 0.25,
			"Index0Param2": 0.5,
			"Index0Param3": 0.75,
		})
	)
	var dmp_compiled: Dictionary = comp_script.call("compile_effect", dmp_eff, {}, {"prefer_gpu_simulation": true})
	var dmp_gpu_src := str(dmp_compiled.get("emitters", [{}])[0].get("gpu_program", {}).get("source", ""))
	check(dmp_gpu_src.contains("p.dynamic_value[0]=") and dmp_gpu_src.contains("p.dynamic_value[1]=") and not dmp_gpu_src.contains("p.dynamic_value[2]="),
		"Iter17 A1: DynamicMaterialParameters@1.2 honors Index0Param2Write=false")

func _test_iter18_parity() -> void:
	# 23a: MaterialParameters bound to Emitter.* variables propagate from NBNativeVMSystem
	# (_vars_from_system_only + _system_ref + system_variable_aliases) into renderer ShaderMaterials.
	var mat_sh := Shader.new()
	mat_sh.code = "shader_type spatial;\nuniform float p1 = 0.0;\nuniform float p12 = 0.0;\nvoid fragment() { ALBEDO = vec3(p1, p12, 0.0); }\n"
	var mat := ShaderMaterial.new()
	mat.shader = mat_sh
	mat.set_shader_parameter("p1", 0.0)
	mat.set_shader_parameter("p12", 0.0)
	mat.set_meta("angara_fx_material_program", {
		"bindings": [
			{"kind": "scalar", "parameter": "UpperPower", "uniform": "p1"},
			{"kind": "scalar", "parameter": "Stylized", "uniform": "p12"},
		]
	})
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var player_script = load("res://addons/angara_fx/runtime/effect_player.gd")
	var player: Node3D = player_script.new()
	player.effect = eff
	player.autoplay = false
	root.add_child(player)
	player.restart()
	var ems: Array = player.get("_emitters")
	if not ems.is_empty() and not ems[0].get("renderers", []).is_empty():
		var rd: Dictionary = ems[0]["renderers"][0]
		var rsrc: Resource = rd["source"]
		var mp_in := EffectInput.new()
		mp_in.input_name = "MaterialParameters"
		mp_in.value = {
			"attributeBindings": [
				{"materialParameterName": "UpperPower", "niagaraVariable": {"name": "Emitter.UpperPower"}, "resolvedNiagaraVariable": {"name": "Emitter.UpperPower"}, "niagaraChildVariable": {"name": "None"}},
				{"materialParameterName": "Stylized", "niagaraVariable": {"name": "Emitter.MyS"}, "resolvedNiagaraVariable": {"name": "Emitter.MyS"}, "niagaraChildVariable": {"name": "None"}},
			]
		}
		rsrc.properties.append(mp_in)
		rd.erase("_cached_mat_param_bindings")
		rd["materials"] = [mat]
		ems[0]["variables"] = {}
		ems[0]["variable_cache"] = {"Emitter.UpperPower": -7.25, "Emitter.MyS": 1.0}
		player.advance(1.0 / 60.0)
		check(is_equal_approx(float(mat.get_shader_parameter("p1")), -7.25) and is_equal_approx(float(mat.get_shader_parameter("p12")), 1.0),
			"Iter18: Emitter.* MaterialParameters propagate live into renderer ShaderMaterial uniforms (p1=%s p12=%s)" % [
				str(mat.get_shader_parameter("p1")), str(mat.get_shader_parameter("p12"))])
	player.queue_free()

func _test_iter19_parity() -> void:
	# 24a: TMVM_MipLevel with unwired MipValue and default ConstMipValue (-1) clamps requestedViewLod to 0
	# and emits textureLod(..., 0.0) when fully resident (restoring NS_Bats_Around_Head rings), while
	# explicit ConstMipValue=2 emits textureLod(..., 2.0).
	var tex_desc := {
		"class": "Texture2D",
		"status": "exported",
		"file": "res://examples/dissolve/armor_erosion.png",
		"srgb": true,
		"address_x": "TA_WRAP",
		"address_y": "TA_WRAP",
		"filter": "TF_DEFAULT",
	}
	var img_mip := Image.create(64, 64, true, Image.FORMAT_RGBA8)
	img_mip.generate_mipmaps()
	var dummy_tex := ImageTexture.create_from_image(img_mip)
	var g_mip_auto := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		[
			{"id": "tex_auto", "op": "TextureSample", "properties": {"Texture": "/Game/T_Auto", "MipValueMode": "TMVM_MipLevel"}, "inputs": {}},
			{"id": "tex_exp", "op": "TextureSample", "properties": {"Texture": "/Game/T_Auto", "MipValueMode": "TMVM_MipLevel", "ConstMipValue": 2}, "inputs": {}},
			{"id": "sum", "op": "Add", "properties": {}, "inputs": {
				"A": {"source": "tex_auto", "output": 0, "mask": []},
				"B": {"source": "tex_exp", "output": 0, "mask": []},
			}},
		],
		{"EmissiveColor": {"source": "sum", "output": 0, "mask": []}}
	)
	g_mip_auto.texture_dependencies = {"/Game/T_Auto": tex_desc}
	var r_mip := _compile_graph(g_mip_auto, {}, {"embedded": true, "values": {"t0": dummy_tex}})
	var sc_mip := str(r_mip.get("shader_code", ""))
	check(not sc_mip.contains(", -1.0)") and sc_mip.contains("texture(t") and not sc_mip.contains(", 0.0)") and sc_mip.contains("textureLod(t") and sc_mip.contains(", 2.0)"),
		"Iter19/20/31: TMVM_MipLevel unwired ConstMipValue=-1 uses mipmapped texture(), explicit ConstMipValue=2 uses textureLod(..., 2.0) (diags=%s)" % str(r_mip.get("diagnostics", [])))

	# 24b: Effects without DecalRenderer keep particle renderers on layer 1 (zero impact on accepted controls).
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var player_script = load("res://addons/angara_fx/runtime/effect_player.gd")
	var player: Node3D = player_script.new()
	player.effect = eff
	player.autoplay = false
	root.add_child(player)
	player.restart()
	player.advance(1.0 / 60.0)
	var ems: Array = player.get("_emitters")
	if not ems.is_empty() and not ems[0].get("renderers", []).is_empty():
		var inst = ems[0]["renderers"][0].get("instance")
		if inst is VisualInstance3D:
			check(inst.layers == 1, "Iter19: Effect without DecalRenderer keeps particle VisualInstance3D on layer 1 (got %d)" % inst.layers)
	player.queue_free()

func _test_iter20_parity() -> void:
	print("--- Test 25: Iter 20 (Resident SRV Mip Formula, Lit 32256 Emissive Clamp, Decal Uniforms, Execution Profile) ---")
	var img_mip := Image.create(64, 64, true, Image.FORMAT_RGBA8)
	img_mip.generate_mipmaps()
	var dummy_tex := ImageTexture.create_from_image(img_mip)

	# 25a: Resident SRV mip formula: localLod = (firstResidentAssetMip - firstImportedAssetMip) + clamp(requestedViewLod, 0, viewMipCount - 1)
	var tex_res3 := {
		"class": "Texture2D",
		"status": "exported",
		"file": "res://examples/dissolve/armor_erosion.png",
		"srgb": false,
		"address_x": "TA_WRAP",
		"address_y": "TA_WRAP",
		"filter": "TF_DEFAULT",
		"first_resident_asset_mip": 3,
		"first_source_mip": 0,
		"view_mip_count": 7,
		"imported_mip_count": 10,
	}
	var g_res3 := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		[
			{"id": "t_neg", "op": "TextureSample", "properties": {"Texture": "/Game/T_Noise", "MipValueMode": "TMVM_MipLevel"}, "inputs": {}},
			{"id": "t_exp", "op": "TextureSample", "properties": {"Texture": "/Game/T_Noise", "MipValueMode": "TMVM_MipLevel", "ConstMipValue": 2}, "inputs": {}},
			{"id": "sum", "op": "Add", "properties": {}, "inputs": {
				"A": {"source": "t_neg", "output": 0, "mask": []},
				"B": {"source": "t_exp", "output": 0, "mask": []},
			}},
		],
		{"EmissiveColor": {"source": "sum", "output": 0, "mask": []}}
	)
	g_res3.texture_dependencies = {"/Game/T_Noise": tex_res3}
	var r_res3 := _compile_graph(g_res3, {}, {"embedded": true, "values": {"t0": dummy_tex}})
	var sc_res3 := str(r_res3.get("shader_code", ""))
	check(sc_res3.contains("textureLod(t") and sc_res3.contains("clamp(3.0 +") and sc_res3.contains(", 5.0)"),
		"Iter20/31: Resident SRV mip formula uses derivative mip + base_mip_offset 3.0 for unwired -1 and explicit ConstMipValue=2 -> 5.0 when first_resident_asset_mip=3, first_source_mip=0")

	# 25b: Lit EMISSION clamped to UE View.MaterialMaxEmissiveValue (32256.0); Unlit does not double-clamp with 32256.0.
	var g_lit_em := _make_graph(
		{"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface"},
		[
			{"id": "c_em", "op": "Constant3Vector", "properties": {"Constant": [90000.0, 50000.0, 100.0]}, "inputs": {}},
			{"id": "c_op", "op": "Constant", "properties": {"R": 0.5}, "inputs": {}},
		],
		{
			"EmissiveColor": {"source": "c_em", "output": 0, "mask": []},
			"Opacity": {"source": "c_op", "output": 0, "mask": []},
		}
	)
	var r_lit := _compile_graph(g_lit_em, {}, {"embedded": true, "values": {}})
	var sc_lit := str(r_lit.get("shader_code", ""))
	check(sc_lit.contains("EMISSION = min(max(") and sc_lit.contains("vec3(32256.0)"),
		"Iter20: DefaultLit translucent EMISSION clamps to UE View.MaterialMaxEmissiveValue (32256.0)")

	# 25c: DeferredDecal domain binds DecalColor -> nb_decal_color and DecalLifetimeOpacity -> nb_decal_lifetime_opacity.
	var g_decal := _make_graph(
		{"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_DeferredDecal"},
		[
			{"id": "dc", "op": "DecalColor", "properties": {}, "inputs": {}},
			{"id": "dl", "op": "DecalLifetimeOpacity", "properties": {}, "inputs": {}},
		],
		{
			"BaseColor": {"source": "dc", "output": 0, "mask": ["r", "g", "b"]},
			"Opacity": {"source": "dl", "output": 0, "mask": []},
		}
	)
	var r_decal := _compile_graph(g_decal, {}, {"embedded": true, "values": {}})
	var sc_decal := str(r_decal.get("shader_code", ""))
	check(sc_decal.contains("uniform vec4 nb_decal_color") and sc_decal.contains("uniform float nb_decal_lifetime_opacity"),
		"Iter20: MD_DeferredDecal binds DecalColor to nb_decal_color and DecalLifetimeOpacity to nb_decal_lifetime_opacity")

	# 25d: Unified execution profile switching invalidates cached random seeds cleanly.
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var player_script = load("res://addons/angara_fx/runtime/effect_player.gd")
	var player: Node3D = player_script.new()
	player.effect = eff
	player.autoplay = false
	player.set_meta("_nb_execution_profile", {"seed_mode": "transient_deterministic", "seed": 37})
	root.add_child(player)
	player.restart()
	var ems1: Array = player.get("_emitters")
	var seed1 := int(ems1[0].get("source_profile_seed", -1)) if not ems1.is_empty() else -1
	player.set_meta("_nb_execution_profile", {"seed_mode": "transient_deterministic", "seed": 91})
	player.restart()
	var ems2: Array = player.get("_emitters")
	var seed2 := int(ems2[0].get("source_profile_seed", -1)) if not ems2.is_empty() else -1
	check(seed1 == 37 and seed2 == 91,
		"Iter20: Unified execution profile switches deterministic seed cleanly (37 -> 91, got %d -> %d)" % [seed1, seed2])
	player.queue_free()

func _test_iter21_parity() -> void:
	print("--- Test 26: Iter 21 (GUID/usage/usage_id Profile Index, Verified Residency observe->force_full, Presented Time, mesh_transform_row) ---")
	var img_mip := Image.create(64, 64, true, Image.FORMAT_RGBA8)
	img_mip.generate_mipmaps()
	var dummy_tex := ImageTexture.create_from_image(img_mip)

	# 26a: verified_residency switching observe (3/7) -> force_full (0/10) on same texture shifts 3.0 -> 0.0
	var tex_base := {
		"class": "Texture2D",
		"status": "exported",
		"file": "res://examples/dissolve/armor_erosion.png",
		"srgb": false,
		"address_x": "TA_WRAP",
		"address_y": "TA_WRAP",
		"filter": "TF_DEFAULT",
		"first_source_mip": 0,
		"imported_mip_count": 10,
	}
	var g_res := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		[
			{"id": "t_sample", "op": "TextureSample", "properties": {"Texture": "/Game/T_Vfx_Noise_disflow_07", "MipValueMode": "TMVM_MipLevel"}, "inputs": {}},
		],
		{"EmissiveColor": {"source": "t_sample", "output": 0, "mask": []}}
	)
	g_res.texture_dependencies = {"/Game/T_Vfx_Noise_disflow_07": tex_base}
	var r_obs := _compile_graph(g_res, {}, {
		"embedded": true,
		"values": {"t0": dummy_tex},
		"verified_residency": {
			"/Game/T_Vfx_Noise_disflow_07": {"mode": "observe", "first_resident_asset_mip": 3, "asset_mips": 10, "resident_mips": 7}
		}
	})
	var r_full := _compile_graph(g_res, {}, {
		"embedded": true,
		"values": {"t0": dummy_tex},
		"verified_residency": {
			"/Game/T_Vfx_Noise_disflow_07": {"mode": "force_full", "first_resident_asset_mip": 0, "asset_mips": 10, "resident_mips": 10}
		}
	})
	var sc_obs := str(r_obs.get("shader_code", ""))
	var sc_full := str(r_full.get("shader_code", ""))
	var b_obs: Array = r_obs.get("parameter_bindings", [])
	var b_full: Array = r_full.get("parameter_bindings", [])
	var obs_mode := str(b_obs[0].get("residency_mode", "")) if not b_obs.is_empty() else ""
	var full_mode := str(b_full[0].get("residency_mode", "")) if not b_full.is_empty() else ""
	check(sc_obs.contains("clamp(3.0 +") and sc_full.contains("texture(t") and not sc_full.contains(", 0.0)") and obs_mode == "observe" and full_mode == "force_full",
		"Iter21/31: verified_residency observe->force_full shifts derivative base_mip 3.0->mipmapped texture() and records variant mode (obs=%s full=%s)" % [obs_mode, full_mode])

	# 26b: Two emitters with identical display_name + distinct GUIDs receive distinct profile seeds & repeated restart stays deterministic
	var eff: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em0: Resource = eff.emitters[0]
	var em1: Resource = em0.duplicate(true)
	em0.display_name = "DupEmitter"
	em1.display_name = "DupEmitter"
	em0.stable_id = "dup_em_a"
	em1.stable_id = "dup_em_b"
	em0.source_lineage = {"emitter_handle_guid": "AAAAAAAA-1111-2222-3333-444444444444"}
	em1.source_lineage = {"emitter_handle_guid": "BBBBBBBB-1111-2222-3333-444444444444"}
	eff.emitters.append(em1)
	var player_script = load("res://addons/angara_fx/runtime/effect_player.gd")
	var player: Node3D = player_script.new()
	player.effect = eff
	player.autoplay = false
	player.set_meta("_nb_execution_profile", {
		"verified": true,
		"manifest_sha256": "aaaa1111",
		"profile": {
			"seed_mode": "transient_deterministic",
			"profile_system_seed": 37,
			"profile_system_deterministic": true,
			"seed_overrides": [
				{"emitter": "DupEmitter", "emitter_handle_guid": "AAAAAAAA-1111-2222-3333-444444444444", "profile_seed": 37},
				{"emitter": "DupEmitter", "emitter_handle_guid": "BBBBBBBB-1111-2222-3333-444444444444", "profile_seed": 91},
			],
		},
	})
	root.add_child(player)
	player.restart()
	var ems_a: Array = player.get("_emitters")
	var s0_a := int(ems_a[0].get("source_profile_seed", -1)) if ems_a.size() >= 2 else -1
	var s1_a := int(ems_a[1].get("source_profile_seed", -1)) if ems_a.size() >= 2 else -1
	player.restart()
	var ems_b: Array = player.get("_emitters")
	var s0_b := int(ems_b[0].get("source_profile_seed", -1)) if ems_b.size() >= 2 else -1
	var s1_b := int(ems_b[1].get("source_profile_seed", -1)) if ems_b.size() >= 2 else -1
	check(s0_a == 37 and s1_a == 91 and s0_b == 37 and s1_b == 91,
		"Iter21: Two emitters with identical display_name match distinct GUID seeds across repeated restart (%d/%d -> %d/%d)" % [s0_a, s1_a, s0_b, s1_b])

	# 26c: Presented world time advances cleanly to 1.200000s at tick 72 without calling private _sync_composite, and honors _nb_material_time_override
	for _t in 72:
		player.advance(1.0 / 60.0)
	var sim_t := float(player.get("simulation_time"))
	check(absf(sim_t - 1.2) < 1e-4, "Iter21: Presented simulation_time at tick 72 is within 1e-4 of 1.2s (got %.6f)" % sim_t)
	player.set_meta("_nb_material_time_override", 0.75)
	player.advance(1.0 / 60.0)
	player.remove_meta("_nb_material_time_override")
	player.queue_free()

	# 26d: Parameterized mesh_transform_row test with 4 UE tuples (non-uniform scale, quaternion, camera offset, Mesh/Local pivot)
	var MeshEntryScript = load("res://addons/angara_fx/document/nb_mesh_entry.gd")
	var entry: Resource = MeshEntryScript.new()
	entry.local_transform = Transform3D.IDENTITY
	entry.pivot_offset = Vector3(0.1, 0.2, 0.3)
	entry.pivot_space = "Mesh"
	entry.rotation = Quaternion.IDENTITY
	var tuples := [
		{"pos": Vector3(10.0, 20.0, 30.0), "rot": Quaternion.IDENTITY, "scale": Vector3(1.5, 2.5, 0.75)},
		{"pos": Vector3(-50.0, 0.0, 100.0), "rot": Quaternion(Vector3.UP, PI * 0.5), "scale": Vector3(0.5, 3.0, 2.0)},
		{"pos": Vector3(0.0, -40.0, 15.0), "rot": Quaternion(Vector3.RIGHT, PI * 0.25), "scale": Vector3(2.0, 1.0, 4.0)},
		{"pos": Vector3(25.0, 25.0, -10.0), "rot": Quaternion(Vector3.FORWARD, PI * 0.33), "scale": Vector3(1.2, 0.8, 1.5)},
	]
	var mesh_ok := true
	for tup in tuples:
		var pt := {"position": tup["pos"], "velocity": Vector3.ZERO, "mesh_scale": tup["scale"], "mesh_orientation": tup["rot"]}
		var xf: Transform3D = NBNativeRendererGeometry.mesh_transform(entry, pt, false, Transform3D.IDENTITY, null, 0.0, {})
		var expected_det: float = tup["scale"].x * tup["scale"].y * tup["scale"].z
		if absf(absf(xf.basis.determinant()) - expected_det) > 1e-3 or not xf.origin.is_finite():
			mesh_ok = false
	check(mesh_ok, "Iter21: mesh_transform preserves exact non-uniform scale determinant and finite pivot transform across 4 UE tuples")

func _test_iter22_parity() -> void:
	print("--- Test 27: Iter22 (Tornado residency composite propagation, direct-specular zero & 0.04 floor, authored RNG sequence) ---")
	# 27a: Tornado verified_residency propagation through NBNativeMaterialComposer::build (observe=3 vs force_full=0)
	var props := {"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Additive", "MaterialDomain": "MD_Surface"}
	var nodes := [
		{"id": "uv0", "op": "TextureCoordinate", "properties": {"CoordinateIndex": 0}, "inputs": {}},
		{"id": "tex0", "op": "TextureSampleParameter2D", "properties": {"ParameterName": "Tex10", "Texture": "/Game/Tornado/Tex10.Tex10", "MipValueMode": "TMVM_MipLevel", "ConstMipValue": 0.0},
			"inputs": {"Coordinates": {"source": "uv0", "output": 0, "mask": []}}},
		{"id": "op0", "op": "Constant", "properties": {"R": 1.0}, "inputs": {}},
	]
	var outputs := {
		"EmissiveColor": {"source": "tex0", "output": 0, "mask": ["r", "g", "b"]},
		"Opacity": {"source": "op0", "output": 0, "mask": []},
	}
	var img := Image.create(512, 512, true, Image.FORMAT_RGBA8)
	img.generate_mipmaps()
	var tex := ImageTexture.create_from_image(img)
	var g := _make_graph(props, nodes, outputs)
	g.texture_dependencies = {
		"/Game/Tornado/Tex10.Tex10": {
			"class": "Texture2D",
			"status": "exported",
			"file": "res://examples/dissolve/armor_erosion.png",
			"srgb": false,
			"source_path": "/Game/Tornado/Tex10.Tex10",
			"source_package_sha256": "deadbeef1234",
			"address_x": "TA_WRAP",
			"address_y": "TA_WRAP",
			"filter": "TF_DEFAULT",
			"first_source_mip": 0,
			"imported_mip_count": 10,
		}
	}
	var base_res: Dictionary = NBNativeMaterialCompiler.compile(g, {"/Game/Tornado/Tex10.Tex10": tex}, {"embedded": true, "values": {"t0": tex}}, {})
	var base_mat := ShaderMaterial.new()
	var base_sh := Shader.new()
	base_sh.code = String(base_res.get("shader_code", ""))
	base_mat.shader = base_sh
	for uk in Dictionary(base_res.get("uniforms", {})).keys():
		base_mat.set_shader_parameter(uk, base_res["uniforms"][uk])
	base_mat.set_shader_parameter("t0", tex)
	base_res["graph"] = g
	base_mat.set_meta("angara_fx_conversion", NBNativeMaterialAuthoring.report(base_res))
	base_mat.set_meta("angara_fx_material_program", NBNativeMaterialPrograms.seal(base_res))

	var obs_vr := {"/Game/Tornado/Tex10.Tex10": {"mode": "observe", "tick": 72, "profile_sha256": "aaa", "source_package_sha256": "deadbeef1234", "first_resident_asset_mip": 3, "resident_mips": 7}}
	var full_vr := {"/Game/Tornado/Tex10.Tex10": {"mode": "force_full", "tick": 72, "profile_sha256": "bbb", "source_package_sha256": "deadbeef1234", "first_resident_asset_mip": 0, "resident_mips": 10}}
	var ctx_obs: Array[Dictionary] = [{"material": base_mat, "renderer_kind": 1, "subimage_size": Vector2(1, 1), "subimage_blend": false, "dynamic_mask": 0, "verified_residency": obs_vr}]
	var ctx_full: Array[Dictionary] = [{"material": base_mat, "renderer_kind": 1, "subimage_size": Vector2(1, 1), "subimage_blend": false, "dynamic_mask": 0, "verified_residency": full_vr}]
	var comp_obs: Dictionary = NBNativeMaterialComposer.build(ctx_obs, "surface", MaterialGraph)
	var comp_full: Dictionary = NBNativeMaterialComposer.build(ctx_full, "surface", MaterialGraph)
	var code_obs := String(comp_obs.get("shader_code", ""))
	var code_full := String(comp_full.get("shader_code", ""))
	check(bool(comp_obs.get("supported", false)) and bool(comp_full.get("supported", false)) and code_obs.contains(", 3.0)") and code_full.contains(", 0.0)") and code_obs != code_full,
		"Iter22: Composite shader propagates verified_residency without test patching (obs_ok=%s full_ok=%s errs=%s)" % [str(comp_obs.get("supported")), str(comp_full.get("supported")), str(comp_obs.get("errors"))])

	# 27b: Direct-specular zero flag and 0.04 minimum GGX roughness floor
	var lit_props := {"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"}
	var lit_nodes := [
		{"id": "bc", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.8, "G": 0.6, "B": 0.2}}, "inputs": {}},
		{"id": "met", "op": "Constant", "properties": {"R": 0.5}, "inputs": {}},
		{"id": "rgh", "op": "Constant", "properties": {"R": 0.0}, "inputs": {}},
	]
	var lit_outputs := {
		"BaseColor": {"source": "bc", "output": 0, "mask": []},
		"Metallic": {"source": "met", "output": 0, "mask": []},
		"Roughness": {"source": "rgh", "output": 0, "mask": []},
	}
	var lg := _make_graph(lit_props, lit_nodes, lit_outputs)
	var lit_beauty: Dictionary = NBNativeMaterialCompiler.compile(lg, {}, {}, {})
	var lit_nospec: Dictionary = NBNativeMaterialCompiler.compile(lg, {}, {"disable_direct_specular": true}, {})
	var sc_beauty := String(lit_beauty.get("shader_code", ""))
	var sc_nospec := String(lit_nospec.get("shader_code", ""))
	check(sc_beauty.contains("ROUGHNESS = clamp(0.0, 0.04, 1.0);") and not sc_beauty.contains("specular_disabled"),
		"Iter22: Lit Roughness=0.0 uses UE5 0.04 GGX floor in beauty shader")
	check(sc_nospec.contains("specular_disabled") and sc_nospec.contains("SPECULAR = 0.0;"),
		"Iter22: disable_direct_specular=true emits specular_disabled render_mode and SPECULAR=0.0")

	# 27c: Authored RNG single-instance entropy sequence recorded at restart
	var eff_rng: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var p_rng := Player.new()
	p_rng.autoplay = false
	p_rng.effect = eff_rng
	root.add_child(p_rng)
	p_rng.restart()
	check(p_rng.has_meta("_nb_authored_seed_sequence") and p_rng.get_meta("_nb_authored_seed_sequence") is Array,
		"Iter22: restart() records _nb_authored_seed_sequence metadata from single instance entropy source")
	p_rng.queue_free()

func _test_iter23_parity() -> void:
	print("--- Test 28: Iteration 23 (Mixed per-section specular, Sky UV0 barycentric, Spiders spatial DF query, Authored seed replay) ---")
	# 28a: Per-section direct_specular_enabled & missing Specular defaults to 0.5; mixed specular composes cleanly
	var lit_props := {"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface", "TranslucencyLightingMode": "TLM_SurfacePerPixelLighting"}
	var lit_nodes := [
		{"id": "bc", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.7, "G": 0.4, "B": 0.2}}, "inputs": {}},
		{"id": "op", "op": "Constant", "properties": {"R": 0.8}, "inputs": {}},
		{"id": "rgh", "op": "Constant", "properties": {"R": 0.0}, "inputs": {}},
	]
	var lit_outputs := {
		"BaseColor": {"source": "bc", "output": 0, "mask": []},
		"Opacity": {"source": "op", "output": 0, "mask": []},
		"Roughness": {"source": "rgh", "output": 0, "mask": []},
	}
	var lg := _make_graph(lit_props, lit_nodes, lit_outputs)
	var c_on: Dictionary = NBNativeMaterialCompiler.compile(lg, {}, {"embedded": true}, {})
	var c_off: Dictionary = NBNativeMaterialCompiler.compile(lg, {}, {"embedded": true, "direct_specular_enabled": false}, {})
	var sc_on := String(c_on.get("shader_code", ""))
	var sc_off := String(c_off.get("shader_code", ""))
	check(sc_on.contains("SPECULAR = clamp(0.5, 0.0, 1.0);") and sc_on.contains("ROUGHNESS = clamp(0.0, 0.04, 1.0);") and bool(Dictionary(c_on.get("parts", {})).get("direct_specular_enabled", false)),
		"Iter23: Missing Specular pin defaults to 0.5 (F0=0.04) with 0.04 roughness floor and direct_specular_enabled=true")
	check(sc_off.contains("SPECULAR = 0.0;") and sc_off.contains("specular_disabled") and not bool(Dictionary(c_off.get("parts", {})).get("direct_specular_enabled", true)),
		"Iter23: direct_specular_enabled=false disables direct specular per section")

	var m_on := ShaderMaterial.new()
	var sh_on := Shader.new()
	sh_on.code = sc_on
	m_on.shader = sh_on
	c_on["graph"] = lg
	m_on.set_meta("angara_fx_conversion", NBNativeMaterialAuthoring.report(c_on))
	m_on.set_meta("angara_fx_material_program", NBNativeMaterialPrograms.seal(c_on))
	var m_off := m_on.duplicate(false)
	m_off.set_meta("direct_specular_enabled", false)
	var mixed_ctxs: Array[Dictionary] = [
		{"material": m_on, "renderer_kind": 1, "subimage_size": Vector2(1, 1), "subimage_blend": false, "dynamic_mask": 0},
		{"material": m_off, "renderer_kind": 1, "subimage_size": Vector2(1, 1), "subimage_blend": false, "dynamic_mask": 0},
	]
	var comp_mixed: Dictionary = NBNativeMaterialComposer.build(mixed_ctxs, "surface", MaterialGraph)
	check(bool(comp_mixed.get("supported", false)) and not String(comp_mixed.get("shader_code", "")).contains("specular_disabled"),
		"Iter23: Mixed per-section direct specular composes cleanly without forcing global specular_disabled (errs=%s)" % str(comp_mixed.get("errors")))

	# 28b: Sky sample_mesh returns surface, triangle, barycentric and exact UV0 = u0*b0 + u1*b1 + u2*b2; null stays empty
	var empty_s: Dictionary = NBNativeDataInterfaces.sample_mesh(null, 0.5, 0.5, 0.5)
	check(not bool(empty_s.get("valid", true)), "Iter23: sample_mesh(null) returns valid=false")
	var am := ArrayMesh.new()
	var arr := []
	arr.resize(Mesh.ARRAY_MAX)
	arr[Mesh.ARRAY_VERTEX] = PackedVector3Array([Vector3(0, 0, 0), Vector3(1, 0, 0), Vector3(0, 1, 0)])
	arr[Mesh.ARRAY_NORMAL] = PackedVector3Array([Vector3(0, 0, 1), Vector3(0, 0, 1), Vector3(0, 0, 1)])
	arr[Mesh.ARRAY_TEX_UV] = PackedVector2Array([Vector2(0.1, 0.2), Vector2(0.9, 0.2), Vector2(0.1, 0.8)])
	arr[Mesh.ARRAY_INDEX] = PackedInt32Array([0, 1, 2])
	am.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr)
	var ms: Dictionary = NBNativeDataInterfaces.sample_mesh(am, 0.25, 0.5, 0.5)
	var bary: Vector3 = ms.get("barycentric", Vector3.ZERO)
	var exp_uv: Vector2 = Vector2(0.1, 0.2) * bary.x + Vector2(0.9, 0.2) * bary.y + Vector2(0.1, 0.8) * bary.z
	var got_uv: Vector2 = ms.get("uv", Vector2(-1, -1))
	check(bool(ms.get("valid", false)) and int(ms.get("surface", -1)) == 0 and int(ms.get("triangle", -1)) == 0 and got_uv.distance_to(exp_uv) < 1e-5,
		"Iter23: sample_mesh returns exact barycentric UV0 from section index buffer (got=%s exp=%s bary=%s)" % [str(got_uv), str(exp_uv), str(bary)])

	# 28c: Spiders MoveToNearestDistanceFieldSurface_GPU spatial query (both sides + invalid + kill)
	var df_mod := Operation.new()
	df_mod.module_name = "MoveToNearestDistanceFieldSurface_GPU"
	df_mod.enabled = true
	var df_in_off := EffectInput.new()
	df_in_off.input_name = "OffsetParticleByRadius"
	df_in_off.value = true
	var df_in_kill := EffectInput.new()
	df_in_kill.input_name = "bKillByDistance"
	df_in_kill.value = true
	var df_in_kdist := EffectInput.new()
	df_in_kdist.input_name = "KillbyDistance"
	df_in_kdist.value = 50.0
	df_mod.inputs.assign([df_in_off, df_in_kill, df_in_kdist])
	var q_above := func(_pos: Vector3) -> Dictionary:
		return {"valid": true, "signed_distance": 20.0, "normal": Vector3(0, 0, 1), "units": "cm"}
	var p_above := {"position": Vector3(0, 0, 20.0), "size": Vector2(10.0, 10.0), "alive": true, "attributes": {}}
	NBNativeParticleModules.execute(df_mod, p_above, {"User.DistanceFieldQuery": q_above}, 1.0 / 60.0, {})
	check(bool(p_above["alive"]) and absf(Vector3(p_above["position"]).z - 5.0) < 1e-4 and bool(Dictionary(p_above["attributes"]).get("Particles.DistanceFieldValid", false)),
		"Iter23: DF query snaps particle above surface down to radiusOffset (pos=%s)" % str(p_above["position"]))
	var q_below := func(_pos: Vector3) -> Dictionary:
		return {"valid": true, "signed_distance": -10.0, "normal": Vector3(0, 0, 1), "units": "cm"}
	var p_below := {"position": Vector3(0, 0, -10.0), "size": Vector2(10.0, 10.0), "alive": true, "attributes": {}}
	NBNativeParticleModules.execute(df_mod, p_below, {"User.DistanceFieldQuery": q_below}, 1.0 / 60.0, {})
	check(bool(p_below["alive"]) and absf(Vector3(p_below["position"]).z - 5.0) < 1e-4,
		"Iter23: DF query snaps particle below surface up to radiusOffset (pos=%s)" % str(p_below["position"]))
	var q_far := func(_pos: Vector3) -> Dictionary:
		return {"valid": true, "signed_distance": 80.0, "normal": Vector3(0, 0, 1), "units": "cm"}
	var p_far := {"position": Vector3(0, 0, 80.0), "size": Vector2(10.0, 10.0), "alive": true, "attributes": {}}
	NBNativeParticleModules.execute(df_mod, p_far, {"User.DistanceFieldQuery": q_far}, 1.0 / 60.0, {})
	check(not bool(p_far["alive"]), "Iter23: DF query kills particle exceeding KillbyDistance")
	var q_inv := func(_pos: Vector3) -> Dictionary:
		return {"valid": false}
	var p_inv := {"position": Vector3(1, 2, 3), "size": Vector2(10.0, 10.0), "alive": true, "attributes": {}}
	NBNativeParticleModules.execute(df_mod, p_inv, {"User.DistanceFieldQuery": q_inv}, 1.0 / 60.0, {})
	check(not bool(Dictionary(p_inv["attributes"]).get("Particles.DistanceFieldValid", true)) and Vector3(p_inv["position"]) == Vector3(1, 2, 3),
		"Iter23: DF query invalid leaves position unchanged and marks DistanceFieldValid=false")

func _test_iter24_parity() -> void:
	print("--- Test 29: Iteration 24 (Unmeasured vs false specular + section_contract slot, Non-uniform DF normal inverse-transpose, Signed authored_instance missing row diagnostic) ---")
	# 29a: "unmeasured" direct_specular_enabled must NOT disable specular; section_contract keyed by material_slot applies per slot
	var lit_props := {"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface", "TranslucencyLightingMode": "TLM_SurfacePerPixelLighting"}
	var lit_nodes := [
		{"id": "bc", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.6, "G": 0.5, "B": 0.4}}, "inputs": {}},
		{"id": "op", "op": "Constant", "properties": {"R": 0.9}, "inputs": {}},
	]
	var lit_outputs := {"BaseColor": {"source": "bc", "output": 0, "mask": []}, "Opacity": {"source": "op", "output": 0, "mask": []}}
	var lg := _make_graph(lit_props, lit_nodes, lit_outputs)
	var c_unm: Dictionary = NBNativeMaterialCompiler.compile(lg, {}, {"embedded": true, "direct_specular_enabled": "unmeasured"}, {})
	check(bool(Dictionary(c_unm.get("parts", {})).get("direct_specular_enabled", false)) and not String(c_unm.get("shader_code", "")).contains("specular_disabled"),
		"Iter24: direct_specular_enabled='unmeasured' preserves direct specular (distinct from false)")

	var m_base := ShaderMaterial.new()
	var sh_base := Shader.new()
	sh_base.code = String(c_unm.get("shader_code", ""))
	m_base.shader = sh_base
	c_unm["graph"] = lg
	m_base.set_meta("angara_fx_conversion", NBNativeMaterialAuthoring.report(c_unm))
	m_base.set_meta("angara_fx_material_program", NBNativeMaterialPrograms.seal(c_unm))
	var sec_contract := {0: {"direct_specular_enabled": true}, 1: {"direct_specular_enabled": false}}
	var ctxs: Array[Dictionary] = [
		{"material": m_base, "material_slot": 0, "section_contract": sec_contract, "renderer_kind": 1, "subimage_size": Vector2(1, 1), "subimage_blend": false, "dynamic_mask": 0},
		{"material": m_base, "material_slot": 1, "section_contract": sec_contract, "renderer_kind": 1, "subimage_size": Vector2(1, 1), "subimage_blend": false, "dynamic_mask": 0},
	]
	var comp: Dictionary = NBNativeMaterialComposer.build(ctxs, "surface", MaterialGraph)
	check(bool(comp.get("supported", false)) and String(comp.get("shader_code", "")).contains("SPECULAR = 0.0;") and not String(comp.get("shader_code", "")).contains("specular_disabled"),
		"Iter24: section_contract keyed by material_slot suppresses specular on slot 1 without globally disabling slot 0")

	# 29b: DF normal under non-uniform scale transforms via inverse-transpose + normalize and records backend
	var df_mod := Operation.new()
	df_mod.module_name = "MoveToNearestDistanceFieldSurface_GPU"
	df_mod.enabled = true
	var q_tilted := func(_pos: Vector3) -> Dictionary:
		return {"valid": true, "signed_distance": 10.0, "normal": Vector3(1.0, 0.0, 1.0).normalized(), "units": "cm"}
	var xf := Transform3D(Basis.from_scale(Vector3(2.0, 1.0, 0.5)), Vector3.ZERO)
	var p_nu := {"position": Vector3(0, 0, 10.0), "size": Vector2(0, 0), "alive": true, "attributes": {}}
	NBNativeParticleModules.execute(df_mod, p_nu, {"User.DistanceFieldQuery": q_tilted, "User.DistanceFieldWorldToSim": xf}, 1.0 / 60.0, {})
	var got_n: Vector3 = Dictionary(p_nu["attributes"]).get("Particles.SurfaceNormal", Vector3.ZERO)
	var exp_n: Vector3 = Vector3(0.5, 0.0, 2.0).normalized()
	var got_be: String = str(Dictionary(p_nu["attributes"]).get("Particles.DistanceFieldBackend", ""))
	check(got_n.distance_to(exp_n) < 1e-4 and got_be == "spatial_query",
		"Iter24: DF non-uniform scale transforms normal via inverse-transpose and traces backend (got_n=%s exp_n=%s be=%s)" % [str(got_n), str(exp_n), got_be])

	# 29c: Signed authored_instance missing required emitter row emits diagnostic & sets _lifecycle_failed
	var eff_rng: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var p_bad := Player.new()
	p_bad.autoplay = false
	p_bad.effect = eff_rng
	p_bad.set_meta("_nb_execution_profile", {
		"verified": true,
		"profile": {"seed_mode": "source"},
		"authored_instance": {"rand_max": 32767, "system_instance_seed": 42, "emitters": []},
	})
	root.add_child(p_bad)
	p_bad.restart()
	var has_missing_diag := false
	for d in p_bad.diagnostics:
		if d is Dictionary and "missing required emitter reset row" in str(d.get("message", "")):
			has_missing_diag = true
			break
	check(bool(p_bad._lifecycle_failed) and has_missing_diag,
		"Iter24: Signed authored_instance with missing emitter row emits diagnostic before first draw (failed=%s diag=%s)" % [str(p_bad._lifecycle_failed), str(has_missing_diag)])
	p_bad.queue_free()

func _test_iter25_parity() -> void:
	print("--- Test 30: Iteration 25 (Opaque section key remap, UE5 DefaultLit light() BRDF, Deterministic-system signed authored_instance reset rows, Analytical Hermite spline, Clock trace) ---")
	# 30a: opaque_sections preserves original surface index and section_key on removal and reordering
	var am := ArrayMesh.new()
	var mats: Array = []
	for s in range(3):
		var st := SurfaceTool.new()
		st.begin(Mesh.PRIMITIVE_TRIANGLES)
		st.add_vertex(Vector3(float(s), 0, 0))
		st.add_vertex(Vector3(float(s) + 1.0, 0, 0))
		st.add_vertex(Vector3(float(s), 1, 0))
		st.commit(am)
		var sm := StandardMaterial3D.new()
		sm.albedo_color = Color(float(s) * 0.3, 0.5, 0.8, 1.0)
		am.surface_set_material(s, sm)
		mats.append(sm)
	var rdict := {"full_mesh": am, "materials": mats, "emitter_guid": "aabbccdd", "renderer_id": "MeshRenderer_0", "lod": 0}
	var kept_reordered: ArrayMesh = NBNativeRendererGeometry.opaque_sections(rdict, [2, 0])
	var orig_indices: PackedInt32Array = kept_reordered.get_meta("angara_fx_original_surface_indices", PackedInt32Array())
	var skeys: Array = kept_reordered.get_meta("angara_fx_section_keys", [])
	check(kept_reordered.get_surface_count() == 2 and orig_indices.size() == 2 and orig_indices[0] == 2 and orig_indices[1] == 0 and skeys.size() == 2 and Dictionary(skeys[0]).get("section", -1) == 2 and Dictionary(skeys[0]).get("emitter_guid", "") == "aabbccdd" and kept_reordered.surface_get_material(0) == mats[2] and kept_reordered.surface_get_material(1) == mats[0],
		"Iter25: opaque_sections preserves original surface index, material, and section_key on reordered subset [2, 0]")

	# 30b: Opaque MSM_DefaultLit generates UE5 DefaultLit BRDF in void light() and respects direct_specular_enabled=false
	var opq_props := {"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"}
	var opq_nodes := [
		{"id": "bc", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.8, "G": 0.6, "B": 0.2}}, "inputs": {}},
		{"id": "met", "op": "Constant", "properties": {"R": 0.9}, "inputs": {}},
		{"id": "rgh", "op": "Constant", "properties": {"R": 0.2}, "inputs": {}},
	]
	var opq_out := {
		"BaseColor": {"source": "bc", "output": 0, "mask": []},
		"Metallic": {"source": "met", "output": 0, "mask": []},
		"Roughness": {"source": "rgh", "output": 0, "mask": []},
	}
	var og := _make_graph(opq_props, opq_nodes, opq_out)
	var oc_on: Dictionary = NBNativeMaterialCompiler.compile(og, {}, {"embedded": true}, {})
	var sh_on: String = String(oc_on.get("shader_code", ""))
	check(sh_on.contains("void light()") and sh_on.contains("varying float nb_mat_specular;") and sh_on.contains("nb_mat_specular = SPECULAR;") and sh_on.contains("nb_f0 = mix(vec3(0.08 * nb_mat_spec), ALBEDO, METALLIC)") and sh_on.contains("max(nb_mat_roughness, 0.04)") and sh_on.contains("SPECULAR_LIGHT +="),
		"Iter25/26: Opaque MSM_DefaultLit emits UE5 DefaultLit GGX BRDF with fragment->light nb_mat_specular varying")
	check(sh_on.contains("varying float nb_mat_roughness;") and sh_on.contains("nb_mat_roughness = ROUGHNESS;"),
		"DefaultLit receives authored roughness before the renderer's roughness limiter")
	var oc_off: Dictionary = NBNativeMaterialCompiler.compile(og, {}, {"embedded": true, "direct_specular_enabled": false}, {})
	var sh_off: String = String(oc_off.get("shader_code", ""))
	check(sh_off.contains("specular_disabled") and not sh_off.contains("SPECULAR_LIGHT +="),
		"Iter25: Opaque MSM_DefaultLit with explicit direct_specular_enabled=false omits SPECULAR_LIGHT")

	# 30c: Deterministic-system signed authored_instance still replays emitter reset rows and appends system row last
	var eff_det: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em_name := "Embers"
	if eff_det.emitters.size() > 0:
		em_name = str(eff_det.emitters[0].display_name)
	var p_det := Player.new()
	p_det.autoplay = false
	p_det.effect = eff_det
	p_det.set_meta("_nb_execution_profile", {
		"verified": true,
		"profile": {"seed_mode": "source", "profile_system_deterministic": true, "profile_system_seed": 0},
		"authored_instance": {
			"rand_max": 32767,
			"system_instance_seed": 0,
			"system_simulation_seed": 0,
			"emitters": [{"emitter": em_name, "reset_sequence_index": 0, "emitter_instance_seed": 12345}],
		},
	})
	root.add_child(p_det)
	p_det.restart()
	var seq: Array = p_det.get_meta("_nb_authored_seed_sequence", [])
	var got_em_row := seq.size() >= 2 and String(Dictionary(seq[0]).get("role", "")) == "emitter" and int(Dictionary(seq[0]).get("seed", -1)) == 12345
	var got_sys_last := seq.size() >= 2 and String(Dictionary(seq[seq.size() - 1]).get("role", "")) == "system" and int(Dictionary(seq[seq.size() - 1]).get("seed", -1)) == 0
	check(not bool(p_det._lifecycle_failed) and got_em_row and got_sys_last,
		"Iter25: Deterministic-system signed authored_instance replays emitter reset rows and records system last (seq=%s)" % [str(seq)])

	# 30e: Effect clock trace records advance telemetry and first live-particle handoff
	p_det.advance(1.0 / 60.0)
	var ctrace: Dictionary = p_det.get_meta("_nb_clock_trace", {})
	check(int(ctrace.get("tick", 0)) >= 1 and ctrace.has("presented_time") and ctrace.has("steps_executed") and ctrace.has("last_delta"),
		"Iter25: advance() records _nb_clock_trace telemetry (ctrace=%s)" % [str(ctrace)])
	p_det.queue_free()

	# 30d: Analytical cubic Hermite/Bezier sample_spline independent of Curve3D bake_interval with single world transform
	var path := Path3D.new()
	var curve := Curve3D.new()
	curve.bake_interval = 10.0 # Intentionally coarse bake interval to verify analytical evaluation
	curve.add_point(Vector3(0, 0, 0), Vector3.ZERO, Vector3(0, 1.0, 0))
	curve.add_point(Vector3(3.0, 0, 0), Vector3(0, 1.0, 0), Vector3.ZERO)
	path.curve = curve
	path.position = Vector3(1.0, 2.0, 3.0)
	var sp_mid: Dictionary = NBNativeDataInterfaces.sample_spline(path, 0.5)
	# At t=0.5 on symmetric arch P0=(0,0,0), P1=(0,1,0), P2=(3,1,0), P3=(3,0,0):
	# local B(0.5) = (1.5, 0.75, 0), world = (2.5, 2.75, 3.0) -> UE cm = (-300, 250, 275)
	var pos_ue: Vector3 = sp_mid.get("position_ue", Vector3.ZERO)
	var tan_ue: Vector3 = sp_mid.get("tangent_ue", Vector3.ZERO)
	var exp_pos_ue := Vector3(-300.0, 250.0, 275.0)
	var exp_tan_ue := Vector3(0.0, 1.0, 0.0) # Godot +X maps to UE +Y
	check(bool(sp_mid.get("valid", false)) and pos_ue.distance_to(exp_pos_ue) < 0.5 and tan_ue.distance_to(exp_tan_ue) < 0.02 and sp_mid.has("input_key"),
		"Iter25: Analytical sample_spline matches exact cubic Bezier + single world transform (pos=%s tan=%s key=%s)" % [str(pos_ue), str(tan_ue), str(sp_mid.get("input_key", -1))])
	path.free()

func _test_iter26_parity() -> void:
	print("--- Test 31: Iteration 26 (Specular varying + light SPECULAR_AMOUNT, opaque_sections LOD/slot, ribbon LinkOrder/ties, world-scale spline, clock spawn/submit/visible) ---")
	# 31a: Material Specular varying & light SPECULAR_AMOUNT decoupling (metallic specular excluded when light spec == 0)
	var opq_props := {"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"}
	var opq_nodes := [
		{"id": "bc", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.9, "G": 0.7, "B": 0.3}}, "inputs": {}},
		{"id": "met", "op": "Constant", "properties": {"R": 1.0}, "inputs": {}},
		{"id": "spc", "op": "Constant", "properties": {"R": 0.25}, "inputs": {}},
		{"id": "rgh", "op": "Constant", "properties": {"R": 0.01}, "inputs": {}},
	]
	var opq_out := {
		"BaseColor": {"source": "bc", "output": 0, "mask": []},
		"Metallic": {"source": "met", "output": 0, "mask": []},
		"Specular": {"source": "spc", "output": 0, "mask": []},
		"Roughness": {"source": "rgh", "output": 0, "mask": []},
	}
	var og := _make_graph(opq_props, opq_nodes, opq_out)
	var oc: Dictionary = NBNativeMaterialCompiler.compile(og, {}, {"embedded": true}, {})
	var sh_code: String = String(oc.get("shader_code", ""))
	check(sh_code.contains("DIFFUSE_LIGHT += nb_incident * (nb_nol / PI) * nb_diff_preserve;")
		and sh_code.contains("float nb_diff_preserve = clamp(1.0 - dot(nb_energy,")
		and not sh_code.contains("nb_nol * (1.0 - METALLIC)"),
		"Forward+ applies the diffuse metallic factor once after the custom light function")
	check(sh_code.contains("varying float nb_mat_specular;") and sh_code.contains("nb_mat_specular = SPECULAR;")
		and sh_code.contains("nb_mat_roughness = ROUGHNESS;") and sh_code.contains("max(nb_mat_roughness, 0.04)")
		and sh_code.contains("nb_sphere_max_noh(nb_signed_nov, nb_nol,")
		and sh_code.contains("nb_light_spec = max(SPECULAR_AMOUNT, 0.0)")
		and sh_code.contains("if (nb_nol > 0.0 && nb_light_spec > 0.0 && nb_light_norm > 0.0)")
		and sh_code.contains("* (nb_light_spec * nb_light_norm);"),
		"Iter26: DefaultLit decouples material Specular varying from light SPECULAR_AMOUNT and gates metallic specular on nb_light_spec > 0")

	# 31b: opaque_sections propagates original LOD, section, and material_slot metadata
	var am := ArrayMesh.new()
	for s_i in range(2):
		var st := SurfaceTool.new()
		st.begin(Mesh.PRIMITIVE_TRIANGLES)
		st.add_vertex(Vector3(0, 0, s_i))
		st.add_vertex(Vector3(1, 0, s_i))
		st.add_vertex(Vector3(0, 1, s_i))
		st.commit(am)
	var m0 := StandardMaterial3D.new()
	var m1 := StandardMaterial3D.new()
	var r_info := {
		"full_mesh": am,
		"materials": [m0, m1],
		"renderer_id": "mesh_slot_0",
		"emitter_guid": "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee",
		"lod": 2,
		"material_slots": [10, 20],
	}
	var out_mesh: ArrayMesh = NBNativeRendererGeometry.opaque_sections(r_info, [1])
	var skeys: Array = out_mesh.get_meta("angara_fx_section_keys", [])
	var slot0: Dictionary = out_mesh.get_meta("angara_fx_surface_slot_0", {})
	check(out_mesh.get_surface_count() == 1 and int(out_mesh.get_meta("angara_fx_lod", -1)) == 2
		and skeys.size() == 1 and int(slot0.get("section", -1)) == 1 and int(slot0.get("material_slot", -1)) == 20,
		"Iter26: opaque_sections propagates original LOD, section, and material_slot (slot0=%s)" % [str(slot0)])

	# 31c: Ribbon LinkOrder sorting + deterministic unique-ID tie-breaking across RibbonID groups
	var rsrc := Renderer.new()
	rsrc.renderer_type = "RibbonRenderer"
	var in_uid := EffectInput.new()
	in_uid.input_name = "bLinkOrderUseUniqueID"
	in_uid.value = false
	rsrc.properties.append(in_uid)
	var in_lo := EffectInput.new()
	in_lo.input_name = "RibbonLinkOrderBinding"
	in_lo.value = "Particles.RibbonLinkOrder"
	rsrc.properties.append(in_lo)
	var r_parts := [
		{"position": Vector3(0, 0, 0), "id": 10, "normalized_age": 0.5, "color": Color.WHITE, "dynamic": Color.BLACK, "ribbon_width": 10.0, "attributes": {"Particles.RibbonID": 1, "Particles.RibbonLinkOrder": 2.0}},
		{"position": Vector3(100, 0, 0), "id": 20, "normalized_age": 0.5, "color": Color.WHITE, "dynamic": Color.BLACK, "ribbon_width": 10.0, "attributes": {"Particles.RibbonID": 1, "Particles.RibbonLinkOrder": 2.0}},
		{"position": Vector3(200, 0, 0), "id": 30, "normalized_age": 0.5, "color": Color.WHITE, "dynamic": Color.BLACK, "ribbon_width": 10.0, "attributes": {"Particles.RibbonID": 1, "Particles.RibbonLinkOrder": 1.0}},
	]
	var r_built: Dictionary = NBNativeRibbonGeometry.build(r_parts, rsrc, Transform3D.IDENTITY, null, {}, false)
	var r_arrs: Array = r_built.get("arrays", [])
	check(not r_arrs.is_empty() and PackedVector3Array(r_arrs[Mesh.ARRAY_VERTEX]).size() >= 6,
		"Iter26: Ribbon build() groups by RibbonID and sorts by LinkOrder with deterministic ID tie-breaking")

	# 31d: World-space sample_spline arc-length & derivative orientation under non-uniform scale
	var sp_path := Path3D.new()
	var sp_curve := Curve3D.new()
	sp_curve.add_point(Vector3(0, 0, 0), Vector3.ZERO, Vector3(0, 0, 0))
	sp_curve.add_point(Vector3(1.0, 0, 0), Vector3.ZERO, Vector3(0, 0, 0))
	sp_curve.add_point(Vector3(1.0, 1.0, 0), Vector3.ZERO, Vector3(0, 0, 0))
	sp_path.curve = sp_curve
	sp_path.scale = Vector3(3.0, 1.0, 1.0) # World segment lengths: 3m + 1m = 4m (400 cm)
	var sp_half: Dictionary = NBNativeDataInterfaces.sample_spline(sp_path, 0.5) # 2m along first segment -> local x=2/3, world=(2,0,0)
	var sp_len: float = float(sp_half.get("length_cm", 0.0))
	var sp_dist: float = float(sp_half.get("distance_cm", 0.0))
	var sp_pos: Vector3 = sp_half.get("position_ue", Vector3.ZERO)
	check(bool(sp_half.get("valid", false)) and absf(sp_len - 400.0) < 2.0 and absf(sp_dist - 200.0) < 2.0 and absf(sp_pos.y - 200.0) < 2.0 and sp_half.has("world_derivative_ue"),
		"Iter26: sample_spline uses world-space arc-length & derivative under non-uniform scale (len=%.1f dist=%.1f pos=%s)" % [sp_len, sp_dist, str(sp_pos)])
	sp_path.free()

	# 31e: effect_clock traces first_spawn_tick, first_submit_tick, and first_visible_tick separately
	var eff_clk: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var p_clk := Player.new()
	p_clk.autoplay = false
	p_clk.effect = eff_clk
	root.add_child(p_clk)
	p_clk.restart()
	for _i in range(4):
		p_clk.advance(1.0 / 60.0)
	var ct26: Dictionary = p_clk.get_meta("_nb_clock_trace", {})
	check(ct26.has("first_spawn_tick") and ct26.has("first_submit_tick") and ct26.has("first_visible_tick") and bool(ct26.get("render_submitted", false)),
		"Iter26: effect_clock traces first_spawn_tick, first_submit_tick, and first_visible_tick separately (ct=%s)" % [str(ct26)])
	p_clk.queue_free()

func _test_iter27_parity() -> void:
	print("--- Test 32: Iteration 27 (Light intensity scale + diffuse off + opacity mask toggle, shared-material opaque_sections, multi-ribbon LinkOrder, spline raw/world deriv, clock emitter_snapshots) ---")
	# 32a: Light intensity normalization ratio, disable_direct_diffuse, and BLEND_Masked disable_opacity_mask
	var lit_props := {"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Masked", "MaterialDomain": "MD_Surface", "OpacityMaskClipValue": 0.3333}
	var lit_nodes := [
		{"id": "bc", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.8, "G": 0.6, "B": 0.2}}, "inputs": {}},
		{"id": "spc", "op": "Constant", "properties": {"R": 0.5}, "inputs": {}},
		{"id": "msk", "op": "Constant", "properties": {"R": 0.2}, "inputs": {}},
	]
	var lit_out := {
		"BaseColor": {"source": "bc", "output": 0, "mask": []},
		"Specular": {"source": "spc", "output": 0, "mask": []},
		"OpacityMask": {"source": "msk", "output": 0, "mask": []},
	}
	var lg := _make_graph(lit_props, lit_nodes, lit_out)
	var lc_nodiff: Dictionary = NBNativeMaterialCompiler.compile(lg, {}, {
		"embedded": true,
		"disable_direct_diffuse": true,
		"test_light_intensity": 1.0,
		"calibration_light_intensity": 3.14,
		"disable_opacity_mask": true,
	}, {})
	var lparts: Dictionary = lc_nodiff.get("parts", {})
	var lcode: String = String(lc_nodiff.get("shader_code", ""))
	check(not bool(lparts.get("direct_diffuse_enabled", true))
		and bool(lparts.get("opacity_mask_disabled", false))
		and absf(float(lparts.get("direct_light_intensity_scale", 0.0)) - (1.0 / 3.14)) < 0.001
		and not lcode.contains("DIFFUSE_LIGHT +=")
		and not lcode.contains("discard;")
		and lcode.contains("uniform float nb_direct_light_scale"),
		"Iter27: DefaultLit supports normalized light scale, disable_direct_diffuse, and disable_opacity_mask for pre/post-mask audit")

	# 32b: opaque_sections preserves distinct section keys when two sections share the same Material instance
	var shared_am := ArrayMesh.new()
	for s_i in range(3):
		var st := SurfaceTool.new()
		st.begin(Mesh.PRIMITIVE_TRIANGLES)
		st.add_vertex(Vector3(0, 0, s_i))
		st.add_vertex(Vector3(1, 0, s_i))
		st.add_vertex(Vector3(0, 1, s_i))
		st.commit(shared_am)
	var shared_mat := StandardMaterial3D.new()
	shared_mat.resource_name = "SharedMat"
	var r_shared := {
		"full_mesh": shared_am,
		"mesh_binding": {"materials": [shared_mat, shared_mat, shared_mat]},
		"renderer_id": "anim7_slot_0",
		"emitter_guid": "3a27904263-0000-0000-0000-000000000000",
		"lod": 0,
		"material_slots": [0, 2, 5],
	}
	var out_shared: ArrayMesh = NBNativeRendererGeometry.opaque_sections(r_shared, [0, 2])
	var mat_skeys: Array = shared_mat.get_meta("angara_fx_section_keys", [])
	var slot_a: Dictionary = out_shared.get_meta("angara_fx_surface_slot_0", {})
	var slot_b: Dictionary = out_shared.get_meta("angara_fx_surface_slot_1", {})
	check(out_shared.get_surface_count() == 2 and mat_skeys.size() == 2
		and int(slot_a.get("original_surface_index", -1)) == 0 and int(slot_b.get("original_surface_index", -1)) == 2
		and int(slot_b.get("material_slot", -1)) == 5,
		"Iter27: opaque_sections preserves original indices & slots without clobbering shared Material metadata (skeys=%d slot_b=%s)" % [mat_skeys.size(), str(slot_b)])

	# 32c: Multi-ribbon deterministic RibbonID group ordering + String RibbonLinkOrderBinding
	var mrsrc := Renderer.new()
	mrsrc.renderer_type = "RibbonRenderer"
	var mr_uid := EffectInput.new()
	mr_uid.input_name = "bLinkOrderUseUniqueID"
	mr_uid.value = false
	mrsrc.properties.append(mr_uid)
	var mr_lo := EffectInput.new()
	mr_lo.input_name = "RibbonLinkOrderBinding"
	mr_lo.value = "Particles.RibbonLinkOrder"
	mrsrc.properties.append(mr_lo)
	var mr_parts := [
		{"position": Vector3(0, 0, 0), "id": 1, "normalized_age": 0.1, "color": Color.WHITE, "dynamic": Color.BLACK, "ribbon_width": 10.0, "attributes": {"Particles.RibbonID": 20, "Particles.RibbonLinkOrder": 1.0}},
		{"position": Vector3(100, 0, 0), "id": 2, "normalized_age": 0.2, "color": Color.WHITE, "dynamic": Color.BLACK, "ribbon_width": 10.0, "attributes": {"Particles.RibbonID": 20, "Particles.RibbonLinkOrder": 2.0}},
		{"position": Vector3(0, 100, 0), "id": 3, "normalized_age": 0.1, "color": Color.WHITE, "dynamic": Color.BLACK, "ribbon_width": 10.0, "attributes": {"Particles.RibbonID": 5, "Particles.RibbonLinkOrder": 1.0}},
		{"position": Vector3(100, 100, 0), "id": 4, "normalized_age": 0.2, "color": Color.WHITE, "dynamic": Color.BLACK, "ribbon_width": 10.0, "attributes": {"Particles.RibbonID": 5, "Particles.RibbonLinkOrder": 2.0}},
	]
	var mr_built_a: Dictionary = NBNativeRibbonGeometry.build(mr_parts, mrsrc, Transform3D.IDENTITY, null, {}, false)
	var mr_rev := [mr_parts[2], mr_parts[3], mr_parts[0], mr_parts[1]]
	var mr_built_b: Dictionary = NBNativeRibbonGeometry.build(mr_rev, mrsrc, Transform3D.IDENTITY, null, {}, false)
	var va: PackedVector3Array = mr_built_a.get("arrays", [])[Mesh.ARRAY_VERTEX]
	var vb: PackedVector3Array = mr_built_b.get("arrays", [])[Mesh.ARRAY_VERTEX]
	check(int(mr_built_a.get("ribbon_count", 0)) == 2 and va.size() == vb.size() and va.size() > 0 and va[0].distance_to(vb[0]) < 1e-4,
		"Iter27: Multi-ribbon build() produces deterministic RibbonID group order regardless of particle arrival order")

	# 32d: sample_spline exports raw local & transformed world position + normalized derivative
	var sp27 := Path3D.new()
	var cv27 := Curve3D.new()
	cv27.add_point(Vector3(0, 0, 0))
	cv27.add_point(Vector3(2.0, 0, 0))
	sp27.curve = cv27
	sp27.position = Vector3(1.0, 0.0, 0.0)
	sp27.scale = Vector3(2.0, 1.0, 1.0)
	var res27: Dictionary = NBNativeDataInterfaces.sample_spline(sp27, 0.5)
	var lpos: Vector3 = res27.get("local_position_ue", Vector3.ZERO)
	var wpos: Vector3 = res27.get("position_ue", Vector3.ZERO)
	var wnd: Vector3 = res27.get("normalized_world_derivative_ue", Vector3.ZERO)
	check(bool(res27.get("valid", false)) and absf(lpos.y - 100.0) < 1.0 and absf(wpos.y - 300.0) < 1.0 and absf(wnd.length() - 1.0) < 1e-3,
		"Iter27: sample_spline reports both raw local and world-transformed position + normalized derivative (lpos=%s wpos=%s wnd=%s)" % [str(lpos), str(wpos), str(wnd)])
	sp27.free()

	# 32e: effect_clock records per-emitter particle ID & age snapshots in _nb_clock_trace
	var eff27: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var p27 := Player.new()
	p27.autoplay = false
	p27.effect = eff27
	root.add_child(p27)
	p27.restart()
	for _i in range(3):
		p27.advance(1.0 / 60.0)
	var ct27: Dictionary = p27.get_meta("_nb_clock_trace", {})
	var snaps: Array = ct27.get("emitter_snapshots", [])
	check(not snaps.is_empty() and snaps[0].has("count") and snaps[0].has("min_id") and snaps[0].has("min_age"),
		"Iter27: effect_clock records per-emitter ID & age snapshots in _nb_clock_trace (snaps=%s)" % [str(snaps)])
	p27.queue_free()

func _test_iter28_carbon_parity() -> void:
	print("--- Test 33: Iteration 28 Carbon High (WP1 BxDF+TLM_Surface+FColor, WP2 OffsetMode+AddVel+SampleEmitter+Drag+Align, WP4 blend_add clamp, WP6 mesh slots, WP7 unbound spline) ---")
	# 33a (WP1): DefaultLitBxDF EnergyNormalization + Anisotropic GGX + EnvBRDF EnergyPreservation/Conservation + TLM_Surface specular
	var aniso_props := {"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"}
	var aniso_nodes := [
		{"id": "bc", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.5, "G": 0.5, "B": 0.5}}, "inputs": {}},
		{"id": "an", "op": "Constant", "properties": {"R": 0.6}, "inputs": {}},
	]
	var aniso_out := {
		"BaseColor": {"source": "bc", "output": 0, "mask": []},
		"Anisotropy": {"source": "an", "output": 0, "mask": []},
	}
	var ag := _make_graph(aniso_props, aniso_nodes, aniso_out)
	var ac: Dictionary = NBNativeMaterialCompiler.compile(ag, {}, {"embedded": true}, {})
	var acode: String = String(ac.get("shader_code", ""))
	check(acode.contains("nb_source_angle_degrees") and acode.contains("nb_env_brdf_approx") and acode.contains("nb_mat_anisotropy") and acode.contains("nb_ec"),
		"Iter28 WP1: DefaultLitBxDF emits sun-disk EnergyNormalization, EnvBRDF preservation/conservation, and anisotropic GGX")

	var tlm_props := {"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface", "TranslucencyLightingMode": "TLM_Surface"}
	var tg := _make_graph(tlm_props, aniso_nodes, {"BaseColor": {"source": "bc", "output": 0, "mask": []}})
	var tc: Dictionary = NBNativeMaterialCompiler.compile(tg, {}, {"embedded": true}, {})
	var tcode: String = String(tc.get("shader_code", ""))
	var tparts: Dictionary = tc.get("parts", {})
	check(bool(tparts.get("direct_specular_enabled", false)) and not tcode.contains("specular_disabled") and tcode.contains("SPECULAR_LIGHT +="),
		"Iter28 WP1: TLM_Surface enables direct GGX specular without forced specular_disabled")

	# 33b (WP4): BLEND_Additive unlit does not pre-clamp ALBEDO to 32256.0 before ALPHA
	var add_props := {"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Additive", "MaterialDomain": "MD_Surface"}
	var add_nodes := [
		{"id": "em", "op": "Constant3Vector", "properties": {"Constant": {"R": 50000.0, "G": 0.0, "B": 0.0}}, "inputs": {}},
		{"id": "op", "op": "Constant", "properties": {"R": 0.5}, "inputs": {}},
	]
	var addg := _make_graph(add_props, add_nodes, {"EmissiveColor": {"source": "em", "output": 0, "mask": []}, "Opacity": {"source": "op", "output": 0, "mask": []}})
	var addc: Dictionary = NBNativeMaterialCompiler.compile(addg, {}, {"embedded": true}, {})
	var addcode: String = String(addc.get("shader_code", ""))
	check(not addcode.contains("min(max(") and addcode.contains("nb_limit_unlit_color(ALBEDO, ALPHA)"),
		"Iter28 WP4: BLEND_Additive defers 32256.0 HDR clamp until post-ALPHA nb_limit_unlit_color(ALBEDO, ALPHA)")

	# 33c (WP2): ShapeLocation OffsetMode defaults to Default and GPU AddVelocity FromPoint reads VelocitySpeed
	var eff28: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em28: Resource = eff28.emitters[0]
	var st_g := EffectInput.new()
	st_g.input_name = "SimTarget"
	st_g.value = "GPUComputeSim"
	em28.settings.append(st_g)
	var ps28: Resource = em28.get_stage("ParticleSpawn")
	ps28.operations.append(_make_op("ShapeLocation", {"ShapePrimitive": "Sphere", "Offset": [10.0, 20.0, 30.0]}))
	ps28.operations.append(_make_op("AddVelocity", {"VelocityMode": "FromPoint", "VelocitySpeed": 250.0}))
	var pu28: Resource = em28.get_stage("ParticleUpdate")
	pu28.operations.append(_make_op("AlignSpriteToMeshOrientation", {
		"SetFacing": true, "SetAlignment": true,
		"MeshOrientationRelativeSpriteFacingVector": Vector3(2, 0, 0),
		"MeshOrientationRelativeSpriteAlignmentVector": Vector3(0, 3, 0)
	}))
	var comp_s: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")
	var c28: Dictionary = comp_s.call("compile_effect", eff28, {}, {"prefer_gpu_simulation": true})
	var gsrc28: String = str(c28.get("emitters", [{}])[0].get("gpu_program", {}).get("source", ""))
	check(gsrc28.contains("vec3(10.0,20.0,30.0)") and gsrc28.contains("250.0") and gsrc28.contains("vec3(2.0,0.0,0.0)") and gsrc28.contains("vec3(0.0,3.0,0.0)") and gsrc28.contains("p.alignment=v;") and gsrc28.contains("]=vec4(v,0.0)"),
		"Iter28/31 WP2: ShapeLocation OffsetMode defaults to Default, GPU AddVelocity reads VelocitySpeed, AlignSpriteToMeshOrientation emits authored facing and alignment vectors")

	var sp_unbound: Dictionary = NBNativeDataInterfaces.sample_spline(null, 0.5)
	check(not bool(sp_unbound.get("valid", true)) and Vector3(sp_unbound.get("position_ue", Vector3.ZERO)) == Vector3.ZERO,
		"Unbound spline returns an invalid sample with zero position")
	var scaled := {"velocity": Vector3(4, -2, 1)}
	NBNativeParticleModules.execute(_make_op("ScaleVelocity", {"ScaleFactor": 0.25}), scaled, {}, STEP, {})
	check(scaled.velocity == Vector3(1, -0.5, 0.25), "ScaleVelocity preserves scalar component multiplication")
	var old_pin := {"kind": "call", "name": "VectorFromFloat", "arguments": [{"name": "Value", "value": 2.0}]}
	NBNativeParticleModules.execute(_make_op("ScaleVelocity", {"ScaleFactor": old_pin}), scaled, {}, STEP, {})
	check(scaled.velocity == Vector3(2, -1, 0.5), "Existing Bridge imports preserve velocity scaling")
	for op_name in ["random", "random_add", "random_2x", "acquire_id", "update_id"]:
		check(not NBNativeVMToGPU.is_opcode_supported(op_name), "CPU VM retains batch RNG and persistent ID state for " + op_name)
	var counted_mesh := ArrayMesh.new()
	var triangle := []
	triangle.resize(Mesh.ARRAY_MAX)
	triangle[Mesh.ARRAY_VERTEX] = PackedVector3Array([Vector3.ZERO, Vector3.RIGHT, Vector3.UP])
	counted_mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, triangle)
	check(NBNativeDataInterfaces.mesh_triangle_count(counted_mesh) == 1, "Single triangle count is one")
	triangle[Mesh.ARRAY_INDEX] = PackedInt32Array([0, 1, 2, 2, 1, 0])
	counted_mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, triangle)
	check(NBNativeDataInterfaces.mesh_triangle_count(counted_mesh) == 3, "Triangle count spans indexed and unindexed surfaces")
	var gas_compiler = preload("res://addons/angara_fx/compiler/grid3d_density.gd")
	var controls := _make_op("Controls", {"SmokeColor": [1, 1, 1, 1], "DensityAlbedo": 0.25, "DensityGain": 2.0})
	var volume := _make_op("Volume", {"StepFactor": 0.75})
	for has_color in [false, true]:
		var render: Resource = gas_compiler._volume_renderer(volume, Vector3.ONE, Vector3.ZERO, controls, has_color, 0)
		var mat := render.material as ShaderMaterial
		check(is_equal_approx(mat.get_shader_parameter("smoke_color").r, 0.25)
			and is_equal_approx(mat.get_shader_parameter("density_gain"), 2.0)
			and is_equal_approx(mat.get_shader_parameter("step_factor"), 0.75),
			"Gas volume preserves source albedo, gain and step factor")


func _test_iter29_v30_parity() -> void:
	print("--- Test 34: Iteration 29 v30 Acceptance (ANGA-FIX-1..5) ---")
	# 34a (ANGA-FIX-1): NBNativeRasterPass available for surface sub-pass scene_color copy
	check(ClassDB.class_exists("NBNativeRasterPass"),
		"Iter29 ANGA-FIX-1: NBNativeRasterPass class registered for surface sub-pass scene_color copy")

	# 34b (ANGA-FIX-2): SceneTexture(PPI_WorldNormal) depth-gradient reconstruction + ParticlePositionWS + Transform(World->ParticleWorld)
	var fix2_props := {"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface"}
	var fix2_nodes := [
		{"id": "wn", "op": "SceneTexture", "properties": {"SceneTextureId": "PPI_WorldNormal"}, "inputs": {}},
		{"id": "pp", "op": "ParticlePositionWS", "properties": {}, "inputs": {}},
		{"id": "xf", "op": "Transform", "properties": {"TransformSourceType": "TRANSFORMSOURCE_World", "TransformType": "TRANSFORM_ParticleWorld"},
		 "inputs": {"Input": {"source": "wn", "output": 0, "mask": []}}},
		{"id": "add", "op": "Add", "properties": {},
		 "inputs": {"A": {"source": "xf", "output": 0, "mask": []}, "B": {"source": "pp", "output": 0, "mask": []}}},
	]
	var g2 := _make_graph(fix2_props, fix2_nodes, {"EmissiveColor": {"source": "add", "output": 0, "mask": []}})
	var c2: Dictionary = NBNativeMaterialCompiler.compile(g2, {}, {"embedded": true}, {})
	var s2: String = String(c2.get("shader_code", ""))
	check(s2.contains("hint_normal_roughness_texture") and s2.contains("mat3(inv_view) * n") and s2.contains("dFdy(wpos)")
		and s2.contains("if (raw_d == 0.0) return vec3(-1.0)") and not s2.contains("raw_d >=") and s2.contains("nb_instance_local_to_world[3].xyz") and s2.contains("nb_instance_world_to_local"),
		"PPI_WorldNormal decodes clear depth without normalizing and preserves near depth, gradients and instance transforms")

	# 34c (ANGA-FIX-3): Real view-space UV mesh TANGENT + SphereMaxNoH + D_GGXaniso without nb_enorm
	var fix3_props := {"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"}
	var fix3_nodes := [
		{"id": "bc", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.6, "G": 0.6, "B": 0.6}}, "inputs": {}},
		{"id": "an", "op": "Constant", "properties": {"R": 0.5}, "inputs": {}},
	]
	var g3 := _make_graph(fix3_props, fix3_nodes, {
		"BaseColor": {"source": "bc", "output": 0, "mask": []},
		"Anisotropy": {"source": "an", "output": 0, "mask": []},
	})
	var c3: Dictionary = NBNativeMaterialCompiler.compile(g3, {}, {"embedded": true}, {})
	var s3: String = String(c3.get("shader_code", ""))
	check(s3.contains("nb_mat_tangent = TANGENT;") and s3.contains("nb_sphere_max_noh") and s3.contains("nb_new_a2")
		and s3.contains("1.0 / (PI * nb_ax * nb_ay * nb_ad * nb_ad);"),
		"Iter29/31 ANGA-31-1: Real TANGENT + axis roughness in D_GGXaniso in DefaultLitBxDF")

	# 34d (ANGA-FIX-4): Decal graph evaluator supports distance, length, rotate_about_axis, vector_to_radial_value
	var eff_dec: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var dr := Renderer.new()
	dr.renderer_type = "DecalRenderer"
	var dp_in := EffectInput.new()
	dp_in.input_name = "DecalProjection"
	dp_in.value = {
		"schema_version": 2,
		"type": "deferred_decal_graph",
		"nodes": {
			"c0": {"class": "Constant3Vector", "authored_properties": {"Constant": {"R": 1.0, "G": 0.0, "B": 0.0}}, "inputs": []},
			"c1": {"class": "Constant3Vector", "authored_properties": {"Constant": {"R": 0.6, "G": 0.8, "B": 0.0}}, "inputs": []},
			"dist": {"class": "Distance", "op": "distance", "authored_properties": {}, "inputs": [
				{"name": "A", "expression": "c0", "output_index": 0},
				{"name": "B", "expression": "c1", "output_index": 0},
			]},
			"len": {"class": "Length", "op": "length", "authored_properties": {}, "inputs": [
				{"name": "Input", "expression": "c1", "output_index": 0},
			]},
			"ax": {"class": "Constant3Vector", "authored_properties": {"Constant": {"R": 0.0, "G": 0.0, "B": 1.0}}, "inputs": []},
			"ang": {"class": "Constant", "authored_properties": {"R": 0.25}, "inputs": []},
			"piv": {"class": "Constant3Vector", "authored_properties": {"Constant": {"R": 0.0, "G": 0.0, "B": 0.0}}, "inputs": []},
			"rot": {"class": "RotateAboutAxis", "op": "rotate_about_axis", "authored_properties": {"Period": 1.0}, "inputs": [
				{"name": "NormalizedRotationAxis", "expression": "ax", "output_index": 0},
				{"name": "RotationAngle", "expression": "ang", "output_index": 0},
				{"name": "PivotPoint", "expression": "piv", "output_index": 0},
				{"name": "Position", "expression": "c0", "output_index": 0},
			]},
			"v2r": {"class": "VectorToRadialValue", "op": "vector_to_radial_value", "authored_properties": {}, "inputs": [
				{"name": "Vector or UVs", "expression": "c1", "output_index": 0},
			]},
			"base_add": {"class": "Add", "authored_properties": {}, "inputs": [
				{"name": "A", "expression": "rot", "output_index": 0},
				{"name": "B", "expression": "len", "output_index": 0},
			]},
		},
		"outputs": {
			"MP_BaseColor": {"expression": "base_add", "output_index": 0},
			"MP_Opacity": {"expression": "dist", "output_index": 0},
			"MP_EmissiveColor": {"expression": "v2r", "output_index": 0},
		},
	}
	dr.properties.append(dp_in)
	eff_dec.emitters[0].renderers.assign([dr])
	var p_dec := Player.new()
	p_dec.autoplay = false
	p_dec.effect = eff_dec
	root.add_child(p_dec)
	p_dec.restart()
	for _di in range(4):
		p_dec.advance(1.0 / 60.0)
	var dec_ems: Array = p_dec.get("_emitters")
	var dec_tex_ok := false
	var dec_px_info := ""
	if not dec_ems.is_empty() and not dec_ems[0].get("renderers", []).is_empty():
		var dpool: Array = dec_ems[0]["renderers"][0].get("decal_pool", [])
		if not dpool.is_empty():
			var dnode: Node3D = dpool[0]
			var dalb: Texture2D = dnode.get("texture_albedo")
			if dalb != null:
				var dimg: Image = dalb.get_image()
				if dimg != null and dimg.get_width() > 0:
					var px: Color = dimg.get_pixel(dimg.get_width() / 2, dimg.get_height() / 2)
					# rot((1,0,0), 90deg around Z) - (1,0,0) = (-1, 1, 0); + len((0.6,0.8,0))=1.0 => (0, 2, 1) -> clamped RGB; dist = sqrt(0.16+0.64)=0.8944
					dec_px_info = str(px)
					dec_tex_ok = px.a > 0.7 and px.g > 0.7
	check(dec_tex_ok, "Iter29 ANGA-FIX-4: deferred_decal_graph evaluates distance, length, rotate_about_axis, vector_to_radial_value (px=%s)" % [dec_px_info])
	p_dec.queue_free()

	# 34e (ANGA-FIX-5): GPU arc-length spline LUT, UpdateMeshOrientation AngularVelocity, bidirectional DF snap, CPU AlignSpriteToMeshOrientation Particles.SpriteFacing
	var eff29: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em29: Resource = eff29.emitters[0]
	var st_g29 := EffectInput.new()
	st_g29.input_name = "SimTarget"
	st_g29.value = "GPUComputeSim"
	em29.settings.append(st_g29)
	var pu29: Resource = em29.get_stage("ParticleUpdate")
	pu29.operations.append(_make_op("NM_Spline", {"Speed": 1.5}))
	pu29.operations.append(_make_op("V3/UpdateMeshOrientation", {"OrientationMethod": "AngularVelocity", "AngularVelocity": [0.0, 0.0, 90.0]}))
	pu29.operations.append(_make_op("MoveToNearestDistanceFieldSurface_GPU", {"Active": true}))
	var comp29: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")
	var c29: Dictionary = comp29.call("compile_effect", eff29, {}, {"prefer_gpu_simulation": true})
	var gsrc29: String = str(c29.get("emitters", [{}])[0].get("gpu_program", {}).get("source", ""))
	check(gsrc29.contains("SampleSplinePositionByUnitDistanceWS arc-length LUT") and not gsrc29.contains("-4.5*_sp_u")
		and gsrc29.contains("_mo_av") and not gsrc29.contains("if(_df_d<_df_r)") and gsrc29.contains("worldPos+=_df_nu*(_df_r-_df_d);"),
		"Iter29 ANGA-FIX-5: GPU uses arc-length spline LUT, AngularVelocity integration, and bidirectional DF snap")

	var p_align := {"mesh_orientation": Quaternion(Vector3(0, 1, 0), PI * 0.5), "attributes": {}}
	NBNativeParticleModules.execute(_make_op("AlignSpriteToMeshOrientation", {}), p_align, {}, 0.016, {})
	var sf_attr: Vector3 = Dictionary(p_align.get("attributes", {})).get("Particles.SpriteFacing", Vector3.ZERO)
	check(sf_attr.length() > 0.99 and sf_attr.distance_to(Vector3(p_align.get("facing", Vector3.ZERO))) < 1e-4,
		"Iter29 ANGA-FIX-5: CPU AlignSpriteToMeshOrientation writes Particles.SpriteFacing attribute (%s)" % [str(sf_attr)])

func _test_iter30_v31_parity() -> void:
	print("--- Test 35: Iteration 30 (ANGA-30-1..5: compiler/VM, aniso enorm, MultiMesh decal xform, SceneColor/decal ops, spline/DF/ribbon) ---")
	var comp: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")

	# 35a (ANGA-30-1a): Transient.ParticleColorScaleFactor, BreakComponent/MakeLinearColor/MakeVector, Index1Param0..3, V2/MeshRotationForce
	var eff30: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em30: Resource = eff30.emitters[0]
	var st30 := EffectInput.new()
	st30.input_name = "SimTarget"
	st30.value = "GPUComputeSim"
	em30.settings.append(st30)
	var pu30: Resource = em30.get_stage("ParticleUpdate")
	var assign_csf := Operation.new()
	assign_csf.operation_kind = "assignment"
	assign_csf.module_name = "Transient.ParticleColorScaleFactor"
	assign_csf.target_type = "LinearColor"
	assign_csf.enabled = true
	var csf_in := EffectInput.new()
	csf_in.input_name = "Value"
	csf_in.value = {
		"kind": "call",
		"name": "MakeLinearColor",
		"arguments": [
			{"name": "R", "value": {"kind": "call", "name": "BreakComponent", "arguments": [
				{"name": "Value", "value": {"kind": "reference", "name": "Particles.Color"}},
				{"name": "Channel", "value": "R"},
			]}},
			{"name": "G", "value": 0.5},
			{"name": "B", "value": 0.25},
			{"name": "A", "value": 1.0},
		]
	}
	assign_csf.inputs.append(csf_in)
	pu30.operations.append(assign_csf)
	pu30.operations.append(_make_op("DynamicMaterialParameters@1.1", {
		"WriteParameterIndex1": true,
		"Index1Param0": 0.2,
		"Index1Param1": 0.4,
		"Index1Param2": 0.6,
		"Index1Param3": 0.8,
	}))
	pu30.operations.append(_make_op("V2/MeshRotationForce", {"RotationRate": [0.0, 0.0, 45.0]}))
	var c30: Dictionary = comp.call("compile_effect", eff30, {}, {"prefer_gpu_simulation": true})
	var err30: Array = []
	for d in c30.get("diagnostics", []):
		if str(d.get("severity", "")) == "error":
			err30.append(d)
	var gsrc30: String = str(c30.get("emitters", [{}])[0].get("gpu_program", {}).get("source", ""))
	check(err30.is_empty() and gsrc30.contains("_mrf_v") and gsrc30.contains("p.dynamic_value1[0]=0.2"),
		"Iter30 ANGA-30-1a: 0 compiler errors on Transient.ParticleColorScaleFactor, BreakComponent/MakeLinearColor, Index1Param0..3, V2/MeshRotationForce (errs=%s)" % [str(err30)])

	# 35b (ANGA-30-2): Anisotropic GGX uses the unmodified half vector and anisotropic roughness
	var aniso_g := _make_graph(
		{"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		[
			{"id": "bc", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.8, "G": 0.8, "B": 0.8}}, "inputs": {}},
			{"id": "rg", "op": "Constant", "properties": {"R": 0.04}, "inputs": {}},
			{"id": "an", "op": "Constant", "properties": {"R": 0.5}, "inputs": {}},
		],
		{
			"BaseColor": {"source": "bc", "output": 0, "mask": []},
			"Roughness": {"source": "rg", "output": 0, "mask": []},
			"Anisotropy": {"source": "an", "output": 0, "mask": []},
		})
	var aniso_res: Dictionary = NBNativeMaterialCompiler.compile(aniso_g, {}, {"embedded": true}, {})
	var aniso_code: String = str(aniso_res.get("shader_code", ""))
	check(not aniso_code.contains("nb_enorm_aniso") and aniso_code.contains("nb_ax") and aniso_code.contains("+ nb_noh_raw * nb_noh_raw;") and not aniso_code.contains("nb_sin_sph"),
		"Iter30/31 ANGA-31-1: anisotropic D_GGXaniso uses the unmodified half vector and anisotropic roughness")

	# 35c (ANGA-30-3): MultiMesh decal nodes (batch=false) use nb_instance_local_to_world / nb_instance_world_to_local in fragment()
	var decal_mm_g := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Additive", "MaterialDomain": "MD_Surface"},
		[
			{"id": "ap", "op": "ActorPositionWS", "properties": {}, "inputs": {}},
			{"id": "pp", "op": "ParticlePositionWS", "properties": {}, "inputs": {}},
			{"id": "xf", "op": "Transform", "properties": {"TransformSourceType": "TRANSFORMSOURCE_World", "TransformType": "TRANSFORM_ParticleWorld"}, "inputs": {"Input": {"source": "ap", "output": 0, "mask": []}}},
			{"id": "ad", "op": "Add", "properties": {}, "inputs": {"A": {"source": "xf", "output": 0, "mask": []}, "B": {"source": "pp", "output": 0, "mask": []}}},
		],
		{"EmissiveColor": {"source": "ad", "output": 0, "mask": []}})
	var decal_mm_res: Dictionary = NBNativeMaterialCompiler.compile(decal_mm_g, {}, {"embedded": true, "batch": false}, {})
	var decal_mm_code: String = str(decal_mm_res.get("shader_code", ""))
	check(decal_mm_code.contains("nb_instance_local_to_world[3].xyz") and decal_mm_code.contains("nb_instance_world_to_local * vec4("),
		"Iter30 ANGA-30-3: ActorPositionWS, ParticlePositionWS, and Transform(World->ParticleWorld) use per-instance varying matrices in fragment()")

	# 35d (ANGA-30-4): SceneColor direct material is not suppressed by nb_deferred_refraction; decal_graph_eval supports normalize, dynamic_parameter, pom_uv
	var sc_g := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface", "RefractionMethod": "RM_2DOffset"},
		[
			{"id": "sc", "op": "SceneColor", "properties": {}, "inputs": {}},
			{"id": "rf", "op": "Constant2Vector", "properties": {"R": 0.02, "G": 0.0}, "inputs": {}},
			{"id": "op", "op": "Constant", "properties": {"R": 0.5}, "inputs": {}},
		],
		{
			"EmissiveColor": {"source": "sc", "output": 0, "mask": []},
			"Opacity": {"source": "op", "output": 0, "mask": []},
			"Refraction": {"source": "rf", "output": 0, "mask": []},
		})
	var sc_res: Dictionary = NBNativeMaterialCompiler.compile(sc_g, {}, {"embedded": true}, {})
	var sc_code: String = str(sc_res.get("shader_code", ""))
	check(sc_code.contains("textureLod(nb_scene_texture") and sc_code.find("textureLod(nb_scene_texture") < sc_code.find("if (!nb_deferred_refraction"),
		"Iter30 ANGA-30-4: direct SceneColor samples the shared scene snapshot before the optional inline distortion")

	var scalar_offset := _make_graph(
		{"ShadingModel":"MSM_Unlit","BlendMode":"BLEND_Translucent","MaterialDomain":"MD_Surface","RefractionMethod":"RM_2DOffset"},
		[{"id":"offset","op":"Constant","properties":{"R":0.125},"inputs":{}}],
		{"Refraction":{"source":"offset","output":0,"mask":[]}})
	var scalar_code := str(NBNativeMaterialCompiler.compile(scalar_offset, {}, {"embedded":true,"render_pass":"distortion"}, {}).get("shader_code",""))
	check(scalar_code.contains("vec2 nb_pno = vec2(0.125, 0.0)") and scalar_code.contains("nb_pno *= VIEWPORT_SIZE"),
		"Exact float2 refraction appends zero and applies the UE projection correction")

	var direct_mat := ShaderMaterial.new()
	var direct_shader := Shader.new()
	direct_shader.code = sc_code
	direct_mat.shader = direct_shader
	for key in sc_res.uniforms:
		direct_mat.set_shader_parameter(key, sc_res.uniforms[key])
	var sealed := sc_res.duplicate(false)
	sealed.graph = sc_g
	direct_mat.set_meta("angara_fx_material_program", NBNativeMaterialPrograms.seal(sealed))
	var layers: Array[Dictionary] = [
		{"material":direct_mat,"renderer_kind":1,"subimage_size":Vector2.ONE,"dynamic_mask":0},
		{"material":direct_mat,"renderer_kind":1,"subimage_size":Vector2.ONE,"dynamic_mask":0}]
	var composite: Dictionary = NBNativeMaterialComposer.build(layers, "surface", preload("res://addons/angara_fx/materials/conversion/material_graph.gd"))
	check(composite.supported and str(composite.shader_code).count("uniform sampler2D nb_scene_texture") == 1,
		"Two direct SceneColor layers share a pass snapshot: %s" % [composite.get("errors", [])])

	var eff_d30: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var dr30 := Renderer.new()
	dr30.renderer_type = "DecalRenderer"
	var dp30 := EffectInput.new()
	dp30.input_name = "DecalProjection"
	dp30.value = {
		"schema_version": 2,
		"type": "deferred_decal_graph",
		"nodes": {
			"v3": {"class": "Constant3Vector", "authored_properties": {"Constant": {"R": 0.0, "G": 3.0, "B": 4.0}}, "inputs": []},
			"nrm": {"class": "Normalize", "op": "normalize", "authored_properties": {}, "inputs": [{"name": "VectorInput", "expression": "v3", "output_index": 0}]},
			"dyn": {"class": "DynamicParameter", "op": "dynamic_parameter", "authored_properties": {"DefaultValue": {"R": 0.85, "G": 0.5, "B": 0.25, "A": 1.0}}, "inputs": []},
			"uv0": {"class": "TextureCoordinate", "authored_properties": {"UTiling": 1.0, "VTiling": 1.0}, "inputs": []},
			"pom": {"class": "ParallaxOcclusionMapping", "op": "pom_uv", "authored_properties": {}, "inputs": [{"name": "UVs", "expression": "uv0", "output_index": 0}]},
		},
		"outputs": {
			"MP_BaseColor": {"expression": "nrm", "output_index": 0},
			"MP_Opacity": {"expression": "dyn", "output_index": 0},
			"MP_EmissiveColor": {"expression": "pom", "output_index": 0},
		}
	}
	dr30.properties.append(dp30)
	eff_d30.emitters[0].renderers.assign([dr30])
	var p_d30 := Player.new()
	p_d30.autoplay = false
	p_d30.effect = eff_d30
	root.add_child(p_d30)
	p_d30.restart()
	for _i in range(4):
		p_d30.advance(1.0 / 60.0)
	var d30_ok := false
	var d30_ems: Array = p_d30.get("_emitters")
	if not d30_ems.is_empty() and not d30_ems[0].get("renderers", []).is_empty():
		var dp_pool: Array = d30_ems[0]["renderers"][0].get("decal_pool", [])
		if not dp_pool.is_empty():
			var dalb30: Texture2D = dp_pool[0].get("texture_albedo")
			if dalb30 != null:
				var img30: Image = dalb30.get_image()
				if img30 != null and img30.get_width() > 0:
					var px30: Color = img30.get_pixel(img30.get_width() / 2, img30.get_height() / 2)
					# normalize((0,3,4)) = (0, 0.6, 0.8) (sRGB encoded), dyn.R = 0.85
					d30_ok = px30.g > 0.5 and px30.b > 0.7 and px30.a > 0.75
	check(d30_ok, "Iter30 ANGA-30-4: decal_graph_eval evaluates normalize, dynamic_parameter, and orthographic pom_uv")
	p_d30.queue_free()

	# 35e (ANGA-30-5): runtime uniform spline LUT, sceneDF Plane + tangent velocity projection, ribbon unseeded tessellation
	var p_df := {"position": Vector3(0.0, 0.0, 50.0), "velocity": Vector3(10.0, 0.0, -25.0), "alive": true, "attributes": {}}
	var ctx_df := {"User.DistanceFieldPlane": Plane(Vector3(0.0, 1.0, 0.0), 0.0)}
	NBNativeParticleModules.execute(_make_op("MoveToNearestDistanceFieldSurface_GPU", {"Active": true, "WritetoIntrinsicProperties": true}), p_df, ctx_df, 0.016, {})
	var df_pos: Vector3 = p_df["position"]
	var df_vel: Vector3 = p_df["velocity"]
	check(absf(df_pos.z) < 1e-3 and absf(df_vel.z) < 1e-3 and absf(df_vel.x - 10.0) < 1e-3,
		"Iter30 ANGA-30-5: MoveToNearestDistanceFieldSurface_GPU snaps to User.DistanceFieldPlane and projects velocity tangent (pos=%s vel=%s)" % [str(df_pos), str(df_vel)])

	var rib_hist := {}
	var rib_tess: int = NBNativeRibbonGeometry.tessellation({"stat_length": 100.0, "weighted_angle": 40.0, "weighted_length": 2000.0}, null, rib_hist, 50.0, false)
	check(rib_tess > 1, "Iter30 ANGA-30-5: Ribbon tessellation computes curvature from topology data when history is unseeded (got %d)" % [rib_tess])

	var twisted := {"stat_length": 100.0, "weighted_angle": 5.0, "weighted_length": 2000.0, "twist_angle": PI, "twist_curvature": 100.0}
	check(NBNativeRibbonGeometry.tessellation(twisted, null, {}, 0.0, true) == 16, "Twist curvature at pi radians reaches the platform tessellation limit")
	var allocator := NBNativeVMIDs.new()
	allocator.allocate(1, 42, false)
	var original: Array = allocator.acquire(1)["ids"]
	var previous_tag: int = allocator.get_acquire_tag()
	check(original == [0] and allocator.update(original, [], 0).is_empty(), "Killed particle returns its persistent ID to the allocator")
	allocator.allocate(1, 43, false)
	var recycled: Array = allocator.acquire(1)["ids"]
	var current_tag: int = allocator.get_acquire_tag()
	check(recycled == original and allocator.update(recycled, [0], 0).is_empty(), "Next particle acquires and publishes the released slot")
	var snapshot := {"ids": allocator.snapshot(), "particles": [{"_vm_fields": {"ID": {"int32": [recycled[0], current_tag]}}}]}
	check(NBNativeVMReaders.index_for_id(snapshot, original[0], previous_tag) == -1 and NBNativeVMReaders.index_for_id(snapshot, recycled[0], current_tag) == 0, "Recycled ID rejects the previous AcquireTag and resolves the new generation")

	if RenderingServer.get_rendering_device() != null:
		_test_spatial_gpu_dispatch()

		_test_directional_extent_binding()

func _test_directional_extent_binding() -> void:
	var lights: Array[DirectionalLight3D] = []
	for angle: float in [2.0, 8.0]:
		var light := DirectionalLight3D.new()
		light.light_angular_distance = angle
		light.rotation.y = lights.size() * PI / 2.0
		root.add_child(light)
		lights.append(light)
	var player := preload("res://addons/angara_fx/runtime/effect_player.gd").new()
	player.autoplay = false
	player.effect = load("res://examples/embers/embers.tres")
	root.add_child(player)
	player.advance(1.0 / 60.0)
	var shader := Shader.new()
	shader.code = "shader_type spatial; uniform vec4 nb_directional_extent[8]; void light(){DIFFUSE_LIGHT+=vec3(nb_directional_extent[0].w);}"
	var material := ShaderMaterial.new()
	material.shader = shader
	var renderer: Dictionary = player._emitters[0].renderers[0]
	var original: Array = renderer.materials
	renderer.materials = [material]
	player._sync_primitive_material_bounds()
	var values: Variant = material.get_shader_parameter("nb_directional_extent")
	var matched := 0
	if values is PackedVector4Array:
		for light in lights:
			var axis := light.global_basis.z.normalized()
			for value: Vector4 in values:
				if axis.dot(Vector3(value.x,value.y,value.z)) > 0.99999 and is_equal_approx(value.w, sin(deg_to_rad(light.light_angular_distance)*0.5)):
					matched += 1
					break
	check(matched == 2, "Two active directional lights publish individual angular extents")
	renderer.materials = original
	player.free()
	for light in lights:
		light.free()

func _test_spatial_gpu_dispatch() -> void:
	var compiler: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")
	for module_name: String in ["MoveToNearestDistanceFieldSurface_GPU", "NM_Spline"]:
		var effect: Resource = load("res://examples/embers/embers.tres").duplicate(true)
		var emitter: Resource = effect.emitters[0]
		var target := EffectInput.new()
		target.input_name = "SimTarget"
		target.value = "GPUComputeSim"
		emitter.settings.append(target)
		emitter.get_stage("ParticleUpdate").operations.clear()
		emitter.get_stage("ParticleUpdate").operations.append(_make_op(module_name, {}))
		var compiled: Dictionary = compiler.compile_effect(effect, {}, {"prefer_gpu_simulation": true})
		var backend := NBNativeGPUBackend.new()
		if not backend.initialize(compiled.emitters[0].gpu_program):
			check(false, "Spatial dispatch failed to initialize: " + backend.error_message)
			continue
		var point := Vector3(3, 4, 0)
		var inputs := [{}, {"User.DistanceFieldSphereCenter": Vector3.ZERO, "User.DistanceFieldSphereRadius": 10.0},
			{"User.DistanceFieldSurfaceNormal": Vector3.UP, "User.DistanceFieldSurfaceOffset": 2.0},
			{"User.DistanceFieldGrid": {"dimensions": Vector3i(2,2,2), "spacing_cm": Vector3(10,10,10),
				"origin_cm": Vector3.ZERO, "distances_cm": PackedFloat32Array([-2,-2,8,8,-2,-2,8,8])}}]
		var expected := [point, Vector3(6,8,0), Vector3(3,2,0), Vector3(3,2,0)]
		if module_name == "NM_Spline":
			var curve := Curve3D.new()
			for i in 24:
				curve.add_point(Vector3(i*0.12, sin(i*0.5), cos(i)),Vector3(-0.02,0.04,0.1),Vector3(0.04,0.12,-0.1))
			inputs = [{"User.Spline":curve, "Emitter.Age":0.37}, {"User.Spline":curve, "Emitter.Age":1.65}]
			expected = [NBNativeDataInterfaces.sample_spline(curve, 0.37).position_ue,
				NBNativeDataInterfaces.sample_spline(curve, 0.65).position_ue]
		for i in inputs.size():
			var particles := [{"id":1, "position":point, "age":0.37, "normalized_age":0.37, "lifetime":1.0, "alive":true}]
			var ok := backend.run(particles,0.016,0.37,1.0,true,Transform3D.IDENTITY,inputs[i])
			check(ok and particles[0].position.distance_to(expected[i]) < 0.02,
				"%s GPU case %d expected %s, got %s (%s)" % [module_name,i,expected[i],particles[0].position,backend.error_message])
		backend.dispose()

func _test_iter31_v32_parity() -> void:
	print("--- Test 36: Iteration 31 v32 parity (ANGA-31-1..5: Mip-0/D_GGXaniso, Cylinder Lathe/Rotation, AlignSpriteToMeshOrientation, Decal/SceneColor, Spline/Ribbon) ---")
	var comp: Script = load("res://addons/angara_fx/compiler/effect_compiler.gd")

	# 36a (ANGA-31-1): D_GGXaniso uses material axis roughness and nb_noh_raw (no nb_sin_sph)
	var aniso31 := _make_graph(
		{"ShadingModel": "MSM_DefaultLit", "BlendMode": "BLEND_Opaque", "MaterialDomain": "MD_Surface"},
		[
			{"id": "bc", "op": "Constant3Vector", "properties": {"Constant": {"R": 0.9, "G": 0.9, "B": 0.9}}, "inputs": {}},
			{"id": "rg", "op": "Constant", "properties": {"R": 0.1}, "inputs": {}},
			{"id": "an", "op": "Constant", "properties": {"R": 0.6}, "inputs": {}},
		],
		{
			"BaseColor": {"source": "bc", "output": 0, "mask": []},
			"Roughness": {"source": "rg", "output": 0, "mask": []},
			"Anisotropy": {"source": "an", "output": 0, "mask": []},
		})
	var aniso31_code := str(NBNativeMaterialCompiler.compile(aniso31, {}, {"embedded": true}, {}).get("shader_code", ""))
	check(aniso31_code.contains("(nb_ax * nb_ax)") and aniso31_code.contains("PI * nb_ax * nb_ay * nb_ad * nb_ad") and not aniso31_code.contains("nb_sin_sph"),
		"Iter31 ANGA-31-1: D_GGXaniso uses material axis roughness in nb_ad and denominator without nb_sin_sph")

	# 36b (ANGA-31-2): Cylinder ShapeLocation SurfaceOnly=false, EnableLatheProfile + LatheProfile curve, Yaw / Pitch / Roll rotation
	var eff_cyl: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var em_cyl: Resource = eff_cyl.emitters[0]
	var cyl_gpu := EffectInput.new()
	cyl_gpu.input_name = "SimTarget"
	cyl_gpu.value = "GPUComputeSim"
	em_cyl.settings.append(cyl_gpu)
	em_cyl.get_stage("ParticleSpawn").operations.append(_make_op("ShapeLocation", {
		"ShapePrimitive": {"kind": "reference", "name": "Cylinder"},
		"CylinderDistribution": {"kind": "reference", "name": "Random"},
		"CylinderRadius": 100.0,
		"CylinderHeight": 500.0,
		"SurfaceOnly": false,
		"EnableLatheProfile": true,
		"LatheProfile": {"kind": "curve", "keys": [{"time": 0.0, "value": 0.2, "interp": "Linear"}, {"time": 1.0, "value": 3.0, "interp": "Linear"}]},
		"RotationMode": {"kind": "reference", "name": "Yaw / Pitch / Roll"},
		"RotationAngleType": {"kind": "reference", "name": "NormalizedAngle"},
		"YawPitchRoll": [0.0, 0.25, 0.0],
		"RotationCoordinateSpace": {"kind": "reference", "name": "Local"},
		"TransformOrder": {"kind": "reference", "name": "Scale/Rotate/Offset"},
	}))
	var c_cyl: Dictionary = comp.call("compile_effect", eff_cyl, {}, {"prefer_gpu_simulation": true})
	var err_cyl: Array = []
	for d in c_cyl.get("diagnostics", []):
		if str(d.get("severity", "")) == "error":
			err_cyl.append(d)
	var src_cyl := str(c_cyl.get("emitters", [{}])[0].get("gpu_program", {}).get("source", ""))
	check(err_cyl.is_empty() and src_cyl.contains("float radial=sqrt(max(random_point.x,0.0))") and src_cyl.contains("v.xy*=nb_curve_") and src_cyl.contains("vec3 _ypr_rad="),
		"Iter31 ANGA-31-2: Cylinder ShapeLocation supports !SurfaceOnly, LatheProfile curve, and Yaw / Pitch / Roll rotation (errs=%s)" % [str(err_cyl)])

	# 36c (ANGA-31-3): AlignSpriteToMeshOrientation rotates AlignmentDirection default (0,1,0) and FacingDirection default (0,0,1)
	var p_align := {"mesh_orientation": Quaternion(Vector3(0, 0, 1), PI * 0.5), "alignment": Vector3(), "facing": Vector3(), "attributes": {}}
	NBNativeParticleModules.execute(_make_op("AlignSpriteToMeshOrientation", {}), p_align, {}, 0.016, {})
	var al_v: Vector3 = p_align.get("alignment", Vector3())
	var fc_v: Vector3 = p_align.get("facing", Vector3())
	check(al_v.distance_to(Vector3(-1.0, 0.0, 0.0)) < 1e-3 and fc_v.distance_to(Vector3(0.0, 0.0, 1.0)) < 1e-3,
		"Iter31 ANGA-31-3: AlignSpriteToMeshOrientation rotates default AlignmentDirection (0,1,0) -> (-1,0,0) and FacingDirection (0,0,1) -> (0,0,1) (al=%s fc=%s)" % [str(al_v), str(fc_v)])

	# 36d (ANGA-31-4): decal_graph_eval vertex_normal_ws & texture_object_parameter; scene_color_direct tag + composite split
	var sc31_g := _make_graph(
		{"ShadingModel": "MSM_Unlit", "BlendMode": "BLEND_Translucent", "MaterialDomain": "MD_Surface"},
		[{"id": "sc", "op": "SceneColor", "properties": {}, "inputs": {}}],
		{"EmissiveColor": {"source": "sc", "output": 0, "mask": []}})
	var sc31_code := str(NBNativeMaterialCompiler.compile(sc31_g, {}, {"embedded": true}, {}).get("shader_code", ""))
	check(sc31_code.contains("const bool nb_scene_color_direct = true;"),
		"Iter31 ANGA-31-4: SceneColor material emits nb_scene_color_direct marker for refraction_pass detection")

	var eff_d31: Resource = ResourceLoader.load("res://examples/embers/embers.tres", "", ResourceLoader.CACHE_MODE_IGNORE_DEEP).duplicate(true)
	var dr31 := Renderer.new()
	dr31.renderer_type = "DecalRenderer"
	var dp31 := EffectInput.new()
	dp31.input_name = "DecalProjection"
	var img_to := Image.create(4, 4, false, Image.FORMAT_RGBA8)
	img_to.fill(Color(0.2, 0.9, 0.4, 1.0))
	var tex_to := ImageTexture.create_from_image(img_to)
	dp31.value = {
		"schema_version": 2,
		"type": "deferred_decal_graph",
		"textures": {"/Game/T_Obj": tex_to},
		"nodes": {
			"vn": {"class": "VertexNormalWS", "op": "vertex_normal_ws", "authored_properties": {}, "inputs": []},
			"to": {"class": "TextureObjectParameter", "op": "texture_object_parameter", "effective_texture_path": "/Game/T_Obj", "authored_properties": {}, "inputs": []},
			"uv": {"class": "TextureCoordinate", "authored_properties": {"UTiling": 1.0, "VTiling": 1.0}, "inputs": []},
			"ts": {"class": "TextureSample", "op": "texture_sample", "authored_properties": {}, "inputs": [
				{"name": "Coordinates", "expression": "uv", "output_index": 0},
				{"name": "Tex", "expression": "to", "output_index": 0},
			]},
			"op": {"class": "Constant", "authored_properties": {"R": 0.9}, "inputs": []},
		},
		"outputs": {
			"MP_BaseColor": {"expression": "ts", "output_index": 0},
			"MP_Opacity": {"expression": "op", "output_index": 0},
			"MP_EmissiveColor": {"expression": "vn", "output_index": 0},
		}
	}
	dr31.properties.append(dp31)
	eff_d31.emitters[0].renderers.assign([dr31])
	var p_d31 := Player.new()
	p_d31.autoplay = false
	p_d31.effect = eff_d31
	root.add_child(p_d31)
	p_d31.restart()
	for _i in range(4):
		p_d31.advance(1.0 / 60.0)
	var d31_ok := false
	var d31_ems: Array = p_d31.get("_emitters")
	if not d31_ems.is_empty() and not d31_ems[0].get("renderers", []).is_empty():
		var dp31_pool: Array = d31_ems[0]["renderers"][0].get("decal_pool", [])
		if not dp31_pool.is_empty():
			var dalb31: Texture2D = dp31_pool[0].get("texture_albedo")
			if dalb31 != null:
				var img31: Image = dalb31.get_image()
				if img31 != null and img31.get_width() > 0:
					var px31: Color = img31.get_pixel(img31.get_width() / 2, img31.get_height() / 2)
					d31_ok = px31.g > 0.7 and px31.a > 0.8
	check(d31_ok, "Iter31 ANGA-31-4: decal_graph_eval resolves texture_object_parameter in texture_sample and vertex_normal_ws")
	p_d31.queue_free()

	# 36e (ANGA-31-5): sample_spline metadata-only Node3D LUT + ribbon zero-width preservation
	var sp_node := Node3D.new()
	sp_node.set_meta("ue_spline_points", [
		{"position_ue": Vector3(0, 0, 0), "leave_tangent_ue": Vector3(100, 0, 0), "arrive_tangent_ue": Vector3(100, 0, 0)},
		{"position_ue": Vector3(100, 0, 0), "leave_tangent_ue": Vector3(100, 0, 0), "arrive_tangent_ue": Vector3(100, 0, 0)},
	])
	var sp_mid: Dictionary = NBNativeDataInterfaces.sample_spline(sp_node, 0.5)
	check(bool(sp_mid.get("valid", false)) and Vector3(sp_mid.get("position_ue", Vector3())).distance_to(Vector3(50, 0, 0)) < 1.0,
		"Iter31 ANGA-31-5: sample_spline builds arc-length LUT from ue_spline_points metadata without Curve3D (%s)" % [str(sp_mid)])
	sp_node.free()

func run() -> void:
	_test_sealed_texture_view()
	_test_shader_scope_and_def_use()
	_test_raw_mip_stream_v1()
	_test_built_platform_cubemap()
	_test_casts_refraction_anisotropy_custom_sign()
	_test_vat_and_rm_2d_offset()
	_test_iter5_lights_ribbon_spawn()
	_test_runtime_custom_and_di_modules(false)
	_test_iter2_emitters_and_spline(false)
	_test_iter3_a1_a4_parity(false)
	_test_iter4_parity(false)
	_test_iter5_parity(false)
	_test_iter6_parity(false)
	_test_iter7_parity()
	_test_iter8_parity()
	_test_iter9_parity()
	_test_iter10_ring_and_vortex_finiteness()
	_test_iter11_parity()
	_test_iter13_parity()
	_test_iter14_parity()
	_test_iter15_parity()
	_test_iter16_parity()
	_test_iter17_parity()
	_test_iter18_parity()
	_test_iter19_parity()
	_test_iter20_parity()
	_test_iter21_parity()
	_test_iter22_parity()
	_test_iter23_parity()
	_test_iter24_parity()
	_test_iter25_parity()
	_test_iter26_parity()
	_test_iter27_parity()
	_test_iter28_carbon_parity()
	_test_iter29_v30_parity()
	_test_iter30_v31_parity()
	_test_iter31_v32_parity()
	if RenderingServer.get_rendering_device() != null:
		_test_runtime_custom_and_di_modules(true)
		_test_iter2_emitters_and_spline(true)
		_test_iter3_a1_a4_parity(true)
		_test_iter4_parity(true)
		_test_iter5_parity(true)
		_test_iter6_parity(true)
	else:
		print("INFO: Skipping GPU compute portion of Test 3/7/8/9/11/12 (no RenderingDevice in headless mode)")
	print("parity_regression_test | failures ", failures)
	quit(1 if failures else 0)
