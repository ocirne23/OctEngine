export module RendererVK:RenderParticleEmitter;

import Core;

import :Layout;
import :RenderParticleEmitterState;

// RAII owner of a GPU particle emitter slot (move-only). Destroying it lets the live particles die out, then reuses the slot. create and
// destroy run from ANY THREAD, but the renderer must outlive the owner (InitSeg.h). update and emit: between beginFrame and present.
export class RenderParticleEmitter final : public RenderParticleEmitterState
{
public:

    static RenderParticleEmitter create(const RendererVKLayout::ParticleEmitterGpu& desc); // invalid: out of slots

    RenderParticleEmitter() = default;
    RenderParticleEmitter(RenderParticleEmitter&& other) noexcept { moveFrom(other); }
    RenderParticleEmitter& operator=(RenderParticleEmitter&& other) noexcept;
    ~RenderParticleEmitter() { destroy(); }

    bool isValid() const { return m_slot != UINT32_MAX; }
    uint32 slot() const { return m_slot; } // what Renderer::setOceanSprayEmitter / setRiverMistEmitter take
    void destroy();

    void update(const RendererVKLayout::ParticleEmitterGpu& desc);
    void emit(uint32 count); // spawns `count` particles this frame

    RenderParticleEmitter(const RenderParticleEmitter&) = delete;
    RenderParticleEmitter& operator=(const RenderParticleEmitter&) = delete;
};

// ---- Inline bodies ----

inline RenderParticleEmitter& RenderParticleEmitter::operator=(RenderParticleEmitter&& other) noexcept
{
    if (this != &other)
    {
        destroy();
        moveFrom(other);
    }
    return *this;
}
