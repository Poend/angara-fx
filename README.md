# Angara FX

Angara FX is a modular 3D particle editor and C++ runtime for Godot. Build an effect from emitters, preview it in the editor, and expose the controls your game needs. Two instances can share one effect file and use different emission rates, colors, or other parameters you declare.

Artists who have used Niagara will recognize the spawn and update stages. Angara FX runs entirely inside Godot. Unreal Engine integration belongs to a separate importer.

[Development roadmap](ROADMAP.md) · [Changelog](CHANGELOG.md) · [Versioning and compatibility](RELEASING.md)

## Watch the effects in Godot

https://github.com/user-attachments/assets/4f0354b6-e701-44e5-a3ae-27680a9b51ea

Three five-second shots recorded in Godot 4.7.2. The camera orbits each effect while its particles are simulated. [Download the complete reel (720p MP4)](https://github.com/Poend/angara-fx/raw/7db2da7561e66398457866a0a053cb9010f22853/.github/media/angara-fx-showcase.mp4)

| In the reel | Individual clip | What to look for |
| --- | --- | --- |
| 0:00 | [Weapon Aura](https://github.com/Poend/angara-fx/raw/7db2da7561e66398457866a0a053cb9010f22853/.github/media/weapon-aura.mp4) | Blue light and sparks follow the length of the blade. Imported from [Melee Weapon Aura VFX](https://www.fab.com/listings/a326acec-4180-4bb8-a383-4d83d3bc42dd). |
| 0:05 | [Pixie Trail](https://github.com/Poend/angara-fx/raw/7db2da7561e66398457866a0a053cb9010f22853/.github/media/pixie-trail.mp4) | A moving emitter leaves a trail around a cluster of crystals. Imported from [RPG – Crafting & Environment VFX](https://www.fab.com/listings/a5077033-9401-4b9b-9b31-031d81140604). |
| 0:10 | [Embers](https://github.com/Poend/angara-fx/raw/7db2da7561e66398457866a0a053cb9010f22853/.github/media/embers.mp4) | Sparks rise from a brazier and drift in a curl field. The effect is included in [examples/embers](examples/embers). |

The third-party effects appear here as rendered footage. The source assets remain with their respective creators.

## Install Angara FX

For Godot 4.7 on Windows x86-64, extract the [Angara FX 0.2.0 ZIP](https://github.com/Poend/angara-fx/releases/download/v0.2.0/angara-fx-0.2.0-windows-x86_64.zip) beside `project.godot`. Enable **Angara FX** in **Project Settings → Plugins**. Add an `AngaraEffect3D` node and assign your effect in the Inspector. The compiled runtime lives in `addons/angara_fx/native/bin/angara_fx_native.dll`.

### Upgrade a 0.1 project

Close Godot and save a copy of the project. Move the old addon directories outside the project before extracting 0.2. Projects that import Niagara bundles also need the matching 0.2 importer. Install both packages before migrating references.

Run the [migration tool](tools/migrate_0_1.py) from the source checkout with Python 3.9 or later. Pass the folder containing your project's `project.godot`. The first command lists affected files. The second updates their text references. Signed bundle plans retain their original bytes.

```powershell
python tools/migrate_0_1.py "C:/Projects/MyGame"
python tools/migrate_0_1.py "C:/Projects/MyGame" --apply
```

Reopen Godot and verify your saved scenes. If your own addons reference the old runtime, update their paths and player type to the 0.2 names. The tool processes project scenes, resources and game scripts outside addon directories.

## Try Embers

Tested with Godot 4.7.2 (standard single-precision build), Windows x86-64, Forward+ and Jolt Physics. The native extension manifest currently targets Windows x86-64. GPU simulation requires a compute-capable rendering device.

1. From a source checkout, [build the native extension](#build-from-source) once.
2. Open [project.godot](project.godot) in Godot and press **F5**. A plume of orange embers rises and curls.
3. Stop the game, select **Angara FX** in the editor, and use **Open .tres** to open [embers.tres](examples/embers/embers.tres). Press **Play** in the preview timeline.
4. Under **Parameters / System Settings**, lower `User.EmissionRate` from `110` to `36` particles per second. Watch the plume thin as the older sparks expire. Use **Save as** to keep your variation alongside the example.

![The Angara FX editor showing the Embers preview, its emitter stack, and the emission rate control](.github/images/embers-editor.png)

## How an effect works

| Part | What you control |
| --- | --- |
| Effect | A shared `.tres` resource holds emitters, their stages, and default user parameters. |
| Emitter | A stack of modules determines when particles spawn, which attributes they start with, and how they change over time. Available modules include bursts, initial velocity, gravity, drag, curl noise, and size curves. |
| Renderer | Sprite and mesh renderers turn particle attributes into visible geometry. Embers pairs a sprite renderer with a [Godot shader material](examples/embers/ember_material.tres). |
| Player | A 3D scene node runs an effect and holds its per-instance overrides. The native runtime provides CPU simulation and a GPU compute backend for supported modules. |

To create an effect, choose **New**, then **+ Sprite emitter**. The starter stack includes emission, lifetime, and velocity. Select a module to edit its inputs. Use **User Parameters** on the system card to declare a control, then choose it from a compatible module input’s binding menu. The preview timeline lets you pause, restart, or step through the simulation one frame at a time.

Save the effect as a `.tres`, then choose **Create player scene…** to generate a `.tscn` you can drop into a level. Both files use Godot’s standard text format and can be reviewed in a Git diff.

## Control an instance from GDScript

In the [Embers scene](examples/embers/embers.tscn), the player is a child named `Effect`. Its spawn rate is bound to the float parameter `User.EmissionRate`. With this script on the scene root, that instance emits 45 particles per second. Other instances keep their own rates.

```gdscript
extends Node3D

func _ready() -> void:
    $Effect.set_user_parameter_live("EmissionRate", 45.0)
```

The next simulation step reads the new value and existing particles keep their age. Call `$Effect.reset_user_parameter("EmissionRate")` to return to the default stored in the effect.

### Bind a distance field

An effect with a distance-field query looks for a nearby receiver in its viewport. A visible `BoxMesh` or a `BoxShape3D` on a `StaticBody3D` supplies the box sides, top and bottom. The player tracks the transform as it changes. It also accepts a plane or a uniformly scaled sphere. The automatic path selects one receiver. Use a sampled grid for a combined scene or a detailed surface.

For an explicit Godot plane, pass a unit normal and a distance in meters. This plane also constrains velocity to the surface.

```gdscript
$Effect.set_user_parameter("DistanceFieldPlane", Plane(Vector3.UP, 1.5), false)
```

For a field exported in Unreal coordinates, set `DistanceFieldGrid` to a dictionary with `dimensions` (Vector3i), `origin_cm` (Vector3), `spacing_cm` (Vector3), and `distances_cm` (PackedFloat32Array). Supply at least two samples per axis in X-fastest order, positive spacing, and signed distances in centimeters. The grid overrides automatic receivers. Each query can apply up to three successive surface projections. A query with no usable gradient leaves the particle in place unless its module kills invalid particles.

Scene boxes approximate Unreal's default non-Lumen global distance field. Use `DistanceFieldVoxelSizeCm` to set the finest spacing for a different source configuration. A sheared box uses the finite top face. Automatic fields do not reproduce arbitrary mesh detail or camera-dependent GPU page residency.

### Renderer material inputs

Renderers can select different shader branches on a shared material. The player uses a private copy of the imported graph for each distinct static override. An explicit false overrides the material default. Conflicting bindings leave the default in place.

Exposed Niagara curves are sampled over their source key times into 256 × 1 half-float textures. An absent or disabled interface preserves the material's existing texture. A change to the source keys refreshes the binding.

Grid3D materials use the local box size, voxel dimensions and renderer step factor. New volume exports include view sampling settings and the source scalar blue-noise texture when jitter is enabled. Legacy imports use the midpoint of each step. Reimport from a current bundle to obtain the original view resource.

## Build from source

Install Git, Python 3, CMake 3.24 or later, and Visual Studio 2022 with the **Desktop development with C++** workload and a Windows SDK. Run these commands from the repository root in PowerShell.

```powershell
cmake -S native/angara_fx -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target angara_fx_native --parallel 6
```

CMake fetches the pinned godot-cpp revision and writes `angara_fx_native.dll` to `addons/angara_fx/native/bin/`. For an existing local checkout of the pinned SDK, add `-DFETCHCONTENT_SOURCE_DIR_GODOT_CPP=<path>` to the first command. The revision is recorded in [CMakeLists.txt](native/angara_fx/CMakeLists.txt).

To use Angara FX in your own Godot 4.7 project, copy the built `addons/angara_fx` directory, including its DLL, to the same path under your project root. Enable **Angara FX** in **Project Settings → Plugins**. Keep the directory name because saved effects reference resources inside it.

To create the installable ZIP and its SHA-256 sidecar, run `cmake --build build --config Release --target PACKAGE`.

## Verify the build

With Godot 4.7 on your PATH, run these commands from the repository root.

```powershell
godot --editor --import
godot --resolution 960x540 --fixed-fps 60 --script res://tests/core_smoke.gd
godot --script res://tests/distance_field_receivers_test.gd
godot --script res://tests/receiver_material_test.gd
godot --script res://tests/mesh_color_test.gd
godot --script res://tests/curve_atlas_test.gd
godot --script res://tests/curve_exposure_test.gd
godot --script res://tests/custom_view_test.gd
python tools/generate_curl_fields.py --check
```

The [smoke test](tests/core_smoke.gd) edits, saves, and reopens an effect, compares CPU and GPU particle positions at three curl-field resolutions, and checks that Embers draws visible particles. Look for `failures 0` on the final line. The [field checker](tools/generate_curl_fields.py) verifies the bounds, dimensions and XYZ samples of all three resources against Niagara's baked curl fields.

## License

Angara FX is released under the [MIT License](LICENSE). The extension links godot-cpp, whose license is included in the [third-party notices](addons/angara_fx/native/THIRD_PARTY_NOTICES.txt).
