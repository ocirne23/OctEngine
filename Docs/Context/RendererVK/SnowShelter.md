# Snow shelter (the site map)

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first, then
> [Snow.md](Snow.md) (the snowpack table, which is read at the catch that this map gives).

Why there is no snow (and no rain wetness) under a roof and less under a tree: a ray-traced top-down map of what stands over the
ground, the CATCH it gives a surface point, its window, refresh, class image and invalidation.

**Code:** `SnowSitePipeline` (`Code/RendererVK/Private/Pipeline/SnowSitePipeline.ixx`, `Code/RendererVK/Private/Pipeline/SnowSitePipeline.cpp`), `Assets/Shaders/Sky/snow_site.cs.glsl`,
`Assets/Shaders/Sky/snow_site_invalidate.cs.glsl`, `snowSiteCatch` in `Assets/Shaders/Terrain/snow.inc.glsl`, `canopyTreeCover` in
`Assets/Shaders/Trees/canopy_occlusion.inc.glsl`, `Renderer::invalidateSnowSite`. Tweaks "Weather/Snow": "Shelter", "Foliage block",
"Canopy snow blend".

**See also:** [SnowObjects.md](SnowObjects.md) (the caps are built on this map's texels and class), [SnowTracks.md](SnowTracks.md)
(a stamp's ground is this map's top), [TerrainWetness.md](TerrainWetness.md) (the rain's wetness reads the catch).

## What it holds, and the catch (`snowSiteCatch`)

Per texel, straight down from the sky against THIS frame's TLAS: the top SOLID surface's world Y, the share of the snow the foliage
above it lets through, and the highest blocking foliage's height over that top.

**The catch** of a surface point (`snowSiteCatch`, snow.inc.glsl) = that pass where the point lies under the highest foliage (a
branch over its crown's shadow card, a mover over a forest: the open sky), x 0 where a solid top stands more than 0.3 .. 0.8 m over
the point: none under a roof or an overhang, less under a crown, the full share on a roof itself. The table is read at that catch.

"Foliage block" (1.0) is the share one foliage layer stops: at 1 the traced pass is 0 under any crown, and the snow there comes from
the canopy blend alone (below); at 0.7 two layers let 9 % through.

### The canopy blend ("Canopy snow blend")

**THE CROWNS' SHELTER IS SOFTENED by the canopy map** (`canopyTreeCover`, canopy_occlusion.inc.glsl: the tree cover blurred over a few
metres, not the sky occlusion's tweak): the foliage pass goes toward `1 - "Foliage block" x cover` by "Canopy snow blend" (0.25: with
"Foliage block" 1, under a traced crown the catch is 0.25 x (1 - cover), 0 under full cover; between the crowns
0.75 + 0.25 x (1 - cover)). The traced pass alone has each crown's sharp edge, a bare blob under every tree. One fetch, inside the
site window only.

* The readers with the bindless array take it (`SNOW_CANOPY`, set with the default site samplers): the ground's white and lift, the
  rocks, the objects, the snow caps' FS.
* The ones that bind their own site samplers keep the traced pass: the grass cull (the blades' white), the wetness, the caps'
  prepare, the tracks.

## The window and the images

* **The window**: `SNOW_SITE_RES`^2 (1024^2) texels of `SNOW_SITE_TEXEL` (0.25 m) = 256 m, world-snapped and TOROIDAL around the scene
  focus (slot = lattice & 1023; the origin is a lattice coord, `Tick::origin`). Readers sample with HARDWARE BILINEAR through a REPEAT
  sampler, which wraps like the slots: a drip line or a roof edge is a quarter-metre ramp.
* **The edge**: the catch fades to 1 near the window's edge (`smoothstep(0.44, 0.49)` of the distance from its centre in window
  widths, the edge at 0.5: 113 .. 125 m from the focus); past it, and without the map, it is 1.
* **The images**: R32F top Y (`SNOW_SITE_NO_TOP` = nothing over the ground) + RG8 (the pass; the highest foliage over the top /
  `SNOW_SITE_FOLIAGE_RANGE` 64 m), 6 MB, made once (`createImages`, initSharedBuffers), cleared to open sky and **OWNED by the
  TextureManager** (`TextureManager::adoptImage` -> `Texture::adoptImage`): every reader samples them through the bindless array
  (`u_snow_siteTopTex` / `u_snow_sitePassTex`), so they rest in SHADER_READ_ONLY_OPTIMAL - the layout every bindless writer assumes -
  and only the trace moves them to GENERAL and back (`transition`, keeping the contents).
* **The class** (a third image, R8UI 1 MB, `classView()`, owned by the pipeline, GENERAL for life, compute only: the caps' prepare):
  what the top of a traced texel is (`SNOW_SITE_CLASS_*`): 0 the terrain or nothing, OBJECT (a committed solid hit), ROCK (a tree-set
  piece - custom index bit 23, `RT_CUSTOM_TREE_BIT`: with bark culled and cards / leaves never opaque only a rock, dead wood or a
  cactus - or a stream instance on the rock pipeline, a preview rock). The trace writes it fresh, which clears the two invalidation
  bits.

## The tick and the refresh

* **The tick** (`advance`, in `buildUboTerrain` on the WALL clock: the shelters are the world's, not the sim's): 10 Hz. A tick traces
  the texels outside the last window (scrolled in) and one row slice (lattice row % `SNOW_SITE_SLICES` (64) = the tick's slice): a
  refresh every 6.4 s; the whole window on the first tick after an activation or a jump past the window. One dispatch over the window;
  the untraced texels return at once.
* **The window is committed by `record`** (the last RECORDED trace's origin): a frame that records no trace (no TLAS, no instances, a
  minimized window) asks again on the next one and loses no full trace or scrolled-in strip.
* **The slice refresh only where the camera looks**: the TLAS holds only what this frame PUSHED for shadows or RT, and an off-screen
  building past the Near ball and not up-sun is not pushed. So a slice texel is re-traced only where the centre view's frustum holds
  its column (a 4 m sphere at its last top, `u_frustumPlanes`, the frame UBO at binding 9); elsewhere it keeps the value it was last
  seen with. A scrolled-in or full trace writes every texel: an off-screen roof there is missing until it comes into view.
* **Live** while "Weather/Snow/Shelter" is on, RT is on, and snow lies (`snowActive`) or anything falls: the rain's wetness is
  sheltered by it too. `u_snow_sitePresent`. Without RT: no shelter.
* The pipeline is built at its first activation (present, `ensureBuilt`: a ray-query shader).

## The trace

* The terrain march, then the SOLID query (opaque instances above it), then the FOLIAGE query above that surface, **ALPHA-TESTED**
  (`rtsCandidateBlocks`, rt_shadow.inc.glsl: the instance, mesh, index, vertex, material buffers + the bindless array, binding 10 - a
  bindless consumer like GI and RTAO, filled at the build, slot by slot after): a crown shelters its outline, not its shadow card's
  square. Each blocking layer stops "Weather/Snow/Foliage block" (a lockable push value).
* Both queries cull `RT_CULL_SNOW`: no bark (the crown is the shelter) and **no MOVERS** (a node with `PASS_FLAG_MOVER`: units, players,
  shots, dynamic bodies, `Mover true` prefabs - see Movers in [`Docs/Context/Entity/CONTEXT.md`](../Entity/CONTEXT.md), and every
  structure on the flying ship; `RT_MASK_MOVER` in gi_tlas_instances.cs.glsl): a passing unit would otherwise stay a bare patch until
  its row's next refresh.
* The rays start 400 m above the focus and run 1200 m.

## Order and readers

* **Order**: recorded after the GI step (the TLAS build), before the rain trace (`recordSnowSite`, both primaries). The scene's readers
  sample this frame's map with `u_snow_siteOrigin`; the PRE-SCENE readers (the grass and clutter culls, the wetness) run before the
  trace and read the window it held then: `SNOW_SITE_ORIGIN u_snow_siteReadOrigin`.
* **Its readers**: `terrainLayers` (so the ground FS, the TES, the film, the culls), the rock FS, the object layer, the wetness CS (the
  weather's rain x the catch, with a looser 1.5 .. 2.5 m roof test: its height is the 8 m data map's). The grass cull and the wetness
  have no bindless array: they bind the two images directly (bindings 10 / 11 and 5 / 6, the site's own repeat sampler).

## The invalidation (`Renderer::invalidateSnowSite`)

`Renderer::invalidateSnowSite(minXZ, maxXZ, hide)`, any thread: a world rectangle whose tops changed.

* **Who calls it**: the Game, for a structure's footprint (+1 m) when it spawns, goes to rubble or back, is removed, or its walkway
  piece changes, and once over all of them when a match ends (`StructureSystem::invalidateSnowSite`, `clear`; never on the ship: its
  structures are movers).
* **The queue**: the renderer queues it three times (now, +0.5 s, +2 s: a new structure is pushed and gets its BLAS a little later; 256
  entries, past that a request grows the entry due nearest, never later).
* **The pass**: `recordSnowSite` takes the due ones, clipped to the window the map holds (a slot outside it is another place; what
  scrolls in is traced fresh), 32 rectangles a frame (the rest merged into the last), and `recordInvalidate` ORs `SNOW_SITE_RETRACE`
  (+ `SNOW_SITE_STALE` with hide) into the class before the trace (a barrier between the rectangles: each is a read-modify-write).
* **The bits**: a STALE texel holds no cap at once; a RETRACE texel is traced on the next tick whose frustum test it passes, whatever
  its row's slice.
* While the map is off the requests go (the next activation traces everything).
