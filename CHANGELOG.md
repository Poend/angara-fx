# Changelog

This file records user-visible changes to the Angara FX core. Planned work lives in the [roadmap](ROADMAP.md).

## 0.3.0

2026-12-28

- Start from a welcome screen with shortcuts for creating and opening effects. The optional Niagara Bridge 0.4.0 extension adds import actions to the welcome screen and toolbar.
- Arrange, search and fold emitter stacks. Separate preview visibility and solo controls from the undoable mute action. Switch between panels in small editor windows.
- Edit grouped properties, colors, assets and curves in a two-column inspector. Source details open on demand. Large imported collections show one page at a time.
- Frame the preview, switch backgrounds, inspect wireframes and bounds, and step in both directions. The timeline shows authored loop lengths and keeps the ruler visible while scrolling.
- Existing effects, player APIs and the runtime are unchanged. Install the matching importer alongside the new workspace if you use Niagara Bridge.

## 0.2.119

2026-12-26

- Match Niagara's triangle diagonals on tubes, segmented planes and multi-plane ribbons. Twisting or bending adjacent slices now preserves the source surface, including the last face of a triangular tube. Accurate multi-plane ribbons draw each reverse face directly after its front face.
- Preserve the current twist and width when choosing adaptive ribbon subdivisions. A cached straight centerline can no longer flatten a sharply twisting section into one segment.

## 0.2.118

2026-12-25

- Use the material's shaded normal for an unwired Fresnel input on translucent, additive and alpha-composite surfaces. Imported meshes now use the same tangent handedness as an explicit tangent-to-world transform. Explicit Fresnel inputs and the deferred mesh adapter keep their existing behavior.
- Align tube ribbon seams and multi-plane sections with the source renderer. Shaped ribbons preserve the projected width under twist, and accurate multi-plane geometry now produces the reverse faces with matching normals.
- Recognize the legacy scalar random range helper when an emitter defaults to unseeded GPU draws. Reimport affected effects to bind the compiled velocity cone draws during ordinary playback.

## 0.2.117

2026-12-25

- Bind scalar GPU random inputs by the compiled vector lane before a vector-by-float product. Ambiguous lanes still produce a diagnostic.
- Follow the verified legacy velocity cone's three compiled random draws, axis space, distribution and speed falloff. Preserve the existing sampling path for standalone effects.
- Apply the authored quaternion and inversion flag to a velocity increment in simulation space. Preserve the direction of small velocities read by other emitters.
- Compile the resolved material attribute and front material pins through the same paths as direct connections. This restores opacity, emission and vertex offsets on projected translucent meshes.
- Match the current emitter's three CPU spawn parameters using Niagara's case-insensitive names. This preserves spawn intervals, start times and group numbers when the compiled spelling differs.
- Use the compiled FLIP simulation and surface grid sizes, fill complete layers from cell centers and seed tank particles with the original grid indices and random draw when available.
- Honor the FLIP pressure stage's reset policy and the full first interior cell at closed tank walls. Surface distances now use Niagara's single index-space scale on rectangular grids.
- Evaluate the force and movement probes in order for offscreen sprite collisions. A first-probe hit can retire the particle during the same update.

## 0.2.116

2026-12-24

- Match the measured ray entry position of verified revision 33 volume captures. Live volumes keep the authored noise texture and jitter setting.
- Preserve the D3D12 anisotropy limit for particle texture inputs and match fractional GPU mip selection on Vulkan. Older resources without the source sampler settings retain their previous filtering.
- Keep the measured sampler correction for screen-aligned masked and opaque sprites in Forward+. Leave explicit levels, single-mip views and compositor sampling unchanged.
- Compile static GPU curl frequencies with the source HLSL literal precision and divisor. Preserve live frequency inputs and the original authored values.
- Respect the source system's initial owner velocity setting for VM inputs and distance-based spawning. A stationary first sample leaves position interpolation intact.
- Initialize an unwritten static mesh UV reference to the Niagara parameter map's zero vector on CPU and GPU. Preserve coordinates from mesh sampling and the texture node's separate default for an unconnected UV pin.

## 0.2.115

2026-12-24

