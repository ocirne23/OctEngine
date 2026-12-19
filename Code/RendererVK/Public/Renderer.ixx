export module RendererVK:Renderer;

import Core;
import Core.glm;
import Core.Rect;
import Core.Transform;
import Core.Camera;
import Core.Sphere;
import Core.VrSession;
import Threading;

import :RendererTypes;
import :RendererState;

import Core.fwd;
#ifndef _MSC_VER
// Linux: direct imports keep InitSeg.h's teardown order (the renderer destructs before these).
import :Device;
import :Allocator;
import :OpenXRSession;
import :Instance;
#endif

export enum class EValidation { ENABLED, DISABLED };
export enum class EVr { ENABLED, DISABLED };

// The renderer's API. Value types: RendererTypes.ixx; state and private helpers: RendererState.ixx.
export class Renderer final : public RendererState
{
public:

    // ---- Lifetime and the window ----

    bool initialize(Window& window, EValidation validation, EVr vr = EVr::DISABLED);
    bool isInitialized() const { return m_initialized; }  // false in headless server mode: gate GPU work on it
    void recreateWindowSurface(Window& window);           // on resize
    void setWindowMinimized(bool minimized);
    bool isVSyncEnabled() const;                          // FIFO present (Time's stable-dt snap relies on it)
    void reloadShaders();
    void setResizeHold(bool hold) { m_resizeHold = hold; } // window resize drag: the swapchain updates on release

    // ---- The frame, in call order ----

    bool waitFrameSlot(uint64 timeoutNs = UINT64_MAX);                     // VSync / GPU throttle of the loop (Time::beginFrame)
    CullView setFrameView(const Camera& camera, const Rect& viewportRect); // the spatial cull's view; before kickBeginFrameJob
    void kickBeginFrameJob(); // The frame's setup pass as a job. VR: the join runs it on main
    void joinBeginFrameJob();
    void kickGridBuilds(); // after the frame's LAST light add and the force update
    void present();
    void requestScreenshot(oc::string path) { m_screenshotPath = oc::move(path); } // Main thread. The NEXT frame is written to path as .png

    // ---- Per-frame submission [Concurrency: LOCK-FREE]: from any job, between beginFrame and present. ----

    // One node on its own. Many nodes from one job: use a RenderBatch (below).
    void renderNode(const RenderNode& node, uint32 passMask);
    void renderNode(const RenderNode& node) { renderNode(node, node.getPassMask()); }
    // A PointLight / SpotLight / AreaLight / BeamLight (Light.ixx). airColumn false = a beam with no glow in the air.
    void addLightInfo(const RendererVKLayout::LightInfo& light, bool airColumn = true);
    // A beam's glow in the air only: no light on surfaces, not in the light grid (a long beam there costs gigabytes).
    void addBeamColumn(const RendererVKLayout::LightInfo& beam);
    // A beam's glow as a camera-facing card (BeamCardPipeline). Any thread, after beginFrame; the first MAX_CARDS (256) per frame.
    void addBeamCard(const RendererVKLayout::LightInfo& beam);
    void addFogVolume(const RendererVKLayout::FogVolumeInfo& fogVolume);
    // A body moving through air and water: ONE call per body per frame, feeding the smoke disturbers and the water wake
    // (Smoke.md "The disturbers", Ocean.md "The wake field"). Any thread, between two presents; the first MAX_DISTURBERS (1024).
    void addDisturber(const RendererVKLayout::Disturber& body);
    // A one-shot splash in the water at `position` (on the surface): a dent of `radius` and `depth`. ONE call. Any thread.
    void addWaterSplash(const glm::vec3& position, float radius, float depth);
    // A place that makes smoke, per frame: adds `rate` density and `heat` per second. Any thread after beginFrame; MAX_SMOKE_SOURCES.
    void addSmokeSource(const glm::vec3& position, float radius, float rate, float heat);
    // An explosion in the smoke clipmap: ONE call. Any thread; at most MAX_SMOKE_BLASTS (8) at a time.
    void addSmokeBlast(const glm::vec3& position, float radius, float duration = 0.3f);
    void addDecal(const RendererVKLayout::DecalInfo& decal);
    // Snow tracks (Snow.md "The deformation"): a foot whose bottom moved fromFeet -> toFeet, or an impact's crater.
    // Any thread AFTER beginFrame (a call before joinBeginFrameJob is lost).
    void addSnowTrack(const glm::vec3& fromFeet, const glm::vec3& toFeet, float radius);
    void addSnowCrater(const glm::vec3& centre, float radius, float depth);
    // The site map's tops over a world rectangle changed (Snow.md "The invalidation"). hide: the snow caps there go at once. Any thread.
    void invalidateSnowSite(const glm::vec2& minXZ, const glm::vec2& maxXZ, bool hide);
    void addDebugLine(const glm::vec3& a, const glm::vec3& b, uint32 color); // any thread; merged in present

