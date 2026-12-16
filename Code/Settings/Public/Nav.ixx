export module Settings.Nav;

import Core;

// "Nav": the flow-field service (Nav::NavSystem). Rules: Docs/Context/Nav/CONTEXT.md.
export struct NavSettings
{
    bool enabled = true;
    float fieldRadius = 400.0f; // covers a whole arena; a unit outside it uses the local search
    float rebuildInterval = 0.25f;
    float buildSpread = 0.25f; // seconds
    int clearanceCost = 1;     // 2x on wall-adjacent cells
    int keepFrames = 120;
    // Fade rates are HALF-LIVES in seconds (frame-rate independent), not per-frame factors.
    float flowHalfLife = 5.0f;
    float pressureDiffusion = 0.1f; // Jacobi weight at 60 Hz, dt-scaled
    float pressureFloor = 1.6f;     // magnitude a neighbour needs before it diffuses (0 = off)
    float pressureHalfLife = 1.0f;  // seconds
    float flowMaxSpeed = 20.0f;     // per-cell cap; splats sum
    float seedArea = 10.0f;         // metres: requests within one area are ONE lane
    float seedCooldown = 3.0f;      // seconds
    int seedMaxPerFrame = 2;        // cap on plan jobs queued per frame
    float seedTrough = 20.0f;       // NEGATIVE pressure a seeded lane carves (0 = flow only)
    float seedSqueeze = 10.0f;      // extra trough depth per blocked neighbour of a lane cell
    float seedRange = 20.0f;        // metres of the plan written (0 = all of it)
    // Log-scaled: the slider is the exponent of the gain (10^x).
    float pressureFlowGainExp = 0.3f;
    int debugMode = 0;
    int debugTeam = 0;
    float debugRadius = 60.0f;
    float debugFlowMin = 0.1f; // hide flow arrows below this
};

export namespace Settings
{
    void registerNav(NavSettings& s);
}
