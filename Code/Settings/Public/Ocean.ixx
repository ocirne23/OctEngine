export module Settings.Ocean;

import Core;
import Core.glm;

// Procedural's OceanGenerator (CPU side). Metre-valued settings are MODEL metres, scaled once in
// OceanGenerator::pushOceanParams (not the renderer's OceanParams, which that function builds from these).
export struct OceanSettings
{
	// Clipmap geometry (rebuilds the mesh).
	bool  enabled = false;
	float worldScale = 1.0f;   // 1 = the model sea
	float ringCell = 0.25f;    // ring 0 cell size (m); doubles per ring
	int   ringRes = 256;       // cells per axis per ring
	int   rings = 8;           // ring count
	bool  horizonBand = true;  // one coarse band past the outermost ring
	float horizonLevelOffset = -0.5f; // m; sinks the band under distant terrain only
	float detailBias = 0.3f;   // mip bias on the displacement mip (negative = finer)

	// Spectrum and shading (live via setOceanParams).
	float windSpeedScale = 2.5f; // x "Sky/Wind/Speed" = U10 (m/s)
	float fetchKm = 300.0f;
	float depth = 100.0f;        // m
	bool  windSteerEnabled = true;
	float windSteerRate = 10.0f;   // deg/s
	float windSteerRange = 400.0f; // m around the camera
	float amplitude = 1.0f;
	float choppiness = 1.25f;
	float normalStrength = 1.0f;
	// FFT patch sizes (m). Scaled as a set; the ratios stay non-rational so the tilings never re-align.
	glm::vec3 cascadeSizes = glm::vec3(1536.0f, 188.0f, 25.0f);

	glm::vec3 absorption = glm::vec3(85.0f / 255.0f, 14.0f / 255.0f, 20.0f / 255.0f); // 1/m
	glm::vec3 scatterColor = glm::vec3(0.047f, 0.1f, 0.15f);
	float scatterStrength = 1.0f;
	float roughness = 0.07f;
	float glintFilter = 1.0f;
	float microRoughness = 0.002f; // dimensionless, not world scaled
	float crestSlopeLimit = 0.0f;  // 0 = off
	// Sub-band detail: shading slope only.
	float detailStrength = 0.66f;
	float detailScale = 0.33f;
	int   detailOctaves = 3;       // 1..3
	float detailFadeDist = 60.0f;  // MODEL m
	float detailRotation = 0.9f;   // radians per octave
	float sssStrength = 4.0f;
	float sssPower = 2.0f;
	float sssFalloff = 0.5f;       // 1/m (model)
	// Wave march: sun shadow and mirror occlusion by the waves.
	int   marchSteps = 8;
	float marchRange = 60.0f;      // MODEL m
	float marchSoftness = 0.08f;
	float marchDistance = 1000.0f; // MODEL m from the camera
	float waveShadow = 1.0f;
	float mirrorOcclusion = 1.0f;
	float undersideTransmission = 1.0f;
	bool  hitLighting = false;     // pipeline reload on toggle
	// Foam.
	glm::vec3 foamColor = glm::vec3(0.88f, 0.92f, 0.94f);
	float foamBias = 0.85f;        // fold threshold
	float foamBreakAccel = 0.33f;  // g units
	float foamSoftness = 1.0f;
	float foamWindFull = 15.0f;    // model U10 (m/s)
	float bubbleDepth = 0.5f;      // model m
	float bubbleBrightness = 1.25f;
	float bubbleBlur = 2.0f;       // model m
	float foamFlatten = 0.5f;
	// World-space foam field.
	float foamSurfaceDecay = 0.999f;   // retention per frame
	float foamSurfaceStrength = 1.0f;
	float foamTexel = 0.4f;        // level 0 texel (model m)
	float foamThreshold = 0.5f;
	float foamEdge = 0.33f;
	float foamFineWaves = 0.5f;
	float foamDetail = 1.25f;
	float foamDrift = 2.0f;        // % of the wind speed

	// Shore interaction (from the terrain streamer's baked terrain-data map).
	float shoalScale = 0.005f;
	// Beyond horizonDepthRange, and where the far data cascade answers, the water is at least horizonDepth deep. Only
	// the seabed moves. 0 range = off; 0 depth = no floor.
	float horizonDepth = 2.0f;
	float horizonDepthRange = 3000.0f;
	float shoreFoamDepth = 8.0f;   // m; 0 = off
	float shoreFoamMax = 1.0f;
	float swashAmp = 0.5f;         // >= 0.04
	float shoreFoamBias = 0.1f;
	float swashFlow = 0.5f;
	float cullMargin = 1.0f;       // m; 0 = off
	bool  drySectorCull = true;

	// Ray tracing budget (all live).
	float rtRefractionRange = 30.0f;    // m
	int   debugMode = 0;                // pipeline reload on change
	bool  rtReflections = true;         // pipeline reload on toggle
	float rtReflectionRange = 3000.0f;  // m
	float rtReflectionMaxRough = 0.25f;
	float rtReflectionFog = 0.2f;
	float rtRayCutoffDist = 0.0f;       // m; 0 = unlimited
};

// The world-scale conversion (Froude similarity), shared by pushOceanParams and the renderer's lockable ocean values.
export struct OceanWorldScaled
{
	float s;                  // max(World scale, 0.001)
	glm::vec3 cascadeSizes;
	glm::vec3 absorption;     // 1/m
	float fetchKm;
	float depth;
	float horizonLevelOffset;
	float horizonDepth;
	float horizonDepthRange;
	float detailFadeDist;
	float sssFalloff;         // 1/m
	float marchRange;
	float marchDistance;
	float bubbleDepth;
	float bubbleBlur;
	float foamTexel;
	float cullMargin;
	float rtRefractionRange;
	float rtReflectionRange;
	float rtRayCutoffDist;
	float timeScale;          // sqrt(s): Froude periods are x sqrt(s)
};

export inline OceanWorldScaled oceanWorldScaled(const OceanSettings& o)
{
	const float s = glm::max(o.worldScale, 0.001f);
	return OceanWorldScaled{
		.s = s,
		.cascadeSizes = o.cascadeSizes * s,
		.absorption = o.absorption / s,
		.fetchKm = o.fetchKm * s,
		.depth = o.depth * s,
		.horizonLevelOffset = o.horizonLevelOffset * s,
		.horizonDepth = o.horizonDepth * s,
		.horizonDepthRange = o.horizonDepthRange * s,
		.detailFadeDist = o.detailFadeDist * s,
		.sssFalloff = o.sssFalloff / s,
		.marchRange = o.marchRange * s,
		.marchDistance = o.marchDistance * s,
		.bubbleDepth = o.bubbleDepth * s,
		.bubbleBlur = o.bubbleBlur * s,
		.foamTexel = o.foamTexel * s,
		.cullMargin = o.cullMargin * s,
		.rtRefractionRange = o.rtRefractionRange * s,
		.rtReflectionRange = o.rtReflectionRange * s,
		.rtRayCutoffDist = o.rtRayCutoffDist * s,
		.timeScale = std::sqrt(s),
	};
}

export namespace Settings
{
	void registerOcean(OceanSettings& s);
}
