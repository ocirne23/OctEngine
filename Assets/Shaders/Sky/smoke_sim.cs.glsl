#version 460

// THE SMOKE SIMULATION of one volume (SmokePipeline::recordSim), one pass per SIM_PASS. Every field lives on the
// DENSITY's grid (one cell = one density cell). The velocity image holds xyz = the velocity (m/s, world axes) and
// w = THE TEMPERATURE (0 = the air's; what makes the smoke rise). One step:
//   0 ADVECT_VELOCITY : the velocity image advected by its own velocity (semi-Lagrangian) -> the first estimate.
//   1 FORCES          : the MacCormack correction of that estimate (below), then the forces: buoyancy (up x the
//                       temperature, down x the density's weight), the pull toward the wind, the turbulence (the curl
//                       of a noise potential: no divergence), the vorticity confinement (the small eddies keep their
//                       spin; only near smoke, and it makes no new maximum of the speed), the damping, THE DISTURBERS (spheres with a velocity: a moving body takes the air
//                       along); the temperature cools and takes the source's heat.
//   2 DIVERGENCE      : of pass 1's velocity.
//   3 JACOBI          : one iteration of the pressure solve (p = 0 outside the box: an open boundary).
//   4 PROJECT         : the velocity - the pressure gradient: the flow keeps its volume, so it goes AROUND a disturber
//                       and rolls up.
//   5 ADVECT_DENSITY  : the density advected by the new velocity -> the first estimate.
//   6 DENSITY         : its MacCormack correction, the decay, the source, and the fade to 0 at the box's faces (the
//                       outermost cells hold 0: the store's rule) - into a scratch image, copied back.
// THE MACCORMACK CORRECTION: a semi-Lagrangian step blurs (each step is a trilinear read). The estimate is carried BACK
// along the same velocity; its difference to the field before the step is the step's error, and half of it is added to
// the estimate. The result is limited to the range of the 8 cells the estimate was read from, so no new maximum or
// minimum appears. Fine eddies and wisps then last many steps in place of a few.
// Every pass: binding 0 / 1 / 4 = its inputs, binding 2 = its output, binding 3 = the ground map.
// THE GROUND (u_ground, smoke_ground.cs.glsl: the terrain's height above the box's floor per column) is SOLID: a cell
// under it holds no velocity, the cells just above it lose their velocity INTO the ground (the flow slides along the
// slope), the pressure solve takes a solid neighbour as a wall (the cell's own pressure: no gradient through it), and
// the density under it is 0.

layout (local_size_x = 4, local_size_y = 4, local_size_z = 4) in;

//                                               0: velocity   1: velocity   2: velocity  3: pressure    4: velocity   5: density   6: density
layout (binding = 0) uniform sampler3D u_inA; // (the field)   (before)
//                                               0: velocity   1: estimate   2: -         3: divergence  4: pressure   5: velocity  6: estimate
layout (binding = 1) uniform sampler3D u_inB;
//                                               0: -          1: density    2: -         3: -           4: -          5: -         6: velocity
layout (binding = 4) uniform sampler3D u_inC;
#if SIM_PASS == 0 || SIM_PASS == 1 || SIM_PASS == 4
layout (binding = 2, rgba16f) uniform writeonly image3D u_out;
#else
layout (binding = 2, r16f) uniform writeonly image3D u_out;
#endif
layout (binding = 3) uniform sampler2D u_ground; // m above the box's floor, one texel per column

struct SmokeDisturber // RendererVKLayout::SmokeDisturber
{
    vec3 pos;
    float radius;
    vec3 velocity;
    float strength; // 0..1: how much of the air inside takes the body's velocity
};
layout (buffer_reference, scalar, buffer_reference_align = 16) readonly buffer SmokeDisturberList { SmokeDisturber d[]; };

layout (push_constant) uniform SmokeSimPC
{
    vec4 u_box;        // xyz = the box's min corner (world), w = the cell size (m)
    vec4 u_wind;       // xyz = the wind (m/s), w = dt (s)
    vec4 u_source;     // xyz = the source's centre (world), w = its radius (m)
    vec4 u_forces;     // x = buoyancy (m/s2 at temperature 1), y = the pull toward the wind (0..1 this step), z = turbulence (m/s2), w = time (s)
    vec4 u_rates;      // x = the density kept this step (0..1), y = the source's density this step, z = the velocity kept this step, w = 1 / the turbulence size (1/m)
    vec4 u_extra;      // x = the vorticity confinement's strength, y = the smoke's weight (m/s2 down at density 1), z = the temperature kept this step, w = the source's heat this step
    uvec4 u_cells;     // xyz = the cells, w = the disturber count
    uvec2 u_disturbers; // SmokeDisturberList
};

