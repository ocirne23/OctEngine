export module Procedural:Diffusion.Laplacian;

import Core;

// Laplacian pyramid and climate-regression helpers. Each reproduces the reference's float/double widths exactly.
export namespace Procedural::Diffusion
{
	// Flat row-major 2D float grid.
	struct Grid
	{
		oc::vector<float> data;
		int32 h = 0;
		int32 w = 0;

		Grid() = default;
		Grid(int32 height, int32 width) : data((size_t)height * width, 0.0f), h(height), w(width) {}

		float& at(int32 r, int32 c) { return data[(size_t)r * w + c]; }
		float at(int32 r, int32 c) const { return data[(size_t)r * w + c]; }
		bool empty() const { return data.empty(); }
	};

	// PyTorch bilinear with align_corners=False.
	Grid bilinearResize(const Grid& src, int32 dstH, int32 dstW);

	// As bilinearResize, but extrapolates a 1-pixel border first. Requires integral ratios (asserted).
	Grid bilinearResizeExtrapolated(const Grid& src, int32 dstH, int32 dstW);

	// ks = 2*floor(floor(2*sigma)/2) + 1, normalised to sum 1.
	oc::vector<float> gaussianKernel1D(float sigma);

	// Separable blur with replicate (clamp) padding. Do not change to reflect: the reference code clamps, despite its doc comment.
	Grid separableGaussianBlur(const Grid& src, oc::span<const float> kernel1D);

	// residual + bilinearUpsample(lowres) at the residual's resolution.
	Grid laplacianDecode(const Grid& residual, const Grid& lowres);

	// Re-derives the low band: decode with extrapolated upsampling, resample down with plain resize, then blur.
	// The asymmetry is deliberate. Returns only the new lowres.
	Grid laplacianDenoise(const Grid& residual, const Grid& lowres, float sigma);

	// Windowed weighted regression of temperature on elevation over land (e > 0). Outputs the sea-level baseline and the
	// lapse rate beta, each (H-win+1) x (W-win+1). beta is clamped to [-0.012, 0] and falls back to -0.0065 C/m
	// with too little elevation variance or land.
	void localBaselineTemperature(const Grid& temperature, const Grid& elevation, int32 win,
	                              float fallbackThreshold, Grid& outTSea, Grid& outBeta);
}
