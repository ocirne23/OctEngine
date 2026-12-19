export module RendererVK:Layout;

import Core;
import Core.glm;
import Core.Frustum;
import Core.Transform;
import Core.Sphere;

import :VK;

export namespace RendererVKLayout
{
    constexpr uint32 NUM_FRAMES_IN_FLIGHT = 2;

    // HDR scene color target (linear radiance until the composite's exposure + tonemap).
    constexpr vk::Format SCENE_COLOR_FORMAT = vk::Format::eR16G16B16A16Sfloat;
    // Motion blur tile px per side: a power of two, a multiple of MOTION_BLUR_SUBTILE. The blur radius must stay in the 3x3 neighbourhood.
    constexpr uint32 MOTION_BLUR_TILE = 32;
    constexpr uint32 MOTION_BLUR_SUBTILE = 8;
    static_assert(MOTION_BLUR_TILE % MOTION_BLUR_SUBTILE == 0);
    constexpr uint16 FALLBACK_DIFFUSE_TEX_IDX = 0;
	constexpr uint16 FALLBACK_NORMAL_TEX_IDX = 1;

    // Initial capacities only: the Renderer grows the backing buffers when they are exceeded.
    constexpr uint32 INITIAL_RENDER_NODES = 64 * 1024;
    constexpr uint32 INITIAL_UNIQUE_MESHES = 2 * 1024; // the uint16 mesh index's whole range
    constexpr uint32 INITIAL_UNIQUE_MATERIALS = 8;
    constexpr uint32 INITIAL_INSTANCE_OFFSETS = 64;
    constexpr uint32 INITIAL_INSTANCE_DATA = 512 * 1024;
    constexpr uint32 INITIAL_TEXTURES = 64; // clamped to the device limit
    constexpr size_t INITIAL_LIGHT_GRID_BUFFER_SIZE = 10 * 1024 * 1024;
	constexpr size_t INITIAL_LIGHT_TABLE_NUM_ENTRIES = 4096; // power of 2

    // Debug line vertices per frame; allocated on first use. Overflow drops the excess lines.
    constexpr uint32 MAX_DEBUG_LINE_VERTICES = 256 * 1024;

    // ---- GPU particles (ParticlePipeline) ----
    // Pool capacity. The pool is persistent and shared by every emitter (weather volumes hold their fill for the whole session).
    constexpr uint32 MAX_PARTICLES = 512 * 1024;             // persistent pool capacity (48 B each)
    constexpr uint32 MAX_PARTICLE_EMITTERS = 256;            // live emitter slots (table re-uploaded per frame)
    constexpr uint32 MAX_PARTICLE_SPAWNS_PER_FRAME = 16 * 1024; // spawn-map capacity (one uint per spawned particle)
    constexpr uint32 PARTICLE_SIM_GROUP_SIZE = 64;
    // Capacity of the shared GPU spawn request buffer. Requests past the cap are dropped.
    constexpr uint32 MAX_PARTICLE_GPU_SPAWNS = 64 * 1024;
    // Ocean spray grid: cells per axis around the scene focus.
    constexpr uint32 OCEAN_SPRAY_GRID = 128;

    // One GPU spawn request (particle_spawn.inc.glsl mirror). w of velEmitter = the emitter slot as uint bits.
    struct alignas(16) ParticleSpawnRequestGpu
    {
        glm::vec4 posSize;    // xyz = world position, w reserved
        glm::vec4 velEmitter; // xyz = velocity (m/s), w = emitter slot (uint bits)
    };
    static_assert(sizeof(ParticleSpawnRequestGpu) == 32);

    // ParticleEmitterGpu::flags bits (mirrored in the particle shaders).
    constexpr uint32 PARTICLE_FLAG_LIT     = 1u << 0;
    constexpr uint32 PARTICLE_FLAG_COLLIDE = 1u << 1;
    constexpr uint32 PARTICLE_FLAG_KILL    = 1u << 2;
    constexpr uint32 PARTICLE_FLAG_VOLUME  = 1u << 3;
    constexpr uint32 PARTICLE_FLAG_OCCLUDE = 1u << 4;
    constexpr uint32 PARTICLE_FLAG_WATER_FLOOR = 1u << 5;
    constexpr uint32 PARTICLE_FLAG_UNDERWATER  = 1u << 6;
    constexpr uint32 PARTICLE_FLAG_ABOVE_WATER = 1u << 7;
    constexpr uint32 PARTICLE_FLAG_GROUND_FADE = 1u << 8;
    constexpr uint32 PARTICLE_FLAG_PRECIPITATION = 1u << 9;
    constexpr uint32 PARTICLE_TEX_NONE = 0xFFFFu;     // texIdx sentinel: procedural soft round sprite

    // Rain occlusion map resolution (the weather volume's shelter test, top-down).
    constexpr uint32 RAIN_OCCLUSION_RESOLUTION = 512;

    // Per-emitter GPU config, uploaded every frame for every live slot. Keep in sync with particle.inc.glsl.
    struct alignas(16) ParticleEmitterGpu
    {
        glm::vec4 posSpawnRadius{ 0.0f };          // xyz = world position, w = spawn radius (m)
        glm::vec4 rotation{ 0.0f, 0.0f, 0.0f, 1.0f }; // quat; the spawn cone axis is local +Y
        glm::vec4 velocityInherit{ 0.0f };         // xyz = emitter velocity (m/s), w = inherit factor [0,1]
        glm::vec4 spawnParams{ 0.0f, 1.0f, 1.0f, 0.0f }; // x = cone angle (rad), y = speed min, z = speed max, w = shell spawn (0/1)
        glm::vec4 lifeParams{ 1.0f, 1.0f, 0.0f, 0.0f };  // x = life min (s), y = life max (s), z = gravity (m/s^2), w = drag (1/s)
        glm::vec4 noiseParams{ 0.0f, 0.25f, 0.0f, 0.3f };// x = turbulence accel, y = frequency (1/m), z = scroll (m/s), w = collision bounce
        glm::vec4 sizeParams{ 0.1f, 0.1f, 0.0f, 0.0f };  // x = size start (m), y = size end (m), z = size variance, w = velocity stretch (s)
        glm::vec4 colorStart{ 1.0f };              // rgb = linear color * intensity, a = start alpha
        glm::vec4 colorEnd{ 1.0f, 1.0f, 1.0f, 0.0f };
        glm::vec4 fadeParams{ 0.1f, 0.7f, 0.0f, 4.0f }; // x = fade-in end, y = fade-out start (life frac), z = additivity, w = 1 / soft fade distance
        glm::vec4 spinParams{ 0.0f };              // x = max spin (rad/s), y = random initial rotation, z = lit emissive floor, w = ground fade height (m)
        glm::uvec4 texFlags{ PARTICLE_TEX_NONE, 0u, 0u, 0u }; // x = texture idx, y = PARTICLE_FLAG_* bits, z = flipbook cols | rows << 16, w = flipbook fps
        glm::vec4 volumeParams{ 0.0f };            // PARTICLE_FLAG_VOLUME: xyz = box half extents (m), w = wind response (1/s)
        glm::vec4 volumeFrame{ 0.0f };             // weather volume, rebuilt every frame: x = retired fraction, y = prefill share, z = top slab (m)
    };
    static_assert(sizeof(ParticleEmitterGpu) == 224);

    // Projected box decals, submitted per frame through Renderer::addDecal. Local +Z is the projection direction.
    constexpr uint32 MAX_DECALS = 4096;

    constexpr uint32 DECAL_FLAG_LIT = 1u << 0;

    struct alignas(16) DecalInfo
    {
        glm::vec3 pos{ 0.0f };                     // box center
        float opacity = 1.0f;                      // overall multiplier (CPU-side lifetime fade)
        glm::vec4 rotation{ 0.0f, 0.0f, 0.0f, 1.0f }; // quat; local +Z projects onto the surface
        glm::vec3 halfExtents{ 0.5f };             // box half size (z = projection depth)
        float angleFadeCos = -0.1f;                // cos of the cutoff angle vs -Z (-1 = never fade)
        glm::vec4 tint{ 1.0f };                    // rgb = color * intensity, a = base alpha
        glm::vec3 emissive{ 0.0f };                // radiance added regardless of lighting
        float normalFadeWidth = 0.2f;              // angle-fade smoothstep band width (cos units, >= 1e-3)
        glm::uvec4 params{ PARTICLE_TEX_NONE, 0u, 0u, 0u }; // x = diffuse texture idx, y = DECAL_FLAG_* bits
    };
    static_assert(sizeof(DecalInfo) == 96);

    // Forcefield bubbles (Force library). Emitter slots are analytic field sources; the live slot table is
    // compact-uploaded per frame. Sizing constants are injected into every shader compile.
    constexpr uint32 MAX_FORCE_EMITTERS = 8192;     // live emitter slots (64 B each)
    constexpr uint32 MAX_FORCE_TEAMS = 8;           // team CAP: sizes the UBO color array and is the "outside every bubble" sentinel.
                                                    // The live count is ForceFieldParams::numTeams (shader define NUM_FORCE_TEAMS).
    constexpr uint32 MAX_FORCE_QUERIES = 1024;      // persistent gameplay point-query slots
    constexpr uint32 FORCE_SIM_GROUP_SIZE = 64;

