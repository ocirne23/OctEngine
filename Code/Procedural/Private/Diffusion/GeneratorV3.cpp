module;

#include <zstd/zstd.h>
#include <immintrin.h>

module Procedural;

import Core;
import File;
import Core.Log;
import Threading;
import :GeneratorV3;
import :Noise;
import :Diffusion.Laplacian;
import :Diffusion.ModelAssets;
import :Diffusion.Onnx;
import :Diffusion.Pipeline;
import :Diffusion.Rng;
import :Diffusion.Tensor;
import :TerrainSampler;

namespace Procedural
{
	namespace
	{
		using namespace Procedural::Diffusion;

		// Full-detail tile: native model pixels (30 m each by default), so one tile is 7.68 km.
		constexpr int32 TILE = 256;
		constexpr int32 HALO = 1; // one pixel each side, so bilinear/gradient never crosses a tile edge
		constexpr int32 TILE_W = TILE + 2 * HALO;

		// Coarse tile: the coarse stage's lattice (256 native pixels per pixel), so 64 pixels span ~491 km at 30 m/px.
		// A wide-area query resolves to a few of these instead of thousands of full tiles.
		constexpr int32 CTILE = 64;
		constexpr int32 CHALO = 1;
		constexpr int32 CTILE_W = CTILE + 2 * CHALO;

		// One cached rectangle of the field. Both detail levels share this shape; `width` says which.
		struct FieldTile
		{
			oc::vector<float> elev;    // metres in the MODEL's frame, SIGNED (seabed stays negative)
			oc::vector<float> macro;   // the COARSE stage's surface (7.68 km/px), resampled to this tile
			// Degrees C at sea level (TerrainPoint::temperatureSeaLevel). Temperature at height is this + cfg.lapseRate x elevation.
			oc::vector<float> tempSea;
			oc::vector<float> precip;  // mm/yr
			int32 width = 0;            // TILE_W or CTILE_W
		};
		using FieldTilePtr = oc::shared_ptr<const FieldTile>;

		uint64 tileKey(int32 ti, int32 tj)
		{
			return ((uint64)(uint32)ti << 32) | (uint64)(uint32)tj;
		}

		// -------------------------------------------------------------------------------------------------
		// Disk tile cache: Local/Diffusion/<seed>/{full|coarse}_x<j>_z<i>.tile (cwd is Assets/). Inference is deterministic
		// per (seed, precision, tile): a cached tile is a read, not diffusion. fp16 has its own folder: precision changes the terrain.
		// -------------------------------------------------------------------------------------------------
		constexpr uint32 TILE_CACHE_MAGIC = 0x43445456; // 'VTDC'
		// Bump when FieldTile's layout or anything that shapes its content changes: stale files regenerate in place.
		// The format is in Generator.md (The tile caches).
		constexpr uint32 TILE_CACHE_VERSION = 4;
		constexpr int32 TILE_CACHE_ZSTD_LEVEL = 9; // written once: a little more than default

		enum class EPlaneCodec : uint8
		{
			Stored = 0, // raw quantized values, n * (bytes per value)
			Zstd = 1,   // zstd(delta [+ byte-split when 16-bit])
		};

		// Quantized plane -> delta bytes (16-bit additionally byte-split: lo half, then hi half), and
		// back. Wraparound arithmetic makes the roundtrip exact for any input.
		void deltaSplit16(const uint16* q, size_t n, uint8* out)
		{
			uint16 prev = 0;
			for (size_t i = 0; i < n; i++)
			{
				const uint16 d = (uint16)(q[i] - prev);
				prev = q[i];
				out[i] = (uint8)(d & 0xFF);
				out[n + i] = (uint8)(d >> 8);
			}
		}
		void delta8(const uint8* q, size_t n, uint8* out)
		{
			uint8 prev = 0;
			for (size_t i = 0; i < n; i++)
			{
				out[i] = (uint8)(q[i] - prev);
				prev = q[i];
			}
		}

		// Running sum of 16 wrapping uint16 deltas, continued from `carry`, which it advances. 8-bit planes use it too.
		inline __m256i prefixSum16(__m256i x, __m256i& carry)
		{
			x = _mm256_add_epi16(x, _mm256_slli_si256(x, 2));
			x = _mm256_add_epi16(x, _mm256_slli_si256(x, 4));
			x = _mm256_add_epi16(x, _mm256_slli_si256(x, 8));
			// The low lane's total (its element 7) into every element of the high lane.
			__m256i lo = _mm256_permute2x128_si256(x, x, 0x08); // [0, x.lo]
			lo = _mm256_shufflehi_epi16(lo, 0xFF);
			x = _mm256_add_epi16(x, _mm256_unpackhi_epi64(lo, lo));
			x = _mm256_add_epi16(x, carry);
			__m256i c = _mm256_shufflehi_epi16(x, 0xFF);
			c = _mm256_unpackhi_epi64(c, c);
			carry = _mm256_permute2x128_si256(c, c, 0x11); // element 15 everywhere
			return x;
		}

		// THE ONE DEQUANTIZATION: delta bytes -> floats. The loader and the writer's roundtrip both decode through here, so RAM and
		// disk hold bit-identical tiles (the crack-free borders rest on that).
		void decodePlane(const uint8* in, size_t n, bool eightBit, float minV, float step, float* out)
		{
			const __m256 vMin = _mm256_set1_ps(minV), vStep = _mm256_set1_ps(step);
			const __m256i mask8 = _mm256_set1_epi16(0xFF);
			__m256i carry = _mm256_setzero_si256();
			const auto block = [&](__m128i lo, __m128i hi, float* dst)
			{
				__m256i x = eightBit ? _mm256_cvtepu8_epi16(lo)
				                     : _mm256_set_m128i(_mm_unpackhi_epi8(lo, hi), _mm_unpacklo_epi8(lo, hi));
				x = prefixSum16(x, carry);
				if (eightBit)
					x = _mm256_and_si256(x, mask8);
				const __m256 f0 = _mm256_cvtepi32_ps(_mm256_cvtepu16_epi32(_mm256_castsi256_si128(x)));
				const __m256 f1 = _mm256_cvtepi32_ps(_mm256_cvtepu16_epi32(_mm256_extracti128_si256(x, 1)));
				_mm256_storeu_ps(dst, _mm256_fmadd_ps(f0, vStep, vMin));
				_mm256_storeu_ps(dst + 8, _mm256_fmadd_ps(f1, vStep, vMin));
			};
			const uint8* hiBytes = in + n; // the 16-bit planes' high bytes follow their low bytes
			size_t i = 0;
			for (; i + 16 <= n; i += 16)
				block(_mm_loadu_si128((const __m128i*)(in + i)),
				      eightBit ? _mm_setzero_si128() : _mm_loadu_si128((const __m128i*)(hiBytes + i)), out + i);
			if (i < n)
			{
				// Tail: the same block, zero-padded.
				alignas(16) uint8 lo[16] = {}, hi[16] = {};
				alignas(32) float tmp[16];
				const size_t rem = n - i;
				std::memcpy(lo, in + i, rem);
				if (!eightBit)
					std::memcpy(hi, hiBytes + i, rem);
				block(_mm_load_si128((const __m128i*)lo), _mm_load_si128((const __m128i*)hi), tmp);
				std::memcpy(out + i, tmp, rem * sizeof(float));
			}
		}

		struct TileCacheHeader
		{
			uint32 magic = 0;
			uint32 version = 0;
			uint64 seed = 0;
			int32 ti = 0;
			int32 tj = 0;
			int32 width = 0;
			uint32 pad = 0;
		};

		oc::string tileCachePath(uint64 seed, bool fp16, bool coarse, int32 ti, int32 tj)
		{
			// j <-> x, i <-> z: the same axis convention sampleFromBlock documents.
			return FileSystem::join(FileSystem::join("Local/Diffusion",
					fp16 ? oc::format("{}_fp16", seed) : oc::format("{}", seed)),
				oc::format("{}_x{}_z{}.tile", coarse ? "coarse" : "full", tj, ti));
		}

		// The file is read and written whole through FileSystem and parsed from memory.
		struct ByteReader
		{
			const oc::vector<uint8>& data;
			size_t cursor = 0;
			bool ok = true;
			bool read(void* dst, size_t bytes)
			{
				if (!ok || cursor + bytes > data.size())
					return ok = false;
				std::memcpy(dst, data.data() + cursor, bytes);
				cursor += bytes;
				return true;
			}
			bool atEnd() const { return cursor == data.size(); }
		};
		struct ByteWriter
		{
			oc::vector<uint8> data;
			void write(const void* src, size_t bytes)
			{
				const uint8* p = (const uint8*)src;
				data.insert(data.end(), p, p + bytes);
			}
		};

		struct PlaneHeader
		{
			float minV = 0.0f;
			float maxV = 0.0f;
		};

