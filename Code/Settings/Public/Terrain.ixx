export module Settings.Terrain;

import Core;
import Core.glm;

// Terrain tweaks: Procedural's TerrainStreamer ("Terrain/..."), and TerrainCollider ("Terrain/Collision").
// The bake rules stay in namespace Procedural: the streamer bakes them and HeightMapBaker applies them.
export namespace Procedural
{
	// Drops water below any ground the ocean cannot reach, so landlocked low ground does not read as shore.
	// Lakes (a level off sea level) are never touched. Rules: Docs/Context/Procedural/TerrainDataMap.md.
	struct WaterReach
	{
		float radius = 4.0f;   // m of ocean proximity that counts as shore
		float feather = 70.0f; // m over which the drop eases in
		float drop = 1.0f;     // m below sea level; must clear the swash gate's 1 m fade
		// Depth at which water counts as OCEAN. 0 = any water below sea level.
		float swashDepth = 2.0f;

		bool operator==(const WaterReach&) const = default; // staleness check: add new fields here by default
	};

	// Direction assignment for the baked flow channel (where the local water moves). Rules: Docs/Context/Procedural/TerrainDataMap.md.
	struct FlowField
	{
		float oceanRange = 250.0f;   // m offshore that point toward the land
		float oceanFade = 120.0f;    // m beyond that, easing back to the wind heading
		float smoothRadius = 40.0f;  // m of box averaging (vectors: opposing shores cancel)
		float minSlope = 0.02f;      // m per m; flatter land carries no direction
		// Not a tweak: the swell heading the fade returns to, pushed every frame by TerrainStreamer::setFlowWindAngle.
		float windAngle = 0.0f;

		bool operator==(const FlowField&) const = default; // staleness check: add new fields here by default
	};
}

export struct TerrainSettings
{
	// "Terrain": the generator config (a change marks the streamer config-dirty) and the streaming ring.
	bool  enabled = false;
	bool  v3LoadModels = false; // off = only the existing .tile cache is used
	int   seed = 516121;
	// World metres where the engine origin sits (TerrainConfigV3::originX/Z).
	float originX = -132221.9f;
	float originZ = 64346.4f;
	int   chunkSize = 256;
	int   lod0Res = 128;
	int   ringRadius = 128;    // chunks from the camera chunk
	float lodStep = 1.1f;      // LOD0 band width in chunks; each next band is twice as wide
	float fullResDist = 0.7f;  // chunks
	int   maxLod = 6;
	int   maxUploadsPerFrame = 16;
	float maxUploadMBPerFrame = 48.0f; // below the 100 MB staging ring; the first chunk always goes
	int   maxGenJobs = 12;     // concurrent chunk generations
	float seaLevel = 0.0f;     // the sea level datum (the ocean floats on it)
	bool  edgeStitch = true;   // off = debug, shows the cracks

	// Shared terrain-data map (fog, regional thickness, ocean shore fallback, terrain coloring).
	bool  terrainMapEnabled = true;
	bool  terrainMapDebugLog = false;     // log the decoded climate range of every baked cascade
	bool  waterReachEnabled = true;
	Procedural::WaterReach waterReach;
	bool  flowFieldEnabled = true;
	Procedural::FlowField flowField;
	float terrainMapRange = 4096.0f;      // near cascade world size (m), centered on the camera
	float terrainMapFarRange = 8192.0f;   // far cascade world size (m; same texel count, coarser texels)

