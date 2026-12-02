#version 460
#extension GL_EXT_nonuniform_qualifier : enable // u_volumes

// The smoke march: one invocation per HALF-RES pixel, every frame. Marches the view ray through THE SMOKE CLIPMAP
// (smoke_clipmap.inc.glsl: nested cascades around the camera; the ray's stretch in each cascade outside the finer one,
// front to back) up to the farthest scene surface of the pixel's 2x2 block. The output is the cloud march's (cloud_march.cs.glsl), so
// cloud_temporal.cs.glsl (SMOKE_TEMPORAL) accumulates it and cloud_upsample.inc.glsl upsamples it:
//   out color = (in-scatter, transmittance)
//   out depth = log2 distances: x = the first smoke, y = the transmittance-weighted smoke distance, z = the march limit
//               (the scene surface, capped as the clouds' limit: the upsample compares it with that cap); w = steps
// THE GROUND FOG (ground_fog.inc.glsl) fills the ray outside the clipmap and is one more medium inside it.
// THE STEP is "Step (cells)" x a cell of the cascade's mip that matches the pixel's footprint or "Step growth" x the
// distance; the density is read at that mip.
// THE LIGHT: the sun (x the cloud shadow, x the smoke between the sample and the sun) with a second, wider scattering
// octave, plus the ambient light (smokeAmbient, less of it through the smoke: smokeAmbientVisibility), plus THE LOCAL
// LIGHTS of the light grid's cell at the sample (each through the smoke between the sample and the light: the 4 taps;
// no scene shadow ray). The smoke toward the sun is the LARGER of two optical depths: 4 taps of growing length (the fine
// detail next to the sample), and the sun optical-depth volume (smoke_shadow.inc.glsl: the whole way, at its texel size).

