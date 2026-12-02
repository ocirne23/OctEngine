#version 460

// Cloud temporal accumulation (half res): reprojects last frame's accumulated clouds to this frame's march and blends.
// The reprojection point is the transmittance-weighted cloud distance, moved back by this frame's wind displacement.
// The history is rejected when its cloud distance lies outside the neighbourhood's range (a disocclusion) and clamped
// to the neighbourhood (camera motion through the medium has parallax at every depth, which one distance cannot follow).
//
// CLOUD_CHECKERBOARD: the march covered only this frame's parity ((x + y + frame) even). The parity flips every frame,
// and so does the frame slot, so only this frame's parity of this slot's march images is valid:
//  - a marched pixel: itself; its neighbourhood = its 4 diagonals (the same parity);
//  - the other pixels: the current value = the 4 side neighbours (marched this frame), the history = last frame's
//    march AT this pixel; the march limit from the scene depth.
//
// TREE_TEMPORAL (TreeVolumePipeline's instance): the same pass over the FAR-TREE march (tree_volume_march.cs): no wind;
// the history weight and the max distance from the push constant, the scale (TREE_TEMPORAL_SCALE: 1 = full res, 2 =
// half res) and the checkerboard (TREE_TEMPORAL_CHECKER) baked. u_outMeanDistance only at full res (at half res the
// upsample writes the full-res pair).
//
// SMOKE_TEMPORAL (SmokePipeline's instance): the same pass over the smoke march (smoke_march.cs.glsl): half res, no
// checkerboard, no wind (the reprojection does not follow the smoke's own motion); the history weight and the spatial
// mean's share are the smoke's own (u_smoke_temporalBlend / u_smoke_spatialFilter).

