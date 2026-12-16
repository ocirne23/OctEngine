# Tree textures: bark, leaves, the `.tex` files

The procedural textures of the trees: the leaf types (single leaves, cluster cards) and the leaf styles (Leaves, Needles, Mat, Pinnate),
leaf textures shared between species and coloured per species, the bark (fissures, birch and aspen marks), the GPU formats (BC
compression) and the `.tex` cache files.

**Code:** `Code/Procedural/Private/TreeLeafTexture.cpp` / `Code/Procedural/Private/TreeLeafTexture.ixx`, `Code/Procedural/Private/TreeBarkTexture.cpp` / `Code/Procedural/Private/TreeBarkTexture.ixx`, `Code/Procedural/Private/TreeSystem.cpp` (`loadLeafTexture`,
`pumpLoad`), `Code/Procedural/Private/MeshCache.ixx` (`CachedTexture`); shaders `Assets/Shaders/Trees/tree_type.inc.glsl` (`treeLeafAlbedo`),
`Assets/Shaders/Mesh/instanced_indirect_tree.fs.glsl` (LitTree). Tweaks: `Trees/Compress textures`, `Trees/Regenerate textures`.

**See also:**
* [TreeSpecies.md](TreeSpecies.md) - the `Leaves`, `Bark` and `Color` keys.
* [TreeImpostors.md](TreeImpostors.md) - the shadow masks and the voxel atlases.
* [TreeShading.md](../RendererVK/TreeShading.md) - how the leaves are lit.

## Texture files (`Assets/Local/Trees/Textures`)

Generated output under `Assets/Local`, so NOT in git: a fresh checkout generates them on the first load.

* **Each material is ONE `.tex` file AS UPLOADED** (MeshCache's `CachedTexture`, see "The generated-mesh cache" in
  [CONTEXT.md](CONTEXT.md)): the albedo and normal mip chains in their GPU encoding plus the albedo's linear mean (the far volume's colour),
  zstd. A load is one read and one decompress - no image decode, no mip build, no BC encode.
* **The files:** `<species>_bark.tex`, `<species>_leaves.tex` (ONE PER LEAF TEXTURE - a cluster species whose `Leaves` block is drawn, by
  itself or by a species that names it; "Leaf textures are shared" below for its channels), plus the shadow masks and the voxel grids
  `<stem>.tex`.
* **The key:** keyed inside by the species file's text, `Compress textures` and the size, so a changed `.tree` regenerates them;
  `Trees/Regenerate textures` overwrites all. A species on ANOTHER species' leaf texture has the text of that species in its mask and voxel
  keys too, and its own stale `_leaves.tex` is removed.
* Writing a `.tex` removes the level-0 PNGs it replaces. **A `.tex` holds no RGBA8 level 0**: a mask or voxel bake miss regenerates the
  bark / leaf images it needs (`buildFarTier`; the generators are deterministic).
* The rocks' DEAD WOOD keeps its own tinted bark `.tex` ([Rocks.md](Rocks.md)).

## GPU formats (`Trees/Compress textures`)

