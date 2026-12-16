export module Procedural:TerrainStreamer;

import Core;
import Core.glm;
import Core.Camera;
import Core.Transform;

import RendererVK;
import Spatial;
import Threading;
import File;
import Settings;

import :TerrainSampler;
import :TerrainGenerator;
import :TerrainChunk;
import :HeightMapBaker;
import :OceanGenerator;
import :RiverSystem;
#ifndef _MSC_VER
import :GeneratorV3; // Linux teardown: Globals::terrain dies before the diffusion runtime
#endif

export namespace Procedural
{
	// Render-only procedural terrain: a quadtree of nodes around the camera, generated on workers, pushed to the renderer each frame.
	class TerrainStreamer
	{
	public:
		TerrainStreamer() = default;
		~TerrainStreamer();
		TerrainStreamer(const TerrainStreamer&) = delete;
		TerrainStreamer& operator=(const TerrainStreamer&) = delete;

		void initialize();                                     // attaches the settings listeners + builds the maps
		void update(Renderer& renderer, const Camera& camera); // per-frame: stream, drain, evict (call after beginFrame)
		// Per-frame, after update() and ocean.update(). One walk of the visible hand-over pushes every node with its pass mask.
		// Runs with the terrain disabled too.
		void render(Renderer& renderer, OceanGenerator& ocean);

		// Vegetation stored in the chunks (TreeSystem's trees and bushes), drawn by render()'s walk with the chunk. Main thread.
		struct VegetationDraw { uint32 chunk; uint32 passMask; };
		void setVegetation(oc::function<int32(glm::ivec2)> lookup, oc::function<void(oc::span<const VegetationDraw>)> sink, uint32 numChunks);
		// Re-stamps one coordinate's residents. Main thread, without joining the walk.
		void restampVegetation(glm::ivec2 coord);
		// This frame's render() routes the vegetation (the terrain draws its chunks): its owner submits nothing else.
		bool vegetationRouted() const { return m_vegRouted; }

		// Node hook, called on the pump job after a node is generated. Main thread to set; empty = none.
		void setNodeHook(oc::function<void(const TerrainNodeSamples&)> hook);
		// True when a node over `coord` was generated from `maps`, or its hook call is under way. Any thread.
		bool nodeGenerated(int32 x, int32 z, const ITerrainSampler* maps) const;
		// No generation pump is running: no node hook call is coming until the ring moves or a node is re-requested.
		bool pumpIdle() const { return m_numPumps.load(oc::memory_order_acquire) == 0; }
		// Joins the render-push job (called before Renderer::present).
		void joinRender();
		// Chunk mesh upload job, kicked after present and joined before the next frame's kicks.
		void kickUploads(Renderer& renderer);
		void joinUploads();

		// The live height/climate field. nullptr while terrain is disabled. Thread-safe.
		oc::shared_ptr<const ITerrainSampler> activeClimateMaps() { return m_settings.enabled ? currentMaps() : nullptr; }
		// The ocean-reach rule baked into the terrain-data map, shared so the two cannot drift apart. nullptr = off.
		const WaterReach* activeWaterReach() const { return m_settings.waterReachEnabled ? &m_settings.waterReach : nullptr; }
		// The flow-direction rule, shared with the ocean's shore map. nullptr = flow bits carry only authored directions.
		const FlowField* activeFlowField() const { return m_settings.flowFieldEnabled ? &m_settings.flowField : nullptr; }
		// Offshore heading for the baked flow, pushed in by the app each frame.
		void setFlowWindAngle(float radians) { m_settings.flowField.windAngle = radians; }
		// The sea level datum (the ocean floats on it). Valid even while terrain is disabled.
		float seaLevel() const { return m_settings.seaLevel; }
		// CPU copy of the active terrain-data bake. nullptr until a bake ships. A re-bake swaps in a new object.
		oc::shared_ptr<const BakedTerrainData> activeTerrainData() const { return m_terrainMapData; }
		// Surface height at (x, z) from that CPU copy. False without a bake. Main thread.
		bool surfaceHeightAt(float x, float z, float& outHeight) const;
		// The rivers' and lakes' calm water surface world Y round the camera, -FLT_MAX where none (RiverSystem's
		// sampleWaterHeight): the App folds it into the buoyancy with the ocean's. Worker-safe on the entity pass.
		float sampleInlandWaterHeight(float x, float z) const { return m_rivers.sampleWaterHeight(x, z); }
		bool hasInlandWater() const { return m_rivers.hasWater(); }

