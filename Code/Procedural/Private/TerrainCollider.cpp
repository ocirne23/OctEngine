module Procedural;

import Core;
import Core.glm;
import Core.Transform;
import Settings;
import Settings.Tweaks;

import Physics;

import :TerrainCollider;
import :TerrainSampler;

namespace Procedural
{
	static uint64 tileKey(glm::ivec2 coord)
	{
		return (uint64)(uint32)coord.x << 32 | (uint64)(uint32)coord.y;
	}

	void TerrainCollider::initialize(void* terrainUserData)
	{
		ProfileScope scope("TerrainCollider::initialize", EProfileCategory::Procedural);
		m_terrainUserData = terrainUserData;
		const auto dirty = [this]() { m_configDirty = true; };
		Tweak::onChange(m_settings.tileSize, this, dirty);
		Tweak::onChange(m_settings.spacing, this, dirty);
		Tweak::onChange(m_settings.friction, this, dirty);
	}

	void TerrainCollider::update(oc::span<const glm::vec3> focusPoints, oc::shared_ptr<const ITerrainSampler> maps, float minRadius)
	{
		joinUpdate();
		const bool active = m_settings.enabled && maps != nullptr && Globals::physics.isInitialized() && !focusPoints.empty();
		if (!active)
		{
			// Inactive: no profile scope. Clears once on the transition, then only polls the in-flight build.
			if (!m_inactiveIdle)
			{
				m_inactiveIdle = true;
				m_tiles.clear();
				++m_generation;
				m_configDirty = false;
				m_mapsIdentity = nullptr;
			}
			if (m_buildInFlight && m_buildCounter.isDone())
			{
				m_buildResult = BuildResult{};
				m_buildInFlight = false;
			}
			return;
		}
		m_inactiveIdle = false;

		m_jobMaps = oc::move(maps);
		m_jobFocusCount = glm::min((int)focusPoints.size(), MaxFocus);
		for (int i = 0; i < m_jobFocusCount; ++i)
			m_jobFocus[i] = glm::vec2(focusPoints[i].x, focusPoints[i].z);
		m_jobTileSize = glm::clamp(m_settings.tileSize, 8.0f, 128.0f);
		m_jobRadius = glm::max(glm::max(m_settings.radius, minRadius), m_jobTileSize);
		m_jobSpacing = glm::clamp(m_settings.spacing, 0.25f, m_jobTileSize);
		m_jobFriction = m_settings.friction;
		Globals::jobSystem.submit([this]() { runUpdate(); },
			{ "Terrain collider", EProfileCategory::Procedural }, EJobPriority::Normal, &m_updateCounter);
	}

	void TerrainCollider::runUpdate()
	{
		// Drain the in-flight build first.
		BuildResult done;
		bool haveDone = false;
		if (m_buildInFlight && m_buildCounter.isDone())
		{
			done = oc::move(m_buildResult);
			m_buildInFlight = false;
			haveDone = true;
		}

		const oc::shared_ptr<const ITerrainSampler> maps = oc::move(m_jobMaps);
		if (maps.get() != m_mapsIdentity || m_configDirty)
		{
			ProfileScope clearScope("Terrain collider clear", EProfileCategory::Procedural);
			m_tiles.clear();
			++m_generation;
			m_configDirty = false;
			m_mapsIdentity = maps.get();
		}

		const float tileSize = m_jobTileSize;
		const float radius = m_jobRadius;
		const int focusCount = m_jobFocusCount;

		// Distance from a focus to a tile's XZ footprint, per axis (0 inside).
		const auto tileDist = [&](glm::ivec2 coord, const glm::vec2& focus) -> glm::vec2
		{
			const glm::vec2 lo = glm::vec2(coord) * tileSize;
			return glm::max(glm::max(lo - focus, focus - (lo + tileSize)), glm::vec2(0.0f));
		};
		// The larger axis distance to the NEAREST focus: a tile is wanted within the radius of any of them.
		const auto tileReach = [&](glm::ivec2 coord) -> float
		{
			float reach = FLT_MAX;
			for (int i = 0; i < focusCount; ++i)
			{
				const glm::vec2 d = tileDist(coord, m_jobFocus[i]);
				reach = glm::min(reach, glm::max(d.x, d.y));
			}
			return reach;
		};

		// --- Adopt the finished build: a static body at the tile origin (tile-local XZ, world Y).
		if (haveDone && done.generation == m_generation && done.mesh.isValid() && !oc::contains(m_tiles, done.key))
		{
			ProfileScope createScope("Terrain collider create body", EProfileCategory::Procedural);
			PhysicsBodyDesc desc;
			desc.userData = m_terrainUserData;
			desc.type = EPhysicsBodyType::Static;
			desc.transform = Transform(
				glm::vec3((float)done.coord.x * tileSize, 0.0f, (float)done.coord.y * tileSize),
				1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));

			PhysicsShape shape;
			shape.type = EPhysicsShapeType::Mesh;
			shape.mesh = &done.mesh; // box3d copies the b3MeshData* out; moving the wrapper after is fine
			shape.friction = m_jobFriction;
			shape.categoryBits = PhysicsLayers::bit("Terrain");

			Tile tile;
			tile.body = Globals::physics.createBody(desc, { &shape, 1 });
			tile.mesh = oc::move(done.mesh);
			tile.coord = done.coord;
			m_tiles.emplace(done.key, oc::move(tile));
		}

