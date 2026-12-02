#version 460

// THE GROUND FOG's step (SmokePipeline::recordGroundFog): one invocation per texel of every cascade of the thickness map
// (ground_fog.inc.glsl), from the last step's map (u_prev) into this step's (u_out).
// A texel = the fog layer's THICKNESS (m) above the ground of its column (the terrain, or the water where that is
// higher); NO_STATE (< 0) = a column with no fog state: its ground is not the drawn ground (outside the terrain data's
// near cascade - the far cascade is another surface, so nothing is simulated on it). The fog's surface is the ground +
// the thickness.
// THE STEP, per texel and its 4 neighbours (each face's transfer is the same number seen from both sides, so inside a
// cascade the fog's volume changes only by the sources; a neighbour with no state is a wall):
//   - THE FLOW: thickness goes to the neighbour with the lower surface, at "Flow" x the surface's slope, taken from the
//     higher cell; at most a quarter of the surfaces' difference (4 neighbours cannot overshoot the level).
//   - THE WIND: thickness goes downwind at the wind x "Wind scale" - not into a neighbour whose ground is above the
//     upwind cell's fog surface (a ridge holds the fog back).
//   - THE SOURCES: the formation (everywhere, x the terrain data's regional fog by "Regional fog weight") and the
//     evaporation.
// THE MAP FOLLOWS THE CAMERA on whole texels: a texel reads the last step at its own WORLD texel (lastThickness).
// A TEXEL WITH NO LAST STATE (a new map, a texel that came into the coarsest cascade, ground that the near cascade now
// covers) starts SETTLED (settledThickness): the fog as it lies after it has drained, not a layer that must drain first.

layout (local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

#include "shared.inc.glsl"
#define TERRAIN_HEIGHT_BINDING 1
#include "terrain_height.inc.glsl"

layout (binding = 2) uniform sampler2DArray u_prev; // linear, clamp
layout (binding = 3, r16f) uniform writeonly image2DArray u_out;

layout (push_constant) uniform GroundFogSimPC
{
    ivec4 u_origins[GROUND_FOG_CASCADES]; // xy = this step's first texel on the cascade's world grid, zw = the last step's
    vec4 u_flow;  // x = cascade 0's texel (m), y = dt (s; 0 = the map only follows the camera), z = "Flow", w = the wind's scale
    vec4 u_rates; // x = the formation this step (m), y = the thickness kept this step, z = the max thickness (m), w = the regional weight
    float u_rest; // the thickness at rest (m): the formation / the evaporation
    float u_new;  // > 0.5: a new map - there is no last step
    float u_relief; // "Start relief" (m, > 0): settledThickness
};

const int RES = GROUND_FOG_RESOLUTION;
const float MAX_SHARE = 0.15; // of a cell's thickness through one face, per transport: 4 x flow + 2 x wind < the whole
const float NO_STATE = -1.0;
const float OCEAN_DEPTH = 1.5; // m of sea water from which a column holds no fog (ground_fog.inc.glsl GROUND_FOG_OCEAN_DEPTH)

float cellSize(int c) { return u_flow.x * float(1 << (2 * c)); }

// The ground under the fog (world Y, m) from a terrain-data texel.
float groundOf(vec4 data) { return max(data.x, data.y); }

// Whether the map's ground at worldXZ is the drawn ground.
bool drawnAt(vec2 worldXZ) { return terrainNearWeight(worldXZ) > 0.5; }

// THE SETTLED FOG on a column: the column's own thickness at rest (the formation there / the evaporation), x a factor
// from where the ground lies against the MACRO surface (the terrain data's macro altitude: the ground without its
// ridges and valleys) - 1 on it, 0 from "Start relief" above it (a bare ridge), up to SETTLED_MAX below it (a valley
// holds what its slopes shed). A FACTOR, not metres on top: the fog a place holds stays in proportion to what forms
// there, so a region with little fog starts with little fog in its valleys too.
const float SETTLED_MAX = 4.0;
float settledThickness(vec4 data)
{
    const float rest = u_rest * mix(1.0, data.z, u_rates.w);
    const float macro = u_terrain_mapSeaLevel + max(data.w, 0.0);
    return min(rest * clamp(1.0 + (macro - groundOf(data)) / u_relief, 0.0, SETTLED_MAX), u_rates.z);
}

// The last step's thickness at texel q of cascade c's grid of THIS step; NO_STATE where there is none.
// A texel the last map did not hold takes the coarser cascade's fog SURFACE (its ground + its thickness, bilinear over
// its 4 texels) less the texel's own ground: the surface is the smooth quantity. The coarser grid's thickness itself
// would put its mean fog on every slope and ridge of the finer ground, until the finer step has drained it.
float lastThickness(int c, ivec2 q)
{
    if (u_new > 0.5)
        return NO_STATE;
    const ivec2 p = q + u_origins[c].xy - u_origins[c].zw;
    if (all(greaterThanEqual(p, ivec2(0))) && all(lessThan(p, ivec2(RES))))
        return texelFetch(u_prev, ivec3(p, c), 0).r;
    if (c + 1 == GROUND_FOG_CASCADES)
        return NO_STATE;

    // The texel's centre in the coarser cascade's last map (4 texels per texel; texel centres at whole numbers).
    const float coarseCell = cellSize(c + 1);
    const vec2 at = (vec2(q + u_origins[c].xy) + 0.5) * 0.25 - vec2(u_origins[c + 1].zw) - 0.5;
    const ivec2 base = ivec2(floor(at));
    const vec2 f = at - vec2(base);
    float surface = 0.0;
    float thickness = 0.0;
    for (int k = 0; k < 4; ++k)
    {
        const ivec2 o = ivec2(k & 1, k >> 1);
        const ivec2 t = clamp(base + o, ivec2(0), ivec2(RES - 1));
        const float weight = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y);
        const float h = texelFetch(u_prev, ivec3(t, c + 1), 0).r;
        if (h < 0.0)
            return NO_STATE;
        surface += weight * (groundOf(terrainDataAt((vec2(t + u_origins[c + 1].zw) + 0.5) * coarseCell)) + h);
        thickness += weight * h;
    }
    // No fog where the coarser cascade has none (its bare ground is not a fog surface).
    const float ground = groundOf(terrainDataAt((vec2(q + u_origins[c].xy) + 0.5) * cellSize(c)));
    return max(surface - ground, 0.0) * clamp(thickness, 0.0, 1.0);
}

