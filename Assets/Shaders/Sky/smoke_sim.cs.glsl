#version 460

// THE SMOKE SIMULATION of one cascade of the clipmap (SmokePipeline::recordSim), one pass per SIM_PASS. Every field lives
// on the DENSITY's grid (one cell = one density cell). The velocity image holds xyz = the velocity (m/s, world axes) and
// w = THE TEMPERATURE (0 = the air's; what makes the smoke rise). One step:
//   0 ADVECT_VELOCITY : the velocity image advected by its own velocity (semi-Lagrangian) -> the first estimate.
//   1 FORCES          : the MacCormack correction of that estimate (below), then the forces: buoyancy (up x the
//                       temperature, down x the density's weight), the pull toward the wind, the turbulence (the curl
//                       of a noise potential: no divergence), the damping, THE DISTURBERS
//                       (spheres with a velocity: a moving body takes the air along); the temperature cools and takes
//                       THE SOURCES' heat.
//   3 JACOBI          : one iteration of the pressure solve (p = 0 outside the box: an open boundary), with the
//                       divergence of pass 1's velocity computed in place. Run twice a step (there is no pass 2).
//   4 PROJECT         : the velocity - the pressure gradient: the flow keeps its volume, so it goes AROUND a disturber
//                       and rolls up.
//   5 ADVECT_DENSITY  : the density advected by the new velocity -> the first estimate.
//   6 DENSITY         : its MacCormack correction, the decay, the sources - into a scratch image, copied back.
// And two passes that are not part of a step:
//   7 SCROLL          : the box moved (whole bricks, with the camera): every cell that was outside the last box takes the
//                       next coarser cascade's state (the coarsest: nothing).
//   8 RESTRICT        : dispatched over the next COARSER cascade's cells: a coarser cell inside this box takes the mean
//                       of this cascade's 8 cells in it (velocity, temperature, density) - the finer cascade is the truth
//                       where it exists.
// THE CLIPMAP: the cascades are nested cubes around the camera, each twice the cell of the one inside it. A cascade
// steps after its coarser one; what its advection reads from outside its box comes from the coarser cascade, so smoke
// crosses a cascade's faces both ways. The smoke ENDS at the coarsest cascade's faces: nothing comes in there, and the
// readers fade its density out toward them (smoke_clipmap.inc.glsl smokeEndWeight; the cells themselves hold no fade).
// THE TEXTURES ARE TOROIDAL: a world cell lives at its index modulo the cells per axis (texelOf / texUvw), so a moved
// box keeps every cell it still holds in place.
// THE MACCORMACK CORRECTION: a semi-Lagrangian step blurs (each step is a trilinear read). The estimate is carried BACK
// along the same velocity; its difference to the field before the step is the step's error, and half of it is added to
// the estimate. The result is limited to the range of the 8 cells the estimate was read from, so no new maximum or
// minimum appears. Fine eddies and wisps then last many steps in place of a few.
// THE GROUND (u_ground, smoke_ground.cs.glsl: the terrain's height above the box's floor per column, in BOX space) is
// SOLID: a cell under it holds no velocity, the cells just above it lose their velocity INTO the ground (the flow slides
// along the slope), the pressure solve takes a solid neighbour as a wall (the cell's own pressure: no gradient through
// it), and the density under it is 0.

layout (local_size_x = 4, local_size_y = 4, local_size_z = 4) in;

//                                               0: velocity   1: velocity   3: pressure   4: velocity   5: density   6: density   8: velocity (this cascade's)
layout (binding = 0) uniform sampler3D u_inA; // (the field)   (before)
//                                               0: velocity   1: estimate   3: velocity   4: pressure   5: velocity  6: estimate  8: density (this cascade's)
layout (binding = 1) uniform sampler3D u_inB;
//                                               0: -          1: density    3: -          4: -          5: -         6: velocity
layout (binding = 4) uniform sampler3D u_inC;
#if SIM_PASS == 0 || SIM_PASS == 1 || SIM_PASS == 4 || SIM_PASS == 7 || SIM_PASS == 8
layout (binding = 2, rgba16f) uniform writeonly image3D u_out; // 7: this cascade's velocity; 8: the coarser cascade's velocity
#else
layout (binding = 2, r16f) uniform writeonly image3D u_out;
#endif
layout (binding = 3) uniform sampler2D u_ground; // r = the terrain, m above the box's floor, one texel per column; gba = the ground fog
layout (binding = 5) uniform sampler3D u_coarseVelocity; // the next coarser cascade's (toroidal, REPEAT)
layout (binding = 6) uniform sampler3D u_coarseDensity;
layout (binding = 7, r16f) uniform writeonly image3D u_outB; // 7: this cascade's pressure; 8: the coarser cascade's density
layout (binding = 8, r16f) uniform writeonly image3D u_outC; // 7: this cascade's density

