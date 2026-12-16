# Terrain material (the splat) and the rock material

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

What the ground looks like: the splat materials and how the climate, the slope and the crags pick them, the beach and the river bed, the
packed textures, the noise texture and the macro variation, height blending and parallax. Plus the material of the procedural rocks,
the dead wood and the saguaro (`LitRock`), which takes its surface from the same splat.

**Code:** `Assets/Shaders/Terrain/`: `terrain_splat.inc.glsl`, `terrain_common.inc.glsl`, `instanced_indirect_terrain.fs.glsl`,
`instanced_indirect_rock.vs.glsl` / `.fs.glsl`, `cactus.inc.glsl`; `Code/RendererVK/Private/Data/TerrainResources.ixx` / `Code/RendererVK/Private/Data/TerrainResources.cpp`,
`Code/RendererVK/Private/Pipeline/StaticMeshGraphicsPipeline.cpp`, `Code/RendererVK/Private/RendererUbo.cpp` (under `Code/RendererVK/Private/`). Tweaks: "Terrain/Textures",
"Rocks/Material", "Renderer/Textures/Anisotropy".

**See also:** [Terrain.md](Terrain.md) (the mesh, tessellation and its normals), [FactionMap.md](FactionMap.md) (the enemy / player land
tint), [TerrainWetness.md](TerrainWetness.md) (wet ground, puddles), [Snow.md](Snow.md) (the snow over the splat),
[Rocks.md](../Procedural/Rocks.md) (the rock meshes and their placement).

## Splat materials and climate boxes (`setTerrainSplatMaterials`)

**`setTerrainSplatMaterials`** registers the textures AND each material's climate box in one call, once, when the background DDS bake
finishes.

* The box (`TerrainSplatMaterial::climate`) arrives with temperature already in t01 but **precipitation still in mm/yr: its divisor is
  the live tweak "Terrain/V3/Precip for full humidity"** (`v3PrecipFullHumidity`), which `buildUboTerrain` applies every frame, so that
  tweak reaches the shader without a texture re-upload.
* **The climate table** (`TERRAIN_TEX_SOURCES`, `TerrainStreamer.cpp`): each Ground and Rock entry has a box in real units (C, mm/yr). The bands
  follow the Whittaker diagram: hot entries sit at higher precipitation than cold ones with similar vegetation. An axis at its full range means
  "does not care". **The boxes ABUT with only a narrow overlap**: a point inside two boxes scores 1.0 on both, so a wide overlap is a permanent
  50/50 mix. The blend comes from the Gaussian tails just outside each edge.
* Materials lay out `[numGround][numRock][beach?][snow?]` as ONE contiguous range (climate boxes index the same slots), but **that is
  slot order, not draw order: the shader composites ground → beach → rock → snow**, so rock covers the beach.
