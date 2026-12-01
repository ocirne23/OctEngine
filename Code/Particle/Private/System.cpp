module Particle;

import Core;
import Core.glm;
import RendererVK;
import Settings;
import :Effect;
import :System;

using namespace RendererVKLayout;

// ---- small math helpers (no gtx dependency) ----

static glm::quat rotationBetween(const glm::vec3& from, const glm::vec3& to)
{
    const float d = glm::dot(from, to);
    if (d > 0.99999f)
        return glm::quat(1, 0, 0, 0);
    if (d < -0.99999f)
    {
        glm::vec3 axis = glm::cross(from, glm::vec3(1, 0, 0));
        if (glm::dot(axis, axis) < 1e-6f)
            axis = glm::cross(from, glm::vec3(0, 1, 0));
        axis = glm::normalize(axis);
        return glm::quat(0.0f, axis.x, axis.y, axis.z); // 180 degrees
    }
    const glm::vec3 axis = glm::cross(from, to);
    return glm::normalize(glm::quat(1.0f + d, axis.x, axis.y, axis.z));
}

static glm::quat axisAngle(const glm::vec3& axis, float angle)
{
    const float half = angle * 0.5f;
    const float s = std::sin(half);
    return glm::quat(std::cos(half), axis.x * s, axis.y * s, axis.z * s);
}

static glm::vec4 quatToVec4(const glm::quat& q) { return glm::vec4(q.x, q.y, q.z, q.w); }

// ---- ParticleEffect handle ----

ParticleEffect& ParticleEffect::operator=(ParticleEffect&& move) noexcept
{
    if (this != &move)
    {
        destroy();
        m_id = move.m_id;
        move.m_id = 0;
    }
    return *this;
}

void ParticleEffect::destroy()
{
    if (m_id != 0)
    {
        Globals::particleSystem.destroyEffect(m_id);
        m_id = 0;
    }
}

void ParticleEffect::setTransform(const glm::vec3& pos, const glm::quat& rot)
{
    if (ParticleSystem::EffectInstance* inst = Globals::particleSystem.findEffect(m_id))
    {
        inst->pos = pos;
        inst->rot = rot;
    }
}

void ParticleEffect::setVelocity(const glm::vec3& velocity)
{
    if (ParticleSystem::EffectInstance* inst = Globals::particleSystem.findEffect(m_id))
        inst->velocity = velocity;
}

void ParticleEffect::setEmitting(bool emitting)
{
    // Locked: called at component spawn, which may run on a spawn job while another job's
    // createEffect grows m_effects under findEffect (parallel entity spawning).
    const std::lock_guard lock(Globals::particleSystem.m_effectMutex);
    if (ParticleSystem::EffectInstance* inst = Globals::particleSystem.findEffect(m_id))
        inst->emitting = emitting;
}

bool ParticleEffect::isEmitting() const
{
    const ParticleSystem::EffectInstance* inst = Globals::particleSystem.findEffect(m_id);
    return inst != nullptr && inst->emitting;
}

void ParticleEffect::burst()
{
    if (ParticleSystem::EffectInstance* inst = Globals::particleSystem.findEffect(m_id))
        inst->pendingBurst = true;
}

// ---- ParticleSystem ----

uint16 ParticleSystem::getTexture(const oc::string& path, bool sRGB)
{
    if (path.empty())
        return (uint16)PARTICLE_TEX_NONE;
    // Whole-body lock ON PURPOSE (unlike getEffectDesc's double-check): a racing double-load would
    // mint an orphan texture slot that cannot be freed without the GPU-idle contract of
    // TextureManager::free. Texture loads are once per path; concurrent DIFFERENT paths serialize
    // here, which is acceptable for that rarity.
    const std::lock_guard lock(m_effectMutex);
    if (auto it = m_textureCache.find(path); it != m_textureCache.end())
        return it->second;
    const uint16 idx = Globals::rendererVK.loadEffectTexture(path.c_str(), sRGB);
    m_textureCache.emplace(path, idx);
    return idx;
}