    // ---- The world focus point every distance-based falloff measures from ----

    void setSceneFocus(const glm::vec3& worldPos) { m_sceneFocus = worldPos; m_sceneFocusEnabled = true; }
    void clearSceneFocus() { m_sceneFocusEnabled = false; }

    // Surface height (ground or water) under the camera, per frame.
    void setFocusGround(float surfaceHeight) { m_focusGround = surfaceHeight; m_haveFocusGround = true; }
    void clearFocusGround() { m_haveFocusGround = false; }
    glm::vec3 sceneFocusOrCamera() const;
    const glm::vec3& cameraPos() const { return m_cameraPos; }              // valid after joinBeginFrameJob
    const glm::mat4& getCenterViewProj() const { return m_centerViewProj; } // the GPU cull's view-projection (VR: two-eye union)

    // ---- Global rendering parameters ----
    // A code write into a lockable setting re-bakes the UBO (FrameUbo.md).

    void setSunLight(const glm::vec3& direction, const glm::vec3& color, float intensity);
    void setAmbientLight(const glm::vec3& color, float intensity);
    void setSkyRadiance(const glm::vec3& color, float intensity);
    void setSkyParams(const SkyParams& sky);
    const SkyParams& getSkyParams() const { return m_skyParams; }
    const WindParams& getWindParams() const { return m_windParams; } // the "Sky/Wind" tweak; the ocean reads its speed scale
    void setFogParams(const FogParams& fog);
    void setPostParams(const PostParams& post);
    void setShadowParams(const ShadowParams& params);
    const ShadowParams& shadowParams() const { return m_shadowParams; }
    void setCloudsSuppressed(bool suppressed) { m_cloudsSuppressed = suppressed; } // game-side clouds off; the tweak is untouched

    // ---- Single meshes, no ObjectContainer (RenderMesh; materials: RenderMaterial). MAIN THREAD ----

    // memTag: the owner shown in the VRAM view ("Trees/Oak/Bark"; '/' nests). Interned per call (a mutex): per asset, not per frame.

    // Uploads + one MeshInfo (and its BLAS); invalid when empty. raytraced false: no BLAS, so no RT shadows, GI, RTAO or reflections hit it.
    RenderMesh createMesh(const RenderMeshData& data, oc::string_view memTag, bool raytraced = true);

    // Levels 0 first (at most MAX_MESH_LODS, up to the first empty one): one MeshInfo each; 2+ levels get the GPU LOD chain.
    // errors: each level's geometric deviation in mesh-local units (0 for level 0).
    RenderMesh createMesh(oc::span<const RenderMeshData* const> levels, oc::span<const float> errors, oc::string_view memTag, bool raytraced = true);