	// "Terrain/Water": the wetness field (TERRAIN_WET_RES^2 toroidal clipmap) drives the water film and the ground's gloss.
	// It is integrated on a fixed tick (wetUpdateRate).
	bool  wetEnabled = true;
	float wetTexelSize = 2.0f;        // m per texel (1024 texels = 2048 m around the scene focus)
	float wetUpdateRate = 20.0f;      // Hz: the pass's fixed tick
	float wetDiffusionRate = 5.0f;    // 1/s sideways spread (framerate independent)
	float wetRain = 0.0f;             // wetness per second added everywhere
	float wetDryTime = 10.0f;         // s to decay to 1/e on cool ground
	float wetDryTempSens = 0.04f;     // extra decay rate per C above 15 C
	float wetInTime = 5.0f;           // s for ground under water to reach full wetness
	float wetSlopeDrain = 20.0f;      // steep ground dries faster / soaks slower; >= 0.1
	float wetFillStart = 0.5f;        // wetness at which water begins to stand in the relief's low points
	float wetFillFull = 1.0f;         // wetness that submerges the relief (level 1)
	float wetFillCurve = 1.0f;        // exponent between them: 1 = linear, > 1 = fills late, < 1 = early
	float wetEdgeFade = 0.5f;         // m of water depth the film fades out over at the terrain intersection
	float wetOceanBlend = 5.0f;       // m of live ocean water over the ground the film fades into the ocean over
	float wetOceanEdgeFade = 0.5f;    // m of column the ocean blends out over at its edge (>= 0.01)
	float wetFilmMaxSlope = 25.0f;    // degrees: no standing water on steeper ground (90 = off)
	float wetFilmSlopeFade = 5.0f;    // degrees below the max over which the pool level sinks to nothing
	float wetFilmFlowSpeed = 1.0f;    // m/s the film's ripples run downhill at 45 degrees (x sqrt(tan slope))
	float wetFilmFlowMinSlope = 8.0f; // degrees: flow full from here, fading in from half of it
	float wetFilmFlowCycle = 1.0f;    // s: the flow map's phase cycle
	float wetWaviness = 1.0f;         // film normal: 0 = level plane, 1 = the live FFT wave normal
	float wetNormalScale = 2.0f;      // film wave normal strength, x the ocean's "Normal strength"
	float wetRippleStrength = 0.1f;   // inland wind ripples (0 = off)
	float wetRoughness = 0.08f;       // the water film's perceptual roughness
	float wetGroundRoughness = 0.48f;  // ground roughness at full wetness
	float wetDryingPattern = 1.0f;    // 0..1: uniform drying (0) to dry islands (1)
	float wetDarkeningEdge = 0.5f;    // soft band around the darkening's drying level: wide = smoother fade
	float wetRoughnessEdge = 0.5f;    // soft band around the gloss's drying level: small = crisp islands
	float wetDryingPatternSize = 0.4f;     // m: size of the drying blotches
	float wetDryingPatternRelief = 0.6f;   // 0..1: share of the splat relief in the pattern
	float wetDryingPatternContrast = 2.5f; // stretch of the noise toward fully dry / wet: higher = stronger islands
	float wetUnderwaterRoughness = 0.9f;   // ground roughness under the live ocean and the film
	float wetDarkening = 0.55f;            // ground albedo multiplier at full wetness
	float wetDarkeningThreshold = 0.3f;    // wetness at which the ground's darkening is full
	float wetRoughnessThreshold = 1.0f;    // wetness at which the ground's wet gloss is full
	float wetGroundNormalScale = 1.75f;    // normal map tilt at full gloss: 1 = unchanged, < 1 flatter, > 1 stronger
	float wetGlintSize = 0.04f;            // m: glint patch cell size
	float wetGlintCoverage = 0.15f;        // ~ share of the wet ground that glints (>= 0.01)
	float wetGlintRoughness = 0.15f;       // GGX alpha inside a glint patch