- Evaluate material noise with the authored gradient, simplex, value or Voronoi function, including octave weights, turbulence, filter width, tiling and output range.
- Keep a CPU source's last event dataset readable during a direct transition from active to complete when the particle buffer is empty.
- Restore mesh-local positions for vertex and pixel material expressions after the renderer combines particle meshes into one draw.
- Run the legacy Initialize Ribbon 1.0 spawn graph on CPU and GPU, preserving particle values when their write switches are disabled.
- Shade FLIP surfaces with imported depth, whitewater, normal and impact inputs. Honor constant overrides on wired material function inputs.
- Preserve cylinder and cone distributions, orientation, shape vectors and random draw order on CPU and GPU.
- Resolve converted module aliases and numbered dynamic inputs, interpolate emitter values on particle spawn and include the last random subimage.
- Remove scale from mesh tangent frames, preserve two-sided view angles and apply metallic diffuse attenuation once. Match source anisotropic filtering on opaque and masked sprites when the sampler probe detects a different mip transition.
- Keep sampled positions, orientations and vectors on the same source index and read previous positions by particle ID. Distinguish the reported spawn count from the live contents of the particle buffer.
- Advance VM world time for each manual simulation step without moving the shared scene clock.
- Apply authored spring strength, tightness and damping, integrate mesh torque with the lever radius, and preserve angular velocity between simulation steps.
- Honor depth collision survival after a bounce and the pre-render view used by verified GPU capture profiles.
- Honor renderer enable bindings, signed projector axes, lifetime opacity and radial UVs for deferred decals. Choose texture resolution from projected size and bound the variant cache by texel count.
- Use Unreal arithmetic defaults and mirrored texture addressing in deferred materials. Evaluate fine textures and negative powers at the imported receiver surface with the verified texture mip range.

## 0.2.114

2026-12-23

- Keep the compiled particle random stream for indexed grid placement when the shader evaluates jitter before a disabled selection. Preserve the unused sphere and circle draws in their original slots.
- Run texture-driven particle survival on the GPU with the bound mesh UVs, explicit mip level and strict edge comparisons.
- Sample live scalar, vector and color parameters at each interpolated GPU birth time.
- Keep diagnostics from disabled emitters in authoring reports while marking them inactive for playback.

## 0.2.113

2026-12-23

- Add persistent particle triggers and automatic-rewind timelines with array tracks. Resolve float selections, vector interpolation, Boolean integer selection, initial mesh indices and conditional solver output.
- Honor explicit ribbon order before the UniqueID fallback. Read linear color channels and use Niagara's full array length for normalized color interpolation.
- Bind compiled grid counts to indexed CPU and GPU particle placement and expose normalized cell coordinates for texture sampling.
- Evaluate phase and persistent angular state when rotating particles at spawn. Read the paired nonuniform sprite-size curve from its captured Vector2D lookup table.
- Use the sampler type supplied by a connected texture object, including normal-map decoding inside material functions.
- Preserve the active device profile's sampler filter on exported texture payloads. Respect separate spatial and mip filters for explicit particle texture samples.
- Derive sprite sheet bounds from the selected renderer and accumulate loop playback time per particle, including the initial time and frame offsets.
- Treat a missing emitter execution-state column in a compiled system as disabled so that inactive event handlers cannot introduce new particles.
- Project world vectors onto the interpolated tangent basis with the same dot products as UE materials.
- Share renderer binding resolution across simulation and VM interface setup for both class-qualified and structured source references.

## 0.2.112

2026-12-23

- Apply inverse mass once for acceleration forces, preserve gravity semantics and support wind advection with surface alignment.
- Honor event spawn counts for every-particle handlers. Sample filtered skeletal bones with source-space motion, interpolation and the unbound system transform.
- Route depth collisions through scene depth and track continuous offscreen time. Retain the random stream positions of unused normal candidates when the compiled selection is disabled.
- Evaluate polar spawn curves with per-birth loop clocks, source winding, per-turn height and orientation. Honor both distance input layouts and bind imported particle samplers to their decoded texture resources.
- Compute evaluated curl from the seeded simplex derivatives. Use the source mip chain, color space and verified residency when sampling particle textures.

## 0.2.111

- Map two-component Niagara random ranges to the compiled draw that supplies both components. Preserve spawn-only values during CPU playback.
- Use the compiled sphere direction or the authored fallback when a particle coincides with a point force. Honor linear force overrides, the distance threshold and falloff on CPU and GPU.
- Recover the compiled seed of a GPU Static Mesh Location triangle sample. Select triangles from the attached mesh with the source section probabilities and interpolate the position, UV and render basis at the same point.

## 0.2.110