    // A terrain node: TerrainVertex data over a shared index range. TerrainLit only. `indices` outlives the mesh.
    RenderMeshIndices createMeshIndices(oc::span<const RendererVKLayout::MeshIndex> indices, oc::string_view memTag);
    // The terrain's coarser index ranges for the sun shadow pass (every 2nd and 4th vertex). Main thread.
    void setTerrainShadowIndices(const RenderMeshIndices& half, const RenderMeshIndices& quarter);
    RenderMesh createTerrainMesh(const RenderTerrainMeshData& data, const RenderMeshIndices& indices, oc::string_view memTag);
    const MeshLodParams& getLodParams() const { return m_lodParams; }

    // One node drawing `mesh` with `materialIdx` on `pipeline`, placed by `transform`.
    RenderNode spawnMeshNode(const RenderMesh& mesh, uint16 materialIdx, RendererVKLayout::EPipelineIndex pipeline, const Transform& transform);

    // ---- World tree records (RenderTreeSet for the baked tree pieces) ----
    // One thread at a time, after beginFrame and before present: the "TreeWorld pool" job (joined before present), or main.

    // (Re)sizes the pool and drops every chunk (a size change drains the GPU). ringRadius (chunks) sizes the chunk map.
    void resetTreeRecords(uint64 poolBytes, uint32 ringRadius);

    // A chunk's ground (TREE_RECORD_GROUND_WORDS) and 4-byte records; the handle, or UINT32_MAX (no room).
    uint32 addTreeRecordChunk(glm::ivec2 coord, oc::span<const uint32> ground, oc::span<const uint32> records);
    void removeTreeRecordChunk(uint32 handle);

    // Record types (indexed by the record's type; empty: the volume ignores records), the chunk size, the world seed, and the
    // tree set whose volume types the variants name. Drains the GPU.
    void setTreeRecordTypes(oc::span<const TreeRecordTypeGpu> types, float chunkSize, uint32 worldSeed, const RenderTreeSet& volumeSet);

    // Once per frame: the deferred frees, and the current frame slot's chunk table.
    void updateTreeRecords() { m_treeRecords.update(m_swapChain.getCurrentFrameIndex(), m_frameCounter, m_treeVolume.bakeHoldSince()); }
    TreeRecordStats treeRecordStats() const { return m_treeRecords.stats(); }
    // Resident chunks the world tree set draws itself (main thread, before present); the far voxel trees expand the others.
    void setTreeNearChunks(oc::span<const glm::ivec2> coords);

    // ---- Terrain ----

    void setTerrainParams(float meshRadius, float seaLevel, float temperatureLapseRate = 0.0f) { m_terrain.setParams(meshRadius, temperatureLapseRate, seaLevel); }
    float getTerrainMeshRadius() const { return m_terrain.getMeshRadius(); }
    void setTerrainSplatMaterials(oc::span<const TerrainSplatMaterial> mats, const TerrainSplatCounts& counts); // see TerrainStreamer::registerTerrainTextures
    float giTlasRange() const { return m_giProbePipeline.getTlasRange(); } // metres from sceneFocusOrCamera

    // Terrain VS edge stitching (draw camera, ring bands, quads per side; chunkSize 0 = off) and LOD0's quad size (m). Main thread; the next UBO.
    void setTerrainStitch(float chunkSize, const glm::vec2& drawCamChunks, float fullRes, float lodStep, uint32 maxLod, uint32 lod0Res, float lod0Quad);

    // The model's world scale (metres at its native resolution, not a tweak). A change re-bakes the UBO values that read it.
    void setTerrainCragScale(float scale);

    // The terrain-data map (Procedural's packTerrainDataGpu): TERRAIN_DATA_LAYERS x TERRAIN_DATA_RES^2 RGBA16 texels. height = lo + unorm * scale
    // with heightDecode = (near lo, near scale, far lo, far scale). Cascade i covers cascadeWorldSizes[i] m. Staged: live next frame.
    void setTerrainDataMap(oc::span<const uint16> texels, const glm::vec2& centerXZ, const glm::vec2& cascadeWorldSizes, float seaLevel,
        const glm::vec4& heightDecode);
    void clearTerrainDataMap() { m_terrain.getHeightMap().clear(); } // the fog reverts to the flat height base

