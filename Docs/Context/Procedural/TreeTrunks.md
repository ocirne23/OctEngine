# Tree trunks: tips, forks, splits, several stems

How the generator builds a trunk piece: the closed tip, a trunk that forks into stems, stems whose tops split into branches
(`Trunk Split`, its FILL mode and the split limbs), and clumps of several stems from one base.

**Code:** `generateTrunk` in `Code/Procedural/Private/TreeGenerator.cpp` (`appendTube`, `bentPath`, `BranchPath`).

**See also:** [TreeSpecies.md](TreeSpecies.md) - the keys' ranges and defaults (`Trunk`, `Crown`);
[TreeSpeciesList.md](TreeSpeciesList.md) - the Cedar (fork + splits), the Elm (fill), the birch clump (stems) and what was tried;
[Trees.md](Trees.md) - the model around the trunks.

## THE TRUNK'S TIP (`generateTrunk`, `appendTube`'s `tip`)

Every stem's mesh narrows over its last ~6 tip radii (`6 x Radius x Taper / height`, 0.03..0.3 of the length) to `TUBE_TIP_RADIUS` (0.12)
of the path's radius - a closed point, never an open cut. The mesh only: `BranchPath::sample` keeps the linear radius, so the slots and
their module caps are unchanged. A `Leader` grows from where that narrowing STARTS (the leader and the trunk's point taper together; from
the very end it stood on an open cut).

## THE FORK (`Trunk Fork` f > 0, several stems)

* **The lower trunk:** ONE trunk from the ground to f x the height (the flare, the ridges, the sink, rings packed toward the ground;
  STRAIGHTER than the stems - a third of the trunk shape's curve and wobble, no elbows: the stems' bend made it look bent).
* **The stems** grow from its top - each `Radius x mix(1, Taper, f) x 1.15 / sqrt(stems)` thick (at most 0.85 of the base's top), starting
  one top radius down inside it (the joint is hidden), spread by `StemSpread` around the fork, leaning out by `StemLean` from the base's direction,
  `(1 - f) x 0.7..0.95` the height long.
* **The FIRST stem** instead CONTINUES the lower trunk: from its last ring, as thick, starting along it and bending over its first 30 %
  (`bentPath`) to only 30 % of its lean, 0.85 x as long as it would be (standing near vertical, it topped the crown) - a central leader
  filling the crown's middle (leaning out like the others it left a V with an empty centre); the lower trunk ends open with no cut in view
  (stems that all started inside it left its open end showing).
* **ONE crown:** the crown's `Start` stays a TREE height, and it is ONE crown: the BASE trunk carries limbs too (from `Start` to the fork -
  the long low ones), the slots split between it and the stems by the length of each inside the crown, and every limb's envelope and angle
  (`Shape`, `Angle`) follow its height IN THE WHOLE TREE, not along its own stem (each stem its own small crown made the stems' tops an
  inverted pyramid). Its slots take their angle from WORLD up, not the leaning stem (level sheets).
* **Sectors:** each stem fills its own SECTOR of the circle: centred on its outward direction, 1.2 x its share (2 pi / stems), an even
  golden-ratio fill of it - the stems' limbs fan out around the tree (each stem's own full golden circle put limbs of neighbouring stems
  over each other, shading them). The base trunk keeps the full circle.

Without a fork (0, the default) the stems stand on the ground, each its own crown.

## THE SPLITS (`Trunk Split count depth angle span`)

Off (count < 2) a stem draws its randomness as before. The optional values: 5th tipCurve, 6th fill, 7th the fill's dome height, 8th shoots.

### The fan (no fill)

* Each stem grows only `(1 - span)` of its height (as thick at its end as the full taper puts it there) and ends OPEN, then splits into
  `count` branches - at even azimuths about it (+-0.3 rad), `angle` x 0.7..1.2 off it, pulled toward up (+0.3 up before normalizing: they
  follow the upward direction).
