export module Procedural:GeneratorV3;

import Core;
import :Noise;
import :TerrainSampler;

// The Terrain Diffusion generator, exposed through ITerrainSampler. A sample reads a resident 256x256 tile (7.68 km at
// 30 m/px) that three ONNX models generate. A miss BLOCKS ~1.5 s. Inference runs on one thread (the tile store is not
// thread-safe). The models load once and are RESEEDED, never reloaded. isReady() false means: do not build geometry,
// or a flat world is baked into the chunk cache. Sub-pixel relief is procedural (`sampleAltitude` vs `sampleHeight`).
export namespace Procedural
{
	struct TerrainConfigV3
	{
		uint32 seed = 1337;
		float seaLevel = 0.0f;

		// --- World origin: the model-space point where the engine's (0, 0) sits. Tile caches are keyed in model space,
		// so moving it regenerates chunks and bakes, not tiles.
		float originX = 0.0f;
		float originZ = 0.0f;

		// --- Generated bounds (engine metres, after the origin). When `bounded`, full tiles are fetched only inside this rect;
		// samples outside it fall back to the coarse stage.
		bool bounded = false;
		float boundsMinX = 0.0f, boundsMinZ = 0.0f, boundsMaxX = 0.0f, boundsMaxZ = 0.0f;

		// --- World scale. metersPerPixel is a UNIFORM scale (the model's proportions are kept); lowering it costs more tiles.
		// heightScale is a pure vertical exaggeration on top.
		float metersPerPixel = 0.3f;
		float heightScale = 1.0f;

		// --- Sub-pixel detail, masked by slope: only mountain faces get crags. Wavelengths are in metres.
		float detailSlopeGain = 0.75f;   // sf = min(1, slope * gain); slope is m/m
		float detailWavelengthA = 220.0f; // coarse crags
		float detailAmplitudeA = 38.0f;
		uint32 detailOctavesA = 4;
		float detailWavelengthB = 45.0f;  // fine break-up
		float detailAmplitudeB = 11.0f;
		uint32 detailOctavesB = 3;

		// --- Climate mapping. Precipitation (mm/yr) that reads as fully humid.
		float precipForFullHumidity = 2200.0f;
		// Shifts the planet wetter/drier along biome proximity: +0.2 turns steppe into forest, -0.2 into desert.
		float humidityOffset = 0.0f; // added to the [0,1] humidity, then re-clamped

		// --- Temperature shaping. The model's temperatures are real (WorldClim-calibrated): 0 keeps its own climate.
		float temperatureOffset = 0.0f;  // degrees C

		// THE lapse rate, C per model metre: the snow line dial. One fixed value, not per region (Generator.md, The lapse rate).
		float lapseRate = -0.008f;

		// --- Microclimate: a slow wander in degrees that breaks the model's isotherms (Generator.md, Microclimate).
		// Keep the wavelength LONG: it is baked into the terrain-data map, and one near the far texel aliases.
		float climateNoiseAmplitudeC = 1.5f;   // 0 = off (the model's own banded climate)
		float climateNoiseWavelength = 2000.0f; // model metres
		uint32 climateNoiseOctaves = 3;


		// --- Regional fog character, derived from the model's real climate.
		float humidFogAmount = 0.6f;  // broad fog in wet regions
		float valleyFogAmount = 0.8f; // fog pooling in hollows and on low coasts
		float fogHumidityMin = 0.55f; // humidity below which there is no regional fog at all
		float valleyFogDepth = 150.0f; // model metres below the macro surface for a full valley pool
		float fogCoverage = 0.4f;     // share of the qualifying hollows the fog patches cover
		float fogPatchWavelength = 6000.0f; // model metres

		// --- Residency: full tiles kept in the RAM cache.
		int32 maxResidentTiles = 256;

		// --- Inference precision. Needs the optional fp16 models (Tools/convert_models_fp16.py), else stays fp32.
		// Does not speed generation up. It changes the terrain for a given seed, so it is part of the world config.
		bool useFp16 = false;
	};

	// One coarse tile's raw field for the river network: the INTERIOR coarseTilePixels()^2 pixels, row-major (row = z), model
	// frame. The shaping layer (offsets, lapse, wander) is NOT applied: the caller applies what it needs from config().
	struct CoarseFieldPlanes
	{
		oc::vector<float> elev;    // model metres, SIGNED
		oc::vector<float> tempSea; // C at sea level (temperature at height = this + lapse * max(0, elev))
		oc::vector<float> precip;  // mm/yr
	};

