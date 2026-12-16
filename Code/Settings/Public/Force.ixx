export module Settings.Force;

import Core;
import Settings.Render; // ForceFieldParams

// "Force/Merge" (ForceSystem's merge pass). Rules: Docs/Context/Force/ForceMerging.md.
export struct ForceMergeSettings
{
    bool enabled = true;
    float joinDistance = 0.5f;   // x (ri + rj)
    float leaveDistance = 0.85f; // x (ri + rj)
    float spreadScale = 1.0f;
    float radiusScale = 1.0f;
    float coverScale = 0.85f;
    float coverMargin = 0.2f;    // m
    float maxRadius = 8.0f;      // a group whose cover would exceed this refuses the member
    int maxMembers = 255;
    int minMembers = 2;          // smaller groups dissolve
    float sumFraction = 0.2f;
    bool memberReadback = true;  // members stay on the GPU as passive
    float smoothTime = 0.3f;     // s
    float blendTime = 0.5f;      // s
    float leaveFromGroup = 0.5f; // 0 = the own bubble, 1 = a copy of the group sphere
};

// ForceSystem's CPU-side settings (the renderer-facing ones are ForceFieldParams).
export struct ForceSystemSettings
{
    bool bakeEnabled = true;
    float bakeSampleHeight = 1.0f;     // world y the baked field is evaluated at
    float activateRamp = 0.6f;         // s
    float visibleBoundsIsoFrac = 1.0f; // draw-box shrink; 0 = full boxes
    bool bubbleLight = true;
    float bubbleLightIntensity = 2.0f; // x radius^2
    float bubbleLightRange = 2.0f;     // x radius
    float bubbleLightHeight = 0.8f;    // x radius
    float bubbleLightFade = 0.5f;      // s, in and out
    float bubbleLightWhite = 0.2f;     // team colour -> white mix
    bool bubbleLightMerge = true;      // Docs/Context/Force/ForceMerging.md, Light merging
    float bubbleLightMergeDistance = 0.5f; // x (ri + rj)
    float bubbleLightMergeMinRange = 32.0f; // m
    ForceMergeSettings merge;
    bool debugDraw = false;
    bool debugDrawGroups = false;
    bool debugDrawQueries = false;
    // Read-only stats, written by ForceSystem.
    int statBakeChunks = 0;
    int statEmitters = 0;
    int statSlots = 0; // only ACTIVE emitters hold one
    int statGroups = 0;
    int statMerged = 0;
    int statLightClusters = 0;
};

// "Force": the bubble field (ForceFieldParams, pushed to the renderer by ForceSystem every frame) and
// ForceSystem's own settings, registered together in one interleaved order.
export namespace Settings
{
    void registerForce(ForceFieldParams& params, ForceSystemSettings& s);
}
