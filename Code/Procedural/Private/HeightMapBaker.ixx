export module Procedural:HeightMapBaker;

import Core;
import Core.glm;
import Threading;
export import Settings.Terrain; // WaterReach, FlowField
import :TerrainSampler;

export namespace Procedural
{
	// A shipped terrain-data bake, shared out for CPU consumers (the ocean's buoyancy sampling and
	// wind-steering votes read the near cascade). Held by shared_ptr: the streamer replaces the whole
	// object when a re-bake ships, so a consumer's copy of the pointer stays valid across the swap.
	// Texel layout matches the GPU map (terrain_height.inc.glsl): cascade-major, res^2 RGBA floats per
	// cascade - R = terrain height (world Y), G = water surface level, B = 4x8 packed bits (flow
	// direction in bits 8-15; bit-cast, never float arithmetic), A = macro altitude.
	struct BakedTerrainData
	{
		oc::vector<float> texels;
		glm::vec2 center = glm::vec2(0.0f);
		glm::vec2 ranges = glm::vec2(0.0f); // world size per cascade
		uint32 res = 0;
		uint32 cascades = 0;
	};

	// Sinks the water level of texels that no ocean reaches (the rule: TerrainDataMap.md). `texels` is one cascade,
	// res*res*channels with height at [0] and water level at [1]. Lakes (not at sea level) are left alone.
	inline void applyWaterReach(float* texels, uint32 res, uint32 channels, double texelSize,
	                            float seaLevel, const WaterReach& cfg)
	{
		if (channels < 2 || cfg.drop <= 0.0f || cfg.radius <= 0.0f)
			return;
		const size_t n = (size_t)res * res;
		// Seed: submerged by at least swashDepth at sea level. The level test keeps lakes out, the depth test keeps puddles out.
		constexpr float kSeaEps = 0.05f; // matches the shader's seaFade toe (ocean_wave.inc.glsl)
		const float seedLevel = seaLevel - oc::max(cfg.swashDepth, 0.0f);
		oc::vector<float> dist(n, FLT_MAX);
		for (size_t i = 0; i < n; ++i)
		{
			const float* t = texels + i * channels;
			if (t[0] <= seedLevel && std::abs(t[1] - seaLevel) <= kSeaEps)
				dist[i] = 0.0f;
		}

		// Two-pass chamfer (within ~8% of Euclidean). Distances are in texels, converted to metres at the end.
		const float d1 = 1.0f, d2 = 1.41421356f;
		const auto relax = [&](size_t idx, size_t from, float w)
		{
			const float v = dist[from];
			if (v != FLT_MAX && v + w < dist[idx])
				dist[idx] = v + w;
		};
		for (uint32 j = 0; j < res; ++j)
			for (uint32 i = 0; i < res; ++i)
			{
				const size_t k = (size_t)j * res + i;
				if (j > 0)             relax(k, k - res, d1);
				if (i > 0)             relax(k, k - 1, d1);
				if (j > 0 && i > 0)    relax(k, k - res - 1, d2);
				if (j > 0 && i + 1 < res) relax(k, k - res + 1, d2);
			}
		for (uint32 j = res; j-- > 0; )
			for (uint32 i = res; i-- > 0; )
			{
				const size_t k = (size_t)j * res + i;
				if (j + 1 < res)              relax(k, k + res, d1);
				if (i + 1 < res)              relax(k, k + 1, d1);
				if (j + 1 < res && i + 1 < res) relax(k, k + res + 1, d2);
				if (j + 1 < res && i > 0)      relax(k, k + res - 1, d2);
			}

		const float r0 = cfg.radius;
		const float r1 = cfg.radius + oc::max(cfg.feather, 1.0f);
		for (size_t i = 0; i < n; ++i)
		{
			float* t = texels + i * channels;
			if (std::abs(t[1] - seaLevel) > kSeaEps) // not the ocean's level: a lake, leave it alone
				continue;
			// Submerged ground is dropped too. FLT_MAX (no ocean in the map) drops the texel fully.
			const float dWorld = dist[i] == FLT_MAX ? FLT_MAX : dist[i] * (float)texelSize;
			const float k = glm::clamp((dWorld - r0) / (r1 - r0), 0.0f, 1.0f);
			t[1] = seaLevel - cfg.drop * (k * k * (3.0f - 2.0f * k));
		}
	}

