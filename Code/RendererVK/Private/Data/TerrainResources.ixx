export module RendererVK:TerrainResources;

import Core;
import Core.glm;
import :VK;
import :Layout;
import :RenderParams;
import :BakedWorldMap;

// The terrain state that Procedural pushes in: world-scale params, the splat material set, the CPU-baked height map,
// the faction map, the noise texture, and the fixed-tick wetness clipmap. The Renderer keeps buildUboTerrain.
// One terrain splat material: BC-compressed .dds paths (relative to Assets/) plus the climate box the ground/rock
// climate blend matches it against (ignored for beach/snow).
export struct TerrainSplatMaterial
{
    // Three textures, packed so the splat needs one fetch fewer per layer.
    oc::string diffuseDds; // sRGB albedo (RGB) + linear ROUGHNESS (A), BC3
    oc::string normalDds;  // tangent normal, BC5 (XY)
    oc::string heightDds;  // HEIGHT (R, 0..1, 1 = top; 0.5 = flat) + AO (G), BC5: the parallax march, the height blend
    // Metalness is always 0 (terrain is never metallic).
    // xy = temperature range (t01); zw = precipitation range (mm/yr), normalized per frame by buildUboTerrain.
    glm::vec4 climate{ 0.0f, 1.0f, 0.0f, 1.0e6f };
    // Grass growth where this texture shows (0..1). Rock, beach and snow are 0.
    float grass = 0.0f;
};

// Slot order [ground][rock][beach?][snow?]. Beach and snow are OVERLAYS, not materials the climate blend picks.
export struct TerrainSplatCounts
{
    uint32 numGround = 0;
    uint32 numRock = 0;
    bool hasBeach = false;
    bool hasSnow = false;
};

export class TerrainResources final
{
public:
    void initialize()
    {
        // RGBA16 UNORM, 3 layers (terrain_height.inc.glsl). A pair: its region moves with the camera.
        m_heightMap.initialize(RendererVKLayout::TERRAIN_DATA_RES, RendererVKLayout::TERRAIN_DATA_LAYERS, vk::Format::eR16G16B16A16Unorm,
            4 * sizeof(uint16), true, "TerrainData");
        m_factionMap.initialize(FACTION_MAP_RES, 1, vk::Format::eR8Unorm, 1, false, "FactionMap");
    }

    // ---- The game's FACTION map (Renderer::setFactionMap) ----
    // R8, world-fixed: 0 = the enemy, 128 neutral, 255 the players. Its origin is the grid's MIN corner (world x / z);
    // size is the extent in m (0 = no map).
    static constexpr uint32 FACTION_MAP_RES = 4096;
    BakedWorldMap& getFactionMap() { return m_factionMap; }
    const BakedWorldMap& getFactionMap() const { return m_factionMap; }
    // Tint curve table (byte -> byte), rebuilt when the power changes.
    const uint8* factionCurveLut(float power)
    {
        power = glm::clamp(power, 0.1f, 8.0f);
        if (power != m_factionCurvePower)
        {
            m_factionCurvePower = power;
            for (int i = 0; i < 256; ++i)
            {
                const float side = glm::clamp(((float)i - 128.0f) / 127.0f, -1.0f, 1.0f);
                const float curved = std::pow(glm::abs(side), power) * (side < 0.0f ? -1.0f : 1.0f);
                // A byte under neutral STAYS under neutral (127 at the most): the night's rule reads the sign.
                m_factionCurveLut[i] = (uint8)glm::clamp(128.0f + curved * 127.0f + 0.5f, 0.0f, i < 128 ? 127.0f : 255.0f);
            }
        }
        return m_factionCurveLut.data();
    }
    bool factionCurveChanged(float power) const { return glm::clamp(power, 0.1f, 8.0f) != m_factionCurvePower; }
    float getFactionNight() const { return m_factionNight; }
    void setFactionNight(float night) { m_factionNight = glm::clamp(night, 0.0f, 1.0f); }
    uint32 getFactionDescGen(uint32 frameIdx) const { return m_factionDescGen[frameIdx]; }
    void setFactionDescGen(uint32 frameIdx, uint32 generation) { m_factionDescGen[frameIdx] = generation; }

    // ---- The terrain NOISE texture (u_terrain_noiseTex): tileable RGBA8, made once at startup ----
    // R, G: macro gradient fBms. B: crag value fBm. A: the grass value noise lattice (grass.inc.glsl).
    static constexpr uint32 NOISE_SIZE = RendererVKLayout::TERRAIN_NOISE_SIZE;
    static constexpr uint32 NOISE_MACRO_CELLS = 8;
    static constexpr uint32 NOISE_CRAG_CELLS = 16;
    void createNoiseTexture();
    uint16 getNoiseTexture() const { return m_noiseTex; }