layout (local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

#if defined(TREE_TEMPORAL) || defined(SMOKE_TEMPORAL)
#undef CLOUD_CHECKERBOARD // the preamble's cloud toggles do not apply
#undef CLOUD_DEBUG_MODE
#endif
#ifndef CLOUD_DEBUG_MODE
#define CLOUD_DEBUG_MODE 0 // baked by the preamble while the clouds are on ("Sky/Clouds/Quality/Debug mode")
#endif

#include "shared.inc.glsl"

layout (binding = 1) uniform sampler2D u_curColor;
layout (binding = 2) uniform sampler2D u_curDepth;
layout (binding = 3) uniform sampler2D u_histColor;
layout (binding = 4) uniform sampler2D u_histDepth;
layout (binding = 5, rgba16f) uniform writeonly image2D u_outColor;
layout (binding = 6, rgba16f) uniform writeonly image2D u_outDepth;
layout (binding = 7) uniform sampler2D u_sceneDepth; // the checkerboard's unmarched pixels: their march limit
#ifdef TREE_TEMPORAL
// The fog apply's tree layer depth (m), as the march alone writes it (u_outDepth is the next frame's history).
layout (binding = 8, r16f) uniform writeonly image2D u_outMeanDistance;
#endif

// The neighbourhood takes only the neighbours whose march LIMIT (log2) is within this of the pixel's own: at a silhouette
// a texel over the near surface holds "no cloud" (its march stopped under the clouds), and in a sky texel's range it let
// the history fade to clear sky - a sky-coloured outline around every object.
const float LIMIT_MATCH = 0.15;

#ifdef TREE_TEMPORAL
// TreeVolumePipeline's TemporalPush (pc_vol_rMax, the march's max distance: lockable).
#include "push.generated.glsl"
#define u_viewIndex pc_viewIndex
#define u_width pc_width
#define u_height pc_height
#define u_historyWeight 0.0 // the far trees keep no history: this pass only reconstructs (half res, the pixel skip)
#define TT_SPATIAL 0.0      // ... and no spatial mean
#define TT_REJECTED_MEAN false
#elif defined(SMOKE_TEMPORAL)
layout (push_constant) uniform SmokeTemporalPC
{
    uint u_viewIndex;
    uint u_width;
    uint u_height;
};
#define u_historyWeight u_smoke_temporalBlend
#define TT_SPATIAL u_smoke_spatialFilter
#define TT_REJECTED_MEAN true
#else
// THE SPATIAL MEAN (the clouds): a marched pixel's value and its matching neighbours' (the same ones as its clamp range).
// "Spatial filter" blends the current value toward it before the history blend, and a pixel whose history is REJECTED
// takes it whole: with its raw value, a rejected pixel was one jittered sample between settled ones - speckles on every
// near cloud edge (thin cloud at many distances: the history test fails per pixel). With the lattice jitter
// (cloud_raymarch.inc.glsl cloudJitter) the pixel and its neighbours are the step's equal parts: their mean is settled.
#define TT_SPATIAL u_clouds_spatialFilter
#define TT_REJECTED_MEAN true
layout (push_constant) uniform CloudPC
{
    uint u_viewIndex;
    uint u_width;
    uint u_height;
    uint u_pad;
};
#endif

#ifndef TREE_TEMPORAL_SCALE
#define TREE_TEMPORAL_SCALE 1
#endif
#ifndef TREE_TEMPORAL_CHECKER
#define TREE_TEMPORAL_CHECKER 0
#endif
#if defined(TREE_TEMPORAL)
#define TT_CHECKER (TREE_TEMPORAL_CHECKER != 0)
#define TT_SCALE TREE_TEMPORAL_SCALE
#define TT_MAX_DIST pc_vol_rMax
#elif defined(CLOUD_CHECKERBOARD)
#define TT_CHECKER true
#define TT_SCALE 2
#define TT_MAX_DIST u_clouds_maxDistance
#else
#define TT_CHECKER false
#define TT_SCALE 2
#define TT_MAX_DIST u_clouds_maxDistance
#endif

void main()
{
    const ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (px.x >= int(u_width) || px.y >= int(u_height))
        return;
    g_viewIndex = int(u_viewIndex);

    const ivec2 last = ivec2(u_width, u_height) - 1;
    const vec2 uv = (vec2(px * TT_SCALE) + 0.5 * float(TT_SCALE)) * u_screenSize.zw; // the block's centre
    const vec2 uvJ = uv - taaJitterUv(u_taaJitter.xy);

    vec4 cur;
    vec4 curDepth;
    vec4 lo, hi;
    vec4 meanSum = vec4(0.0); // the matching neighbours' sum and count (the spatial mean; a fill pixel's value is one already)
    float meanCount = 0.0;
    // The neighbourhood's range of weighted cloud distance (log2), for the history test.
    float dLo = 1e30, dHi = -1e30;
    // A checkerboard fill pixel whose limit matches NO side neighbour (a thin occluder or a gap in one, e.g. a leaf
    // against the clouds): its current value comes from the wrong surface, so the history is taken unclamped.
    bool isolated = false;
    if (TT_CHECKER && ((px.x + px.y + int(u_frameIndex)) & 1) == 0)
    {
        cur = texelFetch(u_curColor, px, 0);
        curDepth = texelFetch(u_curDepth, px, 0);
        lo = cur;
        hi = cur;
        dLo = curDepth.y;
        dHi = curDepth.y;
        for (int i = 0; i < 4; ++i) // the diagonals: the same parity, marched this frame
        {
            const ivec2 q = clamp(px + ivec2((i & 1) * 2 - 1, (i >> 1) * 2 - 1), ivec2(0), last);
            const vec4 d = texelFetch(u_curDepth, q, 0);
            if (abs(d.z - curDepth.z) >= LIMIT_MATCH)
                continue;
            const vec4 n = texelFetch(u_curColor, q, 0);
            lo = min(lo, n);
            hi = max(hi, n);
            dLo = min(dLo, d.y);
            dHi = max(dHi, d.y);
            meanSum += n;
            meanCount += 1.0;
        }
    }
    else if (TT_CHECKER)
    {
        // The 4 side neighbours (marched this frame), weighted by how well their march LIMIT matches this pixel's own
        // (from the scene depth): their average is the current value, their nearest front and mean weighted distance
        // its depth. Weighted, so a neighbour over a near surface ("no cloud") does not leak into a sky texel. The front
        // comes only from neighbours that HOLD cloud: an empty march stores its own limit as the front, and the
        // upsample would then let the sky neighbours' cloud onto the near surface.
        const ivec2 full = px * TT_SCALE;
        const ivec2 lastFull = textureSize(u_sceneDepth, 0) - 1;
        const ivec2 corner = ivec2(TT_SCALE - 1); // the block's far corner (the same texel at full res)
        const float depth = min(min(texelFetch(u_sceneDepth, min(full, lastFull), 0).r, texelFetch(u_sceneDepth, min(full + ivec2(corner.x, 0), lastFull), 0).r),
                                min(texelFetch(u_sceneDepth, min(full + ivec2(0, corner.y), lastFull), 0).r, texelFetch(u_sceneDepth, min(full + corner, lastFull), 0).r));
        const float maxDist = TT_MAX_DIST;
        const float limit = depth > 0.0 ? min(length(viewRelFromDepth(uvJ, depth)), maxDist) : maxDist;
        const float logLimit = log2(max(limit, 1.0));

        cur = vec4(0.0);
        float wSum = 0.0;
        float front = 1e30;
        float frontAny = 1e30;
        float weighted = 0.0;
        bool matched = false;
        // The clamp range in the same pass: the matching neighbours only (the current value joins after the loop).
        lo = vec4(1e30);
        hi = vec4(-1e30);
        for (int i = 0; i < 4; ++i)
        {
            const ivec2 o = i < 2 ? ivec2(i * 2 - 1, 0) : ivec2(0, i * 2 - 5);
            const ivec2 q = clamp(px + o, ivec2(0), last);
            const vec4 n = texelFetch(u_curColor, q, 0);
            const vec4 d = texelFetch(u_curDepth, q, 0);
            const float w = 1.0 / (1.0 + 16.0 * abs(d.z - logLimit));
            cur += n * w;
            weighted += d.y * w;
            wSum += w;
            const bool match = abs(d.z - logLimit) < LIMIT_MATCH;
            if (match)
            {
                matched = true;
                lo = min(lo, n);
                hi = max(hi, n);
                dLo = min(dLo, d.y);
                dHi = max(dHi, d.y);
            }
            if (n.a < 0.999)
            {
                frontAny = min(frontAny, d.x);
                if (match)
                    front = min(front, d.x);
            }
        }

        const float invW = 1.0 / wSum;
        cur *= invW;
        isolated = !matched;
        // Isolated: the neighbours' cloud keeps its OWN front, unclamped - behind this pixel's surface it stays behind
        // it, and the upsample drops it there (clamped to the limit, it was drawn ON the leaf).
        const float curFront = isolated ? (frontAny < 1e29 ? frontAny : logLimit) : min(front, logLimit);
        curDepth = vec4(curFront, min(weighted * invW, logLimit), logLimit, 0.0);
        lo = min(lo, cur);
        hi = max(hi, cur);
        dLo = min(dLo, curDepth.y);
        dHi = max(dHi, curDepth.y);
    }
    else
    {
        cur = texelFetch(u_curColor, px, 0);
        curDepth = texelFetch(u_curDepth, px, 0);
        lo = cur;
        hi = cur;
        dLo = curDepth.y;
        dHi = curDepth.y;
        for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && y == 0)
                continue;
            const ivec2 q = clamp(px + ivec2(x, y), ivec2(0), last);
            const vec4 d = texelFetch(u_curDepth, q, 0);
            if (abs(d.z - curDepth.z) >= LIMIT_MATCH)
                continue;
            const vec4 n = texelFetch(u_curColor, q, 0);
            lo = min(lo, n);
            hi = max(hi, n);
            dLo = min(dLo, d.y);
            dHi = max(dHi, d.y);
            meanSum += n;
            meanCount += 1.0;
        }
    }
    // Equal weights: with the lattice jitter the pixel and its neighbours are the step's equal parts.
    const vec4 curMean = (meanSum + cur) / (meanCount + 1.0);
    cur = mix(cur, curMean, TT_SPATIAL);

    const vec3 dir = normalize(viewRelFromDepth(uvJ, 1.0));
    const float tCloud = exp2(curDepth.y);