	// The 8-bit flow-direction encoding both baked layouts share (and the shaders' decode mirrors):
	// 0 = no direction, 1..255 = angle / 2pi over [0, 1) in the world XZ plane (0 = +X). Negative input
	// (the sampler's "no direction") encodes 0.
	inline uint32 encodeFlowAngle01(float angle01)
	{
		return angle01 < 0.0f ? 0u : 1u + (uint32)(glm::clamp(angle01, 0.0f, 1.0f) * 254.0f + 0.5f);
	}
	inline uint32 encodeFlowDir(glm::vec2 dirXZ) // need not be normalized
	{
		const float a01 = std::atan2(dirXZ.y, dirXZ.x) * (1.0f / 6.283185307f);
		return encodeFlowAngle01(a01 - std::floor(a01));
	}

	// Fills the 8-bit flow channel of one baked cascade (see TerrainDataMap.md). Runs AFTER applyWaterReach on purpose:
	// reach drains inland films, so they classify as land here. Authored (river) flow bits are kept.
	inline void applyFlowField(float* texels, uint32 res, uint32 channels, double texelSize,
	                           float seaLevel, const FlowField& cfg)
	{
		if (channels < 4 || cfg.oceanRange <= 0.0f)
			return;
		const size_t n = (size_t)res * res;
		constexpr float kSeaEps = 0.05f; // the same "is this the ocean's level" test as applyWaterReach

		// The 8 flow bits ride bits 8-15 of the bit-cast climate channel (bit ops only - the packed
		// value may form NaN patterns, so no float arithmetic may ever touch it).
		const auto readEnc = [](const float* t) -> uint32
		{
			return (oc::bitCast<uint32>(t[2]) >> 8) & 255u;
		};
		const auto writeEnc = [](float* t, uint32 enc)
		{
			t[2] = oc::bitCast<float>((oc::bitCast<uint32>(t[2]) & ~0x0000FF00u) | (enc << 8));
		};

		// Nearest-land feature transform (dead reckoning, Euclidean scoring).
		constexpr uint32 kNoSeed = 0xFFFFFFFFu;
		oc::vector<uint32> seed(n);  // packed (y << 16 | x) of the nearest non-ocean texel
		oc::vector<float> distSq(n); // squared distance to it, in texels
		enum : uint8 { Land = 0, Shore = 1, OpenOcean = 2 };
		oc::vector<uint8> cls(n);
		for (uint32 j = 0; j < res; ++j)
			for (uint32 i = 0; i < res; ++i)
			{
				const size_t k = (size_t)j * res + i;
				const float* t = texels + k * channels;
				const bool ocean = t[0] < t[1] && std::abs(t[1] - seaLevel) <= kSeaEps;
				seed[k] = ocean ? kNoSeed : (j << 16 | i);
				distSq[k] = ocean ? FLT_MAX : 0.0f;
				cls[k] = ocean ? OpenOcean : Land; // Shore resolves after the transform
			}
		const auto relax = [&](size_t k, int32 x, int32 y, size_t from)
		{
			const uint32 s = seed[from];
			if (s == kNoSeed)
				return;
			const int32 dx = x - (int32)(s & 0xFFFFu), dy = y - (int32)(s >> 16);
			const float d = (float)(dx * dx + dy * dy);
			if (d < distSq[k])
			{
				distSq[k] = d;
				seed[k] = s;
			}
		};
		for (uint32 j = 0; j < res; ++j)
			for (uint32 i = 0; i < res; ++i)
			{
				const size_t k = (size_t)j * res + i;
				if (distSq[k] == 0.0f)
					continue;
				if (j > 0)                relax(k, i, j, k - res);
				if (i > 0)                relax(k, i, j, k - 1);
				if (j > 0 && i > 0)       relax(k, i, j, k - res - 1);
				if (j > 0 && i + 1 < res) relax(k, i, j, k - res + 1);
			}
		for (uint32 j = res; j-- > 0; )
			for (uint32 i = res; i-- > 0; )
			{
				const size_t k = (size_t)j * res + i;
				if (distSq[k] == 0.0f)
					continue;
				if (j + 1 < res)                relax(k, i, j, k + res);
				if (i + 1 < res)                relax(k, i, j, k + 1);
				if (j + 1 < res && i + 1 < res) relax(k, i, j, k + res + 1);
				if (j + 1 < res && i > 0)       relax(k, i, j, k + res - 1);
			}

		// Shore directions as (vector, weight). Land carries weight 0, so the average never pulls toward the beach's downhill.
		const float r1 = cfg.oceanRange;
		const float r0 = glm::max(r1 - glm::max(cfg.oceanFade, 0.0f), 0.0f);
		const glm::vec2 windDir(std::cos(cfg.windAngle), std::sin(cfg.windAngle));
		oc::vector<glm::vec3> field(n, glm::vec3(0.0f));
		for (uint32 j = 0; j < res; ++j)
			for (uint32 i = 0; i < res; ++i)
			{
				const size_t k = (size_t)j * res + i;
				if (distSq[k] == 0.0f || seed[k] == kNoSeed) // land / a map with no land at all
					continue;
				const float dWorld = std::sqrt(distSq[k]) * (float)texelSize;
				if (dWorld > r1)
					continue;
				cls[k] = Shore;
				glm::vec2 dir;
				if (const uint32 enc = readEnc(texels + k * channels); enc != 0)
				{
					const float a = (float)(enc - 1u) * (6.283185307f / 254.0f);
					dir = glm::vec2(std::cos(a), std::sin(a));
				}
				else
				{
					const uint32 s = seed[k];
					dir = glm::normalize(glm::vec2((float)((int32)(s & 0xFFFFu) - (int32)i),
					                               (float)((int32)(s >> 16) - (int32)j)));
					const float f = glm::clamp((dWorld - r0) / glm::max(r1 - r0, 1e-3f), 0.0f, 1.0f);
					const float e = f * f * (3.0f - 2.0f * f);
					dir = dir * (1.0f - e) + windDir * e;
				}
				field[k] = glm::vec3(dir, 1.0f);
			}

		// Separable box average over the shore vectors: running sums per axis, O(n) at any radius.
		const int32 radius = (int32)glm::clamp(cfg.smoothRadius / (float)texelSize + 0.5f, 0.0f, (float)(res / 4));
		if (radius > 0)
		{
			oc::vector<glm::vec3> tmp(n);
			for (uint32 j = 0; j < res; ++j)
			{
				const glm::vec3* src = field.data() + (size_t)j * res;
				glm::vec3* dst = tmp.data() + (size_t)j * res;
				glm::vec3 sum(0.0f);
				for (int32 i = -radius; i < (int32)res; ++i)
				{
					if (i + radius < (int32)res) sum += src[i + radius];
					if (i - radius - 1 >= 0)     sum -= src[i - radius - 1];
					if (i >= 0)                  dst[i] = sum;
				}
			}
			oc::vector<glm::vec3> acc(res, glm::vec3(0.0f)); // per-column running sums, streamed row-major
			for (int32 j = -radius; j < (int32)res; ++j)
			{
				if (j + radius < (int32)res)
				{
					const glm::vec3* row = tmp.data() + (size_t)(j + radius) * res;
					for (uint32 i = 0; i < res; ++i) acc[i] += row[i];
				}
				if (j - radius - 1 >= 0)
				{
					const glm::vec3* row = tmp.data() + (size_t)(j - radius - 1) * res;
					for (uint32 i = 0; i < res; ++i) acc[i] -= row[i];
				}
				if (j >= 0)
					oc::copy(acc.begin(), acc.end(), field.begin() + (size_t)j * res);
			}
		}

		const float gradScale = 1.0f / (2.0f * (float)texelSize);
		for (uint32 j = 0; j < res; ++j)
			for (uint32 i = 0; i < res; ++i)
			{
				const size_t k = (size_t)j * res + i;
				float* t = texels + k * channels;
				if (readEnc(t) != 0)
					continue; // generator-authored flow (rivers) is ground truth - never overwritten
				uint32 enc = 0;
				if (cls[k] == Shore)
				{
					const glm::vec3 f = field[k];
					const glm::vec2 dir = f.z > 0.0f ? glm::vec2(f) * (1.0f / f.z) : glm::vec2(0.0f);
					if (glm::dot(dir, dir) > 0.15f * 0.15f)
						enc = encodeFlowDir(dir);
				}
				else if (cls[k] == Land)
				{
					// Downhill of the baked surface (clamped central differences).
					const float hL = texels[((size_t)j * res + (i > 0 ? i - 1 : 0)) * channels];
					const float hR = texels[((size_t)j * res + (i + 1 < res ? i + 1 : res - 1)) * channels];
					const float hD = texels[((size_t)(j > 0 ? j - 1 : 0) * res + i) * channels];
					const float hU = texels[((size_t)(j + 1 < res ? j + 1 : res - 1) * res + i) * channels];
					const glm::vec2 g = glm::vec2(hR - hL, hU - hD) * gradScale;
					if (glm::dot(g, g) >= cfg.minSlope * cfg.minSlope)
						enc = encodeFlowDir(-g);
				}
				if (enc != 0)
					writeEnc(t, enc);
			}
	}

