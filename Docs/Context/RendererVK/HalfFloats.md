# Half floats (fp16) in the shaders

> Part of the RendererVK documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

The rules for fp16 / `float16_t` math in the shaders, the current register and spill numbers of every measured shader, which
parts are half and which stay fp32, and what was tried and dropped.

**Code:** `Assets/Shaders/Lighting/local_lights.inc.glsl` (the `*H` BRDF), `Mesh/instanced_indirect_lit.inc.glsl` (the lit
core), `Terrain/terrain_splat.inc.glsl`, `GI/gi_probe.inc.glsl`, `GI/gi_direct.inc.glsl`; `Tools/fp16conv.ps1`.

**See also:** "Pipeline statistics" in [Shaders.md](Shaders.md) (how to measure), [ShaderCost.md](ShaderCost.md) (the other
register and march rules).

## How to measure

Measured on an RTX 4090. The shading of the lit, terrain, film, ocean and river fragment shaders is **fp16 math in
whole blocks**; positions, UVs, depths, ray origins / directions, ray-query and hit-attribute data stay fp32. Measure
with the pipeline stats (registers x 4 + local memory per thread); list the fp16 <-> fp32 conversions with
**`Tools/fp16conv.ps1 <shader>.glsl`** (every OpFConvert by source line - glslang never warns about an implicit
`float16_t -> float` widening).

## Current numbers

Registers / local B per thread, RelWithDebInfo. The driver moves its register/spill split by +-16 B on neutral changes, so
re-measure before trusting a 16 B difference.

