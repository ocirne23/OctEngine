export module Settings.World;

import Core;

// SIM LOD ("Game/Sim LOD" tweaks, not Saved). Rules: Docs/Context/Entity/SimLod.md.
export struct SimLodConfig
{
    bool enabled = true;
    bool horizontal = true;      // XZ distance; off = full 3D
    float radius[3] = { 25.0f, 50.0f, 225.0f }; // tier t applies while dist < radius[t]; dormant beyond radius[2]
    float intervalSec[3] = { 0.25f, 1.0f, 0.0f }; // seconds between ticks for tier 1, tier 2, dormant (0 = never)
    int minFrames[3] = { 4, 16, 8 };
    float intervalJitter = 0.25f;
    bool dormantDisableBody = true;
    int forceMaxTier = 1;          // 3 = always
    int buoyancyMaxTier = 1;       // 3 = always
    int visibleMaxTier = 2;
    float queryMargin = 10.0f;
    float zoneMargin = 5.0f;
    float zoneTier2Band = 25.0f;
    float selectionIntervalSec = 0.05f; // sim time between selection jobs
    float maxCatchUpSec = 1.0f;  // seconds, never frames
    bool units = true;           // GameUnitComponent follows the LOD
    bool structures = false;     // GameStructureComponent (barracks/turret clocks, flows)
    bool projectiles = false;    // GameProjectileComponent (lifetime, deflection)
    bool scripts = false;        // ScriptComponent Update
    bool animators = true;       // AnimatorComponent
};

export struct WorldSettings
{
    bool lightDebugGeometry = false; // "Editor": LightComponent debug wireframes
    SimLodConfig simLod;
    int simLodStats[4] = {};         // readout: the last pass's per-tier entity counts
};

export namespace Settings
{
    void registerWorld(WorldSettings& s);
}
