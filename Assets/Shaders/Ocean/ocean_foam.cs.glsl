#version 460

// FFT ocean, step 4: the WORLD-SPACE FOAM FIELD (ocean_foam_field.inc.glsl: the levels, the drifted rest coordinates, what
// the amount draws). One invocation per texel per level (z = level):
//   foam = max(foam_prev * "Foam decay", instant) - no spread: it keeps the crest's shape
// Injected by the SAME oceanInstantFoam the water shader draws its crest foam with, at the texel's REST position, with
// every cascade mip-filtered to this level's texel footprint.
// Last frame's state is read from the ping/pong image at xy + shift (u_ocean_foamLevels[l].zw: whole texels the level's
// origin moved since last frame). Written to the ping/pong layer AND the maps' foam layer (the blit builds its mips).

#include "ubo.inc.glsl"
#define OCEAN_MAPS_BINDING 3
#include "ocean_wave.inc.glsl" // oceanInstantFoam + the maps sampler (binding 3 here)
#include "ocean_foam_field.inc.glsl"
#include "ocean_wake.inc.glsl" // the wake's churn (the maps sampler is this pass's own: binding 3)

layout (local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout (binding = 1, rgba16f) uniform image2DArray u_maps; // mip 0 storage: write the foam layers
layout (binding = 2, r16f) uniform image2DArray u_foam;    // ping/pong: layer = level * 2 + (0 | 1)

layout (push_constant) uniform FoamPC { uint u_writeLayer; }; // write this slot, read the other

// Last frame's amount of a level at a texel of LAST frame's grid; 0 outside it.
float loadPrev(int level, ivec2 xy)
{
    if (any(lessThan(xy, ivec2(0))) || any(greaterThanEqual(xy, ivec2(OCEAN_FFT_SIZE))))
        return 0.0;
    return imageLoad(u_foam, ivec3(xy, level * 2 + int(1u - u_writeLayer))).x;
}

// Last frame's amount of a level at drifted coordinate q, bilinear. Its last-frame origin = this frame's - the shift.
float samplePrev(int level, vec2 q)
{
    const float texel = oceanFoamTexel(level);
    const vec2 prevOrigin = u_ocean_foamLevels[level].xy - u_ocean_foamLevels[level].zw * texel;
    const vec2 st = (q - prevOrigin) / texel - 0.5;
    const ivec2 i = ivec2(floor(st));
    const vec2 f = st - vec2(i);
    return mix(mix(loadPrev(level, i), loadPrev(level, i + ivec2(1, 0)), f.x),
               mix(loadPrev(level, i + ivec2(0, 1)), loadPrev(level, i + ivec2(1, 1)), f.x), f.y);
}

void main()
{
    const ivec2 xy = ivec2(gl_GlobalInvocationID.xy);
    const int level = int(gl_GlobalInvocationID.z);
    const float N = float(OCEAN_FFT_SIZE);
    const float chop = u_ocean_choppiness;
    const float texel = oceanFoamTexel(level);

    // This texel's rest position: its drifted coordinate plus the drift.
    const vec2 restXZ = u_ocean_foamLevels[level].xy + (vec2(xy) + 0.5) * texel + u_ocean_foamDrift;

    // THE WAKE'S CHURN (ocean_wake.cs.glsl: the water a body pushes up, a steep wave front's crest) leaves foam like a
    // breaking crest: the same field, so it sticks to the water, drifts and decays as the waves' foam does. At most
    // "Ocean/Wake/Foam" of it: less than a breaking crest's, so it is gone sooner. A NEGATIVE churn is a hull: the foam
    // under it goes. The wake is in WORLD x / z; the rest position is within a wave's choppy offset of it.
    // Read FIRST: one value stays live across the cascades' taps, and the walk of the wake's levels holds nothing of them.
    float churn = 0.0;
    if (u_ocean_wakeActive > 0.0)
        churn = oceanWakeAt(restXZ, texel).w;

    vec4 fold = vec4(0.0); // the cascades' (dDx/dx, dDz/dz, dDx/dz, accel): one tap each
    for (int c = 0; c < OCEAN_CASCADES; ++c)
    {
        const float Lc = u_ocean_cascadeSizes[c];
        const float lod = max(log2(texel * N / Lc), 0.0); // texel footprint match: cascade texel -> field texel
        fold += textureLod(u_oceanMaps, vec3(restXZ / Lc, float(2 * OCEAN_CASCADES + c)), lod);
    }
    const float jxx = 1.0 + chop * fold.x;
    const float jzz = 1.0 + chop * fold.y;
    const float jxz = chop * fold.z;
    const float hullKeep = clamp(1.0 + churn, 0.0, 1.0);
    const float instant = max(oceanInstantFoam(jxx * jzz - jxz * jxz, fold.w), min(churn, 1.0) * u_ocean_wakeFoam) * hullKeep;

    // A texel that SCROLLED IN (outside last frame's grid) starts from the next coarser level's last-frame state there,
    // not empty: that level has covered this water for a while, so no emptier band trails the moving camera (softer, a
    // 4x4 average). The outermost level starts empty (it fades out anyway). Reading the other slot of any level is safe:
    // this dispatch writes only its own.
    const ivec2 prevXY = xy + ivec2(u_ocean_foamLevels[level].zw);
    float prev;
    if (all(greaterThanEqual(prevXY, ivec2(0))) && all(lessThan(prevXY, ivec2(OCEAN_FFT_SIZE))))
        prev = loadPrev(level, prevXY);
    else if (level + 1 < OCEAN_FOAM_LEVELS)
        prev = samplePrev(level + 1, u_ocean_foamLevels[level].xy + (vec2(xy) + 0.5) * texel);
    else
        prev = 0.0;

    const float foam = max(prev * (u_ocean_foamDecay * hullKeep), instant);
    imageStore(u_foam, ivec3(xy, level * 2 + int(u_writeLayer)), vec4(foam));
    imageStore(u_maps, ivec3(xy, OCEAN_FOAM_LAYER + level), vec4(foam, 0.0, 0.0, 0.0));
}
