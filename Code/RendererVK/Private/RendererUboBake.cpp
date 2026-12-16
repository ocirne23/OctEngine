module RendererVK;

import Core;
import Settings.Tweaks;
import Core.Log;

import File;

import :Layout;
import :UboBlock;
import :PushBlock;
import :Device;
import :Shader;

OC_FWD_ATTACH_BEGIN

// Renderer: the TWEAK LOCKS (rules and events: Docs FrameUbo.md). Event-driven: a lock click or a bakeable row's change
// marks the UBO and the push blocks dirty; nothing is polled.

void RendererState::registerUboLocks()
{
    const auto onLockClick = [this]()
    {
        m_uboResolveDirty = true;
        m_uboLocksDirty = true;
        for (PushBlockOwner& owner : m_pushBlocks)
            owner.block->markDirty(/*resolve*/ true);
    };
    for (uint32 s = 0; s < RendererVKLayout::NUM_UBO_LOCK_SECTIONS; ++s)
        m_uboLocks[s] = Tweak::lock(RendererVKLayout::c_uboLockSections[s].name, RendererVKLayout::c_uboLockSections[s].categories,
            /*lockedByDefault*/ true, onLockClick);
    TweakRegistry::get().addChangeListener(this, [this](const TweakVar& var)
    {
        if (!TweakRegistry::get().isVarBakeable(var))
            return;
        m_uboLocksDirty = true;
        for (PushBlockOwner& owner : m_pushBlocks)
            owner.block->markDirty(/*resolve*/ false);
    });

    registerUboValues(m_ubo);
    registerPushFields();
    assert(m_ubo.size() <= RendererVKLayout::UBO_RANGE && "the frame UBO outgrew UBO_RANGE");

    // Only rows that a baked value reads get the lock button.
    TweakRegistry& tweaks = TweakRegistry::get();
    for (const UboBlock::Entry& e : m_ubo.entries())
        for (const TweakRegistry::Source& s : e.sources)
            tweaks.markLockable(s.address, s.size);
    for (const PushBlockOwner& owner : m_pushBlocks)
        for (const PushBlock::Entry& e : owner.block->entries())
            for (const TweakRegistry::Source& s : e.sources)
                tweaks.markLockable(s.address, s.size);
    const size_t count = m_ubo.entries().size();
    m_uboLocked.assign(count, 0);
    m_uboBaked.assign(count, 0);
    m_uboBakedValues.assign(m_ubo.size(), 0);

    // Startup bake: the declaration of the first pipeline compile. Live entries are skipped: their sources may not exist yet.
    m_ubo.evaluate(/*includeLive*/ false);
    resolveUboLocks();
    bakeUboValues();
    m_uboResolveDirty = false;
    m_uboLocksDirty = false;
    for (PushBlockOwner& owner : m_pushBlocks)
        (void)owner.block->update();
}

// Each push block's lockable values; onRebake names the reload that follows.
void RendererState::registerPushFields()
{
    m_eyeAdaptationPipeline.registerPushFields();
    m_pushBlocks.push_back(PushBlockOwner{ &m_eyeAdaptationPipeline.pushBlock(), [this]
    {
        m_eyeAdaptationPipeline.reloadShaders();
        setHaveToRecordCommandBuffers();
    } });
    m_rainOcclusionPipeline.registerPushFields();
    m_pushBlocks.push_back(PushBlockOwner{ &m_rainOcclusionPipeline.pushBlock(), [this] { m_rainOcclusionPipeline.reloadShaders(); } });
    m_snowSitePipeline.registerPushFields();
    m_pushBlocks.push_back(PushBlockOwner{ &m_snowSitePipeline.pushBlock(), [this] { m_snowSitePipeline.reloadShaders(); } });
    m_giProbePipeline.registerDebugPushFields();
    m_pushBlocks.push_back(PushBlockOwner{ &m_giProbePipeline.debugPushBlock(), [this]
    {
        m_giProbePipeline.reloadDebugShaders(m_perFrameData[0].sceneColor.getOpaqueRenderPass());
        setHaveToRecordCommandBuffers();
    } });
    // The far-tree volume updates its own blocks (TreeVolumePipeline::prepare): its bake and its march read different settings.
    m_treeVolume.registerPushFields(m_farTreeParams);
    for (PushBlock* block : m_treeVolume.pushBlocks())
        m_pushBlocks.push_back(PushBlockOwner{ block, {} });
}

