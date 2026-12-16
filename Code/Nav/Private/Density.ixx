export module Nav:Density;

import Core;
import Core.glm;
import Threading;
import :Grid;
import :ChunkMap;
import :Field;

// Mutable per-team crowd fields (flow and pressure). Chunks appear where units are and evict when quiet.
export namespace Nav
{
    // Chunk-creation requests from any thread: a bounded lock-free append, drained serially by beginStep. A request
    // past the cap is dropped and re-issued by the next splat. The drain relies on the phase barrier for visibility.
    class TouchQueue final
    {
    public:
        static constexpr uint32 Capacity = 256;
        void push(uint64 key)
        {
            const uint32 i = m_count.fetch_add(1, oc::memory_order_relaxed);
            if (i < Capacity)
                m_keys[i] = key;
        }
        template<typename Func>
        void drain(Func&& func) // serial, between phases
        {
            const uint32 n = oc::min(m_count.load(oc::memory_order_relaxed), Capacity);
            for (uint32 i = 0; i < n; ++i)
                func(m_keys[i]);
            m_count.store(0, oc::memory_order_relaxed);
        }
        void clear() { m_count.store(0, oc::memory_order_relaxed); }
    private:
        oc::atomic<uint32> m_count = 0;
        uint64 m_keys[Capacity];
    };

    // Per-team crowd flow: units splat their velocity; the read buffer is its decayed trail.
    class FlowField final
    {
    public:

        struct Chunk
        {
            int16 vx[2][ChunkArea];
            int16 vz[2][ChunkArea];
            uint32 touchedFrame;
            Chunk() { memset(vx, 0, sizeof(vx)); memset(vz, 0, sizeof(vz)); touchedFrame = 0; }
        };
        static constexpr float Scale = 1024.0f; // int16 -> +-32 m/s summed per cell

        void initialize();
        bool isInitialized() const { return m_initialized; }
        void splat(const glm::vec2& xz, const glm::vec2& velocity); // worker-safe (atomic adds)
        // Worker-safe 3x3 mean. With a `raster`, blocked cells are left out of the average, not counted as zero.
        glm::vec2 sample(const glm::vec2& xz, const TeamField* raster = nullptr) const;
        // Mean flow over the open (2r+1)^2 cells around xz.
        glm::vec2 sampleArea(const glm::vec2& xz, int radiusCells, const TeamField* raster) const;
        // Per-frame step, split so all teams' chunks share one fan-out: beginStep (MAIN) evicts and appends one
        // StepItem per chunk; stepChunk runs per chunk from any worker and writes only its own chunk.
        // halfLifeSec is frame-rate independent. A wall cell holds nothing. maxSpeed caps a cell's magnitude.
        struct StepItem
        {
            FlowField* field;
            uint64 key;
            Chunk* chunk;
        };
        void beginStep(float deltaSec, uint32 keepFrames, float halfLifeSec, const TeamField* raster,
            float maxSpeed, oc::vector<StepItem>& outItems);
        void stepChunk(uint64 key, Chunk& chunk); // worker-safe between beginStep and the barrier
        void clear();
        // Main thread: zero both buffers within `radius` of xz.
        void clearArea(const glm::vec2& xz, float radius);
        // Main thread: write a lane along a polyline into both buffers (max magnitude). `raster` is required to
        // keep the lane's lateral spread out of walls.
        void seedPath(oc::span<const glm::vec2> path, float speed, float radius, const TeamField* raster);
        const ChunkMap<Chunk>& chunks() const { return m_chunks; }
        uint32 readBuffer() const { return m_write ^ 1u; }

    private:

        ChunkMap<Chunk> m_chunks;
        TouchQueue m_touch;
        bool m_initialized = false;
        uint32 m_write = 0;
        uint32 m_frame = 0;
        float m_splatGain = 0.06f; // = 1 - decay (EMA gain)
        // Stashed by beginStep so a StepItem stays small.
        const TeamField* m_stepRaster = nullptr;
        float m_stepDecay = 1.0f, m_stepMaxSpeed = 0.0f;
    };

    // Per-team pressure: a signed scalar that units inject into. It diffuses (walls reflective) and decays.
    class PressureField final
    {
    public:

        struct Chunk
        {
            float p[2][ChunkArea];
            uint32 touchedFrame;
            float peak; // max value after the last step (eviction / growth decisions)
            uint8 prevActive; // snapshot taken serially before the step: neighbours' peak/touched are rewritten during it
            Chunk() { memset(p, 0, sizeof(p)); touchedFrame = 0; peak = 0.0f; prevActive = 0; }
        };

        void initialize();
        bool isInitialized() const { return m_initialized; }
        void inject(const glm::vec2& xz, float amount);   // worker-safe (atomic add into the write buffer)
        // Main thread: carve a negative-pressure trough along a polyline (amount > 0 = depth). Min semantics, so
        // re-seeding is idempotent. squeezeGain deepens it per blocked cell of the 8-neighbourhood.
        void seedPath(oc::span<const glm::vec2> path, float amount, float radius, const TeamField* raster,
            float squeezeGain = 0.0f);
        float value(const glm::vec2& xz) const;           // worker-safe: read buffer
        // Worker-safe central difference (per metre). Pass the `raster`: a blocked neighbour reads as the centre value,
        // otherwise a wall looks like a high-pressure spot.
        glm::vec2 gradient(const glm::vec2& xz, const TeamField* raster = nullptr) const;
        // Centre of the OPEN cell with the lowest pressure within radiusCells (own cell excluded);
        // false if none is open - the escape target for a unit boxed into a corner.
        bool lowestNearby(const glm::vec2& xz, int radiusCells, const TeamField* raster, glm::vec2& outCentre) const;
        // A visitor for the step's active cells: called with the cell centre and the pressure
        // gradient the step already computed (per metre, no-flux at walls).
        using CellVisit = oc::function<void(const glm::vec2& centre, const glm::vec2& gradient)>;
        // Split step (see FlowField): beginStep (MAIN) evicts and appends StepItems; stepChunk runs per chunk from any
        // worker (one Jacobi step read -> write); endStep (MAIN) flips. `item.push` (may be null) is called for every
        // active cell. It splats atomically into flow write buffers, so it must run only after the flow fan-out settled.
        struct StepItem
        {
            PressureField* field;
            uint64 key;
            Chunk* chunk;
            const CellVisit* push = nullptr;
        };
        void beginStep(float deltaSec, const TeamField* raster, float diffusionPerSec,
            float halfLifeSec, uint32 keepFrames, float propagationFloor, oc::vector<StepItem>& outItems);
        void stepChunk(uint64 key, Chunk& chunk, const CellVisit* onActiveCell);
        void endStep() { m_write ^= 1u; } // ONE current buffer: units read it AND inject into it
        void clear();
        const ChunkMap<Chunk>& chunks() const { return m_chunks; }
        uint32 readBuffer() const { return m_write; } // one CURRENT buffer (read + inject); the other is the step's scratch

    private:

        float cellValue(const glm::ivec2& cell, uint32 buffer, const Chunk*& cached, glm::ivec2& cachedCoord) const;

        ChunkMap<Chunk> m_chunks;
        TouchQueue m_touch;
        bool m_initialized = false;
        uint32 m_write = 0;
        uint32 m_frame = 0;
        // Stashed by beginStep (see the FlowField twin).
        const TeamField* m_stepRaster = nullptr;
        float m_stepDecay = 1.0f, m_stepDiffusion = 0.0f, m_stepFloor = 0.0f;
    };
}
