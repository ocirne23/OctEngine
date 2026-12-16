module Force;

import Core;
import Core.glm;
import RendererVK;
import Settings;
import Threading; // ThreadLocalScope on the PerWorker staging slots
import :ForceSystem;

using namespace RendererVKLayout;

// CPU mirror of force_field.inc.glsl's axial density bump.
float forceDistributionGain(float t, float D)
{
    const float b = (t - D) * (1.0f / 0.45f);
    return 0.15f + std::exp(-b * b);
}

// The emitter's total field budget integral (gain-weighted, 1D quadrature). Depends only on focus and distribution.
static float forceShapeBudget(float focus, float D)
{
    const float m = 1.0f - 2.0f * glm::clamp(focus, 0.0f, 1.0f);
    double sum = 0.0;
    constexpr int NUM_SAMPLES = 64;
    for (int i = 0; i < NUM_SAMPLES; ++i)
    {
        const float X = -1.0f + (i + 0.5f) * (2.0f / NUM_SAMPLES);
        const float q = glm::clamp((1.0f - X) / (1.0f + X), 1e-4f, 1e4f);
        sum += std::pow((double)q, (double)-m) * std::pow(1.0 - (double)X * X, 3.0)
            * forceDistributionGain((X + 1.0f) * 0.5f, D);
    }
    return (float)sum;
}

// Reference budget: the plain sphere (focus 0.5, width 1). Namespace scope on purpose: under /Zc:threadSafeInit-
// a function-local static reached from two job threads is a race.
static const float g_forceReferenceBudget = [] {
    double sum = 0.0;
    constexpr int NUM_SAMPLES = 64;
    for (int i = 0; i < NUM_SAMPLES; ++i)
    {
        const float X = -1.0f + (i + 0.5f) * (2.0f / NUM_SAMPLES);
        sum += std::pow(1.0 - (double)X * X, 3.0);
    }
    return (float)sum;
}();

float forceReferenceBudget() { return g_forceReferenceBudget; }

float ForceSystem::refreshDistributionScale(EmitterInstance& inst) const
{
    const float f = glm::clamp(inst.focus, 0.0f, 1.0f);
    const float D = glm::clamp(inst.distribution, 0.0f, 1.0f);
    if (inst.distNormFocus != f || inst.distNormD != D)
    {
        inst.distNormE = forceShapeBudget(f, D);
        inst.distNormFocus = f;
        inst.distNormD = D;
    }
    const float W = glm::clamp(inst.width, 0.05f, 4.0f);
    return forceReferenceBudget() / (glm::max(inst.distNormE, 1e-6f) * W * W);
}

static uint32 packDebugColor(const glm::vec3& c)
{
    const glm::vec3 s = glm::clamp(c, 0.0f, 1.0f) * 255.0f;
    return (uint32)s.x | ((uint32)s.y << 8) | ((uint32)s.z << 16) | 0xFF000000u;
}

// ---- ForceQuery handle ----

ForceQuery& ForceQuery::operator=(ForceQuery&& move) noexcept
{
    if (this != &move)
    {
        destroy();
        m_handle = move.m_handle;
        move.m_handle = 0;
    }
    return *this;
}

void ForceQuery::destroy()
{
    if (m_handle != 0)
    {
        Globals::forceSystem.destroyQuery(m_handle);
        m_handle = 0;
    }
}

void ForceQuery::setPosition(const glm::vec3& pos)
{
    if (ForceSystem::QueryInstance* inst = Globals::forceSystem.resolveQuery(m_handle))
        inst->pos = pos;
}

ForceQuery::Result ForceQuery::getResult() const
{
    if (ForceSystem::QueryInstance* inst = Globals::forceSystem.resolveQuery(m_handle))
        return inst->result;
    return Result{};
}

// ---- ForceSystem ----

void ForceSystem::setNumTeams(uint32 numTeams)
{
    // Applied by the per-frame params push: the renderer idles the device once and recompiles the force shaders.
    m_params.numTeams = glm::clamp(numTeams, 2u, (uint32)MAX_FORCE_TEAMS);
}

void ForceSystem::initialize()
{
    ProfileScope scope("ForceSystem::initialize", EProfileCategory::Force);
    // Reserved so createEmitter/createQuery never reallocate under a concurrent resolve.
    m_emitters.reserve(MAX_FORCE_INSTANCES);
    m_queries.reserve(RendererVKLayout::MAX_FORCE_QUERIES);

    m_bakeKeyStaging.initialize();
}

static float forceIsoLateral(float t, float R, float m, float W, float D, float foldedOutput, float iso);

// Visible-bounds pack (teamFlags.w, decoded by forceVisibleBounds): the iso extent of the closed-form profile at
// iso x "Visible bounds iso frac". The draws shrink to this box; the field keeps the full support. 0 = the full box stands.
static uint32 packVisibleBounds(float R, float m, float W, float D, float foldedOutput, float isoEff, float fullSide)
{
    if (isoEff <= 0.0f)
        return 0u;
    float lo = 1.0f, hi = 0.0f, lat = 0.0f;
    for (int i = 0; i <= 16; ++i)
    {
        const float t = (float)i * (1.0f / 16.0f);
        const float l = forceIsoLateral(t, R, m, W, D, foldedOutput, isoEff);
        if (l > 0.0f)
        {
            lo = glm::min(lo, t);
            hi = glm::max(hi, t);
            lat = glm::max(lat, l);
        }
    }
    if (hi < lo)
        return 0u;
    lo = glm::max(lo - 1.0f / 16.0f, 0.0f); // one-station slack for curvature between stations
    hi = glm::min(hi + 1.0f / 16.0f, 1.0f);
    const float latFrac = glm::clamp(lat * 1.1f / glm::max(fullSide, 1e-6f), 0.0f, 1.0f);
    const uint32 loQ = (uint32)(lo * 255.0f);           // floor/ceil: always conservative outward
    const uint32 hiQ = (uint32)glm::ceil(hi * 255.0f);
    const uint32 latQ = glm::max((uint32)glm::ceil(latFrac * 65535.0f), 1u);
    return loQ | (hiQ << 8) | (latQ << 16);
}

// outputScale = the distribution budget fold (refreshDistributionScale), so total emitted field stays conserved.
// flags: FORCE_FLAG_ACTIVE for a live field, FORCE_FLAG_PASSIVE for a merged member that only reads back, 0 = skip.
static ForceEmitterGpu buildEmitterGpu(const glm::vec3& pos, const glm::vec3& dir, float output,
    float reach, float focus, uint32 team, float distribution, float width, float outputScale,
    float shellAlpha, uint32 flags = FORCE_FLAG_ACTIVE)
{
    ForceEmitterGpu gpu;
    gpu.posReach = glm::vec4(pos, glm::max(reach, 1e-3f));
    const glm::vec3 d = glm::dot(dir, dir) > 1e-6f ? glm::normalize(dir) : glm::vec3(0.0f, 1.0f, 0.0f);
    gpu.dirFocus = glm::vec4(d, glm::clamp(focus, 0.0f, 1.0f));
    gpu.outputParams = glm::vec4(glm::max(output, 0.0f) * outputScale, glm::clamp(shellAlpha, 0.0f, 1.0f),
        glm::clamp(distribution, 0.0f, 1.0f), glm::clamp(width, 0.05f, 4.0f));
    // Clamp below the LIVE team count: the shaders' phi arrays are sized NUM_FORCE_TEAMS.
    gpu.teamFlags = glm::uvec4(glm::min(team, Globals::forceSystem.numTeams() - 1), flags, 0u, 0u);
    const float mFold = 1.0f - 2.0f * gpu.dirFocus.w;
    const float fullSide = 0.5f * gpu.posReach.w * (1.0f + glm::abs(mFold)) * gpu.outputParams.w * 1.03f;
    const float isoEff = glm::max(Globals::forceSystem.getParams().isoThreshold, 1e-3f)
        * Globals::forceSystem.visibleBoundsIsoFrac();
    gpu.teamFlags.w = packVisibleBounds(gpu.posReach.w, mFold, gpu.outputParams.w, gpu.outputParams.z,
        gpu.outputParams.x, isoEff, fullSide);
    return gpu;
}

// Closed-form iso lateral half-width at axial station t (mirrors forceContribution).
static float forceIsoLateral(float t, float R, float m, float W, float D, float foldedOutput, float iso)
{
    const float peak = foldedOutput * forceDistributionGain(t, D);
    if (peak <= iso)
        return 0.0f; // density trough below iso: no surface at this station
    const float u2 = 1.0f - std::sqrt(iso / peak);
    const float X = t * 2.0f - 1.0f;
    const float y2 = u2 - X * X;
    if (y2 <= 0.0f)
        return 0.0f;
    const float q = glm::clamp((1.0f - X) / (1.0f + X), 1e-4f, 1e4f);
    return 0.5f * R * W * std::sqrt(y2 * std::pow(q, -m));
}

ForceEmitter ForceSystem::createEmitter(uint32 team, const glm::vec3& pos, const glm::vec3& direction,
    float output, float reach, float focus, float distribution, float width)
{
    EmitterInstance staged;
    staged.focus = focus;
    staged.distribution = distribution;
    refreshDistributionScale(staged);
    const std::lock_guard lock(m_createMutex);
    uint32 idx;
    if (!m_freeEmitters.empty())
    {
        idx = m_freeEmitters.back();
        m_freeEmitters.pop_back();
    }
    else
    {
        if (m_emitters.size() >= MAX_FORCE_INSTANCES)
        {
            if (!m_instanceCapWarned)
            {
                m_instanceCapWarned = true;
                printf("ForceSystem: out of force emitter instances (cap %u) - new bubbles are dead handles\n",
                    MAX_FORCE_INSTANCES);
            }
            return ForceEmitter();
        }
        m_emitters.emplace_back();
        idx = (uint32)m_emitters.size() - 1;
    }
    EmitterInstance& inst = m_emitters[idx];
    inst = EmitterInstance{};
    inst.generation = m_generationCounter++;
    if (m_generationCounter == 0)
        m_generationCounter = 1;
    // No renderer slot yet: update() mints one while the emitter is ACTIVE.
    inst.team = glm::min(team, m_params.numTeams - 1);
    inst.output = output;
    inst.reach = reach;
    inst.focus = focus;
    inst.pos = pos;
    inst.dir = direction;
    inst.distribution = distribution;
    inst.width = width;
    inst.distNormE = staged.distNormE;
    inst.distNormFocus = staged.distNormFocus;
    inst.distNormD = staged.distNormD;
    ++m_numLiveEmitters;
    return ForceEmitter(((uint64)inst.generation << 32) | idx);
}

