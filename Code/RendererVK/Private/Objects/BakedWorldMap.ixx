export module RendererVK:BakedWorldMap;

import Core;
import :VK;
import :Allocator;
import :Sampler;

// A CPU-baked region snapshot on the GPU: a PAIR (the region moves) or a single image (fixed in the world).
// Flow and rules: GpuUploads.md ("BakedWorldMap"). Main thread for upload*, the begin-frame job for flipIfPending.
export class BakedWorldMap final
{
public:
    BakedWorldMap() = default;
    ~BakedWorldMap();
    BakedWorldMap(const BakedWorldMap&) = delete;

    // format: any format the GPU can sample with linear filtering; texelBytes its size per texel. pair: see above.
    void initialize(uint32 resolution, uint32 numLayers, vk::Format format, uint32 texelBytes, bool pair, const char* debugName);
    // Partial upload of an R8 map (one layer): `image` is the WHOLE image, rect the changed texels (inclusive).
    // The first call after initialize / requestFullCopies copies the whole image. lut (256 bytes, optional) maps each byte.
    void uploadBytesRect(const uint8* image, const glm::ivec4& rect, const glm::vec2& centerXZ, const glm::vec2& worldSizes, float userParam,
        const uint8* lut = nullptr);

    // Whole-image upload, texels layer-major. worldSizes = metres covered per cascade; userParam and decode travel with the flip.
    void upload(oc::span<const uint8> texels, const glm::vec2& centerXZ, const glm::vec2& worldSizes, float userParam, const glm::vec4& decode);
    // The next uploadBytesRect calls copy the whole image again (a new map).
    void requestFullCopies() { m_needsFull = { true, true }; m_missed = { EMPTY_RECT, EMPTY_RECT }; }
    void flipIfPending(); // the UBO build: the staged region (and a pair's image) goes live
    void clear() { m_worldSizes = glm::vec2(0.0f); } // consumers' 1/size params drop to 0; images sit unused

    vk::ImageView getView() const { return m_view[m_active]; }
    // Bumped on a pair's flip (starts at 1); consumers change-detect the view with it.
    uint32 getGeneration() const { return m_generation; }
    vk::Sampler getSampler() const { return m_sampler.getSampler(); } // clamp-to-edge (region snapshot, never tile)
    glm::vec2 getCenter() const { return m_center; }
    glm::vec2 getWorldSizes() const { return m_worldSizes; } // .x == 0 = no map
    float getUserParam() const { return m_userParam; }
    glm::vec4 getDecode() const { return m_decode; }

private:
    static constexpr glm::ivec4 EMPTY_RECT{ 0, 0, -1, -1 }; // x1 < x0

    uint32 m_resolution = 0;
    uint32 m_numLayers = 0;
    uint32 m_texelBytes = 1;
    uint32 m_numImages = 2; // 2 = a pair, 1 = a single image
    uint32 uploadImage() const { return m_numImages == 2 ? m_active ^ 1u : 0u; } // where an upload lands
    void stage(const glm::vec2& centerXZ, const glm::vec2& worldSizes, float userParam, const glm::vec4& decode); // live at the flip

    vk::Image m_image[2]{};
    VmaAllocation m_memory[2]{};
    vk::ImageView m_view[2]{};
    Sampler m_sampler;

    // uploadBytesRect state per image: a whole copy owed, and the texels the other image of a pair missed.
    oc::array<bool, 2> m_needsFull{ true, true };
    oc::array<glm::ivec4, 2> m_missed{ EMPTY_RECT, EMPTY_RECT };
    uint32 m_active = 0; // a pair's live image (a single image: always 0)
    uint32 m_generation = 1;
    bool m_flipPending = false;
    glm::vec2 m_center = glm::vec2(0.0f);     // LIVE region (UBO writers read these)
    glm::vec2 m_worldSizes = glm::vec2(0.0f);
    float m_userParam = 0.0f;
    glm::vec4 m_decode = glm::vec4(0.0f);
    glm::vec2 m_pendingCenter = glm::vec2(0.0f); // region of the staged (not yet flipped) map
    glm::vec2 m_pendingSizes = glm::vec2(0.0f);
    float m_pendingUserParam = 0.0f;
    glm::vec4 m_pendingDecode = glm::vec4(0.0f);
};
