#version 460

// Fills a smoke volume's density (mip 0, 0..1) with a noise puff (SmokePipeline::fillNoise: the debug volume). The
// noise is in CELLS, so its features have the same size in cells in every volume. The outermost cells hold 0: a
// clamped read outside the box is empty.

layout (local_size_x = 4, local_size_y = 4, local_size_z = 4) in;

layout (binding = 0, r16f) uniform writeonly image3D u_out;

layout (push_constant) uniform FillPC
{
    uvec3 u_cells;
    uint u_seed;
};

#include "mathutils.inc.glsl"
#include "smoke_noise.inc.glsl"

void main()
{
    const uvec3 id = gl_GlobalInvocationID;
    if (any(greaterThanEqual(id, u_cells)))
        return;
    const vec3 cell = vec3(id) + 0.5;

    // Four octaves, the first with a lattice of 16 cells.
    float noise = 0.0, amplitude = 0.5;
    vec3 p = cell / 16.0;
    for (uint octave = 0u; octave < 4u; ++octave)
    {
        noise += amplitude * smokeValueNoise(p, u_seed + octave);
        p *= 2.0;
        amplitude *= 0.5;
    }
    noise /= 0.9375;

    // An ellipsoid that ends 10 % inside the box's faces: 1 at the centre, 0 at its surface.
    const vec3 c = (cell / vec3(u_cells) * 2.0 - 1.0) * 1.1;
    const float shape = 1.0 - dot(c, c);
    const float density = clamp(shape * 1.4 - 0.4 + (noise - 0.5) * 1.2, 0.0, 1.0) * smoothstep(0.0, 0.15, shape);
    imageStore(u_out, ivec3(id), vec4(density, 0.0, 0.0, 0.0));
}