ForceQuery ForceSystem::createQuery(const glm::vec3& pos)
{
    RenderForceQuery slot = RenderForceQuery::create();
    if (!slot.isValid())
    {
        printf("ForceSystem: out of force query slots\n");
        return ForceQuery();
    }
    const std::lock_guard lock(m_createMutex);
    uint32 idx;
    if (!m_freeQueries.empty())
    {
        idx = m_freeQueries.back();
        m_freeQueries.pop_back();
    }
    else
    {
        m_queries.emplace_back();
        idx = (uint32)m_queries.size() - 1;
    }
    QueryInstance& inst = m_queries[idx];
    inst = QueryInstance{};
    inst.generation = m_generationCounter++;
    if (m_generationCounter == 0)
        m_generationCounter = 1;
    inst.rendererSlot = oc::move(slot);
    inst.pos = pos;
    return ForceQuery(((uint64)inst.generation << 32) | idx);
}

ForceSystem::EmitterInstance* ForceSystem::resolveEmitter(uint64 handle)
{
    const uint32 idx = (uint32)handle;
    const uint32 gen = (uint32)(handle >> 32);
    if (gen != 0 && idx < m_emitters.size() && m_emitters[idx].generation == gen)
        return &m_emitters[idx];
    return nullptr;
}

const ForceSystem::EmitterInstance* ForceSystem::resolveEmitter(uint64 handle) const
{
    return const_cast<ForceSystem*>(this)->resolveEmitter(handle);
}

ForceSystem::QueryInstance* ForceSystem::resolveQuery(uint64 handle)
{
    const uint32 idx = (uint32)handle;
    const uint32 gen = (uint32)(handle >> 32);
    if (gen != 0 && idx < m_queries.size() && m_queries[idx].generation == gen)
        return &m_queries[idx];
    return nullptr;
}

void ForceSystem::destroyEmitter(uint64 handle)
{
    // The renderer slot retires after the unlock (rendererSlot leaves scope). The instance is already invalid, so the
    // slot cannot be re-handed out early.
    RenderForceEmitter rendererSlot;
    {
        const std::lock_guard lock(m_createMutex);
        if (EmitterInstance* inst = resolveEmitter(handle))
        {
            rendererSlot = oc::move(inst->rendererSlot);
            inst->generation = 0;
            inst->group = 0;
            m_freeEmitters.push_back((uint32)handle);
            --m_numLiveEmitters;
            if (rendererSlot.isValid()) // a gated-off emitter holds none
                --m_numSlottedEmitters;
        }
    }
}

void ForceSystem::destroyQuery(uint64 handle)
{
    RenderForceQuery rendererSlot;
    {
        const std::lock_guard lock(m_createMutex);
        if (QueryInstance* inst = resolveQuery(handle))
        {
            rendererSlot = oc::move(inst->rendererSlot);
            inst->generation = 0;
            m_freeQueries.push_back((uint32)handle);
        }
    }
}

// The plain sphere's budget fold, used by group and transition spheres. Namespace scope on purpose (sphereReach runs
// in the merge job's parallelFors). Declared after g_forceReferenceBudget, so static init order supplies it.
static const float g_forceSphereFold = forceReferenceBudget() / forceShapeBudget(0.5f, 0.5f);

static float forceSphereFold() { return g_forceSphereFold; }

float ForceSystem::sphereReach(float radius, float output) const
{
    const float centerDensity = output * forceSphereFold() * forceDistributionGain(0.5f, 0.5f);
    const float iso = m_params.isoThreshold;
    if (radius <= 0.0f || centerDensity <= iso * 1.001f)
        return 0.0f;
    const float u2 = 1.0f - std::sqrt(iso / centerDensity);
    return 2.0f * radius / std::sqrt(u2);
}

void ForceSystem::joinMerge()
{
    if (!m_mergeKicked)
        return;
    ProfileScope joinScope("Force merge join", EProfileCategory::Wait);
    Globals::jobSystem.wait(m_mergeCounter);
    m_mergeKicked = false;
}

// One emitter's GPU upload. Runs on the upload jobs (own instance and slot only), or serially in update() for an emitter
// that just took a slot back.
void ForceSystem::uploadEmitter(Renderer& renderer, EmitterInstance& inst, float blendStep)
{
    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    // Transition sphere: Joining eases toward the group's sphere, Leaving toward the own bubble.
    if (inst.mergeState == EmitterInstance::EMergeState::Joining && inst.group == 0)
        inst.mergeState = EmitterInstance::EMergeState::Leaving;
    glm::vec3 sphereCenter(0.0f);
    float sphereRadius = 0.0f;
    if (inst.mergeState == EmitterInstance::EMergeState::Joining || inst.mergeState == EmitterInstance::EMergeState::Leaving)
    {
        inst.blend = glm::min(inst.blend + blendStep, 1.0f);
        const bool joining = inst.mergeState == EmitterInstance::EMergeState::Joining;
        const glm::vec3 toCenter = joining ? m_groups[inst.group - 1].center : inst.bubbleCenter;
        const float toRadius = joining ? m_groups[inst.group - 1].coverRadius : inst.bubbleRadius;
        const float s = inst.blend * inst.blend * (3.0f - 2.0f * inst.blend);
        sphereCenter = glm::mix(inst.blendFromCenter, toCenter, s);
        sphereRadius = glm::mix(inst.blendFromRadius, toRadius, s);
        inst.blendCenter = sphereCenter;
        inst.blendRadius = sphereRadius;
        if (inst.blend >= 1.0f)
        {
            if (!joining)
                inst.mergeState = EmitterInstance::EMergeState::Own;
            else if (memberCover(inst, toCenter) <= toRadius)
                inst.mergeState = EmitterInstance::EMergeState::Merged;
        }
    }
    // A Merged member projects no field: it uploads PASSIVE or not at all.
    const bool merged = inst.mergeState == EmitterInstance::EMergeState::Merged;
    const bool transition = inst.mergeState == EmitterInstance::EMergeState::Joining
        || inst.mergeState == EmitterInstance::EMergeState::Leaving;
    // Readback source: the GPU integral for flagged emitters, or for all while no bake is published.
    const bool analytic = inst.analyticReadback || !m_bakePublished;
    const uint32 readbackBit = analytic ? FORCE_FLAG_READBACK : 0u;
    const uint32 flags = !merged ? (FORCE_FLAG_ACTIVE | readbackBit)
        : (analytic && m_merge.memberReadback ? (FORCE_FLAG_ACTIVE | FORCE_FLAG_PASSIVE | FORCE_FLAG_READBACK) : 0u);
    const float output = liveOutput(inst);
    const float transitionReach = transition ? sphereReach(sphereRadius, output) : 0.0f;
    EmitterInstance sphere;
    if (transitionReach > 0.0f)
    {
        sphere.team = inst.team;
        sphere.output = output;
        sphere.reach = transitionReach;
        sphere.focus = 0.5f;
        sphere.distribution = 0.5f;
        sphere.width = 1.0f;
        sphere.shellAlpha = inst.shellAlpha;
        sphere.dir = up;
        sphere.pos = sphereCenter - up * (transitionReach * 0.5f);
    }
    const EmitterInstance& src = transitionReach > 0.0f ? sphere : inst;
    const RendererVKLayout::ForceEmitterGpu gpu = buildEmitterGpu(src.pos, src.dir, output, src.reach,
        src.focus, src.team, src.distribution, src.width,
        refreshDistributionScale(transitionReach > 0.0f ? sphere : inst), src.shellAlpha, flags);
    inst.rendererSlot.update(gpu);
    if (!analytic)
        bakedReadback(inst, gpu);
    else if (flags != 0u)
    {
        // Latch the GPU readback. Force gain applies here on the CPU, so it needs no recompute.
        const glm::vec4 readback = inst.rendererSlot.readback();
        inst.appliedForce = glm::vec3(readback) * m_params.forceGain;
        inst.pressure = readback.w;
    }
    if (m_settings.debugDraw && !merged)
        debugDrawEmitter(renderer, src);
}

void ForceSystem::bakedReadback(EmitterInstance& inst, const RendererVKLayout::ForceEmitterGpu& gpu) const
{
    // CPU mirror of force_emitter.cs over the published bake. Taps are planar at the bake height. Pressure averages over
    // the full tap count: a tap outside the own field adds zero.
    const glm::vec3 dir(gpu.dirFocus);
    const float R = gpu.posReach.w;
    const glm::vec3 center = glm::vec3(gpu.posReach) + dir * (R * 0.5f);
    const float sampleRadius = 0.35f * R;
    const float emitterOutput = glm::max(gpu.outputParams.x, 1e-4f);
    const uint32 team = gpu.teamFlags.x;
    const int ringTaps = R > 20.0f ? 16 : 8;
    glm::vec3 force(0.0f);
    float pressure = 0.0f;
    for (int s = 0; s <= ringTaps; ++s)
    {
        glm::vec3 x = center;
        if (s > 0)
        {
            const float a = (float)(s - 1) * (glm::two_pi<float>() / (float)ringTaps);
            x += glm::vec3(std::cos(a), 0.0f, std::sin(a)) * sampleRadius;
        }
        x.y = m_settings.bakeSampleHeight;
        const float wSelf = RendererVKLayout::forceContributionCpu(x, gpu) / emitterOutput;
        if (wSelf <= 0.0f)
            continue;
        const FieldSample fs = sampleBakedField(x, team);
        force += wSelf * -fs.opposingGradient;
        pressure += fs.opposing;
    }
    const float invN = 1.0f / (float)(ringTaps + 1);
    inst.appliedForce = force * (gpu.outputParams.x * invN * m_params.forceGain);
    inst.pressure = pressure * invN;
}

