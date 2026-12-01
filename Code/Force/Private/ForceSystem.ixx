export module Force:ForceSystem;

import Core;
import Core.glm;
import RendererVK;
import Threading;
import Settings;
export import :Emitter; // the ForceEmitter handle (Emitter.ixx / Emitter.cpp)

// Forcefield bubble manager (Globals::forceSystem). Emitters project analytic influence-field
// "bubbles": same-team fields SUM (metaball merging), a point belongs to a team where that team's
// field beats the iso threshold and every other team's field, and the bubble surface is the
// equal-field equilibrium between teams - squish and focused-lobe "pierce" fall out of the math,
// no simulation. The renderer ray-marches the surface (ForceFieldPipeline); per-emitter applied
// force and point queries are computed on the GPU and read back ~2 frames latent.
// update() runs once per frame on the main thread (after the entity update, before present) and is
// the only place renderer emitter state is written; ForceEmitter::setTransform/setOutput/... only
// store into the instance's own slot, so they are safe from the parallel entity update pass (one
// writer per instance). create/destroy are main-thread.

// The CPU mirrors of the shader's field math, shared with the ForceEmitter handle's readbacks
// (Emitter.cpp). Module linkage, not exported; bodies in ForceSystem.cpp.
float forceDistributionGain(float t, float D); // the axial density bump (force_field.inc.glsl forceDistributionGain)
float forceReferenceBudget();                  // the plain sphere's budget integral every shape is folded onto

// CPU emitter instances - DELIBERATELY far above the renderer's MAX_FORCE_EMITTERS GPU slots.
// Every unit in a co-op map carries a bubble (the "Max enemy units" cap is 25000), but only the
// ones the SIM LOD keeps ACTIVE hold a renderer slot; the rest are instance-only and cost nothing
// on the GPU. m_emitters is RESERVED to this at initialize(), so it never reallocates under a
// lock-free resolveEmitter (32768 x ~192 B = ~6 MB).
export constexpr uint32 MAX_FORCE_INSTANCES = 32768;

// RAII handle to a registered world-space point query: "which team's bubble (after deformation)
// contains this point?" Results are GPU-computed and land ~2 frames after the position is set.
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
        uint32 owningTeam = 0;      // strongest team at the point (only meaningful when inside)
        bool inside = false;        // inside owningTeam's bubble (field > iso and beats all others)
        float ownField = 0.0f;      // the STRONGEST team's field at the point - written even when
                                    // not inside any bubble (below iso), so it doubles as the
                                    // density readout; the debug density view heat-maps this value
        float opposingField = 0.0f; // best opposing team's field strength
        bool valid = false;         // false until the first readback for this slot lands

        // The field density at the point (the "Density" debug view's value): the strongest team's
        // field strength, meaningful inside AND outside bubbles.
        float density() const { return ownField; }
    };
    Result getResult() const; // latched by ForceSystem::update, ~2 frames old

private:
    friend class ForceSystem;
    explicit ForceQuery(uint64 handle) : m_handle(handle) {}
    uint64 m_handle = 0;
};

export class ForceSystem final
{
public:
    void initialize(); // call from main before world spawns
    // Pushes every live emitter's GPU config + the query positions to the renderer and latches the
    // GPU readbacks (applied forces, query results). Call once per frame from the main loop, after
    // world.update, before present.
    void update(Renderer& renderer, float deltaSec);
    // The merge pass (updateMerging) runs as ONE job PIPELINED A FRAME: update() kicks it after the
    // upload, over this frame's post-sim emitter state, and joinMerge() (main loop top, right after
    // the UI join - before input/entity-change drains can create or destroy emitters) joins it, so
    // it overlaps present + the fence wait instead of anything main needs. The group spheres and
    // member transitions the next upload uses are therefore ONE FRAME behind the emitters - a few
    // cm at unit speeds, inside the cover margin, and every membership rule has hysteresis. The
    // job never touches the renderer: group slots are allocated/retired on main inside update().
    void joinMerge();

    // direction only matters with focus > 0 (focus 0 = spherical bubble). output must exceed the
    // iso threshold for a bubble to exist at all; reach is the field's hard falloff-to-zero radius
    // (the visible bubble is smaller: r = reach * sqrt(1 - sqrt(iso/output))).
    ForceEmitter createEmitter(uint32 team, const glm::vec3& pos, const glm::vec3& direction,
        float output, float reach, float focus = 0.5f, float distribution = 0.5f, float width = 1.0f);
    ForceQuery createQuery(const glm::vec3& pos);

