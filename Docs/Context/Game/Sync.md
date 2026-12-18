# Multiplayer sync

What the server sends to clients and what clients may ask for: the game events (GPl, GRm, GSt, GCb, GCf, GAr, GLt, GWv, GDm, GMp, GPz ...),
the structure mirror, the snapshot game blob, puppet capsules, the `Gq*` requests. Read [CONTEXT.md](CONTEXT.md) first.

**Code:** `Code/Game/Private/MatchNet.cpp` (the events, the join replay, the requests), `Code/Game/Private/StructuresSync.cpp` (the `mirror*` appliers),
`Code/Game/Private/Player.cpp` (`clientAdopt`), `Code/Entity/Private/NetworkManager.cpp` in Entity (`packGameStateBlob`).

**See also:** [Entity Multiplayer.md](../Entity/Multiplayer.md) (the protocol, snapshots, claims),
[App Menu.md](../App/Menu.md) (the lobby and the chat), [Network CONTEXT.md](../Network/CONTEXT.md) (the transport).

The server runs ALL sim. Sync is three-layered.

## The three layers

### 1 — Player-structure MIRROR over game events

**GPl / GRm** reliable on change, plus a join replay. The `mirror*` appliers in StructureSystem are
idempotent; the server side is fed by StructureSystem's `onStructure*` hooks.

* **GPl carries the TIER** (its last byte: bits 0-1 the tier, bit 7 an upgrade site) and is sent again when an upgrade site starts, is
  cancelled or completes; `mirrorPlace` applies it on a known id ([Tiers.md](Tiers.md)). A client asks for upgrades with **GqT** `[u8 cancel][u16 count][u32 id] x count`.
* A completed blueprint **RE-SENDS GPl** through `onStructureBuilt`, and `mirrorPlace` on a known id
  applies the built flag idempotently. **Cable segments sit outside GSt, so this IS their build
  notification.**
* Their build PROGRESS mirrors through **GCb**, sent right after every GSt: blueprint cable and
  crossing segments only, `[u16 count]{u32 id, u8: 7 bits healthFrac + the top bit RUBBLE}` over the segment's own `healthMax` (the rubble bit
  is how a client learns that a built road piece was destroyed: it makes the piece a blueprint again), up
  to 190 records with `m_cableSyncCursor` rotating past that.
* **There is NO cable wire** — links derive locally on both sides. The cable FILLS ride **GCf**
  (`[u16 count]{u32 id, u8 fill, u8 util}`, up to 160, rotating through `m_cableFillCursor`).

* **THE AREA TILES** (Field / Mine / Timber; [Areas.md](Areas.md)) are no structures
  and have their own events: **GAr** (a paint or an erase the server applied: `[u8 kind, u8 erase, u8 team, i32 x,
  i32 z, u8 w, u8 h]` + a bit per cell for a paint), **GAc** (every tile is gone: a load), **GAh** (`[i32 cx, i32 cz, u8 bare]`: a worker changed the tile - bare: a field's load was taken, it needs seed; else the tile starts to grow), and the join replay sends
  every tile as GAr row runs (`sendAllAreas`). The harvest buildings' workers are the authority's (no sync, like the
  carriers).

Plus **GSt at 5 Hz**: per-team mineral / fuel / food totals and the grid energy figures, then u8-quantized
health / charge / fuel / minerals / munitions / food / outputFrac (a barracks' population instead; a Cannon's gun turn, -pi..pi) / flow-utilization
plus a status byte (bit0 powered, bit1 blueprint, bit2 rubble) for the first 68 NON-CABLE structures (13 B each). **Mirrored
emitters drive their LOCAL ForceComponent from the synced outputFrac**, so client-side fields are
real and the client player's shield readbacks work.

Other broadcasts: **GRt** routes, **GBu** barracks unit type, **GLt** strike beams (kind byte:
turret lightning / melee hit, then from + to), **GWv** wave index, **GDm** damage flush (10 Hz,
`{u32 clientId, f32 damage}` per owed client twin), **GMp** map, **GPz** the shared pause state (u8;
the client request is **GqZ** — any seated player may pause or resume; see the escape menu in
[`Docs/Context/App/Menu.md`](../App/Menu.md)).

### 2 — Units and shots as network entities

`Component Network` in those prefabs plus `player.pre`.

### 3 — Client capsule adoption

Each client ADOPTS its server-spawned capsule (`GamePlayer::clientAdopt`, LocalOwner scan) and
owner-simulates through the claim stream, computing shield and health locally.

## The game blob

**Every snapshot or claim record for an entity WITH a `GameUnitComponent` carries `NetRecFlag_Game`
plus 5 bytes** (`packGameStateBlob` in NetworkManager.cpp): healthFrac and energyFrac as u8, emitter
output over a fixed 0..8 range, materialsFrac, and flags = `collapsed | team<<4`.

* Server-side it is CHANGE-DETECTED and **forces the record out even when the pose alone would skip**
  (asleep body, unmoved entity); a collapse edge flushes on the next snapshot tick.
* Receivers write the entity's GameUnitComponent and drive its LOCAL ForceComponent output and team,
  **so remote bubbles render true drain/collapse state on the right team** and the overhead labels read
  components directly on every instance.
* **The entity's OWNER keeps its self-computed shield** (`applyShield` off) and takes only the
  server-authoritative materials and team. **Claims apply shield-only** — never materials or team,
  which are client-forgeable.

## Player capsules are puppets

`Puppet true` in `player.pre`: `update()` is inert, GamePlayer stamps health / energy / collapsed /
team each tick and reads materials back as LocalOwner. **Puppets are never units**: turrets, the
medic unit heal and every unit walk (`queryAllUnits`: save, far tick, scenario) skip them.

**Carried MATERIALS live on the twin**: `materialsFrac` IS the server-authoritative store, so the state
dies with the capsule. `m_clientPlayers` (clientId → capsule) is the only per-client container.

## Client intents

`Gq*` request events — **GqP** place (cables included), **GqA** an area box (paint or erase), **GqD** demolish,
**GqW** routes, **GqU** unit type, **GqZ** pause — gated by a `setEventFilter` installed by `spawnWorld` (`Gq*` ≤ 64 B,
GqA ≤ 160 B: a bit per cell of a 30 x 30 box, plus the chat's "ChM" ≤ 256 B; during the LOBBY phase the LobbySystem's filter stands instead) and validated by
the same authority seams as local input.

> **The C++ dispatch hook `NetworkManager::setOnGameEvent` is owned by App's `Session`**
> (`installNetworkCallbacks`), installed ONCE and never replaced: it routes "ChM" to the ChatSystem,
> "Lb*" to the LobbySystem and everything else to `GameMatch::handleNetEvent`. **GameMatch must NOT
> install its own hook** — a lobby client's GameMatch is constructed INSIDE a dispatch, and
> reassigning the `oc::function` there would destroy the executing lambda.

`GameMatch::onClientJoined` / `onClientLeft` (registered by `Session::startNetworkFor` when game +
server) spawn and remove per-client players and replay world state.

Gameplay tweaks sync automatically through the `Settings.Tweaks` `Synced` flag; which Game tweaks are NOT Synced: Settings in
[CONTEXT.md](CONTEXT.md).