void ForceSystem::update(Renderer& renderer, float deltaSec)
{
    ProfileScope profileScope("Force", EProfileCategory::Force);
    joinMerge(); // normally a no-op: already joined at the loop top
    {
        ProfileScope prepareScope("Force prepare", EProfileCategory::Force);
        renderer.setForceFieldParams(m_params);
        m_retiredGroupSlots.clear();
    }
    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    const float blendStep = deltaSec / glm::max(m_merge.blendTime, 1e-3f);
    const uint32 numUploadSlots = JobSystem::numChunks((uint32)m_emitters.size(), c_uploadGrain);
    prepareSlots(m_slotChurn, numUploadSlots);
    // Per-emitter upload on jobs: own instance and own renderer slot only. An emitter whose ACTIVE gate flipped stages
    // its index in its chunk's slot; the renderer slot is minted or retired serially below.
    Globals::jobSystem.parallelFor(0u, (uint32)m_emitters.size(), c_uploadGrain, JobProfile{ "Force upload", EProfileCategory::Force },
        [&](uint32 begin, uint32 end)
    {
    SlotChurn& churn = m_slotChurn[begin / c_uploadGrain];
    for (uint32 emitterIdx = begin; emitterIdx < end; ++emitterIdx)
    {
        EmitterInstance& inst = m_emitters[emitterIdx];
        // Free, or gated off with its rest state already written: one first-line read, no write.
        if (inst.generation == 0 || (!inst.active && inst.uploadSettled))
            continue;
        const float rampStep = m_settings.activateRamp > 1e-3f ? deltaSec / m_settings.activateRamp : 1.0f;
        if (!inst.active)
        {
            // Gated off: drop any merge transition at once; the bubble shrinks out over the ramp. The GPU slot goes back
            // only once dark.
            inst.mergeState = EmitterInstance::EMergeState::Own;
            inst.group = 0;
            inst.blend = 0.0f;
            inst.ramp = glm::max(inst.ramp - rampStep, 0.0f);
            if (inst.ramp <= 0.0f)
            {
                inst.appliedForce = glm::vec3(0.0f);
                inst.pressure = 0.0f;
                inst.light.fade = 0.0f;
                if (inst.rendererSlot.isValid())
                    churn.release.push_back(emitterIdx);
                inst.uploadSettled = true;
                continue;
            }
        }
        else
        {
            inst.uploadSettled = false;
            inst.ramp = glm::min(inst.ramp + rampStep, 1.0f);
        }
        // Bubble light: lit while the emitter projects its own bubble. A cluster member steps its fade only.
        stepBubbleLight(renderer, inst.light, inst.bubbleLight && inst.bubbleRadius > 0.0f && inst.group == 0,
            inst.bubbleCenter, inst.bubbleRadius, inst.team, deltaSec, inst.shellAlpha, inst.lightCluster == 0);
        if (!inst.rendererSlot.isValid())
        {
            churn.acquire.push_back(emitterIdx); // minted AND uploaded serially below
            continue;
        }
        uploadEmitter(renderer, inst, blendStep);
    }
    });
    {
        // Slot churn, serial on main. Releases first, so a slot freed this frame is retiring before the acquires.
        ProfileScope slotScope("Force slots", EProfileCategory::Force);
        for (uint32 s = 0; s < numUploadSlots; ++s)
            for (const uint32 idx : m_slotChurn[s].release)
            {
                m_emitters[idx].rendererSlot.destroy();
                --m_numSlottedEmitters;
            }
        uint32 starved = 0;
        for (uint32 s = 0; s < numUploadSlots; ++s)
        {
            for (const uint32 idx : m_slotChurn[s].acquire)
            {
                EmitterInstance& inst = m_emitters[idx];
                // Placeholder (output 0): uploadEmitter overwrites it on the next line.
                inst.rendererSlot = RenderForceEmitter::create(buildEmitterGpu(inst.pos, inst.dir, 0.0f,
                    inst.reach, inst.focus, inst.team, inst.distribution, inst.width,
                    refreshDistributionScale(inst), inst.shellAlpha, 0u));
                if (!inst.rendererSlot.isValid())
                {
                    ++starved;
                    continue;
                }
                ++m_numSlottedEmitters;
                uploadEmitter(renderer, inst, blendStep);
            }
        }
        if (starved > 0 && !m_slotCapWarned)
        {
            m_slotCapWarned = true;
            printf("ForceSystem: out of GPU force emitter slots (%u of %u held, %u live emitters) - "
                "%u active emitters have no field\n", m_numSlottedEmitters,
                RendererVKLayout::MAX_FORCE_EMITTERS, m_numLiveEmitters, starved);
        }
        else if (starved == 0)
            m_slotCapWarned = false;
        m_settings.statEmitters = (int)m_numLiveEmitters;
        m_settings.statSlots = (int)m_numSlottedEmitters;
        // A group founded on the merge job gets its slot here, on main.
        for (MergeGroup& group : m_groups)
            if (group.generation != 0 && !group.rendererSlot.isValid())
                group.rendererSlot = RenderForceEmitter::create(buildEmitterGpu(group.center, up, 0.0f, 1.0f, 0.5f,
                    group.team, 0.5f, 1.0f, 1.0f, 1.0f, 0u));
    }
    // Per-group upload on jobs: own group, own slot, and its own members (an emitter belongs to at most one group).
    runPass((uint32)m_groups.size(), 16u, 32u, JobProfile{ "Force groups upload", EProfileCategory::Force },
        [&](uint32 begin, uint32 end)
    {
    for (uint32 g = begin; g < end; ++g)
    {
        MergeGroup& group = m_groups[g];
        if (group.generation == 0)
            continue;
        stepBubbleLight(renderer, group.light, group.coverRadius > 0.0f, group.center, group.coverRadius, group.team, deltaSec, group.shellAlpha);
        if (!group.rendererSlot.isValid())
            continue;
        // Group sphere: focus 0.5, width 1, axis up. The GPU integral runs only in shared-readback mode.
        const uint32 groupFlags = FORCE_FLAG_ACTIVE | (m_merge.memberReadback ? 0u : FORCE_FLAG_READBACK);
        group.rendererSlot.update(buildEmitterGpu(group.center - up * (group.reach * 0.5f), up, group.output, group.reach, 0.5f,
            group.team, 0.5f, 1.0f, forceSphereFold(), group.shellAlpha, groupFlags));
        const glm::vec4 readback = group.rendererSlot.readback();
        group.appliedForce = glm::vec3(readback) * m_params.forceGain;
        group.pressure = readback.w;
        if (!m_merge.memberReadback)
        {
            // Shared readback: the group's integral split by output share.
            const float invSum = 1.0f / glm::max(group.sumOutput, 1e-6f);
            for (const uint32 idx : group.members)
            {
                EmitterInstance& member = m_emitters[idx];
                if (member.mergeState != EmitterInstance::EMergeState::Merged
                    || !(member.analyticReadback || !m_bakePublished))
                    continue; // a bake-read member sampled its own position in uploadEmitter
                member.appliedForce = group.appliedForce * (glm::max(liveOutput(member), 0.0f) * invSum);
                member.pressure = group.pressure;
            }
        }
        if (m_settings.debugDrawGroups)
            debugDrawGroup(renderer, group);
    }
    });
    pushClusterLights(renderer);
    ProfileScope queriesScope("Force queries", EProfileCategory::Force);
    for (QueryInstance& query : m_queries)
    {
        if (query.generation == 0)
            continue;
        query.rendererSlot.setPosition(query.pos);
        const RendererVKLayout::ForceQueryResult result = query.rendererSlot.readback();
        query.result.valid = result.frameStamp != 0u;
        query.result.inside = result.owningTeam < MAX_FORCE_TEAMS;
        query.result.owningTeam = query.result.inside ? result.owningTeam : 0u;
        query.result.ownField = result.ownField;
        query.result.opposingField = result.bestOpposingField;
        if (m_settings.debugDrawQueries)
        {
            const uint32 color = query.result.inside
                ? packDebugColor(m_params.teamColors[query.result.owningTeam]) : 0xFF404040u;
            const float s = 0.25f;
            renderer.addDebugLine(query.pos - glm::vec3(s, 0, 0), query.pos + glm::vec3(s, 0, 0), color);
            renderer.addDebugLine(query.pos - glm::vec3(0, s, 0), query.pos + glm::vec3(0, s, 0), color);
            renderer.addDebugLine(query.pos - glm::vec3(0, 0, s), query.pos + glm::vec3(0, 0, s), color);
        }
    }
    queriesScope.stop();
    {
        ProfileScope bakeScope("Force bake", EProfileCategory::Force);
        buildBakeChunks(renderer);
        ProfileScope publishScope("Force bake publish", EProfileCategory::Force);
        publishBake(renderer);
    }
    // Kick the merge job over this frame's state. It is joined at the loop top (joinMerge).
    ProfileScope kickScope("Force merge kick", EProfileCategory::Force);
    m_mergeDeltaSec = deltaSec;
    Globals::jobSystem.submit([this] { updateMerging(m_mergeDeltaSec); },
        { "Force merge", EProfileCategory::Force }, EJobPriority::Normal, &m_mergeCounter);
    m_mergeKicked = true;
}