		// --- Evict tiles beyond the radius, with half a tile of hysteresis.
		for (auto it = m_tiles.begin(); it != m_tiles.end(); )
		{
			if (tileReach(it->second.coord) > radius + tileSize * 0.5f)
			{
				ProfileScope evictScope("Terrain collider evict", EProfileCategory::Procedural);
				it = m_tiles.erase(it);
			}
			else
				++it;
		}

		// --- Launch the nearest missing tile (one build in flight at a time).
		if (m_buildInFlight)
			return;

		// Each focus's square first: the missing tile nearest its own focus wins.
		glm::ivec2 bestCoord{ 0, 0 };
		float bestDist2 = FLT_MAX;
		for (int f = 0; f < focusCount; ++f)
		{
			const glm::vec2 focus = m_jobFocus[f];
			const int minX = (int)std::floor((focus.x - radius) / tileSize);
			const int maxX = (int)std::floor((focus.x + radius) / tileSize);
			const int minZ = (int)std::floor((focus.y - radius) / tileSize);
			const int maxZ = (int)std::floor((focus.y + radius) / tileSize);
			for (int tz = minZ; tz <= maxZ; ++tz)
			{
				for (int tx = minX; tx <= maxX; ++tx)
				{
					const glm::ivec2 coord(tx, tz);
					if (oc::contains(m_tiles, tileKey(coord)))
						continue;
					const glm::vec2 d = tileDist(coord, focus);
					if (glm::max(d.x, d.y) > radius)
						continue;
					const glm::vec2 toCenter = glm::vec2(coord) * tileSize + tileSize * 0.5f - focus;
					const float dist2 = glm::dot(toCenter, toCenter);
					if (dist2 < bestDist2)
					{
						bestDist2 = dist2;
						bestCoord = coord;
					}
				}
			}
		}
		if (bestDist2 == FLT_MAX)
			return;

		const float spacing = m_jobSpacing;
		const uint32 res = glm::clamp((uint32)std::lround(tileSize / spacing), 1u, 512u);
		const uint32 generation = m_generation;
		const uint64 key = tileKey(bestCoord);
		m_buildInFlight = true;
		Globals::jobSystem.submit([this, maps, coord = bestCoord, key, generation, tileSize, res]()
		{

			BuildResult out;
			out.key = key;
			out.coord = coord;
			out.generation = generation;

			// Same world lattice as generateChunk: tile origins are multiples of the spacing.
			const uint32 vpr = res + 1;
			const double step = (double)tileSize / (double)res;
			const double ox = (double)coord.x * (double)tileSize;
			const double oz = (double)coord.y * (double)tileSize;
			oc::vector<TerrainPoint> field((size_t)vpr * vpr);
			maps->sampleGrid(ox, oz, step, vpr, vpr, field);

			oc::vector<glm::vec3> positions;
			positions.reserve((size_t)vpr * vpr);
			for (uint32 row = 0; row < vpr; ++row)
				for (uint32 col = 0; col < vpr; ++col)
					positions.push_back({ (float)((double)col * step), field[(size_t)row * vpr + col].height, (float)((double)row * step) });

			// generateChunk's triangulation exactly, so the contact surface IS the drawn surface.
			oc::vector<uint32> indices;
			indices.reserve((size_t)res * res * 6);
			for (uint32 row = 0; row < res; ++row)
			{
				for (uint32 col = 0; col < res; ++col)
				{
					const uint32 a = row * vpr + col;
					const uint32 b = a + 1;
					const uint32 c = (row + 1) * vpr + col;
					const uint32 d = c + 1;
					indices.push_back(a); indices.push_back(c); indices.push_back(b);
					indices.push_back(b); indices.push_back(c); indices.push_back(d);
				}
			}

			// Standalone BVH build (no world touched), safe off the main thread.
			out.mesh = Globals::physics.createCollisionMesh(positions, indices);
			m_buildResult = oc::move(out); // single producer; read only after the counter completes
		}, { "Terrain collider build", EProfileCategory::Procedural }, EJobPriority::Low, &m_buildCounter);
	}
}
