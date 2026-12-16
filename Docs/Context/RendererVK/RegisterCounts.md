# Register counts: measure them, the current numbers, the rules

> Part of the RendererVK documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

The register count and the spill (local memory) of every shader: how to measure them (the pipeline statistics), the current number
of each measured shader, where the peaks are, and the measured rules that lower them.

**Code:** `Device::logPipelineStatistics` (`Code/RendererVK/Private/Objects/Device.cpp`), the tweak "Renderer/Log pipeline stats",
the output `Assets/Local/pipeline_stats.txt`.

**See also:** [HalfFloats.md](HalfFloats.md) (fp16: when half math lowers the count), [ShaderCost.md](ShaderCost.md) (the other
measured rules: hoisted work, the sun shadow, interpolants, ray marches), [Shaders.md](Shaders.md) (compile, the lit core's defines).

## Measure

```
Build/Code/App/RelWithDebInfo/App.exe --quit-after 20 --tweak "Renderer/Log pipeline stats=1"
```

Then read `Assets/Local/pipeline_stats.txt`: one tab-separated line per shader stage - `<debug name> <VS|FS|CS> Register Count=..
Binary Size=.. Local Memory Size=.. ...` (also in the log).

* **The file holds one run**: the next run overwrites it, so copy it before a before / after comparison. F5 in a running App
  re-creates the pipelines and appends a new block.
* Measure **RelWithDebInfo** for real numbers: Debug adds `SHADER_STATS` to the cull shaders.
* **After a measurement, update [Current numbers](#current-numbers)** when a shader's number changed.

### Read the result

* **Register Count sets the occupancy**; a non-zero **Local Memory Size** is spilled registers or dynamically indexed local arrays
  (both go through L1TEX). The demand of a shader = registers x 4 + local memory, in bytes per thread.
* Integers print their low 32 bits: the NVIDIA driver reports Local Memory Size as 2^36 + bytes.
* The driver moves its register / spill split by +-16 B on neutral changes, so re-measure before trusting a 16 B difference.
* Compute and graphics pipelines (every variant) report under their debug name; ImGui's do not.
* **The `#n` suffix of a variant follows the pipeline creation order, which is not fixed** - compare the lit variants as a group.

### How it works

`VK_KHR_pipeline_executable_properties` (optional, enabled when offered). **"Renderer/Log pipeline stats"** (off): pipelines created
while it is on carry `CAPTURE_STATISTICS`, and `Device::logPipelineStatistics` writes their lines. NVIDIA returns no internal
representations (no SASS) through it, so bisecting (below) is the only way to locate a peak.

### Find a peak

**Find what holds the register count by stubbing, one part at a time** (~30 s a try): the voxel march shader was 48 with its loop
stubbed AND with its ray setup's extra passes stubbed - two separate peaks, each to cut. How to make a stub that still measures
something: "Find what is slow" in [ShaderCost.md](ShaderCost.md).

## Current numbers

Registers / local memory in bytes per thread, and the binary size; RelWithDebInfo, RTX 4090. Measured with the locked tweaks baked, the
RT sun shadow off (PCSS), the RT light shadows on, parallax (`TERRAIN_POM`) off, "Trees/Voxel shadows" off, the cloud vortex off and 8
force teams: another setting compiles other code. One `.fs` line of the file can share its name with another pipeline (`shadow_depth.fs.glsl`
is the main casters first, then the far trees' `tree_shadow_far.vs`).

### Meshes

| Shader | FS / CS | KB | VS |
|---|---|---|---|
| instanced_indirect (lit) | 64/32 (opaque, masked, blended alike) | 93 (blended 79) | 48/0 |
| instanced_indirect_unlit | 25/0 (no motion output: 20/0) | 3 | 46/0 (no motion output: 31/0) |
| instanced_indirect_rock | 64/16 | 126 | 34/0 |
| decal | 53/0 | 15 | 35/0 |
| beam_card | 39/0 | 7 | 32/0 |
| debug_line | 16/0 | 1 | 16/0 |
| skinning | 54/0 | 5 | |

### Culls and shadow casters

| Shader | FS / CS | KB | VS |
|---|---|---|---|
| instanced_indirect.cs (the main cull) | 46/0 | 20 | |
| instanced_indirect_shadow.cs (the shadow cull) | 39/0 | 15 | |
| draw_compact | 58/0 (5 lists: main), 43/0 (2 lists: shadow) | 7, 4 | |
| shadow_depth | 16/0 | 1 | 39/0 (the far trees' tree_shadow_far 34/0) |
| tree_shadow_depth | 16/0 (the billboards alone; 40/0 with "Trees/Voxel shadows" on, which compiles the voxel caster's march in) | 1 | 51/0 |
| light_grid | 33/0 | 10 | |

### Trees

| Shader | FS / CS | KB | VS |
|---|---|---|---|
| instanced_indirect_tree | 64/0 | 109 | 40/0 |
| tree_voxel_march | 48/0 (near and far) | 17 | near 80/0, far 48/0 |
| instanced_indirect_tree_voxel (the voxels' lighting) | 64/0 (the driver's pick: 56/48 before the shadow's mid-plane point - [TreeVoxels.md](TreeVoxels.md)) | 82 | 16/0 |
| tree_voxel_far | 33/0 (the shadow list 35/0; passes 1 and 2 16/0) | 6, 9 | |
| tree_volume_splat | 56/0 (floor passes 37/0, 40/0) | 54 | |
| tree_volume_records / far / resolve | 31/0 / 26/0 / 40/0 | 8 / 19 / 9 | |
| tree_volume_clear / copy / floor_smooth | 16/0 / 17/0 / 21/0 | 1 / 2 / 2 | |
| tree_volume_floor_max | 20/0 (dilate 40/0) | 2, 7 | |
| tree_volume_march | 64/0 (hand-over 64/0) | 32, 50 | |
| tree_volume_apply | 16/0 | 1 | 16/0 |

### Grass and clutter

| Shader | FS / CS | KB | VS |
|---|---|---|---|
| grass | 56/32 (the far rings' simple variant 56/16) | 71, 52 | 56/0 (the near shadow casters 44/0) |
| grass_cull | 48/0 | 21 | |
| clutter | 64/16 | 93 | 30/0 (near casters 19/0) |
| clutter_flower | 64/16 (textured alike) | 74 | 70/0 (textured 72/0, near casters 39/0) |
| clutter_cull / prefix / scatter | 80/0 / 19/0 / 20/0 | 63 / 2 / 1 | |

### Terrain, snow

| Shader | FS / CS | KB | VS |
|---|---|---|---|
| instanced_indirect_terrain (the ground) | 64/32 | 166 | 30/0 |
| the tessellated ground | 72/32 (64/64 with the snow state and the wet-snow reflection out: the driver trades) | 213 | 30/0, TCS 46/0, TES 47/0 |
| terrain_film | 64/32 | 100 | 33/0 |
| terrain_wetness | 36/0 | 12 | |
| snow_cap | 56/32 | 78 | 48/0 |
| snow_cap_prepare | 47/0 | 43 | |
| snow_deform | 40/0 | 17 | |
| snow_site / snow_site_invalidate | 47/0 / 16/0 | 19 / 1 | |

### Water

| Shader | FS / CS | KB | VS |
|---|---|---|---|
| ocean | 96/64 | 349 | 30/0 |
| river | 96/48 | 177 | 31/0 |
| ocean_spectrum / ocean_fft | 35/0 / 33/0 (columns 34/0) | 4 / 3 | |
| ocean_foam / ocean_spray | 30/0 / 40/0 | 4 / 7 | |
| ocean_wake | 39/0 | 6 | |
| river_mist | 29/0 | 3 | |

### Sky, clouds, fog

| Shader | FS / CS | KB | VS |
|---|---|---|---|
| sky | 56/0 | 59 | 16/0 |
| aerial_lut | 52/0 | 23 | |
| vol_scatter / vol_integrate | 56/0 / 40/0 | 50 / 2 | |
| vol_apply | 64/16 | 86 | 16/0 |
| cloud_march | 72/0 | 63 | |
| cloud_sky | 64/0 | 63 | |
| cloud_shadow | 38/0 (54/0 with the vortex on) | 7 | |
| cloud_temporal | 48/0 | 10 | |
| cloud_apply | 40/0 | 4 | 16/0 |
| cloud_noise | 48/0 | 77, 97 | |

### Smoke and ground fog

| Shader | FS / CS | KB | VS |
|---|---|---|---|
| smoke_march | 80/16 | 85 | |
| cloud_temporal with `SMOKE_TEMPORAL` | 55/0 | 7 | |
| smoke_apply | 40/0 | 5 | 16/0 |
| smoke_sim: advect velocity (0) / density (5) | 29/0 / 38/0 | 2 / 4 | |
| smoke_sim: forces (1) | 56/0 | 11 | |
| smoke_sim: Jacobi (3) / project (4) | 40/0 / 32/0 | 4 / 4 | |
| smoke_sim: density (6) | 48/0 (without the `FLAG_FILL` test) | 13 | |
| smoke_sim: scroll (7) / restrict (8) | 28/0 / 36/0 | 2 / 3 | |
| smoke_shadow / smoke_ground | 38/0 / 26/0 | 5 / 3 | |
| ground_fog_sim | 48/0 | 15 | |

### GI, RTAO

| Shader | FS / CS | KB | VS |
|---|---|---|---|
| gi_probe_trace | 128/0 | 91 | |
| gi_sky_map | 56/0 | 203 | |
| gi_volume_bake | 55/0 | 8 | |
| gi_tlas_instances | 32/0 | 8 | |
| gi_probe_debug | 28/0 | 4 | 19/0 |
| rtao | 54/0 | 22 | |
| ao_temporal / ao_spatial | 40/0 / 63/0 | 8 / 18 | |

### Particles, force

| Shader | FS / CS | KB | VS |
|---|---|---|---|
| particle | 29/0 | 3 | 61/0 (29 KB) |
| particle_sim | 56/0 | 24 | |
| particle_begin / particle_emit | 16/0 / 39/0 (GPU spawn 27/0) | 2 / 6 | |
| force_shell | 64/48 | 165 | 34/0 |
| force_interval | 34/0 | 3 | 34/0 |
| force_union | 72/48 (8 teams; 56/32 with 2) | 124 | 16/0 |
| force_union_upsample | 48/0 | 4 | 16/0 |
| force_emitter / force_query | 56/0 / 37/0 | 19 / 5 | |
| force_bake / force_shellbake | 40/0 / 40/0 | 4 / 5 | |

### Post-processing

| Shader | FS / CS | KB | VS |
|---|---|---|---|
| taa / dlss_mvec | 56/0 / 21/0 | 10 / 4 | |
| motion_blur_tiles / motion_blur_neighbor | 25/0 / 22/0 | 2 / 2 | |
| bloom_downsample / bloom_upsample | 40/0 / 40/0 | 2 / 2 | |
| eyeadapt_histogram / eyeadapt_reduce | 33/0 / 16/0 | 17 / 1 | |
| composite | 37/0 | 4 | 16/0 |

## Where the peaks are (bisected)

* There is NO single peak left in the lit core or the ocean - removing the PCSS
  search, the light shadow rays, the underwater sun transmittance, the relief sun gate or the two-cascade border PCSS,
  EACH ONE alone, leaves the demand (regs + local / 4) the same; the ocean likewise for its underside path, light loop
  and scene rays.
* The terrain splat alone is ~54 registers (63 tessellated).
* In gi_probe_trace the sun ray, the light loop and the bounce each add ~16 over a ~80 base; `[[dont_unroll]]` on the ray
  loop and shared-memory accumulators (RMW or `atomicAdd`) were no better.
* **The film's peak is its light loop's shadow rays**: shadowless film highlights
  would be the lever, a visual trade (a light behind a wall would glint on a puddle).
* The terrain TES's cost is the relief taps plus `terrainLayers` (the climate walk per tessellated vertex), whose per-layer
  indices cannot be interpolated across a patch.
* What is left is structural: split a peak into its own pass (the film's overlay
  precedent), or a thread-per-ray trace.

## The rules

The rules for fp16 values are in [HalfFloats.md](HalfFloats.md). Register rules of one feature stay with it: the sun shadow first,
the ray marches and the atmosphere marches in [ShaderCost.md](ShaderCost.md), the lit core's defines in [Shaders.md](Shaders.md).

### In any shader

* **Fold before the peak.** The ocean top side and the terrain film are LINEAR in their traced radiances:
  `final = body * bodyWeight + mirror * mirrorWeight + C`, so the glint, SSS, the bubble cloud, the blur's sky share
  and the foam fold into one half `C` BEFORE the traces (see both shaders). The bubble cloud is
  `ocean_bubbles.inc.glsl`, shared by both; the ocean's parallax tap for its coverage runs before the sun shadow ray,
  so only one float of it is live across that query. Per-frame constants go to the UBO instead
  (`u_ocean_bubbleSun` / `bubbleSky`: the ocean keeps one per-pixel `exp` in `oceanBubbleRadianceFrame`; the film's
  depth is per pixel, so it keeps the full `oceanBubbleRadiance`).
* **One light loop per shader** (large + cell lights in one loop): every `doLightShadowed` call inlines all light
  types plus the shadow ray query. Merging a double loop cut 36-40 KB of code each in the ocean and the film, and
  vol_scatter's single loop (`volLightScatter` inlines a ray query) cut its registers. The GI trace's
  `giGatherDirect` (gi_direct.inc.glsl) likewise: 104 -> 89 KB, its 128 registers and its time as before.
* **Write a dual-source OUTPUT at each return, never as an up-front default.** An `out_factor = vec4(0)` at the top
  of main kept the output live through the whole shader once one store became dynamic (+16 B on the ocean).
* **Keep the accumulators few across a ray query:** fold the result into one accumulator before the loop / trace,
  and rebuild cheap values (a reprojection ray, the camera forward, a cell index) after it, rather than holding them
  (vol_scatter, the river's `traceRiverBody` builds its in-scatter after the trace).
* **Fewer live VALUES is the only lever.** Rebuilding loop-invariant values per iteration does not help: the compiler hoists
  them back out.
* **The light loops' `min(count, MAX)` in `gi_direct.inc.glsl` and `particle.vs.glsl` stay**, although the counts are
  written capped: without them gi_probe_trace went 96 -> 125 registers and the particle VS 56 -> 61 (an unbounded
  loop; measured on older versions: they are 128 and 61 now, with the `min`). The lit / ocean / river / film / vol_scatter loops read the counts raw at no cost.
* **Terrain register savers:** `ClimatePick` (terrain_splat.inc.glsl) packs its three indices into one uint (8 bits
  each), and `pickClimate` keeps its running weights in HALF. **`terrainFbm` is `[[dont_unroll]]`** (its includers
  enable GL_EXT_control_flow_attributes): unrolled, the 12 corner hashes overlapped and cost the TES ~20 registers.

### In a fragment shader

* **The tree fragment shaders hold nothing for the output across the lit core**: LitTree writes alpha 1 (no
  blending: the texture's alpha and the material's opacity were two values live to the end, across the light loop),
  and the voxel FS forms its depth and motion vector AFTER the lighting, from the position.
* **A world position rebuilt in a lit-core fragment costs registers, whatever it is rebuilt from** (the clutter: from
  its camera-relative interpolant, 64 / 16 B -> 72 / 32 B; the voxel tier's box version: from its grid coordinate and
  the tree's record, 56 / 32 B -> 64 / 0). It stays an interpolant where there is one (the voxel lighting has none: a
  full-screen draw, 64 / 0). A value read only AFTER the lit core (the voxel tier's motion) is free to work out there.
* **A second pass over the same inputs costs registers even when the passes run one after the other**: the inputs
  stay live across the first pass's temporaries (three slab tests of one ray took 8 registers more than one - leaner passes
  did not help, only fewer). A loop counter beside a distance limit, an end value beside the running one, and a value the
  compiler shares with a later use (the pixel's direction, used again after the loop) are each a register across the loop.

### In a vertex shader

* **Statement order sets a vertex shader's registers.** In instanced_indirect.vs.glsl the wind is worked out BEFORE the
  vertex's own transform: the transformed position and normal held across the wind were 15 registers of the generic
  lit VS (63 -> 48; unlit 62 -> 48, tree 48 -> 40). Same rule in a helper: `treeWindOfTree` evaluates the gusts first
  and returns no early zero, so nothing of the tree is held across them (the main cull 53 -> 50). And inside
  `treeWindVertex`: the vertex's own sway (`treeWindSway`) first, the trunk's part last. The sway output for the shadow
  lookup (`out_windSway`) as "offset minus the trunk's part" cost the tree VS one register more than this order; the
  unlit VS is 46 and 31.
* **The voxel tier's two vertex shaders hold no wind path at all** (ALU, not registers: binary size is the measure). The
  near tier reads the trunk's vector from its tree's record (no record test, no per-vertex `treeWindOfTree`
  fallback) and projects the box's corners for its rectangle (16 projections for 4 vertices a tree: 80 registers,
  11.5 KB - a vertex stage that is 0.2 % of the warps). The far voxel
  trees have no wind at all (they stand still): 8 projections, 48 registers, 5.1 KB, and their cull works out no
  trunk vector. Neither works out a value that is one per tree: the fragment shaders build those from the tree's
  record and the type's box.
* **An affine proxy needs no loop over its corners.** The voxel shadow caster's rectangle (an orthographic cascade, a
  box with a shear) comes from the box's corner and three edges in clip space; the inverse of those edges maps clip
  space to the grid. With 8 projected corners and the cascade matrix's inverse its VS was 96 registers / 59 KB; it is
  54 / 39 KB.

## Tried and dropped

* gi_probe_trace's light loop without the terrain march: still 128/0, only 12 KB less code.
* The film's lights in the lit core's loop (one loop, one shadow ray per light for both lobes; less code): 80/64. The
  film surface must then be resolved BEFORE that loop and its values stay live across the shadow ray query; with the
  film surface after the loop it spilled worse. Same register count as the film's own loop, so no occupancy gain, and
  the spill cost lands on EVERY terrain pixel while the saving is only on filmed ones.
* The film's lights before its mirror (N / V then live across the lights' own ray-query peak).
* The AO upsample's tap arrays as index bits (the lit FS got worse).