    // ForceEmitterGpu::teamFlags.y bits.
    constexpr uint32 FORCE_FLAG_ACTIVE = 1u << 0;   // clear = free slot: skipped everywhere
    constexpr uint32 FORCE_FLAG_PASSIVE = 1u << 1;  // merge-group member: exits the field evaluation, compacted past fe_count
    constexpr uint32 FORCE_FLAG_READBACK = 1u << 2; // force_emitter.cs integrates this slot's analytic readback

    // Force emitter hash grid: uniform 16 m cells, built on the CPU.
    constexpr uint32 FORCE_CELL_MAX_EMITTERS = 64;  // packed uint16 indices per occupied cell (must stay even)
    constexpr uint32 INITIAL_FORCE_TABLE_ENTRIES = 4096; // power of two (doubling preserves this)
    constexpr size_t INITIAL_FORCE_GRID_DATA_SIZE = 1024 * 1024;

    // Per-emitter GPU config, re-uploaded (compacted) every frame for every live slot.
    // Keep in sync with force_field.inc.glsl.
    struct alignas(16) ForceEmitterGpu
    {
        glm::vec4 posReach{ 0.0f, 0.0f, 0.0f, 1.0f };   // xyz = world position, w = Reach (m)
        glm::vec4 dirFocus{ 0.0f, 1.0f, 0.0f, 0.5f };   // xyz = normalized direction, w = focus [0,1]
        glm::vec4 outputParams{ 1.0f, 1.0f, 0.5f, 1.0f };// x = Output, y = shell alpha mult, z = distribution [0,1], w = width
        glm::uvec4 teamFlags{ 0u, 0u, 0u, 0u };         // x = team [0, MAX_FORCE_TEAMS), y = FORCE_FLAG_* bits, zw unused
    };
    static_assert(sizeof(ForceEmitterGpu) == 64);

    // CPU mirror of the shader's forceVisibleRadius (force_field.inc.glsl): the drawn radius, not the authored Reach.
    inline float forceEmitterVisibleRadius(const ForceEmitterGpu& e)
    {
        const float R = e.posReach.w;
        const float m = glm::abs(1.0f - 2.0f * e.dirFocus.w);
        float side = 0.5f * R * (1.0f + m) * e.outputParams.w * 1.03f;
        float forward = R * 1.02f;
        float back = R * 0.02f;
        const uint32 p = e.teamFlags.w;
        if (p != 0u)
        {
            const float lo = float(p & 0xFFu) * (1.0f / 255.0f);
            const float hi = float((p >> 8u) & 0xFFu) * (1.0f / 255.0f);
            side *= float(p >> 16u) * (1.0f / 65535.0f);
            forward = R * glm::min(hi + 0.02f, 1.02f);
            back = R * (0.02f - lo);
        }
        return glm::max(side, (forward + back) * 0.5f);
    }

    // CPU mirror of the shader's forceContribution (force_field.inc.glsl). Keep in sync.
    inline float forceContributionCpu(const glm::vec3& x, const ForceEmitterGpu& e)
    {
        const glm::vec3 d = x - glm::vec3(e.posReach);
        const float R = e.posReach.w;
        const float z = glm::dot(d, glm::vec3(e.dirFocus));
        if (z <= 0.0f || z >= R)
            return 0.0f;
        const float lat2 = glm::max(glm::dot(d, d) - z * z, 0.0f);
        const float X = z * (2.0f / R) - 1.0f;
        const float invW = 1.0f / e.outputParams.w;
        const float Y2 = lat2 * (4.0f / (R * R)) * (invW * invW);
        const float m = 1.0f - 2.0f * e.dirFocus.w;
        const float q = glm::clamp((1.0f - X) / (1.0f + X), 1e-4f, 1e4f);
        const float u2 = X * X + Y2 * (m == 0.0f ? 1.0f : std::pow(q, m));
        if (u2 >= 1.0f)
            return 0.0f;
        const float qq = 1.0f - u2;
        const float b = (z / R - e.outputParams.z) * 2.2222223f;
        return e.outputParams.x * qq * qq * (0.15f + std::exp(-b * b));
    }

    // Per-frame compacted emitter buffer (matches force_field.inc.glsl).
    struct alignas(16) ForceEmittersGpu
    {
        uint32 count;     // field-contributing emitters
        uint32 evalCount; // count + the PASSIVE tail
        uint32 _pad0, _pad1;
        ForceEmitterGpu emitters[MAX_FORCE_EMITTERS];
    };
    constexpr size_t FORCE_EMITTER_HEADER_SIZE = sizeof(ForceEmittersGpu) - sizeof(ForceEmitterGpu) * MAX_FORCE_EMITTERS;

    // Baked pressure field: 16 m XZ chunks of 16x16 samples at 1 m, corner-aligned to the world lattice.
    // A chunk missing from the list reads as zero field.
    constexpr uint32 FORCE_BAKE_CHUNK_SAMPLES = 16;
    constexpr float FORCE_BAKE_SAMPLE_SPACING = 1.0f; // m, also in force_bake.cs.glsl
    constexpr uint32 MAX_FORCE_BAKE_CHUNKS = 512;
    constexpr uint32 FORCE_BAKE_SAMPLES_PER_CHUNK = FORCE_BAKE_CHUNK_SAMPLES * FORCE_BAKE_CHUNK_SAMPLES;
    struct alignas(16) ForceBakeChunksGpu
    {
        uint32 count;
        float sampleY;    // the bake height (world y)
        uint32 _pad0, _pad1;
        glm::ivec4 chunks[MAX_FORCE_BAKE_CHUNKS]; // xy = chunk coord (floor(world / 16 m)), zw unused
    };
    constexpr size_t FORCE_BAKE_HEADER_SIZE = sizeof(ForceBakeChunksGpu) - sizeof(glm::ivec4) * MAX_FORCE_BAKE_CHUNKS;
    // Readback is chunk-major and remade when the live team count changes (ForceFieldPipeline::setNumTeams).
    // The readback is about 2 frames old, so it comes with the chunk list it was evaluated for.
    struct ForceBakeReadback
    {
        oc::span<const glm::ivec4> chunks;
        oc::span<const glm::vec4> data;
    };

    // Sampled shell tier: a device-local 3D bake of every team's field, refit each frame (force_shellbake.cs).
    constexpr uint32 FORCE_SHELL_VOLUME_X = 128;
    constexpr uint32 FORCE_SHELL_VOLUME_Y = 48;
    constexpr uint32 FORCE_SHELL_VOLUME_Z = 128;
    constexpr uint32 FORCE_SHELL_VOLUME_GROUP = 8; // local_size per axis (dims are multiples)

    // One registered point query (mapped per frame) and its GPU-written result (read back).
    struct alignas(16) ForceQueryGpu
    {
        glm::vec4 posActive{ 0.0f }; // xyz = world position, w = 1 active / 0 inactive slot
    };
    // Per-frame mapped query input buffer (count header + slot array; matches force_query.cs.glsl).
    struct alignas(16) ForceQueriesGpu
    {
        uint32 count;
        uint32 _pad0, _pad1, _pad2;
        ForceQueryGpu queries[MAX_FORCE_QUERIES];
    };
    constexpr size_t FORCE_QUERY_HEADER_SIZE = sizeof(ForceQueriesGpu) - sizeof(ForceQueryGpu) * MAX_FORCE_QUERIES;
    struct alignas(16) ForceQueryResult
    {
        uint32 owningTeam;       // strongest team; MAX_FORCE_TEAMS = outside every bubble
        float ownField;          // that team's field at the point
        float bestOpposingField; // strongest other team's field
        uint32 frameStamp;       // m_frameCounter when computed (0 = never: slot not yet evaluated)
    };
    static_assert(sizeof(ForceQueryResult) == 16);

    // Mesh/material indices are stored as uint16 in InMeshInstance, so growth clamps to this.
    constexpr uint32 MESH_MATERIAL_INDEX_LIMIT = USHRT_MAX
        - 1;
    // Max levels in a mesh LOD chain (level 0 = full resolution), authored or meshopt-generated.
    constexpr uint32 MAX_MESH_LODS = 5;
    constexpr uint32 INITIAL_MESH_LOD_GROUPS = 256;  // GPU MeshLodGroup array capacity, grown on demand
    constexpr uint32 INITIAL_LOD_STATE_SLOTS = 1024; // per-instance LOD hysteresis state slots, grown on demand
    constexpr size_t MAX_LIGHTS = USHRT_MAX - 1;
    // Sun shadow cascaded shadow maps.
    constexpr uint32 NUM_SHADOW_CASCADES = 4;
    constexpr uint32 SHADOW_MAP_RESOLUTION = 4096;
    // Near grass shadow depth map resolution.
    constexpr uint32 GRASS_NEAR_SHADOW_RESOLUTION = 2048;

