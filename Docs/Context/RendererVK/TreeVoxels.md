# The trees' voxel tier (`LitTreeVoxel`) and the far voxel trees

> Part of the RendererVK documentation ([`Docs/Context/RendererVK/CONTEXT.md`](CONTEXT.md)) — read that first.

A distant tree drawn as a ray-marched voxel grid (the voxel impostor): its two passes (march, then lighting), the hit target, the grid
textures, the voxel shading (interior darkening, self-shadow), and the far voxel trees that the GPU expands from the world tree records.

**Code:** `Assets/Shaders/Mesh/instanced_indirect_tree_voxel.fs.glsl` (the lighting), `Assets/Shaders/Trees/`:
`tree_voxel_march.fs.glsl`, `tree_voxel.inc.glsl`, `tree_voxel_box.inc.glsl`, `tree_voxel_ray.inc.glsl`, `tree_voxel_far.cs.glsl`,
`tree_voxel_far.vs.glsl`; `Code/RendererVK/Private/Pipeline/TreeVoxelFarPipeline.ixx`, `Code/RendererVK/Private/Pipeline/TreeVoxelFarPipeline.cpp`, `Code/RendererVK/Private/Pipeline/StaticMeshGraphicsPipeline.ixx`, `Code/RendererVK/Private/Pipeline/StaticMeshGraphicsPipeline.cpp`, `Code/RendererVK/Private/RendererTrees.cpp`; tweaks "Trees/Voxel ...".

**See also:** [TreeVoxelMarch.md](TreeVoxelMarch.md) (the rectangle, the ray, the march loop, the sway, the cost and everything tried),
[TreeShading.md](TreeShading.md) (the leaf terms it shares), [TreeShadows.md](TreeShadows.md) (the voxel and far shadow casters),
Procedural [TreeImpostors.md](../Procedural/TreeImpostors.md) (how the grids are built), [FarTrees.md](FarTrees.md) (the far-tree volume
behind it).

## THE VOXEL TIER