		// The file's fixed plane schema - order and bit depth. Loader and writer MUST agree; a change here
		// is a TILE_CACHE_VERSION bump.
		struct PlaneSchema
		{
			oc::vector<float> FieldTile::* plane;
			bool eightBit;
		};
		constexpr PlaneSchema TILE_PLANES[] = {
			{ &FieldTile::elev,    false }, // geometry: 8 bits would terrace metres-high steps
			{ &FieldTile::macro,   false }, // crag relief reference: same reason
			{ &FieldTile::tempSea, true  }, // consumers are 8-bit anyway (baked map channel)
			{ &FieldTile::precip,  true  }, // humidity is 8-bit anyway
		};

		FieldTilePtr loadTileFromDisk(const oc::string& path, uint64 seed, int32 ti, int32 tj,
		                              int32 expectWidth)
		{
			// Tile IO runs on the diffusion job (never the main thread) - the FileSystem assert covers it.
			oc::vector<uint8> bytes;
			if (!FileSystem::readFileBytes(path, bytes) || bytes.empty())
				return nullptr;
			ByteReader f{ bytes };

			TileCacheHeader h;
			f.read(&h, sizeof(h));
			// A mismatch is a miss, not an error: the tile regenerates and overwrites the file.
			if (!f.ok || h.magic != TILE_CACHE_MAGIC || h.version != TILE_CACHE_VERSION
				|| h.seed != seed || h.ti != ti || h.tj != tj || h.width != expectWidth)
				return nullptr;

			const size_t plane = (size_t)h.width * h.width;
			auto t = oc::make_shared<FieldTile>();
			t->width = h.width;
			oc::vector<uint8> raw(plane * 2); // the plane's delta bytes, decodePlane's input
			// One decompression context for the whole file: ZSTD_decompress makes (and frees) one per call.
			ZSTD_DCtx* dctx = ZSTD_createDCtx();
			struct DCtxFree
			{
				ZSTD_DCtx* c;
				~DCtxFree() { ZSTD_freeDCtx(c); }
			} dctxFree{ dctx };
			for (const PlaneSchema& ps : TILE_PLANES)
			{
				const size_t rawBytes = ps.eightBit ? plane : plane * 2;
				PlaneHeader ph;
				uint8 codec = 0;
				uint32 payloadSize = 0;
				f.read(&ph, sizeof(ph));
				f.read(&codec, sizeof(codec));
				f.read(&payloadSize, sizeof(payloadSize));
				if (!f.ok || payloadSize == 0 || payloadSize > rawBytes)
					return nullptr;

				if (f.cursor + payloadSize > bytes.size())
					return nullptr;
				const uint8* payload = bytes.data() + f.cursor; // decoded in place, no copy
				f.cursor += payloadSize;
				if ((EPlaneCodec)codec == EPlaneCodec::Stored)
				{
					// Rare (a plane zstd could not shrink): recoded to the delta form so it decodes like the rest.
					if (payloadSize != rawBytes)
						return nullptr;
					if (ps.eightBit)
						delta8(payload, plane, raw.data());
					else
					{
						oc::vector<uint16> q16(plane);
						std::memcpy(q16.data(), payload, rawBytes);
						deltaSplit16(q16.data(), plane, raw.data());
					}
				}
				else if ((EPlaneCodec)codec == EPlaneCodec::Zstd)
				{
					const size_t n = ZSTD_decompressDCtx(dctx, raw.data(), rawBytes, payload, payloadSize);
					if (ZSTD_isError(n) || n != rawBytes)
						return nullptr;
				}
				else
					return nullptr;

				// The writer's roundtrip decodes through the same decodePlane with the same step expression.
				const float maxQ = ps.eightBit ? 255.0f : 65535.0f;
				const float step = (ph.maxV - ph.minV) / maxQ;
				oc::vector<float>& v = (*t).*ps.plane;
				v.resize(plane);
				decodePlane(raw.data(), plane, ps.eightBit, ph.minV, step, v.data());
			}
			// Exactly at the end means the file is whole; anything left over is truncation or garbage.
			if (!f.ok || !f.atEnd())
				return nullptr;
			return t;
		}

		// NOT const: every plane is roundtripped through its quantized form in place, so the tile the RAM
		// cache ends up holding is exactly what a later load returns.
		void saveTileToDisk(const oc::string& path, FieldTile& t, uint64 seed,
		                    int32 ti, int32 tj)
		{
			FileSystem::createDirectories(FileSystem::parentPath(path));

			ByteWriter f; // built in memory, written in one go below
			TileCacheHeader h;
			h.magic = TILE_CACHE_MAGIC;
			h.version = TILE_CACHE_VERSION;
			h.seed = seed;
			h.ti = ti;
			h.tj = tj;
			h.width = t.width;
			f.write(&h, sizeof(h));

			const size_t plane = (size_t)t.width * t.width;
			oc::vector<uint16> q16(plane);
			oc::vector<uint8> q8(plane), raw(plane * 2);
			oc::vector<uint8> comp(ZSTD_compressBound(plane * 2));
			for (const PlaneSchema& ps : TILE_PLANES)
			{
				oc::vector<float>& v = t.*ps.plane;
				float lo = v[0], hi = v[0];
				for (float x : v)
				{
					lo = oc::min(lo, x);
					hi = oc::max(hi, x);
				}
				const PlaneHeader ph{ lo, hi };
				f.write(&ph, sizeof(ph));
				const float maxQ = ps.eightBit ? 255.0f : 65535.0f;
				const float range = hi - lo;
				const float scale = range > 0.0f ? maxQ / range : 0.0f;
				const float step = range / maxQ; // the loader's expression, reused for the roundtrip
				for (size_t i = 0; i < plane; i++)
				{
					const uint32 qi = (uint32)oc::min(maxQ, std::round((v[i] - lo) * scale));
					if (ps.eightBit)
						q8[i] = (uint8)qi;
					else
						q16[i] = (uint16)qi;
				}

				const size_t rawBytes = ps.eightBit ? plane : plane * 2;
				if (ps.eightBit)
					delta8(q8.data(), plane, raw.data());
				else
					deltaSplit16(q16.data(), plane, raw.data());
				// The roundtrip: the loader's own decode of these bytes, so RAM holds what a later load returns.
				decodePlane(raw.data(), plane, ps.eightBit, lo, step, v.data());
				const size_t n = ZSTD_compress(comp.data(), comp.size(), raw.data(), rawBytes,
				                               TILE_CACHE_ZSTD_LEVEL);
				// Per plane the smaller form wins: a file is never larger than stored.
				if (!ZSTD_isError(n) && n < rawBytes)
				{
					const uint8 codec = (uint8)EPlaneCodec::Zstd;
					const uint32 payloadSize = (uint32)n;
					f.write(&codec, sizeof(codec));
					f.write(&payloadSize, sizeof(payloadSize));
					f.write(comp.data(), n);
				}
				else
				{
					const uint8 codec = (uint8)EPlaneCodec::Stored;
					const uint32 payloadSize = (uint32)rawBytes;
					f.write(&codec, sizeof(codec));
					f.write(&payloadSize, sizeof(payloadSize));
					f.write(ps.eightBit ? (const void*)q8.data() : (const void*)q16.data(), rawBytes);
				}
			}
			// A short write fails the loader's size probe, so the worst case is a regenerate.
			if (!FileSystem::writeFileBytes(path, f.data))
				Log::warning(oc::format("[Diffusion] tile cache write failed: {}", path));
		}

		// -------------------------------------------------------------------------------------------------
		// The process-lifetime runtime: models load once and are reseeded, never rebuilt. Every TerrainGenV3 shares it.
		// -------------------------------------------------------------------------------------------------
		class DiffusionRuntime
		{
		public:
			static DiffusionRuntime& get(); // namespace-scope global, not a function-local static (/Zc:threadSafeInit-)

			void beginLoad()
			{
				std::lock_guard<std::mutex> lk(m_loadMutex);
				if (!m_loadEnabled)
				{
					// Model loading switched off: serve the tile caches only, never touch the weights.
					if (!m_loadStarted || m_cacheOnly.load(oc::memory_order_acquire))
						enterCacheOnlyLocked();
					return;
				}
				if (m_loadStarted && !m_cacheOnly.load(oc::memory_order_acquire))
					return;
				// Leave the cache-only state FIRST: samplers see not-ready until the load lands.
				if (m_loader.joinable())
					m_loader.join();
				m_cacheOnly.store(false, oc::memory_order_release);
				m_loadStarted = true;
				// Loading takes seconds: keep it off the main thread.
				m_loader = std::thread([this]() { loadWorker(); });
			}

			// Drops the pipeline (the weights) and serves the tile caches only.
			void unloadModels()
			{
				std::lock_guard<std::mutex> lk(m_loadMutex);
				if (!m_loadStarted || m_cacheOnly.load(oc::memory_order_acquire))
					return;
				if (m_loader.joinable())
					m_loader.join(); // a load still in flight finishes first (seconds at most)
				{
					JobMutex::Scope pk(m_pipelineMutex); // waits out an inference in flight
					m_pipeline.reset();
				}
				m_ready.store(false, oc::memory_order_release);
				m_cacheOnly.store(true, oc::memory_order_release);
				setStatus("Models unloaded - serving the tile cache only");
				Log::info("[Diffusion] models unloaded (disk/RAM tile cache only)");
			}