- Use the bound texture's color space for material and decal samples when an instance replaces the default texture. Preserve linear and sRGB views across texture object inputs.
- Match directly addressed Shape Location cylinders on CPU and GPU. Wrap the absolute height, keep whole turns on the top cap and stop requiring random draws for direct placement.

## 0.2.109

- Recognize supported Grid3D gas simulations from their source stages and enabled volume renderer across material renames and package references. Ignore statically disabled volume renderers.

## 0.2.108

- Preserve each draw's depth test when a distortion pass mixes translucent materials with and without depth testing. Non-refractive draws still contribute no distortion.

## 0.2.107

- Restore the bitangent direction of imported scene receivers for normal maps and tangent transforms. Preserve zero tangents and leave locally generated tangent frames unchanged.

## 0.2.106

- Keep event data in native particle buffers until a reader needs it. Merge adjacent event outputs in source order to avoid copying the entire emitter for each batch of births.
- Preserve zero tangent vectors from UE mesh vertices through instanced and composite particle rendering.

## 0.2.105

- Match Shape Location's box and plane samples to Niagara's random draws, including noncentral pivots, shell bands and fixed seeds on CPU and GPU.

## 0.2.104

- Keep the material's component transform separate from the raymarch box, and render live gas volumes alongside the ordered translucent particle pass.
- Respect the effective volume composition policy and exclude compiled-out auxiliary materials from the ordered particle shader. Use programmable emitter bounds and directional volumetric shadow settings for the live volume pass.
- Use the imported volume graph, pivot and lighting policy for compatible stock density grids. Follow authored source motion, emission and material controls independently of effect names.

## 0.2.103

- Preserve the independent fluid source RGBA attribute for particles transferred to paired Gas3D grids. Keep color-only writers and apply the Niagara particle reader's default for a missing GPU color attribute.

## 0.2.102

- Resolve live decal material parameters from the Niagara system dataset, emitter aliases, and per-instance inputs. Keep four-component vector values in the projected material.
- Evaluate the first verified resident texture mip in deferred decal graphs and refresh cached projectors when the bound view changes.
- Match the signed UV rotation of Unreal's CustomRotator material function for projected decals.
- Project decal roughness and metallic inputs. Light scene receivers with the source GBuffer precision and material energy settings.
- Apply camera occlusion to imported opaque and masked scene receivers, including direct light from unshadowed directional lights on Forward+.

## 0.2.101

- Keep each mesh surface's extra UV texture and original vertex indices when batching particles. Vertex animation textures now follow the same mesh coordinates in direct and composite draws.
- Use the renderer's signed tangent basis for BumpOffset and keep Niagara ParticleRandom separate from the material PerInstanceRandom initializer.
- Resolve LODs relative to a bound texture view even when the source LOD group removed leading mips before import.

## 0.2.100

2026-12-23

- Match the source projector roll and 50 cm size when a Niagara decal has no orientation or size binding. Keep explicit projector inputs and legacy rotation controls.
- Round exposed curve texture samples to the nearest half float, including the even tie rule.
- Validate new texture recovery records against the original mip fingerprints and source package. Schema 1 still requires a read-only export.

## 0.2.99

2026-12-23

- Apply renderer static switches to private material graphs for mesh, sprite and ribbon draws. Preserve shared resources and respect explicit false values.
- Build exposed curve textures from Niagara key times, channel counts and interpolation modes. Preserve the existing material texture when the data interface is absent.
- Integrate Grid3D volumes in local centimeters. Respect source step lengths, view depth limits, blue-noise jitter, reconstruction filters and luminance. Use premultiplied composition so light can be emitted even when extinction is zero.
- Retain the authored renderer identity when isolating an adapted Grid3D volume in the editor.

## 0.2.98

2026-12-22

- Find distance-field queries in compiled particle stages. Project onto the nearest sides of oriented scene boxes using a world-space field with quantized samples, half-voxel gradients and four clipmap levels.
- Respect explicit distance-field grids and planes on CPU and GPU. Preserve valid projection steps when a later sample falls outside the grid. Keep the separate velocity projection in its authored update stage.
- Restore the local-space default of material position transforms and distinguish the effect component from a mesh instance. Preserve mesh vertex color independently of the particle color.
- Resolve local primitive bounds, viewport and screen-to-world inputs in translated Custom expressions. Use each texture input's source sampler, and honor curve atlas dimensions and scalar overrides.

