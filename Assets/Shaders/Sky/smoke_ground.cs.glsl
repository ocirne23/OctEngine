#version 460

// THE GROUND MAP of one simulated smoke volume (SmokePipeline::recordSim; smoke_sim.cs.glsl reads it): per column of the
// simulation's velocity grid, the terrain's height ABOVE THE BOX'S FLOOR (m), from the terrain-data cascades. No terrain
// map: SMOKE_NO_GROUND (far below every box).

layout (local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

#include "shared.inc.glsl"
#define TERRAIN_HEIGHT_BINDING 1
#include "terrain_height.inc.glsl"

layout (binding = 2, r16f) uniform writeonly image2D u_out;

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
    float height = SMOKE_NO_GROUND;
    if (terrainHeightMapPresent())
        height = clamp(terrainHeightAt(u_box.xz + (vec2(id) + 0.5) * u_box.w) - u_box.y, SMOKE_NO_GROUND, -SMOKE_NO_GROUND);
    imageStore(u_out, id, vec4(height));
}