			// The "Load models" switch. Off: unloads and never loads; the caches answer, and a tile not on disk is a null tile.
			void setLoadEnabled(bool enabled)
			{
				bool unload = false;
				{
					std::lock_guard<std::mutex> lk(m_loadMutex);
					if (m_loadEnabled == enabled)
						return;
					m_loadEnabled = enabled;
					if (!enabled)
					{
						if (!m_loadStarted)
							enterCacheOnlyLocked(); // nothing loaded yet: straight to the caches
						else
							unload = !m_cacheOnly.load(oc::memory_order_acquire);
					}
					else if (m_cacheOnly.load(oc::memory_order_acquire))
					{
						// Leave the cache-only state here, so isReady() is already false for the rebuild that waits for the load.
						m_cacheOnly.store(false, oc::memory_order_release);
						m_loadStarted = false; // the next beginLoad starts it
					}
					Log::info(enabled ? "[Diffusion] model loading enabled"
					                  : "[Diffusion] model loading disabled - using the tile cache only");
				}
				if (unload)
					unloadModels(); // takes m_loadMutex itself; joins a load in flight
			}
			bool isLoadEnabled() const
			{
				std::lock_guard<std::mutex> lk(m_loadMutex);
				return m_loadEnabled;
			}

			bool isReady() const { return m_ready.load(oc::memory_order_acquire); }
			bool isCacheOnly() const { return m_cacheOnly.load(oc::memory_order_acquire); }
			// Sampling is valid: the models are up, OR unloaded with the caches still serving.
			bool canSample() const { return isReady() || isCacheOnly(); }
			bool hasFailed() const { return m_failed.load(oc::memory_order_acquire); }
			// The model's own resolution, in metres per pixel (30 in the shipped config).
			float nativeResolution() const { return m_nativeResolution.load(oc::memory_order_relaxed); }
			// Native pixels per coarse pixel (256 in the shipped config).
			int32 nativePerCoarsePixel() const { return m_nativePerCoarse.load(oc::memory_order_relaxed); }
			// The precision the disk cache folder is named for (the request-side mirror).
			bool activeFp16() const { return m_activeFp16.load(oc::memory_order_relaxed); }

			oc::string statusText() const
			{
				if (m_ready.load(oc::memory_order_acquire))
					return "Ready";
				if (m_cacheOnly.load(oc::memory_order_acquire))
					return "Models unloaded - serving the tile cache only";
				std::lock_guard<std::mutex> lk(m_statusMutex);
				if (m_failed.load(oc::memory_order_acquire))
					return m_assets.error().empty() ? "Failed - see log" : m_assets.error();
				return m_status;
			}

			// Blocking on a miss. Serialised through m_pipelineMutex: the tile store is not thread-safe.
			FieldTilePtr fetchTile(int32 ti, int32 tj);
			// The full tile's disk-cache file exists for the active seed and precision (a stale file counts). Disk access.
			bool isTileCached(int32 ti, int32 tj) const
			{
				return FileSystem::exists(tileCachePath(m_activeSeed.load(oc::memory_order_relaxed),
					m_activeFp16.load(oc::memory_order_relaxed), false, ti, tj));
			}
			// Coarse-stage counterpart: blocking, but far cheaper per unit area.
			FieldTilePtr fetchCoarseTile(int32 ti, int32 tj);

			void setSeed(uint64 seed)
			{
				// Mirror first, before the readiness check: the disk cache builds its paths from it without the pipeline lock.
				m_activeSeed.store(seed, oc::memory_order_relaxed);
				if (!isReady())
					return;
				JobMutex::Scope lk(m_pipelineMutex);
				if (seed == m_pipeline->seed())
					return;
				m_pipeline->setSeed(seed);
				{
					std::lock_guard<std::mutex> ck(m_cacheMutex);
					m_cache.clear();
					m_coarseCache.clear();
				}
				Log::info(oc::format("[Diffusion] reseeded to {}", seed));
			}

			TerrainGenV3::TileStats tileStats()
			{
				TerrainGenV3::TileStats s;
				{
					std::lock_guard<std::mutex> ck(m_cacheMutex);
					s.resident = (uint32)m_cache.order.size();
					s.maxResident = (uint32)oc::max(4, m_maxTiles);
				}
				s.hits = m_statHits.load(oc::memory_order_relaxed);
				s.diskLoads = m_statDiskLoads.load(oc::memory_order_relaxed);
				s.generated = m_statGenerated.load(oc::memory_order_relaxed);
				return s;
			}

			void setMaxResidentTiles(int32 n)
			{
				std::lock_guard<std::mutex> ck(m_cacheMutex);
				m_maxTiles = oc::max(4, n);
				evictLocked();
			}

			// Unlike setSeed, this reloads the models: precision is a property of the model file. isReady() drops and comes back.
			void setPrecision(EPrecision p)
			{
				std::lock_guard<std::mutex> lk(m_loadMutex);
				m_activeFp16.store(p == EPrecision::Fp16, oc::memory_order_relaxed); // disk-cache path mirror
				if (p == m_precision)
					return;
				if (!m_loadStarted || m_cacheOnly.load(oc::memory_order_acquire))
				{
					// Nothing to reload: loadWorker reads the precision when a load starts. The cached tiles are the other precision's folder.
					m_precision = p;
					std::lock_guard<std::mutex> ck(m_cacheMutex);
					m_cache.clear();
					m_coarseCache.clear();
					return;
				}

				// Join first: the old worker may still be building a pipeline with the old precision.
				if (m_loader.joinable())
					m_loader.join();
				m_precision = p;

				m_ready.store(false, oc::memory_order_release);
				m_failed.store(false, oc::memory_order_release);
				setStatus("Reloading models...");
				{
					// Waits out inference in flight. Fetches then see a null pipeline and return no tile.
					JobMutex::Scope pk(m_pipelineMutex);
					m_pipeline.reset();
				}
				{
					// The weights changed, so every cached tile is from the wrong model.
					std::lock_guard<std::mutex> ck(m_cacheMutex);
					m_cache.clear();
					m_coarseCache.clear();
				}
				Log::info(oc::format("[Diffusion] switching to {} - reloading models",
				                      p == EPrecision::Fp16 ? "fp16" : "fp32"));
				m_loader = std::thread([this]() { loadWorker(); });
			}

			// Constructed only as g_diffusionRuntime.
			DiffusionRuntime() = default;
			DiffusionRuntime(const DiffusionRuntime&) = delete;
			~DiffusionRuntime()
			{
				if (m_loader.joinable())
					m_loader.join();
			}

		private:

			void setStatus(oc::string_view s)
			{
				std::lock_guard<std::mutex> lk(m_statusMutex);
				m_status.assign(s.data(), s.size());
			}

			// Caller holds m_loadMutex; nothing is loaded or loading.
			void enterCacheOnlyLocked()
			{
				if (m_cacheOnly.load(oc::memory_order_acquire))
					return;
				m_ready.store(false, oc::memory_order_release);
				m_cacheOnly.store(true, oc::memory_order_release);
				setStatus("Model loading disabled - serving the tile cache only");
			}

			void loadWorker()
			{
				Globals::profiler.registerThread("V3 Loader", Profiler::SORT_KEY_BACKGROUND + 2);
				ProfileScope scope("DiffusionRuntime::loadWorker", EProfileCategory::Procedural);

				setStatus("Locating models...");
				if (!m_assets.load(EAssetSet::Full))
				{
					m_failed.store(true, oc::memory_order_release);
					return;
				}
				m_nativeResolution.store(m_assets.config().nativeResolution, oc::memory_order_relaxed);
				m_nativePerCoarse.store(32 * m_assets.config().latentCompression, oc::memory_order_relaxed);

				// Read without m_loadMutex: setPrecision writes it only with no loader running (it joins first).
				const EPrecision precision = m_precision;
				if (precision == EPrecision::Fp16 && !ModelAssets::hasFp16Models(EAssetSet::Full))
					Log::warning("[Diffusion] fp16 requested but some *_fp16.onnx models are missing or are "
					             "unfetched git-lfs pointers - those stages stay fp32. Try 'git lfs pull', or "
					             "regenerate them with Tools/convert_models_fp16.py.");

				setStatus("Loading models onto the GPU...");
				auto p = oc::make_unique<WorldPipeline>();
				if (!p->initialize(m_seedAtLoad, m_assets.config(), m_assets.data(),
				                   EInferenceDevice::Gpu, /*coarseOnly*/ false, precision))
				{
					m_failed.store(true, oc::memory_order_release);
					return;
				}
				{
					JobMutex::Scope lk(m_pipelineMutex);
					// The disk cache labels saves with this, not the request-side mirror: a precision flip cannot file a tile under the wrong folder.
					m_pipelinePrecision = precision;
					m_pipeline = oc::move(p);
				}
				m_ready.store(true, oc::memory_order_release);
				Log::info("[Diffusion] V3 terrain ready");
			}

