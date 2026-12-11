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
import :RendererState; // the state and the private helpers; through it, every partition the API names

import Core.fwd;
#ifndef _MSC_VER
// Linux: InitSeg.h's order as DIRECT imports (a module unit's globals are constructed after those of the units it imports
// directly, so destructed before them): the renderer goes before the device, the GPU allocator, the XR session and the
// instance.
import :Device;
import :Allocator;
import :OpenXRSession;
import :Instance;
#endif

export enum class EValidation { ENABLED, DISABLED };
export enum class EVr { ENABLED, DISABLED };

// THE RENDERER'S API. The value types it takes are in RendererTypes.ixx (Renderer::X), the state and the private helpers in RendererState.ixx. The multi-line
// bodies are below the class.
export OC_FWD_ATTACH class Renderer final : public RendererState
{
public:

    // ---- Lifetime and the window ----

    bool initialize(Window& window, EValidation validation, EVr vr = EVr::DISABLED);
    bool isInitialized() const { return m_initialized; }  // false in headless server mode: anything that may run headless gates on it
    void recreateWindowSurface(Window& window);           // on resize
    void setWindowMinimized(bool minimized);
    bool isVSyncEnabled() const;                          // FIFO present: frames land on whole refresh periods (Time's stable-dt snap relies on it)
    void reloadShaders();
    void setResizeHold(bool hold) { m_resizeHold = hold; } // Mouse grabbing the window to resize, update swapchain on release instead of per-frame

    // ---- The frame, in call order ----

    bool waitFrameSlot(uint64 timeoutNs = UINT64_MAX);                     // the VSync / GPU throttle of the whole loop (Time::beginFrame)
    CullView setFrameView(const Camera& camera, const Rect& viewportRect); // the spatial cull's view of this frame; before kickBeginFrameJob
    void kickBeginFrameJob(); // The frame's setup pass, as a job. VR defers instead: the join runs it on main
    void joinBeginFrameJob();
    void kickGridBuilds(); // after the frame's LAST light add and the force update
    void present();
    void requestScreenshot(oc::string path) { m_screenshotPath = oc::move(path); } // Main thread. The NEXT frame is written to path as .png

    // ---- Per-frame submission [Concurrency: LOCK-FREE]: from any job, between beginFrame and present. ----

    // One node on its own. A job that pushes many nodes uses a RenderBatch (below): one claim and one copy for all of them.
    void renderNode(const RenderNode& node, uint32 passMask);
    void renderNode(const RenderNode& node) { renderNode(node, node.getPassMask()); }
    // A PointLight / SpotLight / AreaLight / BeamLight (Light.ixx). airColumn false = a beam with no glow in the air.
    void addLightInfo(const RendererVKLayout::LightInfo& light, bool airColumn = true);
    // A beam's glow in the air ALONE: no light on surfaces, not in the light grid (a column kilometres tall: the light
    // grid holds every 32 m grid in a light's range, so a long beam with a wide range costs it gigabytes).
    void addBeamColumn(const RendererVKLayout::LightInfo& beam);
    // A beam's glow in the air as a CARD (a BeamLight; no light on surfaces): the same glow as a column, drawn on a
    // camera-facing quad around the beam, so it costs the pixels it covers, not the whole screen (BeamCardPipeline).
    // Any thread, after beginFrame; the first BeamCardPipeline::MAX_CARDS (256) of a frame, the rest are dropped.
    void addBeamCard(const RendererVKLayout::LightInfo& beam);
    void addFogVolume(const RendererVKLayout::FogVolumeInfo& fogVolume);
    // A BODY THAT MOVES THROUGH THE AIR AND THE WATER this frame: ONE call per body per frame feeds both simulations.
    //  - THE SMOKE (Smoke.md "The disturbers"): the air inside the body's sphere takes its velocity by `air`. The
    //    MAX_SMOKE_DISTURBERS (32) nearest the scene focus inside the smoke clipmap.
    //  - THE WATER (Ocean.md "The wake field"), where `waterSurface` is set: the body pushes its volume under the surface
    //    aside (the waves, the foam) and presses the surface down by `press`. The MAX_WAKE_STAMPS (512) largest inside
    //    the wake's windows.
    // Any thread, at any time between two presents; the first MAX_DISTURBERS (1024), the rest are dropped.
    void addDisturber(const RendererVKLayout::Disturber& body);
    // A ONE-SHOT SPLASH in the water at `position` (on the surface): a dent of `radius`, `depth` deep, that goes out as
    // rings. ONE call, not per frame. Any thread; it counts as a disturber of the frame.
    void addWaterSplash(const glm::vec3& position, float radius, float depth);
    // A PLACE THAT MAKES SMOKE this frame (per frame, like a disturber; any thread after beginFrame; the first
    // MAX_SMOKE_SOURCES): a sphere that adds `rate` density and `heat` temperature per second to the smoke clipmap
    // ("Smoke/Clipmap"; nothing outside its coarsest cascade). The heat makes the smoke rise.
    void addSmokeSource(const glm::vec3& position, float radius, float rate, float heat);
    // A BLAST in the smoke clipmap (an explosion): ONE call, not per frame. Over `duration` (s, the sim clock) the air at
    // `position` expands: the smoke and the ground fog within about `radius` (m) thin and go outward, around the terrain.
    // Any thread; at most MAX_SMOKE_BLASTS (8) at a time, the rest are dropped.
    void addSmokeBlast(const glm::vec3& position, float radius, float duration = 0.3f);
    void addDecal(const RendererVKLayout::DecalInfo& decal);
    // THE SNOW'S TRACKS (Snow.md "The deformation"): a foot (a ball of `radius` whose BOTTOM moved from `fromFeet` to
    // `toFeet` this frame) or an impact's CRATER (a bowl of `radius`, at most `depth` deep). Presses the snow where it lies
    // and the feet reach it; dropped while the tracks are off, far from the camera, or past the frame's 4096. Any thread,
    // AFTER beginFrame (its job resets the frame's list: a call before joinBeginFrameJob is lost).
    void addSnowTrack(const glm::vec3& fromFeet, const glm::vec3& toFeet, float radius);
    void addSnowCrater(const glm::vec3& centre, float radius, float depth);
    // THE SITE MAP's tops over a world rectangle changed (Snow.md "The invalidation"): a structure was built, moved or
    // destroyed. hide: the tops may be gone - the snow caps there go at once. The texels are traced again on the next ticks
    // that see them. Any thread.
    void invalidateSnowSite(const glm::vec2& minXZ, const glm::vec2& maxXZ, bool hide);
    void addDebugLine(const glm::vec3& a, const glm::vec3& b, uint32 color); // per-worker staging, merged in present

    // ----  The world focus point every distance-based falloff measures from ----

    void setSceneFocus(const glm::vec3& worldPos) { m_sceneFocus = worldPos; m_sceneFocusEnabled = true; }
    void clearSceneFocus() { m_sceneFocusEnabled = false; }

    // The SURFACE height (ground or water) under the camera, set each frame
    void setFocusGround(float surfaceHeight) { m_focusGround = surfaceHeight; m_haveFocusGround = true; }
    void clearFocusGround() { m_haveFocusGround = false; }
    glm::vec3 sceneFocusOrCamera() const;
    const glm::vec3& cameraPos() const { return m_cameraPos; }              // valid after joinBeginFrameJob
    const glm::mat4& getCenterViewProj() const { return m_centerViewProj; } // what the GPU cull used (VR: the two-eye union), for CPU occlusion rasterization

    // ---- Global rendering parameters ----
    // A code write into a lockable setting re-bakes (m_uboLocksDirty), like a tweak change.

    void setSunLight(const glm::vec3& direction, const glm::vec3& color, float intensity);
    void setAmbientLight(const glm::vec3& color, float intensity);
    void setSkyRadiance(const glm::vec3& color, float intensity);
    void setSkyParams(const SkyParams& sky);
    const SkyParams& getSkyParams() const { return m_skyParams; }
    const WindParams& getWindParams() const { return m_windParams; } // THE wind ("Sky/Wind"): the ocean reads it (x its speed scale), the rest through the UBO
    void setFogParams(const FogParams& fog);
    void setPostParams(const PostParams& post);
    void setShadowParams(const ShadowParams& params);
    const ShadowParams& shadowParams() const { return m_shadowParams; }
    void setCloudsSuppressed(bool suppressed) { m_cloudsSuppressed = suppressed; } // the game: clouds off, the "Sky/Clouds/Enabled" tweak untouched

    // ---- Single meshes, No ObjectContainer (see RenderMesh; their materials: RenderMaterial). MAIN THREAD ----

    // `memTag` (every create below): who owns the data in the VRAM view - the vertex / index pools show one box per name ("Trees/Oak/Bark", "Terrain"; '/'
    // nests). Interned per call (a mutex): fine per asset, not per frame.

    // Uploads + one MeshInfo (and its BLAS); invalid when empty. `raytraced` false: NO BLAS - any instance of it is inactive in the TLAS (no RT shadows / GI /
    // RTAO / reflections hit it); for meshes RT never needs to see.
    RenderMesh createMesh(const RenderMeshData& data, oc::string_view memTag, bool raytraced = true);

    // The same with LOD LEVELS (level 0 first, at most MAX_MESH_LODS; the levels end at the first empty one): one MeshInfo per level, and with 2+ levels the
    // GPU LOD chain over them - spawnMeshNode places level 0 and the cull picks each instance's level. `errors` = each level's geometric deviation in
    // mesh-local units (0 for level 0; the screen-space-error selector).
    RenderMesh createMesh(oc::span<const RenderMeshData* const> levels, oc::span<const float> errors, oc::string_view memTag, bool raytraced = true);

    // A terrain node: compact TerrainVertex data over a SHARED index range (one MeshInfo + its BLAS, no LOD chain). Draw it on TerrainLit only: the other
    // pipelines read MeshVertex. `indices` outlives the mesh.
    RenderMeshIndices createMeshIndices(oc::span<const RendererVKLayout::MeshIndex> indices, oc::string_view memTag);
    // The terrain nodes' coarser index ranges for the sun shadow pass, over every 2nd and every 4th vertex ("Shadows/Terrain half-res from (m)"). Main thread.
    void setTerrainShadowIndices(const RenderMeshIndices& half, const RenderMeshIndices& quarter);
    RenderMesh createTerrainMesh(const RenderTerrainMeshData& data, const RenderMeshIndices& indices, oc::string_view memTag);
    const MeshLodParams& getLodParams() const { return m_lodParams; } // the "LOD" settings the chains are generated and picked with

    // One node drawing `mesh` with `materialIdx` on `pipeline`, placed by `transform` (a shared identity instance offset: the mesh is its own root).
    RenderNode spawnMeshNode(const RenderMesh& mesh, uint16 materialIdx, RendererVKLayout::EPipelineIndex pipeline, const Transform& transform);

    // ---- World tree records ----
    // (The procedural tree pieces themselves: RenderTreeSet.)
    // TreeRecordPool; Procedural TreeWorld. One thread at a time, after beginFrame and before present: TreeWorld's "TreeWorld pool" job (joined before
    // present), or main.

    // (Re)sizes the pool and drops every chunk (a size change drains the GPU). ringRadius (chunks) sizes the chunk map.
    void resetTreeRecords(uint64 poolBytes, uint32 ringRadius);

    // A chunk's ground (TREE_RECORD_GROUND_WORDS) and 4-byte records; the handle, or UINT32_MAX (no room). The far volume re-bakes (throttled).
    uint32 addTreeRecordChunk(glm::ivec2 coord, oc::span<const uint32> ground, oc::span<const uint32> records);
    void removeTreeRecordChunk(uint32 handle);

    // The record types (indexed by the record's type; empty: the volume ignores the records) and what expanding a record needs: the chunk size, the world seed,
    // and the tree set whose volume types the variants name (Procedural's world set). The far volume then takes EVERY tree from the records and none from that
    // set. Drains the GPU.
    void setTreeRecordTypes(oc::span<const TreeRecordTypeGpu> types, float chunkSize, uint32 worldSeed, const RenderTreeSet& volumeSet);

    // Once per frame: the deferred frees, and the current frame slot's chunk table.
    void updateTreeRecords() { m_treeRecords.update(m_swapChain.getCurrentFrameIndex(), m_frameCounter, m_treeVolume.bakeHoldSince()); }
    TreeRecordStats treeRecordStats() const { return m_treeRecords.stats(); }
    // The record chunks the world set draws itself (Procedural TreeSystem, every frame; main thread, before present): the far voxel
    // trees ("Trees/Voxel far trees") expand every OTHER resident record chunk.
    void setTreeNearChunks(oc::span<const glm::ivec2> coords);

    // ---- Terrain ----

    void setTerrainParams(float meshRadius, float seaLevel, float temperatureLapseRate = 0.0f) { m_terrain.setParams(meshRadius, temperatureLapseRate, seaLevel); }
    float getTerrainMeshRadius() const { return m_terrain.getMeshRadius(); }
    void setTerrainSplatMaterials(oc::span<const TerrainSplatMaterial> mats, const TerrainSplatCounts& counts); // see TerrainStreamer::registerTerrainTextures
    float giTlasRange() const { return m_giProbePipeline.getTlasRange(); } // metres from sceneFocusOrCamera

    // The terrain VS's EDGE STITCHING (its draw camera, ring bands and the nodes' quads per side; chunkSize 0 = off) and LOD0's quad size (m), for the vertices'
    // X/Z. Main thread, read by the next frame's UBO.
    void setTerrainStitch(float chunkSize, const glm::vec2& drawCamChunks, float fullRes, float lodStep, uint32 maxLod, uint32 lod0Res, float lod0Quad);

    // V3's world scale (the loaded model's native resolution - not a tweak): the crag thresholds and the crag wander ("Terrain/Textures") are metres at the
    // model's true scale. A change re-bakes the UBO values that read it.
    void setTerrainCragScale(float scale);

    // THE TERRAIN-DATA MAP: TERRAIN_DATA_LAYERS layers of TERRAIN_DATA_RES^2 RGBA16 UNORM texels (Procedural's packTerrainDataGpu: near, far, climate),
    // with heightDecode = (near lo, near scale, far lo, far scale): a height = lo + unorm * scale. Cascade i covers cascadeWorldSizes[i] m. Read
    // through terrain_height.inc.glsl. Staged ping-pong: live next frame, no GPU sync and no re-record.
    void setTerrainDataMap(oc::span<const uint16> texels, const glm::vec2& centerXZ, const glm::vec2& cascadeWorldSizes, float seaLevel,
        const glm::vec4& heightDecode);
    void clearTerrainDataMap() { m_terrain.getHeightMap().clear(); } // the fog reverts to the flat height base

    // THE FACTION MAP (the game's faction layer, for the look): size^2 bytes (size = 4096, row-major, z rows of x), 0 = fully the enemy's .. 128 = neutral ..
    // 255 = fully the players', over a world-FIXED square whose min corner is originXZ and whose cells are cellSize m. Staged ping-pong like the terrain-data
    // map: live next frame, no GPU sync and no re-record. The terrain ground reads it (terrain_faction.inc.glsl, "Game/Faction" tweaks).
    // `bytes` is always the WHOLE map; dirty = the cell rectangle (x0, z0, x1, z1, inclusive) that changed since the last call - only that reaches the
    // GPU - or null for a new map (all of it is sent). outsideValue = the byte the land outside the square counts as (the map's start value).
    // THE TINT CURVE ("Game/Faction" "Tint curve") is applied HERE, to the bytes on their way to the GPU (a 256-entry table: the side's strength raised to
    // the curve's power), so no shader pays for it. A curve change makes the next call a new map: pass dirty = null then (factionMapCurveChanged()).
    void setFactionMap(const uint8* bytes, int size, const glm::vec2& originXZ, float cellSize, uint8 outsideValue, const glm::ivec4* dirty, float curve);
    bool factionMapCurveChanged(float curve) const; // curve is not the last setFactionMap's: the caller sends the whole map again
    void clearFactionMap() { m_terrain.getFactionMap().clear(); m_terrain.setFactionNight(0.0f); }
    // THE NIGHT (0 = day .. 1 = night): all land UNDER neutral (a byte < 128, the land outside the square too) goes to the full enemy side by it; land at
    // neutral or over keeps its value. A live UBO value (u_terrain_factionNight): no upload, no re-bake.
    void setFactionNight(float night) { m_terrain.setFactionNight(night); }

    // ---- Rivers and lakes,  Main thread. ----

    // The river water's NEAR COVERAGE: engine m around the centre view inside which every dense near cell is built - the light ribbons discard their fragments
    // there (river.fs.glsl), so the dense waves are the only surface. 0 = none. Read by the next frame's UBO.
    void setRiverNearCovered(float distance) { m_riverNearCovered = distance; }

    // THE INLAND WATER MAP (RendererVKLayout::RiverWaterMapGpu): RIVER_WATER_MAP_DIM^2 water surface heights (world Y, RIVER_WATER_NONE = no inland water) of
    // RIVER_WATER_MAP_TEXEL m from `origin` (texel (0, 0)'s min corner); empty = none. The volumetric fog's underwater boundary over rivers and lakes. Each
    // frame slot takes it in present.
    void setRiverWaterMap(glm::vec2 origin, oc::span<const float> heights);

    // THE RIVER MIST SOURCES: at most MAX_RIVER_MIST_SOURCES (the rest are dropped).
    void setRiverMistSources(oc::span<const RendererVKLayout::RiverMistSourceGpu> sources);
    void setRiverMistEmitter(uint32 slot) { m_riverMistEmitter = slot; } // the mist's emitter (Effects/river_mist.pfx; UINT32_MAX = off)

    // ---- Ocean ----

    void setOceanParams(const OceanParams& ocean);
    void setOceanWaveTrough(float meters) { m_oceanSimPipeline.setWaveTrough(meters); }
    void setOceanDisplacementExtent(float meters) { m_oceanSimPipeline.setDisplacementExtent(meters); }
    void setCameraWaterSurface(float worldY) { m_oceanSimPipeline.setCameraWaterSurface(worldY); }
    void clearCameraWaterSurface() { m_oceanSimPipeline.clearCameraWaterSurface(); }
    void setOceanSprayEmitter(uint32 slot) { m_oceanSimPipeline.setSprayEmitter(slot); }

    // RGBA16F (Dx, h, Dz, -), outRes^2 per cascade, cascades packed consecutively. ~2 frames old. Copy between beginFrame and present.
    oc::span<const uint16> getOceanDisplacementReadback(uint32& outRes) const;

    // "Ocean/World scale" (s), from the "Ocean" settings (the value the pushed OceanParams carries): the spray emitter's lengths / speeds / accelerations ride it.
    float getOceanWorldScale() const;

    // ---- Procedural grass ----

    // The blades stand on the terrain MESH: their roots are read from the chunks' own vertices. One entry per BASE chunk coordinate, all within groundRange()
    // of the camera. MAIN THREAD, every frame before present (Procedural TerrainStreamer::update). Valid for ONE frame: a frame without a call draws no grass
    // (a disabled terrain, or freed chunks, can never be read).
    void setGrassGround(float chunkSize, uint32 vertexStride, oc::span<const GrassGroundChunk> chunks);
    // The terrain RAY MARCH walks these (terrain_ray.inc.glsl): every drawn node. MAIN THREAD, every frame before present (TerrainStreamer::update). Valid for ONE
    // frame, like the grass's: a frame without a call marches nothing.
    void setTerrainRayNodes(float chunkSize, uint32 lod0Res, oc::span<const TerrainRayNode> nodes);
    // The terrain height right under the camera (world Y; NaN = unknown), per frame: the near grass cascade's placement and the far-tree volume's cell layout.
    void setCameraGround(float groundY) { m_cameraGround = groundY; }
    // The climate's temperature at the ground under the camera (C; NaN = unknown), per frame: whether the weather falls as
    // snow or rain where the camera is (getWeatherAtCamera).
    void setCameraTemperature(float temperatureC) { m_cameraTemperature = temperatureC; }

    // ---- Weather ("Weather"; Docs/Context/RendererVK/Snow.md) ----
    // What falls at the camera now, 0..1 each: x = snow, y = rain (the precipitation split by the air temperature there).
    // The particle system's weather volumes follow it. Main thread; updated at the begin-frame kick.
    glm::vec2 getWeatherAtCamera() const { return m_weatherAtCamera; }

    float groundRange() const { return glm::max(grassRange(), clutterRange()); } // m the ground chunks must cover: the grass's and the clutter's

    // ---- Ground clutter ----

    // The clutter types and their meshes. MAIN THREAD; idles the GPU and re-records. Empty = no clutter.
    void setClutterAssets(oc::span<const RendererVKLayout::ClutterTypeGpu> types, oc::span<const ClutterMesh> meshes);
    // THE FOREST FLOOR MAP: CLUTTER_FLOOR_DIM^2 rgba8 texels (canopy, trunk, rock, occupied) of CLUTTER_FLOOR_TEXEL m. MAIN THREAD;
    void setClutterFloorMap(glm::vec2 centre, oc::span<const uint32> texels);
    // THE CANOPY MAP: the caller's texture (a RenderTexture's index, kept alive by the caller while set) over the square of
    // side `size` (m) around `centre` (xz): R = the tree cover above the ground (blurred), G = the canopy's top over the
    // ground / CANOPY_MAP_MAX_HEIGHT. Every lit surface takes its sky occlusion from it ("Trees/Canopy sky occlusion";
    // canopy_occlusion.inc.glsl). size 0 = none. MAIN THREAD.
    void setCanopyMap(uint16 textureIdx, glm::vec2 centre, float size)
    {
        m_canopyTex = size > 0.0f ? textureIdx : (uint16)0;
        m_canopyOrigin = centre - 0.5f * size;
        m_canopyInvSize = size > 0.0f ? 1.0f / size : 0.0f;
    }

    // ---- GPU particles and projected decals (the emitters: RenderParticleEmitter) ----

    void setRainOcclusionVolume(const glm::vec3& center, const glm::vec3& halfExtents);
    uint16 loadEffectTexture(const char* filePath, bool sRGB = true);

    // ---- Forcefield bubbles (the emitters and queries: RenderForceEmitter, RenderForceQuery). The readback is ~2 frames old, between beginFrame and present ----

    void setForceFieldParams(const ForceFieldParams& params);
    void setForceBakeChunks(oc::span<const glm::ivec4> chunks, float sampleY) { m_force.setBakeChunks(chunks, sampleY); }
    RendererVKLayout::ForceBakeReadback getForceBakeReadback() const;

    // ---- UI ----

    void setImGuiDrawData(const void* drawData) { m_imguiPendingDrawData.store(drawData, oc::memory_order_release); }
    // MAIN THREAD, between the widget pass's join and the next UI::update. Uploads the queued font-atlas changes
    void updateImGuiTextures();
    // The editor previews (frame.target picks the panel's own target). From the widget pass: `frame` is swapped with the parked one, so its vectors keep a
    // capacity. A frame without a submit draws nothing, so a hidden panel costs nothing. 0 until the target has been drawn once; the id never changes after.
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
    // Every live GPU allocation (the Memory panel's VRAM view, --vram-dump). The mesh pools ("MeshVertex", "MeshIndex", "MeshSkinning") are SPLIT: one entry
    // per memory tag ("MeshVertex/<tag>", its bytes) + "<pool>/<free>", in place of the one buffer - the bytes add up to it.
    void forEachGpuAllocation(GpuAllocationVisit visit, void* ctx) const;
    GpuAllocator::MemoryUsage getGpuMemoryUsage() const { return Globals::gpuAllocator.getMemoryUsage(); }
    static void gpuEnumName(GpuEnum kind, uint64 value, char* out, size_t outSize) { GpuAllocator::enumName(kind, value, out, outSize); }

#ifndef _MSC_VER
    // ---- Process exit (Linux) ----
    // Shuts down the driver libraries loaded at run time (NGX / DLSS) while they are whole: they register their statics
    // after every global, so glibc's exit handlers destroy them before ~Device could. main() calls it last.
    void releaseDriverLibraries();
#endif
};