struct SmokeDisturber // RendererVKLayout::SmokeDisturber
{
    vec3 pos;
    float radius;
    vec3 velocity;
    float strength; // 0..1: how much of the air inside takes the body's velocity
};
layout (buffer_reference, scalar, buffer_reference_align = 16) readonly buffer SmokeDisturberList { SmokeDisturber d[]; };

struct SmokeSource // RendererVKLayout::SmokeSource
{
    vec3 pos;
    float radius;
    float rate; // density per second
    float heat; // temperature per second
    float pad0, pad1;
};
layout (buffer_reference, scalar, buffer_reference_align = 16) readonly buffer SmokeSourceList { SmokeSource s[]; };

layout (buffer_reference, scalar, buffer_reference_align = 16) readonly buffer SmokeSimParams // RendererVKLayout::SmokeSimParams
{
    vec4 box;         // xyz = the box's min corner (world), w = the cell size (m)
    vec4 wind;        // xyz = the wind (m/s), w = dt (s)
    vec4 forces;      // x = buoyancy (m/s2 at temperature 1), y = the pull toward the wind (0..1 this step), z = turbulence (m/s2), w = time (s)
    vec4 rates;       // x = the density kept, y = the temperature kept, z = the velocity kept (this step), w = 1 / the turbulence size (1/m)
    vec4 extra;       // y = the smoke's weight (m/s2 down at density 1), w = a source's least radius (cells)
    ivec4 cells;      // xyz = the cells per axis, w = flags: 1 = the coarsest cascade, 2 = a new map
    ivec4 wrap;       // xyz = the box's first cell's texel, w = the disturber count
    ivec4 scroll;     // xyz = the box's min - the last frame's, in cells; w = the source count
    vec4 coarseBox;   // the next coarser cascade: xyz = its min corner
    vec4 coarseWrap;  // xyz = its wrap (0..1)
    vec4 coarseInvSize; // xyz = 1 / its size (m)
    vec4 fog;         // THE GROUND FOG in the clipmap: x = 1 / the smoke's extinction (m; 0 = none), y = the share restored this step, z = its density's variation (0..1)
    vec4 fogNoise;    // the variation's noise: xyz = its drift (m; it goes with the wind), w = 1 / its size (1/m)
    uvec2 disturbers; // SmokeDisturberList
    uvec2 sources;    // SmokeSourceList
};

layout (push_constant) uniform SmokeSimPC
{
    uvec2 u_params; // SmokeSimParams
};

// THE GROUND FOG (ground_fog.inc.glsl) IS IN THE CLIPMAP: the density pass (6) holds the density at or above the fog's
// (its extinction / the smoke's), so the fog is part of the smoke the simulation moves - a body or a gust parts it, and
// it comes back at "Clipmap restore". The fog of a column is in the ground map's g, b and a (smoke_ground.cs.glsl).

#include "mathutils.inc.glsl"

const int FLAG_COARSEST = 1;
const int FLAG_NEW = 2;

SmokeSimParams g_p;
ivec3 g_size;
vec3 g_invSize; // 1 / the cells per axis

// ---- The toroidal texture: a cell q of the box (0 .. cells - 1) / a box uvw (0..1) to its place in the texture ----
// The wrap is in 0 .. cells - 1 too, so the modulo is one compare (no integer division: the fetches are many).
ivec3 texelOf(ivec3 q)
{
    const ivec3 t = q + g_p.wrap.xyz;
    return t - g_size * ivec3(greaterThanEqual(t, g_size));
}
ivec3 texelClamped(ivec3 q) { return texelOf(clamp(q, ivec3(0), g_size - 1)); }
// The box uvw kept half of `texels` inside the faces (a trilinear read there would take the opposite face's cells: the
// texture repeats), then to the texture.
vec3 texUvw(vec3 uvw, float texels)
{
    const vec3 inset = (0.5 * texels) * g_invSize;
    return clamp(uvw, inset, 1.0 - inset) + vec3(g_p.wrap.xyz) * g_invSize;
}
bool outsideBox(vec3 uvw) { return any(lessThan(uvw, vec3(0.0))) || any(greaterThan(uvw, vec3(1.0))); }
bool hasCoarser() { return (g_p.cells.w & FLAG_COARSEST) == 0; }
// The coarser cascade's texture uvw of a world point (it has the same cells per axis). Kept half a texel inside its
// box: a finer box may touch a face of the coarser one, and a read past that face would take the opposite face's cells.
vec3 coarseUvw(vec3 world)
{
    const vec3 inset = 0.5 * g_invSize;
    return clamp((world - g_p.coarseBox.xyz) * g_p.coarseInvSize.xyz, inset, 1.0 - inset) + g_p.coarseWrap.xyz;
}

