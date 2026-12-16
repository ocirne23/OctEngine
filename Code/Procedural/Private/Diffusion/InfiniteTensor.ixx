export module Procedural:Diffusion.InfiniteTensor;

import Core;
import :Diffusion.Tensor;

// Lazy infinite-tensor graph: a tensor is a tile function over an infinite window grid, evaluated on demand and memoised.
// Overlapping windows are SUMMED; nothing here knows about blending. Each stage emits C+1 channels (the data channels
// pre-multiplied by a tent window, plus the weight), so the sum is (sum of w*v, sum of w) and consumers divide.
// Hence the `w > 1e-6f` guards in WorldPipeline.
export namespace Procedural::Diffusion
{
	// Window index key (ndim <= 4), trivially copyable and hashable.
	struct WindowKey
	{
		int32 v[4] = { 0, 0, 0, 0 };

		bool operator==(const WindowKey& o) const
		{
			return v[0] == o.v[0] && v[1] == o.v[1] && v[2] == o.v[2] && v[3] == o.v[3];
		}
	};

	struct WindowKeyHash
	{
		size_t operator()(const WindowKey& k) const
		{
			uint64 h = 1469598103934665603ull;
			for (int32 i = 0; i < 4; i++)
			{
				h ^= (uint64)(uint32)k.v[i];
				h *= 1099511628211ull;
			}
			return (size_t)h;
		}
	};

	class MemoryTileStore;

	// windowIndex -> tile. args[depIdx] is this window's slice of dependency depIdx. A FAILED window is an EMPTY tensor
	// (ndim 0): it is not cached, so the next request computes it again.
	using TensorFn = oc::function<FloatTensor(oc::span<const int32> windowIndex, oc::span<const FloatTensor> args)>;
	// Batched variant. args is DEP-MAJOR: args[depIdx][batchIdx].
	using BatchTensorFn = oc::function<oc::vector<FloatTensor>(
		oc::span<const WindowKey> windowIndices, oc::span<const oc::vector<FloatTensor>> args)>;

	class InfiniteTensor
	{
	public:
		// Returns a tensor of shape (end - start), materialising the tiles needed and summing every overlapping window.
		// Coordinates are in this tensor's pixel space and may be negative.
		FloatTensor getSlice(oc::span<const int32> start, oc::span<const int32> end);

	private:
		friend class MemoryTileStore;
		InfiniteTensor() = default;

		// Materialises every window of the given pixel ranges, depth-first. Deps get the exact per-window range list,
		// not a bounding-box union (a union computes windows that intersect nothing).
		void ensureComputedRanges(const oc::vector<oc::vector<Range>>& pixelRanges);
		void computeSingle(const WindowKey& windowIndex);
		void computeBatched(const oc::vector<WindowKey>& pending);
		void validateOutputShape(const FloatTensor& t) const;

		oc::string m_id;
		int32 m_ndim = 0;
		TensorFn m_fn;
		BatchTensorFn m_batchFn;
		int32 m_batchSize = 0;
		bool m_windowFailed = false; // a window of this tensor failed since the current getSlice began
		TensorWindow m_outputWindow;
		oc::vector<InfiniteTensor*> m_deps;      // non-owning; the store owns every tensor
		oc::vector<TensorWindow> m_depWindows;
		size_t m_cacheLimitBytes = (size_t)-1;
		MemoryTileStore* m_store = nullptr;
	};

	// Owns every InfiniteTensor and a per-tensor access-ordered LRU of computed windows.
	// NOT thread-safe, as in the reference: callers serialise. TerrainGenV3 does this with one inference thread, which is required.
	class MemoryTileStore
	{
	public:
		MemoryTileStore() = default;
		MemoryTileStore(const MemoryTileStore&) = delete;
		MemoryTileStore& operator=(const MemoryTileStore&) = delete;

		InfiniteTensor* getOrCreate(oc::string_view id, int32 ndim, TensorFn fn, const TensorWindow& outputWindow,
		                            oc::span<InfiniteTensor* const> deps, oc::span<const TensorWindow> depWindows,
		                            size_t cacheLimitBytes);
		InfiniteTensor* getOrCreateBatched(oc::string_view id, int32 ndim, BatchTensorFn fn,
		                                   const TensorWindow& outputWindow,
		                                   oc::span<InfiniteTensor* const> deps, oc::span<const TensorWindow> depWindows,
		                                   size_t cacheLimitBytes, int32 batchSize);

		// Monotonic lifetime stat: counts cache INSERTIONS, not tile-function invocations. Survives clearAllCaches.
		uint64 getTotalComputedWindowCount() const { return m_totalComputedWindowCount; }
		void clearAllCaches();
		size_t getResidentBytes() const;

	private:
		friend class InfiniteTensor;

		struct Entry
		{
			WindowKey key;
			FloatTensor tensor;
		};
		struct Cache
		{
			// front = least recently used, back = most recent. Splicing never invalidates the iterators held in `map`.
			oc::list<Entry> lru;
			oc::unordered_map<WindowKey, oc::list<Entry>::iterator, WindowKeyHash> map;
			size_t bytes = 0;
		};

		// Promotes to most-recently-used.
		const FloatTensor* getCachedWindow(const oc::string& id, const WindowKey& key);
		// Does NOT promote. Phase 1 probes with this and phase 2 reads with getCachedWindow, so a window is promoted once per slice.
		bool isWindowCached(const oc::string& id, const WindowKey& key) const;
		void cacheWindow(const oc::string& id, const WindowKey& key, FloatTensor&& t);
		void evictIfNeeded(const oc::string& id, size_t limitBytes);

		oc::unordered_map<oc::string, Cache> m_caches;
		oc::vector<oc::unique_ptr<InfiniteTensor>> m_tensors;
		oc::unordered_map<oc::string, InfiniteTensor*> m_byId;
		uint64 m_totalComputedWindowCount = 0;
	};
}