		// Streaming progress for the lobby's seeding bar. Main thread.
		struct StreamStatus
		{
			bool enabled = false;
			bool modelsReady = false;  // V3 models loaded (false while loading; see failed)
			bool failed = false;       // the model load failed: the world stays empty
			uint32 resident = 0;       // chunks live in the renderer
			uint32 pending = 0;        // chunks requested, generating or waiting for upload
			bool mapShipped = false;   // the terrain-data map (climate, water reach) is live
			bool settled() const { return enabled && modelsReady && pending == 0 && resident > 0 && mapShipped; }
			float progress() const { return resident + pending == 0 ? 0.0f : (float)resident / (float)(resident + pending); }
		};
		StreamStatus streamStatus() const;
		// The V3 world scale ("Terrain/V3/Meters per pixel").
		float v3MetersPerPixel() const { return m_settings.v3MetersPerPixel; }
		// Ring radius (chunks) and chunk size (m).
		int ringRadius() const { return m_settings.ringRadius; }
		int chunkSize() const { return m_settings.chunkSize; }
		// Generated bounds: while set, the ring never requests a chunk outside them. Main thread; rebuilds the maps.
		void setGeneratedBounds(bool bounded, glm::vec2 boundsMin, glm::vec2 boundsMax)
		{
			m_bounded = bounded;
			m_boundsMin = boundsMin;
			m_boundsMax = boundsMax;
			m_configDirty = true;
		}
		// False when unbounded (outMin / outMax untouched).
		bool generatedBounds(glm::vec2& outMin, glm::vec2& outMax) const
		{
			outMin = m_boundsMin;
			outMax = m_boundsMax;
			return m_bounded;
		}

	private:
		// The quadtree's LOD rule: a node (lod, coord) covers 2^lod x 2^lod base chunks. See CONTEXT.md.
		struct Ring
		{
			glm::vec2 cam{ 0.0f };     // snapped camera, base-chunk units (a quarter-chunk lattice)
			glm::ivec2 camChunk{ 0 };  // the camera's base chunk
			int R = -1;                // the ring's Chebyshev radius in base chunks (-1: none yet)
			float fullRes = 0.0f, lodStep = 1.0f;
			uint32 maxLod = 0;
			bool valid = false;
			bool operator==(const Ring&) const = default;
			uint32 leafLodAt(glm::ivec2 base) const;               // MIRRORED by the terrain VS (terrainLeafLod)
			bool touches(glm::ivec2 coord, uint32 lod) const;      // the node overlaps the ring's base chunks
			bool isLeaf(glm::ivec2 coord, uint32 lod) const { return leafLodAt(coord * (1 << lod)) == lod; }
			float edgeDist(glm::ivec2 coord, uint32 lod) const;    // camera -> the node's footprint (Chebyshev, base chunks)
		};
		struct Request
		{
			uint64 key = 0;
			uint32 generation = 0;
			ChunkParams params;
			oc::shared_ptr<const ITerrainSampler> maps;
		};

		struct Result
		{
			uint64 key = 0;
			uint32 generation = 0;
			glm::ivec2 coord{ 0, 0 };
			uint32 lod = 0;
			// Built in the pump job. Empty = dropped; update re-requests it if still wanted.
			TerrainChunkMesh mesh;
		};

		// Heap-held: the SpatialIndex keeps its address as userData.
		struct Resident
		{
			RenderMesh mesh;           // declared first -> destroyed AFTER the node that draws it
			glm::ivec2 coord{ 0, 0 };  // at its lod
			uint32 lod = 0;
			// Vegetation index per base chunk (-1 = none). Atomic: restampVegetation writes on main while the walk reads.
			oc::unique_ptr<oc::atomic<int32>[]> vegetation;
			oc::atomic<uint32> vegetationCount{ 0 };
			RenderNode node;
			SpatialEntry spatialEntry; // culling registration (SpatialLayer_Terrain, static; userData = this). Invalid = HELD
			uint32 registeredAt = 0;   // Spatial visibleCollectGeneration at registration: a Main stamp since = it was culled
			glm::ivec2 firstBase() const { return coord * (1 << lod); }
		};