#include "mathutils.inc.glsl"
#include "smoke_noise.inc.glsl"

const float FADE_CELLS = 3.0; // the density's fade to 0 at the faces

#if SIM_PASS == 1 || SIM_PASS == 6
// The corrected value of a field at a cell: now = the field before the step (u_inA), estimate = its semi-Lagrangian
// step (u_inB), move = the cell's displacement over the step (uvw). An estimate read from outside the box stays.
vec4 macCormack(vec4 now, vec4 estimate, vec3 uvw, vec3 move, ivec3 size)
{
    const vec3 from = uvw - move;
    if (any(lessThan(from, vec3(0.0))) || any(greaterThan(from, vec3(1.0))))
        return estimate;
    const vec4 corrected = estimate + 0.5 * (now - textureLod(u_inB, uvw + move, 0.0));
    const ivec3 base = ivec3(floor(from * vec3(size) - 0.5));
    vec4 lo = vec4(1e30), hi = vec4(-1e30);
    for (int k = 0; k < 8; ++k)
    {
        const vec4 t = texelFetch(u_inA, clamp(base + ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1), ivec3(0), size - 1), 0);
        lo = min(lo, t);
        hi = max(hi, t);
    }
    return clamp(corrected, lo, hi);
}

// The source's share (0..1) at a world position. A source under the ground is lifted onto it: no source feeds solid cells.
float sourceWeight(vec3 world, vec3 invBox)
{
    vec3 centre = u_source.xyz;
    centre.y = max(centre.y, u_box.y + textureLod(u_ground, (centre.xz - u_box.xz) * invBox.xz, 0.0).r + 0.5 * u_source.w);
    return 1.0 - smoothstep(0.5 * u_source.w, u_source.w, distance(world, centre));
}
#endif

#if SIM_PASS == 1 || SIM_PASS == 4
// A velocity at cell id (its centre at uvw) against the ground: none under it; within 1.5 cells above it, no part into it.
vec3 groundVelocity(vec3 v, ivec3 id, vec3 uvw, float cell)
{
    const float ground = textureLod(u_ground, uvw.xz, 0.0).r;
    const float above = (float(id.y) + 0.5) * cell - ground;
    if (above < 0.0)
        return vec3(0.0);
    if (above < 1.5 * cell)
    {
        const vec2 texel = 1.0 / vec2(textureSize(u_ground, 0));
        const float gx = textureLod(u_ground, uvw.xz + vec2(texel.x, 0.0), 0.0).r - textureLod(u_ground, uvw.xz - vec2(texel.x, 0.0), 0.0).r;
        const float gz = textureLod(u_ground, uvw.xz + vec2(0.0, texel.y), 0.0).r - textureLod(u_ground, uvw.xz - vec2(0.0, texel.y), 0.0).r;
        const vec3 n = normalize(vec3(-gx, 2.0 * cell, -gz));
        v -= n * min(dot(v, n), 0.0);
    }
    return v;
}
#endif
#if SIM_PASS == 3 || SIM_PASS == 4
// Whether cell q lies under the ground.
bool solidCell(ivec3 q, float cell)
{
    return (float(q.y) + 0.5) * cell < texelFetch(u_ground, q.xz, 0).r;
}
#endif

#if SIM_PASS == 1
// The noise potential's three components at p (lattice units), drifting with time.
vec3 potential(vec3 p)
{
    const vec3 q = p + vec3(0.0, u_forces.w * 0.15, 0.0);
    return vec3(smokeValueNoise(q, 11u), smokeValueNoise(q + 31.7, 23u), smokeValueNoise(q - 17.3, 37u));
}

// Its curl by central differences: a velocity field with no divergence, about [-1, 1].
vec3 curlNoise(vec3 p)
{
    const float e = 0.25;
    const vec3 dx = potential(p + vec3(e, 0.0, 0.0)) - potential(p - vec3(e, 0.0, 0.0));
    const vec3 dy = potential(p + vec3(0.0, e, 0.0)) - potential(p - vec3(0.0, e, 0.0));
    const vec3 dz = potential(p + vec3(0.0, 0.0, e)) - potential(p - vec3(0.0, 0.0, e));
    return vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x) * (1.0 / e);
}

