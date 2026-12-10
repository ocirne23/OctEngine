export module Settings.Render;

import Core;
import Core.glm;

// The types are attached to the GLOBAL module, so Settings.fwd's forward declarations name the same entities.
extern "C++"
{

// The renderer's settings (RendererVK reads them from Globals::settings; the UBO build feeds most of them to the
// shaders). Plain data: the registration (Private/Render.cpp) knows nothing of the renderer, which attaches its
// reactions (shader reloads, re-records, resizes) as Tweak::onChange listeners in Renderer::attachSettingsListeners.

// THE WIND ("Sky/Wind"): the one wind everything that moves with it reads - the weather particles (rain, snow), the
// tree and grass sway (wind.inc.glsl), the fog noise drift, the ocean (x "Ocean/Waves/Wind speed scale", blowing
// from the opposite heading: its spectrum convention) and the clouds (x "Sky/Clouds/Wind speed scale"). Rides the UBO
// as u_weather (live: these tweaks are Runtime under the "Sky" lock).
export struct WindParams
{
    float speed = 2.0f;         // m/s, the mean wind
    float angleDeg = 75.0f;    // the direction the wind blows TOWARDS, degrees from +X around +Y
    float gustStrength = 5.0f;  // m/s, the amplitude of the 2D gust vector added to the mean (calm air flurries too)
    float gustSize = 50.0f;     // m, the gusts' feature size

    glm::vec2 direction() const // unit, XZ
    {
        const float a = glm::radians(angleDeg);
        return glm::vec2(std::cos(a), std::sin(a));
    }
};

// Everything in the TweakPanel's "Sky" categories (Sky / Sky/Sun / Sky/Atmosphere / Sky/Clouds /
// Sky/Stars / Sky/Nebula / Sky/Moon; Sky/Wind is WindParams).
export struct SkyParams
{
    bool enabled = true; // draw the sky (a fullscreen triangle behind the scene)
    glm::vec3 up = glm::vec3(0.0f, 1.0f, 0.0f); // sky "up" axis; also the sky radiance light direction

    // Sun
    glm::vec3 sunDirection = glm::normalize(glm::vec3(0.635f, 0.763f, -0.122f));
    glm::vec3 sunColor = glm::vec3(0.9568f, 1.0f, 0.9214f);
    float sunIntensity = 5.0f;
    float sunAngularCos = 0.99985f;     // cos of the disc radius (1 = disc off)
    float sunGlow = 1.0f;               // sun halo strength (>= 0.01, ~0.5 subtle, 2 = heavy); HG forward lobe in sky.fs
    // THE SUN CYCLE (the tweaks at the top of "Sky"): while on, the sun direction follows the time of day (advanced on the SIM clock, so
    // the pause holds it) at the latitude and day of year - east +X, north -Z - and the Sky Radiance the shaders see is
    // x 1 by day, x nightSkyRadiance at night (a smooth step over the sun's elevation). The tweaks keep their values.
    bool  sunCycle = true;
    bool  sunCyclePaused = false;       // the time of day holds (the sun still follows a dragged time / latitude)
    float timeOfDay = 5.40f;             // hours, 0..24 (the start: before a sunrise)
    float sunCycleSpeed = 60.0f;        // game hours per real hour (1 = real time, 60 = a day in 24 minutes)
    float latitude = -45.0f;            // degrees north (< 0 = south)
    float dayOfYear = 300.0f;           // 1..365: the sun's declination (172 = the June solstice, 80 = the March equinox)
    float nightSkyRadiance = 0.1f;      // x the Sky Radiance with the sun down
    // THE SUN CYCLE's sun at `timeOfDay` (solar time): the declination (Cooper's approximation), the hour angle (15
    // degrees per hour from noon), then east / up / north - east +X, up +Y, north -Z.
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
    // The sine of the sun's elevation NOW (< 0 = below the horizon), valid the moment `timeOfDay` is written.
    float sunHeight() const { return sunCycle ? cycleSunDirection().y : glm::normalize(sunDirection).y; }

    // Ambient + sky radiance (the non-sun lighting inputs)
    glm::vec3 ambientColor = glm::vec3(1.0f);   // flat non-physical minimum ambient
    float ambientIntensity = 0.001f;
    glm::vec3 skyRadianceColor = glm::vec3(0.55f, 0.65f, 1.0f); // directional sky radiance (moonlight/space light), along up
    float skyRadianceIntensity = 1.0f;

    // Ground plane of the sky sphere (below the horizon): albedo lit by sun + sky. Also tints the
    // ground-bounce fallback in skyRadiance() for downward GI/fog rays. Can stay 0: the GI probe gather
    // fills its range-bounded below-horizon misses from the mirrored sky instead (giMissRadiance), so
    // black ground no longer paints probe-spaced dark dots on sunlit floors.
    glm::vec3 groundColor = glm::vec3(0.9f, 0.9f, 1.0f);
    float groundIntensity = 0.0f;
    float groundHorizon = 0.25f;  // fraction of every hemisphere treated as sunlit terrain in the
                                  // out-of-GI-range fallback (skyGroundRadiance): up-facing surfaces see
                                  // ground near the horizon on rolling terrain, not a clean sky plane -
                                  // 0 = flat-world (up-facing surfaces get pure sky), raise to brighten
                                  // distant terrain toward what the probes see

    // Atmosphere scattering: multipliers on the Earth sea-level Rayleigh/Mie coefficients. These drive
    // both the visible sky and (through skyRadiance) the majority of the indirect sky lighting.
    float rayleighScatter = 1.2f;
    float mieScatter = 1.5f;
    // HUMIDITY: the haze particles take up water and grow - "Haze scattering" x 1 / (1 - humidity)^2 (0.5 = x 4, 0.7 = x 11,
    // 0.8 = x 25, 0.9 = x 100: a white murk). The water only scatters: the haze's absorption stays the dry particles'.
    float humidity = 0.65f;
    float humidityHazeScale() const
    {
        const float dry = 1.0f - glm::clamp(humidity, 0.0f, 0.9f);
        return 1.0f / (dry * dry);
    }
    // MULTIPLE SCATTERING: x the light the air and the haze get from the rest of the sky and from the lit ground (not from
    // the sun itself). It is what makes a thick haze a bright, white band at the horizon: with the sun's own light alone
    // (0) more haze is a DARKER horizon away from the sun. 1 = physical.
    float multiScatter = 1.5f;
    float scatterBoost = 1.0f;         // x ALL the light the atmosphere scatters (non-physical above 1: more indirect light)
    float saturation = 1.5f;          // the sun-lit sky's colour saturation (1 = as scattered); x (2 - sun visible) in an eclipse
    // THE HAZE SCATTERS IN TWO LOBES (two particle sizes): a WIDE one (the fine particles: the dull glow over a large part
    // of the sky) and a SHARP one (the coarse particles: a bright glow a few degrees round the sun). The sharp lobe is in
    // the sky, the mirror sky, the aerial perspective and the air in front of the clouds; the low-res GI sky takes the
    // wide lobe for all of the haze.
    float mieG = 0.76f;                 // the wide lobe's anisotropy
    float hazeSharpG = 0.95f;           // the sharp lobe's anisotropy (0.95 = half its peak at ~2 degrees from the sun)
    float hazeSharpShare = 0.15f;       // the share of the haze's scattering in the sharp lobe (0 = the wide lobe alone)
    float rayleighHeight = 8500.0f;     // Rayleigh scale height (m): how fast air density falls off
    float mieHeight = 1200.0f;          // Mie scale height (m): how high the haze layer reaches
    // The BACKGROUND haze: this share of the ground's haze density does not stay in the low layer, it thins with the
    // AIR ("Air height"). Haze above the low layer: a whiter sky from altitude, a redder low sun. 0 = the low layer alone.
    float hazeBackground = 0.05f;
    float mieExtinction = 1.11f;        // Mie extinction/scattering ratio (> 1 = absorbing haze)
    float ozone = 2.45f;                // ozone absorption strength (1 = Earth-like): a LAYER 15 - 35 km up, so it colours
                                        // the light of a low sun and the twilight sky, not the air near the ground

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
    float moonSizeDeg = 6.0f;           // disc radius (degrees); real moon is ~0.26
    float moonBrightness = 0.3f;
};

// Volumetric clouds (CloudPipeline) - the TweakPanel's "Sky/Clouds" categories. All UBO-driven, so
// changes apply live. A spherical shell [bottom, top] above sea level (world Y 0) around a planet
// centre under the camera; the noise is world-anchored and moves with the wind.
// The three bools (enabled, shadows, selfShadowFromMap), checkerboard, the debug mode and "powder above 0" are BAKED
// shader defines (CLOUDS, CLOUD_SHADOWS, CLOUD_SELF_SHADOW_MAP, CLOUD_CHECKERBOARD, CLOUD_DEBUG_MODE, CLOUD_POWDER -
// Shader.cpp's preamble): the Renderer's listener reloads the shaders when one of them changes.
export struct CloudParams
{
    bool  enabled = true;
    // Shape
    float bottom = 700.0f;             // shell bottom altitude (m)
    float top = 2500.0f;               // shell top altitude (m)
    float coverage = 0.2f;            // THE coverage, the user's: 0 = clear, 1 = overcast. Nothing writes it.
    // THE DAY VARIATION ("Sky/Clouds/Day variation"): ADDED to the coverage while the sun cycle runs (dayCoverage) -
    // more around sunrise and sunset, and a slow drift over the day. Both 0 = the coverage alone.
    float lowSunCoverage = 0.15f;      // added with the sun at the horizon
    float lowSunCoverageSpanDeg = 20.0f; // gone at this sun elevation above or below the horizon (smoothstep)
    float dayCoverageVariation = 0.05f; // +- this, a slow drift over the 24 h day (the same each day)
    // No tweak: >= 0 = the coverage in use, set by the co-op game (its night shroud, mixed from dayCoverage()); < 0 = none.
    float coverageOverride = -1.0f;
    // The coverage over the day (0..1): "Coverage" + "Low sun coverage" x (1 - smoothstep(0, span, |sun elevation|)) +
    // "Drift" x three harmonics of the 24 h day (periods 8, 4.8, 3.4 h: it joins at midnight). The coverage alone
    // with the sun cycle off; coverage 0 stays clear.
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
    // THE COVERAGE IN USE this frame (what the renderer draws): the game's override, else the coverage over the day.
    float coverageNow(const SkyParams& sky) const
    {
        return coverageOverride >= 0.0f ? glm::min(coverageOverride, 1.0f) : dayCoverage(sky);
    }
    float coverageVariation = 2.0f;  // weather-map spread around the coverage (0 = uniform); fades in over coverage 0..0.25, so coverage 0 = clear
    // COVERAGE FLOOR: a column whose coverage is under it is CLEAR, the rest is rescaled to 0..1. 0 = off. It removes the thin
    // puffs over the low-coverage areas (sharper cloud fields).
    float coverageFloor = 0.0f;
    // MACRO COVERAGE: the weather map's coverage read over a much larger period, added to every column's coverage (both
    // layers; faded in like the variation): whole regions clear or overcast, instead of one even scatter everywhere.
    float macroSizeKm = 100.0f;       // the macro field's period (km): its clear / overcast regions are about a sixth of it
    float macroVariation = 1.0f;       // its spread around the coverage (0 = off)
    // FAR COVERAGE: every column's coverage (the variation's spread included, both layers) x a scale that goes from 1 at
    // farCoverageStartKm to farCoverage at farCoverageEndKm (horizontal distance from the camera; smoothstep).
    float farCoverage = 0.5f;          // 1 = off
    float farCoverageStartKm = 0.0f;
    float farCoverageEndKm = 55.0f;
    // VORTEX: a hurricane-like pattern at a fixed world position (the MAIN layer, before the far coverage): a clear EYE and
    // soft spiral ARMS from its edge outward that close into a tall EYEWALL near the eye, rotating slowly as one rigid
    // pattern. The base and detail noise are sheared along the spiral (static: only the arms turn). Full at the eye, it
    // blends smoothly back to the normal clouds out to the falloff radius. The UPPER layer keeps its own clouds, only
    // cleared over the eye.
    bool  vortexEnabled = false;
    float vortexStrength = 1.0f;       // 0 = the normal clouds, 1 = the full vortex (a smooth blend of the pattern, the shear and the upper clearing)
    float vortexUpperClearScale = 2.5f; // the upper layer is cleared within this x the eye radius (soft over its outer half)
    float vortexCentreXKm = -3.6423f;  // world X of the eye (km); default = the free-fly camera's start (App Session START_POS)
    float vortexCentreZKm = -11.091f;  // world Z of the eye (km)
    float vortexFalloffKm = 10.0f;     // the vortex's size (km): full at the eye, blending smoothly back to the normal clouds at this radius
    float vortexBottomOffset = 0.0f;   // the main layer's bottom moves up (+) / down (-) by this at the eye (m), smoothly to 0 at radius + falloff
    float vortexTopOffset = 0.0f;      // the same for its top: bottom up + top down = a thinner vortex
    // TORNADO: the main layer's bottom rises toward the eye (a funnel) and drops back down to the eye's edge (the wall column).
    float vortexTornado = 0.0f;        // 0..1: the peak lift, as a share of the layer (1 = the deck thins to its top)
    float vortexTornadoLiftKm = 4.0f;  // how far out from the drop the lift starts (km): 0 there, rising smoothly to the peak
    float vortexTornadoCurve = 1.0f;   // the lift's curve: > 1 = it stays low far out and climbs near the wall, < 1 = it climbs early
    float vortexTornadoDropKm = 0.5f;  // the drop from the peak down to the layer bottom at the eye's edge (km): the wall column's flare
    float vortexTornadoDropCurve = 1.0f; // the drop's curve: > 1 = a slim column that flares late, < 1 = a wide skirt
    float vortexWobbleKm = 0.0f;       // the eye (and the wall column) snakes sideways over the height by this (km)
    float vortexWobbleWaves = 1.0f;    // turns of the wobble over the main layer's height
    float vortexEyeRadiusKm = 0.3f;    // the clear eye (km), at the middle of the main layer
    float vortexEyeScale = 1.0f;       // x the eye radius, LIVE (the game grows the hole with it); the falloff and the eyewall width stay
    float vortexEyeShape = 0.0f;      // the eye over the height: -1 = a cone (closes at the top), 0 = a cylinder, 1 = an inverted cone (closes at the base)
    float vortexEyewallWidthKm = 0.3f; // how far out from the eye the arms close into the eyewall (km)
    int   vortexArms = 2;              // spiral bands
    float vortexTightness = 4.0f;      // spiral winding: band phase (rad) per e-fold of the radius
    float vortexBandWidth = 0.95f;     // a band's share of the space between two arms
    float vortexGapCoverage = 0.8f;    // x the normal coverage between the bands
    float vortexBandBreakup = 0.4f;    // the weather map moves the band edges: arms break into streaks along their length
    float vortexFineBands = 0.35f;     // 0..1: a second, finer set of spiral bands (feeder bands) carved into the arms
    int   vortexFineArms = 8;          // the fine bands' count
    float vortexFineWinding = 1.0f;    // the fine bands' winding against the arms' (1 = parallel, else they cross)
    float vortexTwist = 1.0f;          // how far the noise is sheared along the spiral (1 = it follows the bands)
    float vortexSpinDegPerMin = 60.0f; // the bands' rotation (degrees per minute of the sim clock; 0 = still)
    bool  vortexReverse = false;       // mirror the spin and the spiral's hand
    // THE EYE LIGHT: a vertical line light on the eye's axis (the game's beacon beam) that lights the clouds around the eye.
    glm::vec3 vortexLightColor = glm::vec3(1.0f, 0.82f, 0.45f);
    float vortexLightIntensity = 0.0f; // the radiance on the clouds at the eye's edge (0 = no light)
    // THE FLASHES (lightning inside the clouds; pushed per frame by the game, no tweak rows): up to two point lights in
    // the cloud volume - WORLD position (xyz) + radiance (w, 0 = off) - of one colour and one radius.
    static constexpr int MaxFlashes = 2;
    glm::vec4 flashes[MaxFlashes] = {};
    glm::vec3 flashColor = glm::vec3(0.75f, 0.85f, 1.0f);
    float flashRadius = 600.0f;        // m: the light is at 1/4 at this distance
    float vortexLightReachKm = 0.4f; // how far from the eye's axis the light goes into the clouds (km, to 1/e)
    float vortexLightCurve = 2.5f;    // the reach's curve exp(-(d / reach)^curve): > 1 = it holds near the axis and falls steeply, < 1 = a sharp peak and a long tail
    int   vortexLightSteps = 4;       // the eye light's shadow march toward the axis, steps per dense sample (0 = unshadowed)
    float vortexLightForward = 0.5f;  // the eye light's droplet phase, x the clouds' own forward peak (0 = isotropic)
    float cloudType = 1.0f;           // 0 = stratus, 0.5 = cumulus, 1 = cumulonimbus
    float typeVariation = 1.0f;       // weather-map spread around the type
    // Per-column LIFT: whole clouds rise by up to this fraction of the shell height (0 = every base at the shell
    // bottom - flat, aligned bases); the clouds' own height shrinks to (1 - this). A field drifting over
    // kilometres, uncorrelated with the tower height.
    float baseVariation = 0.05f;
    // The vertical profile's shape (both layers), 0..1 each:
    float towerVariation = 0.55f;      // how far a cloud's top may drop below the layer top (0 = all reach it)
    float topRoundness = 0.1f;         // 0 = the plain taper (cones), 1 = flat-shouldered domes
    float baseSharpness = 0.26f;       // 0 = soft, wispy bases, 1 = flat bases
    float towerCoreLink = 1.0f;        // 0 = the top follows the tower field only (tilted ramps), 1 = the cloud's own coverage (its core rises)
    // SHELVES: stable layers (inversions) at fixed heights of the main layer where the clouds that reach them spread
    // out into flat tiers (stratocumulus cumulogenitus; at the top of a storm, the anvil).
    int   shelfCount = 1;              // 1..3
    float shelfStrength = 0.25f;      // how far a cloud spreads at a shelf
    float shelfThickness = 0.1f;       // half thickness (fraction of the layer height)
    float shelfSpacing = 0.2f;         // from one shelf to the next (fraction of the layer height); the stack is centred in the layer
    // The UPPER layer: an independent band with its own coverage and type (a stratiform / altocumulus deck over
    // the main layer's cumulus). The march shell covers both bands.
    bool  upperEnabled = true;
    float upperBottom = 6000.0f;       // m
    float upperTop = 7500.0f;          // m
    float upperCoverage = 0.85f;      // x the main layer's coverage
    float upperType = 0.1f;            // 0 = stratus (thin sheets), 0.5 = cumulus
    float upperHeightVariation = 0.2f; // per-column lift, fraction of the upper band (the column shrinks to 1 - this)
    float upperDensity = 0.1f;        // x the main layer's density ("Density (1/m)" scales both)
    float densityScale = 0.025f;       // extinction (1/m) at density 1
    float erosion = 0.66f;             // detail noise erosion of the base shapes
    float erosionCutoff = 0.15f;       // densities under this after the erosion are removed (the thin haze rest), the rest remapped to 0..1
    float curl = 150.0f;               // curl-noise distortion of the detail noise (m): wispy edges
    float weatherSizeKm = 15.0f;      // weather map period (km): the size of cloud clusters and gaps
    int   baseRepeats = 6;             // base noise tiles per weather tile (base period = weather / this)
    float baseBreakupKm = 0.0f;       // the base lookup's smooth warp (km, peak to peak): breaks the base tile's rows (0 = off)
    int   detailRepeats = 12;          // detail noise tiles per base tile
    float windSpeedScale = 3.5f;       // x "Sky/Wind/Speed" (the layer's wind; its direction is the shared one)
    float evolveSpeed = 0.5f;          // vertical drift of the detail noise (m/s): shapes change, not only move
    int   seed = 5770;                 // the cloud LAYOUT: a fixed offset into the noise fields (0 = none); the drifts add to it
    // Lighting
    float dropletSize = 20.0f;         // water droplet diameter (um) of the HG + Draine phase fit (5 .. 50)
    float forwardPeakLimit = 0.95f;    // cap on the fit's HG g (0.995 at 20 um: a ~0.3 degree diffraction lobe that
                                       // saturates to a sun-sized white blob behind thin cloud); 1 = uncapped
    float multiScatter = 0.8f;        // octave attenuation of the multiple-scattering approximation (0 = single scattering)
    float multiScatterStrength = 1.25f; // x the closed-form sum of ALL multiple-scattering octaves (non-physical above 1):
                                       // the sunlit side seen with the sun behind the viewer lives on it alone
    float ambient = 1.0f;              // sky ambient strength
    float groundAlbedo = 0.25f;      // ground bounce onto the cloud bottoms
    float groundNightLight = 1.0f;  // at night the ground under the clouds is lit by the night's Sky Radiance x this (the sun cycle)
    float groundLightDepth = 300.0f;  // m: how far the ground bounce reaches up into a cloud (exponential falloff over the height)
    float powder = 0.0f;              // dark-edge "powder" term strength (0 = off; above 0 bakes CLOUD_POWDER)
    // SKY AMBIENT OCCLUSION: one cheap density sample ambientOcclusionHeight above each dense sample dims its sky ambient
    // by the cloud over it, so the ambient no longer lights a crevice under a lump like an open top.
    float ambientOcclusion = 0.5f;    // x the optical depth of the sample above (0 = off, no extra sample)
    float ambientOcclusionHeight = 150.0f; // m: how far above the sample the occluder is read
    float aerialStrength = 2.0f;      // x the air light added in front of the clouds (1 = physical; the dimming stays); >= 0.01
    float aerialDimming = 1.0f;      // x the air's optical depth on the cloud's own light, per colour (1 = physical): warmer + darker far out
    float aerialFade = 1.0f;         // x the air's mean optical depth on the cloud's OPACITY (0 = off): far clouds fade into the sky
    float curvature = 4.0f;          // x the cloud shell's curvature (1 = Earth's radius): far clouds drop toward the horizon sooner
    // Shadows (the Beer shadow map)
    bool  shadows = true;
    float shadowStrength = 1.0f;       // 0 = the clouds cast no shadow on the scene
    // LOW SUN: the shadows blend to the layer's MEAN transmittance as the sun goes from lowSunStartDeg down to
    // lowSunEndDeg (degrees above the horizon). A cloud's shadow lies height / tan(elevation) away (~17 km at 5 degrees
    // for a 1.5 km cloud), so a slowly moving low sun swept the shadows across the world: fast flicker.
    float shadowLowSunStartDeg = 15.0f;
    float shadowLowSunEndDeg = 3.0f;
    float shadowNearKm = 2.0f;         // near cascade extent (km): the lookup uses it less a margin for the camera's travel
    float shadowFarKm = 40.0f;       // far cascade extent (km)
    int   shadowNearSteps = 16;        // map march steps per texel, near cascade
    int   shadowFarSteps = 16;         // map march steps per texel, far cascade
    float shadowFarSoftness = 1.0f;    // far cascade lookup jitter per pixel and frame, in texels (TAA-resolved penumbra)
    // UPDATES OVER FRAMES: a cascade's map is a SNAPSHOT of the clouds, rendered one TILE per frame in a second layer
    // and shown when it is complete, so the cost is the same every frame. 0 = the whole map every frame, 1 = 4 tiles,
    // 2 = 16, 3 = 64, 4 = 256 (a snapshot is that many frames in the making, and shown as long again). The wind and the
    // sun's motion since a snapshot are corrected in the lookup, so a slow update only loses the clouds' change of shape.
    int   shadowNearSplit = 2;
    int   shadowFarSplit = 3;
    bool  selfShadowFromMap = true;    // the clouds' own sun shadow from the map (else the light march)
    // Below selfShadowMapMinSunDeg the self-shadow hands over from the map to the sun march (fully the march at half of
    // it): along a low sun the map's texel line runs kilometres through the layer, its one mean extinction smears the
    // shadow, and a moving sun sweeps it fast across the clouds.
    float selfShadowMapMinSunDeg = 20.0f;
    // Quality
    int   maxSteps = 360;             // view march step budget per pixel
    float maxDistanceKm = 45.0f;       // view march range (km)
    float nearStep = 90.0f;           // step length at the camera (m); a MAXIMUM: a ray with a shorter path through
                                       // the shell uses span / "Steps per ray", so it still takes its full step count
    float minStep = 3.0f;              // the floor of that per-ray near step (m): finer steps only re-read the same noise
    // NOISE (the step jitter's grain, worst inside the clouds and along the layer):
    float nearStepGrowth = 0.1f;       // a ray that starts inside the shell takes steps of this x the distance (from "Min step") up to the near step (0 = the near step at once)
    float stepFilter = -2.0f;          // mips: the noise is read at the mip of the step's own length + this, where that is coarser than the pixel's (-8 = off; 0 = softest)
    float spatialFilter = 0.5f;        // 0..1: the temporal pass blends each marched pixel toward its neighbours' mean (a rejected history takes the mean whole)
    bool  jitterLattice = true;        // the step jitter as a lattice over the pixels (neighbours' samples spread over the step: the mean settles in one frame); off = a per-pixel hash
    int   stepsPerRay = 130;          // view march steps over a ray's shell span: each ray solves its step growth to take
                                       // this many, so the quality through the layer holds whatever its top / bottom
    int   lightSteps = 4;              // sun march steps per dense sample
    float lightFirstStep = 25.0f;      // m: the sun march's first step; the steps grow GEOMETRICALLY to the reach, so a small
                                       // lump shadows its neighbour (0 = the old quadratic spacing: first step reach / steps^2)
    float lightDistance = 8000.0f;     // MAX sun march reach (m): the reach is the way out of the sample's own layer
                                       // toward the sun, (layer top - altitude) / sun y, capped by this for a low sun
    float temporalBlend = 0.9f;        // history weight of the temporal accumulation
    float skyMapHistorySec = 1.0f;     // s: the sky-map clouds' temporal blend reaches 95 % of a change in this time (0 = no history)
    float giSkyHistorySec = 4.0f;      // s: the same for the GI layer (observers around the camera: each march a new one, so it needs more)
    // A FLOOR under both layers' history weight, as the number of jittered marches it averages (an exponential average
    // of weight w holds (1 + w) / (1 - w)): a time-based weight averages fewer marches at a low frame rate - 1 s at
    // 30 fps held ~5, at 120 fps ~20 - and the ocean mirrored the noise as a per-frame flicker. 0 = time only.
    float skyMapMinSamples = 12.0f;
    float giSkyObserverRadius = 4000.0f; // m: the GI layer's observers are spread over a disc this wide around the camera
    float nearDetailRadius = 300.0f;   // extra high-frequency erosion within this camera distance (m)
    float detailDistanceKm = 12.0f;    // the detail erosion fades out over the last 20 % of this distance; no detail fetches past it
    bool  checkerboard = true;         // the march covers half the pixels per frame; the temporal pass fills the rest (CLOUD_CHECKERBOARD)
    float debugCostAtRed = 400.0f;     // the march cost view: the cost (cheap density samples) drawn full red; lower = red sooner
    int   debugMode = 0;               // 0 off, 1 march cost, 2 density only, 3 history rejection
};

// Sun shadow cascade distribution (raster path; RT sun shadows ignore these) - the TweakPanel's
// "Shadows" category. Consumed per frame by computeSunCascades, so changes apply live.
export struct ShadowParams
{
    float maxDistance = 5000.0f; // farthest distance receiving sun shadows (m), measured from the shadow
                                // focus (Renderer::setSceneFocus - the player in game mode; the ground under
                                // the camera when unset). Lower = every cascade covers less ground = sharper shadows
                                // everywhere, at range cost.
    float splitLambda = 0.90f;  // cascade split scheme: 0 = uniform splits, 1 = logarithmic (resolution
                                // bunches up near the camera)
    float casterPad = 4000.0f;   // how far up-sun a caster may sit above a cascade and still be captured
                                // (m). Must exceed the tallest shadow-casting feature (mountains!); too
                                // small clips casters out of the depth map and their shadows pop away.
    float depthBias = 0.001f;    // sun cascade depth bias
    float normalBias = 1.0f;     // sun cascade normal bias (texels)
    // A terrain node casts over every 2nd / every 4th of its vertices from this far (m, the node's near side from the focus): the pass is bound by its vertices.
    float terrainHalfFrom = 300.0f;
    float terrainQuarterFrom = 1000.0f;

    // Long-range terrain sun shadows. Past maxDistance (and past the RT path's TLAS range) both shadow
    // sources run out of data, so distant ground goes uniformly lit - a hard terminator across a mesh
    // ring that reaches ~33 km. The baked terrain height cascades still have data far beyond that, so
    // distant pixels cone-march them instead (terrainSunVisibility) and take the darker of the two. These
    // apply to BOTH shadow modes; only the terrain map has to be up.
    float terrainMarchStart = 1000.0f; // camera distance where the march fades in (m; >= 50). Sits
                                // inside maxDistance on purpose: inside the overlap both terms see the
                                // same ridge, so the handover has nothing to show.
    float terrainMarchBias = 150.0f;   // first sample distance up the sun ray (m). THE self-shadow knob:
                                // the map's texels are 4 m near / 100 m far and carry none of the sub-
                                // texel relief that is actually rendered, so a surface point sits on a
                                // heightfield coarser than itself. Too small = acne on lit slopes.
    // Debug overlay, BAKED as the SHADOW_DEBUG define into the lit fragment variants (a change reloads
    // the static mesh pipeline through the Renderer's listener - no uniform, no per-pixel cost when off):
    // 0 off, 1 cascade index tint, 2 the cascade cross-fade band, 3 the raw sun visibility, 4 shadow-map
    // texel size heat, 5 the terrain march's steps toward the sun. Cascade data only exists on the PCSS path (RT sun off).
    int debugMode = 0;
    float terrainMarchSpread = 0.02f;  // penumbra growth per metre along the ray. Deliberately far wider
                                // than the true sun disc (~0.005): the softness is what keeps the map's
                                // texels from resolving as stair-steps, and what keeps the doubling
                                // sample spacing self-consistent (this is a cone trace, not a point march).
};

// THE TREES' SHADING: the mesh leaves (LitTree) and the voxel tier (LitTreeVoxel) - the "Foliage ...", "Leaf ..." and
// "Voxel ..." rows in the TweakPanel's "Trees" category - plus the tree wind. UBO-driven (u_foliage), so changes apply live.
export struct FoliageParams
{
    // THE CANOPY MAP as sky occlusion (canopy_occlusion.inc.glsl): every lit surface under the crowns of the trees around
    // it loses this share of its ambient light where the cover is full - the forest floor, the trunks, the lower parts
    // of a crown, a unit in the forest. Top-down: the cover above a point, from the map of all the near trees (the GI
    // probes are too far apart to tell one crown from the next). 0 = off.
    float canopyOcclusion = 0.8f;
    // TRANSMISSION (MATERIAL_FLAG_LEAF: the leaf clusters on LitTree, the voxel tier): the sun through the leaves - a
    // diffuse back term saturate(-N.L) plus a forward glow saturate(V.-L)^focus x glow, both x the leaf colour x strength.
    // Its sun visibility leans on the shadow by transmissionShadow only (0 = ignore it): a leaf seen from the
    // shaded side sits in its own crown's shadow, which would leave it no glow. The cascades' shadow and the tree's own
    // self-shadow (the march through its voxel grid) both take that share. The voxel tier uses all four as they are.
    float transmission = 3.0f;
    float transmissionFocus = 15.0f;
    float transmissionGlow = 1.0f;
    float transmissionShadow = 0.9f;
    // LEAVES (MATERIAL_FLAG_LEAF) seen nearly edge-on: their shading normal is bent toward the viewer until N.V reaches
    // this (0 = off). N.V can approach 0 while N.L > 0: the sun's GGX at grazing (Fresnel -> 1, the Smith term growing)
    // lit a single leaf near the sun hundreds of times brighter than its diffuse - a blinding spot with bloom.
    float minNoV = 0.04f;
    // THE LEAF LOOK (LitTree's cluster leaves; the transmission colour on the voxel tier too):
    float leafNormalStrength = 1.0f;     // x the cluster leaves' normal-map slope (0 = flat cards)
    // The mesh leaves' SUN SPECULAR from the normal map's slope x this (a more curved leaf: some spot on each meets the
    // highlight - a glint, not a faint even sheen); the diffuse keeps "Leaf normal strength". 0 = the shading normal.
    float leafSpecCurve = 3.0f;
    // The mesh leaves' specular reflectance at normal incidence (F0; every other dielectric 0.04): a waxy cuticle's
    // brighter, WHITE highlight over the green diffuse.
    float leafSpecular = 0.06f;
    // The mesh leaves' transmission at the leaf's CENTRE x (1 - this), back to x 1 at its rim - from the leaf normal
    // map's tilt (the cup is flat at the midrib): a leaf is thicker in its centre. 0 = even.
    float leafTransmissionCentre = 0.4f;
    float leafRoughness = 0.35f;        // the leaves' roughness (a waxy sheen in the sun)
    // PATCHES of leaf colour over the crown (a world-space noise of this size, m): x 1 -+ variation in brightness, and
    // toward yellow / toward a deeper green with it. 0 = off.
    float leafPatchVariation = 1.0f;
    float leafPatchSize = 1.0f;
    // A leaf facing DOWN takes its ambient (GI) from its normal mirrored this far toward the sky (0 = its own side
    // only, 1 = fully mirrored): a thin leaf is lit through from the sky behind it, not only by the dark ground.
    float leafSkyWrap = 0.5f;
    // A tree casts into sun cascade c only while its distance from the cascades' centre (the scene focus) minus its
    // radius stays within that cascade's split + this (m): far trees out of the near cascades. The margin keeps the
    // long shadows of trees up-sun, which fall into a nearer cascade's range (a 20 m tree at a 17 degree sun: ~65 m).
    float shadowCascadeMargin = 64.0f;
    // A tree farther than this (m) from the scene focus is not in the TLAS (no GI / RT shadow / RTAO / reflection hits;
    // 0 = only the general "RT/TLAS Range"): every tree there is an overlapping box every ray has to traverse.
    float rtRange = 1000.0f;
    // TREE WIND ("Trees/Wind", tree_wind.inc.glsl): vertex-shader sway of the mesh trees, the voxel boxes and the shadow
    // billboards in the shared wind (u_weather: "Sky/Wind"). Three layers: the TRUNK bend (every representation, from
    // the height alone), the BRANCH sway and the LEAF flutter (meshes only, from the bake's per-vertex payload).
    float windBend = 0.004f;        // the trunk's lean at the reference height, m per (m/s)^2 of wind (10 m/s: 0.4 m)
    float windRefHeight = 10.0f;    // m: the bend grows with (height / this)^2
    float windSway = 0.35f;         // the trunk's oscillation, x the lean
    float windSwayFrequency = 0.25f; // Hz
    float windBranch = 0.03f;       // a branch tip's sway, m per m/s of wind (x the tree's scale)
    float windBranchFrequency = 0.6f; // Hz
    float windLeaf = 0.04f;         // a leaf card tip's flutter (m)
    float windLeafFrequency = 3.0f; // Hz
    // THE VOXEL TIER's own movement (it has no branches and no cards; tree_voxel_ray.inc.glsl, instanced_indirect_tree_voxel.fs):
    float windVoxelSway = 0.015f;    // the crown's clumps (about 2 m) moving at "Branch frequency", m per m/s of wind: each ray's
                                    // offset at the point where it passes the tree's axis, x its height share; faded out where
                                    // it is less than about a voxel (it would only flip voxels)
    float windVoxelSwayFar = 2.5f;  // the sway x (1 + this x the distance / 100 m): more on the far trees (0 = the same everywhere)
    float windBranchFadeStart = 40.0f; // m: the branch sway fades out between these (before the voxel tier)
    float windBranchFadeEnd = 70.0f;
    float windLeafFadeStart = 20.0f;   // m: the leaf flutter fades out between these
    float windLeafFadeEnd = 40.0f;
    float windTrunkFadeEnd = 3000.0f;  // m: no wind at all beyond this (>= 100); a 100 m band fades it out
    // THE VOXEL TIER (instanced_indirect_tree_voxel.fs.glsl, "Trees/Voxel impostors"):
    float voxelLodBias = 0.0f;      // + the grid level the march picks (log2: +1 = voxels twice as large, half the steps)
    // The voxel MARCH's shading rate (variable rate shading, RendererVK's voxel march pass): 0 = 1x1, 1 = 2x1, 2 = 2x2 - one
    // march per that many pixels, its hit and its depth shared by them (the lighting stays per pixel). Needs the device's
    // VK_KHR_fragment_shading_rate (else 1x1).
    int voxelMarchRate = 0;
    float voxelMarchNoise = 0.0f;   // 0..1: the march's random values (its coverage threshold, its start, its level dither) about
                                    // their middle. 0 = no noise: the threshold 0.5, the samples on fixed shells about the camera,
                                    // the level rounded - nothing for DLSS to resolve, hard silhouettes and visible level edges
    bool voxelSharp = true;         // each voxel its own cell: a sample reads the nearest voxel, one fetch. Off = the trilinear
                                    // filter (each voxel's opacity a voxel into its neighbours: fuller clumps, a second fetch)
    float voxelThinning = 0.5f;    // 0..0.95: the leaves' density taken off in every voxel march (view, self-shadow,
                                    // shadow casters) - a crown fuller than its mesh thinned to match
    float voxelSelfShadow = 1.0f;   // the sun through the tree's own voxels toward the sun ^ this. 0 = no march: the tree
                                    // reads the cascades at its hit instead and takes its own caster's shadow from them
    int voxelSelfShadowLevels = 2;  // 1..3: the grid levels that sun march runs above the view march's (voxels twice as
                                    // large per level: about half its steps, a softer self-shadow). 2: the picture of 1
                                    // at 0.3 ms less in a forest view
    // THE CROWN'S INSIDE, DARKER: the voxel colour x 2 ^ (-2 x this x the hit's baked INTERIOR, 0 = on the crown's surface ..
    // 1 = at its core; never to black) - on the COLOUR, so the sun, the ambient and the transmitted light all take it: the
    // leaves seen deep through the crown's gaps go dark, its outer shell keeps its colour. 0 = off.
    float voxelInteriorDarkening = 1.0f;
    // The trees' SUN SHADOW CASTER in the cascades: their voxel grid (marched toward the sun, at every distance) instead of
    // their shadow billboard, for the types that have one. RT keeps the billboard.
    bool voxelShadows = false;
    float voxelShadowCoverage = 0.5f; // the coverage along the light at which the voxel caster's depth is written
    // + the caster's grid level (log2), on top of a voxel about a cascade texel: the near cascade's texels are a few cm, so
    // every caster marched the finest level there. +1 = voxels twice as large, half the steps.
    float voxelShadowLodBias = 1.0f;
    // THE FAR VOXEL TREES: every resident world record chunk but the near set's ("Trees/World/Near radius") expanded on the
    // GPU and drawn as voxel boxes - out to the far volume's hand-over ("Far start" + "Far overlap"), or with the far volume
    // off, to voxelFarEnd. Shadows / GI / RT: none (the near set's trees cast; the cascades end before the far ring).
    bool voxelFarTrees = true;
    float voxelFarEnd = 4000.0f; // m
};

// PROCEDURAL GRASS ("Grass" tweaks; GrassPipeline, grass.inc.glsl). UBO-driven (u_grass*), so everything is live but
// "Blades per patch", which rebuilds the blade index buffer. Desktop only. Colours are picked as sRGB (the UBO build
// converts them).
export struct GrassParams
{
    static constexpr int MAX_BLADES = 4096; // = RendererVKLayout::GRASS_MAX_BLADES (static_asserted in Renderer.ixx)

    bool enabled = true;
    int bladesPerPatch = 1024;     // blades in a full patch (<= MAX_BLADES): the near density is this / patch size^2
    float patchSize = 1.0f;       // m; ideally a divisor of the terrain chunk size
    float range = 300.0f;          // m: no blade past it
    float rangeFade = 100.0f;      // m: the blades thin out to none over the last metres of the range
    float bladeHeight = 1.25f;     // m
    float heightVariation = 0.55f; // 0..1: the shortest blade is (1 - this) x the height
    float bladeWidth = 0.025f;    // m at the root
    float rootSink = 0.05f;        // m below the mesh (+ half the tessellated relief, so no root floats over a hollow)
    float thinStart = 16.0f;      // m: all blades inside it; past it (start / d)^exponent of them
    float thinExponent = 1.25f;
    float widthCompensation = 1.0f; // the kept blades get (1 / kept fraction)^this wider: 1 = the same coverage
    float maxWidthScale = 2.0f;
    // ONE LOD PER RING of cells around the camera (the rings' inner borders: 8, 16, 32, 64 .. m at a 1 m base cell): a
    // ring takes 8 segments per blade while its inner border is inside lod1Distance, 4 to LOD 2, 2 to LOD 3, then 1 (a
    // triangle).
    float lod1Distance = 8.0f;     // m
    float lod2Distance = 32.0f;
    float lod3Distance = 64.0f;
    float lodMorphBand = 0.3f;    // the blades geomorph into the next ring's LOD over this fraction of the ring's reach (>= 0.01)
    // SIMPLE SHADING: the rings whose inner border is at or past this distance draw with a cheaper fragment shader - one
    // shadow map tap for the sun (no soft shadow search), no near blade shadows, no underwater light, no highlights from
    // local lights. Far blades are a pixel or two wide: the soft shadow's cost does not show on them.
    float simpleShadingDistance = 32.0f; // m
    float minPixelWidth = 1.2f;    // px: a blade is never narrower (fights the far shimmer)
    float groundBlend = 0.3f;     // the normal's blend to the ground's at the grass range (linear from the camera)
    // The shared wind ("Sky/Wind", wind.inc.glsl: its direction, speed and gusts) bends the blades: the tip's push in
    // blade heights per m/s, plus a small-scale ripple (value noise moving with the mean wind).
    float windBend = 0.05f;        // blade heights per m/s
    float rippleBend = 0.08f;      // blade heights per m/s, x the ripple noise
    float rippleSize = 12.0f;      // m
    // Short blades are stiffer: the wind's push x h^2 / (h^2 + this^2) - half at this height, ~full on tall grass. 0 = off.
    float stiffHeight = 0.2f;      // m
    float swayFrequency = 0.6f;    // Hz
    // All wind movement eases out between these camera distances (m): small far blades moving read as grain.
    float windFadeStart = 100.0f;
    float windFadeEnd = 200.0f;
    float curvature = 0.4f;        // the blades' own lean, in blade heights (random direction)
    float growBand = 0.7f;         // a blade shrinks into the ground over this fraction of the kept range (no pops)
    float sizeByCover = 1.0f;      // 0..1: where the cover fades (climate, slope, water), the blades also get shorter by
                                   // the cover - not only fewer (sparse long stalks otherwise)
    float widthByHeight = 0.5f;    // the width x (the cover / clump height factor)^-this: > 0 = shorter blades get WIDER
                                   // (1 = the same blade area), 0 = one width, < 0 = narrower
    float canopyThinning = 0.3f;   // 0..1: under a closed tree canopy the cover is x (1 - this) - a forest floor holds
                                   // little grass (the clutter's FOREST FLOOR MAP: needs "Clutter/Enabled" and the trees)
    // WHERE it grows is the terrain textures' logic (grass_cull.cs.glsl): the ground layer's coverage (no rock, beach,
    // snow) x the grass amount of its climate-picked textures (Procedural's TERRAIN_TEX_SOURCES .grass).
    // The look (sRGB).
    glm::vec3 rootColor = glm::vec3(0.20f, 0.27f, 0.08f);
    glm::vec3 tipColor = glm::vec3(0.45f, 0.53f, 0.20f);
    glm::vec3 dryColor = glm::vec3(0.58f, 0.52f, 0.30f);
    float colorVariation = 0.2f;
    // COLD: the albedo darkens by up to coldDarkening as the ground's temperature falls from warmTemperature to
    // coldTemperature (C, at the ground's height).
    float coldDarkening = 0.7f;
    float coldTemperature = 0.0f;
    float warmTemperature = 20.0f;
    float dryAmount = 0.2f;       // share of the ground with dry, straw-coloured blades (in patches ~2.7 x typePatchSize)
    float roughness = 0.5f;
    float rootOcclusion = 0.8f;
    float shadowBias = 0.5f;       // m: the blade's sun shadow lookup moves this far toward the sun at the root (none at
                                   // the tip) - the sunk root sits under the ground's shadow-map surface otherwise
    // The root occlusion OUTSIDE the near grass cascade (rootOcclusion: inside it, where the blades also get real blade
    // shadows): the blades and the ground under them blend from one to the other over the cascade's outer part. There
    // is no blade shadow outside, so this one is on the direct sun too, not only on the ambient and the transmission.
    // ABOVE 1 the dark part climbs the blade: the light at t along it is max(1 - this x (1 - smoothstep(t)), 0), so at 2
    // the lower half gets none.
    float farRootOcclusion = 0.8f; // 0..4
    // How much the SUN's height changes that occlusion on the direct sun (a low sun crosses more blades on its way to a
    // root): x (1 + this) with the sun at the horizon, x 1 at farRootOcclusionNeutralAngle (the sun's elevation, degrees),
    // x (1 - this) straight overhead; linear in the sun's height (sin elevation) on each side. 0 = none.
    float farRootOcclusionBySun = 1.0f;
    float farRootOcclusionNeutralAngle = 25.0f;
    // THE NEAR GRASS CASCADE: real blade shadows around the camera - its own shadow map (2048^2) over a box
    // of +-nearShadowRange metres (texel = 2 x range / 2048), the blades only, on the blades and the ground under them.
    // It fades out over the box's outer part. nearShadowBias: the receiver's shift toward the sun (m).
    bool nearShadows = true;
    float nearShadowRange = 8.0f;
    float nearShadowBlend = 0.4f;  // 0..1: the outer share of the cascade's reach over which its blade shadows fade into
                                   // farRootOcclusion (1 = from the centre on)
    float nearShadowBias = 0.1f;
    float nearShadowStrength = 0.8f; // 0..1: how dark the near blade shadows get
    float transmission = 0.9f; // the sun through a blade from behind
    float roundness = 0.1f;        // the normal's tilt toward the blade's edges
    float viewTurn = 0.85f;       // 0..1: how far a blade seen edge-on turns its face toward the view (1 = always face-on)
    float viewTurnBand = 0.01f;    // the edge-on share of the view (|side . view perpendicular|) over which the turn fades in
    // THE FAR TIER (terrain FS, grass.inc.glsl grassGroundCanopy): where the blades fade out, the ground takes the grass
    // layer's look by how much of the view the layer covers: x farThickness on its optical depth (blades per m^2 x the
    // mean blade width x the cover x the height / N.V; 0 = off). Its own look, apart from the blades': the canopy's sun
    // self-shadowing (farCanopyShadow), the tip colour x farBrightness, the roughness, and the layer's shading NORMAL: the
    // upright blades' sides turned to the view (farUpright: the tilt from the ground normal toward the viewer, by how
    // grazing the view is) and the blades' lean (farNormalVariation: a sideways tilt per blade stripe).
    float farThickness = 1.0f;
    // THE SEED HEADS in the far tier: a seeding type's patches take the seed colour by how much of the view its seed
    // heads cover (they stand above the blades: stalks per m^2 x a head's area x the view's slant) x this. 0 = off.
    float farSeedHeads = 1.0f;
    float farCanopyShadow = 1.0f;
    float farBrightness = 0.55f;
    float farRoughness = 0.5f;
    float farUpright = 0.1f;
    float farNormalVariation = 1.0f;
    float farDiffuseVariation = 0.3f; // the blades' lean toward / away from the SUN per stripe: diffuse light and dark stripes
    float farSunGlint = 0.25f; // the fraction of the blades (the bright stripes first) turned to MIRROR the sun: specular glints
    float farRippleGlint = 0.3f; // small, sparse GLINTS on single blades (sharper than farRoughness), denser up the ripple
    float farRippleLean = 1.5f; // the normal's tilt along the wind by that ripple (-1..1), as the near blades bend in it
    // THE BLADES as STRIPES (grassFarAlbedo): thin streaks, vertical on screen, of farStripes contrast (0 = off),
    // farStripeWidth blade widths wide in the world and farStripeLength x the ground a blade hides behind it (its height
    // over the view's slope to the ground) long.
    float farStripes = 0.2f;
    float farStripeWidth = 1.0f;   // x the blade width
    float farStripeLength = 0.07f; // x the blade height
    // The stripes are built around an ANCHOR, not the camera (a pattern following the camera slid under DLSS / TAA's
    // reprojection: flicker in motion): it steps to the camera once the camera is farStripeAnchorStep metres away,
    // crossfading old -> new over farStripeAnchorFade real seconds (faster when the camera moves fast: within one step of
    // travel).
    float farStripeAnchorStep = 50.0f; // m
    float farStripeAnchorFade = 1.0f;   // s
    // THE BLADE LIGHT: farBladeLight of the far layer's SUN lit as UPRIGHT blades facing the viewer - their faces take a
    // low sun about face-on (cos(elevation)), lit in front with the sun behind the view, through from behind
    // (farTransmission, the blades' "Transmission") with the sun ahead - instead of as flat ground (sin(elevation)).
    // Plus a forward-scatter lobe: farTransmissionGlow x (-V.L)^farTransmissionFocus, a glow under the sun (0 = off).
    float farBladeLight = 0.5f;
    float farTransmission = 1.5f;
    float farTransmissionFocus = 25.0f;
    float farTransmissionGlow = 2.0f;
    // THE TUFTS: the blades grow in tufts, not as an even carpet. A patch holds "Blades per patch" / bladesPerTuft tufts
    // (the R2 points), and its blades are dealt to them in turn, so a thinning prefix keeps every tuft (its inner
    // blades) and only makes it sparser. A tuft's blades stand within tuftRadius of its root, inner blades first, and
    // lean OUT from it by tuftFan (0 = random leans); a tuft is up to tuftSizeVariation smaller than full size.
    int bladesPerTuft = 12;
    float tuftRadius = 0.07f;      // m
    float tuftFan = 0.6f;          // 0..1
    float tuftSizeVariation = 0.35f; // 0..1
    // THE GRASS TYPES: each tuft is one of TYPES kinds of grass, sized and coloured from the blade tweaks above. Which
    // one: two value noises of typePatchSize metres give each type its weight at a place (each type a corner of the two
    // noises, x its share), and a tuft draws its type by those weights (typeBlending).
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
    // How WIDE the zones are where the tufts of two types stand mixed: 0 = a hard border, 1 = a blend all the way between
    // two types' peaks. Each tuft draws its type by the pattern's shares there (to the power 1 / this); a type's own peak
    // stays one type.
    float typeBlending = 1.0f;     // 0..1
    // SEED STALKS: seedHeight x a blade's height, seedWidth x its width; the top seedLength of the stalk is the seed head
    // (seedHeadWidth x the stalk's width at its widest, seedColor).
    float seedHeight = 1.1f;
    float seedWidth = 0.35f;
    float seedLength = 0.3f;
    float seedHeadWidth = 5.0f;
    glm::vec3 seedColor = glm::vec3(0.62f, 0.55f, 0.36f);
    // FAR OUT (from LOD 2 to LOD 3) a stalk is too thin to show, so the seeding type's BLADES take the stalks' colour by
    // how much of the view the stalks would cover (as the far tier's "Far/Seed heads") x this. 0 = off.
    float seedFarBlade = 0.65f;
    // THE BLADE's detail up close: midrib = the brightness of the line along its middle (faded out where the blade is a
    // few pixels wide).
    float midrib = 0.2f;
};

// THE ROCK MATERIAL (EPipelineIndex::LitRock, instanced_indirect_rock.fs.glsl; "Rocks/Material" tweaks). A rock has no
// textures of its own: it takes the terrain's BEDROCK material of the climate it stands in (the splat's rock entries,
// the same climate pick as a cliff there), projected in world space, then the terrain's snow, a cover of the climate's
// GROUND material on its up-facing faces, and a contact band at its foot. UBO-driven (u_rockParams*): live.
export struct RockParams
{
    float uvScale = 4.0f;             // x the terrain's "Rock uv scale": a boulder shows finer grain than a cliff face
    float coverAmount = 0.7f;         // the climate's ground material (moss, sand, litter) on up-facing faces; 0 = off
    float coverSlopeStart = 0.91f;    // normal.y where the cover begins ...
    float coverSlopeFull = 1.0f;      // ... and where it is full
    float coverPatchSize = 2.14f;     // m: the noise that breaks the cover into patches
    float contactHeight = 0.4f;       // m above the ground: the band at the rock's foot
    float contactBlend = 0.8f;        // the ground material's share at the very foot (it hides the cut line)
    float contactDarkening = 0.5f;    // ambient occlusion at the very foot
    float contactFadeDistance = 200.0f; // m: no band past it (the ground height comes from the terrain-data map,
                                        // too coarse far out)
    float cavityAo = 1.0f;            // the baked per-vertex cavity (Procedural RockGenerator) on the ambient; 0 = off
    float cavityCover = 0.5f;         // the ground cover's reach into the crevices (x "Ground cover" x the cavity)
};

// FAR TREES as a marched volume (TreeVolumePipeline, "Trees/Far ..." tweaks): the GPU tree sets' trees baked into
// a camera-centred POLAR volume (angle x log radius, startDistance .. endDistance: cells grow with the distance) and
// marched there - beyond the voxel trees, kilometres out. The volume geometry re-bakes on change; the resolutions
// recreate the images.
export struct FarTreeParams
{
    bool enabled = true;          // the far voxel trees ("Trees/Voxel far trees") draw out to its hand-over
    float startDistance = 2000.0f; // the volume / march starts here (m; x the camera height, Renderer::farTreesStart)
    float endDistance = 15000.0f;  // and ends here (m)
    float overlap = 300.0f;        // the near representations draw to startDistance + this; the volume fades in over it (m)
    uint32 angularRes = 3000;      // texels around (cell = r x 2 pi / this).
    uint32 radialRes = 1500;       // texels from start to end (cell = r x ln(end / start) / this)
    uint32 slices = 8;             // height slices
    float height = 30.0f;         // m above the column's tree floor the volume covers
    float blobShrink = 0.75f;    // 1/m off the baked extinction: blobs shrink toward their cores
    float stepScale = 0.8f;       // march step, x the cell size, at startDistance
    float stepExponent = 0.4f;  // ... x (r / startDistance) ^ this beyond: > 0 = finer near the start, coarser far out
    uint32 maxSteps = 600;
    float ambient = 0.7f;        // x the real sky's irradiance on the canopy (GI's sky map, hemisphere mean; 1 = physical)
    float selfShadow = 0.5f;     // x the sun taps' optical depth: how dark the crowns' insides / shaded sides get
    float normalStrength = 0.7f;  // 0.01..1: the sun term toward max(N.L, 0), N from the density gradient (3 more taps)
    float forwardScatter = 0.35f; // Henyey-Greenstein g of the sun term (> 0: backlit crowns glow)
    float transmission = 0.35f;   // light THROUGH the leaves, ADDED to the sun term, the same from every side. 0 = off.
    float saturationScale = 0.8f; // the leaf colour's saturation: 0 = grey (its luminance), 1 = as baked, > 1 more vivid
    // The march at HALF resolution (each 2x2 block's centre, to its farthest surface; a depth-aware upsample after the
    // temporal pass - half res runs the temporal pass, which only reconstructs) and / or PIXEL SKIPPING: per
    // frame only 1 of 2 pixels (the checkerboard) or 1 of 4 (one per 2x2 block) is marched, the rest copied from a
    // persistent image of each pixel's latest march (tree_volume_march.cs.glsl). Under the temporal pass the pass
    // reconstructs instead, and 1 of 4 runs as 1 of 2 (its checkerboard).
    bool halfRes = false;
    int pixelSkip = 1;        // 0 = off, 1 = 1 of 2 (checkerboard), 2 = 1 of 4
    bool temporalPath() const { return halfRes; }
    float rebakeDistance = 256.0f; // the camera moves this far from the bake centre -> re-bake
    // BAKE AHEAD: the bake centres on where the camera will be at the swap (its smoothed velocity x the last bake's real
    // duration), and the re-bake test uses that point too - the lag cancels at a steady speed, at any frame rate.
    bool bakeAhead = true;
    int floorSmoothing = 2;       // the tree floor's tent blur radius, in columns (tree_volume_floor_smooth.cs); >= 1
    // The world tree records' chunks within this of the bake centre (m) expand into their trees and bushes and splat in
    // detail; beyond, each record adds its mass per column (TreeVolumePipeline RecordSource).
    float recordDetail = 9456.6f;
    // A bake runs over about this many frames (the record splat's three passes spread evenly, plus a few steps of their
    // own); the march reads the previous bake until the last one. 1 = as fast as it goes.
    int bakeFrames = 12;
    // THE HAND-OVER: a finished bake CROSS-FADES into the shown one (a dithered per-ray pick, averaged by the temporal
    // pass / TAA) over this many seconds of real time - no GPU work, so a time, not frames: the same at any frame rate
    // (0 = at once; the swap then still takes the copy's frames).
    float swapTime = 0.2f;
    // ROCKS in the volume (Procedural's world rocks, R5): a rock is a SOLID - its extinction (1/m, before
    // the blob shrink) is this at any size, over its occupancy. A rebake setting.
    float rockExtinction = 4.0f;
};

// The smoke (SmokePipeline) - the TweakPanel's "Smoke" category.
export struct SmokeParams
{
    bool  enabled = true;          // the smoke clipmap, the ground fog and their march + apply (desktop)
    float stepCells = 2.0f;       // the march step, in cells of the mip the pixel's footprint (or the step growth) selects
    float stepGrowth = 0.05f;     // the step grows to this share of the distance (the density is read at the step's mip); 0 = none
    int   maxSteps = 148;        // per ray, over all the cascades it crosses
    // THE CLIPMAP (SmokePipeline): the smoke lives in nested cubes around the camera, each with twice the cell of the one
    // inside it; smoke that leaves the largest one is gone. A change of the three shape rows makes it again, empty.
    bool  clipmap = true;
    int   clipmapCascades = 3;     // 1..4
    int   clipmapBricks = 16;      // a cascade's width (x and z), in bricks of 8 cells (16 = 128 cells: 32 / 64 / 128 m at LOD 0)
    int   clipmapHeightBricks = 5; // its height (5 = 40 cells: 10 / 20 / 40 m)
    // 0..0.5: the share of the FINEST cascade's height that lies below the scene focus (0.5 = centred on it). Each coarser
    // cascade starts one of its bricks below the finer one.
    float clipmapBelowFocus = 0.05f;
    int   clipmapFirstLod = 0;     // the finest cascade's LOD: its cell is 0.25 m x 2^LOD
    float extinction = 8.0f;       // 1/m at density 1
    float clipmapSourceMinCells = 1.5f; // a source's least radius in a cascade, in that cascade's cells: a smaller source is widened to it
    float temporalBlend = 0.9f;    // the history's weight
    float spatialFilter = 0.5f;    // the 3x3 mean's share of the current value (takes out the step jitter)
    float anisotropy = 0.3f;       // HG phase g of the sun's first scattering octave
    glm::vec3 albedo = glm::vec3(0.8f);
    float albedoIntensity = 1.0f;
    float localLights = 1.0f;      // a gain on the local lights in the smoke; 0 = none
    bool  localLightShadows = true; // the smoke's own shadow toward a local light (4 taps per light and sample)
    bool  giAmbient = true;        // the ambient light from the GI probes (sky + bounce, with their occlusion); off = the sky alone
    float ambientOcclusion = 1.0f; // 0..1: how much the smoke's own density shades the ambient light (above and around a sample)
    // THE SUN SHADOW (the sun optical-depth volume, SmokePipeline): the smoke's shadow on itself, on the other volumes
    // and on the lit scene. Two cascades around the camera, each a cube of this size (128 x 128 texels, 64 slices).
    bool  shadows = true;
    float shadowNearSize = 128.0f; // m
    float shadowFarSize = 1024.0f; // m
    // THE SIMULATION of the clipmap (smoke_sim.cs.glsl): a velocity + temperature field at the density's resolution.
    bool  simulate = true;           // off: the smoke stands still (the clipmap still follows the camera)
    float simWindScale = 2.0f;      // x THE wind ("Sky/Wind")
    float simWindDrag = 0.5f;        // 1/s: how fast the air in a volume takes the wind's velocity
    float simBuoyancy = 5.0f;        // m/s2 upward at temperature 1
    float simWeight = 10.0f;         // m/s2 downward at density 1: cold smoke settles
    float simCooling = 0.5f;         // 1/s: the temperature's decay
    float simTurbulence = 0.5f;     // m/s2
    float simTurbulenceSize = 3.0f;  // m: the size of its eddies
    float simDissipation = 0.1f;     // 1/s: the density's decay
    float simDamping = 0.33f;        // 1/s: the velocity's decay
    float simExpansionThinning = 1.0f; // 0..1: the density thins where the air expands (0: the advection alone, which multiplies smoke there)
    bool  simCameraDisturbs = true;  // the camera moves the smoke (a disturber at its position, with its velocity)
    float simCameraRadius = 1.0f;    // m
    bool  debugSource = false;       // a smoke source 6 m in front of the camera of the frame that turns it on
    float debugSourceRate = 1.0f;    // density per second
    float debugSourceHeat = 5.0f;    // temperature per second
    float debugSourceRadius = 2.0f;  // m
    bool  debugBlast = false;        // one blast (Renderer::addSmokeBlast) 12 m in front of the camera, on the frame that turns it on
    float debugBlastRadius = 8.0f;   // m
    float debugBlastDuration = 0.3f; // s
    bool  showBounds = false;      // every cascade's box as debug lines
    // GROUND FOG (SmokePipeline: the thickness map, ground_fog.inc.glsl): a fog layer on the terrain, one thickness (m)
    // per column of a camera clipmap. It forms everywhere, flows down the fog surface's slope and evaporates; the smoke
    // march draws it. Inside the smoke clipmap it is part of the smoke's density (the simulation moves it).
    bool  groundFog = true;
    float groundFogTexel = 2.0f;          // m: the finest cascade's texel (x 4 per cascade; a change starts the map again)
    float groundFogSpeed = 500.0f;        // x the sim clock: the fog's time runs this much faster
    float groundFogFormation = 0.01f;     // m/s of thickness, everywhere
    float groundFogRegional = 1.0f;       // 0..1: how much the climate's wet air (humidity, less in hot lowlands) scales the formation; 0 = fog in any climate
    float groundFogEvaporation = 0.01f;  // 1/s: the thickness's decay (formation / this = the thickness at rest)
    float groundFogMaxThickness = 32.0f;  // m
    float groundFogGate = 0.1f;           // 0..1: taken off the formation's share (wet air x flat floor x low ground): no fog forms below it, thin fog that flows there goes
    float groundFogRelief = 24.0f;        // m: the formation gains its whole rate per this far that the ground lies below the smooth terrain (hollows, valleys)
    float groundFogFlow = 24.0f;          // m/s per unit slope of the fog's surface
    float groundFogExtinction = 0.025f;  // 1/m inside the layer, where the fog is marched (outside the smoke clipmap)
    float groundFogVariation = 1.0f;      // 0..1: how much the fog's density in the smoke clipmap varies from place to place (0 = an even layer)
    float groundFogVariationSize = 3.0f;  // m: the size of those denser and thinner places
    float groundFogClipmapExtinction = 0.05f; // 1/m inside the layer, where the smoke clipmap holds the fog (near the camera)
    glm::vec3 groundFogAlbedo = glm::vec3(1.0f);
    float groundFogAlbedoIntensity = 1.0f;
    float groundFogTopSoftness = 1.0f;    // the share of the thickness over which the density falls to 0 at the top
    float groundFogMaxDistance = 1100.0f; // m: the march's end in the fog
    float groundFogStep = 2.0f;          // m: the march step in the fog at the camera
    float groundFogStepGrowth = 0.05f;    // the step grows by this share of the distance
    int   groundFogMaxSteps = 96;       // per ray, in the fog (the volumes' steps come on top)
    bool  groundFogShadow = false;        // the layer is in the sun optical-depth volume: it shades the scene and the smoke
    bool  groundFogTerrainShadow = false; // the terrain's long-range sun shadow on the fog
};

// Volumetric fog (froxel grid; see VolumetricFogPipeline) - the TweakPanel's "Fog" categories.
// All UBO-driven, so changes apply live.
export struct FogParams
{
    bool  enabled = true;
    float density = 0.010f;        // global extinction at the height base (1/m)
    float heightBase = 0.0f;       // world height where the global fog is densest
    float heightFalloff = 0.25f;   // exponential density falloff above the base (1/m)
    float terrainFollow = 1.0f;   // fraction of the local terrain height added to the height base (needs a
                                   // terrain height map, see Renderer::setTerrainDataMap): 0.01 = near flat fog,
                                   // 1 = fog hugs the terrain at constant depth; in between it reaches higher
                                   // on mountainsides but still clears the peaks
    glm::vec3 albedo = glm::vec3(0.839f, 0.961f, 1.0f); // #D6F5FF
    float albedoIntensity = 1.0f;  // > 1 is a non-physical gain (emissive-ish fog)
    // Non-physical gain on the SUN in-scatter only (froxels + far field): sunlit fog - the light shafts - brightens,
    // shadowed fog (ambient only) and the extinction do not. Strong god rays through thin fog, without fogging up
    // the world.
    float sunScatter = 0.5f;
    // SHAFT HAZE: a thin medium for the god rays alone - sunlit in-scatter only (x "Sun scatter"), no extinction, no
    // ambient - reaching up to the clouds (its own scale height from the fog's height base). The fog itself is a
    // height fog, nearly gone a few tens of metres up, so its shafts needed a cranked base density. >= 1e-5.
    float shaftHazeDensity = 0.001f;   // 1/m
    float shaftHazeHeight = 200.0f;   // m: the scale height (density / e per this much height)
    // AERIAL PERSPECTIVE: the sky's own Rayleigh + Mie atmosphere between the camera and the scene (the blue haze on
    // distant terrain), baked per frame into a frustum LUT (aerial_lut.cs.glsl) and laid behind the fog by the apply.
    // Strength scales the air's density along the view ray only (1 = the sky's atmosphere; the sun light stays as the
    // sky has it); >= 0.05.
    float aerialStrength = 1.0f;
    float aerialMaxDistanceKm = 40.0f; // the LUT's depth: past it the scene takes the value at this distance
    bool aerialTerrainShadow = true;   // the terrain shadows the air's SUN part (no sun glow in front of a mountain that hides the sun)
    float anisotropy = 0.15f;      // HG phase g (0 = isotropic, ->1 = forward scattering)
    float range = 1024.0f;         // froxel grid far distance (m). With the far field on, this is a
                                   // near-field quality knob rather than a view distance: shortening it
                                   // concentrates the same 128 slices where the medium actually has
                                   // structure (local lights, fog volumes, noise)
    bool  farField = true;         // extend the fog past `range` analytically instead of with more slices
                                   // (vol_apply's volFarField); unbounded, so the horizon fully fogs
    float farFieldDensity = 1.5f;  // far-field deviations from the near field's own fog. At 1/1 the two are
    float farFieldThickness = 1.0f; // one continuous medium; near fog is usually authored far thicker than
                                   // anything readable over tens of km, hence the knobs. Thickness scales
                                   // heightFalloff's scale height (> 1 = thicker at range)
    float farFieldMaxDistanceKm = 40.0f; // the far field integrates up to this distance from the camera (>= 1 km).
                                   // Past it a cloud and the scene behind it see the SAME fog, so the fog apply
                                   // evaluates it once for both (vol_apply.fs.glsl)
    int   farFieldSteps = 4;      // ground samples along the far segment. Each sub-segment between them is
                                   // solved exactly, so this sets how finely terrain-follow tracks the
                                   // ground, and low counts smooth it rather than adding noise
    float slicePower = 1.0f;       // froxel Z distribution exponent: 1 = plain exponential slices, < 1
                                   // shifts Z resolution from near to far (worth ~0.7-0.85 at long ranges)
    float terrainShadowDist = 512.0f; // froxels beyond this distance sun-shadow by marching the terrain
                                   // height map instead of TLAS rays / cascade taps (both run out of data
                                   // at distance - TLAS is range-bounded); needs the terrain fog map
    float regionStrength = 1.0f;   // how much the baked regional fog fields (terrain data map channel B:
                                   // thickness + height-falloff mul, Procedural's sampleFogThickness /
                                   // sampleFogHeightFalloff) modulate the height fog: 0.01 = near uniform fog,
                                   // 1 = fully region-driven
    float shaftBoost = 10.0f;        // non-physical gain on the underwater sun in-scatter (fog only, not
                                    // surfaces): water scatters little at fog densities, so physically
                                    // correct shafts are faint - this makes them readable. 1 = physical.
    float causticStrength = 1.5f;   // underwater caustic focus (fold-Jacobian light pattern on submerged
                                    // surfaces + fog shafts; underwater_light.inc.glsl): >= 0.05, > 1
                                    // exaggerated. Beer-Lambert depth absorption is separate (Ocean/Absorption).
    float causticDepthFade = 0.25f; // caustic contrast decay with depth (1/m) - approximates defocus;
                                    // higher = the pattern washes out closer to the surface
    float causticShoreFade = 1.0f;  // caustic contrast ramps in over this much water depth (m), so the
                                    // pattern dissolves at the terrain-waterline intersection; >= 0.01
    float underwaterDensity = 1.5f; // multiplier on the global density at/below the LOCAL water surface
                                    // (terrain data map water level; always-on murk, immune to regional
                                    // thickness): thick murk under thin morning haze, or 0 to disable
    float inlandUnderwaterDensity = 5.0f;
    float riverUnderwaterScale = 2.0f; // x the above under a river's surface (shallow: the froxels hold little of it) // the same under a lake's or river's surface (the inland water map)
    float underwaterWaveOffset = 0.25f; // lowers the underwater fog boundary (the local water surface, the live
                                    // wave displacement on top) by this x the deepest live wave trough (m per
                                    // m): the fog's coarse froxels miss steep waves' troughs, and the murk
                                    // peeked through them - more so the higher the sea
    float noiseScale = 0.08f;      // density noise frequency (1/m)
    float noiseStrength = 0.5f;    // 0 = uniform fog, 1 = fully modulated (dusty wisps)
    // (The noise drifts with the shared wind, "Sky/Wind".)
    float temporalBlend = 0.8f;    // history blend weight (jittered Z integration)
    bool  lightShadows = true;     // shadow ray per froxel per grid light (expensive)
    int   sunRays = 1;             // sun shadow rays per froxel (RT sun mode); main perf knob
    float sunSoftness = 0.02f;     // shadow ray cone half-angle (rad); softens + decorrelates the rays
    bool  spatialFilter = true;    // 3x3 tent on the scatter grid in the integrate pass
    bool  giAmbient = true;        // GI probe ambient (off = analytic sky only, cheaper)
};

// Exposure + tonemapping, applied in the composite pass (the HDR -> display mapping) - the
// TweakPanel's "Post" category. Exposure, tonemapper and auto exposure are baked into the composite push
// constants: the Renderer's listener re-records.
export struct PostParams
{
    float exposureEV = 0.0f; // exposure in stops; manual exposure, or exposure compensation in auto mode
    int   tonemapper = 4;    // 0 = off (legacy raw clip), 1 = Reinhard, 2 = ACES, 3 = AgX, 4 = AgX Punchy
    float agxPunchContrast = 1.3f;    // AgX Punchy: the power on the display-space curve (Blender's look: 1.35)
    float agxPunchSaturation = 1.0f; // AgX Punchy: the saturation around the luma (Blender's look: 1.4)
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
    bool enabled = true;        // master: builds BLAS/TLAS and drives RTAO + all ray-traced shadows.
                                // Off -> no acceleration structures built at all (sun falls back to PCSS
                                // cascades, lights unshadowed, RTAO + GI off). Diagnostic A/B switch.
    bool giEnabled = true;      // GI probe clear/trace + probe indirect contribution (needs enabled)
    bool rtSunShadow = false;   // sun shadows from TLAS ray queries instead of PCSS cascades (A/B tweak)
    int  sunShadowRays = 5;     // RT sun shadow rays per pixel
    bool rtLightShadows = true; // ray-traced shadows for punctual/area/tube lights
    bool rtSkyRadiance = true;  // ray-traced sky visibility for the sky radiance light (GI probe trace)
    int  blasLodLevel = 0;      // LOD level whose geometry backs a chain's single shared BLAS (clamped per
                                // chain; rays don't need per-level fidelity). Applied when containers load.
    bool blasCompaction = true; // copy-compact static BLASes after build (~30-50% of their memory back);
                                // applies to BLASes built after a change
    bool effectiveSunShadow() const { return enabled && rtSunShadow; }
    bool effectiveLightShadows() const { return enabled && rtLightShadows; }
};

// The clustered light grid's distance LOD (LightGridComputePipeline::build, on the CPU): each
// occupied GRID_SIZE^3 grid is split into cells of `cellSize` world units, picked per grid from its
// view distance:
//   level    = floor(pow(max(dist - lodStart, 0) / lodStep, lodPower))
//   cellSize = clamp(minCell << level, minCell, maxCell)
// so cells start at minCell and double every "step" of the curve; lodPower 0.5 gives a sqrt ramp,
// 1 a linear one. minCell == maxCell pins one resolution everywhere. Read every frame: a change takes
// effect at once. THE DEFAULTS FOLLOW THE GAME'S LIGHTS (reaches of 4 - 46 m, most 8 - 25 m): 64 m
// grids, 2 m cells near the camera (32^3 cells: a grid's centre is up to 55 m away while the camera is
// in it, so the start is 48 m), 4 m and then 8 m cells further out.
export struct LightGridParams
{
    float lodStart = 48.0f; // m: no coarsening inside this distance (of a grid's centre)
    float lodStep = 32.0f;  // m: the curve's unit distance (one doubling at lodPower 1)
    float lodPower = 0.5f;  // curve exponent on (dist - start) / step
    int   minCellLog2 = 1;  // finest cell size = 2^n world units (1 = 2 m: 32 cells per axis of the 64 m grid)
    int   maxCellLog2 = 3;  // coarsest cell size = 2^n world units (6 = 64 = one cell per grid)
    // A light spanning more cells than this inside ONE grid becomes that grid's LARGE light (one
    // entry, evaluated by every pixel in the grid) instead of a per-cell candidate: it bounds the
    // candidate list every cell of a full-res grid loops, and the header entry is one uint16. At the
    // default (a whole 2 m grid) only the reach decides: a light over half a grid (32 m) is large.
    int   cellBudget = 32768;
    // Forward-pass lighting debug overlay (computeLitColor, instanced_indirect_lit.inc.glsl), BAKED as
    // the LIGHT_GRID_DEBUG define on the lit fragment variants (a change reloads the static mesh
    // pipeline; every debug branch folds away at 0): 0 off, 1 light grid cells (random colour per
    // grid), 2 per-cell light count heat (green -> red at the cell cap, magenta = the cell's hash
    // lookup missed), 3 light ranges (blue per covering light).
    int   debugMode = 0;
};

export struct RTAOParams
{
    bool  enabled = true;
    int   rays = 6; //1;
    float radius = 1.0f;
    float power = 1.5f;
    float intensity = 1.0f;
    float fadeStart = 100.0f;  // distance (m) from the SCENE FOCUS (Renderer::setSceneFocus - the player in game
                               // mode; the ground under the camera when unset) where AO begins to fade out
    float maxDistance = 120.0f; // focus distance at which AO is fully gone (trace early-out); >= 1
    float normalBias = 0.02f;    // constant ray-origin offset along the surface normal (m)
    float distanceBias = 0.001f; // ray-origin offset toward the camera per meter of view distance: absorbs
                                 // the depth-reconstruction error (grows with distance, lies along the view
                                 // ray) that caused self-hit banding on distant sloped terrain
    float maxHistory = 0.77; //0.99f;
    int   blurRadius = 2; //0;
    bool  alphaTest = false; // ray-test alpha-masked geometry (vegetation) instead of treating it as solid
};

export struct TAAParams
{
    bool  taaEnabled = true;
    float taaFeedback = 0.9f;
    // History weight cap on OCEAN pixels: waves animate but the reprojection is camera-only (no motion
    // vectors), so full-weight history blurs the specular sparkle away. Lower = crisper, shimmerier water.
    float taaOceanFeedback = 0.2f;
};

// DLSS Super Resolution through Streamline ("Post/DLSS" tweaks; RendererVK:Streamline, DlssPipeline). Any mode
// but Off REPLACES TAA (desktop only). The mode sets the render resolution: a change re-creates the render-size
// targets (the Renderer's listener), so the mode tweak waits for the GPU.
export struct DlssParams
{
    int mode = 2;           // Streamline::DlssMode: Off, DLAA, Quality (default), Balanced, Performance, Ultra Performance
    // 0 = the DLSS default for the mode, else J / K / L / M. Default M: DLAA's own default (K) smeared the trees'
    // alpha-tested foliage under camera rotation, L / M do not, and M is closer to K's cost (sl_dlss.h).
    int preset = 4;
    bool mipBias = true;    // negative texture LOD bias by the render scale (log2(render / output))
    // DLSS's current-colour bias on ocean pixels (no motion vectors on the waves): 1 = no history there. The
    // default matches TAA's "Ocean feedback" 0.2 history weight.
    float oceanBias = 0.8f;
    // Streamline's verbose log level (into the engine log, no file); SL reads it at slInit, so it applies at the next start.
    bool verboseLog = false;
};

// Motion blur ("Post/Motion blur" tweaks; MotionBlurPipeline). The blur is the motion over the EXPOSURE, a
// shutter fraction of the frame: physically, a higher frame rate blurs less.
export struct MotionBlurParams
{
    bool  enabled = true;
    float shutter = 0.5f;     // exposure / frame time (0.5 = a 180 degree shutter; > 1 exaggerates)
    float maxRadius = 24.0f;  // px (the blur is at most twice this); capped at RendererVKLayout::MOTION_BLUR_TILE
    float cameraScale = 1.0f; // the camera's share of the blur (0 = moving objects only)
    int   samples = 12;       // gather samples per blurred pixel
};

// Bloom ("Post/Bloom" tweaks; BloomPipeline). With a threshold (> 0) only the light above it, in EXPOSED units,
// goes into the blur, which is then ADDED: dark and mid tones never blur. Threshold 0 = the physical, energy-
// conserving mix(scene, blur, intensity), where every pixel spreads a share (keep the intensity small then).
export struct BloomParams
{
    bool  enabled = true;
    float intensity = 0.3f;  // the blur's weight (additive with a threshold, the mix share without)
    float threshold = 1.0f;  // exposed brightness where the glow starts (1 = display white); 0 = no threshold
    float knee = 0.5f;       // the soft ramp's half width around the threshold (exposed units)
    float radius = 0.75f;    // level weights 2^(k (2 radius - 1)): 0.5 = equal, higher = wider glow, less haze
    int   levels = 6;        // mip levels of the chain (each doubles the reach); BloomPipeline::MAX_LEVELS at most
};

// Mesh LOD chains (authored "LodN_*" meshes and/or meshopt-generated) - the TweakPanel's "LOD" category.
// Selection runs per instance at renderNode time; generate/generateLevels/minIndices are read at
// ObjectContainer load, so they only affect containers loaded after a change.
export struct MeshLodParams
{
    bool  enabled = true;         // per-instance LOD selection (off = everything renders LOD0)
    float maxErrorPixels = 0.33f;  // screen-space error budget: coarsest level whose geometric deviation projects below this is used (generated chains carry per-level meshopt errors)
    float fullResPixels = 256.0f; // FALLBACK metric for chains without error data (authored LodN_): projected diameter (px) above which LOD0 is used; each halving drops one level
    int   bias = 0;               // coarseness bias: doubles the error budget per step (fallback: levels added)
    float hysteresis = 0.25f;     // switch dead-band: fraction of the error budget (fallback: fraction of a level) a change must overshoot before switching
    int   forceLod = -1;          // >= 0: clamp every LOD instance to this level (debug)
    bool  generate = true;        // meshopt-generate chains for static meshes without authored LODs
    int   generateLevels = 4;     // max generated levels beyond LOD0
    float generateReduction = 0.5f; // index-count factor per generated level (0.25 = quarter the triangles)
    int   minIndices = 32;        // don't generate for meshes below this index count
};

// The TweakPanel's "Particles" category: the GPU particle sim's own knobs plus the weather inputs the
// Renderer folds into the per-frame UBO (u_particles, u_weather's rain occlusion). All live -
// the particle stage's primary CB re-records every frame, so none of them needs a listener.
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

    // The volumes blow in the shared wind ("Sky/Wind"); these are the rain's own sheets on top. A storm: wind speed 15,
    // gust strength 8, sheet contrast 0.7, sheet drift 6.
    float windSheetContrast = 0.5f; // [0,1] alpha density bands sweeping through
    float windSheetSize = 50.0f;    // m
    float windSheetDrift = 5.0f;    // m/s the fields travel along the wind direction on top of half the wind speed
};