const ParticleEffectDesc* ParticleSystem::getEffectDesc(const oc::string& path)
{
    {
        const std::lock_guard lock(m_effectMutex); // parallel entity spawning
        if (auto it = m_effectCache.find(path); it != m_effectCache.end())
            return it->second.get();
    }
    // The .pfx file load runs OUTSIDE the lock; a rare same-path race loads twice and the second
    // emplace yields to the first (returns the cached one), which only costs the extra IO.
    auto desc = oc::make_shared<ParticleEffectDesc>();
    oc::string error;
    if (!loadParticleEffect(path, *desc, error))
    {
        printf("ParticleSystem: failed to load %s: %s\n", path.c_str(), error.c_str());
        return nullptr;
    }
    const std::lock_guard lock(m_effectMutex);
    return m_effectCache.emplace(path, oc::move(desc)).first->second.get();
}

void ParticleSystem::invalidateEffect(const oc::string& path)
{
    const std::lock_guard lock(m_effectMutex); // parallel entity spawning
    m_effectCache.erase(path); // live instances keep their shared_ptr desc
}

ParticleEffect ParticleSystem::createEffect(const oc::string& pfxPath, const glm::vec3& pos, const glm::quat& rot)
{
    getEffectDesc(pfxPath); // populate the cache (locks internally)
    oc::shared_ptr<const ParticleEffectDesc> desc;
    {
        const std::lock_guard lock(m_effectMutex); // parallel entity spawning
        if (auto it = m_effectCache.find(pfxPath); it != m_effectCache.end())
            desc = it->second;
    }
    return desc ? createEffectInstance(oc::move(desc), pos, rot) : ParticleEffect();
}

ParticleEffect ParticleSystem::createEffect(const ParticleEffectDesc& desc, const glm::vec3& pos, const glm::quat& rot)
{
    return createEffectInstance(oc::make_shared<const ParticleEffectDesc>(desc), pos, rot); // locks internally
}

ParticleEffect ParticleSystem::createEffectInstance(oc::shared_ptr<const ParticleEffectDesc> desc, const glm::vec3& pos, const glm::quat& rot)
{
    // The whole instance is BUILT unlocked (getTexture and the renderer slot API lock internally);
    // only the id mint + m_effects push takes the effect mutex (parallel entity spawning).
    EffectInstance inst;
    inst.pos = pos;
    inst.rot = rot;
    inst.desc = oc::move(desc);
    inst.emitters.reserve(inst.desc->emitters.size());
    for (const ParticleEmitterDesc& e : inst.desc->emitters)
    {
        EmitterInstance emitter;
        emitter.textureIdx = getTexture(e.texturePath, e.textureSRGB);
        emitter.rendererSlot = RenderParticleEmitter::create(e.toGpu(emitter.textureIdx));
        if (!emitter.rendererSlot.isValid())
        {
            printf("ParticleSystem: out of emitter slots for effect '%s'\n", inst.desc->name.c_str());
            continue;
        }
        inst.emitters.push_back(oc::move(emitter));
    }
    if (inst.emitters.empty())
        return ParticleEffect();
    const std::lock_guard lock(m_effectMutex);
    inst.id = m_nextEffectId++;
    m_effects.push_back(oc::move(inst));
    return ParticleEffect(m_effects.back().id);
}

ParticleSystem::EffectInstance* ParticleSystem::findEffect(uint64 id)
{
    for (EffectInstance& inst : m_effects)
        if (inst.id == id)
            return &inst;
    return nullptr;
}

void ParticleSystem::destroyEffect(uint64 id)
{
    // Take the instance OUT under the lock; its renderer slots retire and its desc/emitter storage
    // frees when `removed` goes out of scope, after the unlock (parallel entity destruction).
    EffectInstance removed;
    {
        const std::lock_guard lock(m_effectMutex);
        size_t i = 0;
        for (; i < m_effects.size(); ++i)
            if (m_effects[i].id == id)
                break;
        if (i == m_effects.size())
            return;
        removed = oc::move(m_effects[i]);
        m_effects.erase(m_effects.begin() + i);
    }
}

// ---- Streams (emitStream) ----

void ParticleSystem::emitStream(const oc::string& pfxPath, const glm::vec3& from, const glm::vec3& to, float particlesPerSec)
{
    if (particlesPerSec <= 0.0f)
        return;
    Stream* stream = nullptr;
    for (Stream& s : m_streams)
        if (s.path == pfxPath)
            stream = &s;
    if (!stream)
    {
        m_streams.emplace_back();
        stream = &m_streams.back();
        stream->path = pfxPath;
    }
    stream->lines.push_back({ from, to, particlesPerSec });
}

