export module Nav:Field;

import Core;
import Core.glm;
import :Grid;
import :ChunkMap;

// Per-team distance field: geodesic distance to the nearest source of the team, and which source won.
// Built by a radius-bounded multi-source Dijkstra. Immutable once published.
export namespace Nav
{
    struct NavSource
    {
        glm::vec3 pos{ 0.0f };
        float stopRadius = 0.0f; // footprint half - seeds every cell it covers (a wall is a target too)
        uint32 id = 0;           // the game's stable id (structureId), 0 for players
        uint8 kind = 0;          // 0 structure, 1 player
    };

    struct NavObstacle
    {
        glm::vec2 min{ 0.0f };
        glm::vec2 max{ 0.0f };
        // 0 = impassable. Else breachable: walkable at a (1 + cost) step multiplier.
        uint8 cost = 0;
        // Open for these teams (a bit per team): absent from the fields those teams walk.
        uint8 openFor = 0;
        // A wall for these teams (a bit per team): Blocked in the fields they walk, the raster and the goals.
        uint8 wallFor = 0;
        // Edge walls (bit 0 +X, 1 -X, 2 +Z, 3 -Z): no cell obstacle; those sides of each covered cell are walls.
        uint8 edges = 0;
    };

    class TeamField final
    {
    public:

        static constexpr uint8 Blocked = 255;   // cost: impassable
        static constexpr uint16 Unreached = 0xFFFF;
        static constexpr uint16 NoSource = 0xFFFF;
        static constexpr float DistScale = 8.0f; // dist units per metre (u16 -> 8 km reach)

        struct Chunk
        {
            uint8 cost[ChunkArea];  // 0 free, Blocked, else an extra step multiplier (1 + cost)
            uint8 walls[ChunkArea]; // EDGE WALLS (NavObstacle::edges): the cell's walled sides, bit 0 +X, 1 -X, 2 +Z, 3 -Z
            uint16 dist[ChunkArea]; // fixed-point geodesic distance to the nearest source
            uint16 src[ChunkArea];  // index into sources()
            uint8 waveDirty;        // build-time only: already queued for the next wave
            uint8 borderImproved;   // build-time only: dirs (c_offsets bit k) whose neighbour must re-solve
            uint8 wallsNear;        // an edge wall within one cell: only then is a step from here checked
            Chunk()
            {
                memset(cost, 0, sizeof(cost));
                memset(walls, 0, sizeof(walls));
                wallsNear = 0;
                memset(dist, 0xFF, sizeof(dist));
                memset(src, 0xFF, sizeof(src));
                waveDirty = 0;
                borderImproved = 0;
            }
        };

        struct BuildParams
        {
            float radius = 120.0f;   // propagation stops past this (metres of path)
            uint8 clearanceCost = 3; // extra multiplier on the ring of cells touching a blocked one
            int fieldTeam = -1;      // the team whose field this is (-1: the raster, a goal): NavObstacle::openFor
        };

        struct Sample
        {
            bool valid = false;
            float dist = 0.0f;           // metres, along the descent
            uint32 srcIndex = 0;
            glm::vec2 descentDir{ 0.0f }; // unit vector toward lower distance (zero AT a source)
        };

        // Stepped build (the field is private until published): beginBuild rasterizes and seeds; each stepBuild solves
        // up to maxChunks chunks and returns true when the front is exhausted. A wave may be cut mid-way.
        void beginBuild(oc::span<const NavObstacle> obstacles, oc::span<const NavSource> sources,
            const BuildParams& params);
        bool stepBuild(uint32 maxChunks);
        bool isBuildDone() const { return m_buildDone; }
        uint32 buildSolvedChunks() const { return m_buildSolved; }

    private:
        struct WaveItem { uint64 key; Chunk* chunk; };
        oc::vector<WaveItem> m_wave, m_nextWave; // the flood front, carried between steps
        uint32 m_waveCursor = 0;                 // m_wave[0..cursor) solved so far this wave
        uint32 m_buildSolved = 0;
        uint32 m_buildMaxDist = 0;
        int m_buildIteration = 0;
        bool m_buildDone = true;
        void queueChunk(uint64 key, Chunk& chunk);

    public:

        // Stack-local snapshot of the raster around one walker, so each probe is an array read. Cells outside the
        // window read as open; size the radius to the longest probe.
        struct CostWindow
        {
            static constexpr int MaxRadius = 15; // 31x31 = 961 bytes, meant for the caller's stack
            static constexpr int MaxSize = MaxRadius * 2 + 1;
            glm::ivec2 origin{ 0 }; // cell coord of window [0][0]
            int size = 0;
            uint8 cost[MaxSize * MaxSize];

            uint8 at(const glm::ivec2& cell) const
            {
                const glm::ivec2 rel = cell - origin;
                if (uint32(rel.x) >= uint32(size) || uint32(rel.y) >= uint32(size))
                    return 0; // outside the window = open ground (the absent-chunk rule)
                return cost[rel.y * size + rel.x];
            }
            bool isBlocked(const glm::ivec2& cell) const { return at(cell) == Blocked; }
            float freeDistance(const glm::vec2& a, const glm::vec2& dir, float maxLen) const; // centre-line DDA
            glm::vec2 wallPush(const glm::vec2& xz, float range) const;
        };
        void snapshotCosts(const glm::vec2& center, int radiusCells, CostWindow& out) const;

