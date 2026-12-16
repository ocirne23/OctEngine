export module Procedural:TreeSpecies;

import Core;
import Core.glm;

// One tree species, from a `.tree` text asset (Assets/Trees/). It describes a LIBRARY of pieces (trunks with attach slots,
// branch modules) and the rules that assemble a unique tree per seed from them. See Docs/Context/Procedural/Trees.md.
export namespace Procedural
{
	enum class ETreeCrownShape : uint8
	{
		Ellipsoid, // widest in the middle of the crown (broadleaf)
		Cone,      // widest at the bottom (conifer)
		Umbrella,  // widest at the top (acacia, umbrella pine)
		Column,    // narrow and even (poplar)
		Dome,      // wide from the bottom up, rounding in only near the top: a broad flat-topped crown (old cedar)
	};

	enum class ETreeLeafType : uint8
	{
		Single,  // one double-sided diamond per leaf, solid colour
		Cluster, // alpha-tested cards showing a twig with many leaves (procedural texture, TreeLeafTexture)
	};

	enum class ETreeClusterStyle : uint8
	{
		Leaves,  // a twig with broad leaves (ClusterLeaves of them)
		Needles, // a conifer shoot: a main shoot + ClusterLeaves side shoots, all densely set with needles
		Pinnate, // bipinnate compound leaves (acacia): a rachis with ClusterLeaves pairs of pinnae lined with leaflets
		Mat,     // a ragged patch of ClusterLeaves short needle shoots filling the cell (foliage pads: no single outline)
	};

	// How one branch grows - shared by the trunk, the module root and every sub-branch level.
	struct TreeBranchShape
	{
		float curve = 20.0f;
		float curveVar = 10.0f;
		float upAttract = 0.0f;    // negative droops
		float droop = 0.0f;        // turned toward straight DOWN over the length, never past it
		float wobble = 0.0f;
		float elbows = 0.0f;
		float elbowAngle = 30.0f;
		float elbowAngleVar = 10.0f;
		float elbowUpBias = 0.5f;
		float elbowMinElevation = -15.0f; // an elbow never turns the branch lower than this (degrees vs horizontal)
		glm::vec2 elbowRange{ 0.0f, 1.0f };
		float stubs = 0.0f;
		int rings = 5;
		int sides = 5;
		// A flat BLADE (a succulent's leaf): width (across the module's X) and thickness (+Z) x the radius; 1 1 = round.
		glm::vec2 section{ 1.0f, 1.0f };
		float sectionVar = 0.0f;
		float channel = 0.0f;
		float cup = 0.0f;
		float swell = 0.0f;
		float tip = 0.0f;
	};

	// One recursion level of sub-branches inside a branch module (level 1 = children of the module root).
	struct TreeBranchLevel
	{
		int count = 6;
		float start = 0.2f;
		float length = 0.5f;
		float lengthTaper = 0.5f;
		float lengthVar = 0.0f;
		float angle = 45.0f;
		float angleVar = 10.0f;
		float radius = 0.6f;       // child base radius / parent radius at the attach point
		float rise = 0.0f;         // 0..1: start direction blended toward world-up
		float flat = 0.0f;         // 0..1: side direction blended into the horizontal
		TreeBranchShape shape;
	};

	// WORLD placement (`Placement` block, TreeWorld): trees per hectare in the ideal climate box, falling off outside it.
	// density 0 = never placed.
	struct TreePlacementDesc
	{
		float density = 0.0f;
		glm::vec2 temperature{ 10.0f, 20.0f };
		glm::vec2 precipitation{ 800.0f, 2200.0f };
		float climateWidth = 0.06f;              // falloff sigma outside the box, in the normalized climate space
		float clusterSize = 0.0f;      // m: forest patch size; 0 = no patches
		float clusterCoverage = 0.5f;
		float maxSlope = 0.6f;         // rise / run
		glm::vec2 altitude{ 1.5f, 1e9f }; // m above the local water level
		float spacing = 0.0f;          // m: no other tree within max(this, its spacing) of a higher-priority one
	};

	struct TreeSpeciesDesc
	{
		oc::string name;
		oc::string path;
		uint32 seed = 1;
		glm::vec2 scale{ 0.85f, 1.15f }; // uniform tree scale range
		bool bush = false;               // `Kind Bush`: grows around the trees of its climate (and on its own with a `Placement` block)
		oc::string climate;              // `Climate <name>`: a bush grows around the trees of its climate only
		int weight = 1;                  // `Weight n` (bushes, 1..8): how often its climate picks it - n entries in each tree's bush list
		float wood = 1.0f;               // `Wood x`: lumberyard wood per tree (TreeWorld::surveyHarvest)
		// `Undergrowth` block (trees): bushes around each tree. < 0 = the default (TreeSystem's bushUndergrowth).
		float undergrowthBushes = -1.0f;
		float undergrowthRadius = -1.0f;
		// `Wind` block: x the trunk sway (`Trunk`) and x the branch sway of the meshes (`Branch`), 0..4.
		float windTrunk = 1.0f;
		float windBranch = 1.0f;
		TreePlacementDesc placement;

