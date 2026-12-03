module RendererVK;

import Core;
import File;
import :VK;
import :Device;
import :glslang;
import :Layout;
import :ShaderDatabase;
import Settings;

Shader::Shader() {}
Shader::~Shader()
{
    if (m_shaderModule)
        Globals::device.getDevice().destroyShaderModule(m_shaderModule);
}

bool Shader::initializeFromFile(vk::ShaderStageFlagBits stage, const oc::string& filePath, const oc::vector<ShaderDefine>& defines, bool assertOnFailure)
{
    const oc::string fileContent = FileSystem::readFileStr(filePath);
    if (fileContent.empty())
    {
        assert((!assertOnFailure) && "Failed to open shader file");
        return false;
    }

    return initialize(stage, fileContent, filePath, defines, assertOnFailure);
}

bool Shader::initialize(vk::ShaderStageFlagBits stage, const oc::string& shaderStr, const oc::string& debugFilePath, const oc::vector<ShaderDefine>& defines,
    bool assertOnFailure, const oc::string& pushDeclaration, ShaderStamp* stamp)
{
    oc::vector<unsigned int> spirv;
    if (!GLSLtoSPV(stage, shaderStr, spirv, debugFilePath, defines, pushDeclaration, stamp))
    {
        assert((!assertOnFailure) && "Failed to compile shader SPIRV");
        return false;
    }

    vk::ShaderModuleCreateInfo createInfo;
    createInfo.codeSize = spirv.size() * sizeof(unsigned int);
    createInfo.pCode = spirv.data();

    auto createResult = Globals::device.getDevice().createShaderModule(createInfo);
    if (createResult.result != vk::Result::eSuccess)
    {
        assert((!assertOnFailure) && "Failed to create shader module");
        return false;
    }
    m_shaderModule = createResult.value;
    Globals::device.setDebugName(m_shaderModule, debugFilePath.c_str());

    return true;
}

oc::string Shader::debugName(const oc::string& debugFilePath)
{
    const size_t slash = debugFilePath.find_last_of("/\\");
    return slash == oc::string::npos ? debugFilePath : debugFilePath.substr(slash + 1);
}

void Shader::appendDefineList(oc::string& out, const oc::vector<ShaderDefine>& defines)
{
    for (const ShaderDefine& define : defines)
    {
        const oc::string item = define.value.empty() ? define.name : define.name + "=" + define.value;
        if (oc::string(" " + out + " ").find(" " + item + " ") != oc::string::npos)
            continue;
        if (!out.empty())
            out += ' ';
        out += item;
    }
}

EShLanguage translateShaderStage(vk::ShaderStageFlagBits stage)
{
    switch (stage)
    {
    case vk::ShaderStageFlagBits::eVertex: return EShLangVertex;
    case vk::ShaderStageFlagBits::eTessellationControl: return EShLangTessControl;
    case vk::ShaderStageFlagBits::eTessellationEvaluation: return EShLangTessEvaluation;
    case vk::ShaderStageFlagBits::eGeometry: return EShLangGeometry;
    case vk::ShaderStageFlagBits::eFragment: return EShLangFragment;
    case vk::ShaderStageFlagBits::eCompute: return EShLangCompute;
    case vk::ShaderStageFlagBits::eRaygenNV: return EShLangRayGenNV;
    case vk::ShaderStageFlagBits::eAnyHitNV: return EShLangAnyHitNV;
    case vk::ShaderStageFlagBits::eClosestHitNV: return EShLangClosestHitNV;
    case vk::ShaderStageFlagBits::eMissNV: return EShLangMissNV;
    case vk::ShaderStageFlagBits::eIntersectionNV: return EShLangIntersectNV;
    case vk::ShaderStageFlagBits::eCallableNV: return EShLangCallableNV;
    case vk::ShaderStageFlagBits::eTaskNV: return EShLangTaskNV;
    case vk::ShaderStageFlagBits::eMeshNV: return EShLangMeshNV;
    default: assert(false && "Unknown shader stage"); return EShLangVertex;
    }
}

constexpr uint64 FNV_BASIS = 0xcbf29ce484222325ull; // FNV-1a 64

uint64 Shader::hashBytes(uint64 hash, const void* data, size_t size)
{
    const uint8* bytes = static_cast<const uint8*>(data);
    for (size_t i = 0; i < size; ++i)
    {
        hash ^= bytes[i];
        hash *= 0x100000001b3ull;
    }
    return hash;
}

static uint64 hashText(oc::string_view text)
{
    return Shader::hashBytes(FNV_BASIS, text.data(), text.size());
}