`LitTreeVoxel`; Procedural "Trees/Voxel impostors", the data in [TreeImpostors.md](../Procedural/TreeImpostors.md)
"The voxel tier": a `RenderTreeSet::Type::voxel` record is the tree in the MAIN pass past its type's band
(`treeCullMainPiece` in tree_cull.inc.glsl: slot 2; its material carries the band's fade-in);
the shadows, the rain shelter, GI and RT take the shadow billboard.

## The march and the lighting are two passes

Both tiers: this one and the far voxel trees.

* **THE VOXEL MARCH PASS** (`SceneColor::getVoxelMarchRenderPass`: the scene depth, tested and written, + the VOXEL
  HIT TARGET, `SCENE_VOXEL_HIT_FORMAT` RG32UI, cleared to 0; `RendererState::recordTreeVoxelMarchPass`, begun in the
  primary between the "Static meshes" and "Static meshes late" stages, every frame). The trees' rectangles draw
  there, AFTER every other opaque draw, with `Trees/tree_voxel_march.fs.glsl`: the ray against the box, the
  distance fade, the march - and on a hit the hit's depth (`depth_less`) and the HIT WORD + the hit's distance from
  the camera (a float's bits) into the target.
  * **The hit word** (tree_voxel_box.inc.glsl): the tree's index (23 bits:
    the near tier's draw slot, a far tree's record in its sorted list) | the far flag | the grid level (4 bits) |
    the hit voxel's cover as the lighting needs it (3 bits) | valid.
  * **48 registers** - no lit core. Its loop and its ray setup each
    reach that count, so both hold little: no step counter (t ends the march), the transmittance held over its end
    value, a sample's atlas place formed before the next sample is worked out (`voxelOpacityPairAt`), the pixel's
    direction built again after the loop for the depth, one slab test.
* **THE LIGHTING** (`LitTreeVoxel` = variant 15, `instanced_indirect_tree_voxel.fs.glsl` on the sky's full-screen
  triangle, no depth test, no depth write; the first draw of `StaticMeshGraphicsPipeline::record`'s Late phase,
  before the film, the sky and the transparent set): per pixel one fetch of the hit target (0 = discard), then
  the same ray again, the hit on it from the stored distance and level, the surface atlas, the sun's march
  through the tree, the cascade shadow and the lit core; it writes the colour and the motion target.
* **Why:** the lit core's 64 registers were what limited the tier's warps (register stall 93 % once the TRAM was
  out of the way); a ray that hit nothing held them through its whole march; and a tree behind another one was lit
  and then covered (early depth only knows the rectangle's nearest depth). Now the lighting runs ONCE PER FINAL
  PIXEL. **Each pixel is still ONE opaque hit or nothing** (stochastic coverage): nothing blends between voxel
  layers, as before.
* **BOTH SHADERS BUILD THE RAY FROM THE SAME INPUTS WITH THE SAME CODE** (`Trees/tree_voxel_ray.inc.glsl`:
  `voxelPixelDir` from `gl_FragCoord`, `voxelTreeRay`, `voxelRayCentre`), every value `precise`: the lighting
  must find the hit in the brick the march stopped in. No interpolated value is involved - the tier's whole
  vertex interface is ONE flat word (the tree). Where the hit's brick still reads EMPTY in the lighting (a last
  bit at a brick's side), it takes a neutral leaf, never a fetch through the empty slot.
* The set's bindings for it: 25 = the hit target (the lighting), 26 = the far voxel trees' sorted records (both
  fragment shaders; VR: a bound buffer nothing indexes). The texture array moved to 27.
* **The march writes `gl_FragDepth`** (the hit; `layout (depth_less)`: never nearer than the rectangle, so early depth
  still rejects a hidden tree); the lighting writes the motion vector at that depth. The main cull routes
  `PIPELINE_IDX_LIT_TREE_VOXEL` into its own list (binding 23, count `[4]`), which the march pass draws with
  `drawIndexedIndirectCount`; the variant is out of both execution sets' masks.

## The grid textures: sparse bricks

The grid is SPARSE BRICKS over three one-level textures ([TreeImpostors.md](../Procedural/TreeImpostors.md) "SPARSE BRICKS"): the
material's albedo slot = the opacity atlas, its normal slot = the surface atlas.

* **The two fragment shaders take the
  grid from the tree's TYPE** (`voxelGridOfType`: the two textures and the header - resolution, levels, atlas columns -
  that the tree set's type table holds for the mesh leaves too; no fetch). The shadow casters, which get the atlas
  alone, read its header (`voxelGrid`: the atlas names the index texture, whose header texel holds the rest).
* **That shader trusts the header: the CPU keeps the atlas in its slot** (the bindless descriptor writes are never lost - "Bindless
  descriptor writes", "Recording vs submitting" in [Frame.md](Frame.md)). A lost write left a fallback in the slot (white reads as
  id 65535), and the fetch through it read past the descriptors: an MMU fault in the first frames on another PC.
* The fetches are `nonuniformEXT` (one warp holds pixels of several trees).
* A step reads the
  index (one `texelFetch`) only when it enters ANOTHER brick (`VoxelBrick`: the march keeps its last one) and, in a
  stored brick, one opacity fetch of the nearest voxel ("Trees/Voxel sharp cells", on by default; off = a filtered
  tap, the second slice only where its blend weight is above 0); the colour, normal and interior are read once, at the hit, from the
  hit's brick, which the lighting looks up again (`voxelSurface`). The whole surface is formed BEFORE the cascades'
  shadow search, and the motion vector after the lighting, so few values cross the lit core.
* The atlas reads are `tree_voxel.inc.glsl`'s (shared with the shadow casters), and so is the EMPTY-SPACE SKIPPING
  (`voxelAirSkip`, the view march, the two sun marches and the shadow casters): a sample whose brick the index marks
  EMPTY jumps the ray out of THE CUBE OF EMPTY BRICKS around it - the index's alpha holds an empty brick's REACH, its
  distance in bricks to the nearest stored one (Procedural [TreeImpostors.md](../Procedural/TreeImpostors.md) "The index"), and every
  brick nearer than that is air. The box is much larger than the crown, and brick by brick a ray paid one index fetch for each empty
  brick of its corners (37 bricks a side at 256 voxels): the view march 2.62 -> 2.45 ms.

## The voxel shading

The voxel's mean leaf normal, then:

### The crown's inside darker ("Trees/Voxel interior darkening")

**THE CROWN'S INSIDE DARKER**: the colour x 2 ^ (-2 x "Trees/Voxel interior darkening" (1,
`u_foliage_voxelInteriorDarkening`) x the hit's baked INTERIOR, the surface atlas's colour A: 0 on the crown's
surface .. 1 at its core) - on the COLOUR, so the sun, the ambient and the transmission all take it (on the ambient
alone it did not show in sunlight). **Never to black** (a quarter at the core at 1): the deepest voxels are the
SOLID bark bodies, opaque, and a linear x (1 - the interior) drew them as black voxels among the leaves.