// The velocity's curl at cell q x 2 cells (the caller's use is scale free), by central differences; the neighbours past a
// face repeat the face's cell.
vec3 vorticity(ivec3 q, ivec3 last)
{
    q = clamp(q, ivec3(0), last);
    const vec3 dx = texelFetch(u_inA, min(q + ivec3(1, 0, 0), last), 0).xyz - texelFetch(u_inA, max(q - ivec3(1, 0, 0), ivec3(0)), 0).xyz;
    const vec3 dy = texelFetch(u_inA, min(q + ivec3(0, 1, 0), last), 0).xyz - texelFetch(u_inA, max(q - ivec3(0, 1, 0), ivec3(0)), 0).xyz;
    const vec3 dz = texelFetch(u_inA, min(q + ivec3(0, 0, 1), last), 0).xyz - texelFetch(u_inA, max(q - ivec3(0, 0, 1), ivec3(0)), 0).xyz;
    return vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x);
}

// VORTICITY CONFINEMENT: an acceleration (m/s2) that turns the flow around the places where it already turns most, so
// the small eddies that the advection smooths away keep their spin.
vec3 vorticityConfinement(ivec3 id, ivec3 last)
{
    const vec3 w = vorticity(id, last);
    const vec3 gradient = vec3(
        length(vorticity(id + ivec3(1, 0, 0), last)) - length(vorticity(id - ivec3(1, 0, 0), last)),
        length(vorticity(id + ivec3(0, 1, 0), last)) - length(vorticity(id - ivec3(0, 1, 0), last)),
        length(vorticity(id + ivec3(0, 0, 1), last)) - length(vorticity(id - ivec3(0, 0, 1), last)));
    const float len = length(gradient);
    if (len < 1e-5)
        return vec3(0.0);
    return cross(gradient / len, w) * 0.5; // (N x curl) x the cell size: the curl is w / (2 cell)
}
#endif