    // Per-render-node pass bits (in_nodeStates.x). Spatial's SpatialPass_* bits map onto these (spatialRenderPassMask).
    constexpr uint32 PASS_MAIN   = 1u << 0;
    constexpr uint32 PASS_SHADOW = 1u << 1;
    constexpr uint32 PASS_GI     = 1u << 2;
    constexpr uint32 PASS_ALL    = PASS_MAIN | PASS_SHADOW | PASS_GI;
    // Not a pass: the node is a mover (RenderNode::setMover). Its TLAS instance takes RT_MASK_MOVER.
    constexpr uint32 PASS_FLAG_MOVER = 1u << 3;

    // GI probe clipmap: numCascades toroidal probe grids at GI_CASCADE_BASE_SPACING << cascade. The GI_* values are
    // shader defines (Shader.cpp buildLayoutPreamble); the grid settings change them through a Renderer listener.
    // Probe and sky slot layout: gi_probe.inc.glsl.
    constexpr uint32 GI_SH_STRIDE = 12;                                                  // SH-L1 RGB floats per probe
    constexpr uint32 GI_PROBE_STRIDE = GI_SH_STRIDE + 16;
    constexpr uint32 GI_SKY_SLOT_STRIDE = GI_SH_STRIDE + 8;
    constexpr uint32 GI_CASCADE_BASE_SPACING = 2;                                        // finest cascade probe spacing, world units (power of two)
    // Irradiance volume images per cascade (layout in GIVolume.md).
    constexpr uint32 GI_MAX_CASCADES = 8;
    constexpr uint32 GI_VOLUME_IMAGES_PER_CASCADE = 4;
    constexpr uint32 GI_VOLUME_SKY_TEXELS = 3;
    inline constexpr vk::Format GI_VOLUME_FORMATS[GI_VOLUME_IMAGES_PER_CASCADE] = {
        vk::Format::eB10G11R11UfloatPack32, vk::Format::eR8G8B8A8Snorm, vk::Format::eR8G8B8A8Snorm, vk::Format::eR16G16B16A16Sfloat };
    constexpr uint32 GI_VOLUME_SKY_IMAGE = GI_MAX_CASCADES * GI_VOLUME_IMAGES_PER_CASCADE;
    constexpr uint32 GI_VOLUME_MAX_IMAGES = GI_VOLUME_SKY_IMAGE + 1;
    // Cloud toggles, baked as shader defines by Renderer::syncCloudDefines. A change reloads every shader.
    struct CloudShaderConfig
    {
        bool clouds = true;
        bool shadows = true;
        bool selfShadowFromMap = false;
        bool powder = false;
        bool checkerboard = true;
        int debugMode = 0;

        bool operator==(const CloudShaderConfig&) const = default;
    };
    inline CloudShaderConfig g_cloudShaders;

    constexpr uint32 GI_INITIAL_TLAS_INSTANCES = 32 * 1024; // grown when exceeded
    constexpr size_t GI_TLAS_INSTANCE_SIZE = 64;                                         // sizeof(VkAccelerationStructureInstanceKHR)

    // FFT ocean simulation (OceanSimulationPipeline). Injected into every shader compile.
    constexpr uint32 OCEAN_FFT_SIZE = 512; // FFT grid resolution per cascade (power of two)
    constexpr uint32 OCEAN_CASCADES = 3;
    constexpr uint32 OCEAN_FOAM_LEVELS = 3;

    // ---- Disturbers (Renderer::addDisturber) and the wake field (OceanWake.md) ----
    constexpr float DISTURBER_NO_WATER = -3.0e38f; // Disturber::waterSurface: the body is not in the water
    struct Disturber
    {
        glm::vec3 centre{ 0.0f };      // the body's middle (world)
        float yaw = 0.0f;              // rad about +Y
        glm::vec3 halfExtents{ 0.5f }; // box half sizes along its own axes (y up); a capsule: radius, half height, radius
        float cornerRadius = 0.0f;     // m
        glm::vec3 velocity{ 0.0f };    // m/s
        float waterSurface = DISTURBER_NO_WATER; // the water surface's world Y at the body
        float air = 1.0f;              // 0..1: how much of the air inside takes its velocity
        float press = 0.0f;            // 0..1: how much of its volume under the surface shows as a depression
        float wake = 1.0f;             // scale on the waves it makes
        uint32 splash = 0;             // 1 = a one-shot splash at `centre`: halfExtents.x = its radius, .y = its depth (m)
    };
    constexpr uint32 MAX_DISTURBERS = 1024;      // a frame's bodies (the tail drops)

    constexpr uint32 OCEAN_WAKE_LEVELS = 3;
    constexpr uint32 OCEAN_WAKE_TILE = 32;       // texels per stamp bin side
    constexpr uint32 OCEAN_WAKE_TILES = OCEAN_FFT_SIZE / OCEAN_WAKE_TILE; // bins per axis
    constexpr uint32 OCEAN_WAKE_TILE_WORDS = 24; // a bin: its stamp count, then up to 23 stamp indices
    constexpr uint32 MAX_WAKE_STAMPS = 512;
    // One disturber in the water (64 B, scalar layout, ocean_wake.cs.glsl). Everything a texel does not change is pre-applied here.
    struct WakeStamp
    {
        glm::vec2 centre{ 0.0f };   // world x / z
        glm::vec2 axis{ 1.0f, 0.0f }; // (cos, sin) of its yaw
        glm::vec2 core{ 0.0f };     // footprint half extents along its axes, less the corner radius
        float corner = 0.0f;        // the corners' radius (a splash: 1 / its radius squared)
        float inr2 = 0.0f;          // the smaller half extent, squared
        glm::vec2 back{ 0.0f };     // velocity x dt in the footprint's own axes (m)
        float press = 0.0f;         // m: the depression at its middle
        float push = 0.0f;          // m: the water it pushes aside
        float hull = 0.0f;          // 0..1: a hull: no foam under it
        uint32 kind = 0;            // 0 = a body, 1 = a splash
        float _pad0 = 0.0f, _pad1 = 0.0f;
    };
    static_assert(sizeof(WakeStamp) == 64);
    struct WakeLevel
    {
        glm::vec4 originShift{ 0.0f }; // xy = the window's min corner (world x / z), zw = whole texels moved since the state was written
        glm::vec4 wave{ 0.0f };        // x = the texel (m), y = wave speed^2 x dt / texel^2, z = velocity kept per step, w = 0.5 / texel
        glm::vec4 soft{ 0.0f };        // R = the finest footprint softness (m): x = 1 / (2 R), y = 0.1 R^2, z = 1 with a next level, w = widest read
    };
    // One frame of the wake step, read by device address (OceanSimulationPipeline::prepareWakeFrame).
    struct WakeFrame
    {
        glm::vec4 params{ 0.0f };      // x = mode (0 idle, 1 step, 2 hold), y = dt, z = 1 / max height squared, w = share kept at the window edge
        glm::vec4 params2{ 0.0f };     // x = foam per m of water pushed up this step, y = the foam's slope threshold
        WakeLevel levels[OCEAN_WAKE_LEVELS];
        WakeStamp stamps[MAX_WAKE_STAMPS];
        uint32 bins[OCEAN_WAKE_LEVELS * OCEAN_WAKE_TILES * OCEAN_WAKE_TILES * OCEAN_WAKE_TILE_WORDS];
    };
    static_assert(sizeof(WakeFrame) == 32 + 48 * OCEAN_WAKE_LEVELS + 64 * MAX_WAKE_STAMPS
        + 4 * OCEAN_WAKE_LEVELS * OCEAN_WAKE_TILES * OCEAN_WAKE_TILES * OCEAN_WAKE_TILE_WORDS, "ocean_wake.cs.glsl reads it in scalar layout");
    constexpr uint32 MAX_TERRAIN_SPLAT_MATERIALS = 24; // UBO capacity for terrain splat materials (ground + rock + beach + snow)
    static_assert(MAX_TERRAIN_SPLAT_MATERIALS % 4 == 0, "terrainSplatHeightTex packs four slots per uvec4");

    // 3 x vec4 = 48 B, members 16 B-aligned (mesh_vertex.inc.glsl, std430). Position stays at offset 0 (the BLAS reads it).
    struct MeshVertex
    {
        glm::vec4 positionU; // xyz = position, w = texCoord.x
        glm::vec4 normalV;   // xyz = normal,   w = texCoord.y
        glm::vec4 tangent;   // xyz = tangent,  w = bitangent sign

        void set(const glm::vec3& position, const glm::vec3& normal, const glm::vec4& tangentSign, const glm::vec2& texCoord)
        {
            positionU = glm::vec4(position, texCoord.x);
            normalV   = glm::vec4(normal, texCoord.y);
            tangent   = tangentSign;
        }
    };
    static_assert(sizeof(MeshVertex) == 48);
    using MeshIndex = uint32;

    // Terrain node vertex (Renderer::createTerrainMesh), in the same mega-buffer as MeshVertex (vertexOffset counts TerrainVertex units).
    // Height only: X/Z come from the grid position.
    constexpr float TERRAIN_VERTEX_SPEED_MAX = 12.75f; // m/s at riverSpeed 255
    struct TerrainVertex
    {
        float height;          // world Y
        uint32 normalLod;      // bits 0..13, 14..27: normal x and z (snorm14); bit 28: under water; bits 29..31: the node's LOD
        uint8 riverInfluence;  // 255 in a channel, 0 past its floodplain
        uint8 riverSpeed;      // TERRAIN_VERTEX_SPEED_MAX at 255
        uint8 col;             // the grid position in the node: X = col x the node's quad size, Z = row x it
        uint8 row;

