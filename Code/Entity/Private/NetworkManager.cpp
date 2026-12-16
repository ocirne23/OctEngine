module Entity;

import Core;
import Core.Log;
import Core.glm;
import Settings;
import Settings.Tweaks;
import Network;
import Physics;
import Spatial;

import :EntityState;
import :NetworkManagerState;
import :NetworkManager;

// Bump on ANY wire format change (see WireFormat.md): the handshake denies mismatched protocol ids.
constexpr uint32 GameProtocolId = 0x4F43534B;
constexpr uint16 GameNetVersion = 16;

// Engine-reserved event: Synced tweak values, server -> clients. Intercepted in fireEventAttributed, never reaches scripts.
constexpr oc::string_view TweakSyncEventName = "OcTweakSync";

enum class ENetMsg : uint8
{
    Hello = 1,
    Welcome,
    Deny,
    Snapshot,
    Event,
    Spawn,
    Despawn,
    Claim,
    OwnerChange,
};

// Bounds on a quantization range read off the wire: a peer declares its own live tweak values.
constexpr float MinWireQuantizeRange = 1.0f;
constexpr float MaxWireQuantizeRange = 1000.0f;

constexpr size_t MaxEventNameLength = 64;
constexpr size_t MaxEventDataBytes = 1024;
constexpr size_t MaxEventMessageBytes = 1 + 5 + 5 + 5 + MaxEventNameLength + 5 + MaxEventDataBytes;
static_assert(MaxEventMessageBytes <= netMaxSinglePacketMessage(NetHostConfig{}.maxPacketSize, true),
    "an event no longer fits one packet: raise maxPacketSize, lower the caps, or accept fragmenting");
// Connection-slot cap: each accepted client costs a world replay.
constexpr size_t MaxClients = 32;
static_assert(MaxClients <= NetMaxPeerSlots, "per-entity sentTick slots must cover every client");

constexpr uint8 SnapshotFlag_Quantized = 1 << 0;
constexpr uint8 ChannelSnapshot = 0;
constexpr uint8 ChannelEvent = 1;
constexpr uint8 ChannelSession = 2;
constexpr uint8 ChannelClaim = 3;

// ---- Settings (server send policy; correction thresholds are in NetSyncParams) ----
static float& s_snapshotHz = Globals::settings.network.snapshotHz;
static bool&  s_quantize = Globals::settings.network.quantize;
// Snapshots are unreliable: an oversized one is dropped, not fragmented. The default must match the single-packet cap.
static int&   s_snapshotMaxBytes = Globals::settings.network.snapshotMaxBytes;
static_assert(NetworkSettings{}.snapshotMaxBytes == int(netMaxSinglePacketMessage(NetHostConfig{}.maxPacketSize, true)) - 64,
    "the Network/Snapshot max bytes default no longer matches the transport's single-packet budget");
static int&   s_maxEntitiesPerTick = Globals::settings.network.maxEntitiesPerTick;
static int&   s_keyframeEveryTicks = Globals::settings.network.keyframeEveryTicks;
static float& s_nearRadius = Globals::settings.network.nearRadius;
static float& s_midRadius = Globals::settings.network.midRadius;
static int&   s_midEveryTicks = Globals::settings.network.midEveryTicks;
static int&   s_farEveryTicks = Globals::settings.network.farEveryTicks;
static int&   s_farKeyframeEveryTicks = Globals::settings.network.farKeyframeEveryTicks;
static int&   s_asleepKeyframeEveryTicks = Globals::settings.network.asleepKeyframeEveryTicks;
static int&   s_farMaxPerTick = Globals::settings.network.farMaxPerTick;
static int&   s_spawnRecordsPerFrame = Globals::settings.network.spawnRecordsPerFrame;
static int&   s_spawnQueueTarget = Globals::settings.network.spawnQueueTarget;
static float& s_sendPosEpsilon = Globals::settings.network.sendPosEpsilon;
static float& s_sendRotEpsilonDeg = Globals::settings.network.sendRotEpsilonDeg;
static float& s_maxVel = Globals::settings.network.maxVel;
static float& s_maxAngVel = Globals::settings.network.maxAngVel;
static bool&  s_showStats = Globals::settings.network.showStats;
// ECDH handshake + AES-128-GCM on every payload packet. Both ends must agree or the handshake denies.
static bool  s_encrypt = true;

static float& s_maxUpdateHz = Globals::settings.network.maxUpdateHz;
static float& s_maxClaimSpeed = Globals::settings.network.maxClaimSpeed;
static float& s_twinFollowGain = Globals::settings.network.twinFollowGain;
static float& s_twinResyncDistance = Globals::settings.network.twinResyncDistance;
static float& s_maxClaimVelocity = Globals::settings.network.maxClaimVelocity;
static float& s_maxClaimAngVel = Globals::settings.network.maxClaimAngVel;
static float& s_claimTeleportCap = Globals::settings.network.claimTeleportCap;
static bool&  s_claimPathRaycast = Globals::settings.network.claimPathRaycast;
static int&   s_forcedTicks = Globals::settings.network.forcedTicks;
static float& s_claimReanchorRadius = Globals::settings.network.claimReanchorRadius;
static int&   s_claimRedundancy = Globals::settings.network.claimRedundancy;
// Claim passthrough shift must stay constant: a varying, arrival-phase dependent shift makes remote motion pulse.
static float& s_ownerPredictTicks = Globals::settings.network.ownerPredictTicks;

static bool&  s_transferEnabled = Globals::settings.network.transferEnabled;
static float& s_transferRadius = Globals::settings.network.transferRadius;
static float& s_releaseRadius = Globals::settings.network.releaseRadius;
static float& s_releaseDelaySec = Globals::settings.network.releaseDelaySec;
static float& s_arbitrateSec = Globals::settings.network.arbitrateSec;
static float& s_contestSec = Globals::settings.network.contestSec;

// Every wire float passes this before reaching physics or a transform: NaN defeats the plausibility gate silently.
static bool isFinite(float v) { return std::isfinite(v); }
static bool isFinite(const glm::vec3& v) { return isFinite(v.x) && isFinite(v.y) && isFinite(v.z); }
static bool isFinite(const glm::quat& q) { return isFinite(q.x) && isFinite(q.y) && isFinite(q.z) && isFinite(q.w); }

// Wire quaternions must also be unit length: box3d builds a rotation matrix from them.
static bool sanitizeRotation(glm::quat& q)
{
    if (!isFinite(q))
        return false;
    const float len = glm::length(q);
    if (len < 1e-4f)
        return false;
    q /= len;
    return true;
}

static float quatAngleDeg(const glm::quat& a, const glm::quat& b)
{
    const float d = glm::min(1.0f, glm::abs(glm::dot(a, b)));
    return glm::degrees(2.0f * glm::acos(d));
}

static uint32 packQuat(const glm::quat& q)
{
    const float comps[4] = { q.x, q.y, q.z, q.w };
    uint32 largest = 0;
    for (uint32 i = 1; i < 4; ++i)
        if (glm::abs(comps[i]) > glm::abs(comps[largest]))
            largest = i;
    const float sign = comps[largest] < 0.0f ? -1.0f : 1.0f;
    constexpr float invSqrt2 = 0.70710678f;
    uint32 packed = largest << 30;
    uint32 shift = 0;
    for (uint32 i = 0; i < 4; ++i)
    {
        if (i == largest)
            continue;
        const float v = glm::clamp(comps[i] * sign / invSqrt2, -1.0f, 1.0f);
        packed |= uint32((v * 0.5f + 0.5f) * 1023.0f + 0.5f) << (shift * 10);
        ++shift;
    }
    return packed;
}

static glm::quat unpackQuat(uint32 packed)
{
    const uint32 largest = packed >> 30;
    constexpr float invSqrt2 = 0.70710678f;
    float comps[4];
    float sumSq = 0.0f;
    uint32 shift = 0;
    for (uint32 i = 0; i < 4; ++i)
    {
        if (i == largest)
            continue;
        const float v = (float((packed >> (shift * 10)) & 1023u) / 1023.0f * 2.0f - 1.0f) * invSqrt2;
        comps[i] = v;
        sumSq += v * v;
        ++shift;
    }
    comps[largest] = glm::sqrt(glm::max(0.0f, 1.0f - sumSq));
    return glm::normalize(glm::quat(comps[3], comps[0], comps[1], comps[2]));
}

static const char* disconnectReasonName(ENetDisconnectReason reason)
{
    switch (reason)
    {
    case ENetDisconnectReason::Local:         return "local";
    case ENetDisconnectReason::Remote:        return "remote";
    case ENetDisconnectReason::Timeout:       return "timeout";
    case ENetDisconnectReason::ConnectFailed: return "connect failed";
    case ENetDisconnectReason::Denied:        return "denied";
    case ENetDisconnectReason::Overflow:      return "reliable backlog overflow";
    default:                                  return "none";
    }
}

void NetworkManager::initialize()
{
    if (m_initialized)
        return;
    ProfileScope scope("NetworkManager::initialize", EProfileCategory::Network);
    m_initialized = true;

    const NetworkSettings& settings = Globals::settings.network;
    Tweak::onChange(settings.simPacketLoss, this, [this] { applyLinkSim(); });
    Tweak::onChange(settings.simLatencyMs, this, [this] { applyLinkSim(); });
    Tweak::onChange(settings.simJitterMs, this, [this] { applyLinkSim(); });
    applyLinkSim();
}

void NetworkManagerState::applyLinkSim()
{
    const NetworkSettings& settings = Globals::settings.network;
    NetHostConfig& config = m_host.config();
    config.simPacketLoss = settings.simPacketLoss;
    config.simLatencyMs = settings.simLatencyMs;
    config.simJitterMs = settings.simJitterMs;
}

void NetworkManager::setEncryption(bool enabled)
{
    s_encrypt = enabled;
}

bool NetworkManager::startServer(uint16 port)
{
    assert(m_role == ENetRole::None);
    NetHostConfig config;
    config.protocolId = GameProtocolId;
    config.acceptIncoming = true;
    config.encrypt = s_encrypt;
    if (!m_host.open(port, config))
    {
        Log::error("Network: failed to open server port " + oc::to_string(port));
        return false;
    }
    applyLinkSim();
    m_role = ENetRole::Server;
    Log::info("Network: SERVER listening on port " + oc::to_string(m_host.getLocalPort())
        + (s_encrypt ? " (encrypted)" : " (UNENCRYPTED)"));
    return true;
}

bool NetworkManager::startClient(const oc::string& address, uint16 defaultPort)
{
    assert(m_role == ENetRole::None);
    NetAddress addr = NetAddress::fromString(address);
    if (!addr.isValid())
    {
        const size_t colon = address.rfind(':');
        oc::string host = address;
        uint16 port = defaultPort;
        if (colon != oc::string::npos)
        {
            host = address.substr(0, colon);
            port = uint16(std::atoi(address.c_str() + colon + 1));
        }
        addr = netResolveHost(host, port);
    }
    if (addr.port == 0)
        addr.port = defaultPort;
    if (!addr.isValid())
    {
        Log::error("Network: cannot resolve server address '" + address + "'");
        return false;
    }
    NetHostConfig config;
    config.protocolId = GameProtocolId;
    config.acceptIncoming = false;
    config.encrypt = s_encrypt;
    if (!m_host.open(0, config))
    {
        Log::error("Network: failed to open client socket");
        return false;
    }
    applyLinkSim();
    m_serverAddress = addr;
    m_serverPeer = m_host.connect(addr);
    m_role = ENetRole::Client;
    Log::info("Network: CLIENT connecting to " + addr.toString()
        + (s_encrypt ? " (encrypted)" : " (UNENCRYPTED)"));
    return true;
}

