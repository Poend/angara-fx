#include "authored_operation.h"
#include "gpu_program.h"
#include "fluid_source_attributes.h"
#include "effect_compiler.h"
namespace godot::nbgpu {
using nbcompiler::named;
using nbcompiler::reference;
String Builder::module() {
    if (nbcompiler::equal(operation->get("operation_kind"), String("assignment")))
        return assignment();
    String name = operation->get("module_name");
    if (reader_modules.has(operation->get("stable_id"))) {
        Dictionary reader = reader_modules[operation->get("stable_id")], column;
        column["source"] = reader["source"];
        column["attribute"] = reader["attribute"];
        column["has_attribute"] = reader["has_attribute"];
        if (reader.has("fixed_index")) column["fixed_index"] = reader["fixed_index"];
        if (reader_columns.is_empty())
            helpers.append("void nb_read_vector(int col,int index,out bool valid,out vec3 value){\n"
                "  ivec3 h=floatBitsToInt(params.data[NB_READER_BASE+col].xyz);\n"
                "  valid=index>=h.z && index-h.z<h.y; value=vec3(0.0);\n"
                "  if(valid) value=params.data[NB_READER_BASE+h.x+(index-h.z)].xyz;\n}");
        int slot = reader_columns.find(column);
        if (slot < 0) { slot = reader_columns.size(); reader_columns.append(column); }
        Dictionary pins = reader["pins"];
        Array keys = pins.keys();
        String code = String(reader["code"]).replace("NB_COLUMN",integer(slot));
        for (int i = 0; i < keys.size(); ++i) {
            String key = keys[i];
            code = code.replace("NB_INPUT_" + key + " ", "(" + input(key,Variant(),pins[key]) + ") ");
        }
        return code;
    }
    if (name == nbfluid::source_module) {
        Variant channel = operation->call("get_input", "WritetoDataChannel(Experimental)", false, 0);
        if (channel.get_type() != Variant::BOOL || bool(channel))
            return unsupported("fluid source data channel publication");
        String code;
        // Snapshot the inputs before writing any attributes so links to the old map remain valid.
        for (const auto &field : nbfluid::source_fields) {
            if (!attribute_rows.has(field.name))
                return unsupported(String("missing fluid attribute ") + field.name);
            if (!field.pin) continue;
            if (Variant(operation->call("get_input", field.pin, Variant(), 0)).get_type() == Variant::NIL)
                return unsupported(String("missing fluid source input ") + field.pin);
            String value = input(field.pin, Variant(), field.type);
            if (String(field.pin) == "Velocity")
                value = "(" + value + ")*" + input("VelocityScale", 1.0);
            code += cat({field.type, " fluid_", field.pin, "=", value, ";\n"});
        }
        for (const auto &field : nbfluid::source_fields) {
            String slot = Dictionary(attribute_rows[field.name])["slot"].stringify();
            String target = "p.attributes[" + slot + "]";
            if (!field.pin) {
                String radius = Dictionary(attribute_rows["Particles.fluids_source_radius"])["slot"].stringify();
                code += target + "=p.attributes[" + radius + "];\n";
            } else {
                String mask = String(field.type) == "float" ? ".x" : (String(field.type) == "vec3" ? ".xyz" : "");
                code += target + mask + "=fluid_" + field.pin + ";\n";
            }
        }
        return code;
    }
    if (name == "V2/InitializeParticle")
        return initialize();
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
    if (name == "GravityForce")
        return cat({"p.force+=nb_transform(", input("Gravity", Array::make(0, 0, -980), "vec3"), ",",
                    space("CoordinateSpace", "World"), ",false,p,spawning)*p.mass;"});
    if (named(name, {"V2/CurlNoiseForce@1.0", "V2/CurlNoiseForce@1.1", "V2/CurlNoiseForce@1.2"}))
        return curl();
    if (name == "VortexForce" || name == "VortexForce@1.1")
        return vortex();
    if (name == "LineAttractionForce" || name == "LineAttractionForce@1.0")
        return line_force();
    if (name == "CameraOffset")
        return cat({"p.camera_offset=", input("CameraOffsetAmount", 0.0), ";"});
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
            if (flag("ScaleRGB", true))
                code += cat({"sc_col.rgb*=", input("ScaleRGB", Array::make(1, 1, 1), "vec3", 1), ";\n"});
            if (flag("ScaleA", true))
                code += cat({"sc_col.a*=", input("ScaleAlpha", 1.0), ";\n"});
        }
        return code + "p.color=sc_col;\n}";
    }
    if (name == "ScaleSpriteSize") {
        String sm = mode("ScaleSpriteSizeMode", "UniformCurve");
        String init_sz = input("InitialSpriteSize", reference("Particles.Initial.SpriteSize"), "vec2");
        if (sm == "Uniform" || sm == "NewEnumerator0")
            return cat({"p.size_factor*=vec2(", input("UniformScaleFactor", 1.0), "); p.size=", init_sz, "*p.size_factor;"});
        if (sm == "NonUniform" || sm == "Non-Uniform" || sm == "NewEnumerator1")
            return cat({"p.size_factor*=", input("ScaleFactor", Array::make(1, 1), "vec2"), "; p.size=", init_sz, "*p.size_factor;"});
        if (sm == "NonUniformCurve" || sm == "Non-UniformCurve" || sm == "NewEnumerator3") {
            String fnx = curve(source_curve(cat({operation->get("stable_id"), "/NonUniformCurveX/0"}),
                                            operation->call("get_input", "NonUniformCurveX", Dictionary())));
            String fny = curve(source_curve(cat({operation->get("stable_id"), "/NonUniformCurveY/0"}),
                                            operation->call("get_input", "NonUniformCurveY", Dictionary())));
            String idx = input("NonUniformCurveIndex", reference("Particles.NormalizedAge"));
            return cat({"p.size_factor*=vec2(", fnx, "(", idx, "),", fny, "(", idx, "))*",
                        input("NonUniformCurveScale", Array::make(1, 1), "vec2"), "; p.size=", init_sz, "*p.size_factor;"});
        }
        String fn =
            curve(source_curve(cat({operation->get("stable_id"), "/UniformCurveSpriteScale/0"}),
                               operation->call("get_input", "UniformCurveSpriteScale", Dictionary())));
        return cat(
            {"p.size_factor*=", fn, "(", input("UniformCurveIndex", reference("Particles.NormalizedAge")),
             ")*", input("UniformCurveScale", 1.0),
             "; p.size=", init_sz, "*p.size_factor;"});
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
    if (named(name, {"V3/InitialMeshOrientation@1.0", "V3/InitialMeshOrientation", "V3/UpdateMeshOrientation",
                     "V3/UpdateMeshOrientation@1.0"}))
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
        String code = cat({"float solver_dt=", input("DeltaTime", reference("Engine.DeltaTime")),
                           "; vec3 position=", input("Position", reference("Particles.Position"), "vec3"),
                           "; vec3 velocity=", input("Velocity", reference("Particles.Velocity"), "vec3"),
                           "; vec3 force=", input("Force", reference("Transient.PhysicsForce"), "vec3"),
                           "; float inverse_mass=1.0/max(", input("Mass", reference("Particles.Mass")),
                           ",0.000001);\n"});
        if (flag("WritetoPresolveProperties", true))
            code += "p.presolve_position=position; p.presolve_velocity=velocity; p.presolve_force=force;\n";
        code += "p.previous_velocity=velocity; vec3 accel=force*inverse_mass;\n";
        if (flag("LimitAcceleration", false))
            code += cat({"float max_acc=", input("MaxAcceleration", 0.0),
                         "; if(max_acc>0.0 && dot(accel,accel)>max_acc*max_acc) accel=normalize(accel)*max_acc;\n"});
        code += "vec3 forced=velocity+accel*solver_dt; "
                "float d=max(p.ignore_mass?p.drag:p.drag*inverse_mass,0.0); "
                "p.velocity=(forced-p.advection)/(1.0+d*solver_dt)+p.advection;\n";
        if (flag("ClampVelocity", false))
            code += cat({"float max_vel=", input("MaxVelocity", 0.0),
                         "; if(max_vel>0.0 && dot(p.velocity,p.velocity)>max_vel*max_vel) p.velocity=normalize(p.velocity)*max_vel;\n"});
        if (flag("ManuallyEnableRotationalSolver", false))
            code += cat({"vec3 ang_v=", input("AngularVelocity", Array::make(0, 0, 180), "vec3"),
                         "; float rdrag=max(p.rotational_drag,0.0); ang_v/=(1.0+rdrag*solver_dt);"
                         " float aspd=length(ang_v); if(aspd>1e-5){ float ar=radians(aspd*solver_dt);"
                         " vec3 ax=ang_v/aspd; float hs=sin(ar*0.5); vec4 dq=vec4(ax*hs,cos(ar*0.5));"
                         " vec4 q=p.mesh_orientation; p.mesh_orientation=normalize(vec4("
                         " dq.w*q.x+dq.x*q.w+dq.y*q.z-dq.z*q.y,"
                         " dq.w*q.y-dq.x*q.z+dq.y*q.w+dq.z*q.x,"
                         " dq.w*q.z+dq.x*q.y-dq.y*q.x+dq.z*q.w,"
                         " dq.w*q.w-dq.x*q.x-dq.y*q.y-dq.z*q.z)); p.rotation+=ar; } p.rotational_drag=0.0;\n"});
        return code + "p.position=position+p.velocity*solver_dt; p.force=vec3(0); p.drag=0.0;";
    }
    if (name == "V2/SubUVAnimation@1.0" || name == "V2/SubUVAnimation@1.1" || name == "V2/SubUVAnimation") {
        String sub_mode = mode("SubUVAnimationMode", "Linear");
        if (sub_mode == "Random") {
            return cat({"float r=fract(p.material_random+float(p.unique_id)*0.61803398875); p.subimage=mix(",
                        input("StartFrame", 0.0), ",", input("EndFrame", 63.0), ",r);"});
        }
        if (sub_mode == "InfiniteLoop") {
            return cat({"float s0=", input("StartFrame", 0.0), "; float s1=", input("EndFrame", 63.0),
                        "; float span=max(s1-s0,1.0); p.subimage=s0+mod(max(p.age*",
                        input("FramesPerSecond", 24.0), ",0.0),span);"});
        }
        return cat({"float phase=", input("SubUVLookupIndex", reference("Particles.NormalizedAge")), "*",
                    input("SubUVLoopCount", 1.0), "; phase=phase-trunc(phase); p.subimage=mix(",
                    input("StartFrame", 0.0), ",", input("EndFrame", 63.0), ",phase);"});
    }
    if (named(name, {"InheritVelocity", "InheritVelocity@1.0", "InheritVelocity@1.1"})) {
        return cat({"p.velocity+=", input("OwnerVelocity", Array::make(0, 0, 0), "vec3"), "*",
                    input("InheritVelocity", 1.0), ";"});
    }
    if (name == "ApplyInitialForces" || name == "ApplyInitialForces@1.0") {
        return cat({"float aif_dt=", input("DeltaTime", reference("Engine.DeltaTime")),
                    "; p.velocity+=(p.force/max(p.mass,0.000001))*aif_dt; p.force=vec3(0.0);"});
    }
    if (named(name, {"Collision", "Collision@1.0", "Collision@1.1", "Collision@2.0"})) {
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
    if (name == "SampleTexture") {
        Ref<Texture2D> tex = nbauthored::texture(operation, user_parameters);
        if (tex.is_null() || !attribute_rows.has(nbauthored::sampled_color))
            return unsupported("missing Texture2D or sampled-color output in " + stage_name);
        int binding = 3 + vector_fields.size();
        String uniform = "nb_tex_" + integer(binding);
        Dictionary field;
        field["name"] = uniform;
        field["binding"] = binding;
        field["resource"] = tex;
        field["tiling"] = Vector3i(0,0,0);
        vector_fields.append(field);
        helpers.append("layout(set=0,binding=" + integer(binding) + ") uniform sampler2D " + uniform + ";");
        return cat({"p.attributes[", Dictionary(attribute_rows[nbauthored::sampled_color])["slot"].stringify(),
                    "]=textureLod(", uniform, ",", input("UV", Array::make(0.5,0.5), "vec2"), ",0.0);"});
    }
    if (name == "V2/GridLocation" || name == "GridLocation") {
        return cat({"{ vec3 nb_gdim=", input("Dimensions", Array::make(100, 100, 100), "vec3"),
                    "; vec3 nb_guvw=vec3(nb_random(p),nb_random(p),nb_random(p));"
                    " p.position+=(nb_guvw-0.5)*nb_gdim; }"});
    }
    if (nbauthored::custom(name)) {
        nbauthored::Scale scale;
        if (!nbauthored::parse_scale(operation, scale))
            return unsupported(stage_name + " authored operation " + name);
        return "p." + scale.field + "*=" + number(scale.factor) + ";";
    }
    if (name.contains("GetOwnerSpeed")) return unsupported(stage_name + " owner velocity");
    if (name.ends_with("VortexVelocity")) {
        String amt_pin = operation->call("get_input", "VortexVelocityAmount", Variant()).get_type() != Variant::NIL
                             ? "VortexVelocityAmount"
                             : "VortexForceAmount";
        return cat({"{\nvec3 vo=", input("VortexOrigin", reference("Engine.Emitter.SimulationPosition"), "vec3"),
                    "; vec3 va=normalize(", input("VortexAxis", Array::make(0, 0, 1), "vec3"),
                    "+vec3(0,0,1e-6)); vec3 vd=p.position-vo; float vl=length(vd);"
                    " vec3 dir=vl>1e-5?vd/vl:vec3(1,0,0);"
                    " p.velocity+=(cross(va,dir)*", input(amt_pin, 200.0),
                    "-dir*", input("OriginPullAmount", 0.0), ")*dt;\n}"});
    }
    if (name == "DynamicMaterialParameters@1.0" || name == "DynamicMaterialParameters@1.1" ||
        name == "DynamicMaterialParameters@1.2") {
        String code;
        for (int index = 0; index < 4; ++index) {
            if (!flag("WriteParameterIndex" + integer(index), index == 0))
                continue;
            String suffix = index == 0 ? String() : integer(index);
            if (index == 1 && name.ends_with("@1.0"))
                code += "p.dynamic_value1=p.dynamic_value;\n";
            for (int c = 0; c < 4; ++c)
                if (flag(cat({"Param", integer(c), "WriteEnabled", suffix}), true))
                    code += cat({"p.dynamic_value", suffix, "[", integer(c), "]=",
                                 input(cat({"Index", integer(index), "Param", integer(c + 1)}), 0.0), ";\n"});
        }
        return code;
    }
    auto gpu_xform = [&](const String &expr, const String &space, bool scale) -> String {
        int sid = (space == "World") ? 2 : (space == "Local") ? 1 : 0;
        return cat({"nb_transform(", expr, ",", integer(sid), ",", scale ? "true" : "false", ",p,spawning)"});
    };
    if (name == "PointAttractionForce") {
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
    if (name == "ScaleVelocity") {
        return cat({"p.velocity*=", input("VelocityScale", Array::make(1, 1, 1), "vec3"), "*",
                    input("ScaleFactor", 1.0), ";"});
    }
    if (name == "AccelerationForce") {
        String acc = input("Acceleration", Array::make(0, 0, 0), "vec3");
        return cat({"p.force+=(", acc, ")*max(p.mass,0.0001);"});
    }
    if (name == "SpringForce") {
        String tgt = input("SpringTarget", Array::make(0, 0, 0), "vec3");
        String k = input("SpringStrength", 10.0);
        String damp = input("SpringDamping", 1.0);
        return cat({"p.force+=(", tgt, "-p.position)*(", k, ")-p.velocity*(", damp, ");"});
    }
    if (name == "Location/RotateAroundPoint" || name == "RotateAroundPoint") {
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
        String seed_save, seed_restore;
        if (flag("OverrideSeed", false)) {
            bool fixed = flag("FixedRandomSeed", false);
            seed_save = cat({"uint _nb_prev_seed=p.seed; p.seed=uint(", input("RandomSeed", 0, "int"),
                             ")*2654435761u^0x9e3779b9u",
                             fixed ? String(";\n") : String("^(uint(p.id)*0x45d9f3bu);\n")});
            seed_restore = "p.seed=_nb_prev_seed;\n";
        }
        return cat({"{\n", seed_save, "float h=", input("CylinderHeight", 200.0), "; float rad=max(",
                    input("CylinderRadius", 100.0), ",0.0);\n"
                    "float ang=nb_range(p,0.0,6.28318530718);\n"
                    "float r=", surf ? String("rad") : String("rad*sqrt(nb_range(p,0.0,1.0))"), ";\n"
                    "float z=(nb_range(p,0.0,1.0)-0.5)*h;\n"
                    "vec3 lp=vec3(cos(ang)*r,sin(ang)*r,z)+", input("CylinderOffset", Array::make(0, 0, 0), "vec3"), ";\n",
                    mask, "p.position+=", gpu_xform("lp", space, true), ";\n", seed_restore, "}"});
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
    if (name == "StaticMeshLocation" || name == "SkeletalMeshLocation") {
        // Mesh/skeleton surface positions & normals are sampled on spawn host and uploaded into particle spawn state;
        // apply Offset and CoordinateSpace transform on GPU so the entire emitter stays on gpu_compute.
        String space = mode("CoordinateSpace", "Local");
        String off = input("Offset", Array::make(0, 0, 0), "vec3");
        return cat({"{\nvec3 _mo=", off, "; if(dot(_mo,_mo)>1e-8) p.position+=", gpu_xform("_mo", space, true), ";\n}"});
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

    return unsupported("module");
}
} // namespace godot::nbgpu