Default on, reloads; a change is a `.tex` miss, so it re-bakes the masks and the voxel grids. The finished mip chains are BC-compressed when
generated (File `TextureConvert::compressBlockRows`, stb_dxt, every level's block rows a `parallelFor` task, "Tree texture BC"):

| Texture | Format |
|---|---|
| bark albedo | BC1 sRGB (opaque) |
| bark normal | BC5 (XY; MATERIAL_FLAG_BC5_NORMAL rebuilds Z) |
| leaf cluster atlas, and its normal map | BC3 sRGB (alpha-tested; no colour: tone, shade, twig share) / BC3 (X, Y, accent share; A = the rim) |
| shadow billboard mask | BC5 (two channels: the cover, then the bark share; the depth) |
| voxel opacity atlas / surface atlas | BC4 / BC3 linear |

4x less VRAM than RGBA8 (BC1 and BC4: 8x for their one or three channels). Off = the uncompressed chains (the A/B for compression
artefacts; the mask: RG8, the opacity atlas: R8).

## Leaf textures are shared (`Leaves Texture <species>`)

**A leaf texture holds NO species colour**: it is the SHAPE of a `Leaves` block (`TreeLeafTexture.ixx`), and every species that names it
draws the same texture in its own `Color`s. VRAM is per leaf texture (1024², two BC3 chains: 2.7 MB), not per species. Without the key a
species draws the texture of its own block.

### The channels

* Albedo (sRGB, so RGB reach the shader decoded): R = the leaf's TONE (its own random, 0..1; 0 on twigs and needles), G = the SHADE x 0.5
  (midrib, rim, fold, veins, the leaf's brightness), B = the TWIG share (a pinnate stem: 0.55), A = the cover.
* Normal map: RG = the normal's X / Y (the shader rebuilds Z), B = the ACCENT share, A = the leaf's RIM (0 at the midrib .. 1 at the edge, 0
  on twigs - LitTree's transmission thickness). The normal's mip chain is its own (`buildLeafNormalMips`: the bark's renormalizes RGB as a
  vector, which would destroy B).

### The colours (`TreeLeafPalette`)

`TreeLeafPalette`, `treeLeafPalette(desc)`, linear, x 1 / decode(0.5) for the stored shade: `leaf`, `tone` (added x the tone: the leaf 0.35 x
`LeafVariation` toward its autumn tint), `accent`, `twig`. A texel = `mix(mix(leaf + tone x TONE, accent, ACCENT), twig, TWIG) x SHADE`.

* **On the GPU** the palette is in the tree's TYPE (`RenderTreeSet::Type::leafColour / leafTone / leafAccent / leafTwig`, `buildGpuTypes`),
  and LitTree's fragment shader forms the colour for a `MATERIAL_FLAG_LEAF` material (`treeLeafAlbedo`, `tree_type.inc.glsl`). The species
  on one texture draw ONE material (`m_leafTextures[i].material`); each keeps its own derived fade-out material (its band).
* **On the CPU** the bakes (the voxel grids' colours, the shadow masks' cover) take the atlas in the species' colours:
  `colourLeafClusterImage` - the same formula, keep the two in step. The species' mean leaf colour (the far volume, the shadow billboard's
  colour for the rays) comes from the texture's four STATISTICS (`leafClusterSums`, in the `.tex`: the cover-weighted mean share of each
  palette colour) x its palette (`leafClusterMean`): no image is read for it.

### What the texture owns, the load, the groups

* **What the texture owns** (read from the NAMED species, not from the one that names it): `Style`, `ClusterLeaves`, `Shoots`,
  `ClusterLeafSize`, `ClusterLeafWidth`, `Cup`, `Veins`, `Wrinkle`, `Tilt`, its `Seed`, and of `Color` the `AccentShare` and the brightness
  spread of `LeafVariation`. Everything else of `Leaves` (the cards: `Size`, `Aspect`, `PerBranch`, ...) and every colour stay the species'
  own.
* **Rule: a cluster species needs a far tier** (`Billboard Distance` > 0). The rays read a material's texture as its colour; without the
  shadow billboard the leaf MESH stands in the TLAS, and the rays would see the neutral channels (the load warns).
* **The load:** `kickLoad` parses every `.tree` on main, so the set of leaf textures is known before any job runs. Each leaf texture loads on
  its own job (`loadLeafTexture`); `pumpLoad` makes its material, and uploads a species only once its leaf texture is in. A name that is no
  cluster species = a warning, and the species draws its own block. The name is not followed further: `B Texture A` draws A's OWN block, also
  when A itself names a third species.
* The groups now: `Oak` (Shrub, Thicket, Bramble, Brush, Bushwillow), `Birch` (BirchClump, DwarfBirch), `Hazel` (Raspberry), `Elm`
  (Bilberry), `Pine` (Juniper), `Acacia` (ThornScrub); `Aspen`, `Willow` and `Cedar` alone - 9 leaf textures for 20 cluster species.

## Leaf types (`Leaves Type`, `Leaves Style`)

### `Single`

One double-sided diamond per leaf, the species' solid leaf colour, `LitOpaque`.

### `Cluster`: the cards

Alpha-tested CARDS (`LitTree`), each showing a twig with `ClusterLeaves` leaves. `Size` / `Aspect` are then the card's, `PerBranch` counts
cards, and a card's stem starts at the branch centre (the texture's twig grows out of the wood). `Cross true` adds a second card at 90° about
the stem axis.

**Both faces are separate triangles** (back-face culled); the BACK face's tangent and bitangent are the front's NEGATED (`appendCard` /
`appendLeaf`), so its normal-map normal is exactly the front's negated - the same leaf from below, its cup convex. (The front's frame on the
back mirrored the surface through the card: concave from both sides.)

### The cluster atlas

