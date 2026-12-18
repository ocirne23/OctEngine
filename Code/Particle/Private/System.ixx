export module Particle:System;

import Core;
import Core.glm;
import RendererVK;
import Settings;
import :Effect;

// Runtime particle/decal manager (Globals::particleSystem). update() is the only place renderer emitter state is written.
// create/destroy/burst/spawnDecal are main thread only.

export class ParticleSystem;

// RAII handle to an effect instance (all its emitters). Destroying it retires the live particles over the next frames.
export class ParticleEffect final
{
public:
    ParticleEffect() = default;
    ParticleEffect(ParticleEffect&& move) noexcept : m_id(move.m_id) { move.m_id = 0; }
    ParticleEffect& operator=(ParticleEffect&& move) noexcept;
    ParticleEffect(const ParticleEffect&) = delete;
    ~ParticleEffect() { destroy(); }

    bool isValid() const { return m_id != 0; }
    void destroy();

    // Safe from the parallel entity pass (writes only this instance's slot).
    void setTransform(const glm::vec3& pos, const glm::quat& rot);
    void setVelocity(const glm::vec3& velocity);

    void setEmitting(bool emitting); // pauses/resumes continuous rates (bursts still fire)
    bool isEmitting() const;         // false for an invalid/destroyed effect
    void burst();                    // queues every emitter's Burst count this frame

private:
    friend class ParticleSystem;
    explicit ParticleEffect(uint64 id) : m_id(id) {}
    uint64 m_id = 0;
};

export class ParticleSystem final
{
public:
    void initialize() {}
    // Once per frame on the main thread, after world.update.
    void update(Renderer& renderer, float deltaSec);

    // Cached .pfx load (path relative to Assets/); nullptr on failure.
    const ParticleEffectDesc* getEffectDesc(const oc::string& path);
    void invalidateEffect(const oc::string& path); // next getEffectDesc reloads from disk

    // By cached .pfx path or an in-code desc (copied).
    ParticleEffect createEffect(const oc::string& pfxPath, const glm::vec3& pos = glm::vec3(0.0f), const glm::quat& rot = glm::quat(1, 0, 0, 0));
    ParticleEffect createEffect(const ParticleEffectDesc& desc, const glm::vec3& pos = glm::vec3(0.0f), const glm::quat& rot = glm::quat(1, 0, 0, 0));

    // Stream: the FIRST emitter's look along any number of lines. Call every frame for every line that flows (main thread,
    // before update). Particles spawn at `from` and fly to `to`. See CONTEXT.md (Streams).
    void emitStream(const oc::string& pfxPath, const glm::vec3& from, const glm::vec3& to, float particlesPerSec);

    // Puffs: one-shot bursts of the FIRST emitter's Burst count. createPuffStream: main thread, once per look
    // (UINT32_MAX when none left). emitPuff: lock-free, any thread; the frame's first MaxPuffRequests are kept.
    // See CONTEXT.md (Puffs).
    uint32 createPuffStream(const oc::string& pfxPath);
    void emitPuff(uint32 stream, const glm::vec3& pos);

    // Projects a decal (pos = hit point, normal = surface normal). Ages out per desc.lifetime (0 = persistent).
    // The oldest non-persistent decal is evicted at MAX_DECALS. Returns 0 when the spawn was dropped.
    uint32 spawnDecal(const DecalDesc& desc, const glm::vec3& pos, const glm::vec3& normal);
    void removeDecal(uint32 id);
    void clearDecals();

    uint32 getNumEffects() const { return (uint32)m_effects.size(); }
    uint32 getNumDecals() const { return (uint32)m_decals.size(); }

private:
    friend class ParticleEffect;

    struct EmitterInstance
    {
        RenderParticleEmitter rendererSlot;
        uint16 textureIdx = 0xFFFF; // PARTICLE_TEX_NONE or resolved bindless index
        float rateAccum = 0.0f;
        uint32 volumeFillSpawned = 0; // weather volumes: particles of desc.count spawned so far (fills over frames)
        bool volumePrefilled = false; // precipitation: the one-time prefill is done (steady top spawns from then on)
        float precipitationAccum = 0.0f; // precipitation: the fraction of a top spawn carried to the next frame
    };
    struct EffectInstance
    {
        uint64 id = 0;
        glm::vec3 pos{ 0.0f };
        glm::quat rot{ 1, 0, 0, 0 };
        glm::vec3 velocity{ 0.0f };
        bool emitting = true;
        bool pendingBurst = false;
        oc::shared_ptr<const ParticleEffectDesc> desc; // shared so cache invalidation can't dangle
        oc::vector<EmitterInstance> emitters;          // parallel to desc->emitters
    };
    // emitStream's state per .pfx path (main thread only: no lock).
    static constexpr uint32 StreamSlots = 12;
    struct StreamLine { glm::vec3 from, to; float rate; };
    struct Stream
    {
        oc::string path;
        oc::shared_ptr<const ParticleEffectDesc> desc;
        oc::vector<EmitterInstance> slots;  // up to StreamSlots renderer emitters, all of the desc's first emitter
        oc::vector<StreamLine> lines;       // this frame's calls; cleared by update
        uint32 cursor = 0;                  // the first line the next update serves
        uint32 idleFrames = 0;              // frames without a call
    };
    oc::vector<Stream> m_streams;
    void updateStreams(float deltaSec);