void NetworkManager::shutdown()
{
    m_host.close();
    m_role = ENetRole::None;
    m_serverPeer = InvalidNetPeerId;
    m_serverAddress = {};
    m_readyPeers.clear();
    m_dynamicSpawns.clear();
    m_dynamicRootIds.clear();
    m_pendingSpawnAnnounce.clear();
    m_pendingDespawn.clear();
    m_peerStreams.clear();
    m_peerSlotMask = 0;
    m_peerClients.clear();
    m_claimRings.clear();
    m_remoteBuffers.clear();
    m_preWelcomeEvents.clear();
    m_localClientId = 0;
    m_nextClientId = 1;
}

void NetworkManager::receive(double deltaSec)
{
    if (m_role == ENetRole::None)
        return;
    ProfileScope scope("NetworkManager::receive", EProfileCategory::Network);
    m_netTime += deltaSec;

    // Rebuilt before the entity pass, so the parallel component updates read a stable snapshot.
    m_localOwnedBodyPositions.clear();
    if (m_role == ENetRole::Client && m_localClientId != 0)
    {
        const std::lock_guard<std::mutex> lock(m_entityMutex);
        for (const auto& [netId, replicated] : m_entities)
        {
            if (replicated.comp->ownerClientId != m_localClientId)
                continue;
            const PhysicsComponent* physics = getComponent<PhysicsComponent>(replicated.entity);
            if (physics && physics->bodyType == EPhysicsBodyType::Dynamic && physics->body.isValid())
                m_localOwnedBodyPositions.push_back(physics->body.getPosition());
        }
    }

    // Cap the dt fed to the transport: an uncapped long frame would pass the 5 s handshake timeouts in one step.
    m_host.update(glm::min(deltaSec, 0.5));
    for (NetEvent& evt : m_host.takeEvents())
    {
        switch (evt.type)
        {
        case ENetEventType::Connected:
            if (m_role == ENetRole::Client)
            {
                Log::info("Network: connected to server " + m_host.getPeerAddress(evt.peer).toString());
                sendHello();
            }
            else
                Log::info("Network: client connected from " + m_host.getPeerAddress(evt.peer).toString());
            break;

        case ENetEventType::Disconnected:
            // NetPeerIds recycle: drop all per-peer state on disconnect.
            oc::erase(m_readyPeers, evt.peer);
            if (const auto streamIt = m_peerStreams.find(evt.peer); streamIt != m_peerStreams.end())
            {
                m_peerSlotMask &= ~(1u << streamIt->second.slot);
                m_peerStreams.erase(streamIt);
            }
            if (m_role == ENetRole::Client && evt.peer == m_serverPeer)
            {
                Log::warning(oc::string("Network: disconnected from server (") + disconnectReasonName(evt.reason) + ")");
                m_serverPeer = InvalidNetPeerId;
                m_localClientId = 0;
                m_preWelcomeEvents.clear();
                if (m_onServerLost)
                    m_onServerLost();
                // Auto-reconnect. The world replay after Welcome is idempotent.
                if (m_serverAddress.isValid())
                {
                    Log::info("Network: reconnecting to " + m_serverAddress.toString());
                    m_serverPeer = m_host.connect(m_serverAddress);
                }
            }
            else if (m_role == ENetRole::Server)
            {
                Log::info(oc::string("Network: client disconnected (") + disconnectReasonName(evt.reason) + ")");
                if (const auto it = m_peerClients.find(evt.peer); it != m_peerClients.end())
                {
                    const uint32 clientId = it->second;
                    m_peerClients.erase(it);
                    {
                        const std::lock_guard<std::mutex> lock(m_entityMutex);
                        m_transferredScratch = m_transferredIds;
                        for (const uint32 netId : m_transferredScratch)
                            if (const auto eit = m_entities.find(netId); eit != m_entities.end()
                                && eit->second.comp->ownerClientId == clientId && eit->second.comp->state->transferredOwnership)
                                transferOwnership(netId, eit->second.comp, 0);
                    }
                    if (m_onClientLeft)
                        m_onClientLeft(clientId);
                }
            }
            break;

        case ENetEventType::Message:
        {
            if (evt.data.empty())
                break;
            const uint8 msgType = evt.data[0];
            NetReader reader(oc::span<const uint8>(evt.data).subspan(1));
            switch (ENetMsg(msgType))
            {
            case ENetMsg::Hello:
            case ENetMsg::Welcome:
            case ENetMsg::Deny:
                handleSessionMessage(evt.peer, reader, msgType);
                break;
            case ENetMsg::Snapshot:
                if (m_role == ENetRole::Client)
                    handleSnapshot(reader);
                break;
            case ENetMsg::Event:
                handleEventMessage(evt.peer, evt.data);
                break;
            case ENetMsg::Spawn:
                if (m_role == ENetRole::Client)
                    handleSpawnMessage(reader);
                break;
            case ENetMsg::Despawn:
                if (m_role == ENetRole::Client)
                    handleDespawnMessage(reader);
                break;
            case ENetMsg::Claim:
                if (m_role == ENetRole::Server)
                    handleClaimMessage(evt.peer, reader);
                break;
            case ENetMsg::OwnerChange:
                if (m_role == ENetRole::Client)
                    handleOwnerChangeMessage(reader);
                break;
            default:
                Log::warning("Network: unknown message type " + oc::to_string(msgType));
                break;
            }
            break;
        }
        }
    }
}

void NetworkManagerState::sendHello()
{
    uint8 buffer[8];
    NetWriter writer(buffer);
    writer.write<uint8>(uint8(ENetMsg::Hello));
    writer.write<uint16>(GameNetVersion);
    assert(!writer.overflowed());
    m_host.send(m_serverPeer, writer.data(), ENetDelivery::Reliable, ChannelSession);
}

void NetworkManagerState::handleSessionMessage(NetPeerId peer, NetReader& reader, uint8 msgType)
{
    switch (ENetMsg(msgType))
    {
    case ENetMsg::Hello:
    {
        if (m_role != ENetRole::Server)
            break;
        const uint16 version = reader.read<uint16>();
        if (reader.overflowed())
            break;
        if (version != GameNetVersion)
        {
            Log::warning("Network: denying client with version " + oc::to_string(version) + " (ours " + oc::to_string(GameNetVersion) + ")");
            uint8 buffer[128];
            NetWriter writer(buffer);
            writer.write<uint8>(uint8(ENetMsg::Deny));
            writer.writeString("version mismatch");
            m_host.send(peer, writer.data(), ENetDelivery::Reliable, ChannelSession);
            m_host.disconnect(peer);
            break;
        }
        // Slot cap: nothing else bounds how many connections one attacker opens.
        if (!oc::contains(m_peerClients, peer) && m_peerClients.size() >= MaxClients)
        {
            Log::warning("Network: refusing client, server full (" + oc::to_string(MaxClients) + ")");
            uint8 fullBuffer[64];
            NetWriter fullWriter(fullBuffer);
            fullWriter.write<uint8>(uint8(ENetMsg::Deny));
            fullWriter.writeString("server full");
            m_host.send(peer, fullWriter.data(), ENetDelivery::Reliable, ChannelSession);
            m_host.disconnect(peer);
            break;
        }
        if (oc::find(m_readyPeers.begin(), m_readyPeers.end(), peer) == m_readyPeers.end())
            m_readyPeers.push_back(peer);
        // A duplicate Hello resends the Welcome with the EXISTING id. A fresh id would fire onClientJoined again.
        if (const auto existing = m_peerClients.find(peer); existing != m_peerClients.end())
        {
            uint8 dupBuffer[32];
            NetWriter dupWriter(dupBuffer);
            dupWriter.write<uint8>(uint8(ENetMsg::Welcome));
            dupWriter.write<uint16>(GameNetVersion);
            dupWriter.writeVarUInt(m_serverTick);
            dupWriter.write<float>(s_snapshotHz);
            dupWriter.writeVarUInt(existing->second);
            m_host.send(peer, dupWriter.data(), ENetDelivery::Reliable, ChannelSession);
            break;
        }
        const uint32 clientId = m_nextClientId++;
        m_peerClients[peer] = clientId;
        uint8 buffer[32];
        NetWriter writer(buffer);
        writer.write<uint8>(uint8(ENetMsg::Welcome));
        writer.write<uint16>(GameNetVersion);
        writer.writeVarUInt(m_serverTick);
        writer.write<float>(s_snapshotHz);
        writer.writeVarUInt(clientId);
        assert(!writer.overflowed());
        m_host.send(peer, writer.data(), ENetDelivery::Reliable, ChannelSession);
        // Every live spawn record is owed to the peer and drained by send() under flow control, after the Welcome.
        {
            PeerStream& stream = m_peerStreams[peer];
            stream = {};
            stream.clientId = clientId;
            for (const auto& [baseId, record] : m_dynamicSpawns)
                if (!record.path.empty())
                    stream.owedSpawns.push_back(baseId);
            // Zeroed sentTick: a reused slot must not treat old entities as already sent.
            uint8 slot = 0;
            while (slot < NetMaxPeerSlots && (m_peerSlotMask & (1u << slot)))
                ++slot;
            assert(slot < NetMaxPeerSlots);
            slot = uint8(glm::min<uint32>(slot, NetMaxPeerSlots - 1));
            m_peerSlotMask |= 1u << slot;
            stream.slot = slot;
            const std::lock_guard<std::mutex> lock(m_entityMutex);
            for (const auto& [netId, replicated] : m_entities)
                replicated.comp->state->server.sentTick[slot] = 0;
        }
        // Synced tweak values ride the same ordered channel.
        {
            oc::vector<oc::vector<uint8>> chunks;
            TweakRegistry::get().packSynced(chunks);
            for (const oc::vector<uint8>& chunk : chunks)
                sendEventTo(peer, TweakSyncEventName, 0, 0, chunk);
        }
        Log::info("Network: client " + oc::to_string(clientId) + " ready (" + oc::to_string(m_readyPeers.size())
            + " total, " + oc::to_string(m_dynamicSpawns.size()) + " spawns queued for replay)");
        if (m_onClientJoined)
            m_onClientJoined(clientId);
        break;
    }
    case ENetMsg::Welcome:
    {
        if (m_role != ENetRole::Client)
            break;
        const uint16 version = reader.read<uint16>();
        const uint64 serverTick = reader.readVarUInt();
        const float snapshotHz = reader.read<float>();
        const uint32 clientId = uint32(reader.readVarUInt());
        if (reader.overflowed())
            break;
        // Drop the replicated world of any previous session: after a server restart its ids would collide with ours.
        {
            oc::vector<Entity*> staleRoots;
            {
                const std::lock_guard<std::mutex> lock(m_entityMutex);
                for (const auto& [netId, replicated] : m_entities)
                {
                    Entity* root = replicated.entity;
                    while (root->parent)
                        root = root->parent;
                    if (oc::find(staleRoots.begin(), staleRoots.end(), root) == staleRoots.end())
                        staleRoots.push_back(root);
                }
            }
            if (!staleRoots.empty())
                Log::info("Network: dropping " + oc::to_string(staleRoots.size()) + " replicated roots from the previous session");
            for (Entity* root : staleRoots)
                Globals::world.removeRootEntity(root);
            m_claimRings.clear();
        }
        m_localClientId = clientId;
        m_serverSnapshotHz = glm::clamp(snapshotHz, 1.0f, 240.0f);
        Log::info("Network: welcomed by server as client " + oc::to_string(clientId) + " (version "
            + oc::to_string(version) + ", " + oc::to_string(snapshotHz) + " Hz, tick " + oc::to_string(serverTick) + ")");
        // Events that raced ahead of the Welcome (own channel) replay now.
        for (const oc::vector<uint8>& pending : oc::exchange(m_preWelcomeEvents, {}))
            handleEventMessage(m_serverPeer, pending);
        break;
    }
    case ENetMsg::Deny:
    {
        const oc::string_view reason = reader.readString();
        Log::warning("Network: server denied us: " + oc::string(reason));
        break;
    }
    default:
        break;
    }
}

