# Half floats (fp16) in the shaders

> Part of the RendererVK documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

The rules for fp16 / `float16_t` math in the shaders, which parts are half and which stay fp32, and what was tried and dropped.
**The register and spill numbers of every shader, and how to measure them, are in [RegisterCounts.md](RegisterCounts.md).**

**Code:** `Assets/Shaders/Lighting/local_lights.inc.glsl` (the `*H` BRDF), `Mesh/instanced_indirect_lit.inc.glsl` (the lit
core), `Terrain/terrain_splat.inc.glsl`, `GI/gi_probe.inc.glsl`, `GI/gi_direct.inc.glsl`; `Tools/fp16conv.ps1`.

**See also:** [RegisterCounts.md](RegisterCounts.md), [ShaderCost.md](ShaderCost.md) (the other measured rules).

## Overview

The shading of the lit, terrain, film, ocean and river fragment shaders is **fp16 math in
whole blocks**; positions, UVs, depths, ray origins / directions, ray-query and hit-attribute data stay fp32. Measure a
conversion with the register counts (registers x 4 + local memory per thread); list the fp16 <-> fp32 conversions with
**`Tools/fp16conv.ps1 <shader>.glsl`** (every OpFConvert by source line - glslang never warns about an implicit
`float16_t -> float` widening).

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
* **Packing halves by hand does NOT work on this driver:** it folds `packFloat2x16` / `unpackFloat2x16` pairs away
  (a BYTE-IDENTICAL binary). Each live half costs a full 32-bit register, so fewer live VALUES is the only lever.

The rules that are not about fp16 (fold before the peak, one light loop, statement order): "The rules" in
[RegisterCounts.md](RegisterCounts.md).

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

## Tried and dropped

* A compact half LightInfo (the compiler loads light fields at use); a D16 shadow map FOR SPEED (geometry-bound, D32 is
  compressed) - it is D16 now for its MEMORY ([SunShadows.md](SunShadows.md)).
* **Not worth it:** the GI probe buffer (the fp32 temporal HISTORY - fp16 would round small blend steps away),
  BakedWorldMap (heights), vertex attributes.
