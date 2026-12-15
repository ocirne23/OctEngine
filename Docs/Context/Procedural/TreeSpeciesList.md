# Tree species in the repo: trees, bushes, succulents

The authored species of `Assets/Trees/`: what each one looks like, the key values that make it so, what was tried and dropped, the
undergrowth bushes per climate, the desert succulents, and the ideal climates of the trees. Read it before you tune a species or add one.

**Code:** data only: `Assets/Trees/*.tree`.

**See also:** [TreeSpecies.md](TreeSpecies.md) - the grammar; [TreeTrunks.md](TreeTrunks.md) - fork, splits, stems;
[TreeTextures.md](TreeTextures.md) - which species share a leaf texture; [TreeWorld.md](TreeWorld.md) - how the climates place them.

## Trees

The trees are placeholders. Their `Climate` (the bush-matching name):

| Climate | Trees |
|---|---|
| Temperate | `Oak`, `Willow`, `Cedar` (Oak's warmth, too dry for Oak) |
| Boreal | `Pine` |
| Savanna | `Acacia` |
| BirchWood | `Birch` / `BirchClump` / `Aspen` (their placement box is a cool band BETWEEN Pine's box and Oak's) |

The boxes are in "Ideal climates" below.

### Oak, Pine, Acacia

* `Oak`: ellipsoid, cluster cards.
* `Pine`: cone + leader, two drooping sub-branch levels, 1 m NEEDLE-spray cards of 3 fanned branches on all three tiers - single leaves
  read as bare poles.
* `Acacia`: umbrella, up-attracted sub-branches, flat 0.9 m PINNATE cards on the last two tiers; leaflets 0.07 of the card - true-to-life
  ~2 cm leaflets are invisible.

### Willow

Weeping: 20 thin limbs in TWO whorls - `Tiers 2 0.4`, an Ellipsoid envelope (Cone gave the upper whorl far too little reach), trunk
`Taper 0.35` + `BranchRadius 0.7`: the thin upper trunk caps the upper modules - the upper layer's size knob; strands that rise, arch over
the dome and hang plumb (`Rise`, `Droop`), of random length (`LengthVar 0.65`: curtains ending at layered heights), narrow cluster cards
along them, `Leaves Align 0.8`; ~5x Oak's cards per module.

### Birch, BirchClump

* `Birch`: a slender white trunk - `Bark Lenticels` + `Patches` in `Color Mark`, brown `Sections` -, a wide, open oval crown (`Radius 4.8`,
  `Angle 68 38`) of limbs with hanging twigs: `Droop` on both levels; no leaves on the limbs themselves and no twigs on their inner 30 %
  (`Levels 2`, `Start 0.3`), so the leaves sit toward the outside.
* `BirchClump`: the same with `Stems 2 3`: thinner stems that lean apart only a little (`StemLean 6`) and turn back up (`UpAttract 0.9`),
  each its own crown.

### Cedar (Lebanon cedar)

* **Trunk:** a short buttressed trunk (`Height 7.5 9.5`: shorter stems - 10.5 13 made them too long, 8.5 10.5 the tree too tall for its
  width; `Radius 0.65`, `Taper 0.08`) forking at 0.3 (`Fork 0.3`, `Crown Start 0.3`: bare below) into 4-5 gnarled, BENDING stems leaning
  apart (`Stems 4 5`, `StemLean 38`, `StemSpread 0.25`; `Curve 22 10`, `Wobble 7`, `Elbows 1.8`, `ElbowAngle 22 8`, `UpAttract 0.2`; their
  heights all random - one full-height stem stood out of the crown).
* **Splits:** each stem's top 24 % SPLITS three times into two branches fanning out wide and upward (`Split 2 3 44 0.24`), and 7 flat SPLIT
  LIMBS (`SplitLimbs 7 84 0.4`, x the `Shape Cone` envelope: long low, short high - a flat cone; even lengths made a tall, narrow tree)
  branch the same way lower down - the ONLY side limbs (`Slots 0`: the plain module limbs read as spindly).
* **Foliage:** every final tip curves up into a short whorl (`Crown Top 2 0.25`) carrying a round FOLIAGE PAD from its base (`Leaves Pad 29
  0.6 0.1 0.3 0.05`, `Size 2.2`, `Cross true`, `Style Mat` - 90 shoots; FEW LARGE cards: every card hangs on its own twig mesh, and 55 small
  ones over a wide pad read as a mass of spindly straight twigs; fine needles `ClusterLeafSize 0.035`, a lighter green `Color Leaf 0.20 0.33
  0.15`): level sheets at many heights - clouds of foliage with the branches inside them, as in the photos. The whorl limbs on the tips are
  the only modules (`Crown Radius 5.5` sets their length with `Top`; `Module Radius 0.009`, one short sub-branch level of 2); every pad card
  hangs on its own thin arched twig mesh.

Tried and dropped, the shape:

* an Ellipsoid (an egg), one straight trunk (a fir), each stem its own `Umbrella` crown (an inverted pyramid), rising limbs (a V);
* `Angle 112` from `Start 0.2` (limbs to the ground), many long plain limbs (a wide skirt under narrow splits);
* long split limbs (`SplitLimbs 3 68 0.4`: long bare branches up through the crown), long whorl limbs (`Top 2 0.5` with the pad from 35 %: a
  bare stem sticking out level);
* a high fork (`Fork 0.4`, `Radius 0.9`: the trunk too large for the crown);
* long thick falling limbs (`Angle 104 88`, `Radius 10`, `Module Radius 0.025`: too heavy), steeply rising limbs (`Angle 72 62`: a vase).

Tried and dropped, the foliage:

* cards ON the twigs in every arrangement - out to one side (the branch along every card's edge), level (`Leaves Top`), lifted
  (`Leaves Lift`), drooping or rising-then-drooping twigs, along the branch facing up (`Align 1` + `FaceUp`: too much overlap, it read as
  cut paper);
* pads of 14 cards (scattered leaves: a ~30 m^2 pad needs ~5-6 cards deep), pads of one Needles spray per card (each read as a big broad
  leaf, at any size), level uncrossed pad cards (thin lines from the side).

### Elm

Tuned with blind screenshot tests - a context-free agent naming the species from a neutrally named shot: elm first, ahead of oak and willow.

* **Crown:** one STRAIGHT trunk (`Stems 1`) whose top 65 % is a crown that FILLS a half sphere (`Split 4 3 0 0.72 -0.4 1 1.8 2`, 2 leafy
  shoots on each inner branch; the crown from 25 % of the height, its middle raised 1.8 x - a tall rounded crown, a half sphere read as a
  flat dome; `Crown Radius 7.5`: 64 tips on the dome, snaking with the trunk shape's `Wobble 14`, the last round arching out a little).
* **Limbs:** every tip ends in a whorl of 3 leafy limbs rising at 55 degrees (`Top 3 0.5 55`, `Crown Angle 55 55`) that arch over a little
  (`Module Droop 60`); thin leafy limbs (`Module Radius 0.005`, ~2 cm at the base, on ~1.5 cm split tips) with `BranchRadius 1.5` (`Module
  Radius 0.012` + `BranchRadius 6` put ~5 cm limbs on ~5 mm tips: a step in thickness).
* **Leaves:** broad OVAL leaves (`ClusterLeafWidth 0.50`, `ClusterLeafSize 0.17`).

Tried and dropped:

* a fork into 2-5 stems with fanning splits and split limbs (uneven, lumpy, a long trunk or a mass in the middle - the fill replaced it);
* level tip limbs (`Crown Angle 90`: straight horizontal branches), strong drooping limbs (willow);
* foliage only at the top (bare stems under a cap, read as acacia), narrow or many small leaves a card (read as willow);
* flat split limbs (`SplitLimbs 3 65`) and long tip limbs (`Top 3 0.8`: long thin horizontal branches), split limbs low with `Umbrella`
  (a mass of branches in the vase's middle);
* dense foliage (`Top 7`, `PerBranch 12` on 3 levels: a solid ball, 6.7 M leaf triangles in the library and a GPU device loss).

### Aspen

A tall, very straight pale grey-green trunk - `Curve 2`, `UpAttract 0.6`; dark diamond `Bark Scars 0.6`, few large dashes `Lenticels 0.35`,
`LenticelSize 2` - bare to 45 % of its height, a NARROW rounded crown (`Radius 3.4`, `Angle 50 30`) of short ascending limbs whose twigs do
not hang (`Droop 10` / `20`), ROUND yellow-green leaves (`ClusterLeafWidth 0.62`, `Aspect 0.9`, `Color Leaf 0.44 0.45 0.11`) that tremble:
`Wind Branch 1.4`; dense even stands - `Scale 0.95 1.05`, `Spacing 2.5`, `Density 100`: a clone grows from one root system.

## Undergrowth bushes

Undergrowth: Oak and Pine 4 bushes out to 8 m; Acacia 6 out to 12 m (its trees stand far apart).

A bush is a tree species with a short trunk, slots from the ground (`Crown Start 0`), a large `BranchRadius` (the thin trunk would otherwise
cap the module scale) and a short `Billboard Distance` (20-30 m: its voxels take over there).

**Texture budget:** every bush bakes 2 variants (`Bake Variants 2`) from 4 modules (`Module Count 4`; the succulents 3) - each variant is a
voxel grid and a shadow mask, and small plants that look alike need no more.

### Ground-cover bushes

**The open floor is filled by WIDTH, not count** ("dense" = less open space, not more leaves): a bush's cover grows with its radius squared,
so one wide, low ground-cover bush per climate - `Weight 2`, half the climate's bushes - fills what three round ones would, for one piece
(one slot in the set, one cull entry, one far splat):

* `Bramble` (Temperate), `DwarfBirch` (Boreal), `Brush` (Savanna): crown `Radius` 2.6, `Scale` 0.8-1.2, 14-16 near-flat slots from the
  ground, `Billboard Distance` 30. LEAVES ON EVERY LEVEL (`Levels 3`) and THIN stems: `Module Radius` 0.005, trunk `Radius` 0.02.
  **`Module Radius` is a fraction of the module LENGTH** - with `Length 0` that is the crown radius, so a "small-looking" 0.022 x 2.6 m made
  ~11 cm stems: branchy, not leafy.

### Round bushes (two per climate)

* Temperate: `Shrub` (broadleaf, round, sparse cluster cards) and `Thicket` (denser and wide, flat slot angles).
* Boreal: `Juniper` (a low SPREADING conifer, needle-spray cards, uncrossed - crossed read too dense) and `Bilberry` (knee-high, many thin
  upright stems with small dense leaf clusters).
* Savanna: `ThornScrub` (low, wide, umbrella crown, zig-zag grey stems, pinnate pads) and `Bushwillow` (an upright vase of stems, dry
  olive-yellow broadleaf clusters).
* BirchWood (the birches' own climate name, so they take no Juniper - a needle bush read wrong under birches): `Hazel` (a clump of straight
  slender stems fanning out, broad round leaves, ~2-3 m) and `Raspberry` (low canes arching over at the tips, broad leaves), both `Weight 2`,
  plus `Bilberry` and `DwarfBirch` (`Climate Boreal BirchWood`).

## Succulents (Agave, Aloe)

`Climate Desert` (no tree's, so never undergrowth), placed ON THEIR OWN by their `Placement` blocks ("THE BUSHES ON THEIR OWN" in
[TreeWorld.md](TreeWorld.md)):

* `Agave`: a dense FLOWER-SHAPED rosette: 40 slots on a short hidden trunk, the crown from 30 % of its height so the outer leaves rise off
  the ground, `Shape Cone` - the outer leaves longest -, `Angle 70 5`; each module ONE broad, short grey-green blade cupped IN like a petal -
  `Cup 50`, little random `Curve` -, `Section 1.8 0.3 0.6 0.25` (a gutter on top, widths +-25 % per module), `Swell 1.0`, `Tip 0.25`, 14
  rings x 12 sides, no leaf cards - `Leaves PerBranch 0`; `Wind Trunk 0`; the desert sand box 20 C up / 40..350 mm, 30 / ha.
* `Aloe`: 17 LONG, narrower, thicker green blades rising and curving UP, not fanning out - `Angle 42 15`, `UpAttract 0.5`, `Cup 25`,
  `Curve 8` -, `Section 1.2 0.5 0.35 0.25`, `Swell 0.4`; pale flecks in bands = the bark's `Lenticels` in a pale `Color Mark`; 18 C up /
  50..400 mm, 20 / ha.

Both bake 2 variants (`Bake Variants 2`: the plants look alike) from 3 leaf modules (`Module Count 3`). Having no leaves, they enter the
far-tree volume by their BARK blades (`bakeTreeDensity`) in the bark texture's mean colour.

## Ideal climates of the trees (`Placement`)

Placeholder ideal climates - SEPARATED (overlapping boxes put every species in every temperate wood):

| Species | Temperature | Precipitation | Density | Notes |
|---|---|---|---|---|
| Pine | -6..3 C | 600..2200 mm | 95 / ha | |
| Aspen | 2..5 C | 450..1400 mm | 100 / ha | the birches' bushes, `BirchWood`; the COLD, DRY side of the birch band: its own 2..4 C next to Pine, aspen and birch stands in 4..5 C, the birches alone in 5..6 C |
| Birch | 4..8 C | 600..1800 mm | 90 / ha | the cool band between Pine and Oak |
| BirchClump | the same | the same | 60 / ha | as Birch |
| Oak | 6..18 C | 750..2200 mm | 90 / ha | `Cluster 60 0.8`; it shares 6..8 C with the birches - Forest types split that band into oak and birch stands; birch-only bands were the most common forest |
| Willow | 11..18 C | 1300..2200 mm | 1 / ha | the wettest of Oak's |
| Cedar | 9..16 C | 350..850 mm | 5 / ha | Oak's warmth, too dry for it |
| Elm | 9..16 C | 700..1500 mm | 40 / ha | Oak's drier, cooler side - Forest types make elm woods among the oaks |
| Acacia | 20..30 C | 300..900 mm | 12 / ha | |

`ClimateWidth` 0.04 (Acacia 0.06, Aspen 0.03).