* The FIRST CONTINUES it: from its last ring exactly, as thick, with its sides, STARTING along the parent's direction and bending to half
  the angle over its first 35 % (`bentPath`, 9 rings) - the bark carries on into a thinner branch (a closing point beside the children read
  as a branch ending early; starting in the new direction tilted its first ring against the parent's last, a wedge-shaped gap).
* The others start half a parent radius inside it, `parent / sqrt(count)` thick (at most 0.75 of it), half the trunk's sides (at least 6).
* Each tapers to 0.45 of its start, 6 rings, no elbows or stubs, ends open where it splits again and closes into a point only at a FINAL
  tip - and splits again, `depth` rounds, every round 0.6 x as long (`ROUND_LENGTH`; 0.8 left long bare final rounds; the first round's
  length makes all rounds together about `span` x the stem height).
* The FINAL round curves: it leaves in its fan direction and bends toward `its direction + tipCurve x up` over 80 % of its length
  (`bentPath`; the 5th `Split` value, default 1: up, the whorl on its tip on top - level sheets; negative: out sideways - an elm's arching
  tips).
* The continuing and final branches (`bentPath`) take the trunk shape's `Wobble` as a random walk after their first bend half (snaking
  limbs; the first ring still meets the parent square).
* The `Crown Top` whorl sits at every FINAL tip (instead of the stem's end); `Leader` is ignored.

### FILL (the 6th `Split` value 1)

* The stem stands straight (a third of the shape's curve and wobble, no elbows) and its end is the centre of a half sphere of
  `Crown Radius`; the root cone is 80 degrees about up.
* Each split divides its cone among its children - child half-angle x 0.62 (2) / 0.55 (3+), its centre offset to the parent cone's edge at
  even azimuths (a golden angle per node, +-0.15 rad) - with 3+ children the first keeps the CENTRE direction and the others share the ring
  (all on the ring left the dome's middle empty: a bowl) - at least 8 degrees above level.
* Each child grows toward the point at its cone centre x `Crown Radius` x (rounds done / depth)^0.8 (`bentPath` from its parent's
  direction, the shape's wobble): the final tips land on the dome, every round fills its own share of it, little randomness.
* A fill branch tapers to 0.7 of its start (not the fan's 0.45: with the 1 / sqrt(count) per split three rounds left ~5 mm tips).
* `angle` is unused; `tipCurve` x 0.5 tilts the last round.
* An optional 7th value s raises the dome's MIDDLE: target y x `1 + (s - 1) x cone.y^2` - the up-pointing cones rise, the sides stay
  (default 1: a half sphere; a uniform stretch only lifted the whole canopy).
* An optional 8th value adds SHOOTS (0..8, default 0): per inner split branch - not the first round's, the innermost - that many short side
  branches (35..85 % along it, golden-angle sides, out and up, 0.35 x its length, half its thickness), each ending in a `Crown Top` whorl:
  leaves inside the crown, not only on the dome (the elm: 2).

### SPLIT LIMBS (`Crown SplitLimbs count angle length`)

Per stem `count` side limbs from the crown's start to 0.9 of the stem, evenly (jittered), at azimuths in the stem's sector (or a golden
spiral), `angle` from up (+-8), `length` x the stem height x the crown SHAPE's envelope at the limb's height in the whole tree (Cone: long
low, short high), 0.6 x the stem's radius there tapering to 0.6 of that, ending open into one round fewer of the same splits (at least one;
the first round half the limb's length). Bark and the trunk's wind (bone 0).

## MULTI-STEM TRUNKS (`Trunk Stems`, `generateTrunk`)

* A trunk piece of n > 1 stems spaces them evenly around the base (a random start azimuth, +-0.4 rad each), each `Radius` thick, leaning
  out, the first the full height and the others 0.7..0.95 of it (with a `Fork` every stem 0.7..0.95: one full-height stem stood out of the
  crown).
* `Crown Slots` are split between the stems by their LENGTH (each its own crown, `Tiers` within it; an even split left the tallest stem's
  layers sparse - lopsided cedars).
* Each stem's limbs fill a SECTOR centred on its outward direction (a golden-ratio fill): 1.2 x its share of the circle with a `Fork`,
  1.3 x its share (at most 0.65 of the circle) without one - a few limbs past the side of its stem into the clump's middle (a full circle
  per stem, and 1.6 x the share, crossed the limbs of a birch clump there; exactly the share split a two-stem clump in the middle).
* Without a fork the sector opens to the full circle over the upper half of the stem's crown (smoothstep 0.5..1 of the slot height): the
  stems lean apart there and the limbs are small.
* A slot facing into the clump is also shortened to 0.5 of its length (facing out: 1) - the crowns share the middle.
* Each stem gets its own `Leader`. All stems are bone 0 (the trunk bend); the piece's `baseRadius` is `Radius + StemSpread`.
* One stem draws its randomness in the original order: a one-stem species is unchanged.