	// GPU block of the terrain-data map (terrain_height.inc.glsl mirrors it): TERRAIN_GPU_LAYERS layers of res^2 RGBA16 UNORM.
	inline constexpr uint32 TERRAIN_GPU_LAYERS = 3;

	// Fills one cascade's part of the GPU block from its finished CPU texels and sampled points. Returns (lo, scale).
	inline glm::vec2 packTerrainDataGpu(const float* texels, const TerrainPoint* points, uint32 res, uint32 cascade, uint16* gpu)
	{
		const size_t n = (size_t)res * res;
		float lo = FLT_MAX, hi = -FLT_MAX;
		for (size_t i = 0; i < n; ++i)
		{
			const float* t = texels + i * 4;
			lo = glm::min(lo, glm::min(t[0], glm::min(t[1], t[3])));
			hi = glm::max(hi, glm::max(t[0], glm::max(t[1], t[3])));
		}
		const float scale = glm::max(hi - lo, 1e-3f);
		const float inv = 1.0f / scale;
		const auto q = [](float v) { return (uint16)(glm::clamp(v, 0.0f, 1.0f) * 65535.0f + 0.5f); };
		uint16* layer = gpu + (size_t)cascade * n * 4;
		uint16* climate = gpu + (size_t)2 * n * 4 + (size_t)cascade * 2;
		for (size_t i = 0; i < n; ++i)
		{
			const float* t = texels + i * 4;
			const TerrainPoint& p = points[i];
			layer[i * 4 + 0] = q((t[0] - lo) * inv);
			layer[i * 4 + 1] = q((t[1] - lo) * inv);
			layer[i * 4 + 2] = q(p.fogThickness);
			layer[i * 4 + 3] = q((t[3] - lo) * inv);
			climate[i * 4 + 0] = q(temperatureTo01(p.temperatureSeaLevel));
			climate[i * 4 + 1] = q(p.humidity);
		}
		return glm::vec2(lo, scale);
	}

