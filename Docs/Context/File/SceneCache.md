# File: scene import, the cooked scene cache and texture conversion

How a model file becomes engine data: the `ISceneData` import interface (Assimp, procedural, in-memory), the cooked `.vsc` cache
(validity, what cooking bakes, LOD chains, BC textures, the roughness floor, garbage collection), and `TextureConvert` for loose
textures.

**Code:** `Code/File/Private/ISceneData.ixx` / `Code/File/Private/ISceneData.cpp`, `Code/File/Private/SceneCache/` (`Code/File/Private/SceneCache/CookedSceneData.ixx` / `Code/File/Private/SceneCache/CookedSceneData.cpp` the reader,
`Code/File/Private/SceneCache/SceneCooker.cpp` the writer and the BC compressor), `Code/File/Private/TextureConvert.ixx`, `Code/File/Private/Assimp/`,
`Code/File/Private/Procedural/`. Output: `Assets/Local/Cooked/`.

**See also:** [CONTEXT.md](CONTEXT.md) (`FileSystem`, `.oc` descriptions), [Packs.md](Packs.md) (serving cooked scenes from a pack),
[RendererVK Streaming](../RendererVK/Streaming.md) (mesh and texture streaming), [Animation](../Animation/CONTEXT.md) (clips).

## `ISceneData` — the import interface

`Code/File/Private/ISceneData.ixx`. Three loaders:

| Factory | Use |
|---|---|
| `createAssimpLoader()` | Model files. |
| `createProceduralLoader()` | Generated geometry by shape name — terrain, skysphere, debug shapes. |
| `createMeshScene(MeshGeometryDesc, colorRGBA, w, h)` | Wraps caller-supplied geometry as a single-mesh, single-material scene ready for `ObjectContainer`. Optional RGBA8 image becomes the material's diffuse texture; null leaves the material on the renderer's shared fallback textures. Pointers are borrowed only for the call. Terrain chunks and ocean sectors build RendererVK's `RenderMeshData` from the same `MeshGeometryDesc` (no container). |

Queries: `getRootNode`, `getMesh(name|idx)`, `getMaterial`, `getTexture`, plus the skeletal set
`getSkeleton` / `getAnimations` / `getAnimation` (null when the scene has no bones).

`loadAnimations(filePath, targetSkeleton, outSet, skipName, clipNameOverride, trackName)` loads clips
from a SEPARATE file — rig in one, animations in others — **resolving each channel against the target
skeleton BY BONE NAME**, which is what makes Mixamo-style exports work. `skipName` strips a track by
substring (a "TPose" exported into every file); `trackName` selects one track from a multi-track file.

### Assimp import rules

* **Assimp reads through `FileSystem`** (its IO handler), so a model, its `.mtl` / `.bin` files and clips import from a `.dat`
  pack too. Each file is read whole into memory.
* **`JoinIdenticalVertices` is load-bearing.** FBX exports arrive as unindexed triangle soup; without the weld,
  `meshopt_simplify` stalls at LOD 0 and vertex memory grows by the duplication factor (about 3.5x in Bistro).
* **Animated, unskinned nodes are placed at their first key.** FBX often leaves a node's own transform at the origin and keeps
  its placement in the animation channels. The first key is baked into the node's local transform, after `buildSkeleton()`
  (skinned bind poses stay intact). FBX pivot sub-nodes (`$AssimpFbx$_Translation/Rotation/Scaling`) are separate channels, so
  the graph walk reconstructs the pose.
* **Key grid:** an FBX tick rate is the scene frame rate; glTF ticks are milliseconds. Otherwise the densest key spacing gives it.
* **Texture indices:** embedded textures take `[0, mNumTextures)`, so a `"*N"` path maps to N. Loose files get the next index on
  first use, de-duplicated by path.
* **Quaternions:** `aiQuaternion` is w,x,y,z and `glm::quat` is x,y,z,w in memory. Build the `glm::quat` by component.

## The cooked scene cache

`ISceneData::loadCached(path, mergeNodes, preTransformVertices, SceneCookOptions)`. World uses it for
every non-procedural container.

