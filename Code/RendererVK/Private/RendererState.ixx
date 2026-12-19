export module RendererVK:RendererState;

import Core;
import Core.glm;
import Core.Rect;
import Core.Sphere;
import Core.Transform;
import Core.Camera;
import Core.VrSession;
import Threading;

import :Layout;
import :UboBlock;
import :PushBlock;
import :Instance;
import :Device;
import :GpuProfiler;
import :OpenXRSession;
import :Allocator;
import :Surface;
import :SwapChain;
import :RenderPass;
import :Framebuffers;
import :CommandBuffer;
import :Buffer;
import :MeshDataManager;
import :DescriptorSet;
import :IndirectCullComputePipeline;
import :SkinningComputePipeline;
import :StaticMeshGraphicsPipeline;
import :LightGridComputePipeline;
import :ShadowMap;
import :ShadowCullComputePipeline;
import :ShadowMapGraphicsPipeline;
import :AccelerationStructure;
import :GIProbePipeline;
import :RTAOPipeline;
import :RainOcclusionPipeline;
import :SnowSitePipeline;
import :SnowDeformPipeline;
import :SnowCapPipeline;
import :OceanSimulationPipeline;
import :TerrainWetnessPipeline;
import :VolumetricFogPipeline;
import :CloudPipeline;
import :SmokePipeline;
import :BakedWorldMap;
import :SceneColor;
import :DebugLinePipeline;
import :BeamCardPipeline;
import :EntityPreviewPipeline;
import :EntityPreviewTypes;
import :ParticlePipeline;
import :TreeVolumePipeline;
import :TreeRecordPool;
import :GrassPipeline;
import :ClutterPipeline;
import :TreeVoxelFarPipeline;
import :DecalPipeline;
import :ForceFieldPipeline;
import :TaaPipeline;
import :DlssPipeline;
import :Streamline;
import :MotionBlurPipeline;
import :BloomPipeline;
import :CompositePipeline;
import :EyeAdaptationPipeline;
import :GraphicsPipeline;
import :Light;
import :GpuCrashTracker;
import :RenderParams;
import Settings.fwd; // NOT Settings: a settings default change must not rebuild every importer of :Renderer
import :RenderNode;
import :RenderMesh;
import :RenderMaterial;
import :RenderTexture;
import :RenderTreeSet;
import :RenderParticleEmitter;
import :RenderForceEmitter;
import :RenderForceQuery;
import :SlotTable;
import :MeshLodRegistry;
import :SkinnedMeshRegistry;
import :SharedTable;
import :InstanceStream;
import :FrameSubmission;
import :VrEyeTargets;
import :TerrainResources;
import :SnowPack;
import :ForceFieldState;
import :BindlessTextures;
import :ParticleState;
import :RayTracingScene;
import :RendererTypes;

import Core.fwd;

export class Renderer;
export class RenderBatch; // Renderer.ixx
#ifndef _MSC_VER // clang: the friend line below would otherwise introduce a module-attached ObjectContainerState
export class ObjectContainerState;
#endif
export class MeshStreamer;     // declared before their friend lines
export class RenderMaterial;
export class RenderTexture;
export class RenderTreeSet;
export class RenderParticleEmitter;
export class RenderForceEmitter;
export class RenderForceQuery;
export enum class EValidation; // Renderer.ixx (opaque: a scoped enum's underlying type is int)
export enum class EVr;         // Renderer.ixx

// The Renderer's state and private helpers. A helper reaches the API through self().
export class RendererState : public RendererTypes
{
protected:
    struct PerFrameData;

    RendererState(); // binds the settings references (RendererSettings.cpp)
    ~RendererState();
    RendererState(const RendererState&) = delete;
    RendererState(const RendererState&&) = delete;
    RendererState& operator=(const RendererState&) = delete;
    RendererState& operator=(const RendererState&&) = delete;

    Renderer& self(); // this, as the Renderer (the only class derived from this one)

    uint32 getCurrentFrameIndex() const { return m_swapChain.getCurrentFrameIndex(); }

	void beginFrame(); // Through kickBeginFrameJob() and joinBeginFrameJob().

    void recordCommandBuffers();       // the frame's work batch (everything but the swapchain pass); before the acquire
    void recordPresentCommandBuffer(); // the swapchain pass (composite + ImGui): the batch that waits for the image
    void recordSceneSecondaries(uint32 frameIdx);
    void recordPrimaryPreScene(uint32 frameIdx, vk::CommandBuffer primary);
    void recordPrimaryVR(uint32 frameIdx, CommandBuffer& primary);
    void recordPrimaryDesktop(uint32 frameIdx, vk::CommandBuffer primary);
    void executeScoped(vk::CommandBuffer primary, const char* scope, vk::CommandBuffer secondary);

    vk::CommandBuffer beginComputeSecondary(CommandBuffer& cb); // Each caller ends its own cb.
    // opaque = a depth-writing stage: inherits SceneColor's opaque family (+ the motion target).
    vk::CommandBuffer beginScenePassSecondary(uint32 frameIdx, CommandBuffer& cb, bool opaque = false);

