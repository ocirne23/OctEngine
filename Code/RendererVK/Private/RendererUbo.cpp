module;

#include "ImguiGmf.h"

module RendererVK;

import RendererVK.fwd;

import Core;
import Core.fwd;
import Core.glm;
import Core.Window;
import Core.Frustum;
import Core.imgui;
import Core.Camera;
import Settings;
import Settings.Tweaks;
import Core.Time;
import Core.Log;

import File;

import :RenderNode;
import :VK;
import :GpuProfiler;
import :Device;
import :Allocator;
import :StagingManager;
import :TextureManager;
import :TextureStreamer;
import :MeshStreamer;
import :MeshDataManager;
import :glslang;
import :Layout;
import :ObjectContainer;
import :LightingUtils;
import :UboBlock;

OC_FWD_ATTACH_BEGIN

// The values both a lockable entry and the live build (or two entries) read: one definition, so they cannot drift.
namespace
{
    // Earth sea-level scattering coefficients, scaled by the atmosphere tweaks.
    glm::vec3 skyBetaRayleigh(const SkyParams& sky) { return glm::vec3(5.802e-6f, 13.558e-6f, 33.1e-6f) * sky.rayleighScatter; }
    // The haze: x "Humidity"'s growth. The water the particles take up only scatters, so the extinction / scattering ratio
    // ("Haze extinction": the dry particles' absorption) goes toward 1 as the haze grows.
    float skyBetaMie(const SkyParams& sky) { return 3.996e-6f * sky.mieScatter * sky.humidityHazeScale(); }
    float skyMieExtinction(const SkyParams& sky) { return 1.0f + (glm::max(sky.mieExtinction, 1.0f) - 1.0f) / sky.humidityHazeScale(); }
    float skyHazeBackground(const SkyParams& sky) { return glm::clamp(sky.hazeBackground, 0.0f, 0.5f); }
    glm::vec3 skyMoonDirection(const SkyParams& sky) { return glm::normalize(sky.moonDirection); }
    float skyMoonCos(const SkyParams& sky) { return cosf(glm::radians(sky.moonSizeDeg)); }
    // The sun direction and the up axis as the shaders get them: unit vectors (the shaders never normalize them).
    glm::vec3 skySunDirection(const SkyParams& sky) { return glm::normalize(sky.sunDirection); }
    glm::vec3 skyUpAxis(const SkyParams& sky) { return glm::normalize(sky.up); }
    float skySunVisible(const SkyParams& sky)
    {
        return sunVisibleFraction(skySunDirection(sky), skyMoonDirection(sky), sky.sunAngularCos, skyMoonCos(sky), sky.sunGlow);
    }
    // The Sky Radiance the shaders see: x 1 by day, x "Night sky radiance" with the sun down (a smooth step over the sun's
    // height, from just below the horizon to ~15 degrees up) - only while the sun cycle runs.
    glm::vec3 skyRadianceNow(const SkyParams& sky)
    {
        const glm::vec3 radiance = sky.skyRadianceColor * sky.skyRadianceIntensity;
        if (!sky.sunCycle)
            return radiance;
        const float day = glm::smoothstep(-0.1f, 0.25f, skySunDirection(sky).y);
        return radiance * glm::mix(glm::clamp(sky.nightSkyRadiance, 0.0f, 1.0f), 1.0f, day);
    }
    // sqrt(1 - cos^2) of a disc's angular radius, floored as the sky shader did (sky.fs.glsl's disc-local uv divides by it).
    float discSin(float cosAngle, float floorSq) { return std::sqrt(glm::max(1.0f - cosAngle * cosAngle, floorSq)); }

    // The cloud noise periods (m, double: the live wind / evolve offsets wrap by them).
    double cloudWeatherPeriod(const CloudParams& c) { return glm::max((double)c.weatherSizeKm, 1.0) * 1000.0; }
    double cloudBasePeriod(const CloudParams& c) { return cloudWeatherPeriod(c) / glm::max(c.baseRepeats, 1); }
    double cloudDetailPeriod(const CloudParams& c) { return cloudBasePeriod(c) / glm::max(c.detailRepeats, 1); }
    double cloudMacroPeriod(const CloudParams& c) { return glm::max((double)c.macroSizeKm, 10.0) * 1000.0; }
    // "Seed": a fixed offset into the noise fields, [0, 1) of a period per axis (0 = no offset). x / y the noise origin
    // (in weather periods: the base and detail tile inside it), z the detail drift.
    glm::dvec3 cloudSeedOffset(const CloudParams& c)
    {
        if (c.seed == 0)
            return glm::dvec3(0.0);
        auto unit = [](uint32 h)
        {
            h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
            return (double)(h >> 8) / 16777216.0;
        };
        const uint32 s = (uint32)c.seed * 0x9E3779B1u;
        return glm::dvec3(unit(s), unit(s ^ 0x68E31DA4u), unit(s ^ 0xB5297A4Du));
    }
    // The main layer's band, the upper layer's, and the SHELL = their union (what the march, the shadow map and the
    // height-in-shell lighting cover).
    float cloudMainBottom(const CloudParams& c) { return glm::max(c.bottom, 0.0f); }
    float cloudMainTop(const CloudParams& c) { return glm::max(c.top, cloudMainBottom(c) + 100.0f); }
    // The main layer's REACH: its band widened by the vortex bottom / top offsets (the band's edges move by up to those
    // near the eye; the shader keeps it CLOUD_VORTEX_MIN_THICKNESS = 100 m thick at least), what the marches cover. The
    // density keeps the band itself.
    float cloudVortexBottomOffset(const CloudParams& c) { return c.vortexEnabled ? glm::clamp(c.vortexBottomOffset, -3000.0f, 3000.0f) : 0.0f; }
    float cloudVortexTopOffset(const CloudParams& c) { return c.vortexEnabled ? glm::clamp(c.vortexTopOffset, -3000.0f, 3000.0f) : 0.0f; }
    float cloudMainReachBottom(const CloudParams& c) { return glm::max(cloudMainBottom(c) + glm::min(cloudVortexBottomOffset(c), 0.0f), 0.0f); }
    float cloudMainReachTop(const CloudParams& c)
    {
        return glm::max(cloudMainTop(c) + glm::max(cloudVortexTopOffset(c), 0.0f), cloudMainBottom(c) + glm::max(cloudVortexBottomOffset(c), 0.0f) + 100.0f);
    }
    float cloudUpperBottom(const CloudParams& c) { return glm::max(c.upperBottom, 0.0f); }
    float cloudUpperTop(const CloudParams& c) { return glm::max(c.upperTop, cloudUpperBottom(c) + 50.0f); }
    bool cloudUpperOn(const CloudParams& c) { return c.upperEnabled; } // density and coverage are >= 0.01 (the tweak mins)
    float cloudShellBottom(const CloudParams& c) { return cloudUpperOn(c) ? glm::min(cloudMainReachBottom(c), cloudUpperBottom(c)) : cloudMainReachBottom(c); }
    float cloudShellTop(const CloudParams& c) { return cloudUpperOn(c) ? glm::max(cloudMainReachTop(c), cloudUpperTop(c)) : cloudMainReachTop(c); }
    // The coverage in use: "Coverage" + its day variation, or the game's override (CloudParams::coverageNow), at least
    // "Weather/Storm cloud cover" x the precipitation (rain and snow come from a closed sky).
    float cloudCoverage(const CloudParams& c)
    {
        const WeatherSettings& w = Globals::settings.weather;
        const float storm = glm::clamp(w.precipitation, 0.0f, 1.0f) * glm::clamp(w.stormCloudCover, 0.0f, 1.0f);
        return glm::max(c.coverageNow(Globals::settings.sky), storm);
    }
    // The vortex's radii (m, the tweak mins): the reach always holds the eye, the eyewall and room for the bands.
    float cloudVortexEye(const CloudParams& c) { return glm::max(c.vortexEyeRadiusKm, 0.05f) * 1000.0f; }
    // The eye as the shader cuts it: x the LIVE "Eye size scale" (the hole grows), 10 m at least. The outer radius keeps the unscaled eye.
    float cloudVortexEyeScaled(const CloudParams& c) { return glm::max(cloudVortexEye(c) * glm::clamp(c.vortexEyeScale, 0.0f, 1.0f), 10.0f); }
    float cloudVortexWallWidth(const CloudParams& c) { return glm::max(c.vortexEyewallWidthKm, 0.05f) * 1000.0f; }
    float cloudVortexOuterRadius(const CloudParams& c) { return glm::max(glm::max(c.vortexFalloffKm, 1.0f) * 1000.0f, cloudVortexEye(c) + 4.0f * cloudVortexWallWidth(c)); }
    float cloudVortexArms(const CloudParams& c) { return (float)glm::clamp(c.vortexArms, 1, 8); }
    float cloudVortexHand(const CloudParams& c) { return c.vortexReverse ? -1.0f : 1.0f; }

    // The effective RT sun shadow: with RT off (or RT-sun off) the PCSS cascades supply the sun shadow.
    bool rtSunShadowActive(const RTParams& rt) { return rt.enabled && rt.rtSunShadow; }

    glm::vec3 srgbToLinear(const glm::vec3& srgb) { return glm::pow(glm::clamp(srgb, glm::vec3(0.0f), glm::vec3(1.0f)), glm::vec3(2.2f)); }
    float grassLod2Distance(const GrassParams& g) { return glm::max(g.lod2Distance, g.lod1Distance); }

    // THE TUFTS per patch: the blades / "Blades per tuft" (at least 1); the most blades a tuft holds.
    int grassTufts(const GrassParams& g)
    {
        const int blades = glm::clamp(g.bladesPerPatch, 1, (int)RendererVKLayout::GRASS_MAX_BLADES);
        return glm::max((int)glm::round((float)blades / (float)glm::max(g.bladesPerTuft, 1)), 1);
    }
    int grassTuftMembers(const GrassParams& g)
    {
        const int blades = glm::clamp(g.bladesPerPatch, 1, (int)RendererVKLayout::GRASS_MAX_BLADES);
        return (blades + grassTufts(g) - 1) / grassTufts(g);
    }

    // THE GRASS TYPES as the layer the canopy, the far tier and the cull see: the share-weighted MEAN height, width and
    // tint (x brightness, linear), and the tallest a blade can get (x "Height", a seed stalk's x "Seed stalks/Height").
    // No type with a share: the tufts all pick type 1 (grass.vs.glsl's argmax), so it alone counts.
    struct GrassTypeStats
    {
        float maxHeight = 1.0f;
        float meanHeight = 1.0f;
        float meanWidth = 1.0f;
        glm::vec3 meanTint{ 1.0f };
    };
    float grassTypeShare(const GrassParams& g, int i)
    {
        float total = 0.0f;
        for (const GrassParams::Type& t : g.types)
            total += glm::max(t.share, 0.0f);
        return total > 0.0f ? glm::max(g.types[i].share, 0.0f) / total : (i == 0 ? 1.0f : 0.0f);
    }
    GrassTypeStats grassTypeStats(const GrassParams& g)
    {
        GrassTypeStats s{ 0.0f, 0.0f, 0.0f, glm::vec3(0.0f) };
        for (int i = 0; i < GrassParams::TYPES; ++i)
        {
            const GrassParams::Type& t = g.types[i];
            const float w = grassTypeShare(g, i);
            if (w <= 0.0f)
                continue;
            const float height = glm::max(t.height, 0.1f);
            s.maxHeight = glm::max(s.maxHeight, height * (t.seedStalks > 0.0f ? glm::max(g.seedHeight, 1.0f) : 1.0f));
            s.meanHeight += w * height;
            s.meanWidth += w * glm::max(t.width, 0.1f);
            s.meanTint += w * srgbToLinear(t.tint) * glm::max(t.brightness, 0.0f);
        }
        return s;
    }

    float rockCoverStart(const RockParams& r) { return glm::clamp(r.coverSlopeStart, 0.0f, 1.0f); }

    float forceIsoThreshold(const ForceFieldParams& f) { return glm::max(f.isoThreshold, 1e-3f); }

    // THE ATMOSPHERE ON THE CPU: the mirror of atmosphere.inc.glsl (the Chapman optical depths, atmosTau, the ray's optical
    // depth), for the per-frame values no shader should evaluate per pixel: the sun's transmittance at the ground and the
    // multiple-scattering light. KEEP IN SYNC with the GLSL (ATMOS_R_PLANET, ATMOS_R_ATMOS, ATMOS_BETA_OZONE and the
    // ozone layer's radii, atmosOzonePath, atmosDensity, atmosChapman, atmosRayOD, ATMOS_MS_LOW / ATMOS_MS_HIGH).
    struct SkyAtmosphere
    {
        static constexpr float c_planetRadius = 6371e3f;
        static constexpr float c_atmosRadius = 6451e3f;
        static constexpr double c_ozoneBottom = 6371e3 + 15e3; // the ozone layer's radii
        static constexpr double c_ozoneTop = 6371e3 + 35e3;
        glm::vec3 betaRayleigh;
        glm::vec3 betaOzone; // inside the layer, x "Ozone"
        float betaMie;
        float mieExtinction;
        float rayleighHeight;
        float mieHeight;
        float hazeBackground; // the share of the ground's haze density that thins with the air

        explicit SkyAtmosphere(const SkyParams& sky)
            : betaRayleigh(skyBetaRayleigh(sky)), betaOzone(glm::vec3(0.650e-6f, 1.881e-6f, 0.085e-6f) * (0.75f * sky.ozone))
            , betaMie(skyBetaMie(sky)), mieExtinction(skyMieExtinction(sky)), rayleighHeight(sky.rayleighHeight), mieHeight(sky.mieHeight)
            , hazeBackground(skyHazeBackground(sky))
        {
        }

        // Every value above: two atmospheres with the same key scatter the same.
        oc::array<float, 11> key() const
        {
            return { betaRayleigh.x, betaRayleigh.y, betaRayleigh.z, betaOzone.x, betaOzone.y, betaOzone.z, betaMie, mieExtinction, rayleighHeight, mieHeight,
                     hazeBackground };
        }

        static float chapman(float X, float cosChi) // Schüler's grazing-incidence closed form; X = (planet radius + height) / scale height
        {
            const float c = std::sqrt(1.5707963f * X);
            if (cosChi >= 0.0f)
                return c / ((c - 1.0f) * cosChi + 1.0f);
            const float sinChi = std::sqrt(glm::max(1.0f - cosChi * cosChi, 1e-6f));
            const float X0 = X * sinChi;
            return 2.0f * std::sqrt(1.5707963f * X0) * std::exp(glm::min(X - X0, 60.0f)) - c / ((c - 1.0f) * (-cosChi) + 1.0f);
        }

        // The (Rayleigh, Mie) densities at a height, 1 at the ground: the haze is its low layer + the background share
        // that thins with the air (atmosDensity).
        glm::vec2 density(float height) const
        {
            const float air = std::exp(-height / rayleighHeight);
            return glm::vec2(air, glm::mix(std::exp(-height / mieHeight), air, hazeBackground));
        }

        // (Rayleigh, Mie) optical depth from pos (planet-centred) to space along dir.
        glm::vec2 lightOpticalDepth(const glm::vec3& pos, const glm::vec3& dir) const
        {
            const float r = glm::length(pos);
            const float cosChi = glm::dot(pos, dir) / r;
            const float height = glm::max(r - c_planetRadius, 0.0f);
            const float air = std::exp(-height / rayleighHeight) * rayleighHeight * chapman(r / rayleighHeight, cosChi);
            const float haze = std::exp(-height / mieHeight) * mieHeight * chapman(r / mieHeight, cosChi);
            return glm::vec2(air, glm::mix(haze, air, hazeBackground));
        }

        // The optical thickness per colour of (Rayleigh, Mie) optical depths; of the two densities at a point, its
        // extinction (1/m). The ozone is apart (ozoneTau): it is a layer, not a share of the air.
        glm::vec3 tau(const glm::vec2& od) const { return betaRayleigh * od.x + glm::vec3(betaMie * mieExtinction * od.y); }
        // The scattering (1/m) at a point of those densities.
        glm::vec3 scattering(const glm::vec2& dens) const { return betaRayleigh * dens.x + glm::vec3(betaMie * dens.y); }

        // The length (m) inside the ozone layer of the ray from pos (planet-centred) to space along dir (atmosOzonePath).
        // s runs along the ray, 0 at its closest point to the planet's centre: the layer is where |s| is between the two
        // half chords.
        static float ozonePath(const glm::vec3& pos, const glm::vec3& dir)
        {
            const double s = glm::dot(glm::dvec3(pos), glm::dvec3(dir));
            const double closestSq = glm::dot(glm::dvec3(pos), glm::dvec3(pos)) - s * s;
            const double inner = std::sqrt(glm::max(c_ozoneBottom * c_ozoneBottom - closestSq, 0.0));
            const double outer = std::sqrt(glm::max(c_ozoneTop * c_ozoneTop - closestSq, 0.0));
            return (float)(glm::max(outer - glm::max(s, inner), 0.0) + glm::max(glm::min(-s, outer) - inner, 0.0));
        }
        glm::vec3 ozoneTau(float path) const { return betaOzone * path; }
    };

    // The (Rayleigh, Mie) optical depth along a ray from its origin: atmosphere.inc.glsl's AtmosRay / atmosRayOD (a descending
    // ray is measured backwards, one that dips and rises again is split at its lowest point).
    struct SkyRay
    {
        const SkyAtmosphere& atm;
        glm::vec3 ro;
        glm::vec3 dir;
        float tLow;                 // the ray's lowest point (<= 0: rising all the way)
        glm::vec2 odFwd;            // the rising part: origin -> space along dir; for a ray that descends first, origin -> lowest point -> space
        glm::vec2 odRoBack{ 0.0f }; // the descending part: origin -> space along -dir

        SkyRay(const SkyAtmosphere& atmosphere, const glm::vec3& origin, const glm::vec3& direction)
            : atm(atmosphere), ro(origin), dir(direction), tLow(-glm::dot(origin, direction))
        {
            if (tLow <= 0.0f)
                odFwd = atm.lightOpticalDepth(ro, dir);
            else
            {
                odRoBack = atm.lightOpticalDepth(ro, -dir);
                const glm::vec3 lowest = ro + dir * tLow;
                odFwd = glm::max(atm.lightOpticalDepth(lowest, -dir) - odRoBack, glm::vec2(0.0f)) + atm.lightOpticalDepth(lowest, dir);
            }
        }

        glm::vec2 opticalDepth(float t) const
        {
            const glm::vec3 p = ro + dir * t;
            if (t < tLow) // still descending: measured from p back up to the origin
                return glm::max(atm.lightOpticalDepth(p, -dir) - odRoBack, glm::vec2(0.0f));
            return glm::max(odFwd - atm.lightOpticalDepth(p, dir), glm::vec2(0.0f));
        }
    };

    // Near / far distances of a ray from `height` above the planet's surface with the sphere of `radius`. In double: the
    // float form subtracts two squares of ~6.4e6.
    glm::vec2 skyRaySphere(float height, const glm::vec3& dir, float radius)
    {
        const double r0 = (double)SkyAtmosphere::c_planetRadius + (double)height;
        const double b = r0 * (double)dir.y;
        const double d = b * b - (r0 - (double)radius) * (r0 + (double)radius);
        if (d < 0.0)
            return glm::vec2(1e20f, -1e20f);
        const double root = std::sqrt(d);
        return glm::vec2((float)(-b - root), (float)(-b + root));
    }

    // THE MULTIPLE-SCATTERING LIGHT at `height`, per unit light from lightCos above the horizon (the shaders add it x the
    // scattering at a point: atmosphere.inc.glsl atmosMultiScatter). After Hillaire 2020: the light scattered ONCE, gathered
    // from every direction with an isotropic phase, plus the lit ground, x 1 / (1 - the share of the light scattered at the
    // point that scatters again) for every further order. Up = +Y, the light in the XY plane. The march is the shaders'
    // (atmosMarch): quadratic steps, each step's light = (source / extinction) at its sample x the transmittance it takes.
    glm::vec3 skyMultiScatter(const SkyAtmosphere& atm, float height, float lightCos)
    {
        constexpr int c_cosSteps = 8, c_phiSteps = 4, c_steps = 12; // within 4 % of 32 x 16 directions x 64 steps
        constexpr float c_groundAlbedo = 0.15f;                    // land and sea, the visible band
        const glm::vec3 light(std::sqrt(glm::max(1.0f - lightCos * lightCos, 0.0f)), lightCos, 0.0f);
        const glm::vec3 ro(0.0f, SkyAtmosphere::c_planetRadius + height, 0.0f);

        glm::vec3 once(0.0f);  // x 4 pi: the light scattered once (+ the ground's), summed over the directions
        glm::vec3 again(0.0f); // the share that scatters again, summed
        for (int a = 0; a < c_cosSteps; ++a)
        {
            const float cosUp = 1.0f - 2.0f * ((float)a + 0.5f) / (float)c_cosSteps;
            const float sinUp = std::sqrt(1.0f - cosUp * cosUp);
            for (int b = 0; b < c_phiSteps; ++b)
            {
                // Half the circle: the other half mirrors it across the light's plane.
                const float phi = glm::pi<float>() * ((float)b + 0.5f) / (float)c_phiSteps;
                const glm::vec3 dir(sinUp * std::cos(phi), cosUp, sinUp * std::sin(phi));
                float tFar = glm::max(skyRaySphere(height, dir, SkyAtmosphere::c_atmosRadius).y, 0.0f);
                const glm::vec2 tGround = skyRaySphere(height, dir, SkyAtmosphere::c_planetRadius);
                const bool hitsGround = tGround.x > 0.0f && tGround.x < tGround.y;
                if (hitsGround)
                    tFar = glm::min(tFar, tGround.x);

                const SkyRay ray(atm, ro, dir);
                const float ozoneRo = SkyAtmosphere::ozonePath(ro, dir);
                // The ozone on the light's way to p and on the view's way from p back to the origin.
                auto ozone = [&](const glm::vec3& p)
                {
                    return atm.ozoneTau(SkyAtmosphere::ozonePath(p, light) + glm::max(ozoneRo - SkyAtmosphere::ozonePath(p, dir), 0.0f));
                };
                glm::vec3 through(1.0f); // the transmittance to the step's start (the air and the haze)
                for (int i = 0; i < c_steps; ++i)
                {
                    const float sEnd = (float)(i + 1) / (float)c_steps;
                    const float sMid = ((float)i + 0.5f) / (float)c_steps;
                    const glm::vec3 p = ro + dir * (tFar * sMid * sMid);
                    const glm::vec2 dens = atm.density(glm::max(glm::length(p) - SkyAtmosphere::c_planetRadius, 0.0f));
                    const glm::vec3 next = glm::exp(-atm.tau(ray.opticalDepth(tFar * sEnd * sEnd)));
                    const glm::vec3 scattered = (through - next) * atm.scattering(dens) / glm::max(atm.tau(dens), glm::vec3(1e-30f));
                    again += scattered;
                    once += scattered * glm::exp(-(atm.tau(atm.lightOpticalDepth(p, light)) + ozone(p)));
                    through = next;
                }
                if (hitsGround) // a diffuse ground: albedo / pi x its irradiance, x 4 pi as the rest
                {
                    const glm::vec3 ground = ro + dir * tFar;
                    const float cosLight = glm::max(glm::dot(ground, light) / glm::length(ground), 0.0f);
                    once += through * glm::exp(-(atm.tau(atm.lightOpticalDepth(ground, light)) + ozone(ground))) * (4.0f * c_groundAlbedo * cosLight);
                }
            }
        }

        const float invCount = 1.0f / (float)(c_cosSteps * c_phiSteps);
        return once * (invCount / (4.0f * glm::pi<float>())) / (glm::vec3(1.0f) - glm::min(again * invCount, glm::vec3(0.99f)));
    }
    // The two altitudes the shaders blend that light between (atmosphere.inc.glsl ATMOS_MS_LOW / ATMOS_MS_HIGH).
    constexpr float c_skyMultiScatterHeights[2] = { 500.0f, 8000.0f };

    // Sun transmittance at ground level: atmosphere.inc.glsl's atmosTransmittanceToLight(0, sunDir, up). Constant per
    // frame, so the lit fragment shaders read u_sunTransmittance instead of evaluating it per pixel.
    glm::vec3 sunTransmittance(const SkyParams& sky)
    {
        const SkyAtmosphere atm(sky);
        const float cosChi = glm::clamp(glm::dot(skyUpAxis(sky), skySunDirection(sky)), -1.0f, 1.0f);
        // In the atmosphere's own frame: up = +Y, the sun in the XY plane.
        const glm::vec3 ground(0.0f, SkyAtmosphere::c_planetRadius, 0.0f);
        const glm::vec3 toSun(std::sqrt(1.0f - cosChi * cosChi), cosChi, 0.0f);
        const glm::vec3 tau = atm.tau(atm.lightOpticalDepth(ground, toSun)) + atm.ozoneTau(SkyAtmosphere::ozonePath(ground, toSun));
        // THE HORIZON: the planet hides the sun once its disc has set - the visible share of the disc, a smooth step over
        // +- its angular radius about the horizon. The Chapman form gives a large but FINITE depth below it: a dim red sun
        // kept lighting the world after sunset (a glint on the ocean where the sun would be).
        const float discRadiusSin = std::sqrt(glm::max(1.0f - sky.sunAngularCos * sky.sunAngularCos, 1e-8f));
        return glm::exp(-tau) * glm::smoothstep(-discRadiusSin, discRadiusSin, cosChi);
    }

    glm::vec3 oceanCascadeSizes(const OceanSettings& o) { return glm::max(oceanWorldScaled(o).cascadeSizes, glm::vec3(1.0f)); }
    float oceanRefractionRange(const OceanSettings& o) { return glm::max(oceanWorldScaled(o).rtRefractionRange, 1.0f); } // the tweak's own minimum
    // A water body's refraction ray length: ~99 % extinction in its clearest channel, at most the refraction range.
    float waterBodyTMax(const glm::vec3& absorption, float range)
    {
        return glm::min(4.6f / glm::max(glm::min(absorption.x, glm::min(absorption.y, absorption.z)), 1e-3f), range);
    }

    float terrainTessFadeStart(const TerrainSettings& t) { return glm::max(t.texTessFadeStart, 0.0f); }
    float terrainTessFadeEnd(const TerrainSettings& t) { return glm::max(t.texTessFadeEnd, terrainTessFadeStart(t) + 0.1f); }

    float terrainFilmMaxSlopeDeg(const TerrainSettings& w) { return glm::clamp(w.wetFilmMaxSlope, 0.0f, 90.0f); }
    float terrainFilmFlowMinSlopeRad(const TerrainSettings& w) { return glm::radians(glm::clamp(w.wetFilmFlowMinSlope, 0.0f, 80.0f)); }
}

// The base cell: "Patch size" to the nearest power of two (1 .. 16 m). A ring cell is 2^level base cells wide and reads
// its ground from ONE terrain chunk, so every cell size must divide the chunk size (256 m by default).
float RendererState::grassPatchSize() const
{
    return std::exp2(glm::round(std::log2(glm::clamp(m_grassParams.patchSize, 1.0f, 16.0f))));
}

// Capped at what the levels reach: a level's block ends at least (HALF - 1) of its cells from the camera.
float RendererState::grassGridRange() const
{
    using namespace RendererVKLayout;
    return glm::min(m_grassParams.range, grassPatchSize() * (float)((GRASS_RING_HALF - 1) << (GRASS_RING_LEVELS - 1)));
}

RendererState::GrassRingLayout RendererState::grassRingLayout() const
{
    using namespace RendererVKLayout;
    const GrassParams& g = m_grassParams;
    const float P = grassPatchSize(), range = grassGridRange();
    const float rangeFade = glm::clamp(g.rangeFade, 0.5f, range), thinStart = glm::max(g.thinStart, 0.1f);
    // grass.inc.glsl grassKeep: the share of the blades kept at a distance.
    const auto keep = [&](float d) {
        return (d > thinStart ? std::pow(thinStart / d, g.thinExponent) : 1.0f) * (1.0f - glm::smoothstep(range - rangeFade, range, d));
    };
    const float lodDistance[GRASS_LODS - 1] = { g.lod1Distance, grassLod2Distance(g), glm::max(g.lod3Distance, grassLod2Distance(g)) };
    const uint32 N = (uint32)glm::clamp(g.bladesPerPatch, 1, (int)GRASS_MAX_BLADES);
    // A section's cap (16 MB of indices): past it a cell draws fewer blades than the thinning asks (extreme tweak values).
    constexpr uint32 MAX_SECTION_INDICES = 4u << 20;

    GrassRingLayout layout;
    for (uint32 k = 0; k < GRASS_RING_LEVELS; ++k)
    {
        const float cell = P * (float)(1u << k);
        // The ring's borders from the camera (Chebyshev): the finer block's edge is (HALF / 2) cells away, +- half a cell by
        // its snapping. The LOD from the nominal border, the blade count from the nearest it can be.
        const float inner = k == 0 ? 0.0f : 0.5f * (float)GRASS_RING_HALF * cell;
        const float nearest = k == 0 ? 0.0f : 0.5f * (float)(GRASS_RING_HALF - 1) * cell;
        uint32 lod = 0;
        while (lod < GRASS_LODS - 1 && inner >= lodDistance[lod])
            ++lod;
        if (k > 0)
            lod = glm::min(lod, layout.lod[k - 1] + 1); // one step a ring: the blades morph to the next ring's LOD
        layout.lod[k] = lod;
        const uint32 ranks = glm::min(N, (uint32)std::ceil(keep(nearest) * (float)N) + 1u); // + 1: the shader's own rounding
        const uint32 indicesPerBlade = (2 * GRASS_LOD_SEGMENTS[lod] - 1) * 3;
        layout.maxBlades[k] = glm::min(ranks << (2 * k), MAX_SECTION_INDICES / indicesPerBlade);
        layout.numLevels = k + 1;
        if (inner < g.simpleShadingDistance)
            layout.firstSimpleLevel = k + 1;
        if ((float)(GRASS_RING_HALF - 1) * cell >= range) // this level's block reaches the range
            break;
    }
    for (uint32 k = 0; k < layout.numLevels; ++k)
    {
        // The ring's cells, and its near casters one LOD coarser (grass.inc.glsl grassCasterLod).
        const uint32 lod = layout.lod[k], casterLod = glm::min(lod + 1, GRASS_LODS - 1);
        layout.lodBlades[lod] = glm::max(layout.lodBlades[lod], layout.maxBlades[k]);
        layout.lodBlades[casterLod] = glm::max(layout.lodBlades[casterLod], layout.maxBlades[k]);
    }
    return layout;
}

// Renderer: THE FRAME UBO (UboBlock). EVERY value is one line with its sources, by subject, in registerUboValues at the
// end: UboLive (it reads the camera, the clock, the sun, the wind, a readback or a value the outside pushes per frame) or
// the tweaks it reads (LOCKABLE: a constant in the shaders while they are locked - applyUboLocks, RendererUboBake.cpp).
// Moving a value from live to lockable is editing its sources; its name stays.
//
// buildFrameUbo first runs the buildUbo* steps: the FRAME STATE the lambdas read that has a side effect, carries over
// from the last frame or comes out of one calculation with several results (the views, the cloud wind, the cloud shadow
// recentre, the grass cascade, the force bake box, the foam field, the wetness tick, ...). Then evaluate() runs every
// lambda once, in registration order, and the block uploads whole. Pure CPU math - nothing here records or touches the
// device.
//
// It runs wherever beginFrame runs (the desktop "Begin frame job" or main in VR), so everything it reads is written only
// outside that quiescent window. The outputs consumers read directly (m_centerViewProj, m_sunCascadeViewProj, m_views,
// the returned frustum) are contractually valid once beginFrame's job is joined.
// THE SUN CYCLE (the tweaks at the top of "Sky"): the time of day advances on the SIM clock (the pause holds the sun) x the speed, wraps at 24 h, and
// sets the sun direction - every frame while on, so a dragged time or latitude shows at once even at speed 0.
void RendererState::advanceSunCycle()
{
    SkyParams& s = m_skyParams;
    if (s.sunCycle)
    {
        if (!s.sunCyclePaused) // "Paused": the time holds, the direction below still follows it
        {
            const float hours = s.timeOfDay + (float)(glm::min(Globals::time.getSimDeltaSec(), 0.25) * s.sunCycleSpeed / 3600.0);
            s.timeOfDay = hours - 24.0f * std::floor(hours / 24.0f);
        }
        s.sunDirection = s.cycleSunDirection();
    }
}

