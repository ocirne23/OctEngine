# Shaders: folders, compile, caches, shared rules

> Part of the RendererVK documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

The GLSL of the engine: where each shader is, includes, the runtime compile and its SPIR-V cache, the structs shared with C++,
the lit core's defines, baked toggles, `discard`, debug overlays, and how to read register counts (pipeline statistics).

**Code:** `Assets/Shaders/`, `Code/RendererVK/Private/Objects/` (Shader, ComputePipeline, GraphicsPipeline),
`Code/RendererVK/Private/Layout.ixx`.

**See also:** [ShaderCost.md](ShaderCost.md) (measured optimization rules: registers, interpolants, marches),
[HalfFloats.md](HalfFloats.md) (fp16, the current number of every shader), [FrameUbo.md](FrameUbo.md) (the generated UBO, the
per-shader reload, push blocks), [LightGrid.md](LightGrid.md).

## Folders and includes

GLSL in `Assets/Shaders/`, **compiled at runtime with glslang — shader edits need no rebuild**, and F5
calls `reloadShaders()`. `*.inc.glsl` are includes.

| Folder | Holds |
|---|---|
| `Common` | shared/ubo + small utility includes |
| `Mesh` | instanced_indirect, shadow depth, skinning, debug lines, draw compaction |
| `Lighting` | light grid, shadows, RT shadow, RTAO + AO filters |
| `GI` | probes, sky map, volume bake, `gi_direct` = the diffuse direct light at a ray hit, also used by vol_scatter |
| `PostProcess` | composite, bloom, TAA, DLSS mvecs, eye adaptation, motion blur |
| `Sky` | sky, atmosphere, clouds, volumetric fog, aerial LUT, rain occlusion |
| `Ocean`, `River` | the water |
| `Terrain` | terrain, film, wetness, grass, rocks |
| `Clutter` | the ground clutter |
| `Trees` | trees, their voxel tier, the far-tree volume |
| `Particles` | particles (+ decals) |
| `Force` | the force fields |
| `Editor` | the editor previews |

Pipelines name the full path (`"Shaders/Sky/cloud_march.cs.glsl"`). **An `#include` is a bare file name**: the includer tries
the includer's folder, the root shader's folder, then a file-name index of the whole `Shaders/` tree — so **file names must
stay unique across folders.** `Local/Shaders/` mirrors the folders.

### Shared includes

* **`mathutils.inc.glsl`** (Common/, included by shared.inc.glsl; a shader without shared.inc.glsl includes it
  itself): `quat_transform`, `quat_multiply`, the `hashU` and `pcg3d` integer hashes. Never redefine one locally.
* `motion_vector.inc.glsl`: the fragment side of the motion vectors (`fragPrevClip`, `motionVector`); fragment shaders
  only (`gl_FragCoord`). The readers' side is in shared.inc.glsl (`prevScreenUVMotion`).

## Compile

**Compile in ONE `parse()` with the includer** (`Shader::GLSLtoSPV`), never `preprocess()` + a re-parse of its
output. The SPIR-V carries full NonSemantic debug info (the `-gVS` equivalent), and one pass embeds the original
text of the file and of every include at their true lines. A re-parse embeds the flattened text, and its `#line N 0`
include epilogues keep the last include's file name, so every function after an `#include` points into that include
(Nsight: "incorrect function definition locations").

* `Local/Shaders/*.spv` is the dump of each compile (`spirv-dis` it to check the debug info). SPIR-V plus source dumps land in
  `Assets/Local/` for Aftermath crash analysis.
* The debug info may contain `OpExtInstWithForwardRefsKHR` (a debug type that refers to
  one declared later, e.g. a struct passed to a function), so `Device` enables `VK_KHR_shader_relaxed_extended_instruction`
  (`shaderRelaxedExtendedInstruction`) when the driver offers it.

## The SPIR-V cache

`Shader::GLSLtoSPV`: every compile result is stored as
`Local/ShaderCache/<path>.<key hash>.spvc` and served on the next compile of the same variant, so startup and F5
only parse the shaders that changed.