			// Access-ordered LRU: splicing on touch is O(1) and keeps the map's iterators valid.
			struct Lru
			{
				struct Entry
				{
					uint64 key;
					FieldTilePtr value;
				};
				oc::list<Entry> order; // front = least recently used
				oc::unordered_map<uint64, oc::list<Entry>::iterator> map;

				FieldTilePtr get(uint64 key)
				{
					auto it = map.find(key);
					if (it == map.end())
						return nullptr;
					order.splice(order.end(), order, it->second);
					return it->second->value;
				}
				void put(uint64 key, FieldTilePtr v)
				{
					auto it = map.find(key);
					if (it != map.end())
					{
						it->second->value = oc::move(v);
						order.splice(order.end(), order, it->second);
						return;
					}
					order.push_back(Entry{ key, oc::move(v) });
					map[key] = oc::prev(order.end());
				}
				void trim(size_t maxSize)
				{
					while (order.size() > maxSize)
					{
						map.erase(order.front().key);
						order.pop_front();
					}
				}
				void clear()
				{
					order.clear();
					map.clear();
				}
			};

			void evictLocked()
			{
				m_cache.trim((size_t)oc::max(4, m_maxTiles));
				// Coarse tiles are ~52 KB and cover hundreds of km: a small fixed budget, never evicted by full-detail pressure.
				m_coarseCache.trim(64);
			}

			ModelAssets m_assets;
			std::thread m_loader;
			mutable std::mutex m_loadMutex;
			bool m_loadStarted = false;
			bool m_loadEnabled = true; // guarded by m_loadMutex; see setLoadEnabled
			uint64 m_seedAtLoad = 1337;
			EPrecision m_precision = EPrecision::Fp32; // guarded by m_loadMutex; see setPrecision
			oc::atomic<bool> m_ready{ false };
			oc::atomic<bool> m_cacheOnly{ false }; // see unloadModels: no pipeline, the caches still serve
			oc::atomic<bool> m_failed{ false };
			oc::atomic<float> m_nativeResolution{ 30.0f };
			oc::atomic<int32> m_nativePerCoarse{ 256 };
			mutable std::mutex m_statusMutex;
			oc::string m_status;

			// The pipeline is single-threaded: this lock IS the inference thread. A JobMutex parks a job's fiber during a cold-tile wait.
			JobMutex m_pipelineMutex;
			oc::unique_ptr<WorldPipeline> m_pipeline;
			EPrecision m_pipelinePrecision = EPrecision::Fp32; // guarded by m_pipelineMutex; see loadWorker

			// Request-side mirrors for disk-cache paths, read without the pipeline lock. A load that races a reseed just misses.
			oc::atomic<uint64> m_activeSeed{ 1337 };
			oc::atomic<bool> m_activeFp16{ false };

			std::mutex m_cacheMutex;
			Lru m_cache;
			Lru m_coarseCache;
			int32 m_maxTiles = 64;
			oc::atomic<uint64> m_statHits{ 0 }, m_statDiskLoads{ 0 }, m_statGenerated{ 0 }; // full tiles: tileStats
			// Dedups concurrent requests for one tile: joiners park on its JobEvent.
			struct PendingTile
			{
				JobEvent done;
				FieldTilePtr result;
			};
			oc::unordered_map<uint64, oc::shared_ptr<PendingTile>> m_pending;
			std::mutex m_pendingMutex;
		};

		// The runtime, in plain static init (.CRT$XCU, see InitSeg.h): destroyed after Globals::terrain, whose destructor joins
		// the pump jobs that call fetchTile. Not a function-local static: that would be destroyed first at exit.
#ifdef _MSC_VER
		DiffusionRuntime g_diffusionRuntime;
		DiffusionRuntime& DiffusionRuntime::get() { return g_diffusionRuntime; }
#else
		// Linux: no destructor here; the lifetime is g_diffusionRuntimeLifetime's (GeneratorV3.ixx).
		alignas(DiffusionRuntime) unsigned char g_diffusionRuntimeStorage[sizeof(DiffusionRuntime)];
		DiffusionRuntime& DiffusionRuntime::get() { return *std::launder(reinterpret_cast<DiffusionRuntime*>(g_diffusionRuntimeStorage)); }
#endif

		FieldTilePtr DiffusionRuntime::fetchTile(int32 ti, int32 tj)
		{
			const uint64 key = tileKey(ti, tj);
			{
				std::lock_guard<std::mutex> ck(m_cacheMutex);
				if (FieldTilePtr hit = m_cache.get(key))
				{
					m_statHits.fetch_add(1, oc::memory_order_relaxed);
					return hit;
				}
			}

			// Not resident. Claim the generation, or join whoever already claimed it, so N concurrent
			// callers cause one generation rather than N.
			oc::shared_ptr<PendingTile> pending;
			oc::shared_ptr<oc::function<FieldTilePtr()>> ownerTask;
			bool owner = false;
			{
				std::lock_guard<std::mutex> pk(m_pendingMutex);
				auto it = m_pending.find(key);
				if (it != m_pending.end())
				{
					pending = it->second;
				}
				else
				{
					auto task = oc::make_shared<oc::function<FieldTilePtr()>>([this, ti, tj]() -> FieldTilePtr
					{
						// Disk first, without the pipeline lock. The post-load mirror re-check drops a tile whose seed was changed meanwhile.
						{
							const uint64 seed = m_activeSeed.load(oc::memory_order_relaxed);
							const bool fp16 = m_activeFp16.load(oc::memory_order_relaxed);
							FieldTilePtr t = loadTileFromDisk(tileCachePath(seed, fp16, false, ti, tj),
							                                  seed, ti, tj, TILE_W);
							if (t && m_activeSeed.load(oc::memory_order_relaxed) == seed)
							{
								m_statDiskLoads.fetch_add(1, oc::memory_order_relaxed);
								return t;
							}
						}

						const int32 i1 = ti * TILE - HALO, i2 = (ti + 1) * TILE + HALO;
						const int32 j1 = tj * TILE - HALO, j2 = (tj + 1) * TILE + HALO;

						// One inference at a time: the tile store is not thread-safe. Only the pipeline call is locked.
						oc::vector<float> elev, climate, macro;
						uint64 seed;
						bool fp16;
						{
							JobMutex::Scope lk(m_pipelineMutex);
							if (!m_pipeline)
								return nullptr;
							if (!m_pipeline->get(i1, j1, i2, j2, /*withClimate*/ true, elev, climate, &macro))
								return nullptr;
							// Labeled from the pipeline itself, never the mirrors.
							seed = m_pipeline->seed();
							fp16 = m_pipelinePrecision == EPrecision::Fp16;
						}

						const size_t plane = (size_t)TILE_W * TILE_W;
						auto t = oc::make_shared<FieldTile>();
						t->width = TILE_W;
						t->elev = oc::move(elev);
						t->macro = oc::move(macro);
						t->precip.assign(climate.begin() + (ptrdiff_t)(2 * plane),
						                 climate.begin() + (ptrdiff_t)(3 * plane));
						// Recover the sea-level baseline once: computeClimate built temp as tSea + beta*max(0, elev), so this is exact.
						t->tempSea.resize(plane);
						const float* temp = climate.data();                     // channel 0
						const float* beta = climate.data() + (size_t)4 * plane; // channel 4 = lapse rate
						for (size_t i = 0; i < plane; i++)
							t->tempSea[i] = temp[i] - beta[i] * oc::max(0.0f, t->elev[i]);

						saveTileToDisk(tileCachePath(seed, fp16, false, ti, tj), *t, seed, ti, tj);
						m_statGenerated.fetch_add(1, oc::memory_order_relaxed);
						return t;
					});
					pending = oc::make_shared<PendingTile>();
					m_pending[key] = pending;
					ownerTask = task;
					owner = true;
				}
			}

			// The claimant generates; the others wait on the event. A dedicated inference thread would only add a hop per tile.
			if (!owner)
			{
				// Joiners park on the tile's event.
				pending->done.wait();
				return pending->result;
			}

			FieldTilePtr tile = pending->result = (*ownerTask)();

			if (tile)
			{
				// Cache first: late callers hit it.
				std::lock_guard<std::mutex> ck(m_cacheMutex);
				m_cache.put(key, tile);
				evictLocked();
			}
			{
				std::lock_guard<std::mutex> pk(m_pendingMutex);
				m_pending.erase(key);
			}
			pending->done.signal(); // joiners read pending->result, ordered by the event
			return tile;
		}