// THE WEATHER ("Weather"; Snow.md), after the sun: the air on the climate now (the offset + the day-night swing, warmest
// with the sun overhead), the snowpack stepped over the SIM delta x "Time scale" (the pause holds it, like the sun), and
// what falls at the camera. The pack keeps integrating while "Snow/Enabled" is off, so turning it on shows the snow of
// the weather so far.
void RendererState::advanceWeather()
{
    WeatherSettings& w = Globals::settings.weather;
    // THE START SNOW: the pack where the climate is cold enough for the permanent snow ("Start depth"; SnowPack::seed) -
    // at the first step, and again when "Start depth" changes (the history so far goes with it).
    if (w.startDepth != m_snowSeedDepth)
    {
        const TerrainSettings& t = Globals::settings.terrain;
        m_snowPack.seed(w.startDepth, t.texSnowTempFull, t.texSnowTempNone, w.fullCoverDepth, w.freshGrain, w.maxDepth);
        m_snowSeedDepth = w.startDepth;
        m_snowClearRequested = true; // the tracks belong to the old pack
    }
    if (w.clearSnow)
    {
        m_snowPack.clear(w.freshGrain);
        m_snowfallTotal = 0.0;
        m_snowClearRequested = true; // the tracks go with the snow (the next deformation tick)
        w.clearSnow = false;
        Tweak::notifyChanged(w.clearSnow);
    }
    const float sunHeight = m_skyParams.sunHeight();
    m_weatherAirOffset = w.temperatureOffset + w.dayNightSwing * glm::clamp(2.0f * sunHeight, -1.0f, 1.0f);
    const float precipitation = glm::clamp(w.precipitation, 0.0f, 1.0f);
    const float rainAbove = glm::max(w.rainAbove, w.snowBelow + 0.1f);

    SnowPack::Step step;
    step.gameHours = glm::min(Globals::time.getSimDeltaSec(), 0.25) * (double)glm::max(w.timeScale, 0.0f) / 3600.0;
    step.precipitation = precipitation;
    step.airOffset = m_weatherAirOffset;
    step.snowBelow = w.snowBelow;
    step.rainAbove = rainAbove;
    step.snowfallRate = glm::max(w.snowfallRate, 0.0f);
    step.meltRate = glm::max(w.meltRate, 0.0f);
    step.sunMelt = glm::max(w.sunMelt, 0.0f);
    step.sunHeight = sunHeight;
    step.settlingPerHour = -std::log(1.0f - glm::clamp(w.settling, 0.0f, 0.99f)) / 24.0f; // the share per day as a rate
    step.maxDepth = glm::max(w.maxDepth, 0.1f);
    step.freshGrainMm = glm::max(w.freshGrain, 0.03f);
    step.grainGrowth = glm::max(w.grainGrowth, 0.0f);
    step.wetGrainGrowth = glm::max(w.wetGrainGrowth, 0.0f);
    step.surfaceLayer = glm::max(w.surfaceLayer, 0.002f);
    step.meltHold = glm::max(w.meltHold, 0.0005f);
    step.wetMeltRate = glm::max(w.wetMeltRate, 0.0f);
    step.drainHours = glm::max(w.meltDrain, 0.1f);
    step.refreezeHours = glm::max(w.refreeze, 0.1f);
    step.grimePerDay = glm::max(w.grimePerDay, 0.0f);
    step.meltGrime = glm::max(w.meltGrime, 0.0f);
    m_snowPack.advance(step);

    // At the camera: the ground's climate there (no terrain: a mild 10 C) + the same air offset.
    const float cameraClimate = std::isnan(m_cameraTemperature) ? 10.0f : m_cameraTemperature;
    const float snowShare = SnowPack::snowFraction(cameraClimate + m_weatherAirOffset, w.snowBelow, rainAbove);
    m_weatherAtCamera = glm::vec2(precipitation * snowShare, precipitation * (1.0f - snowShare));
    // The tracks' refill clock: the snow that fell at the camera's climate (open ground, catch 1), in m.
    m_snowfallTotal += (double)(step.snowfallRate * m_weatherAtCamera.x) * step.gameHours;
}

bool RendererState::snowActive() const
{
    return Globals::settings.weather.snowEnabled && m_snowPack.deepest() > 0.0f;
}

// While snow lies or anything falls (the rain's wetness is sheltered by it too).
bool RendererState::snowSiteWanted() const
{
    const WeatherSettings& w = Globals::settings.weather;
    return w.shelter && m_rtParams.enabled && (snowActive() || w.precipitation > 0.0f);
}

void RendererState::buildFrameUbo(const Camera& cameraIn, const Camera& camera, const glm::quat& vrBaseOrientation, PerFrameData& frameData)
{
    ProfileScope uboScope("UBO build", EProfileCategory::Renderer);
    m_uboFrameIndex = m_frameCounter;
    // SIM clock, not the wall clock: shader animation (ocean waves, force pulses, fog) freezes with the global pause
    // (see Time::setPaused). The previous frame's: the grass's and the trees' wind motion vectors.
    m_prevFrameTime = m_frameTime;
    m_frameTime = (float)Globals::time.getSimElapsedSec();

    buildUboViews(cameraIn, camera, vrBaseOrientation);
    buildUboWeather(camera);
    buildUboRayTracing();
    buildUboClouds(camera);
    buildUboSky();
    buildUboSmoke();
    buildUboSunShadow(camera);
    // A baked map copied last frame goes live here (BakedWorldMap): this UBO carries its world center/sizes, and a pair's
    // descriptors (refreshed per frame in recordCommandBuffers) switch to the new image with them.
    m_terrain.getHeightMap().flipIfPending();
    m_terrain.getFactionMap().flipIfPending();
    // The world-space foam field: drift over the SIM delta (frozen with the pause, like the waves), levels around the
    // camera (the water nearest the eye is where the detail shows). Once per built frame, in frame order.
    m_oceanSimPipeline.advanceFoamField(m_cameraPos, oc::min((float)Globals::time.getSimDeltaSec(), 0.25f));
    // The wake field's windows: around the scene focus (the play, where the bodies in the water are), while the sim runs.
    m_oceanSimPipeline.advanceWakeField(self().sceneFocusOrCamera(), (float)Globals::time.getSimDeltaSec());
    buildUboForce();
    buildUboTerrain();
    buildUboGrass(camera);

    m_ubo.evaluate();
    Globals::stagingManager.upload(frameData.ubo.getBuffer(), m_ubo.size(), m_ubo.data());
}

// Camera velocity over the WALL-CLOCK frame delta (camera motion is not paused with the sim): the weather volumes'
// streaks are motion blur relative to the eye. A teleport (first frame, scene load) reads as zero rather than one huge
// streak.
// THE SKY'S MULTIPLE-SCATTERING LIGHT (u_sky_multiScatterLow / High; atmosphere.inc.glsl atmosMultiScatter): the radiance
// the air and the haze get from the rest of the sky and the lit ground, at two altitudes. Per unit light it depends only
// on the atmosphere and the light's height, so the part from straight up (the Sky Radiance light) is computed when an
// atmosphere tweak changes, and the sun's part again once the sun has moved ~0.02 degrees (~0.1 ms then). Every frame:
// x the two lights, "Scatter Boost" and "Multiple scattering".
void RendererState::buildUboSky()
{
    const SkyParams& s = m_skyParams;
    const SkyAtmosphere atm(s);
    const oc::array<float, 11> key = atm.key();
    const bool newAtmosphere = key != m_skyMsAtmosphere;
    const float sunCos = glm::dot(skyUpAxis(s), skySunDirection(s));
    if (newAtmosphere)
    {
        m_skyMsAtmosphere = key;
        for (int i = 0; i < 2; ++i)
            m_skyMsUp[i] = skyMultiScatter(atm, c_skyMultiScatterHeights[i], 1.0f);
    }
    if (newAtmosphere || std::abs(sunCos - m_skyMsSunCos) > 3.5e-4f)
    {
        m_skyMsSunCos = sunCos;
        for (int i = 0; i < 2; ++i)
            m_skyMsSun[i] = skyMultiScatter(atm, c_skyMultiScatterHeights[i], sunCos);
    }

    const glm::vec3 sun = s.sunColor * (s.sunIntensity * skySunVisible(s));
    const glm::vec3 skyLight = skyRadianceNow(s);
    const float gain = glm::max(s.scatterBoost, 0.0f) * glm::max(s.multiScatter, 0.0f);
    // The low altitude lies under the clouds: the sun's part x the layer's mean shadow (the clouds' own rough mean).
    const CloudParams& c = m_cloudParams;
    const float underClouds = cloudsEnabled() && c.shadows ? glm::mix(1.0f, glm::mix(1.0f, 0.3f, cloudCoverage(c)), glm::clamp(c.shadowStrength, 0.0f, 1.0f)) : 1.0f;
    m_skyMultiScatter[0] = (m_skyMsSun[0] * sun * underClouds + m_skyMsUp[0] * skyLight) * gain;
    m_skyMultiScatter[1] = (m_skyMsSun[1] * sun + m_skyMsUp[1] * skyLight) * gain;
}

void RendererState::buildUboWeather(const Camera& camera)
{
    const float dt = (float)Globals::time.getDeltaSec();
    m_cameraVelocity = glm::vec3(0.0f);
    if (m_havePrevCameraPos && dt > 1e-4f)
    {
        m_cameraVelocity = (camera.position - m_prevCameraPos) / dt;
        if (glm::dot(m_cameraVelocity, m_cameraVelocity) > 200.0f * 200.0f)
            m_cameraVelocity = glm::vec3(0.0f);
    }
    m_prevCameraPos = camera.position;
    m_havePrevCameraPos = true;
    m_rainOcclusion = rainOcclusionView(); // the frame's: the UBO, the map's switch and its trace read the same one
}

// The weather volume's rain occlusion map: a top-down orthographic view over the latched volume box
// (setRainOcclusionVolume), looking straight down -Y. The eye sits casterPad above the box top so a roof well above the
// volume still shelters it; the XZ footprint is padded 25 % over the box (one-frame lag behind the camera-following
// emitter). Standard Z, plain bottom row: the ray-query pass (RainOcclusionPipeline, through its inverse) and the
// particle sim's shelter test both read it verbatim. Off without RT (no TLAS to trace).
RendererState::RainOcclusionView RendererState::rainOcclusionView() const
{
    const ParticleParams& particles = m_particles.getParams();
    const ParticleState::RainVolume& v = m_particles.getRainVolume();
    if (!v.active || !particles.rainOcclusion || !m_rtParams.enabled)
        return RainOcclusionView{};
    const float hx = glm::max(v.halfExtents.x, 1.0f) * 1.25f;
    const float hz = glm::max(v.halfExtents.z, 1.0f) * 1.25f;
    const float pad = glm::max(particles.rainOcclusionCasterPad, 1.0f);
    const float range = 2.0f * glm::max(v.halfExtents.y, 1.0f) + pad + 1.0f; // 1 m below the box bottom
    const glm::vec3 eye = v.center + glm::vec3(0.0f, v.halfExtents.y + pad, 0.0f);
    const glm::mat4 view = glm::lookAtRH(eye, v.center, glm::vec3(0.0f, 0.0f, 1.0f));
    const glm::mat4 proj = glm::orthoRH_ZO(-hx, hx, -hz, hz, 0.0f, range);
    return RainOcclusionView{ proj * view, 1.0f / range, true };
}

// GI's per-frame state. Whether GI RUNS this frame is known only in present() (no instances = no GI at all), so nothing
// is consumed here: recordCommandBuffers moves the traced focus and ends the full-bake request (noteGiFrameRan) on the
// frames whose trace ran.
// * The previous focus is the last TRACED frame's, so probes that scrolled in while GI did not run (GI off, an empty
//   world) still read as fresh (full replace) on the first traced frame.
// * A CLEARED probe buffer (start-up, a grid change) gets one WARM-UP frame (u_gi_skyOnly): the trace projects the sky
//   SH and the levels only, the bake copies the sky SH. The sky SH the misses read is last frame's, so a probe traced on
//   that frame stored black misses; a cleared probe that is not fresh waits for its wave's regular visit (minutes in the
//   far field) and until then counts as a live BLACK probe with no sky visibility. The frame after it every probe is
//   fresh (no traced focus) and the bake is full.
void RendererState::buildUboRayTracing()
{
    if (m_giProbePipeline.needsClear())
        m_giSkyValid = false;
    m_giWarmup = !m_giSkyValid;
    if (m_giWarmup)
        m_giTracedFocus = glm::vec3(GI_NO_FOCUS);
    m_giFullBake = m_giProbePipeline.fullBakeDue() && !m_giWarmup ? 1.0f : 0.0f;
    m_giUboPrevFocus = m_giTracedFocus;
    m_giFrameFocus = self().sceneFocusOrCamera();
}

// The frame's GI secondary is in the primary (recordCommandBuffers). A warm-up frame traced no probe.
void RendererState::noteGiFrameRan(uint32 frameIdx)
{
    if (!m_perFrameData[frameIdx].giTraceRecorded)
        return;
    m_giSkyValid = true;
    if (m_giWarmup)
        return;
    m_giTracedFocus = m_giFrameFocus;
    if (m_giFullBake > 0.5f)
        m_giProbePipeline.markFullBakeDone();
}

// THE NEAR GRASS CASCADE's frame state (m_grassNear): its matrix, centre and range come out of one calculation.
void RendererState::buildUboGrass(const Camera& camera)
{
    const GrassParams& g = m_grassParams;

    // THE NEAR GRASS CASCADE (its own map, GRASS_NEAR_SHADOW_RESOLUTION): an ortho box of +-range looking down the sun - the
    // cascades' construction (LightingUtils computeSunCascades: standard Z, the eye up-sun, texel-snapped so the blade
    // shadows hold still while the camera moves). Its slab reaches 50 m up-sun past the box: blades on a slope up-sun
    // are never clipped.
    // AHEAD of the camera, not around it (half of a centred box lay behind the view): the bottom-centre ray of the view
    // meets the ground (the terrain height under the camera) at d0 along the horizontal view direction, and the centre
    // goes range - 1 m past that - the receivers' full-weight disc (range around the centre; grass.inc.glsl) then
    // starts 1 m behind the bottom of the frustum. Looking steeply down, d0 goes negative (capped at -range).
    const float nearRange = grassNearShadowActive() ? glm::max(g.nearShadowRange, 1.0f) : 0.0f;
    const float res = (float)RendererVKLayout::GRASS_NEAR_SHADOW_RESOLUTION;
    glm::vec3 nearCentre = m_cameraPos;
    if (nearRange > 0.0f)
    {
        const glm::mat4 invView = glm::inverse(camera.viewMatrix);
        const glm::vec3 forward = -glm::normalize(glm::vec3(invView[2]));
        const glm::vec3 up = glm::normalize(glm::vec3(invView[1]));
        const glm::vec3 bottomRay = forward - up * std::tan(glm::radians(camera.fovDeg) * 0.5f);
        glm::vec2 horizontal(forward.x, forward.z);
        if (glm::dot(horizontal, horizontal) < 0.01f) // looking straight down: the top of the screen is "ahead"
            horizontal = glm::vec2(up.x, up.z);
        horizontal = glm::dot(horizontal, horizontal) > 1e-8f ? glm::normalize(horizontal) : glm::vec2(0.0f, -1.0f);
        // The terrain under the camera (setCameraGround); unknown: assume the camera stands on the ground (sea level, the
        // old fallback, put the box at its cap far ahead wherever the land is high).
        const float ground = std::isnan(m_cameraGround) ? m_cameraPos.y - 2.0f : m_cameraGround;
        float d0 = 0.0f;
        if (bottomRay.y < -1e-4f && m_cameraPos.y > ground)
        {
            const glm::vec3 hit = m_cameraPos + bottomRay * ((ground - m_cameraPos.y) / bottomRay.y);
            d0 = glm::dot(glm::vec2(hit.x - m_cameraPos.x, hit.z - m_cameraPos.z), horizontal);
        }
        // At most HALF the range ahead: a low camera looking near the horizon meets the ground far ahead, and with the old
        // cap (4 x range) the box slid up to ~5 x range forward - the near grass, the shadows that matter most, fell out.
        d0 = glm::clamp(d0, -nearRange, 0.5f * nearRange);
        // The full-weight disc (range around the centre) starts 1 m behind where the bottom of the view meets the ground.
        constexpr float NEAR_BACK_MARGIN = 1.0f;
        const glm::vec2 centreXZ = glm::vec2(m_cameraPos.x, m_cameraPos.z) + horizontal * (d0 - NEAR_BACK_MARGIN + nearRange);
        nearCentre = glm::vec3(centreXZ.x, glm::min(m_cameraPos.y, ground), centreXZ.y);

        const glm::vec3 L = glm::normalize(m_skyParams.sunDirection);
        const glm::vec3 upRef = (fabsf(L.y) > 0.99f) ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
        const float zPad = 50.0f;
        const glm::vec3 eye = nearCentre + L * (nearRange + zPad);
        const glm::mat4 lightView = glm::lookAtRH(eye, nearCentre, upRef);
        glm::mat4 lightProj = glm::orthoRH_ZO(-nearRange, nearRange, -nearRange, nearRange, 0.0f, 2.0f * nearRange + zPad);
        glm::vec4 origin = lightProj * lightView * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        origin *= res * 0.5f;
        const glm::vec2 off = (glm::round(glm::vec2(origin)) - glm::vec2(origin)) * (2.0f / res);
        lightProj[3][0] += off.x;
        lightProj[3][1] += off.y;
        m_grassNear.viewProj = lightProj * lightView;
    }
    m_grassNear.range = nearRange;
    m_grassNear.centre = glm::vec2(nearCentre.x, nearCentre.z); // the receivers' fade disc and the casters' selection measure from it

    // THE FAR STRIPES' ANCHOR: the stripes are built around it, not around the camera - a pattern that follows the camera
    // slides in the world, and DLSS / TAA's reprojection (the static terrain's: the camera's motion only) then rejects
    // their history in motion: flicker. A stand-in EYE in 3D: everything the stripe value reads comes from it - the
    // azimuth, the distance AND the view angle that sets the stripe length - so between steps the pattern is world-fixed.
    // It steps to the camera once the camera is "Stripe anchor step" away (3D: climbing changes the view angle too) and
    // the last crossfade has ended; the old one crossfades out over "Stripe anchor fade" REAL seconds (any frame rate),
    // and at least within one step of travel (fast flight never drags it far behind). 20 steps away (a teleport) it snaps.
    GrassStripeAnchor& a = m_grassStripeAnchor;
    const float step = glm::max(g.farStripeAnchorStep, 1.0f);
    if (!a.valid || glm::distance(m_cameraPos, a.now) > 20.0f * step)
    {
        a.now = a.old = a.lastCamera = m_cameraPos;
        a.blend = 1.0f;
        a.valid = true;
    }
    const float moved = glm::distance(m_cameraPos, a.lastCamera);
    a.lastCamera = m_cameraPos;
    if (a.blend < 1.0f)
    {
        const float byTime = g.farStripeAnchorFade > 0.0f ? (float)Globals::time.getDeltaSec() / g.farStripeAnchorFade : 1.0f;
        a.blend = glm::min(a.blend + glm::max(byTime, moved / step), 1.0f);
    }
    else if (glm::distance(m_cameraPos, a.now) > step)
    {
        a.old = a.now;
        a.now = m_cameraPos;
        a.blend = 0.0f;
    }
}

// View matrices, frustum, and TAA jitter: the center (culling) view and the VR eye views (m_views, which keep last
// frame's mvps for the reprojection). Sets m_centerViewProj + m_centerFrustum + m_taaJitter.
void RendererState::buildUboViews(const Camera& cameraIn, const Camera& camera, const glm::quat& vrBaseOrientation)
{
    // The jitter is one RENDER pixel (the scene renders through m_renderRect; == m_viewportRect unless upscaling).
    const glm::ivec2 renderSize = m_renderRect.getSize();

    glm::vec2 taaJitterNdc(0.0f);
    if (resolveActive() && renderSize.x > 0 && renderSize.y > 0)
    {
        // DLSS wants about 8 phases per output pixel: 8 x (output / render)^2 (TAA: 16).
        const float upscale = 1.0f / oc::max(m_renderScale.y, 0.01f);
        const uint32 phases = dlssActive() ? oc::clamp((uint32)glm::ceil(8.0f * upscale * upscale), 8u, 128u) : 16u;
        const uint32 sampleIdx = (m_frameCounter % phases) + 1u;
        taaJitterNdc.x = (radicalInverse(sampleIdx, 2u) - 0.5f) * 2.0f / (float)renderSize.x;
        taaJitterNdc.y = (radicalInverse(sampleIdx, 3u) - 0.5f) * 2.0f / (float)renderSize.y;
    }

    const uint32 numViews = Globals::openXR.isEnabled() ? RendererVKLayout::NUM_UBO_VIEWS : 1;
    for (uint32 v = 0; v < numViews; ++v)
    {
        m_views[v].prevMvp = m_views[v].mvp;
        m_views[v].prevInvMvp = m_views[v].invMvp;
    }

    // One view's matrices from its mvp: the inverse in double precision - a float32 inverse of a perspective mvp is
    // ill-conditioned and its error grows with the camera translation, which shows up as per-frame reconstruction
    // jitter (sky ray, TAA reprojection, RTAO, fog) away from the world origin - and the fused clip->prev-clip
    // reprojection: the double product cancels the (position-scaled) translations exactly, leaving a near-identity
    // matrix that survives float32 storage at any camera position.
    const auto writeView = [this](uint32 v, const glm::mat4& mvp, const glm::vec3& position)
    {
        ViewMatrices& view = m_views[v];
        view.mvp = mvp;
        const glm::dmat4 invMvpD = glm::inverse(glm::dmat4(mvp));
        view.invMvp = glm::mat4(invMvpD);
        view.reprojClip = glm::mat4(glm::dmat4(view.prevMvp) * invMvpD);
        // THE VIEW RAY (u_rayFromNdc, ubo.inc.glsl): for a world direction d, ndc.xy = (r0.d, r1.d) / (rw.d) with r0, r1, rw
        // mvp's x / y / w ROWS, so the inverse of the 3x3 with those rows as COLUMNS maps (ndc, 1) to the ray as
        // `vec3(ndc, 1) * rayFromNdc` - no translation, O(1)-magnitude terms (the 4x4 invMvp re-rolls its float error
        // every frame: jitter). Built from the very FLOATS the UBO stores in mvp, inverted in double: every shader used to
        // invert it per pixel in float. Column 3: the view's forward, the ray through NDC (0, 0).
        const glm::dmat3 rows(glm::dvec3(mvp[0][0], mvp[1][0], mvp[2][0]), glm::dvec3(mvp[0][1], mvp[1][1], mvp[2][1]),
            glm::dvec3(mvp[0][3], mvp[1][3], mvp[2][3]));
        const glm::dmat3 rayD = glm::inverse(rows);
        const glm::dvec3 forward = glm::normalize(glm::dvec3(rayD[0].z, rayD[1].z, rayD[2].z)); // vec3(0, 0, 1) * rayD
        view.rayFromNdc = glm::mat4(glm::vec4(glm::vec3(rayD[0]), 0.0f), glm::vec4(glm::vec3(rayD[1]), 0.0f),
            glm::vec4(glm::vec3(rayD[2]), 0.0f), glm::vec4(glm::vec3(forward), 0.0f));
        view.viewPos = glm::vec4(position, 1.0f);
    };
    const glm::mat4 centerMvp = computeCenterViewProj(camera);
    writeView(RendererVKLayout::VIEW_CENTER, centerMvp, camera.position);
    // ZO plane extraction (the projection is reversed-Z [0,1] clip; the near/far plane slots swap roles
    // under the reversal but the extracted volume is identical, so all cull consumers stay correct).
    m_centerFrustum.fromMatrixZO(centerMvp);
    m_centerViewProj = centerMvp;

    if (Globals::openXR.isEnabled())
    {
        for (uint32 eye = 0; eye < 2; ++eye)
        {
            glm::mat4 eyeView;
            glm::vec3 eyePos;
            Globals::openXR.getEyeView(eye, cameraIn.position, vrBaseOrientation, eyeView, eyePos);
            const glm::mat4 eyeProj = Globals::openXR.getEyeProjection(eye, camera.near, camera.far);
            writeView(eye + 1, eyeProj * eyeView, eyePos); // [1] = left eye, [2] = right eye
        }
    }

    // zw = LAST frame's jitter: TAA/AO-temporal compensate both frames' jittered depth images during
    // reprojection (all raster passes jitter, the prepass included - see taaJitterUv in shared.inc.glsl).
    m_taaJitter = glm::vec4(taaJitterNdc, m_prevTaaJitter);
    m_prevTaaJitter = taaJitterNdc;
}

// Volumetric clouds (clouds.inc.glsl). The noise is world-anchored and tiles: base and detail repeat an
// integer number of times per weather tile, so ONE wrap of (camera + wind) by the weather period keeps
// every texture continuous and the shader's noise coordinates small at any camera position. The wind
// and the detail drift accumulate here in double on the SIM clock (they stop with the global pause).
void RendererState::buildUboClouds(const Camera& camera)
{
    const CloudParams& c = m_cloudParams;

    const double weatherPeriod = cloudWeatherPeriod(c);
    const double detailPeriod = cloudDetailPeriod(c);

    const bool enabled = cloudsEnabled();
    const double dt = glm::min((double)Globals::time.getSimDeltaSec(), 0.25);
    // The shared wind ("Sky/Wind"), x the layer's speed scale.
    m_cloudWindStep = glm::dvec2(m_windParams.direction()) * ((double)glm::max(m_windParams.speed, 0.0f) * (double)c.windSpeedScale * dt);
    m_cloudWindOffset = glm::mod(m_cloudWindOffset + m_cloudWindStep, glm::dvec2(weatherPeriod));
    m_cloudEvolveOffset = std::fmod(m_cloudEvolveOffset + (double)c.evolveSpeed * dt, detailPeriod);
    // The vortex bands turn as one rigid pattern (no wind-up): the angle only, the shader takes arms x it as the phase.
    if (c.vortexEnabled)
        m_cloudVortexAngle = std::fmod(m_cloudVortexAngle + glm::radians((double)glm::max(c.vortexSpinDegPerMin, 0.0f)) / 60.0 * dt, glm::two_pi<double>());

    // THE CLOUD SHADOW MAP: two ortho cascades around the camera, each as SNAPSHOTS (CloudShadowSnapshot). The consumers
    // read a cascade's FRONT snapshot; its BACK one is rendered ONE TILE PER FRAME (4^split tiles: "Near / Far update
    // split") in the cascade's other layer and becomes the front with its last tile. So the cost is small and the same
    // every frame, whatever moves: no event renders a whole map (the first one, a changed extent and a camera that left
    // the front aside).
    // * THE MAP IS A HORIZONTAL GRID FIXED TO THE CLOUDS: a texel is a column of NOISE space (world - the wind) at the
    //   main layer's middle, on whole texels, and its line runs along the snapshot's sun through that point. So every
    //   snapshot samples the SAME columns of the cloud field - a swap changes only what really changed (the clouds'
    //   shape, the sun) - and the map drifts with the wind by itself: a tile is rendered where the column lies NOW.
    // * The sun moves on (the sun cycle). The lookup takes a point along TODAY's sun to the layer's middle and reads the
    //   column there, so the shadows follow the sun between snapshots; a snapshot's own direction only tilts its lines.
    // * THE LOOKUP'S WINDOW IS AROUND THE CAMERA, not the map: the map is larger than the window by a margin, and the
    //   camera moves inside it. The border between the cascades (and to the mean past the far one) then moves with the
    //   camera every frame, not in a step at each swap.
    // All of it is in the lookup's planes (m_cloudShadowU / V / A / Window), worked out here in double: the shaders pay
    // nothing for it.
    const glm::dvec3 sun = glm::normalize(glm::dvec3(m_skyParams.sunDirection));
    const bool shadowOn = enabled && c.shadows && sun.y > 0.01;
    m_cloudShadowDrawCount = 0;
    m_cloudShadowRendered = shadowOn;
    m_cloudShadowWind += m_cloudWindStep;
    if (!shadowOn)
    {
        for (CloudShadowCascade& cascade : m_cloudShadow)
        {
            cascade.frontValid = false;
            cascade.tile = 0;
        }
        m_cloudShadowCamMapValid = false;
        return;
    }
    const glm::dvec3 camPos(camera.position);
    const double extents[2] = { glm::max((double)c.shadowNearKm, 0.1) * 1000.0, glm::max((double)c.shadowFarKm, 0.2) * 1000.0 };
    const int splits[2] = { glm::clamp(c.shadowNearSplit, 0, (int)CloudPipeline::SHADOW_MAX_SPLIT), glm::clamp(c.shadowFarSplit, 0, (int)CloudPipeline::SHADOW_MAX_SPLIT) };
    const double layerMiddle = 0.5 * ((double)cloudMainBottom(c) + (double)cloudMainTop(c));
    const double frameSec = glm::clamp(Globals::time.getDeltaSec(), 1.0 / 240.0, 0.1);
    // A point's place in the map: where the sun ray from it meets the layer's middle - its xz + the slope x its depth
    // below the middle - in noise space. The camera's, and how fast that moves (the camera, the wind, the sun).
    const double lever = layerMiddle - camPos.y;
    const glm::dvec2 sunSlope = glm::dvec2(sun.x, sun.z) / glm::max(sun.y, 0.02);
    const glm::dvec2 camMap = glm::dvec2(camPos.x, camPos.z) + sunSlope * lever - m_cloudShadowWind;
    glm::dvec2 camMapSpeed(0.0);
    if (m_cloudShadowCamMapValid && glm::length(camMap - m_cloudShadowCamMap) < 0.1 * extents[0]) // else a teleport
        camMapSpeed = (camMap - m_cloudShadowCamMap) / frameSec;
    m_cloudShadowCamMap = camMap;
    m_cloudShadowCamMapValid = true;
    for (uint32 i = 0; i < CloudPipeline::SHADOW_CASCADES; ++i)
    {
        CloudShadowCascade& cascade = m_cloudShadow[i];
        const double extent = extents[i];
        const double texel = extent / CloudPipeline::SHADOW_RESOLUTION;
        // The map's margin around the lookup's window (uv): how far the camera may be from a snapshot's middle.
        const double margin = glm::min(150.0 + 0.02 * extent, 0.2 * extent) / extent;
        const double window = 0.5 - margin;
        const auto begin = [&](CloudShadowSnapshot& s, uint32 layer, const glm::dvec2& centre)
        {
            s = CloudShadowSnapshot{ .centre = glm::floor(centre / texel + 0.5) * texel, .sun = sun, .extent = extent, .layer = layer };
        };
        // One tile of a snapshot, where its columns lie now.
        const auto draw = [&](const CloudShadowSnapshot& s, uint32 split, uint32 tile)
        {
            const uint32 tileSize = CloudPipeline::SHADOW_RESOLUTION >> split;
            const uint32 tilesPerSide = 1u << split;
            const glm::dvec2 world = s.centre + m_cloudShadowWind;
            m_cloudShadowDraws[m_cloudShadowDrawCount++] = CloudPipeline::ShadowDraw{
                .centre = glm::vec4((float)(world.x - camPos.x), (float)lever, (float)(world.y - camPos.z), (float)texel),
                .sun = glm::vec4(glm::vec3(s.sun), 0.0f),
                .layer = s.layer,
                .cascade = i,
                .tileX = (tile % tilesPerSide) * tileSize,
                .tileY = (tile / tilesPerSide) * tileSize,
                .tileSize = tileSize };
        };

        bool frontLost = !cascade.frontValid || cascade.front.extent != extent;
        if (!frontLost) // half the window is off the map (a teleport, or faster than the margin allows)
        {
            const glm::dvec2 off = glm::abs(camMap - cascade.front.centre) / extent;
            frontLost = glm::max(off.x, off.y) > 0.5 - 0.5 * window;
        }
        if (frontLost)
        {
            begin(cascade.front, i * 2, camMap);
            draw(cascade.front, 0, 0); // whole, now
            cascade.frontValid = true;
            cascade.tile = 0;
        }
        else
        {
            if (cascade.tile == 0)
            {
                cascade.split = (uint32)splits[i];
                // Centred AHEAD of the camera: where it is halfway through the time this snapshot is shown (built over
                // `tiles` frames, then shown while the next one is built) - at most the margin ahead.
                const double tiles = (double)(1u << (2 * cascade.split));
                glm::dvec2 lead = camMapSpeed * (1.5 * tiles * frameSec);
                const double leadLength = glm::length(lead);
                if (leadLength > margin * extent)
                    lead *= margin * extent / leadLength;
                begin(cascade.back, cascade.front.layer ^ 1u, camMap + lead);
            }
            draw(cascade.back, cascade.split, cascade.tile);
            if (++cascade.tile >= (1u << (2 * cascade.split)))
            {
                cascade.front = cascade.back; // complete before this frame's first reader: the pass runs ahead of them all
                cascade.tile = 0;
            }
        }

        // The lookup of the front, as planes over a camera-relative point p: the map's u and v at the place where
        // TODAY's sun ray from p meets the layer's middle (p.xz + the slope x p's depth below the middle, - the wind), and
        // the along-light coordinate = p's height over the middle along the SNAPSHOT's sun. The window: the lookup fades
        // out around the CAMERA's place in the map, not at the map's border.
        const CloudShadowSnapshot& f = cascade.front;
        const double invExtent = 1.0 / f.extent;
        const glm::dvec2 uvCam = (camMap - f.centre) * invExtent + 0.5;
        const double invFrontUp = 1.0 / glm::max(f.sun.y, 0.02);
        m_cloudShadowU[i] = glm::vec4((float)invExtent, (float)(-sunSlope.x * invExtent), 0.0f, (float)uvCam.x);
        m_cloudShadowV[i] = glm::vec4(0.0f, (float)(-sunSlope.y * invExtent), (float)invExtent, (float)uvCam.y);
        m_cloudShadowA[i] = glm::vec4(0.0f, (float)invFrontUp, 0.0f, (float)(-lever * invFrontUp));
        m_cloudShadowWindow[i] = glm::vec4((float)f.layer, (float)window, (float)(1.0 / glm::min(1.0 / 6.0, 0.5 * window)), 0.0f);
    }
}