// The TweakPanel's "Ocean" spray knobs - the ocean spray step (ocean_spray.cs.glsl) is the particle GPU
// spawn path's first producer, so these ride the UBO (oceanSpray0/1/2) rather than OceanParams, which
// Procedural::OceanGenerator overwrites wholesale every frame. MODEL units, like the ocean tweaks: the UBO
// build applies OceanParams::worldScale.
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

// "Ocean/Wake": THE WAKE FIELD (OceanSimulationPipeline's wake step, ocean_wake.cs.glsl): the waves and the depression that
// the frame's disturbers (Renderer::addDisturber: bodies in the water) make in the water surface. WORLD metres and real
// gravity, not the ocean's model units: the bodies are the world's.
export struct OceanWakeParams
{
    bool  enabled = true;
    float texel = 0.2f;        // m: level 0's texel; x 4 per level, 512^2 texels each (102 m / 410 m / 1.6 km windows)
    float strength = 1.5f;     // scale on the water a moving body pushes aside (its waves' height)
    float maxHeight = 3.0f;    // m: a level's waves are soft-limited to this
    float speed = 1.0f;        // scale on the waves' speed at rest (1 = a deep-water wave 8 texels long, per level)
    // THE WAVE FRONT of a fast body: a level's wave speed rises to the body's speed x the sine of this, so its bow wave
    // leaves it as a V of this half angle at any speed (at the levels' own speed a fast ship's waves stay on its track).
    float frontAngle = 60.0f;  // deg
    float damping = 0.07f;     // the share of a wave's height lost per wavelength it travels
    float press = 1.0f;        // 0..1: how much of a hull's volume under the surface shows as a depression
    float foam = 0.7f;         // 0..1: the most foam the churned water leaves in the ocean's foam field (less = gone sooner)
    float foamRate = 0.05f;    // foam amount per m/s of water pushed up
    float foamSlope = 0.08f;   // the wave front's slope from which its crest foams
    float linger = 50.0f;      // s after the last body left the water: then the simulation stops
};