        void setNormalLod(const glm::vec3& n, bool underWater, uint32 lod)
        {
            const float invL1 = 1.0f / (glm::abs(n.x) + glm::abs(n.y) + glm::abs(n.z));
            const auto snorm14 = [](float v) { return (uint32)((int32)glm::round(glm::clamp(v, -1.0f, 1.0f) * 8191.0f) + 8192); };
            normalLod = snorm14(n.x * invL1) | (snorm14(n.z * invL1) << 14) | ((underWater ? 1u : 0u) << 28) | (lod << 29);
        }
    };
    static_assert(sizeof(TerrainVertex) == 12);

    // Terrain ray march data (terrain_ray.inc.glsl): per node, min/max heights per brick and per block after its vertices.
    constexpr uint32 TERRAIN_BRICK_SHIFT = 3;
    constexpr uint32 TERRAIN_BRICK_CELLS = 1u << TERRAIN_BRICK_SHIFT;
    constexpr uint32 TERRAIN_BLOCK_SHIFT = 2;
    constexpr uint32 TERRAIN_BLOCK_BRICKS = 1u << TERRAIN_BLOCK_SHIFT;
    constexpr uint32 TERRAIN_RAY_TABLE_DIM = 65;  // base chunks per axis around the scene focus
    constexpr uint32 TERRAIN_RAY_NO_NODE = 0xFFFFFFFFu;
    struct TerrainRayEntry // one base chunk: the finest drawn node over it
    {
        uint32 firstVertex = TERRAIN_RAY_NO_NODE; // the node's first TerrainVertex in the mega-buffer
        uint32 lod = 0;
        float minHeight = 0.0f;
        float maxHeight = 0.0f;
    };
    static_assert(sizeof(TerrainRayEntry) == 16);
    struct TerrainRayFrameGpu // per frame slot, host-visible, read by device address (scalar layout)
    {
        uint64 vertices = 0;         // the vertex mega-buffer's device address
        glm::ivec2 tableMin{ 0 };    // the base chunk of table cell (0, 0)
        uint32 tableDim = 0;         // cells per axis; 0 = no terrain, every march misses
        float chunkSize = 1.0f;      // m
        float lod0Quad = 1.0f;       // m: LOD0's quad size, doubling per LOD
        uint32 lod0Res = 1;          // quads per side of every node
        float minHeight = 0.0f;      // over every entry: the march's height band
        float maxHeight = 0.0f;
        uint32 _pad[2] = { 0, 0 };
        TerrainRayEntry entries[TERRAIN_RAY_TABLE_DIM * TERRAIN_RAY_TABLE_DIM];
    };
    static_assert(sizeof(TerrainRayFrameGpu) == 48 + sizeof(TerrainRayEntry) * TERRAIN_RAY_TABLE_DIM * TERRAIN_RAY_TABLE_DIM);

    // Per-vertex skinning influences, a parallel stream so MeshVertex stays 48 B. Weights sum to 1.
    struct SkinningVertex
    {
        glm::uvec4 boneIndices;
        glm::vec4 boneWeights;
    };

    // One skinning compute job. Packed each frame into a std430 SSBO after a 16 B header. Offsets are in element units.
    struct SkinningJob
    {
        uint32 baseVertexOffset; // source geometry, MeshVertex units
        uint32 skinVertexOffset; // influences, SkinningVertex units
        uint32 outVertexOffset;  // destination, MeshVertex units
        uint32 vertexCount;
        uint32 paletteOffset;    // bone palette base, mat4 units
        // The output region is 2 x vertexCount: the deformed vertices, then last frame's positions (motion vectors).
        // prevValid 0 = no last frame: the skin writes this frame's positions there too.
        uint32 prevValid;
        uint32 firstGroup;       // the job's first workgroup in the packed dispatch (present())
        uint32 pad;
    };
    static_assert(sizeof(SkinningJob) == 32);
    constexpr uint32 SKINNING_JOB_HEADER_BYTES = 16; // the job buffer's header: [0] = the job count
    // Per-skinned-mesh source data (bind pose), owned by the renderer. spawnSkinnedNode() makes a per-instance output region from it.
    struct SkinnedMeshSource
    {
        uint32 baseVertexOffset; // bind-pose geometry, MeshVertex units
        uint32 skinVertexOffset; // influences, SkinningVertex units
        uint32 vertexCount;
        uint32 indexCount;
        uint32 firstIndex;
        uint16 materialLocalIdx;
        uint16 pipelineIdx;
        uint16 alphaMode;
        Sphere bounds;
        // Index-only LOD chain (lod*[j] = level j+1); the skin preserves vertex order, so any level draws any instance.
        uint8  numLodLevels = 0;
        uint32 lodFirstIndex[MAX_MESH_LODS - 1] = {};
        uint32 lodIndexCount[MAX_MESH_LODS - 1] = {};
        float  lodError[MAX_MESH_LODS - 1] = {};
    };

    constexpr uint32 SKINNING_THREADS_PER_GROUP = 64;

    // Initial mega-buffer sizes; MeshDataManager grows them on demand.
    constexpr size_t INITIAL_VERTEX_DATA = 320ull * 1024 * 1024 / sizeof(RendererVKLayout::MeshVertex) * sizeof(RendererVKLayout::MeshVertex);
    constexpr size_t INITIAL_INDEX_DATA = 64ull * 1024 * 1024;
    constexpr size_t INITIAL_SKINNING_DATA = 64 * 1024 * sizeof(RendererVKLayout::SkinningVertex);
    constexpr uint32 INITIAL_SKINNING_PALETTE = 1024; // mat4 palette entries across all skinned instances
    constexpr uint32 INITIAL_SKINNING_JOBS = 64;      // skinned mesh instances (SkinningJob SSBO entries)

    // ---- Frame UBO ---- (registered in UboBlock.ixx; no C++ struct mirrors it, see FrameUbo.md)
    constexpr uint32 VIEW_CENTER = 0;  // shared passes + desktop; the eyes are 1 (left) and 2 (right)
    constexpr uint32 NUM_UBO_VIEWS = 3;
    // Per-eye index (0/1) to the u_views_*[] index: desktop collapses to VIEW_CENTER; VR maps 0/1 -> 1/2.
    constexpr uint32 eyeToViewIndex(uint32 eye, uint32 viewCount) { return viewCount > 1 ? eye + 1 : VIEW_CENTER; }

    enum class EUboType : uint8 { Float, Uint, Vec2, Vec3, Vec4, Uvec4, Mat4 };

    // The frame UBO buffer's size: every descriptor binds the whole range; the registered block must fit it.
    constexpr uint32 UBO_RANGE = 16384;

    // Tweak-panel lock sections (one TweakLock each). A baked UBO value is lockable when all its sources are locked.
    struct UboLockSection
    {
        const char* name;
        oc::span<const oc::string_view> categories;
    };
    namespace UboLockSections
    {
        constexpr oc::string_view c_sky[] = { "Sky" };
        constexpr oc::string_view c_clouds[] = { "Sky/Clouds" };
        constexpr oc::string_view c_shadows[] = { "Shadows" };
        constexpr oc::string_view c_rt[] = { "RT", "RTAO", "GI" };
        constexpr oc::string_view c_fog[] = { "Fog" };
        constexpr oc::string_view c_ocean[] = { "Ocean" };
        constexpr oc::string_view c_terrainTex[] = { "Terrain/Textures" };
        constexpr oc::string_view c_terrainTess[] = { "Terrain/Tessellation" };
        constexpr oc::string_view c_terrainWater[] = { "Terrain/Water" };
        constexpr oc::string_view c_rivers[] = { "Terrain/Rivers/Surface" };
        constexpr oc::string_view c_grass[] = { "Grass" };
        constexpr oc::string_view c_clutter[] = { "Clutter" };
        constexpr oc::string_view c_foliage[] = { "Trees" };
        constexpr oc::string_view c_rock[] = { "Rocks" };
        constexpr oc::string_view c_lod[] = { "LOD" };
        constexpr oc::string_view c_force[] = { "Force" };
        constexpr oc::string_view c_particles[] = { "Particles" };
        constexpr oc::string_view c_smoke[] = { "Smoke" };
        constexpr oc::string_view c_weather[] = { "Weather" };
        constexpr oc::string_view c_post[] = { "TAA", "Post" };
    }
    inline constexpr UboLockSection c_uboLockSections[] = {
        { "Sky", UboLockSections::c_sky },
        { "Clouds", UboLockSections::c_clouds },
        { "Shadows", UboLockSections::c_shadows },
        { "Ray tracing", UboLockSections::c_rt },
        { "Fog", UboLockSections::c_fog },
        { "Ocean", UboLockSections::c_ocean },
        { "Terrain textures", UboLockSections::c_terrainTex },
        { "Terrain tessellation", UboLockSections::c_terrainTess },
        { "Terrain water", UboLockSections::c_terrainWater },
        { "Rivers", UboLockSections::c_rivers },
        { "Grass", UboLockSections::c_grass },
        { "Clutter", UboLockSections::c_clutter },
        { "Trees", UboLockSections::c_foliage },
        { "Rocks", UboLockSections::c_rock },
        { "LOD", UboLockSections::c_lod },
        { "Force", UboLockSections::c_force },
        { "Particles", UboLockSections::c_particles },
        { "Smoke", UboLockSections::c_smoke },
        { "Weather", UboLockSections::c_weather },
        { "Post", UboLockSections::c_post },
    };
    constexpr uint32 NUM_UBO_LOCK_SECTIONS = (uint32)(sizeof(c_uboLockSections) / sizeof(c_uboLockSections[0]));

