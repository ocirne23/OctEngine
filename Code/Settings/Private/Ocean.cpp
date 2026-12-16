module Settings.Ocean;

import Core;
import Core.glm;
import Settings.Tweaks;

// Ring cell, Ring resolution, Rings and Horizon band rebuild the clipmap (OceanGenerator::initialize listener).
void Settings::registerOcean(OceanSettings& s)
{
	Tweak::boolean("Ocean", "Enabled", &s.enabled);
	// Meters per pixel: every metre-valued tweak is a MODEL metre, drawn at model x scale. The waves keep the
	// model sea's periods (the spectrum clock slows by sqrt(scale)).
	Tweak::floatVar("Ocean", "World scale", &s.worldScale, 0.01f, 4.0f, 0.01f); // 1 = model scale
	Tweak::floatVar("Ocean", "Ring cell (m)", &s.ringCell, 0.02f, 2.0f, 0.005f);
	Tweak::intVar("Ocean", "Ring resolution", &s.ringRes, 64, 512, 4.0f);
	Tweak::intVar("Ocean", "Rings", &s.rings, 1, 10, 1.0f);
	Tweak::boolean("Ocean", "Horizon band", &s.horizonBand);
	// Exempt from the land cull: sinks under distant terrain at near sea level. Only the band moves.
	Tweak::floatVar("Ocean", "Horizon level offset (m)", &s.horizonLevelOffset, -20.0f, 5.0f, 0.1f);
	Tweak::floatVar("Ocean", "Detail bias", &s.detailBias, -2.0f, 2.0f, 0.05f);

	// TMA/JONSWAP spectrum inputs; the sea's wind is "Sky/Wind" (its speed x "Wind speed scale").
	Tweak::floatVar("Ocean/Waves", "Wind speed scale", &s.windSpeedScale, 0.0f, 100.0f, 0.1f);
	Tweak::floatVar("Ocean/Waves", "Fetch (km)", &s.fetchKm, 1.0f, 2000.0f, 1.0f);
	Tweak::floatVar("Ocean/Waves", "Depth (m)", &s.depth, 1.0f, 500.0f, 0.5f);
	// Near a coast the simulation wind turns toward the baked flow.
	Tweak::boolean("Ocean/Waves", "Flow steers wind", &s.windSteerEnabled);
	Tweak::floatVar("Ocean/Waves", "Steer rate (deg/s)", &s.windSteerRate, 0.0f, 90.0f, 0.5f);
	Tweak::floatVar("Ocean/Waves", "Steer range (m)", &s.windSteerRange, 0.0f, 2000.0f, 10.0f);
	Tweak::floatVar("Ocean/Waves", "Amplitude scale", &s.amplitude, 0.0f, 4.0f, 0.01f);
	Tweak::floatVar("Ocean/Waves", "Choppiness", &s.choppiness, 0.0f, 2.5f, 0.01f);
	Tweak::floatVar("Ocean/Waves", "Normal strength", &s.normalStrength, 0.0f, 4.0f, 0.01f);
	Tweak::floatVar("Ocean/Waves", "Cascade 0 (m)", &s.cascadeSizes.x, 16.0f, 2000.0f, 1.0f);
	Tweak::floatVar("Ocean/Waves", "Cascade 1 (m)", &s.cascadeSizes.y, 4.0f, 500.0f, 0.5f);
	Tweak::floatVar("Ocean/Waves", "Cascade 2 (m)", &s.cascadeSizes.z, 1.0f, 100.0f, 0.1f);

	Tweak::color3("Ocean/Shading", "Absorption (1/m)", &s.absorption);
	Tweak::color3("Ocean/Shading", "Scatter color", &s.scatterColor);
	Tweak::floatVar("Ocean/Shading", "Scatter strength", &s.scatterStrength, 0.0f, 4.0f, 0.01f);
	Tweak::floatVar("Ocean/Shading", "Roughness", &s.roughness, 0.02f, 0.5f, 0.001f);
	Tweak::floatVar("Ocean/Shading", "Glint filtering", &s.glintFilter, 0.0f, 2.0f, 0.05f);
	// Capillary band below the last detail octave; raise for a duller near field, 0 = a mirror where resolved.
	Tweak::floatVar("Ocean/Shading", "Micro roughness", &s.microRoughness, 0.0f, 0.05f, 0.0005f);
	// Lower = sharper crests; 0 = no limit.
	Tweak::floatVar("Ocean/Shading", "Crest slope limit", &s.crestSlopeLimit, 0.0f, 1.0f, 0.01f);
	// Sub-band detail on the shading slope only (see Docs/Context/Procedural/OceanShading.md).
	Tweak::floatVar("Ocean/Shading", "Detail strength", &s.detailStrength, 0.0f, 2.0f, 0.01f);
	Tweak::floatVar("Ocean/Shading", "Detail scale", &s.detailScale, 0.02f, 1.0f, 0.01f);
	Tweak::intVar("Ocean/Shading", "Detail octaves", &s.detailOctaves, 1, 3, 1.0f);
	Tweak::floatVar("Ocean/Shading", "Detail fade (m)", &s.detailFadeDist, 5.0f, 500.0f, 5.0f);
	Tweak::floatVar("Ocean/Shading", "Detail rotation (rad)", &s.detailRotation, 0.0f, 3.14159265f, 0.01f);
	// Crest SSS; lower falloff = a wider band under the crest.
	Tweak::floatVar("Ocean/Shading", "SSS strength", &s.sssStrength, 0.0f, 16.0f, 0.05f);
	Tweak::floatVar("Ocean/Shading", "SSS power", &s.sssPower, 1.0f, 16.0f, 0.1f);
	Tweak::floatVar("Ocean/Shading", "SSS falloff (1/m)", &s.sssFalloff, 0.0f, 8.0f, 0.01f);
	// Wave march (Docs/Context/Procedural/OceanShading.md).
	Tweak::floatVar("Ocean/Shading", "Wave shadow", &s.waveShadow, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Ocean/Shading", "Reflection occlusion", &s.mirrorOcclusion, 0.0f, 1.0f, 0.01f);
	Tweak::intVar("Ocean/Shading", "Wave march steps", &s.marchSteps, 2, 24, 1.0f);
	Tweak::floatVar("Ocean/Shading", "Wave march range (m)", &s.marchRange, 5.0f, 300.0f, 1.0f);
	Tweak::floatVar("Ocean/Shading", "Wave march softness", &s.marchSoftness, 0.01f, 0.5f, 0.005f);
	Tweak::floatVar("Ocean/Shading", "Wave march distance (m)", &s.marchDistance, 0.0f, 5000.0f, 10.0f);
	Tweak::floatVar("Ocean/Shading", "Underside transmission", &s.undersideTransmission, 0.0f, 1.0f, 0.01f);
	Tweak::boolean("Ocean/Shading", "Hit lighting", &s.hitLighting);
	Tweak::color3("Ocean/Shading", "Foam color", &s.foamColor);
	Tweak::floatVar("Ocean/Foam", "Fold bias", &s.foamBias, 0.0f, 1.2f, 0.01f);
	Tweak::floatVar("Ocean/Foam", "Break accel (g)", &s.foamBreakAccel, 0.05f, 1.5f, 0.01f);
	Tweak::floatVar("Ocean/Foam", "Softness", &s.foamSoftness, 0.02f, 2.0f, 0.01f);
	Tweak::floatVar("Ocean/Foam", "Foam wind full (m/s)", &s.foamWindFull, 0.0f, 60.0f, 0.1f);
	// World-space foam field: sticks to the water it formed on and drifts downwind.
	Tweak::floatVar("Ocean/Foam", "Foam decay", &s.foamSurfaceDecay, 0.5f, 0.9995f, 0.0005f);
	Tweak::floatVar("Ocean/Foam", "Surface foam", &s.foamSurfaceStrength, 0.0f, 4.0f, 0.01f);
	Tweak::floatVar("Ocean/Foam", "Foam texel (m)", &s.foamTexel, 0.1f, 4.0f, 0.05f);
	Tweak::floatVar("Ocean/Foam", "Foam drift (% wind)", &s.foamDrift, 0.0f, 10.0f, 0.1f);
	Tweak::floatVar("Ocean/Foam", "Foam threshold", &s.foamThreshold, 0.0f, 2.0f, 0.01f);
	Tweak::floatVar("Ocean/Foam", "Foam edge", &s.foamEdge, 0.0f, 0.5f, 0.005f);
	Tweak::floatVar("Ocean/Foam", "Foam fine waves", &s.foamFineWaves, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Ocean/Foam", "Foam detail", &s.foamDetail, 0.0f, 4.0f, 0.01f);
	// Bubble cloud.
	Tweak::floatVar("Ocean/Foam", "Bubble depth (m)", &s.bubbleDepth, 0.0f, 10.0f, 0.05f);
	Tweak::floatVar("Ocean/Foam", "Bubble brightness", &s.bubbleBrightness, 0.0f, 4.0f, 0.01f);
	Tweak::floatVar("Ocean/Foam", "Bubble blur (m)", &s.bubbleBlur, 0.0f, 32.0f, 0.1f);
	Tweak::floatVar("Ocean/Foam", "Foam flatten", &s.foamFlatten, 0.0f, 1.0f, 0.01f);

	// Shore interaction: from the terrain streamer's baked map (open sea when terrain rendering is off).
	Tweak::floatVar("Ocean/Shore", "Shoal depth scale", &s.shoalScale, 0.0f, 0.1f, 0.001f);
	// Only the assumed seabed moves, never the surface.
	Tweak::floatVar("Ocean/Shore", "Horizon depth (m)", &s.horizonDepth, 0.0f, 200.0f, 1.0f);
	Tweak::floatVar("Ocean/Shore", "Horizon depth range (m)", &s.horizonDepthRange, 0.0f, 8000.0f, 50.0f);
	Tweak::floatVar("Ocean/Shore", "Shore foam depth (m)", &s.shoreFoamDepth, 0.0f, 8.0f, 0.05f);
	Tweak::floatVar("Ocean/Shore", "Shore foam max", &s.shoreFoamMax, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Ocean/Shore", "Swash amplitude", &s.swashAmp, 0.04f, 2.0f, 0.01f);
	Tweak::floatVar("Ocean/Shore", "Shore foam bias", &s.shoreFoamBias, -1.0f, 1.0f, 0.01f);
	Tweak::floatVar("Ocean/Shore", "Swash backflow", &s.swashFlow, 0.0f, 3.0f, 0.01f);
	// Near terrain-data cascade only.
	Tweak::floatVar("Ocean/Shore", "Cull margin (m)", &s.cullMargin, 0.0f, 4.0f, 0.05f);
	Tweak::boolean("Ocean/Shore", "Dry sector cull", &s.drySectorCull);

	// Ray budget (ocean.fs.glsl): refraction and mirror rays trace the scene TLAS per pixel.
	Tweak::floatVar("Ocean/RT", "Refraction range (m)", &s.rtRefractionRange, 1.0f, 100.0f, 1.0f);
	// 1 depth, 2 swash, 3 surface weight, 5 shore foam band, 6 mirror ray (legend: ocean.fs.glsl)
	Tweak::intVar("Ocean", "Debug mode", &s.debugMode, 0, 6);
	Tweak::boolean("Ocean/RT", "Reflections", &s.rtReflections);
	Tweak::floatVar("Ocean/RT", "Reflection range (m)", &s.rtReflectionRange, 50.0f, 10000.0f, 50.0f);
	Tweak::floatVar("Ocean/RT", "Reflection max rough", &s.rtReflectionMaxRough, 0.0f, 1.0f, 0.01f);
	Tweak::floatVar("Ocean/RT", "Reflection fog", &s.rtReflectionFog, 0.0f, 4.0f, 0.01f);
	Tweak::floatVar("Ocean/RT", "Ray cutoff dist (m)", &s.rtRayCutoffDist, 0.0f, 10000.0f, 50.0f);
}
