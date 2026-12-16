export module Force:ForceSystem;

import Core;
import Core.glm;
import RendererVK;
import Threading;
import Settings;
export import :Emitter; // ForceEmitter

// Forcefield bubble manager (Globals::forceSystem). Emitters project analytic influence fields; the drawn surface
// is the equal-field equilibrium between teams. See Docs/Context/Force/CONTEXT.md.
// update() runs on the main thread and is the only place renderer emitter state is written. ForceEmitter setters
// write only the instance's own slot, so they are safe from the parallel entity pass.

// CPU mirrors of the shader field math (force_field.inc.glsl), used by the readbacks and the debug rings.
float forceDistributionGain(float t, float D);
float forceReferenceBudget();

// CPU emitter instances, far above the renderer's MAX_FORCE_EMITTERS GPU slots: only ACTIVE emitters hold a slot.
// m_emitters is RESERVED to this at initialize(), so it never reallocates under a lock-free resolveEmitter.
export constexpr uint32 MAX_FORCE_INSTANCES = 32768;

// RAII handle to a world-space point query: which team's bubble contains the point. Results are GPU-computed, a few frames latent.
export class ForceQuery final
{
public:
    ForceQuery() = default;
    ForceQuery(ForceQuery&& move) noexcept : m_handle(move.m_handle) { move.m_handle = 0; }
    ForceQuery& operator=(ForceQuery&& move) noexcept;
    ForceQuery(const ForceQuery&) = delete;
    ~ForceQuery() { destroy(); }

    bool isValid() const { return m_handle != 0; }
    void destroy();

    // Safe from the parallel entity update (writes only this instance's own slot).
    void setPosition(const glm::vec3& pos);

    struct Result
    {
        uint32 owningTeam = 0;      // strongest team at the point (meaningful when inside)
        bool inside = false;        // inside owningTeam's bubble
        float ownField = 0.0f;      // strongest team's field, written even outside bubbles (the density readout)
        float opposingField = 0.0f; // best opposing team's field
        bool valid = false;         // false until the first readback lands

        float density() const { return ownField; }
    };
    Result getResult() const; // latched by update()

private:
    friend class ForceSystem;
    explicit ForceQuery(uint64 handle) : m_handle(handle) {}
    uint64 m_handle = 0;
};

export class ForceSystem final
{
public:
    void initialize(); // call from main before world spawns
    // Pushes emitter and query state to the renderer and latches the readbacks. Call once per frame, after world.update.
    void update(Renderer& renderer, float deltaSec);
    // Joins the merge job that update() kicked (one frame pipelined). Call at the main loop top, before entity-change drains.
    void joinMerge();

    // direction matters only for focus > 0. output must exceed the iso threshold for a bubble to exist. See The field in CONTEXT.md.
    ForceEmitter createEmitter(uint32 team, const glm::vec3& pos, const glm::vec3& direction,
        float output, float reach, float focus = 0.5f, float distribution = 0.5f, float width = 1.0f);
    ForceQuery createQuery(const glm::vec3& pos);

    // ---- THE BAKED PRESSURE FIELD ("Force/Bake" tweaks) ----
    struct FieldSample
    {
        bool valid = false;   // false = bake disabled or nothing published yet
        bool inside = false;  // inside owningTeam's bubble at the bake height
        uint32 owningTeam = 0;
        float field = 0.0f;   // strongest team's field (the density readout)
        float opposing = 0.0f; // strongest field of any other team
        glm::vec3 opposingGradient{ 0.0f }; // planar (XZ)
    };
    // Worker-safe between updates. Outside every chunk reads as zero field.
    FieldSample sampleBakedField(const glm::vec3& pos, uint32 team) const;

    uint32 getNumEmitters() const { return m_numLiveEmitters; }
    uint32 getNumMergeGroups() const { return (uint32)m_settings.statGroups; }
    uint32 getNumMergedEmitters() const { return (uint32)m_settings.statMerged; }
    const ForceFieldParams& getParams() const { return m_params; }

    // Live team count (2..MAX_FORCE_TEAMS). A game-mode setting, not a tweak. Call before the mode's world spawns.
    void setNumTeams(uint32 numTeams);
    uint32 numTeams() const { return m_params.numTeams; }
    // Iso reduction for the draw-box shrink. Read by upload workers, written only between passes.
    float visibleBoundsIsoFrac() const { return m_settings.visibleBoundsIsoFrac; }


private:
    friend class ForceEmitter;
    friend class ForceQuery;