		void pumpJob();                 // self-continuing Low-priority generation job
		void kickPump(size_t numNew);  // top pumps up to min(cap, new work) after appending requests
		// Disabled path: runs the enable-to-disable transition, then drains in-flight work until m_disabledIdle parks update().
		void updateDisabled(Renderer& renderer, const Camera& camera);
		void rebuildMaps();                             // (re)builds the active generator from the tweak-backed config
		void clearResidents();
		// Pushes the crag scale each frame, and registers the texture set once the background DDS bake finishes.
		void updateTerrainTextures(Renderer& renderer);
		void registerTerrainTextures(Renderer& renderer); // one-shot, from updateTerrainTextures
		oc::shared_ptr<const ITerrainSampler> currentMaps();
		// Bakes/refreshes the terrain-data map around the camera. maps == nullptr clears it.
		void updateTerrainDataMap(Renderer& renderer, const Camera& camera, const oc::shared_ptr<const ITerrainSampler>& maps, float farRange);

		// --- The "Terrain*" tweaks (Settings.Terrain; source of truth: the generator/ChunkParams are built from these) ---
		TerrainSettings& m_settings = Globals::settings.terrain;
		// See setGeneratedBounds. Not tweaks: the session sets them with the seeded world.
		bool m_bounded = false;
		glm::vec2 m_boundsMin = glm::vec2(0.0f);
		glm::vec2 m_boundsMax = glm::vec2(0.0f);

		// --- The Terrain Diffusion generator (V3). Chunks are not built until its models are loaded: a flat world would be cached.
		bool m_v3AwaitingModels = false;
		bool m_v3AutoLoadModels = false;   // the seed had no full tiles on disk: load the models with "Load models" off (rebuildMaps)
		uint64 m_v3TileFolderKey = ~0ull;  // the seed + precision that decision was made for
		double m_v3LastStatusLog = 0.0; // rate-limits the download/load progress log

		bool m_configDirty = false; // set by the settings listeners (initialize); consumed at the top of update()
		bool m_disabledIdle = false; // disabled AND fully drained: update() is a branch and a return

		// --- Shared terrain-data map (fog terrain-following + regional thickness, ocean shore fallback,
		// terrain coloring; height / water level / fog|falloff|temp|hum / altitude per texel) ---
		// The bake's config (enabled, ranges, the ocean reach and flow-direction rules) is in m_settings. Ocean reach:
		// how close real ocean must be for water here to still be the sea (see applyWaterReach). Flow direction: which
		// way the water moves per texel - the wave-travel field at the coast (see applyFlowField).
		HeightMapBaker m_terrainMapBaker;
		bool  m_terrainMapUploaded = false;    // a map is live in the renderer (cleared on disable)
		oc::shared_ptr<const BakedTerrainData> m_terrainMapData; // CPU copy of the active bake (activeTerrainData)

		// --- Terrain splat textures: source images baked to BC .dds (Assets/Local/TerrainTex) on a
		// background thread at startup (skipped when the cache is fresh), then registered once ---
		JobCounter        m_texBakeCounter;         // one Low job (internally a parallelFor over conversions)
		bool              m_texBakeKicked = false;  // submitted once, and only while the terrain is enabled
		void kickTexBake();
		oc::atomic<bool> m_texBakeStop{ false };
		oc::atomic<bool> m_texBakeDone{ false };
		bool              m_texSetRegistered = false;

		// --- Threading: up to "Gen jobs" Low pump jobs. A pump leaving decrements m_numPumps BEFORE its empty-recheck, and every append
		// is followed by kickPump, so requests never strand. ---
		oc::atomic<int32>      m_numPumps{ 0 };
		JobCounter              m_pumpCounter;
		mutable std::mutex      m_mutex;
		// The node hook (a pump copies the pointer at dequeue) and the base chunks generated per node (nodeGenerated).
		oc::shared_ptr<const oc::function<void(const TerrainNodeSamples&)>> m_nodeHook;
		oc::unordered_set<uint64> m_nodeGenerated;
		glm::ivec2 m_nodeGeneratedCam{ INT32_MAX };
		// An unordered pool: each dequeue takes the request nearest the camera at that moment. Not FIFO.
		oc::deque<Request>     m_requests;
		// The ring the worker judges queued requests against (guarded by m_mutex).
		Ring m_pumpRing;
		oc::vector<Result>     m_results;      // filled by worker, drained on the main thread
		oc::vector<Result>     m_readyBacklog; // main-thread only: generated chunks over the per-frame upload cap
		// The upload batch (see kickUploads).
		struct Upload
		{
			Result result;
			RenderMesh mesh;
		};
		// The index range every node of m_nodeIndicesRes draws; declared before the meshes.
		RenderMeshIndices      m_nodeIndices;
		RenderMeshIndices      m_nodeShadowIndicesHalf;    // over every 2nd vertex: the sun shadow pass (Renderer::setTerrainShadowIndices)
		RenderMeshIndices      m_nodeShadowIndicesQuarter; // over every 4th vertex
		uint32                 m_nodeIndicesRes = 0;
		oc::vector<Upload>     m_uploads;
		JobCounter             m_uploadCounter;
		oc::shared_ptr<const ITerrainSampler> m_maps;
		uint32                  m_generation = 0;
		// The river units around the camera (Rivers.md).
		RiverSystem             m_rivers;