**Serves a binary snapshot** at `Assets/Local/Cooked/<tag>.vsc` — reader `File:CookedSceneData`,
writer SceneCooker.cpp — **re-read with a single `fread`**. Raw little-endian structs, no versioning
compatibility: any layout change bumps `SCENE_CACHE_VERSION` (currently **8**) and stale files silently re-cook. So does
a change in what the cooked textures guarantee (for example the roughness floor).

Delete `Assets/Local/Cooked/` to force a full recook.

### Validity

A cache is served only when magic, version, the source's **mtime + size**, the **options hash** and
the per-converted-texture stamps all match. Any mismatch re-imports and re-cooks in place.

### `SceneCookOptions`

Every field participates in the options hash, so changing any of them re-cooks affected scenes.

| Field | Default |
|---|---|
| `enableCache` | true — false always imports directly, no read and no write |
| `convertTextures` | true |
| `generateLods` | true |
| `lodLevels` | 4 (capped at `MAX_COOKED_LOD_LEVELS`) |
| `lodReduction` | 0.25 index-count factor per level (clamped 0.05..0.75) |
| `lodMinIndices` | 32 |
| `decimationFactor` | 1.0 |

### Skinned scenes and animation files

**SKINNED / ANIMATED scenes cook too.** On top of the static data the cache holds the skeleton (`CookedBone`: name,
parent, local bind, inverse bind - Skeleton's parent-before-child order), each skinned mesh's per-vertex bone indices +
weights (`CookedMesh::boneIndicesOffset` / `boneWeightsOffset`, 0 = not skinned), and the scene's animations as
skeleton-independent CLIP ASSETS (`CookedClip` / `CookedTrack` / explicit `CookedVec3Key` / `CookedQuatKey` / `CookedEvent`,
tracks by bone name; `ISceneData::getClipAssets`). The reader rebuilds the animation set exactly like the importer:
`buildAnimationClip` on its skeleton, named by the track, `addClipToSet`.

**ANIMATION FILES cook into CLIP-ONLY caches.** `ISceneData::importClipAssets` (every `.anm` entry and the Animation
Editor's import) cooks EVERY track of the file once into `Local/Cooked/<stem>_clips_<hash>.vsc` (the same format: one
empty root node, no meshes; validated by the source's mtime + size, the hash of the path), and runs its Skip / Track filters
on what it holds - so one cache serves every entry of a file, and Assimp (`importAllClipAssets`) runs only to cook. Source
gone: any `<stem>_clips_<8 hex>.vsc` serves, like a scene.

### What cooking bakes: geometry

* **meshopt LOD chains** for static meshes without authored `LodN_` chains — so changing a LOD tweak
  recooks on the next start. Up to `MAX_COOKED_LOD_LEVELS` (7) levels beyond LOD0, each with its
  index count AND its **geometric deviation from LOD0**, which is what the GPU LOD selector's
  screen-space error metric needs.
* **`decimationFactor` < 1** simplifies every mesh's BASE geometry at cook time, dropping unused
  vertices; the LOD chains then build on the result. Never a skinned mesh (its bone data stays per vertex), and a
  skinned mesh gets no generated LOD chain either.

### What cooking bakes: textures

**Texture conversion** — non-DDS textures, loose AND embedded, into `Assets/Local/Cooked/<tag>_tex/`:

| Usage | Format |
|---|---|
| Color (sRGB) | BC1, or **BC3 when the alpha channel is actually used** (any texel below 250) |
| NormalMap | BC5, XY only — the material flags Z reconstruction |
| Data (roughness / AO / masks) | BC1 |
| Height (displacement; `TextureConvert` only) | BC4, the source's R |
| ColorAlpha (`TextureConvert` only: sRGB RGB + a LINEAR data alpha, e.g. albedo + roughness) | BC3 always; mips `STBIR_RGBA_NO_AW` (no alpha weighting, alpha linear) |
| TwoChannel (`TextureConvert` only: two linear data channels, e.g. height + AO) | BC5 |

**Alpha-masked diffuse mips are alpha-coverage-rescaled**: plain downsampling pulls alpha toward the middle, so foliage
vanishes in the coarse mips. Each mip's alpha is binary-searched so the fraction of texels passing the material's
alpha-test cutoff matches level 0. Only meaningful
where the alpha channel survives compression (BC3) and the full-res coverage is not already
all-or-nothing.

### The roughness floor

**THE SHADERS RELY ON IT.** The lit / tree FS read the metal-roughness G as
the GGX alpha with NO `max(.., 0.01)` of their own.

* Every texture in a metal-roughness slot gets, in every BC
  colour block of every mip, both 565 endpoints raised to G6 >= 1 (`ROUGHNESS_FLOOR_8` = 4/255 decoded;
  >= ~3.5/255 = 0.0137 after the palette rounding). The palette interpolates the endpoints, and filtering and
  mips are convex, so every sample holds it.
* A BC1 block's mode IS its endpoint order: when the raise flips it,
  the endpoints swap and the indices remap to the same entries; a 3-colour block that uses index 3 (black) is
  re-encoded.
* Covered: the cooked Data BC1 AND authored BC1 / BC2 / BC3 `.dds` files (Bistro's
  `*_Specular.dds`), which a roughness slot COPIES into `_tex/` with the fix (other slots reference authored
  `.dds` in place).
* **NOT covered — each logs a warning at cook:** an authored BC7 / `_SRGB` / other-format
  `.dds`, and a texture shared by a roughness slot and a diffuse / normal slot (it cooks for the other slot).
* Also not covered by the roughness floor: the uncooked import (the cache off, `convertTextures` false, a failed conversion) and
  `.oc` `MaterialOverrides MetalRoughnessTexIdx`.

### Garbage collection

`gcStaleCaches()` runs **whenever anything cooks**. A `.vsc` and its `_tex` folder are deleted when
its format version is outdated, its source model no longer exists, or the source's mtime/size no
longer match the stamp. The header stores the source path for exactly this, so the pass needs no
lookup table. Files that are not ours are left alone.

> Caches whose source is intact but whose `.oc` import options changed are **indistinguishable from a
> second `.oc` variant of the same model**, so those are overwritten in place by their own recook
> instead of being collected.

### `MeshStreamSource`

`getMeshStreamSource(meshIdx, out)` — **only cooked scenes provide one** (the default returns false).

It hands out the cooked file path plus the absolute byte offsets of every attribute array, the LOD0
indices and the concatenated generated LOD indices. **This is what lets the renderer's mesh streaming
evict cold mesh data from VRAM and re-stream it later without keeping the scene loaded** — see
`MeshStreamer` in [`Docs/Context/RendererVK/Streaming.md`](../RendererVK/Streaming.md).

## `TextureConvert`

Standalone image → BC `.dds` conversion using the **same compressor the scene cooker uses** (it is
implemented in SceneCooker.cpp), for loose textures that no `ISceneData` references — the procedural
terrain's biome texture sets.

* `convertToDds(src, EUsage, out)` — png/jpg/tga/... into a full mip-chain `.dds`.
* `convertPackedToDds(r, g, b, out)` — builds an RGB image from up to three GRAYSCALE sources
  (`r` required, missing channels = 0) and compresses it as Data/BC1. For packing separate AO,
  roughness and metalness maps into one ARM-style texture. All present sources must share dimensions.
* `convertChannelsToDds(PackChannel[4], EUsage, out)` — the general packer: output channel i = channel
  `srcChannel` of image `path`, or the constant `fill` without a path; `scale` scales its contrast about 128 (the
  terrain's per-set height scale); `minValue` floors the channel at level 0 AND after every mip resize (the
  Mitchell filter undershoots) - the terrain diffr roughness alpha's 3/255. Each distinct source is decoded once;
  all must share dimensions. The terrain splat bake uses it for its packed set (albedo + roughness as
  ColorAlpha, height + AO as TwoChannel).

Output mip chains stream through the `TextureStreamer` like any cooked `.dds`.

**In memory** (no file): `compressBlockRows(rgba, w, h, EBlockFormat, rowBegin, rowEnd, dst)` compresses block
rows of one RGBA8 image into the whole image's output buffer (`compressedSize`), so a caller can split the rows
over jobs (File cannot link Threading). BC1 / BC3 / BC4 / BC5; the cooker's `compressMip` uses it too. User: the
procedural trees' runtime textures ("Texture files" in [`Docs/Context/Procedural/TreeTextures.md`](../Procedural/TreeTextures.md)).