    // The faction map: size^2 bytes (size 4096, row-major), 0 = enemy .. 128 = neutral .. 255 = player, over a world-fixed square at originXZ
    // with cellSize m cells. Staged: live next frame. `bytes` is always the WHOLE map; `dirty` = the changed cell rectangle (inclusive) or null
    // for a new map. outsideValue = the byte for land outside the square. curve: the tint curve, applied here (FactionMap.md); when it changes,
    // send a new map with dirty = null (factionMapCurveChanged).
    void setFactionMap(const uint8* bytes, int size, const glm::vec2& originXZ, float cellSize, uint8 outsideValue, const glm::ivec4* dirty, float curve);
    bool factionMapCurveChanged(float curve) const;
    void clearFactionMap() { m_terrain.getFactionMap().clear(); m_terrain.setFactionNight(0.0f); }
    // Night (0 day .. 1 night): land under neutral goes to the enemy side by it. A live UBO value: no upload, no re-bake.
    void setFactionNight(float night) { m_terrain.setFactionNight(night); }

    // ---- Rivers and lakes. Main thread. ----

    // Engine m around the centre view where dense near river cells are built; the light ribbons discard there (river.fs.glsl). 0 = none.
    void setRiverNearCovered(float distance) { m_riverNearCovered = distance; }

    // The inland water map: RIVER_WATER_MAP_DIM^2 surface heights (world Y; RIVER_WATER_NONE = no water) of RIVER_WATER_MAP_TEXEL m from origin.
    // Empty = none. Each frame slot takes it in present.
    void setRiverWaterMap(glm::vec2 origin, oc::span<const float> heights);

    // At most MAX_RIVER_MIST_SOURCES (the rest are dropped).
    void setRiverMistSources(oc::span<const RendererVKLayout::RiverMistSourceGpu> sources);
    void setRiverMistEmitter(uint32 slot) { m_riverMistEmitter = slot; } // Effects/river_mist.pfx; UINT32_MAX = off

    // ---- Ocean ----

    void setOceanParams(const OceanParams& ocean);
    void setOceanWaveTrough(float meters) { m_oceanSimPipeline.setWaveTrough(meters); }
    void setOceanDisplacementExtent(float meters) { m_oceanSimPipeline.setDisplacementExtent(meters); }
    void setCameraWaterSurface(float worldY) { m_oceanSimPipeline.setCameraWaterSurface(worldY); }
    void clearCameraWaterSurface() { m_oceanSimPipeline.clearCameraWaterSurface(); }
    void setOceanSprayEmitter(uint32 slot) { m_oceanSimPipeline.setSprayEmitter(slot); }

    // RGBA16F (Dx, h, Dz, -), outRes^2 per cascade, cascades packed consecutively. ~2 frames old. Copy between beginFrame and present.
    oc::span<const uint16> getOceanDisplacementReadback(uint32& outRes) const;

    // The ocean's world scale (s); the spray emitter's lengths, speeds and accelerations ride it.
    float getOceanWorldScale() const;

    // ---- Procedural grass ----

    // Blade roots, read from the terrain chunks' vertices: one entry per BASE chunk within groundRange(). MAIN THREAD, every frame before
    // present. Valid for ONE frame: no call, no grass.
    void setGrassGround(float chunkSize, uint32 vertexStride, oc::span<const GrassGroundChunk> chunks);
    // The nodes the terrain ray march walks. MAIN THREAD, every frame before present; valid for ONE frame.
    void setTerrainRayNodes(float chunkSize, uint32 lod0Res, oc::span<const TerrainRayNode> nodes);
    // Terrain height under the camera (world Y; NaN = unknown), per frame.
    void setCameraGround(float groundY) { m_cameraGround = groundY; }
    // Climate temperature under the camera (C; NaN = unknown), per frame. Decides snow or rain (getWeatherAtCamera).
    void setCameraTemperature(float temperatureC) { m_cameraTemperature = temperatureC; }

