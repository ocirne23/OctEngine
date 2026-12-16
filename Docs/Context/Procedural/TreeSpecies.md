# Tree species: the `.tree` grammar

Every key of a `.tree` file (`Assets/Trees/*.tree`): trunk, crown, branch modules, leaves, foliage pads, bark, colours, undergrowth,
wind, the world placement block, and the branch shape keys (droop, elbows, blades). Read it to author or tune a tree, a bush or a succulent.

**Code:** `loadTreeSpecies` in `Code/Procedural/Private/TreeSpecies.cpp` / `Code/Procedural/Private/TreeSpecies.ixx` (the parser, `TreeSpeciesDesc`),
`Code/Procedural/Private/TreeGenerator.cpp` (what the shape keys do).

**See also:**
* [TreeTrunks.md](TreeTrunks.md) - how `Trunk Stems`, `Fork`, `Split`, `Crown SplitLimbs` and `Top` build the trunk.
* [TreeSpeciesList.md](TreeSpeciesList.md) - the species in the repo: how each one is tuned, what was tried, their climates.
* [TreeTextures.md](TreeTextures.md) - leaf types and styles, shared leaf textures, the bark texture.
* [TreeWorld.md](TreeWorld.md) - what the `Placement` block does in the world.
* [Trees.md](Trees.md) - the piece-library model, the baked variants.

## The blocks of a file

Keys and enum values are case-insensitive.

```
TreeSpecies <name>
	Seed · Scale · Kind · Climate · Weight · Wood
	Undergrowth { Bushes · Radius }
	Wind { Trunk · Branch }
	Trunk { ..., <shape> }
	Crown { ... }
	Module { ..., <shape>, Level { ..., <shape> } (up to 3) }
	Leaves { ... }
	Lod { ErrorScale }
	Bake { Variants }
	Billboard { ... }
	Bark { ... }
	Color { ... }
	Placement { ... }
```

