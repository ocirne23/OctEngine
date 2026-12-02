// THE SMOKE CLIPMAP's lookup (SmokePipeline's table and density textures). The includer enables
// GL_EXT_nonuniform_qualifier and defines SMOKE_TABLE_BINDING (the table), SMOKE_VOLUMES_BINDING (the density textures,
// REPEAT) and MAX_SMOKE_VOLUMES.
//
// THE CASCADES are nested cubes around the camera, 0 = the finest; each has twice the cell of the one inside it and its
// own density texture (0..1, mips 0..3; mip 3 = one texel per brick). A point reads THE FINEST CASCADE THAT HOLDS IT,
// faded to the next coarser one over the outer SMOKE_BLEND_CELLS cells of its box (the two hold the same smoke there:
// the simulation copies the finer cascade into the coarser one). The coarsest cascade's own density goes to 0 at its
// faces: the smoke ends there.
// A texture is TOROIDAL: its uvw of a point = the box uvw + the cascade's wrap.

#ifndef SMOKE_CLIPMAP_INC_GLSL
#define SMOKE_CLIPMAP_INC_GLSL

struct SmokeVolumeInfo // RendererVKLayout::SmokeVolumeInfo
{
    vec3 boxMin;
    float cellSize;
    vec3 invSize;
    float extinction;
    vec3 wrap;
    float pad;
};
layout (std430, binding = SMOKE_TABLE_BINDING) readonly buffer SmokeVolumes
{
    uint u_volumeCount; // the cascades
    float u_volumeCellsX, u_volumeCellsY, u_volumeCellsZ; // the cells per axis (every cascade's)
    SmokeVolumeInfo u_volumeInfos[];
};
layout (binding = SMOKE_VOLUMES_BINDING) uniform sampler3D u_volumes[MAX_SMOKE_VOLUMES]; // a cascade that does not exist holds a dummy

const float SMOKE_BRICK_MIP = 3.0;
const float SMOKE_BLEND_CELLS = 6.0;
const float SMOKE_END_CELLS = 4.0; // of the coarsest cascade: the smoke's fade to nothing at its faces

// The box uvw of p in cascade c (0..1 inside).
vec3 smokeBoxUvw(uint c, vec3 p)
{
    return (p - u_volumeInfos[c].boxMin) * u_volumeInfos[c].invSize;
}

bool smokeInBox(vec3 uvw)
{
    return all(greaterThanEqual(uvw, vec3(0.0))) && all(lessThanEqual(uvw, vec3(1.0)));
}

// Cascade c's own density at a box uvw, mip lod.
float smokeCascadeDensity(uint c, vec3 uvw, float lod)
{
    return textureLod(u_volumes[nonuniformEXT(c)], uvw + u_volumeInfos[c].wrap, lod).r;
}

// The cells from a box uvw to the nearest face of its box (< 0 outside; a box need not be a cube). Every cascade has the
// same cells per axis.
float smokeFaceCells(vec3 uvw)
{
    const vec3 edge = min(uvw, 1.0 - uvw) * vec3(u_volumeCellsX, u_volumeCellsY, u_volumeCellsZ);
    return min(min(edge.x, edge.y), edge.z);
}

// THE END OF THE SMOKE: how much of the coarsest cascade's density counts at its box uvw - 0 at its faces, 1 from
// SMOKE_END_CELLS cells inside. The fade is HERE, in the readers, not in the texture: a fade written into the cells is
// smeared by every coarser mip (a brick mip's texel is 8 cells) and by the texture's repeat at the faces, so a reader at
// a coarse mip saw a band many cells wide with too little density.
float smokeEndWeight(vec3 uvw)
{
    return clamp(smokeFaceCells(uvw) * (1.0 / SMOKE_END_CELLS), 0.0, 1.0);
}

// The density (0..1) at p = box uvw `uvw` of cascade c, at cascade c's mip lod, with the fade to the coarser cascade
// (the coarsest: the end of the smoke).
float smokeDensity(uint c, vec3 p, vec3 uvw, float lod)
{
    float density = smokeCascadeDensity(c, uvw, lod);
    const float faceCells = smokeFaceCells(uvw);
    if (c + 1u == u_volumeCount)
        return density * clamp(faceCells * (1.0 / SMOKE_END_CELLS), 0.0, 1.0);
    if (faceCells < SMOKE_BLEND_CELLS)
    {
        // Half a texel inside the coarser box: this box may touch one of its faces (the texture repeats past it). The
        // coarser one's end weight too: a box that touches the coarsest cascade's face ends with it.
        const float coarseLod = max(lod - 1.0, 0.0);
        const vec3 inset = (0.5 * exp2(coarseLod)) / vec3(u_volumeCellsX, u_volumeCellsY, u_volumeCellsZ);
        const vec3 coarseUvw = clamp(smokeBoxUvw(c + 1u, p), inset, 1.0 - inset);
        float coarse = smokeCascadeDensity(c + 1u, coarseUvw, coarseLod);
        if (c + 2u == u_volumeCount)
            coarse *= smokeEndWeight(coarseUvw);
        density = mix(coarse, density, clamp(faceCells * (1.0 / SMOKE_BLEND_CELLS), 0.0, 1.0));
    }
    return density;
}

// How much of what lies at p the clipmap holds: 0 outside it, 1 inside, rising over the coarsest cascade's outer cells
// exactly as its density's end weight does. A medium that lives BOTH in the clipmap and outside it (the ground fog) is
// drawn from its own source x (1 - this), so the two sum to the whole at every point and every mip.
float smokeClipmapCover(vec3 p)
{
    if (u_volumeCount == 0u)
        return 0.0;
    return smokeEndWeight(smokeBoxUvw(u_volumeCount - 1u, p)); // 0 outside: the distances are negative
}

// The extinction (1/m) at any world point, as the mean over about `footprint` m: the finest cascade that holds it and
// whose brick (its coarsest mip's texel) is not smaller than the footprint - a wide sample reads a coarser cascade, which
// holds the same smoke. 0 outside the clipmap.
float smokeSigmaAt(vec3 p, float footprint)
{
    for (uint c = 0u; c < u_volumeCount; ++c)
    {
        if (c + 1u < u_volumeCount && footprint > u_volumeInfos[c].cellSize * 8.0)
            continue;
        const vec3 uvw = smokeBoxUvw(c, p);
        if (smokeInBox(uvw))
            return smokeDensity(c, p, uvw, clamp(log2(footprint / u_volumeInfos[c].cellSize), 0.0, SMOKE_BRICK_MIP)) * u_volumeInfos[c].extinction;
    }
    return 0.0;
}

#endif
