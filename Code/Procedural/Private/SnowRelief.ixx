export module Procedural:SnowRelief;

import Core;

// The snow slot's generated relief: a tileable height over one snow tile. PNG sources in Local/TerrainTex/Gen/.
export namespace Procedural::SnowRelief
{
	// The recipe's version is in the stem: a recipe change bumps it, so no stale bake is read.
	constexpr const char* STEM = "snow_relief_v1";
	constexpr const char* DIFF_PATH = "Local/TerrainTex/Gen/snow_relief_v1_diff.png";
	constexpr const char* NOR_PATH  = "Local/TerrainTex/Gen/snow_relief_v1_nor_gl.png";
	constexpr const char* DISP_PATH = "Local/TerrainTex/Gen/snow_relief_v1_disp.png";
	constexpr uint32 SIZE = 2048;
	constexpr float TILE_METRES = 10.0f;
	constexpr float REF_DEPTH = 0.6f;
	constexpr float HEIGHT_SCALE = 0.3f;

	// Writes the three sources unless they all exist. False = a write failed. Texture bake thread only.
	bool ensureSources(const oc::atomic<bool>& stopRequested);
}
