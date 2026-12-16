export module RendererVK:Sampler;

import :VK;

export class Sampler final
{
public:
    Sampler();
    ~Sampler();
    Sampler(const Sampler&) = delete;

    // maxAnisotropy <= 1 = off. A second call replaces the sampler: the GPU must no longer use the old one.
    bool initialize(vk::SamplerAddressMode addressMode = vk::SamplerAddressMode::eRepeat, float maxAnisotropy = 16.0f, float mipLodBias = 0.0f);

    vk::Sampler getSampler() const { return m_sampler; }

private:

    vk::Sampler m_sampler;
};