| Shader | Regs / local B |
|---|---|
| lit FS | 64/32 (all variants; its VS 48/0, the unlit VS 30/0 and 46/0) |
| tree FS | 64/16 (its VS 40/0) |
| the voxel trees' march FS | 48/0 (its VS 80/0, the far trees' 48/0) |
| the voxel trees' lighting FS | 64/0 (the driver's pick: 56/48 before the shadow's mid-plane point - [TreeVoxels.md](TreeVoxels.md)) |
| the tree depth casters' FS | 16/0 (the billboards alone; 40/0 with "Trees/Voxel shadows" on, which compiles the voxel caster's march in) |
| the shadow VS | 30/0 (the far casters' tree_shadow_far.vs 37/0, the tree depth casters' tree_shadow_depth.vs 51/0) |
| tree_volume_march | 64/0 (handover 64/0) |
| tree_volume_splat | 37..56/0 |
| tree_voxel_far | 33/0 (the shadow list 35/0) |
| the main cull / the shadow cull | 46/0 / 39/0 |
| grass FS | 56/32 (the far rings' simple variant 56/16) |
| grass VS | 56/0 (53 before the blades' snow: the same 8-register allocation granule; the near casters 44/0) |
| grass cull | 48/0 |
| clutter / flower FS | 64/16 |
| flower VS | 70/0 (textured 72/0: 68 before the flowers' snow, the same allocation granule) |
| the clutter VS / clutter_cull | 30/0 / 80/0 |
| terrain ground FS | 64/48 (64/32 before the snow's shore fade and canopy shelter: its own terrainLayers carries both) |
| tessellated ground | 72/32 (64/64 with the snow state and the wet-snow reflection out: the driver trades), its TCS 46/0 and TES 47/0 |
| film | 64/32 (the film VS 33/0) |
| the terrain VS | 30/0 (tessellated 30/0) |
| ocean | 96/64 (its VS 30/0) |
| river FS | 96/48 (its VS 31/0) |
| ocean_wake | 39/0 |
| rock | 64/16 (its VS 34/0) |
| the snow caps FS / VS | 64/0 / 48/0 |
| snow_cap_prepare | 47/0 |
| snow_deform | 40/0 |
| terrain_wetness | 36/0 |
| sky.fs | 56 |
| aerial_lut | 52 |
| particle_sim / particle VS | 56 / 56 |
| rtao | 54/0 |
| vol_scatter | 56/0 |
| vol_apply FS | 64/16 |
| cloud_march | 72/0 |
| cloud_sky | 64/0 |
| cloud_shadow | 38/0 (54/0 with the vortex on) |
| cloud_temporal | 48/0 |
| gi_sky_map | 56/0 |
| gi_probe_trace | 128/0 |
| gi_volume_bake | 55/0 |
| decal | 53/0 |
| force_union FS | 72/48 (8 teams; 56/32 with 2) |
| smoke_march | 80/16 (87 KB; its temporal pass 55/0, the apply FS 40/0) |
| smoke_sim | advect 29/0 (the density's 31/0), forces 56/0 (11 KB), Jacobi 40/0, project 32/0, density 47/0 (10 KB), scroll 28/0, restrict 36/0 |
| smoke_shadow / smoke_ground | 38/0 / 26/0 |
| ground_fog_sim | 48/0 (15 KB) |

## The rules

### Precision

* **A half sum that can CANCEL needs a floor before it is normalized**: `normalize(L + V)` at V = -L (looking at the
  light through the surface) underflows its squared length to 0 and gives inf / NaN, and NaN x a zero light term is
  still NaN - a bright point at the sun's position on the ocean after sunset. `halfVectorH` (local_lights.inc.glsl)
  floors it at 1e-4 IN HALF (an fp32 sum there moved the grass FS from 64/16 to 56/48) for the SUN's BRDF
  (`doLightH`, `doLightSplitH`); the ocean takes its fp32 floored form (no register change there). NOT in the area
  lights' specular (`doAreaLightSpecularH`, the light loop - the register peak): there it took the lit and tree
  FS from 64 to 72 registers, and V = -L against an area light is a rare view.
* The scene colour target is RGBA16F, so radiance may be half where it is bounded; a light's radiance is not, so it
  is clamped to 65504 as it lands in a half accumulator.
* **fp32 stays, for a certain reason, where:** positions, UVs, depths and ray data (precision); absolute heights (a
  1 m band at 500 m altitude is 1 half step); a distance squared (overflows half past 256 m); E[x^2] - E[x]^2
  (catastrophic cancellation - the LEAN variance); a value that underflows half's normal range (0.02^4, the water's
  base alpha^2); hash inputs (`fract` of large products); the GI cascade walk (+16 B in half).

### Registers

* A half that is only STORED (math still fp32) gains nothing: it is not packed, it takes a full 32-bit register, and
  the conversions add temporaries. Only whole blocks of fp16 MATH pay.
* A value must not be live in BOTH precisions across a peak (a ray query, PCSS, the light loop): convert once,
  before it, and keep only the half copy (e.g. `computeLitColor` takes the surface half).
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
* **Packing halves by hand does NOT work on this driver:** it folds `packFloat2x16` / `unpackFloat2x16` pairs away
  (a BYTE-IDENTICAL binary). Each live half costs a full 32-bit register, so fewer live VALUES is the only lever.
  Rebuilding loop-invariant values per iteration does not help either: the compiler hoists them back out.
* **The light loops' `min(count, MAX)` in `gi_direct.inc.glsl` and `particle.vs.glsl` stay**, although the counts are
  written capped: without them gi_probe_trace went 96 -> 125 registers and the particle VS 56 -> 61 (an unbounded
  loop). The lit / ocean / river / film / vol_scatter loops read the counts raw at no cost.

## What is half, by feature

* **The direct-light BRDF** (`local_lights.inc.glsl`, the `*H` copies beside the fp32 functions): N, V, L, H, the
  dots, GGX D + visibility, Fresnel and the colour factors; each light's factor widens once, at the multiply with its
  fp32 radiance.
  * GGX D is Filament's fp16 form: `1 - NoH^2` as `|N x H|^2` (no cancellation near the peak) and the
    square after the divide (alpha^4 never forms), clamped to 65504. **Alpha must be >= 0.01** (the lit FS, the splat and
    the film clamp it).
  * Back-facing shading normals (N·V < 0, N·V clamped to 0) KEEP their specular on purpose: the
    grazing sheen on the grass comes from it (a gate on N·V <= 0 took that sheen away). Only the ANTI-LIGHT cone loses it
    (`antiLightFade`, `doLightH`: V within ~3-14° of −L, faded over |L + V| 0.25 → 0.05): there only back-facing normals
    are lit, and the almost zero `L + V` normalized in half made H noise, Fresnel → 1 and GGX at its peak - a bright DOT
    around the sun seen through the grass.
* **The lit core:** `computeLitColor(worldPos, V, f16vec3 N, f16vec3 albedo, float16_t alpha, metalness, AO)`, a half
  accumulator, half AO / bent normal; the light loop puts each light's result into half BEFORE its shadow ray
  (`lightShadowVisibility`), so no 32-bit light result is live across the query. `g_sunVisSurface` is one half scalar
  (the film rebuilds the surface sun radiance with `sunSurfaceRadiance()`), not fp32 vec3 globals live across the
  light loop.
* **The terrain splat** (`terrain_splat.inc.glsl`) is half: samples, coverages, blend weights, normals. The climate
  match and the fBm hashes stay fp32.
* **GI:** `GI_PROBE_HALF` (defined by the lit core and the ocean) adds the half interface
  `giIndirectOverPiH(worldPos, f16vec3 n)` and `giEvalSkySHH`. **The cascade walk inside stays fp32:** a half walk
  (half fetch results, half SH basis, half cascade blend - every combination tried) cost the lit FS 16 B/thread against
  the fp32 walk converted once. The reflection fog's blend is half on `giEvalSkySHH`.
* **The ocean spectrum / FFT images are RGBA16F** (`SPECTRUM_FORMAT`): the passes are memory-bound, so half storage
  pays here. The butterflies stay fp32 in shared memory.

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

## Tried and dropped

* gi_probe_trace's light loop without the terrain march: still 128/0, only 12 KB less code.
* The film's lights in the lit core's loop (one loop, one shadow ray per light for both lobes; less code): 80/64. The
  film surface must then be resolved BEFORE that loop and its values stay live across the shadow ray query; with the
  film surface after the loop it spilled worse. Same register count as the film's own loop, so no occupancy gain, and
  the spill cost lands on EVERY terrain pixel while the saving is only on filmed ones.
* The film's lights before its mirror (N / V then live across the lights' own ray-query peak).
* The AO upsample's tap arrays as index bits (the lit FS got worse).
* A compact half LightInfo (the compiler loads light fields at use); a D16 shadow map FOR SPEED (geometry-bound, D32 is
  compressed) - it is D16 now for its MEMORY ([SunShadows.md](SunShadows.md)).
* **Not worth it:** the GI probe buffer (the fp32 temporal HISTORY - fp16 would round small blend steps away),
  BakedWorldMap (heights), vertex attributes.