		FieldTilePtr DiffusionRuntime::fetchCoarseTile(int32 ti, int32 tj)
		{
			const uint64 key = tileKey(ti, tj);
			{
				std::lock_guard<std::mutex> ck(m_cacheMutex);
				if (FieldTilePtr hit = m_coarseCache.get(key))
					return hit;
			}

			// Disk before the pipeline lock, same shape as fetchTile's load (including the mirror re-check).
			{
				const uint64 seed = m_activeSeed.load(oc::memory_order_relaxed);
				const bool fp16 = m_activeFp16.load(oc::memory_order_relaxed);
				FieldTilePtr t = loadTileFromDisk(tileCachePath(seed, fp16, true, ti, tj),
				                                  seed, ti, tj, CTILE_W);
				if (t && m_activeSeed.load(oc::memory_order_relaxed) == seed)
				{
					std::lock_guard<std::mutex> ck(m_cacheMutex);
					m_coarseCache.put(key, t);
					evictLocked();
					return t;
				}
			}

			// No pending-dedup, unlike fetchTile: a racing pair is a rare, small waste.
			// Padded by the regression window: the coarse tensor carries no lapse rate, so this path regresses its own.
			constexpr int32 CBETA_WIN = 15;             // same window computeClimate regresses over
			constexpr int32 CBETA_PAD = CBETA_WIN / 2;  // 7
			const int32 i0 = ti * CTILE - CHALO, i1 = (ti + 1) * CTILE + CHALO;
			const int32 j0 = tj * CTILE - CHALO, j1 = (tj + 1) * CTILE + CHALO;

			// The pipeline lock covers only the slice fetch; the decode, regression and save run unlocked.
			FloatTensor slice;
			uint64 seed;
			bool fp16;
			{
				JobMutex::Scope lk(m_pipelineMutex);
				if (!m_pipeline)
					return nullptr;
				{
					// Someone may have filled it while we waited on the pipeline lock.
					std::lock_guard<std::mutex> ck(m_cacheMutex);
					if (FieldTilePtr hit = m_coarseCache.get(key))
						return hit;
				}
				if (!m_pipeline->getCoarseSlice(i0 - CBETA_PAD, j0 - CBETA_PAD, i1 + CBETA_PAD, j1 + CBETA_PAD, slice))
					return nullptr; // an inference failed: neither cached nor saved, so the next request retries
				seed = m_pipeline->seed();
				fp16 = m_pipelinePrecision == EPrecision::Fp16;
			}

			FieldTilePtr tile;
			{
				const int32 pw = CTILE_W + 2 * CBETA_PAD;
				const size_t pplane = (size_t)pw * pw;
				const size_t plane = (size_t)CTILE_W * CTILE_W;
				assert(slice.data.size() == 7 * pplane);

				// Decode the padded region once: signed elevation, and a sea-level-clamped copy for the regression (lapse is for land only).
				Grid pTemp(pw, pw), pElevLand(pw, pw);
				oc::vector<float> pElev(pplane), pPrecip(pplane);
				for (size_t i = 0; i < pplane; i++)
				{
					const float w = slice.data[6 * pplane + i];
					const float inv = (w > 1e-6f) ? 1.0f / w : 0.0f;
					// Undo the signed-sqrt compression, keeping the SIGN: the fog and ocean need the seabed.
					const float e = slice.data[0 * pplane + i] * inv;
					pElev[i] = (e > 0.0f ? 1.0f : (e < 0.0f ? -1.0f : 0.0f)) * e * e;
					pTemp.data[i] = slice.data[2 * pplane + i] * inv;
					pPrecip[i] = slice.data[4 * pplane + i] * inv;
					const float el = oc::max(0.0f, e);
					pElevLand.data[i] = el * el;
				}

				Grid tSea, betaG;
				localBaselineTemperature(pTemp, pElevLand, CBETA_WIN, 0.02f, tSea, betaG);
				assert(tSea.h == CTILE_W && tSea.w == CTILE_W);

				auto t = oc::make_shared<FieldTile>();
				t->width = CTILE_W;
				t->elev.resize(plane);
				t->tempSea.resize(plane);
				t->precip.resize(plane);
				for (int32 r = 0; r < CTILE_W; r++)
					for (int32 c = 0; c < CTILE_W; c++)
					{
						const size_t dst = (size_t)r * CTILE_W + c;
						const size_t src = (size_t)(r + CBETA_PAD) * pw + (c + CBETA_PAD);
						t->elev[dst] = pElev[src];
						t->precip[dst] = pPrecip[src];
						// The fitted baseline, as the full path's tile build recovers it. The raw coarse temperature disagreed by 1.53 C mean (8.9 C max).
						t->tempSea[dst] = tSea.at(r, c);
					}
				// Here macro == elev (the coarse level is the macro surface), so both detail levels hand the shader the same reference.
				t->macro = t->elev;
				tile = t;

				// Labeled from the pipeline, as in fetchTile.
				saveTileToDisk(tileCachePath(seed, fp16, true, ti, tj), *t, seed, ti, tj);
			}

			std::lock_guard<std::mutex> ck(m_cacheMutex);
			m_coarseCache.put(key, tile);
			evictLocked();
			return tile;
		}
	}

#ifndef _MSC_VER
	DiffusionRuntimeLifetime::DiffusionRuntimeLifetime()
	{
		std::construct_at(reinterpret_cast<DiffusionRuntime*>(g_diffusionRuntimeStorage));
	}
	DiffusionRuntimeLifetime::~DiffusionRuntimeLifetime()
	{
		std::destroy_at(&DiffusionRuntime::get());
	}
#endif

	// =====================================================================================================
	// TerrainGenV3
	// =====================================================================================================

	// One evaluation of the diffusion field at a world position.
	struct TerrainGenV3::Sample
	{
		float elev = 0.0f;     // metres in the MODEL's frame (before worldScale/heightScale)
		float macro = 0.0f;    // the low-frequency band of elev, same frame
		float tempSea = 15.0f; // C, the SEA-LEVEL baseline (see FieldTile::tempSea)
		float precip = 800.0f; // mm/yr
		float slope = 0.0f;    // m/m in WORLD space (already through worldScale * heightScale)
		bool valid = false;
	};

	// A block of tiles covering a query region, fetched up front (one lock per tile), then sampled without locks.
	struct TerrainGenV3::TileBlock
	{
		oc::vector<FieldTilePtr> tiles; // row-major over [ti0, ti0+th) x [tj0, tj0+tw)
		int32 ti0 = 0, tj0 = 0, tw = 0, th = 0;
		int32 span = 0;                  // lattice pixels per tile (TILE or CTILE)
		int32 halo = 0;
		// lattice coordinate = world * scale + offset.
		// The coarse lattice is pixel-centred: native/S would shift the whole coarse field by half a coarse pixel (3.8 km at 30 m/px).
		double latticeScale = 0.0;
		double latticeOffset = 0.0;
		// The origin is applied here, at the one world -> lattice mapping. Detail and climate noise stay in engine coordinates.
		double originX = 0.0;
		double originZ = 0.0;
		bool coarse = false;

		double latticeX(double worldX) const { return (worldX + originX) * latticeScale + latticeOffset; }
		double latticeZ(double worldZ) const { return (worldZ + originZ) * latticeScale + latticeOffset; }
		double worldPerLattice() const { return latticeScale > 0.0 ? 1.0 / latticeScale : 0.0; }

		const FieldTile* tileAt(int32 ti, int32 tj) const
		{
			const int32 ri = ti - ti0, rj = tj - tj0;
			if (ri < 0 || ri >= th || rj < 0 || rj >= tw)
				return nullptr;
			return tiles[(size_t)ri * tw + rj].get();
		}
	};

	// Uniform world scale (see TerrainConfigV3::metersPerPixel).
	float TerrainGenV3::worldScale() const { return worldScale(m_cfg.metersPerPixel); }
	// Model metres -> world metres.
	float TerrainGenV3::vertScale() const { return worldScale() * m_cfg.heightScale; }

