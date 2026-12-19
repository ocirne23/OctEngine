# Upgrade tiers

Every building upgrades twice (tier 1 to 3): the upgrade mode (U) and its tier marks, the upgrade site and its stone, the Beacon first, what a tier gives each type, the tier's
look (the prefabs' tier groups) and collider, the height a tier adds to walls, wards and walkways, and its sync and save.

**Code:** `Code/Game/Private/Tiers.cpp` (the requests, `upgradeFit`, `payUpgrade`, `setTier`, `applyTierLook`, `buildTierBody`, `tierLookOf`),
`Code/Game/Private/StructureTypes.ixx` (`isTierType`, `MaxTier`), `Code/Game/Private/Structures.ixx` (`tierPick`, `tierLift`, `TierStep`, the
per-type helpers: `healthMaxOf(type, tier)`, `houseWorkersOf`, `workersNeededOf`, `guardsOf`, `gatherRangeOf`, `fieldTierMult`),
`Code/Entity/Private/Components/Game/GameStructureComponent.ixx` (`tier`, `upgrading`, `upgradePaid`, `tierStat`). Tweaks "Game/Tiers".

**See also:** [Construction.md](Construction.md) (blueprints, rubble: the upgrade site works like them), [Walkway.md](Walkway.md) (the walkway's
levels, stairs and ladders), [Carriers.md](Carriers.md) (the road graph's level rule), [Armory.md](Armory.md) (the line of fire at real heights),
[Labels.md](Labels.md) (the popup), [Sync.md](Sync.md), [SaveLoad.md](SaveLoad.md).

## Which types

`isTierType`: every placeable building and the Walkway; not the Road, the Bridge, the crossings, the old cables, the Fuel tank or the areas.
The tier is `GameStructureComponent::tier`, an index (0 = tier 1 .. `MaxTier` 2 = tier 3).

## The upgrade

| | |
|---|---|
| Start | The **upgrade mode** (below), or the selection popup's last button "Upgrade to tier N" / "Cancel upgrade". Both call `GameMatch::requestUpgrade(ids, cancel)`; a client sends **GqT** `[u8 cancel][u16 count][u32 id] x count` (200 ids an event at most). The authority applies each in `tickAuthority` (`applyUpgradeRequest`): **ONE structure per id** (a wall, gate or walkway too: no run). Start: where it fits; cancel: an upgrade site only, the stone in it is lost. |
| The fit (`upgradeFit`) | Own, a tier type, under tier 3, built (not a blueprint or rubble), not upgrading - and **THE BEACON FIRST**: a building reaches a tier only when its team's Beacon has it (the Beacon itself has no such rule). The popup's sub line gives the reason (`upgradeFitReason`). |
| The upgrade site | `upgrading` 1: the building WORKS ON; the stone goes into `upgradePaid`. `investMaterials` sends a site's stone to `payUpgrade` (before any repair), so every builder pays it: the walkers' build work (`blueprintNeed` gives a site's missing stone, `carrierAccepts` takes it as a build target), the Builder's hut (`findBuildTarget`) and the player's inventory. |
| The cost (`upgradeCost`) | The type's cost x "Upgrade cost (x cost)" (2 for tier 2, 6 for tier 3); the Beacon (cost 0) "Beacon upgrade cost" (500 / 3000). A cost of 0 upgrades at once, and so does every upgrade under "Free instant build" ("Game/Construction"; no stone). |
| Under attack | **No stone goes in while a living enemy unit is within "Rubble safe radius (m)"** (30) - the rubble rule (`rubbleBlocked`, the `rubbleUnsafe` cache of `refreshRubbleSafety` covers sites too). A player is exempt, as for rubble. |
| Done | `payUpgrade` at the cost: the tier goes up (`setTier`), the "built" sound, and GPl again. |
| Rubble | A site that falls to rubble loses its stone. **A rubble pile keeps its tier**: it is built up again at it. |

## The upgrade mode (U)

`GameMatch::updateUpgradeMode` (`Code/Game/Private/MatchInput.cpp`), an `EPlayerMode` of the build UI like Delete (G). **U** opens it (not before the
Beacon stands; not at the helm); U again goes back to the build page it was opened from, or out of the build UI. RMB closes it, Esc drops a
half-drawn box first, the page keys Z-N go to a build page.

* **The bar:** one tab "U Upgrade", and four FILTER slots (`EUpgradeFilter`; 1-4, Q / E or a click): All, Walls (walls, gates, walkways,
  wards, the Watch post), Guns (Cannon, Ballista), Buildings (the rest). So a box over a walkway with guns on it takes the deck, the guns, or both.
* **The box:** LMB drag over the tiles (32 cells a side at most), like the Areas page. Every own tier-type structure of the filter whose
  footprint is in it gets a cross: the next tier's colour where `upgradeFit` passes, and the release starts those sites. **Shift+drag** cancels
  instead: a red cross on each upgrade site. The note gives the count and the stone; with nothing to start, the reason (the first fit that
  failed, not counting tier 3 or a site).
* **THE TIER MARKS:** every own tier-type structure within 60 m of the cursor (and every one in the box) shows a square in its tier's colour -
  **tier 1 grey, tier 2 blue, tier 3 gold** - three lines thick; an upgrade site adds a pulsing square of the next tier's colour inside.
  `StructureSystem::tierMarkAt` places it: a wall, gate, ward or Watch post on its top (with its tier's blocks), a walkway on its walk surface,
  **a gun on its own top** (so a gun on a deck has its own mark over the deck's), any other building on the ground just outside its footprint.

`setTier`: the tier, `stampTuning` (the tier's health and stores; the extra health is whole, a damaged building keeps its damage), the look,
the collider, the snow site, `markLinksDirty` (the walkway decks and the ward tops are solved again).

## What a tier gives

Every value is a "Game/Tiers" pair [tier 2, tier 3]; tier 1 is the type's own (`tierPick`). The Beacon has no effect of its own: it is the
prerequisite.

| Types | Tier 2 / tier 3 | Where |
|---|---|---|
| Every type but the wall and the gate | health x1.5 / x2.25 ("Health (x)") | `healthMaxOf(type, tier)` |
| Wall, Gate | health x2 / x3; **the enemy's breach cost** x1.5 / x2 | `healthMaxOf`, `GameMatch::gatherNavFeed` |
| Wall, Gate, the wards, the Watch post, the Walkway | **+`TierStep` (2 m) of height per tier**: walls 3 / 5 / 7 m, ward and Watch post tops +2 / +4 m, walkway decks 2 / 4 / 6 m | below, [Walkway.md](Walkway.md) |
| Wards | effect x1.5 / x2 (Resist share, at most 0.95; Absorb shield; Retaliate share) | `tickWards` |
| Watch post | a guard's range x2.5 / x3 there ("Watch post range (x)") | `watchPostRangeAt` |
| Lantern, Great lantern, the Beacon's shield | field reach and strength x1.25 / x1.5 ("Fields, towers, cannon, healer") | `fieldTierMult` |
| Light tower | range and damage x1.25 / x1.5 | `GameStructureComponent::tierStat` |
| Searchlight | range x1.25 / x1.5 (the cone, its burn and its light) | the component, `publishSearchlights` |
| Healer's hut | heal rate and radius x1.25 / x1.5 (units and the player) | the component, `GameMatch::tickMedicHealing` |
| Cannon | its shell's damage and splash x1.25 / x1.5 (`CannonShot::power`); reload x1 / x0.85 | `tickCannons`, `NpcSystem::fireCannonShell` |
| Ballista | its bolt pierces 6 / 8 units (`CannonShot::pierce`); reload x0.85 / x0.7 | `tickCannons`, `NpcSystem::fireBallistaBolt` |
| Builder's hut | build and repair rate x1.5 / x2 ("Production, builder, wards, lens"); stone store 150 / 200 ("Builder's hut store"; tier 1: "Builder's hut stone store", 100) | `tickConstructors`, `stampTuning` |
| Barracks | population cap x1.5 / x2 (no unit health) | `stampTuning` |
| Armory, Mage tower | guards 15 / 20, mages 8 / 12 | `guardsOf` |
| House | workers 8 / 12, food store 15 / 20 | `houseWorkersOf`, `stampTuning` |
| Storehouse, Crystal store, Ammo store | every store x2 / x3 | `stampTuning` |
| Lens | its buffer and rate x1.5 / x2 | `stampTuning`, `levelLightNet` |
| Quarry, Lumberyard, Farm | workers 6 / 8 (jobs too), worker range x1.25 / x1.5, store 150 / 200 | `workersNeededOf`, `gatherRangeOf`, `stampTuning` |
| Stoneworks, Hearth, Ammo works, Mirror | output (and what it burns) x1.5 / x2 | `tickProduction` |

The per-instance capacities are the component's (`capacity[]`): the mirror (GSt fractions) and the HUD read those, never the type's.

## The look and the collider

**The prefab carries the tier's parts** (`applyTierLook`, at spawn, on every tier change and after rubble): a child named **`Tier2` / `Tier3`**
shows from that tier on, one named **`Tier1Only` / `Tier2Only` / `Tier3Only`** at that tier only (authored `Enabled false`); nothing shows on
rubble. **Each group is `Static true`** and so is the root ([Entity StaticBake.md](../Entity/StaticBake.md)): a group draws as one baked
mesh, and the root's own Render with the loose pieces under it as another. A group stays its own entity (`Static` is never folded into
an ancestor), so `applyTierLook` still finds it by name.

**A TIER IS A WHOLE BODY, not an add-on.** The root's own Render (a plain box: the blueprint and rubble tint's colour) cannot be hidden, so
`Tier1Only` / `Tier2Only` / `Tier3Only` each hold that tier's complete building, made slightly larger than the root's box so they ENCLOSE
it (a yard building's root is its floor slab: that stays visible on every tier). Pieces outside the groups show on every tier (a log pile,
a crystal and what holds it). **A prefab `Scale` is UNIFORM** (the loader reads one number), so the shapes the baseshapes cannot make
come from **`Models/buildingKit.obj`** (container `buildingKit`): window pane and frame, door and frame, arrow slit, 2 / 4 / 6 m timbers, a
post, a plate, a storey band, a buttress, gable / hip / spire roofs. `house.pre` is the reference. A `Scale` inside `Component Render` scales
that mesh only; one on the entity scales its children too (a scaled window or door with its frame as a child). Four styles (`tierLookOf`):

| Style | Types | The tiers | Collider (`buildTierBody`) |
|---|---|---|---|
| Storey | the plain buildings (Hearth, Lumberyard, Crystal store, Stoneworks, Storehouse, House, Quarry, Armory, Ammo works, Ammo store, Farm) | a two-storey (tier 2) and a three-storey (tier 3) version of the building, 2 m taller per tier | a box on the type's top: 0.95 of the footprint, `TierStep` x tier tall |
| Line | Wall, Gate, the wards, the Watch post | one taller piece per tier (2 m per tier) with its coping or crenellations at the new top; a ward's crystal moves up (`Tier1Only` / `Tier2Only` / the `Tier3` group's crystal; `beamPointOf` follows it), and so does the coloured rune on its walk surface (a `TierNOnly` copy 2 m higher per tier); the Watch post's corner posts the same | a full-cell box on the type's top (`typeTopOffset`: a tower's post height); a gate's is on the Gate layer and lets the players through |
| Tower | the Light tower and the Searchlight | **the whole upper body rises `TierStep` (2 m) per tier**, so the top stays about 2.5 m over the same tier's wall: each `TierNOnly` group holds that tier's whole tower up to its top (the Light tower's crystal 3.6 / 5.6 / 7.6 m over the origin, the Searchlight's lamp 3.4 / 5.4 / 7.4: `GameStructureComponent::towerTop` of `TurretCrystalHeight` / `SearchlightLampHeight` - `beamPointOf`, the strike, the cone). The Searchlight's turning `Head` is ONE root child, authored at its tier 1 height: `applyTierLook` lifts it (`Ref::headY` + `tierLift`), and the cone (`publishSearchlights`) starts there | a box 0.6 x the footprint wide on the type's top, `TierStep` per tier tall |
| Pylons | a building with its crystal or head on top (Lantern, Mirror, Great lantern, Barracks, Builder's hut, Beacon, Healer's hut, Lens, Mage tower) | a richer body at the same height (the crystal, the mirror or the `Head` stays where it is: the beam point and the turning head use it), with decorative towers, spires or obelisks that leave the top free | none |
| Bands | Cannon, Ballista (they stand on decks: no height) | a better-made weapon on the same footprint (iron bands, wheels, a mantlet, bronze trim at tier 3) | none |

The collider is a body of its own (`Ref::tierBody`, like the ship rail's): built, landed and not rubble only (`shipJoin` / `shipLeave`). The
label anchor and a storey building's beam point rise with the tier.

## Sync and save

**GPl** carries the tier: one more byte, bits 0-1 the tier, bit 7 the upgrade site. The server sends GPl again when a site starts or is
cancelled (`onStructurePlaced`) and when it completes (`onStructureBuilt`); `mirrorPlace` applies both on a known id (`setTier`). A site's paid
stone is not mirrored: a client's popup says "to tier N". The save: `Tier` (the tier number, 2 or 3; a rubble pile's too) and `UpgradePaid`
(an upgrade site); `loadFrom` applies the tier before the health and the stores.