void NetworkManagerState::handleSpawnMessage(NetReader& reader)
{
    const uint16 count = reader.read<uint16>();
    if (reader.overflowed())
        return;
    // A bad record is skipped, not the batch: each record is fully read before validation.
    for (uint16 i = 0; i < count; ++i)
        if (!spawnReplicatedRecord(reader))
            break;
}

bool NetworkManagerState::spawnReplicatedRecord(NetReader& reader)
{
    const uint32 baseId = uint32(reader.readVarUInt());
    const uint32 count = uint32(reader.readVarUInt());
    const uint32 ownerClientId = uint32(reader.readVarUInt());
    const oc::string path(reader.readString());
    const glm::vec3 pos = reader.read<glm::vec3>();
    const glm::quat rot = reader.read<glm::quat>();
    const float scale = reader.read<float>();
    glm::vec3 linVel = reader.read<glm::vec3>();
    glm::vec3 angVel = reader.read<glm::vec3>();
    if (reader.overflowed())
        return false;
    if (baseId == 0 || count == 0 || path.empty())
        return true;
    if (!isFinite(pos) || !isFinite(rot) || !isFinite(scale) || scale <= 0.0f)
        return true;
    if (!isFinite(linVel) || !isFinite(angVel))
        return true;
    // Cap wire velocities: a hostile server must not launch bodies at absurd speeds.
    const float linSpeed = glm::length(linVel), angSpeed = glm::length(angVel);
    if (linSpeed > 200.0f)
        linVel *= 200.0f / linSpeed;
    if (angSpeed > 100.0f)
        angVel *= 100.0f / angSpeed;
    // The path goes to the asset loader: keep it inside Assets/.
    if (path.size() > 256 || path.find("..") != oc::string::npos || path.find(':') != oc::string::npos
        || path.front() == '/' || path.front() == '\\')
    {
        Log::warning("Network: rejecting replicated spawn with suspicious path '" + path + "'");
        return true;
    }
    {
        const std::lock_guard<std::mutex> lock(m_entityMutex);
        if (oc::contains(m_entities, baseId))
            return true;
    }
    // Spawn with the server's ids forced onto the NetworkComponents in tree order (main thread).
    m_incomingSpawnBase = baseId;
    m_incomingSpawnCount = count;
    m_incomingSpawnCursor = 0;
    m_incomingSpawnOwner = ownerClientId;
    const Transform transform(pos, scale, rot);
    EntityPtr spawned = path.find('.') != oc::string::npos
        ? Globals::world.spawnAssetFile(path, transform, true)
        : Globals::world.spawn(path, transform);
    const uint32 registered = m_incomingSpawnCursor;
    m_incomingSpawnBase = m_incomingSpawnCount = m_incomingSpawnCursor = 0;
    m_incomingSpawnOwner = 0;
    if (!spawned)
    {
        Log::warning("Network: failed to spawn replicated '" + path + "' (missing asset?)");
        return true;
    }
    if (registered != count)
        Log::warning("Network: replicated '" + path + "' registered " + oc::to_string(registered)
            + " NetworkComponents, server announced " + oc::to_string(count) + " (asset mismatch?)");
    // Launch velocities start the twin moving like the original (main thread, pre-physics).
    if (PhysicsComponent* pc = getComponent<PhysicsComponent>(spawned.get());
        pc && pc->bodyType == EPhysicsBodyType::Dynamic && pc->body.isValid())
    {
        pc->body.setLinearVelocity(linVel);
        pc->body.setAngularVelocity(angVel);
    }
    Globals::world.addRootEntity(oc::move(spawned));
    return true;
}

void NetworkManagerState::handleDespawnMessage(NetReader& reader)
{
    const uint16 count = reader.read<uint16>();
    if (reader.overflowed())
        return;
    for (uint16 i = 0; i < count; ++i)
    {
        const uint32 baseId = uint32(reader.readVarUInt());
        if (reader.overflowed())
            return;
        if (baseId == 0)
            continue;
        Entity* entity = nullptr;
        {
            const std::lock_guard<std::mutex> lock(m_entityMutex);
            if (const auto it = m_entities.find(baseId); it != m_entities.end())
                entity = it->second.entity;
        }
        if (entity)
            Globals::world.removeRootEntity(entity);
    }
}

void NetworkManager::setOwner(Entity& root, uint32 clientId)
{
    if (m_role != ENetRole::Server)
        return;
    const oc::function<void(Entity&)> apply = [&](Entity& entity)
    {
        if (NetworkComponent* comp = getComponent<NetworkComponent>(&entity))
        {
            comp->ownerClientId = clientId;
            comp->state->server.lastAcceptedClaimSeq = 0;
            comp->state->server.claimStreamSeq = 0;
            trackPrimary(comp->netId);
        }
        if (SceneComponent* scene = getComponent<SceneComponent>(&entity))
            for (const EntityPtr& child : scene->children)
                apply(*child);
    };
    apply(root);
    // The root grouping map lives only until send(): call setOwner in the spawn's own frame.
    if (const auto it = m_dynamicRootIds.find(&root); it != m_dynamicRootIds.end())
        m_dynamicSpawns[it->second].ownerClientId = clientId;
    else
        Log::warning("Network: setOwner on '" + oc::string(root.getName())
            + "' after its spawn was announced - clients will not learn the ownership");
}

// ---- Game blob (GameUnit state on the entity sync; layout in Game/Sync.md) ----
constexpr float GameBlobOutputRange = 8.0f;
constexpr size_t GameBlobBytes = 5;

static bool packGameStateBlob(Entity* entity, uint8 out[GameBlobBytes])
{
    const GameUnitComponent* unit = getComponent<GameUnitComponent>(entity);
    if (!unit)
        return false;
    const auto frac8 = [](float v) { return (uint8)glm::clamp(v * 255.0f, 0.0f, 255.0f); };
    float output = 0.0f;
    if (const ForceComponent* fc = getComponent<ForceComponent>(entity); fc && fc->emitter.isValid())
        output = fc->emitter.getOutput();
    out[0] = frac8(unit->health / glm::max(unit->healthMax, 1e-3f));
    out[1] = frac8(unit->energy / glm::max(unit->energyMax, 1e-3f));
    out[2] = frac8(output / GameBlobOutputRange);
    out[3] = frac8(unit->materialsFrac);
    out[4] = uint8((unit->collapsed ? 1u : 0u) | (uint32(glm::min((int)unit->team, 7)) << 4u));
    return true;
}

// Materials and team are server-authoritative: a claim never applies them, or a client could mint its own inventory.
static void applyGameStateBlob(Entity* entity, const uint8 blob[GameBlobBytes],
    bool applyShield, bool applyMaterials, bool applyTeam)
{
    GameUnitComponent* unit = getComponent<GameUnitComponent>(entity);
    if (!unit)
        return;
    ForceComponent* fc = getComponent<ForceComponent>(entity);
    const bool hasEmitter = fc && fc->emitter.isValid();
    if (applyMaterials)
        unit->materialsFrac = blob[3] / 255.0f;
    if (applyTeam)
    {
        unit->team = (blob[4] >> 4u) & 7u;
        if (hasEmitter)
            fc->emitter.setTeam(unit->team);
        GameUnitComponent::applyTeamTint(*entity);
    }
    if (!applyShield)
        return;
    unit->health = blob[0] / 255.0f * unit->healthMax;
    unit->energy = blob[1] / 255.0f * unit->energyMax;
    unit->collapsed = (blob[4] & 1u) != 0;
    if (hasEmitter)
    {
        const float synced = blob[2] / 255.0f * GameBlobOutputRange;
        fc->emitter.setOutput(unit->puppet ? glm::max(synced, 0.01f) : synced);
        if (!unit->puppet)
            fc->emitter.setShellAlpha(blob[2] > 0 ? 1.0f : 0.0f);
    }
}

void NetworkManagerState::sendClaims()
{
    // Every packet carries the ring's recent history (redundancy, no reliable-channel stall).
    const std::lock_guard<std::mutex> lock(m_entityMutex);
    for (const auto& [netId, replicated] : m_entities)
    {
        NetworkComponent* comp = replicated.comp;
        if (comp->authority() != ENetAuthority::LocalOwner)
            continue;
        Entity* entity = replicated.entity;

        const PhysicsComponent* physics = getComponent<PhysicsComponent>(entity);
        const bool dynamicBody = physics && physics->bodyType == EPhysicsBodyType::Dynamic && physics->body.isValid();
        if (dynamicBody)
        {
            // Every tick while awake, one final rest-pose claim on the awake->asleep edge, then silence.
            if (physics->body.isAwake())
                comp->state->sleepDirty = true;
            else if (comp->state->sleepDirty)
                comp->state->sleepDirty = false;
            else
                continue;
        }

        ClaimRing& ring = m_claimRings[netId];
        const uint32 seq = ++comp->state->client.claimSeq;
        ClaimRecord& record = ring.records[seq % ClaimRedundancy];
        record.input = comp->state->input;
        if (dynamicBody)
        {
            // The raw stepped pose: the render pose trails the sim by up to a step.
            record.pos = physics->body.getPosition();
            record.rot = physics->body.getRotation();
            record.linVel = physics->body.getLinearVelocity();
            record.angVel = physics->body.getAngularVelocity();
        }
        else
        {
            record.pos = entity->pos;
            record.rot = entity->rot;
            record.linVel = glm::vec3(0.0f);
            record.angVel = glm::vec3(0.0f);
        }
        ring.newestSeq = seq;
        ring.validCount = glm::min(ring.validCount + 1, ClaimRedundancy);

        const uint32 count = glm::min(ring.validCount, uint32(glm::clamp(s_claimRedundancy, 1, int(ClaimRedundancy))));
        const float maxVel = glm::max(1.0f, s_maxVel);
        const float maxAngVel = glm::max(1.0f, s_maxAngVel);
        uint8 gameBlob[GameBlobBytes];
        const bool hasGame = packGameStateBlob(entity, gameBlob);
        uint8 buffer[1024];
        NetWriter writer(buffer);
        writer.write<uint8>(uint8(ENetMsg::Claim));
        writer.writeVarUInt(netId);
        writer.writeVarUInt(seq);
        writer.write<uint8>(uint8(count));
        writer.write<uint8>(uint8((s_quantize ? 1u : 0u) | (hasGame ? 2u : 0u)));
        if (s_quantize)
        {
            writer.write<float>(maxVel);
            writer.write<float>(maxAngVel);
        }
        for (uint32 i = 0; i < count; ++i)
        {
            const ClaimRecord& rec = ring.records[(seq - count + 1 + i) % ClaimRedundancy];
            writer.write<uint32>(rec.input.buttons);
            writer.write(rec.input.move);
            writer.write(rec.pos);
            if (s_quantize)
            {
                writer.write<uint32>(packQuat(rec.rot));
                for (int c = 0; c < 3; ++c) writer.writeQuantized<uint16>(rec.linVel[c], -maxVel, maxVel);
                for (int c = 0; c < 3; ++c) writer.writeQuantized<uint16>(rec.angVel[c], -maxAngVel, maxAngVel);
            }
            else
            {
                writer.write(rec.rot);
                writer.write(rec.linVel);
                writer.write(rec.angVel);
            }
        }
        writer.write(record.input.look);
        if (hasGame)
            for (size_t c = 0; c < GameBlobBytes; ++c)
                writer.write<uint8>(gameBlob[c]);
        assert(!writer.overflowed());
        m_host.send(m_serverPeer, writer.data(), ENetDelivery::Unreliable, ChannelClaim);
    }
}