    // ---- THE BAKED PRESSURE FIELD ("Force/Bake" tweaks) ----
    // A sparse CPU-side sampling of EVERY team's field: update() selects 16 m XZ chunks from the
    // live emitters'/groups' support boxes, the GPU evaluates 16x16 samples per chunk at "Sample
    // height" (force_bake.cs), and update() republishes the paired readback copy - so ANY number
    // of consumers sample field force/exposure with plain bilinear taps and NO per-consumer GPU
    // slot (the swarm-unit replacement for per-unit ForceQueries).
    struct FieldSample
    {
        bool valid = false;   // false = bake disabled or nothing published yet (callers fall back)
        bool inside = false;  // inside owningTeam's bubble at the bake height
        uint32 owningTeam = 0;
        float field = 0.0f;                 // the STRONGEST team's field (owningTeam's), meaningful
                                            // outside bubbles too - the density readout
        float opposing = 0.0f;              // strongest field of any team != the sampled team
        glm::vec3 opposingGradient{ 0.0f }; // planar (XZ) gradient of that field
    };
    // Worker-safe between updates (the published containers only mutate in update(), after the
    // entity pass). A position outside every chunk reads as ZERO field - correct by construction,
    // the chunks cover every support box. ~3 frames latent end to end.
    FieldSample sampleBakedField(const glm::vec3& pos, uint32 team) const;

    uint32 getNumEmitters() const { return m_numLiveEmitters; }
    uint32 getNumMergeGroups() const { return (uint32)m_settings.statGroups; }
    uint32 getNumMergedEmitters() const { return (uint32)m_settings.statMerged; }
    const ForceFieldParams& getParams() const { return m_params; }

    // The LIVE team count (2..MAX_FORCE_TEAMS) - a GAME-MODE setting, not a tweak (co-op = 2):
    // the renderer recompiles the force shaders and remakes the team-sized bake volume/buffers
    // when the pushed params change (one device idle). Team values on emitters/queries clamp
    // below it. Call before the mode's world spawns (main thread).
    void setNumTeams(uint32 numTeams);
    uint32 numTeams() const { return m_params.numTeams; }
    // The proxy/interval draw-box shrink's iso reduction (packVisibleBounds in ForceSystem.cpp; read
    // from the upload workers, written only by the tweak panel between passes). 0 = off.
    float visibleBoundsIsoFrac() const { return m_settings.visibleBoundsIsoFrac; }


private:
    friend class ForceEmitter;
    friend class ForceQuery;