* **Beach and snow are OVERLAYS, not materials the climate blend can pick** — beach paints over the waterline whatever the climate, and
  snow paints over everything else, ground AND rock: the climate's permanent snow or the weather's snowpack, whichever is whiter ("Where
  the snow shows" in [Snow.md](Snow.md)). The contract is on `TerrainSplatMaterial` / `TerrainSplatCounts` (TerrainResources.ixx).

### The beach and the river bed

**The beach also paints a river's BED**: `TerrainFields::river` (the river influence, 1 in a channel, 0 past its floodplain) over
`TERRAIN_RIVER_BED_START..FULL` (0..1: the whole floodplain band), max'd with the shore band. It comes from the TERRAIN VERTEX
(`TerrainVertex`, "The terrain vertex" in [Terrain.md](Terrain.md)): the terrain VS passes `out_river` (location 4) through the
tessellation stages to both FSs; the grass and clutter culls read it from the mesh with `grassGroundRiver`, over the same triangle as the
height, so the bed's grass and clutter follow the ground's layers. The ocean's seabed splat sets it 0.

### The splat shaping defaults: slope, crag, snow ("Terrain/Textures/*")

* Slope is `1 - N.y`; 0.30 = 45°, about where soil genuinely stops holding, which is also about the steepest the diffusion model's
  30 m/px field reaches - so on V3 terrain the CRAG test ("Crag relief start / full (m)") is what puts rock on mountains.
* Snow has its own slope ramp ("Snow slope start / full") and lies over ground AND rock. The snow temperature band sits well below 0 °C
  because **mean annual temperature below freezing is NOT permanent snow — Siberia averages −10 °C and is forest.**
* The crag wander exists because V3's macro altitude is nearly flat across one mountain, so **the raw crag test traces an elevation
  contour right across a range.** The crag thresholds are model-scale metres, scaled by `setTerrainCragScale`.

## The textures and the sampling

### Three packed textures per material

**Per material THREE textures, packed** (Procedural's bake; one fetch fewer per layer than an ARM texture):

* diffuse = sRGB albedo + linear ROUGHNESS in the alpha (BC3);
* normal (BC5 sets `MATERIAL_FLAG_BC5_NORMAL`);
* height = HEIGHT (R, 0.5 = flat) + AO (G) (BC5).

**Metalness is always 0** (`metalRoughnessTexIdx` stays none).

**`MaterialInfo` has no free slot, so the height + AO index rides the UBO per slot** (`u_terrain_splatHeightTex[s >> 2][s & 3]`,
0xFFFF = flat, AO 1), like the climate boxes. **The splat reads its other texture indices from the UBO too**
(`u_terrain_splatTex[s >> 1]`, .xy even slot / .zw odd: diffuse | normal << 16, BC5 flag; `terrainSplatTex()`), not from
`in_materialInfos`: no fetch waits on a storage-buffer load first. `sampleTerrainXZ` issues its three fetches back to back. The
materials are still registered (`addMaterials`) for everything else.

### Biplanar rock (`sampleTerrainTriplanar`)

**Rock is BIPLANAR** (`sampleTerrainTriplanar`, kept its name): only the two world projections the normal leans on most are sampled, each
weight being |n| MINUS the smallest |n| (0 for the plane being dropped where the second and third swap: no seam); a second plane under
`BIPLANAR_WMIN` (5%) of the pair is skipped too. At most 2 x 2 taps + the height/AO tap. Roughness rides each plane's diffuse alpha;
height AND AO come from the top plane (uvY) alone, so on a steep face the AO is the top projection's, stretched (it multiplies only the
ambient term).

### The terrain noise texture, crag wander, macro variation

**The terrain NOISE texture** (`TerrainResources::createNoiseTexture`, made once in `initSharedBuffers`; `u_terrain_noiseTex`): 512²
RGBA8, tileable, box mips. R, G = two gradient fBms (8 lattice cells per tile, 4 octaves, stretched to 0..1); B = a value fBm (16 cells,
3 octaves, 0..1); A = THE GRASS VALUE NOISE's lattice (`grassUnit(grassHash2(cell))` per texel, so the noise repeats every 512 cells -
see "Value noise" in [Grass.md](Grass.md)).

* **The crag wander reads B** (`textureLod` 0, `u_terrainTex_cragWanderUvScale` = one wavelength per cell), from every `terrainLayers`
  caller (the TES and the culls too). **The grass cull has no bindless array**, so it binds the texture alone
  (`TERRAIN_NOISE_SAMPLER`) - its coverages must match the ground's, or grass grows on the rock border.
* **MACRO VARIATION** ("Terrain/Textures/Macro variation", "Macro hue", "Macro roughness", "Macro size (m)"; `terrainMacroAt` +
  `terrainApplyMacro`): against the visible texture repeat. Two R/G taps, the second 3.71x larger and turned 34°, give a brightness and a
  warm/cool hue (~[-1, 1]); the roughness follows the brightness. Applied over ground, beach and rock, UNDER the snow (step 4 of
  `terrainSplatLayers`), and to the boulders (`instanced_indirect_rock.fs.glsl`, not dead wood) so a rock keeps the tone of its ground.
  The taps are in uniform flow (screen derivatives); the ocean's seabed uses `TERRAIN_MACRO_TEX` = `textureLod` 0.

### Anisotropy (every scene texture)

**"Renderer/Textures/Anisotropy"** (Off / 2x / 4x / 8x / 16x, default 4x - a user decision): the max anisotropy of
`StaticMeshGraphicsPipeline::m_sampler`, the sampler of EVERY scene texture slot (materials + the splat). A change waits for the GPU,
recreates the sampler (`recreateSampler`) and re-records; `record()` writes all texture slots with it. The terrain is seen at grazing
angles, where it pays most.

## Terrain relief: height blend and parallax (`TERRAIN_SPLAT_RELIEF`)

Defined by the terrain FS only; "Terrain/Textures/Parallax*", "Height blend contrast"; `u_terrainTex_parallax*` / `heightBlendContrast`.

**The parallax switch is BAKED** (the `Renderer::attachSettingsListeners` listener, RendererSettings.cpp: GPU idle, reload, re-record):
"Terrain/Textures/Parallax" (default off) → `TERRAIN_POM` 0/1 on the terrain fragment shaders. With 0, the march, the self-shadow and
their derivatives are compiled out; the height blend stays. (The other baked relief switch is "Terrain/Tessellation/Enabled", see
[Terrain.md](Terrain.md).)