// Forcefield bubbles (Force library / ForceFieldPipeline / force_*.glsl). The Force library registers
// these tweaks (TweakPanel "Force" categories, Settings::registerForce) and hands the struct to
// Renderer::setForceFieldParams every frame, like OceanParams; the values are UBO-driven, so all of them are live.
export struct ForceFieldParams
{
    bool enabled = true;             // gates the shell draw + force compute passes
    // LIVE team count (2..MAX_FORCE_TEAMS), a GAME-MODE setting (ForceSystem::setNumTeams - co-op
    // runs 2), not a tweak: changing it recompiles the force shaders (NUM_FORCE_TEAMS define) and
    // remakes the team-sized bake volume/buffers, so per-sample cost and memory fit the mode
    // instead of always paying for 8 teams. MAX_FORCE_TEAMS stays the CAP: the UBO color array
    // size and the "outside every bubble" sentinel.
    uint32 numTeams = 8;
    // HALF-RES union march (rebuild-class toggle, the useGrid pattern): the march + interval
    // targets run at swapchain/2 and a depth-aware upsample blends into scene color; OFF = the
    // march draws directly into scene color at full res and NO march target exists.
    bool unionHalfRes = true;
    // Static per-pixel march-phase jitter (rebuild-class: compiled out of force_union.fs when
    // off): turns step banding into spatial noise so larger "Union step (m)" stays presentable.
    bool unionJitter = false;
    float isoThreshold = 0.01f;      // field strength where an uncontested bubble surface sits
    int marchSteps = 10;             // ray-march steps through a shell proxy's ray interval
    bool useGrid = true;             // hash-grid candidate gathering; off = brute-force scan of every
                                     // emitter per evaluation (small scenes / A-B correctness check).
                                     // Toggling rebuilds the force pipelines (FORCE_GRID define)
    float forceGain = 5.0f;          // scale on the read-back per-emitter applied forces
    float shellAlpha = 0.5f;         // base shell opacity (rim-weighted in the shader)
    float interiorAlpha = 0.0f;      // shell opacity floor when seen from INSIDE the bubble (the rim
                                     // math reads near-zero head-on from within; this keeps the dome visible)
    float backfaceAlpha = 1.0f;      // visibility of the far/inner shell surface seen from OUTSIDE,
                                     // composited behind the front surface (0 = single-surface shell)
    float rimPower = 3.0f;           // fresnel rim exponent
    float rimIntensity = 1.5f;       // rim emissive gain
    float contactGlowIntensity = 0.33f; // seam glow where opposing bubbles press (equal-field zone)
    float contactGlowWidth = 0.15f;    // opposing/own field ratio band that reads as contact
    float contactWallAlpha = 0.5f;     // visibility of the interior equilibrium WALL between two
                                       // pressed opposing bubbles (0 = only the outer seam glows)
    bool logTierDebug = false;         // DEBUG: log each drawable's reach/visible radius/tier once a second
    bool densityView = false;          // DEBUG: draw bubbles as a heatmap of the strongest field along
                                       // the view ray instead of the shell (tip power/merging readout);
                                       // white contour marks the iso threshold
    float densityRange = 2.0f;         // field value that maps to the heatmap's white end
    float junctionSmoothing = 0.5f;    // smooth-max width (fraction of iso) rounding the crease where
                                       // shells meet the wall: continuous normals kill the junction
                                       // jaggies; 0 = hard crease. Queries use the same function, so
                                       // the gameplay inside-test always matches the drawn surface
    float geoGlowDistance = 0.5f;      // glow band where the shell intersects scene geometry (m)
    // SHELL CULLING/LOD (desktop; VR skips the cull - the center frustum is the wrong eye's):
    float minShellPixels = 3.0f;       // a shell whose projected proxy radius is under this skips
                                       // the DRAW entirely (its field/readbacks stay live); 0 = off
    float shellFullResPixels = 160.0f; // projected radius at/above which the march runs the full
                                       // "March steps"; smaller shells taper linearly (floor 8)
    float sampledShellRadius = 18.0f;  // emitters whose VISIBLE bubble radius (forceEmitterVisibleRadius,
                                       // not authored reach) is >= this march the BAKED shell volume
                                       // (two trilinear taps/sample) instead of the analytic
                                       // candidate loop - hits/normals/shading stay analytic.
                                       // >= 1. Small bubbles stay analytic: the fixed-size
                                       // volume's resolution cannot resolve them
    float shellVolumeViewMargin = 10.0f; // the sampled-tier volume's fit is CLIPPED to the camera's
                                       // ground-band view footprint plus this margin (m), so its
                                       // fixed texel grid follows the zoom, not the spread of every
                                       // large bubble; 0 = the unbounded union (old behaviour)
    // UNION MARCH (desktop): the ANALYTIC tier renders as ONE march per pixel - the small proxies
    // only rasterize their ray intervals (MIN-blend), a fullscreen pass marches the per-pixel
    // union once. Kills the overdraw term where small bubbles stack. Off = per-proxy marches (A/B).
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

// Diffuse GI probe clipmap shape (RendererVK GIProbePipeline; see "GI" in RendererVK's Layout.ixx). The GI_* sizing
// values are injected into EVERY shader compile (Shader.cpp buildLayoutPreamble) as #defines, so a change makes the
// Renderer's listener wait for the GPU, re-allocate the SH buffer (or only the volume) and reload every shader.
export struct GiGridConfig
{
    int numCascades = 8;                    // nested clipmap levels (1..8)
    int dimLog2X = 4, dimLog2Y = 4, dimLog2Z = 4;// probes per axis per cascade as log2 (2..6 = 4..64): power of two for the toroidal mask
    float focusOffsetY = 2.0f;              // metres added to the scene focus before centring the grids (> 0 = more probes above the ground than below)
    // The IRRADIANCE VOLUME (GIProbePipeline::recordVolumeBake, gi_volume_bake.cs.glsl): per frame, the probe
    // field is baked into one set of 3D textures per cascade, visibility-weighted at every voxel centre, and
    // the forward lit shaders read it with hardware trilinear filtering instead of looping over 8 probes.
    // volumeRes = voxels per probe spacing per axis (1 or 2, a power of two for the toroidal mask).
    bool volume = true;
    int  volumeRes = 2;