// ---- Batched submission [Concurrency: LOCK-FREE, one batch per job] ----
// The renderNode pushes of ONE job, handed over together: one instance claim and one instance copy per flush instead of one per node, and one per-mesh
// count add per distinct mesh instead of one per node. The per-node work (the streaming notes, the transform upload, the pass mask) still runs at the push.
// Holds no pointer to a node (a node may die after its push) and no thread-local state, so a fiber wait inside its life is harmless. It MUST flush
// before present(): the destructor does. A node with more instances than the batch holds is pushed on its own.
export OC_FWD_ATTACH class RenderBatch final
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
    static constexpr uint32 MESH_SLOTS = 64; // the per-mesh count table: power of two, open addressing
    static constexpr uint32 MESH_PROBES = 8; // past it, the mesh counts straight into the stream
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

OC_FWD_ATTACH_BEGIN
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
    m_smokeFogRefill = true; // the ground fog's map settles on the new ground: the smoke clipmap takes its fog again
}

inline void Renderer::setFactionMap(const uint8* bytes, int size, const glm::vec2& originXZ, float cellSize, uint8 outsideValue, const glm::ivec4* dirty,
    float curve)
{
    assert(size == (int)TerrainResources::FACTION_MAP_RES);
    if (!dirty)
        m_terrain.getFactionMap().requestFullCopies();
    const uint8* lut = m_terrain.factionCurveLut(curve);
    // The user value carried with the flip: the side (-1 .. 1) of the land outside the square, through the same curve.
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
OC_FWD_ATTACH_END