* **The KEY holds everything that is not a file:** `SPV_CACHE_VERSION`, glslang's
  version, the stage, the file path, the whole preamble (the layout constants, the live settings baked into it, the
  variant's defines, `SHADER_STATS` in Debug) and the push block. It is stored in full and compared; its hash only
  names the file.
* **The FILES are checked by content hash:** the root source, and every include the compile resolved,
  re-resolved through the same includer (so a new file that shadows an include also misses). The generated
  `ubo.generated.glsl` is checked through the UBO entries the shader's files name only (the per-shader reload in
  [FrameUbo.md](FrameUbo.md)), so a hit may embed an older declaration text in its debug info for entries it never
  reads.
* A changed file overwrites its entry; only a new define set adds a file.
* **Bump `SPV_CACHE_VERSION` when the `SpvOptions`, the target env, the entry format or the form `buildUboDeclaration` writes
  an entry in change.**
* A cache hit writes no `Local/Shaders/*.spv` dump. Delete `Local/ShaderCache/` to force a full recompile.

## Structs and interfaces shared by many shaders

### `shared.inc.glsl` mirrors `Layout.ixx`

**`shared.inc.glsl` structs must stay in sync with `Private/Layout.ixx`** (the UBO's declaration is generated
from it, see "The frame UBO and the tweak locks" ([FrameUbo.md](FrameUbo.md))).

### `OutMeshInstance` (the main cull's output)

It must stay in sync too. `OutMeshInstance` (64 B) is declared in the cull (`instanced_indirect.cs.glsl`) and in every scene
vertex shader that reads it (lit, terrain, ocean, rock, river) - a shader that declares fewer fields reads with the wrong
stride.

* On a TREE record its three "last frame" fields carry the tree's wind ([Vegetation.md](Vegetation.md) "Tree wind"),
  and the mesh index's 16 bits its TYPE in the tree set ([TreeRecords.md](TreeRecords.md) "Baked tree records"). The LitTree
  fragment shader reads the record too (its first two fields, at the draw slot its VS hands on).
* The vertex shaders index it by `gl_InstanceIndex` (the cull writes each instance at its draw slot;
  [DrawCompaction.md](DrawCompaction.md)).

### The default static-mesh VS's interpolants

**The default static-mesh VS packs its interpolants into 4 locations**: `posU` (xyz + uv.x), `normalV` (xyz + uv.y),
`tangent` (xyz + bitangent sign), flat `meshIdxMaterialIdx` at 3. The fragment shader rebuilds the bitangent. Every
FS paired with that VS (lit, unlit, the gizmos, sky) uses this layout; the terrain, rock, ocean and river VS have
their own. Beside them: `prevWorldDelta` at 4 (the motion vectors). LitTree adds three: its draw slot at 5
(flat), the vertex's voxel-grid coordinate at 6 and `windSway` at 10 (the sun shadow's lookup before the wind's
sway; [TreeShadows.md](TreeShadows.md)).

### The tree VS variants

instanced_indirect.vs.glsl with `TREE_ORIGIN` / `TREE_VOXEL`:

* `TREE_STATIC` - a tree piece never moves and is never skinned, so no previous-transform work, the motion is the wind's
  alone.
* `TREE_WIND_NO_FLUTTER` (the voxel box: no leaf-card TIP vertex); the voxel box passes payload 0 as a
  constant (the trunk bend only) and writes no normal / tangent. A tree's whole wind comes per TREE, not per vertex
  ([Vegetation.md](Vegetation.md) "Tree wind").
* `TREE_ORIGIN` and `TREE_VOXEL` hand on the tree's DRAW SLOT (one flat uint) and nothing else per tree: see "What is the same
  for a whole TREE" in [ShaderCost.md](ShaderCost.md).