	// "Terrain/Textures" and "Terrain/Tessellation": splat shaping, read by the renderer (the UBO).
	// Parallax and tessellation are BAKED switches (a flip reloads the terrain pipelines). The crag thresholds and
	// wander are in model metres, scaled by Renderer::setTerrainCragScale.
	float texUvScaleGround = 0.15f;  // 1/m
	float texUvScaleRock = 0.05f;    // 1/m: rock features read larger on cliffs
	float texUvScaleSnow = 0.10f;    // 1/m
	float texClimateBlend = 0.02f;   // Gaussian sigma OUTSIDE a climate box, in (t01, h01) units
	// Slope is 1 - N.y: 0.30 = 45 deg (about where soil stops holding), 0.55 = 63 deg.
	float texSlopeRockStart = 0.25f;
	float texSlopeRockFull = 0.60f;
	float texCragWanderAmp = 66.0f;
	float texCragWanderWavelength = 400.0f;
	// Macro variation (ground, beach and rock layers; not snow) breaks up the splat texture's repeat.
	float texMacroStrength = 0.18f;  // albedo brightness +- (>= 0.01)
	float texMacroHue = 0.06f;       // warm/cool shift +-
	float texMacroRoughness = 0.15f; // roughness +-
	float texMacroSize = 40.0f;      // m: the noise's largest feature (the second tap's: 3.71x)
	float texCragStart = 34.0f;      // crag relief start (m above macro altitude)
	float texCragFull = 400.0f;
	float texBeachBand = 2.5f;       // beach band height (m above water level)
	// Snow cover. Below freezing is not permanent snow, so these sit well below 0.
	float texSnowTempFull = -7.0f;   // C at/below which cover is complete
	float texSnowTempNone = -1.0f;   // C at/above which there is none
	float texSnowSlopeStart = 0.26f;
	float texSnowSlopeFull = 0.60f;
	float texSnowAridity = 0.10f;    // humidity at/below which cold ground stays bare (polar desert)
	// Parallax from the splat height maps, near the camera only.
	bool  texParallaxEnabled = false;
	float texParallaxDepthGround = 0.12f; // m
	float texParallaxDepthRock = 0.35f;   // m
	float texParallaxFadeStart = 15.0f;   // m from the camera
	float texParallaxFadeEnd = 30.0f;     // m
	int   texParallaxSteps = 24;
	float texParallaxShadow = 1.0f;       // relief self-shadow strength (0 = off)
	float texHeightBlendContrast = 3.0f;  // 0 = linear layer blend
	// Faction look (Renderer::setFactionMap): the tint of each side's land and its brightness. The CPU folds these into
	// the shader's two colours per side (RendererUbo.cpp, factionTint).
	glm::vec3 factionEnemyTint = glm::vec3(0.6f, 0.06f, 1.0f);   // violet
	float factionEnemyStrength = 0.5f;                          // its brightness
	glm::vec3 factionPlayerTint = glm::vec3(1.0f, 0.62f, 0.06f); // gold
	float factionPlayerStrength = 2.0f;
	float factionTintCurve = 2.0f; // power on the side's strength (0..1)
	float factionTintGain = 1.0f;  // x the side (-1..1) before the clamp
	float factionFogTint = 0.7f;   // share of the tint the fog over a side's land takes
	float factionEnemyFog = 1.0f;  // extra fog on enemy land, added to the regional fog factor (0 = none)
	float factionSolidScale = 0.45f; // share of the tint that bark and rock take (ground, grass, leaves take 1)
	bool  texTessEnabled = true;
	int   texTessMaxFactor = 8;
	float texTessTargetPx = 7.0f;
	float texTessFadeStart = 15.0f;       // m
	float texTessFadeEnd = 75.0f;         // m
	float texTessFalloffExponent = 0.5f;  // tess factor: 1 - t^p across the fade band
	float texTessHeightFalloffExponent = 2.0f; // displacement height: 1 - t^p across the fade band
	float texTessFreezeDistance = 15.0f;  // m: closer in, the factor and the height mip hold
	float texTessDepthGround = 0.6f;      // m
	float texTessDepthRock = 0.7f;        // m