    // The generated UBO declaration every shader compile includes; rebuilt by Renderer::applyUboLocks (main thread).
    inline oc::string g_uboDeclaration;
    inline bool g_uboDeclarationCopyStale = true;
    // Per entry name: a hash of its declared state. A shader depends only on the entries its text names.
    inline oc::unordered_map<oc::string, uint64> g_uboEntryStates;

    struct alignas(16) RenderNodeTransform : Transform {};
    struct alignas(16) MeshInstanceOffset {
        Transform transform;
    };

    struct alignas(16) InMeshInstance
    {
        uint32 renderNodeIdx;
        uint32 instanceOffsetIdx;
        uint16 meshIdx;
        uint16 materialIdx;
        uint16 pipelineIndex;
        uint16 alphaMode;
    };
	static_assert(sizeof(InMeshInstance) == 16);

    // Main cull output. The prev* fields feed the motion vectors (instanced_indirect.cs.glsl).
    struct OutMeshInstance
    {
        glm::vec3 translation;
        float scale;
        glm::vec4 quat;
        glm::vec3 prevTranslation;
        float prevScale;
        uint32 meshIdxMaterialIdx;
        uint32 prevVertexDelta;
        uint32 prevQuat[2]; // packSnorm2x16 (x, y), (z, w)
    };
    static_assert(sizeof(OutMeshInstance) == 64);

    // Shadow cull output. alphaTexIdxCascadeMask: alpha-mask texture index (high 16 bits, 0xFFFF = none), cascade mask (low 16).
    struct alignas(16) OutShadowMeshInstance
    {
        glm::vec3 translation;
        float scale;
        glm::vec4 quat;
        uint32 alphaTexIdxCascadeMask;
        uint32 _pad0;
        uint32 _pad1;
        uint32 _pad2;
    };
    static_assert(sizeof(OutShadowMeshInstance) == 48);
    // The shadow cull writes into the main cull's out-instance buffer (the shadow pass is done before the main cull).
    static_assert(sizeof(OutShadowMeshInstance) <= sizeof(OutMeshInstance));

    struct IndirectDrawSequence
    {
        uint32 pipelineIndex;
        uint32 indexCount;
        uint32 instanceCount;
        uint32 firstIndex;
        int32  vertexOffset;
        uint32 firstInstance;
    };
    static_assert(sizeof(IndirectDrawSequence) == 24);

    struct alignas(16) MeshInfo
    {
        glm::vec3 center;
        float radius = 1.0f;
        uint32 indexCount;
        uint32 firstIndex;
        int32  vertexOffset;
        uint32 prevVertexDelta; // skinned: MeshVertex units from a deformed vertex to its last-frame position (0 = not skinned)
    };

    // GPU copy of a MeshLodGroup for the cull shaders. Keep in sync with mesh_lod.inc.glsl.
    struct alignas(16) GpuMeshLodGroup
    {
        uint32 numLods;
        uint32 mesh01; // level 1 << 16 | level 0
        uint32 mesh23; // level 3 << 16 | level 2
        uint32 mesh4;  // level 4 in the low half
        float errors1_4[4];
    };
    static_assert(sizeof(GpuMeshLodGroup) == 32);

    enum class EAlphaMode : uint16
    {
        Opaque = 0,
        Mask   = 1,
        Blend  = 2,
        // Emissive solid colour: MaterialInfo::opacity holds the strength. Only the UNLIT shader reads it.
        Emissive = 3,
    };

    enum class EPipelineIndex : uint16
    {
        LitOpaque      = 0,
        LitTransparent = 1,
        UnlitOpaque    = 2,
        UnlitTransparent = 3,
        Sky            = 4,
        WireframeTransparent = 5,
        GizmoUI        = 6,
        GizmoWorld     = 7,
        TerrainLit     = 8,
        Ocean          = 9,
        LitMasked      = 10,
        TerrainOverlay = 11, // never on a material: the main cull emits it for TerrainLit instances inside the wetness clipmap
        LitRock        = 12,
        River          = 13,
        LitTree        = 14,
        LitTreeVoxel   = 15,
    };
    // Transparent family: the variants whose fragment shaders write colour location 0 only. A DGC execution set needs one
    // fragment output interface, so the cull routes a draw by this family (not by its alpha mode) into the opaque or transparent sequence.
    // Injected into every shader as PIPELINE_TRANSPARENT_MASK (one bit per EPipelineIndex).
    constexpr uint32 PIPELINE_TRANSPARENT_MASK = (1u << (uint32)EPipelineIndex::LitTransparent)
        | (1u << (uint32)EPipelineIndex::UnlitTransparent)
        | (1u << (uint32)EPipelineIndex::Ocean) | (1u << (uint32)EPipelineIndex::TerrainOverlay)
        | (1u << (uint32)EPipelineIndex::River);
    constexpr bool isTransparentPipeline(uint32 pipelineIdx) { return ((PIPELINE_TRANSPARENT_MASK >> pipelineIdx) & 1u) != 0; }

    // MaterialInfo::flags bits.
    constexpr uint32 MATERIAL_FLAG_NO_RAYTRACING = 1u << 31; // instance mask 0 in the TLAS: invisible to all rays
    constexpr uint32 MATERIAL_FLAG_LEAF = 1u << 30; // LitTree / LitTreeVoxel: thin leaves (TreeShading.md)
    constexpr uint32 MATERIAL_FLAG_BC5_NORMAL = 1u << 29; // two-channel BC5 normal map: the shader reconstructs Z
    constexpr uint32 MATERIAL_FLAG_OCEAN = 1u << 28; // ocean water (the Ocean variant's materials)
    constexpr uint32 MATERIAL_FLAG_TERRAIN = 1u << 27; // terrain chunk: colours procedurally; the diffuse slot is a fallback
    // Distance fade (LitTree / LitTreeVoxel only, tree_fade.inc.glsl): start in metres (bits 0..11), width (bits 12..21). See makeDistanceFadeFlags.
    constexpr uint32 MATERIAL_FLAG_FADE_IN = 1u << 24;
    constexpr uint32 MATERIAL_FLAG_DISTANCE_FADE = 1u << 25;
    constexpr uint32 MATERIAL_FADE_BAND_MASK = 0x3FFFFFu; // bits 0..21
    // Faction tint on LitOpaque. It takes bit 0 of the fade band, so it is valid ONLY on a material with no DISTANCE_FADE.
    constexpr uint32 MATERIAL_FLAG_FACTION_TINT = 1u << 0;
    constexpr uint32 makeDistanceFadeFlags(float startMetres, float widthMetres, bool fadeIn)
    {
        const uint32 start = (uint32)(startMetres < 0.0f ? 0.0f : startMetres > 4095.0f ? 4095.0f : startMetres);
        const uint32 width = (uint32)(widthMetres < 1.0f ? 1.0f : widthMetres > 1023.0f ? 1023.0f : widthMetres);
        return MATERIAL_FLAG_DISTANCE_FADE | (fadeIn ? MATERIAL_FLAG_FADE_IN : 0u) | start | (width << 12);
    }
    // Tree shadow billboard: crossed cards for the shadow passes and the TLAS, never the main pass (TreeShadows.md).
    constexpr uint32 MATERIAL_FLAG_BILLBOARD = 1u << 26;
    constexpr float TREE_CARD_BARK = 0.75f; // the billboard mask's cover ends here; the bark share runs from here to 1

    // ---- TLAS instance masks and ray cull masks: a ray hits where they share a bit (gi_tlas_instances.cs.glsl) ----
    constexpr uint32 RT_MASK_SCENE = 0xFB;
    constexpr uint32 RT_MASK_TREE_CARD = 0x02; // a tree's shadow billboard: every ray but RTAO's
    constexpr uint32 RT_MASK_TREE_BARK = 0x04; // a tree's bark mesh: RTAO's rays only
    constexpr uint32 RT_MASK_MOVER = 0xF1;     // a mover (PASS_FLAG_MOVER): every ray but the snow site map's
    constexpr uint32 RT_CULL_SCENE = 0xFB;     // every ray but RTAO's
    constexpr uint32 RT_CULL_AO = 0x05;        // RTAO's rays
    constexpr uint32 RT_CULL_SNOW = 0x0A;      // the snow site map's rays