// Steps the bubble light's fade and pushes the point light while it is visible.
void ForceSystem::stepBubbleLight(Renderer& renderer, BubbleLight& light, bool lit, const glm::vec3& center,
    float radius, uint32 team, float deltaSec, float shellAlpha, bool push) const
{
    const ForceSystemSettings& s = m_settings;
    if (!s.bubbleLight || s.bubbleLightIntensity <= 0.0f)
    {
        light.fade = 0.0f;
        return;
    }
    const float step = deltaSec / glm::max(s.bubbleLightFade, 1e-3f);
    if (lit)
    {
        light.center = center;
        light.radius = radius;
        light.fade = glm::min(light.fade + step, 1.0f);
    }
    else
        light.fade = glm::max(light.fade - step, 0.0f);
    BubbleLightRecord record;
    if (push && bubbleLightRecord(light, shellAlpha, record))
        renderer.addLightInfo(PointLight(record.pos, record.range, bubbleLightColor(team), record.intensity));
}

bool ForceSystem::bubbleLightRecord(const BubbleLight& light, float shellAlpha, BubbleLightRecord& out) const
{
    const ForceSystemSettings& s = m_settings;
    if (light.fade <= 0.0f || light.radius <= 0.0f)
        return false;
    // Ease the fade so a light never pops at either end.
    const float f = light.fade * light.fade * (3.0f - 2.0f * light.fade);
    // Lifted by a fraction of the radius, so a centred emitter's light is not swallowed by its own mesh.
    out.pos = light.center + glm::vec3(0.0f, light.radius * s.bubbleLightHeight, 0.0f);
    out.range = light.radius * s.bubbleLightRange;
    out.intensity = s.bubbleLightIntensity * light.radius * light.radius * f * glm::clamp(shellAlpha, 0.0f, 1.0f);
    return out.intensity > 0.0f;
}

glm::vec3 ForceSystem::bubbleLightColor(uint32 team) const
{
    return glm::mix(m_params.teamColors[glm::min(team, MAX_FORCE_TEAMS - 1)], glm::vec3(1.0f), m_settings.bubbleLightWhite);
}

void ForceSystem::pushClusterLights(Renderer& renderer) const
{
    if (m_lightClusters.empty())
        return;
    ProfileScope scope("Force light clusters push", EProfileCategory::Force);
    for (uint32 c = 0; c < (uint32)m_lightClusters.size(); ++c)
    {
        const LightCluster& cluster = m_lightClusters[c];
        oc::small_vector<BubbleLightRecord, 16> records;
        float sum = 0.0f;
        glm::vec3 center(0.0f);
        for (uint32 k = cluster.first; k < cluster.first + cluster.count; ++k)
        {
            const EmitterInstance& inst = m_emitters[m_lightClusterMembers[k].first];
            BubbleLightRecord record;
            // A member destroyed (or its slot re-created) since the merge job is gone; a faded-out one adds nothing.
            if (inst.generation != m_lightClusterMembers[k].second || inst.lightCluster != c + 1 || !bubbleLightRecord(inst.light, inst.shellAlpha, record))
                continue;
            records.push_back(record);
            sum += record.intensity;
            center += record.pos * record.intensity;
        }
        if (sum <= 0.0f)
            continue;
        center /= sum;
        float range = 0.0f;
        for (const BubbleLightRecord& record : records)
            range = glm::max(range, glm::distance(record.pos, center) + record.range);
        renderer.addLightInfo(PointLight(center, range, bubbleLightColor(cluster.team), sum));
    }
}

void ForceSystem::clusterBubbleLights(uint32 numStagingSlots)
{
    ProfileScope scope("Force light clusters", EProfileCategory::Force);
    // Last pass's members revert to their own lights. A re-created slot has a new generation and is left alone.
    for (const oc::pair<uint32, uint32>& member : m_lightClusterMembers)
        if (m_emitters[member.first].generation == member.second)
            m_emitters[member.first].lightCluster = 0;
    m_lightClusters.clear();
    m_lightClusterMembers.clear();
    m_lightCandidates.clear();
    for (uint32 s = 0; s < numStagingSlots; ++s)
        for (const uint32 idx : m_lightStaging[s])
        {
            const EmitterInstance& inst = m_emitters[idx];
            m_lightCandidates.push_back({ inst.light.center, inst.light.radius, idx, inst.team });
        }
    const uint32 n = (uint32)m_lightCandidates.size();
    if (n < 2)
    {
        m_settings.statLightClusters = 0;
        return;
    }
    // Largest light seeds first. Ties by POSITION, not instance index, so server and clients form the same clusters.
    oc::sort(m_lightCandidates.begin(), m_lightCandidates.end(), [](const LightCandidate& a, const LightCandidate& b) {
        if (a.radius != b.radius) return a.radius > b.radius;
        if (a.center.x != b.center.x) return a.center.x < b.center.x;
        if (a.center.z != b.center.z) return a.center.z < b.center.z;
        return a.center.y < b.center.y;
    });
    m_lightOrder.resize(n);
    for (uint32 i = 0; i < n; ++i)
        m_lightOrder[i] = i;
    oc::sort(m_lightOrder.begin(), m_lightOrder.end(), [&](uint32 a, uint32 b) {
        return m_lightCandidates[a].center.x < m_lightCandidates[b].center.x;
    });
    m_lightTaken.assign(n, 0);
    const float joinK = glm::max(m_settings.bubbleLightMergeDistance, 0.0f);
    const float maxRadius = m_lightCandidates[0].radius;
    for (uint32 s = 0; s < n; ++s)
    {
        if (m_lightTaken[s])
            continue;
        m_lightTaken[s] = 1;
        const LightCandidate& seed = m_lightCandidates[s];
        const uint32 first = (uint32)m_lightClusterMembers.size();
        m_lightClusterMembers.emplace_back(seed.idx, m_emitters[seed.idx].generation);
        // Partners lie within the window in x: binary-search its start.
        const float window = joinK * (seed.radius + maxRadius);
        uint32 lo = 0, hi = n;
        while (lo < hi)
        {
            const uint32 mid = (lo + hi) >> 1;
            if (m_lightCandidates[m_lightOrder[mid]].center.x < seed.center.x - window) lo = mid + 1; else hi = mid;
        }
        for (uint32 o = lo; o < n; ++o)
        {
            const uint32 j = m_lightOrder[o];
            const LightCandidate& other = m_lightCandidates[j];
            if (other.center.x > seed.center.x + window)
                break;
            if (m_lightTaken[j] || other.team != seed.team)
                continue;
            const float limit = joinK * (seed.radius + other.radius);
            const glm::vec3 d = seed.center - other.center;
            if (glm::dot(d, d) >= limit * limit)
                continue;
            m_lightTaken[j] = 1;
            m_lightClusterMembers.emplace_back(other.idx, m_emitters[other.idx].generation);
        }
        const uint32 count = (uint32)m_lightClusterMembers.size() - first;
        if (count < 2)
        {
            m_lightClusterMembers.pop_back(); // a lone light keeps its own
            continue;
        }
        m_lightClusters.push_back({ first, count, seed.team });
        for (uint32 k = first; k < first + count; ++k)
            m_emitters[m_lightClusterMembers[k].first].lightCluster = (uint32)m_lightClusters.size();
    }
    m_settings.statLightClusters = (int)m_lightClusters.size();
}

