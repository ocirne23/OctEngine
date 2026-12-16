export module Procedural:MeshCache;

import Core;
import Core.glm;
import RendererVK;

import :TreeGenerator;
import :RockGenerator;

// THE GENERATED-MESH CACHE: the tree, rock and clutter generators' output under Assets/Local. One file per unit, the key
// inside (a hash of the asset text and the generator settings). The key does NOT cover the generator CODE: bump the
// matching *_MESH_CACHE_VERSION (or delete the folder) when a generator's output changes for the same inputs.
//
// Any thread (rocks and clutter from their jobs; trees from main, under AllowMainThreadIO).
export namespace Procedural
{
	constexpr uint32 TREE_MESH_CACHE_VERSION = 28;
	constexpr uint32 ROCK_MESH_CACHE_VERSION = 3;    // RockShape's layout too: the file holds it raw
	constexpr uint32 CLUTTER_MESH_CACHE_VERSION = 1; // its pebbles come from generateRockVariant too
	// The bark / leaf generators, their mip chains and the BC encoders.
	constexpr uint32 TEXTURE_CACHE_VERSION = 7;

	constexpr const char* TREE_MESH_DIR = "Local/Trees/Meshes";
	constexpr const char* ROCK_MESH_DIR = "Local/Rocks/Meshes";
	constexpr const char* CLUTTER_MESH_DIR = "Local/Clutter/Meshes";
	constexpr const char* TREE_TEXTURE_DIR = "Local/Trees/Textures";
	constexpr const char* ROCK_TEXTURE_DIR = "Local/Rocks/Textures";
	constexpr const char* CLUTTER_TEXTURE_DIR = "Local/Clutter/Textures";

	// FNV-1a 64 over an asset file's text, then any settings mixed in.
	uint64 meshCacheHash(oc::string_view text);
	uint64 meshCacheMix(uint64 hash, uint64 value);

	// A baked tree variant's far-volume density grid.
	struct TreeDensityGrid
	{
		oc::vector<float> values;
		glm::vec3 min{ 0.0f };
		glm::vec3 max{ 0.0f };
	};

	// A species: its baked variants and their density grids. False = a miss.
	bool loadTreeMeshes(const oc::string& path, uint64 hash, oc::vector<TreePiece>& variants, oc::vector<TreeDensityGrid>& density);
	void saveTreeMeshes(const oc::string& path, uint64 hash, const oc::vector<TreePiece>& variants, const oc::vector<TreeDensityGrid>& density);

	bool loadRockVariant(const oc::string& path, uint64 hash, RockVariant& out);
	void saveRockVariant(const oc::string& path, uint64 hash, const RockVariant& variant);

	bool loadClutterMeshes(const oc::string& path, uint64 hash, oc::vector<Renderer::ClutterMesh>& out);
	void saveClutterMeshes(const oc::string& path, uint64 hash, const oc::vector<Renderer::ClutterMesh>& meshes);

	// A generated material's textures as uploaded (.tex): the mip chains in their GPU encoding, plus the albedo's mean.
	struct CachedTexture
	{
		uint32 width = 0;
		uint32 height = 0;
		RenderMaterial::ETextureEncoding albedoEncoding = RenderMaterial::ETextureEncoding::Rgba8;
		RenderMaterial::ETextureEncoding normalEncoding = RenderMaterial::ETextureEncoding::Rgba8;
		oc::vector<oc::vector<uint8>> albedo;
		oc::vector<oc::vector<uint8>> normal; // empty: none
		glm::vec3 mean{ 0.0f };
		glm::vec4 leafSums{ 0.0f }; // a tree leaf atlas: its statistics instead of a mean
	};
	bool loadCachedTexture(const oc::string& path, uint64 hash, CachedTexture& out);
	void saveCachedTexture(const oc::string& path, uint64 hash, const CachedTexture& texture);
}