void ParticleSystem::updateStreams(float deltaSec)
{
    for (Stream& stream : m_streams)
    {
        const uint32 numLines = (uint32)stream.lines.size();
        if (numLines == 0)
        {
            // No call for ~10 s: the slots go back (their particles retire), the entry stays for the next call.
            if (++stream.idleFrames > 600 && !stream.slots.empty())
            {
                stream.slots.clear();
                stream.desc.reset();
            }
            continue;
        }
        stream.idleFrames = 0;
        if (!stream.desc)
        {
            getEffectDesc(stream.path); // populate the cache (locks internally)
            const std::lock_guard lock(m_effectMutex);
            if (auto it = m_effectCache.find(stream.path); it != m_effectCache.end())
                stream.desc = it->second;
        }
        if (!stream.desc || stream.desc->emitters.empty())
        {
            stream.lines.clear();
            continue;
        }
        const ParticleEmitterDesc& desc = stream.desc->emitters[0];
        if (stream.slots.empty())
        {
            const uint16 texture = getTexture(desc.texturePath, desc.textureSRGB);
            for (uint32 i = 0; i < StreamSlots; ++i)
            {
                EmitterInstance slot;
                slot.textureIdx = texture;
                slot.rendererSlot = RenderParticleEmitter::create(desc.toGpu(texture));
                if (!slot.rendererSlot.isValid())
                    break; // out of emitter slots: the stream runs on what it got
                stream.slots.push_back(oc::move(slot));
            }
            if (stream.slots.empty())
                printf("ParticleSystem: out of emitter slots for stream '%s'\n", stream.path.c_str());
        }
        const uint32 serve = oc::min((uint32)stream.slots.size(), numLines);
        if (serve == 0)
        {
            stream.lines.clear();
            continue;
        }
        // Each served line gets what it is due since its last turn: its rate x the frame x (lines / served). The
        // fraction is dithered, so a slow rate still averages right.
        const float turn = deltaSec * (float)numLines / (float)serve;
        const float speed = oc::max((desc.speedMin + desc.speedMax) * 0.5f, 0.1f);
        stream.cursor %= numLines;
        for (uint32 j = 0; j < serve; ++j)
        {
            const StreamLine& line = stream.lines[(stream.cursor + j) % numLines];
            const glm::vec3 axis = line.to - line.from;
            const float length = glm::length(axis);
            if (length < 0.05f)
                continue;
            const glm::vec3 dir = axis / length;
            m_rngState = m_rngState * 747796405u + 2891336453u;
            const float rollA = (float)(m_rngState >> 8) * (1.0f / 16777216.0f);
            m_rngState = m_rngState * 747796405u + 2891336453u;
            const float rollB = (float)(m_rngState >> 8) * (1.0f / 16777216.0f);
            // The packet starts a random way into the gap the line's last turn left (the particles of one turn
            // would otherwise all start at `from`, as a clump every turn), at most half the line.
            const float start = oc::min(rollA * speed * turn, length * 0.5f);
            const float life = (length - start) / speed;
            ParticleEmitterGpu gpu = desc.toGpu(stream.slots[j].textureIdx);
            gpu.posSpawnRadius = glm::vec4(line.from + dir * start, gpu.posSpawnRadius.w);
            gpu.rotation = quatToVec4(rotationBetween(glm::vec3(0, 1, 0), dir));
            gpu.lifeParams.x = oc::max(life * 0.85f, 0.01f); // it ends at, or a little before, `to`
            gpu.lifeParams.y = oc::max(life, 0.01f);
            gpu.velocityInherit = glm::vec4(0.0f);
            stream.slots[j].rendererSlot.update(gpu);
            const uint32 count = (uint32)(line.rate * turn + rollB);
            if (count > 0)
                stream.slots[j].rendererSlot.emit(count);
        }
        stream.cursor = (stream.cursor + serve) % numLines;
        stream.lines.clear();
    }
}

// ---- Puffs (createPuffStream / emitPuff) ----

uint32 ParticleSystem::createPuffStream(const oc::string& pfxPath)
{
    for (uint32 i = 0; i < m_numPuffStreams; ++i)
        if (m_puffStreams[i].path == pfxPath)
            return i;
    if (m_numPuffStreams >= MaxPuffStreams)
    {
        printf("ParticleSystem: out of puff streams for '%s'\n", pfxPath.c_str());
        return UINT32_MAX;
    }
    m_puffStreams[m_numPuffStreams].path = pfxPath;
    return m_numPuffStreams++;
}