	// One full tile's raw field for the river units: the INTERIOR fullTilePixels()^2 native pixels, row-major, model frame.
	struct FullFieldPlanes
	{
		oc::vector<float> elev;
		oc::vector<float> tempSea;
		oc::vector<float> precip;
	};

	class TerrainGenV3 final : public ITerrainSampler
	{
	public:
		explicit TerrainGenV3(const TerrainConfigV3& cfg);
		~TerrainGenV3() override = default;

		// Starts loading the models on a background thread. Idempotent; the constructor calls it.
		static void beginLoad();
		// Process-wide inference precision. A CHANGE reloads the models: re-read isReady() after it, never cache it across.
		static void setPrecision(bool useFp16);
		// False while loading, and permanently if that failed. Sampling before it is true yields a flat sea-level world.
		// Also true in the cache-only state: a disk miss is a null tile, never a load.
		static bool isReady();
		// The models are resident (what inference needs). False in the cache-only state.
		static bool modelsLoaded();
		static bool hasFailed();
		// Frees the ONNX sessions (2.28 GB) and keeps the tile caches serving. Waits out an inference in flight. The next
		// construction reloads them.
		static void unloadModels();
		// The "Load models" switch. Off: loaded models are unloaded and none are loaded; the terrain runs on the .tile files
		// already on disk. Call before constructing a generator.
		static void setModelLoadingEnabled(bool enabled);
		static bool modelLoadingEnabled();
		// Process exit: stops model loading (waits out an inference) and destroys the ONNX Runtime environment while the GPU
		// libraries are still whole.
		static void shutdownInference();
		// The models are up, or loading is off and the caches serve.
		static bool canGenerate();
		// RAM tile cache counters since startup. A disk load or generation is a miss: far more misses than distinct tiles
		// means "Resident tiles" is under the working set.
		struct TileStats
		{
			uint32 resident = 0;    // in the RAM cache now
			uint32 maxResident = 0; // its budget ("Resident tiles")
			uint64 hits = 0;
			uint64 diskLoads = 0;
			uint64 generated = 0;
		};
		static TileStats tileStats();
		// Uniform factor for world-space lengths (elevation, crag relief, detail). Code outside the generator that compares
		// against those lengths in metres must scale by it too. Valid before the models load.
		static float worldScale(float metersPerPixel);
		// Native pixels per coarse pixel (256 shipped): one coarse pixel is this * metersPerPixel world metres.
		static int32 nativePerCoarsePixel();
		// Short human-readable status, or the reason it failed.
		static oc::string statusText();

		// --- Tile PRE-GENERATION (the lobby's "Seed world"). Tile indices are (ti = z row, tj = x column) on the full-detail
		// lattice; every method applies the config's origin.
		static int32 fullTilePixels(); // native pixels per full-detail tile (256)
		// Inclusive index range of the full tiles covering an engine-space rect.
		void fullTileRange(double x0, double z0, double x1, double z1,
		                   int32& outTi0, int32& outTj0, int32& outTi1, int32& outTj1) const;
		// The engine-space rect one full tile covers.
		void fullTileWorldRect(int32 ti, int32 tj, double& outX0, double& outZ0, double& outX1, double& outZ1) const;
		// True when the tile is in the disk cache: a fetch is then a read. Disk access: not on the main thread without AllowMainThreadIO.
		bool isFullTileCached(int32 ti, int32 tj) const;
		// The seed's disk cache holds a full-detail tile (coarse tiles do not count). Lists the folder.
		static bool hasFullTilesOnDisk(uint32 seed, bool useFp16);
		// Generates or loads the tile into the cache. Blocking: on a job the wait parks the fiber. No-op while not ready.
		void prefetchFullTile(int32 ti, int32 tj) const;

		// --- The COARSE lattice, for the river network. Coarse tile (ti = z row, tj = x column) holds coarse pixels
		// [ti * coarseTilePixels(), +coarseTilePixels()) on each axis.
		static int32 coarseTilePixels(); // 64
		// The model's native resolution, MODEL metres per native pixel (30 in the shipped config).
		static float nativeResolution();
		// The coarse tile's raw planes. Blocking. False when not ready, or cache-only with the tile not on disk.
		bool fetchCoarseTilePlanes(int32 ti, int32 tj, CoarseFieldPlanes& out) const;
		// Engine-space centre of coarse pixel (row ci, column cj): the inverse of the coarse lattice mapping, origin applied.
		double coarsePixelWorldX(int32 cj) const;
		double coarsePixelWorldZ(int32 ci) const;
		// The full tile's raw planes. Blocking. False outside the generated bounds, or when the tile cannot be served.
		bool fetchFullTilePlanes(int32 ti, int32 tj, FullFieldPlanes& out) const;
		// True unbounded, else whether the tile touches the generated bounds. Arithmetic only.
		bool fullTileInBounds(int32 ti, int32 tj) const;
		// Disk cache folder for this seed and precision (Local/Diffusion/<seed>[_fp16]). Derived caches live beside their tiles.
		oc::string tileCacheFolder() const;

