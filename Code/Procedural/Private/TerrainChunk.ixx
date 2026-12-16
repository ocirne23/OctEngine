export module Procedural:TerrainChunk;

import Core;
import Core.glm;
import RendererVK;

export namespace Procedural
{
	// CPU output of one generated chunk. Geometry is chunk-LOCAL in X/Z (0..chunkSize) with world-space Y.
	// No skirt, no tangents, no indices (see terrainNodeIndices).
	using TerrainChunkMesh = RenderTerrainMeshData;
}
