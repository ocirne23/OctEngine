export module File:ISceneData;

import File.fwd;

import Core;
import Core.glm;
import Animation;

// Caller-supplied geometry for createMeshScene. Arrays are numVertices long; tangents, bitangents and texCoords may be null.
// Pointers are borrowed for the call only.
export struct MeshGeometryDesc
{
	const glm::vec3* positions = nullptr;
	const glm::vec3* normals = nullptr;
	const glm::vec3* tangents = nullptr;
	const glm::vec3* bitangents = nullptr;
	const glm::vec3* texCoords = nullptr;
	uint32 numVertices = 0;
	const uint32* indices = nullptr;
	uint32 numIndices = 0;
	const char* name = "Mesh";
};

// Scene cache options. All fields are in the cache's options hash: a change re-cooks the scene.
export struct SceneCookOptions
{
	bool enableCache = true;      // false = always import directly
	bool convertTextures = true;  // convert non-DDS model textures to BC .dds
	bool generateLods = true;     // bake meshopt LOD chains for static meshes without authored LodN_ chains
	int  lodLevels = 4;           // max generated levels beyond LOD0
	float lodReduction = 0.25f;   // index-count factor per generated level
	int  lodMinIndices = 32;      // don't generate for meshes below this index count
	float decimationFactor = 1.0f; // < 1 simplifies base geometry at cook time. Never a skinned mesh.
};

// Byte ranges of a mesh in its cooked cache file, so it can be re-read after eviction (cooked scenes only).
// Attribute arrays are glm::vec3 x numVertices; indices are uint32.
export struct MeshStreamSource
{
	const char* filePath = nullptr; // cooked cache file; the string lives as long as the ISceneData
	uint64 positionsOffset = 0, normalsOffset = 0, tangentsOffset = 0, bitangentsOffset = 0, texCoordsOffset = 0;
	uint64 indicesOffset = 0;       // LOD0 index array
	uint64 lodIndicesOffset = 0;    // generated LOD levels, concatenated in level order
	uint32 numVertices = 0;
	uint32 numIndices = 0;
};

// One track of a source file as a skeleton-independent clip.
export struct ImportedClip
{
	oc::string trackName; // the track's name in the file
	ClipAsset clip;
};

export OC_FWD_ATTACH class ISceneData
{
public:

	static oc::unique_ptr<ISceneData> createAssimpLoader();
	static oc::unique_ptr<ISceneData> createProceduralLoader();

	// Wraps caller geometry as a single-mesh, single-material scene. colorRGBA (optional RGBA8) becomes the diffuse texture;
	// null = checkerboard.
	static oc::unique_ptr<ISceneData> createMeshScene(const MeshGeometryDesc& geometry,
		const uint8* colorRGBA = nullptr, uint32 colorWidth = 0, uint32 colorHeight = 0);

	// Cache-aware load from Assets/Local/Cooked (matched on source mtime, size and options), else imports, cooks and
	// writes. Null on import failure.
	static oc::unique_ptr<ISceneData> loadCached(const char* filePath, bool mergeNodes, bool preTransformVertices, const SceneCookOptions& options);

	// Appends the file's clips to outSet, retargeted to targetSkeleton BY BONE NAME. skipName drops matching animations;
	// trackName keeps only matching tracks; clipNameOverride names the clip(s) (default: file stem). False if none kept.
	static bool loadAnimations(const char* filePath, const Skeleton& targetSkeleton, AnimationSet& outSet, const char* skipName = nullptr, const char* clipNameOverride = nullptr, const char* trackName = nullptr);

	// The animation importer: every kept track of a file as a ClipAsset keyed by node name, no skeleton. Filters as in
	// loadAnimations. Cached as a clip-only cache. False (with a reason) when nothing is kept.
	static bool importClipAssets(const char* filePath, oc::vector<ImportedClip>& out, const char* skipName = nullptr, const char* trackName = nullptr, oc::string* error = nullptr);

	virtual ~ISceneData() = default;

	virtual bool initialize(const char* filePath, bool mergeNodes, bool preTransformVertices) = 0;
	virtual bool isValid() const = 0;

	virtual const oc::string& getFilePath() const = 0;
	virtual const INodeData& getRootNode() const = 0;

	virtual uint32 getNumMeshes() const = 0;
	virtual uint32 getNumMaterials() const = 0;
	virtual uint32 getNumTextures() const = 0;

	virtual const IMeshData* getMesh(const char* pMeshName) const = 0;
	virtual const IMeshData* getMesh(uint32 idx) const = 0;
	virtual bool getMeshStreamSource(uint32 /*meshIdx*/, MeshStreamSource& /*out*/) const { return false; }
	virtual const IMaterialData* getMaterial(uint32 idx) const = 0;
	virtual const ITextureData* getTexture(uint32 idx) const = 0;

	// getSkeleton() is nullptr when the scene has no bones. getAnimations() is the named set for play-by-name.
	virtual const Skeleton* getSkeleton() const { return nullptr; }
	virtual const AnimationSet* getAnimations() const { return nullptr; }
	virtual uint32 getNumAnimations() const { return 0; }
	virtual const AnimationClip* getAnimation(uint32 idx) const { return nullptr; }
	// The skeleton-independent clips the scene cache stores.
	virtual oc::span<const ImportedClip> getClipAssets() const { return {}; }
};