# Hotbar, build UI, selection and interaction modes

The player's input in game mode: the grid hotbar and its hover cards, the sandbox world's PLAY / BUILD UI states, the build bar and
the six build pages, every key, unit selection and RMB move orders, and the interaction modes (Select, Build, Delete).
Read [CONTEXT.md](CONTEXT.md) first.

**Code:** `Code/Game/Private/MatchInput.cpp` (`updateGameInput`, `updateModeSwitching`, `buildCategoryItems`, `refreshBuildHotbar`,
`refreshBuildBar`), `Code/Game/Private/Structures.cpp` (`describeType`), `Code/Core/Public/GameHud.ixx`, `Code/UI/Private/GameHud/GameHudOverlay.ixx`.

**See also:**

| File | Covers |
|---|---|
| [Structures.md](Structures.md) | What the buildings on these pages do: Searchlight, Wall, Gate, Turret, Barracks, House, healer, the road paint, the Bases |
| [Labels.md](Labels.md) | World labels, bars, badges, the HUD counters |
| [Construction.md](Construction.md) | Blueprints, build cost, grid placement |
| [Modes.md](Modes.md) | The third-person player, the crosshair, the staff beam |
| [Ship.md](Ship.md) | The helm's keys (F, L, X), the landing placement |

## The RTS grid hotbar

