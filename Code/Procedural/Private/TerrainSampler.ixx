export module Procedural:TerrainSampler;

import Core;

export namespace Procedural
{
	// 8-bit temperature encoding: MIN_C..MAX_C map to 0..255. terrain_height.inc.glsl mirrors it.
	inline constexpr float TEMPERATURE_MIN_C = -25.0f;
	inline constexpr float TEMPERATURE_MAX_C = 50.0f;

	// Humidity [0,1]: 1 = this much annual precipitation or more.
	inline constexpr float HUMIDITY_FULL_PRECIP_MM = 2200.0f;

	// Physical climate to the normalized (t01, h01) space shared by the Placement boxes and the terrain splat. Keep the shader in step.
	constexpr float temperatureTo01(float celsius)
	{
		constexpr float invRange = 1.0f / (TEMPERATURE_MAX_C - TEMPERATURE_MIN_C);
		const float t = (celsius - TEMPERATURE_MIN_C) * invRange;
		return t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
	}
	constexpr float precipTo01(float mmPerYear)
	{
		constexpr float invFull = 1.0f / HUMIDITY_FULL_PRECIP_MM;
		const float h = mmPerYear * invFull;
		return h < 0.0f ? 0.0f : (h > 1.0f ? 1.0f : h);
	}
	// Fog height-falloff multiplier range. Not baked: a pure function of temperature.
	inline constexpr float FOG_FALLOFF_MUL_MAX = 4.0f;

	// Fog height-falloff from temperature: cold air hugs the ground, warm air lets fog tower. Mirrored by
	// terrain_height.inc.glsl - keep them in step.
	constexpr float fogFalloffFromTemperature(float celsius)
	{
		const float t01 = (celsius + 10.0f) * (1.0f / 40.0f);
		const float c = t01 < 0.0f ? 0.0f : (t01 > 1.0f ? 1.0f : t01);
		const float f = 1.8f - 1.2f * c;
		return f < 0.0f ? 0.0f : (f > FOG_FALLOFF_MUL_MAX ? FOG_FALLOFF_MUL_MAX : f);
	}

	// What water a point is under. `waterLevel` is always the sea's; inland water is TerrainPoint::inlandWater (Rivers.md).
	enum class ETerrainWater : uint8
	{
		None,
		Sea,
		Lake,
		River,
	};

	// Every field the terrain-data bake needs, from ONE evaluation.
	struct TerrainPoint
	{
		float height = 0.0f;         // surface Y (m)
		float waterLevel = 0.0f;     // water surface Y (m)
		float altitude = 0.0f;       // macro elevation above sea level (m)
		float temperature = 15.0f;   // degrees CELSIUS
		float humidity = 0.5f;       // [0,1]
		float fogThickness = 0.0f;   // [0,1]
		float fogFalloffMul = 1.0f;  // [0, FOG_FALLOFF_MUL_MAX], 1 = neutral
		// The sea-level baseline: temperature = temperatureSeaLevel + lapse * height above sea level. The map bakes this, not
		// `temperature` (a baked temperature is only valid at its own height).
		float temperatureSeaLevel = 15.0f;
		float flowAngle01 = -1.0f;   // angle/2pi in [0,1), or < 0 for no direction
		// Rivers and lakes (a generator with no inland water leaves these at their defaults).
		float inlandWater = 0.0f;    // the river / lake surface Y (m), valid when waterKind is Lake or River
		float river = 0.0f;          // 0..1: 1 in a channel, fading out over its banks and floodplain
		float riverSpeed = 0.0f;     // that channel's flow speed (m/s, the water ribbons' Manning speed); 0 off rivers and on lakes
		ETerrainWater waterKind = ETerrainWater::None;
		uint8 dryBed = 0;            // 1 in the channel of a dry (ephemeral) river, or on a salt pan
	};

	// Query fidelity: Full = the real field; Coarse = a cheap approximation for bakes spanning tens of km (see CONTEXT.md).
	enum class ESampleDetail : uint8
	{
		Full,
		Coarse
	};

	// The terrain field the generator implements. Pure functions of world position (seeded, thread-safe, world-continuous).
	// A pure interface: nothing has a default (see CONTEXT.md).
	class ITerrainSampler
	{
	public:
		virtual ~ITerrainSampler() = default;

		// Everything at once, from one evaluation.
		virtual void samplePoint(double worldX, double worldZ, TerrainPoint& out,
		                         ESampleDetail = ESampleDetail::Full) const = 0;

		// Regular XZ grid: point (i, j) at (originX + i*step, originZ + j*step), written to out[j*resX + i].
		// Wide-area consumers should prefer this over samplePoint.
		virtual void sampleGrid(double originX, double originZ, double step, uint32 resX, uint32 resZ,
		                        oc::span<TerrainPoint> out, ESampleDetail detail = ESampleDetail::Full) const = 0;

		// River influence alone (TerrainPoint::river) on the sampleGrid layout. A generator with no rivers writes 0.
		virtual void sampleRiverGrid(double originX, double originZ, double step, uint32 resX, uint32 resZ,
		                             oc::span<float> outInfluence) const = 0;

		// Terrain surface height in world meters (Y).
		virtual float sampleHeight(double worldX, double worldZ) const = 0;
		// Water surface height (world Y): the sea, plus whatever elevated water the generator models.
		// Water is present wherever this exceeds sampleHeight.
		virtual float sampleWaterHeight(double worldX, double worldZ) const = 0;
		// Both fields from one evaluation (bakes sampling both per texel use this).
		virtual float sampleHeightAndWater(double worldX, double worldZ, float& outWaterLevel) const = 0;
		virtual float sampleTemperature(double worldX, double worldZ) const = 0; // degrees CELSIUS (baked over TEMPERATURE_MIN_C..MAX_C)
		virtual float sampleHumidity(double worldX, double worldZ) const = 0;   // normalized [0,1] (baked 1:1 - 0 -> 0.0, 255 -> 1.0)
		virtual float sampleFogThickness(double worldX, double worldZ) const = 0; // [0,1] regional fog multiplier
		// Regional multiplier on the global Fog/Height Falloff, [0, FOG_FALLOFF_MUL_MAX] (1 = neutral):
		// lets a generator make fog hug the ground in one region and tower in another. 1 = no variation.
		virtual float sampleFogHeightFalloff(double worldX, double worldZ) const = 0;
		// Water-flow angle / 2pi in [0,1) (0 = +X), or < 0 where there is no direction.
		virtual float sampleFlowAngle01(double worldX, double worldZ) const = 0;
		// Macro elevation (m above sea level) before fine detail.
		virtual float sampleAltitude(double worldX, double worldZ) const = 0;
		virtual float seaLevel() const = 0;

		// Temperature change per metre of height, in the generator's vertical frame. ONE value for the whole world (see CONTEXT.md).
		// 0 = temperature does not vary with height (the baseline IS the temperature).
		virtual float lapseRatePerMetre() const = 0;
	};

	// A generated terrain node, handed to TerrainStreamer's node hook: its sampler, base chunks, and for LOD0 its sample grid.
	struct TerrainNodeSamples
	{
		const ITerrainSampler* maps = nullptr;
		int32 firstBaseX = 0, firstBaseZ = 0; // its first base chunk
		uint32 span = 1;                      // base chunks per side (2^lod)
		oc::span<const TerrainPoint> field;
		uint32 gridRes = 0;
		double originX = 0.0, originZ = 0.0, step = 0.0;
	};
}