void NetworkManagerState::handleClaimMessage(NetPeerId peer, NetReader& reader)
{
    const auto peerIt = m_peerClients.find(peer);
    if (peerIt == m_peerClients.end())
        return;
    const uint32 senderClientId = peerIt->second;

    const uint32 netId = uint32(reader.readVarUInt());
    const uint32 newestSeq = uint32(reader.readVarUInt());
    const uint32 count = reader.read<uint8>();
    const uint8 claimFlags = reader.read<uint8>();
    if (reader.overflowed() || netId == 0 || count == 0 || count > ClaimRedundancy || (claimFlags & ~3))
        return;
    const bool quantized = (claimFlags & 1) != 0;
    const bool hasGame = (claimFlags & 2) != 0;
    float maxVel = s_maxVel;
    float maxAngVel = s_maxAngVel;
    if (quantized)
    {
        maxVel = glm::clamp(reader.read<float>(), MinWireQuantizeRange, MaxWireQuantizeRange);
        maxAngVel = glm::clamp(reader.read<float>(), MinWireQuantizeRange, MaxWireQuantizeRange);
    }

    Entity* entity = nullptr;
    NetworkComponent* comp = nullptr;
    {
        const std::lock_guard<std::mutex> lock(m_entityMutex);
        if (const auto it = m_entities.find(netId); it != m_entities.end())
        {
            entity = it->second.entity;
            comp = it->second.comp;
        }
    }
    if (!comp || comp->ownerClientId != senderClientId)
        return;

    struct ParsedClaim
    {
        NetInputState input;
        glm::vec3 pos;
        glm::quat rot;
        glm::vec3 linVel;
        glm::vec3 angVel;
    };
    ParsedClaim claims[ClaimRedundancy];
    for (uint32 i = 0; i < count; ++i)
    {
        ParsedClaim& claim = claims[i];
        claim.input.buttons = reader.read<uint32>();
        claim.input.move = reader.read<glm::vec3>();
        claim.pos = reader.read<glm::vec3>();
        if (quantized)
        {
            claim.rot = unpackQuat(reader.read<uint32>());
            for (int c = 0; c < 3; ++c) claim.linVel[c] = reader.readQuantized<uint16>(-maxVel, maxVel);
            for (int c = 0; c < 3; ++c) claim.angVel[c] = reader.readQuantized<uint16>(-maxAngVel, maxAngVel);
        }
        else
        {
            claim.rot = reader.read<glm::quat>();
            claim.linVel = reader.read<glm::vec3>();
            claim.angVel = reader.read<glm::vec3>();
        }
    }
    const glm::vec3 look = reader.read<glm::vec3>();
    uint8 gameBlob[GameBlobBytes];
    if (hasGame)
        for (size_t c = 0; c < GameBlobBytes; ++c)
            gameBlob[c] = reader.read<uint8>();
    if (reader.overflowed() || !isFinite(look))
        return;
    // The owner's shield lands on the twin regardless of how the pose claims fare.
    if (hasGame)
        applyGameStateBlob(entity, gameBlob, /*applyShield*/ true, /*applyMaterials*/ false,
            /*applyTeam*/ false);
    for (uint32 i = 0; i < count; ++i)
    {
        // Hostile-input gate: NaN passes every comparison below, and a non-unit quat skews the body.
        ParsedClaim& claim = claims[i];
        if (!isFinite(claim.pos) || !isFinite(claim.linVel) || !isFinite(claim.angVel)
            || !isFinite(claim.input.move) || !sanitizeRotation(claim.rot))
            return;
        claim.input.look = look;
    }

    PhysicsComponent* physics = getComponent<PhysicsComponent>(entity);
    const bool dynamicBody = physics && physics->bodyType == EPhysicsBodyType::Dynamic && physics->body.isValid();

    for (uint32 i = 0; i < count; ++i)
    {
        const uint32 seq = newestSeq - count + 1 + i;
        const NetInputState& input = claims[i].input;
        const glm::vec3 pos = claims[i].pos;
        const glm::quat rot = claims[i].rot;
        const glm::vec3 linVel = claims[i].linVel;
        const glm::vec3 angVel = claims[i].angVel;
        if (seq <= comp->state->server.lastClaimSeq && comp->state->server.lastClaimSeq != 0)
            continue;

        // ---- Plausibility gate (Network/Validation tweaks) ----
        // Refill from the wall clock: seq numbers and packet rate are attacker-controlled.
        {
            NetEntityState::ServerState& sv = comp->state->server;
            const float refill = float(m_netTime - sv.claimBudgetTime) * s_maxClaimSpeed;
            sv.claimBudget = glm::min(sv.claimBudget + glm::max(0.0f, refill), s_maxClaimSpeed * 0.5f);
            sv.claimBudgetTime = m_netTime;
        }
        EClaimResult result = EClaimResult::Accepted;
        const glm::vec3 twinPos = dynamicBody ? physics->body.getPosition() : entity->pos;
        const bool recovering = m_serverTick < comp->state->server.forcedUntilTick;
        // Every path: an accepted claim hands its velocity to the solver verbatim.
        if (glm::length(linVel) > s_maxClaimVelocity || glm::length(angVel) > s_maxClaimAngVel)
            result = EClaimResult::RejectedVelocity;
        else if (recovering && glm::length(pos - twinPos) < s_claimReanchorRadius)
        {
            // Anti-deadlock: this bypasses validation, so it is reachable only while recovering.
        }
        else if (comp->state->server.lastAcceptedClaimSeq == 0)
        {
            // The first claim seeds the anchor, validated against the twin's current state.
            if (glm::length(pos - twinPos) > s_claimTeleportCap)
                result = EClaimResult::RejectedTeleport;
        }
        else
        {
            const glm::vec3 delta = pos - comp->state->server.lastAcceptedClaimPos;
            const float displacement = glm::length(delta);
            if (displacement > s_claimTeleportCap)
                result = EClaimResult::RejectedTeleport;
            else if (displacement > comp->state->server.claimBudget)
                result = EClaimResult::RejectedSpeed;
            else if (s_claimPathRaycast && displacement > 0.01f
                && Globals::physics.castRayClosest(comp->state->server.lastAcceptedClaimPos, delta, PhysicsLayers::All,
                    dynamicBody ? &physics->body : nullptr, true /*staticOnly*/).hit)
                // Static geometry only: dynamic bodies (including the twin) never veto a claim's path.
                result = EClaimResult::RejectedPath;
        }

        comp->state->server.lastClaimResult = result;
        if (result == EClaimResult::Accepted)
        {
            // Stop forcing corrections at once: a window left armed pulls the owner back to its RTT-old state.
            comp->state->server.forcedUntilTick = 0;
            comp->state->server.lastAcceptedClaimSeq = seq;
            comp->state->server.claimBudget = glm::max(0.0f,
                comp->state->server.claimBudget - glm::length(pos - comp->state->server.lastAcceptedClaimPos));
            comp->state->server.lastAcceptedClaimPos = pos;
            comp->state->input = input;
            comp->state->server.claimStreamPos = pos;
            comp->state->server.claimStreamRot = rot;
            comp->state->server.claimStreamLinVel = linVel;
            comp->state->server.claimStreamAngVel = angVel;
            comp->state->server.claimStreamSeq = seq;
            if (dynamicBody && comp->state->server.arbitratedUntilTick > m_serverTick)
            {
                // Arbitration: the solver owns the pose, and the claim becomes bounded velocity intent.
                Globals::physics.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::NudgeVelocity,
                    linVel, angVel, glm::vec3(s_maxClaimSpeed * 0.5f, s_maxAngVel * 0.5f, 0.0f));
            }
            else if (dynamicBody)
            {
                // Follow the claim through the solver. Never teleport-pin the twin: pinning collapses render interpolation.
                const glm::quat twinRot = physics->body.getRotation();
                glm::vec3 desiredLin = linVel + (pos - twinPos) * s_twinFollowGain;
                if (const float speed = glm::length(desiredLin); speed > s_maxClaimVelocity && speed > 1e-6f)
                    desiredLin *= s_maxClaimVelocity / speed;
                glm::quat rotError = rot * glm::inverse(twinRot);
                if (rotError.w < 0.0f)
                    rotError = -rotError;
                glm::vec3 desiredAng = angVel + glm::axis(rotError) * glm::angle(rotError) * s_twinFollowGain;
                if (const float rate = glm::length(desiredAng); rate > s_maxClaimAngVel && rate > 1e-6f)
                    desiredAng *= s_maxClaimAngVel / rate;
                Globals::physics.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::NudgeVelocity,
                    desiredLin, desiredAng, glm::vec3(s_maxClaimVelocity, s_maxClaimAngVel, 0.0f));

                // Hard resync only for divergence the follow cannot close. This teleports.
                if (glm::length(pos - twinPos) > s_twinResyncDistance)
                {
                    Globals::physics.teleportBody(physics->body, pos, rot);
                    Globals::physics.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::SetLinearVelocity, linVel);
                    Globals::physics.queueBodyCommand(physics->body, PhysicsWorld::EBodyCommand::SetAngularVelocity, angVel);
                    physics->snapPose(*entity, pos, rot);
                }
            }
            else
            {
                entity->pos = pos;
                entity->rot = rot;
            }
        }
        else
        {
            if (comp->state->server.violations < 0xffff)
                ++comp->state->server.violations;
            // Reassert authority: the owner's records carry Forced for a while.
            comp->state->server.forcedUntilTick = m_serverTick + uint32(glm::max(1, s_forcedTicks));
        }
    }
    comp->state->server.lastClaimSeq = glm::max(comp->state->server.lastClaimSeq, newestSeq);
}

void NetworkManagerState::transferOwnership(uint32 netId, NetworkComponent* comp, uint32 newOwnerClientId)
{
    comp->ownerClientId = newOwnerClientId;
    comp->state->transferredOwnership = newOwnerClientId != 0;
    comp->state->server.releaseTimer = 0.0f;
    if (newOwnerClientId != 0)
    {
        if (oc::find(m_transferredIds.begin(), m_transferredIds.end(), netId) == m_transferredIds.end())
            m_transferredIds.push_back(netId);
    }
    else
        untrackId(m_transferredIds, netId);
    // Reset the claim state: the new owner's low seq numbers would otherwise be dropped as duplicates.
    comp->state->server.lastClaimSeq = 0;
    comp->state->server.lastAcceptedClaimSeq = 0;
    comp->state->server.lastClaimResult = EClaimResult::None;
    comp->state->server.forcedUntilTick = 0;
    comp->state->server.claimStreamSeq = 0;
    comp->state->server.claimStreamSentSeq = 0;
    comp->state->server.claimBudget = 0.0f;
    comp->state->server.claimBudgetTime = m_netTime;

    uint8 buffer[16];
    NetWriter writer(buffer);
    writer.write<uint8>(uint8(ENetMsg::OwnerChange));
    writer.writeVarUInt(netId);
    writer.writeVarUInt(newOwnerClientId);
    for (const NetPeerId peer : m_readyPeers)
        m_host.send(peer, writer.data(), ENetDelivery::Reliable, ChannelSession);
}