    // ---- Snow site map (SnowShelter.md) ----
    constexpr uint32 SNOW_SITE_RES = 1024;         // texels per axis (a power of two)
    constexpr float SNOW_SITE_TEXEL = 0.25f;       // m: 256 m of window
    constexpr uint32 SNOW_SITE_SLICES = 64;        // rows refreshed per tick, round-robin
    constexpr float SNOW_SITE_NO_TOP = -1.0e30f;   // the cleared top: nothing over the ground
    constexpr float SNOW_SITE_FOLIAGE_RANGE = 64.0f; // m
    // Class image (R8UI, compute only): what the top is, and the invalidation bits.
    constexpr uint32 SNOW_SITE_CLASS_MASK = 3u;    // the class: 0 = terrain or nothing
    constexpr uint32 SNOW_SITE_CLASS_OBJECT = 1u;  // an object (a roof, a prop)
    constexpr uint32 SNOW_SITE_CLASS_ROCK = 2u;    // a rock, dead wood or a cactus (no cap)
    constexpr uint32 SNOW_SITE_STALE = 4u;         // the top may be gone: no cap
    constexpr uint32 SNOW_SITE_RETRACE = 8u;       // trace on the next tick
    constexpr uint32 MAX_SNOW_SITE_INVALIDATIONS = 32; // a frame's rectangles (the rest merge into the last)

    // ---- Snow caps (SnowObjects.md) ----
    constexpr uint32 SNOW_CAP_TILE = 32;           // site texels per tile side
    constexpr uint32 SNOW_CAP_TILES = SNOW_SITE_RES / SNOW_CAP_TILE; // tile slots per axis (slot = tile & (TILES - 1))
    constexpr uint32 SNOW_CAP_APRON = 8;           // texels around a tile the prepare reads
    constexpr uint32 SNOW_CAP_LODS = 3;            // quads of 1, 2, 4 texels
    // A texel's word: bits 0..15 = the cap's height over the top (fp16, m), then the bits below.
    constexpr uint32 SNOW_CAP_OBJECT = 1u << 16;   // an object top that holds a cap
    constexpr uint32 SNOW_CAP_RAISED = 1u << 17;   // the cap stands over the top here
    constexpr uint32 SNOW_CAP_KEEP0 = 1u << 18;    // the quad with this texel as its min corner is drawn at LOD 0 (+1, +2: LOD 1, 2)
    // One drawn tile (16 B).
    struct alignas(16) SnowCapDraw
    {
        glm::ivec2 tile{ 0 };
        uint32 lod = 0;
        uint32 pad = 0;
    };
    static_assert(sizeof(SnowCapDraw) == 16);

    // ---- Snow deformation (SnowTracks.md): two R32UI toroidal windows, FINE and COARSE. hi16 = offset, lo16 = snowfall stamp ----
    constexpr uint32 SNOW_DEFORM_RES = 1024;              // texels per axis (a power of two)
    constexpr float SNOW_DEFORM_FINE_TEXEL = 0.0625f;     // m
    constexpr float SNOW_DEFORM_COARSE_TEXEL = 0.25f;     // m
    constexpr int SNOW_DEFORM_FINE_STEP = 64;             // texels: a window moves only in whole steps
    constexpr int SNOW_DEFORM_COARSE_STEP = 64;
    constexpr float SNOW_DEFORM_MIN = -2.0f;              // m: the offset's range
    constexpr float SNOW_DEFORM_RANGE = 3.0f;
    constexpr uint32 SNOW_DEFORM_UNDISTURBED = 43690u << 16; // offset 0, stamp 0
    constexpr uint32 MAX_SNOW_DEFORMERS = 4096;           // a frame's stamps (the tail drops)
    // One stamp (32 B, std430): a capsule (a, b are feet points, radius) or a crater (depth in b.x, radius around a).
    // packed: bit 31 = crater, bits 0..15 = the berm's share of the pressed depth (unorm16).
    struct alignas(16) SnowDeformer
    {
        glm::vec3 a{ 0.0f };
        float radius = 0.0f;
        glm::vec3 b{ 0.0f };
        uint32 packed = 0;
    };
    static_assert(sizeof(SnowDeformer) == 32);
    constexpr uint32 SNOW_DEFORMER_CRATER = 1u << 31;

    struct alignas(16) MaterialInfo
    {
		uint32 flags;
        float opacity;
        uint16 diffuseTexIdx;
        uint16 normalTexIdx;
        uint16 metalRoughnessTexIdx;
        uint16 alphaMode;
    };

    // Volumetric fog froxel grid (view-frustum-aligned 3D textures).
    constexpr uint32 VOL_FROXEL_X = 160;
    constexpr uint32 VOL_FROXEL_Y = 90;
    constexpr uint32 VOL_FROXEL_Z = 128;
    // Aerial perspective LUT (aerial_lut.cs.glsl). AERIAL_LUT_Z = the shader's workgroup, one subgroup: keep it at the warp size.
    constexpr uint32 AERIAL_LUT_X = 64;
    constexpr uint32 AERIAL_LUT_Y = 36;
    constexpr uint32 AERIAL_LUT_Z = 32;
    constexpr uint32 MAX_FOG_VOLUMES = 256;
    // Smoke clipmap: one nested cube per cascade, on a brick grid (Smoke.md).
    constexpr uint32 MAX_SMOKE_VOLUMES = 4;       // the cascades
    constexpr uint32 SMOKE_BRICK_CELLS = 8;
    constexpr uint32 SMOKE_MAX_BRICKS = 16;       // per axis
    constexpr uint32 SMOKE_MAX_LOD = 4;
    constexpr float SMOKE_CELL_SIZE = 0.25f;
    constexpr uint32 TERRAIN_DATA_RES = 1024;     // terrain-data map resolution per cascade
    constexpr uint32 TERRAIN_DATA_CASCADES = 2;   // near/fine and far/coarse
    // The terrain-data image layers, RGBA16 UNORM (near, far, climate).
    constexpr uint32 TERRAIN_DATA_LAYERS = 3;
    constexpr uint32 TERRAIN_WET_RES = 1024;    // terrain wetness clipmap texels per axis (power of two; toroidal, slot = lattice & (RES-1))

    // Snowpack table (snow.inc.glsl): snow depth (m) per climate temperature bin and per catch bin, catch-major ([c * TEMP_BINS + t]).
    // Catch 1 must fall ON a bin. Read by device address (u_snow_table). See Snow.md.
    constexpr uint32 SNOW_TABLE_TEMP_BINS = 64;
    constexpr uint32 SNOW_TABLE_CATCH_BINS = 16;
    constexpr float SNOW_TABLE_TEMP_MIN = -40.0f;
    constexpr float SNOW_TABLE_TEMP_MAX = 40.0f;
    constexpr float SNOW_TABLE_CATCH_MAX = 2.5f;
    constexpr uint32 SNOW_TABLE_CELLS = SNOW_TABLE_TEMP_BINS * SNOW_TABLE_CATCH_BINS;
    // Snow cell state: one vec4 per cell after the depths (snowPackCell).
    constexpr uint32 SNOW_STATE_OFFSET = SNOW_TABLE_CELLS * sizeof(float); // bytes (16-B aligned)
    constexpr uint32 SNOW_TABLE_BYTES = SNOW_STATE_OFFSET + SNOW_TABLE_CELLS * 16u;

    // ---- Procedural grass (Grass.md): ring cells around the camera, one indexed draw per cell ----
    constexpr uint32 GRASS_RING_HALF = 8;           // cells per half width of a level's block (even, >= 4)
    constexpr uint32 GRASS_RING_CELLS = 2 * GRASS_RING_HALF;
    constexpr uint32 GRASS_RING_LEVELS = 7;         // at most (3 bits in the record)
    constexpr uint32 GRASS_MAX_PATCHES = GRASS_RING_LEVELS * GRASS_RING_CELLS * GRASS_RING_CELLS; // cell slots = the cull's threads
    constexpr uint32 GRASS_TABLE_DIM = 16;          // the ground-chunk table around the camera, chunks per axis
    constexpr uint32 GRASS_MAX_BLADES = 4096;       // blades per base cell, max
    constexpr uint32 GRASS_BLADE_VERTEX_SHIFT = 5;  // a vertex id is blade << 5 | vertex in the blade
    constexpr uint32 GRASS_LODS = 4;
    // Each LOD halves the one before (grass.inc.glsl grassLodSegments): grass.vs.glsl geomorphs the dropped rows.
    constexpr uint32 GRASS_LOD_SEGMENTS[GRASS_LODS] = { 8, 4, 2, 1 };
    constexpr uint32 GRASS_CULL_GROUP = 64;
    constexpr uint32 GRASS_TYPES = 4;              // the grass types a tuft picks from
    // Terrain noise texture texels per side (also the grass value noise's lattice period).
    constexpr uint32 TERRAIN_NOISE_SIZE = 512;

    static_assert(GRASS_MAX_PATCHES % GRASS_CULL_GROUP == 0, "the cull's dispatch covers every cell slot");
    static_assert(GRASS_RING_HALF % 2 == 0 && GRASS_RING_HALF >= 4, "a level's block must hold the finer one on its own grid");

