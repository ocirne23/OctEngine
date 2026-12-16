export module Procedural:OceanGenerator;

import Core;
import Core.glm;
import Core.Camera;
import Core.Transform;

import RendererVK;
import Spatial;
import Settings;

import :TerrainSampler;
import :HeightMapBaker;
#ifndef _MSC_VER
import :GeneratorV3; // Linux teardown: this global dies before the diffusion runtime
#endif

export namespace Procedural
{
	// Render-only procedural ocean: a camera-following geometry clipmap split into sectors. The spectrum and shading run on the GPU (Ocean.md).
	class OceanGenerator
	{
	public:
		OceanGenerator() = default;
		~OceanGenerator();
		OceanGenerator(const OceanGenerator&) = delete;
		OceanGenerator& operator=(const OceanGenerator&) = delete;

		void initialize();                                     // attaches the "Ocean" listeners + declares the push sources
		// Per-frame, after beginFrame. The draw is in TerrainStreamer::render. terrainData: the streamer's baked map (nullptr = no terrain).
		// seaLevel comes from the terrain, never a second value (the swash gate compares the two).
		void update(Renderer& renderer, const Camera& camera,
		            oc::shared_ptr<const BakedTerrainData> terrainData = nullptr, float seaLevel = 0.0f);
		// Kicks this frame's render job (no-op when there is nothing to draw). `culled`: the sectors come through TerrainStreamer's walk.
		void render(bool culled);
		// Joins the render job and applies its stores. Called before Renderer::present.
		void joinRender();

		// Water surface world Y at (x, z), from the GPU displacement readback (~2 frames of latency). -FLT_MAX where there is no water.
		// Inside the swash band the surface sinks below the terrain as the wave recedes: a plain surface-vs-point test is enough.
		float sampleWaterHeight(float x, float z) const;

		// True when sampleWaterHeight can return water at all (the buoyancy gate).
		bool hasWater() const { return m_settings.enabled &&!m_dispTile.empty() && m_dispTileRes != 0; }

		// The heading the swell travels in open water (radians, XZ). Derived from the BASE wind, never the steered one (a re-bake feedback loop).
		float swellTravelAngle() const { return baseWindAngle() + 3.14159265f; }

	private:
		float baseWindAngle() const; // THE wind's heading in the sim's convention (the direction it blows FROM)
		float windSpeed() const;     // THE wind's speed x "Wind speed scale" (the MODEL U10)
		// Turns the simulation wind toward the baked shore flow around the camera.
		float steeredWindAngle(const Camera& camera);
		// Fills OceanParams from the settings and the live wind / sea / camera, and pushes them to the renderer.
		void pushOceanParams(Renderer& renderer, const Camera& camera);
		void rebuildGrid();
		glm::vec2 sampleShoreData(float x, float z) const;          // (water depth, water level) from the terrain-data CPU copy
		float swashReach() const;                                   // run-up band height; mirrors the UBO's estimate
		float swashWeight(float depth, float waterLevel) const;     // mirrors oceanSwashWeight
		float swashBase(float depth, float waterLevel) const;       // mirrors oceanSwashBase (no depth fade-in)
		glm::vec3 sampleDisplacement(glm::vec2 worldXZ) const;      // CPU mirror of oceanSampleDisplacement
		void estimateWaveExtents(); // sparse re-scan of the readback for the current trough / crest / chop reach
		// Worst-case distance a clipmap vertex moves from its lattice position, including choppy displacement. The culls need it.
		float displacementExtent() const;

		// The "Ocean*" tweaks (Settings.Ocean): clipmap geometry (a change rebuilds the mesh), spectrum, shading, foam,
		// shore interaction and the ray tracing budget.
		const OceanSettings& m_settings = Globals::settings.ocean;
		float m_seaLevel = 0.0f;   // mirrors the terrain's datum; set every update(), never tweaked here
		// Uniform world scale (Froude similarity), applied once in pushOceanParams. Shaders and the CPU mirror both read m_params.
		OceanParams m_params;      // the SCALED param set last pushed to the renderer
		float m_lastFar = 0.0f;    // camera far plane the current grid was built for (change = rebuild)

		// Flow -> wind steering: near a coast the sim wind turns toward the baked flow.
		float m_steeredWindAngle = 0.0f;  // follows baseWindAngle/the flow at the slew rate
		bool  m_windSteerSynced = false;  // adopt baseWindAngle on first use instead of turning in from 0