`<shape>` = any of the `TreeBranchShape` keys ([below](#shape-the-branch-shape-keys-treebranchshape)).

## Species keys (`TreeSpecies`, `Undergrowth`, `Wind`)

* `Seed n` · `Scale min max`
* `Kind Tree|Bush` (default Tree; a Bush grows around trees, never as one - and, with a Placement block, also ON ITS OWN:
  "THE BUSHES ON THEIR OWN" in [TreeWorld.md](TreeWorld.md))
* `Climate <name>` (a Bush grows around the trees of the same climate only; a bush may list SEVERAL names -
  `Climate Boreal BirchWood` - and grows around the trees of any of them; a tree whose climate no bush shares takes every bush)
* `Weight n` (a Bush, 1..8, default 1: how often its climate picks it - it is listed n times in each tree's bush list,
  which the CPU and the far volume's GPU mirror both pick from uniformly; a tree's list holds at most
  `TREE_RECORD_MAX_BUSHES` = 8 entries in the far volume)
* `Wood x` (a Tree, default 1: x the wood a LUMBERYARD counts for one of its trees, after the size and the game's size
  exponent - `TreeWorld::surveyHarvest`'s weight. The Cedar 0.35: its massive buttressed trunk read as ~6 trees)
* `Undergrowth { Bushes (per tree, the fraction by chance) · Radius (m: out to this from the tree, at least 1.5) }`
  (a Tree; absent = "Trees/Bushes per tree" out to 8.25 m; the far volume reads it per record type)
* `Wind { Trunk (x the trunk lean + sway, 0..4, default 1) · Branch (x the branch sway of the meshes) }`

## `Trunk`

* `Count` (1..64) · `Height min max` · `Radius` · `Taper` (tip/base) · `Flare` (extra radius at the ground, a fraction, fading over the lowest 15%) · `Sink` (m below the base, default 0.5) · `<shape>`
* `Lobes n` (0..12 ridges/buttresses around the trunk; 0 = round) · `LobeDepth base top` (radius fractions) · `LobeHeight` (height
  fraction over which the ridges fade to the top depth) · `Twist` (deg over the height)
* `Stems min max` (1..8, default 1 1: each trunk piece grows that many stems from around one base)
* `StemLean` (deg from vertical, outward, x 0.8..1.1 per stem; 12)
* `StemSpread` (m from the centre to a stem's base, x 0.6..1; 0.25)
* `Fork` (0..0.9, default 0: > 0 = one trunk up to that fraction of the height, the stems forking from its top -
  "THE FORK" in [TreeTrunks.md](TreeTrunks.md))
* `Split count depth angle span` (count 2..4, default 0 = off; depth 1..5; angle deg; span 0.05..0.8 of the stem height; optional
  tipCurve -1..2, default 1; optional fill, default 0, 1 = FILL a half sphere: every stem's top splits repeatedly -
  "THE SPLITS" in [TreeTrunks.md](TreeTrunks.md), which also has the optional 7th and 8th values)
* `LeaderLean` (0..1, default 0.3: a fork's first stem leans this x StemLean - a central leader; 1 = no leader)

## `Crown`

* `Shape Ellipsoid|Cone|Umbrella|Column|Dome` (Dome: wide from the bottom up, `sqrt(1 - h^3)` floored at 0.3 - a broad
  flat-topped crown)
* `Start` (fraction of height) · `Radius` (m reach) · `Slots` (0..128) · `Fill` (probability)
* `Angle bottom top` (deg from up) · `AngleVar` · `Leader true|false`
* `SplitLimbs count angle length` (needs Trunk Split; default 0: per stem `count` side limbs `angle` deg from up, `length` x the
  stem height, splitting like its top - "THE SPLITS" in [TreeTrunks.md](TreeTrunks.md))
* `Top count reach angle` (0..16 limbs in a whorl at EVERY stem's / split's tip, from where its point starts, reach x Radius each x
  0.8..1.1, `angle` deg from up +- AngleVar (default 90: level); default 0 - a stem that ends in a flat sheet, its point hidden.
  A species with Droop grows its limbs at `Crown Angle`, so set that to the same angle)
* `BranchRadius` (max module base radius / trunk radius at the slot; caps the module scale)
* `Tiers count spread` (slots grouped into `count` whorls up the crown, each spread over `spread` of its band; envelope and angle
  follow the whorl's height - layered crowns; default 1 0.35) · an optional third value, jitter (0..1, default 0): each whorl's
  height off the even spacing by up to half a band x it (the order kept) and its reach x 1 +- 0.35 x it, per stem - sheets at
  uneven heights and widths

## `Module` and its `Level`s

* `Count` (1..256) · `Length` (m, 0 = crown radius) · `<shape>`
* `Radius` (base / LENGTH - with Length 0 a fraction of the crown radius)

`Level` (up to 3), the sub-branch levels:

* `Count` (0..64) · `Start` · `Length` · `LengthTaper` · `Angle value var` · `Radius` · `<shape>`
* `LengthVar` (each child a random 0..this shorter, 0..0.95, default 0)
* `Rise` (0..1: the start direction blended toward world-up - strands that arch over before they hang; default 0)
* `Flat` (0..1: the child's side direction blended into the parent's horizontal side - children fan out in a flat sheet; default 0)

## `Leaves`

### Cards and counts

* `Size` (m) · `Aspect` (width/length)
* `PerBranch` (0..128, per average last-level branch; other branches scale it by their length)
* `Levels` (1..4 deepest tiers that carry leaves; 1 = last level only)
* `Type Single|Cluster` · `Cross true|false` ("Leaf types" in [TreeTextures.md](TreeTextures.md))
* `Keep all inside` (default 0.85 0.6: the share of the per-branch leaves kept - `all` everywhere, x `inside` near the module root,
  the crown's shaded inside, faded to 1 from 0.15 to 0.7 of the module length out; PerBranch is the count before it. Not the pads)

### The leaf texture's keys (Cluster only)

* `Texture <species>` (Cluster: this species draws THAT species' leaf texture, in its own `Color`s - "Leaf textures are shared" in
  [TreeTextures.md](TreeTextures.md); the texture keys here are then not read)
* `Style Leaves|Needles|Pinnate|Mat`
* `ClusterLeaves` (Mat: shoots per cell; Needles: side shoots per branch; Pinnate: pinna pairs per compound leaf)
* `Shoots` (Needles / Pinnate: branches / compound leaves fanned from the card base, 1..5, default 1)
* `ClusterLeafWidth` (Leaves: a texture leaf's half width / its length, 0.1..0.6, default 0.24 narrow; 0.45 oval)
* `ClusterLeafSize` (Needles: the needle length; Pinnate: the leaflet length; 0.02..0.6)
* `Cup` (Leaves: 0..1, default 0.5 - the leaf NORMAL MAP's smooth CONVEX dome: the sides falling away from the midrib, the tip
  curled down, + a random tilt per leaf; "Trees/Leaf normal strength" scales it in the shader. Sides curving UP made a saddle with
  the tip curl - lit on the wrong half - and a crease at the midrib read as a bright ridge)
* `Veins` (Leaves: 0..1, default 0.7 - 4 pairs of wavy SECONDARY VEINS leaving the midrib toward the tip and curving out to the edge,
  at least ~1.6 texels wide (thinner ones aliased away; 7 pairs were too fine for the texture): lighter, a sunk groove in the normal
  map, thicker in the rim map - less sun through them)
* `Wrinkle` (Leaves: 0..1, default 0.3 - soft noise bumps, ~8 across a leaf, in the normal, the tone and the rim; ~20 read as
  blotches)
* `Tilt` (Leaves: 0..0.5, default 0.08 - each texture leaf's own random lean in the normal map, per axis; "Trees/Leaf specular
  curve" multiplies it, and 0.35 lit whole leaves white next to dark ones on one card)

### How the cards lie

* `NormalBend` (Cluster only; 0..1, default 0.7: card normals bent away from the module root, both faces)
* `Align` (0..1, default 0: cards stick out of the branch facing up; 1 = they lie ALONG the branch, facing out of it at random
  turns - a weeping strand's curtain)
* `Top` (0..1, default 0: a card's side direction blended into the branch's nearer HORIZONTAL side, its direction's slope taken out
  (x this) and its stem lifted onto the branch's top by its radius + 0.1 card length, and never under the LIMB (the module root,
  which curves up past its sub-branches): at least its height at the card's distance along it + its radius + 0.1 card above -
  cards lying LEVEL on the limbs, facing up, in the branch's sheet; blending the direction toward the top instead stood every card
  up, and keeping a drooping twig's slope dipped the cards under the branches)
* `FaceUp` (0..1, default 0: the card's FACE blended toward up. With `Align 1` a card lies ALONG its branch and straddles it - its
  drawn spray down the middle, over the real twig - so facing up it COVERS the branch from above; it is raised onto the branch's top
  (x FaceUp: 1.15 x the radius + 0.05 card), or it cut through the wood. A card otherwise starts at the branch centre and reaches out
  to ONE side, so the branch always runs along its edge and shows between the cards, whatever the twigs do - the cedar's failed tries)
* `Dome amount sky` (default 0.6 0.4, a Bush 0.6 0: leaves grow to the light - each per-branch leaf / card turned to FACE OUT of the
  crown and up: the direction from the module root (on the trunk axis, inside the crown) to the leaf / the module length + `sky` x up,
  jittered; its length direction laid into that dome surface by `amount` (the outward part taken out), so a twig that points out of
  the crown no longer shows its card's edge. 0 = the cards stick out of their branch. Not the pads. A module does not know its height
  in the crown, but top modules point up and side modules out, so the directions from its root already form a dome)
* `Lift a b` (default 0 0: cards raised along the module's up, free of their branch - a x the card Size for every card, plus a DOME of
  b x the module length: highest along the limb, `1 - (side / 0.45 L)^2` across, faded out over the limb's last 45 % - sheets that
  sit ABOVE the branches and taper at the edges; drooping twigs for the dome left the limbs above the cards)

### Foliage pads (`Pad`)

`Pad count width height tilt start` (Cluster; default 0 = off; tilt default 0.25, the cards' random tilt off level; start default
0.15): FOLIAGE PADS replace the per-branch leaves.

* Per module `count` cards of Size scattered through a flat DOME over its limb: centred at a point of the limb from `start` to its end,
  denser toward the end (`mix(start, 1, sqrt(r))`: a limb's inner part lies in the shade of the tiers above - foliage at its END, not
  along its whole length), area-uniform over a disc `width` x the module length to either side (x 0.4 along the limb, narrowing to 0.75
  toward its tip), at `height` x the module length x (1 - r^2) x 0.6..1 over it.
* Each card is centred on its point, level +- the tilt, its base edge (the texture's twig) toward the limb: pointing out from it +- 40
  degrees about up.
* A TWIG MESH to each card: a thin arched tube (3 sides, level 1) from the limb to the card's base edge, as thick as the texture's twig
  (0.011 card, 1.6x at the limb), so every card hangs on wood (none within 5 cm of the limb).
* Not attached to any twig: a tier reads as a cloud of foliage with the branches inside it - cards that follow the twigs could not.
* Use it with `Style Mat` and `Cross true` - one spray per card read as one big leaf at pad sizes, level cards as thin lines from the
  side.

## `Lod`, `Bake`

* `Lod ErrorScale` (x the per-level error; unused while the trees upload level 0 only - "Piece mesh LODs" in [Trees.md](Trees.md))
* `Bake Variants` (baked whole trees per species, 1..64, default 3)

## `Billboard` (the far tier: voxels and shadow billboard)

What stands for a baked variant where its meshes do not: [TreeImpostors.md](TreeImpostors.md).

* `Distance` (m: the mesh -> VOXELS switch; 0 = the meshes at every distance, casting their own shadow, and no shadow billboard;
  default 50)
* `FadeWidth` (m, 1..1023, the mesh <-> voxels crossfade band centred on Distance; 10)
* `Resolution` (px: the SHADOW BILLBOARD's mask, rounded up to a power of two, 16..2048; 512)
* `TopCardHeight` (the shadow billboard's horizontal card, a fraction of the tree's height: 0 = bottom, 1 = top; default 0.5 - its
  bake is orthographic from above, so only the card mesh moves: no re-bake)
* `AlbedoScale` (x the voxel grid's colour and the leaf colour a ray sees on the shadow billboard, linear, 0..8; default 1)
* `FarAlbedoScale` (x the FAR-TREE VOLUME's colour, linear, 0..8; default 1 - with or without `Color Far`)

## `Bark`

* `Plates lines rows` (1..64 fissure lines per family around / horizontal-break rows along, per tile)
* `Crack` (fissure width, ridge fraction) · `Breakup` (0 continuous lines .. 1 short segments) · `Relief` · `Lichen`
* `Lenticels` (0..1: birch dashes - the share of a 6 around x 24 along lattice's cells that hold a short dark dash ACROSS the branch) ·
  `LenticelSize` (0.5..4, default 1: the lattice / this - fewer, larger dashes)
* `Scars` (0..1: aspen DIAMONDS - the share of a 3 around x 12 along lattice's cells that hold a dark, rough, sunk diamond wider than
  tall)
* `Patches` (0..1: about that share of the bark dark, rough patches, wider around than along)
* `Sections` (0..1: about that share of the bark tinted to Color Section, soft areas longer along the branch)

## `Color`

* `Bark r g b` · `Leaf r g b`
* `Mark r g b` (the lenticels' and patches' colour; default 0.09 0.08 0.07)
* `Section r g b` (default 0.45 0.33 0.24)
* `Twig r g b` (the twigs / stems drawn in the LEAF texture; absent = Bark - a birch's white bark read wrong on its twigs)
* `Far r g b` (sRGB like Leaf: the FAR-TREE VOLUME's colour; absent = the leaf texture's cover-weighted mean in this species' colours,
  `leafClusterMean`)
* `LeafVariation` (0..3, default 1: the Leaves style's per-leaf spread - toward the autumn tint by up to 0.35 x it, brightness
  -15 % .. +12 % x it)
* `Accent r g b` + `AccentShare` (0..1, default 0: that share of the Leaves style's leaves in the accent colour - the odd yellow or
  red leaf)

On another species' leaf texture (`Leaves Texture`) the colours are this species' own, but WHICH leaves are accent leaves (AccentShare)
and the brightness spread are the texture's: that species'.

## `Placement` (where the world puts it)

WORLD placement, TreeWorld ([TreeWorld.md](TreeWorld.md)); absent or Density 0 = never placed in the world on its own - a Bush then only
grows as a tree's undergrowth; a Bush's block uses Density, the climate box, Cluster, MaxSlope and Altitude.

* `Density` (per ha in the ideal climate)
* `Temperature min max` (C; the IDEAL range, one value = exactly that)
* `Precipitation min max` (mm/yr; the ideal range - 2200 and up is the encoding's top, so a max there is no max)
* `ClimateWidth` (sigma of the falloff OUTSIDE the ideal box, in the normalized climate space, 0.06)
* `Cluster size coverage` (m, 0..1; size 0 = no patches) · `MaxSlope` (rise/run, 0.6)
* `Altitude min max` (m above the local water level, 1.5 ..)
* `Spacing` (m, 0..30, default 0: no other tree within max(this, its own spacing) of a tree with a higher priority - "SPACING" in
  [TreeWorld.md](TreeWorld.md))

## `<shape>`: the branch shape keys (`TreeBranchShape`)

### Curve, droop, wobble

* `Curve value var` (deg, smooth bend)
* `UpAttract` (negative droops - weakly: -1 over the length bends a horizontal branch only ~45° down)
* `Droop` (deg turned toward straight DOWN over the length, a fixed rate that stops at vertical: 400 = the strand hangs after a quarter
  of its length; 0..720, default 0). A species with ANY Droop grows each module for its own pitch (spread over the slot angles
  ± AngleVar, not the mean), and the composite places the nearest-pitch module AT that pitch with no roll jitter, so the module's down
  is exactly the world's (a mean-pitch module with roll jitter hangs its strands far off plumb).
* `Wobble` (deg random walk per segment)
* `Rings` · `Sides`

### Elbows and stubs

* `Elbows` (average count, 0..8) · `ElbowAngle value var` (deg)
* `ElbowUpBias` (probability a downward elbow turn is mirrored upward; default 0.5)
* `ElbowMinElevation` (deg vs horizontal an elbow may turn down to; default -15; a branch that already points lower before the elbow is
  not lifted)
* `ElbowRange start end` (length fractions; default 0 1)
* `Stubs` (probability an elbow carries a snapped-off stub)

**Elbows** are sharp turns on interior ring nodes, each rounded by replacing the corner with three points of a quadratic Bezier (+2
rings per elbow); everything along a branch is addressed by its arc-length fraction `u`, not by ring index. A **stub** continues the
direction the branch had BEFORE the elbow (the branch that snapped off), short and thick, with a flat broken end cap.

### Flat blades (succulent leaves)

* `Section width thickness [channel] [widthVar]` (x the radius, 0.1..4, default 1 1 = round: a flat BLADE - each ring an ellipse, `width`
  across the module's X and `thickness` along its up side +Z, normals from the deformed grid; a succulent's leaf. `channel` 0..2: the
  section bent into a GUTTER, its middle that x the radius below its edges - hollow on the up side, keeled below. `widthVar` 0..0.8: a
  MODULE ROOT's width x (1 +- it), per module - a hash of the module's seed, so the random stream is unchanged: leaves of mixed widths)
* `Swell` (-0.9..3: the radius x (1 + swell x sin(pi x the length fraction)) - a blade widest near its middle instead of a linear taper
  to a needle)
* `Tip` (0..0.8 of the length narrowing to a closed point; default 0 = open end)
* `Cup` (deg, -180..180: a bend over the length toward the module's up side, +Z - a blade's face: up for an outer leaf, in toward the
  centre for an inner one - that stops once it points there; a rosette's leaves curving IN like petals. `Curve` bends about a RANDOM
  axis: leaves that fan out)
