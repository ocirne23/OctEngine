export module Procedural:Diffusion.ModelAssets;

import Core;

// Locates the diffusion model assets and parses their per-model constants. The models ship in the repo under
// Assets/TerrainDiffusion/ (git-lfs): no download, no manifest, no hash check. Provenance: Assets/THIRD_PARTY_ASSETS.md.
export namespace Procedural::Diffusion
{
	// Which assets a stage needs. CoarseOnly skips the 2.25 GB base and decoder.
	enum class EAssetSet : uint8
	{
		CoarseOnly, // coarse_model.onnx + both configs
		Full        // + base_model.onnx + decoder_model.onnx
	};

	// Which weights to run. Precision is baked into the model FILE: Fp16 loads <stem>_fp16.onnx when present, else the fp32
	// original. The graph I/O stays fp32. Output is NOT bit-identical to fp32, so the choice is part of the world config.
	enum class EPrecision : uint8
	{
		Fp32,
		Fp16
	};

	// world_pipeline_config.json: only the load-bearing fields.
	struct ModelConfig
	{
		float nativeResolution = 30.0f;   // metres per native pixel
		int32 latentCompression = 8;      // native pixels per latent pixel
		int32 coarsePooling = 1;          // only 1 is supported (as in the reference)
		float residualMean = 0.0f;
		float residualStd = 0.7f;
		oc::vector<float> coarseMeans;   // 6
		oc::vector<float> coarseStds;    // 6
		oc::vector<float> condSnr;       // 5
		oc::vector<float> frequencyMult; // 5
		oc::vector<float> histogramRaw;  // 5; all zeros when the file says null (which it does)
	};

	// pipeline_data.json: seed-independent real-world (WorldClim/ETOPO) distributions.
	struct PipelineData
	{
		int32 nQuantiles = 64;
		oc::vector<float> dataQuantiles; // [5][nQuantiles], row-major
		float aTempStd = 0.0f;
		float bTempStd = 0.0f;
		float tempStdP1 = 0.0f;
		float tempStdP99 = 0.0f;
	};

	class ModelAssets
	{
	public:
		// Synchronous and cheap: does not read the .onnx files. Returns false and logs on any problem; error() has the detail.
		bool load(EAssetSet set);
		bool isLoaded() const { return m_loaded; }

		const ModelConfig& config() const { return m_config; }
		const PipelineData& data() const { return m_data; }
		const oc::string& error() const { return m_error; }

		// Assets/TerrainDiffusion, as an Assets-relative path.
		static oc::string modelDir();
		static oc::string assetPath(oc::string_view fileName);
		// The model file for `stem` ("coarse_model", ...) at the requested precision; falls back to fp32 when the converted file is absent.
		static oc::string modelPath(oc::string_view stem, EPrecision precision);
		// Assets/TerrainDiffusion/<stem>_fp16.onnx, written by Tools/convert_models_fp16.py by hand; the engine only reads it.
		static oc::string fp16Path(oc::string_view stem);
		// True when EVERY model of the set has an fp16 file. Mixing precisions works but makes perf numbers hard to read.
		static bool hasFp16Models(EAssetSet set);

	private:
		ModelConfig m_config;
		PipelineData m_data;
		oc::string m_error;
		bool m_loaded = false;
	};
}
