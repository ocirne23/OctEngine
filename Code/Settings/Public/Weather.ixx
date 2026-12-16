export module Settings.Weather;

import Core;

// "Weather": precipitation and air temperature, and the SNOWPACK they build. The weather rows are Synced.
// Rules: Docs/Context/RendererVK/Snow.md (and its topic files).
export struct WeatherSettings
{
    float precipitation = 0.0f;      // 0..1
    float temperatureOffset = 0.0f;  // C
    float dayNightSwing = 4.0f;      // C
    float timeScale = 60.0f;         // game seconds per sim second for the snowpack
    float snowBelow = 0.5f;          // C of air
    float rainAbove = 2.0f;          // C of air; sleet between
    float rainWetting = 0.15f;       // 1/s
    float stormCloudCover = 0.85f;

    bool snowEnabled = true;
    float snowfallRate = 0.02f;      // m per game hour
    float meltRate = 0.0025f;        // m per game hour per C
    float sunMelt = 0.004f;          // m per game hour
    float settling = 0.15f;          // share per game day
    float maxDepth = 1.0f;           // m
    float startDepth = 1.0f;         // m
    float fullCoverDepth = 0.15f;    // m
    bool clearSnow = false;          // button
    bool shelter = true;
    float foliageBlock = 1.0f;
    float canopyBlend = 0.25f;
    bool snowDepth = true;
    float buryDepth = 0.3f;          // m
    float shoreFade = 4.0f;          // m above the sea
    float shoreVariation = 0.6f;
    float riverBankFade = 0.4f;
    bool objectSnow = true;
    float leafSnow = 0.6f;
    float grassSnow = 0.6f;
    float clutterSnow = 0.8f;
    float voxelCrownSnowDepth = 0.05f;
    bool tracks = true;
    float trackDetailRange = 20.0f;  // m
    float bermShare = 0.1f;
    float trackWallSlope = 2.0f;     // m of rise per m
    bool caps = true;
    float capRange = 100.0f;         // m
    float capDetail = 40.0f;         // m
    float capFromDepth = 0.03f;      // m
    float capRounding = 1.5f;        // m
    float capSink = 0.05f;           // m
    float capMaxStep = 0.3f;         // m
    bool rockShell = true;
    float rockShellRange = 150.0f;   // m

    // ---- The snow's state (SnowPack, per table cell): visual only ----
    float freshGrain = 0.1f;         // mm
    float grainGrowth = 0.05f;       // mm^2 per game day
    float wetGrainGrowth = 0.2f;     // mm^3 per game hour at full meltwater
    float surfaceLayer = 0.02f;      // m
    float meltHold = 0.005f;         // m
    float wetMeltRate = 0.01f;       // m per game hour
    float meltDrain = 2.0f;          // game hours
    float refreeze = 2.0f;           // game hours
    float grimePerDay = 0.01f;
    float meltGrime = 0.5f;
    float meltWetting = 0.05f;       // 1/s

    // ---- The snow's look ----
    float grainRough = 0.6f;         // GGX alpha of dry snow
    float wetRough = 0.15f;
    float grimeStrength = 0.4f;
    float grimeBrownness = 0.4f;     // 1 = brown dust, 0 = neutral grey
    float softTerminator = 1.0f;
    float forwardScatter = 1.0f;
    bool sparkle = true;
    float sparkleDensity = 0.3f;
    float sparkleSpread = 0.15f;     // deg
    float sparkleStrength = 3.0f;
    float sparkleMax = 200.0f;       // x the white reflection
    float cavityBounces = 1.5f;      // per 10 cm of a track's depth
    bool trackShadow = true;
    float wallGlow = 0.5f;
    float wetSnowReflect = 0.5f;
};

export namespace Settings
{
    void registerWeather(WeatherSettings& s);
}
