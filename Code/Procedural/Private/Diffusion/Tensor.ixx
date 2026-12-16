export module Procedural:Diffusion.Tensor;

import Core;

// Plain data: no laziness, no caching.
export namespace Procedural::Diffusion
{
	// Half-open pixel interval [start, stop). Window index ranges are inclusive: keep the two straight.
	struct Range
	{
		int32 start = 0;
		int32 stop = 0;

		int32 count() const { return stop - start; }
	};

	// Row-major float buffer, always ndim 3: (channel, row, col). data is written in place by the stage tile functions.
	class FloatTensor
	{
	public:
		FloatTensor() = default;
		// Zero-initialised - the accumulate semantics of addFrom depend on it.
		explicit FloatTensor(oc::span<const int32> shape);

		int32 ndim() const { return (int32)m_shape.size(); }
		size_t byteSize() const { return data.size() * sizeof(float); }
		const oc::vector<int32>& shape() const { return m_shape; }
		const oc::vector<int32>& strides() const { return m_strides; }

		oc::vector<float> data;

		// data[dstRegion] += src.data[srcRegion]: it ACCUMULATES, which is why overlapping windows blend (see InfiniteTensor).
		void addFrom(const FloatTensor& src, oc::span<const Range> dstRegion, oc::span<const Range> srcRegion);

	private:
		oc::vector<int32> m_shape;
		oc::vector<int32> m_strides;
	};

	// Window index -> pixel bounds: bounds[d] = [i[d]*stride[d] + offset[d], + size[d]).
	// Windows overlap when stride < size; the overlap is what gets blended.
	class TensorWindow
	{
	public:
		TensorWindow() = default;
		explicit TensorWindow(oc::span<const int32> size);
		TensorWindow(oc::span<const int32> size, oc::span<const int32> stride);
		TensorWindow(oc::span<const int32> size, oc::span<const int32> stride, oc::span<const int32> offset);

		int32 ndim() const { return (int32)m_size.size(); }
		const oc::vector<int32>& size() const { return m_size; }

		// Pixel bounds covered by a window index. out must have ndim entries.
		void getBounds(oc::span<const int32> windowIndex, oc::span<Range> out) const;

		// Inclusive window-index range whose windows intersect pixelRange.
		void getLowestIntersection(oc::span<const Range> pixelRange, oc::span<int32> out) const;
		void getHighestIntersection(oc::span<const Range> pixelRange, oc::span<int32> out) const;

	private:
		oc::vector<int32> m_size;
		oc::vector<int32> m_stride;
		oc::vector<int32> m_offset;
	};

	// Visit every window index in the INCLUSIVE box [lo, hi], last dim varying fastest. Returns without
	// calling fn if the box is empty in any dimension.
	void iterateWindows(oc::span<const int32> lo, oc::span<const int32> hi,
	                    const oc::function<void(oc::span<const int32>)>& fn);
}
