export module Game:Faction;

import Core;
import Core.glm;

// Whose land each cell of a world-fixed grid is: 0 = the enemy's, 128 = neutral, 255 = the players'. Main thread only.
// See Docs/Context/Game/CoopEvents.md.
export class FactionLayer final
{
public:
    static constexpr int Size = 4096; // cells per axis (matches TerrainResources::FACTION_MAP_RES)
    static constexpr uint8 Neutral = 128;

    struct Source
    {
        glm::vec2 pos{ 0.0f }; // world x / z
        float radius = 0.0f;   // m: full at the centre, 0 at the radius
        float strength = 0.0f; // + = the players, - = the enemy; 1 = the full pull of "Source time"
    };

    // All land at startValue, the grid centred on centre (world x / z).
    void reset(const glm::vec2& centre, float cellSize, uint8 startValue);
    void clear() { m_valid = false; }
    bool valid() const { return m_valid; }

    // Takes effect at the next sweep's start.
    void setSources(oc::span<const Source> sources) { m_sources.assign(sources.begin(), sources.end()); }

    // The spread: a slice of the active box's rows. Returns true on the frame a sweep ended that changed a byte; outDirty
    // is then the cell rectangle (x0, z0, x1, z1, inclusive) those changes lie in - what the renderer needs.
    bool tick(float deltaSec, glm::ivec4& outDirty);
    // Puts the land under the current sources at its end state at once (computed, not simulated). The caller sends all of the map.
    void settle();

    // 0..255 at a world point (the nearest cell; the start value outside the grid).
    uint8 sample(float x, float z) const;
    // -1 = fully the enemy's .. 0 = neutral .. 1 = fully the players'.
    float sampleSide(float x, float z) const { return ((float)sample(x, z) - (float)Neutral) / 127.0f; }

    const uint8* bytes() const { return m_bytes.data(); }
    glm::vec2 origin() const { return m_origin; } // world x / z of the grid's min corner
    float cellSize() const { return m_cellSize; }
    uint8 startValue() const { return m_startValue; }

private:
    void stampSources();

    bool m_valid = false;
    glm::vec2 m_origin{ 0.0f };
    float m_cellSize = 4.0f;
    uint8 m_startValue = 0;
    // 0..65535 = 0..255: a byte would stall, since a slow step rounds to no change.
    oc::vector<uint16> m_value;
    oc::vector<int8> m_source;  // the signed source field, -127..127 = -1..1
    oc::vector<uint8> m_bytes;
    oc::vector<Source> m_sources;
    oc::vector<glm::ivec4> m_stamped;
    glm::ivec4 m_box{ 0, 0, -1, -1 };
    glm::ivec4 m_dirty{ Size, Size, -1, -1 };
    int m_row = 0;
    float m_rowCarry = 0.0f;
    bool m_stampDue = true;
};