    // One ring cell: the cull's output, read by the grass VS as instance-rate attributes (firstInstance = its slot).
    struct GrassPatchGpu
    {
        glm::vec2 origin;      // the cell's min corner, world XZ
        glm::vec2 chunkOrigin; // its terrain chunk's origin, world XZ
        uint32 firstVertex;    // the chunk mesh's first vertex in the vertex mega-buffer
        uint32 resLod;         // grid cells per side (bits 0-15) | blade LOD << 16 | level << 18 | next-ring morph bit << 21
        uint32 density;        // the 4 corner densities, unorm8
        uint32 cellTemperature; // packHalf2x16(chunk cell size, mean temperature)
        uint32 snow;           // the 4 corners' ground white, unorm8
        uint32 pad;            // std430: cover's 8-byte alignment
        glm::uvec2 cover;      // 8 x 8 sub-cells, row-major from the min corner: a bit set = a GROUND COVER there (a road or a building:
                               // no blade); bit 32 + n in .y
    };
    static_assert(sizeof(GrassPatchGpu) == 48 && offsetof(GrassPatchGpu, cover) == 40);

    // Per-frame grass table (host-visible; grass_cull.cs.glsl, std430). The clutter cull reads its chunks too.
    struct GrassFrameGpu
    {
        uint32 numLevels;      // ring levels in use (0 = no grass)
        float patchSize;       // m: the base cell
        uint32 pad[2];
        glm::ivec2 tableMin;   // the chunk coordinate of table cell (0, 0)
        uint32 tableDim;       // cells per axis (<= GRASS_TABLE_DIM)
        float chunkSize;       // m
        glm::uvec2 chunks[GRASS_TABLE_DIM * GRASS_TABLE_DIM]; // x = the mesh's first vertex, y = grid cells per side (0 = none)
        glm::vec4 levelBlock[GRASS_RING_LEVELS];   // xy = the block's min corner (world XZ), z = its cell size (m)
        glm::uvec4 levelMesh[GRASS_RING_LEVELS];   // x = the ring's LOD, y = its first index, z = worst-case blades per cell, w = next ring coarser
        glm::uvec4 levelCaster[GRASS_RING_LEVELS]; // the near casters (one LOD coarser): x = first index, y = worst-case blades
        uint32 cellOrder[GRASS_RING_CELLS * GRASS_RING_CELLS]; // a block's cells, nearest its centre first: x | z << 8
    };
    // No padding (std430 block).
    static_assert(sizeof(GrassFrameGpu) == 32 + 8 * GRASS_TABLE_DIM * GRASS_TABLE_DIM + 3 * 16 * GRASS_RING_LEVELS + 4 * GRASS_RING_CELLS * GRASS_RING_CELLS);
    static_assert((32 + 8 * GRASS_TABLE_DIM * GRASS_TABLE_DIM) % 16 == 0);

    // ---- Ground clutter (Procedural/Clutter.md, RendererVK/GroundClutter.md) ----
    constexpr uint32 CLUTTER_CANDIDATES = 256;     // ranked points per patch and type = the cull's workgroup
    constexpr uint32 CLUTTER_MAX_PATCHES = 6400;   // the cull's dispatch (80^2)
    constexpr uint32 CLUTTER_MAX_TYPES = 64;       // GPU types = Placement blocks (the record keeps its index in 8 bits)
    constexpr uint32 CLUTTER_MAX_MESHES = 256;     // variant meshes of every rigid type together
    constexpr uint32 CLUTTER_LODS = 3;             // mesh levels per rigid variant
    constexpr uint32 CLUTTER_FLOWER_LODS = 3;      // flower geometry levels (built in the vertex shader)
    // Flower topologies: 0 = the flowers (CLUTTER_FLOWER_PETALS), 1 = the large one (CLUTTER_FLOWER_BIG_PETALS: ferns).
    // A bucket per (textured, topology, LOD); the textured half is drawn by the alpha-tested pipeline.
    constexpr uint32 CLUTTER_FLOWER_TOPOLOGIES = 2;
    constexpr uint32 CLUTTER_FLOWER_BUCKETS = 2 * CLUTTER_FLOWER_TOPOLOGIES * CLUTTER_FLOWER_LODS;
    constexpr uint32 CLUTTER_MAX_BUCKETS = CLUTTER_FLOWER_BUCKETS + CLUTTER_MAX_MESHES * CLUTTER_LODS;
    constexpr uint32 CLUTTER_PREFIX_GROUP = 1024;  // the prefix pass: ONE workgroup, a thread per bucket
    static_assert(CLUTTER_MAX_BUCKETS <= CLUTTER_PREFIX_GROUP);
    constexpr uint32 CLUTTER_MAX_INSTANCES = 131072; // kept objects per frame (a bucket-local index fits 17 bits)
    constexpr uint32 CLUTTER_LOCAL_BITS = 17;
    // The cull key: the near-caster flag (top bit), the bucket, then the bucket-local index.
    static_assert(CLUTTER_MAX_INSTANCES <= (1u << CLUTTER_LOCAL_BITS) && CLUTTER_MAX_BUCKETS < (1u << (31 - CLUTTER_LOCAL_BITS)));
    constexpr uint32 CLUTTER_SCATTER_GROUP = 256;
    // Forest floor map (ClutterSystem): rgba8 per texel, CLUTTER_FLOOR_DIM^2 texels of CLUTTER_FLOOR_TEXEL metres.
    constexpr uint32 CLUTTER_FLOOR_DIM = 384;
    // Its OCCUPIED channel (A): a trunk or a rock stands there (nothing small grows: the clutter), or a GROUND COVER (a road or a
    // building, Renderer::setGroundCovers: no clutter and no grass). clutter.inc.glsl's FLOOR_* mirror these.
    constexpr uint8 CLUTTER_FLOOR_OCCUPIED = 128;
    constexpr uint8 CLUTTER_FLOOR_COVERED = 255;
    // Canopy map (Renderer::setCanopyMap): CANOPY_MAP_DIM^2 texels over the floor map's square.
    constexpr uint32 CANOPY_MAP_DIM = 192;
    constexpr float CANOPY_MAP_MAX_HEIGHT = 64.0f;
    constexpr float CLUTTER_FLOOR_TEXEL = 1.0f;
    // Flower geometry (clutter_flower.vs.glsl): per LOD, the stem's segments and the petal quads.
    constexpr uint32 CLUTTER_FLOWER_STEM_SEGMENTS[CLUTTER_FLOWER_LODS] = { 4, 2, 1 };
    constexpr uint32 CLUTTER_FLOWER_PETALS[CLUTTER_FLOWER_LODS] = { 16, 8, 4 };
    constexpr uint32 CLUTTER_FLOWER_BIG_PETALS[CLUTTER_FLOWER_LODS] = { 32, 18, 8 };
    // A textured grain ear's strip is this x the ear's width (its awns fan out).
    constexpr float CLUTTER_GRAIN_STRIP_WIDEN = 5.0f;
    // A grain stalk's half width at its top, x the ear's width.
    constexpr float CLUTTER_GRAIN_STALK_HALF_WIDTH = 0.045f;
    // The `Flow` placement term's river speed range (m/s).
    constexpr float RIVER_FLOW_SLOW = 0.5f;
    constexpr float RIVER_FLOW_FAST = 2.5f;

    // The kinds of clutter (ClutterTypeGpu::info.z).
    enum class EClutterKind : uint32 { Pebble = 0, Branch = 1, Mushroom = 2, Flower = 3, Cactus = 4 };
    enum class EFlowerHead : uint32 { Radial = 0, Spike = 1, Umbel = 2, Bell = 3, Reed = 4, Tuft = 5, Grain = 6, Fern = 7, Rosette = 8, Leafy = 9 };

    // One clutter TYPE. The density is the product of its terms; each two-value term is mix(.x, .y, its measure 0..1). Colours are linear.
    struct ClutterTypeGpu
    {
        glm::vec4 climate;   // the ideal climate box: x..y temperature (t01), z..w precipitation (01)
        glm::vec4 placement; // x density (per m^2), y 1 / climate width, z 1 / cluster size (0 = no clusters), w cluster coverage
        glm::vec4 terms0;    // xy Grass, zw Crag
        glm::vec4 terms1;    // xy Beach, zw Canopy
        glm::vec4 terms2;    // xy Trunk, zw RockNear
        glm::vec4 terms3;    // xy Wet, z max slope (rise / run), w min altitude above water (m)
        glm::vec4 terms4;    // xy River (the terrain vertex's u), zw Flow (its v, the river's speed)
        glm::vec4 terms5;    // x the River term's curve, y a flower's u_textures index + 1 (0 = none), zw unused
        glm::vec4 ring;      // x ring radius (m, 0 = none), y ring width (m), z ring cell (m), w chance a cell holds a ring
        glm::vec4 shape;     // x..y scale range, z range (m), w sink (fraction of the mesh height below the ground)
        glm::vec4 albedo0;   // rgb main colour, w roughness
        glm::vec4 albedo1;   // rgb second colour, w ground align 0..1
        glm::vec4 flower;    // x stem height (m at scale 1), y head size (m), z petal width (x the head size), w petal open angle (rad)
        glm::vec4 bound;     // x max density (per m^2), y spots (mushroom), zw Water (dry .. under the water)
        glm::uvec4 info;     // x first mesh, y variant meshes, z kind (EClutterKind), w flower head (EFlowerHead) | petals << 8
    };
    static_assert(sizeof(ClutterTypeGpu) == 15 * 16);

