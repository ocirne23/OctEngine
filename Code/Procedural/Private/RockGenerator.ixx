export module Procedural:RockGenerator;

import Core;
import Core.glm;

import :RockType;

// Rock shape generator. A variant is an SDF at nominal size 1, built once into a RockShape (every random decision is made
// there), then meshed on the CPU into a LOD chain. The field lives in the shape frame; the meshes are in rock-local space
// (Y up, lowest point at y = 0). A TRUNK stands on its own ground line (groundY), so its roots reach below y = 0.
export namespace Procedural
{
	constexpr uint32 ROCK_MAX_BLOCKS = (uint32)ROCK_MAX_PILE;
	constexpr uint32 ROCK_MAX_PLANES = 16;
	constexpr uint32 ROCK_MAX_PITS = 32;
	constexpr uint32 ROCK_MAX_LODS = 4;
	constexpr uint32 ROCK_LOD_MIN_TRIANGLES = 24;
	// The far volume's occupancy grid over the rock-local box (the volume supplies the extinction).
	constexpr uint32 ROCK_DENSITY_RES = 16;

	struct RockShape
	{
		ERockShape kind = ERockShape::Boulder;
		uint32 blockCount = 1;
		glm::vec3 blockCentre[ROCK_MAX_BLOCKS] = {};
		glm::vec3 blockHalf[ROCK_MAX_BLOCKS] = {};
		glm::mat3 blockRot[ROCK_MAX_BLOCKS] = {}; // shape frame -> block frame (a pile block is turned AND tilted)
		float blockProfile[ROCK_MAX_BLOCKS][ROCK_PROFILE_POINTS] = {}; // Pillar: each one's widths, base to top (max 1)
		float floorY = 0.0f;                   // Pillar: the flat floor every pillar stands on (shape frame)
		float round = 0.05f;
		float squareness = 2.0f;
		float erosion = 0.0f;
		float warpAmplitude = 0.0f;
		float warpFrequency = 1.0f;
		uint32 planeCount = 0;
		glm::vec4 planes[ROCK_MAX_PLANES] = {}; // xyz normal, w offset: the body is cut to dot(p, n) <= w
		bool split = false;
		glm::vec4 splitPlane{ 0.0f };          // the crack's centre plane
		float splitGap = 0.0f;
		uint32 pitCount = 0;
		glm::vec4 pits[ROCK_MAX_PITS] = {};     // xyz centre, w radius (a sphere subtracted)
		float strataSpacing = 0.0f;
		float strataDepth = 0.0f;
		float strataVar = 0.0f;
		float strataPhase = 0.0f;
		float noiseAmplitude = 0.0f;
		float noiseFrequency = 1.0f;
		uint32 noiseOctaves = 0;
		glm::vec3 noiseScale{ 1.0f };          // the noise's sample point x this (1 / NoiseStretch on y)
		float ridged = 0.0f;
		uint32 noiseSeed = 0;
		glm::vec3 boundsMin{ -0.5f };          // conservative: the body plus its noise
		glm::vec3 boundsMax{ 0.5f };
		float originY = 0.0f;                  // the body's lowest point in the shape frame (generateRockVariant)

		// Trunk (block 0 is the trunk):
		glm::vec2 breakDepth{ 0.0f };
		glm::vec2 breakSlant[2] = {};
		float hollow = 0.0f;                   // the hollow core's radius x the trunk's (0 = solid)
		bool standing = false;                 // the base is cut flat (it goes into the ground)
		// Limb: a round cone. `side` shares the same value along one cactus arm so its ribs line up; `along0` continues the wood coordinates.
		struct Limb
		{
			glm::vec3 a, b;
			float ra, rb;
			glm::vec3 side{ 0.0f };
			float along0 = 0.0f;
		};
		uint32 limbCount = 0;
		Limb limbs[ROCK_MAX_LIMBS] = {};
		glm::vec4 plate{ 0.0f };               // root plate: xyz centre (shape frame), w its radius (0 = none)
		float plateThickness = 0.0f;
		float groundY = 0.0f;                  // a trunk's / a cactus's ground line (shape frame)
		bool wood = false;                     // the mesh carries the wood coordinates
		// Cactus: limb 0 is the stem.
		uint32 ribCount = 0;
		float ribDepth = 0.0f;                 // x the segment's radius
		bool cactusSkin = false;               // `Surface Cactus`: texCoords.y = 3 + ribCount / 100
	};

	// Pure; any thread. Deterministic from the type (its seed included) and `seed`.
	void buildRockShape(const RockTypeDesc& type, uint32 seed, RockShape& out);
	// The field at a rock-local point (negative inside). Not an exact distance once noise and strata displace it.
	float rockSdf(const RockShape& shape, const glm::vec3& p);
	glm::vec3 rockSdfNormal(const RockShape& shape, const glm::vec3& p, float eps);

	// A rock mesh in plain arrays. texCoords.x = the vertex's cavity (1 = open, 0 = deep in a crevice).
	// Wood and cactus types carry their wood coordinates in the tangent (see Rocks.md).
	struct RockMesh
	{
		oc::vector<glm::vec3> positions;
		oc::vector<glm::vec3> normals;
		oc::vector<glm::vec3> tangents;
		oc::vector<glm::vec3> bitangents;
		oc::vector<glm::vec3> texCoords;
		oc::vector<uint32> indices;

		uint32 numVertices() const { return (uint32)positions.size(); }
	};

	struct RockVariant
	{
		RockShape shape;
		// The mesh LOD chain, level 0 first; lodError = each level's deviation in rock-local units.
		RockMesh lods[ROCK_MAX_LODS];
		float lodError[ROCK_MAX_LODS] = {};
		uint32 lodCount = 0;
		float height = 1.0f; // nominal (the body's top above y = 0)
		// ROCK_DENSITY_RES^3 (x fastest) over [densityMin, densityMax].
		oc::vector<float> density;
		glm::vec3 densityMin{ 0.0f };
		glm::vec3 densityMax{ 0.0f };
	};

	// Pure; any thread. Single-threaded inside.
	void generateRockVariant(const RockTypeDesc& type, uint32 seed, uint32 gridResolution, RockVariant& out);
}