    uint32 dimX() const { return 1u << dimLog2X; }
    uint32 dimY() const { return 1u << dimLog2Y; }
    uint32 dimZ() const { return 1u << dimLog2Z; }
    uint32 probesPerCascade() const { return dimX() * dimY() * dimZ(); } // a multiple of 64 (every dim >= 4): the trace's sky workgroup relies on it
    uint32 probesTotal() const { return (uint32)numCascades * probesPerCascade(); }
    uint32 traceThreads() const { return probesTotal() + 64; }            // one invocation per probe + one workgroup projecting the sky SH
    uint32 volumeDimX() const { return dimX() * (uint32)volumeRes; }
    uint32 volumeDimY() const { return dimY() * (uint32)volumeRes; }
    uint32 volumeDimZ() const { return dimZ() * (uint32)volumeRes; }
};

// The "GI" tweaks (GIProbePipeline). The trace knobs and the visibility knobs ride the UBO (u_rt_gi*); the debug
// colour mode and radius are push constants of the CACHED debug secondary (a change re-records).
export struct GiSettings
{
    GiGridConfig grid;

    int raysPerProbe = 17;           // gather rays per probe per visit
    float updateIntervalMult = 16.0f; // global factor of a wave's update interval: frames = max(1, this x the priority factor),
                                     // so it is the interval AT "GI/Priority Distance" and close blocks cancel it (fresh probes always trace)
    float temporalAlpha = 0.025f;    // blend toward freshly traced irradiance per frame AT 60 FPS (rescaled by the wall delta, see getTraceParams0)
    float maxRayDist = 8.0f;         // gather ray max distance (world units)
    // SUN / SKY RESCALE: probes store their sun and sky parts divided by the light levels of each visit, and the volume bake
    // multiplies them by the levels again, so a global brightness change (dawn, dusk) reaches every probe at once. The
    // bake re-bakes EVERY voxel when the levels moved more than this fraction of their sum since the last full bake.
    float rescaleStep = 0.02f;
    float strength = 1.0f;           // multiplier on the sampled probe irradiance at shading time
    float tlasRange = 4096.0f;       // TLAS instance range bound around the camera (origin distance) - "RT/TLAS Range"

