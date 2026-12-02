#version 460
#extension GL_EXT_nonuniform_qualifier : enable // u_volumes

// Builds one cascade of the smoke's sun optical-depth volume (smoke_shadow.inc.glsl): one invocation per COLUMN of the
// cascade (a line along the light). The column's intervals in the smoke volumes (SmokePipeline's table), then slice by
// slice away from the sun: the volumes' extinction at the slice's centre, accumulated; a texel = the optical depth from
// the box's sun-side face to its centre. The image was CLEARED to 0 before the dispatch: a column that crosses no volume
// writes nothing, and a column writes from its first smoke on.
// The density is read at the mip of the cascade's texel (one sample stands for the texel's whole footprint).
// THE GROUND FOG (u_groundFog_shadow; ground_fog.inc.glsl, without its noise) is one more medium at every slice of every
// column.

layout (local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

#include "shared.inc.glsl"
#define TERRAIN_HEIGHT_BINDING 4
#include "terrain_height.inc.glsl"
#define GROUND_FOG_BINDING 5
#define GROUND_FOG_NO_NOISE
#include "ground_fog.inc.glsl"

layout (binding = 3, r16f) uniform writeonly image3D u_out;

struct SmokeVolumeInfo // RendererVKLayout::SmokeVolumeInfo
{
    vec3 boxMin;
    float cellSize; // 0 = a free slot
    vec3 invSize;
    float extinction;
};
layout (std430, binding = 1) readonly buffer SmokeVolumes
{
    uint u_volumeCount;
    uint u_volumePad0, u_volumePad1, u_volumePad2;
    SmokeVolumeInfo u_volumeInfos[];
};
layout (binding = 2) uniform sampler3D u_volumes[MAX_SMOKE_VOLUMES];

layout (push_constant) uniform SmokeShadowPC
{
    vec4 u_origin; // xyz = the box's corner (world): texel (0, 0), the sun-side face; w = the cascade
    vec4 u_axisX;  // xyz = one texel along x (world), w = the texel size (m)
    vec4 u_axisY;
    vec4 u_axisZ;  // xyz = the UNIT direction away from the sun, w = the slice length (m)
};

const int SLICES = SHADOW_SLICES;
const int MAX_INTERVALS = 8; // per column; the volumes past it are dropped
const float BRICK_MIP = 3.0;

void main()
{
    const ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    const vec3 origin = u_origin.xyz + u_axisX.xyz * (float(px.x) + 0.5) + u_axisY.xyz * (float(px.y) + 0.5);
    const vec3 dir = u_axisZ.xyz;
    const vec3 invDir = 1.0 / (dir + vec3(equal(dir, vec3(0.0))) * 1e-20);
    const float slice = u_axisZ.w;
    const float depth = slice * float(SLICES);

    vec2 spans[MAX_INTERVALS];
    uint spanVolume[MAX_INTERVALS];
    int spanCount = 0;
    float first = depth;
    for (uint v = 0u; v < u_volumeCount && spanCount < MAX_INTERVALS; ++v)
    {
        const SmokeVolumeInfo info = u_volumeInfos[v];
        if (info.cellSize <= 0.0)
            continue;
        const vec3 a = (info.boxMin - origin) * invDir;
        const vec3 b = (info.boxMin + 1.0 / info.invSize - origin) * invDir;
        const vec3 tMin = min(a, b), tMax = max(a, b);
        const float t0 = max(max(max(tMin.x, tMin.y), tMin.z), 0.0);
        const float t1 = min(min(min(tMax.x, tMax.y), tMax.z), depth);
        if (t1 <= t0)
            continue;
        spans[spanCount] = vec2(t0, t1);
        spanVolume[spanCount] = v;
        ++spanCount;
        first = min(first, t0);
    }
    const bool fog = u_groundFog_shadow > 0.5;
    if (spanCount == 0 && !fog)
        return;

    const int zBase = int(u_origin.w) * SLICES;
    float od = 0.0;
    for (int z = fog ? 0 : int(first / slice); z < SLICES; ++z)
    {
        const float t = (float(z) + 0.5) * slice;
        float sigma = 0.0;
        if (fog)
        {
            float below;
            sigma = groundFogSigma(origin + dir * t, below);
        }
        for (int s = 0; s < spanCount; ++s)
        {
            // A slice whose centre lies just outside the box still holds the box's first / last half slice.
            if (t < spans[s].x - 0.5 * slice || t > spans[s].y + 0.5 * slice)
                continue;
            const uint v = spanVolume[s];
            const SmokeVolumeInfo info = u_volumeInfos[v];
            const vec3 uvw = (origin + dir * clamp(t, spans[s].x, spans[s].y) - info.boxMin) * info.invSize;
            const float lod = clamp(log2(max(u_axisX.w, slice) / info.cellSize), 0.0, BRICK_MIP);
            sigma += textureLod(u_volumes[nonuniformEXT(v)], uvw, lod).r * info.extinction;
        }
        const float halfOd = sigma * slice * 0.5;
        imageStore(u_out, ivec3(px, zBase + z), vec4(od + halfOd));
        od += 2.0 * halfOd;
    }
}