    // ---- Weather (Docs/Context/RendererVK/Snow.md) ----
    // What falls at the camera now, 0..1 each: x = snow, y = rain. Main thread; updated at the begin-frame kick.
    glm::vec2 getWeatherAtCamera() const { return m_weatherAtCamera; }

    float groundRange() const { return glm::max(grassRange(), clutterRange()); } // m the ground chunks must cover: the grass's and the clutter's

    // ---- Ground clutter ----

    // The clutter types and meshes. MAIN THREAD; idles the GPU and re-records. Empty = no clutter.
    void setClutterAssets(oc::span<const RendererVKLayout::ClutterTypeGpu> types, oc::span<const ClutterMesh> meshes);
    // The forest floor map: CLUTTER_FLOOR_DIM^2 rgba8 texels (canopy, trunk, rock, occupied) of CLUTTER_FLOOR_TEXEL m. MAIN THREAD.
    void setClutterFloorMap(glm::vec2 centre, oc::span<const uint32> texels);
    // GROUND COVERS: world XZ rectangles (xy min, zw max) where no grass and no clutter grows - the game's roads and buildings.
    // The clutter's floor map bake reads them (its occupied channel at CLUTTER_FLOOR_COVERED; Grass.md "Roads and buildings"). MAIN THREAD.
    void setGroundCovers(oc::vector<glm::vec4> rects)
    {
        m_groundCovers = oc::make_shared<const oc::vector<glm::vec4>>(oc::move(rects));
        ++m_groundCoversVersion;
    }
    const oc::shared_ptr<const oc::vector<glm::vec4>>& groundCovers() const { return m_groundCovers; } // null = none set
    uint32 groundCoversVersion() const { return m_groundCoversVersion; }
    // The canopy map: a texture (a RenderTexture's index, kept alive by the caller while set) over a square of side `size` (m) around centre (xz).
    // R = tree cover, G = canopy top / CANOPY_MAP_MAX_HEIGHT. Lit surfaces take sky occlusion from it. size 0 = none. MAIN THREAD.
    void setCanopyMap(uint16 textureIdx, glm::vec2 centre, float size)
    {
        m_canopyTex = size > 0.0f ? textureIdx : (uint16)0;
        m_canopyOrigin = centre - 0.5f * size;
        m_canopyInvSize = size > 0.0f ? 1.0f / size : 0.0f;
    }

    // ---- GPU particles and projected decals (the emitters: RenderParticleEmitter) ----

    void setRainOcclusionVolume(const glm::vec3& center, const glm::vec3& halfExtents);
    uint16 loadEffectTexture(const char* filePath, bool sRGB = true);

    // ---- Forcefield bubbles (RenderForceEmitter, RenderForceQuery). The readback is ~2 frames old, between beginFrame and present ----

    void setForceFieldParams(const ForceFieldParams& params);
    void setForceBakeChunks(oc::span<const glm::ivec4> chunks, float sampleY) { m_force.setBakeChunks(chunks, sampleY); }
    RendererVKLayout::ForceBakeReadback getForceBakeReadback() const;

    // ---- UI ----

    void setImGuiDrawData(const void* drawData) { m_imguiPendingDrawData.store(drawData, oc::memory_order_release); }
    // MAIN THREAD, between the widget pass's join and the next UI::update. Uploads the queued font-atlas changes.
    void updateImGuiTextures();
    // Editor previews (frame.target picks the panel's target). Called from the widget pass; `frame` is swapped with the parked one.
    // A frame without a submit draws nothing. 0 until the target has been drawn once; the id never changes after.
    void submitEntityPreview(EntityPreviewFrame& frame);
    uint64 getEntityPreviewTexture(EPreviewTarget target = EPreviewTarget::EntityEditor) const
    {
        return m_previews[(uint32)target].textureId.load(oc::memory_order_acquire);
    }
    static constexpr uint32 ENTITY_PREVIEW_TARGET_SIZE = EntityPreviewPipeline::TARGET_SIZE;

