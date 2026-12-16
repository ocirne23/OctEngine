export module Procedural:TerrainCollider;

import Core;
import Core.glm;

import Physics;
import Threading;
import Settings;

import :TerrainSampler;
#ifndef _MSC_VER
import :GeneratorV3; // teardown order on Linux: this global dies before the diffusion runtime (GeneratorV3.ixx)
#endif

export namespace Procedural
{
	// Physics for the procedural terrain: a focus-centered ring of static triangle-mesh tiles, sampled from the same
	// ITerrainSampler the terrain renders, so bodies rest on the drawn surface. See TerrainCollider.md.
	class TerrainCollider
	{
	public:
		TerrainCollider() = default;
		TerrainCollider(const TerrainCollider&) = delete;
		TerrainCollider& operator=(const TerrainCollider&) = delete;
		// Waits out the in-flight jobs, then destroys the tiles' bodies and meshes (Globals::physics outlives any stack-local instance).
		~TerrainCollider()
		{
			Globals::jobSystem.wait(m_updateCounter);
			Globals::jobSystem.wait(m_buildCounter);
		}

		void initialize(void* terrainUserData); // attaches the "Terrain/Collision" listeners

		// Per frame, after TerrainStreamer::update. maps == nullptr (terrain disabled or models loading) clears every collider.
		// Up to MaxFocus focus points; a tile exists within "Radius" of ANY of them.
		// minRadius: the radius is at least this. A live body with no tile under it falls.
		static constexpr int MaxFocus = 8;
		void update(oc::span<const glm::vec3> focusPoints, oc::shared_ptr<const ITerrainSampler> maps, float minRadius = 0.0f);
		void update(const glm::vec3& focusPos, oc::shared_ptr<const ITerrainSampler> maps)
		{
			update(oc::span<const glm::vec3>(&focusPos, 1), oc::move(maps));
		}

		// Main thread, before kickPostUpdateJobs: the update job creates and destroys box3d bodies.
		void joinUpdate() { Globals::jobSystem.wait(m_updateCounter); }

	private:
		void runUpdate();

		struct Tile
		{
			PhysicsMesh mesh; // declared first -> destroyed AFTER the body referencing it
			PhysicsBody body;
			glm::ivec2 coord{ 0, 0 };
		};

		struct BuildResult
		{
			uint64 key = 0;
			glm::ivec2 coord{ 0, 0 };
			uint32 generation = 0;
			PhysicsMesh mesh;
		};

		const TerrainColliderSettings& m_settings = Globals::settings.terrainCollider; // "Terrain/Collision"
		bool  m_configDirty = false; // geometry-affecting tweak changed: rebuild everything
		bool  m_inactiveIdle = false; // inactive AND cleared: update() only polls the in-flight build

		// The update job's inputs, written by update() on main before the kick. The config is a snapshot: the job never reads a tweak.
		JobCounter m_updateCounter;
		oc::shared_ptr<const ITerrainSampler> m_jobMaps;
		glm::vec2 m_jobFocus[MaxFocus]{};
		int m_jobFocusCount = 0;
		float m_jobTileSize = 32.0f;
		float m_jobRadius = 96.0f;
		float m_jobSpacing = 1.0f;
		float m_jobFriction = 0.8f;

		// ONE build in flight, submitted to the job system; the counter is the "future", the job
		// writes m_buildResult before signaling (single producer, consumed only after isDone).
		JobCounter m_buildCounter;
		BuildResult m_buildResult;
		bool m_buildInFlight = false;
		uint32 m_generation = 0;             // bumped on clear; stale in-flight results are dropped
		const ITerrainSampler* m_mapsIdentity = nullptr; // identity only (never dereferenced)
		oc::unordered_map<uint64, Tile> m_tiles;
		void* m_terrainUserData = nullptr;
	};
}

export namespace Globals
{
OC_INIT_SEG(OC_SEG_PROCEDURAL)
	Procedural::TerrainCollider terrainCollider;
}
