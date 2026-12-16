export module Settings.Render;

import Core;
import Core.glm;

// The types are attached to the GLOBAL module, so Settings.fwd's forward declarations name the same entities.
extern "C++"
{

// The renderer's settings. Plain data: the registration (Private/Render.cpp) knows nothing of the renderer, which attaches
// its reactions as Tweak::onChange listeners in Renderer::attachSettingsListeners.

// THE WIND ("Sky/Wind"): the one wind that weather, sway, fog drift, ocean and clouds read. Rides the UBO as u_weather.
export struct WindParams
{
    float speed = 2.0f;         // m/s, the mean wind
    float angleDeg = 75.0f;    // degrees from +X around +Y, the direction the wind blows towards
    float gustStrength = 5.0f;  // m/s, amplitude of the 2D gust vector added to the mean
    float gustSize = 50.0f;     // m, gust feature size

    glm::vec2 direction() const // unit, XZ
    {
        const float a = glm::radians(angleDeg);
        return glm::vec2(std::cos(a), std::sin(a));
    }
};

// The "Sky" tweak categories, except Sky/Wind (WindParams).
export struct SkyParams
{
    bool enabled = true; // draw the sky (a fullscreen triangle behind the scene)
    glm::vec3 up = glm::vec3(0.0f, 1.0f, 0.0f); // sky "up" axis; also the sky radiance light direction

    // Sun
    glm::vec3 sunDirection = glm::normalize(glm::vec3(0.635f, 0.763f, -0.122f));
    glm::vec3 sunColor = glm::vec3(0.9568f, 1.0f, 0.9214f);
    float sunIntensity = 5.0f;
    float sunAngularCos = 0.99985f;     // cos of the disc radius (1 = disc off)
    float sunGlow = 1.0f;               // sun halo strength (>= 0.01)
    // THE SUN CYCLE: while on, sunDirection follows timeOfDay at latitude and dayOfYear (east +X, north -Z); see Lighting.md.
    bool  sunCycle = true;
    bool  sunCyclePaused = false;       // holds timeOfDay
    float timeOfDay = 5.40f;             // hours, 0..24
    float sunCycleSpeed = 60.0f;        // game hours per real hour
    float latitude = -45.0f;            // degrees north (< 0 = south)
    float dayOfYear = 300.0f;           // 1..365
    float nightSkyRadiance = 0.1f;      // x the Sky Radiance with the sun down
    glm::vec3 cycleSunDirection() const
    {
        const float decl = glm::radians(23.44f) * std::sin(glm::two_pi<float>() * (284.0f + dayOfYear) / 365.0f);
        const float hourAngle = glm::radians(15.0f * (timeOfDay - 12.0f));
        const float lat = glm::radians(latitude);
        const float east = -std::cos(decl) * std::sin(hourAngle);
        const float height = std::sin(lat) * std::sin(decl) + std::cos(lat) * std::cos(decl) * std::cos(hourAngle);
        const float north = std::cos(lat) * std::sin(decl) - std::sin(lat) * std::cos(decl) * std::cos(hourAngle);
        return glm::normalize(glm::vec3(east, height, -north));
    }
    // Sine of the sun's elevation (< 0 = below the horizon).
    float sunHeight() const { return sunCycle ? cycleSunDirection().y : glm::normalize(sunDirection).y; }

    // Ambient + sky radiance (the non-sun lighting inputs)
    glm::vec3 ambientColor = glm::vec3(1.0f);   // flat non-physical minimum ambient
    float ambientIntensity = 0.001f;
    glm::vec3 skyRadianceColor = glm::vec3(0.55f, 0.65f, 1.0f); // directional sky radiance (moonlight/space light), along up
    float skyRadianceIntensity = 1.0f;

    // Ground plane below the horizon (albedo lit by sun + sky). Can stay 0: GI misses come from the mirrored sky.
    glm::vec3 groundColor = glm::vec3(0.9f, 0.9f, 1.0f);
    float groundIntensity = 0.0f;
    float groundHorizon = 0.25f;  // fraction of each hemisphere treated as sunlit terrain outside GI range (0 = flat world)

    // Atmosphere scattering: multipliers on the sea-level Rayleigh / Mie coefficients (see Atmosphere.md).
    float rayleighScatter = 1.2f;
    float mieScatter = 1.5f;
    // Haze water uptake, 0..0.9 (clamped): scatter x 1 / (1 - humidity)^2.
    float humidity = 0.65f;
    float humidityHazeScale() const
    {
        const float dry = 1.0f - glm::clamp(humidity, 0.0f, 0.9f);
        return 1.0f / (dry * dry);
    }
    // Multiple scattering: x the light the air and haze get from the rest of the sky and the lit ground (1 = physical).
    float multiScatter = 1.5f;
    float scatterBoost = 1.0f;         // x all scattered light (non-physical above 1)
    float saturation = 1.5f;           // sky colour saturation (1 = as scattered)
    // Haze phase: a wide lobe and a sharp lobe (see Atmosphere.md).
    float mieG = 0.76f;                 // the wide lobe's anisotropy
    float hazeSharpG = 0.95f;           // the sharp lobe's anisotropy
    float hazeSharpShare = 0.15f;       // share of haze scattering in the sharp lobe (0 = wide lobe alone)
    float rayleighHeight = 8500.0f;     // m, Rayleigh scale height
    float mieHeight = 1200.0f;          // m, Mie scale height
    // Share of the haze that thins with altitude instead of staying in the low layer (see Atmosphere.md).
    float hazeBackground = 0.05f;
    float mieExtinction = 1.11f;        // Mie extinction/scattering ratio (> 1 = absorbing haze)
    float ozone = 2.45f;                // ozone absorption (1 = Earth-like), a layer 15 - 35 km up

    // Stars
    float starDensity = 0.63f;
    float starSize = 1.0f;              // base star core size multiplier
    float starSizeVar = 0.62f;          // 0 = uniform size, 1 = full per-star variation (skewed small)
    float starBrightness = 1.23f;
    float starColorVar = 0.85f;         // 0 = white, 1 = full cool/warm per-star tint

    // Nebula (milky-way band)
    float nebulaIntensity = 0.2f;       // band glow strength (>= 0.01)
    float nebulaScale = 5.7f;           // noise frequency
    float nebulaBandWidth = 0.1f;       // gaussian width of the band around its great circle
    float nebulaDust = 1.0f;            // dark dust lane strength inside the band
    glm::vec3 nebulaAxis = glm::normalize(glm::vec3(0.706f, -0.418f, 0.572f)); // band pole

    // Moon
    glm::vec3 moonDirection = glm::normalize(glm::vec3(0.728f, 0.659f, -0.190f)); // independent of the sun
    float moonSizeDeg = 6.0f;           // disc radius, degrees
    float moonBrightness = 0.3f;
};

// Volumetric clouds (CloudPipeline), the "Sky/Clouds" categories. UBO-driven, live. A shell [bottom, top] above sea level.
// enabled, shadows, selfShadowFromMap, checkerboard, the debug mode and powder are BAKED shader defines: their change reloads the shaders.
export struct CloudParams
{
    bool  enabled = true;
    // Shape
    float bottom = 700.0f;             // shell bottom altitude (m)
    float top = 2500.0f;               // shell top altitude (m)
    float coverage = 0.2f;            // 0 = clear, 1 = overcast
    // Day variation (sun cycle only), added to the coverage in dayCoverage().
    float lowSunCoverage = 0.15f;      // added with the sun at the horizon
    float lowSunCoverageSpanDeg = 20.0f; // sun elevation where the low-sun part is gone (smoothstep)
    float dayCoverageVariation = 0.05f; // +- drift over the 24 h day
    // Not a tweak: >= 0 replaces the coverage (the co-op game sets it); < 0 = none.
    float coverageOverride = -1.0f;
    // Coverage over the day (0..1). The coverage alone with the sun cycle off.
    float dayCoverage(const SkyParams& sky) const
    {
        if (!sky.sunCycle || coverage <= 0.0f)
            return glm::clamp(coverage, 0.0f, 1.0f);
        const float elev = glm::degrees(std::asin(glm::clamp(sky.sunHeight(), -1.0f, 1.0f)));
        const float lowSun = lowSunCoverage * (1.0f - glm::smoothstep(0.0f, glm::max(lowSunCoverageSpanDeg, 0.1f), std::abs(elev)));
        const float w = glm::two_pi<float>() * sky.timeOfDay / 24.0f;
        const float drift = 0.5f * std::sin(3.0f * w + 1.3f) + 0.3f * std::sin(5.0f * w + 4.1f) + 0.2f * std::sin(7.0f * w + 2.2f);
        return glm::clamp(coverage + lowSun + dayCoverageVariation * drift, 0.0f, 1.0f);
    }
    // The coverage drawn this frame: the override, else dayCoverage().
    float coverageNow(const SkyParams& sky) const
    {
        return coverageOverride >= 0.0f ? glm::min(coverageOverride, 1.0f) : dayCoverage(sky);
    }
    float coverageVariation = 2.0f;  // weather-map spread around the coverage (0 = uniform); coverage 0 = clear
    // Columns under this coverage are clear, the rest rescaled to 0..1 (0 = off).
    float coverageFloor = 0.0f;
    // Macro field added to every column's coverage (both layers).
    float macroSizeKm = 100.0f;       // km, macro field period
    float macroVariation = 1.0f;       // its spread around the coverage (0 = off)
    // Coverage x a scale from 1 at farCoverageStartKm to farCoverage at farCoverageEndKm (horizontal distance, smoothstep).
    float farCoverage = 0.5f;          // 1 = off
    float farCoverageStartKm = 0.0f;
    float farCoverageEndKm = 55.0f;
    // VORTEX: a hurricane pattern at a fixed world position (main layer): a clear eye, spiral arms, an eyewall.
    // The upper layer is cleared over the eye only.
    bool  vortexEnabled = false;
    float vortexStrength = 1.0f;       // 0 = the normal clouds, 1 = the full vortex
    float vortexUpperClearScale = 2.5f; // upper-layer clearing radius, x the eye radius
    float vortexCentreXKm = -3.6423f;  // world X of the eye (km)
    float vortexCentreZKm = -11.091f;  // world Z of the eye (km)
    float vortexFalloffKm = 10.0f;     // falloff radius (km)
    float vortexBottomOffset = 0.0f;   // main-layer bottom shift at the eye (m)
    float vortexTopOffset = 0.0f;      // main-layer top shift at the eye (m)
    // TORNADO: the bottom rises toward the eye, then drops at the eyewall.
    float vortexTornado = 0.0f;        // 0..1, peak lift as a share of the layer
    float vortexTornadoLiftKm = 4.0f;  // lift start, km out from the drop
    float vortexTornadoCurve = 1.0f;   // lift curve (> 1 climbs late)
    float vortexTornadoDropKm = 0.5f;  // drop from the peak at the eye's edge, km
    float vortexTornadoDropCurve = 1.0f; // drop curve (> 1 = slim column)
    float vortexWobbleKm = 0.0f;       // eye sideways wobble over the height, km
    float vortexWobbleWaves = 1.0f;    // turns of the wobble over the main layer's height
    float vortexEyeRadiusKm = 0.3f;    // eye radius, km
    float vortexEyeScale = 1.0f;       // x eye radius, live (the game grows the hole)
    float vortexEyeShape = 0.0f;      // -1 = cone closing at the top, 0 = cylinder, 1 = inverted cone
    float vortexEyewallWidthKm = 0.3f; // eyewall width, km
    int   vortexArms = 2;              // spiral arm count
    float vortexTightness = 4.0f;      // spiral winding: band phase (rad) per e-fold of the radius
    float vortexBandWidth = 0.95f;     // a band's share of the space between two arms
    float vortexGapCoverage = 0.8f;    // x the normal coverage between the bands
    float vortexBandBreakup = 0.4f;    // band edge breakup
    float vortexFineBands = 0.35f;     // 0..1, finer feeder bands in the arms
    int   vortexFineArms = 8;          // the fine bands' count
    float vortexFineWinding = 1.0f;    // fine bands' winding vs the arms (1 = parallel)
    float vortexTwist = 1.0f;          // noise shear along the spiral
    float vortexSpinDegPerMin = 60.0f; // spin, degrees per sim minute (0 = still)
    bool  vortexReverse = false;       // mirror the spin and the spiral's hand
    // THE EYE LIGHT: a vertical line light on the eye's axis (the beacon beam).
    glm::vec3 vortexLightColor = glm::vec3(1.0f, 0.82f, 0.45f);
    float vortexLightIntensity = 0.0f; // radiance at the eye's edge (0 = off)
    // FLASHES: up to two point lights pushed by the game (no tweak rows): WORLD position (xyz) + radiance (w, 0 = off).
    static constexpr int MaxFlashes = 2;
    glm::vec4 flashes[MaxFlashes] = {};
    glm::vec3 flashColor = glm::vec3(0.75f, 0.85f, 1.0f);
    float flashRadius = 600.0f;        // m, light is 1/4 at this distance
    float vortexLightReachKm = 0.4f; // reach, km (to 1/e)
    float vortexLightCurve = 2.5f;    // reach curve exp(-(d/reach)^curve)
    int   vortexLightSteps = 4;       // eye light shadow march steps (0 = unshadowed)
    float vortexLightForward = 0.5f;  // droplet phase, x the clouds' forward peak
    float cloudType = 1.0f;           // 0 = stratus, 0.5 = cumulus, 1 = cumulonimbus
    float typeVariation = 1.0f;       // weather-map spread around the type
    // Per-column lift: whole clouds rise by up to this fraction of the shell height.
    float baseVariation = 0.05f;
    // The vertical profile's shape (both layers), 0..1 each:
    float towerVariation = 0.55f;      // how far a cloud's top may drop below the layer top (0 = all reach it)
    float topRoundness = 0.1f;         // 0 = the plain taper (cones), 1 = flat-shouldered domes
    float baseSharpness = 0.26f;       // 0 = soft, wispy bases, 1 = flat bases
    float towerCoreLink = 1.0f;        // 0 = the top follows the tower field only, 1 = the cloud's own coverage
    // SHELVES: stable layers at fixed heights of the main layer where clouds spread into flat tiers.
    int   shelfCount = 1;              // 1..3
    float shelfStrength = 0.25f;      // how far a cloud spreads at a shelf
    float shelfThickness = 0.1f;       // half thickness (fraction of the layer height)
    float shelfSpacing = 0.2f;         // spacing, fraction of the layer height
    // UPPER layer: an independent band with its own coverage and type. The march shell covers both bands.
    bool  upperEnabled = true;
    float upperBottom = 6000.0f;       // m
    float upperTop = 7500.0f;          // m
    float upperCoverage = 0.85f;      // x the main layer's coverage
    float upperType = 0.1f;            // 0 = stratus (thin sheets), 0.5 = cumulus
    float upperHeightVariation = 0.2f; // per-column lift, fraction of the upper band
    float upperDensity = 0.1f;        // x the main layer's density
    float densityScale = 0.025f;       // extinction (1/m) at density 1
    float erosion = 0.66f;             // detail noise erosion of the base shapes
    float erosionCutoff = 0.15f;       // densities under this are removed, the rest remapped to 0..1
    float curl = 150.0f;               // curl-noise distortion of the detail noise (m): wispy edges
    float weatherSizeKm = 15.0f;      // weather map period, km
    int   baseRepeats = 6;             // base noise tiles per weather tile
    float baseBreakupKm = 0.0f;       // base lookup warp, km (0 = off)
    int   detailRepeats = 12;          // detail noise tiles per base tile
    float windSpeedScale = 3.5f;       // x "Sky/Wind/Speed" (the layer's wind; its direction is the shared one)
    float evolveSpeed = 0.5f;          // vertical detail drift, m/s
    int   seed = 5770;                 // cloud layout seed (a fixed noise offset)
    // Lighting
    float dropletSize = 20.0f;         // droplet diameter, um (5 .. 50)
    float forwardPeakLimit = 0.95f;    // cap on the phase fit's HG g; 1 = uncapped
    float multiScatter = 0.8f;        // octave attenuation of the multiple-scattering approximation (0 = single scattering)
    float multiScatterStrength = 1.25f; // x all multiple-scattering octaves (non-physical above 1)
    float ambient = 1.0f;              // sky ambient strength
    float groundAlbedo = 0.25f;      // ground bounce onto the cloud bottoms
    float groundNightLight = 1.0f;  // night ground light, x Sky Radiance
    float groundLightDepth = 300.0f;  // m, ground bounce reach up into a cloud
    float powder = 0.0f;              // powder term (0 = off; above 0 is a BAKED define)
    // SKY AMBIENT OCCLUSION: the sky ambient is dimmed by the cloud one sample above.
    float ambientOcclusion = 0.5f;    // x the optical depth of the sample above (0 = off)
    float ambientOcclusionHeight = 150.0f; // m, sample height above
    float aerialStrength = 2.0f;      // x the air light in front of the clouds (>= 0.01)
    float aerialDimming = 1.0f;      // x the air's optical depth on the cloud light (1 = physical)
    float aerialFade = 1.0f;         // x the air's optical depth on opacity (0 = off)
    float curvature = 4.0f;          // x the shell's curvature (1 = Earth radius)
    // Shadows (the Beer shadow map)
    bool  shadows = true;
    float shadowStrength = 1.0f;       // 0 = the clouds cast no shadow on the scene
    // Low sun: shadows blend to the layer's mean transmittance between shadowLowSunStartDeg and shadowLowSunEndDeg.
    float shadowLowSunStartDeg = 15.0f;
    float shadowLowSunEndDeg = 3.0f;
    float shadowNearKm = 2.0f;         // near cascade extent, km
    float shadowFarKm = 40.0f;       // far cascade extent (km)
    int   shadowNearSteps = 16;        // map march steps per texel, near cascade
    int   shadowFarSteps = 16;         // map march steps per texel, far cascade
    float shadowFarSoftness = 1.0f;    // far lookup jitter, texels
    // Cascade maps are snapshots rendered one tile per frame. 0 = whole map each frame, 1 = 4 tiles, 2 = 16, 3 = 64, 4 = 256.
    int   shadowNearSplit = 2;
    int   shadowFarSplit = 3;
    bool  selfShadowFromMap = true;    // the clouds' own sun shadow from the map (else the light march)
    // Self-shadow hands over from the map to the sun march below this sun elevation (fully at half of it).
    float selfShadowMapMinSunDeg = 20.0f;
    // Quality
    int   maxSteps = 360;             // view march step budget per pixel
    float maxDistanceKm = 45.0f;       // view march range (km)
    float nearStep = 90.0f;           // m, step length at the camera (a maximum)
    float minStep = 3.0f;              // m, floor of the near step
    // Noise jitter grain
    float nearStepGrowth = 0.1f;       // step growth inside the shell (0 = the near step at once)
    float stepFilter = -2.0f;          // mips added to the noise read (-8 = off; 0 = softest)
    float spatialFilter = 0.5f;        // 0..1: the temporal pass blends each marched pixel toward its neighbours' mean
    bool  jitterLattice = true;        // the step jitter as a lattice over the pixels; off = a per-pixel hash
    int   stepsPerRay = 130;          // view march steps over a ray's shell span
    int   lightSteps = 4;              // sun march steps per dense sample
    float lightFirstStep = 25.0f;      // m, the sun march's first step (steps grow geometrically to the reach)
    float lightDistance = 8000.0f;     // m, max sun march reach
    float temporalBlend = 0.9f;        // history weight of the temporal accumulation
    float skyMapHistorySec = 1.0f;     // s, sky-map clouds: time to 95 % of a change (0 = no history)
    float giSkyHistorySec = 4.0f;      // s, same for the GI layer
    // Floor under both layers' history weight, as a number of jittered marches (see Clouds.md).
    float skyMapMinSamples = 12.0f;
    float giSkyObserverRadius = 4000.0f; // m, GI layer observer disc radius around the camera
    float nearDetailRadius = 300.0f;   // m, extra high-frequency erosion within this camera distance
    float detailDistanceKm = 12.0f;    // km, detail erosion fades out over the last 20 % of this distance
    bool  checkerboard = true;         // the march covers half the pixels per frame (CLOUD_CHECKERBOARD)
    float debugCostAtRed = 400.0f;     // the march cost view: cost drawn full red; lower = red sooner
    int   debugMode = 0;               // 0 off, 1 march cost, 2 density only, 3 history rejection
};

// Sun shadow cascade distribution (raster path; RT sun shadows ignore these), the "Shadows" category.
// Consumed per frame by computeSunCascades, so changes apply live.
export struct ShadowParams
{
    float maxDistance = 5000.0f; // m, farthest distance receiving sun shadows, measured from the shadow focus (Renderer::setSceneFocus)
    float splitLambda = 0.90f;  // cascade split scheme: 0 = uniform, 1 = logarithmic
    float casterPad = 4000.0f;   // m, how far up-sun a caster may sit above a cascade and still be captured (must exceed the tallest caster)
    float depthBias = 0.001f;    // sun cascade depth bias
    float normalBias = 1.0f;     // sun cascade normal bias (texels)
    // Terrain node vertex decimation for the shadow pass: every 2nd / 4th vertex from these distances (m).
    float terrainHalfFrom = 300.0f;
    float terrainQuarterFrom = 1000.0f;

    // Long-range terrain sun shadows: distant ground cone-marches the baked terrain height cascades (terrainSunVisibility).
    float terrainMarchStart = 1000.0f; // m, camera distance where the march fades in (>= 50)
    float terrainMarchBias = 150.0f;   // m, first sample distance up the sun ray: the self-shadow knob (too small = acne)
    // Debug overlay, BAKED as the SHADOW_DEBUG define (a change reloads the static mesh pipeline).
    // 0 off, 1 cascade index tint, 2 cascade cross-fade band, 3 raw sun visibility, 4 shadow-map texel size, 5 terrain march steps.
    int debugMode = 0;
    float terrainMarchSpread = 0.02f;  // penumbra growth per metre along the ray (deliberately wider than the sun disc)
};

// THE TREES' SHADING: the mesh leaves (LitTree) and the voxel tier (LitTreeVoxel), plus the tree wind. UBO-driven (u_foliage).
export struct FoliageParams
{
    // Canopy map as sky occlusion: the share of ambient light lost under full cover. 0 = off.
    float canopyOcclusion = 0.8f;
    // TRANSMISSION (MATERIAL_FLAG_LEAF): the sun through the leaves: diffuse back term plus forward glow.
    // transmissionShadow: the share of the shadow that the sun visibility takes (0 = ignore it).
    float transmission = 3.0f;
    float transmissionFocus = 15.0f;
    float transmissionGlow = 1.0f;
    float transmissionShadow = 0.9f;
    // Leaves seen nearly edge-on: shading normal bent toward the viewer until N.V reaches this (0 = off).
    float minNoV = 0.04f;
    // THE LEAF LOOK (LitTree's cluster leaves):
    float leafNormalStrength = 1.0f;     // x the cluster leaves' normal-map slope (0 = flat cards)
    // Mesh leaves' sun specular from the normal slope x this; 0 = the shading normal.
    float leafSpecCurve = 3.0f;
    float leafSpecular = 0.06f;         // F0 of the mesh leaves (a waxy cuticle)
    float leafTransmissionCentre = 0.4f; // transmission at the leaf centre x (1 - this), x 1 at the rim; 0 = even
    float leafRoughness = 0.35f;        // the leaves' roughness
    // Leaf colour patches over the crown (world-space noise, m). 0 = off.
    float leafPatchVariation = 1.0f;
    float leafPatchSize = 1.0f;
    // A leaf facing down takes its GI from its normal mirrored this far toward the sky (1 = fully mirrored).
    float leafSkyWrap = 0.5f;
    // Trees cast into sun cascade c only within its split + this margin (m) of the cascades' centre.
    float shadowCascadeMargin = 64.0f;
    // Trees farther than this (m) from the scene focus are not in the TLAS (0 = only "RT/TLAS Range").
    float rtRange = 1000.0f;
    // TREE WIND ("Trees/Wind", tree_wind.inc.glsl): vertex sway in the shared wind (u_weather). Trunk bend, branch sway, leaf flutter.
    float windBend = 0.004f;        // trunk lean at the reference height, m per (m/s)^2 of wind
    float windRefHeight = 10.0f;    // m, the bend grows with (height / this)^2
    float windSway = 0.35f;         // the trunk's oscillation, x the lean
    float windSwayFrequency = 0.25f; // Hz
    float windBranch = 0.03f;       // branch tip sway, m per m/s of wind (x the tree's scale)
    float windBranchFrequency = 0.4f; // Hz
    float windLeaf = 0.04f;         // leaf card tip flutter (m)
    float windLeafFrequency = 1.75f; // Hz
    // THE VOXEL TIER's own movement (tree_voxel_ray.inc.glsl):
    float windVoxelSway = 0.015f;   // crown cell sway, m per m/s of wind
    float windVoxelIdle = 0.5f;     // m/s added to the wind for the voxel sway alone (the idle sway)
    float windVoxelSwayFar = 2.5f;  // the sway x (1 + this x distance / 100 m)
    // THE VOXEL TIER (instanced_indirect_tree_voxel.fs.glsl, "Trees/Voxel impostors"):
    float voxelLodBias = 0.0f;      // + the grid level the march picks (log2)
    // Voxel march shading rate (variable rate shading): 0 = 1x1, 1 = 2x1, 2 = 2x2. Needs VK_KHR_fragment_shading_rate.
    int voxelMarchRate = 0;
    float voxelMarchNoise = 0.0f;   // 0..1: march randomness about its middle; 0 = none (no DLSS-visible noise)
    bool voxelSharp = true;         // nearest-voxel sampling (one fetch). Off = trilinear
    float voxelThinning = 0.5f;    // 0..0.95: leaf density taken off in every voxel march
    float voxelSelfShadow = 1.0f;   // exponent on the tree's own voxel sun march. 0 = no march
    int voxelSelfShadowLevels = 2;  // 1..3: grid levels the self-shadow march runs above the view march's
    // THE CROWN'S INSIDE, DARKER: the voxel colour darkens with the hit's baked interior (on the colour, so all light takes it). 0 = off.
    float voxelInteriorDarkening = 1.0f;
    // The trees' sun shadow caster in the cascades: their voxel grid instead of the billboard. RT keeps the billboard.
    bool voxelShadows = false;
    float voxelShadowCoverage = 0.5f; // coverage along the light at which the voxel caster's depth is written
    float voxelShadowLodBias = 1.0f;  // + the caster's grid level (log2)
    // THE FAR VOXEL TREES: resident world record chunks beyond the near set, drawn as voxel boxes. No shadows, GI or RT.
    bool voxelFarTrees = true;
    float voxelFarEnd = 4000.0f; // m
};

// PROCEDURAL GRASS ("Grass" tweaks; GrassPipeline, grass.inc.glsl). UBO-driven (u_grass*); "Blades per patch" rebuilds
// the blade index buffer. Desktop only. Colours are sRGB.
export struct GrassParams
{
    static constexpr int MAX_BLADES = 4096; // = RendererVKLayout::GRASS_MAX_BLADES (static_asserted in Renderer.ixx)

    bool enabled = true;
    int bladesPerPatch = 1024;     // blades in a full patch (<= MAX_BLADES)
    float patchSize = 1.0f;       // m; ideally a divisor of the terrain chunk size
    float range = 300.0f;          // m: no blade past it
    float rangeFade = 100.0f;      // m: the blades thin out over the last metres of the range
    float bladeHeight = 1.25f;     // m
    float heightVariation = 0.55f; // 0..1: the shortest blade is (1 - this) x the height
    float bladeWidth = 0.025f;    // m at the root
    float rootSink = 0.05f;        // m below the mesh
    float thinStart = 16.0f;      // m: all blades inside it; past it (start / d)^exponent of them
    float thinExponent = 1.25f;
    float widthCompensation = 1.0f; // kept blades get (1 / kept fraction)^this wider
    float maxWidthScale = 2.0f;
    // One LOD per ring of cells around the camera: lod1/2/3Distance are the ring borders (m) where the segment count drops.
    float lod1Distance = 8.0f;     // m
    float lod2Distance = 32.0f;
    float lod3Distance = 64.0f;
    float lodMorphBand = 0.3f;    // geomorph band, fraction of the ring's reach (>= 0.01)
    // Simple shading from this distance on (one shadow tap, no blade shadows, no underwater light, no local highlights).
    float simpleShadingDistance = 32.0f; // m
    float minPixelWidth = 1.2f;    // px: a blade is never narrower
    float groundBlend = 0.3f;     // the normal's blend to the ground's at the grass range
    // The shared wind bends the blades (blade heights per m/s), plus a small ripple.
    float windBend = 0.05f;        // blade heights per m/s
    float rippleBend = 0.08f;      // blade heights per m/s, x the ripple noise
    float rippleSize = 12.0f;      // m
    float stiffHeight = 0.2f;      // m: short blades are stiffer. 0 = off
    float swayFrequency = 0.6f;    // Hz
    // Wind movement eases out between these camera distances (m).
    float windFadeStart = 100.0f;
    float windFadeEnd = 200.0f;
    float curvature = 0.4f;        // the blades' own lean, in blade heights (random direction)
    float growBand = 0.7f;         // a blade shrinks into the ground over this fraction of the kept range
    float sizeByCover = 1.0f;      // 0..1: where the cover fades, the blades also get shorter
    float widthByHeight = 0.5f;    // the width x (the cover / clump height factor)^-this
    float canopyThinning = 0.3f;   // 0..1: under a closed tree canopy the cover is x (1 - this)
    // The look (sRGB).
    glm::vec3 rootColor = glm::vec3(0.20f, 0.27f, 0.08f);
    glm::vec3 tipColor = glm::vec3(0.45f, 0.53f, 0.20f);
    glm::vec3 dryColor = glm::vec3(0.58f, 0.52f, 0.30f);
    float colorVariation = 0.2f;
    // Cold: the albedo darkens by up to coldDarkening between warmTemperature and coldTemperature (C).
    float coldDarkening = 0.7f;
    float coldTemperature = 0.0f;
    float warmTemperature = 20.0f;
    float dryAmount = 0.2f;       // share of the ground with dry, straw-coloured blades
    float roughness = 0.5f;
    float rootOcclusion = 0.8f;
    float shadowBias = 0.5f;       // m: the sun shadow lookup moves this far toward the sun at the root
    // Root occlusion outside the near grass cascade. Above 1 the dark part climbs the blade.
    float farRootOcclusion = 0.8f; // 0..4
    // Low sun crosses more blades: x (1 + this) at the horizon, x 1 at the neutral angle, x (1 - this) overhead.
    float farRootOcclusionBySun = 1.0f;
    float farRootOcclusionNeutralAngle = 25.0f;
    // THE NEAR GRASS CASCADE: blade shadows around the camera, over a box of +-nearShadowRange metres.
    bool nearShadows = true;
    float nearShadowRange = 8.0f;
    float nearShadowBlend = 0.4f;  // 0..1: the outer share of the reach over which blade shadows fade into farRootOcclusion
    float nearShadowBias = 0.1f;
    float nearShadowStrength = 0.8f; // 0..1: how dark the near blade shadows get
    float transmission = 0.9f; // the sun through a blade from behind
    float roundness = 0.1f;        // the normal's tilt toward the blade's edges
    float viewTurn = 0.85f;       // 0..1: how far a blade seen edge-on turns its face toward the view
    float viewTurnBand = 0.01f;    // the edge-on share of the view over which the turn fades in
    // THE FAR TIER (terrain FS, grassGroundCanopy): the ground takes the grass layer's look where the blades fade out.
    float farThickness = 1.0f;     // x the layer's optical depth. 0 = off
    // Seed heads in the far tier: seed colour by how much of the view they cover, x this. 0 = off.
    float farSeedHeads = 1.0f;
    float farCanopyShadow = 1.0f;
    float farBrightness = 0.55f;
    float farRoughness = 0.5f;
    float farUpright = 0.1f;
    float farNormalVariation = 1.0f;
    float farDiffuseVariation = 0.3f; // the blades' lean toward / away from the sun per stripe: light and dark stripes
    float farSunGlint = 0.25f; // fraction of the blades turned to mirror the sun: specular glints
    float farRippleGlint = 0.3f; // sparse glints on single blades, denser up the ripple
    float farRippleLean = 1.5f; // the normal's tilt along the wind by that ripple (-1..1)
    // Blades as stripes (grassFarAlbedo): contrast farStripes (0 = off), width in blade widths, length in blade heights.
    float farStripes = 0.2f;
    float farStripeWidth = 1.0f;   // x the blade width
    float farStripeLength = 0.07f; // x the blade height
    // The stripe pattern is built around an anchor that steps every farStripeAnchorStep metres (TAA-safe), crossfading over
    // farStripeAnchorFade seconds.
    float farStripeAnchorStep = 50.0f; // m
    float farStripeAnchorFade = 1.0f;   // s
    // THE BLADE LIGHT: the far layer's sun as upright blades facing the viewer, plus a forward-scatter glow (0 = off).
    float farBladeLight = 0.5f;
    float farTransmission = 1.5f;
    float farTransmissionFocus = 25.0f;
    float farTransmissionGlow = 2.0f;
    // THE TUFTS: blades grow in tufts, bladesPerTuft blades each, leaning out from the root (tuftFan 0 = random leans).
    int bladesPerTuft = 12;
    float tuftRadius = 0.07f;      // m
    float tuftFan = 0.6f;          // 0..1
    float tuftSizeVariation = 0.35f; // 0..1
    // THE GRASS TYPES: each tuft is one of TYPES kinds, weighted by two value noises of typePatchSize metres.
    struct Type
    {
        float share = 1.0f;     // the type's weight (0 = never)
        float height = 1.0f;    // x "Blade/Height"
        float width = 1.0f;     // x "Blade/Width"
        float curvature = 1.0f; // x "Blade/Curvature"
        glm::vec3 tint = glm::vec3(1.0f); // sRGB, x the root / tip colours (x brightness)
        float brightness = 1.0f;
        float seedStalks = 0.0f; // the share of its blades that are SEED STALKS (thin, taller, a seed head at the top)
    };
    static constexpr int TYPES = 4; // = RendererVKLayout::GRASS_TYPES
    Type types[TYPES] = {
        { 1.0f,  1.0f,  1.0f, 1.0f, glm::vec3(1.0f), 1.0f, 0.0f },                // fine grass
        { 0.5f,  0.65f, 2.2f, 1.3f, glm::vec3(0.82f, 1.0f, 0.78f), 0.9f, 0.0f },  // broad, deep green, arching
        { 0.1f,  1.5f,  0.7f, 0.5f, glm::vec3(1.0f, 0.95f, 0.75f), 1.1f, 0.15f }, // tall, yellowish, seeding
        { 0.3f,  0.45f, 0.8f, 0.8f, glm::vec3(0.9f, 1.0f, 0.92f), 0.95f, 0.0f },  // short, dense
    };
    float typePatchSize = 32.0f;   // m
    // Typed blending: 0 = a hard border, 1 = a blend between two types' peaks.
    float typeBlending = 1.0f;     // 0..1
    // SEED STALKS: a seed head on the top seedLength of the stalk.
    float seedHeight = 1.1f;
    float seedWidth = 0.35f;
    float seedLength = 0.3f;
    float seedHeadWidth = 5.0f;
    glm::vec3 seedColor = glm::vec3(0.62f, 0.55f, 0.36f);
    // Far out the seeding type's blades take the stalks' colour by the view coverage x this. 0 = off.
    float seedFarBlade = 0.65f;
    // THE BLADE's detail up close: midrib = the brightness of the line along its middle.
    float midrib = 0.2f;
};

// THE ROCK MATERIAL (EPipelineIndex::LitRock; "Rocks/Material" tweaks). Takes the climate's bedrock material, projected in
// world space, with the terrain's snow, a ground cover on up-facing faces, and a contact band at its foot. UBO-driven (u_rockParams*).
export struct RockParams
{
    float uvScale = 4.0f;             // x the terrain's "Rock uv scale"
    float coverAmount = 0.7f;         // ground material cover on up-facing faces; 0 = off
    float coverSlopeStart = 0.91f;    // normal.y where the cover begins ...
    float coverSlopeFull = 1.0f;      // ... and where it is full
    float coverPatchSize = 2.14f;     // m: the noise that breaks the cover into patches
    float contactHeight = 0.4f;       // m above the ground: the band at the rock's foot
    float contactBlend = 0.8f;        // the ground material's share at the very foot
    float contactDarkening = 0.5f;    // ambient occlusion at the very foot
    float contactFadeDistance = 200.0f; // m: no band past it
    float cavityAo = 1.0f;            // the baked per-vertex cavity on the ambient; 0 = off
    float cavityCover = 0.5f;         // the ground cover's reach into the crevices
};

// FAR TREES as a marched volume (TreeVolumePipeline, "Trees/Far ..." tweaks): a camera-centred polar volume beyond the voxel trees.
// The volume geometry re-bakes on change; the resolutions recreate the images.
export struct FarTreeParams
{
    bool enabled = true;          // the far voxel trees draw out to its hand-over
    float startDistance = 2000.0f; // m, the volume / march starts here
    float endDistance = 15000.0f;  // m, and ends here
    float overlap = 300.0f;        // m, the near representations draw to startDistance + this; the volume fades in over it
    uint32 angularRes = 3000;      // texels around
    uint32 radialRes = 1500;       // texels from start to end
    uint32 slices = 8;             // height slices
    float height = 30.0f;         // m above the column's tree floor the volume covers
    float blobShrink = 0.75f;    // 1/m off the baked extinction: blobs shrink toward their cores
    float stepScale = 0.8f;       // march step, x the cell size, at startDistance
    float stepExponent = 0.4f;  // ... x (r / startDistance) ^ this beyond
    uint32 maxSteps = 600;
    float ambient = 0.7f;        // x the real sky's irradiance on the canopy (1 = physical)
    float selfShadow = 0.5f;     // x the sun taps' optical depth
    float normalStrength = 0.7f;  // 0.01..1: the sun term toward max(N.L, 0)
    float forwardScatter = 0.35f; // Henyey-Greenstein g of the sun term
    float transmission = 0.35f;   // light through the leaves, added to the sun term. 0 = off.
    float saturationScale = 0.8f; // the leaf colour's saturation: 0 = grey, 1 = as baked
    // The march at half resolution and / or pixel skipping (1 of 2 or 1 of 4 pixels marched per frame).
    bool halfRes = false;
    int pixelSkip = 1;        // 0 = off, 1 = 1 of 2 (checkerboard), 2 = 1 of 4
    bool temporalPath() const { return halfRes; }
    float rebakeDistance = 256.0f; // m, the camera moves this far from the bake centre -> re-bake
    // The bake centres on where the camera will be at the swap (see FarTrees.md).
    bool bakeAhead = true;
    int floorSmoothing = 2;       // the tree floor's tent blur radius, in columns; >= 1
    // Records within this of the bake centre (m) expand into trees and bushes; beyond, each record adds its mass per column.
    float recordDetail = 9456.6f;
    // Frames a bake runs over. The march reads the previous bake until the last one.
    int bakeFrames = 12;
    // Hand-over: a finished bake cross-fades into the shown one over this many seconds of real time (0 = at once).
    float swapTime = 0.2f;
    // Rocks in the volume: a solid. Extinction (1/m, before the blob shrink) at any size. A rebake setting.
    float rockExtinction = 4.0f;
};

// The smoke (SmokePipeline), the "Smoke" category.
export struct SmokeParams
{
    bool  enabled = true;          // the smoke clipmap, the ground fog and their march + apply (desktop)
    float stepCells = 2.0f;       // the march step, in cells of the pixel's footprint mip
    float stepGrowth = 0.05f;     // the step grows to this share of the distance; 0 = none
    int   maxSteps = 148;        // per ray, over all the cascades it crosses
    // THE CLIPMAP (SmokePipeline): nested cubes around the camera. A change of the three shape rows makes it again, empty.
    bool  clipmap = true;
    int   clipmapCascades = 3;     // 1..4
    int   clipmapBricks = 16;      // a cascade's width (x and z), in bricks of 8 cells
    int   clipmapHeightBricks = 5; // its height, in bricks of 8 cells
    // 0..0.5: the share of the finest cascade's height below the scene focus.
    float clipmapBelowFocus = 0.05f;
    int   clipmapFirstLod = 0;     // the finest cascade's LOD: its cell is 0.25 m x 2^LOD
    float extinction = 8.0f;       // 1/m at density 1
    float clipmapSourceMinCells = 1.5f; // a source's least radius in a cascade, in cells: smaller sources are widened
    float temporalBlend = 0.9f;    // the history's weight
    float spatialFilter = 0.5f;    // the 3x3 mean's share of the current value (takes out the step jitter)
    float anisotropy = 0.3f;       // HG phase g of the sun's first scattering octave
    glm::vec3 albedo = glm::vec3(0.8f);
    float albedoIntensity = 1.0f;
    float localLights = 1.0f;      // a gain on the local lights in the smoke; 0 = none
    bool  localLightShadows = true; // the smoke's own shadow toward a local light (4 taps per light and sample)
    bool  giAmbient = true;        // the ambient light from the GI probes (sky + bounce, with their occlusion); off = the sky alone
    float ambientOcclusion = 1.0f; // 0..1: how much the smoke's own density shades the ambient light (above and around a sample)
    // THE SUN SHADOW (the sun optical-depth volume): the smoke's shadow on itself and on the scene. Two cascades around the camera.
    bool  shadows = true;
    float shadowNearSize = 128.0f; // m
    float shadowFarSize = 1024.0f; // m
    // THE SIMULATION of the clipmap (smoke_sim.cs.glsl): a velocity + temperature field at the density's resolution.
    bool  simulate = true;           // off: the smoke stands still (the clipmap still follows the camera)
    float simWindScale = 2.0f;      // x the wind ("Sky/Wind")
    float simWindDrag = 0.5f;        // 1/s: how fast the air takes the wind's velocity
    float simBuoyancy = 5.0f;        // m/s2 upward at temperature 1
    float simWeight = 10.0f;         // m/s2 downward at density 1
    float simCooling = 0.5f;         // 1/s: the temperature's decay
    float simTurbulence = 0.5f;     // m/s2
    float simTurbulenceSize = 3.0f;  // m: the size of its eddies
    float simDissipation = 0.1f;     // 1/s: the density's decay
    float simDamping = 0.33f;        // 1/s: the velocity's decay
    float simExpansionThinning = 1.0f; // 0..1: the density thins where the air expands
    bool  simCameraDisturbs = true;  // the camera moves the smoke
    float simCameraRadius = 1.0f;    // m
    bool  debugSource = false;       // a smoke source 6 m in front of the camera
    float debugSourceRate = 1.0f;    // density per second
    float debugSourceHeat = 5.0f;    // temperature per second
    float debugSourceRadius = 2.0f;  // m
    bool  debugBlast = false;        // one blast 12 m in front of the camera
    float debugBlastRadius = 8.0f;   // m
    float debugBlastDuration = 0.3f; // s
    bool  showBounds = false;      // every cascade's box as debug lines
    // GROUND FOG (SmokePipeline: the thickness map, ground_fog.inc.glsl): a fog layer on the terrain, per column of a camera clipmap.
    bool  groundFog = true;
    float groundFogTexel = 2.0f;          // m: the finest cascade's texel (a change starts the map again)
    float groundFogSpeed = 500.0f;        // x the sim clock
    float groundFogFormation = 0.01f;     // m/s of thickness, everywhere
    float groundFogRegional = 1.0f;       // 0..1: how much the climate's wet air scales the formation; 0 = fog in any climate
    float groundFogEvaporation = 0.01f;  // 1/s: the thickness's decay
    float groundFogMaxThickness = 32.0f;  // m
    float groundFogGate = 0.1f;           // 0..1: the formation's share taken off in dry or high ground
    float groundFogRelief = 24.0f;        // m: the formation gains its rate per this far the ground lies below the smooth terrain
    float groundFogFlow = 24.0f;          // m/s per unit slope of the fog's surface
    float groundFogExtinction = 0.025f;  // 1/m inside the layer, outside the smoke clipmap
    float groundFogVariation = 1.0f;      // 0..1: density variation in the smoke clipmap (0 = an even layer)
    float groundFogVariationSize = 3.0f;  // m: the size of those denser and thinner places
    float groundFogClipmapExtinction = 0.05f; // 1/m inside the layer, where the smoke clipmap holds the fog
    glm::vec3 groundFogAlbedo = glm::vec3(1.0f);
    float groundFogAlbedoIntensity = 1.0f;
    float groundFogTopSoftness = 1.0f;    // the share of the thickness over which the density falls to 0 at the top
    float groundFogMaxDistance = 1100.0f; // m: the march's end in the fog
    float groundFogStep = 2.0f;          // m: the march step in the fog at the camera
    float groundFogStepGrowth = 0.05f;    // the step grows by this share of the distance
    int   groundFogMaxSteps = 96;       // per ray, in the fog
    bool  groundFogShadow = false;        // the layer shades the scene and the smoke
    bool  groundFogTerrainShadow = false; // the terrain's long-range sun shadow on the fog
};

// Volumetric fog (froxel grid; see VolumetricFogPipeline), the "Fog" categories. UBO-driven.
export struct FogParams
{
    bool  enabled = true;
    float density = 0.010f;        // global extinction at the height base (1/m)
    float heightBase = 0.0f;       // world height where the global fog is densest
    float heightFalloff = 0.25f;   // exponential density falloff above the base (1/m)
    float terrainFollow = 1.0f;   // fraction of the local terrain height added to the height base (needs the terrain height map)
    glm::vec3 albedo = glm::vec3(0.839f, 0.961f, 1.0f); // #D6F5FF
    float albedoIntensity = 1.0f;  // > 1 is a non-physical gain (emissive-ish fog)
    // Non-physical gain on the sun in-scatter only (froxels + far field).
    float sunScatter = 0.5f;
    // SHAFT HAZE: a thin medium for the god rays alone (sunlit in-scatter only), reaching up to the clouds. >= 1e-5.
    float shaftHazeDensity = 0.001f;   // 1/m
    float shaftHazeHeight = 200.0f;   // m: the scale height
    // AERIAL PERSPECTIVE: the sky's Rayleigh + Mie atmosphere between the camera and the scene, baked into a frustum LUT.
    // Strength scales the air's density along the view ray only; >= 0.05.
    float aerialStrength = 1.0f;
    float aerialMaxDistanceKm = 40.0f; // the LUT's depth: past it the scene takes the value at this distance
    bool aerialTerrainShadow = true;   // the terrain shadows the air's sun part
    float anisotropy = 0.15f;      // HG phase g (0 = isotropic, ->1 = forward scattering)
    float range = 1024.0f;         // froxel grid far distance (m): a near-field quality knob when the far field is on
    bool  farField = true;         // extend the fog past `range` analytically (vol_apply's volFarField)
    float farFieldDensity = 1.5f;  // far-field deviations from the near field's own fog
    float farFieldThickness = 1.0f; // thickness scales heightFalloff's scale height (> 1 = thicker at range)
    float farFieldMaxDistanceKm = 40.0f; // the far field integrates up to this distance (>= 1 km)
    int   farFieldSteps = 4;      // ground samples along the far segment
    float slicePower = 1.0f;       // froxel Z distribution exponent: 1 = plain exponential slices, < 1 shifts resolution to far
    float terrainShadowDist = 512.0f; // m, froxels beyond this sun-shadow by marching the terrain height map
    float regionStrength = 1.0f;   // how much the baked regional fog fields modulate the height fog (0.01 = near uniform)
    float shaftBoost = 10.0f;        // non-physical gain on the underwater sun in-scatter (fog only). 1 = physical.
    float causticStrength = 1.5f;   // underwater caustic focus (>= 0.05, > 1 exaggerated)
    float causticDepthFade = 0.25f; // caustic contrast decay with depth (1/m)
    float causticShoreFade = 1.0f;  // caustic contrast ramps in over this much water depth (m); >= 0.01
    float underwaterDensity = 1.5f; // multiplier on the global density at/below the local water surface
    float inlandUnderwaterDensity = 5.0f;
    float riverUnderwaterScale = 2.0f; // x the above under a river's or lake's surface
    float underwaterWaveOffset = 0.25f; // lowers the underwater fog boundary by this x the deepest wave trough (m per m)
    float noiseScale = 0.08f;      // density noise frequency (1/m)
    float noiseStrength = 0.5f;    // 0 = uniform fog, 1 = fully modulated (dusty wisps)
    // (The noise drifts with the shared wind.)
    float temporalBlend = 0.8f;    // history blend weight (jittered Z integration)
    bool  lightShadows = true;     // shadow ray per froxel per grid light (expensive)
    int   sunRays = 1;             // sun shadow rays per froxel (RT sun mode)
    float sunSoftness = 0.02f;     // shadow ray cone half-angle (rad)
    bool  spatialFilter = true;    // 3x3 tent on the scatter grid in the integrate pass
    bool  giAmbient = true;        // GI probe ambient (off = analytic sky only)
};

// Exposure + tonemapping, applied in the composite pass (the HDR -> display mapping), the "Post" category.
// Exposure, tonemapper and auto exposure are baked into the composite push constants: the listener re-records.
export struct PostParams
{
    float exposureEV = 0.0f; // exposure in stops; manual exposure, or exposure compensation in auto mode
    int   tonemapper = 4;    // 0 = off (legacy raw clip), 1 = Reinhard, 2 = ACES, 3 = AgX, 4 = AgX Punchy
    float agxPunchContrast = 1.3f;    // AgX Punchy: the power on the display-space curve
    float agxPunchSaturation = 1.0f; // AgX Punchy: the saturation around the luma
    bool  autoExposure = true; // eye adaptation: drive exposure from scene luminance
    float adaptTau = 3.0f;   // adaptation time constant (s); larger = slower eye
    float adaptKey = 0.25f;  // target middle-grey luminance
    float adaptMinLogLum = -3.14f; // histogram log2-luminance range
    float adaptMaxLogLum = 4.0f;
    float adaptMinEV = -6.0f; // auto-exposure clamp (stops)
    float adaptMaxEV = 2.0f;
};

// The GI toggle is baked into the cached GI command buffer (re-record); the master, "RT Sun" and "RT Lights" into
// the lit fragment shaders (reload + re-record) - the Renderer's listeners.
export struct RTParams
{
    bool enabled = true;        // master: builds BLAS/TLAS and drives RTAO + all ray-traced shadows. Off = no acceleration structures.
    bool giEnabled = true;      // GI probe clear/trace + probe indirect contribution (needs enabled)
    bool rtSunShadow = false;   // sun shadows from TLAS ray queries instead of PCSS cascades
    int  sunShadowRays = 5;     // RT sun shadow rays per pixel
    bool rtLightShadows = true; // ray-traced shadows for punctual/area/tube lights
    bool rtSkyRadiance = true;  // ray-traced sky visibility for the sky radiance light (GI probe trace)
    int  blasLodLevel = 0;      // LOD level whose geometry backs a chain's shared BLAS; applied when containers load
    bool blasCompaction = true; // copy-compact static BLASes after build; applies to BLASes built after a change
    bool effectiveSunShadow() const { return enabled && rtSunShadow; }
    bool effectiveLightShadows() const { return enabled && rtLightShadows; }
};

// The light grid's distance LOD (LightGridComputePipeline::build, CPU), read every frame. See LightGrid.md.
export struct LightGridParams
{
    float lodStart = 48.0f; // m: no coarsening inside this distance (of a grid's centre)
    float lodStep = 32.0f;  // m: the curve's unit distance
    float lodPower = 0.5f;  // curve exponent on (dist - start) / step
    int   minCellLog2 = 1;  // finest cell size = 2^n world units
    int   maxCellLog2 = 3;  // coarsest cell size = 2^n world units
    // A light spanning more cells than this inside one grid becomes that grid's large light (one entry).
    int   cellBudget = 32768;
    // Forward lighting debug overlay, BAKED as LIGHT_GRID_DEBUG (a change reloads the lit pipelines):
    // 0 off, 1 grid cells, 2 per-cell light count heat, 3 light ranges.
    int   debugMode = 0;
};

export struct RTAOParams
{
    bool  enabled = true;
    int   rays = 6;
    float radius = 1.0f;
    float power = 1.5f;
    float intensity = 1.0f;
    float fadeStart = 100.0f;  // m from the scene focus where AO begins to fade out
    float maxDistance = 120.0f; // m from the scene focus where AO is fully gone; >= 1
    float normalBias = 0.02f;    // constant ray-origin offset along the surface normal (m)
    float distanceBias = 0.001f; // ray-origin offset toward the camera per metre of view distance (depth-reconstruction error)
    float maxHistory = 0.77;
    int   blurRadius = 2;
    bool  alphaTest = false; // ray-test alpha-masked geometry (vegetation) instead of treating it as solid
};

export struct TAAParams
{
    bool  taaEnabled = true;
    float taaFeedback = 0.9f;
    // History weight cap on ocean pixels (waves have no motion vectors). Lower = crisper water.
    float taaOceanFeedback = 0.2f;
};

// DLSS Super Resolution through Streamline ("Post/DLSS"; RendererVK:Streamline, DlssPipeline). Any mode but Off replaces TAA.
// A mode change re-creates the render-size targets, so it waits for the GPU.
export struct DlssParams
{
    int mode = 2;           // Streamline::DlssMode: Off, DLAA, Quality, Balanced, Performance, Ultra Performance
    // 0 = the DLSS default for the mode, else J / K / L / M.
    int preset = 4;
    bool mipBias = true;    // negative texture LOD bias by the render scale (log2(render / output))
    // DLSS's current-colour bias on ocean pixels (no motion vectors on the waves): 1 = no history there.
    float oceanBias = 0.8f;
    // Streamline's verbose log level; applies at the next start.
    bool verboseLog = false;
};

// Motion blur ("Post/Motion blur"; MotionBlurPipeline): the motion over the exposure, a shutter fraction of the frame.
export struct MotionBlurParams
{
    bool  enabled = true;
    float shutter = 0.5f;     // exposure / frame time (0.5 = a 180 degree shutter; > 1 exaggerates)
    float maxRadius = 24.0f;  // px (the blur is at most twice this); capped at RendererVKLayout::MOTION_BLUR_TILE
    float cameraScale = 1.0f; // the camera's share of the blur (0 = moving objects only)
    int   samples = 12;       // gather samples per blurred pixel
};

// Bloom ("Post/Bloom"; BloomPipeline). With a threshold > 0 only the light above it (exposed units) is added to the image;
// threshold 0 = the energy-conserving mix(scene, blur, intensity).
export struct BloomParams
{
    bool  enabled = true;
    float intensity = 0.3f;  // the blur's weight
    float threshold = 1.0f;  // exposed brightness where the glow starts (1 = display white); 0 = no threshold
    float knee = 0.5f;       // the soft ramp's half width around the threshold (exposed units)
    float radius = 0.75f;    // level weights: 0.5 = equal, higher = wider glow
    int   levels = 6;        // mip levels of the chain; BloomPipeline::MAX_LEVELS at most
};

// Mesh LOD chains (authored "LodN_*" meshes and/or meshopt-generated), the "LOD" category. Selection runs per instance;
// generate* and minIndices apply to containers loaded after a change.
export struct MeshLodParams
{
    bool  enabled = true;         // per-instance LOD selection (off = everything renders LOD0)
    float maxErrorPixels = 0.33f;  // screen-space error budget, px
    float fullResPixels = 256.0f; // fallback for chains without error data: projected diameter (px) above which LOD0 is used
    int   bias = 0;               // coarseness bias: doubles the error budget per step (fallback: levels added)
    float hysteresis = 0.25f;     // switch dead-band, fraction of the error budget
    int   forceLod = -1;          // >= 0: clamp every LOD instance to this level (debug)
    bool  generate = true;        // meshopt-generate chains for static meshes without authored LODs
    int   generateLevels = 4;     // max generated levels beyond LOD0
    float generateReduction = 0.5f; // index-count factor per generated level
    int   minIndices = 32;        // don't generate for meshes below this index count
};

// The "Particles" category: the GPU particle sim's knobs plus the weather inputs folded into u_particles and u_weather.
// All live; the particle stage re-records every frame.
export struct ParticleParams
{
    bool  enabled = true;         // the whole GPU particle chain (sim + draw stage)
    bool  collision = true;       // depth-buffer collision in the sim
    float timeScale = 1.0f;       // multiplier on the sim delta
    bool  logStats = false;       // prints GPU alive/dead counts ~once a second

    // Rain occlusion: a top-down depth map of the weather volume, so roofs shelter what is under them.
    bool  rainOcclusion = true;       // only while a rain / snow volume asks for it; one downward ray per texel (needs RT)
    float rainOcclusionCasterPad = 100.0f; // how far above the box a roof still shelters (m)
    float rainOcclusionTolerance = 0.25f;  // depth below the surface before a drop counts as sheltered (m)
    float rainOcclusionFoliageBlock = 0.7f; // the rain one foliage layer (alpha-masked card) stops, 0..1

    float streakCameraBlur = 0.15f; // fraction of the camera velocity the weather streaks subtract
    float anisotropy = 0.33f;       // the lit particles' scattering phase g (0 = isotropic, forward < 1)

    // The rain's own sheets on top of the shared wind ("Sky/Wind").
    float windSheetContrast = 0.5f; // [0,1] alpha density bands sweeping through
    float windSheetSize = 50.0f;    // m
    float windSheetDrift = 5.0f;    // m/s the fields travel along the wind direction on top of half the wind speed
};

// The "Ocean" spray knobs (ocean_spray.cs.glsl). They ride the UBO (oceanSpray0/1/2), not OceanParams, which
// Procedural::OceanGenerator overwrites every frame. MODEL units: the UBO build applies OceanParams::worldScale.
export struct OceanSprayParams
{
    float rate = 20.0f;       // spawns per m^2 per s at full breaking
    float radius = 60.0f;     // m, the producer grid's half extent around the scene focus
    float threshold = 0.003f; // instant-foam value where spray starts
    float kick = 0.0f;        // m/s upward
    float speed = 10.0f;      // m/s along the wind
    float forward = 3.0f;     // m, spawn lead ahead of the crest along its travel (negative = behind)
    float height = 0.0f;      // m, spawn offset above the surface (negative = below)
};

// "Ocean/Wake": the wake field (OceanSimulationPipeline's wake step, ocean_wake.cs.glsl) from the frame's disturbers
// (Renderer::addDisturber). WORLD metres and real gravity, not the ocean's model units.
export struct OceanWakeParams
{
    bool  enabled = true;
    float texel = 0.2f;        // m: level 0's texel (x 4 per level)
    float strength = 1.5f;     // scale on the water a moving body pushes aside
    float maxHeight = 3.0f;    // m, soft limit of a level's waves
    float speed = 1.0f;        // scale on the waves' speed at rest
    // The wave front of a fast body: its bow wave leaves at this half angle.
    float frontAngle = 60.0f;  // deg
    float damping = 0.07f;     // the share of a wave's height lost per wavelength it travels
    float press = 1.0f;        // 0..1: how much of a hull's volume shows as a depression
    float foam = 0.7f;         // 0..1: the most foam the churned water leaves
    float foamRate = 0.05f;    // foam amount per m/s of water pushed up
    float foamSlope = 0.08f;   // the wave front's slope from which its crest foams
    float linger = 50.0f;      // s after the last body left the water: then the simulation stops
};

// Forcefield bubbles (Force library / ForceFieldPipeline / force_*.glsl). Registered by the Force library and handed to
// Renderer::setForceFieldParams every frame. UBO-driven, all live.
export struct ForceFieldParams
{
    bool enabled = true;             // gates the shell draw + force compute passes
    // LIVE team count (2..MAX_FORCE_TEAMS), a game-mode setting (ForceSystem::setNumTeams), not a tweak. A change recompiles
    // the force shaders and remakes the team-sized bake volume. MAX_FORCE_TEAMS stays the cap.
    uint32 numTeams = 8;
    // Half-res union march: the march targets run at half size with a depth-aware upsample. Off = full res, no march target.
    bool unionHalfRes = true;
    // Static per-pixel march-phase jitter (rebuild-class): turns step banding into spatial noise.
    bool unionJitter = false;
    float isoThreshold = 0.01f;      // field strength where an uncontested bubble surface sits
    int marchSteps = 10;             // ray-march steps through a shell proxy's ray interval
    bool useGrid = true;             // hash-grid candidate gathering; off = brute-force scan (A/B). Toggling rebuilds the force pipelines.
    float forceGain = 5.0f;          // scale on the read-back per-emitter applied forces
    float shellAlpha = 0.5f;         // base shell opacity (rim-weighted in the shader)
    float interiorAlpha = 0.0f;      // shell opacity floor seen from inside the bubble
    float backfaceAlpha = 1.0f;      // visibility of the far shell surface seen from outside (0 = single-surface shell)
    float rimPower = 3.0f;           // fresnel rim exponent
    float rimIntensity = 1.5f;       // rim emissive gain
    float contactGlowIntensity = 0.33f; // seam glow where opposing bubbles press (equal-field zone)
    float contactGlowWidth = 0.15f;    // opposing/own field ratio band that reads as contact
    float contactWallAlpha = 0.5f;     // visibility of the interior wall between two pressed bubbles (0 = only the seam glows)
    bool logTierDebug = false;         // DEBUG: log each drawable's tier once a second
    bool densityView = false;          // DEBUG: heatmap of the strongest field along the view ray (white = iso threshold)
    float densityRange = 2.0f;         // field value that maps to the heatmap's white end
    float junctionSmoothing = 0.5f;    // smooth-max width (fraction of iso) at the shell-wall crease; queries use the same function
    float geoGlowDistance = 0.5f;      // glow band where the shell intersects scene geometry (m)
    // Shell culling / LOD (desktop; VR skips the cull):
    float minShellPixels = 3.0f;       // a shell whose projected radius (px) is under this skips the draw; 0 = off
    float shellFullResPixels = 160.0f; // projected radius (px) at/above which the march runs the full steps; smaller taper (floor 8)
    float sampledShellRadius = 18.0f;  // m: emitters with a visible radius at or above this march the baked shell volume (>= 1)
    float shellVolumeViewMargin = 10.0f; // m, the sampled volume's fit is clipped to the view footprint plus this; 0 = unbounded
    // Union march (desktop): the analytic tier is one march per pixel over all proxies. Off = per-proxy marches (A/B).
    bool unionMarch = true;
    float unionStepSize = 1.5f;        // world metres per union-march step
    int unionMaxSteps = 8;            // hard cap on union steps per pixel
    float patternScale = 0.6f;       // animated surface pattern frequency (1/m)
    float patternSpeed = 0.3f;       // pattern scroll speed
    float patternIntensity = 0.5f;
    // Per-team shell colors (linear rgb); 8 = RendererVKLayout::MAX_FORCE_TEAMS (static_asserted
    // in Renderer.ixx - Settings cannot import RendererVK's :Layout).
    glm::vec3 teamColors[8] = {
        { 0.20f, 0.55f, 1.00f }, // 0 blue
        { 1.00f, 0.30f, 0.15f }, // 1 red
        { 0.25f, 1.00f, 0.35f }, // 2 green
        { 0.70f, 0.30f, 1.00f }, // 3 purple
        { 1.00f, 0.85f, 0.20f }, // 4 yellow
        { 1.00f, 0.25f, 0.70f }, // 5 magenta
        { 0.20f, 1.00f, 0.90f }, // 6 teal
        { 0.90f, 0.95f, 1.00f }, // 7 white
    };
};

// Diffuse GI probe clipmap shape (GIProbePipeline). The GI_* sizing values are #defines in every shader: a change waits
// for the GPU, re-allocates the buffers and reloads every shader.
export struct GiGridConfig
{
    int numCascades = 8;                    // nested clipmap levels (1..8)
    int dimLog2X = 4, dimLog2Y = 4, dimLog2Z = 4; // probes per axis per cascade, log2 (2..6)
    float focusOffsetY = 2.0f;              // metres added to the scene focus before centring the grids
    // The irradiance volume (gi_volume_bake.cs.glsl): the probe field baked into 3D textures per cascade, read with trilinear
    // filtering. volumeRes = voxels per probe spacing per axis (1 or 2).
    bool volume = true;
    int  volumeRes = 2;

    uint32 dimX() const { return 1u << dimLog2X; }
    uint32 dimY() const { return 1u << dimLog2Y; }
    uint32 dimZ() const { return 1u << dimLog2Z; }
    uint32 probesPerCascade() const { return dimX() * dimY() * dimZ(); } // a multiple of 64: the trace's sky workgroup relies on it
    uint32 probesTotal() const { return (uint32)numCascades * probesPerCascade(); }
    uint32 traceThreads() const { return probesTotal() + 64; }            // one invocation per probe + one workgroup projecting the sky SH
    uint32 volumeDimX() const { return dimX() * (uint32)volumeRes; }
    uint32 volumeDimY() const { return dimY() * (uint32)volumeRes; }
    uint32 volumeDimZ() const { return dimZ() * (uint32)volumeRes; }
};

// The "GI" tweaks (GIProbePipeline). Trace and visibility knobs ride the UBO; the debug mode and radius are push constants
// of the cached debug secondary (a change re-records).
export struct GiSettings
{
    GiGridConfig grid;

    int raysPerProbe = 17;           // gather rays per probe per visit
    float updateIntervalMult = 16.0f; // global factor of a wave's update interval (frames = max(1, this x the priority factor))
    float temporalAlpha = 0.025f;    // blend toward freshly traced irradiance per frame at 60 FPS
    float maxRayDist = 8.0f;         // gather ray max distance (world units)
    // Sun / sky rescale: probes store their sun and sky parts divided by the light levels. The volume bake re-bakes every
    // voxel when the levels moved more than this fraction of their sum.
    float rescaleStep = 0.02f;
    float strength = 1.0f;           // multiplier on the sampled probe irradiance at shading time
    float tlasRange = 4096.0f;       // TLAS instance range bound around the camera (origin distance) - "RT/TLAS Range"

    // Update priority (gi_probe.inc.glsl giWavePriority): see GI.md.
    float priorityDist = 8.0f;          // m, focus distance of the nominal rate for a wave OUT of view
    float priorityFalloff = 1.5f;       // exponent on (distance / priorityDist)
    float priorityFrustumWeight = 5.0f; // a wave IN the view frustum has its interval divided by this (1 = frustum ignored)

    // SH-L1 depth visibility (Chebyshev) lookup tuning, see GI.md.
    float visVarianceFloor = 0.35f;  // min std-dev as a fraction of the cascade's probe spacing; below ~0.25 the edge flickers
    float visWeightFloor = 0.01f;    // occluded probes keep this much weight (0 = hard cutoff)
    float visMeanScale = 1.2f;       // scales the reconstructed depth before the Chebyshev test: > 1 widens each probe's footprint

    // Debug probes (also driven by the testbed's P / O keys)
    bool  debugEnabled = false; // a per-frame stage flag (no re-record)
    int   debugMode = 0;        // 0 = irradiance, 1 = cascade/LOD, 2 = update priority, 3 = relocation / backface, 4 = visibility
    float debugRadius = 0.12f;  // cube half-extent as a fraction of sqrt(spacing)
};

// Texture mip streaming (RendererVK TextureStreamer). Read every frame.
export struct TextureStreamingSettings
{
    int  budgetMB = 512;
    bool enabled = true;
    int  tailMaxDim = 128;
    int  maxOpsInFlight = 4;
    float maxMBPerFrame = 24.0f;   // issued read volume per frame
    bool gpuMipCopies = true;      // copy surviving mips old->new on the GPU
    bool debugRewriteAllSlots = false;
    float mipBias = 0.0f;          // global quality knob: +1 = one mip level coarser everywhere
    float texelRatio = 1.0f;       // texels wanted per projected pixel (tiling textures want > 1)
    int  demoteHysteresisFrames = 60;
    int  decayFrames = 120;        // unseen for this long -> desire only the tail
};

// Mesh data streaming (RendererVK MeshStreamer). Read every frame.
export struct MeshStreamingSettings
{
    int budgetMB = 256;
    int coldFrames = 240;          // frames a set must go unseen before it may evict
    int maxOpsInFlight = 8;        // concurrent re-stream reads
    int maxStreamMBPerFrame = 32;  // stream-in issue cap (staging pressure)
    bool enabled = true;
};

// The renderer's remaining single switches, each in its own TweakPanel category.
export struct RendererSettings
{
    bool vsync = true;               // "Time/VSync": FIFO present; a change re-creates the swapchain
    bool logPipelineStats = false;   // "Renderer/Log pipeline stats": F5 re-creates the pipelines with it
    // "Renderer/GPU crash diagnostics (restart)": with the Aftermath DLL, the device gets shader debug info and resource
    // tracking. Saved, read at device creation.
    bool gpuCrashDiagnostics = false;
    // "Renderer/Label static mesh draws": debug labels around each draw group of the "Static meshes" stage. Re-records.
    bool labelStaticMeshDraws = false;
    // "Renderer/Overlap compute": independent compute passes share their barriers. Off: each pass on its own.
    bool overlapCompute = true;
    bool wireframe = false;          // "Editor/Wireframe": baked polygon mode of the scene variants (reload + re-record)
    bool freezeSceneFocus = false;   // "Editor/Freeze scene focus": u_sceneFocus holds its point
    int  anisotropyLevel = 2;        // "Renderer/Textures/Anisotropy" index: 0 = off, else 2^level
    bool decals = true;              // "Decals/Enabled"
    bool terrainWetDiffusion = true; // "Terrain/Water/Diffusion on": the WET_DIFFUSION define (reload + re-record)
};

} // extern "C++"