    // THE BUBBLE LIGHT: every bubble - an emitter's own iso bubble, or a merge GROUP's sphere in
    // place of its members' - carries one point light at its centre, sized by its radius (range =
    // radius x "Bubble light range", intensity = "Bubble light intensity" x radius^2, so the rim
    // brightness is the same at every size), in the team colour. It FADES in and out over "Bubble
    // light fade" (a member's own light crossfades into its group's as it joins), and the
    // fade-out keeps playing at the last centre/radius after the bubble is gone. Per-frame light
    // records, pushed from the upload jobs (lock-free). There is no light count budget: the
    // merging already collapses an overlapping crowd into ONE bubble.
    // LARGE bubbles never group (over "Max group radius": the emitter buildings), so their LIGHTS merge on their own: see
    // clusterBubbleLights. A clustered emitter still steps its own fade, but its light goes out through its cluster's one
    // light (pushClusterLights).
    struct BubbleLight
    {
        float fade = 0.0f;        // 0..1
        glm::vec3 center{ 0.0f }; // last lit centre / radius: the fade-out's anchor
        float radius = 0.0f;
    };
    // The point light one bubble light pushes this frame (bubbleLightRecord).
    struct BubbleLightRecord
    {
        glm::vec3 pos{ 0.0f };
        float range = 0.0f;
        float intensity = 0.0f;
    };
    struct EmitterInstance
    {
        uint32 generation = 0; // 0 = free slot
        RenderForceEmitter rendererSlot; // ONLY while active: minted/retired by update(), never at create
        uint32 team = 0;
        bool active = true; // see ForceEmitter::setActive
        bool analyticReadback = false; // see ForceEmitter::setAnalyticReadback
        bool bubbleLight = true;       // see ForceEmitter::setBubbleLight
        // DARK AND SETTLED, one flag per pass that owns a reset (the upload / the merge bounds):
        // set once that pass has written a gated-off, faded-out emitter's rest state, cleared the
        // next time it sees it live. On a big co-op map most instances are dark, so with these in
        // the FIRST cache line (in existing padding) a dark emitter costs each pass one read and
        // NO write - instead of re-dirtying three lines of rest state every frame.
        bool uploadSettled = false;
        bool boundsSettled = false;
        float output = 1.0f;  // the SET output; the field uses liveOutput() = output x ramp
        // ACTIVATION RAMP: 0 while gated off, climbing to 1 over "Activate ramp (s)" once active,
        // so a bubble GROWS in (the SIM LOD tier edge, a fresh spawn) instead of popping at full
        // size - the field, the iso bounds (and so the bubble light), the merge weights all read
        // the ramped output.
        float ramp = 0.0f;
        float reach = 1.0f;
        float focus = 0.0f;
        float distribution = 0.5f;
        float width = 1.0f;
        float shellAlpha = 1.0f;
        // Cached gain-weighted shape budget integral (1D quadrature; depends only on focus +
        // distribution, refreshed when either changes; width scales the total analytically).
        float distNormE = 1.0f;
        float distNormFocus = -1.0f;
        float distNormD = -1.0f;
        glm::vec3 pos{ 0.0f };
        glm::vec3 dir{ 0.0f, 1.0f, 0.0f };
        glm::vec3 appliedForce{ 0.0f }; // latched from the GPU readback
        float pressure = 0.0f;
        // Merging (updateMerging owns everything below; mergeable is the consumer's opt-OUT, default on).
        // Membership goes Own -> Joining -> Merged -> Leaving -> Own: while Joining/Leaving the
        // emitter uploads an ACTIVE sphere of its own output whose centre/visible radius lerp between
        // its own bubble and the group's displayed sphere (blend 0..1 over "Blend time"), so a unit
        // is covered by its own field until the group sphere has grown over it, and gets a field
        // back AT the group sphere before that shrinks away. Merged = no field (PASSIVE / skipped).
        enum class EMergeState : uint8 { Own, Joining, Merged, Leaving };
        bool mergeable = true;
        EMergeState mergeState = EMergeState::Own;
        uint32 group = 0;               // 1 + m_groups index while Joining/Merged, 0 = Own/Leaving
        float blend = 0.0f;             // transition progress
        glm::vec3 bubbleCenter{ 0.0f }; // bounding sphere of the uncontested iso bubble, refreshed
        float bubbleRadius = 0.0f;      // per update for mergeable emitters (0 = no bubble: never merges)
        glm::vec3 prevBubbleCenter{ 0.0f }; // last refresh's centre: the group sphere follows member motion
        bool bubbleValid = false;           // prevBubbleCenter holds a real previous refresh
        bool candidate = false;             // this frame: mergeable with a bubble (written by its own refresh)
        // Bubble radius cache: the 16-station profile only re-evaluates when a shape parameter
        // (or the iso threshold) changed - a moving unit just translates the centre.
        float boundsOutput = -1.0f, boundsReach = -1.0f, boundsFocus = -1.0f, boundsDist = -1.0f, boundsWidth = -1.0f, boundsIso = -1.0f;
        BubbleLight light; // the bubble's glow (see stepBubbleLight)
        uint32 lightCluster = 0; // 1 + m_lightClusters index: the light goes out through that cluster (written by the merge job)
        glm::vec3 blendFromCenter{ 0.0f }; // transition start sphere
        float blendFromRadius = 0.0f;
        glm::vec3 blendCenter{ 0.0f };     // the sphere uploaded last frame (a reversal restarts from it)
        float blendRadius = 0.0f;
    };
    // A merge group: one GPU sphere emitter covering every member's iso bubble (+ margin). Members
    // upload PASSIVE (own readback) or not at all (shared readback), per "Member readback". The
    // DISPLAYED sphere eases toward the TARGET (recomputeCover) over "Smooth time", floored by the
    // cover of the Merged members (they have no field of their own) at the displayed centre.
    struct MergeGroup
    {
        uint32 generation = 0; // 0 = free slot
        RenderForceEmitter rendererSlot;
        uint32 team = 0;
        oc::vector<uint32> members; // emitter indices; pruned lazily (destroyed / re-created slots)
        glm::vec3 targetCenter{ 0.0f };
        float targetRadius = 0.0f;
        float targetOutput = 0.0f;
        glm::vec3 center{ 0.0f };  // displayed
        float coverRadius = 0.0f;  // displayed iso radius of the group bubble
        float output = 0.0f;       // displayed (unfolded) output
        float reach = 0.0f;        // the uploaded sphere's reach (pos = center - up * reach/2)
        float sumOutput = 0.0f;    // members' summed output: the shared-readback force split
        float shellAlpha = 1.0f;
        glm::vec3 appliedForce{ 0.0f }; // latched readback (shared mode hands it to the members)
        float pressure = 0.0f;
        bool dissolve = false;          // set by the parallel cover pass, acted on serially (renderer slot)
        BubbleLight light;              // the group sphere's glow (see stepBubbleLight)
    };
    struct QueryInstance
    {
        uint32 generation = 0; // 0 = free slot
        RenderForceQuery rendererSlot;
        glm::vec3 pos{ 0.0f };
        ForceQuery::Result result;
    };