void ForceSystem::debugDrawEmitter(Renderer& renderer, const EmitterInstance& inst) const
{
    const glm::vec3 dir = glm::dot(inst.dir, inst.dir) > 1e-6f ? glm::normalize(inst.dir) : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 ref = std::abs(dir.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 right = glm::normalize(glm::cross(dir, ref));
    const glm::vec3 up = glm::cross(right, dir);
    const uint32 color = packDebugColor(m_params.teamColors[glm::min(inst.team, MAX_FORCE_TEAMS - 1)]);

    const float R = glm::max(inst.reach, 1e-3f);
    const float m = 1.0f - 2.0f * glm::clamp(inst.focus, 0.0f, 1.0f);
    const float W = glm::clamp(inst.width, 0.05f, 4.0f);
    // Same fold as the upload.
    const float foldedOutput = inst.output * forceReferenceBudget() / (glm::max(inst.distNormE, 1e-6f) * W * W);
    const float D = glm::clamp(inst.distribution, 0.0f, 1.0f);
    const auto isoLateral = [&](float t) { return forceIsoLateral(t, R, m, W, D, foldedOutput, m_params.isoThreshold); };

    constexpr int STATIONS = 32;
    float maxLat = 0.0f;
    float maxLatT = 0.5f;
    for (const glm::vec3& planeAxis : { right, up })
    {
        for (const float side : { 1.0f, -1.0f })
        {
            glm::vec3 prev = inst.pos;
            for (int i = 1; i <= STATIONS; ++i)
            {
                const float t = (float)i / STATIONS;
                const float lat = isoLateral(t);
                const glm::vec3 p = inst.pos + dir * (t * R) + planeAxis * (side * lat);
                renderer.addDebugLine(prev, p, color);
                prev = p;
                if (lat > maxLat)
                {
                    maxLat = lat;
                    maxLatT = t;
                }
            }
        }
    }
    if (maxLat > 0.0f)
    {
        constexpr int SEG = 32;
        const glm::vec3 ringCenter = inst.pos + dir * (maxLatT * R);
        glm::vec3 prev = ringCenter + right * maxLat;
        for (int i = 1; i <= SEG; ++i)
        {
            const float phi = (6.2831853f / SEG) * i;
            const glm::vec3 p = ringCenter + (right * std::cos(phi) + up * std::sin(phi)) * maxLat;
            renderer.addDebugLine(prev, p, color);
            prev = p;
        }
    }
    renderer.addDebugLine(inst.pos, inst.pos + dir * R, color);
}

// ---- merging ----

static float forceDist2(const glm::vec3& a, const glm::vec3& b)
{
    const glm::vec3 d = a - b;
    return glm::dot(d, d);
}

// Bounding sphere of the uncontested iso bubble: centre at the output line's midpoint, radius = the farthest iso point.
// Radius 0 = no bubble above iso, which keeps the emitter out of every group. Runs on a job: writes only its own
// instance and the chunk's staging lists.
void ForceSystem::refreshBubbleBounds(EmitterInstance& inst, oc::vector<uint32>& candidates, oc::vector<uint32>& lightCandidates)
{
    if (!inst.active && inst.ramp <= 0.0f)
    {
        // Gated off and dark: no bubble, never a candidate. Written once; the settled flag keeps later frames a first-line read.
        if (inst.boundsSettled)
            return;
        inst.bubbleRadius = 0.0f;
        inst.candidate = false;
        inst.boundsOutput = -1.0f;
        inst.boundsSettled = true;
        return;
    }
    inst.boundsSettled = false;
    // A large bubble light that shows is a light-merge candidate (clusterBubbleLights).
    if (m_settings.bubbleLightMerge && inst.light.fade > 0.0f
        && inst.light.radius * m_settings.bubbleLightRange >= m_settings.bubbleLightMergeMinRange)
        lightCandidates.push_back((uint32)(&inst - m_emitters.data()));
    refreshDistributionScale(inst); // distNorm cache fresh before the fold below
    const float R = glm::max(inst.reach, 1e-3f);
    const glm::vec3 dir = glm::dot(inst.dir, inst.dir) > 1e-6f ? glm::normalize(inst.dir) : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 center = inst.pos + dir * (R * 0.5f);
    inst.prevBubbleCenter = inst.bubbleValid ? inst.bubbleCenter : center;
    inst.bubbleValid = true;
    inst.bubbleCenter = center;
    const float iso = m_params.isoThreshold;
    const float output = liveOutput(inst);
    if (inst.boundsOutput != output || inst.boundsReach != inst.reach || inst.boundsFocus != inst.focus
        || inst.boundsDist != inst.distribution || inst.boundsWidth != inst.width || inst.boundsIso != iso)
    {
        inst.boundsOutput = output;
        inst.boundsReach = inst.reach;
        inst.boundsFocus = inst.focus;
        inst.boundsDist = inst.distribution;
        inst.boundsWidth = inst.width;
        inst.boundsIso = iso;
        const float m = 1.0f - 2.0f * glm::clamp(inst.focus, 0.0f, 1.0f);
        const float W = glm::clamp(inst.width, 0.05f, 4.0f);
        const float D = glm::clamp(inst.distribution, 0.0f, 1.0f);
        const float foldedOutput = output * forceReferenceBudget() / (glm::max(inst.distNormE, 1e-6f) * W * W);
        float r2 = 0.0f;
        constexpr int STATIONS = 16;
        for (int i = 0; i <= STATIONS; ++i)
        {
            const float t = (float)i / STATIONS;
            const float lat = forceIsoLateral(t, R, m, W, D, foldedOutput, iso);
            if (lat <= 0.0f)
                continue;
            const float axial = (t - 0.5f) * R;
            r2 = glm::max(r2, lat * lat + axial * axial);
        }
        inst.bubbleRadius = r2 > 0.0f ? std::sqrt(r2) * 1.02f : 0.0f;
    }
    // A candidate is mergeable, has a bubble, and fits SOME group under "Max group radius". A map-scale emitter
    // would otherwise stretch the candidate cells.
    inst.candidate = inst.active && inst.mergeable && inst.bubbleRadius > 0.0f
        && m_merge.radiusScale * inst.bubbleRadius * m_merge.coverScale + m_merge.coverMargin <= m_merge.maxRadius;
    if (inst.candidate)
    {
        candidates.push_back((uint32)(&inst - m_emitters.data()));
        const float joinRadius = glm::max(m_merge.joinDistance, 0.0f) * inst.bubbleRadius;
        const uint32 bits = oc::bitCast<uint32>(joinRadius);
        uint32 seen = m_maxJoinRadiusBits.load(oc::memory_order_relaxed);
        while (bits > seen && !m_maxJoinRadiusBits.compare_exchange_weak(seen, bits, oc::memory_order_relaxed)) {}
    }
}

// Candidate cell key: 21-bit signed cell coords packed into 64 bits.
static uint64 forceCellKey(const glm::vec3& p, float invCell)
{
    const glm::ivec3 c = glm::ivec3(glm::floor(p * invCell)) + (1 << 20);
    return ((uint64)(c.x & 0x1FFFFF) << 42) | ((uint64)(c.y & 0x1FFFFF) << 21) | (uint64)(c.z & 0x1FFFFF);
}

// Runs on the merge job: no renderer access - update() allocates the renderer slot on main.
uint32 ForceSystem::createGroup(uint32 team)
{
    uint32 idx;
    if (!m_freeGroups.empty())
    {
        idx = m_freeGroups.back();
        m_freeGroups.pop_back();
    }
    else
    {
        m_groups.emplace_back();
        idx = (uint32)m_groups.size() - 1;
    }
    MergeGroup& group = m_groups[idx];
    group.members.clear();
    group.generation = m_generationCounter++;
    if (m_generationCounter == 0)
        m_generationCounter = 1;
    assert(!group.rendererSlot.isValid()); // retired by dissolveGroup
    group.team = team;
    group.light = BubbleLight{}; // a reused slot starts dark and fades in
    group.center = group.targetCenter = glm::vec3(0.0f);
    group.coverRadius = group.reach = group.output = group.sumOutput = 0.0f;
    group.targetRadius = group.targetOutput = 0.0f;
    group.shellAlpha = 1.0f;
    group.appliedForce = glm::vec3(0.0f);
    group.pressure = 0.0f;
    return idx;
}

// Every live member gets a field back where the group sphere stands.
void ForceSystem::dissolveGroup(uint32 groupIdx)
{
    MergeGroup& group = m_groups[groupIdx];
    for (const uint32 idx : group.members)
        if (idx < m_emitters.size() && m_emitters[idx].group == groupIdx + 1)
            beginLeave(m_emitters[idx], group.center, group.coverRadius);
    group.members.clear();
    if (group.rendererSlot.isValid())
        m_retiredGroupSlots.push_back(oc::move(group.rendererSlot)); // destroyed on main in update()
    group.generation = 0;
    m_freeGroups.push_back(groupIdx);
}

// Transitions restart from where the field currently is: the own bubble, the sphere uploaded last frame, or the group sphere.
void ForceSystem::beginJoin(EmitterInstance& inst, uint32 groupIdx, const glm::vec3& fromCenter, float fromRadius)
{
    const bool midTransition = inst.mergeState == EmitterInstance::EMergeState::Joining
        || inst.mergeState == EmitterInstance::EMergeState::Leaving;
    inst.blendFromCenter = midTransition ? inst.blendCenter : fromCenter;
    inst.blendFromRadius = midTransition ? inst.blendRadius : fromRadius;
    inst.blendCenter = inst.blendFromCenter;
    inst.blendRadius = inst.blendFromRadius;
    inst.blend = 0.0f;
    inst.mergeState = EmitterInstance::EMergeState::Joining;
    inst.group = groupIdx + 1;
}

void ForceSystem::beginLeave(EmitterInstance& inst, const glm::vec3& groupCenter, float groupRadius)
{
    const bool midTransition = inst.mergeState == EmitterInstance::EMergeState::Joining
        || inst.mergeState == EmitterInstance::EMergeState::Leaving;
    // Leave start: between the own bubble (0) and the group sphere (1).
    const float f = glm::clamp(m_merge.leaveFromGroup, 0.0f, 1.0f);
    inst.blendFromCenter = midTransition ? inst.blendCenter : glm::mix(inst.bubbleCenter, groupCenter, f);
    inst.blendFromRadius = midTransition ? inst.blendRadius : glm::mix(inst.bubbleRadius, groupRadius, f);
    inst.blendCenter = inst.blendFromCenter;
    inst.blendRadius = inst.blendFromRadius;
    inst.blend = 0.0f;
    inst.mergeState = EmitterInstance::EMergeState::Leaving;
    inst.group = 0;
}

// Eases the displayed sphere toward the target. The radius is floored by the Merged members' cover at the displayed centre.
void ForceSystem::smoothGroup(MergeGroup& group, float deltaSec)
{
    // Follow the members' motion 1:1 (output-weighted), so a moving crowd carries its sphere. The ease absorbs membership jumps.
    glm::vec3 motion(0.0f);
    float motionWeight = 0.0f;
    for (const uint32 idx : group.members)
    {
        const EmitterInstance& m = m_emitters[idx];
        if (m.mergeState == EmitterInstance::EMergeState::Joining && m.blend <= 0.0f)
            continue;
        const float w = glm::max(liveOutput(m), 1e-4f);
        motion += (m.bubbleCenter - m.prevBubbleCenter) * w;
        motionWeight += w;
    }
    if (motionWeight > 0.0f)
        group.center += motion / motionWeight;
    const float k = m_merge.smoothTime > 1e-4f ? 1.0f - std::exp(-deltaSec / m_merge.smoothTime) : 1.0f;
    group.center = glm::mix(group.center, group.targetCenter, k);
    group.coverRadius = glm::mix(group.coverRadius, group.targetRadius, k);
    group.output = glm::mix(group.output, group.targetOutput, k);
    float floorRadius = 0.0f;
    for (const uint32 idx : group.members)
    {
        const EmitterInstance& m = m_emitters[idx];
        if (m.mergeState == EmitterInstance::EMergeState::Merged)
            floorRadius = glm::max(floorRadius, memberCover(m, group.center));
    }
    group.coverRadius = glm::max(group.coverRadius, floorRadius * m_merge.coverScale + m_merge.coverMargin);
    group.reach = sphereReach(group.coverRadius, group.output);
}

// Group target sphere: centre = output-weighted centroid of the bubble centres, radius = the cover of every member
// plus margin. Output is never less than the densest member's, so the merged bubble is never fainter than any member.
bool ForceSystem::recomputeCover(MergeGroup& group)
{
    float sumOut = 0.0f;
    float maxOut = 0.0f;
    float maxCenterDensity = 0.0f;
    float maxAlpha = 0.0f;
    glm::vec3 centroid(0.0f);
    for (const uint32 idx : group.members)
    {
        const EmitterInstance& m = m_emitters[idx];
        const float w = glm::max(liveOutput(m), 1e-4f);
        sumOut += w;
        maxOut = glm::max(maxOut, w);
        const float W = glm::clamp(m.width, 0.05f, 4.0f);
        maxCenterDensity = glm::max(maxCenterDensity, w * forceReferenceBudget() / (glm::max(m.distNormE, 1e-6f) * W * W)
            * forceDistributionGain(0.5f, glm::clamp(m.distribution, 0.0f, 1.0f)));
        maxAlpha = glm::max(maxAlpha, m.shellAlpha);
        centroid += m.bubbleCenter * w;
    }
    if ((int)group.members.size() < glm::max(m_merge.minMembers, 1))
        return false;
    centroid /= sumOut;
    float cover = 0.0f;
    for (const uint32 idx : group.members)
    {
        const EmitterInstance& m = m_emitters[idx];
        cover = glm::max(cover, memberCover(m, centroid));
    }
    cover = cover * m_merge.coverScale + m_merge.coverMargin;

    const float sphereGain = forceDistributionGain(0.5f, 0.5f);
    float output = glm::max(sumOut * m_merge.sumFraction, maxOut);
    output = glm::max(output, maxCenterDensity / (forceSphereFold() * sphereGain));
    if (sphereReach(cover, output) <= 0.0f)
        return false;
    group.targetCenter = centroid;
    group.targetRadius = cover;
    group.targetOutput = output;
    group.sumOutput = sumOut;
    group.shellAlpha = maxAlpha;
    return true;
}

// The merge job body (see joinMerge). Per-item passes are runPass. Only the candidate sort, the pair union and the
// dissolve sweep are serial. No renderer access.
// ---- the baked pressure field (see ForceSystem.ixx) ----

static uint64 bakeChunkKey(int bx, int bz)
{
    return ((uint64)(uint32)bx << 32) | (uint32)bz;
}

// Chunk selection: support boxes are rasterized to 16 m chunk keys on jobs (one BakeKeySet per worker), then merged serially.
void ForceSystem::buildBakeChunks(Renderer& renderer)
{
    m_bakeChunkScratch.clear();
    constexpr float c_chunkSize = FORCE_BAKE_CHUNK_SAMPLES * FORCE_BAKE_SAMPLE_SPACING; // 16 m
    const auto addBox = [](BakeKeySet& keys, glm::vec2 lo, glm::vec2 hi)
    {
        const int bx0 = (int)std::floor(lo.x / c_chunkSize), bx1 = (int)std::floor(hi.x / c_chunkSize);
        const int bz0 = (int)std::floor(lo.y / c_chunkSize), bz1 = (int)std::floor(hi.y / c_chunkSize);
        for (int bz = bz0; bz <= bz1; ++bz)
            for (int bx = bx0; bx <= bx1; ++bx)
                keys.insert(bakeChunkKey(bx, bz));
    };
    bool capped = false;
    if (m_settings.bakeEnabled)
    {
        m_bakeKeyStaging.forEach([](BakeKeySet& keys) { keys.begin(); });
        runPass((uint32)m_emitters.size(), 256u, 512u, JobProfile{ "Force bake boxes", EProfileCategory::Force },
            [&](uint32 begin, uint32 end)
        {
        BakeKeySet& keys = m_bakeKeyStaging.local(); // no waits inside: the slot stays ours
        const ThreadLocalScope tlsPin;
        for (uint32 i = begin; i < end; ++i)
        {
            const EmitterInstance& inst = m_emitters[i];
            // Gated-off first: the common reject on a big map, one first-line read.
            if (inst.generation == 0 || !inst.active || !inst.rendererSlot.isValid()
                || inst.mergeState == EmitterInstance::EMergeState::Merged || inst.output <= 0.0f)
                continue;
            // Conservative XZ box of the support (the forceEmitterBounds rule): the output line
            // pos .. pos + dir * reach, expanded by the lateral half-width.
            const glm::vec3 target = inst.pos + inst.dir * inst.reach;
            const float side = 0.5f * inst.reach * (1.0f + glm::abs(1.0f - 2.0f * inst.focus))
                * glm::max(inst.width, 1.0f) * 1.05f;
            glm::vec2 lo = glm::min(glm::vec2(inst.pos.x, inst.pos.z), glm::vec2(target.x, target.z)) - side;
            glm::vec2 hi = glm::max(glm::vec2(inst.pos.x, inst.pos.z), glm::vec2(target.x, target.z)) + side;
            if (inst.mergeState == EmitterInstance::EMergeState::Joining
                || inst.mergeState == EmitterInstance::EMergeState::Leaving)
            {
                // The transition sphere: cover where it stands now too.
                const float r = glm::max(inst.blendRadius * 3.0f, 1.0f);
                lo = glm::min(lo, glm::vec2(inst.blendCenter.x, inst.blendCenter.z) - r);
                hi = glm::max(hi, glm::vec2(inst.blendCenter.x, inst.blendCenter.z) + r);
            }
            addBox(keys, lo, hi);
        }
        });
        BakeKeySet& mainKeys = m_bakeKeyStaging.local(); // main's own slot, after the join
        for (const MergeGroup& group : m_groups)
        {
            if (group.generation == 0 || !group.rendererSlot.isValid())
                continue;
            const float r = group.reach * 0.55f; // the uploaded sphere's lateral half-extent + slack
            addBox(mainKeys, glm::vec2(group.center.x, group.center.z) - r,
                   glm::vec2(group.center.x, group.center.z) + r);
        }
        // Serial merge of the workers' unique lists through one more key set.
        m_bakeMerge.begin();
        m_bakeKeyStaging.forEach([&](const BakeKeySet& keys) {
            for (const uint64 key : keys.unique)
                m_bakeMerge.insert(key);
        });
        oc::vector<uint64>& uniqueKeys = m_bakeMerge.unique;
        if (m_bakeMerge.dirty)
        {
            oc::sort(uniqueKeys.begin(), uniqueKeys.end());
            uniqueKeys.erase(oc::unique(uniqueKeys.begin(), uniqueKeys.end()), uniqueKeys.end());
        }
        capped = uniqueKeys.size() > (size_t)MAX_FORCE_BAKE_CHUNKS;
        if (capped)
        {
            // Keep the chunks nearest the covered set's centroid, so the outermost go unbaked. Never cut the sorted tail:
            // the key packs bx as uint32, so negative X sorts last and a tail cut would drop a whole half-plane.
            glm::dvec2 centroid(0.0);
            for (const uint64 key : uniqueKeys)
                centroid += glm::dvec2((int)(uint32)(key >> 32), (int)(uint32)key);
            centroid /= (double)uniqueKeys.size();
            const auto dist2 = [&](uint64 key) {
                const glm::dvec2 d = glm::dvec2((int)(uint32)(key >> 32), (int)(uint32)key) - centroid;
                return glm::dot(d, d);
            };
            oc::sort(uniqueKeys.begin(), uniqueKeys.end(), [&](uint64 a, uint64 b) { return dist2(a) < dist2(b); });
            uniqueKeys.resize(MAX_FORCE_BAKE_CHUNKS);
        }
        m_bakeChunkScratch.reserve(uniqueKeys.size());
        for (const uint64 key : uniqueKeys)
            m_bakeChunkScratch.push_back(glm::ivec4((int)(uint32)(key >> 32), (int)(uint32)key, 0, 0));
    }
    m_settings.statBakeChunks = (int)m_bakeChunkScratch.size();
    if (capped && !m_bakeCapWarned)
    {
        m_bakeCapWarned = true; // once; dropped chunks read as zero field
        printf("ForceSystem: baked-field chunk cap hit (%u) - outermost emitter regions unbaked\n",
            MAX_FORCE_BAKE_CHUNKS);
    }
    renderer.setForceBakeChunks(m_bakeChunkScratch, m_settings.bakeSampleHeight);
}

void ForceSystem::publishBake(Renderer& renderer)
{
    // Copy the readback into stable CPU storage: the mapped buffer is only safe until present re-submits the slot.
    const ForceBakeReadback bake = renderer.getForceBakeReadback();
    // Team-sized stride: one vec4 per sample with <= 4 live teams.
    const size_t vec4PerChunk = (size_t)FORCE_BAKE_SAMPLES_PER_CHUNK * ((m_params.numTeams + 3u) / 4u);
    const size_t numChunks = glm::min(bake.chunks.size(), bake.data.size() / vec4PerChunk);
    // Sized once to the cap (a team-count change re-sizes). A per-frame resize would rebuild up to 2-4 MB.
    if (m_bakeData.size() != vec4PerChunk * MAX_FORCE_BAKE_CHUNKS)
        m_bakeData.resize(vec4PerChunk * MAX_FORCE_BAKE_CHUNKS);
    // Copy fans out per chunk: distinct destination ranges.
    runPass((uint32)numChunks, 16u, 64u, JobProfile{ "Force bake copy", EProfileCategory::Force },
        [&](uint32 begin, uint32 end)
    {
        memcpy(m_bakeData.data() + (size_t)begin * vec4PerChunk, bake.data.data() + (size_t)begin * vec4PerChunk,
            (size_t)(end - begin) * vec4PerChunk * sizeof(glm::vec4));
    });
    // Lookup: a dense grid over the chunks' bounds when it fits, else the sorted key list.
    glm::ivec2 lo(INT32_MAX), hi(INT32_MIN);
    for (size_t b = 0; b < numChunks; ++b)
    {
        lo = glm::min(lo, glm::ivec2(bake.chunks[b]));
        hi = glm::max(hi, glm::ivec2(bake.chunks[b]));
    }
    const glm::ivec2 size = numChunks > 0 ? hi - lo + 1 : glm::ivec2(0);
    if (numChunks > 0 && (uint64)size.x * (uint64)size.y <= MAX_BAKE_GRID_CELLS)
    {
        m_bakeGridLo = lo;
        m_bakeGridSize = size;
        m_bakeGrid.assign((size_t)size.x * size.y, UINT16_MAX);
        for (size_t b = 0; b < numChunks; ++b)
            m_bakeGrid[(size_t)(bake.chunks[b].y - lo.y) * size.x + (bake.chunks[b].x - lo.x)] = (uint16)b;
    }
    else
    {
        m_bakeGridSize = glm::ivec2(0);
        m_bakeSorted.clear();
        for (size_t b = 0; b < numChunks; ++b)
            m_bakeSorted.emplace_back(bakeChunkKey(bake.chunks[b].x, bake.chunks[b].y), (uint32)b);
        oc::sort(m_bakeSorted.begin(), m_bakeSorted.end());
    }
    m_bakePublished = m_settings.bakeEnabled; // disabled: samplers report invalid
}

uint32 ForceSystem::findBakeChunk(int bx, int bz) const
{
    if (m_bakeGridSize.x > 0)
    {
        const int lx = bx - m_bakeGridLo.x, lz = bz - m_bakeGridLo.y;
        if (lx < 0 || lz < 0 || lx >= m_bakeGridSize.x || lz >= m_bakeGridSize.y)
            return UINT32_MAX;
        const uint16 idx = m_bakeGrid[(size_t)lz * m_bakeGridSize.x + lx];
        return idx == UINT16_MAX ? UINT32_MAX : idx;
    }
    const uint64 key = bakeChunkKey(bx, bz);
    const auto it = oc::lower_bound(m_bakeSorted.begin(), m_bakeSorted.end(), key,
        [](const oc::pair<uint64, uint32>& e, uint64 k) { return e.first < k; });
    return it != m_bakeSorted.end() && it->first == key ? it->second : UINT32_MAX;
}

void ForceSystem::BakeKeySet::begin()
{
    if (keys.empty())
    {
        keys.resize(SIZE);
        stamps.assign(SIZE, 0u);
    }
    if (++stamp == 0u) // wrapped: every slot would read as this frame's
    {
        stamps.assign(SIZE, 0u);
        stamp = 1u;
    }
    unique.clear();
    dirty = false;
}

void ForceSystem::BakeKeySet::insert(uint64 key)
{
    uint32 i = (uint32)((key * 0x9E3779B97F4A7C15ull) >> 52) & (SIZE - 1); // top bits of a Fibonacci hash
    for (uint32 probe = 0; probe < 32; ++probe, i = (i + 1) & (SIZE - 1))
    {
        if (stamps[i] != stamp)
        {
            stamps[i] = stamp;
            keys[i] = key;
            unique.push_back(key);
            return;
        }
        if (keys[i] == key)
            return;
    }
    unique.push_back(key); // crowded run: append unchecked, the merge dedups
    dirty = true;
}

ForceSystem::FieldSample ForceSystem::sampleBakedField(const glm::vec3& pos, uint32 team) const
{
    FieldSample s;
    if (!m_bakePublished)
        return s;
    s.valid = true;
    constexpr int N = (int)FORCE_BAKE_CHUNK_SAMPLES;
    constexpr float c_invSpacing = 1.0f / FORCE_BAKE_SAMPLE_SPACING;
    const uint32 numTeams = m_params.numTeams;
    const size_t vec4PerSample = (numTeams + 3u) / 4u;
    const float gxf = pos.x * c_invSpacing;
    const float gzf = pos.z * c_invSpacing;
    const int gx0 = (int)std::floor(gxf), gz0 = (int)std::floor(gzf);
    const float fx = gxf - (float)gx0, fz = gzf - (float)gz0;
    // The 2x2 corners: one fetch serves the value, the owning team and the gradient. A corner in a missing chunk is zero field.
    float corner[4][MAX_FORCE_TEAMS] = {};
    bool any = false;
    for (int c = 0; c < 4; ++c)
    {
        const int gx = gx0 + (c & 1), gz = gz0 + (c >> 1);
        const int bx = gx >= 0 ? gx / N : (gx - (N - 1)) / N; // floor division
        const int bz = gz >= 0 ? gz / N : (gz - (N - 1)) / N;
        const uint32 chunk = findBakeChunk(bx, bz);
        if (chunk == UINT32_MAX)
            continue;
        any = true;
        const int lx = gx - bx * N, lz = gz - bz * N;
        const glm::vec4* v = &m_bakeData[((size_t)chunk * (N * N) + (size_t)(lz * N + lx)) * vec4PerSample];
        for (uint32 t = 0; t < numTeams; ++t)
            corner[c][t] = v[t >> 2][t & 3];
    }
    if (!any)
        return s; // zero field here: valid, no force, not inside anything
    const float w[4] = { (1.0f - fx) * (1.0f - fz), fx * (1.0f - fz), (1.0f - fx) * fz, fx * fz };
    float phi[MAX_FORCE_TEAMS];
    for (uint32 t = 0; t < numTeams; ++t)
        phi[t] = corner[0][t] * w[0] + corner[1][t] * w[1] + corner[2][t] * w[2] + corner[3][t] * w[3];
    uint32 best = 0;
    for (uint32 t = 1; t < numTeams; ++t)
        if (phi[t] > phi[best])
            best = t;
    float second = 0.0f;
    for (uint32 t = 0; t < numTeams; ++t)
        if (t != best)
            second = glm::max(second, phi[t]);
    s.owningTeam = best;
    s.field = phi[best];
    s.inside = phi[best] > glm::max(m_params.isoThreshold, second);
    // Opposing field per corner: bilinear value and the analytic gradient of the bilinear patch.
    float o[4];
    for (int c = 0; c < 4; ++c)
    {
        o[c] = 0.0f;
        for (uint32 t = 0; t < numTeams; ++t)
            if (t != team)
                o[c] = glm::max(o[c], corner[c][t]);
    }
    s.opposing = o[0] * w[0] + o[1] * w[1] + o[2] * w[2] + o[3] * w[3];
    s.opposingGradient = glm::vec3(
        ((o[1] - o[0]) * (1.0f - fz) + (o[3] - o[2]) * fz) * c_invSpacing,
        0.0f,
        ((o[2] - o[0]) * (1.0f - fx) + (o[3] - o[1]) * fx) * c_invSpacing);
    return s;
}

void ForceSystem::updateMerging(float deltaSec)
{
    const uint32 numEmitters = (uint32)m_emitters.size();
    const uint32 numGroups = (uint32)m_groups.size();

    // 1. Bubble bounds for every live emitter, plus the candidate staging. Runs even with merging off (transition targets).
    const uint32 numBoundsSlots = passSlots(numEmitters, 64u, 256u);
    prepareSlots(m_candidateStaging, numBoundsSlots);
    prepareSlots(m_lightStaging, numBoundsSlots);
    m_maxJoinRadiusBits.store(0u, oc::memory_order_relaxed);
    runPass(numEmitters, 64u, 256u, JobProfile{ "Force merge bounds", EProfileCategory::Force },
        [&](uint32 begin, uint32 end)
    {
        oc::vector<uint32>& candidates = m_candidateStaging[begin / 64u];
        oc::vector<uint32>& lightCandidates = m_lightStaging[begin / 64u];
        for (uint32 i = begin; i < end; ++i)
            if (m_emitters[i].generation != 0)
                refreshBubbleBounds(m_emitters[i], candidates, lightCandidates);
    });
    // 1b. Large bubble light clusters, independent of bubble merging.
    clusterBubbleLights(numBoundsSlots);

    if (!m_merge.enabled)
    {
        for (uint32 g = 0; g < numGroups; ++g)
            if (m_groups[g].generation != 0)
                dissolveGroup(g);
        m_settings.statGroups = m_settings.statMerged = 0;
        return;
    }
    const float joinK = glm::max(m_merge.joinDistance, 0.0f);
    const float leaveK = glm::max(m_merge.leaveDistance, joinK); // leave never tighter than join
    const uint32 maxMembers = (uint32)glm::max(m_merge.maxMembers, 2);
    const float maxRadius = glm::max(m_merge.maxRadius, 0.0f);
    // fits: the group stays under its size cap and max cover radius (tested at the current centre).
    const auto fits = [&](const MergeGroup& group, const EmitterInstance& m) {
        return group.members.size() < maxMembers
            && memberCover(m, group.targetCenter) * m_merge.coverScale + m_merge.coverMargin <= maxRadius;
    };

    // 2. Leave pass (one job per group): prune stale slots, then drop members that no longer qualify. Hysteresis: a
    // member leaves only with no neighbour within leaveK x (ri + rj).
    runPass(numGroups, 1u, 8u, JobProfile{ "Force merge leave", EProfileCategory::Force },
        [&](uint32 begin, uint32 end)
    {
    oc::small_vector<uint8, 256> hasNeighbour; // stack-local: a parallelFor body must not hold thread_locals
    for (uint32 g = begin; g < end; ++g)
    {
        MergeGroup& group = m_groups[g];
        if (group.generation == 0)
            continue;
        for (size_t k = 0; k < group.members.size();)
        {
            const uint32 idx = group.members[k];
            const EmitterInstance& m = m_emitters[idx];
            const bool stale = m.generation == 0 || m.group != g + 1;
            const bool unfit = !stale && (!m.mergeable || m.bubbleRadius <= 0.0f || m.team != group.team
                || memberCover(m, group.center) * m_merge.coverScale + m_merge.coverMargin > maxRadius * 1.1f);
            if (stale || unfit)
            {
                if (!stale)
                    beginLeave(m_emitters[idx], group.center, group.coverRadius);
                group.members[k] = group.members.back();
                group.members.pop_back();
            }
            else
                ++k;
        }
        const size_t n = group.members.size();
        hasNeighbour.clear();
        hasNeighbour.resize(n); // value-initialized: no neighbour yet
        for (size_t a = 0; a < n; ++a)
        {
            const EmitterInstance& ma = m_emitters[group.members[a]];
            for (size_t b = a + 1; b < n; ++b)
            {
                if (hasNeighbour[a] && hasNeighbour[b])
                    continue;
                const EmitterInstance& mb = m_emitters[group.members[b]];
                const float limit = leaveK * (ma.bubbleRadius + mb.bubbleRadius);
                if (forceDist2(ma.bubbleCenter, mb.bubbleCenter) < limit * limit)
                    hasNeighbour[a] = hasNeighbour[b] = 1;
            }
        }
        for (size_t k = n; k-- > 0;)
            if (!hasNeighbour[k])
            {
                beginLeave(m_emitters[group.members[k]], group.center, group.coverRadius);
                group.members[k] = group.members.back();
                group.members.pop_back();
            }
    }
    });

    // 3. Candidate cells (sorted serially by cell key), then the neighbour search per chunk: each candidate probes the 27
    // cells around it and stages the pairs that pass the exact join test.
    {
        ProfileScope cellsScope("Force merge cells", EProfileCategory::Force);
        m_cells.clear();
        const float cell = glm::max(2.0f * oc::bitCast<float>(m_maxJoinRadiusBits.load(oc::memory_order_relaxed)), 0.5f);
        const float invCell = 1.0f / cell;
        for (uint32 s = 0; s < numBoundsSlots; ++s)
            for (const uint32 idx : m_candidateStaging[s])
                m_cells.emplace_back(forceCellKey(m_emitters[idx].bubbleCenter, invCell), idx);
        oc::sort(m_cells.begin(), m_cells.end(), [](const oc::pair<uint64, uint32>& a, const oc::pair<uint64, uint32>& b) {
            return a.first < b.first;
        });
    }
    const uint32 numCandidates = (uint32)m_cells.size();
    const uint32 numPairSlots = passSlots(numCandidates, 32u, 128u);
    prepareSlots(m_pairStaging, numPairSlots);
    runPass(numCandidates, 32u, 128u, JobProfile{ "Force merge neighbours", EProfileCategory::Force },
        [&](uint32 begin, uint32 end)
    {
        oc::vector<uint64>& pairs = m_pairStaging[begin / 32u]; // the chunk's own slot
        const oc::pair<uint64, uint32>* cells = m_cells.data();
        for (uint32 c = begin; c < end; ++c)
        {
            const uint32 i = cells[c].second;
            const EmitterInstance& ea = m_emitters[i];
            const uint64 key = cells[c].first;
            for (int dx = -1; dx <= 1; ++dx)
            for (int dy = -1; dy <= 1; ++dy)
            for (int dz = -1; dz <= 1; ++dz)
            {
                // sign-extended 64-bit offsets (modular add; the +2^20 field bias keeps a -1 from borrowing)
                const uint64 nkey = key + (uint64)((int64)dx << 42) + (uint64)((int64)dy << 21) + (uint64)(int64)dz;
                uint32 lo = 0, hi = numCandidates;
                while (lo < hi)
                {
                    const uint32 mid = (lo + hi) >> 1;
                    if (cells[mid].first < nkey) lo = mid + 1; else hi = mid;
                }
                for (uint32 k = lo; k < numCandidates && cells[k].first == nkey; ++k)
                {
                    const uint32 j = cells[k].second;
                    if (j <= i)
                        continue;
                    const EmitterInstance& eb = m_emitters[j];
                    if (eb.team != ea.team)
                        continue;
                    const float limit = joinK * (ea.bubbleRadius + eb.bubbleRadius);
                    if (forceDist2(ea.bubbleCenter, eb.bubbleCenter) < limit * limit)
                        pairs.push_back(((uint64)i << 32) | j);
                }
            }
        }
    });

    // 4. Union pass (serial): a pair founds a group, a lone emitter joins its neighbour's group, two groups merge
    // (smaller into larger) when the result fits.
    const auto processPair = [&](uint32 ia, uint32 ib)
    {
            EmitterInstance& ea = m_emitters[ia];
            EmitterInstance& eb = m_emitters[ib];
            if (ea.team != eb.team || (ea.group != 0 && ea.group == eb.group))
                return;
            const float limit = joinK * (ea.bubbleRadius + eb.bubbleRadius);
            if (forceDist2(ea.bubbleCenter, eb.bubbleCenter) >= limit * limit)
                return;
            if (ea.group == 0 && eb.group == 0)
            {
                const uint32 g = createGroup(ea.team);
                MergeGroup& group = m_groups[g];
                group.targetCenter = (ea.bubbleCenter + eb.bubbleCenter) * 0.5f;
                if (!fits(group, ea) || !fits(group, eb))
                {
                    dissolveGroup(g);
                    return;
                }
                // The group sphere grows out of the larger founder's bubble. Both founders keep their field as Joining spheres.
                const EmitterInstance& seed = ea.bubbleRadius >= eb.bubbleRadius ? ea : eb;
                group.center = seed.bubbleCenter;
                group.coverRadius = seed.bubbleRadius;
                group.output = seed.output;
                group.members.push_back(ia);
                group.members.push_back(ib);
                beginJoin(ea, g, ea.bubbleCenter, ea.bubbleRadius);
                beginJoin(eb, g, eb.bubbleCenter, eb.bubbleRadius);
            }
            else if (ea.group == 0 || eb.group == 0)
            {
                EmitterInstance& lone = ea.group == 0 ? ea : eb;
                const uint32 loneIdx = ea.group == 0 ? ia : ib;
                const uint32 g = (ea.group == 0 ? eb.group : ea.group) - 1;
                MergeGroup& group = m_groups[g];
                if (fits(group, lone))
                {
                    group.members.push_back(loneIdx);
                    beginJoin(lone, g, lone.bubbleCenter, lone.bubbleRadius);
                }
            }
            else
            {
                uint32 big = ea.group - 1, small = eb.group - 1;
                if (m_groups[big].members.size() < m_groups[small].members.size())
                    oc::swap(big, small);
                MergeGroup& dst = m_groups[big];
                const MergeGroup& src = m_groups[small];
                if (dst.members.size() + src.members.size() > maxMembers
                    || glm::distance(src.targetCenter, dst.targetCenter) + src.targetRadius + m_merge.coverMargin > maxRadius)
                    return;
                // The small group's members join the big one as Joining spheres from the small group's sphere.
                for (const uint32 idx : src.members)
                {
                    dst.members.push_back(idx);
                    beginJoin(m_emitters[idx], big, src.center, src.coverRadius);
                }
                m_groups[small].members.clear();
                dissolveGroup(small);
            }
    };
    {
        ProfileScope unionScope("Force merge union", EProfileCategory::Force);
        for (uint32 s = 0; s < numPairSlots; ++s)
            for (const uint64 pair : m_pairStaging[s])
                processPair((uint32)(pair >> 32), (uint32)pair);
    }

    // 5. Covers (one job per group) flag undersized groups; the serial sweep below dissolves them.
    const uint32 numGroupsNow = (uint32)m_groups.size();
    runPass(numGroupsNow, 1u, 8u, JobProfile{ "Force merge cover", EProfileCategory::Force },
        [&](uint32 begin, uint32 end)
    {
        for (uint32 g = begin; g < end; ++g)
        {
            MergeGroup& group = m_groups[g];
            if (group.generation == 0)
                continue;
            group.dissolve = !recomputeCover(group);
            if (!group.dissolve)
                smoothGroup(group, deltaSec);
        }
    });
    ProfileScope dissolveScope("Force merge dissolve", EProfileCategory::Force);
    m_settings.statGroups = m_settings.statMerged = 0;
    for (uint32 g = 0; g < numGroupsNow; ++g)
    {
        MergeGroup& group = m_groups[g];
        if (group.generation == 0)
            continue;
        if (group.dissolve)
        {
            dissolveGroup(g);
            continue;
        }
        ++m_settings.statGroups;
        m_settings.statMerged += (int)group.members.size();
    }
}

// The group sphere, drawn as an emitter's rings, plus a spoke from its centre to each member's bubble centre.
void ForceSystem::debugDrawGroup(Renderer& renderer, const MergeGroup& group) const
{
    EmitterInstance sphere;
    sphere.team = group.team;
    sphere.output = group.output;
    sphere.reach = group.reach;
    sphere.focus = 0.5f;
    sphere.distribution = 0.5f;
    sphere.width = 1.0f;
    sphere.dir = glm::vec3(0.0f, 1.0f, 0.0f);
    sphere.pos = group.center - sphere.dir * (group.reach * 0.5f);
    refreshDistributionScale(sphere);
    debugDrawEmitter(renderer, sphere);
    const uint32 color = packDebugColor(m_params.teamColors[glm::min(group.team, MAX_FORCE_TEAMS - 1)] * 0.6f + 0.4f);
    for (const uint32 idx : group.members)
        renderer.addDebugLine(group.center, m_emitters[idx].bubbleCenter, color);
}