* **Height blend:** `terrainMixInto` steepens each layer's coverage ramp and shifts it by the height difference, so borders follow the
  texture relief. Contrast 0 = a linear blend.
* **Parallax occlusion mapping, displaced along the geometric normal** (mesh = top of the relief). The texture offset is the ray's
  TANGENTIAL part, `-(V - N NoV) / NoV * depth`, so ONE 3D offset serves every layer, each with its own UV scale. **Never march along
  world Y:** that ignores the base slope, and over the ray's sideways run the slope changes height by more than the relief (slopes
  broke). `terrainReliefAt` runs the SAME layer chain on the height maps alone (explicit gradients; one tap in a climate-box interior),
  and `terrainParallaxOffset` marches it: a linear search with steps ~ 1/NoV (capped by "Parallax steps"), `TERRAIN_POM_BISECT` (4)
  bisection steps, then a secant. Grazing angles need the bisection: a secant alone leaves the linear steps visible as slices. `NoV` is
  floored at 0.05.
* **Silhouettes** (`TERRAIN_POM_SILHOUETTE`, a define in the include, **default 0 - it does not work**: holes in front of the terrain
  behind a ridge plus a strip on the sky, whatever the facet handling): curved relief mapping, `rayH(s) = 1 - s + c s^2` with `c` from
  the base surface's screen-derivative curvature; a ray that climbs back out over a crest is discarded, and the march frame eases to the
  FACET normal as the interpolated one turns edge-on. **It puts a `discard` in the ground pass**, which defers the depth write for every
  terrain pixel. The TLAS, the shadow map and the collider keep the mesh crest.
* **Relief self-shadow** ("Parallax self-shadow"): `TERRAIN_POM_SHADOW_STEPS` (6) steps from the hit up toward the sun, written to the
  lit core's `g_sunVisMaterial`. It scales the ground's sun radiance in `doSunLight` only, not `g_sunVisSurface`, so the water film keeps
  its glint. Faded by camera distance and on steep slopes, skipped past the fade end. The coverages and the lighting stay at the mesh
  point. Rock uses its TOP plane's height only.
* `pom.inc.glsl` (UV-space SPOM, height in the normal-map alpha, needs `in_tbn`/`in_uv`) does not fit the splat: several layers, no TBN,
  BC5 normals with no alpha.
* All of it runs before `computeLitColor`; only the shifted XZ outlives the splat, so it should not move the lit core's register peak.
  **Measure it (pipeline stats + profile) before you extend it.**
* The ocean's seabed splat has no relief (no derivatives at a ray hit): its layer borders stay linear.

## The rock material (`EPipelineIndex::LitRock`, variant 12; `RockParams`, "Rocks/Material")

The procedural rocks (Procedural `RockSystem`, [Rocks.md](../Procedural/Rocks.md)). A rock has NO textures and its material is not read:
**the surface comes from the climate it stands in, through the terrain splat's own materials and rules** - a boulder under a sandstone
cliff is that sandstone.

### The rock vertex shader (climate fields, cavity)

**`instanced_indirect_rock.vs.glsl`** (the terrain VS's shape: position + normal only): the terrain-data fields PER VERTEX - the ground
height under the vertex (`terrainDataAt().x`), the temperature at the vertex's own height (`terrainTemperatureAt`: the top of a tall
boulder is colder than its foot), the humidity, the water level - as one interpolant. Without a map: the instance origin as the ground, a
mild climate. Plus the vertex's baked **CAVITY**: a rock mesh has no uv, so `MeshVertex`'s u (`positionU.w`) carries it (Procedural
`rockCavity`: 1 = open, 0 = deep in a crevice).

### The rock fragment shader (bedrock, ground cover, contact band, snow)

**`instanced_indirect_rock.fs.glsl`**: the lit core (`SUN_SHADOW_FIRST`, `g_waterLevelOverride`) + `terrain_splat.inc.glsl` WITHOUT
`TERRAIN_SPLAT_RELIEF` (linear blends, no parallax). Coverages first, then bottom-up:

1. **Bedrock** - `pickClimate` over the splat's ROCK entries (the cliff's pick), `sampleTerrainTriplanar` (biplanar) in WORLD space at the
   terrain's rock uv scale x "UV scale (x terrain rock)" (4: a boulder shows finer grain than a cliff). Rocks are static: world space does
   not swim, and every instance of a shape shows its own piece of the texture.