	// Async single-bake driver for camera-centred terrain height snapshots, one bake in flight. Re-bakes when the sampler,
	// the ranges or the camera (a quarter of the finest range) change. A new sampler ships a quick Coarse pass first.
	// A bake whose inputs go stale is cancelled. See TerrainDataMap.md.
	class HeightMapBaker
	{
	public:
		struct Baked
		{
			oc::vector<float> texels;
			// GPU block (packTerrainDataGpu), terrain-data layout only. Decode: (near lo, near scale, far lo, far scale).
			oc::vector<uint16> gpuTexels;
			glm::vec4 gpuDecode = glm::vec4(0.0f);
			glm::vec2 center = glm::vec2(0.0f);
			glm::vec2 ranges = glm::vec2(0.0f); // world size per cascade (y = x when single-cascade)
		};

		// Polls the in-flight bake; returns true when a completed bake ships. active = false drops it and invalidates.
		// numCascades <= 2. channels: 1 = height, 2 = height + water, 4 = the terrain-data layout (see TerrainDataMap.md).
		// Keep calling update() until an in-flight bake drains.
		bool inFlight() const { return m_bakeInFlight; }
		// Whether the ACTIVE map's near cascade is the Full-detail one (false = the quick coarse pass).
		bool activeNearIsFull() const { return m_valid && m_active.fullNear; }