#if SIM_PASS == 1 || SIM_PASS == 6
// The corrected value of a field at a cell: now = the field before the step (u_inA), estimate = its semi-Lagrangian
// step (u_inB), move = the cell's displacement over the step (uvw). An estimate read from outside the box stays.
vec4 macCormack(vec4 now, vec4 estimate, vec3 uvw, vec3 move)
{
    const vec3 from = uvw - move;
    if (outsideBox(from))
        return estimate;
    const vec4 corrected = estimate + 0.5 * (now - textureLod(u_inB, texUvw(uvw + move, 1.0), 0.0));
    const ivec3 base = ivec3(floor(from * vec3(g_size) - 0.5));
    vec4 lo = vec4(1e30), hi = vec4(-1e30);
    for (int k = 0; k < 8; ++k)
    {
        const vec4 t = texelFetch(u_inA, texelClamped(base + ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1)), 0);
        lo = min(lo, t);
        hi = max(hi, t);
    }
    return clamp(corrected, lo, hi);
}

// What the sources add at a world position this step: x = density, y = temperature. A source under the ground is
// lifted onto it: no source feeds solid cells.
// A SOURCE SMALLER THAN THE CELLS: the sphere is read at the cells' centres, so one under about 1.5 cells in radius fed a
// cell or none, by where it lay on the grid. It is widened to "Source min radius (cells)" at its full rate: the
// restriction's rule (a coarser cell takes the densest of the finer ones), so a source makes the same smoke in a coarse
// cascade as its smoke from a finer cascade becomes there.
vec2 sourcesAt(vec3 world, vec3 invBox)
{
    vec2 sum = vec2(0.0);
    const float smallest = g_p.extra.w * g_p.box.w;
    SmokeSourceList list = SmokeSourceList(g_p.sources); // a reference cannot be const
    for (int i = 0; i < g_p.scroll.w; ++i)
    {
        const SmokeSource s = list.s[i];
        const float radius = max(s.radius, smallest);
        const vec2 across = world.xz - s.pos.xz;
        if (dot(across, across) >= radius * radius)
            continue;
        vec3 centre = s.pos;
        const vec2 uv = (centre.xz - g_p.box.xz) * invBox.xz;
        if (all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0))))
            centre.y = max(centre.y, g_p.box.y + textureLod(u_ground, uv, 0.0).r + 0.5 * s.radius);
        sum += vec2(s.rate, s.heat) * (1.0 - smoothstep(0.5 * radius, radius, distance(world, centre)));
    }
    return sum * g_p.wind.w;
}
#endif

#if SIM_PASS == 6
// Value noise in [0, 1] of p in lattice units.
float valueNoise(vec3 p)
{
    const ivec3 i = ivec3(floor(p));
    const vec3 f = p - vec3(i);
    const vec3 u = f * f * (3.0 - 2.0 * f);
    #define CORNER(cx, cy, cz) (float(pcg3d(uvec3(i + ivec3(cx, cy, cz))).x) * (1.0 / 4294967295.0))
    const float x0 = mix(CORNER(0, 0, 0), CORNER(1, 0, 0), u.x), x1 = mix(CORNER(0, 1, 0), CORNER(1, 1, 0), u.x);
    const float x2 = mix(CORNER(0, 0, 1), CORNER(1, 0, 1), u.x), x3 = mix(CORNER(0, 1, 1), CORNER(1, 1, 1), u.x);
    #undef CORNER
    return mix(mix(x0, x1, u.y), mix(x2, x3, u.y), u.z);
}