    // Refreshes the cached shape budget integral if focus/distribution changed and returns the
    // factor Output is multiplied by before upload: referenceBudget / (shapeBudget * width^2) -
    // TOTAL output is invariant across focus/distribution/width (reach still scales the total).
    float refreshDistributionScale(EmitterInstance& inst) const;
    EmitterInstance* resolveEmitter(uint64 handle);
    const EmitterInstance* resolveEmitter(uint64 handle) const;
    QueryInstance* resolveQuery(uint64 handle);
    void destroyEmitter(uint64 handle);
    void destroyQuery(uint64 handle);
    void debugDrawEmitter(Renderer& renderer, const EmitterInstance& inst) const;
    // One emitter's GPU upload: transition sphere, merge flags, the readback latch and the debug
    // rings. Runs on the upload jobs (own instance + own renderer slot only) and serially in
    // update() for an emitter that just took a slot back. The caller guarantees a valid slot.
    void uploadEmitter(Renderer& renderer, EmitterInstance& inst, float blendStep);
    // The bake-tap readback (the force_emitter.cs integral mirrored on the CPU): centre + a ring
    // of taps at 0.35 x reach over the uploaded shape `gpu`, each weighted by the emitter's own
    // normalized field there, reading the PUBLISHED pressure bake (last frame's). Worker-safe.
    void bakedReadback(EmitterInstance& inst, const RendererVKLayout::ForceEmitterGpu& gpu) const;

