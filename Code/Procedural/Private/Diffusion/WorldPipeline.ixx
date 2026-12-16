export module Procedural:Diffusion.Pipeline;

import Core;
import :Diffusion.ModelAssets;
import :Diffusion.InfiniteTensor;
import :Diffusion.Onnx;
import :Diffusion.SyntheticMap;
import :Diffusion.Tensor;

// The Terrain Diffusion world pipeline. Three InfiniteTensor stages, each over its own pixel space:
//   coarse   64x64 tiles, stride 48, 20-step DPM-Solver++     -> 7ch (6 data + weight)
//   latent   64x64 tiles, stride 32, 2 flow-matching steps    -> 6ch (5 data + weight)
//   decoder  256x256 tiles, stride 192, 1 flow-matching step  -> 2ch (1 data + weight)
// One latent tile index step == one coarse pixel == 32*lc native pixels (256 at lc = 8, 7.68 km at 30 m/px).
// NOT thread-safe (MemoryTileStore isn't): callers serialise. TerrainGenV3 uses one inference thread.
export namespace Procedural::Diffusion
{
	class WorldPipeline
	{
	public:
		WorldPipeline();
		~WorldPipeline();
		WorldPipeline(const WorldPipeline&) = delete;
		WorldPipeline& operator=(const WorldPipeline&) = delete;

		// Loads the models and builds the stage graph. coarseOnly skips base and decoder. precision falls back to fp32 per model
		// when a converted file is absent. Returns false on failure (logged); the pipeline is then unusable.
		bool initialize(uint64 seed, const ModelConfig& cfg, const PipelineData& data,
		                EInferenceDevice device, bool coarseOnly, EPrecision precision = EPrecision::Fp32);
		bool isValid() const;

		// Cheap reseed: swaps the synthetic map and drops the tile caches. The models stay loaded (reloading is 2.28 GB).
		void setSeed(uint64 newSeed);
		uint64 seed() const { return m_seed; }

		const ModelConfig& config() const { return m_config; }

		// Coarse-stage slice [7, ci1-ci0, cj1-cj0] in coarse pixel units. Channels 0..5 are weighted sums, 6 the weight.
		// After the /weight divide: 0 elev_sqrt, 1 p5, 2 temp, 3 temp_std, 4 precip, 5 precip_std. False on inference
		// failure: `out` is incomplete and must not be kept.
		bool getCoarseSlice(int32 ci0, int32 cj0, int32 ci1, int32 cj1, FloatTensor& out);

		// Native pixels per coarse pixel: 32 * latentCompression.
		int32 nativePerCoarsePixel() const { return 32 * m_config.latentCompression; }

		// Full-resolution result for the half-open NATIVE-pixel rect [i1,i2) x [j1,j2) (i = row/z, j = column/x). Needs the full pipeline.
		//   outElev    -> H*W metres above sea level (negative = seabed)
		//   outMacro   -> optional H*W: the coarse stage's surface, the macro elevation the shader's rock layer measures relief against.
		//                 Not the pipeline's own low band: the coarse-only path cannot produce one and the terrain-data cascades must agree.
		//   outClimate -> 5*H*W, channel-major, only when withClimate: temperature C (lapse-corrected), temperature seasonality,
		//                 precipitation mm/yr, precipitation seasonality, lapse rate beta (C/m)
		// Returns false if the pipeline is coarse-only or inference failed.
		bool get(int32 i1, int32 j1, int32 i2, int32 j2, bool withClimate,
		         oc::vector<float>& outElev, oc::vector<float>& outClimate,
		         oc::vector<float>* outMacro = nullptr);

		uint64 totalComputedWindowCount() const;
		size_t residentCacheBytes() const;
		// Per-stage calls, batch items and time, for finding the dominant stage.
		oc::string inferenceStatsText() const;
		void resetInferenceStats();

	private:
		void buildCoarseStage();
		void buildLatentStage();
		void buildDecoderStage();

		// Runs the 20-step sampler on a batch of coarse tiles in lockstep: they share one sigma schedule, so each step is one dispatch.
		oc::vector<FloatTensor> coarseBatch(oc::span<const WindowKey> windowIndices);
		// One batched flow-matching step of the latent stage. prevSamples is null for the first (init) step.
		oc::vector<FloatTensor> latentBatch(oc::span<const WindowKey> windowIndices,
		                                     const oc::vector<FloatTensor>* prevSamples,
		                                     const oc::vector<FloatTensor>& coarseSlices,
		                                     float t, uint64 seedOffset);
		// The 58-dim mp_concat conditioning vector built from a (7,4,4) coarse patch.
		void buildLatentConditioning(const FloatTensor& coarseSlice, float* out58) const;
		FloatTensor decoderTile(oc::span<const int32> windowIndex, const FloatTensor& latentSlice, float t);

		void computeElev(int32 i1, int32 j1, int32 i2, int32 j2, oc::vector<float>& outElev,
		                 oc::vector<float>* outMacro);
		// The coarse stage's surface over a native window: the macro elevation both terrain-data cascades agree on.
		void computeCoarseSurface(int32 i1, int32 j1, int32 i2, int32 j2, oc::vector<float>& out);
		void computeClimate(int32 i1, int32 j1, int32 i2, int32 j2, oc::span<const float> elev,
		                    int32 H, int32 W, oc::vector<float>& outClimate);

		uint64 m_seed = 0;
		ModelConfig m_config;
		PipelineData m_data;
		bool m_coarseOnly = true;

		OnnxModel m_coarseModel;
		OnnxModel m_baseModel;
		OnnxModel m_decoderModel;
		oc::unique_ptr<SyntheticMapFactory> m_syntheticMap;
		oc::unique_ptr<MemoryTileStore> m_tileStore;

		// All owned by m_tileStore. The latent stage is a 2-step chain: init -> step0.
		InfiniteTensor* m_coarse = nullptr;
		InfiniteTensor* m_initLatent = nullptr;
		InfiniteTensor* m_latents = nullptr;
		InfiniteTensor* m_residual = nullptr;

		oc::vector<float> m_ww64;     // tent window for the 64x64 coarse/latent tiles
		oc::vector<float> m_ww256;    // tent window for the 256x256 decoder tiles
		oc::vector<float> m_condVals; // log(condSnr[i] / 8)
		oc::vector<float> m_mpConcatScales;
		bool m_inferenceFailed = false; // sticky: a failed tile must not be silently cached as terrain
		bool m_valid = false;
	};
}