    // Update priority (gi_probe.inc.glsl giWavePriority, one factor of giWaveUpdateInterval): a wave's interval is multiplied by
    // (focus distance / priorityDist) ^ falloff / viewBoost - NO bounds: a close wave's factor < 1 cancels the
    // interval multiplier, and the far field has no cap. viewBoost = frustumWeight for a wave IN the view
    // frustum (its interval divides by it), fading to 1 over priorityDist metres outside it.
    // Defaults (first-person scene, focus = camera, interval mult 16, falloff 3, weight 5): in view the
    // interval is 16 x (d / 10)^3 / 5 frames - every frame within ~8.5 m, 3 at 10 m, 25 at 20 m, 400 at
    // 50 m; out of view, 5x that. A steep curve: all the rays go to what is near the focus.
    float priorityDist = 8.0f;          // focus distance (m) of the nominal rate (factor 1) for a wave OUT of view; the falloff curve pivots here
    float priorityFalloff = 1.5f;       // exponent on (distance / priorityDist): 1 = linear, 2 = quadratic (far field all but stops), 0.5 = gentle, 0 = no distance term
    float priorityFrustumWeight = 5.0f; // a wave IN the view frustum has its interval divided by this (1 = the frustum is ignored)

    // SH-L1 depth visibility (Chebyshev) lookup tuning. Three knobs, each with its own job: the mean scale
    // moves the occlusion THRESHOLD, the variance floor is the MINIMUM edge softness (the measured variance
    // widens it where the depth really spreads - sideways past a wall), the weight floor is the leak level /
    // the all-occluded fallback. The exponent is fixed (GI_VIS_CHEB_POWER = 2 in gi_probe.inc.glsl): near the
    // threshold it only rescales the floor (weight ~ 1 - p (delta / sigma)^2), and the weight floor cuts the
    // tail it shapes. An additive mean bias was tried and removed: the same effect as the scale or the floor.
    float visVarianceFloor = 0.35f;  // min std-dev as a fraction of the cascade's probe spacing: covers the L1 mean's error
                                     // toward a wall (0.15 .. 0.4 spacings); below ~0.25 the ray jitter moves the edge (flicker)
    float visWeightFloor = 0.01f;    // occluded probes keep this much weight (0 = hard cutoff, noisy when all 8 are occluded)
    float visMeanScale = 1.2f;       // scales the reconstructed depth (mean AND, by its square, the second moment, so the
                                     // variance stays consistent) before the Chebyshev test: > 1 widens each probe's visible
                                     // footprint. A wall at distance m reads as scale x m, so points up to (scale - 1) x m
                                     // BEHIND it keep full weight: the leak depth