	// "Terrain/V3": the Terrain Diffusion generator (every change marks the streamer config-dirty).
	float v3MetersPerPixel = 5.0f;   // 30 = the model's training scale
	float v3HeightScale = 1.0f;
	float v3TemperatureOffset = 0.0f; // C
	float v3LapseRate = -0.008f;      // C per MODEL metre: the snow-line dial
	float v3ClimateNoiseC = 5.0f;     // C of microclimate wander
	float v3ClimateNoiseWavelength = 2000.0f; // model metres
	int   v3ClimateNoiseOctaves = 3;
	float v3DetailSlopeGain = 0.75f;  // slope -> detail mask
	// Wavelengths and amplitudes are model metres; the octave counts set the finest detail below 30 m/px.
	float v3DetailWavelengthA = 220.0f;
	float v3DetailAmplitudeA = 38.0f;
	int   v3DetailOctavesA = 4;
	float v3DetailWavelengthB = 45.0f;
	float v3DetailAmplitudeB = 11.0f;
	int   v3DetailOctavesB = 3;
	float v3PrecipFullHumidity = 2200.0f; // mm/yr that reads as humidity 1.0
	float v3HumidityOffset = 0.0f;        // slides the planet along arid <-> lush
	float v3HumidFog = 0.25f;
	float v3ValleyFog = 0.25f;
	float v3FogHumidityMin = 0.55f;       // no regional fog below this humidity
	float v3ValleyFogDepth = 150.0f;      // model metres below the ~8 km mean surface for a full valley pool
	float v3FogCoverage = 0.4f;           // share of the foggy hollows the slow patches cover
	int   v3MaxTiles = 64;                // resident tile budget (~1.1 MB each)
	bool  v3LogTileStats = false;         // button: log the RAM tile cache's hits, loads and generations
	// Half precision: saves VRAM and load time, not generation time. Reloads the models; changes the terrain for a seed.
	bool  v3Fp16 = false;