void main()
{
    const ivec2 q = ivec2(gl_GlobalInvocationID.xy);
    const int c = int(gl_GlobalInvocationID.z);
    const float cell = cellSize(c);
    const vec2 world = (vec2(q + u_origins[c].xy) + 0.5) * cell;
    if (!terrainHeightMapPresent() || !drawnAt(world))
    {
        imageStore(u_out, ivec3(q, c), vec4(NO_STATE));
        return;
    }
    const vec4 data = terrainDataAt(world);
    float h = lastThickness(c, q);
    if (h < 0.0)
        h = settledThickness(data);
    const float dt = u_flow.y;
    if (dt > 0.0)
    {
        const float ground = groundOf(data);
        const vec2 wind = u_weather_windVelocity.xz * u_flow.w;
        float change = 0.0; // the thickness that comes in
        for (int k = 0; k < 4; ++k)
        {
            const ivec2 o = ivec2((k & 1) * 2 - 1, 0) * (1 - (k >> 1)) + ivec2(0, (k & 1) * 2 - 1) * (k >> 1);
            const float hn = lastThickness(c, q + o);
            if (hn < 0.0)
                continue; // no state there: a wall
            const float gn = groundOf(terrainDataAt(world + vec2(o) * cell));
            // The flow: out of the cell with the higher surface.
            const float drop = (ground + h) - (gn + hn); // > 0: toward the neighbour
            const float from = drop > 0.0 ? h : hn;
            const float flow = min(min(u_flow.z * abs(drop) * from * dt / (cell * cell), 0.25 * abs(drop)), MAX_SHARE * from);
            change -= sign(drop) * flow;
            // The wind: out of the upwind cell, unless the downwind ground stands above its fog.
            const float along = dot(wind, vec2(o)); // > 0: toward the neighbour
            const float upThickness = along > 0.0 ? h : hn;
            const float upSurface = along > 0.0 ? ground + h : gn + hn;
            const float downGround = along > 0.0 ? gn : ground;
            if (downGround < upSurface)
                change -= clamp(along * dt / cell, -MAX_SHARE, MAX_SHARE) * upThickness;
        }
        h = (h + change) * u_rates.y + u_rates.x * mix(1.0, data.z, u_rates.w);
    }
    // THE OCEAN IS A SINK (the water at sea level, whole from OCEAN_DEPTH m of water on): the readers draw no fog on it
    // (ground_fog.inc.glsl), and it is the lowest surface there is - all the land's fog would collect on it.
    if (abs(data.y - u_terrain_mapSeaLevel) < 0.5)
        h *= 1.0 - clamp((data.y - data.x) * (1.0 / OCEAN_DEPTH), 0.0, 1.0);
    imageStore(u_out, ivec3(q, c), vec4(clamp(h, 0.0, u_rates.z)));
}
