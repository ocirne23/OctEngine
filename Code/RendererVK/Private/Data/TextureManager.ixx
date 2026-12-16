export module RendererVK:TextureManager;

import Core;
import File.fwd;

import :VK;
import :Layout;
import :Texture;
#ifndef _MSC_VER
import :Device;    // Linux: InitSeg.h's order as imports
import :Allocator;
#endif

export class TextureManager final
{
public:

    ~TextureManager();
    uint16 upload(const ITextureData& textureData, bool generateMips, bool sRGB = false, uint8 minG = 0);
    // Standalone texture file, resolved relative to Assets/.
    uint16 upload(const char* filePath, bool generateMips, bool sRGB = false);
    // RGBA8 pixels with a caller-built mip chain (level 0 first).
    uint16 uploadRgba8Mips(uint32 width, uint32 height, const oc::vector<oc::span<uint8>>& mips, bool sRGB, const char* debugName);
    // Any format (e.g. runtime-compressed BC), each level's bytes for its size. redAsAlpha: a 1- or 2-channel mask.
    uint16 uploadMips(uint32 width, uint32 height, vk::Format format, const oc::vector<oc::span<uint8>>& mips, const char* debugName, bool redAsAlpha = false);
    // Adopts a GPU-written image (one mip); the manager owns it from here on. The writer leaves it SHADER_READ_ONLY_OPTIMAL.
    uint16 adoptImage(vk::Image image, VmaAllocation memory, vk::ImageView view, vk::Format format, uint32 width, uint32 height)
    {
        return uploadImpl([&](Texture& texture) { texture.adoptImage(image, memory, view, format, width, height); return true; });
    }
    // Takes the texture out of its slot and recycles the slot. The returned image is still sampled by frames in flight:
    // destroy it after those frames (BindlessTextures::processPendingFrees). Empty when the slot was already free.
    [[nodiscard]] Texture free(uint16 idx);
    // View for descriptor slot idx; a freed slot substitutes the fallback diffuse.
    vk::ImageView getViewForDescriptor(uint16 idx) const
    {
        const std::lock_guard lock(m_uploadMutex);
        const vk::ImageView view = m_textures[idx].getImageView();
        return view ? view : m_textures[RendererVKLayout::FALLBACK_DIFFUSE_TEX_IDX].getImageView();
    }
    const Texture& getTexture(uint16 idx) const { assert(idx < m_textures.size()); return m_textures[idx]; }
    // Mutable access for the TextureStreamer's residency swaps (adoptStreamedImage).
    Texture& getTextureMutable(uint16 idx) { assert(idx < m_textures.size()); return m_textures[idx]; }
    const oc::vector<Texture>& getTextures() const { return m_textures; }
	size_t getNumTextures() const { const std::lock_guard lock(m_uploadMutex); return m_textures.size(); }

    // Live descriptor-array capacity (doubles on upload). The Renderer re-allocates its sets when getGeneration() changes.
    uint32 getMaxTextures() const { return m_maxTextures; }
    uint32 getGeneration() const { return m_generation; }
    // Upper bound the layouts declare: the device's sampled image limit with margin, clamped to uint16 and a soft cap.
    uint32 getDescriptorCap() const;

private:

    uint16 uploadImpl(const oc::function<bool(Texture&)>& initialize);

    // Uploads may come from spawn jobs; this serializes the slot table.
    mutable std::mutex m_uploadMutex;
    // Reserved to getDescriptorCap() at the first upload and never reallocated: main-thread readers hold references into it.
    oc::vector<Texture> m_textures;
    oc::vector<uint16> m_freeSlots; // recycled by upload()
    uint32 m_maxTextures = RendererVKLayout::INITIAL_TEXTURES;
    uint32 m_generation = 0;
};

export namespace Globals
{
OC_INIT_SEG(OC_SEG_VK_DATA)
    TextureManager textureManager;
}