// The ground fog's density variation at p (in the noise's sizes): -1 .. 1 with the mean 0, two octaves.
float fogVariation(vec3 p)
{
    return (valueNoise(p) + 0.5 * valueNoise(p * 2.03 + 17.0)) * (2.0 / 1.5) - 1.0;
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
// A lattice corner's three potential components (0..1): one hash.
vec3 potentialCorner(ivec3 c, uint seed)
{
    return vec3(pcg3d(uvec3(c) + seed)) * (1.0 / 4294967295.0);
}

// The EXACT curl of a value-noise potential (3 components per lattice corner, smoothstep between them) at p in lattice
// units: 8 hashes, and no divergence. Its derivative along an axis is 0 on that axis' lattice planes.
vec3 curlLattice(vec3 p, uint seed)
{
    const ivec3 i = ivec3(floor(p));
    const vec3 f = p - vec3(i);
    const vec3 u = f * f * (3.0 - 2.0 * f);
    const vec3 du = 6.0 * f * (1.0 - f);
    const vec3 h0 = potentialCorner(i, seed),                  h1 = potentialCorner(i + ivec3(1, 0, 0), seed);
    const vec3 h2 = potentialCorner(i + ivec3(0, 1, 0), seed), h3 = potentialCorner(i + ivec3(1, 1, 0), seed);
    const vec3 h4 = potentialCorner(i + ivec3(0, 0, 1), seed), h5 = potentialCorner(i + ivec3(1, 0, 1), seed);
    const vec3 h6 = potentialCorner(i + ivec3(0, 1, 1), seed), h7 = potentialCorner(i + ivec3(1, 1, 1), seed);
    const vec3 dx = mix(mix(h1 - h0, h3 - h2, u.y), mix(h5 - h4, h7 - h6, u.y), u.z) * du.x;
    const vec3 dy = mix(mix(h2 - h0, h3 - h1, u.x), mix(h6 - h4, h7 - h5, u.x), u.z) * du.y;
    const vec3 dz = mix(mix(h4 - h0, h5 - h1, u.x), mix(h6 - h2, h7 - h3, u.x), u.y) * du.z;
    return vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x);
}

// THE TURBULENCE: a velocity field with no divergence, about [-1, 1], drifting with time. 8 hashes per cell.
// Tried the curl by central differences of three value noises: 144 hashes per cell for the same look.
vec3 curlNoise(vec3 p)
{
    return curlLattice(p + vec3(0.0, g_p.forces.w * 0.15, 0.0), 0x9E3779B9u) * 2.0;
}
#endif

void main()
{
    g_p = SmokeSimParams(u_params);
    g_size = g_p.cells.xyz;
    const ivec3 id = ivec3(gl_GlobalInvocationID); // a cell of the box
    const ivec3 size = g_size;
    if (any(greaterThanEqual(id, size)))
        return;
    g_invSize = 1.0 / vec3(size);
    const float cell = g_p.box.w;
    const vec3 uvw = (vec3(id) + 0.5) * g_invSize;
    const vec3 boxSize = vec3(size) * cell;
    const vec3 invBox = g_invSize / cell;
    const float dt = g_p.wind.w;
    const ivec3 texel = texelOf(id);

#if SIM_PASS == 0
    // What comes in through a face has the coarser cascade's velocity and temperature (the coarsest: the face's cell).
    const vec3 from = uvw - texelFetch(u_inB, texel, 0).xyz * dt * invBox;
    vec4 state;
    if (outsideBox(from) && hasCoarser())
        state = textureLod(u_coarseVelocity, coarseUvw(g_p.box.xyz + from * boxSize), 0.0);
    else
        state = textureLod(u_inA, texUvw(from, 1.0), 0.0);
    imageStore(u_out, texel, state);

#elif SIM_PASS == 1
    const vec3 world = g_p.box.xyz + (vec3(id) + 0.5) * cell;
    const vec4 now = texelFetch(u_inA, texel, 0);
    const vec4 state = macCormack(now, texelFetch(u_inB, texel, 0), uvw, now.xyz * dt * invBox);
    vec3 v = state.xyz;
    // No heat under the ground: nothing moves it there, and the advection above would read it.
    const bool solid = (float(id.y) + 0.5) * cell < textureLod(u_ground, uvw.xz, 0.0).r;
    const float temperature = solid ? 0.0 : max(state.w * g_p.rates.y + sourcesAt(world, invBox).y, 0.0);
    v.y += (g_p.forces.x * temperature - g_p.extra.y * texelFetch(u_inC, texel, 0).r) * dt;
    v += (g_p.wind.xyz - v) * g_p.forces.y;
    v += curlNoise(world * g_p.rates.w) * (g_p.forces.z * dt);
    v *= g_p.rates.z;
    SmokeDisturberList list = SmokeDisturberList(g_p.disturbers); // a reference cannot be const
    for (int i = 0; i < g_p.wrap.w; ++i)
    {
        const SmokeDisturber d = list.d[i];
        const float w = (1.0 - smoothstep(0.5 * d.radius, d.radius, distance(world, d.pos))) * d.strength;
        v = mix(v, d.velocity, w);
    }
    imageStore(u_out, texel, vec4(groundVelocity(v, id, uvw, cell), temperature));

#elif SIM_PASS == 3 || SIM_PASS == 4
    // The pressure's six neighbours: 0 outside the box (open), the cell's own pressure in the ground (a wall).
#if SIM_PASS == 3
    #define SIM_PRESSURE u_inA
#else
    #define SIM_PRESSURE u_inB
#endif
    const float own = texelFetch(SIM_PRESSURE, texel, 0).r;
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
            p[k] = texelFetch(SIM_PRESSURE, texelOf(q), 0).r;
    }
