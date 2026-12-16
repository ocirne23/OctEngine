export module Procedural:RiverSystem;

import Core;
import Core.glm;
import Core.Camera;
import RendererVK;
import Threading;
import :RiverUnits;
import :RiverTerrain;

// The river water and its debug view (Rivers.md), owned by TerrainStreamer. Units are pulled from the live RiverTerrain's
// store on a Low job, nearest first (a cold unit fetches its tiles, so the wait parks the fiber).
export namespace Procedural
{
	class RiverSystem
	{
	public:
		RiverSystem() = default;
		~RiverSystem();
		RiverSystem(const RiverSystem&) = delete;
		RiverSystem& operator=(const RiverSystem&) = delete;

		// Main thread. nullptr = no rivers. A new one drops the units.
		void setTerrain(oc::shared_ptr<const RiverTerrain> terrain);
		// Main thread, every enabled terrain frame, after TerrainStreamer joined its render walk.
		void update(Renderer& renderer, const Camera& camera, float chunkSize);
		// TerrainStreamer's render walk, ON ITS WORKER: the water tiles over the main-pass chunks (squares of `span` base
		// chunks from `firstBase`). The tiles only change in update, after that join.
		struct ChunkDraw { glm::ivec2 firstBase; uint32 span; };
		void drawChunks(Renderer& renderer, oc::span<const ChunkDraw> chunks);
		// Culling off: update pushes every tile itself.
		static bool cullingGate();

		// Buoyancy water surface Y at (x, z), no waves; -FLT_MAX where there is none. A const read for the entity pass's
		// workers: the copy is swapped on main in update, after that pass has joined.
		float sampleWaterHeight(float x, float z) const;
		bool hasWater() const { return !m_waterHeights.empty(); }

		// A WHITEWATER point for the mist (Renderer::setRiverMistSources), unit-local engine m like the water mesh.
		struct MistPoint
		{
			glm::vec3 pos;      // on the water surface (y above sea level)
			float half = 0.0f;  // the channel's half-width
			glm::vec2 flow;     // the flow's velocity in XZ (m/s)
			float foam = 0.0f;  // the whitewater 0..1
			float depth = 0.0f; // the channel's depth
			float len = 0.0f;   // the stretch of river it stands for
			float plunge = 0.0f; // m: a fall's drop ending here, 0 = whitewater
		};
		// One water tile's mesh as the pull job builds it: its terrain base chunk, unit-local engine m.
		struct TileMesh
		{
			glm::ivec2 chunk{ 0 };
			RenderMeshData mesh;
		};

	private:
		struct Line
		{
			glm::vec3 a, b;
			uint32 color;
		};
		// A WATER TILE: one mesh + node over ONE terrain base chunk. It rides the terrain's culling (drawChunks).
		struct WaterTile
		{
			RenderMesh mesh;          // BEFORE the node: the node is destroyed first
			RenderNode node;
			glm::ivec2 chunk{ 0 };
			uint32 drawnWalk = 0;     // the walk that last pushed it (a chunk drawn twice: a LOD handover's old + new)
		};
		struct Resident
		{
			oc::shared_ptr<const PreparedRiverUnit> unit;
			oc::vector<Line> lines; // engine space, built when the debug lines first need them
			bool linesBuilt = false;
			oc::vector<MistPoint> mist; // built with the water mesh
			oc::vector<oc::unique_ptr<WaterTile>> tiles; // the unit's water, one per base chunk it has water in
		};
		struct Job
		{
			oc::shared_ptr<const RiverTerrain> terrain;
			int32 ui = 0, uj = 0;
			bool buildSurface = false;
			glm::vec2 origin{ 0.0f }; // the unit's origin, world XZ
			float chunkSize = 256.0f; // the terrain's base chunk
			oc::shared_ptr<const PreparedRiverUnit> result;
			oc::vector<TileMesh> meshes;
			oc::vector<MistPoint> mist;
		};