	// Resolve every tile a world-space rect touches. Returns false if the models aren't up yet.
	bool TerrainGenV3::resolveBlock(double x0, double z0, double x1, double z1, bool coarse, TileBlock& out) const
	{
		DiffusionRuntime& rt = DiffusionRuntime::get();
		if (!rt.canSample())
			return false;

		out.coarse = coarse;
		out.span = coarse ? CTILE : TILE;
		out.halo = coarse ? CHALO : HALO;
		out.originX = (double)m_cfg.originX;
		out.originZ = (double)m_cfg.originZ;

		if (!coarse)
		{
			out.latticeScale = (double)m_invMpp;
			out.latticeOffset = 0.0;
		}
		else
		{
			const int32 npc = rt.nativePerCoarsePixel();
			if (npc <= 0)
				return false;
			// coarse = (native + 0.5)/npc - 0.5, matching WorldPipeline::computeClimate exactly.
			out.latticeScale = (double)m_invMpp / (double)npc;
			out.latticeOffset = 0.5 / (double)npc - 0.5;
		}
		if (out.latticeScale <= 0.0)
			return false;

		// +-1 lattice pixel of slack so the bilinear/gradient taps at the rect's edge stay in range.
		const int32 j0 = (int32)std::floor(out.latticeX(x0)) - 1;
		const int32 j1 = (int32)std::floor(out.latticeX(x1)) + 1;
		const int32 i0 = (int32)std::floor(out.latticeZ(z0)) - 1;
		const int32 i1 = (int32)std::floor(out.latticeZ(z1)) + 1;

		out.ti0 = floorDiv(i0, out.span);
		out.tj0 = floorDiv(j0, out.span);
		out.th = floorDiv(i1, out.span) - out.ti0 + 1;
		out.tw = floorDiv(j1, out.span) - out.tj0 + 1;
		if (out.th <= 0 || out.tw <= 0)
			return false;

		out.tiles.assign((size_t)out.th * out.tw, nullptr);
		for (int32 ti = 0; ti < out.th; ti++)
			for (int32 tj = 0; tj < out.tw; tj++)
			{
				if (!coarse && m_cfg.bounded)
				{
					// Outside the generated bounds no full tile is fetched: the slot stays null and samples fall back to the coarse stage.
					double xx0, zz0, xx1, zz1;
					fullTileWorldRect(out.ti0 + ti, out.tj0 + tj, xx0, zz0, xx1, zz1);
					if (xx1 <= (double)m_cfg.boundsMinX || xx0 >= (double)m_cfg.boundsMaxX
						|| zz1 <= (double)m_cfg.boundsMinZ || zz0 >= (double)m_cfg.boundsMaxZ)
						continue;
				}
				out.tiles[(size_t)ti * out.tw + tj] = coarse
					? rt.fetchCoarseTile(out.ti0 + ti, out.tj0 + tj)
					: rt.fetchTile(out.ti0 + ti, out.tj0 + tj);
			}
		return true;
	}

	// Sample a point from an already-resolved block. No locks, no fetches.
	TerrainGenV3::Sample TerrainGenV3::sampleFromBlock(const TileBlock& b, double worldX, double worldZ) const
	{
		Sample s;
		// j <-> x, i <-> z (the pipeline's i is the row axis).
		const double nj = b.latticeX(worldX);
		const double ni = b.latticeZ(worldZ);
		const int32 j0 = (int32)std::floor(nj);
		const int32 i0 = (int32)std::floor(ni);
		const float fj = (float)(nj - (double)j0);
		const float fi = (float)(ni - (double)i0);

		const int32 ti = floorDiv(i0, b.span), tj = floorDiv(j0, b.span);
		const FieldTile* tile = b.tileAt(ti, tj);
		if (!tile)
			return s;

		const int32 w = tile->width;
		const int32 li = i0 - (ti * b.span - b.halo);
		const int32 lj = j0 - (tj * b.span - b.halo);
		assert(li >= 0 && li + 1 < w && lj >= 0 && lj + 1 < w);

		auto bilerp = [&](const oc::vector<float>& v) -> float
		{
			const float a = v[(size_t)li * w + lj];
			const float b2 = v[(size_t)li * w + lj + 1];
			const float c = v[(size_t)(li + 1) * w + lj];
			const float d = v[(size_t)(li + 1) * w + lj + 1];
			return (1 - fi) * ((1 - fj) * a + fj * b2) + fi * ((1 - fj) * c + fj * d);
		};

		s.elev = bilerp(tile->elev);
		s.macro = bilerp(tile->macro);
		s.tempSea = bilerp(tile->tempSea);
		s.precip = bilerp(tile->precip);

		// Central differences -> world slope. The vertical scale cancels worldScale, so compressing the world keeps the slopes.
		const float eL = tile->elev[(size_t)li * w + (lj > 0 ? lj - 1 : lj)];
		const float eR = tile->elev[(size_t)li * w + lj + 1];
		const float eU = tile->elev[(size_t)(li > 0 ? li - 1 : li) * w + lj];
		const float eD = tile->elev[(size_t)(li + 1) * w + lj];
		const float step = 2.0f * (float)b.worldPerLattice(); // world metres between the two taps
		const float vs = vertScale();
		const float dx = (eR - eL) * vs / step;
		const float dz = (eD - eU) * vs / step;
		s.slope = std::sqrt(dx * dx + dz * dz);
		s.valid = true;
		return s;
	}

	// The point path: resolve a one-tile block and sample it.
	TerrainGenV3::Sample TerrainGenV3::sampleField(double worldX, double worldZ, bool coarse) const
	{
		TileBlock b;
		if (!resolveBlock(worldX, worldZ, worldX, worldZ, coarse, b))
			return Sample{};
		Sample s = sampleFromBlock(b, worldX, worldZ);
		// No full tile here: the coarse stage's answer beats a sea-level hole.
		if (!s.valid && !coarse)
		{
			TileBlock cb;
			if (resolveBlock(worldX, worldZ, worldX, worldZ, true, cb))
				s = sampleFromBlock(cb, worldX, worldZ);
		}
		return s;
	}

	// The slope mask: sf^2 * sqrt(sf), so detail ramps in sharply and plains stay perfectly smooth.
	float TerrainGenV3::slopeMask(float slope) const
	{
		const float sf = oc::min(1.0f, slope * m_cfg.detailSlopeGain);
		return sf * sf * std::sqrt(sf);
	}

	// Sub-model-pixel relief in world metres. Wavelengths and amplitudes ride worldScale; heightScale does not touch them.
	float TerrainGenV3::detail(double worldX, double worldZ, float slope) const
	{
		const float mask = slopeMask(slope);
		if (mask <= 0.0f)
			return 0.0f;
		const float scale = worldScale();
		const float fA = 1.0f / (m_cfg.detailWavelengthA * scale);
		const float fB = 1.0f / (m_cfg.detailWavelengthB * scale);
		const float a = m_detailA.fbm((float)(worldX * fA), (float)(worldZ * fA), m_cfg.detailOctavesA);
		const float b = m_detailB.fbm((float)(worldX * fB), (float)(worldZ * fB), m_cfg.detailOctavesB);
		return (a * m_cfg.detailAmplitudeA + b * m_cfg.detailAmplitudeB) * mask * scale;
	}

	// Climate stays in the model's elevation frame: metersPerPixel and heightScale draw the same planet at another size.
	// Only the detail layer adds relief the model never saw, so only it earns a lapse correction.
	// A slow wander in degrees C (see TerrainConfigV3::climateNoiseAmplitudeC). A pure function of world position.
	float TerrainGenV3::climateWander(double worldX, double worldZ) const
	{
		if (m_cfg.climateNoiseAmplitudeC <= 0.0f)
			return 0.0f;
		const float f = 1.0f / oc::max(1.0f, m_cfg.climateNoiseWavelength * worldScale());
		return m_climateNoise.fbm((float)(worldX * f), (float)(worldZ * f), m_cfg.climateNoiseOctaves)
		     * m_cfg.climateNoiseAmplitudeC;
	}

	// The lapse rate, C per model metre: one number for the world (see TerrainConfigV3::lapseRate).
	float TerrainGenV3::lapseOf() const { return oc::min(m_cfg.lapseRate, 0.0f); }

	// The sea-level baseline: what the terrain-data map bakes (TerrainPoint::temperatureSeaLevel). Height-independent terms
	// belong here; the wander rides the baseline, and the snow-line tweak goes into lapseOf.
	float TerrainGenV3::temperatureSeaLevelFrom(double worldX, double worldZ, const Sample& s) const
	{
		// The baseline comes from tile build; this is only the shaping layer: the wander and the planet-wide offset.
		return s.tempSea + climateWander(worldX, worldZ) + m_cfg.temperatureOffset;
	}

	// Temperature at the point's full surface height: the baseline evaluated at this height, so it matches what the map bakes.
	float TerrainGenV3::temperatureFrom(double worldX, double worldZ, const Sample& s, float detailWorldM) const
	{
		const float elevWithDetail = s.elev + detailWorldM / oc::max(0.01f, vertScale());
		return temperatureSeaLevelFrom(worldX, worldZ, s) + lapseOf() * oc::max(0.0f, elevWithDetail);
	}

	float TerrainGenV3::humidityOf(const Sample& s) const
	{
		const float h = s.precip / oc::max(1.0f, m_cfg.precipForFullHumidity) + m_cfg.humidityOffset;
		return oc::clamp(h, 0.0f, 1.0f);
	}