The texture is PROCEDURAL until authored textures exist (`TreeLeafTexture.cpp`): per LEAF TEXTURE ("Leaf textures are shared") a 1024² 2×2
atlas of cluster variants (stem at v = 0, each card picks a cell), with no colour in it, and its OWN mip chain — every level's alpha is
rescaled (binary search) so the fraction of texels passing `TREE_LEAF_ALPHA_CUTOFF` (0.5) matches level 0, otherwise the crown thins with
distance. Uploaded through `RenderMaterial::createTextured`, owned by `TreeSystem::m_leafTextures` (freed after the species, `clearAll`).
Every leaf / needle / shoot / pinna is shortened until it fits inside its cell (the cell clips the drawing).

### `Style Needles` (conifers, `drawNeedleCluster`)

Each cell is a conifer SPRAY instead of a leafy twig - `Shoots` needle branches fanned from the stem (the middle one along v, the others over
up to ±18° and a little shorter; one card then reads as a whole spray, so the tree needs fewer branches and cards), each a main shoot plus
`ClusterLeaves` side shoots (alternating, short, 24-38° off it - wider reads as a flat fan), all densely set with thin tapered needles on
both sides and a forward tuft at the tip. `ClusterLeafSize` is the needle length.

### `Style Mat` (foliage pads, `drawNeedleMat`)

A lobed PATCH on a twig SKELETON - a main twig in from the cell's base edge (v = 0) to beyond its middle, 4-6 side twigs off it (alternating,
35-80 degrees), and `ClusterLeaves` short needle shoots (0.1..0.2 of the cell) along all of them (picked by twig length, 30-75 degrees off
it); the twigs drawn over the shoots, a third of the shoots again over the twigs. `ClusterLeafSize` is the needle length. The outline follows
the twigs (shoots scattered over a disc read as round blobs), and the twig gives each blob its branch.

### `Style Pinnate` (acacia, `drawPinnateCluster`)

`Shoots` BIPINNATE compound leaves fanned from a short woody twig (±28°), each a thin greenish rachis with `ClusterLeaves` pairs of LONG
pinnae (0.55 × the rachis, forward, shorter toward the tip; the first pair close to the twig - a long bare stem reads as a stalk), every
pinna a dense COMB of narrow oblong leaflets (`ClusterLeafSize` long). Short pinnae nearly at right angles with sparse wide leaflets read as
scattered specks. **Each of the 4 cells has its own CHARACTER** (`PinnateVariant`: lean, rachis curve and length, pinna count / angle /
length, leaflet size, alternate pinnae, tint) - with jitter only the four read as copies.

## Bark texture (`TreeBarkTexture.cpp`)

PROCEDURAL per species until authored textures exist (`TreeBarkTexture.cpp`, 1024²): tiles in both directions, matching the bark UVs (u once
around a branch, v along it per base circumference — so the pattern scales with each branch).

* **Furrows, not cells** (a Worley plate pattern read as scales): two families of fissure lines along the branch, each meandering by its own
  tileable fbm, cross and merge into braided ridges.
* **All noise is tileable GRADIENT noise** — smoothstep value noise has zero slope on every lattice line, which the normal map shows as
  evenly spaced horizontal bands.
* Every line fades out where its own per-column noise is high (`Breakup` → segments with gaps) and varies in width along its length; a third,
  3× denser family of FINE cracks (mostly gaps, shallow) splits the ridges; a fourth, 8× denser family of STRIATIONS (thin, very shallow) runs
  along the ridges; rare thin horizontal breaks.
* **Low contrast in the cracks** (albedo 75 % of the bark colour, fine cracks 85 %; fissure floor at 35 % of the ridge height): dark or deep
  outlines read as cartoon ink.
* Rounded ridge crowns with V fissures, ridge-scale height/tint from SMOOTH noise (a per-segment hash makes a brightness grid), fine grain,
  along-the-branch fibres and lichen on the ridges.
* BIRCH MARKS (`Lenticels`, `Patches`, in `Color Mark`): dark dashes ACROSS the branch (`lenticel`: one per lattice cell by chance, an
  ellipse, slightly sunk; `LenticelSize` divides the lattice in whole cells, so it still tiles), aspen SCARS (`scar`: a diamond - the L1 ball -
  per cell by chance, its outline roughened by the grain) and dark patches (a thresholded fbm, 2 cells around x 4 along, the grain deepened in
  them).
* SECTIONS (`Sections`, in `Color Section`, under the marks): soft areas of another tint (a thresholded fbm, 3 around x 2 along: longer along
  the branch) - a birch's brown older bark.

sRGB albedo plus a LINEAR RGB tangent-space normal map from the same height field (x along u, y along v — the tube's tangent / bitangent),
each with a CPU box-filtered mip chain (normals renormalized). Uploaded through `RenderMaterial::createTextured` (with `normalMips`), freed
with the species.