    // The bubble light: one point light per bubble (or per merge group). See The bubble light in ForceMerging.md.
    // Large bubbles merge their lights through clusters (clusterBubbleLights).
    struct BubbleLight
    {
        float fade = 0.0f;        // 0..1
        glm::vec3 center{ 0.0f }; // last lit centre and radius: the fade-out's anchor
        float radius = 0.0f;
    };
    struct BubbleLightRecord
    {
        glm::vec3 pos{ 0.0f };
        float range = 0.0f;
        float intensity = 0.0f;
    };
    struct EmitterInstance
    {
        uint32 generation = 0; // 0 = free slot
        RenderForceEmitter rendererSlot; // held only while active; minted and retired by update()
        uint32 team = 0;
        bool active = true;
        bool analyticReadback = false;
        bool bubbleLight = true;
        // Dark-and-settled flags, one per pass that owns a reset. Keep them in the FIRST cache line: a dark emitter
        // then costs each pass one read and no write.
        bool uploadSettled = false;
        bool boundsSettled = false;
        float output = 1.0f;  // the SET output; the field uses liveOutput() = output x ramp
        // Activation ramp: 0 while gated off, climbing to 1 over "Activate ramp (s)". See The activation ramp in CONTEXT.md.
        float ramp = 0.0f;
        float reach = 1.0f;
        float focus = 0.0f;
        float distribution = 0.5f;
        float width = 1.0f;
        float shellAlpha = 1.0f;
        // Cached shape budget integral, refreshed when focus or distribution changes.
        float distNormE = 1.0f;
        float distNormFocus = -1.0f;
        float distNormD = -1.0f;
        glm::vec3 pos{ 0.0f };
        glm::vec3 dir{ 0.0f, 1.0f, 0.0f };
        glm::vec3 appliedForce{ 0.0f }; // latched from the readback
        float pressure = 0.0f;
        // Merging. updateMerging owns the fields below; mergeable is the opt-out. Membership state machine: ForceMerging.md.
        enum class EMergeState : uint8 { Own, Joining, Merged, Leaving };
        bool mergeable = true;
        EMergeState mergeState = EMergeState::Own;
        uint32 group = 0;               // 1 + m_groups index while Joining/Merged, 0 = Own/Leaving
        float blend = 0.0f;             // transition progress
        glm::vec3 bubbleCenter{ 0.0f }; // bounding sphere of the uncontested iso bubble, refreshed each update
        float bubbleRadius = 0.0f;      // 0 = no bubble: never merges
        glm::vec3 prevBubbleCenter{ 0.0f };
        bool bubbleValid = false;
        bool candidate = false;         // mergeable with a bubble this frame
        // Bounds cache: the profile re-evaluates only when a shape parameter or the iso threshold changes.
        float boundsOutput = -1.0f, boundsReach = -1.0f, boundsFocus = -1.0f, boundsDist = -1.0f, boundsWidth = -1.0f, boundsIso = -1.0f;
        BubbleLight light;
        uint32 lightCluster = 0;        // 1 + m_lightClusters index; written by the merge job
        glm::vec3 blendFromCenter{ 0.0f }; // transition start sphere
        float blendFromRadius = 0.0f;
        glm::vec3 blendCenter{ 0.0f };     // the sphere uploaded last frame
        float blendRadius = 0.0f;
    };
    // Merge group: one GPU sphere covering its members' iso bubbles. The displayed sphere eases toward the target.
    struct MergeGroup
    {
        uint32 generation = 0; // 0 = free slot
        RenderForceEmitter rendererSlot;
        uint32 team = 0;
        oc::vector<uint32> members; // emitter indices; pruned lazily
        glm::vec3 targetCenter{ 0.0f };
        float targetRadius = 0.0f;
        float targetOutput = 0.0f;
        glm::vec3 center{ 0.0f };  // displayed
        float coverRadius = 0.0f;  // displayed iso radius
        float output = 0.0f;       // displayed (unfolded) output
        float reach = 0.0f;        // uploaded sphere's reach; pos = center - up * reach / 2
        float sumOutput = 0.0f;    // members' summed output: the shared-readback force split
        float shellAlpha = 1.0f;
        glm::vec3 appliedForce{ 0.0f };
        float pressure = 0.0f;
        bool dissolve = false;          // set by the cover pass, acted on serially (renderer slot)
        BubbleLight light;
    };
    struct QueryInstance
    {
        uint32 generation = 0; // 0 = free slot
        RenderForceQuery rendererSlot;
        glm::vec3 pos{ 0.0f };
        ForceQuery::Result result;
    };