## 0.2.97

- Use the authored radius in centimeters when projecting particles onto a distance field. Retain the half-width fallback for modules without a radius input.

## 0.2.96

- Honor explicit texture mip levels in previously imported opaque and masked mesh materials, including the first level of a streamed texture view.

## 0.2.95

- Preserve per-texture sampler overrides when composing native surface and distortion passes. Apply native sprite anisotropic LOD correction to full and streamed mip chains.

## 0.2.94

- Apply verified host constants and the first timeline sample before simulation setup. Restore prior inputs on restart when switching profiles.

## 0.2.93

- Preserve the previous emitter age for interpolated CPU births after empty simulation ticks.

## 0.2.92

- Honor zero-initialized Niagara renderer scalar bindings when an explicitly bound User float is absent.

## 0.2.91

- Use the imported mesh tangent handedness for deferred refraction as well as surface shading.

## 0.2.90

- Match UE 5.9 VectorVM reciprocal precision for spawn intervals and interpolated particle ages.

## 0.2.89

- Correct anisotropic mip selection on rotated sprite samples from streamed texture views when the native sampler exhibits a shifted mip transition.

## 0.2.27

- Filter compositor draws consistently with preview slot selection.
- Evaluate connected Fresnel normals before masked cube shading and support pre-opaque screen-space occlusion on Forward+.

## 0.2.26

- Correct mesh tangent-space Transform handedness for individual and batched draws.
- Share scene-normal declarations across composed materials.
- Allow preview draws to be isolated while retaining the authored simulation bounds.

## 0.2.25

- Include decal renderer bounds in component bounds history used by material ObjectLocalBounds.
- Decode cleared reverse-Z scene normals without normalization and preserve valid near-plane samples.

## 0.2.24

2026-12-12

- Bind linear SubUV random starts to the compiled integer draw and respect authored frame ranges, offsets, playback scale and positive endpoints.

## 0.2.23

2026-12-12

- Use the Niagara mesh particle instance origin for ObjectPositionWS in vertex displacement and fragment shading.

## 0.2.22

2026-12-12

- Resolve grayscale texture transfer from the bound asset, including material instance overrides and linear-only texture formats.

## 0.2.21

2026-12-12

- Apply two-sided backface signs after transforming mesh tangent normals.
- Publish submitted GPU births separately from delayed death readbacks for particle count readers.

## 0.2.20

2026-12-12

- Preserve UE cubemap lookup directions and honor custom reflection normals. Correct tangent-space normal handedness on opaque and masked Niagara meshes.

## 0.2.19

2026-12-12

- Transform masked and opaque Niagara mesh tangent frames with the signed, scale-free instance basis, including existing sealed imports.

- Apply UE viewport and field-of-view scaling to two-dimensional refraction offsets.

## 0.2.18

2026-12-12

- Evaluate the InputPosition pin of ConvertVectorToPosition on CPU and GPU, including animated distance controls for mesh scale.
- Advance fractional spawn carry before multiplying by the number of particles in the source emitter.
- Consume UE GPU section and triangle alias tables when present on an imported static mesh.

## 0.2.17

2026-12-12

- Sample indexed static mesh triangles and interpolate UV0 for GPU particles using the source section and barycentric draws.
- Bind spline distance draws and use emitter age for timed spline traversal and termination.
- Apply the one-centimeter Niagara ribbon segment threshold before converting coordinates to meters.

## 0.2.16

2026-12-12

- Match Niagara GPU rounding for random ranges, spherical spawn positions, radial velocity, curl field sampling and force integration.
- Convert scene directional light energy to irradiance before native translucency volume injection. Respect physical light units when enabled.

## 0.2.15

2026-12-12

- Initialize live CPU VM batches from two clock readings and the batch storage address. Fixed test seeds still use the reproducible sequence.
- Clamp normalized GPU curve time before table indexing and use fused interpolation for the sampled values.

## 0.2.14

2026-12-12

- Preserve the unseeded draw order of sphere and quaternion helpers, including the unused circle draw in validated older imports.
- Count scheduled empty GPU stages, skip zero-time empty setup passes and support preview replay starting after earlier dispatches in a UE batch.
- Use original emitter indices for authored reset snapshots that include disabled emitters.
- Remove particle scale from both mesh tangent axes when composing Niagara geometry.

## 0.2.13

2026-12-12