static bool isIdentChar(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// The frame UBO entries a text names: every u_<name> / UBO_LIVE_<name> token whose name is a registered entry
// (g_uboEntryStates). Comments and macro bodies count too - a superset only rebuilds more.
static void collectUboRefs(oc::string_view text, oc::vector<oc::string>& refs)
{
    const oc::unordered_map<oc::string, uint64>& states = RendererVKLayout::g_uboEntryStates;
    const size_t n = text.size();
    size_t i = 0;
    while (i < n)
    {
        if (!isIdentChar(text[i]))
        {
            ++i;
            continue;
        }
        const size_t start = i;
        while (i < n && isIdentChar(text[i]))
            ++i;
        const oc::string_view token = text.substr(start, i - start);
        size_t prefix = 0;
        if (token.size() > 2 && token[0] == 'u' && token[1] == '_')
            prefix = 2;
        else if (token.size() > 9 && token.substr(0, 9) == "UBO_LIVE_")
            prefix = 9;
        else
            continue;
        oc::string name(token.data() + prefix, token.size() - prefix);
        if (states.find(name) != states.end())
            refs.push_back(oc::move(name));
    }
}

// The declaration state of the named entries: what a shader that reads only them depends on. A name that is no entry
// any more hashes differently from every state.
static uint64 uboRefsHash(const oc::vector<oc::string>& refs)
{
    const oc::unordered_map<oc::string, uint64>& states = RendererVKLayout::g_uboEntryStates;
    uint64 hash = FNV_BASIS;
    for (const oc::string& name : refs)
    {
        hash = Shader::hashBytes(hash, name.data(), name.size());
        const auto it = states.find(name);
        hash = Shader::hashValue(hash, it != states.end() ? it->second : ~0ull);
    }
    return hash;
}

constexpr const char* UBO_DECLARATION_HEADER = "ubo.generated.glsl";
constexpr const char* PUSH_DECLARATION_HEADER = "push.generated.glsl";

// One include the compile resolved: the SPIR-V cache re-resolves it the same way and compares.
struct ShaderIncludeDep
{
    oc::string header;
    oc::string includer;
    oc::string resolved;
    uint64 contentHash = 0;
};

class ShaderIncluder final : public glslang::TShader::Includer
{
public:
    ShaderIncluder(const oc::string& rootFilePath, const oc::string& pushDeclaration)
        : m_pushDeclaration(pushDeclaration)
    {
        m_rootDir = FileSystem::parentPath(rootFilePath);
    }

    const oc::vector<ShaderIncludeDep>& getDeps() const { return m_deps; }

    // The UBO entries every resolved FILE names (the generated declarations are not scanned: they name everything).
    void collectFileUboRefs(oc::vector<oc::string>& refs) const
    {
        for (size_t i = 0; i < m_deps.size(); ++i)
            if (m_deps[i].header != UBO_DECLARATION_HEADER && m_deps[i].header != PUSH_DECLARATION_HEADER)
                collectUboRefs(*m_contents[i], refs);
    }

    // True when the include still resolves to the same file with the same content.
    bool isUnchanged(const ShaderIncludeDep& dep)
    {
        if (resolve(dep.header.c_str(), dep.includer.c_str()) == nullptr)
            return false;
        const ShaderIncludeDep& now = m_deps.back();
        return now.resolved == dep.resolved && now.contentHash == dep.contentHash;
    }

    IncludeResult* includeLocal(const char* headerName, const char* includerName, size_t /*depth*/) override
    {
        return resolve(headerName, includerName);
    }

    IncludeResult* includeSystem(const char* headerName, const char* includerName, size_t /*depth*/) override
    {
        return resolve(headerName, includerName);
    }

    void releaseInclude(IncludeResult* /*result*/) override {}

private:
    IncludeResult* resolve(const char* headerName, const char* includerName)
    {
        // The frame UBO's declaration is not a file: it is generated (RendererVKLayout::g_uboDeclaration).
        if (std::strcmp(headerName, UBO_DECLARATION_HEADER) == 0)
            return store(headerName, includerName, headerName, oc::string(RendererVKLayout::g_uboDeclaration));
        // The compiling pipeline's push block (PushBlock::declaration): per compile, never a file either.
        if (std::strcmp(headerName, PUSH_DECLARATION_HEADER) == 0)
        {
            assert(!m_pushDeclaration.empty() && "push.generated.glsl included, but the pipeline layout has no pushDeclaration");
            return store(headerName, includerName, headerName, oc::string(m_pushDeclaration));
        }

        oc::vector<oc::string> candidates;
        if (includerName != nullptr && includerName[0] != '\0')
        {
            const oc::string includerDir = FileSystem::parentPath(includerName);
            if (!includerDir.empty())
                candidates.push_back(FileSystem::join(includerDir, headerName));
        }
        candidates.push_back(FileSystem::join(m_rootDir, headerName));
        // Shaders/ is split into feature folders: a bare include name is found in any of them (names are unique).
        if (const oc::string* indexed = findInShaderTree(headerName))
            candidates.push_back(*indexed);

        for (const oc::string& candidate : candidates)
        {
            const oc::string resolvedPath = FileSystem::normalize(candidate);
            // Shader compiles run at startup and on F5 (an explicit user action) - main thread.
            oc::string content = FileSystem::readFileStr(resolvedPath, /*allowMainThread*/ true);
            if (content.empty())
                continue;
            return store(headerName, includerName, resolvedPath, oc::move(content));
        }
        return nullptr;
    }

    const oc::string* findInShaderTree(const char* headerName)
    {
        if (!m_treeIndexed)
        {
            m_treeIndexed = true;
            oc::vector<FileSystem::DirEntry> entries;
            FileSystem::listDirectoryRecursive("Shaders", entries, /*allowMainThread*/ true);
            for (const FileSystem::DirEntry& entry : entries)
                if (!entry.isDirectory)
                    m_shaderTree.emplace(entry.name, entry.path);
        }
        const auto it = m_shaderTree.find(oc::string(headerName));
        return it != m_shaderTree.end() ? &it->second : nullptr;
    }

    IncludeResult* store(const char* headerName, const char* includerName, const oc::string& name, oc::string content)
    {
        m_deps.push_back({ headerName, includerName != nullptr ? includerName : "", name, hashText(content) });
        const oc::string& stored = *m_contents.emplace_back(oc::make_unique<oc::string>(oc::move(content)));
        m_results.push_back(oc::make_unique<IncludeResult>(oc::toStd(name), stored.data(), stored.size(), nullptr));
        return m_results.back().get();
    }

    oc::string m_rootDir;
    const oc::string& m_pushDeclaration;
    oc::vector<ShaderIncludeDep> m_deps;
    oc::unordered_map<oc::string, oc::string> m_shaderTree; // file name -> path, every file under Shaders/
    bool m_treeIndexed = false;
    oc::vector<oc::unique_ptr<oc::string>> m_contents;
    oc::vector<oc::unique_ptr<IncludeResult>> m_results;
};

// RendererVKLayout constants every shader compile gets, so the GLSL never duplicates Layout.ixx values.
static oc::string buildLayoutPreamble()
{
    using namespace RendererVKLayout;
    oc::string s;
    const auto def = [&s](const char* name, auto value, const char* suffix = "") {
        s += "#define "; s += name; s += " " + oc::to_string(value) + suffix + "\n";
    };
    def("NUM_SHADOW_CASCADES", NUM_SHADOW_CASCADES);
    def("GRASS_NEAR_SHADOW_RESOLUTION", GRASS_NEAR_SHADOW_RESOLUTION);
    def("GI_SH_STRIDE", GI_SH_STRIDE);
    // The LIVE grid shape (the "GI" grid settings): baked so the addressing stays constant-folded;
    // a change reloads every shader (the Renderer's listener).
    const GiGridConfig& giGrid = Globals::settings.gi.grid;
    def("GI_NUM_CASCADES", giGrid.numCascades);
    def("GI_PROBE_DIM_X", giGrid.dimX());
    def("GI_PROBE_DIM_Y", giGrid.dimY());
    def("GI_PROBE_DIM_Z", giGrid.dimZ());
    def("GI_FOCUS_Y_OFFSET", giGrid.focusOffsetY); // float literal (to_string keeps the decimal point)
    def("GI_CASCADE_BASE_SPACING", GI_CASCADE_BASE_SPACING);
    // The irradiance volume (giGrid.volume / volumeRes, same reload path as the grid shape). GI_VOLUME is
    // defined only while it is on: the lit shaders then read the volume instead of the probes.
    def("GI_VOLUME_RES", giGrid.volumeRes);
    def("GI_MAX_CASCADES", GI_MAX_CASCADES);
    def("GI_VOLUME_SKY_TEXELS", GI_VOLUME_SKY_TEXELS);
    def("GI_VOLUME_IMAGES_PER_CASCADE", GI_VOLUME_IMAGES_PER_CASCADE);
    def("GI_VOLUME_SKY_IMAGE", GI_VOLUME_SKY_IMAGE);
    def("GI_VOLUME_MAX_IMAGES", GI_VOLUME_MAX_IMAGES);
    if (giGrid.volume)
        def("GI_VOLUME", 1);
    // The cloud toggles (g_cloudShaders, the "Sky/Clouds" bools): each implies the one before it.
    if (g_cloudShaders.clouds)
    {
        def("CLOUDS", 1);
        def("CLOUD_DEBUG_MODE", g_cloudShaders.debugMode); // the march / temporal debug views, compiled out at 0
        if (g_cloudShaders.powder)
            def("CLOUD_POWDER", 1);
        if (g_cloudShaders.checkerboard)
            def("CLOUD_CHECKERBOARD", 1);
        if (g_cloudShaders.shadows)
        {
            def("CLOUD_SHADOWS", 1);
            if (g_cloudShaders.selfShadowFromMap)
                def("CLOUD_SELF_SHADOW_MAP", 1);
        }
    }
    def("VOL_FROXEL_X", VOL_FROXEL_X);
    def("VOL_FROXEL_Y", VOL_FROXEL_Y);
    def("VOL_FROXEL_Z", VOL_FROXEL_Z);
    def("AERIAL_LUT_X", AERIAL_LUT_X);
    def("AERIAL_LUT_Y", AERIAL_LUT_Y);
    def("AERIAL_LUT_Z", AERIAL_LUT_Z);
    def("ALPHA_MODE_OPAQUE", (uint32)EAlphaMode::Opaque, "u");
    def("ALPHA_MODE_MASK", (uint32)EAlphaMode::Mask, "u");
    def("ALPHA_MODE_BLEND", (uint32)EAlphaMode::Blend, "u");
    def("ALPHA_MODE_EMISSIVE", (uint32)EAlphaMode::Emissive, "u");
    def("MATERIAL_FLAG_NO_RAYTRACING", MATERIAL_FLAG_NO_RAYTRACING, "u");
    def("MATERIAL_FLAG_BC5_NORMAL", MATERIAL_FLAG_BC5_NORMAL, "u");
    def("MATERIAL_FLAG_OCEAN", MATERIAL_FLAG_OCEAN, "u");
    def("MATERIAL_FLAG_BILLBOARD", MATERIAL_FLAG_BILLBOARD, "u");
    def("TREE_CARD_BARK", TREE_CARD_BARK); // a shadow billboard's mask: where its bark share starts (tree_card.inc.glsl)
    def("RT_MASK_SCENE", RT_MASK_SCENE, "u"); // the TLAS instance masks and the rays' cull masks
    def("RT_MASK_TREE_CARD", RT_MASK_TREE_CARD, "u");
    def("RT_MASK_TREE_BARK", RT_MASK_TREE_BARK, "u");
    def("RT_CULL_SCENE", RT_CULL_SCENE, "u");
    def("RT_CULL_AO", RT_CULL_AO, "u");
    def("RT_MASK_MOVER", RT_MASK_MOVER, "u");
    def("RT_CULL_SNOW", RT_CULL_SNOW, "u");
    def("MATERIAL_FLAG_LEAF", MATERIAL_FLAG_LEAF, "u");
    def("MATERIAL_FLAG_DISTANCE_FADE", MATERIAL_FLAG_DISTANCE_FADE, "u");
    def("MATERIAL_FLAG_FADE_IN", MATERIAL_FLAG_FADE_IN, "u");
    def("MATERIAL_FLAG_FACTION_TINT", MATERIAL_FLAG_FACTION_TINT, "u");
    def("PIPELINE_IDX_OCEAN", (uint32)EPipelineIndex::Ocean, "u"); // the cull pads ocean bounds by the displacement
    def("PIPELINE_IDX_TERRAIN_LIT", (uint32)EPipelineIndex::TerrainLit, "u"); // the cull emits the terrain overlay for these
    def("PIPELINE_IDX_TERRAIN_OVERLAY", (uint32)EPipelineIndex::TerrainOverlay, "u");
    def("PIPELINE_IDX_LIT_ROCK", (uint32)EPipelineIndex::LitRock, "u"); // the culls: a ROCK (a tree-set one: LOD chain, no wind; any: the snow shell's pad)
    def("PIPELINE_IDX_LIT_TREE_VOXEL", (uint32)EPipelineIndex::LitTreeVoxel, "u"); // the main cull: the trees' voxel tier, its own list
    def("PIPELINE_TRANSPARENT_MASK", PIPELINE_TRANSPARENT_MASK, "u"); // the cull's sequence routing (Layout.ixx)
    def("MOTION_BLUR_TILE", MOTION_BLUR_TILE);
    def("MOTION_BLUR_SUBTILE", MOTION_BLUR_SUBTILE);
    def("MATERIAL_FLAG_TERRAIN", MATERIAL_FLAG_TERRAIN, "u");
    def("TERRAIN_VERTEX_SPEED_MAX", TERRAIN_VERTEX_SPEED_MAX);
    def("TERRAIN_BRICK_SHIFT", TERRAIN_BRICK_SHIFT);
    def("TERRAIN_BLOCK_SHIFT", TERRAIN_BLOCK_SHIFT);
    def("TERRAIN_RAY_NO_NODE", TERRAIN_RAY_NO_NODE, "u");
    def("OCEAN_FFT_SIZE", OCEAN_FFT_SIZE);
    def("OCEAN_CASCADES", OCEAN_CASCADES);
    def("OCEAN_FOAM_LEVELS", OCEAN_FOAM_LEVELS);
    def("OCEAN_WAKE_LEVELS", OCEAN_WAKE_LEVELS);
    def("OCEAN_WAKE_TILE", OCEAN_WAKE_TILE);
    def("OCEAN_WAKE_TILES", OCEAN_WAKE_TILES);
    def("OCEAN_WAKE_TILE_WORDS", OCEAN_WAKE_TILE_WORDS);
    def("MAX_WAKE_STAMPS", MAX_WAKE_STAMPS);
    def("MAX_TERRAIN_SPLAT_MATERIALS", MAX_TERRAIN_SPLAT_MATERIALS);
    def("TERRAIN_WET_RES", TERRAIN_WET_RES);
    def("SNOW_TABLE_TEMP_BINS", SNOW_TABLE_TEMP_BINS, "u");
    def("SNOW_TABLE_CATCH_BINS", SNOW_TABLE_CATCH_BINS, "u");
    def("SNOW_TABLE_TEMP_MIN", SNOW_TABLE_TEMP_MIN); // float literals (to_string keeps the decimal point)
    def("SNOW_TABLE_TEMP_INV_STEP", (float)(SNOW_TABLE_TEMP_BINS - 1) / (SNOW_TABLE_TEMP_MAX - SNOW_TABLE_TEMP_MIN));
    def("SNOW_TABLE_CATCH_INV_STEP", (float)(SNOW_TABLE_CATCH_BINS - 1) / SNOW_TABLE_CATCH_MAX);
    def("SNOW_SITE_RES", SNOW_SITE_RES);
    def("SNOW_SITE_TEXEL", SNOW_SITE_TEXEL);
    def("SNOW_SITE_SLICES", SNOW_SITE_SLICES, "u");
    def("SNOW_SITE_NO_TOP", SNOW_SITE_NO_TOP); // the cleared top: nothing over the ground
    def("SNOW_SITE_FOLIAGE_RANGE", SNOW_SITE_FOLIAGE_RANGE);
    def("SNOW_SITE_CLASS_MASK", SNOW_SITE_CLASS_MASK, "u");
    def("SNOW_SITE_CLASS_OBJECT", SNOW_SITE_CLASS_OBJECT, "u");
    def("SNOW_SITE_CLASS_ROCK", SNOW_SITE_CLASS_ROCK, "u");
    def("SNOW_SITE_STALE", SNOW_SITE_STALE, "u");
    def("SNOW_SITE_RETRACE", SNOW_SITE_RETRACE, "u");
    def("RT_CUSTOM_TREE_BIT", 0x800000u, "u"); // gi_tlas_instances.cs.glsl's RT_CUSTOM_TREE: a tree-set piece's custom index bit
    def("SNOW_CAP_TILE", SNOW_CAP_TILE);
    def("SNOW_CAP_TILES", SNOW_CAP_TILES);
    def("SNOW_CAP_APRON", SNOW_CAP_APRON);
    def("SNOW_CAP_OBJECT", SNOW_CAP_OBJECT, "u");
    def("SNOW_CAP_RAISED", SNOW_CAP_RAISED, "u");
    def("SNOW_CAP_KEEP0", SNOW_CAP_KEEP0, "u");
    def("SNOW_DEFORM_RES", SNOW_DEFORM_RES);
    def("SNOW_DEFORM_FINE_TEXEL", SNOW_DEFORM_FINE_TEXEL);
    def("SNOW_DEFORM_COARSE_TEXEL", SNOW_DEFORM_COARSE_TEXEL);
    def("SNOW_DEFORM_MIN", SNOW_DEFORM_MIN);
    def("SNOW_DEFORM_RANGE", SNOW_DEFORM_RANGE);
    def("SNOW_DEFORM_UNDISTURBED", SNOW_DEFORM_UNDISTURBED, "u");
    def("SNOW_DEFORMER_CRATER", SNOW_DEFORMER_CRATER, "u");
    def("GRASS_MAX_PATCHES", GRASS_MAX_PATCHES, "u");
    def("GRASS_RING_HALF", GRASS_RING_HALF); // array sizes and float factors: no "u"
    def("GRASS_RING_CELLS", GRASS_RING_CELLS);
    def("GRASS_RING_LEVELS", GRASS_RING_LEVELS);
    def("GRASS_TABLE_DIM", GRASS_TABLE_DIM, "u");
    def("GRASS_BLADE_VERTEX_SHIFT", GRASS_BLADE_VERTEX_SHIFT, "u");
    def("GRASS_LOD0_SEGMENTS", GRASS_LOD_SEGMENTS[0], "u");
    def("GRASS_LOD1_SEGMENTS", GRASS_LOD_SEGMENTS[1], "u");
    def("GRASS_LOD2_SEGMENTS", GRASS_LOD_SEGMENTS[2], "u");
    def("GRASS_LOD3_SEGMENTS", GRASS_LOD_SEGMENTS[3], "u");
    def("GRASS_CULL_GROUP", GRASS_CULL_GROUP);
    def("GRASS_TYPES", GRASS_TYPES); // an array size: no "u"
    def("TERRAIN_NOISE_SIZE", TERRAIN_NOISE_SIZE);
    def("CLUTTER_CANDIDATES", CLUTTER_CANDIDATES); // a workgroup size: no "u" (a layout qualifier)
    def("CLUTTER_MAX_PATCHES", CLUTTER_MAX_PATCHES, "u");
    def("CLUTTER_MAX_TYPES", CLUTTER_MAX_TYPES, "u");
    def("CLUTTER_MAX_BUCKETS", CLUTTER_MAX_BUCKETS, "u");
    def("CLUTTER_PREFIX_GROUP", CLUTTER_PREFIX_GROUP);
    def("CLUTTER_MAX_INSTANCES", CLUTTER_MAX_INSTANCES, "u");
    def("CLUTTER_LOCAL_BITS", CLUTTER_LOCAL_BITS, "u");
    def("CLUTTER_SCATTER_GROUP", CLUTTER_SCATTER_GROUP);
    def("CLUTTER_LODS", CLUTTER_LODS, "u");
    def("CLUTTER_FLOWER_LODS", CLUTTER_FLOWER_LODS, "u");
    def("CLUTTER_FLOWER_TOPOLOGIES", CLUTTER_FLOWER_TOPOLOGIES, "u");
    def("CLUTTER_GRAIN_STRIP_WIDEN", CLUTTER_GRAIN_STRIP_WIDEN);
    def("CLUTTER_GRAIN_STALK_HALF_WIDTH", CLUTTER_GRAIN_STALK_HALF_WIDTH);
    def("CLUTTER_FLOWER_BUCKETS", CLUTTER_FLOWER_BUCKETS, "u");
    def("CLUTTER_FLOOR_DIM", CLUTTER_FLOOR_DIM, "u");
    def("CANOPY_MAP_MAX_HEIGHT", CANOPY_MAP_MAX_HEIGHT);
    def("CLUTTER_FLOWER_STEM0", CLUTTER_FLOWER_STEM_SEGMENTS[0], "u");
    def("CLUTTER_FLOWER_STEM1", CLUTTER_FLOWER_STEM_SEGMENTS[1], "u");
    def("CLUTTER_FLOWER_STEM2", CLUTTER_FLOWER_STEM_SEGMENTS[2], "u");
    def("CLUTTER_FLOWER_PETALS0", CLUTTER_FLOWER_PETALS[0], "u");
    def("CLUTTER_FLOWER_PETALS1", CLUTTER_FLOWER_PETALS[1], "u");
    def("CLUTTER_FLOWER_PETALS2", CLUTTER_FLOWER_PETALS[2], "u");
    def("CLUTTER_FLOWER_BIG_PETALS0", CLUTTER_FLOWER_BIG_PETALS[0], "u");
    def("CLUTTER_FLOWER_BIG_PETALS1", CLUTTER_FLOWER_BIG_PETALS[1], "u");
    def("CLUTTER_FLOWER_BIG_PETALS2", CLUTTER_FLOWER_BIG_PETALS[2], "u");
    def("RIVER_FLOW_SLOW", RIVER_FLOW_SLOW); // float literals (to_string keeps the decimal point)
    def("RIVER_FLOW_FAST", RIVER_FLOW_FAST);
    def("CLUTTER_KIND_PEBBLE", (uint32)EClutterKind::Pebble, "u");
    def("CLUTTER_KIND_BRANCH", (uint32)EClutterKind::Branch, "u");
    def("CLUTTER_KIND_MUSHROOM", (uint32)EClutterKind::Mushroom, "u");
    def("CLUTTER_KIND_FLOWER", (uint32)EClutterKind::Flower, "u");
    def("CLUTTER_KIND_CACTUS", (uint32)EClutterKind::Cactus, "u");
    def("FLOWER_HEAD_RADIAL", (uint32)EFlowerHead::Radial, "u");
    def("FLOWER_HEAD_SPIKE", (uint32)EFlowerHead::Spike, "u");
    def("FLOWER_HEAD_UMBEL", (uint32)EFlowerHead::Umbel, "u");
    def("FLOWER_HEAD_BELL", (uint32)EFlowerHead::Bell, "u");
    def("FLOWER_HEAD_REED", (uint32)EFlowerHead::Reed, "u");
    def("FLOWER_HEAD_TUFT", (uint32)EFlowerHead::Tuft, "u");
    def("FLOWER_HEAD_GRAIN", (uint32)EFlowerHead::Grain, "u");
    def("FLOWER_HEAD_FERN", (uint32)EFlowerHead::Fern, "u");
    def("FLOWER_HEAD_ROSETTE", (uint32)EFlowerHead::Rosette, "u");
    def("FLOWER_HEAD_LEAFY", (uint32)EFlowerHead::Leafy, "u");
    def("PASS_MAIN", PASS_MAIN, "u");
    def("PASS_SHADOW", PASS_SHADOW, "u");
    def("PASS_GI", PASS_GI, "u");
    def("PASS_FLAG_MOVER", PASS_FLAG_MOVER, "u");
    def("MAX_MESH_LODS", MAX_MESH_LODS);
    def("MAX_PARTICLES", MAX_PARTICLES, "u");
    def("MAX_PARTICLE_EMITTERS", MAX_PARTICLE_EMITTERS, "u");
    def("PARTICLE_SIM_GROUP_SIZE", PARTICLE_SIM_GROUP_SIZE, "u");
    def("MAX_PARTICLE_GPU_SPAWNS", MAX_PARTICLE_GPU_SPAWNS, "u");
    def("OCEAN_SPRAY_GRID", OCEAN_SPRAY_GRID, "u");
    def("PARTICLE_FLAG_LIT", PARTICLE_FLAG_LIT, "u");
    def("PARTICLE_FLAG_COLLIDE", PARTICLE_FLAG_COLLIDE, "u");
    def("PARTICLE_FLAG_KILL", PARTICLE_FLAG_KILL, "u");
    def("PARTICLE_FLAG_VOLUME", PARTICLE_FLAG_VOLUME, "u");
    def("PARTICLE_FLAG_OCCLUDE", PARTICLE_FLAG_OCCLUDE, "u");
    def("PARTICLE_FLAG_WATER_FLOOR", PARTICLE_FLAG_WATER_FLOOR, "u");
    def("PARTICLE_FLAG_UNDERWATER", PARTICLE_FLAG_UNDERWATER, "u");
    def("PARTICLE_FLAG_ABOVE_WATER", PARTICLE_FLAG_ABOVE_WATER, "u");
    def("PARTICLE_FLAG_GROUND_FADE", PARTICLE_FLAG_GROUND_FADE, "u");
    def("PARTICLE_FLAG_PRECIPITATION", PARTICLE_FLAG_PRECIPITATION, "u");
    def("PARTICLE_TEX_NONE", PARTICLE_TEX_NONE, "u");
    def("DECAL_FLAG_LIT", DECAL_FLAG_LIT, "u");
    def("MAX_FORCE_EMITTERS", MAX_FORCE_EMITTERS, "u");
    def("MAX_FORCE_TEAMS", MAX_FORCE_TEAMS, "u");
    def("MAX_FORCE_QUERIES", MAX_FORCE_QUERIES, "u");
    def("FORCE_SIM_GROUP_SIZE", FORCE_SIM_GROUP_SIZE, "u");
    def("FORCE_BAKE_CHUNK_SAMPLES", FORCE_BAKE_CHUNK_SAMPLES, "u");
    def("FORCE_SHELL_VOLUME_GROUP", FORCE_SHELL_VOLUME_GROUP, "u");
    def("FORCE_FLAG_ACTIVE", FORCE_FLAG_ACTIVE, "u");
    def("FORCE_FLAG_READBACK", FORCE_FLAG_READBACK, "u");
    def("FORCE_CELL_MAX_EMITTERS", FORCE_CELL_MAX_EMITTERS, "u");
#ifndef NDEBUG
    def("SHADER_STATS", 1); // debug builds only: the GPU stats atomics (the cull's LOD pick counts)
#endif
    return s;
}

static oc::string buildPreamble(const oc::vector<ShaderDefine>& defines)
{
    oc::string preamble = "#extension GL_ARB_shading_language_include : require\n";
    // The generated push blocks are scalar (PushBlock): a shader that includes one needs no extension line of its own.
    preamble += "#extension GL_EXT_scalar_block_layout : require\n";
    // terrain_ray.inc.glsl's table sits behind includes in many shaders (the lit core): an address in the UBO is a uvec2.
    preamble += "#extension GL_EXT_buffer_reference : require\n";
    preamble += "#extension GL_EXT_buffer_reference_uvec2 : require\n";
    preamble += buildLayoutPreamble();
    for (const ShaderDefine& define : defines)
    {
        preamble += "#define " + define.name;
        if (!define.value.empty())
            preamble += " " + define.value;
        preamble += "\n";
    }
    return preamble;
}

// ---- The SPIR-V cache: Local/ShaderCache/<debugFilePath>.<key hash>.spvc ----
// The KEY is everything the compile reads that is not a file: the cache version, glslang's version, the stage,
// the file name, the preamble (layout constants, live settings, the variant's defines) and the push block. It is
// stored whole and compared, the hash only names the file. The FILES - the root source and every resolved include -
// are checked by content hash, the includes re-resolved the way the compile resolved them. A changed file
// overwrites its entry; only a new define set adds one.
// The generated UBO declaration is checked through the entries the shader's files NAME (uboRefs): a lock change
// misses only the shaders that read the value. A hit then carries the old declaration's text for the other entries
// in its debug info - those lines are unread, so the code is the same.

constexpr uint32 SPV_CACHE_MAGIC = 0x4350534F; // "OSPC"
constexpr uint32 SPV_CACHE_VERSION = 2; // bump when the compile options (SpvOptions, env), this format or buildUboDeclaration's form change

class SpvCacheWriter
{
public:
    void u32(uint32 v) { raw(&v, sizeof(v)); }
    void u64(uint64 v) { raw(&v, sizeof(v)); }
    void str(const oc::string& s) { u32((uint32)s.size()); raw(s.data(), s.size()); }
    void raw(const void* data, size_t size)
    {
        const uint8* bytes = static_cast<const uint8*>(data);
        m_bytes.insert(m_bytes.end(), bytes, bytes + size);
    }
    const oc::vector<uint8>& bytes() const { return m_bytes; }

private:
    oc::vector<uint8> m_bytes;
};

class SpvCacheReader
{
public:
    explicit SpvCacheReader(const oc::vector<uint8>& bytes) : m_bytes(bytes) {}

    bool ok() const { return m_ok; }
    uint32 u32() { uint32 v = 0; raw(&v, sizeof(v)); return v; }
    uint64 u64() { uint64 v = 0; raw(&v, sizeof(v)); return v; }
    oc::string str()
    {
        const uint32 size = u32();
        if (!m_ok || size > m_bytes.size() - m_pos)
        {
            m_ok = false;
            return {};
        }
        oc::string s(reinterpret_cast<const char*>(m_bytes.data() + m_pos), size);
        m_pos += size;
        return s;
    }
    void raw(void* out, size_t size)
    {
        if (!m_ok || size > m_bytes.size() - m_pos)
        {
            m_ok = false;
            return;
        }
        std::memcpy(out, m_bytes.data() + m_pos, size);
        m_pos += size;
    }

private:
    const oc::vector<uint8>& m_bytes;
    size_t m_pos = 0;
    bool m_ok = true;
};

static bool readSpvCache(const oc::string& path, const oc::string& key, uint64 sourceHash, ShaderIncluder& includer, oc::vector<unsigned int>& spirv,
    oc::vector<oc::string>& uboRefs)
{
    oc::vector<uint8> bytes;
    if (!FileSystem::readFileBytes(path, bytes, /*allowMainThread*/ true))
        return false;
    SpvCacheReader reader(bytes);
    if (reader.u32() != SPV_CACHE_MAGIC || reader.u32() != SPV_CACHE_VERSION || reader.str() != key || reader.u64() != sourceHash)
        return false;
    const uint32 numRefs = reader.u32();
    uboRefs.clear();
    for (uint32 i = 0; i < numRefs && reader.ok(); ++i)
        uboRefs.push_back(reader.str());
    if (!reader.ok())
        return false;
    const uint32 numDeps = reader.u32();
    for (uint32 i = 0; i < numDeps && reader.ok(); ++i)
    {
        ShaderIncludeDep dep;
        dep.header = reader.str();
        dep.includer = reader.str();
        dep.resolved = reader.str();
        dep.contentHash = reader.u64();
        if (!reader.ok())
            return false;
        const bool unchanged = dep.header == UBO_DECLARATION_HEADER ? dep.contentHash == uboRefsHash(uboRefs) : includer.isUnchanged(dep);
        if (!unchanged)
            return false;
    }
    const uint32 numWords = reader.u32();
    if (!reader.ok() || numWords == 0 || (uint64)numWords * sizeof(unsigned int) > bytes.size())
        return false;
    spirv.resize(numWords);
    reader.raw(spirv.data(), numWords * sizeof(unsigned int));
    return reader.ok();
}

bool Shader::readCachedSpirv(const oc::string& cachePath, oc::vector<unsigned int>& spirv)
{
    oc::vector<uint8> bytes;
    if (!FileSystem::readFileBytes(cachePath, bytes, /*allowMainThread*/ true))
        return false;
    SpvCacheReader reader(bytes);
    if (reader.u32() != SPV_CACHE_MAGIC || reader.u32() != SPV_CACHE_VERSION)
        return false;
    (void)reader.str(); // the key
    (void)reader.u64(); // the source hash
    const uint32 numRefs = reader.u32();
    for (uint32 i = 0; i < numRefs && reader.ok(); ++i)
        (void)reader.str();
    const uint32 numDeps = reader.u32();
    for (uint32 i = 0; i < numDeps && reader.ok(); ++i)
    {
        (void)reader.str();
        (void)reader.str();
        (void)reader.str();
        (void)reader.u64();
    }
    const uint32 numWords = reader.u32();
    if (!reader.ok() || numWords == 0 || (uint64)numWords * sizeof(unsigned int) > bytes.size())
        return false;
    spirv.resize(numWords);
    reader.raw(spirv.data(), numWords * sizeof(unsigned int));
    return reader.ok();
}

static void writeSpvCache(const oc::string& path, const oc::string& key, uint64 sourceHash, const oc::vector<ShaderIncludeDep>& deps,
    const oc::vector<oc::string>& uboRefs, const oc::vector<unsigned int>& spirv)
{
    SpvCacheWriter writer;
    writer.u32(SPV_CACHE_MAGIC);
    writer.u32(SPV_CACHE_VERSION);
    writer.str(key);
    writer.u64(sourceHash);
    writer.u32((uint32)uboRefs.size());
    for (const oc::string& name : uboRefs)
        writer.str(name);
    const uint64 uboHash = uboRefsHash(uboRefs);
    writer.u32((uint32)deps.size());
    for (const ShaderIncludeDep& dep : deps)
    {
        writer.str(dep.header);
        writer.str(dep.includer);
        writer.str(dep.resolved);
        writer.u64(dep.header == UBO_DECLARATION_HEADER ? uboHash : dep.contentHash);
    }
    writer.u32((uint32)spirv.size());
    writer.raw(spirv.data(), spirv.size() * sizeof(unsigned int));

    const oc::string folder = FileSystem::parentPath(path);
    if (!FileSystem::exists(folder, /*allowMainThread*/ true))
        FileSystem::createDirectories(folder, /*allowMainThread*/ true);
    // Through a temp file: a reader never sees half an entry.
    const oc::string tempPath = path + ".tmp";
    if (FileSystem::writeFileBytes(tempPath, writer.bytes(), /*allowMainThread*/ true))
        FileSystem::rename(tempPath, path, /*allowMainThread*/ true);
}

static oc::string buildCacheKey(vk::ShaderStageFlagBits type, const oc::string& debugFilePath, const oc::string& preamble, const oc::string& pushDeclaration)
{
    const glslang::Version glslangVersion = glslang::GetVersion();
    oc::string cacheKey = oc::format("{} {}.{}.{} {} {}\n", SPV_CACHE_VERSION, glslangVersion.major, glslangVersion.minor, glslangVersion.patch,
        (uint32)type, debugFilePath);
    cacheKey += preamble;
    cacheKey += '\n';
    cacheKey += pushDeclaration;
    return cacheKey;
}

static uint64 stampKeyHash(uint64 cacheKeyHash, uint64 sourceHash)
{
    return Shader::hashValue(Shader::hashValue(FNV_BASIS, cacheKeyHash), sourceHash);
}

static void fillStamp(ShaderStamp* stamp, uint64 cacheKeyHash, uint64 sourceHash, oc::vector<oc::string>&& uboRefs)
{
    if (stamp == nullptr)
        return;
    stamp->keyHash = stampKeyHash(cacheKeyHash, sourceHash);
    stamp->uboHash = uboRefsHash(uboRefs);
    stamp->uboRefs = oc::move(uboRefs);
}

bool Shader::isCurrent(const ShaderStamp& stamp, vk::ShaderStageFlagBits type, const oc::string& source, const oc::string& debugFilePath,
    const oc::vector<ShaderDefine>& defines, const oc::string& pushDeclaration)
{
    if (stamp.uboHash != uboRefsHash(stamp.uboRefs))
        return false;
    const oc::string cacheKey = buildCacheKey(type, debugFilePath, buildPreamble(defines), pushDeclaration);
    return stamp.keyHash == stampKeyHash(hashText(cacheKey), hashText(source));
}

bool Shader::GLSLtoSPV(const vk::ShaderStageFlagBits type, const oc::string& source, oc::vector<unsigned int>& spirv, const oc::string& debugFilePath,
    const oc::vector<ShaderDefine>& defines, const oc::string& pushDeclaration, ShaderStamp* stamp)
{
    // The preamble's #extension may precede the file's #version: glslang scans the version from the
    // shader strings alone. The string must outlive parse().
    const oc::string preamble = buildPreamble(defines);

    const oc::string cacheKey = buildCacheKey(type, debugFilePath, preamble, pushDeclaration);
    const uint64 cacheKeyHash = hashText(cacheKey);
    const oc::string cachePath = oc::format("Local/ShaderCache/{}.{:016x}.spvc", debugFilePath, cacheKeyHash);
    const uint64 sourceHash = hashText(source);
    {
        ShaderIncluder checkIncluder(debugFilePath, pushDeclaration);
        oc::vector<oc::string> uboRefs;
        if (readSpvCache(cachePath, cacheKey, sourceHash, checkIncluder, spirv, uboRefs))
        {
            fillStamp(stamp, cacheKeyHash, sourceHash, oc::move(uboRefs));
            ShaderDatabase::registerVariant(spirv, cachePath, debugFilePath); // a GPU crash dump can name it
            return true;
        }
    }

    // A real compile: refresh the readable copy of the UBO declaration it may include (the includer serves the
    // string itself), once per declaration change.
    if (RendererVKLayout::g_uboDeclarationCopyStale)
    {
        RendererVKLayout::g_uboDeclarationCopyStale = false;
        FileSystem::createDirectories("Local/Shaders", true);
        FileSystem::writeFileStr("Local/Shaders/ubo.generated.glsl", RendererVKLayout::g_uboDeclaration, true);
    }

    const oc::string spvBinPath = "Local/" + debugFilePath + ".spv";
    const oc::string spvBinFolder = FileSystem::parentPath(spvBinPath);
    if (!FileSystem::exists(spvBinFolder, /*allowMainThread*/ true))
        FileSystem::createDirectories(spvBinFolder, true);

    // ONE parse with the includer, never preprocess() + a re-parse of its output: the debug info then
    // embeds the original text of the file and of every include, at their true lines. A re-parse
    // embedded the flattened text, and its "#line N 0" include epilogues kept the LAST include's file
    // name, so all code after an #include (main included) was attributed to that include - Nsight reads
    // that as the old glslang "incorrect function definition locations" bug.
    EShMessages messages = (EShMessages)(EShMsgSpvRules | EShMsgVulkanRules);
    EShLanguage stage = translateShaderStage(type);
    glslang::TShader shader(stage);
    const char* shaderStrings[1] = { source.c_str() };
    const int shaderLengths[1] = { (int)source.length() };
    const char* shaderNames[1] = { debugFilePath.c_str() }; // same name as the source file: one DebugSource
    shader.setStringsWithLengthsAndNames(shaderStrings, shaderLengths, shaderNames, 1);
    shader.addSourceText(source.c_str(), source.length());
    shader.setSourceFile(debugFilePath.c_str());
    shader.setDebugInfo(true);

    // Target Vulkan 1.3 / SPIR-V 1.6 so modern extensions compile (notably GL_EXT_ray_query, which
    // needs the RayQueryKHR capability and SPIR-V 1.4+). Without this glslang defaults to SPIR-V 1.0.
    shader.setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_3);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_6);

    shader.setPreamble(preamble.c_str());

    ShaderIncluder includer(debugFilePath, pushDeclaration);
    if (!shader.parse(GetDefaultResources(), 100, ENoProfile, false, false, messages, includer))
    {
        puts(shader.getInfoLog());
        puts(shader.getInfoDebugLog());
        std::cout.flush();
        assert(false);
        return false;  // something didn't work
    }

    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(messages))
    {
        puts(program.getInfoLog());
        puts(program.getInfoDebugLog());
        std::cout.flush();
        assert(false);
        return false;
    }

    glslang::SpvOptions spvOptions;
    spvOptions.generateDebugInfo = true;
    spvOptions.stripDebugInfo = false;
    spvOptions.disableOptimizer = false;
    spvOptions.optimizeSize = false;
    spvOptions.disassemble = false;
    spvOptions.validate = false;
    spvOptions.emitNonSemanticShaderDebugInfo = true;
    spvOptions.emitNonSemanticShaderDebugSource = true;
    spvOptions.compileOnly = false;
    std::vector<unsigned int> spirvStd; // GlslangToSpv/OutputSpvBin take std::vector by reference
    glslang::GlslangToSpv(*program.getIntermediate(stage), spirvStd, &spvOptions);

    spirv = oc::fromStd(spirvStd);
    // Through FileSystem, not glslang::OutputSpvBin: that opens the Assets-relative path against the working directory.
    FileSystem::writeFileBytes(spvBinPath, oc::span<const uint8>(reinterpret_cast<const uint8*>(spirv.data()), spirv.size() * sizeof(uint32)), true);

    oc::vector<oc::string> uboRefs;
    collectUboRefs(source, uboRefs);
    includer.collectFileUboRefs(uboRefs);
    oc::sort(uboRefs.begin(), uboRefs.end());
    uboRefs.erase(oc::unique(uboRefs.begin(), uboRefs.end()), uboRefs.end());
    writeSpvCache(cachePath, cacheKey, sourceHash, includer.getDeps(), uboRefs, spirv);
    ShaderDatabase::registerVariant(spirv, cachePath, debugFilePath); // a GPU crash dump can name it
    fillStamp(stamp, cacheKeyHash, sourceHash, oc::move(uboRefs));

    return true;
}