void main()
{
    const ivec3 id = ivec3(gl_GlobalInvocationID);
    const ivec3 size = ivec3(u_cells.xyz);
    if (any(greaterThanEqual(id, size)))
        return;
    const float cell = u_box.w;
    const vec3 uvw = (vec3(id) + 0.5) / vec3(size);
    const vec3 invBox = 1.0 / (vec3(size) * cell); // 1 / the box's size (m)
    const float dt = u_wind.w;

#if SIM_PASS == 0
    // Past a face the read repeats the face's cell (clamp): the inflow has the edge's velocity and temperature.
    imageStore(u_out, id, textureLod(u_inA, uvw - texelFetch(u_inB, id, 0).xyz * dt * invBox, 0.0));

#elif SIM_PASS == 1
    const vec3 world = u_box.xyz + (vec3(id) + 0.5) * cell;
    const vec4 now = texelFetch(u_inA, id, 0);
    const vec4 state = macCormack(now, texelFetch(u_inB, id, 0), uvw, now.xyz * dt * invBox, size);
    vec3 v = state.xyz;
    // No heat under the ground: nothing moves it there, and the advection above would read it.
    const bool solid = (float(id.y) + 0.5) * cell < textureLod(u_ground, uvw.xz, 0.0).r;
    const float temperature = solid ? 0.0 : max(state.w * u_extra.z + u_extra.w * sourceWeight(world, invBox), 0.0);
    v.y += (u_forces.x * temperature - u_extra.y * texelFetch(u_inC, id, 0).r) * dt;
    v += (u_wind.xyz - v) * u_forces.y;
    v += curlNoise(world * u_rates.w) * (u_forces.z * dt);
    // Only where smoke is near (the mean of 4 x 4 x 4 cells: 0 at the box's faces). It adds energy, and each eddy it spins
    // up makes it stronger, so it is LIMITED: it makes no speed above the fastest of the cell and its 6 neighbours.
    const float smokeNear = min(textureLod(u_inC, uvw, 2.0).r * 32.0, 1.0);
    if (u_extra.x > 0.0 && smokeNear > 0.0)
    {
        const ivec3 last = size - 1;
        float limit = dot(v, v);
        for (int k = 0; k < 6; ++k)
        {
            ivec3 o = ivec3(0);
            o[k >> 1] = (k & 1) * 2 - 1;
            const vec3 n = texelFetch(u_inA, clamp(id + o, ivec3(0), last), 0).xyz;
            limit = max(limit, dot(n, n));
        }
        v += vorticityConfinement(id, last) * (u_extra.x * smokeNear * dt);
        const float speed2 = dot(v, v);
        if (speed2 > limit)
            v *= sqrt(limit / speed2);
    }
    v *= u_rates.z;
    SmokeDisturberList list = SmokeDisturberList(u_disturbers); // a reference cannot be const
    for (uint i = 0u; i < u_cells.w; ++i)
    {
        const SmokeDisturber d = list.d[i];
        const float w = (1.0 - smoothstep(0.5 * d.radius, d.radius, distance(world, d.pos))) * d.strength;
        v = mix(v, d.velocity, w);
    }
    imageStore(u_out, id, vec4(groundVelocity(v, id, uvw, cell), temperature));

#elif SIM_PASS == 2
    // The neighbours past a face repeat the face's cell (clamp): no flow is made up there.
    const ivec3 last = size - 1;
    const float dx = texelFetch(u_inA, min(id + ivec3(1, 0, 0), last), 0).x - texelFetch(u_inA, max(id - ivec3(1, 0, 0), ivec3(0)), 0).x;
    const float dy = texelFetch(u_inA, min(id + ivec3(0, 1, 0), last), 0).y - texelFetch(u_inA, max(id - ivec3(0, 1, 0), ivec3(0)), 0).y;
    const float dz = texelFetch(u_inA, min(id + ivec3(0, 0, 1), last), 0).z - texelFetch(u_inA, max(id - ivec3(0, 0, 1), ivec3(0)), 0).z;
    imageStore(u_out, id, vec4((dx + dy + dz) * (0.5 / cell)));

#elif SIM_PASS == 3 || SIM_PASS == 4
    // The pressure's six neighbours: 0 outside the box (open), the cell's own pressure in the ground (a wall).
#if SIM_PASS == 3
    #define SIM_PRESSURE u_inA
#else
    #define SIM_PRESSURE u_inB
#endif
    const float own = texelFetch(SIM_PRESSURE, id, 0).r;
    float p[6];
    for (int k = 0; k < 6; ++k)
    {
        ivec3 o = ivec3(0);
        o[k >> 1] = (k & 1) * 2 - 1;
        const ivec3 q = id + o;
        if (any(lessThan(q, ivec3(0))) || any(greaterThanEqual(q, size)))
            p[k] = 0.0;
        else if (solidCell(q, cell))
            p[k] = own;
        else
            p[k] = texelFetch(SIM_PRESSURE, q, 0).r;
    }
#if SIM_PASS == 3
    const float divergence = texelFetch(u_inB, id, 0).r;
    imageStore(u_out, id, vec4((p[0] + p[1] + p[2] + p[3] + p[4] + p[5] - divergence * cell * cell) * (1.0 / 6.0)));
#else
    const vec3 gradient = vec3(p[1] - p[0], p[3] - p[2], p[5] - p[4]) * (0.5 / cell);
    const vec4 state = texelFetch(u_inA, id, 0);
    imageStore(u_out, id, vec4(groundVelocity(state.xyz - gradient, id, uvw, cell), state.w));
#endif

#elif SIM_PASS == 5
    // Nothing comes in through a face.
    const vec3 from = uvw - texelFetch(u_inB, id, 0).xyz * dt * invBox;
    imageStore(u_out, id, vec4(any(lessThan(from, vec3(0.0))) || any(greaterThan(from, vec3(1.0))) ? 0.0 : textureLod(u_inA, from, 0.0).r));

#else
    const vec3 world = u_box.xyz + (vec3(id) + 0.5) * cell;
    const vec3 move = texelFetch(u_inC, id, 0).xyz * dt * invBox;
    float density = macCormack(vec4(texelFetch(u_inA, id, 0).r), vec4(texelFetch(u_inB, id, 0).r), uvw, move, size).r;
    density *= u_rates.x;
    density += u_rates.y * sourceWeight(world, invBox);
    // 0 in the outermost cells, whole from FADE_CELLS inside.
    const ivec3 edge = min(id, size - 1 - id);
    density *= clamp(float(min(min(edge.x, edge.y), edge.z)) * (1.0 / FADE_CELLS), 0.0, 1.0);
    // None under the ground (half a cell of slack: the smoke touches the surface).
    if ((float(id.y) + 1.0) * cell < textureLod(u_ground, uvw.xz, 0.0).r)
        density = 0.0;
    imageStore(u_out, id, vec4(clamp(density, 0.0, 1.0)));
#endif
}
