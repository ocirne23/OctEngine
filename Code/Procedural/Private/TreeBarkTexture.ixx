export module Procedural:TreeBarkTexture;

import Core;
import Core.glm;

import :TreeSpecies;

// Procedural bark texture of a species. Tiles in both directions, matching the bark UVs (u around, v along, in base circumferences).
export namespace Procedural
{
	struct TreeBarkTexture
	{
		uint32 size = 0;
		oc::vector<oc::vector<uint8>> albedoMips;
		oc::vector<oc::vector<uint8>> normalMips;
	};

	// Level 0 of both maps as RGBA8 - what TreeSystem writes to / reads from Assets/Local/Trees/Textures.
	void generateBarkImages(const TreeSpeciesDesc& species, uint32 size, oc::vector<uint8>& outAlbedo, oc::vector<uint8>& outNormal);
	// Both full chains from a level 0 (generated or loaded from disk); normals renormalized per level.
	void buildBarkMips(oc::span<const uint8> albedo0, oc::span<const uint8> normal0, uint32 size, TreeBarkTexture& out);
	// A normal map's chain alone (box filter, renormalized, alpha 255), level 0 included: the billboards too.
	void buildNormalMips(oc::span<const uint8> normal0, uint32 size, oc::vector<oc::vector<uint8>>& outMips);
}
