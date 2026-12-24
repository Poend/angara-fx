extends SceneTree
## The liquid renderer replaces the ray intersection, not the surface graph.
const Graph = preload("res://addons/angara_fx/materials/conversion/material_graph.gd")
const Flip = preload("res://addons/angara_fx/compiler/grid3d_flip.gd")
var checks := 0
var failures := 0

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ",label)

func trace_graph() -> Resource:
	var graph := Graph.new()
	graph.material_properties = {"ShadingModel":"MSM_SingleLayerWater","BlendMode":"BLEND_Masked","tangent_space_normal":false}
	graph.parameters = {"scalar":{"Film":0.28,"Opacity":0.31},"vector":{}}
	var pins := {}
	for key in ["VolumeTexture","WorldGridExtents","LocalRayStart","LocalRayDir","SceneDepth","ComputeNormals"]:
		pins[key] = {}
	graph.nodes.assign([
		{"id":"intersection","op":"Custom","inputs":pins,"properties":{
			"OutputType":"CMOT_Float4","AdditionalOutputs":[{"OutputName":"Depth"},{"OutputName":"Whitewater"},
			{"OutputName":"GridPosition","OutputType":"CMOT_Float3"}]}},
		{"id":"film","op":"ScalarParameter","inputs":{},"properties":{"ParameterName":"Film"}}])
	graph.outputs = {
		"BaseColor":{"source":"intersection","output":3},
		"Normal":{"source":"intersection","mask":[0,1,2]},
		"EmissiveColor":{"source":"inactive","use_constant":true},
		"Roughness":{"source":"intersection","output":2},
		"Specular":{"source":"intersection","output":1},
		"Opacity":{"source":"film"}}
	return graph

func seal(graph: Resource) -> ShaderMaterial:
	var mat := ShaderMaterial.new()
	mat.shader = Shader.new()
	mat.shader.code = "shader_type spatial;\nuniform float p9 = 0.28;\nvoid fragment(){ALBEDO=vec3(p9);}"
	var program := NBNativeMaterialPrograms.seal({"shader_code":mat.shader.code,"graph":graph,"uniforms":{"p9":0.28},
		"parameter_bindings":[{"parameter":"Film","kind":"scalar","uniform":"p9"}]})
	mat.set_meta("angara_fx_material_program",program)
	mat.set_shader_parameter("p9",0.47)
	return mat

func renderer(mat: ShaderMaterial, gate: String, enabled := true) -> Resource:
	var result := Flip.Renderer.new()
	result.material = mat
	result.enabled = enabled
	result.properties.append(Flip._pin("RendererEnabledBinding",{"dataSetName":"Control."+gate}))
	return result

func _initialize() -> void:
	var graph := trace_graph()
	var source := seal(graph)
	source.resource_name = "Renamed"
	var emitter := Flip.Emitter.new()
	var alternate := seal(trace_graph())
	emitter.renderers.assign([renderer(alternate,"UseDirectSDFRendering",false),renderer(alternate,"DebugSliceRender"),
		renderer(alternate,"UseScreenSpaceRendering"),renderer(source,"UseDirectSDFRendering")])
	check(Flip._water_material(emitter) == source,"the direct pass selects its own material")
	var params := Flip._extract_water_material_params(source)
	check(is_equal_approx(params.surface_opacity,0.31),"embedded parameter defaults need no sibling files")
	var compiled := NBNativeMaterialCompiler.compile_fluid_surface(source)
	var body := str(compiled.get("body",""))
	check(not body.is_empty() and not compiled.has("diagnostics"),"typed intersection compiles")
	for symbol in ["nb_liquid_hit","nb_liquid_normal","nb_liquid_depth","nb_liquid_whitewater"]:
		check(symbol in body,"expose "+symbol)
	check("nb_liquid_emission = vec3(0.0, 0.0, 0.0)" in body,"disabled emissive wire")
	var slots: Array = compiled.get("parameter_bindings",[])
	var name := str(slots[0].uniform) if slots.size() == 1 else ""
	check(name != "p9" and is_equal_approx(compiled.get("uniforms",{}).get(name,-1.0),0.47),"live overrides survive reordered slots")
	if not body.is_empty():
		var shader := Shader.new()
		shader.code = Flip.WaterSurfaceMaterial.shader.code.replace("// NB_LIQUID_HEADER", compiled.header).replace("// NB_LIQUID_BODY", body)
		check(not shader.get_shader_uniform_list().is_empty(),"the assembled shader is valid")
	graph.nodes[0].inputs.erase("VolumeTexture")
	check(NBNativeMaterialCompiler.compile_fluid_surface(source).is_empty(),"reject a stale program seal")
	check(NBNativeMaterialCompiler.compile_fluid_surface(seal(graph)).is_empty(),"leave other Custom nodes untouched")
	var mesh := Graph.new()
	mesh.material_properties = {"ShadingModel":"MSM_Unlit","BlendMode":"BLEND_Opaque"}
	mesh.nodes.assign([{"id":"height","op":"Constant","properties":{"R":2.5},"inputs":{}}])
	mesh.outputs = {
		"EmissiveColor":{"source":"inactive","constant":[0.25,0.5,0.75],"use_constant":true},
		"WorldPositionOffset":{"source":"height","constant":[4.0,3.0,2.0],"use_constant":true},
		"PixelDepthOffset":{"source":"height","constant":4.5,"use_constant":true}}
	var result := NBNativeMaterialCompiler.compile(mesh,{},{},{})
	check(result.diagnostics.is_empty(),"inline constants bypass retained expressions")
	var code := str(result.shader_code)
	check("vec3(0.25, 0.5, 0.75)" in code,"constant color reaches the material output")
	check("nb_wpo_ue = vec3(2.5, 2.5, 2.5)" in code,"vertex displacement ignores the inline switch")
	check("nb_pdo = 2.5" in code,"depth displacement ignores the inline switch")
	print("Water surface | checks ",checks," | failures ",failures)
	quit(1 if failures else 0)
