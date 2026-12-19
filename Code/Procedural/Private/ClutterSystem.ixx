export module Procedural:ClutterSystem;

import Core;
import Core.glm;
import Core.Camera;

import RendererVK;
import Threading;
import Settings;

import :TerrainSampler;
import :ClutterType;
import :MeshCache;
#ifndef _MSC_VER
import :GeneratorV3; // Linux teardown: this global dies before the diffusion runtime
#endif

// Ground clutter: the types' meshes (generated on Low jobs) and the forest floor map. The placement runs on the GPU.
export namespace Procedural
{
	class ClutterSystem
	{
	public:
		ClutterSystem() = default;
		~ClutterSystem(); // joins the jobs
		ClutterSystem(const ClutterSystem&) = delete;
		ClutterSystem& operator=(const ClutterSystem&) = delete;

		void initialize(); // attaches the "Clutter" listeners
		// Per frame, after trees.update. `maps`: nullptr while the terrain is off.
		void update(Renderer& renderer, const Camera& camera, const oc::shared_ptr<const ITerrainSampler>& maps);

	private:
		void loadTypes();             // main thread (IO): the .clutter files
		void kickGeneration();        // a Low job per type
		void finishGeneration(Renderer& renderer);
		void updateFloorMap(Renderer& renderer, const Camera& camera);

		// One loaded type and its generated meshes (written by its job).
		struct Type
		{
			ClutterTypeDesc desc;
			uint64 meshHash = 0; // the .clutter file's text (MeshCache's key, with the mesh resolution)
			oc::vector<Renderer::ClutterMesh> meshes;
			CachedTexture image; // a flower's card texture; empty if the type has none
			RenderTexture texture; // its index() is the renderer's u_textures index
		};
		// What a floor map bake reads: a copy of the records under the map and what their types mean.
		struct FloorRecords
		{
			glm::ivec2 coord{ 0 };
			oc::vector<uint32> records;
		};
		struct FloorBake
		{
			glm::vec2 centre{ 0.0f };
			float chunkSize = 256.0f;
			uint32 worldSeed = 1;
			oc::vector<FloorRecords> chunks;
			oc::vector<uint8> kind;        // per record type: 0 none, 1 tree, 2 rock, 3 dead wood (TreeWorld::FloorType)
			oc::vector<float> crown;       // tree: crown radius (m)
			oc::vector<float> trunk;       // tree: trunk radius (m)
			oc::vector<float> height;      // tree: its height (m)
			oc::vector<glm::vec2> rockScale;
			oc::vector<glm::vec2> footprint; // rock / wood: capsule half length and radius, x the record's scale
			oc::shared_ptr<const oc::vector<glm::vec4>> covers; // the renderer's ground covers (roads, buildings; may be null)
			oc::vector<uint32> texels;     // the result
			oc::vector<uint8> canopy;      // the canopy map, from the same splat (Renderer::setCanopyMap)
		};
		static void bakeFloor(FloorBake& bake);
		void setCanopyMap(Renderer& renderer, FloorBake* bake);

		ClutterSettings& m_settings = Globals::settings.clutter; // "Clutter" (the buttons are cleared here)
		bool m_loaded = false;
		bool m_remesh = false;
		bool m_generating = false;
		bool m_floorSet = false;      // the renderer holds a floor map (cleared on disable)
		oc::vector<Type> m_types;
		oc::vector<RenderTexture> m_retiredTextures; // freed after the next setClutterAssets (the renderer may still use them)
		oc::atomic<int32> m_genInFlight{ 0 };
		JobCounter m_genCounter;

		// The floor map bake in flight. Main reads it only after the counter drained.
		oc::unique_ptr<FloorBake> m_floorBake;
		oc::atomic<int32> m_floorInFlight{ 0 };
		JobCounter m_floorCounter;
		glm::vec2 m_floorCentre{ FLT_MAX };  // the centre the renderer's map was baked at
		uint64 m_floorSignature = 0;         // the records it was baked from (chunks and their counts)
		uint32 m_floorGeneration = UINT32_MAX; // TreeWorld's generation at that bake
		uint32 m_floorCoversVersion = UINT32_MAX; // the renderer's ground covers at that bake
		// The canopy map texture, and the previous one (kept a bake longer: a frame in flight may still name it).
		RenderTexture m_canopyTexture;
		RenderTexture m_canopyRetired;
	};
}

export namespace Globals
{
OC_INIT_SEG(OC_SEG_PROCEDURAL)
	Procedural::ClutterSystem clutter;
}