// THE SMOKE'S SUN OPTICAL-DEPTH VOLUME (SmokePipeline, smoke_shadow.inc.glsl): two cubes in SUN SPACE around the camera
// (x, y across the light, z away from the sun), each on whole texels of its own grid, so a still sun and a moving camera
// sample the same world points. Built every frame from this frame's sun, so the boxes follow the sun cycle.
void RendererState::buildUboSmoke()
{
    const SmokeParams& s = Globals::settings.smoke;
    // THE GROUND FOG's cascades (ground_fog.inc.glsl): squares around the camera, each on whole texels of its own grid.
    m_groundFogActive = m_sceneViewCount == 1 && s.enabled && s.groundFog && m_terrain.getHeightMap().getWorldSizes().x > 0.0f;
    if (m_groundFogActive)
    {
        const glm::dvec2 camXZ(m_cameraPos.x, m_cameraPos.z);
        double texel = (double)glm::clamp(s.groundFogTexel, 1.0f, 16.0f);
        for (uint32 c = 0; c < SmokePipeline::GROUND_FOG_CASCADES; ++c, texel *= 4.0)
        {
            const double size = texel * SmokePipeline::GROUND_FOG_RESOLUTION;
            const glm::dvec2 origin = glm::floor(camXZ / texel) - double(SmokePipeline::GROUND_FOG_RESOLUTION / 2);
            const glm::dvec2 camUv = (camXZ - origin * texel) / size;
            m_groundFogOrigins[c] = glm::ivec2(origin);
            m_groundFogUv[c] = glm::vec4((float)(1.0 / size), (float)camUv.x, (float)camUv.y, (float)texel);
        }
    }

    m_smokeShadowActive = s.enabled && s.shadows && (m_smokePipeline.getCascadeCount() > 0 || (m_groundFogActive && s.groundFogShadow));
    if (!m_smokeShadowActive)
        return;

    const glm::dvec3 z = -glm::dvec3(skySunDirection(m_skyParams));
    const glm::dvec3 x = glm::normalize(glm::cross(std::abs(z.y) < 0.99 ? glm::dvec3(0.0, 1.0, 0.0) : glm::dvec3(1.0, 0.0, 0.0), z));
    const glm::dvec3 y = glm::cross(z, x);
    const glm::dvec3 cam = glm::dvec3(m_cameraPos);
    const glm::dvec3 camLight(glm::dot(cam, x), glm::dot(cam, y), glm::dot(cam, z));
    const double sizes[SmokePipeline::SHADOW_CASCADES] = { (double)glm::max(s.shadowNearSize, 16.0f), (double)glm::max(s.shadowFarSize, 128.0f) };
    for (uint32 c = 0; c < SmokePipeline::SHADOW_CASCADES; ++c)
    {
        const double size = sizes[c];
        const glm::dvec3 cell(size / SmokePipeline::SHADOW_RESOLUTION, size / SmokePipeline::SHADOW_RESOLUTION, size / SmokePipeline::SHADOW_SLICES);
        const glm::dvec3 minLight = glm::floor(camLight / cell) * cell - 0.5 * size; // the camera at the middle, on whole texels
        SmokePipeline::ShadowCascade& cascade = m_smokeShadowCascades[c];
        cascade.origin = glm::vec3(x * minLight.x + y * minLight.y + z * minLight.z);
        cascade.axisX = glm::vec3(x);
        cascade.axisY = glm::vec3(y);
        cascade.axisZ = glm::vec3(z);
        cascade.texel = (float)cell.x;
        cascade.slice = (float)cell.z;
        // uvw of a camera-relative point p: (dot(p, axis) + the camera's own coordinate in the box) / size.
        const glm::dvec3 camUvw = (camLight - minLight) / size;
        m_smokeShadowU[c] = glm::vec4(glm::vec3(x / size), (float)camUvw.x);
        m_smokeShadowV[c] = glm::vec4(glm::vec3(y / size), (float)camUvw.y);
        m_smokeShadowW[c] = glm::vec4(glm::vec3(z / size), (float)camUvw.z);
    }
}

// Sun shadow route: the PCSS cascade matrices (also consumed CPU-side via getSunCascadeViewProj) unless RT sun
// shadows replace them (then the last ones stay), and their penumbra scale.
void RendererState::buildUboSunShadow(const Camera& camera)
{
    // Use the effective flag: with RT off (or RT-sun off) the PCSS cascades supply the sun shadow.
    if (rtSunShadowActive(m_rtParams))
    {
        m_numSunCascades = 0;
        return;
    }
    const glm::ivec2 viewportSize = m_viewportRect.getSize();
    const float aspect = (float)viewportSize.x / (float)viewportSize.y;
    // The ground focus (setFocusGround) is a real focus too: spheres around the terrain under the camera.
    const glm::vec3 groundFocus = defaultSceneFocus();
    computeSunCascades(camera, aspect, m_skyParams.sunDirection,
        m_sceneFocusFrozen ? &m_frozenSceneFocus : m_sceneFocusEnabled ? &m_sceneFocus : m_haveFocusGround ? &groundFocus : nullptr,
        m_shadowParams.maxDistance, m_shadowParams.splitLambda, m_shadowParams.casterPad, m_sunCascadeViewProj);
    m_numSunCascades = RendererVKLayout::NUM_SHADOW_CASCADES;
    // PCSS penumbra scale per cascade (the shader's former pcssSunSizeTexels): the physical penumbra
    // over a world gap g spans 2 g tan(sunRadius); a PCF disk of radius r ramps over ~2r, so the
    // radius is g tan(sunRadius), and gapNorm * depthRange / texelWorldSize converts it to texels.
    // depthRange and texelWorldSize ride in the matrices' bottom rows (computeSunCascades).
    static_assert(RendererVKLayout::NUM_SHADOW_CASCADES == 4, "cascadeSunSizeTexels is one vec4");
    const float cosT = glm::clamp(m_skyParams.sunAngularCos, 0.5f, 0.9999999f);
    const float tanT = std::sqrt(1.0f - cosT * cosT) / cosT;
    for (uint32 c = 0; c < RendererVKLayout::NUM_SHADOW_CASCADES; ++c)
    {
        const float texelWorldSize = m_sunCascadeViewProj[c][1][3];
        const float depthRange = m_sunCascadeViewProj[c][2][3];
        m_cascadeSunSizeTexels[c] = tanT * depthRange / glm::max(texelWorldSize, 1e-6f);

        // The shadow cull's caster test: Gribb-Hartmann planes of the cascade's clip volume (zero-to-one depth). The
        // bottom row is structurally [0 0 0 1]; its slots hold the packed scalars above.
        const glm::mat4& m = m_sunCascadeViewProj[c];
        const glm::vec4 rx(m[0][0], m[1][0], m[2][0], m[3][0]);
        const glm::vec4 ry(m[0][1], m[1][1], m[2][1], m[3][1]);
        const glm::vec4 rz(m[0][2], m[1][2], m[2][2], m[3][2]);
        const glm::vec4 rw(0.0f, 0.0f, 0.0f, 1.0f);
        const glm::vec4 planes[6] = { rw + rx, rw - rx, rw + ry, rw - ry, rz, rw - rz };
        for (uint32 p = 0; p < 6; ++p)
            m_cascadePlanes[c * 6 + p] = planes[p] / glm::max(glm::length(glm::vec3(planes[p])), 1e-6f);
    }
}

// The force fields' SAMPLED SHELL TIER bake box (m_forceBakeMin / InvSize: one fit, two results) and the bake's
// on / off (ForceFieldState::setShellBakeActive).
void RendererState::buildUboForce()
{
    const ForceFieldParams& force = m_force.getParams();

    // SAMPLED SHELL TIER: fit the bake volume over the union of the LARGE drawable emitters'
    // support boxes (+ margin) - the FIXED texel grid's resolution then self-adjusts to the active
    // spread. No qualifying emitter = no bake dispatch and the FS branch stays cold. The radius is >= 1 m (the tweak min).
    glm::vec3 bakeLo(FLT_MAX), bakeHi(-FLT_MAX);
    const float sampledRadius = glm::max(force.sampledShellRadius, 1.0f);
    for (const RendererVKLayout::ForceEmitterGpu& e : m_force.getEmitters())
    {
        if ((e.teamFlags.y & RendererVKLayout::FORCE_FLAG_ACTIVE) == 0u
            || (e.teamFlags.y & RendererVKLayout::FORCE_FLAG_PASSIVE) != 0u
            || e.outputParams.y <= 0.0f
            || RendererVKLayout::forceEmitterVisibleRadius(e) < sampledRadius)
            continue;
        // The proxy's support AABB (the forceEmitterBounds rule): the output line +- side.
        const float R = e.posReach.w;
        const float m = glm::abs(1.0f - 2.0f * e.dirFocus.w);
        const float side = 0.5f * R * (1.0f + m) * e.outputParams.w * 1.03f;
        const glm::vec3 a = glm::vec3(e.posReach);
        const glm::vec3 b = a + glm::vec3(e.dirFocus) * R;
        bakeLo = glm::min(bakeLo, glm::min(a, b) - side);
        bakeHi = glm::max(bakeHi, glm::max(a, b) + side);
    }
    // VIEW FOOTPRINT CLIP (XZ): the volume only has to cover what is on screen. The four corner
    // rays hit the union's height band at eight points; their XZ box (+ "Volume view margin") clips
    // the fit, so the fixed texel grid follows the zoom instead of stretching over every large
    // bubble in the world - a 7 m bubble 100 m off-screen no longer halves a 40 m shell's
    // resolution. Outside the clipped fit the volume reads border black, but that boundary lies
    // outside the view by construction. A ray that misses the band (camera looking up: the
    // free-fly editor camera) leaves the union unclipped.
    if (bakeLo.x <= bakeHi.x && force.shellVolumeViewMargin > 0.0f && !self().isVrEnabled())
    {
        const glm::mat4 invViewProj = glm::inverse(self().getCenterViewProj());
        glm::vec2 footLo(FLT_MAX), footHi(-FLT_MAX);
        bool valid = true;
        for (int c = 0; c < 4 && valid; ++c)
        {
            const glm::vec2 ndc((c & 1) ? 1.0f : -1.0f, (c & 2) ? 1.0f : -1.0f);
            glm::vec4 p0 = invViewProj * glm::vec4(ndc, 0.0f, 1.0f);
            glm::vec4 p1 = invViewProj * glm::vec4(ndc, 1.0f, 1.0f);
            p0 /= p0.w;
            p1 /= p1.w;
            // Reversed-Z or not, the point FARTHER from the camera is on the far side of the ray.
            const glm::vec3 d0 = glm::vec3(p0) - m_cameraPos, d1 = glm::vec3(p1) - m_cameraPos;
            const glm::vec3 dir = glm::dot(d1, d1) > glm::dot(d0, d0) ? d1 : d0;
            for (const float yPlane : { bakeLo.y, bakeHi.y })
            {
                const float t = glm::abs(dir.y) > 1e-6f ? (yPlane - m_cameraPos.y) / dir.y : -1.0f;
                if (t < 0.0f)
                {
                    valid = false; // the corner ray never reaches the band
                    break;
                }
                const glm::vec3 hit = m_cameraPos + dir * t;
                footLo = glm::min(footLo, glm::vec2(hit.x, hit.z));
                footHi = glm::max(footHi, glm::vec2(hit.x, hit.z));
            }
        }
        if (valid)
        {
            footLo -= force.shellVolumeViewMargin;
            footHi += force.shellVolumeViewMargin;
            bakeLo.x = glm::max(bakeLo.x, footLo.x);
            bakeLo.z = glm::max(bakeLo.z, footLo.y);
            bakeHi.x = glm::min(bakeHi.x, footHi.x);
            bakeHi.z = glm::min(bakeHi.z, footHi.y);
            if (bakeLo.x >= bakeHi.x || bakeLo.z >= bakeHi.z)
                bakeLo = glm::vec3(FLT_MAX); // every large bubble is off-screen: no bake this frame
        }
    }
    m_force.setShellBakeActive(bakeLo.x <= bakeHi.x);
    if (m_force.isShellBakeActive())
    {
        const glm::vec3 margin = (bakeHi - bakeLo) * 0.02f + 1.0f; // ~2 filter texels of slack
        bakeLo -= margin;
        bakeHi += margin;
        m_forceBakeMin = bakeLo;
        m_forceBakeInvSize = 1.0f / glm::max(bakeHi - bakeLo, glm::vec3(1e-3f));
    }
    else
    {
        m_forceBakeMin = glm::vec3(0.0f);
        m_forceBakeInvSize = glm::vec3(0.0f);
    }
}

// The terrain wetness clipmap's tick (m_wetTick), and the splat textures reported to the mip streamer.
void RendererState::buildUboTerrain()
{
    // Terrain wetness clipmap window: TERRAIN_WET_RES texels of texelSize centred on the scene focus, its
    // origin an integer lattice coord (the shaders address the toroidal image by lattice & (RES-1)).
    // The compute pass carries a texel's wetness only if its coord was inside the LAST TICK's window, so
    // a window that was not live last frame (first enable, re-enable) parks the previous origin out of
    // range and every texel starts dry instead of inheriting a stale slot.
    //
    // FIXED TICK ("Terrain/Water/Update rate (Hz)"): the pass runs only when the accumulated sim delta
    // reaches the tick interval, and integrates that whole delta at once. Per frame the change was below
    // the R16F image's representable step at high fps and rounded away, so wetness depended on the
    // framerate. Between ticks the pass is skipped and the reader keeps the last tick's layer + origin.
    // SIM delta (frozen by the global pause, like the particles), capped so a hitch cannot dry the map.
    m_wetTick = m_terrain.advanceWetness(oc::min((float)Globals::time.getSimDeltaSec(), 0.25f), self().sceneFocusOrCamera());
    // The snow site map's window and tick (Snow.md): on the WALL clock - the shelters are the world's, not the sim's.
    m_snowSiteTick = m_snowSitePipeline.advance(snowSiteWanted(), (float)Globals::time.getDeltaSec(), self().sceneFocusOrCamera());
    // The snow's tracks (Snow.md "The deformation"): while the snow lies with its depth and "Tracks" on. The stamps go in
    // from here to present (addSnowTrack / addSnowCrater read m_snowDeformLive).
    {
        const WeatherSettings& w = Globals::settings.weather;
        m_snowDeformTick = m_snowDeformPipeline.advance(snowActive() && w.snowDepth && w.tracks, m_snowClearRequested, self().sceneFocusOrCamera(),
            m_snowfallTotal);
        m_snowClearRequested = false;
        m_snowDeformLive = m_snowDeformTick.active;
    }
    // The splat textures belong to no rendered instance's material, so the projected-size priority pass
    // never sees them - report them here instead: terrain tiles them across the whole view, so they can
    // always display roughly a screen's worth of texels.
    if (m_terrain.getSplatBaseMaterial() >= 0)
    {
        const float log2Screen = std::log2((float)oc::max(m_windowSize.x, m_windowSize.y) * 2.0f);
        for (const uint16 texIdx : m_terrain.getSplatTextures())
            Globals::textureStreamer.noteUse(texIdx, log2Screen);
    }
}