    // createPuffStream / emitPuff. A fixed table: emitPuff reads it from worker threads, so it never moves.
    static constexpr uint32 MaxPuffStreams = 4, PuffSlots = 12, MaxPuffRequests = 128;
    static constexpr float PuffRange = 150.0f; // m from the camera
    struct PuffStream
    {
        oc::string path;
        oc::shared_ptr<const ParticleEffectDesc> desc;
        oc::vector<EmitterInstance> slots;
        glm::vec3 requests[MaxPuffRequests];
        oc::atomic<uint32> count{ 0 }; // this frame's emitPuff calls (may pass MaxPuffRequests: only the first are stored)
    };
    PuffStream m_puffStreams[MaxPuffStreams];
    uint32 m_numPuffStreams = 0;
    void updatePuffs(Renderer& renderer);

    struct DecalInstance
    {
        uint32 id = 0;
        RendererVKLayout::DecalInfo info;
        float age = 0.0f;
        float lifetime = 0.0f; // 0 = persistent (removeDecal turns it finite to fade out)
        float fadeOutTime = 1.0f;
    };

    ParticleEffect createEffectInstance(oc::shared_ptr<const ParticleEffectDesc> desc, const glm::vec3& pos, const glm::quat& rot);
    EffectInstance* findEffect(uint64 id);
    void destroyEffect(uint64 id);
    uint16 getTexture(const oc::string& path, bool sRGB); // PARTICLE_TEX_NONE while tryGetTexture is false
    // The cached texture. Off main it loads inline; on MAIN an uncached one loads on a job and this is false until it is in.
    bool tryGetTexture(const oc::string& path, bool sRGB, uint16& out);

    // Serializes m_effects and the caches under parallel spawn jobs. Held for short map work only: .pfx loads, texture
    // loads and slot creation run outside it. setTransform / setVelocity stay lock-free.
    std::mutex m_effectMutex;
    oc::vector<EffectInstance> m_effects;
    oc::vector<DecalInstance> m_decals;
    oc::unordered_map<oc::string, oc::shared_ptr<const ParticleEffectDesc>> m_effectCache;
    oc::unordered_map<oc::string, uint16> m_textureCache;
    oc::unordered_set<oc::string> m_textureLoading; // main-thread requests loading on a job
    uint64 m_nextEffectId = 1;
    uint32 m_nextDecalId = 1;
    uint32 m_rngState = 0x12345678;
    glm::vec3 m_prevCameraPos{ 0.0f };
    bool m_hasPrevCamera = false;

    // Built-in ambient volumes, toggled by "Particles/<Name>". Rain and snow also follow the weather at the camera
    // (Renderer::getWeatherAtCamera). See WeatherVolumes.md.
    struct BuiltinEffect
    {
        const ParticleBuiltinSettings& settings; // Globals::settings.particleSystem
        const char* path;
        int weather = -1; // the getWeatherAtCamera component it follows (0 snow, 1 rain), -1 none
        ParticleEffect effect;
        float amount = 0.0f; // this frame's count share (update)
    };
    BuiltinEffect m_builtins[4] = {
        { Globals::settings.particleSystem.rain, "Effects/rain.pfx", 1 },
        { Globals::settings.particleSystem.snow, "Effects/snow.pfx", 0 },
        { Globals::settings.particleSystem.dust, "Effects/dust.pfx" },
        { Globals::settings.particleSystem.underwater, "Effects/underwater.pfx" },
    };
    // GPU-spawned producers: the renderer spawns into these instances' first emitter slots (no CPU spawns).
    ParticleEffect m_oceanSprayEffect;
    ParticleEffect m_riverMistEffect;
};

export namespace Globals
{
OC_INIT_SEG(OC_SEG_GPU_EFFECTS)
    ParticleSystem particleSystem;
}
