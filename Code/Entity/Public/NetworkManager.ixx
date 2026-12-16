export module Entity:NetworkManager;

import Core;
import :Entity;
import :NetworkManagerState;

export enum class ENetRole : uint8
{
    None,   // single player: no socket; fireNetworkEvent is a local fireEvent
    Server, // authoritative: accepts clients, streams snapshots
    Client, // corrects local entities toward server snapshots
};

// Server-authoritative entity sync over the Network library's reliable-UDP NetHost (Globals::networkManager). One per process;
// the role is picked at startup. Multiplayer.md has the protocol.
export class NetworkManager final : public NetworkManagerState
{
public:

    // ---- Lifetime and the session ----

    void initialize(); // once at startup, regardless of role
    // Set BEFORE startServer/startClient: the transport reads it at open(). Both ends must match or the handshake denies.
    static void setEncryption(bool enabled);
    bool startServer(uint16 port);
    bool startClient(const oc::string& address, uint16 defaultPort); // "ip[:port]" or "hostname[:port]" (blocking DNS)
    void shutdown(); // idempotent
    ~NetworkManager() { shutdown(); } // XCU6: after ~World's NetworkComponents unregister, before ~JobSystem

    ENetRole role() const { return m_role; }
    // Server-minted per connection (in the Welcome). 0 on the server and before the Welcome, so ownerClientId == localClientId() only on the owner.
    uint32 localClientId() const { return m_localClientId; }
    oc::string getStatusText() const; // empty when role None or the stats tweak is off

    // ---- The frame (main thread) ----

    void receive(double deltaSec); // before script/physics/world updates
    void send(double deltaSec);    // after world.update

    // ---- Ownership (server) ----

    // Hands a networked tree to a client. Call right after spawning, before send().
    void setOwner(Entity& root, uint32 clientId);
    // The server's own player body: a proximity-transfer source under clientId 0, never handed to a client.
    void setServerPrimary(Entity& entity, bool primary);
    // Contact steal: the last player to touch an object owns it, never another client's primary. Main thread.
    void stealOwnershipOnContact(Entity& object, uint32 byClientId);
    // Main thread. joined runs AFTER the Welcome and world replay are queued, so anything spawned there joins the same session stream.
    void setOnClientJoined(oc::function<void(uint32 clientId)> callback) { m_onClientJoined = oc::move(callback); }
    void setOnClientLeft(oc::function<void(uint32 clientId)> callback) { m_onClientLeft = oc::move(callback); }
    // Client: fired inside receive() when the server connection drops, before the reconnect attempt. Do not shut the host down from inside.
    void setOnServerLost(oc::function<void()> callback) { m_onServerLost = oc::move(callback); }

    // ---- Events ----

    // Fires the named script event locally and across the network (server -> clients, client -> server, relayed). Callable from job workers.
    // `sender` travels as a netId; the payload is copied.
    void fireNetworkEvent(oc::string_view name, oc::span<const uint8> data = {}, Entity* sender = nullptr);
    // Inside an event handler only: the sender (0 = server or local) and the payload (valid for the dispatch).
    uint32 currentEventSender() const { return m_currentEventSender; }
    oc::span<const uint8> currentEventData() const { return m_currentEventData; }
    // Server: authorizes events arriving from clients (false drops them). `sender` is non-null only when `clientId` owns it.
    // No filter = everything allowed: install one before any event grants state.
    using EventFilterFn = NetworkManagerState::EventFilterFn;
    void setEventFilter(EventFilterFn callback) { m_eventFilter = oc::move(callback); }
    // Listener for every dispatched network event, synchronous in the dispatch. A local fire runs on the firing thread (worker thunks included):
    // keep it cheap and thread-tolerant.
    void setOnGameEvent(oc::function<void(oc::string_view name)> callback) { m_onGameEvent = oc::move(callback); }
};

export namespace Globals
{
// Destructs after every entity holder (their NetworkComponents unregister through the open host) and before jobSystem.
OC_INIT_SEG(OC_SEG_NETWORK_MANAGER)
    NetworkManager networkManager;
}
