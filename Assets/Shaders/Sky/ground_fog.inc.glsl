// THE GROUND FOG: a fog layer on the terrain (SmokePipeline's thickness map, moved by ground_fog_sim.cs.glsl). Requires
// shared.inc.glsl and terrain_height.inc.glsl. The includer defines GROUND_FOG_BINDING (a sampler2DArray, R16F).
//
// THE MAP: GROUND_FOG_CASCADES layers around the camera, each a square of the same resolution, the texel x 4 per layer;
// a texel = the layer's THICKNESS (m) above the ground of its column (the terrain, or the water where that is higher).
// THE LOOKUP per cascade (RendererState::buildUboSmoke): u_groundFog_uv[c], uv = p.xz x .x + .yz for a point p relative
// to the CENTRE view's camera. A cascade fades to the next one over the outer GROUND_FOG_FADE of its square; the last one
// fades to no fog.
// THE DENSITY at a point: "Extinction" below the layer's top, falling to 0 over "Top softness" x the thickness under
// it. The top is the thickness x a noise that drifts with the wind ("Top noise"; not with GROUND_FOG_NO_NOISE). No fog
// outside the terrain data's near cascade (terrainNearWeight): only there is the map's ground the drawn ground.

#ifndef GROUND_FOG_INC_GLSL
#define GROUND_FOG_INC_GLSL

layout (binding = GROUND_FOG_BINDING) uniform sampler2DArray u_groundFog;

const int GROUND_FOG_CASCADES = 3; // SmokePipeline::GROUND_FOG_CASCADES
const float GROUND_FOG_FADE = 0.1;
const float GROUND_FOG_OCEAN_DEPTH = 1.5; // m of sea water from which there is no fog (ground_fog_sim.cs.glsl OCEAN_DEPTH)

#ifndef GROUND_FOG_NO_NOISE
#include "smoke_noise.inc.glsl"
#endif

// The layer's thickness (m) at worldXZ.
float groundFogThickness(vec2 worldXZ)
{
    const vec2 rel = worldXZ - u_views_viewPos[VIEW_CENTER].xz;
    float thickness = 0.0;
    float rest = 1.0; // the share the finer cascades left
    for (int c = 0; c < GROUND_FOG_CASCADES; ++c)
    {
        const vec2 uv = rel * u_groundFog_uv[c].x + u_groundFog_uv[c].yz;
        const vec2 edge = min(uv, 1.0 - uv);
        const float weight = clamp(min(edge.x, edge.y) * (1.0 / GROUND_FOG_FADE), 0.0, 1.0);
        if (weight <= 0.0)
            continue;
        thickness += rest * weight * max(textureLod(u_groundFog, vec3(uv, float(c)), 0.0).r, 0.0); // < 0: a column with no fog state
        rest *= 1.0 - weight;
        if (rest <= 0.0)
            break;
    }
    return thickness;
}

// The fog's extinction (1/m) at p. below = how far p lies under the layer's top (m; < 0: that far above it, at least).
float groundFogSigma(vec3 p, out float below)
{
    // Only over the DRAWN ground (the terrain data's near cascade). The far cascade is another surface, up to hundreds of
    // metres off the mesh: a layer on it would hang in the air or fill the view (a fast camera outruns the near cascade).
    const float drawn = terrainNearWeight(p.xz);
    below = 0.0;
    if (drawn <= 0.0)
        return 0.0;
    const vec4 data = terrainDataAt(p.xz);
    // None over the OCEAN (the water at sea level; gone from GROUND_FOG_OCEAN_DEPTH m of water on): the map's water is
    // the calm level, so a thin layer on it shows as fog in every wave trough. Lakes and rivers keep their fog.
    const float ocean = abs(data.y - u_terrain_mapSeaLevel) < 0.5 ? clamp((data.y - data.x) * (1.0 / GROUND_FOG_OCEAN_DEPTH), 0.0, 1.0) : 0.0;
    if (ocean >= 1.0)
        return 0.0;
    const float above = p.y - max(data.x, data.y);
    below = u_groundFog_maxTop - above;
    if (below <= 0.0)
        return 0.0;
    float top = groundFogThickness(p.xz);
#ifndef GROUND_FOG_NO_NOISE
    if (u_groundFog_topNoise > 0.0 && top > 0.0)
    {
        const vec3 q = (p - u_weather_windVelocity * u_timeSeconds) * u_groundFog_invNoiseSize;
        top *= 1.0 + (smokeValueNoise(q, 71u) - 0.5) * u_groundFog_topNoise;
    }
#endif
    below = top - above;
    if (below <= 0.0)
        return 0.0;
    return u_groundFog_extinction * drawn * (1.0 - ocean) * clamp(below / max(top * u_groundFog_topSoftness, 0.25), 0.0, 1.0);
}

#endif