		bool update(Baked& out, bool active, const oc::shared_ptr<const ITerrainSampler>& maps,
			const glm::vec2& camXZ, glm::vec2 ranges, uint32 res, uint32 numCascades, uint32 channels = 1,
			const WaterReach* waterReach = nullptr, const FlowField* flowField = nullptr)
		{
			bool shipped = false;
			if (m_bakeInFlight && m_bakeCounter.isDone())
			{
				oc::vector<float> texels = oc::move(m_bake->result);
				const bool cancelled = m_bake->cancel.load(oc::memory_order_relaxed);
				m_bakeInFlight = false;
				// A bake finishing after its consumer got disabled, or after its inputs went stale, is dropped.
				if (active && !cancelled)
				{
					out.texels = oc::move(texels);
					out.gpuTexels = oc::move(m_bake->gpuResult);
					out.gpuDecode = m_bake->gpuDecode;
					out.center = m_pending.center;
					out.ranges = m_pending.ranges;
					m_active = m_pending;
					m_valid = true;
					shipped = true;
				}
			}
			if (!active)
			{
				m_valid = false;
				if (m_bakeInFlight)
					m_bake->cancel.store(true, oc::memory_order_relaxed); // nothing will consume it
				return false;
			}

			ranges.x = glm::max(ranges.x, 1.0f);
			ranges.y = numCascades > 1 ? glm::max(ranges.y, ranges.x) : ranges.x;
			// The reach rule is BAKED INTO the water-level channel, so changing it invalidates the map
			// same way a new sampler or range does.
			const WaterReach reachNow = waterReach ? *waterReach : WaterReach{};
			const bool reachOnNow = waterReach != nullptr;
			const FlowField flowNow = flowField ? *flowField : FlowField{};
			const bool flowOnNow = flowField != nullptr;
			const auto stale = [&](const Inputs& in)
			{
				const glm::vec2 drift = glm::abs(camXZ - in.center);
				return in.maps != maps.get()
					|| in.ranges != ranges
					|| in.reachOn != reachOnNow
					|| (reachOnNow && !(in.reach == reachNow))
					|| in.flowOn != flowOnNow
					|| (flowOnNow && !(in.flow == flowNow))
					|| glm::max(drift.x, drift.y) > ranges.x * 0.25f;
			};

			if (m_bakeInFlight) // one bake in flight at a time
			{
				if (stale(m_pending))
					m_bake->cancel.store(true, oc::memory_order_relaxed);
				return shipped;
			}

			const bool activeStale = !m_valid || stale(m_active);
			if (!activeStale && m_active.fullNear)
				return shipped;

			Inputs in;
			if (!activeStale)
			{
				// The quick pass shipped and still fits: upgrade it in place - same centre, near at Full.
				in = m_active;
				in.fullNear = true;
			}
			else
			{
				// Snap to the COARSEST cascade's texel lattice so re-bakes reproduce identical values.
				const float texel = ranges[numCascades > 1 ? 1 : 0] / float(res);
				in.center = glm::floor(camXZ / texel + 0.5f) * texel;
				in.ranges = ranges;
				in.maps = maps.get();
				in.reach = reachNow;
				in.reachOn = reachOnNow;
				in.flow = flowNow;
				in.flowOn = flowOnNow;
				// Quick (Coarse) pass only for a sampler this baker has not shipped yet.
				in.fullNear = m_valid && m_active.maps == maps.get();
			}
			m_pending = in;
			// The bake parameters exceed the job's 64-byte inline capture - box them (result rides
			// in the same box, written before the counter signals; read only after isDone).
			m_bake = oc::make_shared<BakeJob>();
			m_bake->maps = maps;
			m_bake->in = in;
			m_bake->res = res;
			m_bake->numCascades = numCascades;
			m_bake->channels = channels;
			m_bakeInFlight = true;
			Globals::jobSystem.submit([bake = m_bake]() {

				const oc::shared_ptr<const ITerrainSampler>& maps = bake->maps;
				const glm::vec2 center = bake->in.center, ranges = bake->in.ranges;
				const uint32 res = bake->res, numCascades = bake->numCascades, channels = bake->channels;
				const bool applyReach = bake->in.reachOn, applyFlow = bake->in.flowOn;
				const WaterReach reach = bake->in.reach;
				const FlowField flow = bake->in.flow;
				oc::vector<float> heights((size_t)numCascades * res * res * channels);
				oc::vector<TerrainPoint> points; // reused across cascades
				const bool gpuBlock = channels == 4 && numCascades == 2;
				oc::vector<uint16> gpu(gpuBlock ? (size_t)TERRAIN_GPU_LAYERS * res * res * 4 : 0);
				glm::vec4 gpuDecode(0.0f);
				for (uint32 c = 0; c < numCascades; ++c)
				{
					float* dst = heights.data() + (size_t)c * res * res * channels;
					const double range = (double)ranges[(int)c];
					const double texelSize = range / (double)res;
					const double x0 = (double)center.x - range * 0.5 + texelSize * 0.5; // texel centers
					const double z0 = (double)center.y - range * 0.5 + texelSize * 0.5;
					// Cascade 0 is Full only when fullNear; later cascades ask for Coarse (see ESampleDetail).
					const ESampleDetail detail = (c == 0 && bake->in.fullNear) ? ESampleDetail::Full : ESampleDetail::Coarse;

					// Grid calls per row band, so a cancel lands within one band's tile fetches.
					constexpr uint32 kBandRows = 16;
					points.resize((size_t)res * res);
					bool cancelled = false;
					for (uint32 r0 = 0; r0 < res; r0 += kBandRows)
					{
						const uint32 rows = glm::min(kBandRows, res - r0);
						maps->sampleGrid(x0, z0 + texelSize * (double)r0, texelSize, res, rows,
							oc::span<TerrainPoint>(points.data() + (size_t)r0 * res, (size_t)rows * res), detail);
						if (bake->cancel.load(oc::memory_order_relaxed))
						{
							cancelled = true;
							break;
						}
					}
					if (cancelled)
						break; // the result is never read (update drops a cancelled bake)

					for (uint32 j = 0; j < res; ++j)
						for (uint32 i = 0; i < res; ++i)
						{
							const TerrainPoint& p = points[(size_t)j * res + i];
							float* texel = dst + ((size_t)j * res + i) * channels;
							texel[0] = p.height;
							if (channels > 1)
								texel[1] = p.waterLevel;
							if (channels > 3)
							{
								// Packed climate bits: fog | flow angle | sea-level temperature baseline | humidity. Bit-cast: no float arithmetic
								// anywhere on the path (some packs are NaN patterns). The temperature is the baseline, not a sample.
								const auto q8 = [](float f) { return (uint32)(glm::clamp(f, 0.0f, 1.0f) * 255.0f + 0.5f); };
								const uint32 packed = q8(p.fogThickness)
									| (encodeFlowAngle01(p.flowAngle01) << 8)
									| (q8(temperatureTo01(p.temperatureSeaLevel)) << 16)
									| (q8(p.humidity) << 24);
								texel[2] = oc::bitCast<float>(packed);
								texel[3] = p.altitude; // macro elevation (terrain coloring)
							}
						}
					// The water channel is the sampler's value, with no post-processing (a land-burial dive sagged the far sea: tried, dropped).
					// The one exception is applyWaterReach, which needs the grid.
					if (applyReach)
						applyWaterReach(dst, res, channels, texelSize, maps->seaLevel(), reach);
					// Flow runs after the reach pass, so drained films point downhill.
					if (applyFlow)
						applyFlowField(dst, res, channels, texelSize, maps->seaLevel(), flow);
					// The GPU block last: its water level is the reach pass's, and the points still hold this cascade.
					if (gpuBlock)
					{
						const glm::vec2 decode = packTerrainDataGpu(dst, points.data(), res, c, gpu.data());
						gpuDecode[(int)c * 2] = decode.x;
						gpuDecode[(int)c * 2 + 1] = decode.y;
					}
				}
				bake->result = oc::move(heights);
				bake->gpuResult = oc::move(gpu);
				bake->gpuDecode = gpuDecode;
			}, { "HeightMapBaker::update", EProfileCategory::Procedural }, EJobPriority::Low, &m_bakeCounter);
			return shipped;
		}