#if SIM_PASS == 3
    // The divergence of pass 1's velocity (u_inB), here and not in a pass and an image of its own: the solve is two
    // iterations. The neighbours past a face repeat the face's cell: no flow is made up there.
    const float dx = texelFetch(u_inB, texelClamped(id + ivec3(1, 0, 0)), 0).x - texelFetch(u_inB, texelClamped(id - ivec3(1, 0, 0)), 0).x;
    const float dy = texelFetch(u_inB, texelClamped(id + ivec3(0, 1, 0)), 0).y - texelFetch(u_inB, texelClamped(id - ivec3(0, 1, 0)), 0).y;
    const float dz = texelFetch(u_inB, texelClamped(id + ivec3(0, 0, 1)), 0).z - texelFetch(u_inB, texelClamped(id - ivec3(0, 0, 1)), 0).z;
    const float divergence = (dx + dy + dz) * (0.5 / cell);
    imageStore(u_out, texel, vec4((p[0] + p[1] + p[2] + p[3] + p[4] + p[5] - divergence * cell * cell) * (1.0 / 6.0)));
#else
    const vec3 gradient = vec3(p[1] - p[0], p[3] - p[2], p[5] - p[4]) * (0.5 / cell);
    const vec4 state = texelFetch(u_inA, texel, 0);
    imageStore(u_out, texel, vec4(groundVelocity(state.xyz - gradient, id, uvw, cell), state.w));
#endif

#elif SIM_PASS == 5
    // What comes in through a face is the coarser cascade's smoke (the coarsest: none).
    const vec3 from = uvw - texelFetch(u_inB, texel, 0).xyz * dt * invBox;
    float density;
    if (!outsideBox(from))
        density = textureLod(u_inA, texUvw(from, 1.0), 0.0).r;
    else
        density = hasCoarser() ? textureLod(u_coarseDensity, coarseUvw(g_p.box.xyz + from * boxSize), 0.0).r : 0.0;
    imageStore(u_out, texel, vec4(density));