layout (local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

#include "shared.inc.glsl"
#define CLOUD_SHADOW_BINDING 6
#include "cloud_shadow.inc.glsl"
#define SMOKE_SHADOW_BINDING 7
#include "smoke_shadow.inc.glsl"
#include "vol_fog.inc.glsl" // volPhaseHG
#define TERRAIN_HEIGHT_BINDING 11
#include "terrain_height.inc.glsl"
#define GROUND_FOG_BINDING 12
#include "ground_fog.inc.glsl"

layout (binding = 1) uniform sampler2D u_depth;
layout (binding = 2, rgba16f) uniform writeonly image2D u_outColor;
layout (binding = 3, rgba16f) uniform writeonly image2D u_outDepth;

#define SMOKE_TABLE_BINDING 4
#define SMOKE_VOLUMES_BINDING 5
#include "smoke_clipmap.inc.glsl"

// THE LOCAL LIGHTS: the forward pass's lights and light grid (light_grid.inc.glsl).
struct LightInfo
{
    vec3 pos;
    float range;
    vec3 color;
    float width;
    vec3 direction;
    float rotation;
};
layout (binding = 8, std430) readonly buffer InLightInfos { LightInfo in_lightInfos[]; };
layout (binding = 9, std430) readonly buffer InLightGrid  { uint in_gridData[]; };
layout (binding = 10, std430) readonly buffer InGridTable
{
    uint in_numGrids;
    uint in_gridDataCounter;
    uint in_tableSize;
    uint in_gridTable[];
};
#define GRID_DATA_NAME  in_gridData
#define GRID_TABLE_NAME in_gridTable
#define TABLE_SIZE_NAME in_tableSize
#include "light_grid.inc.glsl"

// THE GI: the probe clipmap (or its baked irradiance volume) and the sky SH - the ambient light (smokeAmbient).
layout (binding = 13, std430) readonly buffer GiGridData { vec4 gi_gridData[]; };
#define GI_GRID_DATA_NAME gi_gridData
#ifdef GI_VOLUME
layout (binding = 14) uniform sampler3D u_giVolume[GI_VOLUME_MAX_IMAGES];
#define GI_VOLUME_TEXTURES_NAME u_giVolume
#endif
#include "gi_probe.inc.glsl"

layout (push_constant) uniform SmokeMarchPC
{
    uint u_viewIndex;
    uint u_width;
    uint u_height;
};
// THE MARCH'S TWEAKS ride the frame UBO, so a lock bakes them into this shader (a locked-off light path compiles out).
#define u_maxSteps uint(u_smoke_maxSteps)
#define u_albedo u_smoke_albedo
#define u_stepCells u_smoke_stepCells
#define u_anisotropy u_smoke_anisotropy
#define u_localLights u_smoke_localLights             // a gain on the local lights; 0 = none (no grid lookup)
#define u_localLightShadows u_smoke_localLightShadows // > 0.5: the smoke between the sample and a local light

const float BRICK_MIP = SMOKE_BRICK_MIP;
const float MIN_TRANSMITTANCE = 0.02;

void writeEmpty(ivec2 px, float logLimit)
{
    imageStore(u_outColor, px, vec4(0.0, 0.0, 0.0, 1.0));
    imageStore(u_outDepth, px, vec4(logLimit, logLimit, logLimit, 0.0));
}

// The extinction at q for a sample of cascade v, as the mean over 2^lod of v's cells: cascade v's own mip while q lies in
// its box (no search for the cascade and no log2 per tap; a finer cascade at q holds the same smoke), else the next
// coarser cascade's (a tap is at most 22 of v's cells away: it does not leave that one, but for a box on its face).
float smokeTapSigma(uint v, vec3 q, float lod)
{
    vec3 uvw = smokeBoxUvw(v, q);
    if (!smokeInBox(uvw))
    {
        if (++v == u_volumeCount)
            return 0.0;
        uvw = smokeBoxUvw(v, q);
        if (!smokeInBox(uvw))
            return 0.0;
        lod = max(lod - 1.0, 0.0);
    }
    return smokeDensity(v, q, uvw, lod) * u_volumeInfos[v].extinction;
}

// The optical depth from p (a sample of cascade v) along L (toward a light, at most `reach` m away): 4 segments of 2,
// 4, 8 and 16 of v's cells, each read at its middle as the mean over its length (the last one: over a brick).
float smokeLocalOpticalDepth(uint v, vec3 p, vec3 L, float reach)
{
    const float cell = u_volumeInfos[v].cellSize;
    float od = 0.0;
    float start = 0.0;
    for (int i = 0; i < 4 && start < reach; ++i)
    {
        const float len = min(cell * float(2 << i), reach - start);
        od += smokeTapSigma(v, p + L * (start + 0.5 * len), min(float(i + 1), BRICK_MIP)) * len;
        start += len;
    }
    return od;
}

// The light of two scattering octaves through an optical depth: the second takes half the light through half the
// optical depth, with half the anisotropy. phases = the two octaves' phase values.
vec2 smokePhases(float mu)
{
    return vec2(volPhaseHG(mu, u_anisotropy), volPhaseHG(mu, u_anisotropy * 0.5) * 0.5);
}
float smokeScatter(float od, vec2 phases)
{
    const float e = exp(-0.5 * od);
    return e * (e * phases.x + phases.y);
}

// Radiance scattered toward the camera from one grid light at a sample of volume v: vol_scatter.cs.glsl's
// volLightScatter (the type encoding, gi_direct.inc.glsl's giSquareFalloff), with the smoke's own shadow in place of
// the scene's shadow ray.
vec3 smokeLightScatter(LightInfo light, uint v, vec3 pos, vec3 viewDir)
{
    const vec3 toLight = light.pos - pos;
    const float dist = length(toLight);
    const vec3 L = toLight / max(dist, 1e-4);

    float shape = 1.0;
    if (light.width < 0.0) // spot: rotation = cone half-angle, |direction| = edge softness
    {
        const float softness = length(light.direction);
        const float cosOuter = cos(light.rotation);
        shape = smoothstep(cosOuter, mix(cosOuter, 1.0, softness), dot(-L, light.direction / softness));
    }
    else if (light.width > 0.0 && light.range >= 0.0) // rect area: one-sided along its facing normal
    {
        const vec3 up     = normalize(light.direction);
        const vec3 ref    = abs(up.y) < 0.999 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
        const vec3 right0 = normalize(cross(up, ref));
        const vec3 right  = right0 * cos(light.rotation) + cross(up, right0) * sin(light.rotation);
        shape = max(dot(cross(up, right), -L), 0.0);
    }

    const float dr = dist / abs(light.range);
    const float window = clamp(1.0 - dr * dr * dr * dr, 0.0, 1.0);
    const vec3 rad = light.color * (window * window * shape / (dist * dist + 1.0));
    if (dot(rad, rad) < 1e-8)
        return vec3(0.0);
    const float od = u_localLightShadows > 0.5 ? smokeLocalOpticalDepth(v, pos, L, dist) : 0.0;
    return rad * smokeScatter(od, smokePhases(dot(viewDir, L)));
}

// Every local light of the light grid's cell at pos.
vec3 smokeLocalLights(uint v, vec3 pos, vec3 viewDir)
{
    vec3 sum = vec3(0.0);
    const ivec3 gridPos = getGridPos(pos);
    uint tableIdx = getTableIdx(gridPos);
    while (true)
    {
        const uint gridIdx = getGridIdx(tableIdx);
        if (gridIdx == EMPTY_ENTRY)
            break;
        const ivec3 gridMin = getGridMin(gridIdx);
        if (gridMin == gridPos)
        {
            const uint numLargeLights = getLargeLightCount(gridIdx);
            const uint cellOffset     = calcCellOffset(gridIdx, gridMin, pos);
            const uint numLights      = numLargeLights + getNumLightsForCell(cellOffset);
            for (uint i = 0u; i < numLights; ++i)
            {
                const uint lightId = i < numLargeLights ? getLargeLightId(gridIdx, i) : getLightId(cellOffset, i - numLargeLights);
                sum += smokeLightScatter(in_lightInfos[lightId], v, pos, viewDir);
            }
            break;
        }
        tableIdx = getNextTableIdx(tableIdx);
    }
    return sum;
}

// THE AMBIENT LIGHT a medium scatters at p toward the camera, as the froxel fog's (vol_scatter.cs.glsl): u_ambientColor
// (an isotropic radiance) + the GI irradiance toward the camera / PI - the probe field's sky and bounce light with its
// occlusion (dark under a roof, coloured by the ground), the sky SH outside the field. "GI ambient" off: the sky SH
// alone (no occlusion, one read).
vec3 smokeAmbient(vec3 p, vec3 dir)
{
    vec3 ambient = u_ambientColor;
    if (u_rt_giStrength > 0.0)
        ambient += (u_smoke_giAmbient > 0.5 ? giIrradiance(p, -dir) : giEvalSkySHCloud(-dir, cloudSunTransmittanceBilinear(p))) * (u_rt_giStrength / PI);
    return ambient;
}

// How much of the ambient light reaches a point through an optical depth of smoke: two scattering octaves (the second
// takes half the light through a quarter of the optical depth, so deep smoke goes dim, not black).
float smokeAmbientThrough(float od)
{
    const float e = exp(-0.25 * od);
    const float e2 = e * e;
    return (e2 * e2 + 0.5 * e) * (1.0 / 1.5);
}

// THE SMOKE'S OWN OCCLUSION of the ambient light at a sample of volume v ("Ambient occlusion": 0 = none): most of that
// light comes from above, so 0.7 of it goes through the smoke straight up (the 4 segments inside the volume), and the
// rest through the smoke AROUND the sample - the brick mip's mean density (brickDensity) over half a brick.
float smokeAmbientVisibility(uint v, vec3 p, float brickDensity)
{
    const float cell = u_volumeInfos[v].cellSize;
    // Straight up: 2 segments of 6 and 24 cells (the light is wide, so the mean over 4 cells and over a brick will do).
    const float odUp = (smokeTapSigma(v, p + vec3(0.0, 3.0 * cell, 0.0), 2.0) * 6.0 + smokeTapSigma(v, p + vec3(0.0, 18.0 * cell, 0.0), BRICK_MIP) * 24.0) * cell;
    const float odAround = brickDensity * u_volumeInfos[v].extinction * cell * 4.0;
    return mix(1.0, 0.7 * smokeAmbientThrough(odUp) + 0.3 * smokeAmbientThrough(odAround), u_smoke_ambientOcclusion);
}

// ---- The ray's state, front to back ----
vec3 g_scatter = vec3(0.0);
float g_T = 1.0;
float g_front = -1.0;   // the first medium's distance
float g_weighted = 0.0; // the distance x the absorbed share, and that share's sum
float g_weightSum = 0.0;

// One step of length len at distance t through a medium of extinction sigma that scatters `radiance` (light x albedo):
// the step's in-scatter with its own extinction (energy conserving for any step length).
void marchAdd(vec3 radiance, float sigma, float len, float t)
{
    const float stepT = exp(-sigma * len);
    const float absorbed = g_T * (1.0 - stepT);
    g_scatter += radiance * absorbed;
    g_weighted += t * absorbed;
    g_weightSum += absorbed;
    g_T *= stepT;
    if (g_front < 0.0)
        g_front = t;
}

// What the march holds over its loops is kept small: these are computed again where they are used.
// The lattice jitter of the temporal pass's 3 x 3 mean (cloud_raymarch.inc.glsl cloudJitter).
float marchJitter()
{
    const ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    return fract(float(px.x + 3 * px.y) * (1.0 / 9.0) + float(u_frameIndex & 1023u) * 0.61803398875);
}

vec3 marchSunLight()
{
    return u_sunTransmittance * u_sunColor.rgb * u_sunVisible;
}

// Cascade c's stretch of the ray (x = entry, y = exit), ended by the scene at `limit`; y <= x = the ray misses it.
vec2 smokeRaySpan(int c, vec3 dir, float limit)
{
    const vec3 invDir = 1.0 / (dir + vec3(equal(dir, vec3(0.0))) * 1e-20);
    const vec3 a = (u_volumeInfos[c].boxMin - u_viewPos) * invDir;
    const vec3 b = a + invDir / u_volumeInfos[c].invSize;
    const vec3 tMin = min(a, b), tMax = max(a, b);
    return vec2(max(max(max(tMin.x, tMin.y), tMin.z), 0.0), min(min(min(tMax.x, tMax.y), tMax.z), limit));
}

// ---- The ground fog (ground_fog.inc.glsl) ----

// What the fog scatters at p (light x albedo), `below` m under the layer's top: the sun through the fog above p (a flat
// layer toward the sun, or the sun optical-depth volume where that holds more), the clouds and the terrain's long-range
// shadow; the ambient colour, less of it deep in the layer.
vec3 groundFogRadiance(vec3 p, vec3 dir, float below)
{
    const vec3 L = u_sunDirection;
    const float depth = u_groundFog_extinction * below;
    vec3 light = smokeAmbient(p, dir) * (0.3 + 0.7 * exp(-0.5 * depth));
    float sunVis = u_sunVisible > 0.0 ? cloudSunTransmittanceBilinear(p) : 0.0;
    if (u_groundFog_terrainShadow > 0.5 && sunVis > 0.0)
        sunVis *= terrainSunVisibility(p, L, 16.0, 6, 0.05, 2.0);
    if (sunVis > 0.0)
    {
        const float od = max(depth / max(L.y, 0.1), smokeSunOpticalDepth(p));
        light += marchSunLight() * (sunVis * smokeScatter(od, smokePhases(dot(dir, L))));
    }
    return light * u_groundFog_albedo;
}

uint g_fogSteps = 0u;

// The fog alone over [t0, t1) of the ray. The step grows with the distance.
// ABOVE THE LAYER (a camera high in the sky: most of the ray) the march JUMPS: the layer's top is `-below` under the
// sample, and the ray comes nearer to it by at most (the ray's fall + a top that rises 1 m per m along the ground) per
// metre, so that far there is no fog. A jump is a terrain read and no light: 4 of them count as one step of "Max steps".
// IN THE LAYER a steep ray takes at least 4 samples through the layer's thickness (a step that grew with the distance
// was longer than the whole layer from high up: all or nothing per pixel), down to a quarter of "Step (m)".
// EVERY STEP IS JITTERED in its own length (the sample lies anywhere in [t, t + len)), not the ray's start alone: after
// the jumps a ray's samples lay at the same depths in the layer for every pixel at one view angle, so the fog showed
// rings around the point under the camera, where one more sample fitted into the layer.
void marchGroundFog(vec3 dir, float t0, float t1)
{
    const float closing = max(length(dir.xz) - dir.y, 0.25);
    float t = t0;
    float len = max(u_groundFog_step, t * u_groundFog_stepGrowth);
    uint jumps = 0u;
    while (t < t1 && g_T > MIN_TRANSMITTANCE && g_fogSteps < uint(u_groundFog_maxSteps))
    {
        len = min(len, t1 - t);
        const float at = t + marchJitter() * len;
        const vec3 p = u_viewPos + dir * at;
        float below, top;
        const float sigma = groundFogSigma(p, below, top);
        if (sigma <= 1e-5)
        {
            t = max(t + len, at - below / closing);
            len = max(u_groundFog_step, t * u_groundFog_stepGrowth);
            g_fogSteps += (++jumps & 3u) == 0u ? 1u : 0u;
            continue;
        }
        marchAdd(groundFogRadiance(p, dir, below), sigma, len, at);
        t += len;
        len = max(min(max(u_groundFog_step, t * u_groundFog_stepGrowth), top / (4.0 * max(abs(dir.y), 1e-3))), 0.25 * u_groundFog_step);
        ++g_fogSteps;
    }
}

void main()
{
    const ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (px.x >= int(u_width) || px.y >= int(u_height))
        return;
    g_viewIndex = int(u_viewIndex);

    const float logCap = log2(u_clouds_maxDistance);
    const ivec2 full = px * 2;
    const vec2 uv = (vec2(full) + 1.0) * u_screenSize.zw; // the 2x2 block's centre, full-target UV
    const vec2 vpUv = (uv - u_viewportRect.xy) * u_viewportInvSize;
    if (any(lessThan(vpUv, vec2(0.0))) || any(greaterThan(vpUv, vec2(1.0))))
    {
        writeEmpty(px, logCap);
        return;
    }

    // The FARTHEST surface of the block (reversed-Z: the smallest depth, 0 = sky), as the cloud march.
    const ivec2 last = textureSize(u_depth, 0) - 1;
    const float depth = min(min(texelFetch(u_depth, min(full, last), 0).r, texelFetch(u_depth, min(full + ivec2(1, 0), last), 0).r),
                            min(texelFetch(u_depth, min(full + ivec2(0, 1), last), 0).r, texelFetch(u_depth, min(full + ivec2(1, 1), last), 0).r));
    const vec2 uvJ = uv - taaJitterUv(u_taaJitter.xy);
    const float sceneDist = depth > 0.0 ? length(viewRelFromDepth(uvJ, depth)) : 1e30;
    const float logLimit = log2(max(min(sceneDist, u_clouds_maxDistance), 1.0));

    const vec3 dir = normalize(viewRelFromDepth(uvJ, 1.0));
    const float pixelAngle = length(normalize(viewRelFromDepth(uvJ + vec2(2.0 * u_screenSize.z, 0.0), 1.0)) - dir);

    // THE RAY'S STRETCHES. The cascades' boxes are nested, so the ray's stretches in them are nested too: a ray that
    // hits cascade c hits every coarser one. From the coarsest in: cascade c from its entry to the finer one's entry,
    // the finest cascade the ray hits from its entry to its exit, then back out: cascade c from the finer one's exit to
    // its own. They are sorted and touch, and each one is computed when the march comes to it (no arrays).
    const int count = int(u_volumeCount);
    int finest = count; // the finest cascade the ray crosses; the count = none
    for (int c = count - 1; c >= 0; --c)
    {
        const vec2 span = smokeRaySpan(c, dir, sceneDist);
        if (span.y <= span.x)
            break;
        finest = c;
    }
    // THE GROUND FOG fills the ray before and after the clipmap (marchGroundFog) and is one more medium inside it.
    const bool fogOn = u_groundFog_active > 0.5;
    if (finest == count && !fogOn)
    {
        writeEmpty(px, logLimit);
        return;
    }
    const float fogLimit = fogOn ? min(sceneDist, u_groundFog_maxDistance) : 0.0;
    if (fogOn)
        marchGroundFog(dir, 0.0, finest < count ? min(smokeRaySpan(count - 1, dir, sceneDist).x, fogLimit) : fogLimit);

    uint steps = 0u;
    const int spanCount = finest < count ? 2 * (count - finest) - 1 : 0;
    for (int s = 0; s < spanCount && g_T > MIN_TRANSMITTANCE && steps < u_maxSteps; ++s)
    {
        int c = count - 1 - s; // inbound while >= finest
        vec2 span;
        if (c >= finest)
        {
            span = smokeRaySpan(c, dir, sceneDist);
            if (c > finest)
                span.y = smokeRaySpan(c - 1, dir, sceneDist).x;
        }
        else
        {
            c = 2 * finest - c;
            span = vec2(smokeRaySpan(c - 1, dir, sceneDist).y, smokeRaySpan(c, dir, sceneDist).y);
        }
        if (span.y <= span.x)
            continue;
        const uint v = uint(c);
        // The ground fog as its own medium: only what the clipmap does not hold (its coarsest cascade's faded outer
        // cells; the finer boxes lie inside that band) - or all of it while the fog is not in the clipmap's density (the
        // simulation is off).
        const bool fogHere = fogOn && (u_groundFog_inClipmap < 0.5 || c + 1 == count);
        // THE STEP of this stretch: "Step (cells)" x a cell of the mip that matches the larger of the pixel's footprint and
        // "Step growth" x the distance (both at the stretch's start); the density is read at that mip, so a long step
        // reads the mean over its length and skips nothing.
        const float cell = u_volumeInfos[v].cellSize;
        const float wanted = max(pixelAngle * span.x, u_smoke_stepGrowth * span.x / u_stepCells);
        const float lod = clamp(log2(max(wanted / cell, 1.0)), 0.0, BRICK_MIP);
        const float stepLen = cell * exp2(lod) * u_stepCells;
        float t = span.x + marchJitter() * stepLen;
        // THE AMBIENT LIGHT changes slowly along the ray (the GI's probes are metres apart): one lookup serves 4 steps.
        vec3 ambient = vec3(-1.0); // < 0: none yet
        for (; t < span.y && g_T > MIN_TRANSMITTANCE && steps < u_maxSteps; ++steps, t += stepLen)
        {
            // NO EMPTY-SPACE SKIP: one density read per step. The ground fog lies in the clipmap's density, so the bricks
            // near the ground are never empty, and a brick-mip test per step cost more than its longer steps saved.
            const vec3 p = u_viewPos + dir * t;
            const float sigma = smokeDensity(v, p, smokeBoxUvw(v, p), lod) * u_volumeInfos[v].extinction;
            // Both media in one step: each one's radiance by its share of the extinction.
            vec3 radiance = vec3(0.0);
            float total = sigma;
            if (sigma > 1e-4)
            {
                const vec3 L = u_sunDirection;
                if ((steps & 3u) == 0u || ambient.x < 0.0)
                    ambient = smokeAmbient(p, dir);
                vec3 light = ambient;
                if (u_smoke_ambientOcclusion > 0.0)
                    light *= smokeAmbientVisibility(v, p, smokeDensity(v, p, smokeBoxUvw(v, p), BRICK_MIP));
                // No sun (the night, a full cloud shadow): none of its 5 smoke reads.
                const float sunVis = u_sunVisible > 0.0 ? cloudSunTransmittanceBilinear(p) : 0.0;
                if (sunVis > 0.0)
                {
                    const float od = max(smokeLocalOpticalDepth(v, p, L, 1e30), smokeSunOpticalDepth(p));
                    light += marchSunLight() * (sunVis * smokeScatter(od, smokePhases(dot(dir, L))));
                }
                if (u_localLights > 0.0)
                    light += smokeLocalLights(v, p, dir) * u_localLights;
                radiance = light * u_albedo * sigma;
            }
            if (fogHere && t < fogLimit)
            {
                const float share = u_groundFog_inClipmap > 0.5 ? 1.0 - smokeClipmapCover(p) : 1.0;
                if (share > 0.0)
                {
                    float fogBelow;
                    const float fogSigma = groundFogSigma(p, fogBelow) * share;
                    if (fogSigma > 1e-5)
                    {
                        radiance += groundFogRadiance(p, dir, fogBelow) * fogSigma;
                        total += fogSigma;
                    }
                }
            }
            if (total > 1e-4)
                marchAdd(radiance / total, total, stepLen, t);
        }
    }
    if (fogOn && finest < count)
        marchGroundFog(dir, smokeRaySpan(count - 1, dir, sceneDist).y, fogLimit);

    if (g_front < 0.0)
    {
        writeEmpty(px, logLimit);
        return;
    }
    // The march ends at MIN_TRANSMITTANCE: the rest of the range goes to 0, so a dense volume is opaque.
    const float T = clamp((g_T - MIN_TRANSMITTANCE) / (1.0 - MIN_TRANSMITTANCE), 0.0, 1.0);
    imageStore(u_outColor, px, vec4(g_scatter, T));
    imageStore(u_outDepth, px, vec4(log2(max(g_front, 1.0)), log2(max(g_weighted / g_weightSum, 1.0)), logLimit, float(steps + g_fogSteps)));
}