    // Returns the factor Output is multiplied by before upload: referenceBudget / (shapeBudget * width^2).
    float refreshDistributionScale(EmitterInstance& inst) const;
    EmitterInstance* resolveEmitter(uint64 handle);
    const EmitterInstance* resolveEmitter(uint64 handle) const;
    QueryInstance* resolveQuery(uint64 handle);
    void destroyEmitter(uint64 handle);
    void destroyQuery(uint64 handle);
    void debugDrawEmitter(Renderer& renderer, const EmitterInstance& inst) const;
    // Runs on the upload jobs (own instance and slot only), or serially in update() for an emitter that just took a slot.
    void uploadEmitter(Renderer& renderer, EmitterInstance& inst, float blendStep);
    // CPU mirror of the force_emitter.cs integral, over the PUBLISHED pressure bake. Worker-safe.
    void bakedReadback(EmitterInstance& inst, const RendererVKLayout::ForceEmitterGpu& gpu) const;

    // The merge job body. No renderer access. Phases: ForceMerging.md, The passes.
    void updateMerging(float deltaSec);
    // Inline under minParallel items, parallelFor above it. fn(begin, end) either way.
    template<typename Func>
    void runPass(uint32 count, uint32 grain, uint32 minParallel, JobProfile profile, Func&& fn)
    {
        if (count < minParallel)
        {
            ProfileScope scope(profile.name, profile.category);
            fn(0u, count);
        }
        else
            Globals::jobSystem.parallelFor(0u, count, grain, profile, fn);
    }
    // Owner-sliced staging: one slot per chunk the pass hands out. fn reads `slots[begin / grain]`; the drain walks passSlots().
    static uint32 passSlots(uint32 count, uint32 grain, uint32 minParallel)
    {
        return count < minParallel ? 1u : JobSystem::numChunks(count, grain);
    }
    template<typename T>
    static void prepareSlots(oc::vector<T>& slots, uint32 n)
    {
        if (slots.size() < n)
            slots.resize(n);
        for (uint32 i = 0; i < n; ++i)
            slots[i].clear();
    }
    // On jobs: writes inst and the chunk's candidate slots.
    void refreshBubbleBounds(EmitterInstance& inst, oc::vector<uint32>& candidates, oc::vector<uint32>& lightCandidates);
    uint32 createGroup(uint32 team);
    void dissolveGroup(uint32 groupIdx);
    void beginJoin(EmitterInstance& inst, uint32 groupIdx, const glm::vec3& fromCenter, float fromRadius);
    void beginLeave(EmitterInstance& inst, const glm::vec3& fromCenter, float fromRadius);
    bool recomputeCover(MergeGroup& group); // targets; false = fewer than minMembers live members remain
    void smoothGroup(MergeGroup& group, float deltaSec);
    // Reach of a focus-0.5 sphere whose visible iso radius is `radius` at `output`; 0 = no bubble.
    float sphereReach(float radius, float output) const;
    // Baked field: chunk selection and the publish. Both main-thread inside update().
    void buildBakeChunks(Renderer& renderer);
    void publishBake(Renderer& renderer);
    // Radius a group sphere at `center` needs to cover this member (no margin).
    float memberCover(const EmitterInstance& m, const glm::vec3& center) const
    {
        return m_merge.spreadScale * glm::distance(m.bubbleCenter, center) + m_merge.radiusScale * m.bubbleRadius;
    }
    void debugDrawGroup(Renderer& renderer, const MergeGroup& group) const;
    static float liveOutput(const EmitterInstance& inst) { return inst.output * inst.ramp; }
    // Steps the fade toward lit / dark. shellAlpha scales the light. push false = step only (the cluster pushes the light).
    // Worker-safe.
    void stepBubbleLight(Renderer& renderer, BubbleLight& light, bool lit, const glm::vec3& center,
        float radius, uint32 team, float deltaSec, float shellAlpha, bool push = true) const;
    // false = dark.
    bool bubbleLightRecord(const BubbleLight& light, float shellAlpha, BubbleLightRecord& out) const;
    glm::vec3 bubbleLightColor(uint32 team) const;

    // ---- LIGHT MERGING ("Force/Glow/Bubble light merge") ----
    struct LightCandidate
    {
        glm::vec3 center{ 0.0f };
        float radius = 0.0f;
        uint32 idx = 0;
        uint32 team = 0;
    };
    struct LightCluster
    {
        uint32 first = 0; // into m_lightClusterMembers
        uint32 count = 0;
        uint32 team = 0;
    };
    void clusterBubbleLights(uint32 numStagingSlots);
    // Main thread in update(), after the upload pass stepped each member's fade. One light per cluster.
    void pushClusterLights(Renderer& renderer) const;
    oc::vector<oc::vector<uint32>> m_lightStaging; // per bounds-pass chunk (owner-sliced)
    oc::vector<LightCandidate> m_lightCandidates;
    oc::vector<uint32> m_lightOrder;               // candidate indices by centre x (the window search)
    oc::vector<uint8> m_lightTaken;
    oc::vector<LightCluster> m_lightClusters;
    oc::vector<oc::pair<uint32, uint32>> m_lightClusterMembers; // (emitter index, generation)

