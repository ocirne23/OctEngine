export module Entity:NetworkManagerState;

import Core;
import Core.glm;
import Network;
import Settings;
import :EntityState;
import :Entity;
import :NetworkComponent; // NetInputState in the claim ring; no cycle - the component never imports the manager

export class NetworkManager;
export struct NetworkComponent;

export enum class ENetRole : uint8; // NetworkManager.ixx

// NetworkManager's state and helpers, without the public API (NetworkManager.ixx).
//
// Every networked entity is SERVER-OWNED, and the server mints every netId. A client registering OUTSIDE an incoming Spawn stays
// LOCAL-INERT (netId 0, never synced).
//
// Threading: every NetHost call is main-thread. Snapshot decode writes component target state on the main thread, so
// NetworkComponent::update only ever reads it from workers.
//
// Wire layout: Docs/Context/Entity/WireFormat.md.
export class NetworkManagerState
{
protected:

    friend class Entity;             // Entity::create: begin/endTreeRegistration
    friend struct NetworkComponent;  // registration, the sync params and the client-side playback inputs

    template<typename N = NetworkManager> N& self() { return static_cast<N&>(*this); }

    // ---- The component-facing calls ----

    const NetSyncParams& params() const { return Globals::settings.network.correction; }
    // Client: this frame's locally-owned body positions, rebuilt in receive() on the main thread; workers read them.
    oc::span<const glm::vec3> localOwnedBodyPositions() const { return m_localOwnedBodyPositions; }
    // Client: the server's snapshot rate from the Welcome. The playback clock runs in server tick units.
    float serverSnapshotHz() const { return m_serverSnapshotHz; }

    // Callable from spawn jobs. A server tree holds m_registerMutex across the whole spawn (begin/endTreeRegistration), so its
    // netIds stay contiguous. Client id adoption is main-thread only.
    void beginTreeRegistration() { m_registerMutex.lock(); }
    void endTreeRegistration() { m_registerMutex.unlock(); }
    // Returns the netId, or 0 = LOCAL-INERT. An occupied id is replaced with a warning (a stale twin). Unregister erases
    // only a matching component pointer. Unregistering a base id queues the Despawn.
    uint32 registerEntity(Entity& entity, NetworkComponent* comp);
    void unregisterEntity(uint32 netId, const NetworkComponent* comp);

    // ---- The session and the wire ----

    struct DynamicSpawn;

    void sendHello();
    void handleSessionMessage(NetPeerId peer, NetReader& reader, uint8 msgType);
    void handleEventMessage(NetPeerId peer, oc::span<const uint8> bytes);
    void handleSnapshot(NetReader& reader);
    void handleSpawnMessage(NetReader& reader);   // client: execute a replicated spawn with forced ids
    void handleDespawnMessage(NetReader& reader); // client: destroy the replicated root
    void handleClaimMessage(NetPeerId peer, NetReader& reader); // server: validate + apply an owner's claims
    void handleOwnerChangeMessage(NetReader& reader);           // client: adopt a per-entity ownership change
    void sendClaims();                            // client: stream claims for locally-owned entities
    // Server: per-entity ownership handover; broadcasts OwnerChange. 0 reverts to server-owned.
    void transferOwnership(uint32 netId, NetworkComponent* comp, uint32 newOwnerClientId);
    // Server, per frame: server-owned dynamics near a client's primary body transfer to it, and revert after "Release delay"
    // outside "Release radius". Primaries are the only sources: chained transfer would deadlock release on piles.
    void updateOwnershipTransfers(double deltaSec);
    void sendSnapshotTick();
    void sendEventTo(NetPeerId peer, oc::string_view name, uint32 senderClientId, uint32 senderNetId, oc::span<const uint8> data);
    void fireEventAttributed(oc::string_view name, uint32 senderClientId, oc::span<const uint8> data);
    Entity* findOwnedEntity(uint32 netId, uint32 clientId) const; // null unless clientId really owns it
    // Server: encodes one spawn record into `out`. Returns 0 if it cannot be sent. `transferred` collects (netId, owner)
    // pairs whose ownership diverged; they go out as OwnerChange after the batch.
    size_t encodeSpawnRecord(const DynamicSpawn& rec, oc::span<uint8> out, oc::vector<oc::pair<uint32, uint32>>& transferred);
    bool spawnReplicatedRecord(NetReader& reader); // client: one record of a Spawn batch; false = reader exhausted
    void drainSpawnStreams();                      // server: flow-controlled per-peer spawn/despawn delivery

