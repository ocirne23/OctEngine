export module RendererVK:Texture;

import Core;
import File.fwd;

import :VK;
import :Device;
import :Allocator;
import :TextureStreamer;

export class Texture final
{
public:
    Texture();
    ~Texture();
    Texture(const Texture& copy) = delete;
    Texture(Texture&& move);
    Texture& operator=(Texture&& move); // destroys the current image, then adopts (slot fill by TextureManager)

    // Frees the image and view and resets to empty. The caller guarantees no frame in flight samples it.
    void destroy();

    bool initialize(const char* filePath, bool generateMips, bool sRGB = false);
    // sRGB: albedo and emissive, sampled through an Srgb format. Data textures (normals, metal/roughness) stay Unorm.
    // minG: a floor on the G channel of decoded data (the roughness the shaders read unguarded). DDS keeps its stored values.
    bool initialize(const ITextureData& textureData, bool generateMips, bool sRGB = false, uint8 minG = 0);
    // redAsAlpha: the view shows red in all four channels (an alpha mask). A two-channel format keeps its green.
    bool initialize(uint32 width, uint32 height, vk::Format format, const oc::vector<oc::span<uint8>>& imageDataMips, bool generateMips, const char* debugName,
        bool redAsAlpha = false);

    vk::ImageView getImageView() const { return m_imageView; }
    vk::Image getImage() const { return m_image; }
    vk::Format getFormat() const { return m_format; }
    uint64 getAllocatedBytes() const;

    // Streaming metadata from the DDS header, moved into the TextureStreamer. Null when unstreamable.
    oc::unique_ptr<StreamedTextureMeta> takeStreamingMeta() { return oc::move(m_pStreamingMeta); }

    // Residency change: takes a replacement image (another mip range of the same source) and returns the old handles.
    void adoptStreamedImage(vk::Image image, VmaAllocation memory, vk::ImageView view, uint32 numMips,
        vk::Image& outOldImage, VmaAllocation& outOldMemory, vk::ImageView& outOldView)
    {
        outOldImage = m_image;
        outOldMemory = m_imageMemory;
        outOldView = m_imageView;
        m_image = image;
        m_imageMemory = memory;
        m_imageView = view;
        m_numMipLevels = numMips;
    }

    // Adopts an image the renderer made and writes on the GPU (one mip: the snow site map). destroy frees it.
    void adoptImage(vk::Image image, VmaAllocation memory, vk::ImageView view, vk::Format format, uint32 width, uint32 height)
    {
        m_image = image;
        m_imageMemory = memory;
        m_imageView = view;
        m_format = format;
        m_width = width;
        m_height = height;
        m_numMipLevels = 1;
    }

private:

    // Dims of the live mip 0: the resident top mip when streamed, not the source size.
    uint32 m_width = 0;
    uint32 m_height = 0;
    uint32 m_numMipLevels = 0;
    vk::Format m_format;
    vk::Image m_image;
    VmaAllocation m_imageMemory = nullptr;
    vk::ImageView m_imageView;
    oc::unique_ptr<StreamedTextureMeta> m_pStreamingMeta;
};