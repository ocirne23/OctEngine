export module Procedural:TreeWorld;

import Core;
import Core.glm;
import Core.Camera;

import Threading;
import RendererVK;
import Settings;

import :TerrainSampler;
import :TreeSpecies;
import :TreeGenerator;
import :RockType;

// World tree placement: every tree in the terrain ring as a 4-byte record per chunk (x, z, species). Records are a pure
// function of (seed, chunk, Placement blocks, sampler), so a chunk that leaves the ring is regenerated when it returns.
// Chunks are generated after the terrain node over them (see m_waiting). Trees only: bushes come from the placement.
// Rock records share the chunks, with types after the trees (firstRockType); trees give way to every rock (placeChunk).
export namespace Procedural
{
	// x, z: 12 bits each, chunk-local; type: 8 bits. MIRRORED in Assets/Shaders/Trees/tree_record.inc.glsl - keep in step.
	struct TreeRecord
	{
		uint32 bits = 0;
	};
	static_assert(sizeof(TreeRecord) == sizeof(uint32)); // uploaded as uint32s
	constexpr uint32 TREE_RECORD_STEPS = 4096;

	constexpr TreeRecord makeTreeRecord(uint32 qx, uint32 qz, uint32 type)
	{
		return TreeRecord{ (qx & 0xFFFu) | ((qz & 0xFFFu) << 12) | (type << 24) };
	}
	constexpr uint32 treeRecordType(TreeRecord r) { return r.bits >> 24; }
	// The chunk-local position (m) of a record in a chunk of `chunkSize` metres.
	constexpr glm::vec2 treeRecordLocal(TreeRecord r, float chunkSize)
	{
		const float s = chunkSize / (float)TREE_RECORD_STEPS;
		return glm::vec2(((float)(r.bits & 0xFFFu) + 0.5f) * s, ((float)((r.bits >> 12) & 0xFFFu) + 0.5f) * s);
	}
	// Random stream of a record, keyed by chunk and quantized position (not the index).
	constexpr uint32 treeRecordSeed(uint32 worldSeed, glm::ivec2 chunk, TreeRecord r)
	{
		return treeHash(treeHash(worldSeed, (uint32)chunk.x), treeHash((uint32)chunk.y, r.bits & 0xFFFFFFu));
	}
	// A rock record's scale (m, longest axis), from its seed and its type's Scale range.
	constexpr float rockRecordScale(uint32 recordSeed, glm::vec2 scaleRange)
	{
		return scaleRange.x + (scaleRange.y - scaleRange.x) * treeHash01(treeHash(recordSeed, 103u));
	}

	class TreeWorld
	{
	public:
		TreeWorld() = default;
		~TreeWorld(); // joins the pumps
		TreeWorld(const TreeWorld&) = delete;
		TreeWorld& operator=(const TreeWorld&) = delete;

		void initialize(); // attaches the "Trees/World" listeners
		// Main thread, every frame (also when disabled): joins the bookkeeping job, then applies config and renderer changes.
		void update(Renderer& renderer, const Camera& camera, const oc::shared_ptr<const ITerrainSampler>& maps);
		// Kicks the bookkeeping job. main.cpp calls it after the last reader of the records this frame.
		void kickUpdate();
		void joinUpdate();
		// Pool job, kicked by update: applies the record pool's removes and adds. Joined before Renderer::present,
		// setTreeRecordTypes and the next kickUpdate.
		void joinPool();

		bool enabled() const { return m_settings.enabled; }
		uint32 seed() const { return (uint32)m_settings.seed; }
		float chunkSize() const { return m_chunkSize; }
		// The species name of a record type ("" = none).
		oc::string_view typeName(uint32 type) const;
		// The record types from here on are ROCK types (the .rock list, name-sorted); below it, the .tree list.
		uint32 firstRockType() const { return m_firstRockType; }
		// Rock records on/off, the world rules and RockSystem's typesRevision. A change is a new generation.
		void setRocks(bool enabled, const RockWorldDesc& rules, uint32 typesRevision)
		{
			if (enabled == m_rocksEnabled && rules == m_rockRules && typesRevision == m_rockTypesRevision)
				return;
			m_settings.reloadSpecies |= enabled != m_rocksEnabled || typesRevision != m_rockTypesRevision;
			m_rocksEnabled = enabled;
			m_rockRules = rules;
			m_rockTypesRevision = typesRevision;
			m_configDirty = true;
		}
		// Bumped by every restart (all records regenerated): what was built from the old records is stale.
		uint32 generation() const { return m_generation; }
		// Main thread: a chunk's records, when the CPU holds them (inside the keep radius); nullptr otherwise.
		const oc::vector<TreeRecord>* cpuRecords(glm::ivec2 coord) const;
		// Forest floor (ClutterSystem): what each record type means on the ground around it, by type.
		struct FloorType
		{
			uint8 kind = 0;           // 0 = nothing (not placed), 1 = a tree (or a bush placed on its own), 2 = a rock, 3 = dead wood (a rock type of `Surface Wood`)
			float crown = 0.0f;       // tree: the crown's radius (m, at the species' mean scale)
			float trunk = 0.0f;       // tree: the trunk's radius at the ground (m, at the species' mean scale)
			float height = 0.0f;      // tree: its height (m, at the species' mean scale: the trunk's mean height) - the canopy map's top
			glm::vec2 treeScale{ 1.0f }; // tree: the species' Scale range (a record's scale: surveyHarvest, as the expansion)
			glm::vec2 rockScale{ 0.0f }; // rock / wood: the type's Scale range (rockRecordScale)
			RockFootprint footprint;  // rock / wood: its capsule x the record's scale (along the record's yaw, hash 104)
			uint8 harvest = 0;        // surveyHarvest: 0 = nothing (a bush, a cactus), 1 = wood (a tree, dead wood), 2 = stone (a rock)
			float wood = 1.0f;        // tree: the species' `Wood` (x what a lumberyard counts for one)
		};
		const oc::vector<FloorType>& floorTypes() const { return m_floorTypes; }
		// Harvest survey (the game's lumberyard and quarry): each tree and rock within `radius`, visited once, with its world
		// position, wood (a tree's size, 1 = average) and stone (a rock's size, m). Main thread, between update and kickUpdate.
		// false = a touched chunk is not held by the CPU: no answer.
		using HarvestVisitor = void (*)(void* user, float x, float z, float wood, float stone, float weight);
		bool surveyHarvest(glm::vec2 centre, float radius, HarvestVisitor visit, void* user) const;
		// The keep radius is at least this (the expansion's near radius needs the records).
		void requireKeepRadius(int chunks)
		{
			if (chunks != m_minKeepRadius)
				m_ringCam = glm::ivec2(INT32_MAX); // rescan: the chunks inside it get their CPU records back
			m_minKeepRadius = chunks;
		}