		struct NearCell
		{
			uint32 generation = 0;  // the unit generation it was built from
			oc::unique_ptr<WaterTile> tile;
		};
		struct NearJob
		{
			oc::shared_ptr<const RiverTerrain> terrain;
			int32 cx = 0, cz = 0;
			uint32 generation = 0;
			// The resident units near the cell: their rivers, and their origin minus the cell's (engine m).
			oc::vector<oc::pair<oc::shared_ptr<const PreparedRiverUnit>, glm::vec2>> units;
			float spacing = 0.6f;
			int32 across = 12;
			bool hasMesh = false;
			RenderMeshData mesh; // cell-local engine m; the node sits at the cell's origin, at sea level
		};

		void buildLines(Resident& r) const;
		// Engine-space distance from the camera to the unit's square (0 inside).
		float unitDistance(int32 ui, int32 uj, glm::vec2 camera) const;
		glm::vec3 unitOrigin(int32 ui, int32 uj) const; // engine space, at sea level
		void updateNearCells(Renderer& renderer, glm::vec2 camera);
		void dropNearCells();
		// A tile from its mesh: node at `origin`, main pass only, listed under its chunk (nullptr: no mesh).
		oc::unique_ptr<WaterTile> spawnTile(Renderer& renderer, const RenderMeshData& data, glm::vec3 origin, glm::ivec2 chunk);
		void dropTile(oc::unique_ptr<WaterTile> tile); // unlisted and destroyed (main, outside the walk)
		void dropUnit(Resident& r);
		void dropUnits();
		// Base chunk -> the tiles over it (one per unit there, and a near cell's).
		oc::unordered_map<uint64, oc::small_vector<WaterTile*, 2>> m_tilesByChunk;
		float m_chunkSizeWas = 0.0f; // the terrain's "Chunk size" the tiles were cut to: a change re-pulls
		uint32 m_walk = 0;           // drawChunks' counter (the walk's own)

		oc::shared_ptr<const RiverTerrain> m_terrain;
		RenderMaterial m_material; // the River pipeline's one material (RenderMaterial::createForMesh); declared before the tiles that draw it
		oc::unordered_map<uint64, Resident> m_units;
		oc::shared_ptr<Job> m_job;
		JobCounter m_counter;
		bool m_surfaceWas = false;

		oc::unordered_map<uint64, NearCell> m_nearCells;
		oc::shared_ptr<NearJob> m_nearJob;
		JobCounter m_nearCounter;
		uint32 m_unitGeneration = 1;    // bumped on every unit adopted or evicted: the near cells go stale
		float m_nearSpacingWas = 0.0f;
		int32 m_nearAcrossWas = 0;

		// The inland water map bake (Renderer::setRiverWaterMap), Rivers.md.
		struct WaterMapJob
		{
			oc::shared_ptr<const RiverTerrain> terrain;
			glm::vec2 centre{ 0.0f };
			glm::vec2 origin{ 0.0f };
			uint32 generation = 0;
			oc::vector<float> heights;
		};
		void updateWaterMap(Renderer& renderer, glm::vec2 camera);

		// The mist sources (Renderer::setRiverMistSources), Rivers.md.
		void updateMist(Renderer& renderer, glm::vec2 camera, bool clear);
		glm::vec2 m_mistCentre{ 1.0e30f };
		uint32 m_mistGeneration = 0;
		float m_mistRadiusWas = 0.0f;
		float m_mistFullSizeWas = 0.0f;
		float m_mistSizeWeightWas = 0.0f;
		float m_mistPlungeWas = 0.0f;
		bool m_mistSet = false;
		oc::shared_ptr<WaterMapJob> m_waterJob;
		JobCounter m_waterCounter;
		glm::vec2 m_waterCentre{ 1.0e30f };
		uint32 m_waterGeneration = 0;
		bool m_waterMapSet = false;
		oc::vector<float> m_waterHeights; // the last bake's heights (sampleWaterHeight; empty = none)
		glm::vec2 m_waterOrigin{ 0.0f };
	};
}