- Preserve the spawn interval and first spawn time when interpolating particle reader values and calculating the first update.
- Apply distance field normals, confinement forces and flight banking in the source simulation space. Allow floating point contraction in curl noise lookups.
- Bind verified resident mip ranges on player-local masked and opaque materials. Keep sprite atlas indices constant across triangles.

## 0.2.12

2026-12-12

- Read the Niagara InputPosition pin in ConvertPositionToVector on CPU and GPU. Keep support for the legacy Position pin.
- Recognize direct particle ID, system tick and emitter seed inputs in specialized Niagara random functions.

## 0.2.11

2026-12-12

- Bind only active sprite size curves so discarded scale modes cannot disable deterministic particle sampling.
- Resolve nested random inputs, linked color, SubUV integer draws and curl noise seed bindings from the Niagara execution contract.
- Interpolate system age at spawn, apply spawn impulses and use the rotated ring tangent for mesh orientation.
- Preserve anisotropic texture filtering within resident mip ranges on oblique surfaces.

## 0.2.10

2026-12-12

- Restore deferred distortion for lit refractive surfaces that also read SceneColor. Unlit screen effects retain inline sampling.

## 0.2.9

2026-12-12

- Sample the authored disc coverage and angular distribution on CPU and GPU. Bind signed disc radius, angular and nested hue-value random draws to their original Niagara inputs.

## 0.2.8

2026-12-12

- Align sprites using authored mesh-relative facing and alignment vectors on CPU and GPU. Honor the independent write switches and expose the resulting attributes to automatic sprite renderers.

## 0.2.7

2026-12-12

- Sample authored toroidal ShapeLocation modules and use the signed radius and angular random draws.
- Draw direct SceneColor materials against the opaque scene copy without applying post-transparent distortion to their own color.

## 0.2.6

2026-12-12

- Evaluate the authored NormalizedAngle pin and signed period on CPU and GPU sine and cosine inputs. This restores time-varying RGB in the SoftTofu Lightning emitter.

## 0.2.5

2026-12-12

- Resolve CPU particle reader attribute names with Niagara case-insensitive matching.
- Apply the selected GPU RNG permutation and runtime emitter seed, axis-aligned shape rotations, and aerodynamic drag and lift curves.

## 0.2.4

2026-12-11

- Update system and emitter clocks for interpreted particle modules at each simulation step.
- Read the authored ribbon color binding and preserve signed HDR vertex colors.
- Preserve the captured texture mip range when deriving native surface and distortion shaders.

## 0.2.3

2026-12-11

Preserve authored Grid3D source emitters, upload host spline curves and account for ribbon twist in adaptive subdivision.

## 0.2.2

2026-12-11

- Correct signed fractional VM arithmetic, spawn liveness, triangle counts, raw ribbon twist units and spawn-stage velocity scaling.

## 0.2.1

December 1, 2026

- Draw the preview grid and origin axes before translucent effects so the guides do not cover the effect.
- Project Niagara decals using typed texture inputs and the authored position, orientation, size, visibility and fade bindings. RealisticBlood decals use shared opacity variants for the imported dissolve mask.

## 0.2.0

November 19, 2026 · Standalone Angara FX package.

- The addon now installs under `addons/angara_fx/`. The extension, DLL, build target and runtime metadata use the Angara FX name. Game scripts use `AngaraEffect3D`.
- Published a Windows x86-64 ZIP with the native runtime. The packaged DLL omits local checkout paths.
- Use the [0.1 upgrade instructions](README.md#upgrade-a-01-project) to update existing scenes, scripts and project settings. Script UIDs and the effect schema are preserved.

- The native build reads the version from the Godot plugin manifest. Maintainers can check a proposed release tag and the changelog before publishing. [Release guide](RELEASING.md)

## 0.1.0

November 19, 2026 · First versioned baseline.

- Create an effect in the Godot editor from emitter stacks, bind module inputs to typed user parameters, and preview the result on the timeline.
- Save an effect as a text `.tres` resource and generate a `.tscn` player scene. Game code can override a declared parameter on one instance and restore its saved default.
- Run supported particle modules on CPU or GPU with the C++ GDExtension. The Windows x86-64 example uses Forward+ and Jolt in Godot 4.7.2.
- Open the included Embers example or run the smoke test for text save/reload, CPU/GPU curl fields, and visible output. [Source at v0.1.0](https://github.com/Poend/angara-fx/tree/v0.1.0)