void NetworkManager::setServerPrimary(Entity& entity, bool primary)
{
    if (m_role != ENetRole::Server)
        return;
    NetworkComponent* comp = getComponent<NetworkComponent>(&entity);
    if (comp && comp->netId != 0 && comp->state)
    {
        comp->state->server.serverPrimary = primary;
        if (primary)
            trackPrimary(comp->netId);
    }
}

void NetworkManagerState::trackPrimary(uint32 netId)
{
    if (netId != 0 && oc::find(m_primaryIds.begin(), m_primaryIds.end(), netId) == m_primaryIds.end())
        m_primaryIds.push_back(netId);
}

void NetworkManagerState::untrackId(oc::vector<uint32>& list, uint32 netId)
{
    if (const auto it = oc::find(list.begin(), list.end(), netId); it != list.end())
    {
        *it = list.back();
        list.pop_back();
    }
}

void NetworkManagerState::updateOwnershipTransfers(double deltaSec)
{
    if (!s_transferEnabled)
        return;
    if (m_host.getConnectedCount() == 0)
        return;
    // Never walk m_entities: the cost stays proportional to players plus held objects.
    const std::lock_guard<std::mutex> lock(m_entityMutex);

    m_transferSources.clear();
    for (const uint32 netId : m_primaryIds)
    {
        const auto it = m_entities.find(netId);
        if (it == m_entities.end())
            continue;
        const NetworkComponent* comp = it->second.comp;
        const bool clientPrimary = comp->ownerClientId != 0 && !comp->state->transferredOwnership;
        const bool serverPrimary = comp->ownerClientId == 0 && comp->state->server.serverPrimary;
        if (!clientPrimary && !serverPrimary)
            continue;
        const PhysicsComponent* physics = getComponent<PhysicsComponent>(it->second.entity);
        if (physics && physics->bodyType == EPhysicsBodyType::Dynamic && physics->body.isValid())
            m_transferSources.emplace_back(comp->ownerClientId, physics->body.getPosition());
    }
    if (m_transferSources.empty())
        return;

    const float transferRadiusSq = s_transferRadius * s_transferRadius;
    const float releaseRadiusSq = s_releaseRadius * s_releaseRadius;

    // Hand-over: awake server-owned bodies near a client primary become client-owned.
    for (const auto& [clientId, sourcePos] : m_transferSources)
    {
        if (clientId == 0)
            continue;
        m_transferQuery.clear();
        Globals::spatialIndex.querySphere(glm::dvec3(sourcePos), s_transferRadius, SpatialLayer_Entity, m_transferQuery);
        for (const uint64 user : m_transferQuery)
        {
            Entity* entity = reinterpret_cast<Entity*>(user);
            NetworkComponent* comp = getComponent<NetworkComponent>(entity);
            if (!comp || comp->netId == 0 || !comp->state || comp->ownerClientId != 0)
                continue;
            if (comp->state->server.serverPrimary)
                continue;
            if (comp->state->server.contestedUntilTick > m_serverTick)
                continue;
            const PhysicsComponent* physics = getComponent<PhysicsComponent>(entity);
            if (!physics || physics->bodyType != EPhysicsBodyType::Dynamic || !physics->body.isValid())
                continue;
            if (!physics->body.isAwake())
                continue;
            const glm::vec3 pos = physics->body.getPosition();
            if (glm::dot(sourcePos - pos, sourcePos - pos) < transferRadiusSq)
                transferOwnership(comp->netId, comp, clientId);
        }
    }

    // Transferred objects: the server's primary re-claims by proximity; otherwise they release with hysteresis.
    m_transferredScratch = m_transferredIds;
    for (const uint32 netId : m_transferredScratch)
    {
        const auto it = m_entities.find(netId);
        if (it == m_entities.end())
            continue;
        NetworkComponent* comp = it->second.comp;
        if (!comp->state->transferredOwnership)
            continue;
        const PhysicsComponent* physics = getComponent<PhysicsComponent>(it->second.entity);
        if (!physics || physics->bodyType != EPhysicsBodyType::Dynamic || !physics->body.isValid())
            continue;
        const glm::vec3 pos = physics->body.getPosition();
        bool reclaimed = false;
        for (const auto& [clientId, sourcePos] : m_transferSources)
            if (clientId == 0 && glm::dot(sourcePos - pos, sourcePos - pos) < transferRadiusSq)
            {
                transferOwnership(netId, comp, 0);
                reclaimed = true;
                break;
            }
        if (reclaimed)
            continue;
        float nearestSq = FLT_MAX;
        for (const auto& [clientId, sourcePos] : m_transferSources)
            if (clientId == comp->ownerClientId)
                nearestSq = glm::min(nearestSq, glm::dot(sourcePos - pos, sourcePos - pos));
        if (nearestSq < releaseRadiusSq)
            comp->state->server.releaseTimer = 0.0f;
        else if ((comp->state->server.releaseTimer += float(deltaSec)) > s_releaseDelaySec)
            transferOwnership(netId, comp, 0);
    }
}

void NetworkManager::stealOwnershipOnContact(Entity& object, uint32 byClientId)
{
    if (m_role != ENetRole::Server || byClientId == 0 || !s_transferEnabled)
        return;
    NetworkComponent* comp = getComponent<NetworkComponent>(&object);
    if (!comp || comp->netId == 0)
        return;
    const auto ticksFromSec = [](float sec) { return uint32(glm::max(1.0f, sec * glm::clamp(s_snapshotHz, 1.0f, 240.0f))); };

    // Player vs player: never stolen. Both primaries enter server arbitration for the window.
    if (comp->ownerClientId != 0 && !comp->state->transferredOwnership)
    {
        if (comp->ownerClientId == byClientId)
            return;
        const uint32 until = m_serverTick + ticksFromSec(s_arbitrateSec);
        comp->state->server.arbitratedUntilTick = until;
        const std::lock_guard<std::mutex> lock(m_entityMutex);
        for (const uint32 netId : m_primaryIds)
            if (const auto it = m_entities.find(netId); it != m_entities.end()
                && it->second.comp->ownerClientId == byClientId && !it->second.comp->state->transferredOwnership)
                it->second.comp->state->server.arbitratedUntilTick = until;
        return;
    }

    // Object: track the last two distinct clients to touch it.
    if (comp->state->server.contestClients[0] != byClientId)
    {
        comp->state->server.contestClients[1] = comp->state->server.contestClients[0];
        comp->state->server.contestTimes[1] = comp->state->server.contestTimes[0];
        comp->state->server.contestClients[0] = byClientId;
    }
    comp->state->server.contestTimes[0] = m_netTime;

    // Two fresh distinct clients make it contested: server-owned while the contest lasts.
    if (comp->state->server.contestClients[1] != 0 && comp->state->server.contestClients[1] != comp->state->server.contestClients[0]
        && m_netTime - comp->state->server.contestTimes[1] < double(s_contestSec))
    {
        comp->state->server.contestedUntilTick = m_serverTick + ticksFromSec(s_contestSec);
        if (comp->ownerClientId != 0)
            transferOwnership(comp->netId, comp, 0);
        return;
    }
    if (comp->state->server.contestedUntilTick > m_serverTick)
        return;
    if (comp->ownerClientId == byClientId)
        return;
    transferOwnership(comp->netId, comp, byClientId);
}

void NetworkManagerState::handleOwnerChangeMessage(NetReader& reader)
{
    const uint32 netId = uint32(reader.readVarUInt());
    const uint32 newOwnerClientId = uint32(reader.readVarUInt());
    if (reader.overflowed() || netId == 0)
        return;
    // A new episode needs a fresh redundancy ring, or the old positions would replay.
    m_claimRings.erase(netId);
    const std::lock_guard<std::mutex> lock(m_entityMutex);
    if (const auto it = m_entities.find(netId); it != m_entities.end())
    {
        NetworkComponent* comp = it->second.comp;
        comp->ownerClientId = newOwnerClientId;
        // Client side, transferred means owned but not one of our primaries.
        comp->state->transferredOwnership = newOwnerClientId != 0 && newOwnerClientId == m_localClientId;
        if (newOwnerClientId == m_localClientId)
        {
            // Drop the interpolation history recorded while another client owned it.
            comp->state->client.remoteBuffer = nullptr;
            m_remoteBuffers.erase(netId);
        }
    }
}

size_t NetworkManagerState::encodeSpawnRecord(const DynamicSpawn& record, oc::span<uint8> out,
    oc::vector<oc::pair<uint32, uint32>>& transferred)
{
    // Refresh the transform from the live root, so a late joiner spawns where the entity IS.
    glm::vec3 pos = record.spawnPos;
    glm::quat rot = record.spawnRot;
    float scale = record.spawnScale;
    glm::vec3 linVel(0.0f), angVel(0.0f);
    {
        const std::lock_guard<std::mutex> lock(m_entityMutex);
        if (const auto it = m_entities.find(record.baseId); it != m_entities.end())
        {
            Entity* root = it->second.entity;
            while (root->parent)
                root = root->parent;
            pos = root->pos;
            rot = root->rot;
            scale = root->scale;
            if (const PhysicsComponent* pc = getComponent<PhysicsComponent>(root);
                pc && pc->bodyType == EPhysicsBodyType::Dynamic && pc->body.isValid())
            {
                linVel = pc->body.getLinearVelocity();
                angVel = pc->body.getAngularVelocity();
            }
        }
        // Ids are contiguous from the base: diverged ownership needs an OwnerChange behind the spawn.
        for (uint32 netId = record.baseId; netId < record.baseId + record.componentCount; ++netId)
            if (const auto it = m_entities.find(netId); it != m_entities.end() && it->second.comp->state->transferredOwnership)
                transferred.emplace_back(netId, it->second.comp->ownerClientId);
    }
    NetWriter writer(out);
    writer.writeVarUInt(record.baseId);
    writer.writeVarUInt(record.componentCount);
    writer.writeVarUInt(record.ownerClientId);
    writer.writeString(record.path);
    writer.write(pos);
    writer.write(rot);
    writer.write<float>(scale);
    writer.write(linVel);
    writer.write(angVel);
    if (writer.overflowed())
    {
        Log::warning("Network: spawn path too long, not replicated: " + record.path);
        return 0;
    }
    return writer.size();
}