	float TerrainGenV3::fogThicknessOf(double worldX, double worldZ, const Sample& s) const
	{
		const auto step = [](float e0, float e1, float x)
		{
			const float t = oc::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
			return t * t * (3.0f - 2.0f * t);
		};
		// Fog needs air near saturation; warm baselines get less of it.
		const float wet = step(m_cfg.fogHumidityMin, 1.0f, humidityOf(s)) * (1.0f - 0.6f * step(22.0f, 30.0f, s.tempSea));
		if (wet <= 0.0f)
			return 0.0f;
		const float haze = m_cfg.humidFogAmount * wet * wet;

		// Pooled fog: cold air drains into flat-floored hollows below the macro surface, plus low coast. Coarse path: no hollows.
		const float land = s.elev > 0.0f ? 1.0f : 0.0f;
		const float depth = oc::max(1.0f, m_cfg.valleyFogDepth);
		const float hollow = s.macro == s.elev ? 0.15f : step(0.25f * depth, depth, s.macro - s.elev);
		const float flatFloor = 1.0f - step(0.04f, 0.2f, s.slope);
		const float coast = 0.6f * (1.0f - step(0.0f, 0.4f * depth, s.elev));
		const float pool = land * flatFloor * oc::max(hollow, coast);
		if (pool <= 0.0f || m_cfg.fogCoverage <= 0.0f)
			return oc::clamp(haze, 0.0f, 1.0f);

		// Not every hollow is foggy: slow patches (a weather pattern frozen into the map) cover "Fog coverage" of them.
		const float f = 1.0f / oc::max(1.0f, m_cfg.fogPatchWavelength * worldScale());
		const float n = m_fogNoise.fbm((float)(worldX * f), (float)(worldZ * f), 2);
		const float edge = 1.0f - 2.0f * oc::clamp(m_cfg.fogCoverage, 0.0f, 1.0f);
		const float patch = step(edge - 0.2f, edge + 0.2f, n);
		const float valley = m_cfg.valleyFogAmount * wet * pool * patch;
		return oc::clamp(oc::max(haze, valley), 0.0f, 1.0f);
	}

	float TerrainGenV3::fogFalloffOf(float temperature) const
	{
		// Cold air hugs the ground; warm humid air lets fog tower.
		const float t01 = oc::clamp((temperature + 10.0f) / 40.0f, 0.0f, 1.0f);
		return oc::clamp(1.8f - 1.2f * t01, 0.0f, FOG_FALLOFF_MUL_MAX);
	}

	// Everything from one field evaluation. `withDetail` is false on the coarse path: sub-pixel noise is meaningless there.
	void TerrainGenV3::fill(double worldX, double worldZ, const Sample& s, bool withDetail, TerrainPoint& out) const
	{
		if (!s.valid)
		{
			out = TerrainPoint{};
			out.height = m_cfg.seaLevel;
			out.waterLevel = m_cfg.seaLevel;
			return;
		}
		const float d = withDetail ? detail(worldX, worldZ, s.slope) : 0.0f;
		const float vs = vertScale();
		// altitude is the MACRO band, not the full surface: the rock layer keys on (height - altitude).
		// The macro surface, unperturbed. The crag wander lives in the terrain shader (scaled by the local relief, which the
		// coarse level lacks); see terrainSplat / u_terrainTex_cragWanderAmp.
		out.altitude = s.macro * vs;
		out.height = m_cfg.seaLevel + s.elev * vs + d;
		out.waterLevel = m_cfg.seaLevel;
		// What the map bakes. The lapse rate is published once (lapseRatePerMetre), not per point.
		out.temperatureSeaLevel = temperatureSeaLevelFrom(worldX, worldZ, s);
		out.temperature = out.temperatureSeaLevel + lapseOf() * oc::max(0.0f, s.elev + d / oc::max(0.01f, vs));
		out.humidity = humidityOf(s);
		out.fogThickness = fogThicknessOf(worldX, worldZ, s);
		out.fogFalloffMul = fogFalloffOf(out.temperature);
		out.flowAngle01 = -1.0f;
		out.waterKind = out.height < m_cfg.seaLevel ? ETerrainWater::Sea : ETerrainWater::None;
	}

	TerrainGenV3::TerrainGenV3(const TerrainConfigV3& cfg)
		: m_cfg(cfg)
		, m_detailA(cfg.seed * 0x9E3779B9u + 0x51ED2701u)
		, m_detailB(cfg.seed * 0x85EBCA6Bu + 0xC2B2AE35u)
		, m_climateNoise(cfg.seed * 0x27220A95u + 0x165667B1u)
		, m_fogNoise(cfg.seed * 0x2C1B3C6Du + 0x297A2D39u)
	{
		m_cfg.metersPerPixel = oc::max(0.5f, cfg.metersPerPixel);
		m_invMpp = 1.0f / m_cfg.metersPerPixel;

		// Before beginLoad: records the choice, so the first load reads the right weights.
		DiffusionRuntime::get().setPrecision(cfg.useFp16 ? EPrecision::Fp16 : EPrecision::Fp32);
		DiffusionRuntime::get().beginLoad();
		DiffusionRuntime::get().setSeed((uint64)cfg.seed);
		DiffusionRuntime::get().setMaxResidentTiles(cfg.maxResidentTiles);
	}

	void TerrainGenV3::beginLoad() { DiffusionRuntime::get().beginLoad(); }
	float TerrainGenV3::worldScale(float metersPerPixel)
	{
		const float nr = DiffusionRuntime::get().nativeResolution();
		return metersPerPixel / (nr > 0.0f ? nr : 30.0f);
	}
	int32 TerrainGenV3::nativePerCoarsePixel() { return DiffusionRuntime::get().nativePerCoarsePixel(); }
	int32 TerrainGenV3::fullTilePixels() { return TILE; }

	void TerrainGenV3::fullTileRange(double x0, double z0, double x1, double z1,
	                                 int32& outTi0, int32& outTj0, int32& outTi1, int32& outTj1) const
	{
		// The full-detail lattice mapping resolveBlock uses: lattice = (world + origin) * invMpp.
		const double s = (double)m_invMpp;
		outTj0 = floorDiv((int32)std::floor((x0 + (double)m_cfg.originX) * s), TILE);
		outTj1 = floorDiv((int32)std::floor((x1 + (double)m_cfg.originX) * s), TILE);
		outTi0 = floorDiv((int32)std::floor((z0 + (double)m_cfg.originZ) * s), TILE);
		outTi1 = floorDiv((int32)std::floor((z1 + (double)m_cfg.originZ) * s), TILE);
	}

	void TerrainGenV3::fullTileWorldRect(int32 ti, int32 tj, double& outX0, double& outZ0, double& outX1, double& outZ1) const
	{
		const double mpp = (double)m_cfg.metersPerPixel;
		outX0 = (double)tj * TILE * mpp - (double)m_cfg.originX;
		outX1 = (double)(tj + 1) * TILE * mpp - (double)m_cfg.originX;
		outZ0 = (double)ti * TILE * mpp - (double)m_cfg.originZ;
		outZ1 = (double)(ti + 1) * TILE * mpp - (double)m_cfg.originZ;
	}

	bool TerrainGenV3::isFullTileCached(int32 ti, int32 tj) const { return DiffusionRuntime::get().isTileCached(ti, tj); }

	bool TerrainGenV3::hasFullTilesOnDisk(uint32 seed, bool useFp16)
	{
		oc::vector<FileSystem::DirEntry> entries;
		FileSystem::listDirectory(FileSystem::parentPath(tileCachePath((uint64)seed, useFp16, false, 0, 0)), entries);
		for (const FileSystem::DirEntry& e : entries)
			if (e.extension == ".tile" && e.name.find("full_") == 0)
				return true;
		return false;
	}

	void TerrainGenV3::prefetchFullTile(int32 ti, int32 tj) const
	{
		DiffusionRuntime& rt = DiffusionRuntime::get();
		if (rt.isReady())
			(void)rt.fetchTile(ti, tj);
	}
	int32 TerrainGenV3::coarseTilePixels() { return CTILE; }
	float TerrainGenV3::nativeResolution()
	{
		const float nr = DiffusionRuntime::get().nativeResolution();
		return nr > 0.0f ? nr : 30.0f;
	}

	bool TerrainGenV3::fetchCoarseTilePlanes(int32 ti, int32 tj, CoarseFieldPlanes& out) const
	{
		DiffusionRuntime& rt = DiffusionRuntime::get();
		if (!rt.canSample())
			return false;
		const FieldTilePtr t = rt.fetchCoarseTile(ti, tj);
		if (!t)
			return false;
		const size_t n = (size_t)CTILE * CTILE;
		out.elev.resize(n);
		out.tempSea.resize(n);
		out.precip.resize(n);
		for (int32 r = 0; r < CTILE; r++)
			for (int32 c = 0; c < CTILE; c++)
			{
				const size_t dst = (size_t)r * CTILE + c;
				const size_t src = (size_t)(r + CHALO) * CTILE_W + (c + CHALO);
				out.elev[dst] = t->elev[src];
				out.tempSea[dst] = t->tempSea[src];
				out.precip[dst] = t->precip[src];
			}
		return true;
	}

