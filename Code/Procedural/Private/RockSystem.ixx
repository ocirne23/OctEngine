export module Procedural:RockSystem;

import Core;
import Core.glm;
import Core.Camera;
import Core.Transform;

import RendererVK;
import Threading;
import Settings;

import :TerrainSampler;
import :RockType;
import :RockGenerator;
#ifndef _MSC_VER
import :GeneratorV3; // Linux teardown: this global dies before the diffusion runtime
#endif

// Procedural rocks: loads the .rock types, generates their variants for the world and for the preview.
export namespace Procedural
{
	class RockSystem
	{
	public:
		RockSystem() = default;
		~RockSystem();
		RockSystem(const RockSystem&) = delete;
		RockSystem& operator=(const RockSystem&) = delete;

		void initialize(); // attaches the "Rocks" listeners
		// Per frame, after trees.update. `maps` places the preview on the terrain (y = 0 without it).
		void update(Renderer& renderer, const Camera& camera, const oc::shared_ptr<const ITerrainSampler>& maps);

		// --- The world's view (main thread) ---
		// TreeWorld places rock records; TreeSystem expands them into instances with these meshes.
		struct WorldVariant
		{
			const RenderMesh* mesh = nullptr;
			glm::vec3 centre{ 0.0f };
			float radius = 0.0f;
			float height = 1.0f; // nominal: the body's top above its lowest point
			const float* density = nullptr; // far-volume occupancy grid
			glm::vec3 densityMin{ 0.0f };
			glm::vec3 densityMax{ 0.0f };
			oc::span<const glm::vec3> collisionPositions; // the LOD chain's last level, for the world colliders
			oc::span<const uint32> collisionIndices;
		};
		struct WorldType
		{
			oc::string name;
			glm::vec2 scale{ 1.0f };
			float sink = 0.0f;
			float align = 0.0f;
			float footprint = 1.0f;       // RockFootprint::flat
			uint16 material = 0;
			bool ownColour = false;       // wood and cactus types: their own colours
			glm::vec3 ownAlbedo{ 0.0f };  // linear: the far volume's colour
			oc::vector<WorldVariant> variants;
		};
		// Rock records are wanted; the meshes may still be generating.
		bool worldEnabled() const { return m_settings.enabled && m_settings.worldEnabled; }
		const RockWorldDesc& worldRules() const { return m_settings.worldRules; }
		// Bumped by "Reload types".
		uint32 typesRevision() const { return m_typesRevision; }
		// Valid until worldGeneration() changes.
		oc::span<const WorldType> worldTypes() const { return m_worldTypes; }
		uint32 worldGeneration() const { return m_worldGeneration; }
		// Called before the world types' meshes are freed. Never called from the destructor.
		void setMeshUser(oc::function<void()> beforeFree) { m_beforeFree = oc::move(beforeFree); }

		// A rock on the ground, shared by the preview and the world: leans toward the ground normal by `align`, stands under
		// its footprint and sinks by `sink`. Pure.
		static constexpr float FOOTPRINT = 0.35f;
		static Transform groundTransform(glm::vec2 p, const float ground[5], float r, float scale, float height, float sink, float align, const glm::quat& yaw);

	private:
		struct Variant
		{
			RockVariant data;
			RenderMesh mesh;
			oc::vector<glm::vec3> collisionPositions; // the LOD chain's last level, kept past the upload
			oc::vector<uint32> collisionIndices;
		};
		struct Type
		{
			RockTypeDesc desc;
			uint64 meshHash = 0; // the .rock file's text (MeshCache's key)
			oc::vector<Variant> variants;
			// Own material (invalid = none). Wood: the bark texture x tint. Cactus: a 1 x 2 skin / spines texture.
			RenderMaterial ownMaterial;
			oc::vector<oc::vector<uint8>> barkAlbedo, barkNormal; // loaded by kickGeneration, uploaded by finishLoad
			uint32 barkSize = 0;          // 0 = no bark loaded
			glm::vec3 ownAlbedo{ 0.1f };  // linear mean (WorldType::ownAlbedo)
		};

		void reload();                // main thread: reads the .rock files
		void kickGeneration();        // one Low job per variant and per wood type's bark
		void finishLoad(Renderer& renderer); // uploads once every job is done
		void spawnPreview(Renderer& renderer, const Camera& camera, const ITerrainSampler* maps);
		// Joins the generation jobs, then frees the nodes, LOD chains and meshes. The types stay loaded.
		void clearMeshes();
		void clearAll(); // clearMeshes, then the wood materials and the types too

		RockSettings& m_settings = Globals::settings.rockSystem; // "Rocks" (buttons cleared here)
		bool m_remesh = false;    // "Grid resolution" changed: regenerate the meshes without re-reading

		bool m_loaded = false;     // the types are read (generation may still run)
		bool m_generating = false; // generation jobs kicked, meshes not uploaded yet
		bool m_spawned = false;
		oc::atomic<int32> m_genInFlight{ 0 };
		JobCounter m_genCounter;
		uint16 m_material = 0;     // instances need a material; LitRock does not read it
		oc::vector<WorldType> m_worldTypes; // point into m_types' meshes
		uint32 m_worldGeneration = 0;
		uint32 m_typesRevision = 0;
		oc::function<void()> m_beforeFree;

		// Nodes after the meshes: members destruct in reverse order, and a node must die before its mesh.
		oc::vector<Type> m_types;
		oc::vector<RenderNode> m_nodes;
	};
}

export namespace Globals
{
OC_INIT_SEG(OC_SEG_PROCEDURAL)
	Procedural::RockSystem rocks;
}