	private:
		struct Species
		{
			oc::string name;
			uint8 type = 0;
			TreePlacementDesc placement;
			// The ideal climate box in the normalized (temperature, precipitation) space.
			glm::vec2 climateMin{ 0.0f };
			glm::vec2 climateMax{ 1.0f };
		};
		struct RockRule
		{
			RockPlacementDesc placement;
			glm::vec2 climateMin{ 0.0f }; // the ideal climate box, normalized as a tree species'
			glm::vec2 climateMax{ 1.0f };
		};
		struct RockSpecies
		{
			oc::string name;
			uint8 type = 0;
			oc::vector<RockRule> rules;   // the type's Placement blocks: their densities add
			bool riverRules = false;      // a rule has a River term: it may place in a river's bed
			glm::vec2 scale{ 1.0f };      // m, the type's Scale range (rockRecordScale)
			float cell = 8.0f;            // its WORLD lattice (m): at most one rock of the type per cell
			RockFootprint footprint;      // the ground it covers (the trees keep out of it)
		};
		// Everything a chunk's records are a function of: immutable, shared with the pumps.
		struct GenConfig
		{
			oc::shared_ptr<const ITerrainSampler> maps;
			oc::vector<Species> species; // the placed ones (density > 0, trees only)
			oc::vector<Species> bushes;  // the bushes placed ON THEIR OWN (`Kind Bush` with a Placement block): their own pass
			oc::vector<RockSpecies> rocks; // the placed rock types
			RockWorldDesc rockRules;     // sanitized (restart)
			float seaLevel = 0.0f;      // the rocks' crag fit (the terrain's relief above the macro altitude)
			uint32 seed = 1;
			uint32 generation = 0;
			float chunkSize = 256.0f;
			float cellSize = 5.0f;       // the candidate lattice (m): at most one tree per cell
			float densityScale = 1.0f;
			float sharpness = 4.0f;      // a species' density x (its fit / the best fit) ^ this
			float fadeStart = 0.10f;     // a species' fit fades to 0 between these fractions of its peak
			float fadeEnd = 0.25f;
			float riverClear = 0.1f;     // no tree or rock where the river influence (TerrainPoint::river) is above this
			float grasslandShare = 0.0f; // ~the share of the land that is open grassland (no trees)
			float grasslandSize = 800.0f; // m: the grassland patches' noise scale
			float grasslandTrees = 0.5f;  // 0..1: copses, lone trees and the thinning edge inside the grasslands
			float forestTypeSize = 600.0f; // m: the dominant-species stands' noise scale
			float forestMinority = 0.05f;  // the non-dominant species' density factor in a stand (1 = off: all mixed)
		};
		struct Request
		{
			glm::ivec2 coord{ 0 };
			uint32 generation = 0;
			bool regenerate = false; // generated before (its CPU records came back inside the keep radius): no node hook comes
		};
		struct Result
		{
			glm::ivec2 coord{ 0 };
			uint32 generation = 0;
			bool dropped = false; // out of the ring when its pump got to it
			oc::vector<TreeRecord> records;
			oc::vector<uint32> ground; // TREE_RECORD_GROUND_WORDS (RendererVK TreeRecords): the far volume's ground
		};

		struct Chunk
		{
			oc::vector<TreeRecord> records; // empty unless hasCpu
			oc::vector<uint32> ground;      // until uploaded
			uint32 count = 0;               // its trees (the CPU may not hold them)
			uint32 gpu = UINT32_MAX;        // its pool handle (UINT32_MAX: not uploaded, no trees, or no room)
			bool hasCpu = true;
			bool uploaded = false;          // went through the upload queue
		};

