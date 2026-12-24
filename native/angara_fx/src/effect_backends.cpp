#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <chrono>
#include <unordered_set>
#include "effect_controller.h"
#include "effect_revision.h"
#include "player_runtime_state.h"
#include "particle_context.h"
#include "runtime_control.h"
#include "system_debug_boxes.h"
#include "gpu_backend.h"
#include "texture_residency.h"
#include "gpu_particle_reader.h"
#include "gpu_buffers.h"
#include "module_execution.h"
#include "data_interfaces.h"
#include "world_clock.h"
#include "value_evaluator.h"
#include "vm_datasets.h"
#include "vm_skeletal.h"
#include "renderer_geometry.h"
#include "particle_step.h"
#include "collision_world.h"
#include <godot_cpp/classes/random_number_generator.hpp>
#include <algorithm>
#include <vector>
namespace godot {
namespace {
Dictionary collect_fluid_scene_lights(Node3D *player, const Dictionary &plan) {
    Dictionary out;
    if (!player || !player->is_inside_tree())
        return out;
    Viewport *vp = player->get_viewport();
    if (!vp)
        return out;
    Ref<World3D> world = player->get_world_3d();
    Viewport *scan_root = vp;
    while (scan_root->get_parent()) {
        Viewport *pv = scan_root->get_parent()->get_viewport();
        if (!pv || pv->get_world_3d() != world)
            break;
        scan_root = pv;
    }

    AABB domain_box;
    Ref<Resource> src_res = plan.get("source", Ref<Resource>());
    if (src_res.is_valid() && src_res->has_meta("gas_domain"))
        domain_box = src_res->get_meta("gas_domain");
    Transform3D box_world = player->get_global_transform() * Transform3D(Basis(), domain_box.get_center());
    Transform3D world_to_box = box_world.affine_inverse();
    Vector3 box_center_world = box_world.origin;

    Vector3 ambient_rgb;
    Ref<Resource> env;
    if (Camera3D *cam = vp->get_camera_3d())
        env = cam->get("environment");
    if (env.is_null() && world.is_valid())
        env = world->get("environment");
    if (env.is_valid()) {
        int asrc = int(env->get("ambient_light_source"));
        float ae = float(double(env->get("ambient_light_energy")));
        if (asrc == 2) { // AMBIENT_SOURCE_COLOR
            Color c = Color(env->get("ambient_light_color")).srgb_to_linear();
            ambient_rgb = Vector3(c.r, c.g, c.b) * (ae * 0.28f);
        } else if (asrc == 0 && int(env->get("background_mode")) == 1) { // BG + BG_COLOR
            Color c = Color(env->get("background_color")).srgb_to_linear();
            ambient_rgb = Vector3(c.r, c.g, c.b) * (ae * 0.28f);
        }
    }
    out["ambient"] = ambient_rgb;

    struct CandLight {
        int priority;
        float dist2;
        Dictionary data;
    };
    std::vector<CandLight> cands;
    std::vector<Node *> stack;
    stack.push_back(scan_root);
    while (!stack.empty()) {
        Node *cur = stack.back();
        stack.pop_back();
        const bool is_dir = cur->is_class("DirectionalLight3D");
        const bool is_spot = !is_dir && cur->is_class("SpotLight3D");
        const bool is_omni = !is_dir && !is_spot && cur->is_class("OmniLight3D");
        if (is_dir || is_spot || is_omni) {
            auto *l3 = Object::cast_to<Node3D>(cur);
            float energy = l3 ? float(double(l3->get("light_energy"))) : 0.0f;
            if (l3 && l3->is_visible_in_tree() && l3->get_world_3d() == world && energy > 0.0f) {
                Color col = Color(l3->get("light_color")).srgb_to_linear();
                if (l3->has_meta("intensity_multiplier"))
                    energy *= float(double(l3->get_meta("intensity_multiplier")));
                Vector3 lcol = Vector3(col.r, col.g, col.b) * (energy * 0.25f);
                Transform3D lg = l3->get_global_transform();
                Vector3 fwd_local = world_to_box.basis.xform(-lg.basis.get_column(2)).normalized();
                Dictionary ld;
                ld["col"] = lcol;
                ld["dir"] = fwd_local;
                if (is_dir) {
                    ld["type"] = 0;
                    ld["pos"] = Vector3();
                    ld["range"] = 0.0;
                    // The material lighting cache follows the light's shadow switch.
                    // Keep the legacy density path's default for older baked carriers.
                    const bool incident = Dictionary(plan.get("grid_stages", Dictionary())).get("incident_cache", false);
                    // The cache converts phase-weighted energy back to irradiance.
                    // Physical directional sources supply lux directly.
                    if (incident && bool(ProjectSettings::get_singleton()->get_setting(
                            "rendering/lights_and_shadows/use_physical_light_units", false))) {
                        const double lux = l3->get("light_intensity_lux");
                        ld["col"] = lcol * float(std::isfinite(lux) && lux > 0.0 ? lux / 3.141592653589793 : 0.0);
                    }
                    // UE's directional light defaults to casting volumetric shadows
                    // independently of its surface shadow map.
                    ld["vol_shadow"] = bool(l3->get_meta("volumetric_shadow", true));
                    cands.push_back({0, 0.0f, ld});
                } else if (is_spot) {
                    float range_m = float(double(l3->get("spot_range")));
                    float half_ang = Math::deg_to_rad(float(double(l3->get("spot_angle"))));
                    ld["type"] = 1;
                    ld["pos"] = world_to_box.xform(lg.origin);
                    ld["range"] = range_m;
                    ld["cos_outer"] = Math::cos(half_ang);
                    ld["decay"] = float(double(l3->get("spot_attenuation")));
                    ld["angle_atten"] = float(double(l3->get("spot_angle_attenuation")));
                    ld["vol_shadow"] = bool(l3->get_meta("volumetric_shadow", false));
                    Ref<Texture2D> proj = l3->get("light_projector");
                    if (proj.is_valid()) {
                        ld["half_tan"] = Math::tan(half_ang);
                        ld["projector"] = proj;
                        ld["proj_right"] = world_to_box.basis.xform(lg.basis.get_column(0)).normalized();
                        ld["proj_up"] = world_to_box.basis.xform(lg.basis.get_column(1)).normalized();
                    } else {
                        ld["half_tan"] = -1.0;
                    }
                    cands.push_back({1, lg.origin.distance_squared_to(box_center_world), ld});
                } else {
                    ld["type"] = 2;
                    ld["pos"] = world_to_box.xform(lg.origin);
                    ld["range"] = float(double(l3->get("omni_range")));
                    ld["decay"] = float(double(l3->get("omni_attenuation")));
                    ld["vol_shadow"] = bool(l3->get_meta("volumetric_shadow", false));
                    ld["half_tan"] = -1.0;
                    cands.push_back({2, lg.origin.distance_squared_to(box_center_world), ld});
                }
            }
        }
        int cc = cur->get_child_count();
        for (int i = 0; i < cc; ++i)
            stack.push_back(cur->get_child(i));
    }
    std::stable_sort(cands.begin(), cands.end(), [](const CandLight &a, const CandLight &b) {
        if (a.priority != b.priority) return a.priority < b.priority;
        return a.dist2 < b.dist2;
    });
    Array larr;
    int keep = std::min<int>(cands.size(), 4);
    for (int i = 0; i < keep; ++i)
        larr.append(cands[i].data);
    out["lights"] = larr;
    return out;
}

double lod_distance_cm(Node *player) {
    if (player && bool(player->get("_shared_master_role")))
        return 0.;
    // FNiagaraWorldManager::GetLODDistance uses cached player views. The
    // commandlet world has no players. Its SceneCapture camera still supplies
    // CameraProperties, but must not scale simulation spawn rates or bursts.
    if (player && bool(player->get("_authoring_preview")) && player->has_meta("_nb_execution_profile")) {
        Dictionary selected = player->get_meta("_nb_execution_profile");
        if (selected.get("verified", Variant()) == Variant(true))
            return 0.;
    }
    auto *owner = Object::cast_to<Node3D>(player);
    auto *camera = NBNativeRendererGeometry::render_camera(owner);
    return camera ? owner->get_global_position().distance_to(camera->get_global_position()) * 100. : 0.;
}
PackedFloat32Array camera_properties_packed(Node *player) {
    auto *owner = Object::cast_to<Node3D>(player);
    auto *camera = NBNativeRendererGeometry::render_camera(owner);
    auto *viewport = camera ? camera->get_viewport() : nullptr;
    Engine *eng = Engine::get_singleton();
    const uint64_t cur_frame = eng ? eng->get_process_frames() : 0;
    const uint64_t vp_id = viewport ? viewport->get_instance_id() : 0;
    const uint64_t cam_id = camera ? camera->get_instance_id() : 0;
    static thread_local uint64_t s_cam_frame = UINT64_MAX;
    static thread_local uint64_t s_cam_vp = 0;
    static thread_local uint64_t s_cam_id = 0;
    static thread_local Transform3D s_cam_xf;
    static thread_local PackedFloat32Array s_cam_out;
    Transform3D ct = camera ? camera->get_global_transform() : Transform3D();
    if (cur_frame != 0 && cur_frame == s_cam_frame && vp_id == s_cam_vp && cam_id == s_cam_id &&
        ct == s_cam_xf && s_cam_out.size() == 15) {
        return s_cam_out;
    }
    PackedFloat32Array out;
    out.resize(15);
    float *p = out.ptrw();
    std::fill_n(p, 15, 0.0f);
    // Default UE camera: at origin facing +X, up +Z, right +Y, 512x512, near 10cm
    p[3] = 1.0f;
    p[8] = 1.0f;
    p[10] = 1.0f;
    p[12] = 512.0f;
    p[13] = 512.0f;
    p[14] = 10.0f;
    if (camera) {
        Vector3 pos = NBNativeValues::godot_to_unreal(ct.origin);
        Vector3 fwd_g = (-ct.basis.get_column(2)).normalized();
        Vector3 up_g = ct.basis.get_column(1).normalized();
        Vector3 right_g = ct.basis.get_column(0).normalized();
        Vector3 fwd(-fwd_g.z, fwd_g.x, fwd_g.y);
        Vector3 up(-up_g.z, up_g.x, up_g.y);
        Vector3 right(-right_g.z, right_g.x, right_g.y);
        p[0] = float(pos.x); p[1] = float(pos.y); p[2] = float(pos.z);
        p[3] = float(fwd.x); p[4] = float(fwd.y); p[5] = float(fwd.z);
        p[6] = float(up.x); p[7] = float(up.y); p[8] = float(up.z);
        p[9] = float(right.x); p[10] = float(right.y); p[11] = float(right.z);
        Rect2 rect = viewport->get_visible_rect();
        p[12] = float(rect.size.x > 0 ? rect.size.x : 512.0f);
        p[13] = float(rect.size.y > 0 ? rect.size.y : 512.0f);
        p[14] = float(camera->get_near() * 100.0);
    }
    s_cam_frame = cur_frame;
    s_cam_vp = vp_id;
    s_cam_id = cam_id;
    s_cam_xf = ct;
    s_cam_out = out;
    return out;
}
String emitter_name(const Dictionary &emitter) {
    Dictionary plan = emitter["plan"];
    Ref<Resource> source = plan["source"];
    return source->get("display_name");
}
String native_name(const Ref<Resource> &source) {
    Dictionary lineage = source->get("source_lineage");
    return lineage.get("native_unique_name", source->get("display_name"));
}
const char *LIFECYCLE_FIELDS[] = {"Age",
                                  "LoopedAge",
                                  "NormalizedLoopAge",
                                  "LoopCount",
                                  "CurrentLoopDelay",
                                  "CurrentLoopDuration",
                                  "ExecutionState",
                                  "ExecutionStateSource"};
struct StepCache {
    Node *player = nullptr;
    double delta = 0.;
    bool has_owner = false;
    NBNativeVMParameters::OwnerValues owner_values;
    bool has_clock = false;
    Dictionary world_clock;
    bool has_lod = false;
    double lod_cm = 0.;
    bool has_ctx_frame = false;
    Dictionary ctx_frame;
    bool has_system_packed = false;
    Dictionary system_packed;
    Array system_floats, system_ints;
    std::shared_ptr<NBRawPodColumns> system_raw, prev_system_raw;
    Ref<NBNativeVMDataset> system_layout;
    Ref<NBNativeVMSystem> system_ref;
    bool has_shared_base = false;
    double shared_base_time = 0.;
    double shared_base_delta = 0.;
    Dictionary shared_base;
    Dictionary cur_user_lower;
    Dictionary prev_shared_base;
    Dictionary prev_user_lower;
    Dictionary prev_sys_packed;
    Array prev_sys_floats, prev_sys_ints;
    Ref<NBNativeVMDataset> prev_sys_layout;
    NBPlayerFastFrame player_fast_frame;
    NBPlayerFastWords cur_pw;
    Dictionary cached_inst_params;
    bool has_player_fast_frame = false;
    Transform3D cached_source_end;
    Transform3D cached_source_start;
    bool has_cached_sources = false;
    Ref<NBNativeVMReaders> cached_readers;
    bool has_cached_readers = false;
    int64_t cached_tick = -1;
    double cached_fast_time = -1.0;
    double cached_fast_delta = -1.0;
    std::vector<String> shared_base_emitter_keys;
    bool stock_checked = false;
    bool stock_host = false;
    bool stock_vm_frame = false;
    bool stock_emitter_ctx = false;
    bool stock_ctx_frame = false;
    bool stock_view = false;
    bool stock_run_vm = false;
};
thread_local StepCache *active_step_cache = nullptr;
void ensure_stock_flags(StepCache &c, Node *player) {
    if (c.stock_checked)
        return;
    c.stock_checked = true;
    Ref<Script> script = player->get_script();
    c.stock_host = script.is_valid() && script->get_path() == "res://addons/angara_fx/runtime/effect_player.gd";
    if (c.stock_host) {
        c.stock_vm_frame = true;
        c.stock_emitter_ctx = true;
        c.stock_ctx_frame = true;
        c.stock_view = true;
        c.stock_run_vm = true;
    } else {
        c.stock_vm_frame = NBNativeParticleView::stock_player_method(player, "_native_vm_frame");
        c.stock_emitter_ctx = NBNativeParticleView::stock_player_method(player, "_emitter_context");
        c.stock_ctx_frame = NBNativeParticleView::stock_player_method(player, "_context_frame");
        c.stock_view = NBNativeParticleView::stock_player_method(player, "_renderer_particle_view");
        c.stock_run_vm = NBNativeParticleView::stock_player_method(player, "_run_native_vm");
    }
}
Dictionary get_world_clock(Node *player) {
    if (active_step_cache && active_step_cache->player == player) {
        if (!active_step_cache->has_clock) {
            active_step_cache->world_clock = NBNativeWorldClock::values(player);
            active_step_cache->has_clock = true;
        }
        return active_step_cache->world_clock;
    }
    return NBNativeWorldClock::values(player);
}
double get_lod_distance_cm(Node *player) {
    if (active_step_cache && active_step_cache->player == player) {
        if (!active_step_cache->has_lod) {
            active_step_cache->lod_cm = lod_distance_cm(player);
            active_step_cache->has_lod = true;
        }
        return active_step_cache->lod_cm;
    }
    return lod_distance_cm(player);
}
const NBNativeVMParameters::OwnerValues *get_owner_values(Node *player, const Transform3D &owner,
                                                          const Transform3D &previous_owner, double delta,
                                                          NBNativeVMParameters::OwnerValues &scratch) {
    if (active_step_cache && active_step_cache->player == player) {
        if (active_step_cache->has_owner && active_step_cache->owner_values.delta == delta &&
            active_step_cache->owner_values.owner == owner &&
            active_step_cache->owner_values.previous_owner == previous_owner)
            return &active_step_cache->owner_values;
        active_step_cache->owner_values = NBNativeVMParameters::owner_frame(owner, previous_owner, delta);
        active_step_cache->has_owner = true;
        return &active_step_cache->owner_values;
    }
    scratch = NBNativeVMParameters::owner_frame(owner, previous_owner, delta);
    return &scratch;
}
Dictionary get_context_frame_dict(Node *player) {
    if (active_step_cache && active_step_cache->player == player) {
        if (!active_step_cache->has_ctx_frame) {
            Dictionary f;
            f["system"] = player->get("_system_state");
            f["parameters"] = player->get("_instance_parameters");
            f["tick"] = player->get("_tick");
            f["batch"] = player->get("_context_batch_active");
            f["epoch"] = player->get("_context_epoch");
            f["simulation_time"] = player->get("simulation_time");
            f["source_transform"] = player->get("_step_source_end");
            f["spawning"] = false;
            f["spawn_execution"] = false;
            active_step_cache->ctx_frame = f;
            active_step_cache->has_ctx_frame = true;
        }
        return active_step_cache->ctx_frame;
    }
    Dictionary f;
    f["system"] = player->get("_system_state");
    f["parameters"] = player->get("_instance_parameters");
    f["tick"] = player->get("_tick");
    f["batch"] = player->get("_context_batch_active");
    f["epoch"] = player->get("_context_epoch");
    f["simulation_time"] = player->get("simulation_time");
    f["source_transform"] = player->get("_step_source_end");
    f["spawning"] = false;
    f["spawn_execution"] = false;
    return f;
}
} // namespace
NBNativeEffectController::StepCacheScope::StepCacheScope(Node *player, double delta) : previous(active_step_cache) {
    auto *cache = new StepCache();
    cache->player = player;
    cache->delta = delta;
    active_step_cache = cache;
}
NBNativeEffectController::StepCacheScope::~StepCacheScope() {
    auto *cache = active_step_cache;
    if (cache && cache->player) {
        if (cache->has_shared_base)
            NBPlayerStateStore::get(cache->player).prev_shared_base = cache->shared_base;
        if (cache->cur_pw.valid) {
            if (auto *rev = NBNativeEffectRevision::current_revision) {
                rev->prev_player_pw = cache->cur_pw;
                rev->has_prev_player_pw = true;
            }
        }
    }
    active_step_cache = static_cast<StepCache *>(previous);
    delete cache;
}
Dictionary NBNativeEffectController::frame(Node *player, Dictionary emitter, double delta, double time) {
    bool use_direct_ctx = false;
    if (active_step_cache && active_step_cache->player == player) {
        ensure_stock_flags(*active_step_cache, player);
        use_direct_ctx = active_step_cache->stock_emitter_ctx && active_step_cache->stock_ctx_frame;
    } else {
        use_direct_ctx = NBNativeParticleView::stock_player_method(player, "_emitter_context") &&
                         NBNativeParticleView::stock_player_method(player, "_context_frame");
    }
    Dictionary plan = emitter["plan"];
    Ref<Resource> source = plan["source"];
    auto get_random_seed = [&]() -> Variant {
        if (emitter.has("source_profile_seed"))
            return emitter["source_profile_seed"];
        Dictionary rng = plan.get("source_rng", Dictionary());
        if (rng.get("seed_mode", "") == Variant("transient_deterministic") && rng.has("seed"))
            return rng["seed"];
        if (auto *revision = NBNativeEffectRevision::current_revision) {
            uint64_t sid = source->get_instance_id();
            auto found = revision->saved_random_seeds.find(sid);
            if (found != revision->saved_random_seeds.end())
                return found->second;
            int64_t seed = int64_t(NBNativeValues::input_value(source->get("settings"), "RandomSeed", 0));
            revision->saved_random_seeds[sid] = seed;
            return seed;
        }
        return int64_t(NBNativeValues::input_value(source->get("settings"), "RandomSeed", 0));
    };
    if (use_direct_ctx && active_step_cache && active_step_cache->player == player &&
        active_step_cache->has_system_packed && active_step_cache->system_layout.is_valid() && plan.has("lifecycle") &&
        bool(emitter.get("_vars_from_system_only", false))) {
        NBNativeVMParameters::OwnerValues scratch;
        const Transform3D source_end = player->get("_step_source_end");
        const auto *owner_vals = get_owner_values(player, source_end,
                                                  player->get("_step_source_start"), delta, scratch);
        if (!active_step_cache->has_shared_base || active_step_cache->shared_base_time != time ||
            active_step_cache->shared_base_delta != delta) {
            Dictionary ctx_frame = get_context_frame_dict(player);
            Dictionary base;
            base["source_transform"] = source_end;
            base["Engine.DeltaTime"] = delta;
            base["System.Age"] = time;
            base["Engine.System.Age"] = time;
            base["Engine.System.TickCount"] = ctx_frame.get("tick", 0);
            base.merge(NBNativeLifecycle::context(ctx_frame.get("system", Dictionary()), "System"), true);
            Dictionary inst_params = ctx_frame.get("parameters", Dictionary());
            base.merge(inst_params, false);
            {
                Dictionary user_lower;
                Array pkeys = inst_params.keys();
                for (int i = 0; i < pkeys.size(); ++i) {
                    String pk = pkeys[i];
                    if (pk.begins_with("User."))
                        user_lower[pk.to_lower()] = inst_params[pk];
                }
                base["_nb_user_lower"] = user_lower;
            }
            if (active_step_cache->system_raw != nullptr && active_step_cache->system_packed.is_empty() &&
                active_step_cache->system_ref.is_valid()) {
                active_step_cache->system_packed = active_step_cache->system_ref->get_packed_state();
                active_step_cache->system_floats = active_step_cache->system_packed.get("float32", Array());
                active_step_cache->system_ints = active_step_cache->system_packed.get("int32", Array());
            }
            base["_nb_system_packed"] = active_step_cache->system_packed;
            base["_nb_system_layout"] = active_step_cache->system_layout;
            base.merge(get_world_clock(player), false);
            base["Engine.QualityLevel"] = player->get("source_quality_level");
            base["Engine.WorldDeltaTime"] = delta;
            base["Engine.Owner.ExecutionState"] = player->get("_owner_execution_state");
            base["Engine.Owner.LODDistance"] = get_lod_distance_cm(player);
            base["@nb_camera_properties"] = camera_properties_packed(player);
            const Variant skeleton = player->get("skeleton_override");
            if (skeleton.get_type() == Variant::OBJECT && skeleton.get_validated_object())
                base["@nb_skeleton_frame"] = nbvm::skeleton_frame(skeleton);
            NBNativeVMParameters::apply_owner_frame(base, *owner_vals, 0);
            active_step_cache->shared_base_emitter_keys.clear();
            Array base_keys = base.keys();
            for (int i = 0; i < base_keys.size(); ++i) {
                String k = base_keys[i];
                if (k.begins_with("Emitter."))
                    active_step_cache->shared_base_emitter_keys.push_back(k);
            }
            active_step_cache->shared_base = base;
            active_step_cache->shared_base_time = time;
            active_step_cache->shared_base_delta = delta;
            active_step_cache->has_shared_base = true;
        }
        Dictionary values;
        values["_nb_shared_base"] = active_step_cache->shared_base;
        double duration = plan["duration"];
        bool local_space = plan["local_space"];
        values["rng"] = emitter["rng"];
        values["cache"] = emitter.get("variable_cache", Dictionary());
        values["local_space"] = local_space;
        if (emitter.has("source_instance_seed"))
            values["Engine.Emitter.InstanceSeed"] = emitter["source_instance_seed"];
        values["Engine.Emitter.SimulationPosition"] =
            local_space ? Vector3() : NBNativeValues::godot_to_unreal(source_end.origin);
        values["Engine.Emitter.TotalSpawnedParticles"] = int64_t(emitter["emitted"]);
        values["Emitter.LoopedAge"] = double(emitter.get("source_looped_age", std::fmod(time, duration)));
        values["Emitter.NormalizedLoopAge"] = double(values["Emitter.LoopedAge"]) / duration;
        Dictionary lifecycle = emitter["lifecycle"];
        if (!emitter.has("_frame_lc_triples")) {
            String prefix = String(source->get("display_name")) + ".";
            Array lc_triples;
            for (const char *lf : LIFECYCLE_FIELDS) {
                lc_triples.append(String(lf));
                lc_triples.append(String("Emitter.") + lf);
                lc_triples.append(prefix + lf);
            }
            emitter["_frame_lc_triples"] = lc_triples;
            emitter["_frame_seed_key"] = prefix + "RandomSeed";
            Array aliases = emitter.get("system_variable_aliases", Array());
            Array alias_pairs;
            for (int i = 0; i < aliases.size(); i += 2) {
                String ek = aliases[i + 1];
                if (ek.begins_with("Emitter.")) {
                    alias_pairs.append(ek);
                    alias_pairs.append(prefix + ek.trim_prefix("Emitter."));
                }
            }
            emitter["_frame_alias_pairs"] = alias_pairs;
            emitter["_frame_prefix"] = prefix;
        }
        Array lc_triples = emitter["_frame_lc_triples"];
        for (int i = 0; i < lc_triples.size(); i += 3) {
            const Variant &fk = lc_triples[i];
            if (lifecycle.has(fk)) {
                const Variant v = lifecycle[fk];
                values[lc_triples[i + 1]] = v;
                values[lc_triples[i + 2]] = v;
            }
        }
        Array aliases = emitter.get("system_variable_aliases", Array());
        if (!aliases.is_empty()) {
            PackedInt32Array alias_slots;
            if (emitter.has("_sys_alias_slots")) {
                alias_slots = emitter["_sys_alias_slots"];
            }
            if (alias_slots.size() != aliases.size() / 2) {
                alias_slots.resize(aliases.size() / 2);
                int32_t *sp = alias_slots.ptrw();
                for (int i = 0; i < aliases.size(); i += 2)
                    sp[i / 2] = active_step_cache->system_layout->find_slot(String(aliases[i]));
                emitter["_sys_alias_slots"] = alias_slots;
            }
            const int32_t *sp = alias_slots.ptr();
            for (int i = 0; i < aliases.size(); i += 2) {
                const Variant &em_key = aliases[i + 1];
                if (!values.has(em_key)) {
                    Variant sv;
                    bool ok = active_step_cache->system_raw
                                  ? active_step_cache->system_layout->read_flat_by_slot_raw(
                                        *active_step_cache->system_raw, sp[i / 2], sv)
                                  : active_step_cache->system_layout->read_flat_by_slot(
                                        active_step_cache->system_floats, active_step_cache->system_ints, sp[i / 2], sv);
                    if (ok)
                        values[em_key] = sv;
                }
            }
        }
        const double age_val = double(emitter.get("source_particle_age", 0.));
        values["Emitter.Age"] = age_val;
        values[lc_triples[2]] = age_val; // <prefix>Age
        const Variant seed_val = get_random_seed();
        values["Emitter.RandomSeed"] = seed_val;
        values[emitter["_frame_seed_key"]] = seed_val;
        Array alias_pairs = emitter["_frame_alias_pairs"];
        for (int i = 0; i < alias_pairs.size(); i += 2)
            values[alias_pairs[i + 1]] = values[alias_pairs[i]];
        if (!active_step_cache->shared_base_emitter_keys.empty()) {
            String prefix = emitter["_frame_prefix"];
            for (const String &ek : active_step_cache->shared_base_emitter_keys)
                values[prefix + ek.trim_prefix("Emitter.")] =
                    values.has(ek) ? values[ek] : active_step_cache->shared_base[ek];
        }
        return values;
    }
    Dictionary values = use_direct_ctx
                            ? NBNativeParticleContext::for_emitter(emitter, delta, time, get_context_frame_dict(player))
                            : Dictionary(player->call("_emitter_context", emitter, delta, time));
    values.merge(get_world_clock(player), false);
    values["Engine.QualityLevel"] = player->get("source_quality_level");
    values["Engine.WorldDeltaTime"] = delta;
    values["Engine.Owner.ExecutionState"] = player->get("_owner_execution_state");
    values["Emitter.Age"] = double(emitter.get("source_particle_age", 0.));
    values["Engine.Owner.LODDistance"] = get_lod_distance_cm(player);
    values["@nb_camera_properties"] = camera_properties_packed(player);
    const Variant skeleton = player->get("skeleton_override");
    if (skeleton.get_type() == Variant::OBJECT && skeleton.get_validated_object())
        values["@nb_skeleton_frame"] = nbvm::skeleton_frame(skeleton);
    values["Emitter.RandomSeed"] = get_random_seed();
    Array keys = values.keys();
    String prefix = String(source->get("display_name")) + ".";
    for (int n = 0; n < keys.size(); ++n) {
        String key = keys[n];
        if (key.begins_with("Emitter."))
            values[prefix + key.trim_prefix("Emitter.")] = values[key];
    }
    NBNativeVMParameters::OwnerValues scratch;
    const auto *owner_vals = get_owner_values(player, player->get("_step_source_end"),
                                              player->get("_step_source_start"), delta, scratch);
    NBNativeVMParameters::apply_owner_frame(values, *owner_vals, emitter["emitted"]);
    return values;
}
namespace {
Dictionary build_system_values(Node *player, const Ref<Resource> &effect, const String &stage, double delta,
                               const Array &emitters) {
    auto *rev = NBNativeEffectRevision::current_revision;
    const bool is_update = (stage == "SystemUpdate");
    const Transform3D step_end = player->get("_step_source_end");
    const Transform3D step_start = player->get("_step_source_start");
    auto &pstate = NBPlayerStateStore::get(player);
    Array &cached_src_keys = pstate.sys_src_keys;
    PackedInt32Array &cached_src_map = pstate.sys_src_map;
    if (is_update && rev && !cached_src_map.is_empty() && cached_src_keys.size() == cached_src_map.size() * 3) {
        const int64_t up_hash = rev->has_inst_params_clean ? rev->inst_params_clean_hash
                                                           : Dictionary(player->get("user_parameters")).hash();
        const uint8_t slot = rev->sys_values_ping_pong & 1u;
        rev->sys_values_ping_pong = uint8_t(slot ^ 1u);
        if (rev->cached_sys_values_ready[slot] && rev->cached_sys_values_user_hash[slot] == up_hash) {
            Dictionary &values = rev->cached_sys_values[slot];
            float eng_t = 0.f, real_t = 0.f;
            NBNativeWorldClock::read_times(player, eng_t, real_t);
            static const String k_eng_time("Engine.Time"), k_real_time("Engine.RealTime"),
                k_wdt("Engine.WorldDeltaTime"), k_tick("Engine.System.TickCount"),
                k_lod("Engine.Owner.LODDistance"), k_cam("@nb_camera_properties"),
                k_dt("Engine.DeltaTime"), k_owner_exec("Engine.Owner.ExecutionState");
            values[k_eng_time] = double(eng_t);
            values[k_real_time] = double(real_t);
            values[k_wdt] = delta;
            values[k_tick] = player->get("_tick");
            values[k_owner_exec] = player->get("_owner_execution_state");
            values[k_lod] = get_lod_distance_cm(player);
            values[k_cam] = camera_properties_packed(player);
            values[k_dt] = player->get("_lifecycle_delta");
            const int32_t *mp = cached_src_map.ptr();
            const int64_t n_src = cached_src_map.size();
            const int64_t em_size = emitters.size();
            for (int64_t n = 0; n < n_src; ++n) {
                int64_t count = 0;
                const int32_t eidx = mp[n];
                if (eidx >= 0 && eidx < em_size) {
                    if (size_t(eidx) < rev->cached_emitter_lc_words.size() &&
                        rev->cached_emitter_lc_words[size_t(eidx)].hot_particle_count_valid) {
                        count = rev->cached_emitter_lc_words[size_t(eidx)].hot_particle_count;
                    } else {
                        count = NBNativeParticleView::particle_count(emitters[eidx]);
                    }
                }
                values[cached_src_keys[n * 3 + 1]] = count;
            }
            if (!(rev->cached_sys_values_owner_cur[slot] == step_end &&
                  rev->cached_sys_values_owner_prev[slot] == step_start &&
                  rev->cached_sys_values_owner_delta[slot] == delta)) {
                NBNativeVMParameters::OwnerValues scratch;
                const auto *owner_vals = get_owner_values(player, step_end, step_start, delta, scratch);
                NBNativeVMParameters::apply_owner_frame(values, *owner_vals, 0);
                rev->cached_sys_values_owner_cur[slot] = step_end;
                rev->cached_sys_values_owner_prev[slot] = step_start;
                rev->cached_sys_values_owner_delta[slot] = delta;
            }
            return values;
        }
        // Build fresh into slot for subsequent frames.
        Dictionary inst = player->get("_instance_parameters");
        Dictionary values = inst.is_empty() ? Dictionary() : inst.duplicate();
        values.merge(get_world_clock(player), false);
        values["Engine.QualityLevel"] = player->get("source_quality_level");
        values["Engine.WorldDeltaTime"] = delta;
        values["Engine.System.TickCount"] = player->get("_tick");
        values["Engine.Owner.ExecutionState"] = player->get("_owner_execution_state");
        values["Engine.Owner.LODDistance"] = get_lod_distance_cm(player);
        values["@nb_camera_properties"] = camera_properties_packed(player);
        values["Engine.Owner.LODDistanceFraction"] = player->get("source_lod_distance_fraction");
        values["Engine.System.RandomSeed"] = player->get("_native_system_seed");
        const Variant spawn_count_scale = player->get("source_spawn_count_scale");
        const int32_t *mp = cached_src_map.ptr();
        const int64_t n_src = cached_src_map.size();
        const int64_t em_size = emitters.size();
        for (int64_t n = 0; n < n_src; ++n) {
            int64_t count = 0;
            const int32_t eidx = mp[n];
            if (eidx >= 0 && eidx < em_size) {
                Dictionary emitter = emitters[eidx];
                count = NBNativeParticleView::particle_count(emitter);
                if (emitter.has("source_instance_seed"))
                    values[cached_src_keys[n * 3 + 0]] = emitter["source_instance_seed"];
            }
            values[cached_src_keys[n * 3 + 1]] = count;
            values[cached_src_keys[n * 3 + 2]] = spawn_count_scale;
        }
        NBNativeVMParameters::OwnerValues scratch;
        const auto *owner_vals = get_owner_values(player, step_end, step_start, delta, scratch);
        NBNativeVMParameters::apply_owner_frame(values, *owner_vals, 0);
        values["Engine.DeltaTime"] = player->get("_lifecycle_delta");
        rev->cached_sys_values[slot] = values;
        rev->cached_sys_values_ready[slot] = true;
        rev->cached_sys_values_user_hash[slot] = up_hash;
        rev->cached_sys_values_owner_cur[slot] = step_end;
        rev->cached_sys_values_owner_prev[slot] = step_start;
        rev->cached_sys_values_owner_delta[slot] = delta;
        return values;
    }
    Dictionary inst = player->get("_instance_parameters");
    Dictionary values = inst.is_empty() ? Dictionary() : inst.duplicate();
    values.merge(get_world_clock(player), false);
    values["Engine.QualityLevel"] = player->get("source_quality_level");
    values["Engine.WorldDeltaTime"] = delta;
    values["Engine.System.TickCount"] = player->get("_tick");
    values["Engine.Owner.ExecutionState"] = player->get("_owner_execution_state");
    values["Engine.Owner.LODDistance"] = get_lod_distance_cm(player);
    values["@nb_camera_properties"] = camera_properties_packed(player);
    values["Engine.Owner.LODDistanceFraction"] = player->get("source_lod_distance_fraction");
    values["Engine.System.RandomSeed"] = player->get("_native_system_seed");
    Array sources = effect->get("emitters");
    const Variant spawn_count_scale = player->get("source_spawn_count_scale");
    if (cached_src_keys.size() != sources.size() * 3 || cached_src_map.size() != sources.size()) {
        cached_src_keys.clear();
        cached_src_keys.resize(sources.size() * 3);
        cached_src_map.resize(sources.size());
        int32_t *mp = cached_src_map.ptrw();
        Dictionary active_idx;
        for (int i = 0; i < emitters.size(); ++i) {
            Dictionary em = emitters[i], plan = em["plan"];
            Variant src = plan["source"];
            if (active_idx.has(src))
                active_idx[src] = -1;
            else
                active_idx[src] = i;
        }
        for (int n = 0; n < sources.size(); ++n) {
            Ref<Resource> source = sources[n];
            String prefix = "Engine." + native_name(source) + ".";
            cached_src_keys[n * 3 + 0] = prefix + "InstanceSeed";
            cached_src_keys[n * 3 + 1] = prefix + "NumParticles";
            cached_src_keys[n * 3 + 2] = prefix + "SpawnCountScale";
            mp[n] = int32_t(int64_t(active_idx.get(source, -1)));
        }
    }
    const int32_t *mp = cached_src_map.ptr();
    const int64_t em_size = emitters.size();
    for (int n = 0; n < sources.size(); ++n) {
        int64_t count = 0;
        const int32_t eidx = mp[n];
        if (eidx >= 0 && eidx < em_size) {
            Dictionary emitter = emitters[eidx];
            count = NBNativeParticleView::particle_count(emitter);
            if (emitter.has("source_instance_seed"))
                values[cached_src_keys[n * 3 + 0]] = emitter["source_instance_seed"];
        }
        values[cached_src_keys[n * 3 + 1]] = count;
        values[cached_src_keys[n * 3 + 2]] = spawn_count_scale;
    }
    NBNativeVMParameters::OwnerValues scratch;
    const auto *owner_vals = get_owner_values(player, player->get("_step_source_end"),
                                              player->get("_step_source_start"), delta, scratch);
    NBNativeVMParameters::apply_owner_frame(values, *owner_vals, 0);
    values["Engine.DeltaTime"] = stage == "SystemSpawn" ? Variant(0.) : player->get("_lifecycle_delta");
    return values;
}

void finish_system_state(Node *player, const Ref<NBNativeVMSystem> &system, const String &stage,
                         const Array &emitters) {
    // FNiagaraSystemSimulation reads stateful emitter execution with
    // GetSafe(..., Disabled). A missing column must not leave the initial
    // Active state in place or incoming events can create phantom particles.
    static constexpr int64_t disabled = 4;
    static constexpr int execution_state_field = 6;
    if (stage == "SystemUpdate")
        draw_system_boxes(player, system->interface_value("@debug_boxes"));
    Ref<NBNativeVMDataset> sys_layout = system->get_update_layout();
    const std::shared_ptr<NBRawPodColumns> sys_raw = system->get_raw_state();
    const bool direct_raw = sys_raw != nullptr && sys_layout.is_valid();
    Dictionary packed_sys = direct_raw ? Dictionary() : system->get_packed_state();
    const bool direct_packed = !direct_raw && !packed_sys.is_empty() && sys_layout.is_valid();
    const Array sys_floats = direct_packed ? Array(packed_sys.get("float32", Array())) : Array();
    const Array sys_ints = direct_packed ? Array(packed_sys.get("int32", Array())) : Array();
    Dictionary state = player->get("_system_state");
    if (active_step_cache && active_step_cache->player == player) {
        active_step_cache->system_packed = packed_sys;
        active_step_cache->system_floats = sys_floats;
        active_step_cache->system_ints = sys_ints;
        active_step_cache->system_raw = sys_raw;
        active_step_cache->prev_system_raw = system->get_prev_raw_state();
        active_step_cache->system_layout = sys_layout;
        active_step_cache->system_ref = system;
        active_step_cache->has_system_packed = (direct_raw || direct_packed);
        active_step_cache->has_shared_base = false;
    }
    static const String SYS_LC_KEYS[8] = {
        "System.Age", "System.LoopedAge", "System.NormalizedLoopAge", "System.LoopCount",
        "System.CurrentLoopDelay", "System.CurrentLoopDuration", "System.ExecutionState",
        "System.ExecutionStateSource"
    };
    static const String LC_FIELD_STRS[8] = {
        "Age", "LoopedAge", "NormalizedLoopAge", "LoopCount",
        "CurrentLoopDelay", "CurrentLoopDuration", "ExecutionState",
        "ExecutionStateSource"
    };
    Dictionary lazy_flat;
    auto get_flat = [&]() -> const Dictionary & {
        if (lazy_flat.is_empty())
            lazy_flat = system->flat_values_cached();
        return lazy_flat;
    };
    auto read_sys_slot = [&](int32_t slot, Variant &out) -> bool {
        if (slot < 0)
            return false;
        if (direct_raw)
            return sys_layout->read_flat_by_slot_raw(*sys_raw, slot, out);
        return sys_layout->read_flat_by_slot(sys_floats, sys_ints, slot, out);
    };
    auto *rev_lc = NBNativeEffectRevision::current_revision;
    if (direct_raw || direct_packed) {
        PackedInt32Array &sys_slots = NBPlayerStateStore::get(player).sys_lc_slots;
        if (sys_slots.size() != 8) {
            sys_slots.resize(8);
            int32_t *sp = sys_slots.ptrw();
            for (int i = 0; i < 8; ++i)
                sp[i] = sys_layout->find_slot(SYS_LC_KEYS[i]);
        }
        const int32_t *sp = sys_slots.ptr();
        if (rev_lc && direct_raw) {
            const bool first_sys = !rev_lc->cached_sys_lc_valid;
            for (int i = 0; i < 8; ++i) {
                if (sp[i] < 0)
                    continue;
                uint32_t raw_w = 0;
                const bool is_int_lc = (i == 3 || i == 6 || i == 7);
                if (sys_layout->read_flat_word_raw(*sys_raw, sp[i], 0, is_int_lc, raw_w)) {
                    const bool changed = first_sys || !rev_lc->cached_sys_lc_has[i] || rev_lc->cached_sys_lc_words[i] != raw_w;
                    rev_lc->cached_sys_lc_words[i] = raw_w;
                    rev_lc->cached_sys_lc_has[i] = true;
                    if (changed) {
                        if (is_int_lc) {
                            state[LC_FIELD_STRS[i]] = int64_t(int32_t(raw_w));
                        } else {
                            float f = 0.0f;
                            std::memcpy(&f, &raw_w, sizeof(float));
                            state[LC_FIELD_STRS[i]] = double(f);
                        }
                    }
                } else {
                    Variant sv;
                    if (read_sys_slot(sp[i], sv))
                        state[LC_FIELD_STRS[i]] = sv;
                }
            }
            rev_lc->cached_sys_lc_valid = true;
        } else {
            for (int i = 0; i < 8; ++i) {
                Variant sv;
                if (read_sys_slot(sp[i], sv))
                    state[LC_FIELD_STRS[i]] = sv;
            }
        }
    } else {
        const Dictionary &flat = get_flat();
        for (int i = 0; i < 8; ++i) {
            if (flat.has(SYS_LC_KEYS[i]))
                state[LC_FIELD_STRS[i]] = flat[SYS_LC_KEYS[i]];
        }
    }
    Array cached_var_names;
    if (rev_lc && direct_raw && int(rev_lc->cached_emitter_lc_words.size()) != emitters.size())
        rev_lc->cached_emitter_lc_words.assign(size_t(emitters.size()), {});
    for (int n = 0; n < emitters.size(); ++n) {
        if (rev_lc && direct_raw) {
            auto &prev_lc = rev_lc->cached_emitter_lc_words[size_t(n)];
            if (prev_lc.slots_ready && prev_lc.vars_sys_only_latched) {
                Dictionary emitter;
                Dictionary lifecycle;
                auto ensure_lc_dict = [&]() {
                    if (emitter.is_empty()) {
                        emitter = emitters[n];
                        lifecycle = emitter["lifecycle"];
                    }
                };
                for (int i = 0; i < 8; ++i) {
                    const int32_t s = prev_lc.slots[i];
                    if (s < 0)
                        continue;
                    uint32_t raw_w = 0;
                    const bool is_int_lc = (i == 3 || i == 6 || i == 7);
                    if (sys_layout->read_flat_word_raw(*sys_raw, s, 0, is_int_lc, raw_w)) {
                        const bool changed = !prev_lc.valid || !prev_lc.has_word[i] || prev_lc.words[i] != raw_w;
                        prev_lc.words[i] = raw_w;
                        prev_lc.has_word[i] = true;
                        if (changed) {
                            ensure_lc_dict();
                            if (is_int_lc) {
                                lifecycle[LC_FIELD_STRS[i]] = int64_t(int32_t(raw_w));
                            } else {
                                float f = 0.0f;
                                std::memcpy(&f, &raw_w, sizeof(float));
                                const double dv = double(f);
                                lifecycle[LC_FIELD_STRS[i]] = dv;
                                if (i == 0)
                                    emitter["source_emitter_age"] = dv;
                                else if (i == 1)
                                    emitter["source_looped_age"] = dv;
                            }
                        }
                    } else {
                        Variant sv;
                        if (read_sys_slot(s, sv)) {
                            ensure_lc_dict();
                            lifecycle[LC_FIELD_STRS[i]] = sv;
                            if (i == 0)
                                emitter["source_emitter_age"] = sv;
                            else if (i == 1)
                                emitter["source_looped_age"] = sv;
                        }
                    }
                }
                prev_lc.valid = true;
                continue;
            }
        }
        Dictionary emitter = emitters[n];
        Dictionary plan = emitter["plan"], lifecycle = emitter["lifecycle"], variables = emitter["variables"];
        const bool was_empty = variables.is_empty();
        if (!emitter.has("_sys_lc_pairs")) {
            Ref<Resource> source = plan["source"];
            String prefix = native_name(source) + ".";
            Array pairs;
            for (int i = 0; i < 8; ++i) {
                pairs.append(prefix + LC_FIELD_STRS[i]);
                pairs.append(LC_FIELD_STRS[i]);
            }
            emitter["_sys_lc_pairs"] = pairs;
            emitter["_sys_prefix"] = prefix;
        }
        Array sys_lc = emitter["_sys_lc_pairs"];
        if (direct_raw || direct_packed) {
            PackedInt32Array em_slots;
            if (emitter.has("_sys_lc_slots"))
                em_slots = emitter["_sys_lc_slots"];
            if (em_slots.size() != 8) {
                em_slots.resize(8);
                int32_t *sp = em_slots.ptrw();
                for (int i = 0; i < 8; ++i)
                    sp[i] = sys_layout->find_slot(String(sys_lc[i * 2]));
                emitter["_sys_lc_slots"] = em_slots;
            }
            const int32_t *sp = em_slots.ptr();
            if (sp[execution_state_field] < 0)
                lifecycle[LC_FIELD_STRS[execution_state_field]] = disabled;
            if (rev_lc && direct_raw) {
                auto &prev_lc = rev_lc->cached_emitter_lc_words[size_t(n)];
                if (sp[execution_state_field] < 0) {
                    prev_lc.words[execution_state_field] = uint32_t(disabled);
                    prev_lc.has_word[execution_state_field] = true;
                }
                for (int i = 0; i < 8; ++i)
                    prev_lc.slots[i] = sp[i];
                prev_lc.slots_ready = true;
                for (int i = 0; i < 8; ++i) {
                    if (sp[i] < 0)
                        continue;
                    uint32_t raw_w = 0;
                    const bool is_int_lc = (i == 3 || i == 6 || i == 7);
                    if (sys_layout->read_flat_word_raw(*sys_raw, sp[i], 0, is_int_lc, raw_w)) {
                        const bool changed = !prev_lc.valid || !prev_lc.has_word[i] || prev_lc.words[i] != raw_w;
                        prev_lc.words[i] = raw_w;
                        prev_lc.has_word[i] = true;
                        if (!changed)
                            continue;
                        if (is_int_lc) {
                            lifecycle[LC_FIELD_STRS[i]] = int64_t(int32_t(raw_w));
                        } else {
                            float f = 0.0f;
                            std::memcpy(&f, &raw_w, sizeof(float));
                            lifecycle[LC_FIELD_STRS[i]] = double(f);
                        }
                    } else {
                        Variant sv;
                        if (read_sys_slot(sp[i], sv))
                            lifecycle[LC_FIELD_STRS[i]] = sv;
                    }
                }
                prev_lc.valid = true;
            } else {
                for (int i = 0; i < 8; ++i) {
                    Variant sv;
                    if (read_sys_slot(sp[i], sv))
                        lifecycle[LC_FIELD_STRS[i]] = sv;
                }
            }
        } else {
            const Dictionary &flat = get_flat();
            if (!flat.has(sys_lc[2 * execution_state_field]))
                lifecycle[LC_FIELD_STRS[execution_state_field]] = disabled;
            for (int i = 0; i < sys_lc.size(); i += 2) {
                if (flat.has(sys_lc[i]))
                    lifecycle[sys_lc[i + 1]] = flat[sys_lc[i]];
            }
        }
        emitter["source_emitter_age"] = lifecycle["Age"];
        emitter["source_looped_age"] = lifecycle["LoopedAge"];
        if (!emitter.has("system_variable_aliases")) {
            String prefix = emitter["_sys_prefix"];
            if (cached_var_names.is_empty())
                cached_var_names = system->variable_names();
            Array aliases;
            for (int i = 0; i < cached_var_names.size(); ++i) {
                String key = cached_var_names[i];
                if (key.begins_with(prefix)) {
                    aliases.append(key);
                    aliases.append("Emitter." + key.trim_prefix(prefix));
                }
            }
            emitter["system_variable_aliases"] = aliases;
        }
        if (was_empty || bool(emitter.get("_vars_from_system_only", false))) {
            emitter["_system_ref"] = system;
            if (emitter.has("_system_flat"))
                emitter.erase("_system_flat");
            emitter["_vars_from_system_only"] = true;
            if (rev_lc && direct_raw)
                rev_lc->cached_emitter_lc_words[size_t(n)].vars_sys_only_latched = true;
        } else {
            const Dictionary &flat = get_flat();
            variables.merge(flat, true);
            Array aliases = emitter["system_variable_aliases"];
            for (int i = 0; i < aliases.size(); i += 2)
                variables[aliases[i + 1]] = flat[aliases[i]];
            if (was_empty)
                emitter["_vars_from_system_only"] = true;
        }
    }
}
} // namespace

void NBNativeEffectController::seed_step_cache_system(Node *player) {
    if (!active_step_cache || active_step_cache->player != player)
        return;
    Ref<NBNativeVMSystem> system = player->get("_native_system");
    if (system.is_null())
        return;
    Ref<NBNativeVMDataset> sys_layout = system->get_update_layout();
    const std::shared_ptr<NBRawPodColumns> sys_raw = system->get_raw_state();
    const bool direct_raw = sys_raw != nullptr && sys_layout.is_valid();
    Dictionary packed_sys = direct_raw ? Dictionary() : system->get_packed_state();
    const bool direct_packed = !direct_raw && !packed_sys.is_empty() && sys_layout.is_valid();
    active_step_cache->system_packed = packed_sys;
    active_step_cache->system_floats = direct_packed ? Array(packed_sys.get("float32", Array())) : Array();
    active_step_cache->system_ints = direct_packed ? Array(packed_sys.get("int32", Array())) : Array();
    active_step_cache->system_raw = sys_raw;
    active_step_cache->prev_system_raw = system->get_prev_raw_state();
    active_step_cache->system_layout = sys_layout;
    active_step_cache->system_ref = system;
    active_step_cache->has_system_packed = (direct_raw || direct_packed);
    active_step_cache->has_shared_base = false;
}

bool NBNativeEffectController::prepare_system_update_pod(Node *player, double delta, NBSystemPodStep &out_step) {
    out_step.active = false;
    Ref<NBNativeVMSystem> system = player->get("_native_system");
    Ref<Resource> effect = player->get("effect");
    if (system.is_null() || effect.is_null() || !system->is_update_pod_safe() || bool(player->get("_uses_collision")))
        return false;
    Array emitters = player->get("_emitters");
    Dictionary values = build_system_values(player, effect, "SystemUpdate", delta, emitters);
    String err;
    if (!system->prepare_update_pod(out_step.job, values, err))
        return false;
    out_step.player = player;
    out_step.system = system;
    out_step.parameters = std::move(values);
    out_step.emitters = std::move(emitters);
    out_step.active = true;
    return true;
}

bool NBNativeEffectController::commit_system_update_pod(NBSystemPodStep &step) {
    if (!step.active || !step.player || step.system.is_null())
        return false;
    TypedArray<String> errors;
    if (!step.system->commit_update_pod(step.job, step.parameters, errors)) {
        step.player->set("_lifecycle_failed", true);
        Array diagnostics = step.player->get("diagnostics");
        for (int n = 0; n < errors.size(); ++n) {
            Dictionary d;
            d["severity"] = "error";
            d["message"] = "Native system playback: " + String(errors[n]);
            diagnostics.append(d);
        }
        return false;
    }
    finish_system_state(step.player, step.system, "SystemUpdate", step.emitters);
    return true;
}

bool NBNativeEffectController::run_system(Node *player, const String &stage, double delta) {
    Ref<NBNativeVMSystem> system = player->get("_native_system");
    Ref<Resource> effect = player->get("effect");
    if (system.is_null() || effect.is_null())
        return false;
    if (bool(player->get("_uses_collision"))) {
        Dictionary stages = system->get_stages(), current_stage = stages.get(stage, Dictionary());
        Ref<NBNativeVMExecutor> executor = current_stage.get("executor", Variant());
        if (executor.is_valid() && bool(executor->get_statistics().get("requires_collision", false))) {
            Ref<NBNativeCollisionWorld> world = player->get("_collision_world");
            if (world.is_null()) {
                player->call("_collision_failure", Array::make("Native collision world is unavailable."));
                return false;
            }
            if (!bool(world->get_statistics().get("frame_open", false))) {
                Array errors = world->begin_frame();
                if (!errors.is_empty()) {
                    player->call("_collision_failure", errors);
                    return false;
                }
            }
        }
    }
    Array emitters = player->get("_emitters");
    Dictionary values = build_system_values(player, effect, stage, delta, emitters);
    Dictionary execution;
    if (system->get_capture_execution()) {
        Dictionary parameters = NBNativeVMParticles::parameter_values(values);
        execution = system->run_for_step(stage, parameters, parameters, true);
    } else {
        execution = system->run_for_step(stage, values, values, false);
    }
    Array errors = execution["errors"];
    if (!errors.is_empty()) {
        player->set("_lifecycle_failed", true);
        Array diagnostics = player->get("diagnostics");
        for (int n = 0; n < errors.size(); ++n) {
            Dictionary d;
            d["severity"] = "error";
            d["message"] = "Native system playback: " + String(errors[n]);
            diagnostics.append(d);
        }
        return false;
    }
    finish_system_state(player, system, stage, emitters);
    return true;
}
void NBNativeEffectController::vm_failure(Node *player, Dictionary emitter, const Array &errors) {
    emitter["vm_failed"] = true;
    Array particles = emitter["particles"];
    NBNativeParticleView::clear_particles(emitter);
    String name = emitter_name(emitter);
    Object *readers = player->get("_particle_readers"), *events = player->get("_native_events");
    if (readers) {
        Dictionary current = readers->get("current");
        current.erase(name);
    }
    if (events) {
        Dictionary current = events->get("current");
        current.erase(name);
    }
    Array diagnostics = player->get("diagnostics");
    for (int n = 0; n < errors.size(); ++n) {
        Dictionary d;
        d["severity"] = "error";
        d["emitter"] = name;
        d["message"] = "Native CPU playback: " + String(errors[n]);
        diagnostics.append(d);
    }
}
bool NBNativeEffectController::publish_events(Node *player, Dictionary emitter, const Dictionary &published) {
    Ref<NBNativeVMEvents> events = player->get("_native_events");
    Array errors = events->publish(emitter_name(emitter), published);
    if (!errors.is_empty()) {
        player->call("_native_vm_failure", emitter, errors);
        return false;
    }
    return true;
}
Array NBNativeEffectController::handlers(const Dictionary &plan) {
    Dictionary source = plan.get("source_rng", Dictionary()), stages = source.get("vm_stages", Dictionary());
    Array names = stages.keys();
    std::vector<Dictionary> rows;
    for (int n = 0; n < names.size(); ++n) {
        Dictionary contract = stages[names[n]];
        if (contract.has("event_handler")) {
            Dictionary row;
            row["stage"] = names[n];
            row["settings"] = contract["event_handler"];
            rows.push_back(row);
        }
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Dictionary &a, const Dictionary &b) {
        return int64_t(Dictionary(a["settings"])["index"]) < int64_t(Dictionary(b["settings"])["index"]);
    });
    Array result;
    for (auto &row : rows)
        result.append(row);
    return result;
}
void NBNativeEffectController::run_vm(Node *player, Dictionary emitter, double delta, double time) {
    bool stock_host = false, stock_vm_frame = false, stock_view = false, stock_run_vm = false;
    if (active_step_cache && active_step_cache->player == player) {
        ensure_stock_flags(*active_step_cache, player);
        stock_host = active_step_cache->stock_host;
        stock_vm_frame = active_step_cache->stock_vm_frame;
        stock_view = active_step_cache->stock_view;
        stock_run_vm = active_step_cache->stock_run_vm;
    } else {
        Ref<Script> host_script = player->get_script();
        stock_host = host_script.is_valid() && host_script->get_path() == "res://addons/angara_fx/runtime/effect_player.gd";
        stock_vm_frame = stock_host || NBNativeParticleView::stock_player_method(player, "_native_vm_frame");
        stock_view = stock_host || NBNativeParticleView::stock_player_method(player, "_renderer_particle_view");
        stock_run_vm = stock_host || NBNativeParticleView::stock_player_method(player, "_run_native_vm");
    }
    if (bool(emitter.get("vm_births_only", false)) && !stock_host) {
        auto mat_errors = NBNativeParticleView::materialize(emitter);
        if (!mat_errors.is_empty()) {
            player->call("_native_vm_failure", emitter, mat_errors);
            return;
        }
    }
    Dictionary plan = emitter["plan"];
    if (bool(plan.get("vm_authored_update", false))) {
        Array existing_particles = emitter.get("particles", Array());
        Array batches = emitter.get("vm_spawn_batches", Array());
        if (!batches.is_empty()) {
            Dictionary spawn_state = emitter.duplicate(false);
            spawn_state["particles"] = Array();
            spawn_state["vm_buffer"] = Variant();
            spawn_state["vm_births_only"] = false;
            spawn_state["defer_particle_projection"] = false;
            Dictionary current = stock_vm_frame ? frame(player, emitter, delta, time)
                                                : Dictionary(player->call("_native_vm_frame", emitter, delta, time));
            Dictionary previous = emitter["vm_previous_parameters"];
            if (previous.is_empty())
                previous = current;
            Ref<NBNativeVMReaders> readers = player->get("_particle_readers");
            Ref<NBNativeVMEvents> events = player->get("_native_events");
            Dictionary executed = NBNativeVMParticleStep::run(spawn_state, current, previous, Array(), readers,
                                                              events, player->get("_tick"));
            Array errors = executed["errors"];
            if (!errors.is_empty()) {
                player->call("_native_vm_failure", emitter, errors);
                return;
            }
            Array born_particles = executed["particles"];
            for (int bi = 0; bi < born_particles.size(); ++bi)
                existing_particles.append(born_particles[bi]);
            emitter["vm_previous_parameters"] = executed["previous_parameters"];
            batches.clear();
        }
        emitter["particles"] = existing_particles;
        emitter["particle_projection_pending"] = false;
        emitter.erase("vm_births_only");
        player->call("_update_curated", emitter, delta);
        return;
    }
    Array event_handlers;
    auto *revision = NBNativeEffectRevision::current_revision;
    if (revision) {
        Ref<Resource> source = plan.get("source", Variant());
        uint64_t sid = source.is_valid() ? source->get_instance_id() : 0;
        auto found = revision->saved_vm_handlers.find(sid);
        if (found != revision->saved_vm_handlers.end())
            event_handlers = found->second;
        else {
            event_handlers = handlers(plan);
            if (sid != 0)
                revision->saved_vm_handlers.emplace(sid, event_handlers);
        }
    } else {
        event_handlers = handlers(plan);
    }
    Ref<NBNativeVMEvents> events = player->get("_native_events");
    for (int n = 0; n < event_handlers.size(); ++n) {
        Dictionary handler = event_handlers[n], settings = handler["settings"];
        // UE 5.9 counts births for both supported handler modes. The
        // EveryParticle pass runs again over the entire surviving buffer.
        Dictionary payload = events->read(emitter_name(emitter), settings);
        int64_t count = payload["count"], maximum = settings["max_events_per_frame"];
        if (maximum > 0)
            count = std::min(count, maximum);
        // FNiagaraEmitterInstanceImpl::CalculateEventSpawnCount gates new
        // births on Active, even when a source still publishes events. Drain
        // the input and keep updating live particles during inactivity.
        if (int64_t(Dictionary(emitter.get("lifecycle", Dictionary())).get("ExecutionState", 0)) != 0)
            continue;
        for (int64_t index = 0; index < count; ++index) {
            int64_t number = settings["spawn_number"], minimum = settings["min_spawn_number"];
            if (bool(settings["random_spawn_number"]) && minimum < number) {
                Ref<RandomNumberGenerator> rng = emitter["rng"];
                number = rng->randi_range(minimum, number);
            }
            if (number <= 0)
                continue;
            Dictionary event;
            event["count"] = number;
            event["interval"] = 0.;
            event["start_dt"] = delta * .5;
            event["group"] = 0;
            event["handler"] = handler["stage"];
            event["event_input"] = payload["data"];
            event["event_index"] = index;
            player->call("_spawn_events", emitter, Array::make(event), delta);
        }
    }
    // Fast path: skip duplicating full system context when an empty VM emitter has 0 particles & 0 births
    // and is either Inactive/Complete or stationary with previous parameters already recorded.
    if (stock_host && stock_vm_frame && event_handlers.is_empty() &&
        player->get("skeleton_override").get_type() == Variant::NIL &&
        !bool(plan.get("vm_authored_spawn", false)) &&
        Dictionary(emitter.get("native_vm", Dictionary())).has("ParticleSpawn") &&
        Array(emitter.get("vm_spawn_batches", Array())).is_empty()) {
        const int64_t lc_state = int64_t(Dictionary(emitter["lifecycle"]).get("ExecutionState", 0));
        const bool stationary_ready = emitter.has("vm_previous_parameters") &&
                                      player->get("_step_source_end") == player->get("_step_source_start");
        if (lc_state >= 1 || stationary_ready) {
            Ref<NBNativeParticleBuffer> vbuf = emitter.get("vm_buffer", Variant());
            int64_t existing_n = vbuf.is_valid() ? vbuf->get_count() : Array(emitter["particles"]).size();
            if (existing_n == 0 && Array(emitter["particles"]).is_empty()) {
                Ref<NBNativeVMReaders> readers = player->get("_particle_readers");
                if (readers.is_valid() && vbuf.is_valid()) {
                    Ref<NBNativeVMIDs> ids = emitter.get("vm_ids", Variant());
                    if (ids.is_valid()) {
                        ids->allocate(0, int(int64_t(player->get("_tick")) + 1));
                        readers->publish_buffer(emitter_name(emitter), vbuf, ids, 0);
                    }
                }
                return;
            }
        }
    }
    Dictionary current = stock_vm_frame ? frame(player, emitter, delta, time)
                                        : Dictionary(player->call("_native_vm_frame", emitter, delta, time));
    Dictionary previous = emitter["vm_previous_parameters"];
    if (previous.is_empty())
        previous = current;
    Ref<NBNativeVMReaders> readers = player->get("_particle_readers");
    emitter["defer_particle_projection"] = stock_view && stock_run_vm;
    if (stock_host)
        emitter["allow_vm_births_only"] = true;
    if (stock_vm_frame)
        emitter["frame_owned"] = true;
    Dictionary executed = NBNativeVMParticleStep::run(emitter, current, previous, event_handlers, readers,
                                                      events, player->get("_tick"));
    if (stock_host)
        emitter.erase("allow_vm_births_only");
    if (stock_vm_frame)
        emitter.erase("frame_owned");
    Array errors = executed["errors"];
    if (!errors.is_empty()) {
        player->call("_native_vm_failure", emitter, errors);
        return;
    }
    emitter["particles"] = executed["particles"];
    emitter["vm_buffer"] = executed["buffer"];
    emitter["particle_projection_pending"] = executed.get("particle_projection_pending", false);
    if (bool(executed.get("vm_births_only", false)))
        emitter["vm_births_only"] = true;
    else
        emitter.erase("vm_births_only");
    emitter["native_step_timings_usec"] = executed["timings_usec"];
    Array batches = emitter["vm_spawn_batches"];
    batches.clear();
    emitter["vm_previous_parameters"] = executed["previous_parameters"];
}
bool NBNativeEffectController::try_prepare_vm_pod(Node *player, Dictionary emitter, double delta, double time,
                                                  NBEmitterPodStep &out_step, int emitter_index) {
    bool stock_host = false, stock_vm_frame = false, stock_view = false, stock_run_vm = false;
    if (active_step_cache && active_step_cache->player == player) {
        ensure_stock_flags(*active_step_cache, player);
        stock_host = active_step_cache->stock_host;
        stock_vm_frame = active_step_cache->stock_vm_frame;
        stock_view = active_step_cache->stock_view;
        stock_run_vm = active_step_cache->stock_run_vm;
    } else {
        Ref<Script> host_script = player->get_script();
        stock_host = host_script.is_valid() && host_script->get_path() == "res://addons/angara_fx/runtime/effect_player.gd";
        stock_vm_frame = stock_host || NBNativeParticleView::stock_player_method(player, "_native_vm_frame");
        stock_view = stock_host || NBNativeParticleView::stock_player_method(player, "_renderer_particle_view");
        stock_run_vm = stock_host || NBNativeParticleView::stock_player_method(player, "_run_native_vm");
    }
    if (!stock_host || !stock_vm_frame || !stock_view || !stock_run_vm)
        return false;
    Dictionary check_plan = emitter.get("plan", Dictionary());
    if (bool(check_plan.get("vm_authored_spawn", false)) || bool(check_plan.get("vm_authored_update", false)) ||
        !Dictionary(emitter.get("native_vm", Dictionary())).has("ParticleSpawn"))
        return false;
    auto *revision = NBNativeEffectRevision::current_revision;
    NBNativeEffectRevision::CachedLCWords *lc_fast =
        (revision && emitter_index >= 0 && size_t(emitter_index) < revision->cached_emitter_lc_words.size())
            ? &revision->cached_emitter_lc_words[size_t(emitter_index)]
            : nullptr;
    if (lc_fast && lc_fast->hot_ready) {
        if (lc_fast->hot_profile_vm_step)
            return false;
    } else if (bool(emitter.get("_profile_vm_step", false))) {
        return false;
    }
    bool has_lifecycle = false;
    Dictionary plan;
    if (lc_fast && lc_fast->pod_meta_ready) {
        if (!lc_fast->event_handlers_empty)
            return false;
        has_lifecycle = lc_fast->has_lifecycle;
    } else {
        plan = emitter["plan"];
        has_lifecycle = plan.has("lifecycle");
        Array event_handlers;
        if (revision) {
            Ref<Resource> source = plan.get("source", Variant());
            uint64_t sid = source.is_valid() ? source->get_instance_id() : 0;
            auto found = revision->saved_vm_handlers.find(sid);
            if (found != revision->saved_vm_handlers.end())
                event_handlers = found->second;
            else {
                event_handlers = handlers(plan);
                if (sid != 0)
                    revision->saved_vm_handlers.emplace(sid, event_handlers);
            }
        } else {
            event_handlers = handlers(plan);
        }
        if (lc_fast) {
            lc_fast->has_lifecycle = has_lifecycle;
            lc_fast->event_handlers_empty = event_handlers.is_empty();
        }
        if (!event_handlers.is_empty())
            return false;
    }
    Ref<NBNativeVMReaders> readers;
    if (active_step_cache && active_step_cache->player == player) {
        if (!active_step_cache->has_cached_readers) {
            active_step_cache->cached_readers = player->get("_particle_readers");
            active_step_cache->has_cached_readers = true;
        }
        readers = active_step_cache->cached_readers;
    } else {
        readers = player->get("_particle_readers");
    }
    if (readers.is_null() || readers->needs_raw_fields())
        return false;
    // Empty ticks skip execution but still advance interpolated spawn parameters.
    Ref<NBNativeParticleBuffer> vbuf =
        (lc_fast && lc_fast->hot_ready) ? Ref<NBNativeParticleBuffer>(lc_fast->hot_vm_buffer)
                                        : Ref<NBNativeParticleBuffer>(emitter.get("vm_buffer", Variant()));
    const int existing_n = vbuf.is_valid() ? int(vbuf->get_count()) : 0;
    const bool has_hot_spawns = (lc_fast && !lc_fast->hot_pod_spawns.empty());
    Array batches = (lc_fast && lc_fast->hot_ready) ? lc_fast->hot_spawn_batches
                                                    : Array(emitter.get("vm_spawn_batches", Array()));
    const bool idle = existing_n == 0 && !has_hot_spawns && batches.is_empty();

    // Zero-Dictionary fast POD path when StepCache has packed/raw system state & stock emitter.
    if (active_step_cache && active_step_cache->player == player && active_step_cache->has_system_packed &&
        active_step_cache->system_layout.is_valid() && has_lifecycle &&
        ((lc_fast && lc_fast->vars_sys_only_latched) || bool(emitter.get("_vars_from_system_only", false)))) {
        const int64_t tick = active_step_cache->cached_tick >= 0 ? active_step_cache->cached_tick
                                                                 : int64_t(player->get("_tick"));
        active_step_cache->cached_tick = tick;
        if (!active_step_cache->has_player_fast_frame || active_step_cache->cached_fast_time != time ||
            active_step_cache->cached_fast_delta != delta) {
            const Transform3D source_end =
                active_step_cache->has_cached_sources ? active_step_cache->cached_source_end : Transform3D(player->get("_step_source_end"));
            const Transform3D source_start =
                active_step_cache->has_cached_sources ? active_step_cache->cached_source_start : Transform3D(player->get("_step_source_start"));
            active_step_cache->cached_source_end = source_end;
            active_step_cache->cached_source_start = source_start;
            active_step_cache->has_cached_sources = true;

            NBPlayerFastWords &pw = active_step_cache->cur_pw;
            if (revision && revision->has_cached_owner_pw && revision->cached_owner_cur == source_end &&
                revision->cached_owner_prev == source_start && revision->cached_owner_delta == delta) {
                pw = revision->cached_owner_pw;
            } else {
                pw = NBPlayerFastWords();
                Basis conversion(Vector3(0, 0, -1), Vector3(1, 0, 0), Vector3(0, 1, 0));
                auto to_unreal = [](const Vector3 &p) { return Vector3(-p.z, p.x, p.y) * 100.f; };
                Transform3D xform(conversion.inverse() * source_end.basis * conversion, to_unreal(source_end.origin));
                Transform3D unscaled(conversion.inverse() * Basis(source_end.basis.get_rotation_quaternion()) * conversion,
                                     xform.origin);
                Vector3 scale = source_end.basis.get_scale();
                pw.delta = float(delta);
                pw.inv_delta = delta > 0 ? float(1. / float(delta)) : 0.f;
                pw.world_delta = float(delta);
                pw.owner_pos = xform.origin;
                pw.owner_vel = delta > 0 ? to_unreal(source_end.origin - source_start.origin) / float(delta) : Vector3();
                pw.owner_rot = unscaled.basis.get_rotation_quaternion();
                pw.owner_scale = Vector3(scale.z, scale.x, scale.y);
                pw.owner_x = unscaled.basis.get_column(0);
                pw.owner_y = unscaled.basis.get_column(1);
                pw.owner_z = unscaled.basis.get_column(2);
                auto pack_mat = [](const Transform3D &v, std::array<float, 16> &m) {
                    Vector3 x = v.basis.get_column(0), y = v.basis.get_column(1), z = v.basis.get_column(2);
                    m = {float(x.x), float(x.y), float(x.z), 0.f,
                         float(y.x), float(y.y), float(y.z), 0.f,
                         float(z.x), float(z.y), float(z.z), 0.f,
                         float(v.origin.x), float(v.origin.y), float(v.origin.z), 1.f};
                };
                pack_mat(xform, pw.l2w);
                pack_mat(xform.affine_inverse(), pw.w2l);
                pack_mat(unscaled, pw.l2w_ns);
                pack_mat(unscaled.affine_inverse(), pw.w2l_ns);
                pw.valid = true;
                if (revision) {
                    revision->cached_owner_pw = pw;
                    revision->cached_owner_cur = source_end;
                    revision->cached_owner_prev = source_start;
                    revision->cached_owner_delta = delta;
                    revision->has_cached_owner_pw = true;
                }
            }
            NBNativeWorldClock::read_times(player, pw.engine_time, pw.real_time);
            pw.quality = int32_t(int64_t(player->get("source_quality_level")));
            pw.tick = int32_t(tick);
            pw.owner_exec = int32_t(int64_t(player->get("_owner_execution_state")));
            pw.lod_dist = float(get_lod_distance_cm(player));
            if (revision && revision->cached_sys_lc_valid) {
                auto sf_word = [](uint32_t w) -> float {
                    float f = 0.0f;
                    std::memcpy(&f, &w, sizeof(float));
                    return f;
                };
                pw.sys_age = revision->cached_sys_lc_has[0] ? sf_word(revision->cached_sys_lc_words[0]) : float(time);
                pw.has_sys_looped = revision->cached_sys_lc_has[1];
                if (pw.has_sys_looped) pw.sys_looped_age = sf_word(revision->cached_sys_lc_words[1]);
                pw.has_sys_norm = revision->cached_sys_lc_has[2];
                if (pw.has_sys_norm) pw.sys_norm_loop_age = sf_word(revision->cached_sys_lc_words[2]);
                pw.has_sys_loop_count = revision->cached_sys_lc_has[3];
                if (pw.has_sys_loop_count) pw.sys_loop_count = int32_t(revision->cached_sys_lc_words[3]);
                pw.has_sys_delay = revision->cached_sys_lc_has[4];
                if (pw.has_sys_delay) pw.sys_delay = sf_word(revision->cached_sys_lc_words[4]);
                pw.has_sys_duration = revision->cached_sys_lc_has[5];
                if (pw.has_sys_duration) pw.sys_duration = sf_word(revision->cached_sys_lc_words[5]);
                pw.has_sys_exec = revision->cached_sys_lc_has[6];
                if (pw.has_sys_exec) pw.sys_exec = int32_t(revision->cached_sys_lc_words[6]);
                pw.has_sys_exec_src = revision->cached_sys_lc_has[7];
                if (pw.has_sys_exec_src) pw.sys_exec_src = int32_t(revision->cached_sys_lc_words[7]);
            } else {
                Dictionary sys_st = player->get("_system_state");
                static const String k_age("Age"), k_la("LoopedAge"), k_nla("NormalizedLoopAge"),
                    k_lc("LoopCount"), k_cld("CurrentLoopDelay"), k_cd("CurrentLoopDuration"),
                    k_es("ExecutionState"), k_ess("ExecutionStateSource");
                pw.sys_age = sys_st.has(k_age) ? float(double(sys_st[k_age])) : float(time);
                pw.has_sys_looped = sys_st.has(k_la);
                if (pw.has_sys_looped) pw.sys_looped_age = float(double(sys_st[k_la]));
                pw.has_sys_norm = sys_st.has(k_nla);
                if (pw.has_sys_norm) pw.sys_norm_loop_age = float(double(sys_st[k_nla]));
                pw.has_sys_loop_count = sys_st.has(k_lc);
                if (pw.has_sys_loop_count) pw.sys_loop_count = int32_t(int64_t(sys_st[k_lc]));
                pw.has_sys_delay = sys_st.has(k_cld);
                if (pw.has_sys_delay) pw.sys_delay = float(double(sys_st[k_cld]));
                pw.has_sys_duration = sys_st.has(k_cd);
                if (pw.has_sys_duration) pw.sys_duration = float(double(sys_st[k_cd]));
                pw.has_sys_exec = sys_st.has(k_es);
                if (pw.has_sys_exec) pw.sys_exec = int32_t(int64_t(sys_st[k_es]));
                pw.has_sys_exec_src = sys_st.has(k_ess);
                if (pw.has_sys_exec_src) pw.sys_exec_src = int32_t(int64_t(sys_st[k_ess]));
            }
            pw.valid = true;

            active_step_cache->cached_inst_params = player->get("_instance_parameters");
            int64_t up_hash = 0;
            if (!active_step_cache->cached_inst_params.is_empty()) {
                up_hash = Dictionary(player->get("user_parameters")).hash() ^
                          (int64_t(active_step_cache->cached_inst_params.size()) << 32);
                if (revision && revision->has_cached_user_lower && revision->cached_user_lower_hash == up_hash) {
                    active_step_cache->cur_user_lower = revision->cached_user_lower;
                } else {
                    Dictionary user_lower;
                    Array pkeys = active_step_cache->cached_inst_params.keys();
                    for (int i = 0; i < pkeys.size(); ++i) {
                        String pk = pkeys[i];
                        if (pk.begins_with("User."))
                            user_lower[pk.to_lower()] = active_step_cache->cached_inst_params[pk];
                    }
                    active_step_cache->cur_user_lower = user_lower;
                    if (revision) {
                        revision->cached_user_lower = user_lower;
                        revision->cached_user_lower_hash = up_hash;
                        revision->has_cached_user_lower = true;
                    }
                }
            } else {
                active_step_cache->cur_user_lower = Dictionary();
            }

            NBPlayerFastFrame &pf = active_step_cache->player_fast_frame;
            pf.shared_base = nullptr;
            pf.prev_shared_base = nullptr;
            pf.inst_params = active_step_cache->cached_inst_params.is_empty() ? nullptr : &active_step_cache->cached_inst_params;
            pf.cur_user_lower = active_step_cache->cur_user_lower.is_empty() ? nullptr : &active_step_cache->cur_user_lower;
            pf.prev_user_lower = nullptr;
            pf.cur_pw = &active_step_cache->cur_pw;
            pf.prev_pw = (tick > 0 && revision && revision->has_prev_player_pw) ? &revision->prev_player_pw : nullptr;
            pf.cur_sys_layout = active_step_cache->system_layout.ptr();
            pf.cur_sys_floats = &active_step_cache->system_floats;
            pf.cur_sys_ints = &active_step_cache->system_ints;
            pf.cur_sys_raw = active_step_cache->system_raw.get();
            pf.cur_sys_layout_id = active_step_cache->system_layout->get_instance_id();
            pf.prev_sys_layout = nullptr;
            pf.prev_sys_floats = nullptr;
            pf.prev_sys_ints = nullptr;
            pf.prev_sys_raw = active_step_cache->prev_system_raw.get();
            pf.prev_sys_layout_id = 0;
            pf.user_params_hash = up_hash;
            PackedFloat32Array cam_p = camera_properties_packed(player);
            pf.has_camera_props = (cam_p.size() >= 15);
            if (pf.has_camera_props) {
                const float *cp = cam_p.ptr();
                for (int i = 0; i < 15; ++i)
                    pf.camera_props[i] = cp[i];
            }
            auto snap = std::make_shared<NBPlayerFastSnapshot>();
            snap->cur_pw = active_step_cache->cur_pw;
            if (pf.prev_pw)
                snap->prev_pw = *pf.prev_pw;
            snap->cur_sys_layout_keep = active_step_cache->system_layout;
            snap->cur_sys_layout = active_step_cache->system_layout.ptr();
            snap->cur_sys_raw = active_step_cache->system_raw;
            snap->prev_sys_raw = active_step_cache->prev_system_raw;
            snap->has_camera_props = pf.has_camera_props;
            snap->camera_props = pf.camera_props;
            pf.snapshot = std::move(snap);
            active_step_cache->cached_fast_time = time;
            active_step_cache->cached_fast_delta = delta;
            active_step_cache->has_player_fast_frame = true;
        }
        if (active_step_cache->has_player_fast_frame) {
            NBNativeEffectRevision::CachedLCWords *lc_cache =
                (revision && emitter_index >= 0 && size_t(emitter_index) < revision->cached_emitter_lc_words.size())
                    ? &revision->cached_emitter_lc_words[size_t(emitter_index)]
                    : nullptr;
            String eprefix;
            double duration = 1.0;
            bool local_space = false;
            int64_t rseed = 0;
            if (lc_cache && lc_cache->meta_ready) {
                eprefix = lc_cache->frame_prefix;
                duration = lc_cache->duration;
                local_space = lc_cache->local_space;
                rseed = lc_cache->random_seed;
            } else {
                Ref<Resource> source = plan["source"];
                if (emitter.has("_frame_prefix")) {
                    eprefix = emitter["_frame_prefix"];
                } else {
                    eprefix = String(source->get("display_name")) + ".";
                    emitter["_frame_prefix"] = eprefix;
                }
                duration = double(plan["duration"]);
                local_space = bool(plan["local_space"]);
                const String cur_prof_key = String(emitter.get("source_profile_key", ""));
                if (emitter.get("_cached_random_seed_profile", Variant("")) != Variant(cur_prof_key)) {
                    emitter.erase("_cached_random_seed");
                    emitter["_cached_random_seed_profile"] = cur_prof_key;
                    if (lc_cache)
                        lc_cache->meta_ready = false;
                }
                if (emitter.has("_cached_random_seed")) {
                    rseed = int64_t(emitter["_cached_random_seed"]);
                } else {
                    Dictionary rng = plan.get("source_rng", Dictionary());
                    if (emitter.has("source_profile_seed"))
                        rseed = int64_t(emitter["source_profile_seed"]);
                    else if (rng.get("seed_mode", "") == Variant("transient_deterministic") && rng.has("seed"))
                        rseed = int64_t(rng["seed"]);
                    else if (revision) {
                        uint64_t sid = source->get_instance_id();
                        auto found = revision->saved_random_seeds.find(sid);
                        if (found != revision->saved_random_seeds.end())
                            rseed = found->second;
                        else {
                            rseed = int64_t(NBNativeValues::input_value(source->get("settings"), "RandomSeed", 0));
                            revision->saved_random_seeds[sid] = rseed;
                        }
                    } else {
                        rseed = int64_t(NBNativeValues::input_value(source->get("settings"), "RandomSeed", 0));
                    }
                    emitter["_cached_random_seed"] = rseed;
                }
                if (lc_cache) {
                    lc_cache->frame_prefix = eprefix;
                    lc_cache->duration = duration;
                    lc_cache->local_space = local_space;
                    lc_cache->random_seed = rseed;
                    lc_cache->meta_ready = true;
                }
            }
            NBEmitterFastFrame ef;
            ef.valid = true;
            ef.sim_pos = local_space ? Vector3() : NBNativeValues::godot_to_unreal(active_step_cache->cached_source_end.origin);
            ef.total_spawned =
                (lc_cache && lc_cache->hot_emitted_valid) ? lc_cache->hot_emitted : int64_t(emitter["emitted"]);
            if (lc_cache && lc_cache->hot_ready) {
                ef.has_instance_seed = lc_cache->hot_has_instance_seed;
                ef.instance_seed = lc_cache->hot_instance_seed;
                ef.age = lc_cache->hot_source_particle_age;
            } else {
                ef.has_instance_seed = emitter.has("source_instance_seed");
                if (ef.has_instance_seed)
                    ef.instance_seed = int64_t(emitter["source_instance_seed"]);
                ef.age = double(emitter.get("source_particle_age", 0.));
            }
            ef.random_seed = rseed;
            if (lc_cache && lc_cache->valid && lc_cache->has_word[1] && lc_cache->has_word[2] &&
                lc_cache->has_word[3] && lc_cache->has_word[4] && lc_cache->has_word[5] &&
                lc_cache->has_word[6] && lc_cache->has_word[7]) {
                auto f_word = [](uint32_t w) -> double {
                    float f = 0.0f;
                    std::memcpy(&f, &w, sizeof(float));
                    return double(f);
                };
                ef.looped_age = f_word(lc_cache->words[1]);
                ef.norm_loop_age = f_word(lc_cache->words[2]);
                ef.lc_loop_count = int32_t(lc_cache->words[3]);
                ef.lc_delay = f_word(lc_cache->words[4]);
                ef.lc_duration = f_word(lc_cache->words[5]);
                ef.lc_exec_state = int32_t(lc_cache->words[6]);
                ef.lc_exec_source = int32_t(lc_cache->words[7]);
            } else {
                ef.looped_age = double(emitter.get("source_looped_age", std::fmod(time, duration)));
                ef.norm_loop_age = ef.looped_age / duration;
                Dictionary lc = emitter["lifecycle"];
                if (lc.has("LoopedAge")) ef.looped_age = double(lc["LoopedAge"]);
                if (lc.has("NormalizedLoopAge")) ef.norm_loop_age = double(lc["NormalizedLoopAge"]);
                ef.lc_loop_count = int32_t(int64_t(lc.get("LoopCount", 0)));
                ef.lc_delay = double(lc.get("CurrentLoopDelay", 0.));
                ef.lc_duration = double(lc.get("CurrentLoopDuration", duration));
                ef.lc_exec_state = int32_t(int64_t(lc.get("ExecutionState", 0)));
                ef.lc_exec_source = int32_t(int64_t(lc.get("ExecutionStateSource", 0)));
            }
            if (idle) {
                // The next birth interpolates from the preceding tick, even if no
                // particle VM ran then. Keep age and loop parameters together.
                if (revision) {
                    Ref<Resource> source = Dictionary(emitter["plan"])["source"];
                    auto &slot = revision->cached_prev_ef[source->get_instance_id()];
                    slot.tick = tick;
                    slot.frame = ef;
                } else {
                    PackedByteArray bytes;
                    bytes.resize(sizeof(ef));
                    std::memcpy(bytes.ptrw(), &ef, sizeof(ef));
                    emitter["_pod_prev_ef"] = bytes;
                }
                return false;
            }
            if (NBNativeVMParticleStep::prepare_pod_step_fast(
                    player, emitter, active_step_cache->player_fast_frame, ef, eprefix, readers, tick, out_step, lc_cache))
                return true;
        }
    }

    if (idle)
        return false;
    Dictionary current = frame(player, emitter, delta, time);
    Dictionary previous = emitter["vm_previous_parameters"];
    if (previous.is_empty())
        previous = current;
    return NBNativeVMParticleStep::prepare_pod_step(player, emitter, current, previous, readers,
                                                    int64_t(player->get("_tick")), out_step);
}
void NBNativeEffectController::run_gpu(Node *player, Dictionary emitter, double delta, double time) {
    const bool profile=bool(player->get_meta("angara_fx_profile_renderer",false));
    Dictionary phases;
    auto phase_start=profile ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    auto mark=[&](const char *name) {
        if(!profile) return;
        auto now=std::chrono::steady_clock::now();
        phases[name]=std::chrono::duration<double,std::micro>(now-phase_start).count();phase_start=now;
    };
    Ref<Script> host_script=player->get_script();
    const bool stock_host=host_script.is_valid() && host_script->get_path()=="res://addons/angara_fx/runtime/effect_player.gd";
    // Crossing to a custom host restores its ordinary observable particle array
    // before invoking any of its context callbacks.
    Object *initial_gpu=emitter["gpu"];
    if(bool(emitter.get("gpu_births_only",false)) && (!stock_host || !Object::cast_to<NBNativeGPUBackend>(initial_gpu))) {
        auto errors=NBNativeParticleView::materialize(emitter);
        if(!errors.is_empty()) {
            Array diagnostics=player->get("diagnostics");Dictionary error;
            error["severity"]="error";error["emitter"]=emitter_name(emitter);error["message"]=errors[0];diagnostics.append(error);
            initial_gpu->call("dispose");emitter["gpu_failed"]=true;
            emitter.erase("gpu_buffer");emitter.erase("particle_projection_pending");
            NBNativeParticleView::clear_particles(emitter);return;
        }
    }
    Dictionary plan = emitter["plan"];
    Dictionary parameters = stock_host
                                ? NBNativeParticleContext::for_emitter(emitter, delta, time, get_context_frame_dict(player))
                                : Dictionary(player->call("_emitter_context", emitter, delta, time));
    if (plan.has("lifecycle")) {
        parameters["Emitter.Age"] = double(emitter.get("source_particle_age", 0.));
        parameters["_NB.PreviousEmitterAge"] = double(emitter.get("source_previous_particle_age", 0.));
    }
    if (bool(plan.get("interpolated_spawn", false))) {
        // Keep both values from the last dispatch. Subtracting the step from the
        // current clock loses the authored discontinuity on a loop boundary.
        parameters["_NB.PreviousEmitterLoopedAge"] = emitter.get("gpu_last_looped_age", 0.);
        parameters["_NB.PreviousEmitterNormalizedLoopAge"] = emitter.get("gpu_last_normalized_loop_age", 0.);
        emitter["gpu_last_looped_age"] = parameters.get("Emitter.LoopedAge", 0.);
        emitter["gpu_last_normalized_loop_age"] = parameters.get("Emitter.NormalizedLoopAge", 0.);
        // Only keep values actually read by the interpolated spawn script.
        // Each emitter advances its own history when it submits a step.
        const Array users = Dictionary(plan.get("gpu_program", Dictionary())).get("interpolated_users", Array());
        if (!users.is_empty()) {
            const Dictionary previous = emitter.get("gpu_last_user_values", Dictionary());
            Dictionary current;
            for (const Variant &name : users) {
                const Variant value = parameters.get(name, 0.);
                parameters[String("_NB.Previous.") + String(name)] = previous.get(name, value);
                current[name] = value;
            }
            emitter["gpu_last_user_values"] = current;
        }
    }
    const Array fields = Dictionary(plan.get("gpu_program", Dictionary())).get("vector_fields", Array());
    for (int i = 0; i < fields.size(); ++i) {
        const Dictionary field = fields[i];
        if (!field.has("mip_parameter"))
            continue;
        const Ref<Texture2D> texture = field["resource"];
        const Dictionary info = texture->get_meta("angara_fx_native_texture", Dictionary());
        const Dictionary records = player->get_meta("_nb_verified_residency", Dictionary());
        parameters[field["mip_parameter"]] = double(nbtexture::resident_level(texture, info, records));
    }
    if (auto *backend = Object::cast_to<NBNativeGPUBackend>(initial_gpu); backend && backend->needs_scene_view()) {
        parameters["_NB.ClipX"] = Vector4();
        parameters["_NB.ClipY"] = Vector4();
        parameters["_NB.ClipW"] = Vector4();
        auto *camera = NBNativeRendererGeometry::render_camera(Object::cast_to<Node3D>(player));
        // FlushPendingTicks uses FCachedViewInitOptions before any primary
        // render. A capture camera alone is not a primary simulation view.
        const Dictionary selected = player->get_meta("_nb_execution_profile", Dictionary());
        const Dictionary profile = selected.get("profile", Dictionary());
        const Dictionary config = profile.get("requested_config", Dictionary());
        const bool pending_view = bool(selected.get("verified", false)) &&
                                  profile.get("producer", "") == Variant("NiagaraBridgeCapture.ExecutionProfile") &&
                                  !config.is_empty() && !bool(config.get("gpu_scene_depth_view", false)) &&
                                  !config.has("gpu_distance_field_scene") && !config.has("gpu_distance_field_probe_cm");
        if (pending_view) {
            parameters["_NB.ClipX"] = Vector4(1, 0, 0, 0);
            parameters["_NB.ClipY"] = Vector4(0, 1, 0, 0);
            parameters["_NB.ClipW"] = Vector4(0, 0, 0, 1);
        } else if (camera && camera->get_viewport()) {
            const Projection clip = camera->get_camera_projection() * Projection(camera->get_camera_transform().affine_inverse());
            // Reorder source centimetres (X forward, Y right, Z up) to Godot
            // metres before applying the actual camera's projection.
            auto row = [&](int component) {
                return Vector4(-clip[2][component] * 0.01, clip[0][component] * 0.01,
                               clip[1][component] * 0.01, clip[3][component]);
            };
            parameters["_NB.ClipX"] = row(0);
            parameters["_NB.ClipY"] = row(1);
            parameters["_NB.ClipW"] = row(3);
        }
    }
    // Static mesh DI reads local positions and UV0 from the same indexed triangle.
    if (auto *backend = Object::cast_to<NBNativeGPUBackend>(initial_gpu); backend && backend->needs_mesh_packet()) {
        Ref<Mesh> bound_mesh;
        Transform3D mesh_xform = Transform3D();
        if (parameters.has("User.StaticMesh")) {
            Variant sm_v = parameters["User.StaticMesh"];
            if (sm_v.get_type() == Variant::OBJECT) {
                Object *obj = sm_v.get_validated_object();
                if (auto *m = Object::cast_to<Mesh>(obj))
                    bound_mesh = Ref<Mesh>(m);
                else if (auto *mi = Object::cast_to<MeshInstance3D>(obj)) {
                    bound_mesh = mi->get_mesh();
                    mesh_xform = mi->get_transform();
                }
            }
        }
        if (bound_mesh.is_null() && player) {
            if (auto *parent_mi = Object::cast_to<MeshInstance3D>(player->get_parent())) {
                bound_mesh = parent_mi->get_mesh();
                mesh_xform = Transform3D(Basis::from_scale(parent_mi->get_scale()), Vector3());
            }
        }
        if (bound_mesh.is_valid()) {
            const int surfaces = bound_mesh->get_surface_count();
            const bool with_basis = backend->get_program().get("mesh_basis", false);
            const Array slots = bound_mesh->get_meta("surface_slot_mapping", Array());
            PackedFloat32Array packet, basis;
            packet.resize(4 * (1 + surfaces));
            packet.fill(0);
            int sections = 0;
            for (int surface = 0; surface < surfaces; ++surface) {
                if (auto *array = Object::cast_to<ArrayMesh>(bound_mesh.ptr());
                    array && array->surface_get_primitive_type(surface) != Mesh::PRIMITIVE_TRIANGLES)
                    continue;
                const Array data = bound_mesh->surface_get_arrays(surface);
                if (data.size() < Mesh::ARRAY_MAX)
                    continue;
                const PackedVector3Array positions = data[Mesh::ARRAY_VERTEX];
                const PackedVector2Array uv = data[Mesh::ARRAY_TEX_UV];
                PackedVector3Array normals;
                PackedFloat32Array tangents;
                PackedInt32Array zero_tangents;
                if (with_basis) {
                    normals = data[Mesh::ARRAY_NORMAL];
                    tangents = data[Mesh::ARRAY_TANGENT];
                    if (surface < slots.size() && slots[surface].get_type() == Variant::DICTIONARY)
                        zero_tangents = Dictionary(slots[surface]).get("zero_tangent_vertices", PackedInt32Array());
                }
                const PackedInt32Array indices = data[Mesh::ARRAY_INDEX];
                const int count = indices.is_empty() ? positions.size() : indices.size();
                int start = packet.size();
                for (int i = 0; i + 2 < count; i += 3) {
                    // Undo winding conversion made by the static mesh importer.
                    int ids[] = {i, i + 2, i + 1};
                    bool valid = true;
                    for (int &id : ids) {
                        if (!indices.is_empty())
                            id = indices[id];
                        valid &= id >= 0 && id < positions.size();
                    }
                    if (!valid)
                        continue;
                    for (int id : ids) {
                        const Vector3 pos = NBNativeValues::godot_to_unreal(mesh_xform.xform(positions[id]));
                        packet.push_back(pos.x);
                        packet.push_back(pos.y);
                        packet.push_back(pos.z);
                        packet.push_back(id < uv.size() ? uv[id].x : 0);
                        if (with_basis) {
                            // GetTriangle interpolates the local render basis. The
                            // instance transform affects the separate WS position.
                            Vector3 z(0, 0, 1), x(1, 0, 0);
                            float sign = 1.0f;
                            if (id < normals.size() && 4 * id + 3 < tangents.size() && !zero_tangents.has(id)) {
                                const Vector3 normal = NBNativeValues::godot_to_unreal(normals[id]).normalized();
                                const Vector3 tangent = NBNativeValues::godot_to_unreal(
                                        Vector3(tangents[id * 4], tangents[id * 4 + 1], tangents[id * 4 + 2])).normalized();
                                if (normal.cross(tangent).length_squared() > 0.001f) {
                                    z = normal;
                                    x = tangent;
                                    sign = tangents[id * 4 + 3];
                                }
                            }
                            for (float f : {z.x, z.y, z.z, sign, x.x, x.y, x.z, 0.0f})
                                basis.push_back(f);
                        }
                    }
                    for (int id : ids)
                        packet.push_back(id < uv.size() ? uv[id].y : 0);
                    packet.push_back(0);
                }
                if (start == packet.size())
                    continue;
                // FNDISectionInfo for LODs without an area-weighted sampler.
                int h = 4 * (1 + sections);
                packet.set(h, start / 4);
                packet.set(h + 1, (packet.size() - start) / 16);
                packet.set(h + 2, 1.0f);
                packet.set(h + 3, sections);
                ++sections;
            }
            if (sections) {
                packet.set(0, sections);
                // The exporter stores UE's LOD0 alias tables in source section
                // order. Reject the complete table if the topology changed.
                Dictionary attrs = bound_mesh->get_meta("source_render_attributes", Dictionary());
                Array tables = attrs.get("gpu_uniform_samplers", Array());
                if (sections == surfaces && tables.size() == sections) {
                    PackedFloat32Array aliases;
                    bool valid = true;
                    for (int section = 0; section < sections && valid; ++section) {
                        Dictionary table = tables[section];
                        const int count = int(packet[4 * (1 + section) + 1]);
                        Array pairs = table.get("triangle_prob_alias", Array());
                        double probability = table.get("probability", -1.);
                        double alias = table.get("alias", -1.);
                        auto entry_valid = [](double p, double index, int limit) {
                            return p >= 0. && p <= 1. && index >= 0. && index < limit && index == std::floor(index);
                        };
                        valid = pairs.size() == count * 2 && entry_valid(probability, alias, sections);
                        for (int tri = 0; tri < count && valid; ++tri) {
                            double prob = pairs[2 * tri], target = pairs[2 * tri + 1];
                            valid = entry_valid(prob, target, count);
                            aliases.push_back(prob);
                            aliases.push_back(target);
                            aliases.push_back(0);
                            aliases.push_back(0);
                        }
                    }
                    if (valid) {
                        for (int section = 0; section < sections; ++section) {
                            Dictionary table = tables[section];
                            packet.set(4 * (1 + section) + 2, double(table["probability"]));
                            packet.set(4 * (1 + section) + 3, double(table["alias"]));
                        }
                        packet.set(1, packet.size() / 4);
                        packet.append_array(aliases);
                    }
                }
                if (!basis.is_empty()) {
                    packet.set(2, packet.size() / 4);
                    packet.set(3, 1 + surfaces);
                    packet.append_array(basis);
                }
                parameters["_NB.StaticMeshData"] = packet.to_byte_array();
            }
        }
    }
    Object *gpu = emitter["gpu"];
    auto *native = Object::cast_to<NBNativeGPUBackend>(gpu);
    bool succeeded = false;
    bool resident_only=native && NBNativeParticleView::stock_player_method(player,"_renderer_particle_view") &&
                                  NBNativeParticleView::stock_player_method(player,"_run_gpu");
    mark("context_and_guards");
    if (native && bool(emitter.get("host_volume_carrier", false))) {
        Dictionary frame = player->call("_context_frame");
        Dictionary schema = player->call("_particle_schema");
        NBNativeParticleModules::update(emitter, delta, time, frame, schema);
        succeeded = true;
    } else if (native) {
        Array input = emitter["particles"];
        Ref<NBNativeGPUParticleBuffer> buffer = emitter.get("gpu_buffer", Variant());
        TypedArray<String> errors;
        bool births_only=bool(emitter.get("gpu_births_only",false));
        bool renderless_gas3d_source = false;
        if (Array(emitter.get("renderers", Array())).is_empty() && !plan.has("grid_stages")) {
            String self_name = emitter_name(emitter);
            Array all_em = player->get("_emitters");
            bool feeds_gas3d = false;
            bool read_elsewhere = false;
            for (int ei = 0; ei < all_em.size(); ++ei) {
                Dictionary other = all_em[ei];
                Dictionary oplan = other.get("plan", Dictionary());
                Dictionary gprog = oplan.get("grid_stages", Dictionary());
                if (bool(gprog.get("gas3d", false)) && String(gprog.get("reader_emitter", "")) == self_name) {
                    feeds_gas3d = true;
                } else if (Object *ogpu = other.get("gpu", nullptr)) {
                    if (auto *onative = Object::cast_to<NBNativeGPUBackend>(ogpu)) {
                        Array rcols = onative->get_particle_reader_columns();
                        for (int rc = 0; rc < rcols.size(); ++rc) {
                            if (String(Dictionary(rcols[rc]).get("emitter", "")) == self_name)
                                read_elsewhere = true;
                        }
                    }
                }
            }
            renderless_gas3d_source = feeds_gas3d && !read_elsewhere;
        }
        const bool standalone_gpu_sprite =
            !renderless_gas3d_source && !bool(emitter.get("gpu_persistent_eligible", false)) &&
            NBNativeRendererGeometry::is_standalone_gpu_sprite_eligible(player, emitter);
        const bool want_persistent = resident_only && stock_host && player->is_inside_tree() &&
                                     (bool(emitter.get("gpu_persistent_eligible", false)) || renderless_gas3d_source || standalone_gpu_sprite) &&
                                     !plan.has("grid_stages") &&
                                     native->get_particle_reader_columns().is_empty() &&
                                     native->ensure_persistent();
        if (want_persistent) {
            if (births_only && (buffer.is_null() || !buffer->matches_layout(native->get_program()))) {
                errors = NBNativeParticleView::materialize(emitter);
                input = emitter["particles"];
                births_only = false;
            }
            if (errors.is_empty()) {
                Array births;
                if (buffer.is_null() || !buffer->matches_layout(native->get_program())) {
                    buffer.instantiate();
                    if (!buffer->init_empty_layout(native->get_program())) {
                        errors.append("Invalid persistent GPU particle layout.");
                    } else {
                        native->seed_persistent(PackedByteArray(), 0);
                        births = input;
                    }
                } else if (!native->has_persistent_active()) {
                    // Seed GPU from existing CPU buffer state if any, then append new births.
                    if (births_only) {
                        int64_t existing_n = buffer->get_count();
                        if (existing_n > 0) {
                            Dictionary snap = buffer->snapshot();
                            buffer->record_persistent_births(snap.get("particles", Array()));
                            native->seed_persistent(buffer->dispatch_bytes(), existing_n);
                        } else {
                            native->seed_persistent(PackedByteArray(), 0);
                        }
                        births = input;
                    } else if (buffer->get_count() > input.size()) {
                        buffer->init_empty_layout(native->get_program());
                        native->seed_persistent(PackedByteArray(), 0);
                        births = input;
                    } else {
                        int64_t existing_n = buffer->get_count();
                        if (existing_n > 0) {
                            Dictionary snap = buffer->snapshot();
                            buffer->record_persistent_births(snap.get("particles", Array()));
                            native->seed_persistent(buffer->dispatch_bytes(), existing_n);
                        } else {
                            native->seed_persistent(PackedByteArray(), 0);
                        }
                        if (input.size() > existing_n)
                            births = input.slice(existing_n);
                    }
                } else {
                    // GPU already holds live compacted survivors from previous persistent tick.
                    if (births_only) {
                        births = input;
                    } else if (buffer->is_persistent_synced_at(native->get_instance_id(),
                                                               native->get_persistent_generation()) &&
                               input.size() >= buffer->get_count()) {
                        if (input.size() > buffer->get_count())
                            births = input.slice(buffer->get_count());
                    } else {
                        buffer->init_empty_layout(native->get_program());
                        native->seed_persistent(PackedByteArray(), 0);
                        births = input;
                    }
                }
                if (errors.is_empty()) {
                    PackedByteArray birth_bytes;
                    if (!births.is_empty()) {
                        birth_bytes = NBNativeGPUBuffers::pack(births, native->get_program());
                        if (birth_bytes.size() != births.size() * buffer->get_stride_bytes())
                            errors.append("Invalid persistent GPU birth packet.");
                        else
                            buffer->record_persistent_births(births);
                    }
                    mark("buffer_preparation");
                    if (errors.is_empty()) {
                        if (births.is_empty() && native->get_persistent_alive_count() == 0 &&
                            native->get_persistent_generation() == 0) {
                            if (delta > 0.) native->reserve_source_dispatches(1);
                            succeeded = true;
                        } else {
                            succeeded = native->step_persistent(birth_bytes, births.size(), delta, time,
                                                                plan["duration"], plan["local_space"],
                                                                player->get("_step_source_end"), parameters);
                            if (succeeded) {
                                buffer->mark_persistent_ahead(native->get_instance_id(),
                                                              native->get_persistent_generation());
                                // The resident path may never publish a CPU reader snapshot.
                                // Record the generation at the actual buffer handoff, without readback.
                                Ref<NBNativeVMReaders> observers = player->get("_particle_readers");
                                if (observers.is_valid() && observers->has_meta("_nb_reader_probe")) {
                                    Dictionary probe = observers->get_meta("_nb_reader_probe");
                                    probe[String("resident/") + emitter_name(emitter)] = Array::make(
                                        int64_t(native->get_instance_id()), int64_t(native->get_persistent_generation()),
                                        native->get_last_source_dispatch_counter(), births.size(), time);
                                }
                            }
                        }
                        mark("backend_run");
                    }
                }
            }
            mark("custom_projection");
            if (!errors.is_empty())
                native->set_error_message(errors[0]);
            if (succeeded) {
                emitter["gpu_buffer"] = buffer;
                emitter["particles"] = Array();
                emitter["gpu_births_only"] = true;
                emitter["particle_projection_pending"] = true;
            }
        } else {
            if(births_only && (buffer.is_null() || !buffer->matches_layout(native->get_program()))) {
                errors=NBNativeParticleView::materialize(emitter);
                input=emitter["particles"];births_only=false;
            }
            if(errors.is_empty() && (buffer.is_null() || !buffer->matches_layout(native->get_program()) || (!births_only && buffer->get_count() > input.size()))) {
                buffer.instantiate();
                errors = buffer->import_particles(native->get_program(), input);
            } else if(errors.is_empty()) {
                // Existing numerical state stays in ABI words. Only births are
                // packed; CPU metadata/index/count preparation keeps its old order.
                buffer->prepare_tick_metadata();
                if(births_only) {
                    if(!input.is_empty()) errors=buffer->append_particles(input);
                } else if (input.size() > buffer->get_count())
                    errors = buffer->append_particles(input.slice(buffer->get_count()));
            }
            mark("buffer_preparation");
            // The numerical buffer path publishes independently of persistent
            // simulation. Snapshot only the appended ABI rows under the probe.
            Ref<NBNativeVMReaders> packet_observer = player->get("_particle_readers");
            Dictionary packet_probe;
            const bool observe_packet = packet_observer.is_valid() && packet_observer->has_meta("_nb_reader_probe");
            if (observe_packet && errors.is_empty()) {
                packet_probe = packet_observer->get_meta("_nb_reader_probe");
                const int64_t before = buffer->get_count();
                const int64_t stride = buffer->get_stride_bytes();
                Array receipt = Array::make(before, stride, births_only, input.size());
                if (births_only && input.size() > 0 && before >= input.size() && stride > 0) {
                    const PackedByteArray bytes = buffer->dispatch_bytes();
                    if (before * stride <= bytes.size()) {
                        PackedByteArray added = bytes.slice((before-input.size())*stride, before*stride);
                        receipt.append(int64_t(Variant(added).hash()));
                        receipt.append(added.slice(0, stride).hex_encode());
                    }
                }
                packet_probe[String("packet/") + emitter_name(emitter)] = receipt;
                // Preserve lane order. Counts alone cannot expose replaced survivors.
                const Array lanes = buffer->metadata_rows();
                PackedInt64Array ids;
                ids.resize(lanes.size());
                for (int i = 0; i < lanes.size(); ++i)
                    ids.set(i, int64_t(Dictionary(lanes[i]).get("id", -1)));
                packet_probe[String("input_ids/") + emitter_name(emitter)] = ids;
            }
            if (errors.is_empty() && !native->get_particle_reader_columns().is_empty() && buffer->get_count() > 0) {
                PackedByteArray packet;
                String error = nbreader::pack(native->get_particle_reader_columns(),player->get("_emitters"),packet);
                if (!error.is_empty()) errors.append(error);
                else parameters["_NB.ReaderColumns"] = packet;
            }
            if (errors.is_empty()) {
                const bool static_gas3d_carrier =
                    resident_only && plan.has("grid_stages") &&
                    bool(Dictionary(plan["grid_stages"]).get("gas3d", false)) &&
                    Array(Dictionary(plan.get("stages", Dictionary())).get("ParticleUpdate", Array())).is_empty() &&
                    buffer.is_valid() && buffer->get_count() > 0 && bool(emitter.get("_gas3d_carrier_seeded", false)) &&
                    (births_only ? input.is_empty() : input.size() == buffer->get_count());
                if (static_gas3d_carrier) {
                    succeeded = true;
                } else {
                    succeeded = native->run_buffer(buffer, delta, time, plan["duration"], plan["local_space"],
                                                   player->get("_step_source_end"), parameters, resident_only);
                    if (succeeded)
                        emitter["_gas3d_carrier_seeded"] = true;
                }
                mark("backend_run");
                // Stock retained rendering needs the compact numerical buffer only.
                // Custom/public projection keeps its original pre-compaction order.
                if (succeeded && !resident_only) {
                    errors = buffer->project_into(input);
                    if (errors.is_empty())
                        errors = buffer->commit_output(buffer->get_bytes(), true);
                    succeeded = errors.is_empty();
                }
            }
            mark("custom_projection");
            if (!errors.is_empty())
                native->set_error_message(errors[0]);
            if (succeeded) {
                emitter["gpu_buffer"] = buffer;
                if (observe_packet) {
                    packet_probe[String("compacted/") + emitter_name(emitter)] = Array::make(
                        buffer->get_count(), native->get_dispatch_count(), native->get_last_source_dispatch_counter());
                    const Array lanes = buffer->metadata_rows();
                    PackedInt64Array ids;
                    ids.resize(lanes.size());
                    for (int i = 0; i < lanes.size(); ++i)
                        ids.set(i, int64_t(Dictionary(lanes[i]).get("id", -1)));
                    const String name = emitter_name(emitter);
                    // Optional diagnostic state belongs to this reader and activation.
                    // Keep only one generation in memory and emit retirements as deltas.
                    if (packet_observer->has_meta("_nb_probe_previous")) {
                        Dictionary previous_ids = packet_observer->get_meta("_nb_probe_previous");
                        const String input_key = String("input_ids/") + name;
                        const PackedInt64Array incoming = packet_probe[input_key];
                        const PackedInt64Array prior = previous_ids.get(name, PackedInt64Array());
                        const int64_t expected = incoming.size() - input.size();
                        bool ordered = true;
                        if (births_only && previous_ids.has(name)) {
                            ordered = prior.size() == expected;
                            for (int64_t i = 0; ordered && i < expected; ++i)
                                ordered = prior[i] == incoming[i];
                        }
                        std::unordered_set<int64_t> live;
                        live.reserve(incoming.size());
                        for (int64_t i = 0; i < incoming.size(); ++i)
                            live.insert(incoming[i]);
                        bool unique = int64_t(live.size()) == incoming.size();
                        for (int64_t i = 0; i < ids.size(); ++i)
                            if (!live.erase(ids[i]))
                                unique = false;
                        PackedInt64Array removed;
                        for (int64_t i = 0; i < incoming.size(); ++i)
                            if (live.count(incoming[i]))
                                removed.push_back(incoming[i]);
                        packet_probe[String("delta/") + name] =
                            Array::make(ordered, unique, incoming.size(), ids.size(), removed);
                        packet_probe.erase(input_key);
                        previous_ids[name] = ids;
                        // A selected tick may request one comparable row. GPU
                        // compaction order can differ, so use the lowest live ID.
                        if (!ids.is_empty() && bool(packet_probe.get("sample_first_live", false))) {
                            int64_t row = 0;
                            for (int64_t i = 1; i < ids.size(); ++i)
                                if (ids[i] < ids[row]) row = i;
                            const int64_t stride = buffer->get_stride_bytes();
                            Dictionary particle = Dictionary(lanes[row]).duplicate(true);
                            Array sample = Array::make(particle);
                            if (NBNativeGPUBuffers::unpack(buffer->get_bytes().slice(row * stride, (row + 1) * stride),
                                                           sample, native->get_program())) {
                                const Vector3 pos = particle["position"], vel = particle["velocity"];
                                const Color rgba = particle["color"];
                                const Dictionary attrs = particle.get("attributes", Dictionary());
                                packet_probe[String("first_live/") + name] = Array::make(
                                    ids[row], Array::make(pos.x, pos.y, pos.z), Array::make(vel.x, vel.y, vel.z),
                                    Array::make(rgba.r, rgba.g, rgba.b, rgba.a),
                                    attrs.get("Particles.RendererVisibilityTag", Variant()), particle["age"],
                                    particle["lifetime"]);
                            }
                        }
                    } else {
                        packet_probe[String("output_ids/") + name] = ids;
                    }
                }
                if(resident_only) {
                    if(stock_host) {
                        emitter["particles"]=Array();emitter["gpu_births_only"]=true;
                    } else emitter["particles"]=buffer->metadata_rows();
                    emitter["particle_projection_pending"]=true;
                }
            }
        }
    } else {
        // A stock context can also replace the backend during a callback.
        auto errors=NBNativeParticleView::materialize(emitter);
        if(errors.is_empty())
            succeeded = bool(gpu->call("run", emitter["particles"], delta, time, plan["duration"], plan["local_space"],
                                       player->get("_step_source_end"), parameters));
        else gpu->set("error_message",errors[0]);
    }
    mark("metadata_publication");
    if (succeeded && native && delta > 0. && plan.has("grid_stages")) {
        Dictionary volume_state;
        Array shapes = emitter.get("scene_collider_rows",Array());
        Ref<NBNativeVMSystem> sys = player->get("_native_system");
        if (sys.is_valid())
            volume_state = sys->get_interface_state();
        Dictionary gprog = plan.get("grid_stages", Dictionary());
        if (bool(gprog.get("gas3d", false)) &&
            (bool(gprog.get("density_only", false)) || bool(gprog.get("has_volume_carrier", false)) || bool(gprog.get("incident_cache", false)))) {
            Node3D *p3 = Object::cast_to<Node3D>(player);
            Dictionary illumination = collect_fluid_scene_lights(p3, plan);
            if (bool(gprog.get("incident_cache", false))) {
                // Resolve the selected graph by parameter name. Recompiling a
                // static switch may change every shader uniform ordinal.
                Dictionary transfer;
                for (const Variant &item : Array(emitter.get("renderers", Array()))) {
                    const Dictionary draw = item;
                    const Array materials = draw.get("materials", Array());
                    if (materials.is_empty()) continue;
                    Ref<ShaderMaterial> mat = materials[0];
                    if (mat.is_null() || !mat->has_meta("_nb_grid_box")) continue;
                    const Variant budget = mat->get_shader_parameter("nb_volume_max_steps");
                    if (budget.get_type() == Variant::INT)
                        transfer["max_steps"] = budget;
                    const Dictionary program = mat->get_meta("angara_fx_material_program", Dictionary());
                    for (const Variant &binding : Array(program.get("bindings", Array()))) {
                        const Dictionary row = binding;
                        const String key = row.get("parameter", "");
                        if (key != "DensityOffset" && key != "DensityRange" &&
                            key != "DensityGain" && key != "ConstantExtinction") continue;
                        const Variant value = mat->get_shader_parameter(row["uniform"]);
                        if (value.get_type() == Variant::FLOAT && std::isfinite(double(value)))
                            transfer[key] = value;
                    }
                }
                parameters["_NB.VolumeTransfer"] = transfer;
                // The legacy density shader receives phase-weighted light. The
                // material integrator applies 1/(4*pi) itself, once per sample.
                for (const Variant &value : Array(illumination.get("lights", Array()))) {
                    Dictionary light = value;
                    light["col"] = Vector3(light["col"]) * (4.f * 3.14159265358979323846f);
                }
                illumination["ambient"] = Vector3(illumination.get("ambient", Vector3())) * (4.f * 3.14159265358979323846f);
            }
            parameters["_NB.FluidSceneLights"] = illumination;
            if (p3 && float(double(parameters.get("Emitter.MovingGridWorldSpace", 0.0))) > 0.5f) {
                Vector3 gpos_m = p3->get_global_position();
                Vector3 gpos_ue(-gpos_m.z * 100.0f, gpos_m.x * 100.0f, gpos_m.y * 100.0f);
                Variant base_v = parameters.get("Emitter.BaseWorldToLocal3", parameters.get("Emitter.WorldToLocal3", Variant()));
                Vector4 bw(0, 0, 0, 1);
                if (base_v.get_type() == Variant::ARRAY) {
                    Array ba = base_v;
                    if (ba.size() >= 3) bw = Vector4(float(double(ba[0])), float(double(ba[1])), float(double(ba[2])), 1.0f);
                } else if (base_v.get_type() == Variant::VECTOR4) {
                    bw = base_v;
                }
                Array cur_w;
                cur_w.append(bw.x - gpos_ue.x);
                cur_w.append(bw.y - gpos_ue.y);
                cur_w.append(bw.z - gpos_ue.z);
                cur_w.append(1.0);
                parameters["Emitter.WorldToLocal3"] = cur_w;
            }
        }
        succeeded = native->step_grids(parameters, player->get("_emitters"), volume_state, shapes);
        if (succeeded && emitter.has("source_grid_dispatch_counts")) {
            const Vector2i counts = emitter["source_grid_dispatch_counts"];
            const bool reset = !emitter.has("source_grid_initialized");
            emitter["source_grid_initialized"] = true;
            emitter["pending_grid_dispatches"] = reset ? counts.x : counts.y;
        }
        if (succeeded) {
            bool rebind_vol = native->consume_volumes_dirty();
            if (native->has_meta("_nb_trace_grid_publication") && bool(native->get_meta("_nb_trace_grid_publication")))
                native->set_meta("_nb_grid_rebind", rebind_vol);
            Dictionary vols = rebind_vol ? native->get_volume_textures() : Dictionary();
            Array renderers = emitter.get("renderers", Array());
            bool any_bindings = false;
            for (int r = 0; r < renderers.size(); ++r) {
                Dictionary rd = renderers[r];
                if (!rd.has("_cached_mat_param_bindings") || !Array(rd["_cached_mat_param_bindings"]).is_empty()) {
                    any_bindings = true;
                    break;
                }
            }
            Dictionary mat_params = parameters;
            if (any_bindings) {
                Dictionary grid_prog = plan.get("grid_stages", Dictionary());
                Dictionary curves = grid_prog.get("render_curves", Dictionary());
                Dictionary em_vars = emitter.get("variables", Dictionary());
                Dictionary em_cache = emitter.get("variable_cache", Dictionary());
                Dictionary sys_flat;
                Array sys_aliases;
                if (bool(emitter.get("_vars_from_system_only", false))) {
                    Ref<NBNativeVMSystem> sys_ref = emitter.get("_system_ref", Variant());
                    if (sys_ref.is_valid()) {
                        sys_flat = sys_ref->flat_values_cached();
                        sys_aliases = emitter.get("system_variable_aliases", Array());
                    }
                }
                if (!curves.is_empty() || !sys_flat.is_empty() || !em_vars.is_empty() || !em_cache.is_empty()) {
                    mat_params = parameters.duplicate();
                    if (!sys_flat.is_empty()) {
                        mat_params.merge(sys_flat, true);
                        for (int i = 0; i + 1 < sys_aliases.size(); i += 2) {
                            const Variant &src_key = sys_aliases[i];
                            if (sys_flat.has(src_key))
                                mat_params[sys_aliases[i + 1]] = sys_flat[src_key];
                        }
                    }
                    if (!em_vars.is_empty())
                        mat_params.merge(em_vars, true);
                    if (!em_cache.is_empty())
                        mat_params.merge(em_cache, true);
                    if (!curves.is_empty())
                        mat_params.merge(curves, true);
                }
            }
            for (int r = 0; r < renderers.size(); ++r) {
                if (rebind_vol)
                    NBNativeRendererGeometry::bind_renderer_volumes(renderers[r], vols);
                if (any_bindings)
                    NBNativeRendererGeometry::bind_renderer_material_parameters(renderers[r], mat_params);
            }
        }
    }
    if(profile) emitter["gpu_controller_timings_usec"]=phases;
    if (!succeeded) {
        Array diagnostics = player->get("diagnostics");
        Dictionary d;
        d["severity"] = "error";
        d["emitter"] = emitter_name(emitter);
        d["message"] = gpu->get("error_message");
        diagnostics.append(d);
        gpu->call("dispose");
        emitter["gpu_failed"] = true;
        emitter.erase("gpu_buffer");
        emitter.erase("particle_projection_pending");
        Array particles = emitter["particles"];
        NBNativeParticleView::clear_particles(emitter);
        return;
    }
    if(resident_only) {
        Ref<NBNativeVMReaders> readers = player->get("_particle_readers");
        if (readers.is_valid() && readers->has_readers()) {
            Ref<NBNativeGPUParticleBuffer> gbuf = emitter.get("gpu_buffer", Variant());
            if (gbuf.is_valid()) {
                Dictionary snap = gbuf->snapshot();
                Array pts = snap.get("particles", Array());
                readers->publish_gpu(emitter_name(emitter), pts, emitter);
            }
        }
        return;
    }
    Array particles = emitter["particles"];
    std::vector<Dictionary> rows;
    for (int n = 0; n < particles.size(); ++n) {
        Dictionary p = particles[n];
        if (bool(p["alive"]))
            rows.push_back(p);
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Dictionary &a, const Dictionary &b) {
        return int64_t(a["gpu_output_index"]) < int64_t(b["gpu_output_index"]);
    });
    TypedArray<Dictionary> survivors;
    for (auto &row : rows)
        survivors.append(row);
    emitter["particles"] = survivors;
    Ref<NBNativeVMReaders> readers = player->get("_particle_readers");
    if (readers.is_valid() && readers->has_readers())
        readers->publish_gpu(emitter_name(emitter), survivors, emitter);
}
} // namespace godot