        // Worker-safe reads. `seed` breaks ties between equidistant neighbours so a plateau
        // (equidistant between two sources) does not stall a whole crowd on one line.
        Sample sample(const glm::vec2& xz, uint32 seed) const;
        bool hasData(const glm::vec2& xz) const;
        bool isBlocked(const glm::ivec2& cell) const { return costAt(cell) == Blocked; } // raster read (any thread)
        // Raster line of sight: no blocked cell between a and b. radius > 0 also tests two parallel lines (a body).
        bool lineOfSight(const glm::vec2& a, const glm::vec2& b, float radius = 0.0f) const;
        // Distance along `dir` (unit vector) from `a` to the first BLOCKED cell, capped at maxLen
        // (returns maxLen when open); `radius` > 0 takes the min over the two parallel offset lines.
        float freeDistance(const glm::vec2& a, const glm::vec2& dir, float maxLen, float radius = 0.0f) const;
        // Sum of proximity-weighted unit vectors AWAY from blocked cells within `range` of xz.
        glm::vec2 wallPush(const glm::vec2& xz, float range) const;
        // A* over the raster, string-pulled into a polyline (first = from, last = to). Expansion is capped at maxExpand
        // cells; false = no path in that budget. One-shot planner for seedPath, not for per-unit use. Never waits, so
        // a ThreadLocalScope pin is legal; the pin asserts if a wait is added.
        struct AStarNode { glm::ivec2 cell; uint32 parent; uint32 g; uint32 h; bool closed; };
        struct AStarOpen
        {
            uint32 f;
            uint32 index;
            bool operator>(const AStarOpen& o) const { return f > o.f; }
        };
        // cell -> node index over one flat array. clear() bumps the generation stamp, so a search allocates nothing.
        struct AStarIndex
        {
            struct Slot { uint64 key; uint32 node; uint32 stamp; };
            oc::vector<Slot> slots; // size is a power of two; a slot is live iff stamp == generation
            uint32 generation = 0;
            uint32 count = 0;
            void clear();
            uint32* find(uint64 key); // nullptr = absent
            void insert(uint64 key, uint32 node); // key must be absent
        };
        struct PathScratch
        {
            oc::vector<AStarNode> nodes;
            AStarIndex index;
            oc::priority_queue<AStarOpen, oc::vector<AStarOpen>, oc::greater<AStarOpen>> open;
            oc::vector<glm::vec2> cells;
        };
        bool findPath(const glm::vec2& from, const glm::vec2& to, uint32 maxExpand, float radius,
            oc::vector<glm::vec2>& outPath, PathScratch& scratch) const;
        // Greedy string pull along the descent from xz, main thread. false = no field data here.
        bool steerPoint(const glm::vec2& xz, int maxSteps, float radius, glm::vec2& outPoint) const;
        // Reactive avoidance on the raster: keeps dir if clear, else the nearest clear whisker, else a wall slide.
        // Worker-safe. side is the walker's hysteresis (-1 right, +1 left, 0 none).
        glm::vec2 avoid(const glm::vec2& xz, const glm::vec2& dir, float lookAhead, float radius, int& side) const;
        // Probes sideways (±90° of dir); returns +1 left, -1 right, 0 undecided. Deterministic, so a group agrees.
        int chooseSide(const glm::vec2& xz, const glm::vec2& dir, const glm::vec2& target, float radius, float maxProbe) const;
        oc::span<const NavSource> sources() const { return m_sources; }
        const NavSource& sourceAt(uint32 index) const { return m_sources[index]; }
        const ChunkMap<Chunk>& chunks() const { return m_chunks; }
        uint32 numCellsReached() const { return m_cellsReached; }

    private:

        struct CellRef
        {
            Chunk* chunk;
            uint32 index;
        };
        // One chunk-wave solve: runs this chunk to its local fixpoint, writes ONLY this chunk, and sets borderImproved
        // for neighbours that must re-solve. Worker-safe: cross-chunk races are benign (aligned u16, monotone min).
        void floodSolveChunk(uint64 key, Chunk& chunk, uint32 maxDist);

        Chunk& chunkAt(const glm::ivec2& cell) { return m_chunks.getOrCreate(chunkKey(chunkOf(cell))); }
        const Chunk* findChunk(const glm::ivec2& cell) const { return m_chunks.find(chunkKey(chunkOf(cell))); }
        uint8 costAt(const glm::ivec2& cell) const;
        uint8 wallsAt(const glm::ivec2& cell) const; // the cell's walled sides (0 without a chunk)
        bool stepWalled(const glm::ivec2& cell, const glm::ivec2& offset) const; // an 8-neighbour step crosses an edge wall
        bool wallsNear(const glm::ivec2& cell) const; // an edge wall within one cell of the cell's chunk
        void rasterizeObstacles(oc::span<const NavObstacle> obstacles, uint8 clearanceCost, int fieldTeam = -1);
        bool m_hasWalls = false; // any edge wall in this field (the checks are skipped without one)

        ChunkMap<Chunk> m_chunks;
        oc::vector<NavSource> m_sources;
        uint32 m_cellsReached = 0;
        // Work lists kept across builds (the field is pooled), so a rebuild allocates nothing.
        oc::vector<NavObstacle> m_filteredObstacles; // obstacles minus those open for this field's walkers
        oc::vector<Chunk*> m_ringChunks;
        oc::vector<uint64> m_ringKeys;
    };
}