    // ---- VR ----

    bool isVrEnabled() const { return Globals::openXR.isEnabled(); }
    bool isVrStageSpace() const { return Globals::openXR.isStageSpace(); }
    IVrSession* getVrSession() { return Globals::openXR.isEnabled() ? &Globals::openXR : nullptr; }

    // ---- Metrics ----

    uint32 getNumMeshInstances() const { return m_instances.getInstanceCount(); }
    uint32 getNumMeshTypes() const { return m_meshInfos.count(); }    uint32 getNumMaterials() const { return m_materials.count(); }
    // Every live GPU allocation (the Memory panel's VRAM view). The mesh pools are split per memory tag ("MeshVertex/<tag>").
    void forEachGpuAllocation(GpuAllocationVisit visit, void* ctx) const;
    GpuAllocator::MemoryUsage getGpuMemoryUsage() const { return Globals::gpuAllocator.getMemoryUsage(); }
    static void gpuEnumName(GpuEnum kind, uint64 value, char* out, size_t outSize) { GpuAllocator::enumName(kind, value, out, outSize); }

    // ---- Process exit  ----
    // Unloads the run-time driver libraries (NGX / DLSS) before (Linux) glibc's exit handlers destroy them. main() calls it last.
    void releaseDriverLibraries();
};

// ---- Batched submission [Concurrency: LOCK-FREE, one batch per job] ----
// The renderNode pushes of one job, flushed together. MUST flush before present(); the destructor does.
// Holds no pointer to a node and no thread-local state, so a fiber wait inside its life is harmless.
export class RenderBatch final
{
public:
    explicit RenderBatch(Renderer& renderer) : m_renderer(renderer) {}
    ~RenderBatch() { flush(); }
    RenderBatch(const RenderBatch&) = delete;
    RenderBatch& operator=(const RenderBatch&) = delete;

    Renderer& renderer() const { return m_renderer; }
    void push(const RenderNode& node, uint32 passMask);
    void push(const RenderNode& node) { push(node, node.getPassMask()); }
    // The same, with the node's world bounds the caller already computed (the texture streaming's screen size reads them).
    void push(const RenderNode& node, uint32 passMask, const Sphere& worldBounds);
    void flush();

private:
    friend class RendererState;
    static constexpr uint32 MAX_INSTANCES = 128;
    static constexpr uint32 MAX_LOD_NODES = 32;
    static constexpr uint32 MESH_SLOTS = 64; // power of two, open addressing
    static constexpr uint32 MESH_PROBES = 8;
    struct LodNode // a node with a LOD chain: its NodeState bias needs the claimed start
    {
        uint32 transformIdx;
        uint32 stampedPassMask;
        uint32 lodStateBase;
        uint32 firstInstance; // in m_instances
    };

    Renderer& m_renderer;
    uint32 m_numInstances = 0;
    uint32 m_numLodNodes = 0;
    oc::array<uint16, MESH_SLOTS> m_meshKeys{}; // meshIdx + 1 (0 = empty)
    oc::array<uint32, MESH_SLOTS> m_meshCounts;
    oc::array<LodNode, MAX_LOD_NODES> m_lodNodes;
    oc::array<RendererVKLayout::InMeshInstance, MAX_INSTANCES> m_instances;
};

export namespace Globals
{
OC_INIT_SEG(OC_SEG_VK_RENDERER)
    Renderer rendererVK;
} // namespace Globals

// ---- Inline bodies ----

inline void Renderer::addDebugLine(const glm::vec3& a, const glm::vec3& b, uint32 color)
{
    oc::vector<DebugLinePipeline::LineVertex>& verts = m_debugLineVerts.local();
    const ThreadLocalScope tlsPin;
    verts.push_back({ a, color });
    verts.push_back({ b, color });
}

