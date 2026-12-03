#version 460

// THE WAKE FIELD's step (OceanSimulationPipeline, beside the column FFT; Docs/Context/Procedural/Ocean.md "The wake field"):
// what the frame's disturbers (Renderer::addDisturber: bodies in the water) do to the water surface. One invocation per
// texel per level (z = level) of OCEAN_WAKE_LEVELS windows around the scene focus, in WORLD x / z (level l's texel = the
// base x 4^l).
//   THE WAVES : per level a wave equation on (height, vertical velocity) with the level's OWN wave speed - a deep-water
//               wave a few texels long, or faster with a fast body in the window - so the levels are BANDS of
//               wavelengths and their SUM has short waves that go slowly and long ones that go fast.
//   THE BODIES: a stamp is a body's FOOTPRINT on the surface (a rounded rectangle) and how deep it reaches under it.
//               F(R) = that depth inside the footprint, with an edge R wide. A level takes F at its own softness less F at
//               the next level's (a band: the levels' sum is the sharpest F the windows hold at a point).
//                 - the DEPRESSION: the band of F x the stamp's `press` comes off the level's height (a hull's volume);
//                 - the SOURCE: the band of F at twice the softness, now less where the body was a step ago (its velocity),
//                   goes INTO the height: the water a moving body pushes aside piles up ahead of it and is missing behind
//                   it, and the wave equation carries both away - the bow wave and the wake.
//               A SPLASH is a one-shot dent with a ring (zero volume) in one level.
// Last frame's state is read from the other ping/pong layer at xy + shift (the whole texels the window moved). Written:
// the state, and the maps' wake layer (ocean_wake.inc.glsl: height, slope, churn), which the blit mips with the rest.
// The frame (constants, stamps, bins) is the slot's WakeFrame buffer, by device address: no UBO.
// EVERYTHING A TEXEL DOES NOT CHANGE IS WORKED OUT ON THE CPU (OceanSimulationPipeline::prepareWakeFrame): a stamp holds
// its amounts and its step, a level its factors. The CPU guarantees valid counts and indices: none is checked here.