void RendererState::setUboDeclaration()
{
    RendererVKLayout::g_uboDeclaration = RendererVKLayout::buildUboDeclaration(m_ubo, m_uboBakedValues.data(), m_uboBaked);
    RendererVKLayout::buildUboEntryStates(m_ubo, m_uboBakedValues.data(), m_uboBaked);
    // The readable copy follows with the next real compile (Shader.cpp), not here.
    RendererVKLayout::g_uboDeclarationCopyStale = true;
}

// Each entry's lock from its sources: locked while every source row is locked (or no lock covers it).
void RendererState::resolveUboLocks()
{
    ProfileScope scope("UBO lock resolve", EProfileCategory::Renderer);
    const TweakRegistry& tweaks = TweakRegistry::get();
    const oc::vector<UboBlock::Entry>& entries = m_ubo.entries();
    for (size_t i = 0; i < entries.size(); ++i)
    {
        ETweakSource source = ETweakSource::Locked;
        for (const TweakRegistry::Source& s : entries[i].sources)
        {
            const ETweakSource state = tweaks.sourceState(s.address, s.size);
            if (state == ETweakSource::Unknown)
                Log::warning(oc::format("Renderer: a source of UBO value {} is no registered tweak - it is ignored", entries[i].name));
            source = oc::max(source, state == ETweakSource::Unknown ? ETweakSource::Locked : state);
        }
        m_uboLocked[i] = !entries[i].live && source == ETweakSource::Locked ? 1 : 0;
    }
}

// Consts from the evaluated values of the locked, finite entries (a const cannot spell a NaN). Returns whether any changed.
bool RendererState::bakeUboValues()
{
    const oc::vector<UboBlock::Entry>& entries = m_ubo.entries();
    bool changed = false;
    for (size_t i = 0; i < entries.size(); ++i)
    {
        const UboBlock::Entry& e = entries[i];
        const uint8* value = m_ubo.data() + e.offset;
        const bool bake = m_uboLocked[i] && RendererVKLayout::isUboValueFinite(e.type, value);
        if (!bake)
        {
            changed |= m_uboBaked[i] != 0;
            m_uboBaked[i] = 0;
            continue;
        }
        if (m_uboBaked[i] && std::memcmp(value, m_uboBakedValues.data() + e.offset, e.size) == 0)
            continue;
        std::memcpy(m_uboBakedValues.data() + e.offset, value, e.size);
        m_uboBaked[i] = 1;
        changed = true;
    }
    if (changed)
        setUboDeclaration();
    return changed;
}

void RendererState::applyUboLocks()
{
    if (!m_initialized)
        return;
    bool pushDirty = false;
    for (const PushBlockOwner& owner : m_pushBlocks)
        pushDirty |= owner.onRebake && owner.block->isDirty();
    if (!m_uboLocksDirty && !pushDirty)
        return;
    ProfileScope scope("UBO locks", EProfileCategory::Renderer);
    // The push lists first: a full reload below compiles every shader with their new defines.
    oc::small_vector<PushBlockOwner*, 4> rebaked;
    for (PushBlockOwner& owner : m_pushBlocks)
        if (owner.onRebake && owner.block->isDirty() && owner.block->update())
            rebaked.push_back(&owner);
    bool uboChanged = false;
    if (m_uboLocksDirty)
    {
        m_uboLocksDirty = false;
        if (m_uboResolveDirty)
        {
            m_uboResolveDirty = false;
            resolveUboLocks();
        }
        // The values as of now (the change landed before this frame's build).
        m_ubo.evaluate();
        uboChanged = bakeUboValues();
    }
    if (!uboChanged && rebaked.empty())
        return;
    // Rebuilding shaders reads the disk on main: an explicit stall, like F5.
    const FileSystem::AllowMainThreadIO allowIo;
    if (uboChanged)
    {
        // Pipelines whose shaders name none of the changed values keep their vk::Pipeline.
        Shader::s_uboOnlyReload = true;
        Shader::s_pipelinesKept = 0;
        Shader::s_pipelinesRebuilt = 0;
        self().reloadShaders();
        Shader::s_uboOnlyReload = false;
        printf("UBO locks: rebuilt %u pipelines, kept %u\n", Shader::s_pipelinesRebuilt, Shader::s_pipelinesKept);
        return;
    }
    (void)Globals::device.graphicsQueueWaitIdle();
    for (PushBlockOwner* owner : rebaked)
        owner->onRebake();
}

OC_FWD_ATTACH_END
