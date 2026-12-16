export module Procedural:Diffusion.Scheduler;

import Core;

// EDM / DPM-Solver++ sampler for the coarse stage: the one configuration the pipeline uses (midpoint, Karras sigmas,
// final sigma zero, order 2). Upstream is Apache-2.0 (see Dependencies/Licenses.txt).
// Instances are per-tile and hold mutable step state: not reentrant, not shareable.
export namespace Procedural::Diffusion
{
	class EDMScheduler
	{
	public:
		static constexpr float SIGMA_DATA = 0.5f;
		static constexpr float SIGMA_MIN = 0.002f;
		static constexpr float SIGMA_MAX = 80.0f;

		explicit EDMScheduler(int32 numSteps);
		void reset();

		// One DPM-Solver++ step, updating `sample` in place to the next (lower) sigma. The last step is forced first-order:
		// sigma_t is 0 there, and the second-order form would evaluate -log(0).
		void step(oc::span<const float> modelOut, oc::span<float> sample);

		// c_in scaling: out = sample / sqrt(sigma^2 + sigma_data^2).
		static void preconditionInputs(oc::span<const float> sample, float sigma, oc::span<float> out);

		// The model's `noise_labels` input: atan(sigma / sigma_data). Not the reference's timesteps array, which it never reads.
		static float trigflowPreconditionNoise(float sigma);

		// sigmas[i] = (max^(1/rho) + i/(n-1) * (min^(1/rho) - max^(1/rho)))^rho, then a hard 0.
		// Length n+1, descending 80 -> 0.002 -> 0.
		static oc::vector<float> computeKarrasSigmas(int32 n);

		const oc::vector<float>& sigmas() const { return m_sigmas; }

	private:
		static void preconditionOutputs(oc::span<const float> sample, oc::span<const float> modelOut,
		                                float sigma, oc::span<float> x0Out);
		static void firstOrderUpdate(oc::span<const float> x0Pred, oc::span<float> sample,
		                             float sigmaS, float sigmaT);
		static void secondOrderUpdate(oc::span<const float> m1, oc::span<const float> m0,
		                              oc::span<float> sample, float sigmaS0, float sigmaT, float sigmaS1);

		oc::vector<float> m_sigmas;
		oc::vector<float> m_prevModelOutput;
		oc::vector<float> m_x0Pred;
		int32 m_numSteps = 0;
		int32 m_stepIndex = 0;
		int32 m_lowerOrderNums = 0;
	};
}