void NetworkManagerState::drainSpawnStreams()
{
    // One message = one reliable slot, packed to the single-packet size.
    const NetHostConfig& config = m_host.config();
    const size_t messageCap = size_t(netMaxSinglePacketMessage(config.maxPacketSize, config.encrypt));
    const uint32 queueTarget = uint32(glm::max(s_spawnQueueTarget, 1));
    uint8 buffer[1400];
    uint8 recordBuffer[512];
    for (const NetPeerId peer : m_readyPeers)
    {
        const auto streamIt = m_peerStreams.find(peer);
        if (streamIt == m_peerStreams.end())
            continue;
        PeerStream& stream = streamIt->second;
        int budget = glm::max(s_spawnRecordsPerFrame, 1);
        const auto queueOpen = [&] { return m_host.getQueuedReliable(peer, ChannelSession) < queueTarget; };

        // Despawns first: a spawn never follows its own despawn.
        while (!stream.owedDespawns.empty() && budget > 0 && queueOpen())
        {
            NetWriter writer(oc::span<uint8>(buffer, messageCap));
            writer.write<uint8>(uint8(ENetMsg::Despawn));
            const size_t countOffset = writer.size();
            writer.write<uint16>(0);
            uint16 count = 0;
            while (!stream.owedDespawns.empty() && budget > 0 && count < 0xffff && writer.size() + 5 <= writer.capacity())
            {
                writer.writeVarUInt(stream.owedDespawns.front());
                stream.owedDespawns.pop_front();
                ++count;
                --budget;
            }
            writer.writeAt(countOffset, count);
            assert(!writer.overflowed());
            m_host.send(peer, writer.data(), ENetDelivery::Reliable, ChannelSession);
        }

        while (!stream.owedSpawns.empty() && budget > 0 && queueOpen())
        {
            NetWriter writer(oc::span<uint8>(buffer, messageCap));
            writer.write<uint8>(uint8(ENetMsg::Spawn));
            const size_t countOffset = writer.size();
            writer.write<uint16>(0);
            uint16 count = 0;
            oc::vector<oc::pair<uint32, uint32>>& transferred = m_spawnTransferScratch;
            transferred.clear();
            while (!stream.owedSpawns.empty() && budget > 0 && count < 0xffff)
            {
                const uint32 baseId = stream.owedSpawns.front();
                const auto recordIt = m_dynamicSpawns.find(baseId);
                if (recordIt == m_dynamicSpawns.end())
                {
                    stream.owedSpawns.pop_front();
                    continue;
                }
                const size_t transferredBefore = transferred.size();
                const size_t size = encodeSpawnRecord(recordIt->second, recordBuffer, transferred);
                if (size == 0)
                {
                    transferred.resize(transferredBefore);
                    stream.owedSpawns.pop_front();
                    continue;
                }
                if (writer.size() + size > writer.capacity())
                {
                    transferred.resize(transferredBefore);
                    break;
                }
                writer.writeBytes(oc::span<const uint8>(recordBuffer, size));
                stream.owedSpawns.pop_front();
                ++count;
                --budget;
            }
            if (count == 0)
                break;
            writer.writeAt(countOffset, count);
            assert(!writer.overflowed());
            m_host.send(peer, writer.data(), ENetDelivery::Reliable, ChannelSession);
            for (const auto& [netId, ownerClientId] : transferred)
            {
                uint8 ownerBuffer[16];
                NetWriter ownerWriter(ownerBuffer);
                ownerWriter.write<uint8>(uint8(ENetMsg::OwnerChange));
                ownerWriter.writeVarUInt(netId);
                ownerWriter.writeVarUInt(ownerClientId);
                m_host.send(peer, ownerWriter.data(), ENetDelivery::Reliable, ChannelSession);
            }
        }
    }
}

void NetworkManagerState::handleEventMessage(NetPeerId peer, oc::span<const uint8> bytes)
{
    // A peer that never completed Hello/Welcome is not a player and may not fire events.
    if (m_role == ENetRole::Server)
    {
        if (!oc::contains(m_peerClients, peer))
            return;
    }
    else if (peer != m_serverPeer)
        return;
    else if (m_localClientId == 0)
    {
        // Events share no ordering with the Welcome. The transport already acked them, so park them until it lands.
        if (m_preWelcomeEvents.size() < 256)
            m_preWelcomeEvents.emplace_back(bytes.begin(), bytes.end());
        return;
    }

    NetReader reader(bytes.subspan(1));
    // Identity: the server takes it from the connection. Clients read the copy only the server writes.
    const uint32 senderClientId = m_role == ENetRole::Server ? m_peerClients[peer]
                                                             : uint32(reader.readVarUInt());
    const uint32 senderNetId = uint32(reader.readVarUInt());
    const oc::string_view name = reader.readString();
    const size_t dataSize = size_t(reader.readVarUInt());
    if (reader.overflowed() || name.empty() || name.size() > MaxEventNameLength || dataSize > MaxEventDataBytes)
        return;
    const oc::span<const uint8> data = reader.readBytes(dataSize);
    if (reader.overflowed())
        return;

    // Server authorization: a refused event is not relayed.
    if (m_role == ENetRole::Server && m_eventFilter
        && !m_eventFilter(senderClientId, name, data, findOwnedEntity(senderNetId, senderClientId)))
    {
        Log::warning("Network: event '" + oc::string(name) + "' from client "
            + oc::to_string(senderClientId) + " refused by the event filter");
        return;
    }

    fireEventAttributed(name, senderClientId, data);
    if (m_role == ENetRole::Server) // Re-serialized, not forwarded raw.
        for (const NetPeerId other : m_readyPeers)
            if (other != peer)
                sendEventTo(other, name, senderClientId, senderNetId, data);
}

// The netId comes off the wire: resolve it only with the ownership check.
Entity* NetworkManagerState::findOwnedEntity(uint32 netId, uint32 clientId) const
{
    if (netId == 0 || clientId == 0)
        return nullptr;
    const std::lock_guard<std::mutex> lock(m_entityMutex);
    const auto it = m_entities.find(netId);
    if (it == m_entities.end() || it->second.comp->ownerClientId != clientId)
        return nullptr;
    return it->second.entity;
}

// The sender stays readable for the duration of the synchronous dispatch.
void NetworkManagerState::fireEventAttributed(oc::string_view name, uint32 senderClientId, oc::span<const uint8> data)
{
    if (name == TweakSyncEventName)
    {
        // Applied on clients only. applySyncedBlob ignores keys not flagged Synced.
        if (m_role == ENetRole::Client)
            TweakRegistry::get().applySyncedBlob(data);
        return;
    }
    const uint32 previousSender = m_currentEventSender;
    const oc::span<const uint8> previousData = m_currentEventData;
    m_currentEventSender = senderClientId;
    m_currentEventData = data;
    Globals::scriptEvents.fireEvent(oc::string(name));
    if (m_onGameEvent)
        m_onGameEvent(name);
    m_currentEventSender = previousSender;
    m_currentEventData = previousData;
}

void NetworkManagerState::handleSnapshot(NetReader& reader)
{
    const uint32 tick = uint32(reader.readVarUInt());
    const uint8 flags = reader.read<uint8>();
    if (flags & ~SnapshotFlag_Quantized)
    {
        if (!m_warnedUnknownRecFlags)
        {
            m_warnedUnknownRecFlags = true;
            Log::warning("Network: snapshot with unknown flags " + oc::to_string(flags) + ", dropping (newer server?)");
        }
        return;
    }
    const bool quantized = (flags & SnapshotFlag_Quantized) != 0;
    float maxVel = s_maxVel;
    float maxAngVel = s_maxAngVel;
    if (quantized)
    {
        maxVel = glm::clamp(reader.read<float>(), MinWireQuantizeRange, MaxWireQuantizeRange);
        maxAngVel = glm::clamp(reader.read<float>(), MinWireQuantizeRange, MaxWireQuantizeRange);
    }
    const uint32 count = reader.read<uint16>();

    const std::lock_guard<std::mutex> lock(m_entityMutex);
    for (uint32 i = 0; i < count; ++i)
    {
        const uint32 netId = uint32(reader.readVarUInt());
        const uint8 recFlags = reader.read<uint8>();
        if (recFlags & ~(NetRecFlag_Physics | NetRecFlag_Asleep | NetRecFlag_Forced | NetRecFlag_Arbitrated | NetRecFlag_ServerPlayer | NetRecFlag_Game))
        {
            if (!m_warnedUnknownRecFlags)
            {
                m_warnedUnknownRecFlags = true;
                Log::warning("Network: snapshot record with unknown flags " + oc::to_string(recFlags) + ", dropping message (newer server?)");
            }
            return;
        }
        const glm::vec3 pos = reader.read<glm::vec3>();
        const glm::quat rot = quantized ? unpackQuat(reader.read<uint32>()) : reader.read<glm::quat>();
        glm::vec3 linVel(0.0f);
        glm::vec3 angVel(0.0f);
        if (recFlags & NetRecFlag_Physics)
        {
            if (quantized)
            {
                for (int c = 0; c < 3; ++c) linVel[c] = reader.readQuantized<uint16>(-maxVel, maxVel);
                for (int c = 0; c < 3; ++c) angVel[c] = reader.readQuantized<uint16>(-maxAngVel, maxAngVel);
            }
            else
            {
                linVel = reader.read<glm::vec3>();
                angVel = reader.read<glm::vec3>();
            }
        }
        uint8 gameBlob[GameBlobBytes] = {};
        if (recFlags & NetRecFlag_Game) // Parsed even when the entity lookup below misses: the framing must stay aligned.
        {
            for (size_t c = 0; c < GameBlobBytes; ++c)
                gameBlob[c] = reader.read<uint8>();
        }
        if (reader.overflowed())
            return;
        glm::quat sanitizedRot = rot;
        if (!isFinite(pos) || !isFinite(linVel) || !isFinite(angVel) || !sanitizeRotation(sanitizedRot))
            return; // Non-finite state must never reach a body or a transform.

        const auto it = m_entities.find(netId);
        if (it == m_entities.end())
            continue;
        NetworkComponent* comp = it->second.comp;
        if (comp->state->client.hasTarget && tick <= comp->state->client.serverTick)
            continue;
        // Remote-owned and server-player records feed the interpolation ring.
        if ((recFlags & NetRecFlag_Physics)
            && ((recFlags & NetRecFlag_ServerPlayer)
                || (comp->ownerClientId != 0 && comp->ownerClientId != m_localClientId)))
        {
            oc::unique_ptr<NetSnapshotRing>& ring = m_remoteBuffers[netId];
            if (!ring)
                ring = oc::make_unique<NetSnapshotRing>();
            ring->records[tick % NetSnapshotRing::Capacity] = { tick, pos, sanitizedRot, linVel, angVel };
            ring->newestTick = glm::max(ring->newestTick, tick);
            ring->count = glm::min(ring->count + 1, NetSnapshotRing::Capacity);
            comp->state->client.remoteBuffer = ring.get();
        }
        comp->state->client.targetPos = pos;
        comp->state->client.targetRot = sanitizedRot;
        comp->state->client.targetLinVel = linVel;
        comp->state->client.targetAngVel = angVel;
        comp->state->client.targetFlags = recFlags;
        comp->state->client.serverTick = tick;
        comp->state->client.timeSinceSnapshot = 0.0f;
        comp->state->client.hasTarget = true;
        // The owner keeps its own shield; materials and team are server-authoritative.
        if (recFlags & NetRecFlag_Game)
            applyGameStateBlob(it->second.entity, gameBlob,
                /*applyShield*/ comp->ownerClientId != m_localClientId || comp->ownerClientId == 0,
                /*applyMaterials*/ true, /*applyTeam*/ true);

        // Unselected by the sim LOD, the entity pass never visits this entity, so the pose is applied here (roots only).
        Entity* entity = it->second.entity;
        if (comp->ownerClientId != m_localClientId && !entity->parent && !Globals::world.simLodSelected(*entity))
        {
            if (PhysicsComponent* pc = getComponent<PhysicsComponent>(entity);
                pc && pc->bodyType == EPhysicsBodyType::Dynamic && pc->body.isValid())
            {
                Globals::physics.teleportBody(pc->body, pos, sanitizedRot);
                Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::SetLinearVelocity, glm::vec3(0.0f));
                Globals::physics.queueBodyCommand(pc->body, PhysicsWorld::EBodyCommand::SetAngularVelocity, glm::vec3(0.0f));
                pc->snapPose(*entity, pos, sanitizedRot);
            }
            entity->pos = pos;
            entity->rot = sanitizedRot;
            entity->placeSpatialEntry();
            comp->state->client.lastAppliedTick = tick;
        }
    }
}