### The sun self-shadow and the cascade lookup ("Trees/Voxel self shadow")

* The sun's SELF-SHADOW is marched through the tree's own voxels one level coarser ("Trees/Voxel self shadow"; the transmission
  takes "Foliage transmission shadow" of it; "Voxel self shadow coarser levels", 2, = how many levels coarser
  than the view march, 1..3: about half the march's steps per level. Against 1, 2 takes 0.3 ms off the opaque pass of
  a forest view and 3 0.4 ms; the picture at 2 is that of 1, at 3 the crowns are a little brighter).
* The cascades' shadow is looked up where a sun path LEAVES the box
  (+ 0.5 m) - the tree's own caster lies in the box and would shadow it twice.
* THAT PATH STARTS ON THE CROWN'S MID-PLANE, not at the hit: where the pixel's ray passes nearest the tree's
  axis (clamped into the box), worked out again from the hit's position and the tree's record after the surface. It
  moves smoothly across the screen whichever voxel the march stopped in; from the hit, a crown whose hits jumped
  between its front and its back (the sway opening and closing its gaps) looked the shadow up metres apart from
  frame to frame, and at a mountain's shadow edge it flashed. It moved the lighting FS from 56 (48 B spilled) to 64
  (none spilled).
* With "Voxel self shadow" 0 there is no march and the cascades are read at the hit itself: the tree takes its
  own caster's shadow (its billboard or its voxel caster).
* **That cascade lookup is
  ONE hardware-PCF tap** (`LIT_SUN_SHADOW_HARD`, `sampleSunShadowHard`: no blocker search, no penumbra, no foliage
  shadow length; the cascade cross-fade dithered) - a voxel pixel is noise that TAA / DLSS resolves anyway. With it the
  FS is 56 registers / 32 B (64 / 0 with the PCSS search).
* At NIGHT (`u_sunLit` 0, see [ShaderCost.md](ShaderCost.md)) neither the sun march nor the lookup runs.

### Transmission and the leaf terms

* The transmission's BACK
  term follows the voxel's leaves, not its normal alone: blended by the mean normal's length from the average of
  two-sided leaves facing every way, `0.25 x (1 - V.L)`, to `-N.L` (after the edge-on bend N faces the viewer: no
  flip to the seen side) - from the outward mean normal alone only the crown's underside glowed under a high sun. The length is
  trusted by the hit voxel's cover
  (`smoothstep(0.05, 0.5, opacity)`: a thin tip's voxel holds a leaf or two, a long mean though the tip faces every way).
* Then the leaf terms of the mesh leaves (N.V bend, transmission, sky wrap, the leaf patches) and no RTAO.
* **The leaf-only terms go on by the voxel's LEAF SHARE** (the surface atlas's normal A; 0 = bark only): the leaf
  PATCHES ("Leaf patch variation"), the sun TRANSMISSION (back term + glow) and the SKY WRAP. The trunk and the bare
  branches keep their bark colour, let no sun through and take the ambient by their own normal. The transmission and
  the wrap take the share BEFORE the cascades' shadow search, so the share is not one more value held across it.

## THE FAR VOXEL TREES (`TreeVoxelFarPipeline`, "Trees/Voxel far trees")