    // Create and destroy run concurrently from spawn jobs; m_createMutex guards the free lists and generation counter.
    // m_emitters and m_queries are RESERVED at initialize(), so growth never reallocates under a concurrent resolve.
    std::mutex m_createMutex;
    oc::vector<EmitterInstance> m_emitters; // indexed by handle low 32 bits; slots recycled by generation
    oc::vector<uint32> m_freeEmitters;
    oc::vector<QueryInstance> m_queries;
    oc::vector<uint32> m_freeQueries;
    oc::vector<MergeGroup> m_groups;
    oc::vector<uint32> m_freeGroups;
    // Join pass staging: per-chunk pairs (i << 32 | j, i < j), drained by the serial union pass.
    oc::vector<oc::vector<uint64>> m_pairStaging;
    // Candidate cell list for the neighbour pass. Cell = 2 x the join radius, so a 3x3x3 neighbourhood holds every partner.
    oc::vector<oc::vector<uint32>> m_candidateStaging;
    // Renderer slot churn: the upload jobs stage the emitter index; update() applies it serially, since the renderer's
    // create/destroy grow the vectors those jobs index.
    struct SlotChurn
    {
        oc::vector<uint32> acquire;
        oc::vector<uint32> release;
        void clear() { acquire.clear(); release.clear(); }
    };
    static constexpr uint32 c_uploadGrain = 64; // the "Force upload" parallelFor's grain (slots index by it)
    oc::vector<SlotChurn> m_slotChurn;
    oc::vector<oc::pair<uint64, uint32>> m_cells;
    oc::atomic<uint32> m_maxJoinRadiusBits = 0; // float bits (positive floats order as uints)
    JobCounter m_mergeCounter; // the in-flight merge job
    bool m_mergeKicked = false;
    float m_mergeDeltaSec = 0.0f;
    oc::vector<RenderForceEmitter> m_retiredGroupSlots; // dissolved on the job; destroyed on main in update()
    uint32 m_numLiveEmitters = 0;
    uint32 m_numSlottedEmitters = 0; // of those, the ACTIVE ones holding a renderer slot
    uint32 m_generationCounter = 1;
    bool m_slotCapWarned = false;     // printed once per starvation stretch
    bool m_instanceCapWarned = false;

    // Baked field state (see sampleBakedField).
    bool m_bakePublished = false;
    bool m_bakeCapWarned = false;
    oc::vector<glm::ivec4> m_bakeChunkScratch;
    // Chunk-key set: stamp-cleared open addressing, first-seen keys land in `unique`. PerWorker on purpose: the table is
    // fixed-size, so few full slots beat one per chunk (ForceMerging.md, The passes).
    struct BakeKeySet
    {
        static constexpr uint32 SIZE = 4096; // power of two
        oc::vector<uint64> keys;
        oc::vector<uint32> stamps;
        uint32 stamp = 0;
        oc::vector<uint64> unique;
        bool dirty = false; // an over-probed append happened: `unique` may hold duplicates
        void begin();
        void insert(uint64 key);
    };
    PerWorker<BakeKeySet> m_bakeKeyStaging;
    BakeKeySet m_bakeMerge;
    // Published chunk lookup: a dense uint16 grid over the chunk bounds, else the sorted keys and a binary search.
    oc::vector<uint16> m_bakeGrid;                  // chunk index or UINT16_MAX
    glm::ivec2 m_bakeGridLo{ 0 };
    glm::ivec2 m_bakeGridSize{ 0 };                 // 0 = the sorted fallback is live
    oc::vector<oc::pair<uint64, uint32>> m_bakeSorted; // (key, chunk index), by key
    static constexpr uint32 MAX_BAKE_GRID_CELLS = 32768; // 64 KB of uint16
    uint32 findBakeChunk(int bx, int bz) const;      // UINT32_MAX = no chunk
    oc::vector<glm::vec4> m_bakeData;               // published readback copy, sized once to the cap: never resized

    ForceFieldParams& m_params = Globals::settings.force; // pushed to the renderer every update
    ForceSystemSettings& m_settings = Globals::settings.forceSystem; // writes only the stats
    const ForceMergeSettings& m_merge = Globals::settings.forceSystem.merge;
};

export namespace Globals
{
OC_INIT_SEG(OC_SEG_GPU_EFFECTS)
    ForceSystem forceSystem;
}