		// The chunk's records and ground. `node` (optional): a LOD0 node's sample grid, read instead of sampled again.
		static void placeChunk(const GenConfig& config, glm::ivec2 coord, oc::vector<TreeRecord>& out, oc::vector<uint32>& outGround,
			const TerrainNodeSamples* node = nullptr);
		// Node hook (TerrainStreamer::setNodeHook, on a pump job): waiting chunks under the node become ready.
		void onTerrainNode(const TerrainNodeSamples& node);
		// Waiting chunks become ready when the terrain pumps go idle.
		void promoteWaiting();
		void loadSpecies();
		void restart(Renderer& renderer, const oc::shared_ptr<const ITerrainSampler>& maps); // a new generation: drops every chunk
		void clear(Renderer& renderer, uint64 poolBytes);
		void mergeResults();     // the job
		void rescanRing();       // the job
		void pickUploads();      // the job
		void finishUploads();    // the job: added chunks drop their ground (and CPU records outside the keep radius)
		void applyGpu(Renderer& renderer); // the pool job: the record pool's removes and adds the bookkeeping job queued
		bool insideKeepRadius(glm::ivec2 coord) const;
		void dropCpu(Chunk& chunk);
		void kickPump(size_t numNew);
		int32 pumpCap() const;
		void pumpJob();
		void logStats(const Renderer& renderer) const;

		// GPU pool: the records plus ~0.6 KB of ground per chunk.
		TreeWorldSettings& m_settings = Globals::settings.treeWorld;
		int m_minKeepRadius = 0;    // requireKeepRadius
		bool m_configDirty = true;

		// Main thread.
		oc::vector<oc::string> m_typeNames;  // every .tree, name-sorted, then every .rock, name-sorted: the record type is the index
		oc::vector<FloorType> m_floorTypes;  // parallel to m_typeNames
		oc::vector<Species> m_species;
		oc::vector<Species> m_bushes;
		oc::vector<RockSpecies> m_rocks;
		uint32 m_firstRockType = 0;
		bool m_rocksEnabled = false;         // setRocks
		RockWorldDesc m_rockRules;
		uint32 m_rockTypesRevision = 0;
		bool m_speciesLoaded = false;
		oc::shared_ptr<const GenConfig> m_config;
		uint32 m_generation = 0; // monotonic: a late pump result of an older config never matches
		const ITerrainSampler* m_lastMaps = nullptr;
		float m_chunkSize = 256.0f;
		int m_ringR = 0;
		int m_configRingR = -1; // the ring radius the pool's chunk map was sized for
		glm::ivec2 m_ringCam{ INT32_MAX };
		bool m_bounded = false;
		glm::vec2 m_boundsMin{ 0.0f }, m_boundsMax{ 0.0f };
		oc::unordered_map<uint64, Chunk> m_chunks;
		oc::unordered_set<uint64> m_inFlight; // requested, not merged yet
		oc::deque<uint64> m_uploadQueue;      // generated, not uploaded yet (merge order: nearest first)
		size_t m_numRecords = 0;              // every chunk's trees
		size_t m_cpuRecords = 0;              // the ones the CPU holds
		uint32 m_poolRefusedLogged = 0;

		// Bookkeeping job: owns every member above while it runs; main touches them only between its join and kick.
		// The pool job writes only Chunk::gpu, so the records stay readable beside it.
		JobCounter m_updateCounter;
		JobCounter m_poolCounter;
		Renderer* m_renderer = nullptr;       // the pool job's
		bool m_updateReady = false;           // update ran enabled this frame: kickUpdate has work
		glm::ivec2 m_jobCam{ INT32_MAX };     // the camera's chunk
		int m_jobRingR = 0;
		int m_jobKeepRadius = 0;
		size_t m_jobUploadBudget = 0;         // bytes
		oc::vector<uint32> m_pendingRemoves;  // record pool handles of the chunks that left the ring
		oc::vector<uint64> m_pendingUploads;  // chunk keys to add to the pool

		// Shared with the pumps and the node hook (m_mutex).
		mutable std::mutex m_mutex;
		// A requested chunk waits for the terrain node over it (the hook moves it to m_ready), unless that node is already
		// generated or the chunk regenerates.
		oc::unordered_map<uint64, Request> m_waiting;
		oc::deque<Request> m_ready;             // the pumps take the front
		oc::vector<Result> m_results;
		oc::shared_ptr<const GenConfig> m_pumpConfig;
		glm::ivec2 m_pumpRingCam{ 0 };
		int m_pumpRingR = 0;
		oc::atomic<int32> m_numPumps{ 0 };
		JobCounter m_pumpCounter;
		// The hook's guard: the terrain may outlive this object. The destructor clears `world`, then waits out calls under way.
		struct HookToken
		{
			oc::atomic<TreeWorld*> world{ nullptr };
			oc::atomic<int32> calls{ 0 };
		};
		oc::shared_ptr<HookToken> m_hookToken;
	};
}