    struct Replicated
    {
        Entity* entity = nullptr;
        NetworkComponent* comp = nullptr;
    };

    ENetRole m_role = ENetRole(0); // ENetRole::None
    NetHost m_host;
    NetPeerId m_serverPeer = InvalidNetPeerId; // client role: the one outgoing connection
    NetAddress m_serverAddress;                // client role: kept for auto-reconnect
    oc::vector<NetPeerId> m_readyPeers;       // server role: peers past Hello (ids recycle - cleared on Disconnected)

    oc::map<uint32, Replicated> m_entities;   // ordered: deterministic round-robin cursor
    mutable std::mutex m_entityMutex;
    // Serializes id minting and the spawn-record maps. Lock order: m_registerMutex before m_entityMutex.
    std::recursive_mutex m_registerMutex;

    uint32 m_sentTweakGeneration = 0; // server: last TweakRegistry sync generation broadcast
    // Client: events that arrive before the Welcome, replayed once welcomed. Bounded.
    oc::vector<oc::vector<uint8>> m_preWelcomeEvents;

    // Server: one record per live replicated spawn. Component ids are baseId..baseId+componentCount-1.
    struct DynamicSpawn
    {
        uint32 baseId = 0;
        uint32 componentCount = 0;
        uint32 ownerClientId = 0; // whole-tree ownership, applied by the client to every component of the spawn
        oc::string path;      // what the client spawns (template sourceFile, prefab name fallback)
        glm::vec3 spawnPos = glm::vec3(0.0f);
        glm::quat spawnRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        float spawnScale = 1.0f;
    };
    oc::map<uint32, DynamicSpawn> m_dynamicSpawns;              // by baseId (server)
    oc::unordered_map<const Entity*, uint32> m_dynamicRootIds;  // root -> baseId for one spawn call; purged every send()
    oc::vector<uint32> m_pendingSpawnAnnounce;                  // announced by send()
    oc::vector<uint32> m_pendingDespawn;
    uint32 m_nextNetId = 1;    // server-minted, the only id authority; 0 = local-inert (never registered)
    // Server: what each ready peer is still owed, drained by drainSpawnStreams(). Ids only: a spawn despawned before its send is skipped.
    // Also the peer's snapshot stream state (sentTick slot, round-robin cursors per distance tier).
    struct PeerStream
    {
        oc::deque<uint32> owedSpawns;   // baseIds, in announce order (join replay first)
        oc::deque<uint32> owedDespawns;
        uint32 clientId = 0;
        uint8 slot = 0;
        uint32 tierCursor[3] = {};      // indices into m_tickEntities
    };
    oc::unordered_map<NetPeerId, PeerStream> m_peerStreams; // erased on Disconnected (peer ids recycle)
    uint32 m_peerSlotMask = 0;                              // taken slots (bit = slot)
    oc::vector<oc::pair<uint32, uint32>> m_spawnTransferScratch;
    // Snapshot tick scratch (server): the entity set as a flat array, and player positions by clientId.
    struct TickEntity { uint32 netId; Entity* entity; NetworkComponent* comp; };
    oc::vector<TickEntity> m_tickEntities;
    oc::vector<oc::pair<uint32, glm::vec3>> m_playerFocus;
    oc::vector<glm::vec3> m_peerFocus;
    oc::vector<uint8> m_tierScratch;
    void observeSnapshotTick();                            // per entity: sample the record, stamp changedTick
    void sendSnapshotTo(NetPeerId peer, PeerStream& stream); // per peer: relevance-thinned records under a budget

