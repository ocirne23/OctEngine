export module Nav:System;

import Core;
import Core.glm;
import Threading;
import Settings;
import :Grid;
import :Field;
import :Density;

// Navigation service: one published TeamField per team (rebuilt on Low jobs, swapped on main), plus per-team Flow and
// Pressure fields. The game feeds obstacles and sources; units read the fields in the parallel entity pass.
//
// Thread contract: update/drawDebug are MAIN. setObstacles/setTeamSources are main OR the nav-feed post-update job,
// which joins before the next update. Field reads are worker-safe during the pass: published pointers change only in update().
export namespace Nav
{
    constexpr uint32 MaxTeams = 8;

    class NavSystem final
    {
    public:

        ~NavSystem();

        void initialize(); // JobSystem must be initialized
        bool isEnabled() const { return m_settings.enabled; }
        float rebuildInterval() const { return m_settings.rebuildInterval; } // cadence of the game's feed

        void setObstacles(oc::span<const NavObstacle> obstacles);         // main; change-detected
        void setTeamSources(uint32 team, oc::span<const NavSource> sources); // main; every frame
        // Main. Publish finished builds, kick the per-team builds, and queue the flow/pressure steps as a post-update
        // job. Nothing waits on that job during a frame.
        void update(float deltaSec);

        const TeamField* teamField(uint32 team) const // may be null (no sources / not built yet)
        {
            return team < MaxTeams ? m_teams[team].published.get() : nullptr;
        }
        FlowField& flow(uint32 team) { return m_flow[glm::min(team, MaxTeams - 1)]; }
        PressureField& pressure(uint32 team) { return m_pressure[glm::min(team, MaxTeams - 1)]; }
        const PressureField& pressure(uint32 team) const { return m_pressure[glm::min(team, MaxTeams - 1)]; }
        const FlowField& flow(uint32 team) const { return m_flow[glm::min(team, MaxTeams - 1)]; }
        bool anyFieldPublished() const { return m_publishedCount > 0; }
        // Every field shares the obstacle raster: used by lineOfSight/avoid when a walker has no distance field.
        const TeamField* raster() const { return m_raster.published.get(); }
        // Main. Queues an A* plan from -> to over the raster; a later update() writes it into team's flow as a lane of
        // `speed` m/s, `laneWidth` metres wide. clearance is the room the route keeps from walls. false = no raster yet.
        bool seedPath(uint32 team, const glm::vec3& from, const glm::vec3& to, float speed,
            float laneWidth = 0.0f, float clearance = 2.0f);
        // Main. The rate-limited entry point: refused when a plan of the same team was made within "Seed area" of both
        // start and destination inside "Seed cooldown" seconds; at most "Seed max/frame" plans run per frame.
        bool requestSeedPath(uint32 team, const glm::vec3& from, const glm::vec3& to, float speed,
            float laneWidth = 0.0f, float clearance = 2.0f);

        // Goal fields: a single-destination TeamField per key (the player's move order, a route waypoint). A key not
        // set for GoalExpireFrames is dropped. setGoal/clearGoal are main; goalField() is worker-safe in the pass.
        static constexpr uint32 GoalExpireFrames = 60;
        static constexpr uint64 GoalKeyPlayer = 1;
        static uint64 goalKeyRoute(uint32 structureId, uint32 waypoint) { return (uint64(structureId) << 8) | (waypoint & 0xFF) | (1ull << 62); }
        void setGoal(uint64 key, const glm::vec3& dest, float radius);
        void clearGoal(uint64 key);
        const TeamField* goalField(uint64 key) const;

        // Debug lines to a sink: mode 1 = chunk outlines and descent arrows, 2 = flow arrows and pressure columns.
        void drawDebug(const glm::vec3& focus,
            const oc::function<void(const glm::vec3&, const glm::vec3&, uint32)>& line) const;
        int debugMode() const { return m_settings.debugMode; }

        void clear(); // drop every field/density chunk (game teardown / reload)

    private:

        struct TeamSlot
        {
            oc::vector<NavSource> sources;      // latest from the game
            oc::vector<NavSource> buildSources; // snapshot the in-flight job reads
            oc::shared_ptr<TeamField> pending;  // being built
            oc::shared_ptr<const TeamField> published;
            // `live` backs `published`; `retired` is the field it replaced. kickBuild rebuilds into `retired` when nothing
            // else holds it, so the chunk pools are reused.
            oc::shared_ptr<TeamField> live;
            oc::shared_ptr<TeamField> retired;
            JobCounter counter;
            float timer = 0.0f;
            float radius = 0.0f;   // 0 = the "Field radius" tweak (team fields); goals set their own
            uint32 lastSetFrame = 0; // goals: expiry
            bool periodic = true;  // team fields re-run on the interval; goals only on change
            bool rasterOnly = false; // the obstacle-only raster: builds with NO sources
            bool sourcesDirty = false;
            bool building = false;
            uint32 lastBuildChunks = 0; // chunk solves of the last build: sizes the next build's steps
        };

        // Queued seed plan: the A* job fills path/found over `raster` (its own reference, so a publish cannot free it).
        struct SeedPlan
        {
            oc::shared_ptr<const TeamField> raster;
            oc::vector<glm::vec2> path;
            glm::vec2 from{ 0.0f }, to{ 0.0f };
            float speed = 0.0f, laneWidth = 0.0f, clearance = 0.0f, range = 0.0f;
            uint32 team = 0;
            bool found = false;
            JobCounter counter;
        };

        bool sourcesChanged(const oc::vector<NavSource>& a, oc::span<const NavSource> b) const;
        void applySeedPlans(); // main: write every finished plan's lane + trough, drop it
        void kickBuild(TeamSlot& slot, float deltaSec);       // beginBuild + the first step, as one Low job
        void submitBuildStep(TeamSlot& slot, float deltaSec); // the next step (update, once the previous step is done)
        // Per-step chunk budget: the last build's total spread over "Build spread (s)". A slot with no history builds in one step.
        uint32 buildStepBudget(const TeamSlot& slot, float deltaSec) const;
        void tickSlot(TeamSlot& slot, float deltaSec);
        void waitAll();
        void runFieldSteps(); // the step job's body: per-field begins + the two per-chunk fan-outs

        TeamSlot m_teams[MaxTeams];
        TeamSlot m_raster; // obstacle raster only (rebuilt on obstacle change) - for avoid()/lineOfSight
        oc::unordered_map<uint64, oc::unique_ptr<TeamSlot>> m_goals; // JobCounter is immovable
        float m_stepDelta = 0.0f; // dt for the step job (a member: the job outlives update()'s stack)
        oc::vector<FlowField::StepItem> m_flowItems;         // the step job's gathered chunks (capacity kept)
        oc::vector<PressureField::StepItem> m_pressureItems;
        uint32 m_frame = 0;
        FlowField m_flow[MaxTeams];
        PressureField m_pressure[MaxTeams];
        oc::vector<oc::unique_ptr<SeedPlan>> m_seedPlans; // queued/in-flight plans, applied by update() (JobCounter is immovable)
        oc::vector<oc::unique_ptr<SeedPlan>> m_seedPlanPool; // applied plans, reused by seedPath
        oc::vector<NavObstacle> m_obstacles;
        oc::vector<NavObstacle> m_buildObstacles; // snapshot shared by every in-flight job
        uint64 m_obstacleHash = 0;
        bool m_obstaclesDirty = false;
        // Recent plans bucketed by start at the dedup radius: a request checks only its 3x3 bucket neighbourhood.
        struct SeedStamp { glm::vec2 from{ 0.0f }, to{ 0.0f }; float time = 0.0f; };
        static uint64 seedBucketKey(uint32 team, const glm::ivec2& bucket)
        {
            return (uint64(team) << 56) | ((uint64(uint32(bucket.x)) & 0xFFF'FFFFull) << 28)
                | (uint64(uint32(bucket.y)) & 0xFFF'FFFFull);
        }
        oc::unordered_map<uint64, oc::vector<SeedStamp>> m_seedBuckets;
        // Expiry FIFO of (time, bucket): stamps arrive in time order, so expiry never walks the map.
        oc::deque<oc::pair<float, uint64>> m_seedExpiry;
        float m_time = 0.0f;
        int m_seedsThisFrame = 0;
        uint32 m_publishedCount = 0;
        bool m_initialized = false;

        const NavSettings& m_settings = Globals::settings.nav; // the "Nav" tweaks (Settings.Nav)
        float pressureFlowGain() const { return std::pow(10.0f, m_settings.pressureFlowGainExp); } // the slider is the exponent
    };
}

export namespace Globals
{
OC_INIT_SEG(OC_SEG_NAV)
    Nav::NavSystem navSystem;
}
