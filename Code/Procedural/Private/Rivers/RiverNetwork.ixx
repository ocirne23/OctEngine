export module Procedural:RiverNetwork;

import Core;
import Settings;
import :GeneratorV3;
import :RiverRouting;

// The river drainage network, COARSE level (Rivers.md). One coarse pixel is one full tile.
// Each tile is routed over its own domain, so the result never depends on which tile was asked for first.
export namespace Procedural
{
	struct RiverConfig
	{
		int32 coarseDomain = 2;     // coarse tiles of margin around the tile
		float seaDepth = 20.0f;     // model m below sea level that seeds the sea
		float petPerC = 64.0f;      // mm/yr per C above -5 C
		float budykoW = 5.0f;
		float lakeEvap = 2.5f;      // x the potential evaporation
		float loss = 0.001f;        // m3/s per km per sqrt(m3/s) per unit of aridity past 1
		float breachDepth = 110.0f; // model m
		int32 lakeMinCells = 30;
		bool operator==(const RiverConfig&) const = default;
	};

	// The "Terrain/Rivers" coarse settings.
	inline RiverConfig riverConfigFromSettings(const TerrainSettings& s)
	{
		RiverConfig c;
		c.coarseDomain = s.riverCoarseDomain;
		c.seaDepth = s.riverSeaDepth;
		c.petPerC = s.riverPetPerC;
		c.budykoW = s.riverBudykoW;
		c.lakeEvap = s.riverLakeEvap;
		c.loss = s.riverLoss;
		c.breachDepth = s.riverBreachDepth;
		c.lakeMinCells = s.riverLakeMinCells;
		return c;
	}

	// The D4 neighbour a pixel drains to. None: the sea, a terminal lake, or off the domain.
	enum class ECoarseDir : uint8 { None, PosX, PosZ, NegX, NegZ };

	struct CoarseRiverTile
	{
		int32 ti = 0, tj = 0;   // the coarse tile (row z, column x)
		int32 size = 0;         // pixels per side (TerrainGenV3::coarseTilePixels)
		// Row-major, row = z.
		oc::vector<ECoarseDir> dir;
		oc::vector<float> q;      // m3/s leaving the pixel toward dir (after the lake balance and the losses)
		oc::vector<float> runoff; // m3/s the pixel's own land adds (0 on the sea and in lake basins)
		oc::vector<float> area;   // upstream catchment in coarse pixels, this one included
		oc::vector<float> filled; // the conditioned surface, model m
		oc::vector<ERiverWater> water;
		oc::vector<float> level;  // model m: the water level of a Lake / TerminalLake pixel
	};

	class CoarseRiverNetwork
	{
	public:
		CoarseRiverNetwork(oc::shared_ptr<const TerrainGenV3> generator, const RiverConfig& cfg);

		// Blocking on a miss (on a job, the wait parks the fiber). nullptr when the generator cannot serve every tile of the domain.
		oc::shared_ptr<const CoarseRiverTile> tile(int32 ti, int32 tj) const;

		const RiverConfig& config() const { return m_cfg; }
		const TerrainGenV3& generator() const { return *m_generator; }

	private:
		oc::shared_ptr<const CoarseFieldPlanes> planes(int32 ti, int32 tj) const;
		oc::shared_ptr<const CoarseRiverTile> compute(int32 ti, int32 tj) const;

		oc::shared_ptr<const TerrainGenV3> m_generator;
		RiverConfig m_cfg;
		// Neither lock is held across a fetch or a route (both can park the fiber).
		mutable std::mutex m_mutex;
		mutable oc::unordered_map<uint64, oc::shared_ptr<const CoarseFieldPlanes>> m_planes;
		mutable oc::unordered_map<uint64, oc::shared_ptr<const CoarseRiverTile>> m_tiles;
	};
}