    // Client: id assignment scope while executing one replicated Spawn (main thread, synchronous)
    uint32 m_incomingSpawnBase = 0;
    uint32 m_incomingSpawnCount = 0;
    uint32 m_incomingSpawnCursor = 0;
    uint32 m_incomingSpawnOwner = 0;

    // clientIds: stable per connection, minted by the server at Hello (peer ids recycle, clientIds don't)
    uint32 m_localClientId = 0; // client: from the Welcome; always 0 on the server
    uint32 m_currentEventSender = 0; // see currentEventSender()
    oc::span<const uint8> m_currentEventData;
    using EventFilterFn = oc::function<bool(uint32 clientId, oc::string_view name, oc::span<const uint8> data, Entity* sender)>;
    EventFilterFn m_eventFilter; // server, see setEventFilter
    oc::function<void(oc::string_view)> m_onGameEvent; // see setOnGameEvent
    uint32 m_nextClientId = 1;  // server
    oc::unordered_map<NetPeerId, uint32> m_peerClients; // server: ready peer -> clientId (erased on Disconnected)
    oc::function<void(uint32 clientId)> m_onClientJoined; // server, main thread
    oc::function<void(uint32 clientId)> m_onClientLeft;
    oc::function<void()> m_onServerLost; // client, main thread, see setOnServerLost

    // Client: recent claims per owned entity. Every Claim packet carries the whole ring.
    struct ClaimRecord
    {
        NetInputState input;
        glm::vec3 pos;
        glm::quat rot;
        glm::vec3 linVel;
        glm::vec3 angVel;
    };
    static constexpr uint32 ClaimRedundancy = 8;
    struct ClaimRing
    {
        ClaimRecord records[ClaimRedundancy]; // indexed seq % ClaimRedundancy
        uint32 newestSeq = 0;
        // Count from the valid consecutive run ending at newestSeq, never the sequence: a re-acquired entity must not replay old positions.
        uint32 validCount = 0;
    };
    oc::unordered_map<uint32, ClaimRing> m_claimRings; // by netId, created on demand for owned entities
    uint32 m_lastClaimStep = 0; // claims are phase-locked to the physics step; see send()
    oc::vector<glm::vec3> m_localOwnedBodyPositions;   // see localOwnedBodyPositions()
    float m_serverSnapshotHz = 20.0f;                   // see serverSnapshotHz()
    // Snapshot history of remote-owned entities. unique_ptr keeps ring addresses stable across map growth.
    oc::map<uint32, oc::unique_ptr<NetSnapshotRing>> m_remoteBuffers;
    oc::vector<oc::pair<uint32, glm::vec3>> m_transferSources; // server scan scratch: clientId + primary body position
    // The proximity transfer never walks m_entities. m_primaryIds: netIds set as owner or server primary (transfer sources).
    // m_transferredIds: objects a client holds through transfer (reclaim candidates). Both are pruned by unregisterEntity.
    oc::vector<uint32> m_primaryIds;
    oc::vector<uint32> m_transferredIds;
    oc::vector<uint32> m_transferredScratch; // iteration copy: transferOwnership edits the list
    oc::vector<uint64> m_transferQuery;      // spatial query scratch
    void trackPrimary(uint32 netId);
    void untrackId(oc::vector<uint32>& list, uint32 netId);

    // netId, not Entity*: the sender may die before the drain.
    struct PendingEvent { oc::string name; oc::vector<uint8> data; uint32 senderNetId = 0; };
    oc::vector<PendingEvent> m_pendingOutgoingEvents; // filled from any thread, drained by send()
    std::mutex m_eventMutex;

    void applyLinkSim(); // Globals::settings.network's link simulation -> m_host's config
    bool m_initialized = false;
    double m_snapshotAccum = 0.0;
    double m_netTime = 0.0; // wall clock for the claim displacement budget; sequence numbers are attacker-controlled and only narrow it
    uint32 m_serverTick = 0;
    bool m_warnedUnknownRecFlags = false;
    // Unknown snapshot ids are expected transients: a Spawn in flight or an already-landed Despawn.
};