    // ---- Pushed in by Procedural ----
    void setParams(float meshRadius, float lapseRate, float seaLevel) { m_params = glm::vec4(meshRadius, glm::min(lapseRate, 0.0f), seaLevel, 0.0f); }
    const glm::vec4& getParams() const { return m_params; } // x = 0 disables the ocean land cull
    float getMeshRadius() const { return m_params.x; }

    // A contiguous material range plus its textures. Replacing a set returns the old textures for a deferred free.
    struct SplatUpload
    {
        oc::function<uint32(const oc::vector<RendererVKLayout::MaterialInfo>&)> addMaterials;
        oc::function<uint16(const oc::string& path, bool sRGB)> uploadTexture;
        oc::function<bool(uint16 texIdx)> isBc5Normal;
    };
    // Returns the retired set's textures; the caller queues them for a deferred free.
    oc::vector<uint16> setSplatMaterials(oc::span<const TerrainSplatMaterial> mats, const TerrainSplatCounts& counts, const SplatUpload& io);

    int32 getSplatBaseMaterial() const { return m_splatBaseMaterial; } // -1 = no set (flat-colour fallback)
    const TerrainSplatCounts& getSplatCounts() const { return m_splatCounts; }
    oc::span<const uint16> getSplatTextures() const { return m_splatTextures; }
    const glm::vec4* getSplatClimate() const { return m_splatClimate; } // per slot, TerrainSplatMaterial::climate units
    const float* getSplatGrass() const { return m_splatGrass; }         // per slot, TerrainSplatMaterial::grass
    const uint16* getSplatHeightTex() const { return m_splatHeightTex; } // per slot, UINT16_MAX = no height map
    // Per slot: x = diffuse | normal << 16, y = 1 when the normal map is BC5.
    const glm::uvec2* getSplatTex() const { return m_splatTex; }

    // ---- The CPU-baked height/water map (fog's height base, the ocean's coarse shore fallback) ----
    BakedWorldMap& getHeightMap() { return m_heightMap; }
    const BakedWorldMap& getHeightMap() const { return m_heightMap; }
    // Last flip generation written into each frame slot's descriptor sets (0 = never).
    uint32 getDescGen(uint32 frameIdx) const { return m_descGen[frameIdx]; }
    void setDescGen(uint32 frameIdx, uint32 generation) { m_descGen[frameIdx] = generation; }

    // ---- The fixed-tick wetness clipmap ----
    // Ticks at wetUpdateRate and integrates the whole accumulated delta: per-frame steps round away in R16F.
    struct WetnessTick
    {
        bool ticking = false;   // this frame runs the pass
        float dt = 0.0f;        // 0 on skipped frames: the rate terms are then unused
        glm::ivec2 origin{ 0 }; // this tick's window origin (lattice coord)
        glm::ivec2 prevOrigin{ 0 };
        uint32 writeLayer = 0;  // ping/pong: a tick writes the layer the last tick did not
    };
    // simDeltaSec is the SIM delta (frozen by the global pause, like the particles); the caller caps it.
    WetnessTick advanceWetness(float simDeltaSec, const glm::vec3& focus);
    bool isWetnessTicking() const { return m_wetTicking; } // the primary record reads this frame's decision

private:
    glm::vec4 m_params{ 0.0f };
    uint16 m_noiseTex = RendererVKLayout::FALLBACK_DIFFUSE_TEX_IDX;
    int32 m_splatBaseMaterial = -1;
    TerrainSplatCounts m_splatCounts;
    oc::vector<uint16> m_splatTextures; // for the per-frame streaming noteUse + replacement frees
    glm::vec4 m_splatClimate[RendererVKLayout::MAX_TERRAIN_SPLAT_MATERIALS]{};
    float m_splatGrass[RendererVKLayout::MAX_TERRAIN_SPLAT_MATERIALS]{};
    uint16 m_splatHeightTex[RendererVKLayout::MAX_TERRAIN_SPLAT_MATERIALS]{}; // read only once a set is registered
    glm::uvec2 m_splatTex[RendererVKLayout::MAX_TERRAIN_SPLAT_MATERIALS]{};    // see getSplatTex

    BakedWorldMap m_heightMap;
    oc::array<uint32, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_descGen{};
    BakedWorldMap m_factionMap;
    oc::array<uint32, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_factionDescGen{};
    oc::array<uint8, 256> m_factionCurveLut{};
    float m_factionCurvePower = -1.0f; // the power the table holds (-1 = not built)
    float m_factionNight = 0.0f;       // Renderer::setFactionNight

    glm::ivec2 m_wetPrevOrigin = glm::ivec2(0);
    bool m_wetWasEnabled = false; // a window that was not live last frame starts every texel dry
    float m_wetTickAccum = 0.0f;
    bool m_wetTicking = false;
    uint32 m_wetLayer = 0;
};
