export module Procedural:TerrainGenerator;

import Core;
import Core.glm;
import :TerrainSampler;
import :TerrainChunk;

export namespace Procedural
{
	// One quadtree node of the terrain: at `lod` it covers 2^lod x 2^lod base chunks with the same lod0Res quad grid.
	struct ChunkParams
	{
		glm::ivec2 coord{ 0, 0 }; // the node's coordinate AT ITS LOD
		uint32 lod = 0;           // 0 = a base chunk
		float  chunkSize = 128.0f; // the BASE chunk's size (m)
		uint32 lod0Res = 64;      // quads per side of every node (a power of two)
		float nodeSize() const { return chunkSize * (float)(1u << lod); }
	};

	// Generates one chunk's surface mesh (geometry only). Pure and thread-safe given a shared sampler.
	// The field is sampled in world space and includes the seabed. No skirt: the terrain VS stitches the edges.
	// `outField` (optional): the node's (lod0Res + 3)^2 sample grid with a one-point halo, for TerrainStreamer's node hook.
	void generateChunk(const ITerrainSampler& maps, const ChunkParams& params, TerrainChunkMesh& out,
	                   oc::vector<TerrainPoint>* outField = nullptr);

	// The index list every node of this lod0Res shares. stride 2 / 4 = every 2nd / 4th vertex of the grid.
	oc::vector<uint32> terrainNodeIndices(uint32 lod0Res, uint32 stride = 1);
}