		// --- Main-thread residency state ---
		RenderMaterial                      m_material; // shared by every chunk (created at first upload); declared before the chunks that draw it
		oc::unordered_map<uint64, oc::unique_ptr<Resident>> m_residents;
		oc::unordered_set<uint64>           m_pending; // requested/queued, not yet resident
		// Residents that left m_residents: node, mesh and culling entry released at once, the MEMORY
		// kept until the Spatial collect generation moves past `generation` - until then a hand-over
		// list may still hold &node (whose destroyed node the push skips). Freed at the top of update.
		struct RetiredResident { uint32 generation; oc::unique_ptr<Resident> resident; };
		oc::vector<RetiredResident>         m_retired;
		void retireResident(oc::unique_ptr<Resident> resident);
		// The wanted leaves of m_ring, rebuilt when it moves. Per-frame decisions walk these on main.
		Ring                                m_ring;
		oc::unordered_set<uint64>           m_wanted;
		oc::vector<uint64>                  m_wantedList;
		bool                                m_wantedDirty = true;      // a request finished without a resident: re-request
		void rebuildWanted();
		bool insideBounds(glm::ivec2 coord, uint32 lod, float chunkSize) const; // the generated bounds (setGeneratedBounds)
		// Edge stitching: both sides' LODs come from the DRAW camera. A resident is registered only inside a leaf of its tree (see CONTEXT.md).
		static constexpr uint32 DRAW_CAM_STEPS = 8;
		Ring                                m_drawCam;
		void updateResidency(bool gate);         // evict covered residents, move the draw camera, register the held
		bool coveredFor(const Resident& old, bool oldVisible, bool gate) const; // its area is drawn by wanted residents
		bool drawnReady(uint64 key, bool oldVisible, bool gate) const;
		void registerResident(Resident& resident); // its culling entry: from now on it draws
		// The render push runs on workers (see render / joinRender).
		JobCounter                          m_renderCounter;
		JobCost                             m_renderPushCost{ 250 };
		bool                                m_renderReady = false; // update() ran enabled: render() pushes chunks
		// Vegetation hooks and the walk's per-frame merge. Only the walk's jobs touch them between kick and join.
		oc::function<int32(glm::ivec2)>                         m_vegLookup;
		oc::function<void(oc::span<const VegetationDraw>)>      m_vegSink;
		oc::vector<uint8>                   m_vegMasks;
		oc::vector<uint32>                  m_vegTouched;
		oc::atomic<uint32>                  m_vegTouchedCount{ 0 };
		oc::vector<VegetationDraw>          m_vegDraws;
		bool                                m_vegRouted = false;
		oc::vector<Renderer::GrassGroundChunk> m_grassGround; // update's per-frame list for Renderer::setGrassGround (kept memory)
		oc::vector<Renderer::TerrainRayNode> m_terrainRayNodes; // update's per-frame list for Renderer::setTerrainRayNodes (kept memory)
		void noteVegetation(const Resident& resident, uint32 passMask); // the walk job
		// The walk's main-drawn chunks for the rivers' water.
		oc::vector<RiverSystem::ChunkDraw>  m_riverChunks;
		oc::atomic<uint32>                  m_riverChunkCount{ 0 };
		void flushVegetation();                                          // the walk job's end
		void stampVegetation(Resident& resident);                        // every base chunk's index from m_vegLookup
		oc::vector<uint64>                  m_scratchKeys; // updateResidency's resident walk (kept memory)
	};
}

export namespace Globals
{
OC_INIT_SEG(OC_SEG_PROCEDURAL)
	Procedural::TerrainStreamer terrain;
}
