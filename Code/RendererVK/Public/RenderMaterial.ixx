export module RendererVK:RenderMaterial;

import Core;
import Core.glm;

import :Layout;
import :RenderMaterialState;

// RAII owner of a material slot (move-only, like RenderMesh), for meshes without an ObjectContainer. Destroying it frees the slot and
// the material's own textures (retired once no frame in flight can sample them). A DERIVED material shares its source's textures:
// destroy it first (declare it after its source). Destroy every RenderNode drawing it before it. MAIN THREAD.
export class RenderMaterial final : public RenderMaterialState
{
public:

    // The mip bytes' encoding. BC4 / R8: one channel, never sRGB. BC5 / Rg8 as albedo: a two-channel mask, never sRGB.
    // Appended only: the .tex cache files store the value.
    enum class ETextureEncoding : uint8 { Rgba8, BC1, BC3, BC5, BC4, R8, Rg8 };

    struct TextureDesc
    {
        uint32 width = 0;
        uint32 height = 0;
        const oc::vector<oc::span<uint8>>* albedoMips = nullptr;  // sRGB, level 0 first, each level half the previous
        const oc::vector<oc::span<uint8>>* normalMips = nullptr;  // optional, the same size: linear RGB tangent-space normal map
        uint32 normalWidth = 0;     // the normal slot's own size (0 = the albedo's)
        uint32 normalHeight = 0;
        ETextureEncoding albedoEncoding = ETextureEncoding::Rgba8;
        ETextureEncoding normalEncoding = ETextureEncoding::Rgba8; // BC5 sets MATERIAL_FLAG_BC5_NORMAL (Z rebuilt)
        float alphaCutoff = 0.0f;   // > 0: alpha-tested, drawn on LitMasked
        uint32 extraFlags = 0;      // RendererVKLayout::MATERIAL_FLAG_* to add
        const char* debugName = ""; // textures are named "<debugName>/albedo" and "/normal"; use "<group>/<item>"
    };

    // ---- Creating ----

    // The fallback textures, opaque, onto `pipeline`. One per system, shared by its meshes.
    static RenderMaterial createForMesh(RendererVKLayout::EPipelineIndex pipeline, bool rayTraced);
    static RenderMaterial createTextured(const TextureDesc& desc);
    // A copy of material `source` with `extraFlags` added, SHARING its textures: the handle owns the slot only.
    static RenderMaterial derive(uint16 source, uint32 extraFlags);
    // The per-entity TINT (RenderNode::setMaterialOverride): cached and shared, never freed. [Concurrency: LOCK-FREE on a hit]
    // emissive > 0 glows only on the UnlitOpaque pipeline (colour x emissive, up to 15.9); the lit pipelines draw the plain colour.
    static uint16 getOrCreateSolidColor(const glm::vec3& color, float emissive = 0.0f);

    // ---- The handle ----

    RenderMaterial() = default;
    RenderMaterial(RenderMaterial&& other) noexcept { moveFrom(other); }
    RenderMaterial& operator=(RenderMaterial&& other) noexcept;
    ~RenderMaterial() { destroy(); }

    bool isValid() const { return m_index != UINT16_MAX; }
    uint16 index() const { return m_index; } // what Renderer::spawnMeshNode and RenderTreeSet::Rep take
    uint16 albedoTexture() const;            // its albedo slot's u_textures index
    void destroy();

    // The MATERIAL_FLAG_* bits, rewritten in place. No re-record: a contents upload.
    uint32 getFlags() const;
    void setFlags(uint32 flags);

    // ---- Not copyable ----

    RenderMaterial(const RenderMaterial&) = delete;
    RenderMaterial& operator=(const RenderMaterial&) = delete;
};

// ---- Inline bodies ----

inline RenderMaterial& RenderMaterial::operator=(RenderMaterial&& other) noexcept
{
    if (this != &other)
    {
        destroy();
        moveFrom(other);
    }
    return *this;
}
