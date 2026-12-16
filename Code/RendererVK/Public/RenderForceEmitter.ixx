export module RendererVK:RenderForceEmitter;

import Core;
import Core.glm;

import :Layout;
import :RenderForceEmitterState;

// RAII owner of a GPU forcefield emitter slot (move-only). create and destroy run from ANY THREAD, but the renderer must outlive the
// owner (InitSeg.h). update and readback: between beginFrame and present, one writer per emitter.
export class RenderForceEmitter final : public RenderForceEmitterState
{
public:

    static RenderForceEmitter create(const RendererVKLayout::ForceEmitterGpu& desc); // invalid: out of slots

    RenderForceEmitter() = default;
    RenderForceEmitter(RenderForceEmitter&& other) noexcept { moveFrom(other); }
    RenderForceEmitter& operator=(RenderForceEmitter&& other) noexcept;
    ~RenderForceEmitter() { destroy(); }

    bool isValid() const { return m_slot != UINT32_MAX; }
    void destroy();

    void update(const RendererVKLayout::ForceEmitterGpu& desc);
    glm::vec4 readback() const; // ~2 frames old: xyz = applied force, w = mean opposing pressure

    RenderForceEmitter(const RenderForceEmitter&) = delete;
    RenderForceEmitter& operator=(const RenderForceEmitter&) = delete;
};

// ---- Inline bodies ----

inline RenderForceEmitter& RenderForceEmitter::operator=(RenderForceEmitter&& other) noexcept
{
    if (this != &other)
    {
        destroy();
        moveFrom(other);
    }
    return *this;
}
