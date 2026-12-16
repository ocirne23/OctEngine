export module Procedural:Diffusion.SyntheticMap;

import Core;
import :Diffusion.ModelAssets;

// The coarse stage's conditioning input: 5 channels of Perlin fBm, each quantile-matched onto a real WorldClim/ETOPO
// distribution. The world seed enters the pipeline here.
export namespace Procedural::Diffusion
{
	class SyntheticMapFactory
	{
	public:
		static constexpr int32 NUM_CHANNELS = 5; // [elev_sqrt, temp, temp_std, precip, precip_std]

		// Expensive (5 x 1M fBm evaluations and sorts): built once per seed, not per tile. The data quantiles are seed-independent.
		SyntheticMapFactory(uint64 worldSeed, const ModelConfig& cfg, const PipelineData& data);
		~SyntheticMapFactory();
		SyntheticMapFactory(const SyntheticMapFactory&) = delete;
		SyntheticMapFactory& operator=(const SyntheticMapFactory&) = delete;

		// Samples the half-open rect [x1,x2) x [y1,y2) (x = column, y = row). `out` is 5*H*W, indexed out[ch*H*W + r*W + c].
		// WorldPipeline's coarse tile calls this with i/j swapped, on purpose.
		void sample(int32 x1, int32 y1, int32 x2, int32 y2, oc::vector<float>& out) const;

	private:
		struct Impl; // pimpl: FastNoiseLite is compiled only in the /fp:precise .cpp
		oc::unique_ptr<Impl> m_impl;
	};
}