    // The merge job body: refresh bubble bounds, leave pass (members that drifted / changed team /
    // lost their bubble), candidate cells + neighbour pairs, union pass (new groups, joins,
    // group-group merges), cover recompute + dissolve of undersized groups. No renderer access.
    void updateMerging(float deltaSec);
    // A per-item pass: inline under minParallel items (a parallelFor's submit/wake/join costs more
    // than a handful of items), a parallelFor above it. fn(begin, end) either way.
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
    // OWNER-SLICED staging for a pass: one slot per chunk the pass hands out (the inline path is
    // one chunk; JobSystem::numChunks above it), so a pass's staging memory scales with its item
    // count, not with the scheduler's context count as a PerWorker would. fn reads its slot at
    // `slots[begin / grain]`; the serial drain walks exactly passSlots() of them.
    static uint32 passSlots(uint32 count, uint32 grain, uint32 minParallel)
    {
        return count < minParallel ? 1u : JobSystem::numChunks(count, grain); // inline calls fn(0, count) even at 0
    }
    template<typename T>
    static void prepareSlots(oc::vector<T>& slots, uint32 n) // grow (capacity kept) + clear the n in use
    {
        if (slots.size() < n)
            slots.resize(n);
        for (uint32 i = 0; i < n; ++i)
            slots[i].clear();
    }
    // On jobs: writes inst + the chunk's candidate slot and its light-merge candidate slot.
    void refreshBubbleBounds(EmitterInstance& inst, oc::vector<uint32>& candidates, oc::vector<uint32>& lightCandidates);
    uint32 createGroup(uint32 team);
    void dissolveGroup(uint32 groupIdx); // Merged members start Leaving from the group's displayed sphere
    void beginJoin(EmitterInstance& inst, uint32 groupIdx, const glm::vec3& fromCenter, float fromRadius);
    void beginLeave(EmitterInstance& inst, const glm::vec3& fromCenter, float fromRadius);
    bool recomputeCover(MergeGroup& group); // targets; false = fewer than minMembers live members remain
    void smoothGroup(MergeGroup& group, float deltaSec); // displayed <- target, floored by the Merged cover
    // Reach of a focus-0.5 sphere whose visible iso radius is `radius` at `output`; 0 = no bubble.
    float sphereReach(float radius, float output) const;
    // Baked pressure field: chunk set from the emitter/group support boxes -> renderer upload,
    // then the paired readback republished for the samplers. Both main-thread inside update().
    void buildBakeChunks(Renderer& renderer);
    void publishBake(Renderer& renderer);
    // Radius a group sphere at `center` needs to cover this member (ForceMergeSettings scales, no margin).
    float memberCover(const EmitterInstance& m, const glm::vec3& center) const
    {
        return m_merge.spreadScale * glm::distance(m.bubbleCenter, center) + m_merge.radiusScale * m.bubbleRadius;
    }
    void debugDrawGroup(Renderer& renderer, const MergeGroup& group) const;
    static float liveOutput(const EmitterInstance& inst) { return inst.output * inst.ramp; }
    // One bubble's light for this frame: eases `light.fade` toward lit (1) / dark (0) and pushes
    // the point light while any fade remains. Worker-safe (own state, a lock-free renderer push).
    // `shellAlpha` scales the light with the shell: a faint shell throws a faint light.
    // `push` false = step the fade only: the emitter's light goes out through its light cluster.
    void stepBubbleLight(Renderer& renderer, BubbleLight& light, bool lit, const glm::vec3& center,
        float radius, uint32 team, float deltaSec, float shellAlpha, bool push = true) const;
    // The point light a stepped bubble light shows this frame; false = dark.
    bool bubbleLightRecord(const BubbleLight& light, float shellAlpha, BubbleLightRecord& out) const;
    glm::vec3 bubbleLightColor(uint32 team) const;

    // ---- LIGHT MERGING ("Force/Glow/Bubble light merge") ----
    // The merge job (serial, after the bounds pass, merging on or off): the bounds pass stages every emitter whose bubble
    // light shows with a range of at least "Bubble light merge min range"; seeded clusters form per team - the largest
    // light first (ties by position, so every client forms the same clusters), each seed takes every unclustered light
    // whose bubble centre lies within "Bubble light merge distance" x (r_seed + r) of its own. Seeding, not a transitive
    // union: a row of lanterns cannot chain into one light far from its ends. A cluster of 2+ sets its members'
    // lightCluster; update() then pushes ONE light per cluster (pushClusterLights) from the members' stepped lights.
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
    // Main thread in update(), after the upload pass stepped every member's fade: per cluster one PointLight at the
    // intensity-weighted centre of the members' lights, intensity = their sum, range = the farthest member light's reach
    // from that centre - so the far field is the same and the lit area as large.
    void pushClusterLights(Renderer& renderer) const;
    oc::vector<oc::vector<uint32>> m_lightStaging; // per bounds-pass chunk (owner-sliced)
    oc::vector<LightCandidate> m_lightCandidates;
    oc::vector<uint32> m_lightOrder;               // candidate indices by centre x (the window search)
    oc::vector<uint8> m_lightTaken;
    oc::vector<LightCluster> m_lightClusters;
    oc::vector<oc::pair<uint32, uint32>> m_lightClusterMembers; // (emitter index, generation)

