#version 460
#extension GL_EXT_nonuniform_qualifier : enable // u_volumes

// The smoke march: one invocation per HALF-RES pixel, every frame. Marches the view ray through every smoke volume it
// crosses (SmokePipeline's table; the boxes do not overlap, so their intervals are sorted and marched front to back) up to
// the farthest scene surface of the pixel's 2x2 block. The output is the cloud march's (cloud_march.cs.glsl), so
// cloud_temporal.cs.glsl (SMOKE_TEMPORAL) accumulates it and cloud_upsample.inc.glsl upsamples it:
//   out color = (in-scatter, transmittance)
//   out depth = log2 distances: x = the first smoke, y = the transmittance-weighted smoke distance, z = the march limit
//               (the scene surface, capped as the clouds' limit: the upsample compares it with that cap); w = steps
// THE GROUND FOG (ground_fog.inc.glsl) fills the ray between the volumes' intervals and is one more medium inside them.
// THE STEP is a cell of the mip that matches the pixel's footprint at the volume ("Step (cells)" x it); where the brick
// mip (3) reads 0 there is no smoke within half a brick, and the ray steps 4 cells.
// THE LIGHT: the sun (x the cloud shadow, x the smoke between the sample and the sun) with a second, wider scattering
// octave, plus the ambient colour, plus THE LOCAL LIGHTS of the light grid's cell at the sample (each through the smoke
// between the sample and the light inside the sample's own volume: the 4 taps; no scene shadow ray). The smoke toward the sun is the LARGER of two optical depths: 4 taps of growing length
// and mip inside the sample's own volume (the fine detail next to the sample), and the sun optical-depth volume
// (smoke_shadow.inc.glsl: the whole way, every volume, at the cascade's texel size).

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

struct SmokeVolumeInfo // RendererVKLayout::SmokeVolumeInfo
{
    vec3 boxMin;
    float cellSize; // 0 = a free slot
    vec3 invSize;
    float extinction;
};
layout (std430, binding = 4) readonly buffer SmokeVolumes
{
    uint u_volumeCount;
    uint u_volumePad0, u_volumePad1, u_volumePad2;
    SmokeVolumeInfo u_volumeInfos[];
};
layout (binding = 5) uniform sampler3D u_volumes[MAX_SMOKE_VOLUMES]; // density 0..1, mips 0..3; a free slot holds a dummy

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

layout (push_constant) uniform SmokeMarchPC
{
    uint u_viewIndex;
    uint u_width;
    uint u_height;
    uint u_maxSteps;
    vec3 u_albedo;
    float u_maxDistance;
    float u_stepCells;
    float u_anisotropy;
    float u_localLights;       // a gain on the local lights; 0 = none (no grid lookup)
    float u_localLightShadows; // > 0.5: the smoke between the sample and a local light, inside the sample's volume
};

const int MAX_INTERVALS = 8; // per ray; the volumes past it are dropped
const float BRICK_MIP = 3.0;
const float MIN_TRANSMITTANCE = 0.02;

void writeEmpty(ivec2 px, float logLimit)
{
    imageStore(u_outColor, px, vec4(0.0, 0.0, 0.0, 1.0));
    imageStore(u_outDepth, px, vec4(logLimit, logLimit, logLimit, 0.0));
}

// The density x extinction (1/m) of volume v at uvw; 0 outside the box (a coarse mip's edge texel is not 0).
float smokeSigma(uint v, vec3 uvw, float lod)
{
    if (any(lessThan(uvw, vec3(0.0))) || any(greaterThan(uvw, vec3(1.0))))
        return 0.0;
    return textureLod(u_volumes[nonuniformEXT(v)], uvw, lod).r * u_volumeInfos[v].extinction;
}

