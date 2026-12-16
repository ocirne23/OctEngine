export module Procedural:TreeImpostor;

import Core;
import Core.glm;

import :TreeGenerator;

// Baked stand-ins for a tree's meshes: the shadow billboard's mask, the far-tree volume's grid and the voxel tier's grid.
export namespace Procedural
{
	// A level-0 RGBA8 image to sample while baking.
	struct TreeBakeImage
	{
		oc::span<const uint8> rgba;
		uint32 size = 0;
	};

	// Cache-file hash of a bake's INPUTS (source text, piece index, BAKE_VERSION, settings), never the geometry's floats:
	// they differ in their last bits between Debug and optimized builds, and each build would re-bake the other's cache.
	uint32 treeBakeHash(uint32 source, uint32 a, uint32 b);

	// A tree's box (tree space, +Y up): its LOD-0 bark + leaves. Every side > 0.
	struct TreeBillboardBox
	{
		glm::vec3 min{ 0.0f };
		glm::vec3 max{ 1e-3f };
	};
	TreeBillboardBox billboardBox(const TreePiece& piece);

	// ---- The SHADOW BILLBOARD (RendererVK MATERIAL_FLAG_BILLBOARD) ----
	// Three crossed cards with a mask. Never drawn in the main pass.
	struct TreeBillboardLayout
	{
		uint32 stripHeight = 1;
		uint32 numMips = 1;
	};
	TreeBillboardLayout billboardLayout(uint32 size);
	// THE MASK: two bytes a texel per mip. The first is the cover (continuous across the alpha test; from `barkValue` up it
	// is leaves .. bark, RendererVK TREE_CARD_BARK). The second is the depth, 0..255 over the card's depth range (billboardMesh).
	void bakeBillboardMask(const TreePiece& piece, const TreeBakeImage& leaves, uint32 size, float barkValue, float topCardHeight,
		oc::vector<oc::vector<uint8>>& outMips);
	// The cards (both faces), UVs into the strips. `topCardHeight`: the horizontal card's height in the box (`Billboard TopCardHeight`).
	// The tangent is the crown shape's radii (rays take their normal from it); the normal's length is the depth range in metres.
	void billboardMesh(const TreeBillboardBox& box, uint32 size, float topCardHeight, TreeMesh& out);

	// The FAR-TREE VOLUME's extinction grid of a piece (RendererVK TreeVolumePipeline): res^3 voxels, x fastest, from the LOD-0 leaves
	// (or the bark, for a piece without leaves).
	void bakeTreeDensity(const TreePiece& piece, uint32 res, float leafCoverage, oc::vector<float>& out, TreeBillboardBox& outBox);

	// ---- The VOXEL tier (RendererVK LitTreeVoxel, instanced_indirect_tree_voxel.fs.glsl) ----
	// Sparse bricks, three atlases and an index: keep the constants and the layout in step with tree_voxel.inc.glsl.
	constexpr uint32 TREE_VOXEL_BRICK = 7;
	constexpr uint32 TREE_VOXEL_BRICK_TEXELS = TREE_VOXEL_BRICK + 1;
	constexpr uint32 TREE_VOXEL_SURFACE_TEXELS = 4;
	constexpr uint32 TREE_VOXEL_MAX_COLS = 128;   // bricks per atlas row: at most 8192 texels wide
	constexpr uint32 TREE_VOXEL_MIN_RES = 4;      // the last level
	constexpr uint32 TREE_VOXEL_BAKE_VERSION = 7; // bump when the voxel bake changes (its .tex re-bakes)
	struct TreeVoxelBake
	{
		uint32 width = 0;  // the opacity atlas; the surface atlas is (width / 2) x (height / 2)
		uint32 height = 0;
		oc::vector<uint8> opacity; // R8
		oc::vector<uint8> surface; // RGBA8
		uint32 indexWidth = 0;
		uint32 indexHeight = 0;
		oc::vector<uint8> index;   // RGBA8
		uint32 bricks = 0;         // stored (the header's slot not counted)
		uint32 bricksTotal = 0;    // of every level
	};
	uint32 treeVoxelLevels(uint32 res); // res down to TREE_VOXEL_MIN_RES
	uint32 treeVoxelBricks(uint32 n);   // bricks per axis of a level of n voxels
	// The grid's box: the tree's box with a voxel of margin on every side (the trilinear filter never cuts the crown).
	TreeBillboardBox treeVoxelBox(const TreePiece& piece, uint32 res);
	// Bakes the grid from the LOD-0 leaves and bark; `albedoScale` multiplies the linear colour (`Billboard AlbedoScale`).
	void bakeTreeVoxels(const TreePiece& piece, const TreeBakeImage& bark, const TreeBakeImage& leaves, uint32 res, float albedoScale,
		TreeVoxelBake& out);
	// The grid's box as 8 corners: normal = the grid coordinate (0 / 1 per axis), tangent = the box size. One mesh per variant:
	// every pass draws its FIRST quad only.
	void treeVoxelBoxMesh(const TreeBillboardBox& box, TreeMesh& out);
	constexpr float TREE_VOXEL_BOX_WIND_CODE = 2.5f; // rides the tangent's w: >= 2 = the trunk bend only (tree_wind.inc.glsl treeWindPayload)
}
