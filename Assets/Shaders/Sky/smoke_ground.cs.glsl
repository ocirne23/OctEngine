#version 460

// THE GROUND MAP of one smoke cascade (SmokePipeline::recordSim; smoke_sim.cs.glsl reads it): per column of the cascade's
// grid
//   r = the terrain's height ABOVE THE BOX'S FLOOR (m), from the terrain-data cascades. No terrain map: SMOKE_NO_GROUND
//       (far below every box).
//   THE GROUND FOG of the column (ground_fog.inc.glsl groundFogSigma, all of it that does not change with the height), so
//   the density pass's fog floor is this one texel and a few operations per cell:
//   g = the fog's top above the box's floor (m)
//   b = 1 / the depth under the top over which the fog's density rises to the full value (1/m)
//   a = the fog's full extinction there (1/m; "Clipmap extinction", not the marched fog's); 0 = no fog
// The fog's density at a height h above the floor = a x clamp((g - h) x b, 0, 1).

layout (local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

#include "shared.inc.glsl"
#define TERRAIN_HEIGHT_BINDING 1
#include "terrain_height.inc.glsl"
#define GROUND_FOG_BINDING 3
#include "ground_fog.inc.glsl"

layout (binding = 2, rgba16f) uniform writeonly image2D u_out;

layout (push_constant) uniform SmokeGroundPC
{
    vec4 u_box;   // xyz = the box's min corner (world), w = the VELOCITY cell size (m)
    uvec2 u_size; // the map's size: the velocity grid's x and z
};

const float SMOKE_NO_GROUND = -60000.0;

void main()
{
    const ivec2 id = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(id, ivec2(u_size))))
        return;
    vec4 column = vec4(SMOKE_NO_GROUND, 0.0, 0.0, 0.0);
    if (terrainHeightMapPresent())
    {
        const vec2 xz = u_box.xz + (vec2(id) + 0.5) * u_box.w;
        column.r = clamp(terrainHeightAt(xz) - u_box.y, SMOKE_NO_GROUND, -SMOKE_NO_GROUND);
        const float drawn = u_groundFog_active > 0.5 ? terrainNearWeight(xz) : 0.0;
        if (drawn > 0.0)
        {
            const vec4 data = terrainDataAt(xz);
            const float ocean = abs(data.y - u_terrain_mapSeaLevel) < 0.5 ? clamp((data.y - data.x) * (1.0 / GROUND_FOG_OCEAN_DEPTH), 0.0, 1.0) : 0.0;
            const float top = groundFogThickness(xz);
            if (top > 0.0 && ocean < 1.0)
                column.gba = vec3(clamp(max(data.x, data.y) + top - u_box.y, SMOKE_NO_GROUND, -SMOKE_NO_GROUND),
                                  1.0 / max(top * u_groundFog_topSoftness, 0.25), u_groundFog_clipmapExtinction * drawn * (1.0 - ocean));
        }
    }
    imageStore(u_out, id, column);
}
