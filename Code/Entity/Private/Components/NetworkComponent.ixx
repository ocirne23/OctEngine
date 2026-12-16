export module Entity:NetworkComponent;

import :Entity;
import Core;
import Core.glm;
import Core.Transform;
import File;

// Snapshot record flags (the wire's per-record `recFlags` byte, mirrored into `targetFlags`). Unknown bits drop the message.
export constexpr uint8 NetRecFlag_Physics = 1 << 0; // record carries body WORLD pose + velocities (else entity LOCAL pos/rot)
export constexpr uint8 NetRecFlag_Asleep  = 1 << 1; // the server's body is asleep: hard-sync once and sleep too
export constexpr uint8 NetRecFlag_Forced  = 1 << 2; // owner must accept this correction (claims were rejected)
export constexpr uint8 NetRecFlag_Arbitrated = 1 << 3; // player-vs-player contact: the server solver owns the pose
export constexpr uint8 NetRecFlag_ServerPlayer = 1 << 4; // the SERVER's own player body: observers use the remote-player interp ring
export constexpr uint8 NetRecFlag_Game = 1 << 5; // record carries the 5-byte GAME blob (GameUnitComponent state)

// Which simulation drives this entity, seen from the LOCAL process (derived, never stored):
// the same entity reads LocalOwner on the client that owns it and RemoteOwner on the server/everyone else.
export enum class ENetAuthority : uint8
{
    Local,       // netId == 0: not part of the session (single player / client-local content)
    ServerOwned, // ownerClientId == 0: the server's simulation is the authority
    LocalOwner,  // owned by THIS process (client): my claims drive it - simulate freely, obey only Forced
    RemoteOwner, // owned by another client: their claims drive it (the server validates, everyone else replicates)
};

// Outcome of the server's plausibility gate on the newest claim (debug/editor surface).
export enum class EClaimResult : uint8
{
    None,             // no claim seen yet
    Accepted,
    RejectedSpeed,    // displacement exceeded the per-tick speed budget
    RejectedVelocity, // claimed velocity magnitude over the cap
    RejectedPath,     // trajectory raycast hit world geometry (teleporting through walls)
    RejectedTeleport, // displacement over the hard cap regardless of elapsed time
};

// Snapshot history of a REMOTE-OWNED entity, replayed a couple of ticks behind. Owned by NetworkManager; written on the
// main thread, read from workers.
export struct NetSnapshotRecord
{
    uint32 tick = 0;
    glm::vec3 pos = glm::vec3(0.0f);
    glm::quat rot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    glm::vec3 linVel = glm::vec3(0.0f);
    glm::vec3 angVel = glm::vec3(0.0f);
};
export struct NetSnapshotRing
{
    static constexpr uint32 Capacity = 16;
    NetSnapshotRecord records[Capacity]; // indexed tick % Capacity
    uint32 newestTick = 0;
    uint32 count = 0;
};

// The owner's sampled intent, streamed with each claim; the server keeps the latest accepted one on its twin.
export constexpr uint32 NetInputButton_Jump = 1 << 0;
export struct NetInputState
{
    uint32 buttons = 0;
    glm::vec3 move = glm::vec3(0.0f);
    glm::vec3 look = glm::vec3(0.0f);
};

// Connected-peer slots the per-entity send state is indexed by (the manager's MaxClients must fit).
export constexpr uint32 NetMaxPeerSlots = 32;

// Mutable per-entity sync state, heap-allocated only inside a session. NetworkManager writes it on the main thread;
// NetworkComponent::update reads and writes only its own entity's copy, from workers.
export struct NetEntityState
{
    // ---- shared by both roles ----
    NetInputState input; // owner writes its sampled intent here; the server mirrors the latest accepted one

    // Ownership acquired via OwnerChange (NetworkManager::updateOwnershipTransfers), not the Spawn. On a client it marks
    // "not my primary entity": player control drives only primaries.
    bool transferredOwnership = false;

    // Awake since the last asleep record: send one final record at rest. Both roles use it, so it stays outside the union.
    bool sleepDirty = true;

    // ---- role-exclusive: a process is ONE role for its whole life. Reading the other member is a bug. ----

    struct ServerState
    {
        // validation state (client-owned entities)
        uint32 lastClaimSeq = 0;         // newest claim seq seen (dedups the redundant resends)
        uint32 lastAcceptedClaimSeq = 0;
        // displacement budget, refilled at maxClaimSpeed per second of wall clock
        float claimBudget = 0.0f;
        double claimBudgetTime = 0.0;
        glm::vec3 lastAcceptedClaimPos = glm::vec3(0.0f); // displacement-budget anchor: the last ACCEPTED pose
        EClaimResult lastClaimResult = EClaimResult::None;
        uint16 violations = 0;           // rejected-claim count (saturating) - cheat telemetry
        uint32 forcedUntilTick = 0;      // while serverTick < this, this entity's snapshot records carry NetRecFlag_Forced