void ParticleSystem::emitPuff(uint32 stream, const glm::vec3& pos)
{
    if (stream >= MaxPuffStreams)
        return;
    PuffStream& s = m_puffStreams[stream];
    if (s.count.load(oc::memory_order_relaxed) >= MaxPuffRequests)
        return; // the frame's list is full (also: no update runs, headless - the count then stays at the cap)
    const uint32 index = s.count.fetch_add(1, oc::memory_order_relaxed);
    if (index < MaxPuffRequests)
        s.requests[index] = pos;
}

void ParticleSystem::updatePuffs(Renderer& renderer)
{
    const glm::vec3 eye = renderer.cameraPos();
    for (uint32 p = 0; p < m_numPuffStreams; ++p)
    {
        PuffStream& stream = m_puffStreams[p];
        const uint32 stored = oc::min(stream.count.exchange(0, oc::memory_order_relaxed), MaxPuffRequests);
        if (stored == 0)
            continue;
        // Keep the ones near the camera (in place, at the front of the list).
        uint32 kept = 0;
        for (uint32 i = 0; i < stored; ++i)
        {
            const glm::vec3 d = stream.requests[i] - eye;
            if (glm::dot(d, d) <= PuffRange * PuffRange)
                stream.requests[kept++] = stream.requests[i];
        }
        if (kept == 0)
            continue;
        if (!stream.desc)
        {
            getEffectDesc(stream.path); // populate the cache (locks internally)
            const std::lock_guard lock(m_effectMutex);
            if (auto it = m_effectCache.find(stream.path); it != m_effectCache.end())
                stream.desc = it->second;
        }
        if (!stream.desc || stream.desc->emitters.empty())
            continue;
        const ParticleEmitterDesc& desc = stream.desc->emitters[0];
        if (stream.slots.empty())
        {
            const uint16 texture = getTexture(desc.texturePath, desc.textureSRGB);
            for (uint32 i = 0; i < PuffSlots; ++i)
            {
                EmitterInstance slot;
                slot.textureIdx = texture;
                slot.rendererSlot = RenderParticleEmitter::create(desc.toGpu(texture));
                if (!slot.rendererSlot.isValid())
                    break;
                stream.slots.push_back(oc::move(slot));
            }
        }
        const uint32 serve = oc::min((uint32)stream.slots.size(), kept);
        const glm::vec3 dir = glm::dot(desc.localDirection, desc.localDirection) > 1e-6f ? glm::normalize(desc.localDirection) : glm::vec3(0, 1, 0);
        for (uint32 j = 0; j < serve; ++j)
        {
            const glm::vec3 pos = stream.requests[(uint32)((uint64)j * kept / serve)]; // spread evenly over the kept list
            ParticleEmitterGpu gpu = desc.toGpu(stream.slots[j].textureIdx);
            gpu.posSpawnRadius = glm::vec4(pos + desc.localOffset, gpu.posSpawnRadius.w);
            gpu.rotation = quatToVec4(rotationBetween(glm::vec3(0, 1, 0), dir));
            gpu.velocityInherit = glm::vec4(0.0f);
            stream.slots[j].rendererSlot.update(gpu);
            if (desc.burst > 0)
                stream.slots[j].rendererSlot.emit(desc.burst);
        }
    }
}

