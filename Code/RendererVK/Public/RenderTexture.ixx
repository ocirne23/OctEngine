export module RendererVK:RenderTexture;

import Core;

import :RenderTextureState;
import :RenderMaterial;

// RAII owner of a bare bindless texture (move-only): its index in the shaders' u_textures. MAIN THREAD.
export class RenderTexture final : public RenderTextureState
{
public:

    // From the caller's mip chain (level 0 first), RGBA8 or the BC blocks named by `encoding`. sRGB, or LINEAR with `sRGB` false.
    static RenderTexture create(uint32 width, uint32 height, const oc::vector<oc::span<uint8>>& mips, const char* debugName,
                                RenderMaterial::ETextureEncoding encoding = RenderMaterial::ETextureEncoding::Rgba8, bool sRGB = true);

    RenderTexture() = default;
    RenderTexture(RenderTexture&& other) noexcept { moveFrom(other); }
    RenderTexture& operator=(RenderTexture&& other) noexcept;
    ~RenderTexture() { destroy(); }

    bool isValid() const { return m_index != UINT16_MAX; }
    uint16 index() const { return m_index; } // the shaders' u_textures index
    void destroy();

    RenderTexture(const RenderTexture&) = delete;
    RenderTexture& operator=(const RenderTexture&) = delete;
};

// ---- Inline bodies ----

inline RenderTexture& RenderTexture::operator=(RenderTexture&& other) noexcept
{
    if (this != &other)
    {
        destroy();
        moveFrom(other);
    }
    return *this;
}