12 slots on the GRID HOTKEYS **QWER / ASDF / ZXCV**, row-major, always visible in game mode — **on the number row
(1..9, 0, −, =) in the co-op sandbox world**, where WASD walk the third-person player (`c_gridNumberKeys`, the captions
`c_gridNumberKeyLabels`). **Every slot is also CLICKABLE**: `slotAtScreenPos` → `activateSlot`, the ONE entry point for
key and click (the sandbox world's crosshair aim never reaches the hotbar, so there it is keys only).
Clicks over the hotbar never reach the world.

Every caption is a 3–5 char SHORTHAND from `c_structureShortNames`, indexed by `EStructureType` —
**the SAME table the world tag over a building uses (shown only on the building under the aim, `m_labelsHoverId`,
and on the selected one; the badges show on all, the bars only within "Building bar distance (m)" (45) of the
CAMERA or on the selected one), so a slot and the thing it builds read
identically.** A build slot's count is `affordableCount`.

| Slot | Root page | Category page |
|---|---|---|
| Q / W / E / R / A / S (slots 0–5) | **EMPL / UNIT / STRC / PROD / RSRC / AREA** — the six build pages (`c_buildCategories`, below) | the category's items, in order (slots 0–8) |
| X (slot 9) | **DEL** — toggles Delete mode: one demolish, then straight back to Select (the held press starts no box select: `m_boxSelectBlocked`, set by `setMode`) | **DEL** (category pages cap at 9 items so X stays Delete) |
| C (slot 10) | **CNCL** — leaves Delete mode, back to Select | **CNCL** — straight back to Select |
| V (slot 11) | — | — |

**Esc / Tab = `cancelOneLevel`**: a two-click step drops → the armed item disarms → the page or
Delete mode returns to Select, **one per press**. **C = straight back to Select, whatever was
armed.** F9 / F10 save and load (see [SaveLoad.md](SaveLoad.md)).

`escWouldCancel()` is true while Esc still has an in-game meaning, and **the escape MENU only opens
when it is false — so the cancel chain keeps first claim.**

### Hover cards

Every slot carries a `HudSlot::tooltip` — `'\n'`-separated lines the overlay draws
in a box above the hotbar while the cursor is on that slot: the full type name, then
`StructureSystem::describeType` — **one sentence, the BUILD COST right under it, then the type's
exact flows, one per line.** Every metric shares one `<sign> <value> <unit>[ <note>]` column:

| Sign | Meaning | Colour |
|---|---|---|
| `-` | an input — a per-second draw, or the one-off `- 40 minerals to build` | orange |
| `+` | an output — a per-second yield | green |
| `=` | a capacity it banks (`= 200 energy`) | blue |

Anything else is a plain grey line, and **every kind of reach is ONE word, `Range N m`** — a
bubble's, a beam's, a heal radius, a build range, a house's link radius — so a card never makes a
player wonder whether "Reach" and "Radius" mean different things. **Every number is read off the
LIVE tweaks**, so a retuned economy retunes the cards; nothing there is a hand-written constant. The
page and mode slots get a one-liner instead.

> `refreshBuildHotbar` runs EVERY frame (the counts stay live), so the cards are cached per type and
> rebuilt once a REAL second (`Time::getElapsedSec` — frame-rate independent, and a paused game
> still refreshes), and `setSlotTooltip` early-outs on unchanged text — **a steady frame allocates
> nothing.** For the same reason the refresh clears only the slots this page did NOT fill.

## The sandbox world: PLAY and the BUILD UI

Two states (`GameMatch::m_buildUi`). The grid pages above are the flat modes'; the sandbox world has its own bar.

| | PLAY | BUILD UI |
|---|---|---|
| Mouse | captured: it looks (`wantsMouseCapture`) | FREE: the cursor is the aim (`m_mousePos` from the mouse listener). **Middle button held = capture, the camera turns.** |
| Aim | the crosshair (the viewport centre) | the cursor: placement, hover, picking, the wall drag and the road paint all ray through it |
| Bar | none (no slot is assigned) | the BUILD BAR |

**The build UI closes whenever the mode is back at Select** (`updateModeSwitching`): a right click, Esc at the end of
its chain, a finished demolish. Tab does not close it. The HUD counter "Build" names the page, the armed item, its cost and the keys.

### The build bar

`refreshBuildBar`; `setHotbarLayout(0, c_buildBarKeyLabels)` = one row, which the overlay draws as
a centred bar of wide slots on a dark plate, only as many as are assigned, the armed slot in gold.

* **The bar is the OPEN PAGE's items**, slot k on number key k + 1 (1 .. 9, 0, -, =), with their affordable counts and hover cards
  (`activateSlot` arms one: `armPageItem`).
* **The PAGES are a TAB STRIP over the bar** (`GameHud::setTabs`, drawn by the
  overlay, clicks through `tabAtScreenPos` → `activateTab`: shows that page with nothing armed): Emplacement, Unit,
  Structure, Production, Resource, Areas (`c_buildBarTabs` 6), the open one in gold. Tried the tabs as the bar's first slots,
  dropped because the number keys and their labels then fell on the tabs.

### The build pages

`buildCategoryItems`, MatchInput.cpp:

| Page | Items, in slot order |
|---|---|
| Emplacement (`c_emplacementItems`) | Lantern (Emitter) · Great lantern (Bastion) · Tower (Turret) · Searchlight · Cannon · Builder's hut (Constructor) |
| Unit (`c_unitItems`) | Barracks · Armory · Mage tower · Healer's hut (MedicStation) |
| Structure (`c_structureItems`) | Road (CableConveyor; over water its stroke places the Bridge by itself, so the Bridge has no slot) · Walkway · Wall · Gate · Resist ward · Absorb ward · Retaliate ward ([Wards.md](Wards.md)) |
| Production (`c_productionItems`) | Quarry · Lumberyard · Farm · Stone works (Fabricator) · Hearth (Generator) · Mirror (Solar) · Ammo works |
| Resource (`c_resourceItems`) | (the Beacon is on no page: it is the bar's ONLY item until it stands, see The build bar in [Economy.md](Economy.md)) House · Storehouse (Mineral silo: it banks stone AND wood - `fuelCapacityOf`, a Storage port in both media; the Fuel tank is off the hotbar) · Crystal store (Battery) · Lens · Ammo store |
| Areas (`c_areaItems`) | Field · Mine · Timber: painted TILES, not buildings - hold and drag a box, Shift + drag erases (The areas and the harvest in [Areas.md](Areas.md)) |

### The keys

| Key | What |
|---|---|
| **Tab** | `toggleBuildUi`: opens the build UI on the LAST armed item (Tab + a click builds again). While it is open: the NEXT PAGE (Emplacement → Unit → Structure → Production → Resource → Areas → Emplacement), **Shift+Tab the previous one**, armed on that page's last item. |
| **Q / E** | `stepSelection`: the previous / next item in ONE list over all pages (past a page's end comes the next page), wrapping. Opens the build UI. |
| **1 .. 9, 0, -, =** | the item slots of the open page (slot k = key k + 1). Opens the build UI. |
| **R** | With a ROTATED placement armed (`isRotatedPlacement`: the Cannon): turns it an eighth of a turn (`m_buildTurn`; kept across placements). The ghost shows the arc it fires in. |
| **Z X C V B N** | THE PAGE KEYS (`updateModeSwitching`): open the build UI on that page - Emplacement, Unit, Structure, Production, Resource, Areas - armed on the page's last item, like Tab. The tab strip shows each key before the page's name. Not at the helm (X is the ship's brake there). |
| **G** | Delete mode (opens the build UI: a click needs the cursor), and back to the page from it. |
| **U** | The UPGRADE MODE (`EPlayerMode::Upgrade`): drag a box over the tiles to upgrade what is in it (Shift: cancel), slots 1-4 filter the types, coloured squares show each building's tier. U again goes back. See [Tiers.md](Tiers.md). |
| **RMB** | CLOSES the build UI at once, whatever is armed or half done (`updateGameInput`). The item stays the page's last one, so Tab arms it again. |
| **Esc** | `cancelOneLevel`: the two-click step, then the armed item, then the bar. |

(F: the ship's helm and the rally flag, see Barracks units FOLLOW the player in [Structures.md](Structures.md). With an own barracks or
store selected in PLAY the number keys pick in its popup, same file.)

## Unit selection

Select mode (and Build with nothing armed), **authority only** — units simulate on the server.

**LMB DRAG (> 8 px)** draws a box on the ground and on release selects every visible own-team unit
whose screen position is inside (`NpcSystem::queryVisibleUnits` — a camera FRUSTUM query — plus
`worldToScreen`). SHIFT adds; a plain click clears. `m_selectedUnits` are owning EntityPtrs pruned on
death, drawn with a green ring.

**EVERY RMB MOVE ORDER** — ground, held re-aim, or building face — **also goes to the selected
units** (a barracks unit only until the next follow tick, see [Structures.md](Structures.md)): `orderMove` = a LOCKED target with
`moveOrder` set, auto-cleared within
`waypointRadius` so the AI resumes. A DSL `setTarget` lock never clears. **CTRL + RMB = units ONLY**
— the player stays put (`m_rmbUnitsOnly`, latched on the press for the whole hold). A FRESH order
seeds one Nav lane from the centroid of the selection's largest cluster ("Game/Nav/Group cluster
radius" 12 m).

A FRESH order can make the unit IGNORE the lane term for "Order flow blind" seconds so an old trail
cannot pull it back — **0 by default, since a fresh order SEEDS its own lane.**

## Interaction modes (`EPlayerMode`)

**Neutral / default = SELECT.** Click to inspect (highlight ring plus overhead info); RIGHT-click a building = a
MOVE ORDER to it. In the sandbox world's PLAY, HOLDING LMB is also the STAFF BEAM (The staff beam in
[Modes.md](Modes.md)); the press still selects what is under the crosshair.

**Q/W/E/R/A on the root page = Build** with that page — **the hotbar page doubles as the mode indicator.**

**Build mode ALSO click-selects** (`updateSelectionClick`, shared with Select mode): with nothing armed
every LMB inspects (and box-selects as in Select), and **with a ghost armed, a click the
placement refuses — occupied cells, i.e. on a building — selects it instead of doing nothing**, while
any click that CAN place still places.

### RMB always moves the player

Cancelling rides along on the SAME press:

1. **Whatever step is pending is cancelled, one level at a time.** A half-finished flow
   (Wall line, cable paint stroke) drops first; the next RMB disarms the item.
2. **Everything else becomes a MOVE ORDER** (green destination ring). On GROUND the capsule walks to
   the clicked point and **HOLDING RMB keeps re-aiming at the cursor**. On a BUILDING the destination
   is the CLICKED ground point pushed out to the nearest face of the inflated footprint (half
   footprint + 1.2 m) when it fell inside — **so you walk to the side you clicked instead of grinding
   into the wall.** One-shot; it does not drag. Walk-through pieces (cables, crossings, solar) count
   as ground.

**Cancels deliberately do NOT consume** — a cancel that also ate the movement reads as a dropped
input.

A respawn drops a standing order. There is no WASD movement (the letter keys are grid hotkeys; the co-op sandbox
world is the exception: WASD walk, RMB orders the selected units only - see [Modes.md](Modes.md)), and
**because RMB-hold steers, the camera yaw drag is on MIDDLE-mouse**; LEFT/RIGHT arrows also yaw, and
the wheel zooms.