		// The streamer's active baked map, adopted each update(). The shared_ptr keeps this snapshot alive across a replacement bake.
		oc::shared_ptr<const BakedTerrainData> m_terrainData;

		// CPU copy of the GPU displacement readback, refreshed in update(), so sampleWaterHeight can run at any point in the frame.
		oc::vector<uint16> m_dispTile;                  // RGBA16F texels, res^2 per cascade
		uint32 m_dispTileRes = 0;
		float m_waveTrough = 0.0f;      // deepest current trough below the calm level (m; see estimateWaveExtents)
		float m_waveCrest = 0.0f;       // highest current crest above it (m)
		float m_waveHoriz = 0.0f;       // largest RAW horizontal displacement per axis (m, BEFORE choppiness:
		                                // the maps store raw Dx/Dz, so the live chop tweak multiplies this
		                                // without needing a re-scan)
		int   m_waveTroughCooldown = 0; // sparse re-scan counter (the patch extremes are near-stationary)

		bool m_gridDirty = true;
		bool m_disabledIdle = false; // disabled AND cleared: update() is a branch and a return

		// One clipmap sector. Its address is held by the SpatialIndex: a grid is registered only once complete and retired whole.
		struct Sector
		{
			RenderMesh mesh;           // declared first -> destroyed AFTER the node that draws it
			RenderNode node;           // pass mask PASS_MAIN, or 0 while the dry test drops it (update)
			SpatialEntry spatialEntry;
			glm::vec3 localCenter = glm::vec3(0.0f); // mesh-local bounds center (the node snap adds on top)
			glm::vec2 halfXZ = glm::vec2(0.0f);      // mesh-local XZ half extents (dry-sector test footprint)
			bool horizonBand = false;                // never under-terrain-culled (see rebuildGrid)
			float baseRadius = 0.0f; // bounds sphere of the UNDISPLACED lattice; the registered radius adds displacementExtent()
		};
		RenderMaterial m_material; // shared by every sector (created at the first grid); declared before the sectors that draw it
		oc::vector<Sector> m_sectors;
		bool sectorDry(const Sector& s, float px, float pz, glm::vec2 camXZ, float meshRadius, float wetNeed) const;
		// A replaced / released grid: nodes, meshes and culling entries released at once, the vector (so
		// every Sector's address) kept until the Spatial collect generation moves past `generation`.
		struct RetiredGrid { uint32 generation; oc::vector<Sector> sectors; };
		oc::vector<RetiredGrid> m_retiredGrids;
		void retireGrid();

		// The render job (see render / joinRender). Its outputs (the wave extents, m_dispTile,
		// m_cameraSurfaceY) are stored to the renderer in joinRender.
		JobCounter          m_renderCounter;
		glm::vec3           m_cameraPos = glm::vec3(0.0f); // update's camera: the job samples the surface under it
		bool                m_renderPending = false; // a kicked job's stores still owed to the renderer
		bool                m_renderReady = false;   // update() ran with a grid: render() may kick
		float               m_cameraSurfaceY = -FLT_MAX;
		// Last re-centering of the sector entries (update): re-run only when one of these changes.
		float m_lastPx = FLT_MAX, m_lastPz = FLT_MAX, m_lastSeaLevel = FLT_MAX, m_lastPad = -1.0f;

		// Dry-sector cull: sectors buried under land per the coarse cascade's per-block depth are skipped. DRY_COARSE_ERROR (m) is the
		// margin for the coarse stage. A narrow inlet higher than this can still lose a sector.
		static constexpr uint32 DRY_BLOCKS = 32;
		static constexpr float DRY_COARSE_ERROR = 20.0f;
		oc::array<float, DRY_BLOCKS * DRY_BLOCKS> m_blockMaxDepth{};
		bool  m_dryGridValid = false;
		const BakedTerrainData* m_dryGridSource = nullptr; // bake identity the block grid was built from
		glm::vec2 m_dryGridCenter = glm::vec2(0.0f);
		float m_dryGridRange = 0.0f;
	};
}

export namespace Globals
{
OC_INIT_SEG(OC_SEG_PROCEDURAL)
	Procedural::OceanGenerator ocean;
}
