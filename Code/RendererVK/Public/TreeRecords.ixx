export module RendererVK:TreeRecords;

import Core;
import Core.glm;

// World tree record API types (Renderer::setTreeRecordTypes / addTreeRecordChunk / treeRecordStats). The GPU pool is TreeRecordPool.

// One record type as the far volume sees it. MIRRORED in tree_volume_splat.cs.glsl, tree_volume_records.cs.glsl and tree_volume_far.cs.glsl:
// keep the layout in step with them. mass 0 = not in the volume. albedo.w = 0: a solid rock type (colour from the climate's bedrock).
export constexpr uint32 TREE_RECORD_PROFILE_BINS = 32;
export constexpr uint32 TREE_RECORD_MAX_VARIANTS = 8;
export constexpr uint32 TREE_RECORD_MAX_BUSHES = 8;
export struct TreeRecordTypeGpu
{
    glm::vec4 albedo{ 0.0f };
    float mass = 0.0f;          // m^2: the extinction's integral over the tree, at the mean size (the profile's)
    float height = 0.0f;        // m: the profile's top
    float radius = 0.0f;        // m: the crown's horizontal radius at scale 1 (the mass splat's footprint)
    float sizeVariation = 0.0f; // the scale: mix(scale.x, scale.y, u) x 2^(+-this)
    glm::vec2 scale{ 1.0f };
    uint32 numVariants = 0;
    uint32 numBushes = 0;       // trees: their bush types
    float bushesPerTree = 0.0f;
    float bushRadius = 1.5f;
    float pad0 = 0.0f, pad1 = 0.0f;
    uint32 variantType[TREE_RECORD_MAX_VARIANTS] = {}; // the world set's volume type of each variant
    float variantMass[TREE_RECORD_MAX_VARIANTS] = {};  // m^2 at scale 1
    uint32 bushTypes[TREE_RECORD_MAX_BUSHES] = {};     // RECORD types
    float shape[TREE_RECORD_PROFILE_BINS] = {};        // 1/m
};
static_assert(sizeof(TreeRecordTypeGpu) == 64 + TREE_RECORD_MAX_VARIANTS * 8 + TREE_RECORD_MAX_BUSHES * 4 + TREE_RECORD_PROFILE_BINS * 4);

// A chunk's ground heights (TREE_RECORD_GROUND_RES^2 over the chunk, corners included), stored in the pool right before the chunk's records.
// Layout: word 0 = minimum (float bits), word 1 = step per unit (float bits), then 16-bit units, two per word. MIRRORED in tree_record.inc.glsl.
export constexpr uint32 TREE_RECORD_GROUND_RES = 17;
export constexpr uint32 TREE_RECORD_GROUND_WORDS = 2 + (TREE_RECORD_GROUND_RES * TREE_RECORD_GROUND_RES + 1) / 2;

export struct TreeRecordStats
{
    uint32 chunks = 0;
    uint64 records = 0;
    uint64 usedBytes = 0;    // in blocks, incl. the round-up
    uint64 poolBytes = 0;
    uint64 pendingBytes = 0; // removed, not reusable yet
    uint32 refused = 0;      // add() calls the pool had no room for (since the last reset)
};