    // Debug probes (also driven by the testbed's P / O keys)
    bool  debugEnabled = false; // a per-frame stage flag (no re-record)
    int   debugMode = 0;        // 0 = irradiance, 1 = cascade/LOD, 2 = update priority, 3 = relocation / backface, 4 = visibility
    float debugRadius = 0.12f;  // cube half-extent as a fraction of sqrt(spacing)
};

// Texture mip streaming ("Texture Streaming"; RendererVK TextureStreamer). Read every frame.
export struct TextureStreamingSettings
{
    int  budgetMB = 512;
    bool enabled = true;
    int  tailMaxDim = 128;
    int  maxOpsInFlight = 4;
    float maxMBPerFrame = 24.0f;   // issued read volume per frame; keeps stream-ins well under the staging buffer
    bool gpuMipCopies = true;      // copy surviving mips old->new on the GPU (demotions skip the disk entirely)
    bool debugRewriteAllSlots = false;
    float mipBias = 0.0f;          // global quality knob: +1 = one mip level coarser everywhere
    float texelRatio = 1.0f;       // texels wanted per projected pixel (tiling textures want > 1)
    int  demoteHysteresisFrames = 60;
    int  decayFrames = 120;        // unseen for this long -> desire only the tail
};

// Mesh data streaming ("Mesh Streaming"; RendererVK MeshStreamer). Read every frame.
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
    bool vsync = true;               // "Time/VSync": FIFO present (Time's stable-dt snap relies on it); a change re-creates the swapchain
    bool logPipelineStats = false;   // "Renderer/Log pipeline stats": F5 re-creates the pipelines with it
    // "Renderer/GPU crash diagnostics (restart)": with the Aftermath DLL, the device is made with VK_NV_device_diagnostics_config
    // (shader debug info + resource tracking): a GPU crash dump then maps the faulting instruction to its GLSL line and says
    // whether the address was a freed resource. Off by default (a little driver overhead). Saved, read at device creation.
    bool gpuCrashDiagnostics = false;
    // "Renderer/Label static mesh draws": a debug label around each draw group of the "Static meshes" stage (Nsight's
    // sub-ranges: StaticMeshGraphicsPipeline::record). Off by default: the labels sit in a cached secondary. Re-records.
    bool labelStaticMeshDraws = false;
    // "Renderer/Overlap compute": independent compute passes share their barriers so they run side by side (the primary
    // is re-recorded every frame: takes effect at once). Off: each pass on its own, with its own GPU timing scope.
    bool overlapCompute = true;
    bool wireframe = false;          // "Editor/Wireframe": baked polygon mode of the scene variants (reload + re-record)
    bool freezeSceneFocus = false;   // "Editor/Freeze scene focus": u_sceneFocus holds the point it had when switched on
    int  anisotropyLevel = 2;        // "Renderer/Textures/Anisotropy" index: 0 = off, else 2^level (2 = 4x); a change re-creates the scene sampler
    bool decals = true;              // "Decals/Enabled"
    bool terrainWetDiffusion = true; // "Terrain/Water/Diffusion on": the WET_DIFFUSION define of the wetness compute (reload + re-record)
};

} // extern "C++"

// The registration, one function per struct. Run them in this order (the TweakPanel lists a category in
// registration order): Sky, Wind, Shadow, Foliage, FarTree, Rock, Grass, Fog, Clouds, RT, RTAO, TAA, Dlss,
// MotionBlur, Bloom, Post, MeshLod, LightGrid, Renderer, Gi, Particles, OceanSpray, MeshStreaming, TextureStreaming.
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
