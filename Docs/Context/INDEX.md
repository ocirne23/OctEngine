# Documentation index

Every doc file under `Docs/Context/`, with what it covers. This is the only index a new session has, so every doc file must be
listed here.

**How to use this table:** read the library's `CONTEXT.md` (its rules and a "to change X, read Y" index), then ONLY the topic
files (↳) of the feature you change. One file = one topic, at most about 30 KB. A feature often has a CPU half and a GPU half:
trees, rocks, rivers, ocean and clutter are in Procedural AND RendererVK. A doc that grows over 30 KB gets split, and every file
starts with what it covers, its `Code:` files and its `See also:` neighbours.

Rules for the docs (also in [`CLAUDE.md`](../../CLAUDE.md)): docs describe the current design only, and a source
file is referenced as a backticked repo path.

| Library | Covers |
|---|---|
| [FileIndex](FileIndex.md) | **Source file to doc lookup**: every `Code/` file or folder that a doc names, then the library fallback. Read it first when you need the doc for a source file |
| [Build](Build/CONTEXT.md) | How the project builds and runs: compile flags, launch targets, packs, prebuilt dependencies, the teardown order, the measurement and shader tools, the asset file formats. **Read it first for build, dependency or asset-file work** |
| ↳ [Flags](Build/Flags.md) | The global MSVC flags, the guard-removal flags, the AVX-512 rule, the Procedural diffusion override |
| ↳ [Targets](Build/Targets.md) | The output path, the asset root, the VS launch targets, the `packs` target, `SCRIPTS_STATIC` and the cooked tree |
| ↳ [Dependencies](Build/Dependencies.md) | What is in `Dependencies/`, the EASTL local patch, updating EASTL and the other prebuilt libraries |
| ↳ [Teardown](Build/Teardown.md) | The init_seg section table, construction and destruction order, the constraints, adding a global |
| ↳ [Tooling](Build/Tooling.md) | `profile.ps1`, shader register counts, fp16, the game sound viewer, the Script Editor check, the scenario and tweak inputs |
| ↳ [AssetFormats](Build/AssetFormats.md) | Every text asset format (`.oc`, `.pre`, `.clip`, `.anm`, `.apl`, `.pfx`, `.tree`, `.rock`, `.clutter`, `.dsl`, `.dat`, `.scr`) and `Assets/Local/` |
| [App](App/CONTEXT.md) | The testbed executable: **the frame loop table**, init order, testbed keys, player control, the profile report writer |
| ↳ [CommandLine](App/CommandLine.md) | Every `App.exe` flag, unattended runs, the one-shot tools |
| ↳ [Menu](App/Menu.md) | Main menu, lobby, chat, escape menu, the "Seed world" block, shared pause |
| [Core](Core/CONTEXT.md) | The two clocks + global pause, frame pacing entry, `Core.GameHud`, allocator hooks, Log, Camera, the small containers |
| ↳ [OcSTL](Core/OcSTL.md) | The `oc::` vocabulary and the EASTL backing seam, what stays `std::`, `Core.OcBit`, SmallVector |
| ↳ [BitPathTrie](Core/BitPathTrie.md) | The static path trie (format): the baked layout of the builder and of the lookup view, node layout, buckets |
| ↳ [Profiling](Core/Profiling.md) | **Measuring: `Tools/profile.ps1`**, the text report, `ProfileScope`, thread registration, GPU timings, the Profiler panel |
| ↳ [Memory](Core/Memory.md) | The memory tracker and the Memory panel (treemap, churn, VRAM view) |
| [Settings](Settings/CONTEXT.md) | **Every tweak**: `Globals::settings` (one copy of each value, read directly), the domain modules + `registerAll`, listeners (`Tweak::onChange`), and the tweak registry (`Settings.Tweaks`: groups, Saved / Synced / Runtime, overrides, locks) |
| [RendererVK](RendererVK/CONTEXT.md) | The Vulkan renderer: library-wide rules, the index, GPU crash dumps, screenshots, the editor previews, VR. **Read it first** |
| ↳ [Frame](RendererVK/Frame.md) | Frame pacing, the slot fence, the begin-frame job, **the GPU pass order**, recording vs submitting, barriers |
| ↳ [SourceLayout](RendererVK/SourceLayout.md) | Which class / file does what under `Private/`, the public API split, debug names and labels |
| ↳ [GpuUploads](RendererVK/GpuUploads.md) | Staging, ReBAR per-frame buffers, `MeshDataManager`, **the graphics-queue mutex**, memory tags |
| ↳ [FrameUbo](RendererVK/FrameUbo.md) | **The frame UBO (generated GLSL) + the tweak locks that bake it into the shaders**, push blocks |
| ↳ [Scene](RendererVK/Scene.md) | Per-frame instance flow (`renderNode`), containers and nodes, single meshes (`RenderMesh`), the sky draw, skinning, tint, emissive |
| ↳ [Streaming](RendererVK/Streaming.md) | Texture mip and mesh data streaming, the mega-buffers' sizes, mesh LODs |
| ↳ [DrawCompaction](RendererVK/DrawCompaction.md) | The culls' draw lists, draw-list compaction, DGC scratch |
| ↳ [Shaders](RendererVK/Shaders.md) | GLSL in `Assets/Shaders/`: folders, includes, compile, the SPIR-V cache, variants, `LIT_*` defines |
| ↳ [RegisterCounts](RendererVK/RegisterCounts.md) | **Register counts**: how to measure, every shader's current registers / spill, the peaks, the rules |
| ↳ [ShaderCost](RendererVK/ShaderCost.md) | **Shader optimization rules, measured**: hoisted work, interpolants, shadow filter, ray marches |
| ↳ [HalfFloats](RendererVK/HalfFloats.md) | **fp16**: the rules, what is half and what stays fp32 |
| ↳ [LightGrid](RendererVK/LightGrid.md) | The point / spot light grid: claim, gather, caps, growth |
| ↳ [Lighting](RendererVK/Lighting.md) | The scene focus, RTAO + normals, the sun cycle (time of day), beam lights |
| ↳ [GI](RendererVK/GI.md) | GI probes: grid, update, gather rays, leaks, warm-up, the TLAS build |
| ↳ [GIVolume](RendererVK/GIVolume.md) | The GI lookup, the sky map + sky SH, the irradiance volume, **the forward set's bindings** |
| ↳ [SunShadows](RendererVK/SunShadows.md) | The sun shadow cascades, their draw cost and caster culling, long-range terrain shadows |
| ↳ [Atmosphere](RendererVK/Atmosphere.md) | The sky model (humidity haze, multiple scattering), aerial perspective |
| ↳ [Clouds](RendererVK/Clouds.md) | The cloud model: layers, coverage, lightning flashes, shape, noise, clouds in the sky map, the visible sky |
| ↳ [CloudVortex](RendererVK/CloudVortex.md) | The cloud hurricane: eye, arms, eyewall, spin (the beacon's cloud hole) |
| ↳ [CloudPasses](RendererVK/CloudPasses.md) | The cloud march, its lighting and time, temporal, apply, clouds in the fog (god rays) |
| ↳ [CloudShadows](RendererVK/CloudShadows.md) | The cloud shadow map and its readers, GI under cloud shadows |
| ↳ [Smoke](RendererVK/Smoke.md) | The smoke: the clipmap, sources, disturbers, explosions, the simulation, the march, its sun shadow |
| ↳ [GroundFog](RendererVK/GroundFog.md) | The ground fog: the thickness map (forms, flows downhill, wind), its step and its march |
| ↳ [Vegetation](RendererVK/Vegetation.md) | The canopy map (sky occlusion under the trees), **the wind**, tree wind |
| ↳ [Grass](RendererVK/Grass.md) | Grass placement and geometry: patches, LODs, types, the blade, the grass cull |
| ↳ [GrassShading](RendererVK/GrassShading.md) | The grass draw and look, **the far grass tier**, the near grass shadow cascade |
| ↳ [GroundClutter](RendererVK/GroundClutter.md) | Clutter on the GPU: placement, buckets, materials, flowers, near shadows |
| ↳ [TreeRecords](RendererVK/TreeRecords.md) | Trees, bushes and world rocks on the GPU: the record pool, `RenderTreeSet`, trees in the TLAS |
| ↳ [TreeShading](RendererVK/TreeShading.md) | `LitTree`: the leaf look, transmission, self-shadow, RTAO on trees, **the ray masks**, the distance fade |
| ↳ [TreeShadows](RendererVK/TreeShadows.md) | Tree shadow casters: the shadow billboard, voxel casters, far casters |
| ↳ [TreeVoxels](RendererVK/TreeVoxels.md) | The voxel tree tier: its two passes, sparse bricks, shading, the far voxel trees |
| ↳ [TreeVoxelMarch](RendererVK/TreeVoxelMarch.md) | The voxel tree march: the ray, the loop, crown sway, its cost and what was tried |
| ↳ [FarTrees](RendererVK/FarTrees.md) | The far-tree volume: polar layout, floors, splat, the bake and its hand-over |
| ↳ [FarTreeShading](RendererVK/FarTreeShading.md) | The far-tree volume's march, light, snow, skips, half res, apply |
| ↳ [PostProcess](RendererVK/PostProcess.md) | Motion vectors, TAA bypass, motion blur, eye adaptation, tonemapping, bloom |
| ↳ [Dlss](RendererVK/Dlss.md) | DLSS / DLAA through Streamline: loading, traps, render resolution, per-frame evaluate |
| ↳ [Terrain](RendererVK/Terrain.md) | The terrain draw: `TerrainVertex`, **the terrain ray march** (no BLAS), tessellation |
| ↳ [TerrainMaterial](RendererVK/TerrainMaterial.md) | The terrain splat (climates, textures, biplanar, parallax), the rock / dead wood / cactus material |
| ↳ [TerrainWetness](RendererVK/TerrainWetness.md) | Rain on the ground: the wetness clipmap, film and puddles, wet ground; the rain occlusion map |
| ↳ [WaterSurface](RendererVK/WaterSurface.md) | Water on the GPU: the ocean simulation passes, ray rules, spray; river and lake water |
| ↳ [FactionMap](RendererVK/FactionMap.md) | The enemy / player land tint on ground, plants, rocks and fog |
| ↳ [Snow](RendererVK/Snow.md) | **The weather** (precipitation, air, snow or rain), **the snowpack**, where the snow shows, its depth |
| ↳ [SnowTracks](RendererVK/SnowTracks.md) | The deformation: footprints, trails, craters, the refill |
| ↳ [SnowShelter](RendererVK/SnowShelter.md) | The site map: no snow under roofs and crowns, the RT trace, the invalidation |
| ↳ [SnowObjects](RendererVK/SnowObjects.md) | Snow on objects: the layer (`snowApply`), the rock shell, the caps |
| ↳ [SnowLook](RendererVK/SnowLook.md) | The snow's shading: relief, albedo, sun BRDF, glints, wet snow |
| [Entity](Entity/CONTEXT.md) | The ECS: the source layout (+ its MSVC rules), entity layout + flags, adding a component, tree allocation, World, assets + tint, script glue. **Read it first** |
| ↳ [UpdatePass](Entity/UpdatePass.md) | The per-entity visit, **`CullMode`** and spatial entries, the parallel update pass, what is safe in it |
| ↳ [Spawning](Entity/Spawning.md) | Parallel spawning and destruction, the lock per resource, event safety |
| ↳ [SimLod](Entity/SimLod.md) | **SIM LOD**: focus, the visit set, tiers, the delta, dormant / wake edges |
| ↳ [Components](Entity/Components.md) | The component table, the bone-model animators (HumanoidAnimator grammar), Light |
| ↳ [StaticBake](Entity/StaticBake.md) | **`Static true`**: a prefab subtree's plain render pieces as one baked mesh with a palette material; what folds, what stays an entity |
| ↳ [GameComponents](Entity/GameComponents.md) | `GameUnit` / `GameStructure` / `GameProjectile`: tick, look, all authoring keys |
| ↳ [Multiplayer](Entity/Multiplayer.md) | **Multiplayer**: ownership, roles, the wire protocol, snapshots, the spawn stream, claims, validation, correction, ownership transfer, events, session |
| ↳ [WireFormat](Entity/WireFormat.md) | The byte layouts of every NetworkManager channel and message, flow control, redundancy, the smallest-three rule |
| [Script](Script/CONTEXT.md) | ScriptHost DLL compilation + the cooked build, the ScriptAPI ABI (append-only table, require slots, `OcArray`), the DSL rules, fault containment, the DSL subsystem |
| ↳ [DSLModel](Script/DSLModel.md) | The DSL model: symbol ownership, post-order, block nesting, per-line sequences, DSLType ranges, expression chains, placeholders |
| ↳ [Bindings](Script/Bindings.md) | `ScriptBindings` registration, emit templates, sequences and lookups, ref write-back, entry points |
| [Physics](Physics/CONTEXT.md) | box3d wrapper: the source layout (public API split), the job-driven solver + task ring, the body-command queue, bodies, shapes, layers, the water sampler |
| ↳ [PhysicsComponent](Physics/PhysicsComponent.md) | `Component Physics`: the pose between steps, suspend / park, buoyancy, contact + sensor events |
| [Particle](Particle/CONTEXT.md) | GPU particles + decals, streams, puffs, the GPU spawn path, `.pfx` effects, ParticleComponent |
| ↳ [WeatherVolumes](Particle/WeatherVolumes.md) | The rain, snow, dust and underwater particles around the camera |
| [Force](Force/CONTEXT.md) | Forcefield bubbles: the analytic field, `update()` order, the active gate, live team count, the baked pressure field, ForceComponent, tweaks |
| ↳ [ForceRendering](Force/ForceRendering.md) | The shells' draw: culling, sampled tier, union march, the force compute passes |
| ↳ [ForceMerging](Force/ForceMerging.md) | Emitter merging (the job, membership), the bubble light and its merging |
| [Spatial](Spatial/CONTEXT.md) | The spatial index: the source layout, the one update call + its kick/join window, the query API, layers, the threading contract |
| ↳ [Visibility](Spatial/Visibility.md) | Visibility stamps, the visible set, the shadow pass, culling tweaks, SIM LOD hooks, software occlusion |
| ↳ [CellBlocks](Spatial/CellBlocks.md) | The internals: the Morton hierarchy, the level grid, the record pool, the 8-lane cell blocks, the owners, the commit |
| [Nav](Nav/CONTEXT.md) | Per-team flow fields: obstacles, TeamField builds, the post-update field steps, flow + pressure fields, `Nav/*` tweaks |
| ↳ [SeedPaths](Nav/SeedPaths.md) | Goal fields (the move order), A* seed paths = crowd lanes, the rate limiter |
| ↳ [Steering](Nav/Steering.md) | Unit steering: the heading fan, stalls, live targets, `Game/Nav` tweaks |
| [Threading](Threading/CONTEXT.md) | The fiber job system for job authors: submit, wait, `ForeignWait`, post-update jobs, JobSync, worker sizing, the external helper |
| ↳ [Scheduling](Threading/Scheduling.md) | The internals: pre-emption, queues and stealing, cost measurement, JobGraph, the JobCounter invariants |
| ↳ [JobLocals](Threading/JobLocals.md) | `thread_local` and `PerWorker` in job code, the `ThreadLocalScope` pin, the alternatives to a wait, the `/Zc:threadSafeInit-` statics |
| [Procedural](Procedural/CONTEXT.md) | The six globals, parking, `ITerrainSampler` (+ climate encoding), the generated-mesh cache. **Read it first** |
| ↳ [TerrainCollider](Procedural/TerrainCollider.md) | The terrain's physics tiles |
| ↳ [Generator](Procedural/Generator.md) | `TerrainGenV3` (the diffusion generator), world origin, `TerrainPreview`, generated bounds, `TerrainSeeder`, world scale |
| ↳ [Rivers](Procedural/Rivers.md) | Rivers: the overview, the coarse network, the drawn water (`RiverSystem`), the inland water map |
| ↳ [RiverUnits](Procedural/RiverUnits.md) | `:RiverUnits`: routing at native resolution, crossings, meanders, waterfalls, lakes |
| ↳ [RiverSampler](Procedural/RiverSampler.md) | `:RiverTerrain`: the carve (channel, floodplain, gorges, lake beds) |
| ↳ [TerrainStreamer](Procedural/TerrainStreamer.md) | The terrain quadtree, node memory, residency, edge stitching, **the world datum** |
| ↳ [TerrainDataMap](Procedural/TerrainDataMap.md) | The terrain-data map, `HeightMapBaker` (water reach / flow), the splat texture bake |
| ↳ [Ocean](Procedural/Ocean.md) | `OceanGenerator`: world scale, the clipmap, sectors, the buoyancy field, wind |
| ↳ [OceanShading](Procedural/OceanShading.md) | The ocean's look: near-field detail, the wave march, foam and bubbles, the underside |
| ↳ [OceanWake](Procedural/OceanWake.md) | The wake field: bodies make waves and depressions (`Renderer::addDisturber`) |
| ↳ [Trees](Procedural/Trees.md) | Trees: the piece library, the species load (jobs), piece LODs, baked variants, the tree set |
| ↳ [TreeSpecies](Procedural/TreeSpecies.md) | **The `.tree` grammar**: every key |
| ↳ [TreeTrunks](Procedural/TreeTrunks.md) | How a trunk is generated: fork, splits, several stems, the tip |
| ↳ [TreeSpeciesList](Procedural/TreeSpeciesList.md) | Our species: their tuning, what was tried, bushes, succulents, ideal climates |
| ↳ [TreeTextures](Procedural/TreeTextures.md) | Leaf and bark textures: `.tex`, sharing, styles |
| ↳ [TreeImpostors](Procedural/TreeImpostors.md) | The bakes of the shadow billboard and the voxel grids, the crossfade, cache keys |
| ↳ [TreeWorld](Procedural/TreeWorld.md) | World placement of trees, bushes AND rocks: records, density, forests, near chunks, colliders |
| ↳ [Rocks](Procedural/Rocks.md) | Rocks: the `.rock` grammar, DEAD WOOD, ground placement |
| ↳ [Clutter](Procedural/Clutter.md) | **Ground clutter**: the `.clutter` grammar, the meshes |
| [Network](Network/CONTEXT.md) | Winsock transport: `NetHost`, deliveries/channels, handshake + encryption, abuse limits, serialization, sockets |
| [NetFuzz](NetFuzz/CONTEXT.md) | The protocol fuzzer — **the regression gate for wire changes** |
| [Audio](Audio/CONTEXT.md) | miniaudio + Steam Audio HRTF, buffers/sources, AudioComponent |
| [Animation](Animation/CONTEXT.md) | Skeletons, clips, **the `.clip` format (`ClipAsset`) and key interpolation**, key reduction, AnimationPlayer, the state machine, retargeting |
| [File](File/CONTEXT.md) | `FileSystem` (**THE disk seam**, main-thread IO assert), `FileReader`, ImageIO, AssetParser |
| ↳ [Packs](File/Packs.md) | **`.dat` packs**: layout, mount priority / disk fallback, build + in-place update |
| ↳ [SceneCache](File/SceneCache.md) | Model import (`ISceneData`), the cooked scene cache + GC, TextureConvert |
| [UI](UI/CONTEXT.md) | ImGui editor: the pipelined widget-pass job + draw-data snapshot, the prepare/render split, game layout, gizmo split |
| ↳ [Panels](UI/Panels.md) | Every panel: Scene, Content, Script Editor, Tweaks, Entity Editor, **Animation Editor**, chat, main menu, HUD overlay |
| ↳ [ScriptEditor](UI/ScriptEditor.md) | The Script Editor: the compose model, staged flows, expressions, calls and members, in-place edits, Backspace rules, save / load |
| [Input](Input/CONTEXT.md) | The window thread (`Core.Window`), the ImGui capture gate, listeners, GizmoController, VR input, camera controllers |
| [Game](Game/CONTEXT.md) | The game: the architecture rule, partitions, the frame (the three ticks), code words vs player words. **Read it first** |
| ↳ [Modes](Game/Modes.md) | The co-op sandbox world, the third-person player, crosshair aim, teams, targeting range gates |
| ↳ [CoopLight](Game/CoopLight.md) | **The light rules**: daylight burn, fields, the shadow form, demon bubbles; the beacon |
| ↳ [CoopWaves](Game/CoopWaves.md) | The night waves: size, spawn blob, unit types + costs, composition, raiders; the co-op weather |
| ↳ [CoopEvents](Game/CoopEvents.md) | The faction layer (land ownership), enemy outposts, lightning, spawn fog |
| ↳ [SaveLoad](Game/SaveLoad.md) | The F9 / F10 save, the profiling scenario |
| ↳ [Sync](Game/Sync.md) | Multiplayer sync: the sync layers, the game blob, player capsules, client intents |
| ↳ [Economy](Game/Economy.md) | The economy's index, **the Base's land** (the player-placed Base, the build radius), workers and staffing, food, buffers |
| ↳ [Areas](Game/Areas.md) | Painted Field / Mine / Timber tiles and the harvest |
| ↳ [BeamLight](Game/BeamLight.md) | Light as a resource on beams: Mirrors, Hearths, Crystal stores, the hub networks |
| ↳ [Carriers](Game/Carriers.md) | The walkers on the Road: jobs, loads, urgent needs, the road graph |
| ↳ [Munitions](Game/Munitions.md) | Cannon, Ballista, crews, Ammo works and stores |
| ↳ [Armory](Game/Armory.md) | Guards on the walls, the Watch post, the Mage tower |
| ↳ [Wards](Game/Wards.md) | The Resist / Absorb / Retaliate wards |
| ↳ [Transport](Game/Transport.md) | The cable transport job, physical cables, the cell hash |
| ↳ [Construction](Game/Construction.md) | Blueprints, health per type, rubble, the Builder's hut, grid placement, ghosts |
| ↳ [Walkway](Game/Walkway.md) | Building on water: Bridge, Gate, the Walkway's deck, stairs and legs; its tier levels, stairs between levels, ladders |
| ↳ [Tiers](Game/Tiers.md) | **Upgrade tiers**: the upgrade site, the Beacon first, what each tier gives each type, the tier's look and collider, sync and save |
| ↳ [Structures](Game/Structures.md) | What each other building does: Searchlight, Wall, Gate, Turret, Barracks, House, Healer, Road paint, Bases; store priority; structure health |
| ↳ [Labels](Game/Labels.md) | World labels, health bars, problem badges, the HUD |
| ↳ [Hotbar](Game/Hotbar.md) | The grid hotbar, the build UI and pages, keys, unit selection, interaction modes |
| ↳ [Units](Game/Units.md) | Units (split, targets, damage, far tick, parked spawns) and the player (the shield battery) |
| ↳ [Ship](Game/Ship.md) | **The players' flying ship**: the kinematic deck, the flight model, the sea rule, boarding and the helm |
| ↳ [Sound](Game/Sound.md) | **Game sound**: cues, the voice limits for crowds, the battle / horde beds, ambience, building loops |
| ↳ [SoundSynth](Game/SoundSynth.md) | How each sound is synthesized, the sound cache, `Sounds/Game/*.wav` overrides, looking at a sound |
| [DslCompiler](DslCompiler/CONTEXT.md) | **The DSL language reference** + the DslCompiler tool — how Claude authors `.dsl` scripts |
| [ScriptEditorSim](ScriptEditorSim/CONTEXT.md) | **The Script Editor with simulated keys, no window or engine** — how Claude iterates on the editor's UX: key programs, traces, screenshots, the random-key test, the typing regression file |
| [Linux](Linux/CONTEXT.md) | **The Linux (NixOS) build**: the flake (`Linux/`: the shells, the engine package, **the cost of `nix build ./Linux`**), `Linux/Linux.cmake`, the rules a code change follows to keep building with clang (header-unit wrappers, `ImguiGmf.h` / `AssimpGmf.h`), fibers, InitSeg.h's teardown as imports, CUDA diffusion, DLSS through NGX, what is off |
| ↳ [FwdAttach](Linux/FwdAttach.md) | **The global-module rewrite**: the Linux build compiles a copy of each module unit with `extern "C++"` added where clang needs it (cross-module forward declarations); the name rules, `global-names.txt`, the build steps, testing the tool on Windows |