		// Trunks
		int trunkCount = 4;
		glm::vec2 trunkHeight{ 8.0f, 12.0f };
		float trunkRadius = 0.3f;   // base radius (m)
		float trunkTaper = 0.25f;   // tip radius / base radius
		float trunkFlare = 0.3f;    // extra radius at the ground (fraction)
		float trunkSink = 0.5f;     // the trunk continues this far (m) below its base
		int trunkLobes = 0;         // ridges (buttresses) around the trunk; 0 = round cross-section
		glm::vec2 trunkLobeDepth{ 0.25f, 0.04f }; // ridge depth as a radius fraction at the base / above LobeHeight
		float trunkLobeHeight = 0.3f; // fraction of the height over which the ridges fade to the top depth
		float trunkTwist = 25.0f;   // degrees the ridge pattern turns over the full height
		// Multi-stem trunks (birch clumps, forked cedars): min..max stems from one base; 1 1 = one trunk.
		glm::ivec2 trunkStems{ 1, 1 };
		float trunkStemLean = 12.0f;  // degrees from vertical, outward
		float trunkStemSpread = 0.25f; // m
		float trunkFork = 0.0f;       // 0..0.9: > 0 = ONE trunk up to this fraction of the height, the stems fork from its top
		float trunkLeaderLean = 0.3f; // a fork's first stem: this x StemLean (1 = no leader)
		// The stem's TOP splits (Trunk Split). count < 2 = off.
		int trunkSplitCount = 0;
		int trunkSplitDepth = 2;
		float trunkSplitAngle = 30.0f;
		float trunkSplitSpan = 0.3f;
		// 1 = the splits FILL a half sphere over the stem's end; 0 = fan.
		float trunkSplitFill = 0.0f;
		float trunkSplitFillHeight = 1.0f; // fill: the dome's height / its radius (1 = a half sphere)
		int trunkSplitShoots = 0; // fill: short side shoots along the inner split branches
		float trunkSplitTipCurve = 1.0f; // final round bends up x this: 1 = level sheets on top (cedar), < 0 = out sideways (elm)
		TreeBranchShape trunkShape{ .curve = 8.0f, .curveVar = 4.0f, .rings = 12, .sides = 10 };

		// Crown: where and how long the attach slots are
		ETreeCrownShape crownShape = ETreeCrownShape::Ellipsoid;
		float crownStart = 0.35f;   // fraction of the trunk height where slots begin
		float crownRadius = 4.0f;   // horizontal reach at the widest point (m)
		int slots = 16;
		int crownTiers = 1;         // > 1: the slots grouped into this many whorls up the crown (layered crowns)
		float crownTierSpread = 0.35f;
		float crownTierJitter = 0.0f;  // 0..1: each tier's height and reach jitter
		float slotFill = 0.9f;      // probability that a slot gets a module
		glm::vec2 slotAngle{ 70.0f, 40.0f }; // degrees from up at the crown bottom / top
		float slotAngleVar = 10.0f;
		bool leader = false;        // one extra slot at the top continues the trunk upward
		int crownTopSlots = 0;      // > 0: a WHORL of this many level limbs at every stem's tip
		float crownTopReach = 0.6f; // their length, x the crown radius
		float crownTopAngle = 90.0f; // their angle from up (deg; 90 = level sheets)
		// Crown SplitLimbs (needs Trunk Split): per stem `count` side limbs, each splitting like the stem's top.
		int crownSplitLimbs = 0;
		float crownSplitLimbAngle = 60.0f;
		float crownSplitLimbLength = 0.25f;
		float branchRadius = 0.7f;  // max module base radius / trunk radius at the slot (caps the module scale)

		// Branch modules
		int moduleCount = 12;
		float moduleLength = 0.0f;  // nominal module length (m); 0 = crownRadius
		float moduleRadius = 0.035f; // root base radius / module length
		TreeBranchShape moduleShape{ .curve = 20.0f, .curveVar = 10.0f, .upAttract = 0.1f, .rings = 8, .sides = 6 };
		oc::vector<TreeBranchLevel> levels; // sub-branch levels below the module root