		float sampleHeight(double worldX, double worldZ) const override;
		float sampleWaterHeight(double worldX, double worldZ) const override;
		float sampleHeightAndWater(double worldX, double worldZ, float& outWaterLevel) const override;
		float sampleTemperature(double worldX, double worldZ) const override;
		float sampleHumidity(double worldX, double worldZ) const override;
		float sampleFogThickness(double worldX, double worldZ) const override;
		float sampleFogHeightFalloff(double worldX, double worldZ) const override;
		// Always < 0: the model emits no river network, so water here is only the sea.
		float sampleFlowAngle01(double worldX, double worldZ) const override;
		// One evaluation for every field, and the only way to ask for the cheap coarse level (ESampleDetail).
		void samplePoint(double worldX, double worldZ, TerrainPoint& out,
		                 ESampleDetail detail = ESampleDetail::Full) const override;
		// Resolves the grid's tile set up front, then fills it without the shared cache. Prefer it to looping samplePoint:
		// one lock per tile, not per point.
		void sampleGrid(double originX, double originZ, double step, uint32 resX, uint32 resZ,
		                oc::span<TerrainPoint> out, ESampleDetail detail = ESampleDetail::Full) const override;
		// No rivers here (RiverTerrain wraps this generator for them): zeros.
		void sampleRiverGrid(double originX, double originZ, double step, uint32 resX, uint32 resZ,
		                     oc::span<float> outInfluence) const override;
		// The smooth 30 m/px surface WITHOUT the detail layer: "a mountain" vs "high flatland".
		float sampleAltitude(double worldX, double worldZ) const override;
		float seaLevel() const override;
		float lapseRatePerMetre() const override;

		const TerrainConfigV3& config() const;

	private:
		// Defined in the .cpp: tile-lattice mechanics that no consumer needs to see.
		struct Sample;    // one evaluation of the diffusion field at a world position
		struct TileBlock; // the tiles covering a query region, resolved up front

		// Model metres -> world metres: worldScale(metersPerPixel) * heightScale.
		float worldScale() const;
		float vertScale() const;

		bool resolveBlock(double x0, double z0, double x1, double z1, bool coarse, TileBlock& out) const;
		Sample sampleFromBlock(const TileBlock& b, double worldX, double worldZ) const;
		Sample sampleField(double worldX, double worldZ, bool coarse = false) const;

		// The shaping layer: the model's raw field -> what the terrain stack actually consumes.
		float slopeMask(float slope) const;
		float detail(double worldX, double worldZ, float slope) const;
		float climateWander(double worldX, double worldZ) const;
		float lapseOf() const;
		float temperatureSeaLevelFrom(double worldX, double worldZ, const Sample& s) const;
		float temperatureFrom(double worldX, double worldZ, const Sample& s, float detailWorldM) const;
		float humidityOf(const Sample& s) const;
		float fogThicknessOf(double worldX, double worldZ, const Sample& s) const;
		float fogFalloffOf(float temperature) const;
		void fill(double worldX, double worldZ, const Sample& s, bool withDetail, TerrainPoint& out) const;

		TerrainConfigV3 m_cfg;
		NoiseField m_detailA;
		NoiseField m_detailB;
		NoiseField m_climateNoise; // the microclimate wander; see temperatureFrom
		NoiseField m_fogNoise;     // the pooled-fog patches; see fogThicknessOf
		float m_invMpp = 1.0f / 30.0f;
	};
}

#ifndef _MSC_VER
namespace Procedural
{
	// Linux has no init_seg: this object constructs and destroys the diffusion runtime before the procedural globals,
	// whose destructors join jobs that sample it.
	struct DiffusionRuntimeLifetime
	{
		DiffusionRuntimeLifetime();
		~DiffusionRuntimeLifetime();
	};
	DiffusionRuntimeLifetime g_diffusionRuntimeLifetime;
}
#endif