// The optical depth from p along L (toward a light, at most `reach` m away) inside volume v: 4 segments of 2, 4, 8 and
// 16 cells, each read at its middle with the mip of its length.
float smokeLocalOpticalDepth(uint v, vec3 p, vec3 L, float reach)
{
    const SmokeVolumeInfo info = u_volumeInfos[v];
    float od = 0.0;
    float start = 0.0;
    for (int i = 0; i < 4 && start < reach; ++i)
    {
        const float len = min(info.cellSize * float(2 << i), reach - start);
        const vec3 q = p + L * (start + 0.5 * len);
        od += smokeSigma(v, (q - info.boxMin) * info.invSize, float(i)) * len;
        start += len;
    }
    return od;
}

// The light of two scattering octaves through an optical depth: the second takes half the light through half the
// optical depth, with half the anisotropy.
float smokeScatterPhase(float od, float mu)
{
    return exp(-od) * volPhaseHG(mu, u_anisotropy) + exp(-od * 0.5) * volPhaseHG(mu, u_anisotropy * 0.5) * 0.5;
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
    return rad * smokeScatterPhase(od, dot(viewDir, L));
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

// ---- The ground fog (ground_fog.inc.glsl) ----

// What the fog scatters at p (light x albedo), `below` m under the layer's top: the sun through the fog above p (a flat
// layer toward the sun, or the sun optical-depth volume where that holds more), the clouds and the terrain's long-range
// shadow; the ambient colour, less of it deep in the layer.
vec3 groundFogRadiance(vec3 p, float below, float mu, vec3 sunLight)
{
    const vec3 L = u_sunDirection;
    const float depth = u_groundFog_extinction * below;
    const float od = max(depth / max(L.y, 0.1), smokeSunOpticalDepth(p));
    float sunVis = cloudSunTransmittanceBilinear(p);
    if (u_groundFog_terrainShadow > 0.5 && sunVis > 0.0)
        sunVis *= terrainSunVisibility(p, L, 16.0, 6, 0.05, 2.0);
    const vec3 light = sunLight * (sunVis * smokeScatterPhase(od, mu)) + u_ambientColor * (0.3 + 0.7 * exp(-0.5 * depth));
    return light * u_groundFog_albedo;
}

uint g_fogSteps = 0u;

// The fog alone over [t0, t1) of the ray. The step grows with the distance; above the layer it is also half the height
// above the layer's top (the ray comes down to the fog in few steps).
void marchGroundFog(vec3 dir, float t0, float t1, float jitter, float mu, vec3 sunLight)
{
    float t = t0 + jitter * max(u_groundFog_step, t0 * u_groundFog_stepGrowth);
    for (; t < t1 && g_T > MIN_TRANSMITTANCE && g_fogSteps < uint(u_groundFog_maxSteps); ++g_fogSteps)
    {
        const vec3 p = u_viewPos + dir * t;
        const float stepLen = max(u_groundFog_step, t * u_groundFog_stepGrowth);
        float below;
        const float sigma = groundFogSigma(p, below);
        if (sigma <= 1e-5)
        {
            t += max(stepLen, -0.5 * below);
            continue;
        }
        marchAdd(groundFogRadiance(p, below, mu, sunLight), sigma, min(stepLen, t1 - t), t);
        t += stepLen;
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
    const float limit = min(sceneDist, u_maxDistance);

    const vec3 dir = normalize(viewRelFromDepth(uvJ, 1.0));
    const vec3 invDir = 1.0 / (dir + vec3(equal(dir, vec3(0.0))) * 1e-20);
    const float pixelAngle = length(normalize(viewRelFromDepth(uvJ + vec2(2.0 * u_screenSize.z, 0.0), 1.0)) - dir);

    // The ray's intervals, sorted by their start.
    vec2 spans[MAX_INTERVALS];
    uint spanVolume[MAX_INTERVALS];
    int spanCount = 0;
    for (uint v = 0u; v < u_volumeCount; ++v)
    {
        const SmokeVolumeInfo info = u_volumeInfos[v];
        if (info.cellSize <= 0.0)
            continue;
        const vec3 a = (info.boxMin - u_viewPos) * invDir;
        const vec3 b = (info.boxMin + 1.0 / info.invSize - u_viewPos) * invDir;
        const vec3 tMin = min(a, b), tMax = max(a, b);
        const float t0 = max(max(max(tMin.x, tMin.y), tMin.z), 0.0);
        const float t1 = min(min(min(tMax.x, tMax.y), tMax.z), limit);
        if (t1 <= t0 || spanCount == MAX_INTERVALS)
            continue;
        int at = spanCount++;
        for (; at > 0 && spans[at - 1].x > t0; --at)
        {
            spans[at] = spans[at - 1];
            spanVolume[at] = spanVolume[at - 1];
        }
        spans[at] = vec2(t0, t1);
        spanVolume[at] = v;
    }
    // THE GROUND FOG fills the ray between the volumes (marchGroundFog) and is one more medium inside them.
    const bool fogOn = u_groundFog_active > 0.5;
    const float fogLimit = fogOn ? min(sceneDist, u_groundFog_maxDistance) : 0.0;
    if (spanCount == 0 && !fogOn)
    {
        writeEmpty(px, logLimit);
        return;
    }

    // The lattice jitter of the temporal pass's 3 x 3 mean (cloud_raymarch.inc.glsl cloudJitter).
    const float jitter = fract(float(px.x + 3 * px.y) * (1.0 / 9.0) + float(u_frameIndex & 1023u) * 0.61803398875);
    const vec3 L = u_sunDirection;
    const float mu = dot(dir, L);
    const vec3 sunLight = u_sunTransmittance * u_sunColor.rgb * u_sunVisible;

    uint steps = 0u;
    float fogFrom = 0.0; // the fog is marched up to here
    for (int s = 0; s < spanCount && g_T > MIN_TRANSMITTANCE && steps < u_maxSteps; ++s)
    {
        if (fogOn)
            marchGroundFog(dir, fogFrom, min(spans[s].x, fogLimit), jitter, mu, sunLight);
        fogFrom = spans[s].y;
        const uint v = spanVolume[s];
        const SmokeVolumeInfo info = u_volumeInfos[v];
        const float lod = clamp(log2(max(pixelAngle * spans[s].x / info.cellSize, 1.0)), 0.0, BRICK_MIP);
        const float stepLen = info.cellSize * exp2(lod) * u_stepCells;
        const float emptyStep = max(stepLen, info.cellSize * 4.0);
        float t = spans[s].x + jitter * stepLen;
        for (; t < spans[s].y && g_T > MIN_TRANSMITTANCE && steps < u_maxSteps; ++steps)
        {
            const vec3 p = u_viewPos + dir * t;
            const vec3 uvw = (p - info.boxMin) * info.invSize;
            const bool empty = textureLod(u_volumes[nonuniformEXT(v)], uvw, BRICK_MIP).r <= 0.0;
            const float len = empty ? emptyStep : stepLen;
            const float sigma = empty ? 0.0 : textureLod(u_volumes[nonuniformEXT(v)], uvw, lod).r * info.extinction;
            float fogBelow = 0.0;
            const float fogSigma = fogOn && t < fogLimit ? groundFogSigma(p, fogBelow) : 0.0;
            if (sigma + fogSigma > 1e-4)
            {
                // Both media in one step: each one's radiance by its share of the extinction.
                vec3 radiance = vec3(0.0);
                if (sigma > 1e-4)
                {
                    const float od = max(smokeLocalOpticalDepth(v, p, L, 1e30), smokeSunOpticalDepth(p));
                    const float sunVis = cloudSunTransmittanceBilinear(p);
                    vec3 light = sunLight * (sunVis * smokeScatterPhase(od, mu)) + u_ambientColor;
                    if (u_localLights > 0.0)
                        light += smokeLocalLights(v, p, dir) * u_localLights;
                    radiance = light * u_albedo * sigma;
                }
                if (fogSigma > 1e-5)
                    radiance += groundFogRadiance(p, fogBelow, mu, sunLight) * fogSigma;
                marchAdd(radiance / (sigma + fogSigma), sigma + fogSigma, len, t);
            }
            t += len;
        }
    }
    if (fogOn)
        marchGroundFog(dir, fogFrom, fogLimit, jitter, mu, sunLight);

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
