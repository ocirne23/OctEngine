export module Settings.Network;

import Core;

// Client-side correction ("Network/Correction"). Rules: Docs/Context/Entity/Multiplayer.md.
export struct NetSyncParams
{
    float posDeadzone = 0.05f;
    float posSnapThreshold = 2.0f;
    float rotDeadzoneDeg = 0.5f;
    float rotSnapThresholdDeg = 45.0f;
    float blendRate = 10.0f;          // NON-physics entities only
    bool extrapolate = true;
    // Minimum 2: the playback cursor clamps to newest - 1.
    int remoteInterpTicks = 2;

    // Push gains are per meter of position error (1/s) and per radian of rotation error (1/s).
    float interactionRadius = 1.5f;
    float interactionLinger = 0.5f;   // seconds

    float pushPosGain = 0.5f;
    float pushRotGain = 5.0f;
    float pushMaxVel = 10.0f;         // m/s
    float pushMaxAngVel = 10.0f;      // rad/s
    float pushMaxAccel = 10.0f;       // m/s^2; keep > gravity
    float pushMaxAngAccel = 60.0f;    // rad/s^2
    float pushCatchUpBoost = 4.0f;
    float pushMassReference = 30.0f;  // kg
    float pushMassScaleMin = 0.15f;
    float posTeleportThreshold = 10.0f; // last resort, position error only
    float arbitrateDeadzone = 0.4f;
};

// "Network": send policy, ownership transfer, claim validation and link simulation.
export struct NetworkSettings
{
    float snapshotHz = 20.0f; // matches the physics fixed step
    bool quantize = true;
    // Snapshots are unreliable: an oversized one is dropped. Stays under the single-packet budget (static_asserted).
    int snapshotMaxBytes = 1105;
    int maxEntitiesPerTick = 300;
    int keyframeEveryTicks = 20;
    float nearRadius = 40.0f;
    float midRadius = 100.0f;
    int midEveryTicks = 2;
    int farEveryTicks = 4;
    int farKeyframeEveryTicks = 200;
    int asleepKeyframeEveryTicks = 100;
    int farMaxPerTick = 100;
    int spawnRecordsPerFrame = 128;
    int spawnQueueTarget = 64;
    float sendPosEpsilon = 0.001f;
    float sendRotEpsilonDeg = 0.1f;
    float maxVel = 50.0f;    // quantization range, m/s
    float maxAngVel = 50.0f; // quantization range, rad/s
    bool showStats = true;

    NetSyncParams correction;

    bool transferEnabled = true;
    float transferRadius = 2.5f;
    float releaseRadius = 4.0f;
    float releaseDelaySec = 1.0f;
    float arbitrateSec = 1.0f;
    float contestSec = 1.5f;

    float maxUpdateHz = 20.0f;
    float maxClaimSpeed = 60.0f;
    float twinFollowGain = 10.0f;
    float twinResyncDistance = 2.0f;
    float maxClaimVelocity = 50.0f;
    float maxClaimAngVel = 50.0f;
    float claimTeleportCap = 10.0f;
    bool claimPathRaycast = true;
    int forcedTicks = 30;
    float claimReanchorRadius = 2.0f;
    int claimRedundancy = 4;
    float ownerPredictTicks = 0.5f;

    // Link simulation, pushed into NetHost by NetworkManager.
    float simPacketLoss = 0.0f; // 0..1
    float simLatencyMs = 0.0f;
    float simJitterMs = 0.0f;
};

export namespace Settings
{
    void registerNetwork(NetworkSettings& s);
}