	bool TerrainGenV3::fetchFullTilePlanes(int32 ti, int32 tj, FullFieldPlanes& out) const
	{
		DiffusionRuntime& rt = DiffusionRuntime::get();
		if (!rt.canSample() || !fullTileInBounds(ti, tj))
			return false;
		const FieldTilePtr t = rt.fetchTile(ti, tj);
		if (!t)
			return false;
		const size_t n = (size_t)TILE * TILE;
		out.elev.resize(n);
		out.tempSea.resize(n);
		out.precip.resize(n);
		for (int32 r = 0; r < TILE; r++)
			for (int32 c = 0; c < TILE; c++)
			{
				const size_t dst = (size_t)r * TILE + c;
				const size_t src = (size_t)(r + HALO) * TILE_W + (c + HALO);
				out.elev[dst] = t->elev[src];
				out.tempSea[dst] = t->tempSea[src];
				out.precip[dst] = t->precip[src];
			}
		return true;
	}

	bool TerrainGenV3::fullTileInBounds(int32 ti, int32 tj) const
	{
		if (!m_cfg.bounded)
			return true;
		double x0, z0, x1, z1;
		fullTileWorldRect(ti, tj, x0, z0, x1, z1);
		// The same rule as resolveBlock.
		return !(x1 <= (double)m_cfg.boundsMinX || x0 >= (double)m_cfg.boundsMaxX
			|| z1 <= (double)m_cfg.boundsMinZ || z0 >= (double)m_cfg.boundsMaxZ);
	}

	oc::string TerrainGenV3::tileCacheFolder() const
	{
		const oc::string path = tileCachePath((uint64)m_cfg.seed, DiffusionRuntime::get().activeFp16(), false, 0, 0);
		return FileSystem::parentPath(path);
	}

	// TileBlock's coarse mapping is lattice = (world + origin) / mpp / npc + 0.5 / npc - 0.5; pixel c is lattice c.
	double TerrainGenV3::coarsePixelWorldX(int32 cj) const
	{
		const double npc = (double)DiffusionRuntime::get().nativePerCoarsePixel();
		return (((double)cj + 0.5) * npc - 0.5) * (double)m_cfg.metersPerPixel - (double)m_cfg.originX;
	}
	double TerrainGenV3::coarsePixelWorldZ(int32 ci) const
	{
		const double npc = (double)DiffusionRuntime::get().nativePerCoarsePixel();
		return (((double)ci + 0.5) * npc - 0.5) * (double)m_cfg.metersPerPixel - (double)m_cfg.originZ;
	}

	void TerrainGenV3::setPrecision(bool useFp16)
	{
		DiffusionRuntime::get().setPrecision(useFp16 ? EPrecision::Fp16 : EPrecision::Fp32);
	}
	bool TerrainGenV3::isReady() { return DiffusionRuntime::get().canSample(); }
	bool TerrainGenV3::modelsLoaded() { return DiffusionRuntime::get().isReady(); }
	void TerrainGenV3::unloadModels() { DiffusionRuntime::get().unloadModels(); }
	void TerrainGenV3::setModelLoadingEnabled(bool enabled) { DiffusionRuntime::get().setLoadEnabled(enabled); }
	bool TerrainGenV3::modelLoadingEnabled() { return DiffusionRuntime::get().isLoadEnabled(); }
	void TerrainGenV3::shutdownInference()
	{
		DiffusionRuntime::get().setLoadEnabled(false);
		OnnxModel::releaseEnvironment();
	}
	bool TerrainGenV3::canGenerate() { return modelsLoaded() || (!modelLoadingEnabled() && isReady()); }
	TerrainGenV3::TileStats TerrainGenV3::tileStats() { return DiffusionRuntime::get().tileStats(); }
	bool TerrainGenV3::hasFailed() { return DiffusionRuntime::get().hasFailed(); }
	oc::string TerrainGenV3::statusText() { return DiffusionRuntime::get().statusText(); }

	const TerrainConfigV3& TerrainGenV3::config() const { return m_cfg; }
	float TerrainGenV3::seaLevel() const { return m_cfg.seaLevel; }
	float TerrainGenV3::lapseRatePerMetre() const { return lapseOf(); }

	float TerrainGenV3::sampleAltitude(double worldX, double worldZ) const
	{
		// The macro band (see fill): the smooth surface that height - altitude is measured against.
		const Sample s = sampleField(worldX, worldZ);
		return s.macro * vertScale();
	}

	float TerrainGenV3::sampleHeight(double worldX, double worldZ) const
	{
		const Sample s = sampleField(worldX, worldZ);
		if (!s.valid)
			return m_cfg.seaLevel;
		return m_cfg.seaLevel + s.elev * vertScale()
			+ detail(worldX, worldZ, s.slope);
	}

	float TerrainGenV3::sampleWaterHeight(double, double) const
	{
		// The model's elevation is already relative to sea level, so the sea is exactly seaLevel.
		// Rivers and lakes come from the river system (Rivers.md), not from the generator.
		return m_cfg.seaLevel;
	}

	float TerrainGenV3::sampleHeightAndWater(double worldX, double worldZ, float& outWaterLevel) const
	{
		outWaterLevel = m_cfg.seaLevel;
		return sampleHeight(worldX, worldZ);
	}

	float TerrainGenV3::sampleTemperature(double worldX, double worldZ) const
	{
		const Sample s = sampleField(worldX, worldZ);
		if (!s.valid)
			return 15.0f;
		return temperatureFrom(worldX, worldZ, s, detail(worldX, worldZ, s.slope));
	}

	float TerrainGenV3::sampleHumidity(double worldX, double worldZ) const
	{
		const Sample s = sampleField(worldX, worldZ);
		if (!s.valid)
			return 0.5f;
		return humidityOf(s);
	}

	float TerrainGenV3::sampleFogThickness(double worldX, double worldZ) const
	{
		const Sample s = sampleField(worldX, worldZ);
		if (!s.valid)
			return 0.0f;
		return fogThicknessOf(worldX, worldZ, s);
	}

	float TerrainGenV3::sampleFogHeightFalloff(double worldX, double worldZ) const
	{
		const Sample s = sampleField(worldX, worldZ);
		if (!s.valid)
			return 1.0f;
		// Uses the SHAPED temperature so the fog agrees with the biome splatting rather than the raw model.
		return fogFalloffOf(temperatureFrom(worldX, worldZ, s, detail(worldX, worldZ, s.slope)));
	}

	float TerrainGenV3::sampleFlowAngle01(double, double) const
	{
		// No rivers: the model emits elevation and climate, not a flow network, so the only water is the sea
		// and it takes its direction from the global wind. Matches what fill writes.
		return -1.0f;
	}

	void TerrainGenV3::samplePoint(double worldX, double worldZ, TerrainPoint& out, ESampleDetail detail) const
	{
		const bool coarse = (detail == ESampleDetail::Coarse);
		const Sample s = sampleField(worldX, worldZ, coarse);
		fill(worldX, worldZ, s, /*withDetail*/ !coarse, out);
	}

	void TerrainGenV3::sampleRiverGrid(double, double, double, uint32 resX, uint32 resZ, oc::span<float> outInfluence) const
	{
		for (size_t i = 0; i < (size_t)resX * resZ; i++)
			outInfluence[i] = 0.0f;
	}

	void TerrainGenV3::sampleGrid(double originX, double originZ, double step, uint32 resX, uint32 resZ,
	                              oc::span<TerrainPoint> out, ESampleDetail detail) const
	{
		assert(out.size() >= (size_t)resX * resZ);
		if (resX == 0 || resZ == 0)
			return;

		// Resolves the grid's tiles once (one lock each), then fills without a lock. The per-point base loop would lock per texel.
		const bool coarse = (detail == ESampleDetail::Coarse);
		const double x1 = originX + step * (double)(resX - 1);
		const double z1 = originZ + step * (double)(resZ - 1);

		TileBlock block;
		if (!resolveBlock(originX, originZ, x1, z1, coarse, block))
		{
			// Models not up yet: a flat sea-level world. Callers gate geometry on isReady(), so this only
			// shows up in bakes that raced the load.
			for (uint32 j = 0; j < resZ; j++)
				for (uint32 i = 0; i < resX; i++)
					fill(0.0, 0.0, Sample{}, false, out[(size_t)j * resX + i]);
			return;
		}

		// Absent full tiles are answered from the coarse stage, resolved once per grid.
		bool anyMissing = false;
		for (const FieldTilePtr& tile : block.tiles)
			anyMissing |= tile == nullptr;
		TileBlock coarseBlock;
		const bool haveCoarse = !coarse && anyMissing && resolveBlock(originX, originZ, x1, z1, true, coarseBlock);

		for (uint32 j = 0; j < resZ; j++)
		{
			const double wz = originZ + step * (double)j;
			for (uint32 i = 0; i < resX; i++)
			{
				const double wx = originX + step * (double)i;
				Sample s = sampleFromBlock(block, wx, wz);
				bool withDetail = !coarse;
				if (!s.valid && haveCoarse)
				{
					s = sampleFromBlock(coarseBlock, wx, wz);
					withDetail = false;
				}
				fill(wx, wz, s, withDetail, out[(size_t)j * resX + i]);
			}
			// Lets higher-priority work through between rows. No lock is held here, so a pre-empting sampler cannot deadlock.
			Globals::jobSystem.preemptionPoint();
		}
	}
}