#elif SIM_PASS == 6
    const vec3 world = g_p.box.xyz + (vec3(id) + 0.5) * cell;
    const vec3 move = texelFetch(u_inC, texel, 0).xyz * dt * invBox;
    float density = macCormack(vec4(texelFetch(u_inA, texel, 0).r), vec4(texelFetch(u_inB, texel, 0).r), uvw, move).r;
    // The ground fog's density here is a FLOOR that comes back: the smoke above it decays ("Dissipation"), a density
    // under it (fog that was pushed away) goes back to it at "Clipmap restore". A CELL THAT CAME IN this frame (the box
    // moved, a new map: the scroll pass's test) takes the whole floor at once: new ground has its fog from the first frame.
    // The fog of the column is in the ground map (smoke_ground.cs.glsl): no lookup of the fog's own maps per cell.
    const vec4 column = textureLod(u_ground, uvw.xz, 0.0);
    // THE MEAN over the cell's height above the ground, not the value at its centre: a layer thinner than a cell on a
    // slope was all or nothing by where the centres lay (bands of dense fog along the terrain's contours, each a whole
    // cell high). The profile clamp(u, 0, 1), u = (the top - h) x b, has the integral F(u) = c x (max(u, c) - c / 2),
    // c = clamp(u, 0, 1).
    float fog = 0.0;
    if (g_p.fog.x > 0.0 && column.a > 0.0)
    {
        const vec2 u = (column.g - vec2(max(float(id.y) * cell, column.r), float(id.y + 1) * cell)) * column.b;
        const vec2 c = clamp(u, 0.0, 1.0);
        const vec2 F = c * (max(u, c) - 0.5 * c);
        fog = g_p.fog.x * column.a * max(F.x - F.y, 0.0) / (column.b * cell);
        // NOT AN EVEN LAYER: the floor varies with a noise of a few metres that goes with the wind, as the density itself
        // does. The flow then draws the denser and thinner places out into wisps; an even floor gave the flow nothing to
        // move (an even density that is carried along stays even).
        if (fog > 0.0 && g_p.fog.z > 0.0)
            fog *= 1.0 + g_p.fog.z * fogVariation((world - g_p.fogNoise.xyz) * g_p.fogNoise.w);
    }
    // So does air that the flow brought in through a face of the COARSEST cascade this step (there is nothing outside
    // it to read): with the wind into a face, that side's fog was replaced by clear air faster than it came back.
    const ivec3 was = id + g_p.scroll.xyz; // the cell in the last frame's box
    const bool cameIn = (g_p.cells.w & FLAG_NEW) != 0 || any(lessThan(was, ivec3(0))) || any(greaterThanEqual(was, size))
        || (!hasCoarser() && outsideBox(uvw - move));
    density = density > fog ? fog + (density - fog) * g_p.rates.x : density + (fog - density) * (cameIn ? 1.0 : g_p.fog.y);
    density += sourcesAt(world, invBox).x;
    // None under the ground (half a cell of slack: the smoke touches the surface).
    if ((float(id.y) + 1.0) * cell < column.r)
        density = 0.0;
    imageStore(u_out, texel, vec4(clamp(density, 0.0, 1.0)));

#elif SIM_PASS == 7
    const ivec3 was = id + g_p.scroll.xyz; // the cell in the last frame's box
    if ((g_p.cells.w & FLAG_NEW) == 0 && all(greaterThanEqual(was, ivec3(0))) && all(lessThan(was, size)))
        return; // the box still holds it: its texel is the same
    vec4 state = vec4(0.0);
    float density = 0.0;
    if (hasCoarser())
    {
        const vec3 at = coarseUvw(g_p.box.xyz + (vec3(id) + 0.5) * cell);
        state = textureLod(u_coarseVelocity, at, 0.0);
        density = textureLod(u_coarseDensity, at, 0.0).r;
    }
    imageStore(u_out, texel, state);
    imageStore(u_outB, texel, vec4(0.0));
    imageStore(u_outC, texel, vec4(density));

#else
    // id = a cell of the COARSER cascade (the same cells per axis, twice the cell): its centre is the common corner of 8
    // of this cascade's cells, so one trilinear read there is their mean.
    const vec3 world = g_p.coarseBox.xyz + (vec3(id) + 0.5) * (2.0 * cell);
    const vec3 inFine = (world - g_p.box.xyz) * invBox;
    if (outsideBox(inFine))
        return;
    ivec3 coarseTexel = id + ivec3(round(g_p.coarseWrap.xyz * vec3(size)));
    coarseTexel -= size * ivec3(greaterThanEqual(coarseTexel, size));
    const vec3 at = inFine + vec3(g_p.wrap.xyz) * g_invSize;
    imageStore(u_out, coarseTexel, textureLod(u_inA, at, 0.0));
    // THE DENSITY is THE DENSEST of the 8 cells, not their mean: the mean keeps the smoke's mass, but smoke smaller than
    // a coarser cell then goes thin at once (a puff of half a cell: an eighth of its density) and is gone from view. Smoke
    // that fills its 8 cells evenly does not change; small smoke gains mass at each cascade it crosses.
    const ivec3 base = ivec3(round(inFine * vec3(size))) - 1; // the 8 cells around the common corner
    float densest = 0.0;
    for (int k = 0; k < 8; ++k)
        densest = max(densest, texelFetch(u_inB, texelClamped(base + ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1)), 0).r);
    imageStore(u_outB, coarseTexel, vec4(densest));
#endif
}