        // newest ACCEPTED claim, re-emitted by snapshot ticks in place of the twin's pose (which would pulse)
        glm::vec3 claimStreamPos = glm::vec3(0.0f);
        glm::quat claimStreamRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        glm::vec3 claimStreamLinVel = glm::vec3(0.0f);
        glm::vec3 claimStreamAngVel = glm::vec3(0.0f);
        uint32 claimStreamSeq = 0;     // seq of the stored state; 0 = none since (re)transfer
        uint32 claimStreamSentSeq = 0; // last seq a snapshot emitted (same twice = extrapolate)
        uint8 claimStreamExtrapTicks = 0;

        float releaseTimer = 0.0f; // seconds spent outside the owner's release radius

        // Arbitration (NetworkManager::stealOwnershipOnContact). Primaries: while serverTick < arbitratedUntilTick the
        // twin is solver-owned. Objects: the last two distinct touching clients, with their touch times; both fresh = contested.
        uint32 arbitratedUntilTick = 0;
        uint32 contestClients[2] = { 0, 0 };
        double contestTimes[2] = { -1.0e9, -1.0e9 };
        uint32 contestedUntilTick = 0;

        // The server's own primary (NetworkManager::setServerPrimary): a transfer source, never handed to a client.
        bool serverPrimary = false;

        // ---- Snapshot send state (NetworkManager::sendSnapshotTick) ----
        // Observed every tick; any change stamps changedTick. Per peer, sent when changedTick > sentTick[slot].
        uint32 changedTick = 0;
        uint32 sentTick[NetMaxPeerSlots] = {};
        glm::vec3 obsPos = glm::vec3(FLT_MAX); // FLT_MAX: the first observation always counts as a change
        glm::quat obsRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        glm::vec3 obsLinVel = glm::vec3(0.0f);
        glm::vec3 obsAngVel = glm::vec3(0.0f);
        uint8 obsFlags = 0;                                     // NetRecFlag bits of the observed record
        uint8 obsGameBlob[5] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF }; // 0xFF: forces the first blob send
    };

    struct ClientState
    {
        // owner-side: next outgoing claim sequence (the redundancy ring lives in the manager)
        uint32 claimSeq = 0;

        // seconds of correction suspension left after one of OUR bodies touched this server-owned body (NetSyncParams::interactionRadius)
        float localInteractionGrace = 0.0f;

        // latest server state, written by NetworkManager::receive on the main thread before the entity pass
        glm::vec3 targetPos = glm::vec3(0.0f);   // body WORLD pos when NetRecFlag_Physics, else entity LOCAL pos
        glm::quat targetRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        glm::vec3 targetLinVel = glm::vec3(0.0f);
        glm::vec3 targetAngVel = glm::vec3(0.0f); // radians/second about each world axis
        uint32 serverTick = 0;          // tick of the applied record (stale-drop for reordered packets)
        uint32 lastAppliedTick = 0;     // velocities and sleep apply once per new snapshot
        float timeSinceSnapshot = 0.0f;
        // remote-owned entities: interpolation playback
        NetSnapshotRing* remoteBuffer = nullptr; // manager-owned, set by handleSnapshot (main thread)
        float playbackTick = 0.0f;               // fractional tick the observer is displaying
        uint8 targetFlags = 0;          // NetRecFlag bits of the applied record
        bool hasTarget = false;
    };

    union
    {
        ServerState server;
        ClientState client;
    };

    explicit NetEntityState(bool isServer)
    {
        if (isServer)
            new (&server) ServerState();
        else
            new (&client) ClientState();
    }
};
// the union has no destructor dance only because both members need none - keep it that way
static_assert(std::is_trivially_destructible_v<NetEntityState::ServerState>
    && std::is_trivially_destructible_v<NetEntityState::ClientState>);

// Networked state ("Component Network" in .pre is pure PRESENCE; the server mints netIds). update() corrects a client
// toward the latest target. Dynamic bodies are corrected through the PhysicsWorld queue, since PhysicsComponent::update
// would overwrite entity.pos/rot. Kinematic and static bodies use the entity transform.
export struct NetworkComponent
{
    static constexpr EComponentID getId() { return EComponentID_Network; }

    uint32 netId = 0;         // 0 = local-inert (client-local content / single player); anything else is server-minted
    uint32 ownerClientId = 0; // 0 = server-owned; else the clientId whose claims drive this entity (never authored)

    // null outside a session. update() and outside readers must null-check.
    oc::unique_ptr<NetEntityState> state;

    // Local, ServerOwned, LocalOwner or RemoteOwner, from this process's perspective
    ENetAuthority authority() const;

    struct SpawnInfo {}; // presence only - ids are assigned in code (see registerEntity), never authored

    void spawn(Entity& entity, const SpawnInfo& info, const Transform& base);
    void destroy(Entity& entity, const SpawnInfo& info);
    void update(Entity& entity, float deltaSeconds); // client correction toward the latest target
};

export const NetworkComponent::SpawnInfo* getNetworkSpawnInfo(const Entity* entity);

// Serializes a network spawn recipe into a "Component Network" node.
export void writeNetworkSpawnInfo(const NetworkComponent::SpawnInfo& info, AssetNode& out);