void NetworkManager::send(double deltaSec)
{
    if (m_role == ENetRole::None)
        return;
    ProfileScope scope("NetworkManager::send", EProfileCategory::Network);

    // Synced tweaks: any change re-broadcasts the full set.
    if (m_role == ENetRole::Server && TweakRegistry::get().syncGeneration() != m_sentTweakGeneration)
    {
        m_sentTweakGeneration = TweakRegistry::get().syncGeneration();
        oc::vector<oc::vector<uint8>> chunks;
        TweakRegistry::get().packSynced(chunks);
        for (const oc::vector<uint8>& chunk : chunks)
            fireNetworkEvent(TweakSyncEventName, chunk);
    }

    // Worker-thread script thunks queue events here; only the main thread touches NetHost.
    oc::vector<PendingEvent> pendingEvents;
    {
        const std::lock_guard<std::mutex> lock(m_eventMutex);
        pendingEvents.swap(m_pendingOutgoingEvents);
    }
    for (const PendingEvent& event : pendingEvents)
    {
        if (m_role == ENetRole::Server)
        {
            for (const NetPeerId peer : m_readyPeers)
                sendEventTo(peer, event.name, 0, event.senderNetId, event.data);
        }
        else if (m_serverPeer != InvalidNetPeerId && m_host.isConnected(m_serverPeer))
            sendEventTo(m_serverPeer, event.name, 0, event.senderNetId, event.data);
    }

    if (m_role == ENetRole::Server)
    {
        updateOwnershipTransfers(deltaSec);

        // Runtime spawns and despawns are owed to every ready client and drained under flow control.
        for (const NetPeerId peer : m_readyPeers)
        {
            const auto streamIt = m_peerStreams.find(peer);
            if (streamIt == m_peerStreams.end())
                continue;
            PeerStream& stream = streamIt->second;
            for (const uint32 baseId : m_pendingSpawnAnnounce)
                stream.owedSpawns.push_back(baseId);
            for (const uint32 baseId : m_pendingDespawn)
                stream.owedDespawns.push_back(baseId);
        }
        m_pendingSpawnAnnounce.clear();
        m_pendingDespawn.clear();
        drainSpawnStreams();
        // Raw entity-pointer keys: purge before the allocator can recycle an address.
        m_dynamicRootIds.clear();

        const double interval = 1.0 / double(glm::clamp(s_snapshotHz, 1.0f, 240.0f));
        m_snapshotAccum = glm::min(m_snapshotAccum + deltaSec, interval * 4.0);
        while (m_snapshotAccum >= interval)
        {
            m_snapshotAccum -= interval;
            ++m_serverTick;
            if (m_host.getConnectedCount() > 0)
                sendSnapshotTick();
        }
    }
    else if (m_serverPeer != InvalidNetPeerId && m_host.isConnected(m_serverPeer) && m_localClientId != 0)
    {
        // Claims are phase-locked to physics steps and thinned in steps, never wall clock.
        const uint32 stepCount = Globals::physics.getStepCount();
        const int stepHz = glm::max(1, Globals::physics.getStepHz());
        const uint32 stepsPerClaim = uint32(glm::max(1.0f,
            glm::round(float(stepHz) / glm::clamp(s_maxUpdateHz, 1.0f, 240.0f))));
        if (stepCount - m_lastClaimStep >= stepsPerClaim)
        {
            m_lastClaimStep = stepCount;
            sendClaims();
        }
    }
    m_host.update(0.0);
}

// Once per tick, m_entityMutex held: samples each record as it would go on the wire.
void NetworkManagerState::observeSnapshotTick()
{
    const float posEpsilonSq = s_sendPosEpsilon * s_sendPosEpsilon;
    m_tickEntities.clear();
    m_tickEntities.reserve(m_entities.size());
    m_playerFocus.clear();
    for (const auto& [netId, replicated] : m_entities)
    {
        Entity* entity = replicated.entity;
        NetworkComponent* comp = replicated.comp;
        NetEntityState::ServerState& server = comp->state->server;
        m_tickEntities.push_back({ netId, entity, comp });

        const PhysicsComponent* physics = getComponent<PhysicsComponent>(entity);
        const bool physicsBody = physics && physics->bodyType == EPhysicsBodyType::Dynamic
            && physics->body.isValid() && !physics->suspended && physics->enabled;

        // The owner must accept corrections while its claims are being rejected.
        uint8 forcedFlag = (comp->ownerClientId != 0 && m_serverTick < comp->state->server.forcedUntilTick)
            ? NetRecFlag_Forced : uint8(0);
        if (comp->ownerClientId != 0 && m_serverTick < comp->state->server.arbitratedUntilTick)
            forcedFlag |= NetRecFlag_Arbitrated;

        // A blob change forces the record out even when the pose alone would be skipped.
        uint8 gameBlob[GameBlobBytes];
        const bool hasGame = packGameStateBlob(entity, gameBlob);
        const bool gameChanged = hasGame
            && std::memcmp(gameBlob, server.obsGameBlob, GameBlobBytes) != 0;

        glm::vec3 pos;
        glm::quat rot;
        uint8 recFlags = forcedFlag | (hasGame ? NetRecFlag_Game : uint8(0));
        glm::vec3 linVel(0.0f);
        glm::vec3 angVel(0.0f);
        bool changed = gameChanged;
        if (physicsBody)
        {
            // The body's world pose is authoritative. One final record marks the awake->asleep edge.
            const bool asleep = !physics->body.isAwake();
            if (!asleep)
            {
                comp->state->sleepDirty = true;
                changed = true;
            }
            else if (comp->state->sleepDirty)
            {
                comp->state->sleepDirty = false;
                changed = true;
            }
            recFlags |= NetRecFlag_Physics | (asleep ? NetRecFlag_Asleep : 0)
                | (server.serverPrimary ? NetRecFlag_ServerPlayer : uint8(0));
            pos = physics->body.getPosition();
            rot = physics->body.getRotation();
            linVel = physics->body.getLinearVelocity();
            angVel = physics->body.getAngularVelocity();
            if (server.serverPrimary || (comp->ownerClientId != 0 && !comp->state->transferredOwnership))
                m_playerFocus.emplace_back(comp->ownerClientId, pos);
            // Claim passthrough: re-emit the owner's accepted claim, extrapolated by its velocity between claims.
            // Forced, arbitrated and asleep bodies keep the twin.
            if (comp->ownerClientId != 0 && comp->state->server.claimStreamSeq != 0 && !asleep && forcedFlag == 0)
            {
                // The cap covers the steady-state gap plus a lost packet.
                const uint8 extrapCap = uint8(glm::clamp(s_snapshotHz / glm::max(1.0f, s_maxUpdateHz), 1.0f, 8.0f)) + 3;
                if (comp->state->server.claimStreamSentSeq != comp->state->server.claimStreamSeq)
                {
                    comp->state->server.claimStreamSentSeq = comp->state->server.claimStreamSeq;
                    comp->state->server.claimStreamExtrapTicks = 0;
                }
                else if (comp->state->server.claimStreamExtrapTicks < extrapCap)
                {
                    ++comp->state->server.claimStreamExtrapTicks;
                    const float dt = 1.0f / glm::clamp(s_snapshotHz, 1.0f, 240.0f);
                    comp->state->server.claimStreamPos += comp->state->server.claimStreamLinVel * dt;
                    const float angSpeed = glm::length(comp->state->server.claimStreamAngVel);
                    if (angSpeed > 1e-4f)
                        comp->state->server.claimStreamRot = glm::normalize(
                            glm::angleAxis(angSpeed * dt, comp->state->server.claimStreamAngVel / angSpeed) * comp->state->server.claimStreamRot);
                }
                else
                    comp->state->server.claimStreamSeq = 0;
                if (comp->state->server.claimStreamSeq != 0)
                {
                    pos = comp->state->server.claimStreamPos;
                    rot = comp->state->server.claimStreamRot;
                    linVel = comp->state->server.claimStreamLinVel;
                    angVel = comp->state->server.claimStreamAngVel;
                    if (s_ownerPredictTicks > 0.0f)
                    {
                        const float lead = s_ownerPredictTicks / glm::clamp(s_snapshotHz, 1.0f, 240.0f);
                        pos += linVel * lead;
                        const float angSpeed = glm::length(angVel);
                        if (angSpeed > 1e-4f)
                            rot = glm::normalize(glm::angleAxis(angSpeed * lead, angVel / angSpeed) * rot);
                    }
                }
            }
        }
        else
        {
            pos = entity->pos;
            rot = entity->rot;
            const glm::vec3 posDelta = pos - server.obsPos;
            if (glm::dot(posDelta, posDelta) > posEpsilonSq || quatAngleDeg(rot, server.obsRot) > s_sendRotEpsilonDeg)
                changed = true;
        }
        if (recFlags != server.obsFlags)
            changed = true;
        if (!changed)
            continue;
        server.obsPos = pos;
        server.obsRot = rot;
        server.obsLinVel = linVel;
        server.obsAngVel = angVel;
        server.obsFlags = recFlags;
        if (hasGame)
            std::memcpy(server.obsGameBlob, gameBlob, GameBlobBytes);
        server.changedTick = m_serverTick;
    }
}

void NetworkManagerState::sendSnapshotTick()
{
    const std::lock_guard<std::mutex> lock(m_entityMutex);
    if (m_entities.empty() || m_readyPeers.empty())
        return;
    observeSnapshotTick();
    for (const NetPeerId peer : m_readyPeers)
        if (const auto it = m_peerStreams.find(peer); it != m_peerStreams.end())
            sendSnapshotTo(peer, it->second);
}

