module Procedural;

import Core;
import Core.glm;
import Threading;
import :TerrainGenerator;
import :TerrainSampler;
import :TerrainChunk;

namespace Procedural
{
	void generateChunk(const ITerrainSampler& maps, const ChunkParams& params, TerrainChunkMesh& out, oc::vector<TerrainPoint>* outField)
	{
		out.vertices.clear();

		const uint32 res = glm::max(1u, params.lod0Res);
		assert(res <= 255 && "TerrainVertex holds its grid position in 8 bits");
		const uint32 vpr = res + 1;
		const float  step = params.nodeSize() / (float)res;
		const double ox = (double)params.coord.x * (double)params.nodeSize();
		const double oz = (double)params.coord.y * (double)params.nodeSize();

		// One sample per point into a grid with a one-point halo; the normals come from its neighbours. Per-vertex
		// sampling would take a V3 tile-cache lock per query.
		const uint32 gpr = vpr + 2;
		oc::vector<TerrainPoint> field((size_t)gpr * gpr);
		maps.sampleGrid(ox - (double)step, oz - (double)step, (double)step, gpr, gpr, field);
		// The V3 lock is not held here, so a pre-empting job that samples terrain cannot deadlock.
		Globals::jobSystem.preemptionPoint();

		// Signed on purpose: the border vertices ask for col/row -1, which the halo holds.
		const auto at = [&](int32 col, int32 row) -> const TerrainPoint&
		{
			return field[(size_t)(row + 1) * gpr + (size_t)(col + 1)];
		};

		// Vertices, then the bricks and blocks (the ray march's data), in one allocation.
		const uint32 bricksPerSide = glm::max(res >> RendererVKLayout::TERRAIN_BRICK_SHIFT, 1u);
		const uint32 blocksPerSide = glm::max(bricksPerSide >> RendererVKLayout::TERRAIN_BLOCK_SHIFT, 1u);
		const size_t numBounds = (size_t)bricksPerSide * bricksPerSide + (size_t)blocksPerSide * blocksPerSide;
		const size_t numBrickVertices = (numBounds * sizeof(glm::vec2) + sizeof(RendererVKLayout::TerrainVertex) - 1) / sizeof(RendererVKLayout::TerrainVertex);
		out.vertices.reserve((size_t)vpr * vpr + numBrickVertices);
		glm::vec3 boundsMin(FLT_MAX), boundsMax(-FLT_MAX);

		const float eps = step;

		for (int32 row = 0; row <= (int32)res; ++row)
		{
			for (int32 col = 0; col <= (int32)res; ++col)
			{
				const float lx = (float)col * step;
				const float lz = (float)row * step;
				// The true height, including the seabed: the ocean draws its water over it.
				const float y = at(col, row).height;

				const glm::vec3 dpdu(2.0f * eps, at(col + 1, row).height - at(col - 1, row).height, 0.0f);
				const glm::vec3 dpdv(0.0f, at(col, row + 1).height - at(col, row - 1).height, 2.0f * eps);
				const glm::vec3 normal = -glm::normalize(glm::cross(dpdu, dpdv));

				// River influence, speed and water: read by the terrain VS and the grass / clutter culls.
				const TerrainPoint& p = at(col, row);
				const bool underWater = p.waterKind == ETerrainWater::River || p.waterKind == ETerrainWater::Lake;
				RendererVKLayout::TerrainVertex& vertex = out.vertices.emplace_back();
				vertex.height = y;
				vertex.setNormalLod(normal, underWater, params.lod);
				vertex.riverInfluence = (uint8)glm::round(glm::clamp(p.river, 0.0f, 1.0f) * 255.0f);
				vertex.riverSpeed = (uint8)glm::round(glm::clamp(p.riverSpeed / RendererVKLayout::TERRAIN_VERTEX_SPEED_MAX, 0.0f, 1.0f) * 255.0f);
				vertex.col = (uint8)col;
				vertex.row = (uint8)row;
				const glm::vec3 position(lx, y, lz);
				boundsMin = glm::min(boundsMin, position);
				boundsMax = glm::max(boundsMax, position);
			}
			Globals::jobSystem.preemptionPoint(); // nothing half-done between rows
		}
		out.bounds.pos = (boundsMin + boundsMax) * 0.5f;
		out.bounds.radius = glm::length(boundsMax - boundsMin) * 0.5f;
		out.minHeight = boundsMin.y;
		out.maxHeight = boundsMax.y;

		// Each brick's bounds hold every triangle in it.
		const uint32 brickCells = glm::min(RendererVKLayout::TERRAIN_BRICK_CELLS, res);
		oc::vector<glm::vec2> bricks(numBounds, glm::vec2(FLT_MAX, -FLT_MAX));
		for (uint32 brickRow = 0; brickRow < bricksPerSide; ++brickRow)
		{
			for (uint32 brickCol = 0; brickCol < bricksPerSide; ++brickCol)
			{
				glm::vec2 bound(FLT_MAX, -FLT_MAX);
				for (uint32 row = brickRow * brickCells; row <= glm::min((brickRow + 1) * brickCells, res); ++row)
				{
					for (uint32 col = brickCol * brickCells; col <= glm::min((brickCol + 1) * brickCells, res); ++col)
					{
						const float height = out.vertices[(size_t)row * vpr + col].height;
						bound = glm::vec2(glm::min(bound.x, height), glm::max(bound.y, height));
					}
				}
				bricks[(size_t)brickRow * bricksPerSide + brickCol] = bound;

				glm::vec2& block = bricks[(size_t)bricksPerSide * bricksPerSide
					+ (size_t)glm::min(brickRow >> RendererVKLayout::TERRAIN_BLOCK_SHIFT, blocksPerSide - 1u) * blocksPerSide
					+ glm::min(brickCol >> RendererVKLayout::TERRAIN_BLOCK_SHIFT, blocksPerSide - 1u)];
				block = glm::vec2(glm::min(block.x, bound.x), glm::max(block.y, bound.y));
			}
		}
		out.vertices.resize((size_t)vpr * vpr + numBrickVertices);
		memcpy(out.vertices.data() + (size_t)vpr * vpr, bricks.data(), bricks.size() * sizeof(glm::vec2));

		if (outField)
			*outField = oc::move(field);
	}

	oc::vector<uint32> terrainNodeIndices(uint32 lod0Res, uint32 stride)
	{
		const uint32 res = glm::max(1u, lod0Res);
		const uint32 vpr = res + 1;
		oc::vector<uint32> indices;
		indices.reserve((size_t)(res / stride) * (res / stride) * 6);
		for (uint32 row = 0; row + stride <= res; row += stride)
		{
			for (uint32 col = 0; col + stride <= res; col += stride)
			{
				const uint32 a = row * vpr + col;
				const uint32 b = a + stride;
				const uint32 c = (row + stride) * vpr + col;
				const uint32 d = c + stride;
				indices.push_back(a); indices.push_back(c); indices.push_back(b);
				indices.push_back(b); indices.push_back(c); indices.push_back(d);
			}
		}
		return indices;
	}
}