	// "Terrain/Rivers": the drainage network (Docs/Context/Procedural/Rivers.md). Model metres, real m3/s.
	bool  riverEnabled = true;       // the terrain sampler carves the rivers
	bool  riverPreview = true;       // draw the coarse network on the lobby's world preview
	int   riverCoarseDomain = 2;     // coarse tiles of margin for routing
	float riverSeaDepth = 20.0f;     // model m below sea level that seeds the sea
	float riverPetPerC = 64.0f;      // mm/yr per C above -5 C
	float riverBudykoW = 2.0f;       // Budyko (Fu) shape: higher = more of the rain evaporates
	float riverLakeEvap = 1.0f;      // x the potential evaporation
	float riverLoss = 0.001f;        // channel loss in dry land
	float riverBreachDepth = 110.0f; // model m: shallower depressions are cut through, not lakes
	int   riverLakeMinCells = 30;    // coarse pixels
	float riverMapMinQ = 30.0f;      // m3/s: a coarse link the preview draws as a river
	float riverMapDryCells = 40.0f;  // catchment in coarse pixels: a dry bed under the min Q
	// River units: N x N full tiles, routed at native resolution, joined by crossings.
	int   riverUnitTiles = 6;          // full tiles per unit side
	int   riverCrossWindow = 64;       // native px either side of a tile edge's middle
	float riverUnitBreachDepth = 75.0f; // model m
	int   riverUnitLakeMinCells = 8334; // native px
	int   riverUnitLakeMaxCells = 20000; // native px; 0 = no limit
	float riverChannelMinQ = 1.0f;     // m3/s: a channel starts here
	float riverChannelFadeQ = 1.5f;    // m3/s past the minimum over which a channel grows to full size
	float riverPerennialQ = 0.0f;      // m3/s
	float riverWidthA = 25.0f;         // width = a * Q^0.5 (model m)
	float riverDepthC = 1.5f;          // depth = c * Q^0.4 (model m)
	float riverRapidsSlope = 0.05f;    // water surface slope that marks rapids
	float riverFallSlope = 0.3f;       // ... and a fall
	float riverFallMinHeight = 12.0f;  // model m; 0 = no waterfalls
	float riverFallMaxLength = 15.0f;  // native px
	float riverSeaChannelDepth = 60.0f;     // model m; 0 = off
	float riverSeaChannelMaxLength = 200.0f; // native px past the mouth
	float riverLakeChannelDepth = 12.0f;     // model m under the level; 0 = off
	float riverLakeChannelMaxLength = 40.0f; // native px past the shore
	float riverSeaRescueMinQ = 5.0f;        // m3/s; 0 = off
	float riverSeaRescueMaxRim = 300.0f;    // model m
	float riverSeaRescueMaxLength = 1500.0f; // native px
	float riverFallFullQ = 10.0f;    // m3/s: from here up a river cuts the whole max length
	float riverEdgeWall = 12.3f;       // model m
	float riverPathSmoothing = 10.0f;  // native px sigma; 0 = the raw staircase
	float riverMeanderAmplitude = 0.33f;   // x the channel width; 0 = off
	float riverMeanderWavelength = 15.0f; // x the channel width
	float riverMeanderSlope = 0.02f;      // m/m
	float riverMeanderSmallAmplitude = 5.0f;  // x the amplitude on the smallest stream
	float riverMeanderSmallWavelength = 1.0f; // x the wavelength on the smallest stream
	float riverEndLakeArea = 300.0f;      // native px per m3/s; 0 = off
	float riverEndLakeMaxDepth = 20.0f;   // model m
	float riverMeanderFullQ = 20.0f;          // m3/s
	// The carve (RiverTerrain) only ever lowers the ground. Depths in model m.
	float riverChannelDepthScale = 2.5f;  // x the hydraulic depth
	float riverChannelMinDepth = 0.2f;
	float riverGorgeWallSlope = 2.0f;   // rise / run
	float riverFallFaceSlope = 6.0f;     // rise / run
	float riverFallClearance = 1.0f;    // x the river's half-width
	float riverWhitewaterDepth = 3.0f;    // x up to this on rapids and falls (1 = none)
	float riverWhitewaterWiden = 2.0f;    // x up to this there
	float riverWaterHumidity = 0.35f;     // pulled toward 1 at a river's edge / a lake's shore (0 = off)
	float riverWaterHumiditySpread = 150.0f; // engine m
	float riverWaterHumidityFullQ = 5.0f; // m3/s
	float riverChannelWallSlope = 0.1f;  // rise / run down to a flat bed
	float riverLakeBedDeepen = 1.0f;      // model m
	float riverLakeBedDeepenReach = 8.0f; // native px
	float riverLakeShore = 0.75f;         // native px
	float riverBankHeight = 2.16f;        // x the channel depth
	float riverFloodplainCurve = 1.0f;    // 1 = straight, 2 = a bowl
	float riverValleyDepth = 0.0f;        // m below the original ground
	float riverValleyDepthPerQ = 0.5f;    // plus this x Q^0.4
	float riverBankFactor = 0.5f;       // x the channel half-width
	float riverFloodplainFactor = 0.15f; // x the channel half-width
	float riverValleySlope = 0.28f;     // m/m
	float riverCarveReach = 1500.0f;  // model m
	float riverCarveReachQ = 50.0f;    // m3/s
	float riverCarveReachQExponent = 0.1f; // higher = a small stream's valley narrower
	float riverVegetationClear = 0.4f;  // trees and rocks keep out above this river influence
	bool  riverDebugLines = false;     // draw the units around the camera
	float riverDebugRadius = 3000.0f;  // engine m
	// "Terrain/Rivers/Surface": the river water pipeline (River/river.fs.glsl). World units.
	bool  riverSurface = true;                                     // draw river and lake water
	float riverSurfaceRadius = 8000.0f;                            // engine m
	glm::vec3 riverAbsorption = glm::vec3(0.30f, 0.10f, 0.08f);    // 1/m, red goes first
	glm::vec3 riverScatterColor = glm::vec3(0.05f, 0.11f, 0.10f);  // where the bed is out of reach
	float riverRoughness = 0.05f;
	float riverRippleSize = 4.0f;       // m: the flow ripples' pattern size
	float riverRippleStrength = 0.12f;  // the noise ripples' slope (fine detail over the FFT waves)
	float riverFlowSpeed = 1.0f;        // x the river's hydraulic speed: how fast the ripples drift downstream
	float riverLakeRipple = 0.3f;       // the wind ripples on still lakes, x the ripple strength
	float riverFoamStrength = 1.0f;     // whitewater on rapids and falls
	glm::vec3 riverFoamColor = glm::vec3(0.85f, 0.88f, 0.88f);
	float riverEdgeSoftness = 0.25f;    // a river ribbon fades out over this share of its half-width at each side
	float riverLakeEdgeFade = 1.0f;     // m of water column a lake fades in over at its shore
	// Waves: the ocean's FFT field at riverWaveTiling x its frequency, dragged downstream.
	float riverWaveHeight = 0.15f;      // x the ocean's wave height
	float riverWaveTiling = 3.0f;       // x the ocean's wave frequency (shorter river waves)
	float riverWaveRapids = 4.0f;       // the waves x (1 + this x the whitewater amount) on rapids and falls
	float riverFullSizeDepth = 2.0f;    // engine m of channel depth from which a river has its full waves and flow
	float riverSmallFlow = 0.3f;        // the flow's speed on the smallest river, x its own (rises to 1 at the full-size depth)
	float riverNearRadius = 250.0f;     // engine m: the dense wave geometry around the camera (fades out toward it)
	float riverNearSpacing = 1.0f;      // engine m between the dense mesh's rows
	int   riverNearAcross = 12;         // vertices across a dense ribbon
	float riverNearDrop = 0.0f;        // engine m the light ribbon sinks inside the near radius, under the dense waves
	float riverWetness = 0.6f;         // the terrain wetness under and beside rivers / lakes (0 = none, 1 = soaked)
	// Mist off rapids and falls (river_mist.cs.glsl into Effects/river_mist.pfx).
	float riverMistRadius = 300.0f;    // engine m: whitewater this close to the camera mists
	float riverMistRate = 15.0f;       // spawns per m2 of whitewater per s at full whitewater
	float riverMistThreshold = 0.40f;  // the whitewater (x the river's size) where the mist starts
	float riverMistCurve = 1.0f;       // the exponent on the whitewater past the threshold: higher = falls mist far more than rapids
	float riverMistCentering = 0.5f;   // 0 = mist over the whole width evenly; higher = gathered toward the channel's centre
	float riverMistSizeWeight = 0.1f;  // 0 = every river mists by its whitewater alone, 1 = x its size ("Full size depth")
	float riverMistSpeed = 0.5f;       // x the flow's speed: how fast the mist drifts downstream
	float riverMistKick = 0.0f;        // m/s upward
	float riverMistHeight = -0.1f;     // m above the water it spawns at
	float riverMistPlunge = 0.1f;      // a fall's plunge pool mists over this many m of river per m of drop (0 = none)
	// Plunge pool mist.
	float riverPlungeMistCentering = 0.18f;
	float riverPlungeMistSpeed = 0.2f;
	float riverPlungeMistKick = 1.0f;   // m/s upward: the pool's mist rises
	float riverPlungeMistHeight = 0.0f;
};

// "Terrain/Collision": static collider tiles around the focus (Procedural TerrainCollider).
export struct TerrainColliderSettings
{
	bool  enabled = true;
	float radius = 96.0f;   // world m around the focus that carries colliders
	float tileSize = 32.0f; // world m per collider tile
	float spacing = 1.0f;   // m between height samples (render LOD0 is chunkSize/lod0Res = 1 m)
	float friction = 0.8f;
};

// Wetness clipmap texel (m). Must match u_terrainWater_texelSize in the shader.
export inline float terrainWetTexelSize(const TerrainSettings& s) { return glm::max(s.wetTexelSize, 0.05f); }

export namespace Settings
{
	void registerTerrain(TerrainSettings& s);
	void registerTerrainCollider(TerrainColliderSettings& s);
}