		// Leaves, on the last level's branches. For Cluster, Size / Aspect are the CARD's, and PerBranch counts cards.
		ETreeLeafType leafType = ETreeLeafType::Single;
		bool leafCross = false;     // Cluster: a second card at 90 degrees about the card's stem axis
		float leafNormalBend = 0.7f; // Cluster: 0 = flat card normals, 1 = normals point straight out of the crown
		float leafAlign = 0.0f;     // 0 = leaves stick out of the branch, 1 = they lie along it
		float leafTop = 0.0f;       // 0..1: leaves blended toward the branch's top
		// Cluster cards lifted along the module's up: x = lift (x the card size), y = a dome on top (x the module length).
		glm::vec2 leafLift{ 0.0f, 0.0f };
		float leafFaceUp = 0.0f;    // 0..1: the card's face turned toward up
		float leafDome = 0.6f;      // 0..1: leaves turned to face out of the crown and up
		float leafDomeSky = 0.4f;
		glm::vec2 leafKeep{ 0.85f, 0.6f }; // share of the per-branch leaves kept (not the pads)
		// FOLIAGE PADS (Cluster; replaces the per-branch leaves): `padCount` big cards over a flat dome per module. 0 = off.
		int padCount = 0;
		float padWidth = 0.35f;
		float padHeight = 0.08f;
		float padTilt = 0.25f;
		float padStart = 0.15f;
		// Cluster: `Leaves Texture <species>` draws that species' leaf texture in this species' colours (TreeTextures.md).
		oc::string leafTexture;
		ETreeClusterStyle clusterStyle = ETreeClusterStyle::Leaves; // Cluster: what the texture draws
		int clusterLeaves = 12;     // Cluster: leaves drawn per texture variant (Needles: side shoots per branch;
		                            // Pinnate: pinna pairs per compound leaf)
		int clusterShoots = 1;      // Needles / Pinnate: branches / compound leaves fanned out from the card's base
		float clusterLeafSize = 0.3f; // Cluster: leaf (Needles: needle) length in the texture, a fraction of the card length
		float clusterLeafWidth = 0.24f; // Cluster Leaves: a texture leaf's half width / its length (0.24 narrow, 0.45 oval)
		float leafCup = 0.5f;
		float leafVeins = 0.7f;
		float leafWrinkle = 0.3f;
		// Cluster Leaves: keep the per-leaf tilt small (0..0.5): a large one lights whole leaves white next to dark ones.
		float leafTilt = 0.08f;
		float leafSize = 0.25f;     // length (m)
		float leafAspect = 0.6f;    // width / length
		int leavesPerBranch = 8;    // per average last-level branch; longer branches get proportionally more
		int leafLevels = 1;         // how many of the deepest tiers carry leaves (1 = the last level only)

		// Procedural bark texture (TreeBarkTexture): plates separated by fissures, tiling around and along the branch.
		glm::vec2 barkPlates{ 10.0f, 3.0f }; // plates around / along one texture tile (rounded to integers)
		float barkCrack = 0.12f;    // fissure width, as a fraction of a ridge
		float barkBreakup = 0.6f;   // 0 = continuous fissure lines, 1 = mostly short segments
		float barkRelief = 1.0f;    // normal-map strength
		float barkLichen = 0.3f;    // amount of grey-green lichen patches
		// Birch-like marks (markColor) and aspen scars; see TreeSpecies.md.
		float barkLenticels = 0.0f;
		float barkLenticelSize = 1.0f;
		float barkPatches = 0.0f;
		float barkScars = 0.0f;
		glm::vec3 markColor{ 0.09f, 0.08f, 0.07f };
		// Bark sections: soft tinted areas under the marks.
		float barkSections = 0.0f;
		glm::vec3 sectionColor{ 0.45f, 0.33f, 0.24f };

		// Baked tree variants (bakeTreeVariant).
		int variantCount = 3;

		// Piece mesh LOD error scale (TreeGenerator's PIECE_LODS). > 1 = coarser levels nearer the camera.
		float lodErrorScale = 1.0f;

		// The `Billboard` block: beyond billboardDistance (0 = meshes everywhere) the main pass draws the voxel grid; the
		// shadow billboard casts the shadow at every distance.
		float billboardDistance = 50.0f;
		int billboardSize = 512;
		float billboardFadeWidth = 10.0f; // m: the mesh <-> voxels crossfade band, centred on billboardDistance
		float billboardAlbedoScale = 1.0f;
		float billboardTopCardHeight = 0.5f;
		glm::vec3 barkColor{ 0.32f, 0.24f, 0.17f };
		glm::vec3 leafColor{ 0.20f, 0.38f, 0.10f };
		glm::vec3 twigColor{ -1.0f }; // `Color Twig` (< 0 = barkColor)
		glm::vec3 leafTwigColor() const { return twigColor.x >= 0.0f ? twigColor : barkColor; }
		// Per-leaf colour spread in the texture: LeafVariation, and Accent on AccentShare of the leaves.
		float leafVariation = 1.0f;
		glm::vec3 accentColor{ 0.62f, 0.30f, 0.10f };
		float accentShare = 0.0f;
		// The FAR-TREE VOLUME's colour (sRGB; < 0 = the leaf texture's mean) x farAlbedoScale.
		glm::vec3 farColor{ -1.0f };
		float farAlbedoScale = 1.0f;
	};

	bool loadTreeSpecies(const oc::string& path, TreeSpeciesDesc& out, oc::string& outError);
}