2. **The ground material** (the climate's top two GROUND entries, biplanar): a patchy COVER on up-facing faces ("Ground cover" x
   smoothstep of normal.y over "Cover start / full (normal y)", x a world fBm of "Cover patch size (m)") and in the crevices ("Cavity
   cover" x (1 - cavity), on faces that do not look down), and the **CONTACT BAND** at the foot (1 at the ground, 0 "Contact height (m)"
   above it; "Contact blend" of ground material - it hides the cut line - and "Contact darkening" on the AO). The ground height is the
   data map's, metres-wide texels near the camera and far coarser beyond: the band fades out by "Contact fade distance (m)".
3. **Snow** - the terrain's rule (cold x holds x humid) with the face's own slope, world-XZ projection.

The AO = the contact darkening x the cavity ("Cavity AO"). Then the terrain's wetness (`terrainWetnessAt`: the ground's darkening + gloss
thresholds and slope drain; no drying pattern, glints or sky reflection). Before a splat set is registered: plain grey stone.

### The pipeline, the meshes, the instance set

* **The pipeline**: a variant like the terrain's (opaque, back-face culled, static: the motion target stays masked). `isLitCoreFragment`
  in `buildPipelineLayout` gives it the lit core's baked defines (`LIT_RT_*`, the debug modes).
* **Meshes**: a regular LOD chain per shape (a `RenderMesh` with LOD levels; the culls pick the level per instance), raytraced through
  the chain's one BLAS. **No tessellation** (a user decision).
* **In the tree instance set** (the world's rocks): see "Baked tree records" in [TreeRecords.md](TreeRecords.md) - a rock record gets the LOD pick and
  no wind.

### Dead wood (`Surface Wood`, `woodSurface`)

**DEAD WOOD** (Procedural `Surface Wood`: fallen logs, stumps, snags - the same pipeline, the same records).

* **The mesh marks it:** its **v** (`normalV.w`) is 1 + the vertex's BARK cover (1 the outer skin, 0 a cut or broken face), 0 for a rock;
  its **TANGENT is not a direction but the vertex's WOOD COORDINATES** (Procedural RockMesh: along the part it belongs to - the trunk, a
  stub, a root - in units of its base circumference, and across it from that part's axis, nominal units). The VS passes along as is and
  across in metres (x the instance scale), with the instance's material index. **Nothing else in the renderer may read a rock mesh's
  tangent as a direction** (the GI / RTAO hits read no tangents).
* **The FS replaces the bedrock (step 1) with `woodSurface`:** the MATERIAL is a tree species' BARK TEXTURE (RockSystem: BC1 albedo with
  the type's tint baked in + a BC5 normal map), mapped as on a tree branch - u = the angle around the part (once around), v = along. 2
  taps (`textureGrad`: at u's wrap the derivatives come from a copy that wraps on the far side, so the seam keeps its mip) and the normal
  map through a cotangent frame from the screen derivatives (the part's axis is not known in the FS).
* The cut faces (bark cover 0) show END GRAIN: the same tap paled and greyed, growth rings ~5 mm around the axis (faded out before they
  alias), a darker core.
* Steps 2 and 3 and the wetness lie on top unchanged: litter or moss on the top, the contact band, snow. Without a splat set the wood
  still shows. GI and the RT hits sample the same bark texture (at the mesh's uv: its mean colour, roughly).

### Cactus (`Surface Cactus`, `cactusSurface`)

**CACTUS** (Procedural `Surface Cactus`: the saguaro). The same wood coordinates in the tangent, its **v** = 3 + the rib count / 100 (the
FS: `in_wood.w > 2.5`, the count = round((w - 3) x 100)).

* The FS replaces the bedrock with `cactusSurface`: the MATERIAL is a 1 x 2 texture - the skin (row 0), the spines (row 1), two
  `texelFetch`es, no sampling - and `cactusSkin` (`cactus.inc.glsl`, shared with the clutter's cacti) puts an AREOLE on every rib crest:
  the angle around the part (`cactusAround`: atan of the across coordinates, a seam-safe pixel width) x the rib count finds the crests
  (Procedural `ribIndent`'s convention: the ribs are the mesh's), along x the rib count spaces them - 0.9 rib widths apart, every other
  rib half a step on.
* Each a greyish felt pad with a star of 7 pale spines (a spine thinner than a pixel draws a pixel wide, as faint as it is thin); the
  valleys a little darker, each rib its own shade; the whole pattern fades to its mean past ~1/4 rib per pixel. Roughness 0.55 (waxy),
  duller on the pads and spines.
* **No ground cover** (no sand on the crown or in the rib valleys); the contact band, snow and the wetness as on a rock. GI and the RT
  hits sample the 1 x 2 texture at the mesh's uv (v = 3.x: mostly the skin row).
