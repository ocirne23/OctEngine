// Value noise for the smoke passes (smoke_sim.cs.glsl, ground_fog.inc.glsl). Requires mathutils.inc.glsl (pcg3d).

#ifndef SMOKE_NOISE_INC_GLSL
#define SMOKE_NOISE_INC_GLSL

float smokeHash(ivec3 c, uint seed)
{
    return float(pcg3d(uvec3(c) + seed * uvec3(157u, 311u, 541u)).x) * (1.0 / 4294967295.0);
}

// Value noise in [0, 1] of p in lattice units.
float smokeValueNoise(vec3 p, uint seed)
{
    const ivec3 i = ivec3(floor(p));
    const vec3 f = p - vec3(i);
    const vec3 u = f * f * (3.0 - 2.0 * f);
    float n[8];
    for (int k = 0; k < 8; ++k)
        n[k] = smokeHash(i + ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1), seed);
    const float x0 = mix(n[0], n[1], u.x), x1 = mix(n[2], n[3], u.x);
    const float x2 = mix(n[4], n[5], u.x), x3 = mix(n[6], n[7], u.x);
    return mix(mix(x0, x1, u.y), mix(x2, x3, u.y), u.z);
}

#endif