    // One rigid variant mesh (its bounds at scale 1).
    struct ClutterMeshGpu
    {
        glm::uvec4 lods[CLUTTER_LODS]; // x first index, y index count (0 = no such level), z vertex offset
        glm::vec4 bounds;              // x radius, y height (the lowest point is y = 0)
    };
    static_assert(sizeof(ClutterMeshGpu) == 64);

    // A rigid clutter vertex (48 B, its own buffer). The part meaning of normalPart.w depends on the kind.
    struct ClutterVertexGpu
    {
        glm::vec4 posAo;      // xyz position (scale 1, y up, the lowest point at 0), w ambient occlusion 0..1
        glm::vec4 normalPart; // xyz normal, w the part (kind-specific)
        glm::vec4 uv;         // kind-specific texture / shape coordinates
    };
    static_assert(sizeof(ClutterVertexGpu) == 48);

    // One kept object (the cull's output, sorted into its bucket's range): instance-rate vertex attributes.
    struct ClutterInstanceGpu
    {
        glm::vec4 posScale;   // the ground contact point (world), the scale
        glm::uvec4 data;      // xy the rotation quaternion (4 halves), z type | variant << 8 | lod << 16 | snow << 18 | kind << 24, w hash
        glm::uvec4 look;      // albedo, stem and head packing (see the flower and rigid paths in clutter_flower.vs.glsl)
    };
    static_assert(sizeof(ClutterInstanceGpu) == 48);

    // Per-frame clutter frame (host-visible; written in present when changed): the patch grid, counts, flower ranges and the floor map.
    struct ClutterFrameGpu
    {
        glm::vec2 floorOrigin; // world XZ of texel (0, 0)'s min corner
        float floorInvTexel;   // 1 / the texel (m)
        uint32 floorDim;       // texels per axis (0 = no map)
        glm::vec2 gridOrigin;  // the patch grid's min corner
        uint32 gridDim;        // patches per axis (0 = no clutter)
        float patchSize;       // m
        uint32 numTypes;
        uint32 numMeshes;
        float range;           // m: the farthest type's range
        uint32 pad0;
        glm::uvec4 flowerLods[CLUTTER_FLOWER_BUCKETS]; // per flower bucket: x first index, y index count
        uint32 floor[CLUTTER_FLOOR_DIM * CLUTTER_FLOOR_DIM];
    };

    // Inland water map (host-visible per frame slot; Renderer::setRiverWaterMap): river and lake surface Y per texel,
    // or RIVER_WATER_NONE. It carries the water the baked terrain map leaves out.
    constexpr uint32 RIVER_WATER_MAP_DIM = 512;
    constexpr float RIVER_WATER_MAP_TEXEL = 1.25f; // m
    constexpr float RIVER_WATER_NONE = -1.0e9f;
    struct RiverWaterMapGpu
    {
        glm::vec2 origin; // world XZ of texel (0, 0)'s min corner
        float invTexel;   // 1 / the texel (m); always valid, also with dim 0
        uint32 dim;       // texels per axis (0 = no map)
        float height[RIVER_WATER_MAP_DIM * RIVER_WATER_MAP_DIM];
    };

    // River mist sources (Renderer::setRiverMistSources): whitewater stretches near the camera. One thread per stretch (river_mist.cs.glsl).
    constexpr uint32 MAX_RIVER_MIST_SOURCES = 4096;
    struct alignas(16) RiverMistSourceGpu
    {
        glm::vec4 posHalf;  // xyz = world position on the water surface, w = the channel's half-width (m; negative = a fall's plunge pool)
        glm::vec4 flowFoam; // xy = the flow's velocity in XZ (m/s), z = the whitewater 0..1 (x the river's size), w = the stretch's length (m)
    };
    static_assert(sizeof(RiverMistSourceGpu) == 32);
    struct RiverMistSourcesGpu
    {
        uint32 count;
        uint32 pad[3];
        RiverMistSourceGpu sources[MAX_RIVER_MIST_SOURCES];
    };

    // Local participating-media box, submitted per frame (Renderer::addFogVolume).
    struct alignas(16) FogVolumeInfo
    {
        glm::vec3 pos;
        float density;          // extinction added inside the box (1/m); < 0 = a clearing volume
        glm::vec3 halfExtents;
        float edgeSoftness;     // 0..1 fraction of each half extent that fades out
        glm::vec3 albedo;       // scattering tint of this volume's media
        float emissive;         // self-lit glow (radiance per meter at full density)
    };
    static_assert(sizeof(FogVolumeInfo) == 48);

    // Per-frame fog volume buffer: count header + array (vol_scatter.cs.glsl).
    struct alignas(16) FogVolumes
    {
        uint32 count;
        uint32 _pad0, _pad1, _pad2;
        FogVolumeInfo volumes[MAX_FOG_VOLUMES];
    };
    constexpr size_t FOG_VOLUME_HEADER_SIZE = sizeof(RendererVKLayout::FogVolumes) - sizeof(RendererVKLayout::FogVolumeInfo) * RendererVKLayout::MAX_FOG_VOLUMES;

    // One smoke clipmap cascade (index = texture index, 0 = finest). The texture is toroidal (REPEAT addressing): texture uvw = box uvw + wrap.
    struct alignas(16) SmokeVolumeInfo
    {
        glm::vec3 boxMin;       // world (m), on the brick grid of the cascade's LOD
        float cellSize;         // m
        glm::vec3 invSize;      // 1 / the box's size (m)
        float extinction;       // 1/m at density 1
        glm::vec3 wrap;         // the box's first cell's place in the texture (0..1)
        float _pad;
    };
    static_assert(sizeof(SmokeVolumeInfo) == 48);
    struct alignas(16) SmokeVolumes
    {
        uint32 count;           // the cascades
        glm::vec3 cells;        // the cells per axis (every cascade's)
        SmokeVolumeInfo volumes[MAX_SMOKE_VOLUMES];
    };

    // A smoke source (Renderer::addSmokeSource): a sphere that adds density and temperature per second.
    constexpr uint32 MAX_SMOKE_SOURCES = 32;
    struct SmokeSource
    {
        glm::vec3 pos;          // world
        float radius;           // m: full effect inside half of it, none at it
        float rate;             // density per second
        float heat;             // temperature per second
        float _pad0, _pad1;
    };
    static_assert(sizeof(SmokeSource) == 32);

    // One cascade's constants for one simulation frame (smoke_sim.cs.glsl SmokeSimParams, scalar layout).
    struct SmokeSimParams
    {
        glm::vec4 box;          // xyz = the box's min corner (world), w = the cell size (m)
        glm::vec4 wind;         // xyz = the wind (m/s), w = dt (s)
        glm::vec4 forces;       // x = buoyancy, y = pull toward the wind, z = turbulence, w = time
        glm::vec4 rates;        // x = density kept, y = temperature kept, z = velocity kept, w = 1 / turbulence size
        glm::vec4 extra;        // x = density thinning where the field expands, y = smoke weight, w = a source's least radius (cells)
        glm::ivec4 cells;       // xyz = cells per axis, w = flags (1 coarsest, 2 new map, 4 fog fills every cell), bits 8+ = blast count
        glm::ivec4 wrap;        // xyz = the box's first cell's texel, w = disturber count
        glm::ivec4 scroll;      // xyz = the box's min minus last frame's, in cells; w = source count
        glm::vec4 coarseBox;    // the next coarser cascade: xyz = its min corner
        glm::vec4 coarseWrap;   // xyz = its wrap (0..1)
        glm::vec4 coarseInvSize; // xyz = 1 / its size (m)
        glm::vec4 fog;          // ground fog in the clipmap: x = 1 / extinction (0 = none), z = density variation
        glm::vec4 fogNoise;     // variation noise: xyz = drift (m), w = 1 / its size (1/m)
        uint64 disturbers;      // SmokeDisturber[]
        uint64 sources;         // SmokeSource[]
        uint64 blasts;          // SmokeBlast[]
        uint64 _pad;            // the shader reads an element at 16-byte alignment
    };
    static_assert(sizeof(SmokeSimParams) == 240);

    // A body that moves the smoke: inside the sphere the air takes its velocity.
    constexpr uint32 MAX_SMOKE_DISTURBERS = 32;
    struct SmokeDisturber
    {
        glm::vec3 pos;          // world
        float radius;           // m: full effect inside half of it, none at it
        glm::vec3 velocity;     // m/s
        float strength;         // 0..1
    };
    static_assert(sizeof(SmokeDisturber) == 32);

    // A smoke blast (Renderer::addSmokeBlast): the air inside the core expands at `rate`.
    constexpr uint32 MAX_SMOKE_BLASTS = 8;
    struct SmokeBlast
    {
        glm::vec3 pos;          // world
        float radius;           // m: the core
        float rate;             // 1/s: the core's volume gained per volume, this step
        float _pad0, _pad1, _pad2;
    };
    static_assert(sizeof(SmokeBlast) == 32);

    // Point light (width 0) or rectangular area light (width > 0, height encoded in the length of direction).
    struct alignas(16) LightInfo
    {
        glm::vec3 pos;
        float radius;
        glm::vec3 color; // above 1.0f for higher intensity light
        float width;
        glm::vec3 direction;
        float rotation;
    };
    static_assert(sizeof(LightInfo) == 48);
}