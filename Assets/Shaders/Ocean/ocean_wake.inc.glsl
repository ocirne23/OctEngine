#ifndef OCEAN_WAKE_INC_GLSL
#define OCEAN_WAKE_INC_GLSL

// THE WAKE FIELD's readers (ocean_wake.cs.glsl writes it; Docs/Context/Procedural/Ocean.md "The wake field"): what the
// bodies in the water do to its surface - their waves, and a hull's depression. OCEAN_WAKE_LEVELS windows around the scene
// focus in WORLD x / z, the ocean maps' layers after the foam field's (OCEAN_WAKE_LAYER + level, mipped with the rest):
//   x = the height to ADD to the water surface (m), yz = its slope (d/dx, d/dz), w = the churn (the foam field's injection)
// Each level is a BAND: the surface takes their SUM. A level fades out over its window's outer part (its simulation takes
// the waves away there), and a level whose texels are far under the footprint (64 of them) is not read (its band is below
// the sample).
// Requires ubo.inc.glsl. The includer names the maps sampler first (OCEAN_WAKE_MAPS; default u_oceanMaps).
// EXPLICIT LOD: safe in non-uniform control flow. The caller tests u_ocean_wakeActive > 0.0 (no wake: no tap).

#ifndef OCEAN_WAKE_MAPS
#define OCEAN_WAKE_MAPS u_oceanMaps
#endif
#define OCEAN_WAKE_LAYER (3 * OCEAN_CASCADES + OCEAN_FOAM_LEVELS)

// (height, slope x, slope z, churn) at a world x / z; footprint = the world size of the sample (a vertex's cell, a pixel).
// COARSEST LEVEL FIRST, and the walk ENDS at the first level that gives nothing: the windows are nested (a point outside
// one is outside every finer one), and a sample too wide for a level's texels is too wide for every finer level's. So water
// outside the wake costs one window test, and a wide sample skips the fine levels' taps.
vec4 oceanWakeAt(vec2 worldXZ, float footprint)
{
    vec4 sum = vec4(0.0);
    const float lodBase = log2(footprint);
    for (int level = OCEAN_WAKE_LEVELS - 1; level >= 0; --level)
    {
        const vec4 window = u_ocean_wakeLevels[level]; // xy = its min corner, z = 1 / its size, w = log2 of its texel (m)
        const vec2 uv = (worldXZ - window.xy) * window.z;
        const vec2 edge = abs(uv - 0.5);
        const float weight = (0.48 - max(edge.x, edge.y)) * (1.0 / 0.06); // 1 inside 0.42 of the window, 0 from 0.48 on
        const float lod = lodBase - window.w;
        if (weight <= 0.0 || lod > 6.0)
            break;
        sum += textureLod(OCEAN_WAKE_MAPS, vec3(uv, float(OCEAN_WAKE_LAYER + level)), max(lod, 0.0)) * min(weight, 1.0);
    }
    return sum * u_ocean_wakeActive;
}

#endif