// One peer's records for this tick (m_entityMutex held). Entities are tiered by distance to that peer's players.
void NetworkManagerState::sendSnapshotTo(NetPeerId peer, PeerStream& stream)
{
    uint8 buffer[1400];
    const size_t capacity = size_t(glm::clamp(s_snapshotMaxBytes, 128, 1400));
    NetWriter writer(oc::span<uint8>(buffer, capacity));
    size_t countOffset = 0;
    uint16 count = 0;

    const float maxVel = glm::max(1.0f, s_maxVel);
    const float maxAngVel = glm::max(1.0f, s_maxAngVel);
    const auto beginMessage = [&]
    {
        writer.reset();
        writer.write<uint8>(uint8(ENetMsg::Snapshot));
        writer.writeVarUInt(m_serverTick);
        writer.write<uint8>(s_quantize ? SnapshotFlag_Quantized : 0);
        if (s_quantize)
        {
            writer.write<float>(maxVel);
            writer.write<float>(maxAngVel);
        }
        countOffset = writer.size();
        writer.write<uint16>(0);
        count = 0;
    };
    const auto flushMessage = [&]
    {
        if (count == 0)
            return;
        writer.writeAt(countOffset, count);
        assert(!writer.overflowed());
        m_host.send(peer, writer.data(), ENetDelivery::Unreliable, ChannelSnapshot);
    };
    beginMessage();

    m_peerFocus.clear();
    for (const auto& [clientId, pos] : m_playerFocus)
        if (clientId == stream.clientId)
            m_peerFocus.push_back(pos);
    const size_t total = m_tickEntities.size();
    m_tierScratch.resize(total);
    const float nearSq = s_nearRadius * s_nearRadius;
    const float midSq = glm::max(s_midRadius, s_nearRadius) * glm::max(s_midRadius, s_nearRadius);
    for (size_t i = 0; i < total; ++i)
    {
        uint8 tier = 2;
        if (!m_peerFocus.empty())
        {
            const Entity* root = m_tickEntities[i].entity;
            while (root->parent)
                root = root->parent;
            float nearestSq = FLT_MAX;
            for (const glm::vec3& focus : m_peerFocus)
            {
                const glm::vec3 d = root->pos - focus;
                nearestSq = glm::min(nearestSq, glm::dot(d, d));
            }
            tier = nearestSq < nearSq ? 0 : nearestSq < midSq ? 1 : 2;
        }
        m_tierScratch[i] = tier;
    }

    const uint32 tierEvery[3] = { 1, uint32(glm::max(1, s_midEveryTicks)), uint32(glm::max(1, s_farEveryTicks)) };
    const uint32 nearKeyframe = uint32(glm::max(1, s_keyframeEveryTicks));
    const uint32 tierKeyframe[3] = { nearKeyframe, nearKeyframe, uint32(glm::max(1, s_farKeyframeEveryTicks)) };
    const uint32 asleepKeyframe = uint32(glm::max(1, s_asleepKeyframeEveryTicks));

    const auto writeRecord = [&](const TickEntity& te)
    {
        const NetEntityState::ServerState& server = te.comp->state->server;
        constexpr size_t MaxRecordBytes = 5 + 1 + 12 + 16 + 24 + GameBlobBytes;
        if (writer.size() + MaxRecordBytes > writer.capacity())
        {
            flushMessage();
            beginMessage();
        }
        writer.writeVarUInt(te.netId);
        writer.write<uint8>(server.obsFlags);
        writer.write(server.obsPos);
        if (s_quantize)
            writer.write<uint32>(packQuat(server.obsRot));
        else
            writer.write(server.obsRot);
        if (server.obsFlags & NetRecFlag_Physics)
        {
            if (s_quantize)
            {
                for (int c = 0; c < 3; ++c) writer.writeQuantized<uint16>(server.obsLinVel[c], -maxVel, maxVel);
                for (int c = 0; c < 3; ++c) writer.writeQuantized<uint16>(server.obsAngVel[c], -maxAngVel, maxAngVel);
            }
            else
            {
                writer.write(server.obsLinVel);
                writer.write(server.obsAngVel);
            }
        }
        if (server.obsFlags & NetRecFlag_Game)
            for (size_t c = 0; c < GameBlobBytes; ++c)
                writer.write<uint8>(server.obsGameBlob[c]);
        ++count;
    };

    int budget = glm::max(1, s_maxEntitiesPerTick);
    const auto walk = [&](uint32 tier, int tierBudget)
    {
        if (tierBudget <= 0 || total == 0)
            return;
        uint32& cursor = stream.tierCursor[tier];
        if (cursor >= total)
            cursor = 0;
        uint32 idx = cursor;
        int sent = 0;
        for (size_t visited = 0; visited < total && sent < tierBudget; ++visited)
        {
            const uint32 i = idx;
            idx = (idx + 1 >= total) ? 0 : idx + 1;
            if (m_tierScratch[i] != tier)
                continue;
            const TickEntity& te = m_tickEntities[i];
            NetEntityState::ServerState& server = te.comp->state->server;
            const bool asleep = (server.obsFlags & NetRecFlag_Asleep) != 0;
            const uint32 keyframeTicks = asleep ? glm::max(tierKeyframe[tier], asleepKeyframe) : tierKeyframe[tier];
            const bool keyframe = (m_serverTick % keyframeTicks) == (te.netId % keyframeTicks);
            const uint32 every = tierEvery[tier];
            const bool onCadence = every <= 1 || (m_serverTick % every) == (te.netId % every);
            const bool changedSince = server.changedTick > server.sentTick[stream.slot];
            if (!keyframe && !(changedSince && onCadence))
                continue;
            writeRecord(te);
            server.sentTick[stream.slot] = m_serverTick;
            ++sent;
        }
        cursor = idx;
        budget -= sent;
    };
    walk(0, budget);
    walk(1, budget);
    walk(2, glm::min(budget, glm::max(0, s_farMaxPerTick)));
    flushMessage();
}

void NetworkManager::fireNetworkEvent(oc::string_view name, oc::span<const uint8> data, Entity* sender)
{
    // Refuse here what the receiver would refuse, so an event is never dropped on arrival.
    if (name.empty() || name.size() > MaxEventNameLength || data.size() > MaxEventDataBytes)
    {
        if (!name.empty())
            Log::warning("Network: event '" + oc::string(name.substr(0, MaxEventNameLength))
                + "' exceeds the name (" + oc::to_string(MaxEventNameLength) + "B) or payload ("
                + oc::to_string(MaxEventDataBytes) + "B) cap, dropped");
        return;
    }
    fireEventAttributed(name, m_localClientId, data);
    if (m_role == ENetRole::None)
        return;
    uint32 senderNetId = 0;
    if (sender)
        if (const NetworkComponent* comp = getComponent<NetworkComponent>(sender))
            senderNetId = comp->netId;
    // Queued: this can run on a worker-thread script thunk. send() drains the queue on the main thread.
    const std::lock_guard<std::mutex> lock(m_eventMutex);
    m_pendingOutgoingEvents.push_back({ oc::string(name), { data.begin(), data.end() }, senderNetId });
}

// The client id goes server-to-client only. The net id travels both ways and is checked for ownership.
void NetworkManagerState::sendEventTo(NetPeerId peer, oc::string_view name, uint32 senderClientId,
    uint32 senderNetId, oc::span<const uint8> data)
{
    uint8 buffer[MaxEventMessageBytes];
    NetWriter writer(buffer);
    writer.write<uint8>(uint8(ENetMsg::Event));
    if (m_role == ENetRole::Server)
        writer.writeVarUInt(senderClientId);
    writer.writeVarUInt(senderNetId);
    writer.writeString(name);
    writer.writeVarUInt(data.size());
    writer.writeBytes(data);
    if (writer.overflowed())
    {
        Log::warning("Network: event name too long, not sent: " + oc::string(name.substr(0, 64)));
        return;
    }
    m_host.send(peer, writer.data(), ENetDelivery::Reliable, ChannelEvent);
}

uint32 NetworkManagerState::registerEntity(Entity& entity, NetworkComponent* comp)
{
    // Local-inert before the lock: single player and client-local content take no id.
    if (m_role == ENetRole::None || (m_role == ENetRole::Client && m_incomingSpawnCount == 0))
        return 0;
    const std::lock_guard registerLock(m_registerMutex);
    uint32 netId = 0;
    if (m_role == ENetRole::Client && m_incomingSpawnCount != 0)
    {
        if (m_incomingSpawnCursor < m_incomingSpawnCount)
            netId = m_incomingSpawnBase + m_incomingSpawnCursor;
        ++m_incomingSpawnCursor;
        if (netId == 0)
            return 0;
        comp->ownerClientId = m_incomingSpawnOwner;
    }
    else if (m_role == ENetRole::Server)
    {
        // The server is the sole id authority. Ids stay contiguous from the base within a tree.
        const Entity* root = &entity;
        while (root->parent)
            root = root->parent;
        netId = m_nextNetId++;
        if (const auto rootIt = m_dynamicRootIds.find(root); rootIt != m_dynamicRootIds.end())
        {
            ++m_dynamicSpawns[rootIt->second].componentCount;
        }
        else
        {
            m_dynamicRootIds.emplace(root, netId);
            DynamicSpawn record;
            record.baseId = netId;
            record.componentCount = 1;
            if (root->spawnTemplate)
                record.path = !root->spawnTemplate->sourceFile.empty() ? root->spawnTemplate->sourceFile
                                                                       : root->spawnTemplate->prefabName;
            record.spawnPos = root->pos;
            record.spawnRot = root->rot;
            record.spawnScale = root->scale;
            if (record.path.empty())
                Log::warning("Network: networked entity '" + oc::string(root->getName())
                    + "' has no prefab source, clients cannot spawn it");
            else
                m_pendingSpawnAnnounce.push_back(netId);
            m_dynamicSpawns.emplace(netId, oc::move(record));
        }
    }
    else
        return 0;

    const std::lock_guard<std::mutex> lock(m_entityMutex);
    const auto [it, inserted] = m_entities.insert_or_assign(netId, Replicated{ &entity, comp });
    if (!inserted)
        Log::warning("Network: netId " + oc::to_string(netId) + " re-registered by entity '"
            + entity.getName() + "' (editor respawn?)");
    return netId;
}

void NetworkManagerState::unregisterEntity(uint32 netId, const NetworkComponent* comp)
{
    if (netId == 0)
        return;
    const std::lock_guard registerLock(m_registerMutex); // parallel spawn/despawn; BEFORE m_entityMutex
    {
        const std::lock_guard<std::mutex> lock(m_entityMutex);
        const auto it = m_entities.find(netId);
        if (it == m_entities.end() || it->second.comp != comp) // a replaced (stale) twin must not erase its successor
            return;
        m_entities.erase(it);
        untrackId(m_primaryIds, netId);
        untrackId(m_transferredIds, netId);
    }
    m_claimRings.erase(netId);
    m_remoteBuffers.erase(netId);
    // A base id dying on the server despawns the whole tree client-side. Child ids are ignored.
    if (m_role == ENetRole::Server)
        if (const auto it = m_dynamicSpawns.find(netId); it != m_dynamicSpawns.end())
        {
            m_dynamicSpawns.erase(it);
            if (oc::erase(m_pendingSpawnAnnounce, netId) == 0)
                m_pendingDespawn.push_back(netId);
        }
}

oc::string NetworkManager::getStatusText() const
{
    if (m_role == ENetRole::None || !s_showStats)
        return {};
    const NetHostStats& stats = m_host.getStats();
    const auto kbs = [](uint32 bytesPerSec) { return oc::to_string((bytesPerSec * 10) / 1024 / 10) + "." + oc::to_string((bytesPerSec * 10 / 1024) % 10); };
    if (m_role == ENetRole::Server)
    {
        size_t owed = 0;
        for (const auto& [peer, stream] : m_peerStreams)
            owed = glm::max(owed, stream.owedSpawns.size() + stream.owedDespawns.size());
        return "SERVER " + oc::to_string(m_host.getConnectedCount()) + " peers | out " + kbs(stats.bytesSentPerSec)
            + " KB/s in " + kbs(stats.bytesReceivedPerSec) + " KB/s"
            + (owed != 0 ? " | spawn backlog " + oc::to_string(owed) : "")
            + (stats.packetsDroppedPerSec != 0 ? " | DROPPED " + oc::to_string(stats.packetsDroppedPerSec) + "/s" : "");
    }
    if (m_serverPeer == InvalidNetPeerId || !m_host.isConnected(m_serverPeer))
        return "CLIENT connecting...";
    return "CLIENT rtt " + oc::to_string(int(m_host.getPeerRttMs(m_serverPeer))) + " ms loss "
        + oc::to_string(int(m_host.getPeerPacketLoss(m_serverPeer) * 100.0f)) + "% | in " + kbs(stats.bytesReceivedPerSec)
        + " KB/s out " + kbs(stats.bytesSentPerSec) + " KB/s";
}