		bool hasActiveMap() const { return m_valid; }

		// Teardown cancels an in-flight bake before waiting, so it never sits behind a cold pass.
		~HeightMapBaker()
		{
			if (m_bake)
				m_bake->cancel.store(true, oc::memory_order_relaxed);
			Globals::jobSystem.wait(m_bakeCounter);
		}

	private:
		// Everything a bake is a function of. Compared to decide staleness.
		struct Inputs
		{
			const ITerrainSampler* maps = nullptr; // identity only (never dereferenced)
			glm::vec2 center = glm::vec2(0.0f);
			glm::vec2 ranges = glm::vec2(0.0f);
			WaterReach reach;                      // the reach rule baked into the water-level channel
			bool reachOn = false;
			FlowField flow;                        // the flow-direction rule, likewise
			bool flowOn = false;
			bool fullNear = false;                 // near cascade at Full detail (final) vs Coarse (quick pass)
		};
		struct BakeJob
		{
			oc::shared_ptr<const ITerrainSampler> maps;
			Inputs in;
			uint32 res = 0, numCascades = 0, channels = 0;
			oc::atomic<bool> cancel{ false };
			oc::vector<float> result;
			oc::vector<uint16> gpuResult;
			glm::vec4 gpuDecode = glm::vec4(0.0f);
		};
		oc::shared_ptr<BakeJob> m_bake;
		JobCounter m_bakeCounter;
		bool m_bakeInFlight = false;
		Inputs m_pending; // inputs of the IN-FLIGHT bake
		Inputs m_active;  // inputs of the ACTIVE (shipped) map
		bool m_valid = false;
	};
}