// The registration, one function per struct. The TweakPanel lists a category in registration order (see Private/Render.cpp).
// ForceFieldParams is registered by the Force library (Settings::registerForce).
export namespace Settings
{
    void registerSky(SkyParams& s);
    void registerWind(WindParams& s);
    void registerShadow(ShadowParams& s);
    void registerFoliage(FoliageParams& s);
    void registerFarTree(FarTreeParams& s);
    void registerRock(RockParams& s);
    void registerGrass(GrassParams& s);
    void registerFog(FogParams& s);
    void registerClouds(CloudParams& s);
    void registerSmoke(SmokeParams& s);
    void registerRT(RTParams& s);
    void registerRTAO(RTAOParams& s);
    void registerTAA(TAAParams& s);
    void registerDlss(DlssParams& s);
    void registerMotionBlur(MotionBlurParams& s);
    void registerBloom(BloomParams& s);
    void registerPost(PostParams& s);
    void registerMeshLod(MeshLodParams& s);
    void registerLightGrid(LightGridParams& s);
    void registerRenderer(RendererSettings& s);
    void registerGi(GiSettings& s);
    void registerParticles(ParticleParams& s);
    void registerOceanSpray(OceanSprayParams& s);
    void registerOceanWake(OceanWakeParams& s);
    void registerMeshStreaming(MeshStreamingSettings& s);
    void registerTextureStreaming(TextureStreamingSettings& s);
}
