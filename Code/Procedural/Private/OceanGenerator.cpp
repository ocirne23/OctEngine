module;

#include <immintrin.h> // F16C: estimateWaveExtents decodes the half readback 8 lanes at a time

module Procedural;

import Core;
import Core.glm;
import Core.Camera;
import Core.Sphere;
import Core.Transform;
import Core.Time;
import Settings;
import Settings.Tweaks;

import RendererVK;
import File;
import Spatial;

import :OceanGenerator;
import :TerrainSampler;

namespace Procedural
{
	OceanGenerator::~OceanGenerator()
	{
		joinRender(); // the render job reads m_sectors
		// Free the sectors while the renderer/device are still alive (each node before its container).
		m_sectors.clear();
	}

	void OceanGenerator::joinRender()
	{
		Globals::jobSystem.wait(m_renderCounter); // main helps; a no-op once the job is done
		if (m_renderPending)
		{
			// Job outputs for the renderer, stored on main: the trough, the extent (GPU cull pad), and the surface under the camera
			// (-FLT_MAX = no water: land past the run-up band, or readback not primed).
			m_renderPending = false;
			Renderer& renderer = Globals::rendererVK;
			renderer.setOceanWaveTrough(m_waveTrough);
			renderer.setOceanDisplacementExtent(displacementExtent());
			if (m_cameraSurfaceY > -1.0e30f)
				renderer.setCameraWaterSurface(m_cameraSurfaceY);
			else
				renderer.clearCameraWaterSurface();
		}
	}

	void OceanGenerator::initialize()
	{
		ProfileScope scope("OceanGenerator::initialize", EProfileCategory::Procedural);
		auto gridDirty = [this]() { m_gridDirty = true; };

		Tweak::onChange(m_settings.worldScale, this, gridDirty);
		Tweak::onChange(m_settings.ringCell, this, gridDirty);
		Tweak::onChange(m_settings.ringRes, this, gridDirty);
		Tweak::onChange(m_settings.rings, this, gridDirty);
		Tweak::onChange(m_settings.horizonBand, this, gridDirty);
	}