#if defined(TREE_TEMPORAL) || defined(SMOKE_TEMPORAL)
    const vec3 prevWorld = u_viewPos + dir * tCloud; // trees do not move; the smoke's motion is not followed
#else
    const vec3 prevWorld = u_viewPos + dir * tCloud - u_clouds_windStep;
#endif
    float clipW;
    // Last frame marched the direction of (texel uv - ITS jitter), so the texel holding this point sits at the unjittered
    // projection + last frame's jitter.
    const vec2 prevUv = prevScreenUV(prevWorld, clipW) + taaJitterUv(u_taaJitter.zw);
    const vec2 prevVp = (prevUv - u_viewportRect.xy) * u_viewportInvSize;
    bool valid = clipW > 0.0 && all(greaterThanEqual(prevVp, vec2(0.0))) && all(lessThanEqual(prevVp, vec2(1.0)));

    vec4 result = TT_REJECTED_MEAN ? curMean : cur;
    if (valid)
    {
        vec4 hist = textureLod(u_histColor, prevUv, 0.0);
        const vec4 histDepth = textureLod(u_histDepth, prevUv, 0.0);
        // Rejected when the history's cloud distance lies OUTSIDE this frame's neighbourhood range (padded 0.2 in log2),
        // unless neither frame saw cloud there. Not a per-pixel test: a ray flat through the layer passes clouds at very
        // different distances, so its one weighted distance jumps with the step jitter. And the history's MARCH LIMIT
        // must match this frame's: at a silhouette the bilinear history fetch pulls in part of the sky neighbour's
        // cloud, and the feedback built a cloud-coloured outline on every edge.
        valid = (isolated || (histDepth.y >= dLo - 0.2 && histDepth.y <= dHi + 0.2) || (cur.a > 0.995 && hist.a > 0.995))
             && abs(histDepth.z - curDepth.z) < LIMIT_MATCH;
        if (valid && isolated)
        {
            // Last frame MARCHED this pixel (the parity flips): its history is the only value from this surface.
            result = hist;
        }
        else if (valid)
        {
            const vec4 pad = (hi - lo) * 0.1 + vec4(0.002);
            hist = clamp(hist, lo - pad, hi + pad);
#if defined(TREE_TEMPORAL) || defined(SMOKE_TEMPORAL)
            result = mix(cur, hist, u_historyWeight);
#else
            result = mix(cur, hist, u_clouds_temporalBlend);
#endif
        }
    }
#if CLOUD_DEBUG_MODE == 3
    result = vec4(valid ? vec3(0.0, 0.3, 0.0) : vec3(0.6, 0.0, 0.0), 0.0);
#endif

    imageStore(u_outColor, px, result);
    imageStore(u_outDepth, px, curDepth);
#if defined(TREE_TEMPORAL) && TREE_TEMPORAL_SCALE == 1
    imageStore(u_outMeanDistance, px, vec4(exp2(curDepth.y)));
#endif
}