    // Parallel entity spawning: create/destroy of emitters and queries run concurrently from spawn
    // jobs - the free lists and generation counter serialize here. m_emitters is RESERVED to
    // MAX_FORCE_INSTANCES and m_queries to the renderer's MAX at initialize(), so growth never
    // reallocates under a concurrent resolveEmitter/resolveQuery (the setters stay lock-free, same
    // as the parallel-pass contract).
    std::mutex m_createMutex;
    oc::vector<EmitterInstance> m_emitters; // indexed by handle low 32 bits; slots recycled by generation
    oc::vector<uint32> m_freeEmitters;
    oc::vector<QueryInstance> m_queries;
    oc::vector<uint32> m_freeQueries;
    oc::vector<MergeGroup> m_groups;
    oc::vector<uint32> m_freeGroups;
    // Join-pass staging: the neighbour pass appends each candidate's pairs (i << 32 | j, i < j)
    // into its CHUNK's slot (owner-sliced, see passSlots); the serial union pass drains them.
    oc::vector<oc::vector<uint64>> m_pairStaging;
    // Candidate cell list: the bounds pass stages candidate indices per chunk + CAS-maxes the
    // largest join radius; serially they become (cellKey, emitter) pairs sorted by key (cell =
    // 2 x that radius, so a 3x3x3 neighbourhood holds every possible partner), and the neighbour
    // pass binary-searches the 27 cells - a private structure over the candidates only, instead
    // of the entity SpatialIndex whose finest cells are full of render entries to filter.
    oc::vector<oc::vector<uint32>> m_candidateStaging;
    // Renderer-slot churn staging: the upload jobs see the ACTIVE gate flip and stage the emitter
    // index in their chunk's slot; update() mints/retires the slots SERIALLY right after, since
    // the renderer's create/destroy grow vectors those same jobs are indexing.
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
    JobCounter m_mergeCounter; // the in-flight merge job (update kicks -> joinMerge joins next frame)
    bool m_mergeKicked = false;
    float m_mergeDeltaSec = 0.0f;
    oc::vector<RenderForceEmitter> m_retiredGroupSlots; // dissolved on the job; destroyed on main in update()
    uint32 m_numLiveEmitters = 0;
    uint32 m_numSlottedEmitters = 0; // of those, the ACTIVE ones holding a renderer slot
    uint32 m_generationCounter = 1;
    bool m_slotCapWarned = false;     // printed once per starvation stretch, cleared when it ends
    bool m_instanceCapWarned = false; // once

    // Baked pressure field state (see sampleBakedField): scratch this frame, published last copy.
    bool m_bakePublished = false;
    bool m_bakeCapWarned = false;
    oc::vector<glm::ivec4> m_bakeChunkScratch;
    // Chunk-key set for the selection: a STAMP-cleared open-addressing table (no per-frame clear,
    // no sort) whose first-seen keys land in `unique`. One per worker for the boxes pass, one
    // for the serial merge of the workers' unique lists. Past the probe limit a key is appended
    // unchecked - the cap step dedups the (rare) survivors. Deliberately still a PerWorker (not
    // owner-sliced like the vector stagings): a slot is a fixed 4096-entry table, and its dedupe
    // pays off with FEW, FULL slots - one per 256-emitter chunk would cost more memory on a big
    // map than one per context, and hand the serial merge many more near-duplicate lists.
    struct BakeKeySet
    {
        static constexpr uint32 SIZE = 4096; // power of two; ~8x the chunk cap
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
    // Published chunk lookup: a DENSE uint16 grid over the chunk coords' bounding box when it fits
    // (the normal case - O(1), two subtractions and a multiply per corner), else the sorted key
    // list and a binary search.
    oc::vector<uint16> m_bakeGrid;                  // chunk index or UINT16_MAX
    glm::ivec2 m_bakeGridLo{ 0 };
    glm::ivec2 m_bakeGridSize{ 0 };                 // 0 = the sorted fallback is live
    oc::vector<oc::pair<uint64, uint32>> m_bakeSorted; // (key, chunk index), by key
    static constexpr uint32 MAX_BAKE_GRID_CELLS = 32768; // 64 KB of uint16
    uint32 findBakeChunk(int bx, int bz) const;      // UINT32_MAX = no chunk
    oc::vector<glm::vec4> m_bakeData;               // published readback copy, sized ONCE to the cap
                                                    // (vec4PerChunk x MAX_FORCE_BAKE_CHUNKS): never resized

    ForceFieldParams& m_params = Globals::settings.force; // pushed to the renderer every update
    ForceSystemSettings& m_settings = Globals::settings.forceSystem; // writes only the stats
    const ForceMergeSettings& m_merge = Globals::settings.forceSystem.merge;
};

export namespace Globals
{
OC_INIT_SEG(OC_SEG_GPU_EFFECTS)
    ForceSystem forceSystem;
}