    void recordSkinning(uint32 frameIdx);
    void recordOceanSim(uint32 frameIdx);
    void recordTerrainWetness(uint32 frameIdx);
    void recordGrassCull(uint32 frameIdx);
    void recordClutterCull(uint32 frameIdx);
    void recordGrassNearShadow(uint32 frameIdx);
    void recordIndirectCull(uint32 frameIdx);
    void recordLightGrid(uint32 frameIdx);
    void recordShadowCull(uint32 frameIdx);
    void recordShadowDraw(uint32 frameIdx);
    void recordRainAndParticleSim(vk::CommandBuffer primary, uint32 frameIdx); // after the GI step, both primaries
    void recordSnowSite(vk::CommandBuffer primary, uint32 frameIdx);           // likewise, before it: the snow site map on its tick
    void recordSnowDeform(vk::CommandBuffer primary, uint32 frameIdx);         // before the culls: the snow's tracks (this frame's stamps)
    void recordSnowCaps(vk::CommandBuffer primary, uint32 frameIdx);           // after the site trace (desktop): the caps' prepare, or no draws
    bool snowCapsLive() const;                                                  // the caps draw this frame (desktop, the site map held, snow lies)
    void recordStaticMesh(uint32 frameIdx);
    void recordStaticMeshInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex);
    void recordStaticMeshLate(uint32 frameIdx);
    void recordStaticMeshLateInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex);
    // The voxel march pass sits between "Static meshes" and "Static meshes late". Always run: with no voxel tree in view it clears the hit target.
    void recordTreeVoxelMarch(uint32 frameIdx);
    void recordTreeVoxelMarchPass(vk::CommandBuffer primary, uint32 frameIdx, uint32 eyeIndex, CommandBuffer* inlineCb);
    void recordStaticMeshPhase(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex, int phase);
    void recordSceneOpaqueToSampled(vk::CommandBuffer cb, const SceneColor& sceneColor, uint32 eyeIndex);
    void recordAOInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex);
    void recordFogApplyInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex);
    void recordTaaInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex);
    void recordGiProbeDebug(uint32 frameIdx);
    void recordDebugLines(uint32 frameIdx);
    void recordParticleSim(uint32 frameIdx);
    void recordParticles(uint32 frameIdx);
    void recordParticlesInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex);
    void recordDecals(uint32 frameIdx);
    void recordDecalsInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex);
    void recordForceShells(uint32 frameIdx);
    void recordForceUnion(uint32 frameIdx);
    void recordForceFieldInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex, ForceFieldPipeline::EDrawPart part = ForceFieldPipeline::EDrawPart::Both);
    void recordForceFieldBothInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex) { recordForceFieldInto(cb, frameIdx, eyeIndex, ForceFieldPipeline::EDrawPart::Both); }
    void recordForceCompute(uint32 frameIdx);
    void recordForceMarch(uint32 frameIdx);
    void recordAO(uint32 frameIdx);
    void recordVolumetricFog(uint32 frameIdx);
    void recordFogApply(uint32 frameIdx);
    void recordBeamCards(uint32 frameIdx);
    void recordBeamCardsInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex);
    void recordClouds(uint32 frameIdx);
    void recordCloudsInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex);
    void recordCloudApply(uint32 frameIdx);
    void recordCloudApplyInto(CommandBuffer& cb, uint32 frameIdx, uint32 eyeIndex);
    bool cloudsEnabled() const;
    // DLSS (desktop only) REPLACES TAA: it writes TAA's resolved image, so the post chain reads the same image.
    bool dlssActive() const { return m_dlssMode != Streamline::DlssMode::Off && m_sceneViewCount == 1 && Streamline::dlssAvailable(); }
    bool taaActive() const;
    bool resolveActive() const { return taaActive() || dlssActive(); } // false: the post chain reads the scene colour directly
    // TAA's resolved images per eye: one per frame in flight (TAA's history), one under DLSS.
    uint32 taaFrameSlots() const { return dlssActive() ? 1u : RendererVKLayout::NUM_FRAMES_IN_FLIGHT; }
    // The scene renders below the output resolution (a DLSS mode other than DLAA).
    bool upscaling() const { return m_renderScale != glm::vec2(1.0f); }
    // Desktop only; not while upscaling (its velocity and gather assume one resolution).
    bool motionBlurEnabled() const;
    // Desktop only; off = no chain.
    bool bloomEnabled() const;
    // The bloom share in the composite mix: 0 while bloom is off.
    float bloomMixIntensity() const;
    // Syncs the baked cloud shader defines. Returns whether one changed, so only a flip reloads the shaders.
    bool syncCloudDefines();
    void recordTaa(uint32 frameIdx);
    void recordDlss(uint32 frameIdx);                                  // cached: the motion vector pass
    void recordDlssEvaluate(uint32 frameIdx, vk::CommandBuffer primary); // per frame, in the primary: mvec pass + the upscale
    void recordMotionBlur(uint32 frameIdx);
    void recordBloom(uint32 frameIdx);
    void recordEyeAdaptation(uint32 frameIdx);
    void recordComposite(uint32 frameIdx);

    void setFullViewport(vk::CommandBuffer vkCb) const;
    void setViewportRect(const Rect& rect) { if (Globals::openXR.isEnabled()) return; if (rect.getSize().x <= 0 || rect.getSize().y <= 0) return; if (rect != m_viewportRect) { m_viewportRect = rect; updateRenderRect(); setHaveToRecordCommandBuffers(); } }
    void initBindlessTextures();

    // ---- Render resolution (DLSS) ----
    // The scene renders into RENDER-SIZE targets (m_renderRect = m_viewportRect x m_renderScale); everything after the resolve
    // stays at the swapchain size and m_viewportRect.
    void updateRenderExtent();     // m_renderExtent + m_renderScale from the DLSS mode and the swapchain extent
    void updateRenderRect();       // m_renderRect from m_viewportRect; a change resets the DLSS history
    void recreateRenderTargets();  // GPU idle: every render-size image at m_renderExtent
    void initSceneColors(const vk::Extent2D& renderExt); // the slots' SceneColors: slot 0 owns the shared targets
    void applyRenderResolution();  // "Post/DLSS" Mode / Mip bias: GPU idle + the three above + the texture LOD bias
    float dlssMipBias() const;
    vk::Extent2D renderExtent() const { return vk::Extent2D{ m_renderExtent.x, m_renderExtent.y }; }

    // The focus without a set one (setSceneFocus): the camera's x / z at min(its height, the focus ground), or the camera itself without a focus ground.
    glm::vec3 defaultSceneFocus() const
    {
        return m_haveFocusGround ? glm::vec3(m_cameraPos.x, glm::min(m_cameraPos.y, m_focusGround), m_cameraPos.z) : m_cameraPos;
    }
    glm::mat4 computeCenterProjection(const Camera& camera) const; // pure, reversed-Z, unjittered (VR: both eyes)
    glm::mat4 computeCenterViewProj(const Camera& camera) const; // pure: projection (VR: both eyes) * view
    void applyVrHeadPose(const Camera& cameraIn, Camera& camera, glm::quat& vrBaseOrientation);
    void checkFrameCapacities();
    void snapshotLodStats(PerFrameData& frameData);
    void buildFrameUbo(const Camera& cameraIn, const Camera& camera, const glm::quat& vrBaseOrientation, PerFrameData& frameData);
    void advanceSunCycle();
    // The frame state the UBO values read (buildFrameUbo runs these first): side effects, carry-over, shared results.
    void buildUboViews(const Camera& cameraIn, const Camera& camera, const glm::quat& vrBaseOrientation);
    void buildUboWeather(const Camera& camera);
    void buildUboRayTracing();
    void noteGiFrameRan(uint32 frameIdx);
    void buildUboClouds(const Camera& camera);
    void buildUboSky();
    void buildUboSmoke(); // the smoke's sun optical-depth cascades (m_smokeShadow*), after the views
    void buildUboSunShadow(const Camera& camera);
    void buildUboForce();
    void buildUboTerrain();
    void buildUboGrass(const Camera& camera);

    struct ViewMatrices // one camera view: m_views (VIEW_CENTER, then the VR eyes)
    {
        glm::mat4 mvp{ 1.0f };
        glm::mat4 invMvp{ 1.0f };
        glm::mat4 prevMvp{ 1.0f };    // last frame's (the reprojection)
        glm::mat4 prevInvMvp{ 1.0f };
        glm::mat4 reprojClip{ 1.0f }; // prevMvp * inverse(mvp), fused in double
        glm::mat4 rayFromNdc{ 1.0f }; // the view ray from NDC (writeView): columns 0-2 the 3x3, column 3 xyz the view's forward
        glm::vec4 viewPos{ 0.0f };
    };
    oc::array<ViewMatrices, RendererVKLayout::NUM_UBO_VIEWS> m_views;
    glm::vec4 m_taaJitter{ 0.0f };          // xy = this frame's TAA jitter (NDC), zw = last frame's
    uint32 m_uboFrameIndex = 0;             // u_frameIndex: the frame counter at the build (the instance stamps read it)
    float m_frameTime = 0.0f;               // u_timeSeconds (sim)
    float m_prevFrameTime = 0.0f;           // last frame's (the grass and tree wind motion vectors)
    glm::vec3 m_cameraVelocity{ 0.0f };
    float m_giFullBake = 0.0f;              // a full volume bake this frame (GIProbePipeline::fullBakeDue)
    bool m_giSkyValid = false;              // the trace ran since the probe buffer's last clear: its sky SH is projected
    bool m_giWarmup = false;                // not yet: this frame projects the sky SH only (u_gi_skyOnly)
    glm::vec3 m_giUboPrevFocus{ 0.0f };     // the focus GI traced from last
    glm::vec3 m_giFrameFocus{ 0.0f };       // this frame's focus: m_giTracedFocus once present() ran the trace with it
    glm::vec4 m_cascadeSunSizeTexels{ 0.0f };
    glm::vec4 m_cascadePlanes[RendererVKLayout::NUM_SHADOW_CASCADES * 6] = {}; // normalized, cascade c at [c * 6]
    glm::dvec2 m_cloudWindStep{ 0.0 };      // this frame's cloud field displacement
    // Cloud shadow lookup per cascade's front snapshot (buildUboClouds, cloud_shadow.inc.glsl): planes over a camera-relative point,
    // and the window: x = layer, y = half size around the camera (uv), z = 1 / fade band.
    oc::array<glm::vec4, CloudPipeline::SHADOW_CASCADES> m_cloudShadowU{};
    oc::array<glm::vec4, CloudPipeline::SHADOW_CASCADES> m_cloudShadowV{};
    oc::array<glm::vec4, CloudPipeline::SHADOW_CASCADES> m_cloudShadowA{};
    oc::array<glm::vec4, CloudPipeline::SHADOW_CASCADES> m_cloudShadowWindow{};
    bool m_cloudShadowRendered = false;
    // The sky's multiple-scattering light (buildUboSky), [0] = at the low altitude, [1] = at the high one:
    glm::vec3 m_skyMultiScatter[2]{};         // the radiance the shaders add per unit scattering (both lights, the gains)
    glm::vec3 m_skyMsSun[2]{};                // per unit light: the sun at m_skyMsSunCos ...
    glm::vec3 m_skyMsUp[2]{};                 // ... and the light from straight up (the Sky Radiance)
    float m_skyMsSunCos = 2.0f;               // the sun's height the sun part holds (2 = none yet)
    oc::array<float, 11> m_skyMsAtmosphere{}; // the atmosphere both parts hold (SkyAtmosphere::key)
    struct GrassNearCascade
    {
        glm::mat4 viewProj{ 1.0f };
        glm::vec2 centre{ 0.0f };
        float range = 0.0f;                 // its half size (m; 0 = off)
    } m_grassNear;
    // The far grass stripes' anchor (buildUboGrass): a stand-in eye, height included, a few steps behind the camera; the old one crossfades to the new.
    struct GrassStripeAnchor
    {
        glm::vec3 now{ 0.0f };
        glm::vec3 old{ 0.0f };
        glm::vec3 lastCamera{ 0.0f };
        float blend = 1.0f;        // 0 = all old .. 1 = all new
        bool valid = false;
    } m_grassStripeAnchor;
    glm::vec3 m_forceBakeMin{ 0.0f };
    glm::vec3 m_forceBakeInvSize{ 0.0f };
    TerrainResources::WetnessTick m_wetTick{};
    // The rain occlusion map's top-down view, this frame's (m_rainOcclusion: the UBO, the map's switch and its trace).
    struct RainOcclusionView
    {
        glm::mat4 viewProj{ 1.0f };
        float invRange = 0.0f;
        bool present = false;
    };
    RainOcclusionView rainOcclusionView() const;
    RainOcclusionView m_rainOcclusion;

    // ---- THE FRAME UBO (UboBlock): every value one line with its sources, by subject (registerUboValues), and the tweak
    // locks that bake the lockable ones (RendererUboBake.cpp) ----
    UboBlock m_ubo;
    oc::vector<uint8> m_uboBakedValues;        // the values the compiled shaders hold (the block's layout)
    oc::vector<uint8> m_uboLocked;             // parallel to the entries: every source locked (resolveUboLocks)
    oc::vector<uint8> m_uboBaked;              // parallel: a const in the compiled shaders
    oc::array<uint32, RendererVKLayout::NUM_UBO_LOCK_SECTIONS> m_uboLocks{}; // each section's TweakLock
    bool m_uboResolveDirty = false; // a lock click: re-resolve the entries' locks
    bool m_uboLocksDirty = false;   // ... or a baked value may have changed: re-bake (applyUboLocks)
    float m_terrainCragScale = 1.0f; // setTerrainCragScale
    void registerUboLocks();   // + the bake every pipeline is first built with
    void registerUboValues(UboBlock& block); // every UBO value (live and lockable) by subject, RendererUbo.cpp
    // Ocean settings read by the UBO's ocean values (RendererSettings.cpp).
    float getOceanSwashAmp() const;
    float getOceanBubbleDepth() const;
    float getOceanBubbleBrightness() const;
    void resolveUboLocks();
    bool bakeUboValues();      // true when a const changed
    void applyUboLocks();      // main, before the begin-frame build: only after a lock click or a bakeable change
    void setUboDeclaration();  // from m_uboBakedValues + m_uboBaked

    // Push blocks with LOCKABLE values, owned by their pipelines. An empty onRebake: the owner updates the block itself.
    struct PushBlockOwner
    {
        PushBlock* block;
        oc::function<void()> onRebake;
    };
    oc::vector<PushBlockOwner> m_pushBlocks;
    void registerPushFields(); // the blocks' lockable values, RendererUboBake.cpp

    // ---- THE scene stage table ----
    // All scene recorders read this table: add, re-order or re-gate a stage here only. Table order is draw order.
    struct SceneStage
    {
        const char* name;
        bool opaque;        // runs with the depth-WRITING group, before the read-only switch
        bool enabled;       // this frame's gate: desktop executes it, VR records it inline
        bool gateRecording; // Debug lines only: its vertex buffers may not exist yet.
        CommandBuffer* cb;  // the cached secondary (desktop)
        void (RendererState::*recordCached)(uint32);                         // fills cb
        void (RendererState::*recordInline)(CommandBuffer&, uint32, uint32); // VR, per eye; null = desktop only
    };
    static constexpr uint32 NUM_SCENE_STAGES = 13;
    oc::array<SceneStage, NUM_SCENE_STAGES> buildSceneStages(uint32 frameIdx);

    void recreateVrEyeTargets();
    void recordGlobalIllumPrep(uint32 frameIdx); // per frame: one-shot BLAS builds, compaction, the skinned rebuild, the one-time clear
    void recordGlobalIllum(uint32 frameIdx);     // cached: sky map, TLAS instances + build, probe trace
    void setHaveToRecordCommandBuffers();
    void recreateSwapchain();
    void initImgui(Window& window);
    // The renderer's Tweak::onChange listeners (RendererSettings.cpp). Settings must be registered first.
    void attachSettingsListeners();
    bool initDeviceAndSwapchain(Window& window, EValidation validation, EVr vr);
    void initPipelines();
    void initPerFrameResources();
    void initSharedBuffers();

    friend class ObjectContainer;
    friend class ObjectContainerState; // its load steps register the meshes, materials and LOD groups
    void addObjectContainer(ObjectContainer* pObjectContainer);
    void removeObjectContainer(ObjectContainer* pObjectContainer);
    void freeMeshInfoRange(uint32 baseMeshInfoIdx, uint32 count);

    friend class RenderMesh;
    friend class RenderMeshIndices;
    void destroyMesh(RenderMesh& mesh);
    void destroyMeshIndices(RenderMeshIndices& indices);

    // The material and texture handles' creates, frees and flags (RenderMaterial / RenderTexture: their API).
    friend class RenderMaterial;
    friend class RenderTexture;
    uint16 addMeshMaterial(RendererVKLayout::EPipelineIndex pipeline, bool rayTraced);
    uint16 addTextureMaterial(const RenderMaterial::TextureDesc& desc);
    uint16 addDerivedMaterial(uint16 source, uint32 extraFlags);
    uint16 getMaterialAlbedoTexture(uint16 materialIdx);
    uint16 getOrCreateSolidColorMaterial(const glm::vec3& color, float emissive = 0.0f);
    uint16 addTexture(uint32 width, uint32 height, const oc::vector<oc::span<uint8>>& mips, const char* debugName,
                      RenderMaterial::ETextureEncoding encoding, bool sRGB = true);
    void destroyTextureMaterial(uint16 materialIdx); // the slot and its textures
    void releaseMaterial(uint16 materialIdx);        // the slot only: a mesh or derived material
    uint32 getMaterialFlags(uint16 materialIdx);
    void setMaterialFlags(uint16 materialIdx, uint32 flags);
    void releaseTexture(uint16 texIdx);
    uint32 m_identityInstanceOffsetIdx = UINT32_MAX; // spawnMeshNode's shared identity offset (first spawn)

    friend class RenderNode;
    uint32 addRenderNodeTransform(const Transform& transform);
    inline Transform& getRenderNodeTransform(uint32 idx) { return m_instances.getTransform(idx); }
    void freeRenderNode(RenderNode& node);

    // MESH STREAMING (MeshStreamer): a streamed-out mesh keeps its bounds and draws zero indices.
    friend class MeshStreamer;
    void setMeshStreamedOut(uint16 meshInfoIdx);
    void setMeshStreamedIn(uint16 meshInfoIdx, int32 vertexOffset, uint32 firstIndex, uint32 indexCount);

    uint32 addMeshInfos(const oc::vector<RendererVKLayout::MeshInfo>& meshInfos, oc::span<const uint32> vertexCounts, bool skinnedOutputs = false,
        bool raytraced = true);
    uint16 getRtMeshAlias(uint16 meshIdx) const { return (uint16)m_rt.accel().getMeshAlias(meshIdx); }
    uint32 addMaterialInfos(const oc::vector<RendererVKLayout::MaterialInfo>& materialInfos);
    uint32 addMeshInstanceOffsets(const oc::vector<RendererVKLayout::MeshInstanceOffset>& meshInstanceOffsets);
    uint32 addMeshLodGroup(const MeshLodGroup& group);
    void freeMeshLodGroup(uint32 groupIdx) { const std::lock_guard lock(m_spawnMutex); m_meshLods.freeGroup(groupIdx); } // see freeMeshInfoRange
    uint32 allocateLodStateRange(uint32 count) { return m_meshLods.allocateStateRange(count); } // lock-free

    // ---- The push (Renderer::renderNode, RenderBatch; lock-free from any job) ----
    friend class RenderBatch;
    bool canPushNode(const RenderNode& node, uint32 numInstances) const; // false = past a capacity: skipped until the next beginFrame
    // The per-node half of every push. worldBounds may be null.
    void writeNodePush(const RenderNode& node, uint32 passMask, const Sphere* worldBounds, InstanceStream::FrameSlot& slot);
    void noteInstanceUse(const RenderNode& node, uint32 passMask, const Sphere* worldBounds);
    void batchPush(RenderBatch& batch, const RenderNode& node, uint32 passMask, const Sphere* worldBounds);
    void flushBatch(RenderBatch& batch);

    void waitForGpuAndFlushStaging();
    void onUniqueMeshCapacityGrown(uint32 maxUniqueMeshes); // SharedTable's onGrown hook: everything besides the mesh-info buffer that the capacity feeds.

    // -- Skinning resources --
    friend struct AnimatorComponent;
    using SkinnedInstanceBundle = SkinnedMeshRegistry::Bundle;
    uint32 addSkinnedMeshSources(const oc::vector<RendererVKLayout::SkinnedMeshSource>& sources) { return m_skinned.addSources(sources); }
    const RendererVKLayout::SkinnedMeshSource& getSkinnedMeshSource(uint32 idx) const { return m_skinned.getSource(idx); }
    uint32 acquireSkinnedBundle(uint32 sourceKey) { const std::lock_guard lock(m_spawnMutex); return m_skinned.acquireBundle(sourceKey); }
    uint32 registerSkinnedBundle(const SkinnedInstanceBundle& bundle) { const std::lock_guard lock(m_spawnMutex); return m_skinned.registerBundle(bundle); }
    void releaseSkinnedBundle(uint32 bundleHandle) { m_skinned.queuePark(bundleHandle); } // lock-free; parked at beginFrame
    void destroySkinnedBundle(uint32 bundleHandle);
    const SkinnedInstanceBundle& getSkinnedBundle(uint32 handle) const { return m_skinned.getBundle(handle); }
    uint32 allocateSkinningPalette(uint32 boneCount) { const std::lock_guard lock(m_spawnMutex); return m_skinned.allocatePalette(boneCount); }
    void setSkinningPalette(const RenderNode& node, oc::span<const glm::mat4> palette);
    uint32 allocateSkinningJobRange(uint32 count) { const std::lock_guard lock(m_spawnMutex); return m_skinned.allocateJobRange(count); }
    void setSkinnedInstance(uint32 jobIdx, uint32 baseVertexOffset, uint32 skinVertexOffset, uint32 outVertexOffset, uint32 vertexCount, uint32 paletteHandle, uint32 meshIdx, uint32 firstIndex, uint32 indexCount)
    {
        m_skinned.setInstance(jobIdx, baseVertexOffset, skinVertexOffset, outVertexOffset, vertexCount, paletteHandle, meshIdx, firstIndex, indexCount);
    }

