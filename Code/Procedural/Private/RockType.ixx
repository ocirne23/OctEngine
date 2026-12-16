export module Procedural:RockType;

import Core;
import Core.glm;
import File; // AssetNode
export import Settings.Rocks; // RockWorldDesc

// One rock type, from a `.rock` file. A rock's colour comes from the climate; wood and cactus types carry their own.
export namespace Procedural
{
	enum class ERockShape : uint8
	{
		Boulder, // superellipsoid
		Block,   // superellipsoid
		Pillar,  // standing body, width follows a profile over its height
		Trunk,   // dead tree trunk: fallen log, stump or snag
		Cactus,  // columnar cactus with ribs and arms
	};

	enum class ERockSurface : uint8
	{
		Rock,
		Wood,   // tree bark texture, end grain on the broken faces
		Cactus, // skin colour, areoles with spines on the rib crests
	};

	// Largest size (m). A taller rock would stick out of the far volume's layer.
	constexpr float ROCK_MAX_SIZE = 22.0f;
	constexpr int ROCK_MAX_PILE = 4;
	constexpr int ROCK_PROFILE_POINTS = 5;
	constexpr int ROCK_MAX_LIMBS = 28;
	constexpr int ROCK_MAX_ARMS = 5;
	constexpr int ROCK_MAX_RIBS = 40;

	// One world placement rule (TreeWorld's rock records). A type's rules' densities add.
	struct RockPlacementDesc
	{
		float density = 0.0f;                         // per ha at full fit; 0 = the rule places nothing
		glm::vec2 temperature{ -1000.0f, 1000.0f };   // C, the ideal range (default: any climate)
		glm::vec2 precipitation{ 0.0f, 100000.0f };   // mm/yr
		float climateWidth = 0.06f;
		// Slope under the rock (rise / run): none below .x, full .y..z, none above .w.
		glm::vec4 slope{ 0.0f, 0.0f, 2.0f, 2.0f };
		float crag = 0.0f;                            // affinity to exposed bedrock, 0..1
		float talus = 0.0f;                           // affinity to the foot of steep slopes, 0..1
		float clusterSize = 0.0f;                     // m, 0 = no patches
		float clusterCoverage = 0.5f;
		glm::vec2 altitude{ 1.5f, 100000.0f };        // m above the local water level
		// Ground multipliers: plains (flat ground), rugged (.x low end, .y high end of the heights nearby), valley (< 0 = no rule).
		float plains = 1.0f;
		glm::vec2 rugged{ 1.0f };
		float valley = -1.0f;
		// Forest (.x open .. .y full forest): mixed by the trees' density there.
		glm::vec2 forest{ 1.0f };
		// Rivers (.x none .. .y full): mixed by the river influence. A rule with a River term other than 1 1 may place in a river's bed.
		glm::vec2 river{ 1.0f };
		glm::vec2 flow{ 1.0f };
		bool riverRule() const { return river != glm::vec2(1.0f); }
	};
	constexpr float ROCK_FOREST_FULL = 60.0f; // trees per ha that count as a full forest (the Forest term)

	// RockWorldDesc (the world rules over every rock type) lives in Settings.Rocks.

	struct RockTypeDesc
	{
		oc::string name;
		oc::string path;
		uint32 seed = 1;
		glm::vec2 scale{ 2.0f, 4.0f }; // m, the longest axis
		int variantCount = 6;
		float sink = 0.15f;            // fraction of the height below the ground
		float align = 1.0f;            // 0 upright .. 1 follows the ground normal

		// --- Shape (lengths are fractions of the nominal size 1) ---
		ERockShape shape = ERockShape::Boulder;
		glm::vec3 aspect{ 1.0f, 0.7f, 0.8f };
		glm::vec3 aspectVar{ 0.15f, 0.15f, 0.15f };
		float round = 0.05f;
		float squareness = 0.0f;                 // superellipsoid exponent; 0 = the shape's default
		float erosion = 0.08f;
		float warpAmplitude = 0.04f;
		float warpFrequency = 1.5f;
		float profile[ROCK_PROFILE_POINTS] = { 1.0f, 0.8f, 0.6f, 0.4f, 0.15f }; // Pillar: width base to top
		float profileVar = 0.15f;
		int group = 1;
		float groupShrink = 0.7f;
		int pile = 1;
		float pileShrink = 0.75f;
		int fractureCount = 0;
		float fractureDepth = 0.25f;
		float strataSpacing = 0.0f;              // 0 = none
		float strataDepth = 0.02f;
		float strataVar = 0.5f;
		float noiseAmplitude = 0.04f;
		float noiseFrequency = 3.0f;
		int noiseOctaves = 4;
		float noiseStretch = 1.0f;
		float ridged = 0.0f;                     // 0 smooth fbm .. 1 ridged fbm
		int pitCount = 0;
		float pitSize = 0.06f;
		float pitDepth = 0.02f;
		float splitChance = 0.0f;
		float splitGap = 0.02f;
		// Trunk:
		bool lying = false;                      // the axis along X (a fallen log); else along Y (a stump, a snag)
		glm::vec2 breakDepth{ 0.0f };
		float rootPlateChance = 0.0f;
		float rootPlateSize = 4.0f;
		int stubCount = 0;
		float stubLength = 0.05f;
		int rootCount = 0;
		float rootSpread = 2.5f;
		float hollowChance = 0.0f;
		float hollowSize = 0.6f;
		// Cactus:
		int ribCount = 0;
		float ribDepth = 0.08f;
		glm::ivec2 armCount{ 0 };
		glm::vec2 armHeight{ 0.35f, 0.7f };
		float armThickness = 0.7f;
		float armReach = 1.6f;

		// --- Surface ---
		ERockSurface surface = ERockSurface::Rock;
		oc::string bark;                         // Wood: the tree species whose bark texture it wears
		glm::vec3 color{ 1.0f };                 // Wood: a tint on that bark. Cactus: the skin
		glm::vec3 color2{ 0.85f, 0.8f, 0.62f };  // Cactus: the spines

		// --- Meshes ---
		int lodTriangles = 2000;                 // LOD 0's triangle count
		float resolution = 1.0f;                 // x "Rocks/Grid resolution"

		oc::vector<RockPlacementDesc> placements; // empty = never placed in the world
	};

	// The ground a type covers: a capsule in rock-local XZ along X, scaled by the record's scale.
	struct RockFootprint
	{
		float halfLength = 0.0f;
		float radius = 0.5f;
		float flat = 1.0f; // its widest horizontal extent / its longest axis: groundTransform's footprint
	};
	RockFootprint rockFootprint(const RockTypeDesc& type);

	// Parses a .rock file and clamps values that would break the generator. Main thread under AllowMainThreadIO, or a job.
	bool loadRockType(const oc::string& path, RockTypeDesc& out, oc::string& outError);
	// The shape keys alone, shared with the clutter's pebbles.
	void readRockShapeKeys(const AssetNode& type, RockTypeDesc& out);
	void clampRockShape(RockTypeDesc& out);
}