inline glm::vec3 Renderer::sceneFocusOrCamera() const
{
    return m_sceneFocusFrozen ? m_frozenSceneFocus : m_sceneFocusEnabled ? m_sceneFocus : defaultSceneFocus();
}

inline void Renderer::resetTreeRecords(uint64 poolBytes, uint32 ringRadius)
{
    m_treeVolume.invalidate(); // a running bake reads the old chunks
    m_treeRecords.reset(poolBytes, m_frameCounter, ringRadius);
}

inline uint32 Renderer::addTreeRecordChunk(glm::ivec2 coord, oc::span<const uint32> ground, oc::span<const uint32> records)
{
    m_treeSetsChanged = true;
    return m_treeRecords.add(coord, ground, records);
}

inline void Renderer::removeTreeRecordChunk(uint32 handle)
{
    m_treeSetsChanged = true;
    m_treeRecords.remove(handle, m_frameCounter);
}

inline void Renderer::setTreeRecordTypes(oc::span<const TreeRecordTypeGpu> types, float chunkSize, uint32 worldSeed, const RenderTreeSet& volumeSet)
{
    m_treeVolume.invalidate(); // a running bake reads the old types
    m_treeRecords.setTypes(types);
    m_treeRecordChunkSize = chunkSize;
    m_treeRecordSeed = worldSeed;
    m_treeRecordSet = volumeSet.m_setId;
}

inline void Renderer::setTreeNearChunks(oc::span<const glm::ivec2> coords)
{
    m_treeNearChunks.clear();
    for (const glm::ivec2& c : coords)
        m_treeNearChunks.emplace((uint64)(uint32)c.x | ((uint64)(uint32)c.y << 32), (uint8)1);
}

inline void Renderer::setTerrainStitch(float chunkSize, const glm::vec2& drawCamChunks, float fullRes, float lodStep, uint32 maxLod, uint32 lod0Res, float lod0Quad)
{
    m_terrainStitch = glm::vec4(chunkSize, drawCamChunks, (float)lod0Res);
    m_terrainStitchBands = glm::vec4(fullRes, lodStep, (float)maxLod, lod0Quad);
}

inline void Renderer::setTerrainDataMap(oc::span<const uint16> texels, const glm::vec2& centerXZ, const glm::vec2& cascadeWorldSizes, float seaLevel,
    const glm::vec4& heightDecode)
{
    assert(texels.size() == (size_t)RendererVKLayout::TERRAIN_DATA_LAYERS * RendererVKLayout::TERRAIN_DATA_RES * RendererVKLayout::TERRAIN_DATA_RES * 4);
    m_terrain.getHeightMap().upload(oc::span<const uint8>((const uint8*)texels.data(), texels.size_bytes()), centerXZ, cascadeWorldSizes, seaLevel,
        heightDecode);
    m_smokeFogRefill = true; // the smoke clipmap refills its fog from the new ground
}

inline void Renderer::setFactionMap(const uint8* bytes, int size, const glm::vec2& originXZ, float cellSize, uint8 outsideValue, const glm::ivec4* dirty,
    float curve)
{
    assert(size == (int)TerrainResources::FACTION_MAP_RES);
    if (!dirty)
        m_terrain.getFactionMap().requestFullCopies();
    const uint8* lut = m_terrain.factionCurveLut(curve);
    m_terrain.getFactionMap().uploadBytesRect(bytes, dirty ? *dirty : glm::ivec4(0, 0, size - 1, size - 1), originXZ, glm::vec2((float)size * cellSize),
        ((float)lut[outsideValue] - 128.0f) / 127.0f, lut);
}

inline bool Renderer::factionMapCurveChanged(float curve) const
{
    return m_terrain.factionCurveChanged(curve);
}

inline oc::span<const uint16> Renderer::getOceanDisplacementReadback(uint32& outRes) const
{
    outRes = OceanSimulationPipeline::READBACK_RES;
    return m_oceanSimPipeline.getDisplacementReadback(m_swapChain.getCurrentFrameIndex());
}
