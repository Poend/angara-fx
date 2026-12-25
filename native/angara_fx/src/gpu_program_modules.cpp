#include "authored_operation.h"
#include "particle_state_ops.h"
#include "gpu_program.h"
#include "distance_field_box.h"
#include "fluid_source_attributes.h"
#include "effect_compiler.h"
#include <godot_cpp/classes/json.hpp>
namespace godot::nbgpu {
using nbcompiler::named;
using nbcompiler::reference;
String Builder::mesh_triangle(const String &seeds, int64_t counter, const String &on_sample, const String &on_empty) {
    const String packet = int_parameter("_NB.StaticMeshPacket");
    auto draw = [&](int offset) -> String {
        if (counter < 0)
            return "nb_random(p)";
        return cat({"nb_ue_rand3(smSeed.x,smSeed.y,smSeed.z,", integer(counter + offset), "u).x"});
    };
    // RandomSection consumes both draws even for a single section. An optional
    // triangle alias table consumes one more draw before the barycentric pair.
    return cat({"{\nint base=int(", packet, "); uvec3 smSeed=", seeds, ";\n"
                "if(base>0){\n"
                "int s=int(", draw(1), "*params.data[base].x);\n"
                "vec4 info=params.data[base+1+s];\n"
                "if(", draw(2), ">=info.z) info=params.data[base+1+int(info.w)];\n"
                "int localTri=int(", draw(3), "*info.y);\n"
                "float first=", draw(4), "; float ry=", draw(5), ";\n"
                "int tableBase=int(params.data[base].y);\n"
                "if(tableBase>0){\n"
                "  int sectionStart=(int(info.x)-1-int(params.data[base].x))/4;\n"
                "  vec2 entry=params.data[base+tableBase+sectionStart+localTri].xy;\n"
                "  if(first>=entry.x) localTri=int(entry.y);\n"
                "  first=ry; ry=", draw(6), ";\n"
                "}\n"
                "int tri=base+int(info.x)+4*localTri; float sr=sqrt(first);\n"
                "vec3 bary=vec3(1.0-sr,sr*(1.0-ry),sr*ry);\n"
                "vec4 v=params.data[tri]*bary.x+params.data[tri+1]*bary.y+params.data[tri+2]*bary.z;\n",
                on_sample, "\n}else{", on_empty, "}\n}"});
}

String Builder::module() {
    if (nbcompiler::equal(operation->get("operation_kind"), String("assignment")))
        return assignment();
    String name = operation->get("module_name");
    auto reader_slot = [&](const Dictionary &column) -> int {
        if (reader_columns.is_empty())
            helpers.append("void nb_read_vector4(int col,int index,out bool valid,out vec4 value){\n"
                "  ivec3 h=floatBitsToInt(params.data[NB_READER_BASE+col].xyz);\n"
                "  valid=index>=h.z && index-h.z<h.y; value=vec4(0.0);\n"
                "  if(valid) value=params.data[NB_READER_BASE+h.x+(index-h.z)];\n}\n"
                "void nb_read_vector(int col,int index,out bool valid,out vec3 value){\n"
                "  vec4 v; nb_read_vector4(col,index,valid,v); value=v.xyz;\n}\n"
                "void nb_read_quat(int col,int index,out bool valid,out vec4 value){\n"
                "  nb_read_vector4(col,index,valid,value); if(!valid) value=vec4(0,0,0,1);\n}");
        int slot = reader_columns.find(column);
        if (slot < 0) { slot = reader_columns.size(); reader_columns.append(column); }
        return slot;
    };
    if (reader_modules.has(operation->get("stable_id"))) {
        Dictionary reader = reader_modules[operation->get("stable_id")];
        String code = reader["code"];
        Array reads = reader.get("reads", Array::make(reader));
        for (int i = 0; i < reads.size(); ++i) {
            Dictionary read = reads[i], column;
            column["source"] = reader["source"];
            column["attribute"] = read["attribute"];
            column["has_attribute"] = read["has_attribute"];
            if (read.has("fixed_index")) column["fixed_index"] = read["fixed_index"];
            const int slot = reader_slot(column);
            code = code.replace("NB_COLUMN_" + integer(i) + ",", integer(slot) + ",");
            if (reads.size() == 1) code = code.replace("NB_COLUMN,", integer(slot) + ",");
        }
        Dictionary outputs = reader.get("outputs", Dictionary());
        Array fields = outputs.keys();
        for (int i = 0; i < fields.size(); ++i) {
            const String key = fields[i];
            const String output = module_outputs["Particles." + key];
            code = code.replace(cat({"NB_OUTPUT_", key, " "}), cat({output, " "}));
        }
        Dictionary pins = reader["pins"];
        Array keys = pins.keys();
        for (int i = 0; i < keys.size(); ++i) {
            String key = keys[i];
            code = code.replace("NB_INPUT_" + key + " ", "(" + input(key,Variant(),pins[key]) + ") ");
        }
        return code;
    }
    if (name == nbfluid::colored_smoke_spin) {
        String output = module_outputs.get("Output.SpinPosition.SweepParam", "");
        return cat({"uint seed=uint(",input("SeedPerParticle",0,"int"),");",
            "float rr=nb_ue_rand3(seed,12u,0u,1u).x,zz=nb_ue_rand3(seed,37u,0u,2u).x,sweep=nb_ue_rand3(seed,0u,0u,3u).x;",
            "vec3 axis=nb_safe_direction(",input("Axis",Array::make(0,1,0),"vec3"),");",
            "vec3 v=vec3(",input("Radius",100.),"*mix(1.0,rr,clamp(",input("RadiusRandomizeGain",.2),",0.0,1.0)),0.0,",input("Length",50.),"*(zz-0.5));",
            "vec3 cr=cross(vec3(0,0,1),axis);v=axis.z < -0.999999 ? vec3(v.x,-v.y,-v.z) : v+cross(cr,v)+cross(cr,cross(cr,v))/(1.0+axis.z);",
            "float speed=",input("SpinSpeed",2.),",theta=speed*",expression(reference("Emitter.Age"),"float","spin_age"),"+sweep*6.28318530718;",
            "vec3 ortho=cross(axis,v),axial=axis*dot(axis,v),radial=v-axial;",
            "vec3 now=axial+radial*cos(theta)+ortho*sin(theta),last=axial+radial*cos(theta-speed*dt)+ortho*sin(theta-speed*dt);",
            "p.presolve_position=p.position;p.position=now+",input("Offset",Array::make(0,0,335),"vec3"),";p.velocity=dt>0.0?(now-last)/dt:vec3(0);",
            output.is_empty()?String():output+"=sweep;"});
    }
    if (name == "CalculateAccurateVelocity") {
        return cat({"if(",input("Enabled",true,"bool")," && ",input("SetIntrinsicVariables",true,"bool")," && dt>0.0 && (",
            input("CalculateAccurateVelocityOnFirstFrame",false,"bool")," || p.age>=dt)) p.velocity=(",
            input("CurrentPosition",reference("Particles.Position"),"vec3"),"-",input("PreviousPosition",reference("Particles.Previous.Position"),"vec3"),
            ")*",input("InverseDeltaTime",reference("Engine.InverseDeltaTime")),";"});
    }
    if (name == nbfluid::source_module || name == nbfluid::source_module_v4 ||
        name == nbfluid::source_module_v2 ||
        name == "/NiagaraFluids/Modules/Particles/SetFluidSourceAttributes") {
        Variant channel = operation->call("get_input", "WritetoDataChannel(Experimental)", false, 0);
        if (channel.get_type() == Variant::BOOL && bool(channel))
            return unsupported("fluid source data channel publication");
        String code;
        // Snapshot the inputs before writing any attributes so links to the old map remain valid.
        for (const auto &field : nbfluid::source_fields) {
            if (!attribute_rows.has(field.name))
                continue;
            if (!field.pin) continue;
            Variant fallback = String(field.type) == "vec3"
                                   ? Variant(Array::make(0, 0, 0))
                                   : (String(field.type) == "vec4" ? Variant(Array::make(1, 1, 1, 1)) : Variant(1.0));
            String value = input(field.pin, fallback, field.type);
            if (String(field.pin) == "Velocity")
                value = "(" + value + ")*" + input("VelocityScale", 1.0);
            code += cat({field.type, " fluid_", field.pin, "=", value, ";\n"});
        }
        for (const auto &field : nbfluid::source_fields) {
            if (!attribute_rows.has(field.name))
                continue;
            String slot = Dictionary(attribute_rows[field.name])["slot"].stringify();
            String target = "p.attributes[" + slot + "]";
            if (!field.pin) {
                if (attribute_rows.has("Particles.fluids_source_radius")) {
                    String radius = Dictionary(attribute_rows["Particles.fluids_source_radius"])["slot"].stringify();
                    code += target + "=p.attributes[" + radius + "];\n";
                }
            } else {
                String mask = String(field.type) == "float" ? ".x" : (String(field.type) == "vec3" ? ".xyz" : "");
                code += target + mask + "=fluid_" + field.pin + ";\n";
            }
        }
        return code.is_empty() ? String("/* fluid source attributes */\n") : code;
    }
    if (name == "V2/InitializeParticle")
        return initialize();
    if (name == "InitializeRibbon@1.0") {
        String code = cat({
            "if(", input("WriteLifetime", true, "bool"), ") p.lifetime=", input("Lifetime", 1.0), ";\n",
            "if(", input("WriteColor", true, "bool"), ") p.color=", input("Color", Array::make(1, 1, 1, 1), "vec4"), ";\n",
            "if(", input("WriteMass", true, "bool"), ") p.mass=", input("Mass", 1.0), ";\n",
            "if(", input("WriteRibbonWidth", true, "bool"), ") p.attributes[",
            integer(Dictionary(attribute_rows["Particles.RibbonWidth"])["slot"]), "].x=", input("RibbonWidth", 5.0), ";\n",
            "if(", input("WriteRibbonTwist", false, "bool"), ") p.attributes[",
            integer(Dictionary(attribute_rows["Particles.RibbonTwist"])["slot"]), "].x=", input("RibbonTwist", 0.0), ";\n",
            "if(", input("WritePosition", false, "bool"), ") p.position=",
            input("Position", reference("Engine.Emitter.SimulationPosition"), "vec3"), ";\n"});
        const Variant enabled = nbcompiler::Compiler::input(operation, "WriteMaterialRandom", true);
        if (enabled.get_type() != Variant::BOOL || bool(enabled)) {
            const String random = nbcompiler::Compiler::input(operation, "MaterialRandom", Variant()).get_type() == Variant::NIL
                                      ? intrinsic("MaterialRandom", {"0.0", "1.0"}, "float")
                                      : input("MaterialRandom", 0.0);
            code += cat({"if(", input("WriteMaterialRandom", true, "bool"), ") p.material_random=", random, ";\n"});
        }
        return code;
    }
    if (name == "TorusLocation")
        return torus();
    if (name == "BoxLocation") {
        String alias = operation->get("alias_name");
        String prefix = "Output." + (alias.is_empty() ? name : alias) + ".";
        String s = space("CoordinateSpace", "Local");
        String code = box_point() + cat({"vec3 a=abs(point),n=point;",
            "if(a.x>a.y&&a.x>a.z)n.yz=vec2(0);if(a.y>a.x&&a.y>a.z)n.xz=vec2(0);if(a.z>a.x&&a.z>a.y)n.xy=vec2(0);",
            "if(dot(n,n)>0.0)n=normalize(n);"});
        if (flag("RotateBox", false))
            code += cat({"vec3 axis=", input("RotateBoxOnAxis", Array::make(0,0,1), "vec3"),
                ";float angle=", input("NormalizedBoxRotationAngle", 0.0), "*6.28318530718;",
                "if(dot(axis,axis)>0.0){axis=normalize(axis);float c=cos(angle),s=sin(angle);",
                "point=point*c+cross(axis,point)*s+axis*dot(axis,point)*(1.0-c);",
                "n=n*c+cross(axis,n)*s+axis*dot(axis,n)*(1.0-c);}"});
        String mask = flag("MaskSpawnGroup", false)
                          ? cat({"if(p.spawn_group==", input("SpawnGroupMask", 0, "int"), ")"}) : String();
        return code + cat({"vec3 v=nb_transform(point+", input("BoxOffset", Array::make(0,0,0), "vec3"), ",",
            s, ",true,p,spawning);", mask, "p.position=", input("BoxOrigin", reference("Particles.Position"), "vec3"), "+v;",
            module_outputs[prefix+"BoxVector"], "=v;", module_outputs[prefix+"BoxNormal"], "=nb_transform(n,", s, ",false,p,spawning);"});
    }
    if (name == "KillParticlesInVolume")
        return kill_volume();
    if (name == "WindForce@1.0") {
        String alias = operation->get("alias_name");
        String output = module_outputs["Output." + (alias.is_empty() ? String("WindForce") : alias) + ".IsAffectedByWind"];
        return cat({"vec3 w=", input("WindSpeed", Array::make(100,0,0), "vec3"), "*",input("WindSpeedScale", 1.0),
            ";float wl=length(w),vl=length(p.velocity);vec3 wd=wl<1e-5?vec3(0,0,1e-6):w/wl;",
            "vec3 vd=vl<1e-5?vec3(0,0,1e-6):p.velocity/vl;",output,"=(wl<1e-5?1e-6:wl)>dot(wd,vd)*(vl<1e-5?1e-6:vl);",
            "if(",output,")p.force+=w*clamp(1.0-",input("AirResistance", 0.2),",0.0,1.0);"});
    }
    if (name == "ShapeLocation") {
        String inner = shape();
        String vector = module_outputs[nbstate::prefix(operation) + String("ShapeVector")];
        inner += cat({"\n", vector, "=shape_vector;\n"});
        if (flag("MaskSpawnGroup", false))
            inner = cat({"if(p.spawn_group==", input("SpawnGroupMask", 0, "int"), "){\n", inner, "\n}"});
        return inner;
    }
    if (name == "V2/SphereLocation") {
        String inner = sphere();
        if (flag("MaskSpawnGroup", false))
            inner = cat({"if(p.spawn_group==", input("SpawnGroupMask", 0, "int"), "){\n", inner, "\n}"});
        return inner;
    }
    if (name == "AddVelocity@1.0")
        return cat({"vec3 v=", input("Velocity", Array::make(0, 0, 0), "vec3"), "*",
                    input("ScaleAddedVelocity", Array::make(1, 1, 1), "vec3"),
                    "; p.velocity+=nb_transform(v,", space("CoordinateSpace", "Local"),
                    ",false,p,spawning);"});
    if (name == "AddVelocityFromPoint")
        return point_velocity();
    if (name == "AddVelocity")
        return velocity();
    if (name == "ParticleState" || name == "ParticleState@1.0" || name == "ParticleState@1.1")
        return particle_state();
    if (name == "GravityForce") {
        String gravity = cat({"nb_transform(", input("Gravity", Array::make(0, 0, -980), "vec3"), ",",
                              space("CoordinateSpace", "World"), ",false,p,spawning)*p.mass;"});
        if (!curl_pending || gravity_after_curl) {
            curl_pending = false;
            return "p.force+=" + gravity;
        }
        gravity_after_curl = true;
        return "nb_other_force+=" + gravity +
               "p.force=fma(nb_curl_sample,vec3(nb_curl_strength),nb_other_force);";
    }
    if (named(name, {"V2/CurlNoiseForce@1.0", "V2/CurlNoiseForce@1.1", "V2/CurlNoiseForce@1.2"}))
        return curl();
    if (name == "VortexForce" || name == "VortexForce@1.1")
        return vortex();
    if (name == "LineAttractionForce" || name == "LineAttractionForce@1.0")
        return line_force();
    if (name == "CameraOffset")
        return cat({"p.camera_offset=", input("CameraOffsetAmount", 0.0), ";"});
    if (name == "DoOnce" || name == "Timeline") {
        const String prefix = nbstate::prefix(operation);
        auto slot = [&](const String &key) -> String {
            const String output = prefix + key;
            if (!attribute_rows.has(output))
                return unsupported("Missing particle state: " + output);
            return cat({"p.attributes[", Dictionary(attribute_rows[output])["slot"].stringify(), "].x"});
        };
        if (name == "DoOnce") {
            const String latch = slot("TriggeredOnce");
            return cat({"{bool prior=!(", input("Reset", false, "bool"), ") && ", latch, "!=0.0;",
                        "bool gate=", input("TriggerCondition", false, "bool"), ";",
                        slot("Execute"), "=(!prior && gate)?1.0:0.0;", latch, "=(prior||gate)?1.0:0.0;}\n"});
        }
        const String time = slot("Time");
        String code = cat({"{float start=", input("TimelineBeginning", 0.0), ";float finish=",
                           input("TimelineEnd", 1.0), ";float clock=p.first_frame?", input("InitialStartTime", 0.0),
                           ":", time, ";bool play=", input("Play", true, "bool"), ";float stepTime=",
                           input("TimeIncrement", reference("Engine.DeltaTime")), ";bool loopFwd=",
                           input("LoopWhilePlaying", false, "bool"), ";bool loopRev=",
                           input("LoopWhileRewinding", false, "bool"), ";",
                           "if(play){clock+=stepTime*", input("PlayRate", 1.0),
                           ";if(loopFwd&&clock>finish)clock=start;}else{clock=",
                           input("InstantaneousRewind", false, "bool"), "?start:clock-stepTime*",
                           input("RewindRate", 1.0), ";if(loopRev&&clock<start)clock=finish;}",
                           "clock=min(max(clock,start),finish);float u=finish>start?(clock-start)/(finish-start):0.0;",
                           time, "=clock;", slot("NormalizedTime"), "=u;", slot("InverseNormalizedTime"), "=1.0-u;",
                           slot("IsPlaying"), "=play&&(loopFwd||clock!=finish)?1.0:0.0;",
                           slot("IsRewinding"), "=!play&&(loopRev||clock!=start)?1.0:0.0;"});
        const Array values = nbstate::floats(operation->call("get_input", "FloatArray", Variant()));
        if (!values.is_empty()) {
            const String count = integer(values.size());
            code += cat({"float samples[", count, "]=", nbstate::constant_array(values),
                         ";float x=u*float(", count, ");int i=min(int(x),", count, "-1);", slot("Float"), "=",
                         flag("InterpolateArrayOutput", true) ?
                         cat({"mix(samples[i],samples[min(i+1,", count, "-1)],fract(x))"}) : String("samples[i]"), ";"});
        }
        return code + "}\n";
    }
    if (name == "KillParticles")
        return cat({"if(", input("KillParticles", true, "bool"), ") p.alive=0.0;"});
    if (name == "SpriteRotationRate")
        return cat({"p.rotation=radians(degrees(p.rotation)+",
                    input("DeltaTime", reference("Engine.DeltaTime")), "*", input("RotationRate", 1.0),
                    ");"});
    if (named(name, {"Drag@1.0", "Drag", "Drag@1.1"})) {
        String code = flag("UseLinearDrag", true) ? cat({"p.drag+=", input("Drag", 0.0), ";\n"}) : String();
        if (name != "Drag@1.0")
            code += cat({"p.ignore_mass=", flag("IgnoreMass", true) ? "true" : "false", ";\n"});
        if (flag("UseRotationalDrag", false))
            code += cat({"p.rotational_drag+=", input("RotationalDrag", 1.0), "*100.0;\n"});
        if (name != "Drag@1.0")
            code += "p.rotational_drag*=0.01;";
        return code;
    }
    if (name == "Color") {
        String alpha =
            attribute_types.has("Emitter.AlphaScale") &&
                    Dictionary(attribute_layout.get("declarations", Dictionary())).has("Emitter.AlphaScale")
                ? expression(reference("Emitter.AlphaScale"), "float", "")
                : String("1.0");
        return cat({"p.color=", input("Color", Array::make(1, 1, 1, 1), "vec4"), "*vec4(",
                    input("ScaleColor", Array::make(1, 1, 1), "vec3"), ",", input("ScaleAlpha", 1.0), "*",
                    alpha, ");"});
    }
    if (name == "ScaleColor@1.0" || name == "ScaleColor" || (name.ends_with("ColorScale") && !nbauthored::custom(name))) {
        String sm = mode("ScaleMode", "RGBandAlphaSeparately");
        String code = cat(
            {"{\nvec4 sc_col=", input("ColorValueToScale", reference("Particles.Initial.Color"), "vec4"), ";\n"});
        if (sm == "RGBA" || sm == "ScaleRGBA") {
            code += cat({"sc_col*=", input("ScaleRGBA", Array::make(1, 1, 1, 1), "vec4"), ";\n"});
        } else {
            Variant rgb0 = operation->call("get_input", "ScaleRGB", true, 0);
            if (rgb0.get_type() == Variant::BOOL) {
                if (bool(rgb0))
                    code += cat({"sc_col.rgb*=", input("ScaleRGB", Array::make(1, 1, 1), "vec3", 1), ";\n"});
            } else {
                code += cat({"sc_col.rgb*=", input("ScaleRGB", Array::make(1, 1, 1), "vec3", 0), ";\n"});
            }
            if (flag("ScaleA", true))
                code += cat({"sc_col.a*=", input("ScaleAlpha", 1.0), ";\n"});
        }
        return code + "p.color=sc_col;\n}";
    }
    if (name == "ScaleSpriteSize") {
        String sm = mode("ScaleSpriteSizeMode", "UniformCurve");
        // A current-size binding already includes every earlier module's scale.
        // Apply this site's factor once, including lowered owner-scale modules.
        String init_sz = input("InitialSpriteSize", reference("Particles.Initial.SpriteSize"), "vec2");
        const String apply = init_sz == "p.size" ? "p.size_factor=" : "p.size_factor*=";
        if (sm == "Uniform" || sm == "NewEnumerator0")
            return cat({apply, "vec2(", input("UniformScaleFactor", 1.0), "); p.size=", init_sz, "*p.size_factor;"});
        if (sm == "NonUniform" || sm == "Non-Uniform" || sm == "NewEnumerator1")
            return cat({apply, input("ScaleFactor", Array::make(1, 1), "vec2"), "; p.size=", init_sz, "*p.size_factor;"});
        if (sm == "NonUniformCurve" || sm == "Non-UniformCurve" || sm == "NewEnumerator3") {
            Variant pair = operation->call("get_input","Non-UniformCurveSpriteScale",Variant());
            if (pair.get_type() != Variant::NIL) {
                String fn = curve(source_curve(cat({operation->get("stable_id"), "/Non-UniformCurveSpriteScale/0"}),pair),2);
                String idx = input("Non-UniformCurveIndex",reference("Particles.NormalizedAge"));
                return cat({apply,fn,"(",idx,")*",input("Non-UniformCurveScale",Array::make(1,1),"vec2"),
                            "; p.size=",init_sz,"*p.size_factor;"});
            }
            String fnx = curve(source_curve(cat({operation->get("stable_id"), "/NonUniformCurveX/0"}),
                                            operation->call("get_input", "NonUniformCurveX", Dictionary())));
            String fny = curve(source_curve(cat({operation->get("stable_id"), "/NonUniformCurveY/0"}),
                                            operation->call("get_input", "NonUniformCurveY", Dictionary())));
            String idx = input("NonUniformCurveIndex", reference("Particles.NormalizedAge"));
            return cat({apply, "vec2(", fnx, "(", idx, "),", fny, "(", idx, "))*",
                        input("NonUniformCurveScale", Array::make(1, 1), "vec2"), "; p.size=", init_sz, "*p.size_factor;"});
        }
        String fn =
            curve(source_curve(cat({operation->get("stable_id"), "/UniformCurveSpriteScale/0"}),
                               operation->call("get_input", "UniformCurveSpriteScale", Dictionary())));
        return cat(
            {apply, "vec2(", fn, "(", input("UniformCurveIndex", reference("Particles.NormalizedAge")),
             ")*", input("UniformCurveScale", 1.0),
             "); p.size=", init_sz, "*p.size_factor;"});
    }
    if (name == "ScaleSpriteSize@1.0")
        return cat({"p.size_factor*=", input("ScaleFactor", Array::make(1, 1), "vec2"), "; p.size=",
                    input("InitialSpriteSize", reference("Particles.Initial.SpriteSize"), "vec2"),
                    "*p.size_factor;"});
    if (name == "ScaleMeshSize")
        return cat(
            {"p.mesh_scale_factor*=", input("ScaleFactor", Array::make(1, 1, 1), "vec3"),
             "; p.mesh_scale=", input("InitialMeshScale", reference("Particles.Initial.Scale"), "vec3"),
             "*p.mesh_scale_factor;"});
    if (named(name, {"V2/MeshRotationForce", "MeshRotationForce", "V2/MeshRotationForce@1.0"})) {
        if (operation->call("get_input", "Rotation", Variant()).get_type() != Variant::NIL) {
            const String key = "Particles.RotationalVelocity/Solver";
            if (!cache_slots.has(key)) {
                Dictionary slot;
                slot["index"] = cache_slots.size();
                slot["type"] = "vec4";
                slot["purpose"] = "orientation_state";
                cache_slots[key] = slot;
            }
            if (int64_t(Dictionary(cache_slots[key])["index"]) >= cache_limit)
                return unsupported("Mesh torque requires a free angular velocity slot.");
            mesh_torque = true;
            return cat({"{float lever_m=(", input("LeverRadius(cm)", 100.0), ")*0.01;",
                        "p.angular_force+=nb_transform((lever_m*lever_m)*(", input("Rotation", Array::make(0, 0, 0), "vec3"),
                        "),", space("CoordinateSpace", "Simulation"), ",false,p,spawning);}"});
        }
        String rate_key = operation->call("get_input", "RotationRate", Variant()).get_type() != Variant::NIL
                              ? "RotationRate"
                              : (operation->call("get_input", "RotationForce", Variant()).get_type() != Variant::NIL
                                     ? "RotationForce"
                                     : "Torque");
        return cat({"{\nvec3 _mrf_v=", input(rate_key, Array::make(0, 0, 0), "vec3"), "*",
                    input("RotationRateScale", 1.0), "; float _mrf_sp=length(_mrf_v); if(_mrf_sp>1e-5){"
                    " float _mrf_ar=radians(_mrf_sp*dt); vec3 _mrf_ax=_mrf_v/_mrf_sp;"
                    " float _mrf_hs=sin(_mrf_ar*0.5); vec4 _mrf_dq=vec4(_mrf_ax*_mrf_hs,cos(_mrf_ar*0.5));"
                    " p.mesh_orientation=normalize(nb_quat_mul(_mrf_dq,p.mesh_orientation));"
                    " p.rotation+=_mrf_ar; }\n}"});
    }
    if (named(name, {"V3/UpdateMeshOrientation", "V3/UpdateMeshOrientation@1.0"})) {
        String om = mode("OrientationMethod", "RotationRate");
        bool has_ang_vel = operation->call("get_input", "AngularVelocity", Variant()).get_type() != Variant::NIL;
        if (om == "AngularVelocity" || has_ang_vel) {
            return cat({"{\nfloat _mo_dt=", input("DeltaTime", reference("Engine.DeltaTime")),
                        "; vec3 _mo_av=", input("AngularVelocity", Array::make(0, 0, 0), "vec3"),
                        "; float _mo_rd=max(p.rotational_drag,0.0); _mo_av/=(1.0+_mo_rd*_mo_dt);"
                        " float _mo_sp=length(_mo_av); if(_mo_sp>1e-5){"
                        " float _mo_ar=radians(_mo_sp*_mo_dt); vec3 _mo_ax=_mo_av/_mo_sp;"
                        " float _mo_hs=sin(_mo_ar*0.5); vec4 _mo_dq=vec4(_mo_ax*_mo_hs,cos(_mo_ar*0.5));"
                        " p.mesh_orientation=normalize(nb_quat_mul(_mo_dq,p.mesh_orientation));"
                        " p.rotation+=_mo_ar; }\n}"});
        }
        return orientation();
    }
    if (named(name, {"V3/InitialMeshOrientation@1.0", "V3/InitialMeshOrientation"}))
        return orientation();
    if (name == "ScaleSpriteSizeBySpeed") {
        String code =
            cat({"float threshold=max(", input("VelocityThreshold", 1.0), ",0.0001); float speed=length(",
                 input("SourceVelocity", reference("Particles.Velocity"), "vec3"),
                 "); if(speed<=0.00001) speed=0.0; float a=clamp(speed,0.0001,threshold)/threshold;\n"});
        if (flag("SampleScaleFactorByCurve", false))
            code += cat({"a=",
                         curve(source_curve(cat({operation->get("stable_id"), "/ScaleFactorCurve/0"}),
                                            operation->call("get_input", "ScaleFactorCurve", Dictionary()))),
                         "(a);\n"});
        return code + cat({"p.size_factor*=mix(", input("MinScaleFactor", Array::make(1, 1), "vec2"), ",",
                           input("MaxScaleFactor", Array::make(1, 1), "vec2"), ",clamp(a,0.0,1.0)); p.size=",
                           input("InitialSpriteSize", reference("Particles.Initial.SpriteSize"), "vec2"),
                           "*p.size_factor;"});
    }
    if (name == "SolveForcesAndVelocity") {
        String force = input("Force", reference("Transient.PhysicsForce"), "vec3");
        String code = cat({"float solver_dt=", input("DeltaTime", reference("Engine.DeltaTime")),
                           "; vec3 position=", input("Position", reference("Particles.Position"), "vec3"),
                           "; vec3 velocity=", input("Velocity", reference("Particles.Velocity"), "vec3"),
                           "; vec3 force=", force,
                           "; float inverse_mass=1.0/max(", input("Mass", reference("Particles.Mass")),
                           ",0.000001);\n"});
        if (flag("WritetoPresolveProperties", true))
            code += "p.presolve_position=position; p.presolve_velocity=velocity; p.presolve_force=force;\n";
        const Variant write = operation->call("get_input", "WritetoIntrinsicProperties", true);
        const bool conditional = write.get_type() != Variant::BOOL || !bool(write);
        if (conditional)
            code += cat({"if(", input("WritetoIntrinsicProperties", true, "bool"), "){\n"});
        code += "p.previous_velocity=velocity; vec3 accel=force*inverse_mass;\n";
        // DXC combines the two scalar factors on lanes without another force.
        // Preserve the accumulated force for presolve and for other lanes.
        if (curl_pending && force == "p.force")
            code += "precise float curl_accel=nb_curl_strength*inverse_mass;"
                    "accel=mix(accel,nb_curl_sample*curl_accel,equal(nb_other_force,vec3(0)));\n";
        if (flag("LimitAcceleration", false))
            code += cat({"float max_acc=", input("MaxAcceleration", 0.0),
                         "; if(max_acc>0.0 && dot(accel,accel)>max_acc*max_acc) accel=normalize(accel)*max_acc;\n"});
        code += "vec3 forced=fma(accel,vec3(solver_dt),velocity); "
                "float d=max(p.ignore_mass?p.drag:p.drag*inverse_mass,0.0); "
                "p.velocity=(forced-p.advection)/(1.0+d*solver_dt)+p.advection;\n";
        if (cache_slots.has("Particles.RotationalVelocity/Solver")) {
            String slot = integer(Dictionary(cache_slots["Particles.RotationalVelocity/Solver"])["index"]);
            // SolveForcesAndVelocity advances orientation using the incoming
            // angular velocity, then saves the torque update for the next step.
            code += cat({"if((", mesh_torque ? "true" : "p.aero_pivot_enabled", ") && solver_dt>0.0){vec4 q=p.mesh_orientation;",
                         "vec3 torque=", input("RotationalForce", reference("Transient.PhysicsRotationalForce"), "vec3"), ";",
                         "if(p.aero_pivot_enabled){vec3 lever=p.aero_pivot+2.0*cross(q.xyz,cross(q.xyz,p.aero_pivot)+q.w*p.aero_pivot);",
                         "torque+=cross(lever,(p.velocity-forced)*(0.01/solver_dt));}",
                         "vec3 angular=", input("RotationalVelocity", reference("Particles.RotationalVelocity"), "vec3"), ";vec3 prior=angular;",
                         "angular=(angular+torque*solver_dt/max(", input("RotationalInertia", reference("Particles.RotationalInertia")),
                         ",1e-5))/(1.0+max(p.rotational_drag,0.0)*solver_dt);",
                         "p.cache[", slot, "]=vec4(angular,0);p.mesh_orientation=nb_rotation_vector(prior,solver_dt/6.283185307179586,q);",
                         "p.rotational_drag=0.0;p.angular_force=vec3(0.0);}\n"});
        }
        if (flag("ClampVelocity", false))
            code += cat({"float max_vel=", input("MaxVelocity", 0.0),
                         "; if(max_vel>0.0 && dot(p.velocity,p.velocity)>max_vel*max_vel) p.velocity=normalize(p.velocity)*max_vel;\n"});
        if (!mesh_torque && flag("ManuallyEnableRotationalSolver", false))
            code += cat({"vec3 ang_v=", input("AngularVelocity", Array::make(0, 0, 180), "vec3"),
                         "; float rdrag=max(p.rotational_drag,0.0); ang_v/=(1.0+rdrag*solver_dt);"
                         " float aspd=length(ang_v); if(aspd>1e-5){ float ar=radians(aspd*solver_dt);"
                         " vec3 ax=ang_v/aspd; float hs=sin(ar*0.5); vec4 dq=vec4(ax*hs,cos(ar*0.5));"
                         " vec4 q=p.mesh_orientation; p.mesh_orientation=normalize(vec4("
                         " dq.w*q.x+dq.x*q.w+dq.y*q.z-dq.z*q.y,"
                         " dq.w*q.y-dq.x*q.z+dq.y*q.w+dq.z*q.x,"
                         " dq.w*q.z+dq.x*q.y-dq.y*q.x+dq.z*q.w,"
                         " dq.w*q.w-dq.x*q.x-dq.y*q.y-dq.z*q.z)); p.rotation+=ar; } p.rotational_drag=0.0;\n"});
        return cat({code, "p.position=fma(p.velocity,vec3(solver_dt),position);", conditional ? "}" : "",
                    " p.force=vec3(0); p.drag=0.0;"});
    }
    if (name == "V2/SubUVAnimation@1.0" || name == "V2/SubUVAnimation@1.1" || name == "V2/SubUVAnimation") {
        String sub_mode = mode("SubUVAnimationMode", "Linear");
        const String first = flag("UseStartFrame", false) ? input("StartFrameRangeOverride", 0.0)
                                                           : input("StartFrame", 0.0);
        const Variant atlas_end = subuv_end_frames.get(operation->get("stable_id"), 63.0);
        const String last = flag("UseEndFrame", false) ? input("EndFrameRangeOverride", atlas_end)
                                                       : input("EndFrame", atlas_end);
        if (sub_mode == "Random") {
            // Both integer frame draws and continuous atlas coordinates occur
            // in Niagara, independently of the renderer's blend preference.
            const String path = cat({operation->get("stable_id"), "/$SubImage"});
            const Dictionary calls = Dictionary(source_rng.get("stages", Dictionary())).get(stage_name, Dictionary());
            if (calls.has(path) && nbcompiler::equal(Dictionary(calls[path]).get("primitive", ""), String("rand_int")))
                return cat({"p.subimage=", native_range(path, {first, last}, "float", true), ";"});
            String lo = cat({"min(", first, ",", last, ")"});
            String hi = cat({"max(", first, ",", last, ")", subimage_blend ? "" : "+0.99"});
            if (!source_rng.is_empty())
                return cat({"p.subimage=", native_range(path, {lo, hi}, "float"), ";"});
            return cat({"float r=fract(abs(p.material_random+p.id*0.61803398875)); p.subimage=mix(",
                        lo, ",", hi, ",r);"});
        }
        const bool loop_clock = sub_mode == "InfiniteLoop" && nbstate::has_loop_clock(operation);
        if (sub_mode == "InfiniteLoop" && !loop_clock) {
            return cat({"float s0=", input("StartFrame", 0.0), "; float s1=", input("EndFrame", 63.0),
                        "; float span=max(s1-s0,1.0); p.subimage=s0+mod(max(p.age*",
                        input("FramesPerSecond", 24.0), ",0.0),span);"});
        }
        const String loops = input("SubUVLookupIndexScale", operation->call("get_input", "SubUVLoopCount", 1.0));
        String offset = "0.0";
        if (flag("RandomStartFrame", false)) {
            // CalculateRandomRangeInteger includes both ends of the frame interval.
            offset = source_rng.is_empty()
                ? String("floor(fract(abs(p.material_random + float(p.id)*0.61803398875))*(floor(span)+1.0))")
                : native_range(cat({operation->get("stable_id"), "/$SubUVStart"}),
                               {"0.0", "floor(span)"}, "float", true);
        }
        if (loop_clock) {
            const String prefix = nbstate::prefix(operation);
            const String accum = prefix + String("AccumulatedLoopTime"), once = prefix + String("DoOnce");
            if (!attribute_rows.has(accum) || !attribute_rows.has(once))
                return unsupported("Missing SubUV playback state.");
            const String time_slot = cat({"p.attributes[", Dictionary(attribute_rows[accum])["slot"].stringify(), "].x"});
            const String once_slot = cat({"p.attributes[", Dictionary(attribute_rows[once])["slot"].stringify(), "].x"});
            const String scale = flag("UsePlayRateScale", false) ? input("PlayRateScale", 1.0) : String("1.0");
            // With Wrap the source writes the full phase. The sprite vertex
            // factory resolves the frame pair when the atlas is sampled.
            return cat({"{float start=", first, ";float finish=", last, ";float span=abs(finish-start);",
                        "float loopTime=", time_slot, ";if(", once_slot, "==0.0)loopTime+=", input("StartTimeOffset", 0.0),
                        ";loopTime+=", input("PlayRate", 1.0), "*", scale, "*", input("PlaybackTime", reference("Engine.DeltaTime")),
                        ";", time_slot, "=loopTime;", once_slot, "=1.0;float phase=loopTime+(",
                        offset, "+", input("StartFrameOffset", 0.0), ")/max(span,1.0);p.subimage=mix(start,finish,phase);}"});
        }
        // UE SubUVAnimation preserves positive integral endpoints, and maps negative
        // non-integral phases into [0,1). A reversed interval reverses playback.
        return cat({"float firstFrame=", first, "; float lastFrame=", last,
                    "; float span=abs(lastFrame-firstFrame); float invFrames=1.0/max(span,1.0); float phase=",
                    input("SubUVLookupIndex", reference("Particles.NormalizedAge")), "*", loops,
                    "+", offset, "*invFrames+", input("StartFrameOffset", 0.0), "*invFrames;",
                    " float wrapped=fract(phase); if(phase>0.0 && wrapped==0.0) wrapped=1.0;",
                    " p.subimage=mix(firstFrame,lastFrame,wrapped);"});
    }
    if (named(name, {"InheritVelocity", "InheritVelocity@1.0", "InheritVelocity@1.1"})) {
        return cat({"p.velocity+=", input("OwnerVelocity", Array::make(0, 0, 0), "vec3"), "*",
                    input("InheritVelocity", 1.0), ";"});
    }
    if (name == "ApplyInitialForces" || name == "ApplyInitialForces@1.0") {
        // Spawn forces are impulses in Niagara. Spawn may run with a zero
        // delta even when the first update is interpolated.
        return cat({"bool aif_velocity=", input("ApplyForcetoVelocity", true, "bool"),
                    "; bool aif_position=", input("ApplyForcetoPosition", false, "bool"),
                    "; if(aif_velocity) p.velocity+=p.force/max(p.mass,0.000001);"
                    " if(aif_position) p.position+=p.force;"
                    " if(aif_velocity||aif_position) p.force=vec3(0.0);"});
    }
    if (named(name, {"Collision", "Collision@1.0", "Collision@1.1", "Collision@2.0"})) {
        if (mode("GPUCollisionType", "") == "GPUDepthBuffer") {
            // The compositor samples valid depth. The simulation tracks view
            // eligibility and the compiled query's offscreen lifetime rules.
            Variant enabled = operation->call("get_input", "CollisionEnabled", true);
            if (enabled.get_type() == Variant::BOOL && !bool(enabled))
                return "";
            if (mode("ZDepthQueryType", "SceneDepth") != "SceneDepth")
                return unsupported("Depth collision needs a scene depth source.");
            auto property = [&](const String &key, double fallback) {
                Variant val = operation->call("get_input", key, fallback);
                return val.get_type() == Variant::FLOAT || val.get_type() == Variant::INT ? double(val) : fallback;
            };
            scene_collision["restitution"] = property("Restitution", 0.5);
            scene_collision["friction"] = property("Friction", 0.2);
            const bool kill_outside = flag("KillOffscreenParticles", false);
            const bool kill_bounce = !flag("AllowOffscreenDepthBufferCollisionParticlesToLiveAfteraBounce", true) &&
                                     mode("RadiusCalculationType", "") == "Sprite";
            if (!kill_outside && !kill_bounce)
                return "";
            const String path = cat({operation->get("stable_id"), "/OffscreenCounter"});
            if (!cache_slots.has(path)) {
                Dictionary slot;
                slot["index"] = cache_slots.size();
                slot["type"] = "vec4";
                slot["purpose"] = "offscreen_time";
                cache_slots[path] = slot;
            }
            const int index = Dictionary(cache_slots[path])["index"];
            if (index >= cache_limit)
                return unsupported("Depth collision exceeds shared timer slots.");
            scene_collision["needs_view"] = true;
            auto clip = [&](const String &key) {
                int slot = parameters.size();
                for (int i = 0; i < slot; ++i)
                    if (nbcompiler::equal(Dictionary(parameters[i])["name"], key))
                        slot = i;
                if (slot == parameters.size()) {
                    Dictionary parameter;
                    parameter["name"] = key;
                    parameter["type"] = "vec4";
                    parameters.append(parameter);
                }
                return cat({"params.data[", integer(8 + slot), "]"});
            };
            const String x = clip("_NB.ClipX"), y = clip("_NB.ClipY"), w = clip("_NB.ClipW");
            const String timer = cat({"p.cache[", integer(index), "].x"});
            String query = cat({"{vec4 wRow=", w, ";if(", input("CollisionEnabled",true,"bool"),
                        " && any(notEqual(wRow,vec4(0.0)))){"
                        "vec4 world=vec4(nb_transform_between(p.position,0,2,true,true,p,spawning),1.0);"
                        "float clipW=dot(wRow,world);vec2 clipXY=vec2(dot(", x, ",world),dot(", y, ",world));"
                        "bool visibleInView=clipW!=0.0 && all(lessThanEqual(abs(clipXY),vec2(abs(clipW))));"});
            if (kill_outside)
                query += cat({"float outside=visibleInView?0.0:((p.first_frame?0.0:", timer, ")+",
                        input("DeltaTime", reference("Engine.DeltaTime")), ");", timer, "=outside;"
                        "if(outside>=", input("Maximumtimeoffscreen",1.0), ")p.alive=0.0;"});
            if (kill_bounce) {
                // Outside the view QuerySceneDepthGPU supplies the origin and
                // +Z. Both queries test the same integrated sphere. The first
                // trace follows the force contribution, the second the motion.
                // Each query reads HasCollided before recording its own hit.
                const String hit = cat({"p.cache[", integer(index), "].y"});
                query += cat({"if(p.first_frame)", hit, "=0.0;if(!visibleInView){if(", hit, ">0.0)p.alive=0.0;",
                              "float radius=max(0.5*length(p.size)*(", input("ParticleRadiusScale", 1.0), "),1e-6);",
                              "vec3 impulse=p.force*(dt/max(p.mass,1e-6));",
                              "vec3 vel=p.velocity+impulse;",
                              "float drag=max(p.ignore_mass?p.drag:p.drag/max(p.mass,1e-6),0.0);",
                              "vec3 travel=((vel-p.advection)/(1.0+drag*dt)+p.advection)*dt;",
                              "vec3 delta=nb_transform_between(travel,0,2,false,false,p,spawning);",
                              "if(length(world.xyz)<=(", input("MaxDistanceToCollisionPlane", 1.0e7),
                              ")&&world.z>=-radius && world.z+delta.z<=radius){",
                              "vec3 forceStep=nb_transform_between(impulse,0,2,false,false,p,spawning);",
                              "for(int probe=0;probe<2;probe++){",
                              "vec3 ray=probe==0?forceStep:delta;",
                              "vec3 offset=radius*(dot(ray,ray)<1e-10?vec3(0,0,-1):normalize(ray));",
                              "vec3 endStep=ray+offset;if(dot(endStep,endStep)<1e-10)endStep=vec3(0,0,-1);",
                              "if(world.z+endStep.z<=radius && endStep.z+offset.z<0.0){",
                              "if(probe==0)p.alive=0.0;else ", hit, "=1.0;break;}}}}"});
            }
            return query + "}}\n";
        }
        String code = cat({"{\nvec3 c_n=normalize(", input("AnalyticalPlaneNormal", Array::make(0, 0, 1), "vec3"),
                           "); vec3 c_p=", input("AnalyticalPlanePosition", Array::make(0, 0, 0), "vec3"),
                           "; float c_rad=", input("ParticleRadius", 0.0),
                           "; float c_rest=clamp(", input("Restitution", 0.5), ",0.0,1.0);"
                           " float c_fric=clamp(", input("Friction", 0.2), ",0.0,1.0);"
                           " float d_plane=dot(p.position-c_p,c_n)-c_rad;"
                           " float vn=dot(p.velocity,c_n);"
                           " if(d_plane<0.0 && vn<0.0){"
                           "  p.position-=c_n*d_plane;"
                           "  vec3 v_norm=c_n*vn; vec3 v_tan=p.velocity-v_norm;"
                           "  p.velocity=v_tan*(1.0-c_fric)-v_norm*c_rest;"});
        if (flag("KillParticlesOnCollision", false) || flag("bDieOnCollision", false))
            code += "  p.alive=0.0;";
        code += " }\n}";
        return code;
    }
    if (name == "SampleTexture" || name == "DissolveMask") {
        const bool mask = name == "DissolveMask";
        Ref<Texture2D> tex = nbauthored::texture(operation, user_parameters);
        if (mask && tex.is_null())
            return unsupported("DissolveMask requires a resolved Texture2D");
        if (!mask && !attribute_rows.has(nbauthored::sampled_color))
            return unsupported("missing sampled-color output in " + stage_name);
        String slot_s;
        if (!mask)
            slot_s = Dictionary(attribute_rows[nbauthored::sampled_color])["slot"].stringify();
        String code;
        if (tex.is_valid()) {
            int binding = 3 + vector_fields.size();
            String uniform = "nb_tex_" + integer(binding);
            const Dictionary metadata = tex->get_meta("angara_fx_native_texture", Dictionary());
            const Dictionary contract = metadata.get("descriptor_contract", Dictionary());
            const int slot = parameters.size();
            Dictionary level;
            level["name"] = "_NB.TextureBaseMip" + integer(binding);
            level["type"] = "float";
            parameters.append(level);
            Dictionary field;
            field["name"] = uniform;
            field["binding"] = binding;
            field["resource"] = tex;
            field["mip_parameter"] = level["name"];
            field["sampler_filter"] = metadata.get("effective_sampler_filter", contract.get("filter", ""));
            if (metadata.get("rhi", Variant()) == Variant("D3D12") && metadata.has("source_max_anisotropy"))
                field["d3d12_max_anisotropy"] = metadata["source_max_anisotropy"];
            field["tiling"] = Vector3i(String(contract.get("address_x","")) == "tawrap",
                                        String(contract.get("address_y","")) == "tawrap", 0);
            vector_fields.append(field);
            helpers.append("layout(set=0,binding=" + integer(binding) + ") uniform sampler2D " + uniform + ";");
            const String sample = cat({"textureLod(", uniform, ",", input("UV", Array::make(0.5,0.5), "vec2"),
                                       ",params.data[", integer(8 + slot), "].x+max(0.0,", input("MipLevel", 0.0), "))"});
            if (mask) {
                // Niagara assigns DataInstance.Alive using an open interval on
                // the sampled red channel, after the signed alpha threshold.
                return cat({"{float maskValue=clamp(", sample, ".r-(", input("Alpha", 0.5),
                            "*2.0-1.0),0.0,1.0); p.alive=(maskValue>", input("innerEdge", 0.3),
                            " && maskValue<", input("outerEdge", 0.4), ")?1.0:0.0;}"});
            }
            code = cat({"p.attributes[", slot_s, "]=", sample, ";"});
        } else {
            code = cat({"p.attributes[", slot_s, "]=vec4(1.0);"});
        }
        if (flag("ApplySampledRGBAtoParticleColor", false)) {
            code += cat({" { vec4 _st_m=", input("SampledRGBAMask", Array::make(1, 1, 1, 1), "vec4"),
                         "; vec4 _st_s=p.attributes[", slot_s,
                         "]; p.color=mix(p.color,_st_s,_st_m); }"});
        }
        return code;
    }
    auto gpu_xform = [&](const String &expr, const String &space, bool scale) -> String {
        int sid = (space == "World") ? 2 : (space == "Local") ? 1 : 0;
        return cat({"nb_transform(", expr, ",", integer(sid), ",", scale ? "true" : "false", ",p,spawning)"});
    };
    if (name == "V2/GridLocation" || name == "GridLocation") {
        if (operation->call("get_input", "GridXCount", Variant()).get_type() != Variant::NIL) {
            // UE stores cell/count as UVW. Position also uses the cell's lower edge.
            String alias = operation->get("alias_name");
            if (alias.is_empty()) alias = "GridLocation";
            String code = cat({"{\nivec3 dims=max(ivec3(1),ivec3(", input("GridXCount",1,"int"), ",",
                               input("GridYCount",1,"int"), ",", input("GridZCount",1,"int"), "));\n"
                               "int idx=int(p.spawn_execution.x);int yz=idx/dims.x;\n"
                               "vec3 cell=vec3(idx%dims.x,yz%dims.y,yz/dims.y);vec3 uvw=cell/vec3(dims);\n"
                               "vec3 spacing=",input("XYZDimensions",Array::make(1,1,1),"vec3"), ";\n"
                               "vec3 gridOffset=",input("Offset",Array::make(0,0,0),"vec3"),
                               flag("NormalizeOffsets", true) ? "*spacing;" : ";",
                               "vec3 lp=spacing*(cell-0.5*vec3(dims))+gridOffset;\n"
                               "p.position=", input("GridOrigin", reference("Particles.Position"), "vec3"), "+",
                               gpu_xform("lp", mode("CoordinateSpace","Local"), true), ";\n"});
            auto output = [&](const String &key, const String &value) {
                String slot = module_outputs.get("Output." + alias + "." + key, "");
                if (!slot.is_empty()) code += slot + "=" + value + ";\n";
            };
            output("GridCellCoordinate","cell");
            output("XYZCountAsVector","vec3(dims)");
            output("GridUVW","uvw");
            output("NormalizedArraylocation","uvw");
            output("GridSpacing","uvw");
            output("XYZSpacing","spacing");
            return code+"}\n";
        }
        return cat({"{ vec3 nb_gdim=", input("Dimensions", Array::make(100, 100, 100), "vec3"),
                    "; vec3 nb_guvw=vec3(nb_random(p),nb_random(p),nb_random(p));"
                    " p.position+=(nb_guvw-0.5)*nb_gdim; }"});
    }
    if (nbauthored::is_color_scale_module(name)) {
        String code = cat({"vec4 _cs_col=", input("ColorValueToScale", reference("Particles.Initial.Color"), "vec4"), ";\n"});
        if (flag("ScaleRGB", true))
            code += cat({"_cs_col.rgb*=", input("ScaleRGB", Array::make(1, 1, 1), "vec3", 1), ";\n"});
        if (flag("ScaleA", true))
            code += cat({"_cs_col.a*=", input("ScaleAlpha", 1.0), ";\n"});
        return code + "p.color=_cs_col;\n";
    }
    if (nbauthored::is_infinite_deactivate_module(name)) {
        String inactive = cat({"(", expression(reference("Emitter.ExecutionState"), "int", ""), "!=0||",
                               expression(reference("System.ExecutionState"), "int", ""), "!=0)"});
        return cat({"{\nfloat _fd=max(", input("FadeDuration", 0.3), ",0.001);\n"
                    "if(", inactive, "){ p.color.a=max(0.0,p.color.a-dt/_fd); if(p.color.a<=0.0001) p.alive=0.0; }\n}"});
    }
    if (nbauthored::is_global_velocity_module(name)) {
        String red_pin = operation->call("get_input", "VeloticyReduction", Variant()).get_type() != Variant::NIL
                             ? "VeloticyReduction"
                             : "VelocityReduction";
        return cat({"{\nfloat _vr=", input(red_pin, 1.0), "; float _gv=",
                    user_parameters.has("User.GlobalVelocity") ? input("GlobalVelocity", reference("User.GlobalVelocity")) : String("1.0"),
                    "; float _vm=abs(_vr)>1e-5?(_gv/_vr):_gv; p.velocity*=_vm;\n}"});
    }
    if (nbauthored::is_global_scale_module(name)) {
        if (user_parameters.has("User.GlobalScale")) {
            String gs = input("GlobalScale", reference("User.GlobalScale"));
            return cat({"{\nfloat _gs=", gs, "; p.size*=_gs; p.mesh_scale*=_gs;\n}"});
        }
        return "/* NMS_GlobalScale default 1.0 */\n";
    }
    if (nbauthored::is_vortex_velocity_module(name)) {
        String amt_pin = operation->call("get_input", "VelocityAmount", Variant()).get_type() != Variant::NIL
                             ? "VelocityAmount"
                             : (operation->call("get_input", "VortexVelocityAmount", Variant()).get_type() != Variant::NIL
                                    ? "VortexVelocityAmount"
                                    : "VortexForceAmount");
        if (initial_velocity_slot < 0)
            initial_velocity_slot = int(attribute_rows.size());
        String init_vel = cat({"(spawning?p.velocity:p.attributes[", integer(initial_velocity_slot), "].xyz)"});
        // NormalizeDistanceRange uses the full origin distance, before the
        // axis cross product. Keep linked radii live across parameter edits.
        String influence;
        if (operation->call("get_input", "UseInfluenceFalloff", Variant()).get_type() != Variant::NIL) {
            influence = cat({"float influence=1.0; if (", input("UseInfluenceFalloff", false, "bool"),
                             ") { float radius=", input("InfluenceFalloffRadius", 100.0),
                             "; float range_value=clamp(min(vl,radius)/max(radius,0.0001),0.0,1.0);"
                             " if (", input("InvertInfluenceFalloff", true, "bool"),
                             ") range_value=1.0-range_value; float exponent=", input("InfluenceFalloffExponent", 1.0),
                             "; influence=range_value>0.0?pow(range_value,exponent):(exponent<=0.0?1.0:0.0); } "});
        }
        // TransformVector preserves the axis magnitude. NormalizeDistanceRange
        // normalizes only StartPosition - EndPosition, falling back to +Z.
        return cat({"{\nvec3 vo=", input("VortexOrigin", reference("Engine.Emitter.SimulationPosition"), "vec3"),
                    "; vec3 va=", input("VortexAxis", Array::make(0, 0, 1), "vec3"),
                    "; vec3 vd=vo-p.position; float d2=dot(vd,vd); float vl=d2<1e-10?0.0:sqrt(d2);"
                    " vec3 dir=d2<1e-10?vec3(0,0,1):vd*inversesqrt(d2);",
                    influence, " p.velocity=", init_vel, "+(cross(dir,va)*",
                    influence.is_empty() ? String() : String("influence*"), input(amt_pin, 200.0),
                    "+dir*", input("OriginPullAmount", 0.0), ")*dt;\n}"});
    }
    if (nbauthored::custom(name) && nbauthored::polar_shape(operation)) {
        const Dictionary bindings = Dictionary(source_rng.get("stages", Dictionary())).get(stage_name, Dictionary());
        auto draw = [&](const String &pin, const String &limit) {
            const String key = cat({operation->get("stable_id"), "/$", pin});
            return bindings.has(key) ? native_range(key, {"0.0", limit}, "float")
                                     : cat({"nb_range(p,0.0,", limit, ")"});
        };
        const String radius = flag("SpiralorLine", false) ? draw("Radius", "radius") : String("radius");
        const String turns = flag("DirectionThincness", false) ? draw("Turns", "turns") : String("turns");
        const String rotation = mode("Quaternion", "") == "Engine.Owner.Rotation"
            ? String("offset=nb_transform_between(offset,1,2,false,false,p,spawning);")
            : cat({"vec4 rot=", input("Quaternion", Array::make(0,0,0,1), "vec4"), ";"
                   "offset+=2.0*cross(rot.xyz,cross(rot.xyz,offset)+rot.w*offset);"});
        const String origin = mode("ShapeOrigin", "") == "StackContext.Position"
            ? String("p.position") : input("ShapeOrigin", Array::make(0,0,0), "vec3");
        return cat({"{float radius=", input("X(U)Radius", 0.0), ";float turns=",
                    flag("InvertDirestion", false) ? "-(" : "(", input("Y(V)Thinkness", 0.0), ");"
                    "float height=", input("Z(C)Height", 0.0), ";float r=", radius, ";float u=", turns, ";"
                    "float phi=u*6.283185307179586;"
                    "vec3 offset=vec3(cos(phi)*r,sin(phi)*r,",
                    flag("HeightDirection", false) ? "height*u" : "(turns==0.0?0.0:(height/turns)*u)",
                    ");", rotation, "p.position=offset+", origin, ";}\n"});
    }
    if (nbauthored::is_custom_shape_module(name)) {
        String off_pin = operation->call("get_input", "Offset", Variant()).get_type() != Variant::NIL ? "Offset" : "ShapeOffset";
        String rad_pin = operation->call("get_input", "Radius", Variant()).get_type() != Variant::NIL ? "Radius" : "ShapeRadius";
        return cat({"{\nvec3 _so=", input(off_pin, Array::make(0, 0, 0), "vec3"),
                    "; float _sr=max(", input(rad_pin, 0.0), ",0.0);"
                    " if(_sr>0.0){ float _ang=nb_range(p,0.0,6.28318530718); _so+=vec3(cos(_ang)*_sr,sin(_ang)*_sr,0.0); }"
                    " p.position+=_so;\n}"});
    }
    if (nbauthored::is_spline_module(name)) {
        Dictionary header;
        header["name"] = "_NB.SplinePacket";
        header["type"] = "int";
        int slot = parameters.find(header);
        if (slot < 0) {
            slot = parameters.size();
            parameters.append(header);
        }
        Dictionary bindings = Dictionary(source_rng.get("stages", Dictionary())).get(stage_name, Dictionary());
        String path = cat({operation->get("stable_id"), "/$SplineU"});
        bool random_u = bindings.has(path) ||
                        (source_rng.is_empty() &&
                         operation->call("get_input", "RandomnessMode", Variant()).get_type() != Variant::NIL &&
                         operation->call("get_input", "Speed", Variant()).get_type() == Variant::NIL);
        String distance = random_u ? (bindings.has(path) ? native_range(path, {"0.0", "1.0"}, "float")
                                                                : String("nb_random(p)"))
                                   : cat({"fract(", expression(reference("Emitter.Age"), "float", "spline_age"),
                                          "*", input("Speed", 1.0), ")"});
        return cat({"{\n/* SampleSplinePositionByUnitDistanceWS arc-length LUT */\n",
                    "float unitDistance=", distance, ";\n",
                    random_u ? "" : "p.alive=unitDistance>=0.995?0.0:1.0;\n",
                    "int base=floatBitsToInt(params.data[", integer(8 + slot), "].x);\n",
                    "if(base==0){p.position=vec3(0.0);}else{\n",
                    "vec3 hdr=params.data[base].xyz;int steps=int(hdr.y), count=int(hdr.x)*steps;\n",
                    "float dist=unitDistance*hdr.z;\n",
                    "int lo=0,hi=count;while(lo+1<hi){int m=lo+(hi-lo)/2;if(params.data[base+1+m].x<=dist)lo=m;else hi=m;}\n",
                    "float d0=params.data[base+1+lo].x,d1=params.data[base+2+lo].x;\n",
                    "int seg=lo/steps;float t=(float(lo%steps)+clamp((dist-d0)/max(d1-d0,1e-10),0.0,1.0))/float(steps);\n",
                    "int ctrl=base+2+count+4*seg;vec3 a=params.data[ctrl].xyz,b=params.data[ctrl+1].xyz,c=params.data[ctrl+2].xyz,d=params.data[ctrl+3].xyz;\n",
                    "vec3 ab=mix(a,b,t),bc=mix(b,c,t),cd=mix(c,d,t),v0=mix(ab,bc,t),v1=mix(bc,cd,t);\n",
                    "p.position=mix(v0,v1,t);}}"});
    }
    if (name == "SpriteFacingAndAlignment") {
        String code;
        if (operation->call("get_input", "SpriteAlignment", Variant()).get_type() != Variant::NIL)
            code += cat({"p.alignment=", input("SpriteAlignment", Array::make(0, 0, 1), "vec3"), ";\n"});
        if (operation->call("get_input", "SpriteFacing", Variant()).get_type() != Variant::NIL &&
            attribute_rows.has("Particles.SpriteFacing")) {
            String fslot = Dictionary(attribute_rows["Particles.SpriteFacing"])["slot"].stringify();
            code += cat({"p.attributes[", fslot, "]=vec4(", input("SpriteFacing", Array::make(1, 0, 0), "vec3"), ",0.0);\n"});
        }
        return code;
    }
    if (name == "SampleParticlesFromOtherEmitter" || name == "SampleParticlesFromOtherEmitter@1.0") {
        Variant reader_raw = operation->call("get_input", "AttributeReader", Variant());
        if (reader_raw.get_type() == Variant::STRING) {
            String s = reader_raw;
            if (s.begins_with("{"))
                reader_raw = JSON::parse_string(s);
        }
        String src_emitter;
        if (reader_raw.get_type() == Variant::DICTIONARY) {
            Dictionary d = reader_raw;
            if (d.has("EmitterBinding") && d["EmitterBinding"].get_type() == Variant::DICTIONARY)
                src_emitter = Dictionary(d["EmitterBinding"]).get("emitterName", "");
            else if (d.has("emitterName"))
                src_emitter = d.get("emitterName", "");
        } else if (reader_raw.get_type() == Variant::STRING) {
            src_emitter = reader_raw;
        }
        if (src_emitter.is_empty())
            src_emitter = default_reader_emitter;
        if (src_emitter.is_empty())
            return "";
        const bool sequential = mode("EmitterSamplingMode", "Random") == "Sequential";
        // This module reads Emitter.SpawnParticlesFromOtherEmitter.*.
        // An aliased writer still provides a DI, but its output struct
        // cannot populate the unsuffixed parameters (zero by default).
        const bool unbound_spawn_info = sequential && !has_default_reader_spawn_info &&
                                        !default_reader_emitter.is_empty();
        auto add_col = [&](const String &attr) -> int {
            Dictionary column;
            column["source"] = src_emitter;
            column["attribute"] = attr;
            column["has_attribute"] = true;
            if (sequential && !unbound_spawn_info && attr == "Position")
                column["spawn_count"] = true;
            return reader_slot(column);
        };
        int pos_slot = add_col("Position");
        int prev_pos_slot = add_col("Previous.Position");
        int vel_slot = add_col("Velocity");
        String pos_mode = mode("PositionSampling", "ApplytoAttribute");
        String vel_mode = mode("VelocitySampling", "Disabled");
        String vel_app = mode("VelocityApplication", "Overwrite");
        bool apply_pos = pos_mode != "Disabled" && pos_mode != "SampleOnly" && flag("SamplePosition", true);
        bool apply_vel = (vel_mode != "Disabled" && vel_mode != "SampleOnly") || flag("SampleVelocity", false);
        bool reject_invalid = flag("RejectParticleIfSampledIndexIsInvalid", true);
        String pos_offset = input("AppliedPositionOffset", Array::make(0.0, 0.0, 0.0), "vec3");
        String vel_scale = input("AppliedVelocityScale", 1.0, "float");
        String idx_expr = sequential
                              ? String(unbound_spawn_info ? "_srh.z" : "_srh.z+int(p.id)%max(_srh.w,1)")
                              : String("_srh.z+min(_srh.y-1,int(nb_random(p)*float(_srh.y)))");
        String alias = operation->get("alias_name");
        if (alias.is_empty())
            alias = "SampleParticlesFromOtherEmitter";
        String out_pos = module_outputs.get("Output." + alias + ".SampledPosition",
                                            module_outputs.get("Output.SampleParticlesFromOtherEmitter.SampledPosition", String()));
        String out_vel = module_outputs.get("Output." + alias + ".SampledVelocity",
                                            module_outputs.get("Output.SampleParticlesFromOtherEmitter.SampledVelocity", String()));
        String code = cat({"{\n  ivec4 _srh=floatBitsToInt(params.data[NB_READER_BASE+", integer(pos_slot), "]);\n"
                           "  if(_srh.y>0){\n"
                           "    int _sri=", idx_expr, ";\n"
                           "    bool _srv=false; vec4 _srp4=vec4(0.0);\n"
                           "    nb_read_vector4(", integer(pos_slot), ",_sri,_srv,_srp4);\n"
                           "    vec3 _srp=_srp4.xyz; float _srage=_srp4.w;\n"
                           "    bool _srvp=false; vec3 _srpp=vec3(0.0);\n"
                           "    nb_read_vector(", integer(prev_pos_slot), ",_sri,_srvp,_srpp);\n"
                           "    float _sr_dt=max(params.data[0].x,1e-6);\n"
                           // UE scales InterpStartDt and IntervalDt by the source population,
                           // then divides only the execution index by that population.
                           "    float _sr_n=float(max(", sequential ? "_srh.w" : "_srh.y", ",1));"
                           "    float _sr_t=", unbound_spawn_info ? "0.0" :
                           "p.spawn_info.z==1.0?"
                           "(p.spawn_info.x*_sr_n+(p.spawn_info.y*_sr_n)*(p.spawn_execution.x/_sr_n))*(1.0/_sr_dt):"
                           "clamp(1.0-(params.data[0].y-p.birth_time)/_sr_dt,0.0,1.0)", ";\n"
                           "    vec3 _srp_interp=(_srvp && _srage>=params.data[0].x)?mix(_srpp,_srp,_sr_t):_srp;\n"
                           "    vec3 _srp_final=_srv?_srp_interp:p.position;\n"});
        if (!out_pos.is_empty())
            code += cat({"    ", out_pos, "=_srp_final;\n"});
        if (apply_pos)
            code += cat({"    if(_srv) p.position=_srp_final+", pos_offset, ";\n"});
        if (reject_invalid)
            code += "    if(!_srv) p.alive=0.0;\n";
        code += cat({"    bool _srvv=false; vec3 _srvel=vec3(0.0);\n"
                     "    nb_read_vector(", integer(vel_slot), ",_sri,_srvv,_srvel);\n"});
        if (!out_vel.is_empty())
            code += cat({"    ", out_vel, "=_srvel;\n"});
        if (apply_vel) {
            if (vel_app == "Add")
                code += cat({"    if(_srvv) p.velocity+=_srvel*(", vel_scale, ");\n"});
            else
                code += cat({"    if(_srvv) p.velocity=_srvel*(", vel_scale, ");\n"});
        }
        if (reject_invalid)
            code += "  } else {\n    p.alive=0.0;\n  }\n}\n";
        else
            code += "  }\n}\n";
        return code;
    }
    if (nbauthored::is_random_color_module(name)) {
        String seed = input("int32", 0, "int");
        Dictionary bindings = Dictionary(source_rng.get("stages", Dictionary())).get(stage_name, Dictionary());
        Dictionary call = bindings.get(cat({operation->get("stable_id"), "/int32/0"}), Dictionary());
        return mesh_triangle("uvec3(uint(" + seed + "))", call.get("counter", -1),
                "p.position=v.xyz; p.dynamic_value=vec2(v.w,dot(params.data[tri+3].xyz,bary)).xyyy;",
                "p.dynamic_value=vec4(0.0);");
    }
    if (name == "TimeBasedStateMachine") {
        String alias = operation->get("alias_name");
        if (alias.is_empty())
            alias = "TimeBasedStateMachine";
        String key = "Output." + alias + ".On Off Percentage";
        String out_var = module_outputs.get(key, String());
        if (out_var.is_empty())
            return "";
        // Niagara tests completion before advancing either clock and only
        // resamples the durations on the transition back to the on phase.
        String path = cat({operation->get("stable_id"), "/$phase"});
        if (!cache_slots.has(path)) {
            Dictionary slot;
            slot["index"] = cache_slots.size();
            slot["type"] = "vec4";
            slot["purpose"] = "phase_timers";
            cache_slots[path] = slot;
        }
        int index = Dictionary(cache_slots[path])["index"];
        if (index >= cache_limit)
            return unsupported("phase timers exceed shared cache slots");
        String timer = cat({"p.cache[", integer(index), "]"});
        return cat({"vec4 tm=", timer, "; vec2 duration=max(vec2(", input("OnDuration", 1.0), ",",
                    input("OffDuration", 1.0), "),vec2(0)); float tick=", input("TickDelta", reference("Engine.DeltaTime")),
                    "; if(p.first_frame){float start=mod(", input("InitialStartTime", 0.0),
                    ",max(duration.x+duration.y,1e-6)); tm.xy=vec2(start,max(start-duration.x,0.0));}"
                    "if(tm.x>=tm.z && tm.y>=tm.w)tm=vec4(0,0,duration);"
                    "else if(tm.x>=tm.z)tm.y+=tick;else tm.x+=tick;", timer, "=tm;"
                    "vec2 fade=min(tm.zw,vec2(",input("LerpTimeToOff",0.),",",input("LerpTimeToON",0.),
                    ")); vec2 pct=clamp((tm.zw-tm.xy)/max(fade,vec2(1e-8)),0.0,1.0);"
                    "float on_pct=tm.x>=tm.z?1.0-pct.y:pct.x;",out_var,"=",
                    input("InvertOnOffPercentage",false,"bool"),"?1.0-on_pct:on_pct;\n"});
    }
    bool project_df = nbauthored::custom(name) && name.ends_with("_DF_Updater") &&
                      stage_name == "ParticleUpdate" && operation->call("get_input", "CollisionQuery", Variant()).get_type() != Variant::NIL;
    if (nbauthored::custom(name) && !project_df) {
        // Box confinement scratch graph. The slab widths are full dimensions.
        auto has_pin = [&](const String &pin) {
            return operation->call("get_input", pin, Variant()).get_type() != Variant::NIL;
        };
        if (stage_name == "ParticleUpdate" && has_pin("SpiderHome") && has_pin("BackForce") &&
            has_pin("HomeXAxis") && has_pin("HomeYAxis") && has_pin("HomeZAxis")) {
            return cat({"vec3 wp=nb_transform_between(p.position,0,2,false,true,p,spawning);"
                        "vec3 proj=vec3(dot(wp,",input("HomeXAxis",Array::make(1,0,0),"vec3"),
                        "),dot(wp,",input("HomeYAxis",Array::make(0,1,0),"vec3"),
                        "),dot(wp,",input("HomeZAxis",Array::make(0,0,1),"vec3"),
                        ")); if(any(greaterThanEqual(abs(proj),0.5*",input("SpiderHome",Array::make(0,0,0),"vec3"),
                        ")) && dot(wp,wp)>1e-10)p.force+=normalize(wp)*",input("BackForce",0.),";"});
        }
        nbauthored::Scale scale;
        if (!nbauthored::parse_scale(operation, scale))
            return "/* authored custom op fallback: " + name + " */\n";
        return "p." + scale.field + "*=" + number(scale.factor) + ";";
    }
    if (name.contains("GetOwnerSpeed")) return unsupported(stage_name + " owner velocity");
    if (name == "DynamicMaterialParameters@1.0" || name == "DynamicMaterialParameters@1.1" ||
        name == "DynamicMaterialParameters@1.2") {
        String code;
        for (int index = 0; index < 4; ++index) {
            if (!flag("WriteParameterIndex" + integer(index), index == 0))
                continue;
            String suffix = index == 0 ? String() : integer(index);
            if (index == 1 && name.ends_with("@1.0"))
                code += "p.dynamic_value1=p.dynamic_value;\n";
            bool zero_based = operation->call("get_input", cat({"Index", integer(index), "Param0"}), Variant()).get_type() != Variant::NIL;
            for (int c = 0; c < 4; ++c) {
                bool write_c = flag(cat({"Index", integer(index), "Param", integer(c), "Write"}), true) &&
                               flag(cat({"Param", integer(c), "WriteEnabled", suffix}), true);
                if (write_c) {
                    String pkey = cat({"Index", integer(index), "Param", integer(zero_based ? c : c + 1)});
                    code += cat({"p.dynamic_value", suffix, "[", integer(c), "]=", input(pkey, 0.0), ";\n"});
                }
            }
        }
        return code;
    }
    if (name == "PointAttractionForce") {
        // V2 predicts the point after accumulated forces. Its radius is a
        // cutoff, not the denominator of the older normalized falloff.
        if (operation->call("get_input", "AttractorPosition", Variant()).get_type() != Variant::NIL &&
            operation->call("get_input", "PositionToAttract", Variant()).get_type() != Variant::NIL &&
            !flag("UseAttractorOffset", false) && !flag("KillWithinRadius", false)) {
            return cat({"{\nfloat strength=", input("AttractionStrength", 500.0),
                        "; vec3 origin=", input("AttractorPosition", reference("Engine.Emitter.SimulationPosition"), "vec3"),
                        "; vec3 predicted=(", input("PositionToAttract", reference("Particles.Position"), "vec3"),
                        ")+(p.force*dt+p.velocity)*dt; vec3 delta=origin-predicted;",
                        "float d2=dot(delta,delta); float inv=inversesqrt(max(d2,1e-10));",
                        "float dist=d2<1e-10?1.0:1.0/inv; vec3 dir=d2<1e-10?vec3(0,0,1):delta*inv;",
                        "float weight=", input("UseFalloff", true, "bool"), "?pow(dist,", input("FalloffExponent", 1.0),
                        "):dist; if(dist<=(", input("AttractionRadius", 500.0), ")) p.force+=dir*(strength*weight);\n}"});
        }
        String space = mode("CoordinateSpace", "Local");
        String attr_pos = gpu_xform(input("AttractionPosition", Array::make(0, 0, 0), "vec3"), space, true);
        return cat({"{\nvec3 attr_p=", attr_pos, ";\nvec3 to_c=attr_p-p.position; float dist=length(to_c);\n"
                    "float kill_r=", input("KillRadius", 0.0), ";\n"
                    "if(kill_r>0.0 && dist<=kill_r){ p.alive=0.0; } else {\n"
                    "float rad=", input("AttractionRadius", 500.0), "; float str=", input("AttractionStrength", 500.0),
                    "; float fexp=max(", input("FalloffExponent", 1.0), ",0.0);\n"
                    "if(dist>1e-5 && (rad<=0.0 || dist<rad)){\n"
                    "float f=(rad>0.0)?pow(clamp(1.0-dist/rad,0.0,1.0),fexp):1.0;\n"
                    "p.force+=(to_c/dist)*(str*f);\n}}}\n"});
    }
    if (name == "ScaleVelocity" || name == "Update/Velocity/ScaleVelocity") {
        return cat({"p.velocity*=", input("VelocityScale", Array::make(1, 1, 1), "vec3"), "*",
                    input("ScaleFactor", 1.0), ";"});
    }
    if (name == "AccelerationForce") {
        // The compiled module writes PhysicsForce directly. The solver
        // applies inverse mass after all forces have been accumulated.
        return cat({"p.force+=nb_transform(", input("Acceleration", Array::make(0, 0, 0), "vec3"), ",",
                    space("CoordinateSpace", "World"), ",false,p,spawning);"});
    }
    if (name == "SpringForce") {
        auto legacy = [&](const String &key, const Variant &fallback) -> Variant {
            return operation->call("get_input", key, fallback);
        };
        String alias = operation->get("alias_name");
        if (alias.is_empty()) alias = name;
        const String prefix = "Output." + alias + ".";
        const String force = module_outputs[prefix + String("SpringForce")];
        const String energy = module_outputs[prefix + String("PotentialEnergy")];
        // UE applies the signed multiplier to the elastic and relative damping
        // terms together. Potential energy uses the unscaled displacement.
        return cat({"{\nvec3 spring_delta=", input("ParticlePosition", reference("Particles.Position"), "vec3"),
                    "-(", input("ParticleEquilibriumPosition", legacy("SpringTarget", Array::make(0, 0, 0)), "vec3"), ");\n",
                    "float spring_d2=dot(spring_delta,spring_delta);vec3 spring_stretch=vec3(0.0);\n"
                    "if(spring_d2>=1e-10){float inv_d=inversesqrt(spring_d2);"
                    "spring_stretch=(spring_delta*inv_d)*(1.0/inv_d-(",
                    input("DesiredMinimumSeparationDistance", 0.0), "));}\n",
                    "float spring_k=", input("SpringTightness", legacy("SpringStrength", 10.0)), ";\n",
                    "vec3 relative_velocity=", input("ParticleVelocity", reference("Particles.Velocity"), "vec3"),
                    "-(", input("AttachmentPointVelocity", Array::make(0, 0, 0), "vec3"), ");\n",
                    force, "=(-spring_k*spring_stretch-(", input("DampeningCoefficient", legacy("SpringDamping", 1.0)),
                    ")*relative_velocity)*(", input("ForceStrength", 1.0), ");\n",
                    energy, "=0.5*spring_k*dot(spring_stretch,spring_stretch);\n",
                    "if(", input("WritetoIntrinsicParameters", true, "bool"), ")p.force+=", force, ";\n}"});
    }
    if (name == "Location/RotateAroundPoint" || name == "RotateAroundPoint") {
        if (operation->call("get_input", "RotationPhase", Variant()).get_type() != Variant::NIL) {
            String alias = operation->get("alias_name");
            if (alias.is_empty()) alias = "RotateAroundPoint";
            const String domain = nbstate::prefix(operation);
            auto slot = [&](const String &key) -> String {
                if (!attribute_rows.has(domain + key)) return unsupported("Missing rotation field: " + key);
                return cat({"p.attributes[",Dictionary(attribute_rows[domain + key])["slot"].stringify(),"]"});
            };
            String counter = slot("IncrementingCounter") + ".x";
            String vector = slot("VectorFromCenter") + ".xyz";
            Variant tick = operation->call("get_input", "DeltaTime", reference("Engine.DeltaTime"));
            String step = stage_name == "ParticleSpawn" && tick.get_type() == Variant::DICTIONARY &&
                          String(Dictionary(tick).get("name","")) == "Engine.DeltaTime" ? String("params.data[0].x") :
                          input("DeltaTime",reference("Engine.DeltaTime"));
            return cat({"{\n",counter,"+=",input("RotationRate",0.0),"*",step,";\n",
                        "float theta=(",counter,"+",input("RotationPhase",0.0),")*6.28318530718;\n"
                        "vec3 radial=cos(theta)*",input("XAxis",Array::make(1,0,0),"vec3"),
                        "+sin(theta)*",input("YAxis",Array::make(0,1,0),"vec3"),";\n"
                        "radial=length(radial)<1e-5?vec3(0,0,1):normalize(radial);\n"
                        "vec3 forward=",vector,"-radial;",vector,"=radial;\n"
                        "vec3 outputPos=",input("RotationCenter",Array::make(0,0,0),"vec3"),
                        "+radial*",input("Radius",100.0),";\n",
                        module_outputs["Output."+alias+".LocalForwardVector"],
                        "=length(forward)<1e-5?vec3(0,0,1):normalize(forward);\n",
                        module_outputs["Output."+alias+".OutputPosition"],"=outputPos;\n"
                        "if(",input("SetParticlePosition",true,"bool"),") p.position=outputPos;\n}"});
        }
        String ctr = input("RotationCenter", Array::make(0, 0, 0), "vec3");
        String rate = input("RotationRate", 1.0);
        String rad = input("Radius", 100.0);
        return cat({"{\nvec3 rc=", ctr, "; float ang=(", rate, ")*6.2831853*dt; float ca=cos(ang), sa=sin(ang);"
                    " vec3 off=p.position-rc; if(length(off)<1e-4) off=vec3(", rad, ",0.0,0.0);"
                    " p.position=rc+vec3(off.x*ca-off.y*sa, off.x*sa+off.y*ca, off.z);\n}"});
    }
    if (name == "ScaleMeshSizeBySpeed") {
        return cat({"{\nfloat th=max(", input("VelocityThreshold", 1000.0), ",0.0001); float spd=length(p.velocity);\n"
                    "float a=clamp(spd/th,0.0,1.0);\n"
                    "p.mesh_scale_factor*=mix(", input("MinScaleFactor", Array::make(1, 1, 1), "vec3"), ",",
                    input("MaxScaleFactor", Array::make(1, 1, 3), "vec3"), ",a);\n"
                    "p.mesh_scale=p.initial_mesh_scale*p.mesh_scale_factor;\n}"});
    }
    if (name == "RotateAroundPoint") {
        String space = mode("CoordinateSpace", "Local");
        String center = gpu_xform(input("Center", Array::make(0, 0, 0), "vec3"), space, true);
        String axis = gpu_xform(input("RotationAxis", Array::make(0, 0, 1), "vec3"), space, false);
        return cat({"{\nvec3 rc=", center, "; vec3 ra=", axis, "; float rl=length(ra); ra=rl>1e-5?ra/rl:vec3(0,0,1);\n"
                    "float ang=", input("RotationRate", 1.0), "*6.28318530718*dt;\n"
                    "vec3 off=p.position-rc; float tr=", input("Radius", 0.0), ";\n"
                    "if(tr>0.0){ vec3 rad=off-ra*dot(off,ra); float rlen=length(rad); if(rlen>1e-5) off=ra*dot(off,ra)+(rad/rlen)*tr; }\n"
                    "float ca=cos(ang), sa=sin(ang);\n"
                    "p.position=rc+off*ca+cross(ra,off)*sa+ra*dot(ra,off)*(1.0-ca);\n}"});
    }
    if (name == "AddVelocityInCone") {
        if (!source_rng.is_empty() &&
            Dictionary(Dictionary(source_rng["stages"]).get(stage_name, Dictionary())).has(
                cat({operation->get("stable_id"), "/$ConeRadius"}))) {
            // The compiled legacy module projects a disk from +X, normalizes
            // the result and then rotates it into the requested simulation
            // space. Retain the radius draw for its small-vector fallback.
            const String axis = gpu_xform(input("ConeAxis", Array::make(1, 0, 0), "vec3"),
                                          mode("ConeAxisCoordinateSpace", "Local"), false);
            return cat({"{\nfloat angle=max(", input("ConeAngle", 45.0), ",1e-5);\n",
                        "float r=", intrinsic("ConeRadius", {"0.0","1.0"}, "float"), ";\n",
                        "float u=", intrinsic("ConeDistribution", {"0.0","1.0"}, "float"), ";\n",
                        "float theta=", intrinsic("ConeTheta", {"0.0","1.0"}, "float"), "*6.283185307179586;\n",
                        "float scale=pow(max(0.0,u),", input("VelocityDistributionAlongConeAxis", 0.5), ");\n",
                        "float slope=tan(radians(min(angle,179.875)*0.5));\n",
                        "vec3 v=vec3(r,scale*(slope*(r*vec2(cos(theta),sin(theta)))));\n",
                        "vec3 d=dot(v,v)<1e-10?vec3(1,0,0):normalize(v);\n",
                        "float speed=", input("VelocityStrength", 200.0), ";\n",
                        "if(", input("UseVelocityFalloffOnConeAxis", false, "bool"), "){\n",
                        "float edge=cos(radians(angle*0.5));\n",
                        "float weight=edge<1.0?clamp((d.x-edge)/(1.0-edge),0.0,1.0):1.0;\n",
                        "speed*=pow(weight,max(", input("VelocityFalloffAwayFromConeAxis", 2.0), ",1e-4));}\n",
                        "vec4 q=nb_find_between(vec3(1,0,0),", axis, ");\n",
                        "d+=2.0*cross(q.xyz,cross(q.xyz,d)+q.w*d);p.velocity+=d*speed;\n}"});
        }
        String space = mode("CoordinateSpace", "Local");
        String axis = gpu_xform(input("ConeAxis", Array::make(0, 0, 1), "vec3"), space, false);
        return cat({"{\nvec3 ax=", axis, "; float al=length(ax); ax=al>1e-5?ax/al:vec3(0,0,1);\n"
                    "float ha=radians(clamp(", input("ConeAngle", 45.0), ",0.0,360.0)*0.5);\n"
                    "float u1=nb_range(p,0.0,1.0), u2=nb_range(p,0.0,1.0);\n"
                    "float ct=mix(1.0,cos(ha),u1); float st=sqrt(max(0.0,1.0-ct*ct)); float phi=u2*6.28318530718;\n"
                    "vec3 ref_u=abs(ax.z)<0.99?vec3(0,0,1):vec3(1,0,0);\n"
                    "vec3 t=normalize(cross(ax,ref_u)); vec3 b=cross(ax,t);\n"
                    "vec3 d=normalize(t*(cos(phi)*st)+b*(sin(phi)*st)+ax*ct);\n"
                    "float str=", input("VelocityStrength", 200.0), "; float fo=clamp(", input("VelocityFalloffFromConeAxis", 0.0), ",0.0,1.0);\n"
                    "if(fo>0.0 && ha>1e-5){ float fr=clamp(acos(clamp(ct,-1.0,1.0))/ha,0.0,1.0); str*=mix(1.0,1.0-fo,fr); }\n"
                    "p.velocity+=d*str;\n}"});
    }
    if (name == "CylinderLocation") {
        String space = mode("CoordinateSpace", "Local");
        bool surf = flag("SurfaceOnly", false);
        String mask = flag("MaskSpawnGroup", false)
                          ? cat({"if(p.spawn_group==", input("SpawnGroupMask", 0, "int"), ") "})
                          : String();
        const String prefix = nbstate::prefix(operation);
        const String normal = module_outputs[prefix + String("CylinderNormal")];
        const String vector = module_outputs[prefix + String("CylinderVector")];
        const String position = module_outputs[prefix + String("CylinderPosition")];
        const bool bound = !source_rng.is_empty() &&
            Dictionary(Dictionary(source_rng["stages"]).get(stage_name, Dictionary())).has(
                cat({operation->get("stable_id"), "/$CylinderPoint"}));
        String seed_save, seed_restore;
        if (!bound && flag("OverrideSeed", false)) {
            bool fixed = flag("FixedRandomSeed", false);
            seed_save = cat({"uint _nb_prev_seed=p.seed; p.seed=uint(", input("RandomSeed", 0, "int"),
                             ")*2654435761u^0x9e3779b9u",
                             fixed ? String(";\n") : String("^(uint(p.id)*0x45d9f3bu);\n")});
            seed_restore = "p.seed=_nb_prev_seed;\n";
        }
        // The legacy module samples a unit disk or its rim. Its normal is
        // computed before scaling, then rotated with the unshifted vector.
        // Reconstructing it from the final position loses both axis and origin.
        String point = (bound || source_rng.is_empty())
            ? intrinsic("CylinderPoint", {"vec3(0)", "vec3(1)"}, "vec3", 1)
            : String("vec3(nb_random(p),nb_random(p),nb_random(p))");
        String code = cat({"{\n", seed_save, "vec3 u=", point, ";\n",
                           "float a=6.283185307179586*u.y;vec3 n=vec3(cos(a),sin(a),0.0);\n",
                           "float r=", surf ? "1.0" : "sqrt(u.x)", ";float radius=", input("CylinderRadius",100.0), ";\n",
                           "vec3 v=vec3((r*n.xy)*radius,(u.z-", input("CylinderHeightMidpoint",0.5), ")*",
                           input("CylinderHeight",200.0), ");\n"});
        if (bound || source_rng.is_empty())
            code += cat({"float choice=",intrinsic("CylinderChoice",{"0.0","1.0"},"float",2),";\n"});
        if (mode("RotationMode", "AxisAngle") == "AxisAngle" &&
            operation->call("get_input", "CylinderAxis", Variant()).get_type() != Variant::NIL) {
            const String axis = input("CylinderAxis", Array::make(0, 0, 1), "vec3");
            const String unit = mode("RotationAngleType", "NormalizedAngle");
            const String radians = unit == "Radians" ? "1.0" : unit == "Degrees" ? "0.017453292519943295" : "6.283185307179586";
            code += cat({"v*=", input("NonUniformScale", Array::make(1,1,1), "vec3"),
                         flag("UseOwnerScale", false) ? "*nb_owner_scale(p,spawning)" : "",
                         ";vec3 axis=", gpu_xform(axis, mode("RotationCoordinateSpace", "Local"), false), ";\n",
                         "float ha=0.5*", radians, "*", input("RotationAngle",0.0), ";",
                         "vec4 q=nb_quat_mul(nb_find_between(vec3(0,0,1),dot(axis,axis)<1e-10?vec3(0,0,1):axis),",
                         "vec4(0,0,sin(ha),cos(ha)));\n",
                         "v+=2.0*cross(q.xyz,cross(q.xyz,v)+q.w*v);",
                         "n+=2.0*cross(q.xyz,cross(q.xyz,n)+q.w*n);\n"});
        } else {
            code += cat({"v=",gpu_xform("v",space,true),";n=",gpu_xform("n",space,false),";\n"});
        }
        code += cat({"v+=",gpu_xform(input("CylinderOffset", Array::make(0,0,0),"vec3"),space,true),";\n",
                     mask,"{", normal,"=n;",vector,"=v;",position,"=",
                     input("CylinderOrigin", reference("Particles.Position"), "vec3"),"+v;"});
        if (mode("ApplyToParticlePosition", "Apply") == "Apply")
            code += cat({"p.position=",position,";"});
        return code + String("}\n") + seed_restore + "}";
    }
    if (name == "NeighborGrid3D") {
        String mask_open = flag("MaskSpawnGroup", false)
                               ? cat({"if(p.spawn_group==", input("SpawnGroupMask", 0, "int"), "){\n"})
                               : String("{\n");
        return cat({mask_open,
                    "float sr=max(", input("SearchRadius", 60.0), ",1.0); float sr2=sr*sr;\n"
                    "float sep_s=", input("SeparationStrength", 120.0), "; float coh_s=", input("CohesionStrength", 40.0),
                    "; float ali_s=", input("AlignmentStrength", 30.0), ";\n"
                    "int max_nb=max(1,int(", input("MaxNeighbors", 16, "int"), "));\n"
                    "uint tot=uint(params.data[0].w); uint stride=uint(/*NB_STRIDE*/);\n"
                    "uint step=tot>256u?(tot/256u):1u; uint self_idx=gl_GlobalInvocationID.x;\n"
                    "vec3 sep=vec3(0); vec3 coh=vec3(0); vec3 ali=vec3(0); int cnt=0;\n"
                    "for(uint j=0u;j<tot && cnt<max_nb;j+=step){\n"
                    " if(j==self_idx) continue;\n"
                    " uint ob=j*stride;\n"
                    " if(particles.data[ob+9u].w<=0.5) continue;\n"
                    " vec3 op=particles.data[ob].xyz; vec3 diff=p.position-op; float d2=dot(diff,diff);\n"
                    " if(d2>1e-6 && d2<sr2){\n"
                    "  float d=sqrt(d2); float w=1.0-(d/sr);\n"
                    "  sep+=(diff/d)*w; coh+=op; ali+=particles.data[ob+1u].xyz; cnt++;\n"
                    " }\n"
                    "}\n"
                    "if(cnt>0){\n"
                    " float ic=1.0/float(cnt); vec3 f=sep*(sep_s*ic);\n"
                    " vec3 tc=(coh*ic)-p.position; if(dot(tc,tc)>1e-6) f+=normalize(tc)*coh_s;\n"
                    " f+=((ali*ic)-p.velocity)*(ali_s*0.01); p.force+=f;\n"
                    "}\n}"});
    }
    if (name == "SetRibbonID" || name == "ExportParticleData" || name == "Grid2DWrite" ||
        name == "GenerateLocationEvent" || name == "GenerateDeathEvent" || name == "GenerateCollisionEvent") {
        // Host-synced / GPU-event bridged modules: keep particle simulation on gpu_compute.
        return "/* host-bridged module */\n";
    }
    if (name == "CameraQuery") {
        return cat({"{\nvec3 cpos=", input("CameraPosition", reference("User.CameraPosition"), "vec3"),
                    "; float d=length(p.position-cpos); float kn=", input("KillNearDistance", 0.0),
                    "; float fn=", input("FadeNearDistance", 0.0), ";\n"
                    "if(kn>0.0 && d<kn) p.alive=0.0;\n"
                    "else if(fn>kn) p.color.a*=clamp((d-kn)/max(fn-kn,0.001),0.0,1.0);\n}"});
    }
    if (name == "AudioSpectrum") {
        return cat({"{\nfloat amp=", input("AudioAmplitude", reference("User.AudioAmplitude")), "*",
                    input("AmplitudeScale", 1.0), ";\n"
                    "p.force.z+=amp*", input("ForceUpAmount", 0.0), ";\n"
                    "float sa=", input("ScaleSizeAmount", 0.0), "; if(abs(sa)>1e-5) p.size=p.initial_size*max(0.05,1.0+amp*sa);\n"
                    "float ca=", input("ColorIntensityAmount", 0.0), "; if(abs(ca)>1e-5) p.color.rgb=p.initial_color.rgb*max(0.0,1.0+amp*ca);\n}"});
    }
    if (name == "StaticMeshLocation" || name == "StaticMeshLocation@1.1" || name == "SkeletalMeshLocation") {
        String space = mode("CoordinateSpace", "Local");
        String off = input("Offset", Array::make(0, 0, 0), "vec3");
        String code = "{\nbool smSampled=false;\n";
        const Dictionary bindings = Dictionary(source_rng.get("stages", Dictionary())).get(stage_name, Dictionary());
        const String key = cat({operation->get("stable_id"), "/$TriangleSeed"});
        if (name != "SkeletalMeshLocation" && (bindings.has(key) ||
            (source_rng.is_empty() && mode("MeshSamplingType", "") == "Triangles" &&
             mode("TriangleSamplingMode", "Random") == "Random"))) {
            mesh_basis = true;
            const Dictionary call = bindings.get(key, Dictionary());
            String seeds = "uvec3(0u)";
            if (!call.is_empty()) {
                const String third = native_range(key, {integer(call["range_minimum"]), integer(call["range_maximum"])}, "int");
                seeds = cat({"uvec3(uint(p.id),", int_parameter("Emitter.RandomSeed"), "+",
                             integer(uint32_t(int64_t(call["triangle_seed_offset"]))), "u,uint(", third, "))"});
            }
            String apply = "smSampled=true;\n";
            if (mode("PositionSampling", "Apply") == "Apply")
                apply += cat({"if(", input("WriteToParticlePosition", true, "bool"),
                              ") p.position=nb_transform_between(v.xyz,1,0,false,true,p,spawning);\n"});
            if (attribute_rows.has(nbauthored::sampled_uv)) {
                String slot = Dictionary(attribute_rows[nbauthored::sampled_uv])["slot"].stringify();
                apply += "p.attributes[" + slot + "].xy=vec2(v.w,dot(params.data[tri+3].xyz,bary));\n";
            }
            apply += "int smBasis=base+int(params.data[base].z)+6*((tri-base-int(params.data[base].w))/4);\n"
                     "vec3 smN=vec3(0),smT=vec3(0),smB=vec3(0);\n"
                     "for(int j=0;j<3;++j){vec4 z=params.data[smBasis+2*j];vec3 x=params.data[smBasis+2*j+1].xyz;"
                     "smN+=z.xyz*bary[j];smT+=x*bary[j];smB+=cross(z.xyz,x)*(z.w*bary[j]);}\n";
            if (attribute_rows.has(nbauthored::sampled_normal)) {
                String slot = Dictionary(attribute_rows[nbauthored::sampled_normal])["slot"].stringify();
                apply += "p.attributes[" + slot + "].xyz=smN;\n";
            }
            if (mode("OrientationSampling", "Unset") == "Apply")
                apply += "p.mesh_orientation=nb_quat_mul(nb_matrix_quaternion(smN,smT,smB),p.initial_rotation);\n";
            code += mesh_triangle(seeds, call.get("triangle_seed_counter", -1), apply, "");
        }
        code += cat({"\nvec3 _mo=", off, "; if(dot(_mo,_mo)>1e-8) p.position+=", gpu_xform("_mo", space, true), ";\n"});
        if (attribute_rows.has(nbauthored::sampled_normal)) {
            String nslot = Dictionary(attribute_rows[nbauthored::sampled_normal])["slot"].stringify();
            code += "if(!smSampled && dot(p.attributes[" + nslot + "].xyz,p.attributes[" + nslot + "].xyz)<1e-8) p.attributes[" + nslot + "]=vec4(0.0,0.0,1.0,0.0);\n";
        }
        if (mode("OrientationSampling", "Unset") == "Apply") {
            code += "if(!smSampled && length(p.mesh_orientation-vec4(0.0,0.0,0.0,1.0))<1e-5) { "
                    "p.mesh_orientation=nb_matrix_quaternion(vec3(0.0,0.0,1.0),vec3(1.0,0.0,0.0),vec3(0.0,1.0,0.0)); "
                    "p.initial_rotation=p.mesh_orientation; }\n";
        }
        return code + "}";
    }
    if (name == "SystemLocation" || name == "SystemLocation@1.0") {
        String space = mode("OffsetCoordinateSpace", "Local");
        String off = input("Offset", Array::make(0, 0, 0), "vec3");
        return cat({"{\nvec3 _so=", off, "; if(dot(_so,_so)>1e-8) p.position+=", gpu_xform("_so", space, true), ";\n}"});
    }
    if (project_df || name == "WindForce" || name == "MoveToNearestDistanceFieldSurface_GPU" ||
        name == "MoveToNearestDistanceFieldSurface_GPU@1.0") {
        auto reg_df_param = [&](const String &pname, const String &ptype) {
            int idx = -1;
            for (int i = 0; i < parameters.size(); ++i) {
                Dictionary pm = parameters[i];
                if (nbcompiler::equal(pm["name"], pname) && nbcompiler::equal(pm["type"], ptype))
                    idx = i;
            }
            if (idx < 0) {
                idx = parameters.size();
                Dictionary pm;
                pm["name"] = pname;
                pm["type"] = ptype;
                parameters.append(pm);
            }
            return cat({"params.data[", integer(8 + idx), ptype == "vec3" ? "].xyz" : "].x"});
        };
        String df_nrm = reg_df_param("_NB.DFPlaneNormal", "vec3");
        String df_off = reg_df_param("_NB.DFPlaneOffset", "float");
        String plane_tangent = reg_df_param("_NB.DFPlaneTangent", "float");
        String sampled = reg_df_param("_NB.DFUseSample", "float");
        String sample_distance = reg_df_param("_NB.DFSampleDistance", "float");
        String face_center = reg_df_param("_NB.DFFaceCenter", "vec3");
        String use_face = reg_df_param("_NB.DFUseFace", "float");
        String face_u = reg_df_param("_NB.DFFaceU", "vec3");
        String face_v = reg_df_param("_NB.DFFaceV", "vec3");
        String box_w = reg_df_param("_NB.DFBoxW", "vec3");
        String box_voxel = reg_df_param("_NB.DFBoxVoxel", "float");
        const String box_helpers = nb_box_field_glsl;
        if (!helpers.has(box_helpers)) helpers.append(box_helpers);
        String df_grid = reg_df_param("_NB.DFGrid", "int");
        String df_center = reg_df_param("_NB.DFSphereCenter", "vec3");
        String df_radius = reg_df_param("_NB.DFSphereRadius", "float");
        const String sample_pos = name == "WindForce" ? input("Position", reference("Particles.Position"), "vec3") : String("p.position");
        String code = cat({"{\nbool _df_act=", input("Active", true, "bool"), ";\n"
                           "vec3 _df_n=", df_nrm, "; float _df_o=", df_off, ";\n"
                           "bool valid=dot(_df_n,_df_n)>1e-4;vec3 _df_nu=valid?normalize(_df_n):vec3(0);"
                           "vec3 worldPos=nb_transform_between(", sample_pos, ",0,2,true,true,p,spawning);"
                           "float _df_d=dot(worldPos,_df_nu)-_df_o;float radius=",df_radius,";\n"
                           "vec3 rel=worldPos-",face_center,",du=",face_u,",dv=",face_v,";"
                           "bool boxField=valid && ",box_voxel,">0.0;"
                           "if(",sampled,">0.5){_df_d=",sample_distance,";}"
                           "else if(valid && !boxField && ",use_face,">0.5){"
                           "vec3 sideU=cross(_df_nu,dv),sideV=cross(du,_df_nu);float area=abs(dot(du,sideU));"
                           "valid=area>0.0 && abs(dot(rel,sideU))<=area && abs(dot(rel,sideV))<=area;}"
                           "if(radius>0.0){vec3 delta=worldPos-",df_center,";float len=length(delta);valid=len>1e-6;"
                           "_df_nu=valid?delta/len:vec3(0);_df_d=len-radius;}\n"
                           "vec3 surfacePoint=worldPos;"
                           "if(boxField)valid=nb_box_field_project(surfacePoint,",face_center,",du,dv,",box_w,",",box_voxel,",",
                           project_df ? "1" : "3",",_df_d,_df_nu);"
                           "int base=floatBitsToInt(",df_grid,");if(base!=0){ivec3 dims=ivec3(params.data[base].xyz);"
                           "vec3 stepCm=params.data[base+2].xyz,probe=worldPos,normalSum=vec3(0);"
                           "bool anySample=false;"
                           "for(int passIndex=0;passIndex<",project_df ? "1" : "3",";++passIndex){"
                           "vec3 q=(probe-params.data[base+1].xyz)/stepCm;"
                           "valid=all(greaterThanEqual(q,vec3(0)))&&all(lessThanEqual(q,vec3(dims-1)));"
                           "if(!valid)break;ivec3 cell=min(ivec3(q),dims-2);vec3 f=q-vec3(cell),grad=vec3(0);float dist=0.0;"
                           "for(int k=0;k<8;++k){ivec3 bit=ivec3(k&1,(k>>1)&1,(k>>2)&1),v=cell+bit;"
                           "int j=v.x+dims.x*(v.y+dims.y*v.z);float d=params.data[base+3+j/4][j%4];"
                           "vec3 w=mix(1.0-f,f,vec3(bit)),sgn=2.0*vec3(bit)-1.0;"
                           "dist+=w.x*w.y*w.z*d;grad+=d*sgn*vec3(w.y*w.z,w.x*w.z,w.x*w.y)/stepCm;}"
                           "valid=!isnan(dist)&&!isinf(dist)&&!any(isnan(grad))&&!any(isinf(grad))&&dot(grad,grad)>=1e-10"
                           "&& !(dist>0.0 && all(equal(grad,vec3(0,0,0.001))));if(!valid)break;"
                           "vec3 dir=normalize(grad);probe-=dir*dist;normalSum+=dir;_df_d=passIndex==0?dist:_df_d+dist;anySample=true;}"
                           "valid=anySample;"
                           "if(valid){_df_nu=dot(normalSum,normalSum)>=1e-10?normalize(normalSum):vec3(0);surfacePoint=probe;}}"
                           "\n"});
        if (name == "WindForce") {
            code += cat({"if(_df_act){vec3 flow=p.advection+", input("WindSpeed", Array::make(0,0,0), "vec3"),
                         "*", input("WindSpeedScale", 1.0), ";"
                         "vec3 n=nb_transform_between(_df_nu,2,0,false,false,p,spawning);"
                         "if(valid && dot(n,n)>1e-8){n=normalize(n);"});
            if (mode("SurfaceAlignmentMode", "None") == "SurfaceDistance")
                code += cat({"if(dot(n,flow)<0.0){vec2 bounds=", input("AlignmentFalloffStart/End", Array::make(0,100), "vec2"),
                             ";float blend=bounds.y==bounds.x?step(bounds.y,_df_d):"
                             "clamp((_df_d-bounds.x)/(bounds.y-bounds.x),0.0,1.0);"
                             "flow=mix(cross(cross(n,flow),n),flow,blend);}"});
            if (mode("FrictionMode", "None") == "SurfaceDistance")
                code += cat({"if(_df_d<", input("FrictionDistanceLimit", 10.0),
                             " && dot(flow,n)<=length(flow)*", input("NormalFrictionMask", 0.0),
                             "){float friction=clamp(", input("Friction", 1.0), ",0.0,1.0);"
                             "flow=mix(flow,(flow-n*dot(flow,n))*(1.0-friction),friction);}"});
            return code + "}p.advection=flow;}\n}";
        }
        if (project_df) {
            // The update module projects velocity only. DirectionAndLengthSafe
            // uses +Z when the scene has no usable distance-field gradient.
            String normal = module_outputs.get("Output.DF_Updater.Normal Mesh Vector", "");
            code += "vec3 up=valid && dot(_df_nu,_df_nu)>1e-10?_df_nu:vec3(0,0,1);"
                    "p.velocity-=up*dot(p.velocity,up);";
            if (!normal.is_empty())
                code += normal + "=up;";
            return code+"}";
        }
        if (attribute_rows.has("Particles.DistanceFieldValid")) {
            String slot = Dictionary(attribute_rows["Particles.DistanceFieldValid"])["slot"].stringify();
            code += "if(_df_act) p.attributes[" + slot + "].x=valid?1.0:0.0;\n";
        }
        if (flag("bKillWhenInvalid", false))
            code += "if(_df_act && !valid) p.alive=0.0;\n";
        code += "if(_df_act && valid){\n";
        if (flag("bKillByDistance", false))
            code += cat({"  float _df_kd=", input("KillbyDistance", 9999999.0), "; if(abs(_df_d)>_df_kd) p.alive=0.0;\n"});
        if (flag("WritetoIntrinsicProperties", true)) {
            String rad_expr = "0.0";
            if (flag("OffsetParticleByRadius", false)) {
                // Radius is a distance in source centimeters, independent of sprite size.
                rad_expr = operation->call("get_input", "Radius", Variant(), 0).get_type() == Variant::NIL
                               ? String("p.size.x*0.5")
                               : input("Radius", 0.0);
            }
            // Analytic planes and spheres have a single normal. A sampled field
            // may change direction at every step, so retain its projected point.
            code += "  float _df_r=" + rad_expr + "; if(base==0 && !boxField){worldPos+=_df_nu*(_df_r-_df_d);}"
                    "else{worldPos=surfacePoint+_df_nu*_df_r;}p.position=nb_transform_between(worldPos,2,0,true,true,p,spawning);\n"
                    "  if(" + plane_tangent + ">0.5){vec3 worldVel=nb_transform_between(p.velocity,0,2,true,false,p,spawning);"
                    "worldVel-=_df_nu*dot(worldVel,_df_nu);p.velocity=nb_transform_between(worldVel,2,0,true,false,p,spawning);}\n";
        }
        if (attribute_rows.has("Particles.SurfaceNormal")) {
            String nslot = Dictionary(attribute_rows["Particles.SurfaceNormal"])["slot"].stringify();
            code += "  p.attributes[" + nslot + "]=vec4(_df_nu,0.0);\n";
        }
        if (attribute_rows.has("Particles.SignedDistanceToSurface")) {
            String dslot = Dictionary(attribute_rows["Particles.SignedDistanceToSurface"])["slot"].stringify();
            code += "  p.attributes[" + dslot + "]=vec4(_df_d,0.0,0.0,0.0);\n";
        }
        return code + "}\n}";
    }
    if (name == "LinearForce") {
        String space = mode("CoordinateSpace", "World");
        String f_in = operation->call("get_input", "LinearForce", Variant(), 0).get_type() != Variant::NIL
                          ? input("LinearForce", Array::make(0, 0, 0), "vec3")
                          : input("Force", Array::make(0, 0, 0), "vec3");
        String f_sc = input("ForceScale", 1.0);
        return cat({"p.force+=", gpu_xform(cat({"(", f_in, ")*(", f_sc, ")"}), space, false), ";"});
    }
    if (name == "PointForce") {
        String space = mode("CoordinateSpace", "Local");
        bool has_origin = operation->call("get_input", "ForceOrigin", Variant()).get_type() != Variant::NIL;
        bool has_pos = operation->call("get_input", "PointPosition", Variant()).get_type() != Variant::NIL;
        String pt = has_origin
                        ? gpu_xform(input("ForceOrigin", reference("Engine.Emitter.SimulationPosition"), "vec3"), space, true)
                        : (has_pos
                               ? gpu_xform(input("PointPosition", Array::make(0, 0, 0), "vec3"), space, true)
                               : expression(reference("Engine.Emitter.SimulationPosition"), "vec3", ""));
        const Dictionary bindings = Dictionary(source_rng.get("stages", Dictionary())).get(stage_name, Dictionary());
        const String key = cat({operation->get("stable_id"), "/$PointFallback"});
        const String fallback = bindings.has(key)
                ? unit_direction(intrinsic("PointFallback", {"vec2(0.0,-1.0)", "vec2(6.28319,1.0)"}, "vec2"))
                : input("FallbackVector", Array::make(0, 0, 0), "vec3");
        const String pos = operation->call("get_input", "ParticlePosition", Variant()).get_type() != Variant::NIL
                               ? cat({"(", input("ParticlePosition", reference("Particles.Position"), "vec3"), ")"})
                               : String("p.position");
        String code = cat({"{\nvec3 pf_d=", pos, "-(", pt, ");\n"
                           "bool pf_below=dot(pf_d,pf_d)<1e-5*1e-5;\n"
                           "vec3 pf_direction=pf_below?(", fallback, "):normalize(pf_d);\n"
                           "float pf_s=", input("ForceStrength", 500.0), ";\n"});
        if (flag("UseLinearForce", false))
            code += cat({"pf_direction=", input("LinearForceVector", Array::make(1, 0, 0), "vec3"), ";\n"});
        if (flag("UseFalloff", true)) {
            bool has_ffd = operation->call("get_input", "ForceFalloffDistance", Variant()).get_type() != Variant::NIL;
            String rad_in = has_ffd ? input("ForceFalloffDistance", 500.0) : input("FalloffDistance", 500.0);
            code += cat({"float pf_r=", rad_in, ";\n"
                         "float pf_t=min(pf_below?0.0:length(pf_d),pf_r)/max(pf_r,0.0001);\n"
                         "float pf_w=", flag("InvertFalloff", false) ? "(1.0-pf_t)" : "pf_t", ";\n"
                         "pf_s*=pf_w;\n"});
        }
        return code + "p.force+=pf_direction*pf_s;\n}";
    }
    if (name == "AerodynamicDrag") {
        bool has_aero = operation->call("get_input", "AerodynamicDrag", Variant()).get_type() != Variant::NIL;
        String drag_expr = has_aero ? input("AerodynamicDrag", 0.5) : input("Drag", 0.5);
        String code = "{\n";
        if (flag("UseLinearDrag", true)) {
            auto coefficient = [&](const String &key) {
                Variant authored = operation->call("get_input", key, Dictionary());
                String fn = curve(source_curve(cat({operation->get("stable_id"), "/", key, "/0"}), authored));
                return cat({"clamp(", fn, "(angle),0.0,1.0)"});
            };
            code += cat({"vec3 relative=p.velocity-p.advection;float speed=length(relative);",
                         "vec3 travel=speed>1e-6?relative/speed:vec3(0,1,0);",
                         "vec3 axis=", input("SurfaceNormalAxis", Array::make(1, 0, 0), "vec3"), ";",
                         "vec4 q=p.mesh_orientation;vec3 normal=axis+2.0*cross(q.xyz,cross(q.xyz,axis)+q.w*axis);",
                         "normal=length(normal)>1e-5?normalize(normal):vec3(1,0,0);",
                         "float facing=dot(travel,normal);float angle=clamp(1.0-acos(clamp(abs(facing),0.0,1.0))*0.63662,0.0,1.0);",
                         "vec3 lift=-sign(facing)*(normal-travel*facing);",
                         "lift=length(lift)>1e-6?normalize(lift):vec3(0,0,1);",
                         "float retained=speed*(1.0-", coefficient("DragShapeCurve"), ");",
                         "vec3 flow=travel*retained+lift*speed*", coefficient("LiftShapeCurve"),
                         "*clamp(", input("LiftContribution", 0.0), ",0.0,1.0);",
                         "p.advection+=(length(flow)>1e-5?normalize(flow):vec3(0,0,1))*retained;",
                         "p.drag+=100.0*", drag_expr, ";p.ignore_mass=", input("IgnoreMass", true, "bool"), ";\n"});
        }
        if (flag("UseRotationalDrag", false))
            code += cat({"p.rotational_drag=(p.rotational_drag+100.0*", input("AerodynamicRotationalDrag", 0.05), ")*0.01;\n"});
        if (operation->call("get_input", "PivotOffsetMinimum", Variant()).get_type() != Variant::NIL) {
            const String key = "Particles.RotationalVelocity/Solver";
            if (!cache_slots.has(key)) {
                Dictionary slot;
                slot["index"] = cache_slots.size();
                slot["type"] = "vec4";
                slot["purpose"] = "orientation_state";
                cache_slots[key] = slot;
            }
            if (int64_t(Dictionary(cache_slots[key])["index"]) >= cache_limit)
                return unsupported("Aerodynamic angular velocity requires a free particle cache slot.");
            code += cat({"vec3 lo=", input("PivotOffsetMinimum", Array::make(0, 0, 0), "vec3"),
                         ";vec3 hi=", input("PivotOffsetMaximum", Array::make(0, 0, 0), "vec3"),
                         ";vec3 inner=", input("PivotOffsetMinimumLength", Array::make(0, 0, 0), "vec3"),
                         ";vec3 neg=max(-lo-max(-hi,inner),vec3(0));vec3 pos=max(hi-max(lo,inner),vec3(0));",
                         "vec3 width=hi-lo;vec3 span=neg+pos;vec3 random_pivot=",
                         intrinsic("DragPivot/0", {"vec3(0)", "vec3(1)"}, "vec3"), ";",
                         "p.aero_pivot=(lo+mod(random_pivot*span+width-span+neg,max(width,vec3(1e-10))))*",
                         input("RotationStrength", 1.0), ";p.aero_pivot_enabled=true;\n"});
        }
        code += "}";
        return code;
    }
    if (name == "AlignSpriteToMeshOrientation") {
        bool has_oq = operation->call("get_input", "OrientationQuaternion", Variant()).get_type() != Variant::NIL;
        String q_expr = has_oq ? input("OrientationQuaternion", Array::make(0, 0, 0, 1), "vec4")
                               : String("p.mesh_orientation");
        String code = cat({"{\nvec4 q=", q_expr, ";\nq=dot(q,q)>1e-12?normalize(q):vec4(0,0,0,1);\n"});
        for (const char *field : {"Facing", "Alignment"}) {
            bool facing = String(field) == "Facing";
            String attr = String("Particles.Sprite") + field;
            String pin = String("MeshOrientationRelativeSprite") + field + "Vector";
            if (operation->call("get_input", pin, Variant()).get_type() == Variant::NIL)
                pin = String(field) + "Direction";
            code += cat({"if(",input(String("Set")+field,true,"bool"),"){vec3 v=",
                input(pin, facing ? Array::make(0,0,1) : Array::make(0,1,0), "vec3"),
                ";vec3 t=2.0*cross(q.xyz,v);v+=q.w*t+cross(q.xyz,t);\n"});
            if (!facing) code += "p.alignment=v;\n";
            if (attribute_rows.has(attr))
                code += "p.attributes[" + Dictionary(attribute_rows[attr])["slot"].stringify() + "]=vec4(v,0.0);\n";
            code += "}\n";
        }
        return code + "}";
    }
    if (name == "GridLocation") {
        String space = mode("CoordinateSpace", "Local");
        return cat({"{\nvec3 dv=", input("GridDimension", Array::make(4, 4, 1), "vec3"), ";\n"
                    "int nx=max(1,int(round(dv.x))); int ny=max(1,int(round(dv.y))); int nz=max(1,int(round(dv.z)));\n"
                    "int tot=max(1,nx*ny*nz); int gi=int(p.spawn_execution.x)%tot;\n"
                    "int gx=gi%nx; int gy=(gi/nx)%ny; int gz=gi/(nx*ny);\n"
                    "vec3 sp=", input("GridSpacing", Array::make(25, 25, 25), "vec3"), ";\n"
                    "vec3 lp=vec3((float(gx)-0.5*float(nx-1))*sp.x,(float(gy)-0.5*float(ny-1))*sp.y,(float(gz)-0.5*float(nz-1))*sp.z)+",
                    input("GridOffset", Array::make(0, 0, 0), "vec3"), ";\n"
                    "p.position+=", gpu_xform("lp", space, true), ";\n}"});
    }

    if (nbauthored::custom(name))
        return "/* authored custom op fallback */\n";
    return unsupported("module");
}
} // namespace godot::nbgpu