// EVERY UBO VALUE, by subject: one line per GLSL member u_<name> (UboBlock::add / addArray) with its SOURCES - the
// settings variables it reads (LOCKABLE: a constant while they are all locked), or UboLive (it also reads the camera,
// the clock, the sun, the wind, a readback or a value the outside pushes per frame: never baked). Moving a value between
// the two is editing its sources. A value two lambdas need comes from a helper above (or a Settings helper like
// oceanWorldScaled), so they cannot drift. The live values' frame state is the buildUbo* steps' (buildFrameUbo).
// Registered once (registerUboLocks); the lambdas run every build and capture references to Globals::settings members or
// `this`.
void RendererState::registerUboValues(UboBlock& list)
{
    using namespace RendererVKLayout;
    // Live values several sections derive from: the swash run-up reach (from the wave-amplitude readback) and the
    // waterline band gating the fog's FFT wave taps (fog_waveBand).
    const auto oceanSwashReach = [this] { return getOceanSwashAmp() * (m_oceanSimPipeline.getWaveTrough() + 0.25f); };
    const auto oceanWaveBand = [this]
    {
        const float waveTrough = m_oceanSimPipeline.getWaveTrough();
        return m_oceanSimPipeline.isOceanEnabled() ? glm::max(waveTrough * 2.0f + 0.5f, getOceanSwashAmp() * (waveTrough + 0.25f)) : 0.0f;
    };
    {
        // ---- The frame: the views (m_views: [VIEW_CENTER] = the centre / combined view - the only one on desktop; in VR
        // sized to the union of both eyes' FOV, so the shared world-space passes cover what either eye sees - [1] = left
        // eye, [2] = right eye; shaders pick through g_viewIndex: ubo.inc.glsl's u_mvp, u_viewPos, ...), the screen, the time
        list.addArray("views_mvp", NUM_UBO_VIEWS, [this](uint32 v) { return m_views[v].mvp; }, UboLive);
        list.addArray("views_invMvp", NUM_UBO_VIEWS, [this](uint32 v) { return m_views[v].invMvp; }, UboLive);         // inverse(mvp), in double: the world position from depth + screen uv
        list.addArray("views_prevMvp", NUM_UBO_VIEWS, [this](uint32 v) { return m_views[v].prevMvp; }, UboLive);       // last frame's mvp: a world position to last frame's screen
        list.addArray("views_prevInvMvp", NUM_UBO_VIEWS, [this](uint32 v) { return m_views[v].prevInvMvp; }, UboLive); // last frame's inverse(mvp)
        list.addArray("views_reprojClip", NUM_UBO_VIEWS, [this](uint32 v) { return m_views[v].reprojClip; }, UboLive); // prevMvp * inverse(mvp), fused in double
        list.addArray("views_rayFromNdc", NUM_UBO_VIEWS, [this](uint32 v) { return m_views[v].rayFromNdc; }, UboLive); // the view ray from NDC + forward (writeView)
        list.addArray("views_viewPos", NUM_UBO_VIEWS, [this](uint32 v) { return m_views[v].viewPos; }, UboLive);       // xyz = world position
        list.addArray("frustumPlanes", 6, [this](uint32 i) { return glm::vec4(m_centerFrustum.planes[i]); }, UboLive); // the centre view's frustum
        // The render target (px) and 1 / it; the render rect's min and size in [0,1] of the target.
        list.add("screenSize", [this] { const glm::vec2 s(m_renderExtent); return glm::vec4(s, 1.0f / s); }, UboLive);
        list.add("viewportRect", [this] { const glm::vec2 s(m_renderExtent); return glm::vec4(glm::vec2(m_renderRect.min) / s, glm::vec2(m_renderRect.getSize()) / s); }, UboLive);
        list.add("viewportInvSize", [this] { const glm::vec2 s(m_renderExtent); return 1.0f / (glm::vec2(m_renderRect.getSize()) / s); }, UboLive); // 1 / viewportRect.zw
        list.add("taaJitter", [this] { return m_taaJitter; }, UboLive);         // xy = this frame's TAA jitter (NDC), zw = last frame's
        list.add("frameIndex", [this] { return m_uboFrameIndex; }, UboLive);    // monotonic (RNG / temporal rotation)
        list.add("timeSeconds", [this] { return m_frameTime; }, UboLive);       // SIM time (s): stops with the global pause
        list.add("mipPixelScale", [this] { return m_mipPixelScale; }, UboLive); // px per (size / distance): the LOD metric
        list.add("sceneFocus", [this] { return self().sceneFocusOrCamera(); }, UboLive); // every distance-based quality falloff measures from it
    }
    {
        // ---- Sky ("Sky")
        const SkyParams& s = Globals::settings.sky;
        list.add("sunDirection", [&s] { return skySunDirection(s); }, UboLive); // unit, toward the sun
        list.add("sunColor", [&s] { return s.sunColor * s.sunIntensity; }, UboLive);
        list.add("sunTransmittance", [&s] { return sunTransmittance(s); }, UboLive);
        // Solar eclipse: the moon-covered sun fraction, so every sun consumer dims consistently.
        list.add("sunVisible", [&s] { return skySunVisible(s); }, UboLive);
        // 1 while the sun's radiance at the ground is above 0; 0 below the horizon (sunTransmittance is 0 there) and in a
        // full eclipse. A shader path whose only result is a factor on the sun's light tests this (the trees' shadow search).
        list.add("sunLit", [&s]
            {
                const glm::vec3 radiance = sunTransmittance(s) * s.sunColor * (s.sunIntensity * skySunVisible(s));
                return glm::max(glm::max(radiance.x, radiance.y), radiance.z) > 0.0f ? 1.0f : 0.0f;
            }, UboLive);
        list.add("skyUp", [&s] { return skyUpAxis(s); }, UboLive); // unit
        // The below-horizon ground's direct sun (atmosphere.inc.glsl skyGroundSun, constant over directions).
        list.add("sky_groundSun", [&s]
            {
                const float cosSun = glm::max(glm::dot(skySunDirection(s), skyUpAxis(s)), 0.0f);
                return s.groundColor * s.groundIntensity * sunTransmittance(s) * (s.sunColor * s.sunIntensity) * (skySunVisible(s) * cosSun / glm::pi<float>());
            }, UboLive);
        list.add("ambientColor", [&s] { return s.ambientColor * s.ambientIntensity; }, UboLive);
        list.add("sky_betaRayleigh", [&] { return skyBetaRayleigh(s); }, s.rayleighScatter);
        list.add("sky_betaMie", [&] { return skyBetaMie(s); }, s.mieScatter, s.humidity);
        // The multiple-scattering light at ATMOS_MS_LOW / ATMOS_MS_HIGH (buildUboSky): the sun and the sky-radiance light in it.
        list.add("sky_multiScatterLow", [this] { return m_skyMultiScatter[0]; }, UboLive);
        list.add("sky_multiScatterHigh", [this] { return m_skyMultiScatter[1]; }, UboLive);
        // Its sources include the Runtime sun-cycle tweaks: live, so the day / night scale reaches the shaders every frame.
        list.add("sky_radiance", [&] { return skyRadianceNow(s); }, s.skyRadianceColor, s.skyRadianceIntensity, s.sunCycle, s.nightSkyRadiance);
        list.add("sky_sunAngularCos", s.sunAngularCos);
        list.add("sky_sunDiscSin", [&] { return discSin(s.sunAngularCos, 1e-12f); }, s.sunAngularCos);
        list.add("sky_groundAlbedo", [&] { return s.groundColor * s.groundIntensity; }, s.groundColor, s.groundIntensity);
        list.add("sky_groundHorizon", [&] { return glm::clamp(s.groundHorizon, 0.0f, 1.0f); }, s.groundHorizon);
        list.add("sky_moonDirection", [&] { return skyMoonDirection(s); }, s.moonDirection);
        list.add("sky_moonCos", [&] { return skyMoonCos(s); }, s.moonSizeDeg);
        list.add("sky_moonSin", [&] { return discSin(skyMoonCos(s), 1e-8f); }, s.moonSizeDeg);
        list.add("sky_nebulaAxis", [&] { return glm::normalize(s.nebulaAxis); }, s.nebulaAxis);
        // Sun glow, moon brightness, star density and nebula intensity: floored at their tweak mins (0.01) - no GPU off-test.
        list.add("sky_sunGlow", [&] { return glm::max(s.sunGlow, 0.01f); }, s.sunGlow);
        list.add("sky_scatterBoost", s.scatterBoost);
        list.add("sky_saturation", s.saturation);
        list.add("sky_mieG", s.mieG);
        // The haze's sharp lobe (atmosHazePhase) and its background share (atmosDensity).
        list.add("sky_hazeSharpG", [&] { return glm::clamp(s.hazeSharpG, 0.0f, 0.99f); }, s.hazeSharpG);
        list.add("sky_hazeSharpShare", [&] { return glm::clamp(s.hazeSharpShare, 0.0f, 1.0f); }, s.hazeSharpShare);
        list.add("sky_hazeBackground", [&] { return skyHazeBackground(s); }, s.hazeBackground);
        list.add("sky_moonBrightness", [&] { return glm::max(s.moonBrightness, 0.01f); }, s.moonBrightness);
        list.add("sky_starDensity", [&] { return glm::max(s.starDensity, 0.01f); }, s.starDensity);
        list.add("sky_starSize", s.starSize);
        list.add("sky_starSizeVariation", s.starSizeVar);
        list.add("sky_starBrightness", s.starBrightness);
        list.add("sky_starColorVariation", s.starColorVar);
        list.add("sky_nebulaIntensity", [&] { return glm::max(s.nebulaIntensity, 0.01f); }, s.nebulaIntensity);
        list.add("sky_nebulaScale", s.nebulaScale);
        list.add("sky_nebulaBandWidth", [&] { return glm::max(s.nebulaBandWidth, 0.01f); }, s.nebulaBandWidth);
        list.add("sky_nebulaDust", s.nebulaDust);
        list.add("sky_rayleighHeight", s.rayleighHeight);
        list.add("sky_mieHeight", s.mieHeight);
        list.add("sky_mieExtinction", [&] { return skyMieExtinction(s); }, s.mieExtinction, s.humidity);
        list.add("sky_ozone", s.ozone);
    }
    {
        // ---- Clouds ("Sky/Clouds")
        const CloudParams& c = Globals::settings.clouds;
        // Live (buildUboClouds: the wind, the evolve drift, the shadow cascades' snapshots). The Beer shadow map's lookup
        // per cascade (cloud_shadow.inc.glsl): planes over a point relative to the centre view's camera, xyz . p + w -
        // the map's u and v, and the along-light coordinate (m) - and the window: x = the array layer of the front
        // snapshot, y = the half size of the lookup's window around the camera (uv), z = 1 / its fade band.
        list.addArray("clouds_shadowU", CloudPipeline::SHADOW_CASCADES, [this](uint32 i) { return m_cloudShadowU[i]; }, UboLive);
        list.addArray("clouds_shadowV", CloudPipeline::SHADOW_CASCADES, [this](uint32 i) { return m_cloudShadowV[i]; }, UboLive);
        list.addArray("clouds_shadowA", CloudPipeline::SHADOW_CASCADES, [this](uint32 i) { return m_cloudShadowA[i]; }, UboLive);
        list.addArray("clouds_shadowWindow", CloudPipeline::SHADOW_CASCADES, [this](uint32 i) { return m_cloudShadowWindow[i]; }, UboLive);
        list.add("clouds_enabled", [this] { return cloudsEnabled(); }, UboLive);        // the march runs this frame
        list.add("clouds_shadowRendered", [this] { return m_cloudShadowRendered; }, UboLive);
        list.add("clouds_windStep", [this] { return glm::vec3((float)m_cloudWindStep.x, 0.0f, (float)m_cloudWindStep.y); }, UboLive); // the field's world displacement this frame
        // The sky-map clouds' history weight per march of a texel: exp(-3 dt / T) reaches 95 % of a change in T seconds,
        // at any frame rate; a texel marches every SKY_UPDATE_FRAMES frames, so dt spans that many. Real time, not sim
        // time: the camera still moves while the sim is paused. The floor ("Sky map min samples", N marches:
        // w = (N - 1) / (N + 1)) keeps the average's noise the same at a low frame rate.
        const auto skyHistory = [&c](float historySec)
        {
            const float realDt = glm::min((float)Globals::time.getDeltaSec(), 0.25f) * (float)CloudPipeline::SKY_UPDATE_FRAMES;
            const float minSampleWeight = c.skyMapMinSamples > 1.0f ? (c.skyMapMinSamples - 1.0f) / (c.skyMapMinSamples + 1.0f) : 0.0f;
            return historySec > 0.0f ? glm::max(std::exp(-3.0f * realDt / historySec), minSampleWeight) : 0.0f;
        };
        list.add("clouds_skyHistory", [&c, skyHistory] { return skyHistory(c.skyMapHistorySec); }, UboLive);
        // The ground bounce's albedo: the sky's "Ground Albedo" COLOUR (its hue, not its intensity) x the cloud "Ground albedo".
        list.add("clouds_groundBounceAlbedo", [this, &c] { return m_skyParams.groundColor * c.groundAlbedo; }, UboLive);
        list.add("clouds_giSkyHistory", [&c, skyHistory] { return skyHistory(c.giSkyHistorySec); }, UboLive);
        // The vortex's EYE LIGHT (cloud_raymarch.inc.glsl): its radiance on the axis; 1 / reach (1/m) and the reach's curve
        // power below.
        list.add("clouds_vortexLight", [&c] { return c.vortexEnabled ? c.vortexLightColor * glm::max(c.vortexLightIntensity, 0.0f) : glm::vec3(0.0f); }, UboLive);
        // The ground bounce's light at NIGHT: the sun term is 0 then and the clear sky's ambient near 0, so the ground gets
        // the night's Sky Radiance x "Night ground light", faded out by day (the day's bounce stays as it was).
        list.add("clouds_groundNightLight", [&c]
            {
                const SkyParams& s = Globals::settings.sky;
                const float night = s.sunCycle ? 1.0f - glm::smoothstep(-0.1f, 0.25f, skySunDirection(s).y) : 0.0f;
                return skyRadianceNow(s) * (night * glm::max(c.groundNightLight, 0.0f));
            }, UboLive);
        list.add("clouds_vortexLightInvReach", [&c] { return 1.0f / (glm::max(c.vortexLightReachKm, 0.05f) * 1000.0f); }, UboLive);
        list.add("clouds_vortexLightCurve", [&c] { return glm::clamp(c.vortexLightCurve, 0.25f, 8.0f); }, UboLive);
        // The eye light's shadow march (baked: a loop count) and its phase's forward peak (x the clouds' g, live).
        list.add("clouds_vortexLightSteps", [&c] { return (float)glm::max(c.vortexLightSteps, 0); }, c.vortexLightSteps);
        list.add("clouds_invVortexLightSteps", [&c] { return 1.0f / (float)glm::max(c.vortexLightSteps, 1); }, c.vortexLightSteps);
        list.add("clouds_vortexLightForward", [&c] { return glm::clamp(c.vortexLightForward, 0.0f, 1.0f); }, UboLive);
        // THE FLASHES (cloud_raymarch.inc.glsl, lightning in the clouds): one colour and 1 / radius^2 for all; per flash
        // the camera-relative x / z, the altitude and the radiance (0 = off).
        list.add("clouds_flashColor", [&c] { return c.flashColor; }, UboLive);
        list.add("clouds_flashInvRadius2", [&c] { const float r = glm::max(c.flashRadius, 1.0f); return 1.0f / (r * r); }, UboLive);
        list.addArray("clouds_flash", (uint32)CloudParams::MaxFlashes, [this, &c](uint32 i)
            {
                const glm::vec4& f = c.flashes[i];
                return glm::vec4(glm::vec2(glm::dvec2(f.x, f.z) - glm::dvec2(m_cameraPos.x, m_cameraPos.z)), f.y, glm::max(f.w, 0.0f));
            }, UboLive);
        // Noise space = world - wind (+ the seed's offset), wrapped by the weather period: the field travels WITH the wind.
        list.add("clouds_noiseOrigin", [this, &c]
            {
                const double period = cloudWeatherPeriod(c);
                const glm::dvec2 seed = glm::dvec2(cloudSeedOffset(c)) * period;
                return glm::vec2(glm::mod(glm::dvec2(m_cameraPos.x, m_cameraPos.z) - m_cloudWindOffset + seed, glm::dvec2(period)));
            }, UboLive);
        // THE MACRO COVERAGE: its origin is the same world - wind (+ seed) wrapped by ITS period; the shader gets it as a
        // SHIFT from the noise origin (nxz + shift = camera-relative + macro origin: one add, the eye offset included).
        // The seed's offset is taken in macro periods with the axes swapped: a layout of its own, not the weather's.
        list.add("clouds_macroShift", [this, &c]
            {
                const glm::dvec2 world = glm::dvec2(m_cameraPos.x, m_cameraPos.z) - m_cloudWindOffset;
                const glm::dvec3 s = cloudSeedOffset(c);
                const double weather = cloudWeatherPeriod(c), macro = cloudMacroPeriod(c);
                const glm::dvec2 noiseOrigin = glm::mod(world + glm::dvec2(s.x, s.y) * weather, glm::dvec2(weather));
                const glm::dvec2 macroOrigin = glm::mod(world + glm::dvec2(s.y, s.x) * macro, glm::dvec2(macro));
                return glm::vec2(macroOrigin - noiseOrigin);
            }, UboLive);
        list.add("clouds_invMacroPeriod", [&] { return (float)(1.0 / cloudMacroPeriod(c)); }, UboLive);
        list.add("clouds_macroVariation", [&] { return glm::max(c.macroVariation, 0.0f); }, UboLive);
        // THE VORTEX (clouds.inc.glsl, cloudVortex): the eye's centre relative to the camera (m; world-fixed, not in the
        // wind), and the band phase = arms x the accumulated spin angle.
        list.add("clouds_vortexEnabled", [&] { return c.vortexEnabled ? 1.0f : 0.0f; }, c.vortexEnabled);
        list.add("clouds_vortexStrength", [&] { return glm::clamp(c.vortexStrength, 0.0f, 1.0f); }, UboLive); // a Runtime row
        list.add("clouds_vortexUpperClearRadius", [&] { return glm::max(c.vortexUpperClearScale, 0.1f) * cloudVortexEyeScaled(c); },
            c.vortexUpperClearScale, c.vortexEyeRadiusKm, c.vortexEyeScale);
        list.add("clouds_vortexTornado", [&] { return glm::clamp(c.vortexTornado, 0.0f, 1.0f); }, c.vortexTornado);
        list.add("clouds_vortexTornadoLift", [&] { return glm::max(c.vortexTornadoLiftKm, 0.05f) * 1000.0f; }, c.vortexTornadoLiftKm);
        list.add("clouds_vortexTornadoCurve", [&] { return glm::clamp(c.vortexTornadoCurve, 0.25f, 4.0f); }, c.vortexTornadoCurve);
        list.add("clouds_vortexTornadoDrop", [&] { return glm::max(c.vortexTornadoDropKm, 0.05f) * 1000.0f; }, c.vortexTornadoDropKm);
        list.add("clouds_vortexTornadoDropCurve", [&] { return glm::clamp(c.vortexTornadoDropCurve, 0.25f, 4.0f); }, c.vortexTornadoDropCurve);
        // The wobble: the eye's sideways offset (m) over the height, turned by the spin angle so it rides with the bands.
        list.add("clouds_vortexWobble", [&] { return glm::max(c.vortexWobbleKm, 0.0f) * 1000.0f; }, c.vortexWobbleKm);
        list.add("clouds_vortexWobbleWaves", [&] { return glm::two_pi<float>() * glm::max(c.vortexWobbleWaves, 0.0f); }, c.vortexWobbleWaves);
        list.add("clouds_vortexSpinAngle", [this] { return (float)m_cloudVortexAngle; }, UboLive);
        // The fine bands: their own arm count, a tightness that winds them (fine winding 1) parallel to the arms, and
        // their phase = fine arms x the spin angle (the same rigid rotation).
        list.add("clouds_vortexBandBreakup", [&] { return glm::max(c.vortexBandBreakup, 0.0f); }, c.vortexBandBreakup);
        list.add("clouds_vortexFineBands", [&] { return glm::clamp(c.vortexFineBands, 0.0f, 1.0f); }, c.vortexFineBands);
        list.add("clouds_vortexFineArms", [&] { return (float)glm::clamp(c.vortexFineArms, 2, 32); }, c.vortexFineArms);
        list.add("clouds_vortexFineTightness", [&]
            {
                return glm::max(c.vortexTightness, 0.1f) * (float)glm::clamp(c.vortexFineArms, 2, 32) / cloudVortexArms(c) * c.vortexFineWinding;
            }, c.vortexTightness, c.vortexFineArms, c.vortexArms, c.vortexFineWinding);
        list.add("clouds_vortexFinePhase", [this, &c]
            {
                return (float)std::fmod(m_cloudVortexAngle * (double)glm::clamp(c.vortexFineArms, 2, 32), glm::two_pi<double>());
            }, UboLive);
        list.add("clouds_vortexCentre", [this, &c]
            {
                return glm::vec2(glm::dvec2(c.vortexCentreXKm, c.vortexCentreZKm) * 1000.0 - glm::dvec2(m_cameraPos.x, m_cameraPos.z));
            }, UboLive);
        list.add("clouds_vortexPhase", [this, &c] { return (float)std::fmod(m_cloudVortexAngle * (double)cloudVortexArms(c), glm::two_pi<double>()); }, UboLive);
        list.add("clouds_vortexOuterRadius", [&] { return cloudVortexOuterRadius(c); }, c.vortexEyeRadiusKm, c.vortexEyewallWidthKm, c.vortexFalloffKm);
        list.add("clouds_vortexInvOuterRadius", [&] { return 1.0f / cloudVortexOuterRadius(c); }, c.vortexEyeRadiusKm, c.vortexEyewallWidthKm, c.vortexFalloffKm);
        list.add("clouds_vortexBottomOffset", [&] { return cloudVortexBottomOffset(c); }, c.vortexEnabled, c.vortexBottomOffset);
        list.add("clouds_vortexTopOffset", [&] { return cloudVortexTopOffset(c); }, c.vortexEnabled, c.vortexTopOffset);
        list.add("clouds_vortexEyeRadius", [&] { return cloudVortexEyeScaled(c); }, c.vortexEyeRadiusKm, c.vortexEyeScale); // live: the scale is a Runtime row
        list.add("clouds_vortexEyeShape", [&] { return glm::clamp(c.vortexEyeShape, -1.0f, 1.0f); }, c.vortexEyeShape);
        list.add("clouds_vortexInvWallWidth", [&] { return 1.0f / cloudVortexWallWidth(c); }, c.vortexEyewallWidthKm);
        list.add("clouds_vortexArms", [&] { return cloudVortexArms(c); }, c.vortexArms);
        list.add("clouds_vortexHand", [&] { return cloudVortexHand(c); }, c.vortexReverse);
        list.add("clouds_vortexTightness", [&] { return glm::max(c.vortexTightness, 0.1f); }, c.vortexTightness);
        // A band = where cos(phase) passes cos(pi x width): that share of the arm spacing.
        list.add("clouds_vortexBandEdge", [&] { return std::cos(glm::pi<float>() * glm::clamp(c.vortexBandWidth, 0.05f, 0.95f)); }, c.vortexBandWidth);
        list.add("clouds_vortexGapCoverage", [&] { return glm::max(c.vortexGapCoverage, 0.01f); }, c.vortexGapCoverage);
        // The noise shear: the lookup turns by this x ln(r / radius) - the spiral's own angle (tightness / arms), mirrored with the hand.
        list.add("clouds_vortexTwist", [&]
            {
                return cloudVortexHand(c) * glm::max(c.vortexTwist, 0.01f) * glm::max(c.vortexTightness, 0.1f) / cloudVortexArms(c);
            }, c.vortexReverse, c.vortexTwist, c.vortexTightness, c.vortexArms);
        list.add("clouds_detailDrift", [this, &c] // the detail's vertical drift (m, wrapped) + the seed's offset
            {
                const double period = cloudDetailPeriod(c);
                return (float)std::fmod(m_cloudEvolveOffset + cloudSeedOffset(c).z * period, period);
            }, UboLive);
        list.add("clouds_shellBottom", [&] { return cloudShellBottom(c); },
            c.bottom, c.upperBottom, c.upperEnabled, c.vortexEnabled, c.vortexBottomOffset, UboLive);
        list.add("clouds_shellTop", [&] { return cloudShellTop(c); },
            c.bottom, c.top, c.upperBottom, c.upperTop, c.upperEnabled, c.vortexEnabled, c.vortexBottomOffset, c.vortexTopOffset, UboLive);
        list.add("clouds_invShellHeight", [&] { return 1.0f / (cloudShellTop(c) - cloudShellBottom(c)); },
            c.bottom, c.top, c.upperBottom, c.upperTop, c.upperEnabled, c.vortexEnabled, c.vortexBottomOffset, c.vortexTopOffset, UboLive);
        list.add("clouds_coverage", [&] { return cloudCoverage(c); }, c.coverage, UboLive);
        list.add("clouds_mainBottom", [&] { return cloudMainBottom(c); }, c.bottom);
        list.add("clouds_mainInvHeight", [&] { return 1.0f / (cloudMainTop(c) - cloudMainBottom(c)); }, c.bottom, c.top);
        // The main layer's REACH (the marches' band): the layer widened by the vortex bottom / top offsets.
        list.add("clouds_mainReachBottom", [&] { return cloudMainReachBottom(c); }, c.bottom, c.vortexEnabled, c.vortexBottomOffset);
        list.add("clouds_mainTop", [&] { return cloudMainReachTop(c); }, c.bottom, c.top, c.vortexEnabled, c.vortexBottomOffset, c.vortexTopOffset);
        // The sun march's reach and the aerial steps' sun path divide by the sun's elevation, floored (a low sun).
        const SkyParams& sky = Globals::settings.sky;
        list.add("clouds_invSunUpLight", [&sky] { return 1.0f / glm::max(skySunDirection(sky).y, 0.02f); }, UboLive);
        list.add("clouds_invSunUpAir", [&sky] { return 1.0f / glm::max(skySunDirection(sky).y, 0.05f); }, UboLive);
        list.add("clouds_upperEnabled", [&] { return cloudUpperOn(c) ? 1.0f : 0.0f; }, c.upperEnabled);
        list.add("clouds_upperDensity", [&] { return glm::max(c.upperDensity, 0.01f); }, c.upperDensity); // the tweak min
        list.add("clouds_upperBottom", [&] { return cloudUpperBottom(c); }, c.upperBottom);
        list.add("clouds_upperInvHeight", [&] { return 1.0f / (cloudUpperTop(c) - cloudUpperBottom(c)); }, c.upperBottom, c.upperTop);
        // The upper layer's coverage is a multiplier on the main layer's (its density already is one: the shader adds
        // it x upperDensity to the main density before "Density (1/m)").
        list.add("clouds_upperCoverage", [&] { return glm::clamp(glm::max(c.upperCoverage, 0.01f) * cloudCoverage(c), 0.0f, 1.0f); }, c.upperCoverage, c.coverage, UboLive);
        list.add("clouds_upperType", [&] { return glm::clamp(c.upperType, 0.0f, 1.0f); }, c.upperType);
        list.add("clouds_upperHeightVariation", [&] { return glm::clamp(c.upperHeightVariation, 0.0f, 0.8f); }, c.upperHeightVariation);
        list.add("clouds_shelfCount", [&] { return (float)glm::clamp(c.shelfCount, 1, 3); }, c.shelfCount); // the tweak range
        list.add("clouds_shelfStrength", [&] { return glm::max(c.shelfStrength, 0.0f); }, c.shelfStrength);
        list.add("clouds_shelfHalfThickness", [&] { return glm::clamp(c.shelfThickness, 0.005f, 0.2f); }, c.shelfThickness);
        // The shelf stack is CENTRED in the layer: the lowest at 0.5 - (count - 1) / 2 x spacing.
        list.add("clouds_shelfLowest",
            [&] { return 0.5f - 0.5f * (float)(glm::clamp(c.shelfCount, 1, 3) - 1) * glm::max(c.shelfSpacing, 0.0f); },
            c.shelfCount, c.shelfSpacing);
        list.add("clouds_shelfSpacing", [&] { return glm::max(c.shelfSpacing, 0.0f); }, c.shelfSpacing);
        list.add("clouds_invWeatherPeriod", [&] { return (float)(1.0 / cloudWeatherPeriod(c)); }, c.weatherSizeKm);
        list.add("clouds_baseFrequency", [&] { return (float)(1.0 / cloudBasePeriod(c)); }, c.weatherSizeKm, c.baseRepeats);
        list.add("clouds_baseBreakup", [&] { return glm::max(c.baseBreakupKm, 0.0f) * 1000.0f; }, UboLive); // m, x (warp - 0.5)
        list.add("clouds_detailFrequency", [&] { return (float)(1.0 / cloudDetailPeriod(c)); }, c.weatherSizeKm, c.baseRepeats, c.detailRepeats);
        list.add("clouds_extinction", c.densityScale);
        list.add("clouds_type", [&] { return glm::clamp(c.cloudType, 0.0f, 1.0f); }, c.cloudType);
        list.add("clouds_typeVariation", c.typeVariation);
        list.add("clouds_erosion", c.erosion);
        // Past "Detail distance": the detail's MEAN erosion (0.5, clouds.inc.glsl) as d * x - y - cloudRemap(d, e, 1, 0, 1)
        // with e = 0.5 x "Erosion", multiplied out.
        list.add("clouds_meanErosion", [&]
            {
                const float e = glm::clamp(0.5f * c.erosion, 0.0f, 0.99f);
                return glm::vec2(1.0f / (1.0f - e), e / (1.0f - e));
            }, c.erosion);
        list.add("clouds_curl", c.curl);
        list.add("clouds_coverageVariation", [&] { return c.coverageVariation; }, UboLive);
        // x = the floor, y = 1 / (1 - floor): clouds.inc.glsl cloudColumnCoverage.
        list.add("clouds_coverageFloor", [&] { const float f = glm::clamp(c.coverageFloor, 0.0f, 0.9f); return glm::vec2(f, 1.0f / (1.0f - f)); }, UboLive);
        // Far coverage: x (start m, 1 / (end - start) m, the far scale); clouds.inc.glsl cloudFarCoverage.
        list.add("clouds_farCoverage", [&] {
            const float start = c.farCoverageStartKm * 1000.0f;
            const float range = glm::max(c.farCoverageEndKm * 1000.0f - start, 1.0f);
            return glm::vec4(start, 1.0f / range, glm::clamp(c.farCoverage, 0.0f, 1.0f), 0.0f);
        }, UboLive);
        list.add("clouds_nearDetailRadius", c.nearDetailRadius);
        list.add("clouds_invNearDetailRadius", [&] { return 1.0f / glm::max(c.nearDetailRadius, 1e-3f); }, c.nearDetailRadius);
        list.add("clouds_baseVariation", [&] { return glm::clamp(c.baseVariation, 0.0f, 0.6f); }, c.baseVariation);
        list.add("clouds_invGroundLightDepth", [&] { return 1.0f / glm::max(c.groundLightDepth, 1.0f); }, c.groundLightDepth);
        list.add("clouds_erosionCutoff", [&] { return glm::clamp(c.erosionCutoff, 0.0f, 0.9f); }, c.erosionCutoff);
        list.add("clouds_towerVariation", [&] { return glm::clamp(c.towerVariation, 0.0f, 0.9f); }, c.towerVariation);
        // Top roundness 0..1 -> the superellipse exponent 1..6 (1 = the plain taper, 2 = a circular cap, 6 = nearly flat).
        list.add("clouds_topRoundness", [&] { return 1.0f + 5.0f * glm::clamp(c.topRoundness, 0.0f, 1.0f); }, c.topRoundness);
        list.add("clouds_baseSharpness", [&] { return glm::clamp(c.baseSharpness, 0.0f, 1.0f); }, c.baseSharpness);
        list.add("clouds_towerCoreLink", [&] { return glm::clamp(c.towerCoreLink, 0.0f, 1.0f); }, c.towerCoreLink);
        list.add("clouds_minStep", [&] { return glm::max(c.minStep, 0.25f); }, c.minStep);
        // The near ramp's rate (cloud_raymarch.inc.glsl); 0 = off: past any distance at once.
        list.add("clouds_nearStepGrowth", [&] { return c.nearStepGrowth > 0.0f ? c.nearStepGrowth : 1e9f; }, c.nearStepGrowth);
        // "Step filter": added to log2(step length, m) for the base (x) and the detail (y) noise's mip.
        list.add("clouds_stepLodBias", [&]
            {
                const float filter = glm::clamp(c.stepFilter, -8.0f, 0.0f);
                return glm::vec2(std::log2((float)(128.0 / cloudBasePeriod(c))), std::log2((float)(32.0 / cloudDetailPeriod(c)))) + filter; // CLOUD_BASE_RES, CLOUD_DETAIL_RES
            }, c.stepFilter, c.weatherSizeKm, c.baseRepeats, c.detailRepeats);
        list.add("clouds_spatialFilter", [&] { return glm::clamp(c.spatialFilter, 0.0f, 1.0f); }, c.spatialFilter);
        list.add("clouds_debugCostScale", [&] { return 1.0f / glm::max(c.debugCostAtRed, 1.0f); }, UboLive); // the march cost view
        list.add("clouds_jitterLattice", [&] { return c.jitterLattice ? 1.0f : 0.0f; }, c.jitterLattice);
        list.add("clouds_aerialStrength", [&] { return glm::max(c.aerialStrength, 0.01f); }, c.aerialStrength); // the tweak min
        list.add("clouds_aerialDimming", [&] { return glm::max(c.aerialDimming, 0.0f); }, c.aerialDimming);
        list.add("clouds_aerialFade", [&] { return glm::max(c.aerialFade, 0.0f); }, c.aerialFade);
        // The cloud shell's sphere radius (m): Earth's (atmosphere.inc.glsl ATMOS_R_PLANET) / "Curvature" (<= 10:
        // cloudAltitude's first-order r + R).
        list.add("clouds_shellRadius", [&] { return 6371e3f / glm::clamp(c.curvature, 1.0f, 10.0f); }, c.curvature);
        list.add("clouds_giSkyObserverRadius", [&] { return glm::max(c.giSkyObserverRadius, 0.0f); }, c.giSkyObserverRadius);
        // The HG + Draine fit to Mie scattering on water droplets (Jendersie & d'Eon 2023, "An Approximate Mie
        // Scattering Function for Fog and Cloud Rendering"), valid for diameters 5 .. 50 um.
        // The HG part's g is the droplets' DIFFRACTION peak (0.995 at 20 um: ~5400 / sr in a ~0.3 degree lobe, the size
        // of the sun disc). Behind thin cloud it scattered so much sunlight into that lobe that the lobe clipped to
        // white after the exposure - a bigger, brighter sun. "Forward peak limit" caps it: a wider, softer silver lining.
        list.add("clouds_hgG",
            [&] { return glm::min(std::exp(-0.0990567f / (glm::clamp(c.dropletSize, 5.0f, 50.0f) - 1.67154f)), glm::clamp(c.forwardPeakLimit, 0.0f, 1.0f)); },
            c.dropletSize, c.forwardPeakLimit);
        list.add("clouds_draineG", [&] { return std::exp(-2.20679f / (glm::clamp(c.dropletSize, 5.0f, 50.0f) + 3.91029f) - 0.428934f); }, c.dropletSize);
        list.add("clouds_draineAlpha", [&] { return std::exp(3.62489f - 8.29288f / (glm::clamp(c.dropletSize, 5.0f, 50.0f) + 5.52825f)); }, c.dropletSize);
        list.add("clouds_draineWeight", [&] { return std::exp(-0.599085f / (glm::clamp(c.dropletSize, 5.0f, 50.0f) - 0.641583f) - 0.665888f); }, c.dropletSize);
        list.add("clouds_ambient", c.ambient);
        list.add("clouds_groundAlbedo", c.groundAlbedo);
        list.add("clouds_powder", [&] { return c.powder; }, c.powder);
        // Sky ambient occlusion (cloud_raymarch.inc.glsl): the sample above, and its exp2 rate per unit normalized density
        // (strength x extinction x height x log2(e)); 0 = off.
        list.add("clouds_aoHeight", [&] { return glm::max(c.ambientOcclusionHeight, 1.0f); }, c.ambientOcclusionHeight);
        list.add("clouds_aoRate", [&] { return glm::max(c.ambientOcclusion, 0.0f) * c.densityScale * glm::max(c.ambientOcclusionHeight, 1.0f) * 1.44269504f; },
            c.ambientOcclusion, c.densityScale, c.ambientOcclusionHeight);
        list.add("clouds_multiScatterAttenuation", [&] { return glm::clamp(c.multiScatter, 0.0f, 0.95f); }, c.multiScatter);
        // The sun march's early out (cloud_raymarch.inc.glsl): the slowest multi-scatter octave, exp(-od min(tailExt, ms)),
        // is under 0.1 % past od = 7 / that (normalized density x metres).
        list.add("clouds_sunOdCut", [&]
            {
                const float ms = glm::clamp(c.multiScatter, 0.0f, 0.95f);
                const float tailExt = std::pow(ms, 1.0f + 1.0f / (1.0f - ms));
                return 7.0f / (glm::max(glm::min(tailExt, ms), 0.02f) * c.densityScale);
            }, c.multiScatter, c.densityScale);
        list.add("clouds_multiScatterStrength", [&] { return glm::max(c.multiScatterStrength, 0.0f); }, c.multiScatterStrength);
        list.add("clouds_maxSteps", [&] { return (float)glm::max(c.maxSteps, 16); }, c.maxSteps); // the tweak's minimum
        list.add("clouds_maxDistance", [&] { return c.maxDistanceKm * 1000.0f; }, c.maxDistanceKm);
        list.add("clouds_nearStep", [&] { return glm::max(c.nearStep, 0.5f); }, c.nearStep);
        list.add("clouds_stepsPerRay", [&] { return (float)glm::max(c.stepsPerRay, 16); }, c.stepsPerRay);   // the tweak's minimum
        list.add("clouds_lightSteps", [&] { return (float)glm::max(c.lightSteps, 1); }, c.lightSteps); // the tweak min
        list.add("clouds_invLightSteps", [&] { return 1.0f / (float)glm::max(c.lightSteps, 1); }, c.lightSteps);
        list.add("clouds_lightFirstStep", [&] { return glm::max(c.lightFirstStep, 0.0f); }, c.lightFirstStep); // 0 = the quadratic spacing
        list.add("clouds_lightDistance", c.lightDistance);
        list.add("clouds_temporalBlend", [&] { return glm::clamp(c.temporalBlend, 0.0f, 0.98f); }, c.temporalBlend);
        list.add("clouds_invDetailDistance", [&] { return 1.0f / (glm::max(c.detailDistanceKm, 0.5f) * 1000.0f); }, c.detailDistanceKm);
        list.add("clouds_shadowStrength", [&] { return glm::clamp(c.shadowStrength, 0.0f, 1.0f); }, c.shadowStrength);
        // How much the shadows are replaced by the layer's MEAN (0 = the map, 1 = the mean): 1 - smoothstep over the sun's
        // elevation from "Low sun average start" down to "end". Reads the sun direction: live.
        list.add("clouds_shadowLowSunAverage", [&]
        {
            const float elev = glm::degrees(std::asin(glm::clamp(skySunDirection(Globals::settings.sky).y, -1.0f, 1.0f)));
            const float start = glm::max(c.shadowLowSunStartDeg, c.shadowLowSunEndDeg + 0.01f);
            return 1.0f - glm::smoothstep(c.shadowLowSunEndDeg, start, elev);
        }, UboLive);
        // The clouds' SELF-shadow: the map's weight against the sun march (cloud_raymarch.inc.glsl) - 1 over "Self-shadow
        // map min sun (deg)", 0 under half of it (0 = no map read at all).
        list.add("clouds_selfShadowMapWeight", [&]
        {
            const float elev = glm::degrees(std::asin(glm::clamp(skySunDirection(Globals::settings.sky).y, -1.0f, 1.0f)));
            const float minSun = glm::max(c.selfShadowMapMinSunDeg, 0.0f);
            return minSun > 0.0f ? glm::smoothstep(0.5f * minSun, minSun, elev) : 1.0f;
        }, UboLive);
        // Past the cascades: a rough mean transmittance of the layer from its coverage (not measured).
        list.add("clouds_shadowMeanTransmittance", [&] { return glm::mix(1.0f, 0.3f, cloudCoverage(c)); }, c.coverage, UboLive);
        list.add("clouds_shadowNearSteps", [&] { return (float)glm::max(c.shadowNearSteps, 1); }, c.shadowNearSteps);
        list.add("clouds_shadowFarSteps", [&] { return (float)glm::max(c.shadowFarSteps, 1); }, c.shadowFarSteps);
        list.add("clouds_shadowFarSoftness", [&] { return glm::max(c.shadowFarSoftness, 0.0f); }, c.shadowFarSoftness);
    }
    {
        // ---- Shadows ("Shadows"; the game's preset writes the same tweak variables)
        const ShadowParams& sh = Globals::settings.shadow;
        // Live: the sun cascades (buildUboSunShadow). The bottom row is structurally [0 0 0 1], so m[0][3] = the far
        // distance and m[1][3] = the texel size ride it (the shaders' cascadeMatrix restores it). Per cascade: the PCF disc
        // radius (texels) per unit of depth gap.
        list.addArray("cascadeViewProj", NUM_SHADOW_CASCADES, [this](uint32 i) { return m_sunCascadeViewProj[i]; }, UboLive);
        list.add("cascadeSunSizeTexels", [this] { return m_cascadeSunSizeTexels; }, UboLive);
        // Per cascade: the cross-fade band into the next one (shadows.inc.glsl sunCascadeBlend) - the last
        // CASCADE_BLEND of its range - as its start (focus distance) and 1 / its width.
        const auto cascadeBand = [this](uint32 c)
        {
            constexpr float CASCADE_BLEND = 0.25f;
            const float splitFar = m_sunCascadeViewProj[c][0][3];
            const float prevSplit = c > 0 ? m_sunCascadeViewProj[c - 1][0][3] : 0.0f;
            const float start = glm::mix(prevSplit, splitFar, 1.0f - CASCADE_BLEND);
            return glm::vec2(start, 1.0f / glm::max(splitFar - start, 1e-4f));
        };
        static_assert(NUM_SHADOW_CASCADES == 4, "cascadeBlendStart / cascadeBlendInvWidth are one vec4");
        list.add("cascadeBlendStart", [cascadeBand] { return glm::vec4(cascadeBand(0).x, cascadeBand(1).x, cascadeBand(2).x, cascadeBand(3).x); }, UboLive);
        list.add("cascadeBlendInvWidth", [cascadeBand] { return glm::vec4(cascadeBand(0).y, cascadeBand(1).y, cascadeBand(2).y, cascadeBand(3).y); }, UboLive);
        list.addArray("cascadePlanes", NUM_SHADOW_CASCADES * 6, [this](uint32 i) { return m_cascadePlanes[i]; }, UboLive);
        list.add("shadow_depthBias", sh.depthBias);
        list.add("shadow_normalBias", sh.normalBias);
        list.add("shadow_terrainHalfFrom", sh.terrainHalfFrom);
        list.add("shadow_terrainQuarterFrom", sh.terrainQuarterFrom);
        list.add("shadow_invResolution", [] { return 1.0f / (float)RendererVKLayout::SHADOW_MAP_RESOLUTION; });
        list.add("shadow_terrainMarchStart", [&] { return glm::max(sh.terrainMarchStart, 50.0f); }, sh.terrainMarchStart); // the tweak min
        list.add("shadow_terrainMarchBias", [&] { return glm::max(sh.terrainMarchBias, 1.0f); }, sh.terrainMarchBias);
        list.add("shadow_terrainMarchSpread", [&] { return glm::max(sh.terrainMarchSpread, 0.002f); }, sh.terrainMarchSpread);
    }
    {
        // ---- Ray tracing ("RT" + "RTAO" + "GI"). RTAO and the GI probe contribution both need the acceleration
        // structures, so both fold in the RT master toggle; GI additionally gates on its own switch.
        const RTParams& r = Globals::settings.rt;
        const RTAOParams& ao = Globals::settings.rtao;
        // Live: GI's per-frame values (buildUboRayTracing).
        list.add("gi_prevFocus", [this] { return m_giUboPrevFocus; }, UboLive); // LAST frame's scene focus (the previous clipmap window)
        // This frame's blend: "GI/Temporal Alpha" compounded over the WALL delta (GI converges through a sim pause).
        list.add("gi_temporalAlpha", [this] { return m_giProbePipeline.getTraceParams0((float)Globals::time.getDeltaSec()).y; }, UboLive);
        list.add("gi_fullBake", [this] { return m_giFullBake; }, UboLive); // a full irradiance-volume bake this frame (0/1)
        list.add("gi_skyOnly", [this] { return m_giWarmup ? 1.0f : 0.0f; }, UboLive); // the warm-up frame of a cleared probe buffer (0/1)
        list.add("rt_sunShadow", [&] { return rtSunShadowActive(r) ? 1.0f : 0.0f; }, r.enabled, r.rtSunShadow);
        list.add("rt_lightShadows", [&] { return r.enabled && r.rtLightShadows ? 1.0f : 0.0f; }, r.enabled, r.rtLightShadows);
        list.add("rt_skyRadiance", [&] { return r.enabled && r.rtSkyRadiance ? 1.0f : 0.0f; }, r.enabled, r.rtSkyRadiance);
        list.add("rt_sunShadowRays", [&] { return (float)glm::clamp(r.sunShadowRays, 1, 8); }, r.sunShadowRays);
        list.add("rt_aoEnabled", [&] { return r.enabled && ao.enabled ? 1.0f : 0.0f; }, r.enabled, ao.enabled);
        // Past the RTAO max distance the trace writes exactly (N, 1.0) (rtao.cs.glsl early-out), so the forward pass
        // skips its depth-aware AO upsample there and uses those values directly. Floored at the tweak min (1 m).
        const auto aoMaxDistance = [&ao] { return glm::max(ao.maxDistance, 1.0f); };
        list.add("rt_aoMaxDistance", aoMaxDistance, ao.maxDistance);
        list.add("rt_aoFadeStart", ao.fadeStart);
        list.add("rt_aoFadeInvRange", [&ao, aoMaxDistance] { return 1.0f / glm::max(aoMaxDistance() - ao.fadeStart, 1e-3f); }, ao.maxDistance, ao.fadeStart);
        list.add("rt_aoRays", [&] { return (float)oc::max(ao.rays, 1); }, ao.rays);
        // Floored: the rays' tMax, which must stay above their tMin (0.01 m).
        list.add("rt_aoRadius", [&] { return glm::max(ao.radius, 0.02f); }, ao.radius);
        list.add("rt_aoPower", [&] { return glm::max(ao.power, 0.05f); }, ao.power); // the tweak min: pow(0, 0) is undefined
        list.add("rt_aoIntensity", ao.intensity);
        list.add("rt_aoNormalBias", ao.normalBias);
        list.add("rt_aoDistanceBias", ao.distanceBias);
        list.add("rt_aoMaxHistory", ao.maxHistory);
        list.add("rt_aoBlurRadius", [&] { return (float)oc::max(ao.blurRadius, 1); }, ao.blurRadius); // the tweak min: the spatial pass always runs
        m_giProbePipeline.registerUboFields(list, r.enabled, r.giEnabled); // rt_gi*: its tweaks are private
    }
    {
        // ---- Fog ("Fog")
        const FogParams& f = Globals::settings.fog;
        // Live: what rides the ocean (its readback, its world scale). The waterline band gating the fog's FFT wave taps
        // (0 = ocean off): froxel segments outside +-band of the calm level are trivially above / below any wave. It also
        // covers the swash RUN-UP (ocean_swashReach's reach).
        list.add("fog_waveBand", oceanWaveBand, UboLive);
        // "Underwater wave offset" x the deepest live wave trough, down: a higher sea needs a lower boundary.
        list.add("fog_boundaryOffset", [this, &f] { return -glm::max(f.underwaterWaveOffset, 0.0f) * m_oceanSimPipeline.getWaveTrough(); }, UboLive);
        // The underwater metres ride "Ocean/World scale": lengths x s, the per-metre depth fade / s.
        list.add("fog_causticDepthFade", [this, &f] { return glm::max(f.causticDepthFade, 0.0f) / self().getOceanWorldScale(); }, UboLive);
        list.add("fog_causticShoreFade", [this, &f] { return glm::max(f.causticShoreFade, 0.01f) * self().getOceanWorldScale(); }, UboLive); // the tweak min
        // The underwater sun path (underwater_light.inc.glsl): xy = the sun's XZ per metre of depth, z = 1 / its elevation,
        // floored at 0.08 (a grazing sun caps the path-length blow-up).
        list.add("fog_causticSunStep", []
            {
                const glm::vec3 L = skySunDirection(Globals::settings.sky);
                const float invY = 1.0f / glm::max(L.y, 0.08f);
                return glm::vec3(L.x * invY, L.z * invY, invY);
            }, UboLive);
        list.add("fog_albedo", [&] { return f.albedo * f.albedoIntensity; }, f.albedo, f.albedoIntensity);
        // The tweak's range: the HG phase's 1 + g^2 - 2 g cos stays >= (1 - 0.95)^2.
        list.add("fog_anisotropy", [&] { return glm::clamp(f.anisotropy, -0.9f, 0.95f); }, f.anisotropy);
        list.add("fog_density", f.density);
        list.add("fog_heightBase", f.heightBase);
        list.add("fog_heightFalloff", [&] { return f.heightFalloff * f.heightFalloff; }, f.heightFalloff);
        list.add("fog_range", [&] { return glm::max(f.range, 2.25f); }, f.range); // past the froxels' near plane (VOL_FOG_NEAR + 1, vol_fog.inc.glsl)
        list.add("fog_noiseScale", f.noiseScale);
        list.add("fog_noiseWavelength", [&] { return 1.0f / glm::max(f.noiseScale, 1e-4f); }, f.noiseScale);
        list.add("fog_noiseStrength", f.noiseStrength);
        list.add("fog_temporalBlend", [&] { return glm::clamp(f.temporalBlend, 0.0f, 0.97f); }, f.temporalBlend);
        list.add("fog_terrainFollow", [&] { return glm::clamp(f.terrainFollow, 0.01f, 1.0f); }, f.terrainFollow); // the tweak range
        list.add("fog_enabled", f.enabled);
        list.add("fog_lightShadows", f.lightShadows);
        list.add("fog_sunRays", [&] { return (float)glm::clamp(f.sunRays, 1, 8); }, f.sunRays);
        list.add("fog_spatialFilter", f.spatialFilter);
        list.add("fog_giAmbient", f.giAmbient);
        list.add("fog_sunSoftness", [&] { return glm::max(f.sunSoftness, 0.015f); }, f.sunSoftness); // the tweak min (the terrain march's cone)
        list.add("fog_slicePower", [&] { return glm::clamp(f.slicePower, 0.25f, 2.0f); }, f.slicePower);
        list.add("fog_terrainShadowDistance", f.terrainShadowDist);
        list.add("fog_regionStrength", [&] { return glm::clamp(f.regionStrength, 0.01f, 1.0f); }, f.regionStrength); // the baked regional thickness modulation (the tweak range)
        list.add("fog_underwaterDensity", [&] { return glm::max(f.underwaterDensity, 0.0f); }, f.underwaterDensity);
        list.add("fog_inlandUnderwaterDensity", [&] { return glm::max(f.inlandUnderwaterDensity, 0.0f); }, f.inlandUnderwaterDensity);
        list.add("fog_riverUnderwaterScale", [&] { return glm::max(f.riverUnderwaterScale, 0.0f); }, f.riverUnderwaterScale);
        list.add("fog_shaftBoost", [&] { return glm::max(f.shaftBoost, 0.0f); }, f.shaftBoost);
        list.add("fog_causticStrength", [&] { return glm::max(f.causticStrength, 0.05f); }, f.causticStrength); // the tweak min
        list.add("fog_farFieldMaxDistance", [&] { return glm::max(f.farFieldMaxDistanceKm, 1.0f) * 1000.0f; }, f.farFieldMaxDistanceKm); // the tweak min (km)
        list.add("fog_sunScatter", [&] { return glm::max(f.sunScatter, 0.0f); }, f.sunScatter);
        list.add("fog_farFieldEnabled", f.farField);
        list.add("fog_farFieldDensity", [&] { return glm::max(f.farFieldDensity, 0.0f); }, f.farFieldDensity);
        list.add("fog_farFieldFalloffScale", [&] { return 1.0f / glm::clamp(f.farFieldThickness, 0.01f, 100.0f); }, f.farFieldThickness);
        list.add("fog_farFieldSteps", [&] { return (float)glm::max(f.farFieldSteps, 1); }, f.farFieldSteps);
        list.add("fog_hazeDensity", [&] { return glm::max(f.shaftHazeDensity, 1e-5f); }, f.shaftHazeDensity); // the tweak min
        list.add("fog_hazeInvHeight", [&] { return 1.0f / glm::max(f.shaftHazeHeight, 1.0f); }, f.shaftHazeHeight);
        list.add("fog_aerialStrength", [&] { return glm::max(f.aerialStrength, 0.05f); }, f.aerialStrength); // the tweak min
        list.add("fog_aerialMaxDistance", [&] { return glm::max(f.aerialMaxDistanceKm, 1.0f) * 1000.0f; }, f.aerialMaxDistanceKm);
        list.add("fog_aerialTerrainShadow", f.aerialTerrainShadow);
    }
    {
        // ---- Ocean (o = the "Ocean" settings in MODEL units; oceanWorldScaled is THE world-scale conversion, shared
        // with OceanGenerator::pushOceanParams; spray = the "Ocean" spray tweaks). The "Spray *" tweaks are MODEL units
        // like every ocean tweak: metres and m/s ride the world scale (the sea keeps its model periods, so speed scales
        // as length), the per-m^2 rate rides 1/s^2 so the spawns per model area stay the same.
        const OceanSettings& o = Globals::settings.ocean;
        const OceanSprayParams& spray = Globals::settings.oceanSpray;
        // Live: the wind, the sea level, the readback, the camera, the foam field's levels (advanceFoamField).
        // xy = a foam level's origin (drifted coords of texel (0,0)'s corner, m), zw = the whole texels it moved since last frame.
        list.addArray("ocean_foamLevels", OCEAN_FOAM_LEVELS, [this](uint32 i) { return m_oceanSimPipeline.getFoamLevel(i); }, UboLive);
        // THE WAKE FIELD (ocean_wake.inc.glsl): a level's window - xy = its min corner (world x / z), z = 1 / its size, w =
        // log2 of its texel (m): a reader's mip is log2(its footprint) less this - and the readers' weight (0 = no wake: no tap).
        list.addArray("ocean_wakeLevels", OCEAN_WAKE_LEVELS, [this](uint32 i)
            {
                const glm::vec4& level = m_oceanSimPipeline.getWakeLevel(i);
                return glm::vec4(level.x, level.y, level.z, level.w > 0.0f ? std::log2(level.w) : 0.0f);
            }, UboLive);
        list.add("ocean_wakeActive", [this] { return m_oceanSimPipeline.getWakeWeight(); }, UboLive);
        // The bubble cloud's per-frame factors (ocean_bubbles.inc.glsl oceanBubbleRadianceFrame): the sun's and the sky's
        // path down to "Bubble depth" x the albedo - nothing per pixel, so the ocean pays one exp per pixel, not three.
        list.add("ocean_bubbleSun", [this]
            {
                const OceanParams& ocean = m_oceanSimPipeline.getOceanParams();
                const float sunCos = glm::max(glm::normalize(m_skyParams.sunDirection).y, 0.0f);
                const float muL = glm::sqrt(1.0f - (1.0f - sunCos * sunCos) / (1.33f * 1.33f)); // refracted sun cosine
                return ocean.foamColor * getOceanBubbleBrightness() * glm::exp(-ocean.absorption * (getOceanBubbleDepth() / muL)) * (sunCos / glm::pi<float>());
            }, UboLive);
        list.add("ocean_seaLevel", [this] { return m_oceanSimPipeline.getOceanParams().seaLevel; }, UboLive);
        list.add("ocean_bubbleSky", [this]
            {
                const OceanParams& ocean = m_oceanSimPipeline.getOceanParams();
                return ocean.foamColor * getOceanBubbleBrightness() * glm::exp(-ocean.absorption * getOceanBubbleDepth());
            }, UboLive);
        // U10 (m/s), clamped just above 0: the JONSWAP 1/U terms must stay finite.
        list.add("ocean_windSpeed", [this] { return glm::max(m_oceanSimPipeline.getOceanParams().windSpeed, 0.01f); }, UboLive);
        list.add("ocean_windDirection", [this]
            {
                const glm::vec2 dir = m_oceanSimPipeline.getOceanParams().windDirection;
                return glm::length(dir) > 1e-4f ? glm::normalize(dir) : glm::vec2(1.0f, 0.0f);
            }, UboLive);
        // The spectrum's per-frame terms of the wind and the fetch (ocean_spectrum.cs.glsl: JONSWAP's alpha and peak
        // frequency, the directional spreading's exponent past the peak), so no texel works them out.
        list.add("ocean_spectrumShape", [this, &o]
            {
                constexpr float g = 9.81f;
                const float U = glm::max(m_oceanSimPipeline.getOceanParams().windSpeed, 0.01f);
                const float F = glm::max(oceanWorldScaled(o).fetchKm, 1.0f) * 1000.0f;
                const float peak = 22.0f * std::pow(g * g / (U * F), 1.0f / 3.0f);
                return glm::vec3(0.076f * std::pow(U * U / (F * g), 0.22f), peak, -2.33f - 1.45f * (U * peak / g - 1.17f));
            }, UboLive);
        list.add("ocean_foamDrift", [this] { return m_oceanSimPipeline.getFoamDrift(); }, UboLive); // the foam field's accumulated drift (m)
        list.add("ocean_shoreFoamDepth", [this] { return glm::max(m_oceanSimPipeline.getOceanParams().shoreFoamDepth, 0.0f); }, UboLive);
        // "Shore foam max" (floored: the lace's soft knee divides by it) and the knee's two per-frame factors: 1 / the cap
        // and the normalisation 1 / (1 - e^(-1 / cap)) that brings full lace to the cap exactly.
        const auto shoreFoamMax = [this] { return glm::clamp(m_oceanSimPipeline.getOceanParams().shoreFoamMax, 1e-3f, 1.0f); };
        list.add("ocean_shoreFoamMax", shoreFoamMax, UboLive);
        list.add("ocean_shoreFoamInvMax", [shoreFoamMax] { return 1.0f / shoreFoamMax(); }, UboLive);
        list.add("ocean_shoreFoamKneeNorm", [shoreFoamMax] { return 1.0f / (1.0f - std::exp(-1.0f / shoreFoamMax())); }, UboLive);
        // The run-up estimate from the wave-amplitude readback: sizes the on-land band, keeps the vertex cull off the beach.
        // >= 0.01 ("Swash amplitude" >= 0.04, the trough >= 0), also with the ocean off.
        list.add("ocean_swashReach", oceanSwashReach, UboLive);
        // The shore weights' forms of it (ocean_wave.inc.glsl oceanSwashFadeIn / oceanSwashBase, underwater_light.inc.glsl
        // oceanShoreWeights): 1 / the reach, the approach band (the wider of two reaches and "Shoal depth scale" x the mid
        // cascade), and the backflow's soft cap.
        list.add("ocean_swashInvReach", [oceanSwashReach] { return 1.0f / oceanSwashReach(); }, UboLive);
        list.add("ocean_swashFadeBand", [oceanSwashReach, &o] { return glm::max(2.0f * oceanSwashReach(), glm::max(o.shoalScale, 0.0f) * oceanCascadeSizes(o).y); }, UboLive);
        list.add("ocean_swashFlowCap", [oceanSwashReach] { return glm::clamp(0.5f * oceanSwashReach(), 0.25f, 1.0f); }, UboLive);
        // The water surface's max excursion around the calm level (the lit core's live wave depth): the larger of the
        // swash reach and the open-water trough (fog_waveBand = 2 x trough + 0.5; 0 = no water), and where its
        // contribution has faded out (a half-excursion band past it, at least 0.5 m).
        const auto waveExcursion = [oceanSwashReach, oceanWaveBand] { return glm::max(oceanSwashReach(), 0.5f * (oceanWaveBand() - 0.5f)); };
        list.add("ocean_waveExcursion", waveExcursion, UboLive);
        list.add("ocean_waveExcursionFadeEnd", [waveExcursion] { const float e = waveExcursion(); return e + glm::max(0.5f * e, 0.5f); }, UboLive);
        // How far the VS moves a vertex off its lattice (the per-instance cull padding; 0 with the ocean off).
        list.add("ocean_displacementExtent", [this] { return m_oceanSimPipeline.getOceanParams().enabled ? m_oceanSimPipeline.getDisplacementExtent() : 0.0f; }, UboLive);
        list.add("ocean_cameraUnderwater", [this] { return m_oceanSimPipeline.getOceanParams().cameraUnderwater; }, UboLive);
        // The spray producer: the sim delta its rate integrates over (frozen with the pause), and the emitter slot the
        // Particle system published (UINT32_MAX = off; also off while the particle chain is disabled).
        list.add("ocean_sprayDt", [] { return oc::min((float)Globals::time.getSimDeltaSec(), 0.25f); }, UboLive);
        list.add("ocean_sprayEmitter", [this] { return m_particles.isEnabled() ? m_oceanSimPipeline.getSprayEmitter() : UINT32_MAX; }, UboLive);
        const auto ws = [&o] { return oceanWorldScaled(o); };
        list.add("ocean_cascadeSizes", [&] { return oceanCascadeSizes(o); }, o.cascadeSizes, o.worldScale);
        list.add("ocean_amplitude", o.amplitude);
        list.add("ocean_absorption", [ws] { return ws().absorption; }, o.absorption, o.worldScale);
        list.add("ocean_bodyTMax", [&] { return waterBodyTMax(oceanWorldScaled(o).absorption, oceanRefractionRange(o)); }, o.absorption, o.worldScale, o.rtRefractionRange);
        list.add("ocean_roughness", [&] { return glm::clamp(o.roughness, 0.02f, 1.0f); }, o.roughness);
        list.add("ocean_scatterColor", o.scatterColor);
        list.add("ocean_scatterStrength", o.scatterStrength);
        list.add("ocean_foamColor", o.foamColor);
        list.add("ocean_foamBias", o.foamBias);
        list.add("ocean_choppiness", o.choppiness);
        list.add("ocean_depth", [ws] { return glm::max(ws().depth, 1.0f); }, o.depth, o.worldScale);
        list.add("ocean_normalStrength", o.normalStrength);
        list.add("ocean_horizonLevelOffset", [ws] { return ws().horizonLevelOffset; }, o.horizonLevelOffset, o.worldScale);
        list.add("ocean_horizonDepth", [ws] { return glm::max(ws().horizonDepth, 0.0f); }, o.horizonDepth, o.worldScale);
        list.add("ocean_horizonDepthRange", [ws] { return glm::max(ws().horizonDepthRange, 0.0f); }, o.horizonDepthRange, o.worldScale);
        list.add("ocean_detailBias", [&] { return glm::clamp(o.detailBias, -4.0f, 4.0f); }, o.detailBias);
        list.add("ocean_shoalScale", [&] { return glm::max(o.shoalScale, 0.0f); }, o.shoalScale);
        // Per cascade: the depth its waves fade in over ("Shoal depth scale" x its size), floored (the froxels' wave taps).
        list.add("ocean_shoalFadeDepth", [&] { return glm::max(glm::max(o.shoalScale, 0.0f) * oceanCascadeSizes(o), glm::vec3(0.01f)); },
            o.shoalScale, o.cascadeSizes, o.worldScale);
        list.add("ocean_foamSoftness", [&] { return glm::max(o.foamSoftness, 0.02f); }, o.foamSoftness);
        list.add("ocean_foamBreakAccel", [&] { return glm::max(o.foamBreakAccel, 0.01f); }, o.foamBreakAccel);
        list.add("ocean_glintFilter", [&] { return glm::max(o.glintFilter, 0.0f); }, o.glintFilter);
        list.add("ocean_sssStrength", [&] { return glm::max(o.sssStrength, 0.0f); }, o.sssStrength);
        list.add("ocean_sssPower", [&] { return glm::max(o.sssPower, 1.0f); }, o.sssPower);
        // The sun's loss through a wave, per metre of water on its ray: the absorption + "SSS falloff" (both / s).
        list.add("ocean_sssExtinction", [ws] { return ws().absorption + glm::vec3(glm::max(ws().sssFalloff, 0.0f)); }, o.absorption, o.sssFalloff, o.worldScale);
        // The wave march (ocean_wave.inc.glsl oceanWaveMarch). The step count rides as a float.
        list.add("ocean_marchSteps", [&] { return (float)glm::clamp(o.marchSteps, 2, 24); }, o.marchSteps);
        list.add("ocean_marchRange", [ws] { return glm::max(ws().marchRange, 1.0f); }, o.marchRange, o.worldScale);
        list.add("ocean_marchInvSoftness", [&] { return 1.0f / glm::max(o.marchSoftness, 0.01f); }, o.marchSoftness);
        list.add("ocean_marchDistance", [ws] { return glm::max(ws().marchDistance, 0.0f); }, o.marchDistance, o.worldScale);
        list.add("ocean_waveShadow", [&] { return glm::clamp(o.waveShadow, 0.0f, 1.0f); }, o.waveShadow);
        list.add("ocean_mirrorOcclusion", [&] { return glm::clamp(o.mirrorOcclusion, 0.0f, 1.0f); }, o.mirrorOcclusion);
        // The detail octaves (ocean_wave.inc.glsl oceanDetailSlope): octave i repeats "Detail scale" and "Detail rotation"
        // i + 1 times. (cos, sin, 1 / its patch size, 1 while the octave is on). UboLive: a baked ARRAY is not declared as
        // one (UboDeclaration.cpp bakes an entry as a single const), so an array stays out of the locks.
        list.addArray("ocean_detailOctaves", 3, [&](uint32 i)
            {
                const float angle = o.detailRotation * (float)(i + 1);
                const float patch = oceanCascadeSizes(o).z * std::pow(glm::max(o.detailScale, 0.001f), (float)(i + 1));
                return glm::vec4(std::cos(angle), std::sin(angle), 1.0f / patch, (int)i < o.detailOctaves ? 1.0f : 0.0f);
            }, UboLive);
        list.add("ocean_cullMargin", [ws] { return glm::max(ws().cullMargin, 0.0f); }, o.cullMargin, o.worldScale);
        list.add("ocean_swashAmp", [this] { return getOceanSwashAmp(); }, o.swashAmp);
        list.add("ocean_swashFlow", [&] { return glm::max(o.swashFlow, 0.0f); }, o.swashFlow);
        list.add("ocean_shoreFoamBias", [&] { return glm::clamp(o.shoreFoamBias, -1.0f, 1.0f); }, o.shoreFoamBias);
        list.add("ocean_rtReflectionFog", [&] { return glm::max(o.rtReflectionFog, 0.0f); }, o.rtReflectionFog);
        list.add("ocean_rtRayCutoff", [ws] { return glm::max(ws().rtRayCutoffDist, 0.0f); }, o.rtRayCutoffDist, o.worldScale);
        list.add("ocean_rtRefractionRange", [&] { return oceanRefractionRange(o); }, o.rtRefractionRange, o.worldScale);
        list.add("ocean_rtReflectionRange", [ws] { return glm::max(ws().rtReflectionRange, 50.0f); }, o.rtReflectionRange, o.worldScale);
        list.add("ocean_rtReflectionMaxRough", [&] { return glm::clamp(o.rtReflectionMaxRough, 0.0f, 1.0f); }, o.rtReflectionMaxRough);
        list.add("ocean_microRoughness", [&] { return glm::max(o.microRoughness, 0.0f); }, o.microRoughness);
        list.add("ocean_crestSlopeLimit", [&] { return glm::max(o.crestSlopeLimit, 0.0f); }, o.crestSlopeLimit);
        list.add("ocean_timeScale", [ws] { return ws().timeScale; }, o.worldScale);
        list.add("ocean_undersideTransmission", [&] { return glm::clamp(o.undersideTransmission, 0.0f, 1.0f); }, o.undersideTransmission);
        list.add("ocean_detailStrength", [&] { return glm::max(o.detailStrength, 0.0f); }, o.detailStrength);
        list.add("ocean_detailScale", [&] { return glm::max(o.detailScale, 0.001f); }, o.detailScale);
        list.add("ocean_detailFadeDistance", [ws, &o] { return glm::max(o.detailFadeDist, 5.0f) * ws().s; }, o.detailFadeDist, o.worldScale); // the tweak min, scaled
        list.add("ocean_detailRotation", o.detailRotation);
        list.add("ocean_bubbleDepth", [this] { return getOceanBubbleDepth(); }, o.bubbleDepth, o.worldScale);
        list.add("ocean_bubbleBrightness", [this] { return getOceanBubbleBrightness(); }, o.bubbleBrightness);
        list.add("ocean_foamFlatten", [&] { return glm::clamp(o.foamFlatten, 0.0f, 1.0f); }, o.foamFlatten);
        list.add("ocean_foamTexel", [ws] { return glm::max(ws().foamTexel, 0.01f); }, o.foamTexel, o.worldScale);
        list.add("ocean_foamDecay", [&] { return glm::clamp(o.foamSurfaceDecay, 0.0f, 0.9999f); }, o.foamSurfaceDecay);
        list.add("ocean_foamStrength", [&] { return glm::max(o.foamSurfaceStrength, 0.0f); }, o.foamSurfaceStrength);
        list.add("ocean_foamThreshold", [&] { return glm::max(o.foamThreshold, 0.0f); }, o.foamThreshold);
        list.add("ocean_foamEdge", [&] { return glm::max(o.foamEdge, 0.0f); }, o.foamEdge);
        list.add("ocean_foamDetail", [&] { return glm::max(o.foamDetail, 0.0f); }, o.foamDetail);
        list.add("ocean_foamFineWaves", [&] { return glm::clamp(o.foamFineWaves, 0.0f, 1.0f); }, o.foamFineWaves);
        list.add("ocean_bubbleBlur", [ws] { return glm::max(ws().bubbleBlur, 0.0f); }, o.bubbleBlur, o.worldScale);
        list.add("ocean_sprayRate", [this, &spray] { const float s = self().getOceanWorldScale(); return glm::max(spray.rate, 0.0f) / (s * s); }, spray.rate, o.worldScale);
        list.add("ocean_sprayRadius", [this, &spray] { return glm::max(spray.radius * self().getOceanWorldScale(), 1.0f); }, spray.radius, o.worldScale);
        list.add("ocean_sprayThreshold", [&] { return glm::clamp(spray.threshold, 0.0f, 0.99f); }, spray.threshold);
        list.add("ocean_sprayKick", [this, &spray] { return glm::max(spray.kick, 0.0f) * self().getOceanWorldScale(); }, spray.kick, o.worldScale);
        list.add("ocean_spraySpeed", [this, &spray] { return glm::max(spray.speed, 0.0f) * self().getOceanWorldScale(); }, spray.speed, o.worldScale);
        list.add("ocean_sprayForward", [this, &spray] { return spray.forward * self().getOceanWorldScale(); }, spray.forward, o.worldScale);
        list.add("ocean_sprayHeight", [this, &spray] { return spray.height * self().getOceanWorldScale(); }, spray.height, o.worldScale);
        list.add("ocean_worldScale", [this] { return self().getOceanWorldScale(); }, o.worldScale);
        const OceanWakeParams& wake = Globals::settings.oceanWake;
        list.add("ocean_wakeFoam", [&wake] { return glm::clamp(wake.foam, 0.0f, 1.0f); }, wake.foam); // the most foam the churn leaves in the foam field
    }
    {
        // ---- Terrain (all live): the streamer, the baked height map, the splat material set, the wetness tick (m_wetTick)
        const TerrainSettings& t = Globals::settings.terrain;
        // The splat set (setTerrainSplatMaterials): materials CONTIGUOUS in the material buffer - [base .. +numGround) the
        // climate-blended ground, [.. +numRock) the bedrock, then the optional beach, then the optional snow entry.
        // The ground / rock CLIMATE BOX in (t01, h01): xy = the temperature range, zw = the humidity range (precipitation in
        // mm/yr over its live divisor).
        list.addArray("terrain_splatClimate", MAX_TERRAIN_SPLAT_MATERIALS, [this, &t](uint32 i)
            {
                const float invPrecipFull = 1.0f / glm::max(t.v3PrecipFullHumidity, 1.0f);
                const glm::vec4 climate = m_terrain.getSplatClimate()[i];
                return glm::vec4(climate.x, climate.y, glm::clamp(climate.z * invPrecipFull, 0.0f, 1.0f), glm::clamp(climate.w * invPrecipFull, 0.0f, 1.0f));
            }, UboLive);
        // Slot s: [s >> 2][s & 3] = the BC5 HEIGHT + AO texture, 0xFFFF = none.
        list.addArray("terrain_splatHeightTex", MAX_TERRAIN_SPLAT_MATERIALS / 4, [this](uint32 e)
            {
                const uint16* tex = m_terrain.getSplatHeightTex() + e * 4;
                return glm::uvec4(tex[0], tex[1], tex[2], tex[3]);
            }, UboLive);
        // Slot s: [s >> 1].xy (even s) / .zw (odd): x = diffuse | normal << 16, y = 1 when the normal is BC5.
        list.addArray("terrain_splatTex", MAX_TERRAIN_SPLAT_MATERIALS / 2, [this](uint32 e)
            {
                const glm::uvec2* tex = m_terrain.getSplatTex() + e * 2;
                return glm::uvec4(tex[0].x, tex[0].y, tex[1].x, tex[1].y);
            }, UboLive);
        // Slot s: [s >> 2][s & 3] = its grass amount (0..1).
        list.addArray("terrain_splatGrass", MAX_TERRAIN_SPLAT_MATERIALS / 4, [this](uint32 e)
            {
                const float* grass = m_terrain.getSplatGrass() + e * 4;
                return glm::clamp(glm::vec4(grass[0], grass[1], grass[2], grass[3]), glm::vec4(0.0f), glm::vec4(1.0f));
            }, UboLive);
        // The baked height map's placement (both cascades; also the ocean's shore-map fallback): its world centre XZ,
        // 1 / the near / far cascade's world size (0 = none), its baked sea level.
        list.add("terrain_mapCentre", [this] { return m_terrain.getHeightMap().getCenter(); }, UboLive);
        list.add("terrain_mapInvNearSize", [this] { const float s = m_terrain.getHeightMap().getWorldSizes().x; return s > 1.0f ? 1.0f / s : 0.0f; }, UboLive);
        list.add("terrain_mapInvFarSize", [this] { const float s = m_terrain.getHeightMap().getWorldSizes().y; return s > 1.0f ? 1.0f / s : 0.0f; }, UboLive);
        list.add("terrain_mapSeaLevel", [this] { return m_terrain.getHeightMap().getUserParam(); }, UboLive);
        // The map's height decode, live with its region: (near lo, near scale, far lo, far scale), height = lo + unorm * scale.
        list.add("terrain_mapDecode", [this] { return m_terrain.getHeightMap().getDecode(); }, UboLive);
        // THE FACTION MAP (terrain_faction.inc.glsl): its min corner (world x / z), 1 / its extent (0 = no map), and the
        // look - the gain on the side, and per side the tint's two colours (factionTint below).
        list.add("terrain_factionOrigin", [this] { return m_terrain.getFactionMap().getCenter(); }, UboLive);
        list.add("terrain_factionInvSize", [this] { const float s = m_terrain.getFactionMap().getWorldSizes().x; return s > 1.0f ? 1.0f / s : 0.0f; }, UboLive);
        // The side (-1 .. 1) of the land OUTSIDE the map's square: the map's start value (0 with no map).
        list.add("terrain_factionOutside", [this]
            {
                const auto& map = m_terrain.getFactionMap();
                return map.getWorldSizes().x > 1.0f ? glm::clamp(map.getUserParam(), -1.0f, 1.0f) : 0.0f;
            }, UboLive);
        list.add("terrain_factionNight", [this] { return m_terrain.getFactionNight(); }, UboLive); // Renderer::setFactionNight
        list.add("terrain_factionGain", [&] { return glm::max(t.factionTintGain, 0.0f); }, t.factionTintGain);
        // The fog on a side's land (vol_scatter / vol_apply): its share of the tint, and the extra fog on enemy land.
        list.add("terrain_factionFogTint", [&] { return glm::clamp(t.factionFogTint, 0.0f, 1.0f); }, t.factionFogTint);
        list.add("terrain_factionEnemyFog", [&] { return glm::max(t.factionEnemyFog, 0.0f); }, t.factionEnemyFog);
        list.add("terrain_factionSolidScale", [&] { return glm::clamp(t.factionSolidScale, 0.0f, 1.0f); }, t.factionSolidScale);
        // THE TINT, per side, as the two colours the shader's `albedo x (1 + w keep) + luminance x (w add)` takes. With T =
        // the picked colour at luminance 1 x the brightness (so brightness 1 keeps every surface as light as it was) and
        // s = the picked colour's saturation, the full tint is (albedo (1 - s) + luminance s) x T:
        //   keep = T (1 - s) - 1     what is left of the surface's OWN colour (-1: the shader adds it to 1)
        //   add  = T s               the picked colour, on the surface's luminance
        // A pure colour: keep = -1, add = T - the surface's hue is replaced, the same on grass, rock and sand (a multiply
        // of the albedo showed the tint through the surface's own colour: violet on green-brown ground came out red).
        // WHITE at brightness 1: keep = 0, add = 0 - no tint, that side's land keeps its own colours.
        const auto factionTint = [](const glm::vec3& pickedIn, float brightness, bool add)
        {
            const glm::vec3 picked = glm::max(pickedIn, glm::vec3(0.0f));
            const float high = glm::max(picked.x, glm::max(picked.y, picked.z)), low = glm::min(picked.x, glm::min(picked.y, picked.z));
            const float saturation = high > 1e-5f ? (high - low) / high : 0.0f;
            const float luminance = glm::max(glm::dot(picked, glm::vec3(0.2126f, 0.7152f, 0.0722f)), 0.05f);
            const glm::vec3 unit = glm::min(picked * (glm::max(brightness, 0.0f) / luminance), glm::vec3(16.0f));
            return add ? unit * saturation : unit * (1.0f - saturation) - glm::vec3(1.0f);
        };
        list.add("terrain_factionEnemyKeep", [&t, factionTint] { return factionTint(t.factionEnemyTint, t.factionEnemyStrength, false); },
            t.factionEnemyTint, t.factionEnemyStrength);
        list.add("terrain_factionEnemyAdd", [&t, factionTint] { return factionTint(t.factionEnemyTint, t.factionEnemyStrength, true); },
            t.factionEnemyTint, t.factionEnemyStrength);
        list.add("terrain_factionPlayerKeep", [&t, factionTint] { return factionTint(t.factionPlayerTint, t.factionPlayerStrength, false); },
            t.factionPlayerTint, t.factionPlayerStrength);
        list.add("terrain_factionPlayerAdd", [&t, factionTint] { return factionTint(t.factionPlayerTint, t.factionPlayerStrength, true); },
            t.factionPlayerTint, t.factionPlayerStrength);
        list.add("terrain_seaLevel", [this] { return m_terrain.getParams().z; }, UboLive);   // world Y, live from the streamer
        list.add("terrain_meshRadius", [this] { return m_terrain.getParams().x; }, UboLive); // the streamed mesh's coverage radius (0 = none)
        list.add("terrain_lapseRate", [this] { return m_terrain.getParams().y; }, UboLive);  // C per world metre above sea level (<= 0)
        // The terrain VS's edge stitching (setTerrainStitch): x = chunk size (0 = off), yz = the streamer's DRAW camera in
        // chunks; the bands: x = full-res distance, y = LOD step, z = max LOD. terrainRingLod mirrors ringLodAt with them.
        // bands.w = LOD0's quad size (m), set with stitching off too: a terrain vertex's X/Z (terrainVertexXZ).
        list.add("terrain_stitch", [this] { return m_terrainStitch; }, UboLive);
        list.add("terrain_stitchBands", [this] { return m_terrainStitchBands; }, UboLive);
        list.add("terrain_shadowIndices", [this] { return m_terrainShadowIndices; }, UboLive); // the shadow cull's coarser ranges (setTerrainShadowIndices)
        // The terrain ray march's node grid (terrain_ray.inc.glsl).
        list.add("terrain_rayChunkSize", [&t] { return (float)glm::max(t.chunkSize, 1); }, t.chunkSize);
        list.add("terrain_rayLod0Res", [&t] { return (uint32)glm::max(t.lod0Res, 1); }, t.lod0Res);
        list.add("terrain_rayLod0Quad", [&t] { return (float)glm::max(t.chunkSize, 1) / (float)glm::max(t.lod0Res, 1); }, t.chunkSize, t.lod0Res);
        list.add("terrain_splatBase", [this] { return m_terrain.getSplatBaseMaterial() < 0 ? -1.0f : (float)m_terrain.getSplatBaseMaterial(); }, UboLive);
        list.add("terrain_numGround", [this] { return (float)m_terrain.getSplatCounts().numGround; }, UboLive);
        list.add("terrain_numRock", [this] { return (float)m_terrain.getSplatCounts().numRock; }, UboLive);
        list.add("terrain_hasBeach", [this] { return m_terrain.getSplatCounts().hasBeach; }, UboLive);
        list.add("terrain_hasSnow", [this] { return m_terrain.getSplatCounts().hasSnow; }, UboLive);
        // The terrain noise texture (TerrainResources::createNoiseTexture): the crag wander and the macro variation.
        list.add("terrain_noiseTex", [this] { return (uint32)m_terrain.getNoiseTexture(); }, UboLive);
        // The wetness pass this tick (FIXED TICK: dt = the accumulated sim delta, 0 between ticks): exp(-dt / dry time),
        // the rain wetting and the wet-in under water added, the diffusion's mix fraction (from a per-second rate:
        // framerate independent), the ping / pong layer written, the clipmap window's origin and the previous tick's.
        list.add("terrain_wetDecay", [this, &t] { return t.wetDryTime > 0.0f ? std::exp(-m_wetTick.dt / t.wetDryTime) : 0.0f; }, UboLive);
        list.add("terrain_wetRain", [this, &t] { return glm::max(t.wetRain, 0.0f) * m_wetTick.dt; }, UboLive);
        // The weather's rain this tick ("Weather/Rain wetting" x the precipitation); the pass takes the share that falls as
        // rain at each texel's air temperature (u_weather_*).
        list.add("terrain_wetWeatherRain", [this] {
            const WeatherSettings& w = Globals::settings.weather;
            return glm::max(w.rainWetting, 0.0f) * glm::clamp(w.precipitation, 0.0f, 1.0f) * m_wetTick.dt; }, UboLive);
        // The snow's meltwater this tick ("Weather/Snow/Melt wetting"): x each texel's pack state (snowPackCell's liquid).
        list.add("snow_meltWet", [this] {
            const WeatherSettings& w = Globals::settings.weather;
            return w.snowEnabled ? glm::max(w.meltWetting, 0.0f) * m_wetTick.dt : 0.0f; }, UboLive);
        list.add("terrain_wetIn", [this, &t] { return m_wetTick.dt / glm::max(t.wetInTime, 0.05f); }, UboLive); // the tweak min
        list.add("terrain_wetSpread", [this, &t] { return 1.0f - std::exp(-glm::max(t.wetDiffusionRate, 0.0f) * m_wetTick.dt); }, UboLive);
        list.add("terrain_wetLayer", [this] { return (float)m_wetTick.writeLayer; }, UboLive);
        list.add("terrain_wetOrigin", [this] { return glm::vec2((float)m_wetTick.origin.x, (float)m_wetTick.origin.y); }, UboLive);
        list.add("terrain_wetPrevOrigin", [this] { return glm::vec2((float)m_wetTick.prevOrigin.x, (float)m_wetTick.prevOrigin.y); }, UboLive);
    }
    {
        // ---- Terrain textures ("Terrain/Textures"). Every start/full pair is ordered here rather than in the shader: an
        // inverted pair from the tweak UI would otherwise make smoothstep divide by a negative span and flip the layer
        // inside out. The four crag values are LIVE: they also ride V3's world scale (setTerrainCragScale), which the
        // loaded model sets after the startup bake.
        const TerrainSettings& t = Globals::settings.terrain;
        list.add("terrainTex_climateSigma", [&] { return glm::max(t.texClimateBlend, 1e-3f); }, t.texClimateBlend);
        list.add("terrainTex_uvScaleGround", t.texUvScaleGround);
        list.add("terrainTex_uvScaleRock", t.texUvScaleRock);
        list.add("terrainTex_uvScaleSnow", t.texUvScaleSnow);
        list.add("terrainTex_slopeRockStart", t.texSlopeRockStart);
        list.add("terrainTex_slopeRockFull", [&] { return glm::max(t.texSlopeRockFull, t.texSlopeRockStart + 1e-3f); }, t.texSlopeRockFull, t.texSlopeRockStart);
        list.add("terrainTex_cragStart", [this, &t] { return t.texCragStart * m_terrainCragScale; }, UboLive);
        list.add("terrainTex_cragFull", [this, &t] { return glm::max(t.texCragFull, t.texCragStart + 1e-3f) * m_terrainCragScale; }, UboLive);
        // The wander breaks the rock boundary off the elevation contour the crag test would otherwise trace.
        list.add("terrainTex_cragWanderAmp", [this, &t] { return glm::max(t.texCragWanderAmp * m_terrainCragScale, 0.0f); }, UboLive);
        // Noise-texture uv per metre: one wavelength per lattice cell of its crag channel.
        list.add("terrainTex_cragWanderUvScale", [this, &t] {
            return 1.0f / (glm::max(t.texCragWanderWavelength * m_terrainCragScale, 1.0f) * (float)TerrainResources::NOISE_CRAG_CELLS); }, UboLive);
        // Macro variation; uv per metre: one "Macro size" per lattice cell of the macro channels.
        // Floored at the tweak mins: the variation is always on.
        list.add("terrainTex_macroStrength", [&] { return glm::clamp(t.texMacroStrength, 0.01f, 1.0f); }, t.texMacroStrength);
        list.add("terrainTex_macroHue", [&] { return glm::clamp(t.texMacroHue, 0.005f, 1.0f); }, t.texMacroHue);
        list.add("terrainTex_macroRoughness", [&] { return glm::clamp(t.texMacroRoughness, 0.01f, 1.0f); }, t.texMacroRoughness);
        list.add("terrainTex_macroUvScale", [&] { return 1.0f / (glm::max(t.texMacroSize, 1.0f) * (float)TerrainResources::NOISE_MACRO_CELLS); }, t.texMacroSize);
        list.add("terrainTex_beachBand", [&] { return glm::max(t.texBeachBand, 0.31f); }, t.texBeachBand); // above the sand's 0.3 m start
        list.add("terrainTex_snowTempFull", t.texSnowTempFull);
        list.add("terrainTex_snowTempNone", [&] { return glm::max(t.texSnowTempNone, t.texSnowTempFull + 1e-3f); }, t.texSnowTempNone, t.texSnowTempFull);
        list.add("terrainTex_snowSlopeStart", t.texSnowSlopeStart);
        list.add("terrainTex_snowSlopeFull", [&] { return glm::max(t.texSnowSlopeFull, t.texSnowSlopeStart + 1e-3f); }, t.texSnowSlopeFull, t.texSnowSlopeStart);
        list.add("terrainTex_snowAridity", [&] { return glm::max(t.texSnowAridity, 1e-3f); }, t.texSnowAridity);
        list.add("terrainTex_parallaxDepthGround", [&] { return glm::max(t.texParallaxDepthGround, 0.0f); }, t.texParallaxDepthGround);
        list.add("terrainTex_parallaxDepthRock", [&] { return glm::max(t.texParallaxDepthRock, 0.0f); }, t.texParallaxDepthRock);
        list.add("terrainTex_parallaxFadeStart", [&] { return glm::max(t.texParallaxFadeStart, 0.0f); }, t.texParallaxFadeStart);
        list.add("terrainTex_parallaxFadeEnd",
            [&] { return t.texParallaxEnabled && t.texParallaxFadeEnd > 0.0f ? glm::max(t.texParallaxFadeEnd, t.texParallaxFadeStart + 0.1f) : 0.0f; },
            t.texParallaxEnabled, t.texParallaxFadeEnd, t.texParallaxFadeStart);
        // At least the march's 4 base steps (terrain_splat.inc.glsl clamps the step count into [4, this]).
        list.add("terrainTex_parallaxSteps", [&] { return glm::clamp((float)t.texParallaxSteps, 4.0f, 64.0f); }, t.texParallaxSteps);
        list.add("terrainTex_parallaxShadow", [&] { return glm::clamp(t.texParallaxShadow, 0.0f, 1.0f); }, t.texParallaxShadow);
        list.add("terrainTex_heightBlendContrast", [&] { return glm::max(t.texHeightBlendContrast, 0.0f); }, t.texHeightBlendContrast);
    }
    {
        // ---- Terrain tessellation ("Terrain/Tessellation")
        const TerrainSettings& t = Globals::settings.terrain;
        list.add("terrainTess_enabled", t.texTessEnabled);
        list.add("terrainTess_maxFactor", [&] { return glm::clamp((float)t.texTessMaxFactor, 1.0f, 64.0f); }, t.texTessMaxFactor);
        list.add("terrainTess_targetEdgePx", [&] { return glm::max(t.texTessTargetPx, 1.0f); }, t.texTessTargetPx);
        list.add("terrainTess_factorFalloff", [&] { return glm::clamp(t.texTessFalloffExponent, 0.05f, 16.0f); }, t.texTessFalloffExponent);
        list.add("terrainTess_fadeStart", [&] { return terrainTessFadeStart(t); }, t.texTessFadeStart);
        list.add("terrainTess_fadeEnd", [&] { return terrainTessFadeEnd(t); }, t.texTessFadeEnd, t.texTessFadeStart);
        list.add("terrainTess_invFadeWidth", [&] { return 1.0f / (terrainTessFadeEnd(t) - terrainTessFadeStart(t)); }, t.texTessFadeEnd, t.texTessFadeStart); // width >= 0.1
        // The relief's footprint (live: the centre view's projection and the render rect): the centre mvp's y scale (the
        // length of row 1 of its 3x3) x the render rect's height in px. spacingPerMetre = the target subdivided edge (m)
        // per metre of distance (the TES's / ground FS's height-map footprint, the clutter cull's), factorPerMetre = the
        // TCS's tessellation factor per metre of edge per metre of distance (unfloored).
        const auto centreProjYPx = [this]
        {
            const glm::mat4& mvp = m_views[VIEW_CENTER].mvp;
            const glm::vec2 s(m_renderExtent);
            return glm::length(glm::vec3(mvp[0][1], mvp[1][1], mvp[2][1])) * s.y * ((float)m_renderRect.getSize().y / s.y);
        };
        list.add("terrainTess_spacingPerMetre", [centreProjYPx, &t] { return 2.0f * glm::max(t.texTessTargetPx, 1.0f) / glm::max(centreProjYPx(), 1.0f); }, UboLive);
        list.add("terrainTess_factorPerMetre", [centreProjYPx, &t] { return 0.5f * centreProjYPx() / glm::max(t.texTessTargetPx, 1.0f); }, UboLive);
        list.add("terrainTess_depthGround", [&] { return glm::max(t.texTessDepthGround, 0.0f); }, t.texTessDepthGround);
        list.add("terrainTess_depthRock", [&] { return glm::max(t.texTessDepthRock, 0.0f); }, t.texTessDepthRock);
        list.add("terrainTess_freezeDistance", [&] { return glm::max(t.texTessFreezeDistance, 0.1f); }, t.texTessFreezeDistance);
        list.add("terrainTess_heightFalloff", [&] { return glm::clamp(t.texTessHeightFalloffExponent, 0.05f, 16.0f); }, t.texTessHeightFalloffExponent);
    }
    {
        // ---- Terrain water ("Terrain/Water")
        const TerrainSettings& w = Globals::settings.terrain;
        list.add("terrainWater_enabled", w.wetEnabled);
        list.add("terrainWater_texelSize", [&] { return terrainWetTexelSize(w); }, w.wetTexelSize);
        list.add("terrainWater_invTexelSize", [&] { return 1.0f / terrainWetTexelSize(w); }, w.wetTexelSize);
        list.add("terrainWater_darkening", [&] { return glm::clamp(w.wetDarkening, 0.0f, 1.0f); }, w.wetDarkening);
        list.add("terrainWater_waterRoughness", [&] { return glm::clamp(w.wetRoughness, 0.02f, 1.0f); }, w.wetRoughness); // perceptual, as the ocean's
        list.add("terrainWater_dryTempSensitivity", [&] { return glm::max(w.wetDryTempSens, 0.005f); }, w.wetDryTempSens); // the tweak min
        list.add("terrainWater_slopeDrain", [&] { return glm::max(w.wetSlopeDrain, 0.1f); }, w.wetSlopeDrain); // the tweak min
        list.add("terrainWater_fillStart", [&] { return glm::clamp(w.wetFillStart, 0.0f, 0.99f); }, w.wetFillStart);
        list.add("terrainWater_fillFull", [&] { return glm::clamp(w.wetFillFull, w.wetFillStart + 0.01f, 1.0f); }, w.wetFillFull, w.wetFillStart);
        list.add("terrainWater_fillCurve", [&] { return glm::clamp(w.wetFillCurve, 0.05f, 16.0f); }, w.wetFillCurve);
        list.add("terrainWater_edgeFade", [&] { return glm::max(w.wetEdgeFade, 1e-4f); }, w.wetEdgeFade);
        list.add("terrainWater_oceanBlend", [&] { return glm::max(w.wetOceanBlend, 0.01f); }, w.wetOceanBlend);
        list.add("terrainWater_waviness", [&] { return glm::clamp(w.wetWaviness, 0.0f, 1.0f); }, w.wetWaviness);
        list.add("terrainWater_normalScale", [&] { return glm::max(w.wetNormalScale, 0.0f); }, w.wetNormalScale);
        list.add("terrainWater_rippleStrength", [&] { return glm::max(w.wetRippleStrength, 0.0f); }, w.wetRippleStrength);
        list.add("terrainWater_oceanEdgeFade", [&] { return glm::max(w.wetOceanEdgeFade, 0.01f); }, w.wetOceanEdgeFade); // the tweak min
        // Film max slope as mesh normal.y thresholds for terrainPoolLevel: no pool below cos(max), the full level above
        // cos(max - fade). 90 = off (both below any normal).
        list.add("terrainWater_slopeCut", [&] {
            const float maxSlope = terrainFilmMaxSlopeDeg(w);
            return maxSlope >= 90.0f ? -2.0f : std::cos(glm::radians(maxSlope));
        }, w.wetFilmMaxSlope);
        list.add("terrainWater_slopeFull", [&] {
            const float maxSlope = terrainFilmMaxSlopeDeg(w);
            return maxSlope >= 90.0f ? -1.5f : std::cos(glm::radians(glm::max(maxSlope - glm::max(w.wetFilmSlopeFade, 0.0f), 0.0f))) + 1e-4f;
        }, w.wetFilmMaxSlope, w.wetFilmSlopeFade);
        list.add("terrainWater_flowSpeed", [&] { return glm::max(w.wetFilmFlowSpeed, 0.0f); }, w.wetFilmFlowSpeed);
        list.add("terrainWater_flowCycle", [&] { return glm::max(w.wetFilmFlowCycle, 0.05f); }, w.wetFilmFlowCycle);
        // Film flow slope gate as tan values: none below half the min slope, full at it.
        list.add("terrainWater_flowSlopeHalfTan", [&] { return std::tan(0.5f * terrainFilmFlowMinSlopeRad(w)); }, w.wetFilmFlowMinSlope);
        list.add("terrainWater_flowSlopeTan", [&] { return std::tan(terrainFilmFlowMinSlopeRad(w)) + 1e-4f; }, w.wetFilmFlowMinSlope);
        list.add("terrainWater_wetRoughness", [&] { return glm::clamp(w.wetGroundRoughness, 0.0f, 1.0f); }, w.wetGroundRoughness);
        list.add("terrainWater_underwaterRoughness", [&] { return glm::clamp(w.wetUnderwaterRoughness, 0.0f, 1.0f); }, w.wetUnderwaterRoughness);
        list.add("terrainWater_roughnessEdge", [&] { return glm::clamp(w.wetRoughnessEdge, 0.001f, 1.0f); }, w.wetRoughnessEdge);
        list.add("terrainWater_darkeningEdge", [&] { return glm::clamp(w.wetDarkeningEdge, 0.001f, 1.0f); }, w.wetDarkeningEdge);
        list.add("terrainWater_darkeningThreshold", [&] { return glm::clamp(w.wetDarkeningThreshold, 1e-3f, 1.0f); }, w.wetDarkeningThreshold);
        list.add("terrainWater_roughnessThreshold", [&] { return glm::clamp(w.wetRoughnessThreshold, 1e-3f, 1.0f); }, w.wetRoughnessThreshold);
        list.add("terrainWater_wetNormalScale", [&] { return glm::clamp(w.wetGroundNormalScale, 0.0f, 4.0f); }, w.wetGroundNormalScale);
        list.add("terrainWater_dryingPattern", [&] { return glm::clamp(w.wetDryingPattern, 0.0f, 1.0f); }, w.wetDryingPattern);
        list.add("terrainWater_invDryingPatternSize", [&] { return 1.0f / glm::max(w.wetDryingPatternSize, 0.05f); }, w.wetDryingPatternSize);
        list.add("terrainWater_dryingPatternRelief", [&] { return glm::clamp(w.wetDryingPatternRelief, 0.0f, 1.0f); }, w.wetDryingPatternRelief);
        list.add("terrainWater_dryingContrastHalf", [&] { return 0.5f * glm::max(w.wetDryingPatternContrast, 0.0f); }, w.wetDryingPatternContrast);
        list.add("terrainWater_invGlintSize", [&] { return 1.0f / glm::max(w.wetGlintSize, 0.005f); }, w.wetGlintSize);
        list.add("terrainWater_glintCoverage", [&] { return glm::clamp(w.wetGlintCoverage, 0.01f, 1.0f); }, w.wetGlintCoverage); // the tweak range
        list.add("terrainWater_glintRoughness", [&] { return glm::clamp(w.wetGlintRoughness, 0.01f, 1.0f); }, w.wetGlintRoughness);
    }
    {
        // ---- Rivers ("Terrain/Rivers/Surface"): the river / lake water (EPipelineIndex::River, River/river.fs.glsl). Its
        // RT ranges and toggles are the ocean's ("Ocean/RT").
        const TerrainSettings& r = Globals::settings.terrain;
        const OceanSettings& o = Globals::settings.ocean;
        list.add("river_absorption", [&] { return glm::max(r.riverAbsorption, glm::vec3(0.0f)); }, r.riverAbsorption);
        list.add("river_bodyTMax", [&] { return waterBodyTMax(glm::max(r.riverAbsorption, glm::vec3(0.0f)), oceanRefractionRange(o)); },
            r.riverAbsorption, o.rtRefractionRange, o.worldScale);
        list.add("river_scatterColor", [&] { return glm::max(r.riverScatterColor, glm::vec3(0.0f)); }, r.riverScatterColor);
        list.add("river_roughness", [&] { return glm::clamp(r.riverRoughness, 0.02f, 1.0f); }, r.riverRoughness);
        list.add("river_invRippleSize", [&] { return 1.0f / glm::max(r.riverRippleSize, 0.05f); }, r.riverRippleSize);
        list.add("river_rippleStrength", [&] { return glm::max(r.riverRippleStrength, 0.0f); }, r.riverRippleStrength);
        list.add("river_flowSpeed", [&] { return glm::max(r.riverFlowSpeed, 0.0f); }, r.riverFlowSpeed);
        list.add("river_lakeRipple", [&] { return glm::max(r.riverLakeRipple, 0.0f); }, r.riverLakeRipple);
        list.add("river_foamStrength", [&] { return glm::max(r.riverFoamStrength, 0.0f); }, r.riverFoamStrength);
        list.add("river_foamColor", [&] { return glm::max(r.riverFoamColor, glm::vec3(0.0f)); }, r.riverFoamColor);
        list.add("river_edgeSoftness", [&] { return glm::clamp(r.riverEdgeSoftness, 0.01f, 1.0f); }, r.riverEdgeSoftness);
        list.add("river_lakeEdgeFade", [&] { return glm::max(r.riverLakeEdgeFade, 1e-3f); }, r.riverLakeEdgeFade);
        list.add("river_waveHeight", [&] { return glm::max(r.riverWaveHeight, 0.0f); }, r.riverWaveHeight);
        list.add("river_waveTiling", [&] { return glm::max(r.riverWaveTiling, 0.01f); }, r.riverWaveTiling);
        list.add("river_waveRapids", [&] { return glm::max(r.riverWaveRapids, 0.0f); }, r.riverWaveRapids);
        list.add("river_nearRadius", [&] { return glm::max(r.riverNearRadius, 0.0f); }, r.riverNearRadius);
        list.add("river_nearDrop", [&] { return glm::max(r.riverNearDrop, 0.0f); }, r.riverNearDrop);
        list.add("river_fullSizeDepth", [&] { return glm::max(r.riverFullSizeDepth, 1e-3f); }, r.riverFullSizeDepth);
        list.add("river_smallFlow", [&] { return glm::clamp(r.riverSmallFlow, 0.0f, 1.0f); }, r.riverSmallFlow);
        list.add("river_wetness", [&] { return glm::clamp(r.riverWetness, 0.0f, 1.0f); }, r.riverWetness);
        list.add("river_nearCovered", [this] { return m_riverNearCovered; }, UboLive); // RiverSystem, per frame
        // The mist producer (river_mist.cs.glsl): the emitter slot (UINT32_MAX = off) and its look.
        list.add("river_mistEmitter", [this] { return m_particles.isEnabled() ? m_riverMistEmitter : UINT32_MAX; }, UboLive);
        list.add("river_mistRate", [&] { return glm::max(r.riverMistRate, 0.0f); }, r.riverMistRate);
        list.add("river_mistThreshold", [&] { return glm::clamp(r.riverMistThreshold, 0.0f, 0.99f); }, r.riverMistThreshold);
        list.add("river_mistCurve", [&] { return glm::max(r.riverMistCurve, 0.1f); }, r.riverMistCurve);
        list.add("river_mistCentering", [&] { return glm::max(r.riverMistCentering, 0.0f); }, r.riverMistCentering);
        list.add("river_mistSpeed", [&] { return glm::max(r.riverMistSpeed, 0.0f); }, r.riverMistSpeed);
        list.add("river_mistKick", [&] { return glm::max(r.riverMistKick, 0.0f); }, r.riverMistKick);
        list.add("river_mistHeight", [&] { return r.riverMistHeight; }, r.riverMistHeight);
        // A fall's plunge pool's mist (a source with a negative half-width): its own look.
        list.add("river_plungeCentering", [&] { return glm::max(r.riverPlungeMistCentering, 0.0f); }, r.riverPlungeMistCentering);
        list.add("river_plungeSpeed", [&] { return glm::max(r.riverPlungeMistSpeed, 0.0f); }, r.riverPlungeMistSpeed);
        list.add("river_plungeKick", [&] { return glm::max(r.riverPlungeMistKick, 0.0f); }, r.riverPlungeMistKick);
        list.add("river_plungeHeight", [&] { return r.riverPlungeMistHeight; }, r.riverPlungeMistHeight);
    }
    {
        // ---- Grass ("Grass")
        const GrassParams& g = Globals::settings.grass;
        // Live: THE NEAR GRASS CASCADE (m_grassNear: an ortho box ahead of the camera, standard Z) and the per-frame values.
        list.add("grass_shadowViewProj", [this] { return m_grassNear.viewProj; }, UboLive);
        list.add("grass_nearCentre", [this] { return m_grassNear.centre; }, UboLive);
        list.add("grass_nearRange", [this] { return m_grassNear.range; }, UboLive); // its half size (m; 0 = off)
        list.add("grass_nearTexel", [this] { return 2.0f * m_grassNear.range / (float)GRASS_NEAR_SHADOW_RESOLUTION; }, UboLive); // the receivers' normal offset
        // The pixel floor as world width per metre of distance: one pixel spans 2 d / m_mipPixelScale.
        list.add("grass_minWidthPerMetre", [this, &g] { return m_mipPixelScale > 0.0f ? g.minPixelWidth * 2.0f / m_mipPixelScale : 0.0f; }, UboLive);
        // 1 with grass (the terrain FS: the ground under the blades takes their root occlusion).
        list.add("grass_active", [this] { return grassActive() ? 1.0f : 0.0f; }, UboLive);
        // THE FAR TIER's extinction (1/m; grass.inc.glsl grassGroundCanopy): "Far/Thickness" x blades per m^2 x the mean
        // blade width (half the root width, x the types' mean width) - the view's, not the sun's. 0 = off.
        list.add("grass_farExtinction", [this, &g]
            {
                const float patchSize = grassPatchSize();
                const float bladesPerM2 = (float)m_grassPipeline.getBladesPerPatch() / (patchSize * patchSize);
                return grassActive() ? glm::max(g.farThickness, 0.0f) * bladesPerM2 * 0.5f * g.bladeWidth * grassTypeStats(g).meanWidth : 0.0f;
            }, UboLive);
        // The far tier's canopy sun extinction (1/m: "Far/Canopy shadow" x the same fold) and its look.
        list.add("grass_farSunExtinction", [this, &g]
            {
                const float patchSize = grassPatchSize();
                const float bladesPerM2 = (float)m_grassPipeline.getBladesPerPatch() / (patchSize * patchSize);
                return grassActive() ? glm::max(g.farCanopyShadow, 0.0f) * bladesPerM2 * 0.5f * g.bladeWidth * grassTypeStats(g).meanWidth : 0.0f;
            }, UboLive);
        list.add("grass_farBrightness", [&g] { return glm::max(g.farBrightness, 0.0f); }, g.farBrightness);
        list.add("grass_farRoughness", [&g] { return glm::clamp(g.farRoughness, 0.05f, 1.0f); }, g.farRoughness); // the BRDF's alpha floor
        list.add("grass_farUpright", [&g] { return glm::max(g.farUpright, 0.0f); }, g.farUpright);
        list.add("grass_farNormalVariation", [&g] { return glm::max(g.farNormalVariation, 0.0f); }, g.farNormalVariation);
        list.add("grass_farDiffuseVariation", [&g] { return glm::max(g.farDiffuseVariation, 0.0f); }, g.farDiffuseVariation);
        list.add("grass_farSunGlint", [&g] { return glm::clamp(g.farSunGlint, 0.0f, 1.0f); }, g.farSunGlint);
        list.add("grass_farRippleGlint", [&g] { return glm::clamp(g.farRippleGlint, 0.0f, 1.0f); }, g.farRippleGlint);
        list.add("grass_farRippleLean", [&g] { return g.farRippleLean; }, g.farRippleLean);
        list.add("grass_farBladeLight", [&g] { return glm::clamp(g.farBladeLight, 0.0f, 1.0f); }, g.farBladeLight);
        list.add("grass_farTransmission", [&g] { return glm::max(g.farTransmission, 0.0f); }, g.farTransmission);
        list.add("grass_farTransmissionFocus", [&g] { return glm::max(g.farTransmissionFocus, 1.0f); }, g.farTransmissionFocus);
        list.add("grass_farTransmissionGlow", [&g] { return glm::max(g.farTransmissionGlow, 0.0f); }, g.farTransmissionGlow);
        list.add("grass_farStripes", [&g] { return glm::clamp(g.farStripes, 0.0f, 1.0f); }, g.farStripes);
        list.add("grass_farStripeLength", [&g] { return glm::max(g.farStripeLength, 0.005f) * g.bladeHeight; }, g.farStripeLength, g.bladeHeight); // m
        list.add("grass_farStripeWidth", [&g] { return glm::max(g.farStripeWidth, 0.1f) * glm::max(g.bladeWidth, 0.002f); }, g.farStripeWidth, g.bladeWidth); // m
        list.add("grass_stripeAnchorNew", [this] { return glm::vec4(m_grassStripeAnchor.now, m_grassStripeAnchor.blend); }, UboLive); // xyz, w = the blend (0 old .. 1 new)
        list.add("grass_stripeAnchorOld", [this] { return glm::vec4(m_grassStripeAnchor.old, 0.0f); }, UboLive); // xyz
        list.add("grass_prevTime", [this] { return m_prevFrameTime; }, UboLive); // LAST frame's u_timeSeconds (the motion vectors)
        list.add("grass_rootAlbedo", [&] { return srgbToLinear(g.rootColor); }, g.rootColor);
        list.add("grass_roughness", g.roughness);
        list.add("grass_tipAlbedo", [&] { return srgbToLinear(g.tipColor); }, g.tipColor);
        list.add("grass_colorVariation", g.colorVariation);
        list.add("grass_dryAlbedo", [&] { return srgbToLinear(g.dryColor); }, g.dryColor);
        list.add("grass_dryAmount", [&] { return glm::clamp(g.dryAmount, 0.0f, 1.0f); }, g.dryAmount);
        // The clamp GrassPipeline::setBladesPerPatch applies to its index buffer.
        list.add("grass_bladesPerPatch", [&] { return (float)glm::clamp(g.bladesPerPatch, 1, (int)RendererVKLayout::GRASS_MAX_BLADES); }, g.bladesPerPatch);
        list.add("grass_patchSize", [this] { return grassPatchSize(); }, g.patchSize);
        list.add("grass_range", [this] { return grassGridRange(); }, g.range, g.patchSize);
        list.add("grass_rangeFade", [this, &g] { return glm::clamp(g.rangeFade, 0.5f, grassGridRange()); }, g.rangeFade, g.range, g.patchSize); // the tweak min: smoothstep needs two edges
        list.add("grass_bladeHeight", g.bladeHeight);
        list.add("grass_heightVariation", [&] { return glm::clamp(g.heightVariation, 0.0f, 1.0f); }, g.heightVariation);
        list.add("grass_bladeWidth", g.bladeWidth);
        list.add("grass_rootSink", g.rootSink);
        list.add("grass_thinStart", [&] { return glm::max(g.thinStart, 0.1f); }, g.thinStart);
        list.add("grass_thinExponent", g.thinExponent);
        list.add("grass_widthCompensation", g.widthCompensation);
        list.add("grass_maxWidthScale", [&] { return glm::max(g.maxWidthScale, 1.0f); }, g.maxWidthScale);
        list.add("grass_lod1Distance", g.lod1Distance);
        list.add("grass_lod2Distance", [&] { return grassLod2Distance(g); }, g.lod2Distance, g.lod1Distance);
        list.add("grass_lod3Distance", [&] { return glm::max(g.lod3Distance, grassLod2Distance(g)); }, g.lod3Distance, g.lod2Distance, g.lod1Distance);
        list.add("grass_lodMorphBand", [&] { return glm::clamp(g.lodMorphBand, 0.01f, 1.0f); }, g.lodMorphBand); // the tweak min: smoothstep needs two edges
        list.add("grass_groundBlend", g.groundBlend);
        // The direction, speed and gusts are the shared wind's (wind.inc.glsl); these the blades' response to it.
        list.add("grass_windBend", [&] { return glm::max(g.windBend, 0.0f); }, g.windBend);
        list.add("grass_rippleBend", [&] { return glm::max(g.rippleBend, 0.0f); }, g.rippleBend);
        list.add("grass_invRippleSize", [&] { return 1.0f / glm::max(g.rippleSize, 0.01f); }, g.rippleSize);
        list.add("grass_stiffHeight2", [&] { return glm::max(g.stiffHeight, 0.0f) * glm::max(g.stiffHeight, 0.0f); }, g.stiffHeight);
        list.add("grass_swayFrequency", g.swayFrequency);
        list.add("grass_windFadeStart", g.windFadeStart);
        list.add("grass_windFadeEnd", [&] { return glm::max(g.windFadeEnd, g.windFadeStart + 0.01f); }, g.windFadeEnd, g.windFadeStart);
        list.add("grass_curvature", g.curvature);
        list.add("grass_growBand", [&] { return glm::max(g.growBand, 0.01f); }, g.growBand);
        list.add("grass_sizeByCover", [&] { return glm::clamp(g.sizeByCover, 0.0f, 1.0f); }, g.sizeByCover);
        list.add("grass_widthByHeight", [&] { return g.widthByHeight; }, g.widthByHeight);
        // The root occlusion inside the near grass cascade, and outside it ("Shadows/Far root occlusion").
        list.add("grass_rootOcclusion", g.rootOcclusion);
        list.add("grass_farRootOcclusion", [&] { return glm::clamp(g.farRootOcclusion, 0.0f, 4.0f); }, g.farRootOcclusion); // above 1: the shaders floor the light at 0
        list.add("grass_transmission", g.transmission);
        list.add("grass_roundness", g.roundness);
        list.add("grass_viewTurn", [&] { return glm::clamp(g.viewTurn, 0.0f, 1.0f); }, g.viewTurn);
        list.add("grass_viewTurnBand", [&] { return glm::max(g.viewTurnBand, 0.01f); }, g.viewTurnBand);
        list.add("grass_coldTemperature", g.coldTemperature);
        list.add("grass_warmTemperature", [&] { return glm::max(g.warmTemperature, g.coldTemperature + 0.01f); }, g.warmTemperature, g.coldTemperature);
        list.add("grass_coldDarkening", [&] { return glm::clamp(g.coldDarkening, 0.0f, 1.0f); }, g.coldDarkening);
        list.add("grass_shadowBias", [&] { return glm::max(g.shadowBias, 0.0f); }, g.shadowBias);
        // The far tier's sun path through its layer (grass.inc.glsl grassGroundCanopy; live: the sun): 1 / the sun's
        // elevation, floored at 0.1.
        const SkyParams& sky = Globals::settings.sky;
        // "Far root occlusion" as it is on the DIRECT SUN (live: the sun): x 1 + "by sun height" at the horizon, x 1 at
        // the "neutral sun angle", x 1 - it overhead; linear in sun.y on each side of the neutral height.
        list.add("grass_farRootSun", [&g, &sky]
            {
                const float sunY = glm::clamp(skySunDirection(sky).y, 0.0f, 1.0f);
                const float neutral = glm::sin(glm::radians(glm::clamp(g.farRootOcclusionNeutralAngle, 5.0f, 85.0f)));
                const float bySun = sunY < neutral ? 1.0f - sunY / neutral : -(sunY - neutral) / (1.0f - neutral); // +1 horizon .. 0 .. -1 overhead
                return glm::clamp(g.farRootOcclusion, 0.0f, 4.0f) * (1.0f + glm::clamp(g.farRootOcclusionBySun, 0.0f, 1.0f) * bySun);
            }, UboLive);
        list.add("grass_invSunY", [&sky] { return 1.0f / glm::max(skySunDirection(sky).y, 0.1f); }, UboLive);
        // Where the near cascade's weight starts to fall, as a share of its reach (grass.inc.glsl grassNearShadow).
        list.add("grass_nearBlendStart", [&] { return 1.0f - glm::clamp(g.nearShadowBlend, 0.02f, 1.0f); }, g.nearShadowBlend);
        list.add("grass_nearStrength", [&] { return glm::clamp(g.nearShadowStrength, 0.0f, 1.0f); }, g.nearShadowStrength);
        list.add("grass_nearBias", [&] { return glm::max(g.nearShadowBias, 0.0f); }, g.nearShadowBias);
        list.add("grass_canopyThinning", [&] { return glm::clamp(g.canopyThinning, 0.0f, 1.0f); }, g.canopyThinning);
        // THE TUFTS (grass_blade.inc.glsl): tufts per patch, and the most blades one holds (they are dealt in turn).
        list.add("grass_tufts", [&g] { return (float)grassTufts(g); }, g.bladesPerPatch, g.bladesPerTuft);
        // A tuft root's jitter off its R2 point, in cells: half the mean spacing of the tufts.
        list.add("grass_tuftJitter", [&g] { return 0.5f / glm::sqrt((float)grassTufts(g)); }, g.bladesPerPatch, g.bladesPerTuft);
        list.add("grass_tuftMembers", [&g] { return (float)grassTuftMembers(g); }, g.bladesPerPatch, g.bladesPerTuft);
        list.add("grass_tuftRadius", [&] { return glm::max(g.tuftRadius, 0.0f); }, g.tuftRadius);
        list.add("grass_tuftFan", [&] { return glm::clamp(g.tuftFan, 0.0f, 1.0f); }, g.tuftFan);
        list.add("grass_tuftSizeVariation", [&] { return glm::clamp(g.tuftSizeVariation, 0.0f, 0.9f); }, g.tuftSizeVariation);
        // THE GRASS TYPES: per type (x = height, y = width, z = curvature - the blade tweaks' factors -, w = its share of
        // all the shares) and (rgb = its tint x brightness, linear; w = its seed stalk share). Live: arrays (a baked array
        // would be one constant).
        list.add("grass_invTypePatchSize", [&] { return 1.0f / glm::max(g.typePatchSize, 0.5f); }, g.typePatchSize);
        // "TYPE BLENDING" as the power on the types' scores (grass.inc.glsl): the blades' (1 / blending; 0 = no blending,
        // the highest score takes every tuft) and the far tier's (the same, at most the 6th - its stand-in for the hard pick).
        list.add("grass_typeBlendPower", [&] { return g.typeBlending > 0.0f ? 1.0f / glm::min(g.typeBlending, 1.0f) : 0.0f; }, g.typeBlending);
        list.add("grass_typeFarPower", [&] { return g.typeBlending > 0.0f ? glm::min(1.0f / glm::min(g.typeBlending, 1.0f), 6.0f) : 6.0f; }, g.typeBlending);

        list.addArray("grass_typeShape", RendererVKLayout::GRASS_TYPES, [&g](uint32 i)
            {
                const GrassParams::Type& t = g.types[i];
                return glm::vec4(glm::max(t.height, 0.1f), glm::max(t.width, 0.1f), glm::max(t.curvature, 0.0f), grassTypeShare(g, (int)i));
            }, UboLive);
        // The four shares as one value (the types' scores: grass.inc.glsl grassTypeScores).
        list.add("grass_typeShares", [&g]
            {
                return glm::vec4(grassTypeShare(g, 0), grassTypeShare(g, 1), grassTypeShare(g, 2), grassTypeShare(g, 3));
            }, UboLive);
        // THE FAR TIER's COLOURS per type (grass.inc.glsl grassFarColor), linear:
        // - its BLADES: the tip colour x its tint x "Far/Brightness" (the view into the blades meets darker parts than
        //   their tips);
        // - its SEED STALKS, where they are too thin to show as stalks: a third their seed heads, the rest the stalks
        //   under them (the blade FS's half straw, half the type's blades) - matched by eye to the blades' seeding patches
        //   near the camera (pure seed colour read too pink). At FULL brightness: they are the layer's top.
        list.addArray("grass_typeFarBlade", RendererVKLayout::GRASS_TYPES, [&g](uint32 i)
            {
                const GrassParams::Type& t = g.types[i];
                return glm::vec4(srgbToLinear(g.tipColor) * srgbToLinear(t.tint) * (glm::max(t.brightness, 0.0f) * glm::max(g.farBrightness, 0.0f)), 0.0f);
            }, UboLive);
        list.addArray("grass_typeFarStalk", RendererVKLayout::GRASS_TYPES, [&g](uint32 i)
            {
                const GrassParams::Type& t = g.types[i];
                const glm::vec3 blades = srgbToLinear(g.tipColor) * srgbToLinear(t.tint) * glm::max(t.brightness, 0.0f);
                return glm::vec4(0.35f * srgbToLinear(g.seedColor) + 0.325f * (blades + srgbToLinear(g.dryColor)), 0.0f);
            }, UboLive);
        list.addArray("grass_typeTint", RendererVKLayout::GRASS_TYPES, [&g](uint32 i)
            {
                const GrassParams::Type& t = g.types[i];
                return glm::vec4(srgbToLinear(t.tint) * glm::max(t.brightness, 0.0f), glm::clamp(t.seedStalks, 0.0f, 1.0f));
            }, UboLive);
        // THE FAR TIER's SEED STALKS (grass.inc.glsl grassFarColor): per type their optical depth for a view at 45
        // degrees - "Far/Seed heads" x its seed stalks per m^2 x the area of a stalk that shows over the blades, in units
        // of the stalk's height (the blade height x the type's x "Seed stalks/Height", at the mean height variation) x its
        // width (the blade width x the type's x "Seed stalks/Width"):
        // - the HEAD: "Seed head length" x "Seed head width" x 0.447 (the mean of grassBladeWidth's head profile,
        //   sin(pi s) (1 - s^2));
        // - the STALK under it, down to 0.6 of the blades' height (they thin to their tips, so it shows between them), at
        //   its mean width there (0.75).
        list.add("grass_typeSeedFar", [this, &g]
            {
                glm::vec4 depth(0.0f);
                if (!grassActive())
                    return depth;
                const float patchSize = grassPatchSize();
                const float bladesPerM2 = (float)m_grassPipeline.getBladesPerPatch() / (patchSize * patchSize);
                const float seedHeight = glm::max(g.seedHeight, 0.5f), seedLength = glm::clamp(g.seedLength, 0.05f, 0.6f);
                const float shown = seedLength * glm::max(g.seedHeadWidth, 1.0f) * 0.447f + glm::max(1.0f - 0.6f / seedHeight - seedLength, 0.0f) * 0.75f;
                const float stalkHeight = g.bladeHeight * seedHeight * (1.0f - 0.5f * g.heightVariation);
                const float stalkWidth = g.bladeWidth * glm::max(g.seedWidth, 0.05f);
                for (int i = 0; i < GrassParams::TYPES; ++i)
                {
                    const GrassParams::Type& t = g.types[i];
                    depth[i] = glm::max(g.farSeedHeads, 0.0f) * bladesPerM2 * glm::clamp(t.seedStalks, 0.0f, 1.0f)
                        * shown * stalkHeight * glm::max(t.height, 0.1f) * stalkWidth * glm::max(t.width, 0.1f);
                }
                return depth;
            }, UboLive);
        // The layer's means (the canopy height, the far tier's colour) and the tallest blade (the cull's bounds).
        list.add("grass_maxHeightScale", [&g] { return grassTypeStats(g).maxHeight; }, UboLive);
        list.add("grass_meanHeightScale", [&g] { return grassTypeStats(g).meanHeight; }, UboLive);
        list.add("grass_meanTint", [&g] { return grassTypeStats(g).meanTint; }, UboLive);
        // SEED STALKS and the blade's detail.
        list.add("grass_seedHeight", [&] { return glm::max(g.seedHeight, 0.5f); }, g.seedHeight);
        list.add("grass_seedWidth", [&] { return glm::max(g.seedWidth, 0.05f); }, g.seedWidth);
        list.add("grass_seedLength", [&] { return glm::clamp(g.seedLength, 0.05f, 0.6f); }, g.seedLength);
        list.add("grass_seedHeadWidth", [&] { return glm::max(g.seedHeadWidth, 1.0f); }, g.seedHeadWidth);
        list.add("grass_seedAlbedo", [&] { return srgbToLinear(g.seedColor); }, g.seedColor);
        list.add("grass_seedFarBlade", [&] { return glm::max(g.seedFarBlade, 0.0f); }, g.seedFarBlade);
        list.add("grass_midrib", [&] { return glm::clamp(g.midrib, -1.0f, 1.0f); }, g.midrib);
    }
    {
        // ---- Ground clutter ("Clutter": clutter_cull.cs.glsl and the clutter / flower shaders)
        const ClutterSettings& c = Globals::settings.clutter;
        list.add("clutter_densityScale", [&] { return glm::max(c.densityScale, 0.0f); }, c.densityScale);
        list.add("clutter_rangeScale", [&] { return glm::max(c.rangeScale, 0.0f); }, c.rangeScale);
        list.add("clutter_growBand", [&] { return glm::max(c.growBand, 0.01f); }, c.growBand);
        list.add("clutter_rangeFade", [&] { return glm::clamp(c.rangeFade, 0.01f, 1.0f); }, c.rangeFade);
        list.add("clutter_jitter", [&] { return glm::max(c.jitter, 0.0f); }, c.jitter);
        list.add("clutter_lod1Size", c.lod1Size);
        list.add("clutter_lod2Size", [&] { return glm::min(c.lod2Size, c.lod1Size); }, c.lod2Size, c.lod1Size);
        list.add("clutter_flowerLod1Distance", c.flowerLod1Distance);
        list.add("clutter_flowerLod2Distance", [&] { return glm::max(c.flowerLod2Distance, c.flowerLod1Distance); }, c.flowerLod2Distance, c.flowerLod1Distance);
        list.add("clutter_flowerTransmission", c.flowerTransmission);
        list.add("clutter_flowerRoughness", [&] { return glm::clamp(c.flowerRoughness, 0.05f, 1.0f); }, c.flowerRoughness);
        list.add("clutter_contactDarkening", [&] { return glm::clamp(c.contactDarkening, 0.0f, 1.0f); }, c.contactDarkening);
        list.add("clutter_contactHeight", [&] { return glm::max(c.contactHeight, 0.001f); }, c.contactHeight);
    }
    {
        // ---- Trees ("Trees": the leaves and the voxel tier, the tree wind, the far-tree volume's march shading - the bake's
        // geometry rides its push block: the march reads the BAKED volume, not this frame's settings)
        const FoliageParams& f = Globals::settings.foliage;
        const FarTreeParams& s = Globals::settings.farTree;
        // Live: the far-tree volume's HAND-OVER as of this frame (its state changes only in record(), after this build) -
        // the new bake's centre and the fraction of rays that pick it - and the wind's motion vectors and reach.
        list.add("foliage_handoverCentre", [this] { const glm::vec4 h = m_treeVolume.handoverUbo(); return glm::vec2(h.x, h.y); }, UboLive);
        list.add("foliage_handoverFade", [this] { return m_treeVolume.handoverUbo().z; }, UboLive);
        list.add("foliage_farMarched", [this] { return farTreesActive(); }, UboLive); // the far-tree volume marches this frame (the fog apply composites it)
        list.add("foliage_windPrevTime", [this] { return m_prevFrameTime; }, UboLive);
        // The culls grow a tree's bound by the sway's reach: the strongest gust (a 2D vector), a tree twice the reference
        // height (the bend x 4), the branch tips (x 1.5 for the tree scale) and a leaf.
        list.add("foliage_windReach", [this, &f]
            {
                const float strongest = glm::max(m_windParams.speed, 0.0f) + glm::max(m_windParams.gustStrength, 0.0f) * 1.42f;
                return glm::max(f.windBend, 0.0f) * strongest * strongest * (1.0f + glm::max(f.windSway, 0.0f)) * 4.0f
                    + glm::max(f.windBranch, 0.0f) * strongest * 1.5f + glm::max(f.windLeaf, 0.0f);
            }, UboLive);
        list.add("foliage_rtRange", f.rtRange);
        // THE CANOPY MAP (setCanopyMap; canopy_occlusion.inc.glsl): its strength, its u_textures index, its square.
        list.add("foliage_canopyOcclusion", [&] { return glm::clamp(f.canopyOcclusion, 0.0f, 1.0f); }, f.canopyOcclusion);
        list.add("foliage_canopyTex", [this] { return (uint32)m_canopyTex; }, UboLive);
        list.add("foliage_canopyOrigin", [this] { return m_canopyOrigin; }, UboLive);
        list.add("foliage_canopyInvSize", [this] { return m_canopyInvSize; }, UboLive); // 0 = no map
        list.add("foliage_transmission", [&] { return glm::max(f.transmission, 0.01f); }, f.transmission); // the tweak min
        list.add("foliage_transmissionFocus", f.transmissionFocus);
        list.add("foliage_transmissionGlow", f.transmissionGlow);
        list.add("foliage_transmissionShadow", f.transmissionShadow);
        list.add("foliage_minNoV", [&] { return glm::clamp(f.minNoV, 0.0f, 0.9f); }, f.minNoV);
        list.add("foliage_leafNormalStrength", [&] { return glm::clamp(f.leafNormalStrength, 0.0f, 4.0f); }, f.leafNormalStrength);
        list.add("foliage_leafSpecCurve", [&] { return glm::clamp(f.leafSpecCurve, 0.0f, 8.0f); }, f.leafSpecCurve);
        list.add("foliage_leafSpecular", [&] { return glm::clamp(f.leafSpecular, 0.0f, 1.0f); }, f.leafSpecular);
        list.add("foliage_leafTransmissionCentre", [&] { return glm::clamp(f.leafTransmissionCentre, 0.0f, 1.0f); }, f.leafTransmissionCentre);
        list.add("foliage_leafRoughness", [&] { return glm::clamp(f.leafRoughness, 0.05f, 1.0f); }, f.leafRoughness);
        list.add("foliage_leafPatchVariation", [&] { return glm::clamp(f.leafPatchVariation, 0.0f, 1.0f); }, f.leafPatchVariation);
        list.add("foliage_invLeafPatchSize", [&] { return 1.0f / glm::max(f.leafPatchSize, 0.1f); }, f.leafPatchSize);
        list.add("foliage_leafSkyWrap", [&] { return glm::clamp(f.leafSkyWrap, 0.0f, 1.0f); }, f.leafSkyWrap);
        // THE VOXEL TIER'S LEVEL (tree_voxel_march.fs, tree_leaf_sun.inc): log2 of a voxel's size per metre of distance at ONE
        // RENDERED pixel, + "Voxel LOD bias" - a level = log2(level 0's voxels x the distance / the box's cube root) + this.
        // The RENDERED pixel, not the output one: under DLSS the march was finer than the pixels it fills (at 4K Quality by
        // 0.585 levels).
        // The pixels ONE voxel march covers ("Voxel march shading rate", the march pipelines' VRS; 1 x 1 without the device's
        // support): the march and the lighting both build their ray through the block's centre (tree_voxel_ray.inc).
        list.add("foliage_voxelMarchBlock", [&f]
            {
                const int rate = Globals::device.supportsFragmentShadingRate() ? f.voxelMarchRate : 0;
                return glm::vec2(rate >= 1 ? 2.0f : 1.0f, rate >= 2 ? 2.0f : 1.0f);
            }, UboLive);
        list.add("foliage_voxelLodLog2", [this, &f]
            { return f.voxelLodBias + 1.0f - glm::log2(glm::max(m_mipPixelScale * m_renderScale.y, 1e-3f)); }, UboLive);
        list.add("foliage_voxelMarchNoise", [&] { return glm::clamp(f.voxelMarchNoise, 0.0f, 1.0f); }, f.voxelMarchNoise);
        list.add("foliage_voxelSharp", [&] { return f.voxelSharp ? 1.0f : 0.0f; }, f.voxelSharp);
        list.add("foliage_voxelDensity", [&] { return 1.0f - glm::clamp(f.voxelThinning, 0.0f, 0.95f); }, f.voxelThinning);
        list.add("foliage_voxelSelfShadow", [&] { return glm::max(f.voxelSelfShadow, 0.0f); }, f.voxelSelfShadow);
        list.add("foliage_voxelSelfShadowLevels", [&] { return (float)glm::clamp(f.voxelSelfShadowLevels, 1, 3); }, f.voxelSelfShadowLevels);
        list.add("foliage_voxelInteriorDarkening", [&] { return glm::clamp(f.voxelInteriorDarkening, 0.0f, 1.0f); }, f.voxelInteriorDarkening);
        // The trees' shadow casters: the voxel grids (the shadow cull's routing, tree_cull.inc.glsl). LOCKABLE: baked off, the
        // depth-caster pipeline (tree_shadow_depth.vs / .fs, which draws every shadow billboard) compiles with no voxel
        // caster in it - its march set that fragment shader's register count, its rectangle that vertex shader's.
        list.add("foliage_voxelShadows", [&] { return f.voxelShadows ? 1.0f : 0.0f; }, f.voxelShadows);
        list.add("foliage_voxelShadowCoverage", [&] { return glm::clamp(f.voxelShadowCoverage, 0.05f, 0.99f); }, f.voxelShadowCoverage);
        list.add("foliage_voxelShadowLodBias", f.voxelShadowLodBias);
        list.add("foliage_windBend", [&] { return glm::max(f.windBend, 0.0f); }, f.windBend);
        list.add("foliage_windInvRefHeight", [&] { return 1.0f / glm::max(f.windRefHeight, 0.1f); }, f.windRefHeight);
        list.add("foliage_windSway", [&] { return glm::max(f.windSway, 0.0f); }, f.windSway);
        list.add("foliage_windSwayHz", [&] { return glm::max(f.windSwayFrequency, 0.0f); }, f.windSwayFrequency);
        list.add("foliage_windBranch", [&] { return glm::max(f.windBranch, 0.0f); }, f.windBranch);
        list.add("foliage_windBranchHz", [&] { return glm::max(f.windBranchFrequency, 0.0f); }, f.windBranchFrequency);
        list.add("foliage_windLeaf", [&] { return glm::max(f.windLeaf, 0.0f); }, f.windLeaf);
        list.add("foliage_windLeafHz", [&] { return glm::max(f.windLeafFrequency, 0.0f); }, f.windLeafFrequency);
        list.add("foliage_windVoxelSway", [&] { return glm::max(f.windVoxelSway, 0.0f); }, f.windVoxelSway);
        list.add("foliage_windVoxelSwayFar", [&] { return glm::max(f.windVoxelSwayFar, 0.0f) * 0.01f; }, f.windVoxelSwayFar); // per m
        list.add("foliage_windBranchFadeStart", f.windBranchFadeStart);
        list.add("foliage_windBranchFadeEnd", [&] { return glm::max(f.windBranchFadeEnd, f.windBranchFadeStart + 0.01f); }, f.windBranchFadeEnd, f.windBranchFadeStart);
        list.add("foliage_windLeafFadeStart", f.windLeafFadeStart);
        list.add("foliage_windLeafFadeEnd", [&] { return glm::max(f.windLeafFadeEnd, f.windLeafFadeStart + 0.01f); }, f.windLeafFadeEnd, f.windLeafFadeStart);
        list.add("foliage_windTrunkFadeEnd", [&] { return glm::max(f.windTrunkFadeEnd, 100.0f); }, f.windTrunkFadeEnd); // the tweak min: the 100 m fade band
        list.add("foliage_farStepScale", [&] { return glm::max(s.stepScale, 0.05f); }, s.stepScale);
        list.add("foliage_farStepExponent", [&] { return glm::clamp(s.stepExponent, 0.0f, 2.0f); }, s.stepExponent);
        list.add("foliage_farMaxSteps", [&] { return (float)s.maxSteps; }, s.maxSteps);
        list.add("foliage_farOverlap", [&] { return glm::max(s.overlap, 1.0f); }, s.overlap);
        list.add("foliage_farShrink", [&] { return glm::max(s.blobShrink, 0.0f); }, s.blobShrink);
        list.add("foliage_farAmbient", s.ambient);
        list.add("foliage_farSelfShadow", s.selfShadow);
        list.add("foliage_farNormalStrength", [&] { return glm::clamp(s.normalStrength, 0.01f, 1.0f); }, s.normalStrength); // the tweak range
        list.add("foliage_farForwardScatter", [&] { return glm::clamp(s.forwardScatter, -0.95f, 0.95f); }, s.forwardScatter);
        list.add("foliage_farTransmission", [&] { return glm::max(s.transmission, 0.0f); }, s.transmission);
        list.add("foliage_farSaturation", [&] { return glm::max(s.saturationScale, 0.0f); }, s.saturationScale);
    }
    {
        // ---- Rocks ("Rocks/Material")
        const RockParams& r = Globals::settings.rock;
        list.add("rock_coverAmount", [&] { return glm::clamp(r.coverAmount, 0.0f, 1.0f); }, r.coverAmount);
        list.add("rock_coverStart", [&] { return rockCoverStart(r); }, r.coverSlopeStart);
        list.add("rock_coverFull", [&] { return glm::max(glm::clamp(r.coverSlopeFull, 0.0f, 1.0f), rockCoverStart(r) + 1e-3f); }, r.coverSlopeFull, r.coverSlopeStart);
        list.add("rock_invCoverPatchSize", [&] { return 1.0f / glm::max(r.coverPatchSize, 0.05f); }, r.coverPatchSize);
        list.add("rock_contactHeight", [&] { return glm::max(r.contactHeight, 1e-3f); }, r.contactHeight);
        list.add("rock_contactBlend", [&] { return glm::clamp(r.contactBlend, 0.0f, 1.0f); }, r.contactBlend);
        list.add("rock_contactDarkening", [&] { return glm::clamp(r.contactDarkening, 0.0f, 1.0f); }, r.contactDarkening);
        list.add("rock_contactFadeDistance", [&] { return glm::max(r.contactFadeDistance, 1.0f); }, r.contactFadeDistance);
        list.add("rock_uvScale", [&] { return glm::max(r.uvScale, 0.01f); }, r.uvScale);
        list.add("rock_cavityAo", [&] { return glm::clamp(r.cavityAo, 0.0f, 1.0f); }, r.cavityAo);
        list.add("rock_cavityCover", [&] { return glm::clamp(r.cavityCover, 0.0f, 1.0f); }, r.cavityCover);
    }
    {
        // ---- LOD ("LOD")
        const MeshLodParams& l = Globals::settings.lod;
        list.add("lod_maxErrorPx", [&] { return oc::max(0.01f, l.maxErrorPixels) * std::exp2((float)l.bias); }, l.maxErrorPixels, l.bias);
        list.add("lod_hysteresis", l.hysteresis);
        list.add("lod_fullResPixels", l.fullResPixels);
        list.add("lod_bias", l.bias);
        list.add("lod_forceLod", l.forceLod);
        list.add("lod_enabled", l.enabled);
    }
    {
        // ---- Force ("Force")
        const ForceFieldParams& f = Globals::settings.force;
        // Live (buildUboForce: the sampled shell tier's bake box).
        list.addArray("force_teamColors", MAX_FORCE_TEAMS, [this](uint32 i) { return glm::vec4(m_force.getParams().teamColors[i], 0.0f); }, UboLive); // rgb = linear team colour
        list.add("force_bakeMin", [this] { return m_forceBakeMin; }, UboLive);
        // The reach threshold an emitter marches the volume at (the VISIBLE-radius tier; none reaches FLT_MAX: no bake).
        list.add("force_bakeThreshold", [this] { return m_force.isShellBakeActive() ? glm::max(m_force.getParams().sampledShellRadius, 1.0f) : FLT_MAX; }, UboLive);
        list.add("force_bakeInvSize", [this] { return m_forceBakeInvSize; }, UboLive);
        list.add("force_bakeSize", [this] { return 1.0f / glm::max(m_forceBakeInvSize, glm::vec3(1e-9f)); }, UboLive); // the box size (huge while no bake)
        list.add("force_bakeEnabled", [this] { return m_force.isShellBakeActive(); }, UboLive);
        // The shell march's LOD: (px per radius / dist) / the full-detail px (0 = off).
        list.add("force_shellLodScale", [this] { return m_mipPixelScale * 0.5f / glm::max(m_force.getParams().shellFullResPixels, 1.0f); }, UboLive);
        // The union march's distance-grown step (m per m of distance): ~2 px of world size, the px scale floored at 1.
        list.add("force_unionStepPerDist", [this] { return 2.0f / glm::max(m_mipPixelScale * 0.5f, 1.0f); }, UboLive);
        // CAMERA-INSIDE: a property of ONE point per frame, so the full field is evaluated at the camera here (CPU mirror)
        // instead of a per-fragment re-sample at the ray origin in both fragment shaders.
        list.add("force_cameraInside", [this]
            {
                float phiCam[MAX_FORCE_TEAMS] = {};
                for (const ForceEmitterGpu& e : m_force.getEmitters())
                {
                    if ((e.teamFlags.y & FORCE_FLAG_ACTIVE) == 0u || (e.teamFlags.y & FORCE_FLAG_PASSIVE) != 0u)
                        continue;
                    phiCam[glm::min(e.teamFlags.x, MAX_FORCE_TEAMS - 1u)] += forceContributionCpu(m_cameraPos, e);
                }
                float best = 0.0f, second = 0.0f;
                for (float p : phiCam)
                {
                    if (p > best) { second = best; best = p; }
                    else second = glm::max(second, p);
                }
                return best - glm::max(forceIsoThreshold(m_force.getParams()), second) > 0.0f;
            }, UboLive);
        list.add("force_isoThreshold", [&] { return forceIsoThreshold(f); }, f.isoThreshold);
        list.add("force_rimPower", [&] { return glm::max(f.rimPower, 0.1f); }, f.rimPower);
        list.add("force_rimIntensity", [&] { return glm::max(f.rimIntensity, 0.0f); }, f.rimIntensity);
        list.add("force_shellAlpha", [&] { return glm::clamp(f.shellAlpha, 0.0f, 1.0f); }, f.shellAlpha);
        list.add("force_glowIntensity", [&] { return glm::max(f.contactGlowIntensity, 0.0f); }, f.contactGlowIntensity);
        list.add("force_glowWidth", [&] { return glm::max(f.contactGlowWidth, 1e-3f); }, f.contactGlowWidth);
        list.add("force_geoGlowDistance", [&] { return glm::max(f.geoGlowDistance, 0.01f); }, f.geoGlowDistance); // the tweak min
        list.add("force_marchSteps", [&] { return (float)glm::clamp(f.marchSteps, 8, 256); }, f.marchSteps);
        list.add("force_patternScale", [&] { return glm::max(f.patternScale, 0.0f); }, f.patternScale);
        list.add("force_patternSpeed", f.patternSpeed);
        list.add("force_patternIntensity", [&] { return glm::max(f.patternIntensity, 0.0f); }, f.patternIntensity);
        list.add("force_interiorAlpha", [&] { return glm::clamp(f.interiorAlpha, 0.0f, 1.0f); }, f.interiorAlpha);
        list.add("force_backfaceAlpha", [&] { return glm::clamp(f.backfaceAlpha, 0.0f, 1.0f); }, f.backfaceAlpha);
        list.add("force_contactWallAlpha", [&] { return glm::clamp(f.contactWallAlpha, 0.0f, 1.0f); }, f.contactWallAlpha);
        // The opposing bound's smooth-max width k = smoothing x iso (force_field.inc.glsl forceOpposingBound; 0 = a hard
        // max) and 1 / max(k, 1e-5): the blend weight is 0 at k = 0 whatever the reciprocal.
        const auto junctionK = [&f] { return glm::clamp(f.junctionSmoothing, 0.0f, 2.0f) * forceIsoThreshold(f); };
        list.add("force_junctionK", junctionK, f.junctionSmoothing, f.isoThreshold);
        list.add("force_junctionInvK", [junctionK] { return 1.0f / glm::max(junctionK(), 1e-5f); }, f.junctionSmoothing, f.isoThreshold);
        list.add("force_densityRange", [&] { return glm::max(f.densityRange, 1e-3f); }, f.densityRange);
        list.add("force_unionStepSize", [&] { return glm::max(f.unionStepSize, 0.05f); }, f.unionStepSize);
        list.add("force_unionMaxSteps", [&] { return (float)glm::clamp(f.unionMaxSteps, 8, 512); }, f.unionMaxSteps);
    }
    {
        // ---- Particles ("Particles"; getParams() is ParticleState's registered storage)
        const ParticleParams& p = m_particles.getParams();
        list.add("particles_anisotropy", [&] { return glm::clamp(p.anisotropy, -0.95f, 0.95f); }, p.anisotropy);
        list.add("particles_rainShelterTolerance", [&] { return glm::max(p.rainOcclusionTolerance, 0.0f); }, p.rainOcclusionTolerance);
        list.add("particles_streakCameraBlur", [&] { return glm::clamp(p.streakCameraBlur, 0.0f, 1.0f); }, p.streakCameraBlur);
        list.add("particles_windSheetContrast", [&] { return glm::clamp(p.windSheetContrast, 0.0f, 1.0f); }, p.windSheetContrast);
        list.add("particles_invWindSheetSize", [&] { return 1.0f / glm::max(p.windSheetSize, 1.0f); }, p.windSheetSize);
        list.add("particles_windSheetDrift", [&] { return glm::max(p.windSheetDrift, 0.0f); }, p.windSheetDrift);
    }
    {
        // ---- Weather: THE wind ("Sky/Wind": the particles, the vegetation, the fog), the weather volumes' camera values,
        // the rain occlusion map (m_rainOcclusion) and the air now (all live), and the snow / rain band (lockable)
        const WindParams& wind = m_windParams;
        list.add("weather_rainOcclusionViewProj", [this] { return m_rainOcclusion.viewProj; }, UboLive); // a plain top-down ortho (standard Z)
        list.add("weather_windVelocity", [&wind] { const glm::vec2 d = wind.direction() * glm::max(wind.speed, 0.0f); return glm::vec3(d.x, 0.0f, d.y); }, UboLive);
        list.add("weather_gustStrength", [&wind] { return glm::max(wind.gustStrength, 0.0f); }, UboLive);
        list.add("weather_cameraVelocity", [this] { return m_cameraVelocity; }, UboLive); // the centre view's velocity this frame (m/s)
        list.add("weather_invGustSize", [&wind] { return 1.0f / glm::max(wind.gustSize, 1.0f); }, UboLive);
        list.add("weather_windDirection", [&wind] { return wind.direction(); }, UboLive); // unit XZ (valid at zero speed)
        list.add("weather_windSpeed", [&wind] { return glm::max(wind.speed, 0.0f); }, UboLive); // = length(windVelocity.xz)
        list.add("weather_windTravelSpeed", [&wind] { return glm::max(wind.speed, 1.0f); }, UboLive); // what the gusts / ripples travel at (>= 1 m/s)
        list.add("weather_cameraWaterY", [this] { return m_oceanSimPipeline.getCameraWaterSurface(); }, UboLive); // the LIVE water surface under the camera
        list.add("weather_cameraWaterValid", [this] { return m_oceanSimPipeline.hasCameraWaterSurface(); }, UboLive);
        list.add("weather_rainOcclusionPresent", [this] { return m_rainOcclusion.present; }, UboLive);
        list.add("weather_rainOcclusionInvRange", [this] { return m_rainOcclusion.invRange; }, UboLive); // 1 / its depth range (1/m)
        // THE AIR NOW (advanceWeather): C on the climate's temperature (the offset + the day-night swing), and the band in
        // which the precipitation turns from snow to rain (C of air, ordered).
        const WeatherSettings& w = Globals::settings.weather;
        list.add("weather_airOffset", [this] { return m_weatherAirOffset; }, UboLive);
        list.add("weather_snowBelow", w.snowBelow);
        list.add("weather_rainAbove", [&w] { return glm::max(w.rainAbove, w.snowBelow + 0.1f); }, w.rainAbove, w.snowBelow);
    }
    {
        // ---- Smoke ("Smoke"; smoke_shadow.inc.glsl): the sun optical-depth volume's lookup per cascade (buildUboSmoke) -
        // planes over a point relative to the centre view's camera, xyz . p + w = the box's u, v and w (0..1) - and whether
        // the volume is built this frame. All live.
        list.addArray("smoke_shadowU", SmokePipeline::SHADOW_CASCADES, [this](uint32 i) { return m_smokeShadowU[i]; }, UboLive);
        list.addArray("smoke_shadowV", SmokePipeline::SHADOW_CASCADES, [this](uint32 i) { return m_smokeShadowV[i]; }, UboLive);
        list.addArray("smoke_shadowW", SmokePipeline::SHADOW_CASCADES, [this](uint32 i) { return m_smokeShadowW[i]; }, UboLive);
        list.add("smoke_shadowActive", [this] { return m_smokeShadowActive; }, UboLive);
        // THE MARCH's tweaks (smoke_march.cs.glsl, cloud_temporal.cs.glsl SMOKE_TEMPORAL), all lockable: locked, they are
        // constants in the shaders (a gain of 0 or a switch that is off compiles its path out).
        const SmokeParams& s = Globals::settings.smoke;
        list.add("smoke_albedo", [&s] { return s.albedo * s.albedoIntensity; }, s.albedo, s.albedoIntensity);
        list.add("smoke_stepCells", [&s] { return glm::max(s.stepCells, 0.25f); }, s.stepCells);
        list.add("smoke_stepGrowth", [&s] { return glm::max(s.stepGrowth, 0.0f); }, s.stepGrowth); // a share of the distance
        list.add("smoke_maxSteps", [&s] { return oc::max(s.maxSteps, 1); }, s.maxSteps);
        list.add("smoke_anisotropy", [&s] { return glm::clamp(s.anisotropy, -0.9f, 0.9f); }, s.anisotropy);
        list.add("smoke_localLights", [&s] { return glm::max(s.localLights, 0.0f); }, s.localLights); // a gain; 0 = none
        list.add("smoke_localLightShadows", s.localLightShadows);
        list.add("smoke_giAmbient", s.giAmbient); // the ambient light from the GI probes (off: the sky SH alone)
        list.add("smoke_ambientOcclusion", [&s] { return glm::clamp(s.ambientOcclusion, 0.0f, 1.0f); }, s.ambientOcclusion); // the smoke's own, on the ambient light
        list.add("smoke_temporalBlend", [&s] { return glm::clamp(s.temporalBlend, 0.0f, 0.98f); }, s.temporalBlend);
        list.add("smoke_spatialFilter", [&s] { return glm::clamp(s.spatialFilter, 0.0f, 1.0f); }, s.spatialFilter);
        // ---- Ground fog ("Smoke/Ground fog"; ground_fog.inc.glsl): the thickness map's lookup per cascade (buildUboSmoke:
        // uv of a point relative to the centre view's camera = p.xz x .x + .yz; .w = the texel, m) and whether the map
        // lives (live), the layer's look and its march (lockable).
        list.addArray("groundFog_uv", SmokePipeline::GROUND_FOG_CASCADES, [this](uint32 i) { return m_groundFogUv[i]; }, UboLive);
        list.add("groundFog_active", [this] { return m_groundFogActive; }, UboLive);
        // The fog is part of the smoke clipmap's density (the simulation holds it there): the readers then draw the fog
        // itself only where the clipmap does not hold it (smokeClipmapCover). Not with the simulation off or without a
        // clipmap: nothing would put the fog into it.
        list.add("groundFog_inClipmap", [this, &s] { return m_groundFogActive && s.simulate && m_smokePipeline.getCascadeCount() > 0; }, UboLive);
        // "Casts sun shadow" (the fog in the sun optical-depth volume) and "Terrain shadow" (on the fog): lockable
        // switches - locked off, their code is not in the shaders.
        list.add("groundFog_castShadow", s.groundFogShadow);
        list.add("groundFog_terrainShadow", s.groundFogTerrainShadow);
        list.add("groundFog_albedo", [&s] { return s.groundFogAlbedo * s.groundFogAlbedoIntensity; }, s.groundFogAlbedo, s.groundFogAlbedoIntensity);
        list.add("groundFog_extinction", [&s] { return glm::max(s.groundFogExtinction, 0.0f); }, s.groundFogExtinction);
        // The fog's extinction as the smoke clipmap holds it (smoke_ground.cs.glsl): its own value, so the simulated fog
        // near the camera and the marched fog past it are tuned apart.
        list.add("groundFog_clipmapExtinction", [&s] { return glm::max(s.groundFogClipmapExtinction, 0.0f); }, s.groundFogClipmapExtinction);
        list.add("groundFog_topSoftness", [&s] { return glm::clamp(s.groundFogTopSoftness, 0.02f, 1.0f); }, s.groundFogTopSoftness);
        list.add("groundFog_maxThickness", [&s] { return glm::max(s.groundFogMaxThickness, 1.0f); }, s.groundFogMaxThickness); // the readers' early out
        list.add("groundFog_maxDistance", [&s] { return glm::max(s.groundFogMaxDistance, 1.0f); }, s.groundFogMaxDistance);
        list.add("groundFog_step", [&s] { return glm::max(s.groundFogStep, 0.1f); }, s.groundFogStep);
        list.add("groundFog_stepGrowth", [&s] { return glm::max(s.groundFogStepGrowth, 0.0f); }, s.groundFogStepGrowth);
        list.add("groundFog_maxSteps", [&s] { return oc::max(s.groundFogMaxSteps, 1); }, s.groundFogMaxSteps);
    }
    {
        // ---- Snow ("Weather/Snow"; snow.inc.glsl): the snowpack table this slot reads (advanceWeather -> uploadSnowTable),
        // whether it holds any snow (live), the switch (lockable: locked off, the snow code compiles out) and the depth
        // from which the ground is fully white.
        const WeatherSettings& w = Globals::settings.weather;
        list.add("snow_table", [this]
        {
            const uint64 address = m_snowTables[m_swapChain.getCurrentFrameIndex()].getDeviceAddress();
            return glm::uvec4((uint32)address, (uint32)(address >> 32), 0u, 0u);
        }, UboLive);
        list.add("snow_active", [this] { return snowActive(); }, UboLive);
        list.add("snow_enabled", [&w] { return w.snowEnabled; }, w.snowEnabled);
        list.add("snow_invCoverDepth", [&w] { return 1.0f / glm::max(w.fullCoverDepth, 0.001f); }, w.fullCoverDepth);
        // THE SITE MAP (m_snowSiteTick): live this frame, its two bindless slots, and its window's lattice origin - after this
        // frame's trace (the scene's readers) and before it (the pre-scene readers: the culls, the wetness).
        list.add("snow_sitePresent", [this] { return m_snowSiteTick.active; }, UboLive);
        list.add("snow_siteTopTex", [this] { return (uint32)m_snowSitePipeline.topTexture(); }, UboLive);
        list.add("snow_sitePassTex", [this] { return (uint32)m_snowSitePipeline.passTexture(); }, UboLive);
        list.add("snow_siteOrigin", [this] { return glm::vec2(m_snowSiteTick.origin); }, UboLive);
        list.add("snow_siteReadOrigin", [this] { return glm::vec2(m_snowSiteTick.readOrigin); }, UboLive);
        // THE OBJECT LAYER (snowApply): its switch (locked off, it compiles out) and the leaves' share.
        list.add("snow_objects", [&w] { return w.objectSnow; }, w.objectSnow);
        // THE DEPTH (snowGroundLift): its switch (locked off, the terrain VS's lift compiles out) and the depth that buries
        // the grass and the clutter.
        list.add("snow_depth", [&w] { return w.snowDepth; }, w.snowDepth);
        list.add("snow_invBuryDepth", [&w] { return 1.0f / glm::max(w.buryDepth, 0.01f); }, w.buryDepth);
        // The crowns' shelter (snowSiteCatch): the blend toward the canopy map's cover, and what full cover stops.
        list.add("snow_canopyBlend", [&w] { return glm::clamp(w.canopyBlend, 0.0f, 1.0f); }, w.canopyBlend);
        list.add("snow_canopyShelter", [&w] { return glm::clamp(w.foliageBlock, 0.0f, 1.0f); }, w.foliageBlock);
        // Near the water (snowGroundDry): the shore band, its edge's wander, the river banks' share.
        list.add("snow_shoreFade", [&w] { return glm::max(w.shoreFade, 0.0f); }, w.shoreFade);
        list.add("snow_shoreVariation", [&w] { return glm::clamp(w.shoreVariation, 0.0f, 0.9f); }, w.shoreVariation);
        list.add("snow_riverBankFade", [&w] { return glm::clamp(w.riverBankFade, 0.0f, 1.0f); }, w.riverBankFade);
        list.add("snow_leafSnow", [&w] { return glm::clamp(w.leafSnow, 0.0f, 1.0f); }, w.leafSnow);
        // The grass's share of the ground's white (grass.fs.glsl: the blades, from the cull's corner values; the terrain
        // FS: the far tier).
        list.add("snow_grassSnow", [&w] { return glm::clamp(w.grassSnow, 0.0f, 1.0f); }, w.grassSnow);
        // The ground clutter's (clutter_cull.cs.glsl folds it into each object's snow, ClutterInstanceGpu::data.z).
        list.add("snow_clutterSnow", [&w] { return glm::clamp(w.clutterSnow, 0.0f, 1.0f); }, w.clutterSnow);
        // How far into a voxel crown (its baked interior, 0 surface .. 1 core) the leaves hold snow.
        list.add("snow_voxelCrownDepth", [&w] { return glm::clamp(w.voxelCrownSnowDepth, 0.0f, 1.0f); }, w.voxelCrownSnowDepth);
        // THE TRACKS (m_snowDeformTick; snowDeformAt): live this frame, the two maps' bindless slots and their windows' lattice
        // origins (after this frame's step: the stamps run before every reader), the refill clock (the snowfall in mm, mod
        // 65536: the stamps' lo16) and the range in which the tessellation refines over them.
        list.add("snow_deformPresent", [this] { return m_snowDeformTick.active; }, UboLive);
        list.add("snow_deformFineTex", [this] { return (uint32)m_snowDeformPipeline.fineTexture(); }, UboLive);
        list.add("snow_deformCoarseTex", [this] { return (uint32)m_snowDeformPipeline.coarseTexture(); }, UboLive);
        list.add("snow_deformFineOrigin", [this] { return glm::vec2(m_snowDeformTick.fineOrigin); }, UboLive);
        list.add("snow_deformCoarseOrigin", [this] { return glm::vec2(m_snowDeformTick.coarseOrigin); }, UboLive);
        list.add("snow_fallNow", [this] { return (float)std::fmod(m_snowfallTotal * 1000.0, 65536.0); }, UboLive);
        list.add("snow_trackDetailRange", [&w] { return w.tracks ? glm::max(w.trackDetailRange, 0.0f) : 0.0f; }, w.trackDetailRange, w.tracks);
        // A deep track's wall slope (rise per metre; snow_deform.cs.glsl): no vertical step for the vertex grid to alias.
        list.add("snow_trackWallSlope", [&w] { return glm::clamp(w.trackWallSlope, 0.5f, 10.0f); }, w.trackWallSlope);
        // THE ROCK SHELL (snowRockShell): its switch (locked off, it compiles out), its range, and the cull's pad (the deepest
        // pack while it can swell: live).
        list.add("snow_rockShell", [&w] { return w.rockShell; }, w.rockShell);
        list.add("snow_rockShellRange", [&w] { return glm::max(w.rockShellRange, 1.0f); }, w.rockShellRange);
        list.add("snow_rockShellPad", [this, &w] { return w.rockShell && w.snowDepth && snowActive() ? m_snowPack.deepest() : 0.0f; }, UboLive);
        // THE CAPS (SnowCapPipeline): the prepare's words and this slot's draw records (by device address, live), and the
        // shape (lockable).
        list.add("snow_capWords", [this]
        {
            const uint64 address = m_snowCapPipeline.wordsAddress();
            return glm::uvec4((uint32)address, (uint32)(address >> 32), 0u, 0u);
        }, UboLive);
        list.add("snow_capDraws", [this]
        {
            const uint64 address = m_snowCapPipeline.drawsAddress(m_swapChain.getCurrentFrameIndex());
            return glm::uvec4((uint32)address, (uint32)(address >> 32), 0u, 0u);
        }, UboLive);
        list.add("snow_capLods", [this]
        {
            const uint64 address = m_snowCapPipeline.lodsAddress(m_swapChain.getCurrentFrameIndex());
            return glm::uvec4((uint32)address, (uint32)(address >> 32), 0u, 0u);
        }, UboLive);
        list.add("snow_capRange", [&w] { return glm::clamp(w.capRange, 10.0f, 105.0f); }, w.capRange);
        list.add("snow_capDetail", [&w] { return glm::max(w.capDetail, 20.0f); }, w.capDetail);
        list.add("snow_capFromDepth", [&w] { return glm::max(w.capFromDepth, 0.001f); }, w.capFromDepth);
        list.add("snow_capRounding", [&w] { return glm::clamp(w.capRounding, 0.05f, 1.75f); }, w.capRounding);
        list.add("snow_capSink", [&w] { return glm::max(w.capSink, 0.0f); }, w.capSink);
        list.add("snow_capMaxStep", [&w] { return glm::max(w.capMaxStep, 0.05f); }, w.capMaxStep);
        // THE LOOK (snow_brdf.inc.glsl, snowLitSetup): this slot's state table (after the depths, live), the fresh snow's
        // grain and albedo (the splat's placeholder, the climate's permanent snow), the facets' roughness, the sun BRDF's
        // diffusion and forward scattering, the glints (the facet cone and its slope bin, the sun's cone, the gain and the
        // cap) and the tracks' shading. All lockable: locked off, the switch compiles its code out.
        const SkyParams& sky = Globals::settings.sky;
        list.add("snow_stateTable", [this]
        {
            const uint64 address = m_snowTables[m_swapChain.getCurrentFrameIndex()].getDeviceAddress() + RendererVKLayout::SNOW_STATE_OFFSET;
            return glm::uvec4((uint32)address, (uint32)(address >> 32), 0u, 0u);
        }, UboLive);
        list.add("snow_freshGrainM", [&w] { return glm::max(w.freshGrain, 0.03f) * 1e-3f; }, w.freshGrain);
        list.add("snow_freshAlbedo", [&w] { return SnowPack::surfaceAlbedo(glm::max(w.freshGrain, 0.03f), 0.0f, 0.0f, glm::vec3(0.0f)); }, w.freshGrain);
        // The grime's absorption at full grime ("Grime strength" / "Grime brownness": snowAlbedo).
        list.add("snow_grimeAbs", [&w] { return SnowPack::grimeAbsorption(w.grimeStrength, w.grimeBrownness); }, w.grimeStrength, w.grimeBrownness);
        // The fresh pack's transport coefficient (1/m, the wall glow): 3 phi sqrt(B (1 - g) gamma / d) - packing 0.15,
        // absorption enhancement 1.6, asymmetry 0.89.
        list.add("snow_sigmaTr", [&w]
        {
            const float d = glm::max(w.freshGrain, 0.03f) * 1e-3f;
            return 0.45f * glm::sqrt(1.6f * 0.11f * glm::vec3(0.31f, 0.046f, 0.016f) / d);
        }, w.freshGrain);
        list.add("snow_grainRough", [&w] { return glm::clamp(w.grainRough, 0.02f, 1.0f); }, w.grainRough);
        list.add("snow_wetRough", [&w] { return glm::clamp(w.wetRough, 0.02f, 1.0f); }, w.wetRough);
        // The diffusion's pull of the incidence cosine toward the smooth base's (snowSunDiffuseK): 0.114 at "Soft terminator" 1.
        list.add("snow_diffusion", [&w] { return glm::clamp(glm::max(w.softTerminator, 0.0f) * 0.114f, 0.0f, 1.0f); }, w.softTerminator);
        list.add("snow_forward", [&w] { return glm::max(w.forwardScatter, 0.0f); }, w.forwardScatter);
        list.add("snow_glintOn", [&w] { return w.sparkle; }, w.sparkle);
        list.add("snow_glintShare", [&w] { return glm::clamp(w.sparkleDensity, 0.0f, 1.0f); }, w.sparkleDensity);
        list.add("snow_glintConeFacet", [&w]
        {
            const float t = std::tan(glm::radians(glm::clamp(w.sparkleSpread, 0.05f, 5.0f)));
            return glm::pi<float>() * t * t;
        }, w.sparkleSpread);
        list.add("snow_glintInvBin", [&w] { return 1.0f / std::tan(glm::radians(glm::clamp(w.sparkleSpread, 0.05f, 5.0f))); }, w.sparkleSpread);
        list.add("snow_glintConeSun", [&sky] { return glm::pi<float>() * (1.0f - glm::clamp(sky.sunAngularCos, 0.5f, 1.0f)) * 0.5f; }, sky.sunAngularCos); // the sun's solid angle / 4
        list.add("snow_glintGain", [&w] { return glm::max(w.sparkleStrength, 1.0f); }, w.sparkleStrength);
        list.add("snow_glintCap", [&w] { return glm::clamp(w.sparkleMax, 1.0f, 2000.0f) / glm::pi<float>(); }, w.sparkleMax); // the reflected BRDF x NoL: x white
        list.add("snow_cavityBounces", [&w] { return glm::max(w.cavityBounces, 0.0f) * 10.0f; }, w.cavityBounces); // per m of depth
        list.add("snow_trackShadow", [&w] { return w.trackShadow; }, w.trackShadow);
        list.add("snow_wallGlow", [&w] { return glm::max(w.wallGlow, 0.0f); }, w.wallGlow);
        list.add("snow_wetReflect", [&w] { return glm::clamp(w.wetSnowReflect, 0.0f, 1.0f); }, w.wetSnowReflect);
        // The track shadow's march toward the sun (snowTrackSunShadow): xy = the sun's xz direction, z = its rise per metre
        // along it, w = the path length per metre of height.
        list.add("snow_sunStep", [&sky]
        {
            const glm::vec3 L = skySunDirection(sky);
            const float h = glm::length(glm::vec2(L.x, L.z));
            const glm::vec2 dir = h > 1e-4f ? glm::vec2(L.x, L.z) / h : glm::vec2(1.0f, 0.0f);
            return glm::vec4(dir, glm::min(L.y / glm::max(h, 1e-3f), 50.0f), 1.0f / glm::max(L.y, 0.1f));
        }, UboLive);
    }
    {
        // ---- Post ("TAA" + "Post": TAA, the motion blur, DLSS's ocean mask, the exposure, the tonemapper, the bloom mix.
        // The enables that gate or size a pass are read where it records)
        const TAAParams& taa = Globals::settings.taa;
        const MotionBlurParams& mb = Globals::settings.motionBlur;
        const PostParams& p = Globals::settings.post;
        const BloomParams& b = Globals::settings.bloom;
        // Floored at the tweak min (0.05). 0 with TAA off, where the pass is bypassed (taaActive) and never reads it.
        const auto taaFeedback = [&taa] { return glm::max(taa.taaFeedback, 0.05f); };
        list.add("post_taaFeedback", [&taa, taaFeedback] { return taa.taaEnabled ? taaFeedback() : 0.0f; }, taa.taaEnabled, taa.taaFeedback);
        list.add("post_taaOceanFeedback", [&taa, taaFeedback] { return taa.taaEnabled ? glm::min(taaFeedback(), taa.taaOceanFeedback) : 0.0f; }, // never above the feedback
            taa.taaEnabled, taa.taaFeedback, taa.taaOceanFeedback);
        list.add("post_mbShutter", mb.shutter);
        list.add("post_mbMaxRadius", [&] { return MotionBlurPipeline::clampMaxRadius(mb.maxRadius); }, mb.maxRadius);
        list.add("post_mbCameraScale", mb.cameraScale);
        // LIVE: motionBlurEnabled() also reads the render scale (upscaling(): the DLSS mode AND the swapchain size).
        list.add("post_mbSamples", [this] { return motionBlurEnabled() ? (float)oc::max(m_motionBlurParams.samples, 1) : 0.0f; }, UboLive);
        list.add("post_dlssOceanBias", m_dlssParams.oceanBias);
        list.add("post_exposure", [&] { return exp2f(p.exposureEV); }, p.exposureEV);
        list.add("post_tonemapper", p.tonemapper);
        list.add("post_agxPunchContrast", [&] { return glm::clamp(p.agxPunchContrast, 0.5f, 3.0f); }, p.agxPunchContrast);
        list.add("post_agxPunchSaturation", [&] { return glm::max(p.agxPunchSaturation, 0.0f); }, p.agxPunchSaturation);
        list.add("post_autoExposure", p.autoExposure);
        list.add("post_bloomKeep", [this] { return m_bloomParams.threshold > 0.0f ? 1.0f : 1.0f - bloomMixIntensity(); },
            b.threshold, b.enabled, b.intensity);
        // LIVE: the bloom pipeline's level count (the viewport size) also clamps the levels.
        list.add("post_bloomScale", [this] { return bloomMixIntensity() * m_bloomPipeline.getNormalize((uint32)m_bloomParams.levels, m_bloomParams.radius); }, UboLive);
    }
    {
        // ---- Known only in present(): the claims made after the begin-frame build (UboPresent: evaluatePresent, uploaded
        // alone - these stay together)
        const FoliageParams& f = Globals::settings.foliage;
        list.add("present_treeRangeBase", [this] { return m_treeCullBase; }, UboPresent);     // the BAKED TREE RECORDS (tree_cull.inc): this frame's first instance
        list.add("present_treeRangeLength", [this] { return m_treeCullCount; }, UboPresent);  // its length (0 = no trees)
        list.add("present_treeThreads", [this] { return treeCullThreads(); }, UboPresent);    // the culls' thread count (their dispatch)
        list.add("present_treeCount", [this] { return m_treeCullPieces; }, UboPresent);       // the listed pieces
        // The grass / clutter ground table's row stride (setGrassGround, from the terrain update after the build).
        list.add("present_groundStride", [this] { return m_grassGroundStride; }, UboPresent);
        // This slot's terrain ray table's device address (xy; terrain_ray.inc.glsl).
        list.add("present_terrainRay", [this]
        {
            const uint64 address = m_terrainRayFrames[m_swapChain.getCurrentFrameIndex()].getDeviceAddress();
            return glm::uvec4((uint32)address, (uint32)(address >> 32), 0u, 0u);
        }, UboPresent);
        list.add("present_treeFarScale", [this] { return m_treeCullDistanceScale; }, UboPresent);
        list.add("present_treeForceFar", [this] { return m_treeCullForceFar; }, UboPresent);
        list.add("present_treeVolumeStart", [this] { return treeCullVolumeStart(); }, UboPresent); // the far-tree volume's start (m; 0 = no volume)
        // m: the shadow cull drops a tree from the cascades whose split + this it lies beyond (instanced_indirect_shadow.cs.glsl).
        list.add("present_treeShadowMargin", [&f] { return oc::max(f.shadowCascadeMargin, 0.0f); }, UboPresent);
        list.add("present_giTlasNumInstances", [this] { return giTlasLiveCount(); }, UboPresent); // the TLAS-instance writer's live count
        // THE BEAM LIGHTS' AIR COLUMNS (vol_apply.fs.glsl beamColumns): the frame's first MAX_BEAM_COLUMNS beams, added
        // after the begin-frame build. Foot (xyz) + core radius; unit axis (xyz) + length; colour (rgb) + light range.
        // An unused slot is all 0 and the count stops the loop before it.
        list.add("present_beamCount", [this] { return oc::min(m_beamLightCount, MAX_BEAM_COLUMNS); }, UboPresent);
        list.addArray("present_beamFoot", MAX_BEAM_COLUMNS, [this](uint32 i)
            {
                const RendererVKLayout::LightInfo& b = m_beamLights[i];
                return i < m_beamLightCount ? glm::vec4(b.pos - b.direction * 0.5f, b.width) : glm::vec4(0.0f);
            }, UboPresent);
        list.addArray("present_beamAxis", MAX_BEAM_COLUMNS, [this](uint32 i)
            {
                const RendererVKLayout::LightInfo& b = m_beamLights[i];
                const float length = glm::length(b.direction); // >= 1e-4 (addLightInfo)
                return i < m_beamLightCount ? glm::vec4(b.direction / length, length) : glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
            }, UboPresent);
        list.addArray("present_beamColor", MAX_BEAM_COLUMNS, [this](uint32 i)
            {
                const RendererVKLayout::LightInfo& b = m_beamLights[i];
                return i < m_beamLightCount ? glm::vec4(b.color, -b.radius) : glm::vec4(0.0f);
            }, UboPresent);
        // x = the tip fade: the glow fades out over this length (m) toward the beam's far end (0 = a hard end).
        list.addArray("present_beamFade", MAX_BEAM_COLUMNS, [this](uint32 i)
            {
                return i < m_beamLightCount ? glm::vec4(m_beamLights[i].rotation, 0.0f, 0.0f, 0.0f) : glm::vec4(0.0f);
            }, UboPresent);
    }
}

OC_FWD_ATTACH_END