layout (local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout (binding = 0, rgba16f) uniform restrict writeonly image2DArray u_maps; // mip 0 storage: the wake layers
layout (binding = 1, rg16f) uniform restrict image2DArray u_wake;             // ping/pong: layer = level * 2 + (0 | 1)

#define OCEAN_WAKE_LAYER (3 * OCEAN_CASCADES + OCEAN_FOAM_LEVELS) // (ocean_wake.inc.glsl)

struct WakeStamp // RendererVKLayout::WakeStamp
{
    vec2 centre;  // world x / z
    vec2 axis;    // (cos, sin) of its yaw
    vec2 core;    // the footprint's half extents less its corners' radius
    float corner; // the corners' radius (a splash: 1 / its radius squared)
    float inr2;   // the smaller half extent, squared (the volume rule)
    vec2 back;    // its velocity x dt in the footprint's own axes (m): the way to where it was a step ago
    float press;  // m: the depression at its middle (a splash: its depth)
    float push;   // m: the water it pushes aside
    float hull;   // 0..1: a hull (no foam under it)
    uint kind;    // 0 = a body, 1 = a splash
    float pad0, pad1;
};
struct WakeLevel // RendererVKLayout::WakeLevel
{
    vec4 originShift; // xy = the window's min corner (world), zw = the whole texels it moved since the state was written
    vec4 wave;        // x = the texel (m), y = wave speed^2 x dt / texel^2, z = the share of the velocity kept this step, w = 0.5 / texel
    vec4 soft;        // R = the level's finest softness (m): x = 1 / (2 R), y = 0.1 R^2, z = 1 with a next level (0: the coarsest), w = the widest softness it reads
};
layout (buffer_reference, scalar, buffer_reference_align = 16) readonly buffer WakeFrame // RendererVKLayout::WakeFrame
{
    vec4 params;  // x = 0 idle / 1 a step / 2 a hold, y = dt, z = 1 / the max height squared, w = the share kept per step at the window's edge
    vec4 params2; // x = the foam per m of water pushed up this step, y = the foam's slope threshold
    WakeLevel levels[OCEAN_WAKE_LEVELS];
    WakeStamp stamps[MAX_WAKE_STAMPS];
    uint bins[]; // level-major, row-major: OCEAN_WAKE_TILE_WORDS uints per bin = its stamp count, then its stamps
};

layout (push_constant) uniform WakePC
{
    uvec2 u_frame;     // WakeFrame
    uint u_writeLayer; // write this slot, read the other
};

#define WAKE_EDGE_TEXELS 24.0 // the window's outer band that takes the waves away (no reflection at its edge)

// Last frame's (height, velocity) at a texel of the state's grid. NO RANGE TEST: a step writes 0 to the window's outermost
// texels (the edge band's end), so a clamped coordinate reads the rest state a texel outside the grid must have.
vec2 loadPrev(int layer, ivec2 xy)
{
    return imageLoad(u_wake, ivec3(clamp(xy, ivec2(0), ivec2(OCEAN_FFT_SIZE - 1)), layer)).xy;
}

// A footprint's coverage at signed distance sd with an edge R wide (1 inside, 0 outside); inv = 1 / (2 R).
float footprintCover(float sd, float inv)
{
    const float t = clamp(sd * inv + 0.5, 0.0, 1.0);
    return 1.0 - t * t * (3.0 - 2.0 * t);
}

void main()
{
    WakeFrame frame = WakeFrame(u_frame); // a reference cannot be const
    const float mode = frame.params.x;
    if (mode < 0.5)
        return; // idle: no wake, the readers take no tap
    const ivec2 xy = ivec2(gl_GlobalInvocationID.xy);
    const int level = int(gl_GlobalInvocationID.z);
    if (mode > 1.5)
    {
        // A HOLD (the sim clock stands): the state moves to this slot as it is, so the next step reads it there. The maps'
        // layer keeps the last step's result.
        imageStore(u_wake, ivec3(xy, level * 2 + int(u_writeLayer)),
            vec4(loadPrev(level * 2 + int(1u - u_writeLayer), xy + ivec2(frame.levels[level].originShift.zw)), 0.0, 0.0));
        return;
    }

    // ---- The bodies over this texel: the bin's stamps. FIRST, before any load of the state: only the sums below stay
    // live across the loop. Per softness the LARGEST footprint (the stamps of one hull overlap: a sum would count the
    // overlap twice). The softnesses are R, 2 R (this level's depression and source) and 4 R, 8 R (the next level's). ----
    float pressOwn = 0.0, pressNext = 0.0; // the depression at this level's softness and at the next level's
    vec2 pressGrad = vec2(0.0);            // the band's slope, of the stamp that is the largest at this level's softness
    float nowOwn = 0.0, nowNext = 0.0, wasOwn = 0.0, wasNext = 0.0; // the water pushed aside: now, and a step ago
    float splash = 0.0;
    float hull = 0.0; // how much of the texel a HULL covers: no foam forms or stays there
    {
        const uvec2 tile = gl_GlobalInvocationID.xy / uint(OCEAN_WAKE_TILE);
        const uint bin = (gl_GlobalInvocationID.z * uint(OCEAN_WAKE_TILES * OCEAN_WAKE_TILES) + tile.y * uint(OCEAN_WAKE_TILES) + tile.x) * uint(OCEAN_WAKE_TILE_WORDS);
        const uint count = frame.bins[bin];
        const vec2 world = frame.levels[level].originShift.xy + (vec2(xy) + 0.5) * frame.levels[level].wave.x;
        for (uint i = 1u; i <= count; ++i)
        {
            const uint index = frame.bins[bin + i];
            const vec2 d = world - frame.stamps[index].centre;
            if (frame.stamps[index].kind != 0u)
            {
                // A SPLASH: a dent at the centre and a ring around it, of zero volume: -(1 - r^2) exp(-r^2).
                const float r2 = dot(d, d) * frame.stamps[index].corner;
                splash -= frame.stamps[index].press * (1.0 - r2) * exp(-r2);
                continue;
            }
            // The rounded rectangle's signed distance (< 0 inside), in the footprint's own axes: now, and WHERE THE BODY WAS
            // A STEP AGO (the same footprint, back along its velocity). Both EXACT: a first-order distance for the second
            // one (this one + its gradient along the way back) is wrong wherever the footprint curves, always to the same
            // side - a moving body then took water away under itself, step after step.
            const vec2 axis = frame.stamps[index].axis;
            const vec2 core = frame.stamps[index].core;
            const float corner = frame.stamps[index].corner;
            const vec2 local = vec2(d.x * axis.x - d.y * axis.y, d.x * axis.y + d.y * axis.x);
            const vec2 w = abs(local) - core;
            const float g = max(w.x, w.y);
            const vec2 q = max(w, 0.0);
            const float sd = (g > 0.0 ? length(q) : g) - corner;
            // A HULL's distance gradient (the depression's slope, below), AT ONCE: out of the nearest edge or corner,
            // turned to world x / z. Two values go on in place of the footprint's terms (its axes, the texel in them, the
            // corner's offsets).
            const float isHull = frame.stamps[index].hull;
            vec2 grad = vec2(0.0);
            if (isHull > 0.0)
            {
                grad = g > 0.0 ? normalize(q) : (w.x > w.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0));
                grad = vec2(local.x < 0.0 ? -grad.x : grad.x, local.y < 0.0 ? -grad.y : grad.y);
                grad = vec2(grad.x * axis.x + grad.y * axis.y, grad.y * axis.x - grad.x * axis.y);
            }
            const vec2 wWas = abs(local + frame.stamps[index].back) - core;
            const float gWas = max(wWas.x, wWas.y);
            const float sdWas = (gWas > 0.0 ? length(max(wWas, 0.0)) : gWas) - corner;
            const vec4 soft = frame.levels[level].soft;
            if (min(sd, sdWas) >= soft.w)
                continue; // outside its widest edge, now and a step ago: nothing of it here

            // The volume rule of a footprint drawn with an edge R wide: a body much smaller than R has the share
            // (inradius / R)^2 of the disc it would spread into, to a constant: q / (q + 0.1), q = inradius^2 / R^2.
            const float inr2 = frame.stamps[index].inr2;
            if (isHull > 0.0) // the depression, its slope, and no foam under it
            {
                const float press = frame.stamps[index].press;
                const float vOwn = press * inr2 / (inr2 + soft.y);
                const float tOwn = clamp(sd * soft.x + 0.5, 0.0, 1.0);
                const float cOwn = 1.0 - tOwn * tOwn * (3.0 - 2.0 * tOwn);
                const float fOwn = vOwn * cOwn;
                float slope = vOwn * tOwn * (1.0 - tOwn) * soft.x; // -(d F / d sd) / 6
                hull = max(hull, cOwn * isHull);
                if (soft.z > 0.5)
                {
                    const float vNext = press * inr2 / (inr2 + 16.0 * soft.y);
                    const float tNext = clamp(sd * (0.25 * soft.x) + 0.5, 0.0, 1.0);
                    pressNext = max(pressNext, vNext * (1.0 - tNext * tNext * (3.0 - 2.0 * tNext)));
                    slope -= vNext * tNext * (1.0 - tNext) * (0.25 * soft.x);
                }
                if (fOwn > pressOwn)
                {
                    pressOwn = fOwn;
                    pressGrad = grad * (-6.0 * slope);
                }
            }
            // The water pushed aside, now and a step ago. (Tried the step-ago half before the hull's block, so its
            // distance was done sooner: one register more.)
            const float push = frame.stamps[index].push;
            {
                const float v = push * inr2 / (inr2 + 4.0 * soft.y);
                nowOwn = max(nowOwn, v * footprintCover(sd, 0.5 * soft.x));
                wasOwn = max(wasOwn, v * footprintCover(sdWas, 0.5 * soft.x));
            }
            if (soft.z > 0.5) // the next level's share comes off (the coarsest level keeps all of its own)
            {
                const float v = push * inr2 / (inr2 + 64.0 * soft.y);
                nowNext = max(nowNext, v * footprintCover(sd, 0.125 * soft.x));
                wasNext = max(wasNext, v * footprintCover(sdWas, 0.125 * soft.x));
            }
        }
    }
    const float source = (nowOwn - nowNext) - (wasOwn - wasNext);

    // ---- The wave equation (symplectic Euler: the velocity from the last heights, then the height from it) ----
    const vec4 wave = frame.levels[level].wave;
    const int readLayer = level * 2 + int(1u - u_writeLayer);
    const ivec2 prevXY = xy + ivec2(frame.levels[level].originShift.zw);
    const vec2 prev = loadPrev(readLayer, prevXY);
    const float hl = loadPrev(readLayer, prevXY + ivec2(-1, 0)).x;
    const float hr = loadPrev(readLayer, prevXY + ivec2(1, 0)).x;
    const float hd = loadPrev(readLayer, prevXY + ivec2(0, -1)).x;
    const float hu = loadPrev(readLayer, prevXY + ivec2(0, 1)).x;
    float v = (prev.y + wave.y * (hl + hr + hd + hu - 4.0 * prev.x)) * wave.z;
    float h = prev.x + frame.params.y * v + source + splash;
    // A soft limit (h / sqrt(1 + (h / max)^2)): a fast hull must not pile the water up without end.
    h *= inversesqrt(1.0 + h * h * frame.params.z);
    // The window's edge takes the waves away: no reflection, and nothing to cut off where the readers fade the level out.
    // The outermost texels are 0: loadPrev's rest state.
    const ivec2 toEdge = min(xy, ivec2(OCEAN_FFT_SIZE - 1) - xy);
    const float edge = min(float(min(toEdge.x, toEdge.y)) * (1.0 / WAKE_EDGE_TEXELS), 1.0);
    const float keep = edge <= 0.0 ? 0.0 : mix(frame.params.w, 1.0, edge);
    h *= keep;
    v *= keep;
    imageStore(u_wake, ivec3(xy, level * 2 + int(u_writeLayer)), vec4(h, v, 0.0, 0.0));

    // ---- The maps' layer: what the readers add to the water surface ----
    // The waves' slope from the last heights (a step old: the new neighbours are other invocations').
    const vec2 waveSlope = vec2(hr - hl, hu - hd) * (wave.w * keep);
    // THE CHURN (ocean_foam.cs.glsl): > 0 = foam it leaves in the foam field, < 0 = the share of the foam there that goes.
    //   - the water a body pushes UP (the bow's side of it) per second, and a third of that where the water falls back
    //     behind it (the stern's side: little white, the rest shows as the bubble cloud);
    //   - the CREST of a steep wave front (the bow wave near the hull);
    //   - none under a hull, and what was there GOES: the foam a bow makes ahead of itself is then not carried through
    //     the hull to come out behind it as a white band as wide as the ship.
    float churn = max(source, -0.3 * source) * frame.params2.x;
    churn += clamp((length(waveSlope) - frame.params2.y) * 2.0, 0.0, 1.0) * clamp(h * 4.0, 0.0, 1.0);
    const float open = 1.0 - hull;
    churn = min(churn, 1.0) * open * open - hull;
    imageStore(u_maps, ivec3(xy, OCEAN_WAKE_LAYER + level), vec4(h - (pressOwn - pressNext), waveSlope - pressGrad, churn));
}
