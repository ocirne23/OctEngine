# Shader cost: measured optimization rules

> Part of the RendererVK documentation ([CONTEXT.md](CONTEXT.md)) — read that first.

What makes a shader of this engine fast or slow, each rule with its measurement: work hoisted to the UBO, the PCSS search, the
sun shadow's place, registers and statement order, interpolants (TRAM), ray marches (voxels, atmosphere), how to find a
bottleneck. Numbers as "64 / 16 B" are registers / local memory bytes per thread.

**Code:** `Assets/Shaders/` - `Lighting/shadows.inc.glsl`, `Lighting/local_lights.inc.glsl`,
`Mesh/instanced_indirect_lit.inc.glsl`, `Mesh/instanced_indirect.vs.glsl`, `Sky/atmosphere.inc.glsl`,
`Trees/tree_voxel.inc.glsl`, `Trees/tree_voxel_march.fs.glsl`, `Trees/tree_wind.inc.glsl`.

**See also:** [Shaders.md](Shaders.md) (pipeline statistics: how to measure; the lit core's defines),
[HalfFloats.md](HalfFloats.md) (fp16 rules, the current number of every shader), [TreeVoxels.md](TreeVoxels.md) and
[TreeVoxelMarch.md](TreeVoxelMarch.md) (the voxel tier these march rules come from), [Atmosphere.md](Atmosphere.md), [LightGrid.md](LightGrid.md).

## Find what is slow

* **Find what holds the register count by stubbing, one part at a time** (the pipeline statistics, ~30 s a try): the voxel
  march shader was 48 with its loop stubbed AND with its ray setup's extra passes stubbed - two separate peaks, each to cut.
* **A STUB FOR A TIMING MUST STAY A REAL SHADER.** Two ways a stub measured nothing here: (1) a compile-time stub after
  which no output is written on any path - the driver then runs no fragment shader at all (a march "setup" of 0.04 -
  0.28 ms that is 0.19 ms + the whole register count in the real shader); (2) a switch that compares a tweak's UBO value
  with a float literal for EQUALITY - it never matched, and every run fell through to another branch. Pick a variant by
  a RANGE of the value (or by a `#define`), keep the outputs written on some path, and check the binary size in the
  pipeline statistics: a variant that compiled away shows there.
* **Do not factor shared terms out by hand.** The driver's compiler already shares a subexpression across inlined
  calls. Tried on the atmosphere (a march step's density and its two optical depths use the same two exponentials, the
  same radius and the same two square roots - one `AtmosPoint` struct for all three): the binaries shrank 2 %, the time
  did not, and holding the struct across the step RAISED the register counts (sky FS 56 -> 64, cloud_sky 64 -> 72) and
  slowed the cloud march 0.33 -> 0.36 ms. What pays is less WORK: an earlier test (the clutter cull's climate fit), a
  cull by what the view can see (the far shadow casters), fewer waits ("Two samples a wait" below).

## Work hoisted to the UBO / per pixel

* **`u_sunTransmittance`** is the CPU mirror of `atmosTransmittanceToLight(0, sun, up)` (`sunTransmittance` over
  `SkyAtmosphere`, RendererUbo.cpp; **keep it in sync with atmosphere.inc.glsl**) — no shader runs the Chapman
  function per pixel or per ray for it. The sky's multiple-scattering light is the same kind of value
  (`u_sky_multiScatterLow` / `High`, `buildUboSky`; "The atmosphere" in [Atmosphere.md](Atmosphere.md)).
  It is x the sun disc's VISIBLE share above the horizon (a smooth step over +- the disc radius, "Sun Angle Cos"):
  the Chapman form gives a large but finite depth below the horizon, and a dim red sun lit the world after sunset
  (an ocean glint where the sun would be). The clouds' own sun terms do not use it (they still glow after sunset).
* `u_sunDirection` and `u_skyUp` are normalized on the CPU, so shaders use them raw.
* `u_cascadeSunSizeTexels` holds the per-cascade PCSS penumbra scale (`buildUboSunShadow`, from the matrices'
  bottom-row scalars); divide-by-PI is `* INV_PI`; the AO bilateral weights use `exp2` of the squared distance.

### `u_sunLit`: no shadow work at night

**`u_sunLit`** (a live UBO value, `registerUboValues`): 1 while the sun's radiance at the ground is above 0, 0 below
the horizon (`u_sunTransmittance` is 0 there) and in a full eclipse - worked out once per frame on the CPU. Every
reader of `sunShadowVisibility` multiplies it by that radiance, so the shaders that take their shadow with NO facing
test gate the search by `u_sunLit > 0.5` at their call site: the tree leaves, the voxels (and the
voxels' sun march), the flowers. At night each of their pixels paid the whole search for a light of 0.

* **Not inside `sunShadowVisibility`**: there the grass FS went from 56 / 32 B to 64 / 0, and every lit binary changed;
  **not at the grass's own call either** (56 / 32 B -> 64 / 16 B).
* The two SHADOW CULLS (instanced_indirect_shadow.cs.glsl, the far casters' tree_voxel_far.cs.glsl) emit no caster while it
  is 0: the shadow pass still runs and clears its maps (their layouts stay valid for the shaders that sample them x a
  radiance of 0), at 0.03 ms.
* A forest view at night: the GPU frame 9.8 -> 7.4 ms with all of it.

## The sun shadow

### The PCSS search

* PCSS takes `PCSS_BLOCKER_GATHERS` (6) blocker GATHERS (`textureGather`: 2x2 texels each, 24 texels) +
  `PCSS_FILTER_SAMPLES` (12) filter taps. The gathers stay spread over the Vogel disk; the four texels of one gather
  are neighbours.
* **Umbra early-out** (`pcssCascade`, not the border path): all 24 search texels occluded AND one
  hardware-PCF tap at the centre = 0 → return 0, the filter skipped. The centre tap guards a small hole over the
  pixel that the sparse search misses (a close grate / canopy gap the filter's small disk would see).
* The PCSS Vogel disk rotates its compile-time tap angles by ONE per-pixel `(cos, sin)` (`rotSC`) instead of a
  sincos per tap. **Keep the tap loops fully unrolled:** 4-tap batches with a run-time-indexed offset table cost ~10
  registers more.

### The sun shadow first (`SUN_SHADOW_FIRST`)

`SUN_SHADOW_FIRST`: the lit-core fragment shaders - lit, foliage, tree, the terrain GROUND,
rock, grass, clutter - not the film, terrain_film.fs.glsl, which has its own hard tap.

* `sunShadowVisibility` (the shadow + the terrain march + the eclipse + the clouds) is split out of `doSunLight`; these
  shaders call it at the top of main (LitMasked: right after its discard), before the material, from the GEOMETRIC normal (the
  lit mesh normal; the terrain's smooth mesh normal `coverN`, also when tessellated: the shadow is evaluated at the flat mesh,
  which the shadow map and the TLAS hold, and the displaced faces turned away from the sun are gated by `reliefSunGate`), and
  `doSunLight` reads `g_sunShadowFirst`. So a normal map never bends the shadow's offset; `doSunLight`'s facing test on
  the shading normal still applies.
* The shadow search is the lit FS's register peak (`pcssCascade`, with the whole
  surface live across it): taking it first freed registers in the lit FS; on the terrain it is a quality choice. The
  terrain ground takes its shadow BEFORE `terrainLayers` (so the layers and the tessellated pixel normal are not live
  across it), and computes `V` just before `computeLitColor`.

## One light shadow trace

`lightShadowVisibility` (local_lights.inc.glsl): the light kinds differ only in the
point their ray aims at (`areaLightShadowTarget`, `beamLightShadowTarget`, the light's position), so they share one
`traceLightVisibility` call. Each call site inlines the whole trace (the terrain march + the ray query with its
alpha-test loop): three sites were three copies, ~27 KB of every lit fragment shader (lit FS 107 -> 80 KB).
`LL_LIGHT_TRACE_TWO_SITES` (an includer's define, by its pipeline stats) keeps two sites - the tessellated ground: 72
registers / 32 B with one site, 64 / 48 with two.

## Memory layout

* **The GI probe buffer is `vec4[]`** (every includer declares it so; layout table at the top of gi_probe.inc.glsl): a
  probe is 6 wide loads — SH in 3, depth moments in 2, backface + relocation offset packed in 1 — not 24 scalar ones;
  the write side packs the same way. The Chebyshev weight exponent is the fixed `GI_VIS_CHEB_POWER` define (2, no
  tweak), unrolled to multiplies.
* **Terrain register savers:** `ClimatePick` (terrain_splat.inc.glsl) packs its three indices into one uint (8 bits
  each), and `pickClimate` keeps its running weights in HALF. **`terrainFbm` is `[[dont_unroll]]`** (its includers
  enable GL_EXT_control_flow_attributes): unrolled, the 12 corner hashes overlapped and cost the TES ~20 registers.

## Registers

### In a fragment shader

* **The tree fragment shaders hold nothing for the output across the lit core**: LitTree writes alpha 1 (no
  blending: the texture's alpha and the material's opacity were two values live to the end, across the light loop),
  and the voxel FS forms its depth and motion vector AFTER the lighting, from the position.
* **A world position rebuilt in a lit-core fragment costs registers, whatever it is rebuilt from** (the clutter: from
  its camera-relative interpolant, 64 / 16 B -> 72 / 32 B; the voxel tier's box version: from its grid coordinate and
  the tree's record, 56 / 32 B -> 64 / 0). It stays an interpolant where there is one (the voxel lighting has none: a
  full-screen draw, 64 / 0). A value read only AFTER the lit core (the voxel tier's motion) is free to work out there.
* **A second pass over the same inputs costs registers even when the passes run one after the other**: the inputs
  stay live across the first pass's temporaries (three slab tests of one ray: 48; one: 40 - leaner passes did not
  help, only fewer). A loop counter beside a distance limit, an end value beside the running one, and a value the
  compiler shares with a later use (the pixel's direction, used again after the loop) are each a register across the loop.

### In a vertex shader

* **Statement order sets a vertex shader's registers.** In instanced_indirect.vs.glsl the wind is worked out BEFORE the
  vertex's own transform: the transformed position and normal held across the wind were 15 registers of the generic
  lit VS (63 -> 48; unlit 62 -> 48, tree 48 -> 40). Same rule in a helper: `treeWindOfTree` evaluates the gusts first
  and returns no early zero, so nothing of the tree is held across them (the main cull 53 -> 50). And inside
  `treeWindVertex`: the vertex's own sway (`treeWindSway`) first, the trunk's part last. The sway output for the shadow
  lookup (`out_windSway`) as "offset minus the trunk's part" cost the tree VS one register more than this order; the
  unlit VS is 46 and 30.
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

## Interpolants and triangles (TRAM)

* **An interface on small triangles counts its components** (each one is a plane equation per triangle; the launch
  stall to read is the TRAM allocation). Two ways that cost no register: what only ONE kind of a shader's surfaces
  reads shares its slots with the others' (the clutter: a pebble's climate, a mushroom's local position and the other
  kinds' pattern coordinates in the same components - 28 -> 23 inputs), and flat values of a few bits pack into one
  word. **Not the world position**: rebuilt from another interpolant (the clutter's camera-relative position + the
  camera) the lit core held it across its light loop, 64 / 16 B -> 72 / 32 B.
* **What is the same for a whole TREE is a load in the fragment shader, not a flat interpolant** (each interpolated
  component is a plane equation per triangle, and the TRAM allocation is the tree ranges' launch limit). The fragment
  reads its tree's instance record at the draw slot (the origin, the rotation, the scale) and its type's entry of the
  tree set's table (the voxel grid's box), each where it is used; every pixel of the tree shares those loads. The
  vertex shader fetches nothing per tree. LitTree FS 34 -> 27 inputs at the same 64 / 16 B, its VS 44 -> 40 registers
  and 11.3 -> 8.7 KB ("The mesh leaves' sun self-shadow" in [TreeShading.md](TreeShading.md)); the
  voxel tier likewise ("THE VOXEL TIER" in [TreeVoxels.md](TreeVoxels.md)).
* **A `flat` input costs the TRAM what an interpolated one does** (measured on that tier: 13 flat components
  out, its TRAM launch stall 85 -> 53 %). The far voxel trees have no draw slot, but their record is a buffer too
  (their sorted list, the set's binding 26): both voxel tiers hand on ONE flat word, the tree.
* **The TRAM pays per TRIANGLE: a proxy that only carries a ray is a screen rectangle, not a box.** The near voxel
  tier drew its grid's box (18 to 34 front triangles a tree) for the entry point alone; it draws 2 triangles and its
  fragment shader builds the pixel's ray from `gl_FragCoord` and intersects it with the box (FS 30 inputs -> 1; TRAM
  stall 54 -> 3 %). More triangles to save pixels lost: a box of 9 rings fitted to the tree raised that tier's TRAM
  stall from 54 to 75 %. The far voxel trees and the voxel shadow caster draw the same 2 triangles (the caster's
  rectangle lies in its cascade's clip space).

## Ray marches

### Split a march from the lit core

**A march and a lit core in one fragment shader: split them.** The voxel tier's combined shader ran its whole march at
the lit core's 64 registers (its register stall was 93 % once the TRAM was out of the way; warp occupancy x registers
was constant across its versions), a ray that hit nothing paid them too, and a tree behind another one was lit and
then covered. The MARCH is its own shader in its own pass (`Trees/tree_voxel_march.fs.glsl`, 48 / 0: depth + a hit
word into an RG32UI target), the LIGHTING one full-screen draw over that target (64 / 0, once per final pixel).

**The two shaders must agree on the hit to the bit**: one include builds the ray for both from the pixel and the
tree's record, with `precise` values (`Trees/tree_voxel_ray.inc.glsl`); nothing interpolated is in it.

### The ray comes from the interpolants at each step

**A march whose loop sets the shader's register count reads its ray from the interpolants at each step.** An
interpolant costs no register between two reads; a start point and a direction worked out before the loop are held
across it. The voxel shadow caster (`tree_shadow_depth.fs.glsl`, 40 registers) scales `in_voxelGrid + in_voxelDirG * t` to
voxel coordinates inside the loop and tests the box on the sample; held as start + direction + exit distance it took
48. Its slab test for the ray's entry sits BEFORE the loop and leaves one float (`t`) behind: still 40. Where another part
sets the count (the voxel lighting's sun march: its light loop), hold them - fewer instructions a step.

### Two samples a wait

**A march that waits for each fetch takes TWO samples a wait.** Where the next sample's place does not depend on this
one's result (only the march's END does), both taps go out together and are taken in turn: the same samples, about
half the waits. The tree voxels' view and sun marches (`voxelOpacityPair`, tree_voxel.inc.glsl; "TWO STEPS A WAIT" in
[TreeVoxelMarch.md](TreeVoxelMarch.md)). Four a wait was slower than two (about as slow as one): every tap past the end is
wasted, and a march ends often.

### Cache misses bound a sparse march

**A march through sparse data is bound by its texture CACHE MISSES: find the bound with one extra thing per loop
pass.** The tree voxels' view march, each added alone: one fetch at a scattered place of its atlas + 42 %, two fetches
of texels just read + 5 %, one more dependent wait + 8 %, 45 operations + 5 % ("WHAT THE MARCH COSTS" in
[TreeVoxelMarch.md](TreeVoxelMarch.md)). A fetch that misses costs about 17 of one that hits, so what pays is fewer PLACES read (the
jump over a cube of empty bricks: one index entry, not one per brick), not less math per sample (a third less: 1.5 %).

**Skipping single SAMPLES does not remove a place**: a line is read when any sample of the ray needs it (occupancy bits per
brick, so a sample in an empty cell reads nothing: 40 % slower, "Tried" in [TreeVoxelMarch.md](TreeVoxelMarch.md)).

### One power per march

**A power per sample of a march is one power per march** where the samples only multiply: the product of the stored
values, then the power of the end value or of the value the march compares with (the tree voxels' thinning,
`voxelThinInverse` / `voxelThinLog`: the view march 9 % faster).

### The atmosphere marches

atmosphere.inc.glsl `atmosMarch`, the aerial LUT, `cloudAerialScatter`, each measured:

* **Two calls under an `if` are both worked out** (flattened). `atmosRayOD` is ONE Chapman evaluation with its
  direction and sign selected, and `AtmosRay` holds two constants, not four: aerial_lut 73 -> 64 registers, every
  sky binary 8 - 30 % smaller. A ray that only rises takes `atmosRayBeginRising` (one evaluation at the origin, not
  three).
* **A term that needs a SECOND vector across the widest point of a step costs a register step.** The
  multiple-scattering light in the saturated sun march (the saturation needs the once-scattered light apart): sky
  FS 64. On the unsaturated sky-light march it adds into the same vector: 56.
* **The light's transmittance comes FIRST in a step** (`atmosMarch`: its Chapman evaluation, then the ozone
  lengths, then the `exp`), before the sample's density and 1 / extinction. With the ozone length as one float worked
  out first and held across the rest of the step the sky FS was 64; in this order it is 56. The ozone's view part
  takes the ray's origin from `tLow` (`atmosOzoneSegment`), which the march holds already: the whole ray's ozone as a
  value of its own across the loop was gi_sky_map 56 -> 64.
* **A light at the zenith needs no Chapman evaluation** (`atmosZenithOpticalDepth`: scale height x density, the
  exponentials are `atmosDensity`'s own). The aerial LUT's sky-radiance light: 63 -> 52 registers, and a third of the
  step's evaluations gone. Within 40 km of the camera the light's `up` is under 0.4 degrees from the sample's own
  zenith: under 0.2 % in the optical depth.
* **A value from before the loop goes into one the loop holds already.** The aerial LUT's terrain shadow is marched
  FIRST (before the ray's atmosphere constants exist) and multiplied into the sun's two phases: 65 -> 63. In that
  shader the step's order is measured too, and the plain one is the lowest (52): the sun's optical depth first 54, the
  cloud shadow first 53, the optical depths added per species before `atmosTau` 53 - 55, the cloud shadow removed 61.
* **Where the colour goes is not predictable: measure both.** `atmosMarch` colours its light IN the step (one sum:
  56; a sum per species, coloured after: 72). `cloudAerialScatter` is the opposite (sums per light and species,
  coloured after: 64; the colours in the step: 72 - the compiler held every colour x phase product across it).