`tree_voxel_far.cs.glsl` + `tree_voxel_far.vs.glsl`; "Trees/Voxel far trees", on; live. The world set draws only the NEAR chunks
("Trees/World/Near radius"); every OTHER resident record chunk is expanded on the GPU into voxel boxes.

* **Which chunks**: Procedural TreeSystem hands the set's chunk coordinates over every frame
  (`Renderer::setTreeNearChunks`) - only those it held the frame before too: the terrain walk that lists the set's drawn
  chunks was kicked before the update, so a chunk excluded the frame it joined left its trees undrawn for a frame (a dark
  flash at the near radius); now it draws twice for that frame.
* **How far**: `present` (`updateTreeVoxelFar`) lists this slot's record table minus those, within
  the END distance horizontally - the far volume's hand-over (`farTreesStart` + "Far overlap", as the near set's trees
  leave the main pass; 4300 m at the defaults) or, with the far volume off, "Voxel far end (m)" (4000). Procedural TreeWorld's
  record ring reaches the farther of the two that is on.

Three passes, inline in the primary after the clutter cull (the chunk count
changes per frame; off: `recordClear` empties the draws):

* CULL, a workgroup per chunk: per record its tree exactly as `splatRecordPlant` / Procedural `expandChunk` place it
  (variant, scale, yaw from its seed; its chunk's ground grid), its variant's set type -> `FarTypeGpu` (bucket = its
  voxel box mesh's FIRST QUAD, 6 indices - material, trunk-bend scale, box centre + radius at
  scale 1; built in `initTreeSetTypes`), the end
  distance and the frustum on the box sphere, appended with its bucket and its index in it (`MAX_INSTANCES` 2^20:
  ~200 trees per 256 m chunk and a quarter of the ring in view make ~1M at 20 km - 262144 overflowed at ~9 km). The
  chunks are listed NEAREST FIRST, so past the cap the farthest drop (in the table's order the overflow hit trees
  anywhere far out, different ones every frame). No bushes (`Type::farRing` off), no rocks (no voxel tier).
  **No wind in the main pass's records** (the trees stand still; the bound has no wind reach). The shadow casters'
  records carry the trunk-bend scale.
* PREFIX, one thread: each bucket's first instance and its `VkDrawIndexedIndirectCommand` (`MAX_BUCKETS` 64, the
  unused ones 0 instances). SCATTER: each record into its bucket's range.
* The draw, in THE VOXEL MARCH PASS: `StaticMeshGraphicsPipeline`'s far march pipeline (the main layout's bindings, the box's
  MeshVertex at binding 0, the 32 B record instance-rate at binding 1 - position + scale, the yaw, material, 0 (the shadow casters'
  list: the trunk-bend scale), bucket << 26 | index
  - the march's FS), `drawIndexedIndirect` over the 64 buckets right after
  the near voxel list. The same sorted records are the static mesh set's binding 26: the two voxel fragment shaders
  read a far tree there. Every buffer reaches the three compute passes as a device address; the UBO is their set's
  one binding.
* **The shadows**: the same chunks within the cascades' reach cast as their shadow billboards: "The far shadow casters" in
  [TreeShadows.md](TreeShadows.md).
* No GI or RT.

**The far voxel trees draw the same rectangle in the same pass** (`tree_voxel_far.vs.glsl`, `treeVoxelBoxRect` in
tree_voxel_box.inc.glsl - the function the near tier's VS calls too; their buckets hold 6 indices, the pipeline
culls no face). Their instance is an instance-rate record: the VS hands on its index in the sorted list
(`gl_InstanceIndex`) + the far flag, and the fragment shaders read the record there. Their cull writes the set TYPE
where the mesh index was. **NO WIND: a far voxel tree stands still**
(none of them stands beside a mesh, and the sway out there is a few hundredths of a pixel a frame) - 8 corners
for the rectangle, ONE slab test for the ray, no motion. The box's sides and a tree's scale are > 0 on the CPU
(Procedural `billboardBox`): the shaders do not clamp them.