	void OceanGenerator::rebuildGrid()
	{
		ProfileScope profileScope2("rebuildGrid", EProfileCategory::Procedural);
		joinRender(); // the render job pushes m_sectors' nodes

		m_gridDirty = false;
		retireGrid(); // release the previous grid first (nodes before their meshes); its memory waits
		if (!m_material.isValid())
			m_material = RenderMaterial::createForMesh(RendererVKLayout::EPipelineIndex::Ocean, false); // the animated surface isn't in the TLAS

		// Geometry clipmap (Ocean.md): ring 0 a full NxN grid, each outer ring an annulus at double the cell. Built as sectors
		// (one node and spatial entry each); borders duplicate identical vertices, so they stay watertight.
		const int   N = glm::clamp(m_settings.ringRes & ~3, 16, 1024); // multiple of 4: hole/sector edges stay on the lattice
		const float c0 = glm::max(m_settings.ringCell * m_settings.worldScale, 0.001f); // world metres
		const int   rings = glm::clamp(m_settings.rings, 1, 12);
		constexpr float MORPH_BAND_START = 0.7f; // morph over the outer 30% of each ring

		oc::vector<glm::vec3> positions;
		oc::vector<glm::vec3> normals;
		oc::vector<glm::vec3> texCoords;
		oc::vector<uint32> indices;
		const auto pushTri = [&](uint32 a, uint32 b, uint32 c) {
			indices.push_back(a); indices.push_back(b); indices.push_back(c); // up-facing
			indices.push_back(a); indices.push_back(c); indices.push_back(b); // down-facing
		};

		// Wraps the accumulated arrays into one sector (one mesh, one node). No LOD chain: a generated level would break the lattice the morph needs.
		bool emittingHorizonBand = false;
		RenderMeshData meshData;
		const auto emitSector = [&]() {
			if (indices.empty())
				return;
			MeshGeometryDesc geom;
			geom.positions = positions.data();
			geom.normals = normals.data();
			geom.texCoords = texCoords.data();
			geom.numVertices = (uint32)positions.size();
			geom.indices = indices.data();
			geom.numIndices = (uint32)indices.size();
			meshData.build(geom);
			RenderMesh mesh = Globals::rendererVK.createMesh(meshData, "Ocean");
			if (mesh.isValid())
			{
				Sector& s = m_sectors.emplace_back();
				s.mesh = oc::move(mesh);
				s.node = Globals::rendererVK.spawnMeshNode(s.mesh, m_material.index(), RendererVKLayout::EPipelineIndex::Ocean,
					Transform(glm::vec3(0.0f, m_seaLevel, 0.0f), 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
				s.node.setPassMask(RendererVKLayout::PASS_MAIN);
				const Sphere& bounds = s.mesh.getBounds(); // the AABB's centre + half diagonal
				glm::vec2 mn(FLT_MAX), mx(-FLT_MAX);
				for (const glm::vec3& p : positions)
				{
					mn = glm::min(mn, glm::vec2(p.x, p.z));
					mx = glm::max(mx, glm::vec2(p.x, p.z));
				}
				s.localCenter = bounds.pos;
				s.halfXZ = (mx - mn) * 0.5f;
				s.horizonBand = emittingHorizonBand;
				s.baseRadius = bounds.radius; // the flat lattice; update() pads it live
			}
			positions.clear();
			normals.clear();
			texCoords.clear();
			indices.clear();
		};

		// Vertices + quads for cell range [i0,i1) x [j0,j1) of ring r (vertex grid is the +1 superset).
		const auto emitBlock = [&](int r, int i0, int i1, int j0, int j1) {
			const float cell = c0 * float(1 << r);
			const float outerH = cell * float(N) * 0.5f; // this ring's coverage half-extent
			const uint32 base = (uint32)positions.size();
			const int w = i1 - i0 + 1;
			for (int j = j0; j <= j1; ++j)
			{
				for (int i = i0; i <= i1; ++i)
				{
					const float x = float(i - N / 2) * cell;
					const float z = float(j - N / 2) * cell;
					const float cheb = glm::max(std::fabs(x), std::fabs(z));
					const float morph = glm::clamp((cheb - MORPH_BAND_START * outerH) / ((1.0f - MORPH_BAND_START) * outerH), 0.0f, 1.0f);
					positions.push_back(glm::vec3(x, 0.0f, z));
					normals.push_back(glm::vec3(0.0f, 1.0f, 0.0f));
					texCoords.push_back(glm::vec3(cell, morph, 0.0f));
				}
			}
			for (int j = j0; j < j1; ++j)
			{
				for (int i = i0; i < i1; ++i)
				{
					const uint32 a = base + (uint32)((j - j0) * w + (i - i0));
					const uint32 b = a + 1;
					const uint32 c = a + (uint32)w;
					const uint32 d = c + 1;
					pushTri(a, c, b);
					pushTri(b, c, d);
				}
			}
		};

		// Ring 0: one sector.
		emitBlock(0, 0, N, 0, N);
		emitSector();
		// Outer rings: the hole is exactly the central [N/4, 3N/4) cell block (the previous ring's
		// coverage), leaving 4 corner blocks + 4 edge strips.
		const int q = N / 4, q3 = 3 * N / 4;
		for (int r = 1; r < rings; ++r)
		{
			emitBlock(r, 0, q, 0, q);    emitSector(); // corners
			emitBlock(r, q3, N, 0, q);   emitSector();
			emitBlock(r, 0, q, q3, N);   emitSector();
			emitBlock(r, q3, N, q3, N);  emitSector();
			emitBlock(r, q, q3, 0, q);   emitSector(); // edge strips
			emitBlock(r, q, q3, q3, N);  emitSector();
			emitBlock(r, 0, q, q, q3);   emitSector();
			emitBlock(r, q3, N, q, q3);  emitSector();
		}

		// Horizon band: a coarse quad ring from the outer ring's edge to the far plane (Ocean.md). Its cell size is stored NEGATED,
		// which flags it to the vertex shaders: the land cull must skip it, since a buried inner vertex would drop a km-wide slice of horizon.
		if (m_settings.horizonBand && m_lastFar > 0.0f)
		{
			const float lastCell = c0 * float(1 << (rings - 1));
			const float outerH = lastCell * float(N) * 0.5f;
			if (m_lastFar > outerH * 1.01f)
			{
				const float step = 2.0f * lastCell;
				const float scale = m_lastFar / outerH;
				const int M = N / 2; // segments per side on the morphed lattice
				emittingHorizonBand = true;
				const glm::vec2 corners[5] = {
					{ -outerH, -outerH }, { outerH, -outerH }, { outerH, outerH }, { -outerH, outerH }, { -outerH, -outerH } };
				for (int side = 0; side < 4; ++side)
				{
					const glm::vec2 a = corners[side];
					const glm::vec2 d = (corners[side + 1] - a) / float(M);
					for (int k = 0; k <= M; ++k)
					{
						const glm::vec2 p = a + d * float(k);
						positions.push_back(glm::vec3(p.x, 0.0f, p.y));
						normals.push_back(glm::vec3(0.0f, 1.0f, 0.0f));
						texCoords.push_back(glm::vec3(-step, 0.0f, 0.0f)); // negative = horizon band
					}
					for (int k = 0; k <= M; ++k)
					{
						const glm::vec2 p = (a + d * float(k)) * scale;
						positions.push_back(glm::vec3(p.x, 0.0f, p.y));
						normals.push_back(glm::vec3(0.0f, 1.0f, 0.0f));
						texCoords.push_back(glm::vec3(-step * scale, 0.0f, 0.0f)); // negative = horizon band
					}
					for (uint32 k = 0; k < (uint32)M; ++k)
					{
						const uint32 in0 = k, in1 = k + 1;
						const uint32 out0 = (uint32)(M + 1) + k, out1 = out0 + 1;
						pushTri(in0, in1, out0);
						pushTri(in1, out1, out0);
					}
					emitSector();
				}
			}
		}

		// Culling entries, registered once m_sectors is final (&node stays valid): userData = the node address tagged SpatialTerrainTag_Ocean.
		for (Sector& s : m_sectors)
			s.spatialEntry = SpatialEntry(Globals::spatialIndex.registerEntry(
				glm::dvec3(s.localCenter) + glm::dvec3(0.0, m_seaLevel, 0.0),
				s.baseRadius + displacementExtent(), (uint64)&s.node | SpatialTerrainTag_Ocean,
				SpatialLayer_Terrain, false));
	}

	// Everything that draws is released NOW (culling entries, then nodes before their meshes); the
	// vector itself - every Sector's address - waits until no hand-over list can name its nodes.
	void OceanGenerator::retireGrid()
	{
		if (m_sectors.empty())
			return;
		for (Sector& s : m_sectors)
		{
			s.spatialEntry.reset();
			s.node.destroy();
			s.mesh.destroy();
		}
		m_retiredGrids.push_back({ Globals::spatialIndex.visibleCollectGeneration(), oc::move(m_sectors) });
		m_sectors.clear(); // moved-from: already empty, clear() makes it explicit
	}

	// Shore-flow steering (Ocean.md, Wind): the sim wind slews toward the camera's shore vote, so the whole sea travels inland.
	// The per-pixel flow rotation (oceanFlowRotation) stays disabled in the shader: it creases the sea.
	// Base sim wind: the wind's heading, turned to the spectrum's convention (its waves travel AGAINST the wind vector).
	float OceanGenerator::baseWindAngle() const
	{
		return glm::radians(Globals::rendererVK.getWindParams().angleDeg) + 3.14159265f;
	}

	float OceanGenerator::windSpeed() const
	{
		return glm::max(Globals::rendererVK.getWindParams().speed, 0.0f) * glm::max(m_settings.windSpeedScale, 0.0f);
	}

	float OceanGenerator::steeredWindAngle(const Camera& camera)
	{
		const float baseAngle = baseWindAngle();
		if (!m_settings.windSteerEnabled || m_settings.windSteerRate <= 0.0f)
		{
			m_windSteerSynced = false; // re-adopt the base wind when steering comes back on
			return baseAngle;
		}
		if (!m_windSteerSynced)
		{
			m_steeredWindAngle = baseAngle;
			m_windSteerSynced = true;
		}
		glm::vec2 sum(0.0f);
		if (m_terrainData && m_terrainData->ranges.x > 0.0f && m_settings.windSteerRange * m_settings.worldScale > 0.0f)
		{
			// Votes from the near cascade of the streamer's baked terrain-data map. The flow direction
			// rides bits 8-15 of the bit-cast packed climate channel (HeightMapBaker's data-map layout).
			const int32 res = (int32)m_terrainData->res;
			const float texel = m_terrainData->ranges.x / (float)res;
			const int32 radius = (int32)(m_settings.windSteerRange * m_settings.worldScale / texel);
			const int32 step = glm::max(radius / 16, 1); // <= 33x33 taps of the CPU copy
			const glm::vec2 rel = glm::vec2(camera.position.x, camera.position.z) - m_terrainData->center;
			const int32 cx = (int32)std::floor(rel.x / texel) + res / 2;
			const int32 cy = (int32)std::floor(rel.y / texel) + res / 2;
			for (int32 y = glm::max(cy - radius, 0); y <= glm::min(cy + radius, res - 1); y += step)
				for (int32 x = glm::max(cx - radius, 0); x <= glm::min(cx + radius, res - 1); x += step)
				{
					const float* t = &m_terrainData->texels[((size_t)y * res + x) * 4];
					const uint32 enc = (oc::bitCast<uint32>(t[2]) >> 8) & 255u;
					if (enc == 0u || t[0] >= t[1]) // undirected or dry ground: abstains
						continue;
					const float a = (float)(enc - 1u) * (6.283185307f / 254.0f);
					sum += glm::vec2(std::cos(a), std::sin(a));
				}
		}
		// Needs a net vote of at least one texel. Votes give the direction the water TRAVELS; the wind target is the reverse.
		const float target = glm::dot(sum, sum) > 1.0f ? std::atan2(-sum.y, -sum.x) : baseAngle;
		float d = target - m_steeredWindAngle;
		d -= std::floor(d * (1.0f / 6.283185307f) + 0.5f) * 6.283185307f; // shortest arc
		// SIM delta: the steered wind reshapes the spectrum, so it must hold still under the global pause
		const float maxStep = glm::radians(m_settings.windSteerRate) * (float)glm::min(Globals::time.getSimDeltaSec(), 0.1);
		m_steeredWindAngle += glm::clamp(d, -maxStep, maxStep);
		return m_steeredWindAngle;
	}

	// The ONE place the world scale is applied (Ocean.md, World scale): tweaks are model metres, m_params is world metres.
	void OceanGenerator::pushOceanParams(Renderer& renderer, const Camera& camera)
	{
		const float windAngle = steeredWindAngle(camera); // base wind, turned toward the local shore flow
		const float modelWind = windSpeed();              // THE wind x "Wind speed scale": the MODEL U10
		const OceanWorldScaled w = oceanWorldScaled(m_settings);
		const float s = w.s;
		OceanParams& params = m_params;
		params.enabled = m_settings.enabled;
		params.windDirection = glm::vec2(std::cos(windAngle), std::sin(windAngle));
		params.windSpeed = modelWind * std::sqrt(s);
		params.fetchKm = w.fetchKm;
		params.depth = w.depth;
		params.horizonLevelOffset = w.horizonLevelOffset;
		params.amplitude = m_settings.amplitude;
		params.choppiness = m_settings.choppiness;
		params.normalStrength = m_settings.normalStrength;
		params.cascadeSizes = w.cascadeSizes;
		params.seaLevel = m_seaLevel; // the world datum: never scaled
		params.detailBias = m_settings.detailBias;
		params.absorption = w.absorption;
		params.scatterColor = m_settings.scatterColor;
		params.scatterStrength = m_settings.scatterStrength;
		params.roughness = m_settings.roughness;
		params.glintFilter = m_settings.glintFilter;
		params.microRoughness = m_settings.microRoughness;   // a slope variance: dimensionless, never scaled
		params.crestSlopeLimit = m_settings.crestSlopeLimit; // a slope ratio: dimensionless, never scaled
		params.detailStrength = m_settings.detailStrength;   // a slope scale: dimensionless
		params.detailScale = m_settings.detailScale;         // a fraction of a patch size, which is already scaled
		params.detailFadeDist = w.detailFadeDist;
		params.detailRotation = m_settings.detailRotation;   // an angle
		params.sssStrength = m_settings.sssStrength;         // a scale on the scatter colour
		params.sssPower = m_settings.sssPower;
		params.undersideTransmission = m_settings.undersideTransmission;
		params.hitLighting = m_settings.hitLighting;
		params.rtReflections = m_settings.rtReflections;
		params.debugMode = m_settings.debugMode;
		params.foamColor = m_settings.foamColor;
		params.foamBias = m_settings.foamBias;
		params.foamBreakAccel = m_settings.foamBreakAccel;
		params.foamSoftness = m_settings.foamSoftness;
		params.bubbleDepth = w.bubbleDepth;
		params.bubbleBrightness = m_settings.bubbleBrightness;
		params.bubbleBlur = w.bubbleBlur;
		params.foamFlatten = m_settings.foamFlatten; // a blend weight: never scaled
		params.foamSurfaceDecay = m_settings.foamSurfaceDecay;
		params.foamSurfaceStrength = m_settings.foamSurfaceStrength;
		params.foamTexel = w.foamTexel;
		params.foamThreshold = m_settings.foamThreshold; // a density ratio: dimensionless
		params.foamEdge = m_settings.foamEdge;
		params.foamFineWaves = m_settings.foamFineWaves;
		params.foamDetail = m_settings.foamDetail; // a slope scale: dimensionless
		params.foamDriftSpeed = m_settings.foamDrift * 0.01f * modelWind * s; // model m/s: a speed scales like a length
		// Underside path only when the camera is really under the water (a back face seen from above is a fold).
		params.cameraUnderwater = hasWater() && camera.position.y < sampleWaterHeight(camera.position.x, camera.position.z);
		params.shoalScale = m_settings.shoalScale;
		params.horizonDepth = w.horizonDepth;
		params.horizonDepthRange = w.horizonDepthRange;
		params.timeScale = w.timeScale; // Froude periods are x sqrt(s); slow the clock to the model's periods
		params.worldScale = s;           // the renderer scales the spray + the ocean-bound fog metres by it
		// Surf band narrows with the MODEL wind (scale-independent).
		const float windT = glm::smoothstep(0.0f, glm::max(m_settings.foamWindFull, 0.01f), modelWind);
		params.shoreFoamDepth = m_settings.shoreFoamDepth * s * windT;
		// Only a near-calm thins the surf's cap: none below 0.5 m/s of MODEL wind, easing in to full at 2 m/s.
		params.shoreFoamMax = m_settings.shoreFoamMax * glm::smoothstep(0.5f, 2.0f, modelWind);
		params.swashAmp = m_settings.swashAmp;
		params.shoreFoamBias = m_settings.shoreFoamBias;
		params.swashFlow = m_settings.swashFlow;
		params.cullMargin = w.cullMargin;
		params.rtRefractionRange = w.rtRefractionRange;
		params.rtReflectionRange = w.rtReflectionRange;
		params.rtReflectionMaxRough = m_settings.rtReflectionMaxRough;
		params.rtRayCutoffDist = w.rtRayCutoffDist;
		params.rtReflectionFog = m_settings.rtReflectionFog;
		renderer.setOceanParams(params);
	}

	void OceanGenerator::update(Renderer& renderer, const Camera& camera,
	                           oc::shared_ptr<const BakedTerrainData> terrainData, float seaLevel)
	{
		joinRender(); // last frame's job (already joined before present; a cheap no-op) - it reads m_sectors
		m_renderReady = false;
		{
			// Retired in increasing generation order: free the prefix no hand-over list can name any more.
			const uint32 generation = Globals::spatialIndex.visibleCollectGeneration();
			size_t freed = 0;
			while (freed < m_retiredGrids.size() && m_retiredGrids[freed].generation != generation)
				++freed;
			if (freed > 0)
				m_retiredGrids.erase(m_retiredGrids.begin(), m_retiredGrids.begin() + freed);
		}
		if (!m_settings.enabled)
		{
			if (m_disabledIdle)
				return; // parked: no profile scope, no per-frame params churn
			m_disabledIdle = true;
			m_seaLevel = seaLevel;
			// Release the clipmap (retired: the hand-over may still name its nodes); rebuildGrid() restores it on re-enable.
			// Drop the CPU snapshots too.
			retireGrid();
			m_terrainData = nullptr;
			m_dryGridSource = nullptr;
			m_dryGridValid = false;
			m_dispTile.clear();
			m_dispTileRes = 0;
			m_waveTrough = 0.0f;
			m_waveCrest = 0.0f;
			m_waveHoriz = 0.0f;
			pushOceanParams(renderer, camera);  // enabled=false gates the GPU FFT + the ocean draw
			renderer.setOceanWaveTrough(0.0f);  // no waves: the underwater-fog boundary sits at the calm level
			renderer.setOceanDisplacementExtent(0.0f);
			renderer.clearCameraWaterSurface(); // the particle water gate falls back to the calm level
			return;
		}
		m_disabledIdle = false;

		ProfileScope profileScope("Ocean", EProfileCategory::Procedural);
		// ONE sea level, owned by the terrain: adopted every frame. The swash gate compares the baked water level with it,
		// so a fork would switch the swash off everywhere.
		m_seaLevel = seaLevel;
		// Adopt the streamer's active bake: buoyancy and wind steering sample this snapshot until the next update.
		m_terrainData = oc::move(terrainData);

		// A new bake rebuilds the dry-sector block grid: per-block max of (water level - height) over the coarsest cascade.
		if (m_terrainData.get() != m_dryGridSource)
		{
			ProfileScope profileScope2("dry grid", EProfileCategory::Procedural);

			m_dryGridSource = m_terrainData.get();
			m_dryGridValid = false;
			if (m_terrainData && m_terrainData->cascades > 0 && m_terrainData->res > 0)
			{
				const uint32 res = m_terrainData->res;
				const uint32 farCascade = m_terrainData->cascades - 1;
				const float* texels = m_terrainData->texels.data() + (size_t)farCascade * res * res * 4;
				m_blockMaxDepth.fill(-FLT_MAX);
				const uint32 blockTexels = (res + DRY_BLOCKS - 1) / DRY_BLOCKS;
				for (uint32 j = 0; j < res; ++j)
				{
					float* row = &m_blockMaxDepth[(size_t)(j / blockTexels) * DRY_BLOCKS];
					for (uint32 i = 0; i < res; ++i)
					{
						const float* t = &texels[((size_t)j * res + i) * 4];
						float& blockMax = row[i / blockTexels];
						blockMax = glm::max(blockMax, t[1] - t[0]); // water level - terrain height
					}
				}
				m_dryGridCenter = m_terrainData->center;
				m_dryGridRange = m_terrainData->ranges[(int)glm::min(farCascade, 1u)];
				m_dryGridValid = m_dryGridRange > 1.0f;
			}
		}

		// Push the spectrum/shading params every frame; `enabled` also gates the GPU FFT simulation.
		pushOceanParams(renderer, camera);

		// The horizon band is sized to the camera far plane; a far change (rare - settings, VR) rebuilds.
		if (camera.far != m_lastFar)
		{
			m_lastFar = camera.far;
			m_gridDirty = true;
		}
		if (m_gridDirty || m_sectors.empty())
			rebuildGrid();
		if (m_sectors.empty())
			return;
		// Follow the camera, snapped to a multiple of the ring lattices so each world point keeps its sample position (waves stay rock-stable).
		const float snap = 8.0f * glm::max(m_settings.ringCell * m_settings.worldScale, 0.001f); // the scaled cell rebuildGrid used
		const float px = std::floor(camera.position.x / snap + 0.5f) * snap;
		const float pz = std::floor(camera.position.z / snap + 0.5f) * snap;
		const Transform xf(glm::vec3(px, m_seaLevel, pz), 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));

		// Dry-sector test (Ocean.md): a sector is skippable only when its whole footprint sits under loaded mesh (fenced on the
		// streamed mesh radius, like oceanVertexCulled). Out-of-range footprints count as wet.
		const float meshRadius = renderer.getTerrainMeshRadius();
		const glm::vec2 camXZ(camera.position.x, camera.position.z);
		const float wetNeed = glm::max(m_params.cullMargin, 0.0f) + swashReach() + DRY_COARSE_ERROR;

		// Re-center each sector's entry and node on the snapped position, only when something changed. Stays on main:
		// updateEntry must not race the entry registrations made later this frame.
		const float cullPad = displacementExtent();
		if (px != m_lastPx || pz != m_lastPz || m_seaLevel != m_lastSeaLevel || cullPad != m_lastPad)
		{
			ProfileScope profileScope2("recenter", EProfileCategory::Procedural);
			m_lastPx = px; m_lastPz = pz; m_lastSeaLevel = m_seaLevel; m_lastPad = cullPad;
			for (Sector& s : m_sectors)
			{
				if (!s.node.isValid())
					continue;
				s.node.setTransform(xf);
				if (s.spatialEntry.isValid())
					Globals::spatialIndex.updateEntry(s.spatialEntry.handle(),
						glm::dvec3(px + s.localCenter.x, m_seaLevel + s.localCenter.y, pz + s.localCenter.z),
						s.baseRadius + cullPad);
			}
		}

		// The dry test sets each sector's pass mask (0 = skipped by whoever pushes it).
		const bool dryCull = m_settings.drySectorCull && m_dryGridValid && meshRadius > 0.0f;
		for (Sector& s : m_sectors)
			s.node.setPassMask(dryCull && !s.horizonBand && sectorDry(s, px, pz, camXZ, meshRadius, wetNeed)
				? 0u : RendererVKLayout::PASS_MAIN);

		m_cameraPos = camera.position;
		m_renderReady = true; // render() kicks the job (from TerrainStreamer::render)
	}

	// Visible sectors come from the cull job's Main stamp (TerrainStreamer's render walk pushes them); with culling Off this job pushes them.
	// The readback copy, the wave-extent re-scan and the camera surface sample run on a worker, joined in joinRender before present.
	void OceanGenerator::render(bool culled)
	{
		if (!m_renderReady)
			return;
		m_renderReady = false;
		const bool cullDisabled = !culled;
		m_renderPending = true;
		Globals::jobSystem.submit([this, cullDisabled]
		{
			Renderer& renderer = Globals::rendererVK;
			if (cullDisabled)
			{
				ProfileScope renderScope("oceanRender", EProfileCategory::Procedural);
				for (const Sector& sector : m_sectors)
					renderer.renderNode(sector.node);
			}

			{
				ProfileScope copyScope("readback copy", EProfileCategory::Procedural);
				uint32 tileRes = 0;
				const oc::span<const uint16> tile = renderer.getOceanDisplacementReadback(tileRes);
				m_dispTile.assign(tile.begin(), tile.end());
				m_dispTileRes = tileRes;
			}

			estimateWaveExtents();
			m_cameraSurfaceY = sampleWaterHeight(m_cameraPos.x, m_cameraPos.z);
		}, { "oceanReadback", EProfileCategory::Procedural }, EJobPriority::High, &m_renderCounter);
	}

	// Dry-sector test against wetNeed. The horizon band is the caller's to exclude.
	bool OceanGenerator::sectorDry(const Sector& s, float px, float pz, glm::vec2 camXZ, float meshRadius, float wetNeed) const
	{
		const glm::vec2 center(px + s.localCenter.x, pz + s.localCenter.z);
		// Farthest footprint corner from the camera (the VS fences radially the same way).
		if (glm::length(glm::abs(center - camXZ) + s.halfXZ) >= meshRadius)
			return false;
		const float scale = float(DRY_BLOCKS) / m_dryGridRange;
		const glm::vec2 bMin = (center - s.halfXZ - m_dryGridCenter) * scale + float(DRY_BLOCKS) * 0.5f;
		const glm::vec2 bMax = (center + s.halfXZ - m_dryGridCenter) * scale + float(DRY_BLOCKS) * 0.5f;
		if (bMin.x < 0.0f || bMin.y < 0.0f || bMax.x >= float(DRY_BLOCKS) || bMax.y >= float(DRY_BLOCKS))
			return false; // reaches past the baked data: unknown terrain, keep it
		for (int y = (int)bMin.y; y <= (int)bMax.y; ++y)
			for (int x = (int)bMin.x; x <= (int)bMax.x; ++x)
				if (m_blockMaxDepth[(size_t)y * DRY_BLOCKS + x] > -wetNeed)
					return false;
		return true;
	}

	// FP16 -> FP32 (readback texels are RGBA16F), after Fabian Giesen's half_to_float_fast.
	static float halfToFloat(uint16 h)
	{
		const uint32 shiftedExp = 0x7C00u << 13;
		uint32 o = (uint32)(h & 0x7FFFu) << 13;
		const uint32 exp = shiftedExp & o;
		o += (127u - 15u) << 23;
		if (exp == shiftedExp)
			o += (128u - 16u) << 23; // inf/nan stays inf/nan
		else if (exp == 0)
		{
			o += 1u << 23;
			o = oc::bitCast<uint32>(oc::bitCast<float>(o) - oc::bitCast<float>((113u << 23)));
		}
		o |= (uint32)(h & 0x8000u) << 16;
		return oc::bitCast<float>(o);
	}

	// (water depth, water level) at (x, z): CPU mirror of oceanSampleShoreData, from the near cascade. Outside it: open-ocean depth.
	// Reads m_params (world-scaled, like the shaders), never the model-metre tweaks.
	glm::vec2 OceanGenerator::sampleShoreData(float x, float z) const
	{
		if (!m_terrainData || m_terrainData->texels.empty() || m_terrainData->ranges.x <= 1.0f)
			return glm::vec2(m_params.depth, m_seaLevel);
		const uint32 res = m_terrainData->res;
		const float u = (x - m_terrainData->center.x) / m_terrainData->ranges.x + 0.5f;
		const float v = (z - m_terrainData->center.y) / m_terrainData->ranges.x + 0.5f;
		if (u <= 0.0f || u >= 1.0f || v <= 0.0f || v >= 1.0f)
			return glm::vec2(m_params.depth, m_seaLevel);
		const float tx = glm::clamp(u * (float)res - 0.5f, 0.0f, (float)res - 1.001f);
		const float tz = glm::clamp(v * (float)res - 0.5f, 0.0f, (float)res - 1.001f);
		const uint32 x0 = (uint32)tx, z0 = (uint32)tz;
		const float fx = tx - (float)x0, fz = tz - (float)z0;
		const auto at = [&](uint32 i, uint32 j) { // (terrain height, water level) of the RGBA texel
			const float* t = &m_terrainData->texels[((size_t)j * res + i) * 4];
			return glm::vec2(t[0], t[1]);
		};
		const glm::vec2 hw = glm::mix(glm::mix(at(x0, z0), at(x0 + 1, z0), fx),
			glm::mix(at(x0, z0 + 1), at(x0 + 1, z0 + 1), fx), fz);
		return glm::vec2(hw.y - hw.x, hw.y);
	}

	// Wave extremes from the readback, summed over cascades (conservative: for hiding fog and padding a cull). Re-scanned sparsely.
	// The horizontal reach is kept RAW (the shader applies choppiness), so that tweak needs no re-scan.
	void OceanGenerator::estimateWaveExtents()
	{
		ProfileScope profileScope2("estimateWaveExtents", EProfileCategory::Procedural);

		if (m_waveTroughCooldown-- > 0 || m_dispTileRes == 0)
			return;
		m_waveTroughCooldown = 15;
		float troughSum = 0.0f, crestSum = 0.0f, horizSum = 0.0f;
		for (uint32 c = 0; c < RendererVKLayout::OCEAN_CASCADES; ++c)
		{
			const size_t n = (size_t)m_dispTileRes * m_dispTileRes; // even: a power-of-two tile
			const uint16* layer = m_dispTile.data() + (size_t)c * n * 4;
			// F16C: two RGBA16F texels per vector; the lanes are picked at the end (h = 1, 5; Dx, Dz = 0, 2, 4, 6).
			const __m256 signMask = _mm256_set1_ps(-0.0f);
			__m256 lo = _mm256_setzero_ps(), hi = _mm256_setzero_ps(), mag = _mm256_setzero_ps();
			for (size_t i = 0; i < n; i += 2)
			{
				const __m256 v = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(layer + i * 4)));
				lo = _mm256_min_ps(lo, v);
				hi = _mm256_max_ps(hi, v);
				mag = _mm256_max_ps(mag, _mm256_andnot_ps(signMask, v));
			}
			alignas(32) float loLanes[8], hiLanes[8], magLanes[8];
			_mm256_store_ps(loLanes, lo);
			_mm256_store_ps(hiLanes, hi);
			_mm256_store_ps(magLanes, mag);
			const float minH = glm::min(loLanes[1], loLanes[5]);  // texel.y = height displacement
			const float maxH = glm::max(hiLanes[1], hiLanes[5]);
			const float maxXZ = glm::max(glm::max(magLanes[0], magLanes[2]), glm::max(magLanes[4], magLanes[6])); // texel.xz = raw Dx / Dz
			troughSum -= minH;
			crestSum += maxH;
			horizSum += maxXZ;
		}
		m_waveTrough = troughSum;
		m_waveCrest = crestSum;
		m_waveHoriz = horizSum;
	}

	// Worst-case distance a clipmap vertex moves from its undisplaced lattice position: the cull padding. The HORIZONTAL term
	// bites first: choppiness pushes vertices sideways out of bounds that never moved, so sectors must not be dropped early.
	float OceanGenerator::displacementExtent() const
	{
		if (!m_settings.enabled)
			return 0.0f;
		const float vertical = glm::max(m_waveCrest, m_waveTrough);
		const float horizontal = glm::max(m_params.choppiness, 0.0f) * m_waveHoriz
			+ glm::clamp(0.5f * swashReach(), 0.25f, 1.0f); // the shader's own flowCap on the backflow
		return glm::length(glm::vec3(horizontal, vertical, horizontal));
	}

	// Swash run-up reach (m). MIRRORS RendererUbo.cpp's u_ocean_swashReach; sizes the on-land band that buoyancy also searches.
	float OceanGenerator::swashReach() const
	{
		return glm::clamp(m_params.swashAmp, 0.04f, 4.0f) * (m_waveTrough + 0.25f);
	}

	// CPU mirror of oceanSwashWeight (ocean_wave.inc.glsl). depth < 0 = land height.
	float OceanGenerator::swashWeight(float depth, float waterLevel) const
	{
		const float amp = glm::clamp(m_params.swashAmp, 0.04f, 4.0f);
		const float seaFade = 1.0f - glm::smoothstep(0.05f, 1.0f, std::fabs(waterLevel - m_seaLevel));
		if (seaFade <= 0.0f)
			return 0.0f; // landlocked water (lakes at altitude): no swell reaches it
		const float reach = swashReach();
		const float landFade = glm::clamp(1.0f + glm::min(depth, 0.0f) / reach, 0.0f, 1.0f);
		const float fadeIn = 1.0f - glm::smoothstep(0.0f,
			glm::max(2.0f * reach, glm::max(m_params.shoalScale, 0.0f) * glm::max(m_params.cascadeSizes.y, 1.0f)), depth);
		return amp * seaFade * landFade * fadeIn;
	}

	// CPU mirror of oceanSwashBase (no approach fade-in).
	float OceanGenerator::swashBase(float depth, float waterLevel) const
	{
		const float amp = glm::clamp(m_params.swashAmp, 0.04f, 4.0f);
		const float seaFade = 1.0f - glm::smoothstep(0.05f, 1.0f, std::fabs(waterLevel - m_seaLevel));
		const float reach = swashReach();
		const float landFade = glm::clamp(1.0f + glm::min(depth, 0.0f) / reach, 0.0f, 1.0f);
		return amp * seaFade * landFade;
	}

	// CPU mirror of oceanSampleDisplacement (ocean_wave.inc.glsl). Any shader change must land here too, or bodies float wrong.
	// Known omissions: the ring-matched vertex mip, and the flow rotation (OCEAN_FLOW_SAMPLE_ROTATION, if it returns, must return here too).
	glm::vec3 OceanGenerator::sampleDisplacement(glm::vec2 worldXZ) const
	{
		const glm::vec2 shoreHW = sampleShoreData(worldXZ.x, worldXZ.y); // (depth, water level)
		const float depth = shoreHW.x;
		const float reach = swashReach();
		glm::vec3 disp(0.0f);
		float sw = 0.0f;
		// Buried deeper than the run-up band: nothing is displaced, so skip the fetches.
		if (depth > -reach)
		{
			const uint32 res = m_dispTileRes;
			// Bilinear with wrap (the FFT patch tiles).
			const auto sampleCascade = [&](uint32 c, float L) {
				const glm::vec2 t = glm::fract(worldXZ / L) * (float)res - 0.5f;
				const int x0 = (int)std::floor(t.x), z0 = (int)std::floor(t.y);
				const float fx = t.x - (float)x0, fz = t.y - (float)z0;
				const size_t layer = (size_t)c * res * res;
				const auto fetch = [&](int i, int j) {
					const uint32 xi = (uint32)(i + (int)res) % res, zi = (uint32)(j + (int)res) % res;
					const uint16* texel = &m_dispTile[(layer + (size_t)zi * res + xi) * 4];
					return glm::vec3(halfToFloat(texel[0]), halfToFloat(texel[1]), halfToFloat(texel[2])); // Dx, h, Dz
				};
				return glm::mix(glm::mix(fetch(x0, z0), fetch(x0 + 1, z0), fx),
					glm::mix(fetch(x0, z0 + 1), fetch(x0 + 1, z0 + 1), fx), fz);
			};
			const float chop = m_params.choppiness;
			float rawY = 0.0f;
			glm::vec2 rawXZ(0.0f);
			for (uint32 c = 0; c < RendererVKLayout::OCEAN_CASCADES; ++c)
			{
				const float L = glm::max(m_params.cascadeSizes[c], 1.0f); // same floor as buildUboOcean
				const glm::vec3 d = sampleCascade(c, L);
				rawY += d.y;
				rawXZ += glm::vec2(d.x, d.z);
			}
			// Raw sum times the depth weight (mirrors oceanSurfaceWeight). The shader's "Horizon depth" floor is omitted on purpose: nothing floats there.
			const float fadeIn = 1.0f - glm::smoothstep(0.0f,
				glm::max(2.0f * reach, glm::max(m_params.shoalScale, 0.0f) * glm::max(m_params.cascadeSizes.y, 1.0f)), depth);
			const float base = swashBase(depth, shoreHW.y);
			disp = glm::vec3(rawXZ.x * chop, rawY, rawXZ.y * chop) * (1.0f - fadeIn * (1.0f - base));
			sw = base * fadeIn; // = swashWeight, with the shared base and fade-in evaluated once
			// Backflow: the tongue slides seaward as the wave recedes, gated by its thickness above the sand.
			const float flowFade = glm::smoothstep(0.0f, 0.35f, rawY * sw + depth);
			glm::vec2 flowOff = rawXZ * (chop * glm::max(m_params.swashFlow, 0.0f) * sw * flowFade);
			const float flowCap = glm::clamp(0.5f * reach, 0.25f, 1.0f);
			flowOff *= flowCap / (flowCap + glm::length(flowOff));
			disp.x += flowOff.x;
			disp.z += flowOff.y;
		}
		// No waterline floor (mirrors the shader): a trough under the seabed beaches a floating body, as the depth buffer does.
		return disp;
	}

	float OceanGenerator::sampleWaterHeight(float x, float z) const
	{
		if (!m_settings.enabled || m_dispTile.empty() || m_dispTileRes == 0)
			return -FLT_MAX;
		// Land past the run-up band has no live water (-FLT_MAX). Inside the band, water above the shoreline is the swash tongue.
		if (sampleShoreData(x, z).x <= -swashReach())
			return -FLT_MAX;
		// The maps store where the UNDISPLACED point ENDS UP, so invert with fixed-point iterations.
		const glm::vec2 query(x, z);
		glm::vec2 p = query;
		for (int i = 0; i < 2; ++i)
		{
			const glm::vec3 d = sampleDisplacement(p);
			p = query - glm::vec2(d.x, d.z);
		}
		// Waves ride the LOCAL water level, read at the source point (as the clipmap vertex does).
		return sampleShoreData(p.x, p.y).y + sampleDisplacement(p).y;
	}
}
