module Settings.Terrain;

import Core;
import Core.glm;
import Settings.Tweaks;

// The generator-config tweaks mark the streamer config-dirty (TerrainStreamer::initialize listener).
void Settings::registerTerrain(TerrainSettings& s)
{
	Tweak::boolean("Terrain", "Enabled", &s.enabled);
	Tweak::boolean("Terrain", "Load models", &s.v3LoadModels);

	// Float-exact: overrides travel as floats.
	Tweak::intVar("Terrain", "Seed", &s.seed, 0, 16000000, 1.0f);
	Tweak::floatVar("Terrain", "Origin X (m)", &s.originX, -1.0e7f, 1.0e7f, 10.0f);
	Tweak::floatVar("Terrain", "Origin Z (m)", &s.originZ, -1.0e7f, 1.0e7f, 10.0f);
	Tweak::intVar("Terrain", "Chunk size (m)", &s.chunkSize, 128, 1024, 1.0f);
	Tweak::intVar("Terrain", "LOD0 resolution", &s.lod0Res, 16, 128, 1.0f); // at most 128: TerrainVertex holds its grid position in 8 bits
	Tweak::intVar("Terrain", "Range (chunks)", &s.ringRadius, 1, 128, 1.0f); // max generation radius from the camera chunk
	Tweak::floatVar("Terrain", "LOD step (chunks)", &s.lodStep, 0.1f, 16.0f, 0.1f); // LOD0 band width; each next band doubles
	Tweak::floatVar("Terrain", "Full-res distance (chunks)", &s.fullResDist, 0.0f, 32.0f, 0.05f); // edge distance forced to LOD0 before bands begin
	Tweak::intVar("Terrain", "Max LOD", &s.maxLod, 0, 6, 1.0f);
	Tweak::intVar("Terrain", "Uploads/frame", &s.maxUploadsPerFrame, 1, 32, 1.0f);
	Tweak::floatVar("Terrain", "Upload MB/frame", &s.maxUploadMBPerFrame, 4.0f, 96.0f, 1.0f);
	// Inference itself serializes on the pipeline lock.
	Tweak::intVar("Terrain", "Gen jobs", &s.maxGenJobs, 1, 16, 1.0f);
	Tweak::floatVar("Terrain", "Sea level (m)", &s.seaLevel, -200.0f, 200.0f, 0.5f);
	Tweak::boolean("Terrain", "Edge stitching", &s.edgeStitch);
	// The shared terrain-data map: fog, regional thickness, the ocean's shore fallback and terrain coloring read it.
	Tweak::boolean("Terrain", "Terrain data map", &s.terrainMapEnabled);
	// Prints each baked cascade as the shader decodes it.
	Tweak::boolean("Terrain", "Log baked data map", &s.terrainMapDebugLog);
	// Sinks the water level under ground the ocean cannot reach (see WaterReach). Off = the raw sampler water level.
	Tweak::boolean("Terrain", "Ocean reach limit", &s.waterReachEnabled);
	// Raise it if puddles still rescue ground they should not.
	Tweak::floatVar("Terrain", "Ocean swash depth", &s.waterReach.swashDepth, 0.0f, 20.0f, 0.1f);
	Tweak::floatVar("Terrain", "Ocean reach (m)", &s.waterReach.radius, 0.0f, 100.0f, 0.1f);
	Tweak::floatVar("Terrain", "Ocean reach feather (m)", &s.waterReach.feather, 1.0f, 100.0f, 0.1f);
	Tweak::floatVar("Terrain", "Ocean reach drop (m)", &s.waterReach.drop, 0.0f, 50.0f, 0.5f);
	// Flow direction: toward the nearest land at the coast, downhill elsewhere. Changing any of these re-bakes the maps.
	Tweak::boolean("Terrain", "Flow direction", &s.flowFieldEnabled);
	Tweak::floatVar("Terrain", "Flow shore range (m)", &s.flowField.oceanRange, 0.0f, 2000.0f, 10.0f);
	Tweak::floatVar("Terrain", "Flow shore fade (m)", &s.flowField.oceanFade, 0.0f, 1000.0f, 10.0f);
	Tweak::floatVar("Terrain", "Flow smoothing (m)", &s.flowField.smoothRadius, 0.0f, 200.0f, 1.0f);
	Tweak::floatVar("Terrain", "Flow min slope", &s.flowField.minSlope, 0.0f, 0.5f, 0.005f);
	Tweak::floatVar("Terrain", "Data map range (m)", &s.terrainMapRange, 256.0f, 8192.0f, 32.0f);
	// Raised at runtime to cover the resident mesh ring.
	Tweak::floatVar("Terrain", "Data map far range (m)", &s.terrainMapFarRange, 1024.0f, 65536.0f, 256.0f);

	// Terrain surface water: one wetness field drives the water film and the ground's gloss.
	Tweak::boolean("Terrain/Water", "Enabled", &s.wetEnabled);
	Tweak::floatVar("Terrain/Water", "Texel size (m)", &s.wetTexelSize, 0.1f, 4.0f, 0.1f);
	// Fixed tick: a per-frame step at high fps is lost to the R16F rounding.
	Tweak::floatVar("Terrain/Water", "Update rate (Hz)", &s.wetUpdateRate, 1.0f, 30.0f, 0.5f);
	// On/off is the renderer's own "Diffusion" define (terrain_wetness.cs.glsl).
	Tweak::floatVar("Terrain/Water", "Diffusion (1/s)", &s.wetDiffusionRate, 0.0f, 60.0f, 0.5f);
	Tweak::floatVar("Terrain/Water", "Rain (1/s)", &s.wetRain, 0.0f, 0.1f, 0.001f);
	Tweak::floatVar("Terrain/Water", "Dry time (s)", &s.wetDryTime, 1.0f, 600.0f, 1.0f);
	Tweak::floatVar("Terrain/Water", "Dry temp sensitivity", &s.wetDryTempSens, 0.005f, 0.2f, 0.005f);
	Tweak::floatVar("Terrain/Water", "Wet-in time (s)", &s.wetInTime, 0.05f, 10.0f, 0.05f);
	// Steep ground sheds water (the shader and the compute pass use the same factor).
	Tweak::floatVar("Terrain/Water", "Slope drain", &s.wetSlopeDrain, 0.1f, 20.0f, 0.1f);
	// Water surface level, edge fade, and how far it follows the live ocean.
	Tweak::floatVar("Terrain/Water", "Fill start", &s.wetFillStart, 0.0f, 0.99f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Fill full", &s.wetFillFull, 0.01f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Fill curve", &s.wetFillCurve, 0.05f, 16.0f, 0.05f);
	Tweak::floatVar("Terrain/Water", "Edge fade (m)", &s.wetEdgeFade, 0.0f, 0.5f, 0.005f);
	Tweak::floatVar("Terrain/Water", "Ocean blend (m)", &s.wetOceanBlend, 0.01f, 20.0f, 0.05f);
	Tweak::floatVar("Terrain/Water", "Ocean edge fade (m)", &s.wetOceanEdgeFade, 0.01f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Film max slope (deg)", &s.wetFilmMaxSlope, 0.0f, 90.0f, 0.5f);
	Tweak::floatVar("Terrain/Water", "Film slope fade (deg)", &s.wetFilmSlopeFade, 0.0f, 45.0f, 0.5f);
	Tweak::floatVar("Terrain/Water", "Film flow speed (m/s)", &s.wetFilmFlowSpeed, 0.0f, 10.0f, 0.05f);
	Tweak::floatVar("Terrain/Water", "Film flow min slope (deg)", &s.wetFilmFlowMinSlope, 0.0f, 45.0f, 0.5f);
	Tweak::floatVar("Terrain/Water", "Film flow cycle (s)", &s.wetFilmFlowCycle, 0.05f, 10.0f, 0.05f);
	// Look: shares the ocean's surface terms so the two meet.
	Tweak::floatVar("Terrain/Water", "Waviness", &s.wetWaviness, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Normal scale", &s.wetNormalScale, 0.0f, 4.0f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Wind ripples", &s.wetRippleStrength, 0.0f, 4.0f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Water roughness", &s.wetRoughness, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Wet roughness", &s.wetGroundRoughness, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Drying pattern", &s.wetDryingPattern, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Darkening edge", &s.wetDarkeningEdge, 0.001f, 1.0f, 0.005f);
	Tweak::floatVar("Terrain/Water", "Roughness edge", &s.wetRoughnessEdge, 0.001f, 1.0f, 0.005f);
	Tweak::floatVar("Terrain/Water", "Drying pattern size (m)", &s.wetDryingPatternSize, 0.1f, 50.0f, 0.1f);
	Tweak::floatVar("Terrain/Water", "Drying pattern relief", &s.wetDryingPatternRelief, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Drying pattern contrast", &s.wetDryingPatternContrast, 0.0f, 10.0f, 0.05f);
	Tweak::floatVar("Terrain/Water", "Underwater roughness", &s.wetUnderwaterRoughness, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Wet darkening", &s.wetDarkening, 0.1f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Darkening threshold", &s.wetDarkeningThreshold, 0.0001f, 1.0f, 0.005f);
	Tweak::floatVar("Terrain/Water", "Roughness threshold", &s.wetRoughnessThreshold, 0.0001f, 1.0f, 0.005f);
	Tweak::floatVar("Terrain/Water", "Wet normal scale", &s.wetGroundNormalScale, 0.0f, 4.0f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Glint size (m)", &s.wetGlintSize, 0.005f, 1.0f, 0.005f);
	Tweak::floatVar("Terrain/Water", "Glint coverage", &s.wetGlintCoverage, 0.01f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Water", "Glint roughness", &s.wetGlintRoughness, 0.01f, 1.0f, 0.005f);

	Tweak::floatVar("Terrain/Textures", "Ground uv scale (1/m)", &s.texUvScaleGround, 0.005f, 2.0f);
	Tweak::floatVar("Terrain/Textures", "Rock uv scale (1/m)", &s.texUvScaleRock, 0.005f, 2.0f);
	Tweak::floatVar("Terrain/Textures", "Snow uv scale (1/m)", &s.texUvScaleSnow, 0.005f, 2.0f);
	// Low = crisp climate borders.
	Tweak::floatVar("Terrain/Textures", "Climate blend", &s.texClimateBlend, 0.01f, 0.5f, 0.005f);
	// Slope = 1 - N.y (0.30 = 45 deg). Under V3 most rock arrives via the crag test instead.
	Tweak::floatVar("Terrain/Textures", "Slope rock start", &s.texSlopeRockStart, 0.0f, 1.0f);
	Tweak::floatVar("Terrain/Textures", "Slope rock full", &s.texSlopeRockFull, 0.0f, 1.0f);
	// Relief above the macro altitude: the main rock control under V3. Without wander the rock boundary is an
	// elevation contour. Scaled by local relief, so it cannot move a plain. 0 = off.
	Tweak::floatVar("Terrain/Textures", "Crag wander (m)", &s.texCragWanderAmp, 0.0f, 600.0f, 5.0f);
	Tweak::floatVar("Terrain/Textures", "Crag wander wavelength (m)", &s.texCragWanderWavelength, 200.0f, 20000.0f, 100.0f);
	// Macro variation: brightness, hue and roughness from a world noise.
	Tweak::floatVar("Terrain/Textures", "Macro variation", &s.texMacroStrength, 0.01f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Textures", "Macro hue", &s.texMacroHue, 0.005f, 0.5f, 0.005f);
	Tweak::floatVar("Terrain/Textures", "Macro roughness", &s.texMacroRoughness, 0.01f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Textures", "Macro size (m)", &s.texMacroSize, 2.0f, 1000.0f, 1.0f);
	Tweak::floatVar("Terrain/Textures", "Crag relief start (m)", &s.texCragStart, 0.0f, 200.0f);
	Tweak::floatVar("Terrain/Textures", "Crag relief full (m)", &s.texCragFull, 0.0f, 400.0f);
	Tweak::floatVar("Terrain/Textures", "Beach band (m)", &s.texBeachBand, 0.0f, 20.0f);
	// Snow cover: temperature sets the snow line; slope decides how much rock shows through.
	Tweak::floatVar("Terrain/Textures", "Snow temp full (C)", &s.texSnowTempFull, -30.0f, 20.0f, 0.5f);
	Tweak::floatVar("Terrain/Textures", "Snow temp none (C)", &s.texSnowTempNone, -30.0f, 20.0f, 0.5f);
	Tweak::floatVar("Terrain/Textures", "Snow slope start", &s.texSnowSlopeStart, 0.0f, 1.0f);
	Tweak::floatVar("Terrain/Textures", "Snow slope full", &s.texSnowSlopeFull, 0.0f, 1.0f);
	Tweak::floatVar("Terrain/Textures", "Snow min humidity", &s.texSnowAridity, 0.0f, 0.5f, 0.005f);
	// Parallax from the splat height maps (baked: a flip reloads the terrain shaders).
	Tweak::boolean("Terrain/Textures", "Parallax", &s.texParallaxEnabled);
	Tweak::floatVar("Terrain/Textures", "Parallax depth ground (m)", &s.texParallaxDepthGround, 0.0f, 1.0f, 0.005f);
	Tweak::floatVar("Terrain/Textures", "Parallax depth rock (m)", &s.texParallaxDepthRock, 0.0f, 2.0f, 0.01f);
	Tweak::floatVar("Terrain/Textures", "Parallax fade start (m)", &s.texParallaxFadeStart, 0.0f, 200.0f, 0.5f);
	Tweak::floatVar("Terrain/Textures", "Parallax fade end (m)", &s.texParallaxFadeEnd, 1.0f, 300.0f, 0.5f);
	Tweak::intVar("Terrain/Textures", "Parallax steps", &s.texParallaxSteps, 4, 64, 1.0f);
	// Faction look: the game's "Game/Faction" group.
	Tweak::color3("Game/Faction", "Enemy land tint", &s.factionEnemyTint, &s.factionEnemyStrength, 0.0f, 20.0f, 0.05f);
	Tweak::color3("Game/Faction", "Player land tint", &s.factionPlayerTint, &s.factionPlayerStrength, 0.0f, 20.0f, 0.05f);
	Tweak::floatVar("Game/Faction", "Tint curve", &s.factionTintCurve, 0.1f, 8.0f, 0.05f, {}, ETweakFlags::Runtime); // applied on the CPU, to the map's bytes
	Tweak::floatVar("Game/Faction", "Tint gain", &s.factionTintGain, 0.0f, 20.0f, 0.05f);
	Tweak::floatVar("Game/Faction", "Trunk and rock tint", &s.factionSolidScale, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Game/Faction", "Fog tint", &s.factionFogTint, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Game/Faction", "Enemy land fog", &s.factionEnemyFog, 0.0f, 50.0f, 0.05f); // added to the regional fog factor: fog in any climate
	Tweak::floatVar("Terrain/Textures", "Parallax self-shadow", &s.texParallaxShadow, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Textures", "Height blend contrast", &s.texHeightBlendContrast, 0.0f, 16.0f, 0.1f);
	// Tessellation displaces around the mesh (independent of Parallax). Baked: a flip reloads the cull and the tess pipeline.
	Tweak::boolean("Terrain/Tessellation", "Enabled", &s.texTessEnabled);
	Tweak::intVar("Terrain/Tessellation", "Max factor", &s.texTessMaxFactor, 1, 64, 1.0f);
	Tweak::floatVar("Terrain/Tessellation", "Target edge (px)", &s.texTessTargetPx, 2.0f, 64.0f, 0.5f);
	Tweak::floatVar("Terrain/Tessellation", "Fade start (m)", &s.texTessFadeStart, 0.0f, 300.0f, 0.5f);
	Tweak::floatVar("Terrain/Tessellation", "Fade end (m)", &s.texTessFadeEnd, 1.0f, 500.0f, 0.5f);
	// Across the fade band, 1 - t^p: 1 linear, 2 holds then drops late, 0.5 drops early.
	Tweak::floatVar("Terrain/Tessellation", "Factor falloff exponent", &s.texTessFalloffExponent, 0.05f, 16.0f, 0.05f);
	Tweak::floatVar("Terrain/Tessellation", "Height falloff exponent", &s.texTessHeightFalloffExponent, 0.05f, 16.0f, 0.05f);
	// Closer than this the subdivision and height mip hold their values.
	Tweak::floatVar("Terrain/Tessellation", "Freeze distance (m)", &s.texTessFreezeDistance, 0.1f, 100.0f, 0.5f);
	Tweak::floatVar("Terrain/Tessellation", "Depth ground (m)", &s.texTessDepthGround, 0.0f, 2.0f, 0.005f);
	Tweak::floatVar("Terrain/Tessellation", "Depth rock (m)", &s.texTessDepthRock, 0.0f, 4.0f, 0.01f);

	// V3 (Terrain Diffusion). The model resolves 30 m/px. "Meters per pixel" is a uniform world scale. Lowering it
	// compresses the world but costs roughly quadratically more tiles for the same view distance.
	Tweak::floatVar("Terrain/V3", "Meters per pixel", &s.v3MetersPerPixel, 0.05f, 30.0f, 0.05f); // 30 = true scale
	Tweak::floatVar("Terrain/V3", "Height scale", &s.v3HeightScale, 0.0f, 4.0f, 0.05f);
	// Both default to 0 = the model's own climate.
	Tweak::floatVar("Terrain/V3", "Temp offset (C)", &s.v3TemperatureOffset, -30.0f, 30.0f, 0.5f);
	// The snow-line dial: C per MODEL metre. More negative = snow lower down the mountains. One world-wide rate.
	Tweak::floatVar("Terrain/V3", "Lapse rate (C/m)", &s.v3LapseRate, -0.03f, 0.0f, 0.0005f);
	// Wanders the temperature so climate boundaries leave the contour lines (also read by the scatter system).
	Tweak::floatVar("Terrain/V3", "Climate wander (C)", &s.v3ClimateNoiseC, 0.0f, 8.0f, 0.1f);
	// Model metres. Baked: a short wavelength aliases, so near and far cascades stop agreeing.
	Tweak::floatVar("Terrain/V3", "Climate wander wavelength (m)", &s.v3ClimateNoiseWavelength, 500.0f, 20000.0f, 100.0f);
	Tweak::intVar("Terrain/V3", "Climate wander octaves", &s.v3ClimateNoiseOctaves, 1, 6, 1.0f);
	Tweak::floatVar("Terrain/V3", "Detail slope gain", &s.v3DetailSlopeGain, 0.0f, 4.0f, 0.05f); // higher = detail on gentler slopes
	// Detail layers: finest feature = wavelength / 2^(octaves-1) model metres, scaled by metersPerPixel / 30.
	// Raising the octaves adds the finest detail; the wavelength does not.
	// Do not go below ~2 m: finer than the 1 m vertex grid, it aliases into shimmer.
	Tweak::floatVar("Terrain/V3", "Detail A wavelength (m)", &s.v3DetailWavelengthA, 20.0f, 1000.0f, 5.0f);
	Tweak::floatVar("Terrain/V3", "Detail A amp (m)", &s.v3DetailAmplitudeA, 0.0f, 200.0f, 1.0f);
	Tweak::intVar("Terrain/V3", "Detail A octaves", &s.v3DetailOctavesA, 1, 8, 1.0f);
	Tweak::floatVar("Terrain/V3", "Detail B wavelength (m)", &s.v3DetailWavelengthB, 5.0f, 300.0f, 1.0f);
	Tweak::floatVar("Terrain/V3", "Detail B amp (m)", &s.v3DetailAmplitudeB, 0.0f, 80.0f, 0.5f);
	Tweak::intVar("Terrain/V3", "Detail B octaves", &s.v3DetailOctavesB, 1, 8, 1.0f);
	Tweak::floatVar("Terrain/V3", "Precip for full humidity", &s.v3PrecipFullHumidity, 200.0f, 6000.0f, 50.0f);
	Tweak::floatVar("Terrain/V3", "Humidity offset", &s.v3HumidityOffset, -1.0f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/V3", "Humid fog", &s.v3HumidFog, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/V3", "Valley fog", &s.v3ValleyFog, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/V3", "Fog min humidity", &s.v3FogHumidityMin, 0.0f, 0.99f, 0.01f);
	Tweak::floatVar("Terrain/V3", "Valley fog depth (m)", &s.v3ValleyFogDepth, 10.0f, 1000.0f, 5.0f);
	Tweak::floatVar("Terrain/V3", "Fog coverage", &s.v3FogCoverage, 0.0f, 1.0f, 0.01f);
	Tweak::intVar("Terrain/V3", "Resident tiles", &s.v3MaxTiles, 4, 256, 1.0f); // ~1.1 MB each
	Tweak::boolean("Terrain/V3", "Log tile stats", &s.v3LogTileStats);
	// Half precision saves VRAM and load time, not generation time. Needs the optional fp16 models
	// (Tools/convert_models_fp16.py); flipping it regenerates the world.
	Tweak::boolean("Terrain/V3", "FP16 inference", &s.v3Fp16);
	// Load models off: the terrain runs on cached .tile files only (TerrainStreamer::rebuildMaps).

	// Rivers (Docs/Context/Procedural/Rivers.md). Every row except preview and debug rebuilds the terrain.
	Tweak::boolean("Terrain/Rivers", "Enabled", &s.riverEnabled);
	Tweak::boolean("Terrain/Rivers", "Show on preview", &s.riverPreview);
	Tweak::intVar("Terrain/Rivers", "Coarse domain (tiles)", &s.riverCoarseDomain, 0, 4, 1.0f); // 2 = 982 km model margin
	Tweak::floatVar("Terrain/Rivers", "Sea depth (m)", &s.riverSeaDepth, 0.0f, 500.0f, 1.0f);
	Tweak::floatVar("Terrain/Rivers", "Evaporation per C (mm/yr)", &s.riverPetPerC, 0.0f, 150.0f, 1.0f);
	Tweak::floatVar("Terrain/Rivers", "Evaporation curve", &s.riverBudykoW, 1.1f, 6.0f, 0.05f); // higher = more of the rain evaporates
	Tweak::floatVar("Terrain/Rivers", "Lake evaporation", &s.riverLakeEvap, 0.0f, 3.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers", "Dry channel loss", &s.riverLoss, 0.0f, 0.05f, 0.0005f);
	Tweak::floatVar("Terrain/Rivers", "Breach depth (m)", &s.riverBreachDepth, 0.0f, 1000.0f, 5.0f);
	Tweak::intVar("Terrain/Rivers", "Lake min cells", &s.riverLakeMinCells, 1, 64, 1.0f);
	Tweak::floatVar("Terrain/Rivers", "Preview min Q (m3/s)", &s.riverMapMinQ, 1.0f, 5000.0f, 1.0f);
	Tweak::floatVar("Terrain/Rivers", "Preview dry bed cells", &s.riverMapDryCells, 1.0f, 1000.0f, 1.0f);
	// River units (routed at native resolution). Any change rebuilds them.
	Tweak::intVar("Terrain/Rivers", "Unit tiles", &s.riverUnitTiles, 1, 8, 1.0f);
	Tweak::intVar("Terrain/Rivers", "Crossing window (px)", &s.riverCrossWindow, 0, 127, 1.0f);
	Tweak::floatVar("Terrain/Rivers", "Unit breach depth (m)", &s.riverUnitBreachDepth, 0.0f, 500.0f, 0.5f);
	Tweak::intVar("Terrain/Rivers", "Unit lake min cells", &s.riverUnitLakeMinCells, 1, 100000, 10.0f);
	// Larger basins hold water only in their lowest this many pixels.
	Tweak::intVar("Terrain/Rivers", "Unit lake max cells", &s.riverUnitLakeMaxCells, 0, 1000000, 100.0f);
	Tweak::floatVar("Terrain/Rivers", "Channel min Q (m3/s)", &s.riverChannelMinQ, 0.01f, 100.0f, 0.01f);
	// Width and depth grow from 0 at min Q to full size at min Q + this.
	Tweak::floatVar("Terrain/Rivers", "Fade Q (m3/s)", &s.riverChannelFadeQ, 0.0f, 100.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers", "Perennial Q (m3/s)", &s.riverPerennialQ, 0.0f, 100.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers", "Width a", &s.riverWidthA, 0.5f, 60.0f, 0.1f);
	Tweak::floatVar("Terrain/Rivers", "Depth c", &s.riverDepthC, 0.05f, 10.0f, 0.01f);
	Tweak::floatVar("Terrain/Rivers", "Rapids slope", &s.riverRapidsSlope, 0.0f, 1.0f, 0.005f);
	Tweak::floatVar("Terrain/Rivers", "Fall slope", &s.riverFallSlope, 0.0f, 5.0f, 0.01f);
	// Waterfalls: a steep short run becomes a drop. 0 = no waterfalls.
	Tweak::floatVar("Terrain/Rivers", "Fall min height (m)", &s.riverFallMinHeight, 0.0f, 500.0f, 0.5f);
	Tweak::floatVar("Terrain/Rivers", "Fall max length (px)", &s.riverFallMaxLength, 0.0f, 64.0f, 0.25f);
	// The gorge scales with the water: Q / this of the max length below this Q.
	Tweak::floatVar("Terrain/Rivers", "Fall full Q (m3/s)", &s.riverFallFullQ, 0.01f, 1000.0f, 0.5f);
	// Sea channel: a river reaches down to deep sea floor. 0 = off.
	Tweak::floatVar("Terrain/Rivers", "Sea channel depth (m)", &s.riverSeaChannelDepth, 0.0f, 500.0f, 1.0f);
	Tweak::floatVar("Terrain/Rivers", "Sea channel max length (px)", &s.riverSeaChannelMaxLength, 0.0f, 1000.0f, 5.0f);
	// Lake channel: a river runs on into its lake, cutting through the shore. 0 = off.
	Tweak::floatVar("Terrain/Rivers", "Lake channel depth (m)", &s.riverLakeChannelDepth, 0.0f, 200.0f, 0.5f);
	Tweak::floatVar("Terrain/Rivers", "Lake channel max length (px)", &s.riverLakeChannelMaxLength, 0.0f, 500.0f, 1.0f);
	// Sea rescue: a river with no crossing is routed on to its sea or lake. 0 min Q = off.
	Tweak::floatVar("Terrain/Rivers", "Sea rescue min Q (m3/s)", &s.riverSeaRescueMinQ, 0.0f, 1000.0f, 0.5f);
	Tweak::floatVar("Terrain/Rivers", "Sea rescue max rim (m)", &s.riverSeaRescueMaxRim, 0.0f, 1000.0f, 5.0f);
	Tweak::floatVar("Terrain/Rivers", "Sea rescue max length (px)", &s.riverSeaRescueMaxLength, 0.0f, 5000.0f, 10.0f);
	// Soft wall: higher = more water forced to a crossing.
	Tweak::floatVar("Terrain/Rivers", "Edge wall (m)", &s.riverEdgeWall, 0.0f, 500.0f, 1.0f);
	// Gaussian sigma (native px) along the D8 path; rounds the kinks. Ends stay put.
	Tweak::floatVar("Terrain/Rivers", "Path smoothing (px)", &s.riverPathSmoothing, 0.0f, 40.0f, 0.5f);
	// Meanders: sideways swing in channel widths; fades at junctions and crossings.
	Tweak::floatVar("Terrain/Rivers", "Meander amplitude", &s.riverMeanderAmplitude, 0.0f, 10.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers", "Meander wavelength", &s.riverMeanderWavelength, 2.0f, 60.0f, 0.5f);
	Tweak::floatVar("Terrain/Rivers", "Meander slope", &s.riverMeanderSlope, 0.001f, 0.5f, 0.001f);
	// Small streams: x these on the smallest, blending to 1 at Meander full Q.
	Tweak::floatVar("Terrain/Rivers", "Meander small amplitude", &s.riverMeanderSmallAmplitude, 0.0f, 10.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers", "Meander small wavelength", &s.riverMeanderSmallWavelength, 0.05f, 4.0f, 0.01f);
	Tweak::floatVar("Terrain/Rivers", "Meander full Q (m3/s)", &s.riverMeanderFullQ, 0.01f, 1000.0f, 0.5f);
	// End lakes: a river that ends in a sink floods a terminal lake. 0 = off.
	Tweak::floatVar("Terrain/Rivers", "End lake size (px per m3/s)", &s.riverEndLakeArea, 0.0f, 5000.0f, 10.0f);
	Tweak::floatVar("Terrain/Rivers", "End lake max depth (m)", &s.riverEndLakeMaxDepth, 0.0f, 300.0f, 1.0f);
	// The carve: model metres, and multiples of the channel half-width.
	Tweak::floatVar("Terrain/Rivers", "Channel depth scale", &s.riverChannelDepthScale, 0.0f, 20.0f, 0.1f);
	Tweak::floatVar("Terrain/Rivers", "Channel min depth (m)", &s.riverChannelMinDepth, 0.0f, 50.0f, 0.1f);
	// Channel sides (rise / run) down to a flat bed.
	Tweak::floatVar("Terrain/Rivers", "Channel wall slope", &s.riverChannelWallSlope, 0.1f, 10.0f, 0.05f);
	// Waterfall gorge walls (rise / run), no floodplain.
	Tweak::floatVar("Terrain/Rivers", "Gorge wall slope", &s.riverGorgeWallSlope, 0.1f, 20.0f, 0.05f);
	// Within this x the river's half-width the ground breaks sharply at the lip.
	Tweak::floatVar("Terrain/Rivers", "Fall clearance", &s.riverFallClearance, 1.0f, 6.0f, 0.05f);
	// Ground under a falling sheet rises at most this (rise / run).
	Tweak::floatVar("Terrain/Rivers", "Fall face slope", &s.riverFallFaceSlope, 0.5f, 20.0f, 0.1f);
	// On rapids and falls the channel is up to this much deeper and wider (the water is unchanged).
	Tweak::floatVar("Terrain/Rivers", "Whitewater channel depth", &s.riverWhitewaterDepth, 1.0f, 10.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers", "Whitewater channel widen", &s.riverWhitewaterWiden, 1.0f, 3.0f, 0.01f);
	// Water humidity near rivers and lakes. Reads the sampled climate only (no cycle).
	Tweak::floatVar("Terrain/Rivers", "Water humidity", &s.riverWaterHumidity, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Rivers", "Water humidity spread (m)", &s.riverWaterHumiditySpread, 1.0f, 1000.0f, 5.0f);
	Tweak::floatVar("Terrain/Rivers", "Water humidity full Q (m3/s)", &s.riverWaterHumidityFullQ, 0.01f, 1000.0f, 0.5f);
	// Lake bed lowered away from the shore (smoothstep over the reach).
	Tweak::floatVar("Terrain/Rivers", "Lake bed deepen (m)", &s.riverLakeBedDeepen, 0.0f, 200.0f, 0.5f);
	Tweak::floatVar("Terrain/Rivers", "Lake bed deepen reach (px)", &s.riverLakeBedDeepenReach, 1.0f, 32.0f, 0.25f);
	// Shore sand reach past a lake's wet pixels (no grass or clutter there either).
	Tweak::floatVar("Terrain/Rivers", "Lake shore (px)", &s.riverLakeShore, 0.1f, 16.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers", "Bank height", &s.riverBankHeight, 0.0f, 20.0f, 0.05f);
	// Floodplain rise: ((x / width) ^ this) x the bank height. 1 = straight slope, 2 = a bowl.
	Tweak::floatVar("Terrain/Rivers", "Floodplain curve", &s.riverFloodplainCurve, 0.5f, 8.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers", "Valley depth (m)", &s.riverValleyDepth, 0.0f, 300.0f, 0.5f);
	Tweak::floatVar("Terrain/Rivers", "Valley depth per Q", &s.riverValleyDepthPerQ, 0.0f, 50.0f, 0.1f);
	Tweak::floatVar("Terrain/Rivers", "Bank factor", &s.riverBankFactor, 0.05f, 5.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers", "Floodplain factor", &s.riverFloodplainFactor, 0.0f, 20.0f, 0.1f);
	Tweak::floatVar("Terrain/Rivers", "Valley slope", &s.riverValleySlope, 0.02f, 2.0f, 0.01f);
	// Valley wall reach past the floodplain edge; fades over its last 30 %.
	Tweak::floatVar("Terrain/Rivers", "Carve reach (m)", &s.riverCarveReach, 0.0f, 3000.0f, 10.0f);
	// The valley scales with the water: (Q / this)^exponent of the reach below this Q.
	Tweak::floatVar("Terrain/Rivers", "Carve reach Q (m3/s)", &s.riverCarveReachQ, 0.0f, 1000.0f, 0.5f);
	Tweak::floatVar("Terrain/Rivers", "Carve reach Q exponent", &s.riverCarveReachQExponent, 0.0f, 4.0f, 0.05f);
	// Trees and rocks keep out where river influence is above this. Re-places the records.
	Tweak::floatVar("Terrain/Rivers", "Vegetation clear", &s.riverVegetationClear, 0.0f, 1.0f, 0.01f);
	Tweak::boolean("Terrain/Rivers", "Debug lines", &s.riverDebugLines);
	Tweak::floatVar("Terrain/Rivers", "Debug radius (m)", &s.riverDebugRadius, 100.0f, 50000.0f, 100.0f);

	// River water (EPipelineIndex::River): a ribbon per river, a flat surface per lake. Shaded like the ocean, without waves.
	Tweak::boolean("Terrain/Rivers/Surface", "Enabled", &s.riverSurface);
	Tweak::floatVar("Terrain/Rivers/Surface", "Radius (m)", &s.riverSurfaceRadius, 500.0f, 50000.0f, 100.0f);
	Tweak::color3("Terrain/Rivers/Surface", "Absorption (1/m)", &s.riverAbsorption);
	Tweak::color3("Terrain/Rivers/Surface", "Scatter colour", &s.riverScatterColor);
	Tweak::floatVar("Terrain/Rivers/Surface", "Roughness", &s.riverRoughness, 0.02f, 1.0f, 0.005f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Ripple size (m)", &s.riverRippleSize, 0.1f, 50.0f, 0.1f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Ripple strength", &s.riverRippleStrength, 0.0f, 2.0f, 0.01f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Flow speed", &s.riverFlowSpeed, 0.0f, 10.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Lake ripple", &s.riverLakeRipple, 0.0f, 2.0f, 0.01f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Foam strength", &s.riverFoamStrength, 0.0f, 4.0f, 0.05f);
	Tweak::color3("Terrain/Rivers/Surface", "Foam colour", &s.riverFoamColor);
	Tweak::floatVar("Terrain/Rivers/Surface", "Edge softness", &s.riverEdgeSoftness, 0.01f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Lake edge fade (m)", &s.riverLakeEdgeFade, 0.01f, 5.0f, 0.01f);
	// Waves: the ocean's FFT field, dragged downstream. Real geometry inside Near radius.
	Tweak::floatVar("Terrain/Rivers/Surface", "Wave height", &s.riverWaveHeight, 0.0f, 2.0f, 0.005f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Wave tiling", &s.riverWaveTiling, 0.25f, 20.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Wave rapids", &s.riverWaveRapids, 0.0f, 20.0f, 0.1f);
	// Small rivers: below this channel depth the waves shrink and the flow slows. Lakes are full size.
	Tweak::floatVar("Terrain/Rivers/Surface", "Full size depth (m)", &s.riverFullSizeDepth, 0.01f, 20.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Small river flow", &s.riverSmallFlow, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Near radius (m)", &s.riverNearRadius, 0.0f, 2000.0f, 10.0f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Near spacing (m)", &s.riverNearSpacing, 0.1f, 5.0f, 0.05f);
	Tweak::intVar("Terrain/Rivers/Surface", "Near across", &s.riverNearAcross, 2, 64, 1.0f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Near drop (m)", &s.riverNearDrop, 0.0f, 5.0f, 0.01f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Wetness", &s.riverWetness, 0.0f, 1.0f, 0.01f);
	// Mist off rapids and falls (river_mist.cs.glsl, Effects/river_mist.pfx).
	Tweak::floatVar("Terrain/Rivers/Surface", "Mist radius (m)", &s.riverMistRadius, 10.0f, 2000.0f, 5.0f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Mist rate", &s.riverMistRate, 0.0f, 20.0f, 0.01f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Mist threshold", &s.riverMistThreshold, 0.0f, 0.99f, 0.01f);
	// Exponent on the whitewater past the threshold; size weight 0 = small rivers mist as much as large ones.
	Tweak::floatVar("Terrain/Rivers/Surface", "Mist curve", &s.riverMistCurve, 0.1f, 8.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Mist size weight", &s.riverMistSizeWeight, 0.0f, 1.0f, 0.01f);
	// Across the channel: 0 = even over the width, higher = toward the centre line.
	Tweak::floatVar("Terrain/Rivers/Surface", "Mist centering", &s.riverMistCentering, 0.0f, 8.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Mist speed", &s.riverMistSpeed, 0.0f, 2.0f, 0.01f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Mist kick (m/s)", &s.riverMistKick, 0.0f, 10.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Mist height (m)", &s.riverMistHeight, -2.0f, 5.0f, 0.05f);
	// Plunge mist: m of river per m of fall. 0 = none.
	Tweak::floatVar("Terrain/Rivers/Surface", "Mist plunge", &s.riverMistPlunge, 0.0f, 10.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Plunge mist centering", &s.riverPlungeMistCentering, 0.0f, 8.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Plunge mist speed", &s.riverPlungeMistSpeed, 0.0f, 2.0f, 0.01f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Plunge mist kick (m/s)", &s.riverPlungeMistKick, 0.0f, 10.0f, 0.05f);
	Tweak::floatVar("Terrain/Rivers/Surface", "Plunge mist height (m)", &s.riverPlungeMistHeight, -2.0f, 5.0f, 0.05f);
}

// Tile size, Spacing and Friction rebuild the collider tiles (TerrainCollider::initialize listener).
void Settings::registerTerrainCollider(TerrainColliderSettings& s)
{
	Tweak::boolean("Terrain/Collision", "Enabled", &s.enabled);
	Tweak::floatVar("Terrain/Collision", "Radius", &s.radius, 16.0f, 512.0f, 1.0f);
	Tweak::floatVar("Terrain/Collision", "Tile size", &s.tileSize, 8.0f, 128.0f, 1.0f);
	// 1 m matches the render LOD0 lattice, so collision matches the drawn surface.
	Tweak::floatVar("Terrain/Collision", "Spacing", &s.spacing, 0.25f, 8.0f, 0.05f);
	Tweak::floatVar("Terrain/Collision", "Friction", &s.friction, 0.0f, 2.0f, 0.01f);
}
