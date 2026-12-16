export module Procedural:TreeLeafTexture;

import Core;
import Core.glm;

import :TreeSpecies;

// The procedural leaf-cluster texture (placeholder until authored textures exist): a 2x2 atlas of curved-twig cluster variants.
// Stem at v = 0, growing toward v = 1. Alpha-tested at TREE_LEAF_ALPHA_CUTOFF.
// THE ATLAS HOLDS NO SPECIES COLOUR: it is a species' leaf SHAPE. Each species that names it draws it in its own colours (TreeLeafPalette).
// The channel layout (read by instanced_indirect_tree.fs.glsl and the CPU bakes) is in Docs/Context/Procedural/TreeTextures.md.
// The mip chain is built on the CPU, not by a GPU blit: each level's alpha is rescaled to keep level 0's cutoff coverage.
export namespace Procedural
{
	constexpr float TREE_LEAF_ALPHA_CUTOFF = 0.5f;
	constexpr uint32 TREE_LEAF_ATLAS_CELLS = 2; // per axis

	struct TreeLeafTexture
	{
		uint32 size = 0;                       // level 0 width = height
		oc::vector<oc::vector<uint8>> mips;    // RGBA8 per level, level 0 first
	};

	// A species' COLOURS for the atlas, linear, x the shade's scale. A texel's colour:
	// mix(mix(leaf + tone x TONE, accent, ACCENT), twig, TWIG) x SHADE. Mirrored in instanced_indirect_tree.fs.glsl.
	struct TreeLeafPalette
	{
		glm::vec3 leaf{ 0.0f };
		glm::vec3 tone{ 0.0f };   // added at tone 1
		glm::vec3 accent{ 0.0f };
		glm::vec3 twig{ 0.0f };   // absent: Bark
	};
	TreeLeafPalette treeLeafPalette(const TreeSpeciesDesc& species);

	// Level 0 of the atlas of `shape`'s `Leaves` block and of its normal map, RGBA8 each. Only `Color LeafVariation` and
	// `Color AccentShare` are read from the colours: they are part of the shape.
	void generateLeafClusterImage(const TreeSpeciesDesc& shape, uint32 size, oc::vector<uint8>& outRgba, oc::vector<uint8>& outNormal);
	// The atlas in a species' colours, RGBA8 sRGB (the bakes' input: the voxel grids, the shadow masks).
	void colourLeafClusterImage(oc::span<const uint8> albedo, oc::span<const uint8> normal, const TreeLeafPalette& palette, oc::vector<uint8>& outRgba);
	// The atlas's STATISTICS: the cover-weighted mean share of each palette colour (x the shade). leafClusterMean reads no image.
	glm::vec4 leafClusterSums(oc::span<const uint8> albedo, oc::span<const uint8> normal);
	glm::vec3 leafClusterMean(const glm::vec4& sums, const TreeLeafPalette& palette);

	// The full chain from a level 0 (generated or loaded from disk), coverage-preserving.
	void buildLeafClusterMips(oc::span<const uint8> level0, uint32 size, TreeLeafTexture& out);
	// The atlas's NORMAL chain: X / Y from the mean of the texels' unit normals, the accent share and the rim averaged.
	void buildLeafNormalMips(oc::span<const uint8> normal0, uint32 size, oc::vector<oc::vector<uint8>>& outMips);
}