* `TREE_VOXEL` (the voxel march pass's near pipeline) draws no surface at all: a screen rectangle around the tree's box
  ("THE VOXEL TIER" in [TreeVoxels.md](TreeVoxels.md)).

## `discard` and early depth

* **Only `EPipelineIndex::LitMasked` / `LitTree` / `LitTreeVoxel` discard** among the static-mesh variants
  that write depth (the lit fragment compiled with `ALPHA_MASK`, instanced_indirect_tree.fs.glsl
  and instanced_indirect_tree_voxel.fs.glsl - the last also writes `gl_FragDepth`; the
  clutter's textured flowers have their own pipeline for the same reason). A
  `discard` anywhere in a pipeline's shader costs it early depth WRITES, and with no prepass that is every opaque
  pixel's overdraw. `ObjectContainer` sends a Mask material that resolved to `LitOpaque` (after the `.oc` overrides) to
  `LitMasked`. Keep `discard` out of `LitOpaque`.
* **`discard` IS A DEMOTE, NOT AN EXIT.** The shaders compile to SPIR-V 1.6 with `shaderDemoteToHelperInvocation` on,
  and glslang emits `discard` as `OpDemoteToHelperInvocation`: the lane runs on as a HELPER (for its quad's
  derivatives) through the rest of `main`, with all its loads and texture fetches. Its stores and atomics have no effect.
  **An early out whose later code is unsafe or costly for that pixel is `discard; return;`.** Unsafe means it indexes
  with data that is not valid for that pixel. Example: the voxel lighting's no-hit pixels, whose tree 0 named a mesh's
  material as a voxel grid. That gave an MMU fault through a garbage descriptor id, on one GPU and driver only. A
  helper's stores are dropped, so a debug readback written after a `discard` never arrives either.

## The lit core (`instanced_indirect_lit.inc.glsl`)

### The RT shadow toggles are baked

**The RT shadow toggles are BAKED into the lit-core fragments** (lit, masked, transparent, terrain, rock, ...):
`LIT_RT_SUN_SHADOW` / `LIT_RT_LIGHT_SHADOWS`, always defined 0/1 from `RTParams::effectiveSunShadow()` /
`effectiveLightShadows()` (master AND toggle — the same expression as the UBO flags). The lit core `#error`s without
them. Why: register allocation covers every compiled path, so the PCSS search and the RT sun loop in one shader cost
the occupancy of the larger one. "RT/Enable RT", "RT Sun" and "RT Lights" reload the pipeline; the setter runs
BEFORE the init / idle test, because an override fires at registration and `initialize()` must build with it. The
ocean, fog and GI still read the uniforms. `computeLitColor` evaluates the sun FIRST, so no AO/GI value is live
across the shadow search.

### The includer defines

Each compiles a path OUT for a material that never takes it (two, marked, compile one IN). `SUN_SHADOW_FIRST` and
`LL_LIGHT_TRACE_TWO_SITES` are in [ShaderCost.md](ShaderCost.md).

* `LIT_NO_RTAO` - no RTAO read: the grass, the clutter and the tree voxels (a runtime flag kept the whole
  upsample compiled).
* `LIT_NO_UNDERWATER` - no water-level fetch, no underwater sun at all: the tree leaves and voxels, the grass.
* `LIT_LIGHTS_ROUGHNESS` (the includer's roughness as an expression of frame constants) - the light loop forms the
  view vector (from `u_viewPos`) and reads the roughness again per light, so neither is live across a light's
  shadow ray: the grass FS, 64 / 16 -> 56 / 32.
* `LIT_CAUSTICS` (compiles a path IN) - the underwater CAUSTIC pattern
  (`underwaterSunTransmittance`): the terrain ground only. Every other material under the water takes the
  Beer-Lambert absorption alone (`underwaterSunAbsorption`, no ocean-map taps). The pattern is the surface's fold
  field projected down the sun's direction with no occlusion, which is right on the open seabed and wrong on a mesh.
* `LIT_SNOW` (compiles a path IN; needs `SUN_SHADOW_FIRST`) - the snow's sun BRDF (`snow_brdf.inc.glsl`) as doSunLight's
  ONE BRDF and its facing exception, on the pixels `snowLitSetup` gives a snow share: the terrain ground, the rocks, the
  caps, the lit, tree and voxel FS (see The look in [SnowLook.md](SnowLook.md)). Without a call its three globals keep their
  constants (the blended lit variant). `SNOW_NO_GLINTS` (snow.inc.glsl) compiles the glints out (the voxel crowns).
  **Its register rules, each measured:** nothing of the snow may live across the AO or the light loop (the bright
  cavities' share across the AO cost the lit and tree FS 16 B, in every form); the diffuse is worked out BEFORE
  computeLitColor and enters as one half scalar (in doSunLight, or as a colour, it cost the lit FS 16 B); a branch of a
  second BRDF beside doLightH compiles both.
* `LIT_DIELECTRIC` - no metalness: the specular colour is the ONE F0 scalar (`LIT_SPECULAR_F0`, default 0.04) across
  the light loop, the diffuse takes no (1 - metalness). The two tree shaders.
* `LIT_LIGHTS_DIFFUSE` - the local lights' diffuse only (`doLightDiffuse`: the same radiance, falloff, cone, one-sided
  test and horizon fade per light kind; no view vector, no Fresnel, no GGX): the tree voxels, rough
  surfaces seen from tens of metres. The sun keeps the full BRDF. Voxel FS 64/32 -> 64/16.
* `LIT_SUN_SHADOW_HARD` - the sun's cascade shadow as ONE hardware-PCF tap (`sampleSunShadowHard`, the ocean's form;
  not on the RT sun path): the tree voxels, whose pixels are stochastic coverage. Voxel FS 64/0 -> 56/32, 10 KB less
  code; the gain in time is small (~0.1 ms of a forest view: the PCSS search is not what a voxel pixel pays for).

## Debug overlays

**Debug overlays are `#define`-driven, NEVER uniforms** — a debug switch rebuilds its pipeline (GPU idle + reload, the
wireframe pattern), so the release shader carries no debug branch at all. Examples: `SHADOW_DEBUG` (below) and
`LIGHT_GRID_DEBUG` ("LOD/Light grid/Debug mode", [LightGrid.md](LightGrid.md)), both on the lit fragments, `OCEAN_DEBUG_MODE`,
the cloud debug mode, and `FORCE_DENSITY_VIEW` ("Force/Debug/Density view", `ForceFieldPipeline::setDensityView` through
`setForceFieldParams`'s rebuild branch). Keep new ones on the same pattern.

**"Shadows/Debug mode"** (`ShadowParams::debugMode`) is BAKED as the `SHADOW_DEBUG` define into the lit and terrain
fragment variants (`StaticMeshGraphicsPipeline::setShadowDebugMode`; the listener in `Renderer` does the GPU-idle +
reload). `shadowDebugOverlay` in `shadows.inc.glsl`: 1 cascade index tint, 2 the cross-fade band (white), 3 the raw
sun visibility, 4 shadow-map texel size heat (green 5 cm → red 1 m), PCSS path only. 5 the terrain march's steps, on both
paths (`terrainMarchDebugColor`, see [Terrain](Terrain.md)). `~GameMatch`'s shadow-preset restore leaves this field alone
for the same reason.

## Pipeline statistics (register counts)

`VK_KHR_pipeline_executable_properties` (optional, enabled when offered). **"Renderer/Log pipeline
stats"** (off): pipelines created while it is on carry `CAPTURE_STATISTICS`, and
`Device::logPipelineStatistics` writes one tab-separated line per stage - `<debug name> <VS|FS|CS>
Register Count=.. Binary Size=.. Local Memory Size=.. ...` - to the log AND to
`Assets/Local/pipeline_stats.txt` (appended since startup; F5 re-creates the pipelines and appends a new
block). Unattended: `App.exe --quit-after 20 --tweak "Renderer/Log pipeline stats=1"`, then read the file.

* **Register Count sets the occupancy**; a non-zero **Local Memory Size** is spilled registers or
  dynamically indexed local arrays (both go through L1TEX). Integers print their low 32 bits: the NVIDIA
  driver reports Local Memory Size as 2^36 + bytes.
* Measure **RelWithDebInfo** for real numbers: Debug adds `SHADER_STATS` to the cull shaders.
* Compute and graphics pipelines (every variant) report under their debug name; ImGui's do not.
* **The `#n` suffix of a variant follows the pipeline creation order, which is not fixed** - compare the lit
  variants as a group.
* NVIDIA returns no internal representations (no SASS) through `VK_KHR_pipeline_executable_properties`, so
  bisecting (stub a block, re-measure) is the only way to locate a peak.
* The current numbers of every measured shader are in [HalfFloats.md](HalfFloats.md).