void ParticleSystem::update(Renderer& renderer, float deltaSec)
{
    ProfileScope profileScope("Particles", EProfileCategory::Particle);

    // The built-in volumes: one camera-following effect each, on by its toggle (full count) or, for rain and snow, while
    // the weather lets it fall at the camera (x how hard). Below 1 % the volume goes.
    const auto syncWeather = [this](bool wanted, ParticleEffect& effect, const char* path)
    {
        if (wanted && !effect.isValid())
            effect = createEffect(oc::string(path));
        else if (!wanted && effect.isValid())
            effect.destroy();
    };
    const glm::vec2 weather = renderer.getWeatherAtCamera();
    for (BuiltinEffect& b : m_builtins)
    {
        const float fromWeather = b.weather >= 0 ? weather[b.weather] : 0.0f;
        b.amount = b.settings.enabled ? 1.0f : fromWeather;
        syncWeather(b.amount >= 0.01f, b.effect, b.path);
    }
    // Ocean spray: the renderer's producer pass spawns into this instance's emitter slot (GPU spawn path).
    syncWeather(Globals::settings.particleSystem.oceanSpray, m_oceanSprayEffect, "Effects/ocean_spray.pfx");
    {
        // The producer spawns every request into the .pfx's FIRST emitter; further emitters would never
        // be reached, so the asset authors exactly one.
        uint32 slot = UINT32_MAX;
        if (const EffectInstance* inst = findEffect(m_oceanSprayEffect.m_id))
            if (!inst->emitters.empty())
                slot = inst->emitters[0].rendererSlot.slot();
        renderer.setOceanSprayEmitter(slot);
    }
    // River mist: the same, for the renderer's river mist producer.
    syncWeather(Globals::settings.particleSystem.riverMist, m_riverMistEffect, "Effects/river_mist.pfx");
    {
        uint32 slot = UINT32_MAX;
        if (const EffectInstance* inst = findEffect(m_riverMistEffect.m_id))
            if (!inst->emitters.empty())
                slot = inst->emitters[0].rendererSlot.slot();
        renderer.setRiverMistEmitter(slot);
    }

    // Weather volumes fill over frames: MAX_PARTICLE_SPAWNS_PER_FRAME caps the whole frame's spawn
    // map, so one volume takes at most half of it and leaves room for everything else.
    constexpr uint32 VOLUME_FILL_PER_FRAME = MAX_PARTICLE_SPAWNS_PER_FRAME / 2;
    // The union of every occluding volume this frame, handed to the renderer for the NEXT frame's
    // top-down rain occlusion map.
    glm::vec3 occlusionMin(FLT_MAX), occlusionMax(-FLT_MAX);
    bool occlusionRequested = false;

    // Precipitation: the frame the GPU sim steps (its own clamp and time scale) and the camera's vertical speed - the
    // box top rides the camera, so a rising camera meets more rain and a falling one less.
    const float simDt = oc::min(deltaSec, 0.25f);
    const float simTimeScale = Globals::settings.particles.timeScale;
    const glm::vec3 cameraPos = renderer.cameraPos();
    const glm::vec3 cameraMove = m_hasPrevCamera ? cameraPos - m_prevCameraPos : glm::vec3(0.0f);
    const float cameraRise = deltaSec > 1e-5f ? cameraMove.y / deltaSec : 0.0f;
    m_prevCameraPos = cameraPos;
    m_hasPrevCamera = true;

    // Effects: refresh every emitter slot's GPU config from its desc + instance transform (so live
    // .pfx edits and moving emitters both just work) and turn rates/bursts into spawn requests.
    for (EffectInstance& inst : m_effects)
    {
        // A built-in effect's live multiplier tweaks (count / size / alpha); 1 for everything else.
        float countScale = 1.0f, sizeScale = 1.0f, alphaScale = 1.0f, sizeVarScale = 1.0f;
        for (const BuiltinEffect& b : m_builtins)
        {
            if (b.effect.m_id == inst.id)
            {
                countScale = b.settings.countScale * b.amount;
                sizeScale = b.settings.sizeScale;
                alphaScale = b.settings.alphaScale;
                sizeVarScale = b.settings.sizeVarScale;
                break;
            }
        }
        for (size_t i = 0; i < inst.emitters.size() && i < inst.desc->emitters.size(); ++i)
        {
            const ParticleEmitterDesc& desc = inst.desc->emitters[i];
            EmitterInstance& emitter = inst.emitters[i];

            ParticleEmitterGpu gpu = desc.toGpu(emitter.textureIdx);
            gpu.sizeParams.x *= sizeScale;
            gpu.sizeParams.y *= sizeScale;
            gpu.sizeParams.z = oc::clamp(gpu.sizeParams.z * sizeVarScale, 0.0f, 1.0f); // outside [0, 1] would flip sizes negative
            gpu.colorStart.w *= alphaScale;
            gpu.colorEnd.w *= alphaScale;
            // The ocean spray is authored at the model sea's scale: the sea is drawn shrunk by "Ocean/World
            // scale" at the model's periods, so lengths, speeds and accelerations ride s (drag, life and the
            // velocity stretch are times and stay).
            if (inst.id == m_oceanSprayEffect.m_id)
            {
                const float s = renderer.getOceanWorldScale();
                gpu.sizeParams.x *= s;
                gpu.sizeParams.y *= s;
                gpu.lifeParams.z *= s;  // gravity
                gpu.noiseParams.x *= s; // turbulence accel
                gpu.noiseParams.y /= s; // turbulence frequency (1/m)
                gpu.noiseParams.z *= s; // turbulence scroll
            }
            // A camera-following weather volume ignores the instance transform: it rides the camera
            // with an identity rotation so the box axes stay world-aligned (the wrap is per axis).
            const bool follow = desc.followCamera && desc.isVolume();
            const glm::vec3 worldPos = follow ? renderer.cameraPos() + desc.localOffset : inst.pos + inst.rot * desc.localOffset;
            const glm::quat rot = follow ? glm::quat(1, 0, 0, 0) : inst.rot;
            gpu.posSpawnRadius = glm::vec4(worldPos, gpu.posSpawnRadius.w);
            const glm::vec3 dir = glm::dot(desc.localDirection, desc.localDirection) > 1e-6f
                ? glm::normalize(desc.localDirection) : glm::vec3(0, 1, 0);
            gpu.rotation = quatToVec4(rot * rotationBetween(glm::vec3(0, 1, 0), dir));
            gpu.velocityInherit = glm::vec4(follow ? glm::vec3(0.0f) : inst.velocity, desc.inheritVelocity);
            // A LOWERED count tweak on a wrapping volume: it never ages out, so the surplus is retired by the
            // sim - a random fraction of this emitter's live particles in ONE frame (volumeFrame.x, cleared
            // by the next frame's rebuilt config). The live count is what the CPU spawned, so the
            // fraction is exact up to the binomial spread of the GPU's per-particle draw (~0.2 % at 60 k).
            const uint32 fillCount = desc.isVolume() ? (uint32)((float)desc.count * countScale) : 0;
            const bool precipitation = desc.isPrecipitation();
            if (desc.isVolume() && !precipitation && emitter.volumeFillSpawned > fillCount)
            {
                gpu.volumeFrame.x = 1.0f - (float)fillCount / (float)emitter.volumeFillSpawned;
                emitter.volumeFillSpawned = fillCount;
            }
            // Precipitation: a one-time prefill of the whole box, then a STEADY stream in at the top - the rate that
            // keeps fillCount drops in a free box (fillCount x inflow speed / box height). Drops that land die on the
            // GPU, so a lowered count simply thins the stream and the box drains within one fall.
            uint32 precipitationSpawns = 0;
            if (precipitation)
            {
                if (follow && glm::any(glm::greaterThan(glm::abs(cameraMove), desc.volume * 0.5f)))
                {
                    // A camera jump: the old drops are half a box or more off. Retire them all this frame (this frame's
                    // spawns would be retired with them, so none) and prefill the new box from the next frame.
                    gpu.volumeFrame.x = 1.0f;
                    emitter.volumeFillSpawned = 0;
                    emitter.volumePrefilled = false;
                    emitter.precipitationAccum = 0.0f;
                }
                else
                {
                    uint32 fill = 0;
                    if (!emitter.volumePrefilled)
                    {
                        fill = oc::min(fillCount - oc::min(emitter.volumeFillSpawned, fillCount), VOLUME_FILL_PER_FRAME);
                        emitter.volumeFillSpawned += fill;
                        emitter.volumePrefilled = emitter.volumeFillSpawned >= fillCount;
                    }
                    const float inflow = glm::max(desc.fallSpeed() * simTimeScale + (follow ? cameraRise : 0.0f), 0.0f);
                    emitter.precipitationAccum += (float)fillCount * inflow * simDt / (2.0f * desc.volume.y);
                    const uint32 top = oc::min((uint32)emitter.precipitationAccum, VOLUME_FILL_PER_FRAME - fill);
                    emitter.precipitationAccum = oc::min(emitter.precipitationAccum - (float)top, 1.0f); // a capped frame drops its surplus
                    precipitationSpawns = fill + top;
                    gpu.volumeFrame.y = precipitationSpawns > 0 ? (float)fill / (float)precipitationSpawns : 0.0f;
                    gpu.volumeFrame.z = inflow * simDt;
                }
            }
            emitter.rendererSlot.update(gpu);

            if (desc.isVolume() && desc.occlude)
            {
                occlusionMin = glm::min(occlusionMin, worldPos - desc.volume);
                occlusionMax = glm::max(occlusionMax, worldPos + desc.volume);
                occlusionRequested = true;
            }

            uint32 spawnCount = 0;
            if (inst.emitting && desc.rate > 0.0f)
            {
                emitter.rateAccum += desc.rate * countScale * deltaSec;
                spawnCount = (uint32)emitter.rateAccum;
                emitter.rateAccum -= (float)spawnCount;
            }
            if (inst.pendingBurst)
                spawnCount += desc.burst;
            // The fill count follows the tweak both ways: up by spawning the deficit over the next frames,
            // down through the retire fraction set above.
            if (desc.isVolume() && !precipitation && emitter.volumeFillSpawned < fillCount)
            {
                const uint32 fill = oc::min(fillCount - emitter.volumeFillSpawned, VOLUME_FILL_PER_FRAME);
                emitter.volumeFillSpawned += fill;
                spawnCount += fill;
            }
            spawnCount += precipitationSpawns;
            if (spawnCount > 0)
                emitter.rendererSlot.emit(spawnCount);
        }
        inst.pendingBurst = false;
    }
    if (occlusionRequested)
        renderer.setRainOcclusionVolume((occlusionMin + occlusionMax) * 0.5f, (occlusionMax - occlusionMin) * 0.5f);

    updateStreams(deltaSec);
    updatePuffs(renderer);

    // Decals: age, fade, submit the live set (per-frame push, like lights).
    for (size_t i = 0; i < m_decals.size();)
    {
        DecalInstance& decal = m_decals[i];
        decal.age += deltaSec;
        float opacity = 1.0f;
        if (decal.lifetime > 0.0f)
        {
            if (decal.age >= decal.lifetime)
            {
                m_decals.erase(m_decals.begin() + i);
                continue;
            }
            opacity = oc::min(1.0f, (decal.lifetime - decal.age) / oc::max(decal.fadeOutTime, 1e-3f));
        }
        RendererVKLayout::DecalInfo info = decal.info;
        info.opacity *= opacity;
        renderer.addDecal(info);
        ++i;
    }
}