#ifdef _MSC_VER
    // Dtors run with the renderer's (~Instance destroys Globals::device). Linux leaves these out (Docs/Context/Linux).
    Instance m_instance;
    Device m_device;
#endif
    Surface m_surface;
    SwapChain m_swapChain;
    GpuProfiler m_gpuProfiler;
    JobCounter m_gpuCollectCounter;    // the in-flight timestamp-collect job (beginFrame kicks -> recordCommandBuffers joins)
    Camera m_frameCamera;              // setFrameView; the begin-frame job reads these, so they only
    Rect m_frameRect;                  // change while no job is in flight.
    JobCounter m_beginFrameJobCounter;
    bool m_frameViewSet = false;       // setFrameView ran for this frame (cleared by present)
    oc::string m_screenshotPath;       // requestScreenshot: written by the next present
    void captureScreenshot(const oc::string& path);
    bool m_beginFrameDeferred = false; // VR: kick stored, join runs beginFrame synchronously
    JobCounter m_gridJobCounter;       // Both grid jobs share it; what each measured lives in the object that owns that grid.
    bool m_gridBuildsKicked = false;
    void joinGridBuilds(uint32 frameIdx, PerFrameData& frameData);
    Camera m_lastCullCamera;           // VR one-frame-latent cull view (see setFrameView); written at the end of beginFrame, VR only.
    bool m_hasCullView = false;
    RenderPass m_renderPass;
    Framebuffers m_framebuffers;
	GpuCrashTracker m_gpuCrashTracker;

    IndirectCullComputePipeline m_indirectCullComputePipeline;
    SkinningComputePipeline m_skinningComputePipeline;
    LightGridComputePipeline m_lightGridComputePipeline;
    StaticMeshGraphicsPipeline m_staticMeshGraphicsPipeline;
    RTAOPipeline m_rtaoPipeline;
    OceanSimulationPipeline m_oceanSimPipeline;
    TerrainWetnessPipeline m_terrainWetnessPipeline;
    VolumetricFogPipeline m_volumetricFogPipeline;
    CloudPipeline m_cloudPipeline;
    SmokePipeline m_smokePipeline;
    TaaPipeline m_taaPipeline;
    DlssPipeline m_dlssPipeline;
    MotionBlurPipeline m_motionBlurPipeline;
    BloomPipeline m_bloomPipeline;
    ShadowCullComputePipeline m_shadowCullComputePipeline;
    ShadowMapGraphicsPipeline m_shadowMapGraphicsPipeline;
    RainOcclusionPipeline m_rainOcclusionPipeline;
    SnowSitePipeline m_snowSitePipeline; // the snow site map (Snow.md): its tick is m_snowSiteTick
    SnowDeformPipeline m_snowDeformPipeline; // the snow's tracks (Snow.md "The deformation"): its tick is m_snowDeformTick
    SnowCapPipeline m_snowCapPipeline;       // the snow caps (Snow.md "The caps"): prepared after the site trace, drawn first in the opaque pass
    CompositePipeline m_compositePipeline;
    EyeAdaptationPipeline m_eyeAdaptationPipeline;
    RayTracingScene m_rt;
    GIProbePipeline m_giProbePipeline;
    DebugLinePipeline m_debugLinePipeline;
    BeamCardPipeline m_beamCardPipeline;
    EntityPreviewPipeline m_entityPreviewPipeline;
    ParticlePipeline m_particlePipeline;
    // BAKED TREE RECORDS (RendererTrees.cpp, TreeRecords.md): the live sets. The culls bind ONE set (m_treeCullSet) and build
    // records for this frame's listed pieces in the range renderTreeSet claims (m_treeCullBase / Count).
    friend class RenderTreeSet;
    using TreeInstanceRep = RenderTreeSet::Rep;
    using TreeInstanceType = RenderTreeSet::Type;
    using TreeInstancePiece = RenderTreeSet::Piece;
    using TreeChunkDraw = RenderTreeSet::ChunkDraw;
    struct TreeInstanceSet
    {
        Buffer pieces;  // TreeCullPieceGpu per piece slot (device-local)
        Buffer types;   // TreeCullTypeGpu per type (device-local)
        // One chunk: its piece range (count 0 = dead), RT-capable pieces first (rtCount, inside the sphere rtCentre / rtRadius).
        struct Chunk
        {
            uint32 first = 0;
            uint32 count = 0;
            uint32 rtCount = 0;
            glm::vec3 rtCentre{ 0.0f };
            float rtRadius = 0.0f;
            oc::vector<oc::pair<uint16, uint32>> meshCounts;
        };
        oc::vector<Chunk> chunks;
        // Per type: the RT BLAS flag, and the meshes a piece draws (for the bucket sizes).
        oc::vector<uint8> typeRtCapable;
        oc::vector<oc::small_vector<uint16, 5>> typeMeshes;
        // Piece slots in blocks of TREE_SET_BLOCK. A removed chunk's blocks are reused NUM_FRAMES_IN_FLIGHT frames later.
        uint32 numBlocks = 0;
        uint32 topBlock = 0;
        IndexRangeFreeList freeBlocks;
        struct PendingFree { uint32 firstBlock = 0; uint32 blocks = 0; uint32 readyFrame = 0; };
        oc::vector<PendingFree> pendingFrees;
        oc::vector<uint32> freeChunks;
        oc::vector<oc::pair<uint32, uint32>> pendingChunks; // (index, the frame it was removed in)
        // This frame's list (piece | passMask << 28 per listed piece): host-visible, one per frame slot.
        oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> lists;
        oc::array<oc::span<uint32>, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> mappedLists;
        // The far-tree volume's view of the TYPES (the record bake expands the world's records into them).
        Buffer volumeTypes;  // TreeVolumeTypeGpu per type
        Buffer volumeData;   // the types' extinction mip chains (floats)
        // The far voxel trees' view of the types (initTreeSetTypes).
        oc::vector<TreeVoxelFarPipeline::FarTypeGpu> farTypes;
        oc::vector<TreeVoxelFarPipeline::BucketGpu> farBuckets;
        oc::vector<TreeVoxelFarPipeline::BucketGpu> farShadowBuckets; // the far shadow casters' (billboard meshes)
        bool hasVolume = false;
        bool alive = false;
    };
    static constexpr uint32 TREE_SET_BLOCK = 64; // a set's piece-slot allocation unit
    oc::vector<TreeInstanceSet> m_treeSets;
    // A set's chunks change on MAIN (add / remove) while the terrain walk lists them on a worker (renderTreeSet).
    std::mutex m_treeSetMutex;
    bool m_treeSetsChanged = false;    // the record chunks changed: the far volume re-bakes (throttled, recordFarTrees)
    uint32 m_treeVolumeMarkFrame = 0;
    uint32 allocTreeSet();
    void initTreeSetTypes(TreeInstanceSet& set, oc::span<const TreeInstanceType> types);
    void initTreeSetPieces(TreeInstanceSet& set, uint32 capacity);
    // Writes a chunk's pieces (RT-capable first) into the set's slots [first, first + pieces.size()).
    void writeTreeChunk(TreeInstanceSet& set, TreeInstanceSet::Chunk& chunk, oc::span<const TreeInstancePiece> pieces, uint32 first);
    // The tree set handle's calls (RenderTreeSet: their API).
    uint32 createTreeSet(oc::span<const TreeInstanceType> types, uint32 pieceCapacity);
    uint32 addTreeSetChunk(uint32 setId, oc::span<const TreeInstancePiece> pieces);
    void removeTreeSetChunk(uint32 setId, uint32 index);
    void destroyTreeSet(uint32 setId);
    void bindTreeSet(uint32 setId);
    void renderTreeSet(uint32 setId, oc::span<const TreeChunkDraw> chunks, float distanceScale, bool forceFar);
    Buffer m_treeCullDummy;             // bound to both tree bindings while no set is
    uint32 m_treeCullSet = UINT32_MAX;   // the set whose buffers the recorded culls bind
    uint32 m_treeCullBase = 0;           // this frame's claimed range (0 / 0 = none)
    uint32 m_treeCullCount = 0;
    uint32 m_treeCullPieces = 0;         // the trees in it (TREE_RECORDS_PER_PIECE records each)
    uint32 m_treeCullRtPieces = 0;       // the list's first ones: the RT-capable trees of the GI / shadow chunks in RT range (TLAS slots)
    uint32 m_treeCullAoPieces = 0;       // ... and the first of those: the trees of the chunks in RTAO's range (a second TLAS slot each: the bark)
    uint32 m_giTlasDemand = 0;           // last present()'s TLAS slot count before the capacity clamp (the growth check)
    oc::atomic<bool> m_treeCullTaken{ false }; // renderTreeSet ran this frame (any thread; reset in beginFrame)
    float m_treeCullDistanceScale = 1.0f;
    bool m_treeCullForceFar = false;
    Buffer& treeCullPieces();
    Buffer& treeCullTypes();
    Buffer& treeCullList(uint32 frameIdx);
    // The present-time values (u_present_*, UboPresent): the culls' thread count, the far-tree volume's start, the TLAS
    // writer's live count. RendererTrees.cpp / Renderer.cpp.
    uint32 treeCullThreads() const;
    float treeCullVolumeStart() const;
    uint32 giTlasLiveCount() const;
    TreeVolumePipeline m_treeVolume;
    TreeRecordPool m_treeRecords;
    float m_treeRecordChunkSize = 256.0f;
    uint32 m_treeRecordSeed = 1;
    uint32 m_treeRecordSet = UINT32_MAX; // the set whose volume types the record types' variants name
    // The far voxel trees (RendererTrees.cpp): resident record chunks outside the near set, drawn as voxel boxes out to treeVoxelFarEnd.
    TreeVoxelFarPipeline m_treeVoxelFar;
    oc::unordered_map<uint64, uint8> m_treeNearChunks; // the world set's own chunks (setTreeNearChunks): never far
    bool m_treeVoxelFarListed = false;                 // this frame listed chunks (present): the passes run
    bool m_treeVoxelFarShadowListed = false;           // ... and chunks within the last cascade: the far shadow casters run
    bool treeVoxelFarActive() const;                   // on, desktop, the record types set, the world set alive
    float treeVoxelFarEnd() const;                     // m: the far volume's hand-over, or "Voxel far end" without it
    void updateTreeVoxelFar(uint32 frameIdx);          // present: this slot's chunk list and tables
    FarTreeParams& m_farTreeParams;
    bool farTreesActive() const; // enabled, desktop, and a tree set with volume data
    float farTreesStart() const; // "Far start" scaled with the camera's height (the hand-over + the march's start)
    // The far-tree volume's bake when due, then `march` with this frame's record params.
    void recordFarTrees(uint32 frameIdx, vk::CommandBuffer primary, const oc::function<void(const TreeVolumePipeline::RecordParams*)>& march);
    // The post-scene compute group (desktop): RTAO, cloud march and far-tree march, phase by phase with one barrier per phase.
    void recordPostSceneCompute(uint32 frameIdx, vk::CommandBuffer primary);
    void recordFarTreesApply(uint32 frameIdx);                        // the scene stage's cached secondary
    // Procedural grass: the patch cull and buffers. Ground chunks arrive per frame (setGrassGround).
    GrassPipeline m_grassPipeline;
    GrassParams& m_grassParams;
    RockParams& m_rockParams; // the rock material (EPipelineIndex::LitRock): UBO-driven, "Rocks/Material"
    oc::vector<GrassGroundChunk> m_grassGround;
    float m_grassChunkSize = 0.0f;
    uint32 m_grassGroundStride = 1; // setGrassGround: the terrain node meshes' row stride (vertices)
    float m_cameraGround = std::numeric_limits<float>::quiet_NaN(); // setCameraGround: the near grass cascade and the far-tree volume (NaN: the baked sea level)
    bool grassActive() const; // desktop only
    float grassRange() const; // m; 0 = no grass
    float grassPatchSize() const; // the base cell (a power of two: the ring cells stay inside one terrain chunk): u_grass_patchSize
    float grassGridRange() const; // capped at what GRASS_RING_LEVELS levels reach: the rings and u_grass_range
    // Grass rings (grass_cull.cs.glsl): per ring its LOD and its worst-case blade count. lodBlades: the per-LOD maxima for the blade mesh.
    struct GrassRingLayout
    {
        uint32 numLevels = 0;
        uint32 firstSimpleLevel = 0; // the rings from here draw with the simple fragment shader ("Simple shading distance"); numLevels = none
        oc::array<uint32, RendererVKLayout::GRASS_RING_LEVELS> lod{};
        oc::array<uint32, RendererVKLayout::GRASS_RING_LEVELS> maxBlades{};
        GrassPipeline::LodBlades lodBlades{};
    };
    GrassRingLayout grassRingLayout() const;
    // The near grass cascade is drawn (and read) only with grass, its toggle, and the PCSS sun on.
    bool grassNearShadowActive() const;
    void uploadGrassFrame(uint32 frameIdx);
    // Terrain ray march per-frame table (setTerrainRayNodes -> uploadTerrainRayFrame), read by device address.
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_terrainRayFrames;
    oc::array<RendererVKLayout::TerrainRayFrameGpu*, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedTerrainRayFrames{};
    oc::vector<TerrainRayNode> m_terrainRayNodes;
    oc::vector<RendererVKLayout::TerrainRayEntry> m_terrainRayEntries; // the table being built (kept memory)
    float m_terrainRayChunkSize = 0.0f;
    uint32 m_terrainRayLod0Res = 1;
    void uploadTerrainRayFrame(uint32 frameIdx);
    // Weather and snowpack (Snow.md): advanceWeather steps the pack; uploadSnowTable copies its depths into this slot's table.
    SnowPack m_snowPack;
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_snowTables;
    oc::array<float*, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedSnowTables{};
    float m_cameraTemperature = std::numeric_limits<float>::quiet_NaN(); // setCameraTemperature: the climate's C at the ground under the camera (NaN: unknown)
    float m_weatherAirOffset = 0.0f;   // C on the climate now: the offset + the day-night swing
    glm::vec2 m_weatherAtCamera{ 0.0f }; // the snow and the rain falling at the camera (0..1 each)
    void advanceWeather();
    void uploadSnowTable(uint32 frameIdx);
    bool snowActive() const;           // the pack holds snow and "Weather/Snow/Enabled"
    bool snowSiteWanted() const;       // + "Weather/Snow/Shelter" and RT: the site map ticks
    SnowSitePipeline::Tick m_snowSiteTick{}; // this frame's site window (buildUboTerrain): the UBO and the record read it
    // Tracks: this frame's deformation windows, the snow fallen since the start (m, water equivalent x snow share), and whether
    // addSnowTrack / addSnowCrater stamp (main thread, set with the tick).
    SnowDeformPipeline::Tick m_snowDeformTick{};
    double m_snowfallTotal = 0.0;
    float m_snowSeedDepth = -1.0f;     // the "Start depth" the pack was seeded with (advanceWeather; -1: not yet)
    bool m_snowDeformLive = false;
    bool m_snowClearRequested = false; // "Clear snow" was pressed: the next tick empties the maps
    // Site map invalidations (Renderer::invalidateSnowSite, any thread): rectangles due at a wall-clock time, each queued
    // again as a retrace at +0.5 s and +2 s. recordSnowSite takes the due ones.
    struct SnowSiteInvalidation
    {
        glm::vec2 minXZ{ 0.0f };
        glm::vec2 maxXZ{ 0.0f };
        uint32 bits = 0;
        double due = 0.0;
    };
    std::mutex m_snowSiteMutex;
    oc::vector<SnowSiteInvalidation> m_snowSitePending;
    oc::vector<SnowSitePipeline::Invalidation> m_snowSiteDue; // recordSnowSite's scratch (main)
    bool m_groundTableValid = false; // this frame's ground table holds chunks (uploadGrassFrame): the clutter's ground
    // Ground clutter: the cull and buffers; uploadClutterFrame runs in present.
    ClutterPipeline m_clutterPipeline;
    ClutterSettings& m_clutterParams;
    float m_clutterMaxRange = 0.0f;                    // the types' largest `Range` (setClutterAssets)
    oc::vector<uint32> m_clutterFloor;                 // the floor map's texels (setClutterFloorMap)
    glm::vec2 m_clutterFloorCentre{ 0.0f };
    oc::array<bool, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_clutterFloorDirty{}; // the slot has not taken the map yet
    oc::shared_ptr<const oc::vector<glm::vec4>> m_groundCovers; // setGroundCovers: the floor map bake's roads and buildings
    uint32 m_groundCoversVersion = 0;
    // THE CANOPY MAP (setCanopyMap): the caller's bindless texture over a world square - the sky occlusion under the trees.
    uint16 m_canopyTex = 0;
    glm::vec2 m_canopyOrigin{ 0.0f };                  // the square's min corner (xz)
    float m_canopyInvSize = 0.0f;                      // 1 / its side (m); 0 = no map
    // The inland water map (setRiverWaterMap): the CPU copy, and per frame slot its host-visible buffer (fog binding 14).
    oc::vector<float> m_riverWater;
    glm::vec2 m_riverWaterOrigin{ 0.0f };
    oc::array<bool, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_riverWaterDirty{};
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_riverWaterMaps;
    oc::array<RendererVKLayout::RiverWaterMapGpu*, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedRiverWaterMaps{};
    void uploadRiverWaterMap(uint32 frameIdx);
    // River mist sources (setRiverMistSources): the CPU copy and a host-visible buffer per slot.
    oc::vector<RendererVKLayout::RiverMistSourceGpu> m_riverMist;
    oc::array<bool, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_riverMistDirty{};
    oc::array<Buffer, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_riverMistBuffers;
    oc::array<RendererVKLayout::RiverMistSourcesGpu*, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_mappedRiverMist{};
    uint32 m_riverMistEmitter = UINT32_MAX;
    void uploadRiverMist(uint32 frameIdx);
    // Smoke step in present: the clipmap follows the camera; sources, disturbers and sim constants go to the pipeline.
    void updateSmokeFrame(uint32 frameIdx);
    // The smoke march and apply run this frame: desktop, Smoke/Enabled, and a clipmap or the ground fog exists.
    bool smokeActive() const;
    void recordSmokeSim(uint32 frameIdx);    // into the primary: the clipmap's scroll and step (SmokePipeline::hasSimWork)
    // One phase of the march (SmokePipeline::recordMarchPhase) into the primary: a pass of the post-scene compute group,
    // recorded every frame (the volume set changes without a re-record).
    void recordSmokeMarch(uint32 frameIdx, uint32 phase);
    void recordSmokeApply(uint32 frameIdx);  // the cached scene stage; empty while the pipeline has no images
    // The smoke's sun shadow this frame (buildUboSmoke): cascade boxes and lookup planes.
    bool m_smokeShadowActive = false;
    oc::array<SmokePipeline::ShadowCascade, SmokePipeline::SHADOW_CASCADES> m_smokeShadowCascades{};
    oc::array<glm::vec4, SmokePipeline::SHADOW_CASCADES> m_smokeShadowU{};
    oc::array<glm::vec4, SmokePipeline::SHADOW_CASCADES> m_smokeShadowV{};
    oc::array<glm::vec4, SmokePipeline::SHADOW_CASCADES> m_smokeShadowW{};
    // The ground fog this frame (buildUboSmoke): whether it is drawn, and each cascade's grid origin and lookup.
    bool m_groundFogActive = false;
    oc::array<glm::ivec2, SmokePipeline::GROUND_FOG_CASCADES> m_groundFogOrigins{};
    oc::array<glm::vec4, SmokePipeline::GROUND_FOG_CASCADES> m_groundFogUv{};
    float m_groundFogMapTexel = 0.0f; // the texel the map holds now; 0 = no map (the next step starts one)
    void recordSmokeGroundFog(uint32 frameIdx); // into the primary: the map's step
    // The fog fills the clipmap while its map settles: the fog's remaining clock (s). Set again when the fog enters the
    // clipmap, when its map starts, and on new terrain data (m_smokeFogRefill).
    float m_smokeFogFillLeft = 0.0f;
    bool m_smokeFogWasIn = false;
    bool m_smokeFogRefill = false;
    // "Smoke/Debug/Debug source": its world position, set on the frame the row turns on.
    glm::vec3 m_smokeDebugSourcePos{ 0.0f };
    bool m_smokeDebugSourceOn = false;
    // Blasts in progress (addSmokeBlast, any thread): updateSmokeFrame shares each one's step and drops it when over.
    struct SmokeBlastState
    {
        glm::vec3 pos{ 0.0f };
        float coreRadius = 0.0f; // m
        float rate = 0.0f;       // 1/s: the mean over the duration (it starts at twice this and falls to 0)
        float duration = 0.0f;   // s
        float timeLeft = 0.0f;   // s (the sim clock)
    };
    std::mutex m_smokeBlastMutex;
    oc::vector<SmokeBlastState> m_smokeBlasts;
    bool m_smokeDebugBlastOn = false;
    bool clutterActive() const; // desktop only
    float clutterRange() const; // m: the farthest type's range x "Range scale", capped by the patch grid; 0 = no clutter
    float clutterPatchSize() const;
    void uploadClutterFrame(uint32 frameIdx);
    DecalPipeline m_decalPipeline;
    ForceFieldPipeline m_forceFieldPipeline;
    ParticleState m_particles;
    ForceFieldState m_force;
    // Emitter and query handles' calls (their API). Slot tables are lock-free; slot contracts live in ParticleState and ForceFieldState.
    friend class RenderParticleEmitter;
    friend class RenderForceEmitter;
    friend class RenderForceQuery;
    glm::vec4 getForceEmitterReadback(uint32 slot) const;
    RendererVKLayout::ForceQueryResult getForceQueryReadback(uint32 slot) const;
    BindlessTextures m_textures;
    PerWorker<oc::vector<DebugLinePipeline::LineVertex>> m_debugLineVerts; // per-worker CPU staging, drained into the mapped buffer in present()

    // The settings the renderer reads, as references bound in the constructor (RendererSettings.cpp).
    SkyParams& m_skyParams;
    WindParams& m_windParams;
    ShadowParams& m_shadowParams;
    FoliageParams& m_foliageParams;
    FogParams& m_fogParams;
    CloudParams& m_cloudParams;
    bool m_cloudsSuppressed = false;
    glm::dvec2 m_cloudWindOffset = glm::dvec2(0.0); // accumulated wind (m), wrapped by the weather period
    double m_cloudEvolveOffset = 0.0;              // accumulated detail drift (m), wrapped by the detail period
    double m_cloudVortexAngle = 0.0;               // the vortex bands' accumulated rotation (rad), wrapped by 2 pi
    // The frame's beam lights (addLightInfo, lock-free, reset in beginFrame), drawn by the fog apply; the count matches vol_apply.fs.glsl.
    static constexpr uint32 MAX_BEAM_COLUMNS = 32;
    RendererVKLayout::LightInfo m_beamLights[MAX_BEAM_COLUMNS]{};
    uint32 m_beamLightCount = 0;
    // The frame's beam cards (addBeamCard, reset in beginFrame), drawn by the "Beam cards" scene stage.
    RendererVKLayout::LightInfo m_beamCards[BeamCardPipeline::MAX_CARDS]{};
    uint32 m_beamCardCount = 0;
    // Cloud shadow cascades (buildUboClouds). Consumers read the FRONT snapshot; the BACK one renders a tile per frame and
    // becomes the front when its last tile is in.
    struct CloudShadowSnapshot
    {
        glm::dvec2 centre{ 0.0 };           // the map's middle in noise space (x, z), on a whole texel
        glm::dvec3 sun{ 0.0, 1.0, 0.0 };    // its light direction
        double extent = 0.0;                // m
        uint32 layer = 0;                   // the array layer that holds it
    };
    struct CloudShadowCascade
    {
        CloudShadowSnapshot front;
        CloudShadowSnapshot back;
        bool frontValid = false;            // else: the front is rendered whole, in one frame
        uint32 split = 0;                   // the back's: 4^split tiles
        uint32 tile = 0;                    // the back's next tile (0 = not started)
    };
    oc::array<CloudShadowCascade, CloudPipeline::SHADOW_CASCADES> m_cloudShadow{};
    glm::dvec2 m_cloudShadowWind{ 0.0 };    // the cloud field's wind displacement, accumulated (m; not wrapped)
    glm::dvec2 m_cloudShadowCamMap{ 0.0 };  // last frame's camera place in the map (noise space): its speed there
    bool m_cloudShadowCamMapValid = false;
    oc::array<CloudPipeline::ShadowDraw, CloudPipeline::SHADOW_CASCADES> m_cloudShadowDraws{}; // this frame's tiles
    uint32 m_cloudShadowDrawCount = 0;
    TerrainResources m_terrain;
    glm::vec4 m_terrainStitch{ 0.0f };      // setTerrainStitch: x = chunk size (0 = off), yz = the draw camera in chunks
    glm::vec4 m_terrainStitchBands{ 0.0f }; // x = full-res distance, y = LOD step, z = max LOD (chunks), w = LOD0's quad size (m)
    glm::uvec4 m_terrainShadowIndices{ 0u }; // setTerrainShadowIndices: xy = first index + count over every 2nd vertex, zw = over every 4th (0 = none yet)
    float m_riverNearCovered = 0.0f;        // setRiverNearCovered
    PostParams& m_postParams;
    RTParams& m_rtParams;
    RTAOParams& m_rtaoParams;
    LightGridParams& m_lightGridParams;
    TAAParams& m_taaParams;
    DlssParams& m_dlssParams;
    MotionBlurParams& m_motionBlurParams;
    BloomParams& m_bloomParams;
    MeshLodParams& m_lodParams;

    Frustum m_centerFrustum;     // the centre view's (buildUboViews); VR's spatial cull takes last frame's

    glm::vec3 m_sceneFocus = glm::vec3(0.0f); // setSceneFocus
    bool m_sceneFocusEnabled = false;
    float m_focusGround = 0.0f;               // setFocusGround: the surface height under the camera
    bool m_haveFocusGround = false;
    glm::vec3 m_frozenSceneFocus = glm::vec3(0.0f); // "Editor/Freeze scene focus": the focus when it was switched on
    bool m_sceneFocusFrozen = false;
    glm::vec3 m_cameraPos = glm::vec3(0.0f);
    glm::vec3 m_prevCameraPos = glm::vec3(0.0f);
    bool m_havePrevCameraPos = false;
    // Focus of the last frame whose probe trace ran. GI_NO_FOCUS = none yet (every probe is fresh).
    static constexpr float GI_NO_FOCUS = -1.0e7f;
    glm::vec3 m_giTracedFocus = glm::vec3(GI_NO_FOCUS);
    float m_mipPixelScale = 0.0f; // viewportHeight / tan(fovY/2): projected diameter px = radius * scale / dist
    Clock::time_point m_eyeAdaptLastTime;
    bool m_haveEyeAdaptTime = false;
    glm::mat4 m_sunCascadeViewProj[RendererVKLayout::NUM_SHADOW_CASCADES];
    uint32 m_numSunCascades = 0;
    glm::mat4 m_centerViewProj = glm::mat4(1.0f);
    glm::ivec2 m_windowSize;
    const void* m_imguiDrawData = nullptr;
    oc::atomic<const void*> m_imguiPendingDrawData = nullptr;
    // Editor previews, one per EPreviewTarget: submitted from the widget pass, promoted on main, recorded in present.
    struct PreviewSlot
    {
        EntityPreviewFrame pending;
        oc::atomic<bool> hasPending = false;
        EntityPreviewFrame frame;
        bool active = false;                 // the panel submitted for this frame
        uint64 imguiId = 0;                  // the target's descriptor set, 0 until created
        oc::atomic<uint64> textureId = 0;    // published after the target's first record: only then is it in a readable layout
    };
    std::mutex m_entityPreviewMutex;
    oc::array<PreviewSlot, PREVIEW_TARGET_COUNT> m_previews;
    Rect m_viewportRect = Rect();
    // Render resolution (updateRenderExtent): the render-size targets' scale and the scene's rect in them.
    glm::uvec2 m_renderExtent{ 0 };
    glm::vec2 m_renderScale{ 1.0f };
    Rect m_renderRect = Rect();
    // The APPLIED DLSS mode, set only by updateRenderExtent with the sizes it implies. Reading the tweak live renders a frame
    // with the new mode and the old sizes (NGX InvalidParameter).
    Streamline::DlssMode m_dlssMode = Streamline::DlssMode::Off;
    bool m_dlssReset = true; // the next DLSS evaluate starts without history
    bool m_dlssFailed = false; // logged once
    bool m_initialized = false;
    bool m_frameSlotWaited = false;
    bool m_windowMinimized = false;
    bool m_resizeHold = false;      // setResizeHold
    bool m_swapchainStale = false;  // out of date during a hold: rebuild when it ends
    glm::vec2 m_prevTaaJitter{ 0.0f };

    uint32 m_sceneViewCount = 1; // 2 in VR: SceneColor + forward pass are multiview (one layer per eye)
    VrEyeTargets m_vrEyes;       // VR: the per-eye LDR composite targets

    uint32 m_meshDataGeneration = 0; // last seen MeshDataManager::getGeneration(); change -> re-record
    uint32 m_frameCounter = 0; // monotonic; rotates the GI probe ray/taa samples set each frame

    oc::vector<ObjectContainer*> m_objectContainers;
    SharedTable<RendererVKLayout::MeshInfo> m_meshInfos;
    SharedTable<RendererVKLayout::MaterialInfo> m_materials;
    SharedTable<RendererVKLayout::MeshInstanceOffset> m_instanceOffsets;
    oc::unordered_map<uint32, uint16> m_solidColorMaterials; // packed RGB8 -> material idx (tint cache; m_solidColorMutex)
    std::mutex m_solidColorMutex;                            // a NEW colour only (getOrCreateSolidColorMaterial)
    // Lock-free read side: open-addressed, (key + 1) << 16 | material idx per entry, 0 = empty. Written under m_solidColorMutex.
    static constexpr uint32 SOLID_COLOR_TABLE_SIZE = 1024;
    oc::array<oc::atomic<uint64>, SOLID_COLOR_TABLE_SIZE> m_solidColorTable;

    SkinnedMeshRegistry m_skinned;  // the skinning jobs, bone palettes, sources and spawn bundles
    InstanceStream m_instances;     // the per-frame mapped push buffers + the render-node transform slots
    FrameSubmission m_submission;   // lights / fog volumes / decals, and the light grid's GPU scratch
    MeshLodRegistry m_meshLods;     // the chains, the per-mesh mapping and the GPU selection buffers
    oc::array<uint32, RendererVKLayout::MAX_MESH_LODS> m_lodInstanceCounts{}; // stats snapshot of the GPU cull's per-level picks
    // Parallel spawning: one coarse recursive mutex over the non-lock-free registries (spawnSkinnedNode holds it while
    // calling the locked leaves). The hot per-entity allocators are lock-free; the entity pass never takes it.
    std::recursive_mutex m_spawnMutex;

    // The sun's cascades and the near grass cascade: ONE copy each, not one per frame slot. A reader in ANOTHER stage must
    // join the shadow pass's dependency.
    ShadowMap m_shadowMap;
    ShadowMap m_grassNearShadowMap; // the near grass cascade (one layer; GrassPipeline + ClutterPipeline cast into it)

    struct PerFrameData
    {
        SceneColor sceneColor; // colour + scene depth (no prepass: every depth reader samples this one)

        oc::array<DescriptorSet, 2> staticMeshPipelineDescriptorSet; // Per-eye in VR
        DescriptorSet compositeDescriptorSet;
        DescriptorSet indirectCullPipelineDescriptorSet;
        DescriptorSet skinningDescriptorSet;
        DescriptorSet lightGridPipelineDescriptorSet;
        DescriptorSet shadowCullDescriptorSet;
        DescriptorSet shadowDrawDescriptorSet;

        CommandBuffer primaryCommandBuffer; // the frame's work: its own batch, submitted before the acquire
        CommandBuffer presentCommandBuffer; // the swapchain pass alone: the batch that waits for the acquired image
        // The static meshes' three phases (StaticMeshGraphicsPipeline::RecordPhase).
        CommandBuffer staticMeshCommandBuffer;
        CommandBuffer treeVoxelMarchCommandBuffer;
        CommandBuffer staticMeshLateCommandBuffer;
        // One cached secondary per phase (desktop), interleaved by recordPostSceneCompute.
        oc::array<CommandBuffer, 3> aoCommandBuffers;
        CommandBuffer indirectCullCommandBuffer;
        CommandBuffer skinningCommandBuffer;
        CommandBuffer oceanSimCommandBuffer;
        CommandBuffer terrainWetnessCommandBuffer;
        CommandBuffer grassCullCommandBuffer;
        CommandBuffer clutterCullCommandBuffer;
        CommandBuffer grassNearShadowCommandBuffer;
        CommandBuffer lightGridCommandBuffer;
        CommandBuffer imguiCommandBuffer;
        CommandBuffer shadowCullCommandBuffer;
        CommandBuffer shadowDrawCommandBuffer;
        CommandBuffer globalIllumCommandBuffer;
        CommandBuffer giPrepCommandBuffer;
        CommandBuffer volumetricFogCommandBuffer;
        CommandBuffer fogApplyCommandBuffer;
        CommandBuffer beamCardCommandBuffer;
        oc::array<CommandBuffer, 2> cloudCommandBuffers;
        CommandBuffer cloudApplyCommandBuffer;
        CommandBuffer smokeApplyCommandBuffer;
        CommandBuffer farTreesApplyCommandBuffer;
        CommandBuffer giProbeDebugCommandBuffer;
        CommandBuffer debugLineCommandBuffer;
        CommandBuffer particleSimCommandBuffer;
        CommandBuffer particleCommandBuffer;
        CommandBuffer decalCommandBuffer;
        CommandBuffer forceFieldCommandBuffer;
        CommandBuffer forceUnionCommandBuffer;
        CommandBuffer forceIntervalCommandBuffer;
        CommandBuffer forceMarchCommandBuffer;
        CommandBuffer forceComputeCommandBuffer;
        CommandBuffer taaCommandBuffer;
        CommandBuffer dlssCommandBuffer;
        CommandBuffer motionBlurCommandBuffer;
        CommandBuffer bloomCommandBuffer;
        CommandBuffer eyeAdaptCommandBuffer;
        CommandBuffer compositeCommandBuffer;

        bool updated = false;
        bool giTraceRecorded = false; // this slot's cached GI secondary holds the probe trace (recordGlobalIllum)
        Buffer ubo;
        Buffer lodStatsBuffer;
        oc::span<uint32> mappedLodStats;
    };
    oc::array<PerFrameData, RendererVKLayout::NUM_FRAMES_IN_FLIGHT> m_perFrameData;
};
