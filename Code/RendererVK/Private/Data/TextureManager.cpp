module RendererVK;

import Core.Log;
import File.fwd;
import :TextureManager;
import :TextureStreamer;
import :Device;
import :Layout;

TextureManager::~TextureManager()
{
    auto waitResult = Globals::device.graphicsQueueWaitIdle();
    if (waitResult != vk::Result::eSuccess)
    {
        assert(false && "Failed to wait for device idle in TextureManager::~TextureManager");
    }
}

uint32 TextureManager::getDescriptorCap() const
{
	const uint32 deviceLimit = Globals::device.getPhysicalDevice().getProperties().limits.maxPerStageDescriptorSampledImages;
	return oc::min({ deviceLimit - 16u, (uint32)UINT16_MAX - 1u, 16u * 1024u });
}

uint16 TextureManager::upload(const ITextureData& textureData, bool generateMips, bool sRGB, uint8 minG)
{
	return uploadImpl([&](Texture& texture) { return texture.initialize(textureData, generateMips, sRGB, minG); });
}

uint16 TextureManager::upload(const char* filePath, bool generateMips, bool sRGB)
{
	return uploadImpl([&](Texture& texture) { return texture.initialize(filePath, generateMips, sRGB); });
}

uint16 TextureManager::uploadRgba8Mips(uint32 width, uint32 height, const oc::vector<oc::span<uint8>>& mips, bool sRGB, const char* debugName)
{
	const vk::Format format = sRGB ? vk::Format::eR8G8B8A8Srgb : vk::Format::eR8G8B8A8Unorm;
	return uploadImpl([&](Texture& texture) { return texture.initialize(width, height, format, mips, false, debugName); });
}

uint16 TextureManager::uploadMips(uint32 width, uint32 height, vk::Format format, const oc::vector<oc::span<uint8>>& mips, const char* debugName, bool redAsAlpha)
{
	return uploadImpl([&](Texture& texture) { return texture.initialize(width, height, format, mips, false, debugName, redAsAlpha); });
}

uint16 TextureManager::uploadImpl(const oc::function<bool(Texture&)>& initialize)
{
	// The build runs into a local texture outside the lock; the lock covers the slot claim and the streamer bookkeeping.
	Texture texture;
	// Failures are logged (the asserts are Debug-only).
	if (!initialize(texture))
	{
		Log::error("TextureManager: a texture failed to initialize (load, format or allocation): no slot");
		assert(false && "Failed to initialize texture");
		return UINT16_MAX;
	}
	const uint64 allocatedBytes = texture.getAllocatedBytes();
	oc::unique_ptr<StreamedTextureMeta> pMeta = texture.takeStreamingMeta();

	const std::lock_guard lock(m_uploadMutex);
	if (m_textures.capacity() == 0)
		m_textures.reserve(getDescriptorCap()); // never reallocated from here on (see m_textures)
	uint16 idx;
	if (!m_freeSlots.empty())
	{
		idx = m_freeSlots.back();
		m_freeSlots.pop_back();
	}
	else
	{
		assert(m_textures.size() < UINT16_MAX && "Too many textures");
		if ((uint32)m_textures.size() >= m_maxTextures)
		{
			const uint32 maxCapacity = getDescriptorCap();
			if (m_maxTextures < maxCapacity)
			{
				m_maxTextures = oc::min(m_maxTextures * 2u, maxCapacity);
				m_generation++;
				printf("TextureManager: grew texture capacity to %u\n", m_maxTextures);
			}
			else
			{
				assert(false && "Texture capacity at device limit");
			}
		}
		if (m_textures.size() >= m_textures.capacity())
		{
			Log::error(oc::format("TextureManager: all {} texture slots in use: no slot", m_textures.capacity()));
			assert(false && "Texture slots at the descriptor cap");
			return UINT16_MAX; // a reallocation would move every slot under the main thread's readers
		}
		idx = (uint16)m_textures.size();
		m_textures.emplace_back();
	}
	m_textures[idx] = oc::move(texture);
	if (pMeta)
		Globals::textureStreamer.registerTexture(idx, oc::move(*pMeta), allocatedBytes);
	else
		Globals::textureStreamer.notePinned(allocatedBytes);
	// Refreshes the slot's bindless entries in every frame slot.
	Globals::textureStreamer.queueDescriptorWrite(idx);
	return idx;
}

Texture TextureManager::free(uint16 idx)
{
	Texture retired;
	const std::lock_guard lock(m_uploadMutex);
	assert(idx > RendererVKLayout::FALLBACK_NORMAL_TEX_IDX && idx < m_textures.size() && "freeing a fallback texture");
	Texture& texture = m_textures[idx];
	if (!texture.getImageView())
		return retired; // already freed
	Globals::textureStreamer.unregisterTexture(idx, texture.getAllocatedBytes());
	retired = oc::move(texture);
	m_freeSlots.push_back(idx);
	Globals::textureStreamer.queueDescriptorWrite(idx);
	return retired;
}