uint32 ParticleSystem::spawnDecal(const DecalDesc& desc, const glm::vec3& pos, const glm::vec3& normal)
{
    if (m_decals.size() >= MAX_DECALS)
    {
        // Evict the oldest non-persistent decal; refuse only if everything is persistent.
        size_t evict = SIZE_MAX;
        for (size_t i = 0; i < m_decals.size(); ++i)
            if (m_decals[i].lifetime > 0.0f && (evict == SIZE_MAX || m_decals[i].age > m_decals[evict].age))
                evict = i;
        if (evict == SIZE_MAX)
            return 0;
        m_decals.erase(m_decals.begin() + evict);
    }

    const glm::vec3 n = glm::dot(normal, normal) > 1e-6f ? glm::normalize(normal) : glm::vec3(0, 1, 0);
    glm::quat rot = rotationBetween(glm::vec3(0, 0, 1), n);
    if (desc.randomRotation)
    {
        m_rngState = m_rngState * 747796405u + 2891336453u;
        const float roll = (float)(m_rngState >> 8) * (1.0f / 16777216.0f) * 6.2831853f;
        rot = rot * axisAngle(glm::vec3(0, 0, 1), roll);
    }

    DecalInstance decal;
    decal.id = m_nextDecalId++;
    decal.lifetime = desc.lifetime;
    decal.fadeOutTime = desc.fadeOutTime;
    decal.info.pos = pos;
    decal.info.opacity = 1.0f;
    decal.info.rotation = quatToVec4(rot);
    decal.info.halfExtents = glm::vec3(desc.size * 0.5f, oc::max(desc.depth, 0.01f));
    decal.info.angleFadeCos = std::cos(glm::radians(desc.angleFadeDeg));
    decal.info.tint = desc.tint;
    decal.info.emissive = desc.emissive;
    decal.info.normalFadeWidth = oc::max(desc.angleFadeWidth, 1e-3f); // the FS's smoothstep band: edge0 < edge1
    decal.info.params = glm::uvec4(getTexture(desc.texturePath, desc.textureSRGB),
        desc.lit ? DECAL_FLAG_LIT : 0u, 0u, 0u);
    m_decals.push_back(decal);
    return decal.id;
}

void ParticleSystem::removeDecal(uint32 id)
{
    for (DecalInstance& decal : m_decals)
    {
        if (decal.id == id)
        {
            // Turn it finite so it fades out from here.
            decal.lifetime = decal.age + oc::max(decal.fadeOutTime, 1e-3f);
            return;
        }
    }
}

void ParticleSystem::clearDecals()
{
    m_decals.clear();
}
