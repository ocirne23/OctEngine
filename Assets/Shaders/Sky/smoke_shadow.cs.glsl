#version 460
#extension GL_EXT_nonuniform_qualifier : enable // u_volumes

// Builds one cascade of the smoke's sun optical-depth volume (smoke_shadow.inc.glsl): one invocation per COLUMN of the
// cascade (a line along the light). Slice by slice away from the sun: the smoke clipmap's extinction at the slice's
// centre (smoke_clipmap.inc.glsl: the finest smoke cascade that holds the point, as the mean over the shadow texel's
// footprint), accumulated; a texel = the optical depth from the box's sun-side face to its centre. The image was CLEARED
// to 0 before the dispatch: a column that misses the clipmap writes nothing, and a column writes from where it enters
// the clipmap on.
// THE GROUND FOG ("Casts sun shadow": u_groundFog_castShadow; ground_fog.inc.glsl) is one more medium at every slice of
// every column - the part of it that the clipmap does not hold.

layout (local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

#include "shared.inc.glsl"
#define TERRAIN_HEIGHT_BINDING 4
#include "terrain_height.inc.glsl"
#define GROUND_FOG_BINDING 5
#include "ground_fog.inc.glsl"
#define SMOKE_TABLE_BINDING 1
#define SMOKE_VOLUMES_BINDING 2
#include "smoke_clipmap.inc.glsl"

layout (binding = 3, r16f) uniform writeonly image3D u_out;

layout (push_constant) uniform SmokeShadowPC
{
    vec4 u_origin; // xyz = the box's corner (world): texel (0, 0), the sun-side face; w = the cascade
    vec4 u_axisX;  // xyz = one texel along x (world), w = the texel size (m)
    vec4 u_axisY;
    vec4 u_axisZ;  // xyz = the UNIT direction away from the sun, w = the slice length (m)
};

const int SLICES = SHADOW_SLICES;

void main()
{
    const ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    const vec3 origin = u_origin.xyz + u_axisX.xyz * (float(px.x) + 0.5) + u_axisY.xyz * (float(px.y) + 0.5);
    const vec3 dir = u_axisZ.xyz;
    const vec3 invDir = 1.0 / (dir + vec3(equal(dir, vec3(0.0))) * 1e-20);
    const float slice = u_axisZ.w;
    const float depth = slice * float(SLICES);

    // The column's stretch in the clipmap: its coarsest cascade's box.
    float first = depth, last = 0.0;
    if (u_volumeCount > 0u)
    {
        const SmokeVolumeInfo info = u_volumeInfos[u_volumeCount - 1u];
        const vec3 a = (info.boxMin - origin) * invDir;
        const vec3 b = (info.boxMin + 1.0 / info.invSize - origin) * invDir;
        const vec3 tMin = min(a, b), tMax = max(a, b);
        first = max(max(max(tMin.x, tMin.y), tMin.z), 0.0);
        last = min(min(min(tMax.x, tMax.y), tMax.z), depth);
    }
    const bool smoke = last > first;
    // "Casts sun shadow" is a lockable value: locked off, the fog's code in this pass compiles out.
    const bool fog = u_groundFog_castShadow > 0.5 && u_groundFog_active > 0.5;
    if (!smoke && !fog)
        return;

    const int zBase = int(u_origin.w) * SLICES;
    const float footprint = max(u_axisX.w, slice);
    float od = 0.0;
    for (int z = fog ? 0 : int(first / slice); z < SLICES; ++z)
    {
        const float t = (float(z) + 0.5) * slice;
        const vec3 p = origin + dir * t;
        float sigma = 0.0;
        if (fog)
        {
            // With the fog in the clipmap's density: only what the clipmap does not hold.
            const float share = u_groundFog_inClipmap > 0.5 ? 1.0 - smokeClipmapCover(p) : 1.0;
            float below;
            if (share > 0.0)
                sigma = groundFogSigma(p, below) * share;
        }
        // A slice whose centre lies just outside the clipmap still holds its first / last half slice.
        if (smoke && t > first - 0.5 * slice && t < last + 0.5 * slice)
            sigma += smokeSigmaAt(origin + dir * clamp(t, first, last), footprint);
        const float halfOd = sigma * slice * 0.5;
        imageStore(u_out, ivec3(px, zBase + z), vec4(od + halfOd));
        od += 2.0 * halfOd;
    }
}
