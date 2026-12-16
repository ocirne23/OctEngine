export module Settings.Spatial;

import Core;

// Spatial re-exports this module, so its importers see these types.

export enum class ESpatialCullMode : int
{
    Off = 0,   // every entity is pushed for all render passes
    StatsOnly, // queries run for their stats only
    Cull,      // main set renders fully; near-only entities are pushed for shadows and ray tracing
    MainOnly,  // debug: only the main set is pushed (breaks off-screen shadows and GI)
};

// Spatial/Culling. The App drives the markVisible* queries from these.
export struct SpatialCullingConfig
{
    int mode = int(ESpatialCullMode::Cull);
    bool freeze = false;             // stop re-stamping, to inspect the culled set
    float margin = 4.0f;             // frustum inflation (masks one-frame stamp latency)
    float nearRadius = 0.0f;         // shadow-caster and ray-tracing range around the camera
    float shadowReach = 60.0f;       // m; 0 = off
    float nearSlack = 16.0f;         // Near ball inflation; 0 = requery every frame
    float maxDist = 5000.0f;         // not a tweak: set each frame from the camera far plane (setCullMaxDist)
    float skinnedRadiusScale = 1.5f; // animation can exceed the bind-pose bounds sphere
};

// Array bounds of the stats (static_asserted against Morton::MaxLevels and ESpatialPass::Count).
export constexpr uint32 SpatialStatsMaxLevels = 11;
export constexpr uint32 SpatialStatsMaxPasses = 8;

// Spatial/Stats readouts, written by the index.
export struct SpatialStats
{
    int numEntries = 0;
    int numCells = 0;
    int cellsTested = 0;      // per-frame counters, reset each commitFrame
    int cellsFullyInside = 0;
    int entityTests = 0;
    int visiblePerPass[SpatialStatsMaxPasses] = {};
    int numBlocks = 0;  // 8-lane cell blocks in use
    int cellMoves = 0;  // entries that changed cell in the last commit
    float commitMs = 0.0f;
    float markVisibleMs = 0.0f;
    int perLevelCells[SpatialStatsMaxLevels] = {};
    int perLevelEntities[SpatialStatsMaxLevels] = {};
};

// Spatial/Occlusion: CPU software occlusion, default off.
export struct SpatialOcclusionSettings
{
    bool enabled = false;
    float depthBias = 0.001f;
    int maxTriangles = 2048;
    int statTriangles = 0;
    int statHiddenCells = 0;
    float statRasterMs = 0.0f;
};

// Spatial/Stress: the SpatialStressTest harness.
export struct SpatialStressSettings
{
    int count = 100000;
    float extent = 2000.0f;
    bool spawnRequested = false;
    bool clearRequested = false;
    float churnPercent = 0.0f;
    bool runSphereQuery = false;
    float queryRadius = 100.0f;
    int queryHits = 0;
    float queryMs = 0.0f;
    bool verifyBruteForce = false;
    int verifyDelta = 0;
    bool runFrustumQuery = false;
    float frustumMaxDist = 2000.0f;
    int frustumHits = 0;
    float frustumMs = 0.0f;
};

export struct SpatialSettings
{
    SpatialStats stats;
    SpatialCullingConfig culling;
    SpatialOcclusionSettings occlusion;
    SpatialStressSettings stress;
};

export namespace Settings
{
    void registerSpatial(SpatialSettings& s);
}
