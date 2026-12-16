export module Procedural:TreeGenerator;

import Core;
import Core.glm;
import Core.Transform;

import :TreeSpecies;

// A species generates once into a TreeLibrary: trunks (with attach slots) and branch modules. compositeTree() fills a
// trunk's slots with modules from a seed. The composite is pure integer hashing (treeHash), mirrored in GLSL: keep both in step.
export namespace Procedural
{
	// One piece mesh in plain arrays (MeshGeometryDesc-compatible). `bones`: per-vertex bone index in the piece.
	struct TreeMesh
	{
		oc::vector<glm::vec3> positions;
		oc::vector<glm::vec3> normals;
		oc::vector<glm::vec3> tangents;
		oc::vector<glm::vec3> bitangents;
		oc::vector<glm::vec3> texCoords;
		oc::vector<uint8> bones;
		oc::vector<uint32> indices;

		uint32 numVertices() const { return (uint32)positions.size(); }
	};

	// A bone inside a piece (piece-local): bone 0 is the root; pivot and axis are the wind's rotation centre and direction.
	struct TreeBone
	{
		int16 parent = -1;
		glm::vec3 pivot{ 0.0f };
		glm::vec3 axis{ 0.0f, 1.0f, 0.0f };
		float length = 1.0f;
	};

	// Where a trunk accepts a module (trunk-local): the module root at `pos`, growing along `dir`, scaled to `length`.
	struct TreeSlot
	{
		glm::vec3 pos{ 0.0f };
		glm::vec3 dir{ 0.0f, 1.0f, 0.0f };
		float length = 1.0f;
		float radius = 0.1f;
	};

	// Mesh LODs per piece, all from ONE skeleton. Level 0 is the full piece.
	constexpr uint32 TREE_PIECE_LODS = 4;

	// One placed piece of a composited tree, tree-local.
	struct TreePiecePlacement
	{
		uint16 pieceIdx = 0;
		bool trunk = false;
		Transform local;
		uint8 windPhase = 0; // wind phase, 0..7
	};

	struct TreePiece
	{
		TreeMesh bark[TREE_PIECE_LODS];
		TreeMesh leaves[TREE_PIECE_LODS];
		float lodError[TREE_PIECE_LODS] = {}; // piece-local error per level, for the GPU LOD selector
		oc::vector<TreeBone> bones;
		oc::vector<TreeSlot> slots; // trunks only
		float length = 1.0f;        // trunk height / nominal module length (m)
		float baseRadius = 0.1f;    // root radius at the base (m, unscaled)
		float pitch = 0.0f;         // modules: the root's angle from world-up (rad) it was grown for
	};

	struct TreeLibrary
	{
		oc::vector<TreePiece> trunks;
		oc::vector<TreePiece> modules;
	};

	// Pure; any thread. Deterministic from the species (its seed included).
	void generateTreeLibrary(const TreeSpeciesDesc& species, TreeLibrary& out);

	// A BAKED tree variant: the composite of `seed` merged into ONE piece per LOD (bark and leaves each in one mesh),
	// at tree scale 1. Bones are dropped. Each level's error is the largest of its pieces' (x placement scale).
	void bakeTreeVariant(const TreeSpeciesDesc& species, const TreeLibrary& library, uint32 seed, TreePiece& out);

	// The composite function: a unique tree from `seed`, tree-local (the caller adds the tree transform).
	// `outTreeScale` is the species-random uniform scale the caller multiplies into that transform.
	void compositeTree(const TreeSpeciesDesc& species, const TreeLibrary& library, uint32 seed,
		oc::vector<TreePiecePlacement>& out, float& outTreeScale);

	// PCG hash - the composite's ONLY randomness, mirrored in GLSL.
	constexpr uint32 treeHash(uint32 v)
	{
		const uint32 state = v * 747796405u + 2891336453u;
		const uint32 word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
		return (word >> 22u) ^ word;
	}
	constexpr uint32 treeHash(uint32 a, uint32 b) { return treeHash(a ^ treeHash(b)); }
	constexpr float treeHash01(uint32 h) { return (float)(h >> 8) * (1.0f / 16777216.0f); }
}
