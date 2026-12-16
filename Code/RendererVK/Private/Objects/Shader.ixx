export module RendererVK:Shader;

import Core;
import :VK;

export struct ShaderDefine
{
    oc::string name;
    oc::string value;
};

// What one compiled stage was built from: the cache key and root source (keyHash), and the UBO entries its text names (uboRefs).
// A reload keeps every pipeline whose stamps are all current (Shader::isCurrent).
export struct ShaderStamp
{
    uint64 keyHash = 0;
    uint64 uboHash = 0;
    oc::vector<oc::string> uboRefs;
};

export class Shader final
{
public:
    Shader();
    ~Shader();
    Shader(const Shader&) = delete;

    bool initializeFromFile(vk::ShaderStageFlagBits stage, const oc::string& filePath, const oc::vector<ShaderDefine>& defines = {}, bool assertOnFailure = true);
    // pushDeclaration: served as "push.generated.glsl" (empty = none). stamp (optional) receives what the compile was built from.
    bool initialize(vk::ShaderStageFlagBits stage, const oc::string& shaderStr, const oc::string& debugFilePath, const oc::vector<ShaderDefine>& defines = {},
        bool assertOnFailure = true, const oc::string& pushDeclaration = {}, ShaderStamp* stamp = nullptr);

    static bool GLSLtoSPV(const vk::ShaderStageFlagBits type, const oc::string& source, oc::vector<unsigned int>& spirv, const oc::string& debugFilePath,
        const oc::vector<ShaderDefine>& defines = {}, const oc::string& pushDeclaration = {}, ShaderStamp* stamp = nullptr);
    // True when the stamped result is still valid, include files NOT checked: only for a reload that changes nothing on disk.
    static bool isCurrent(const ShaderStamp& stamp, vk::ShaderStageFlagBits type, const oc::string& source, const oc::string& debugFilePath,
        const oc::vector<ShaderDefine>& defines, const oc::string& pushDeclaration);
    // The SPIR-V words of a cache entry, unchecked: for the GPU crash dump decoder (main thread).
    static bool readCachedSpirv(const oc::string& cachePath, oc::vector<unsigned int>& spirv);
    // FNV-1a 64 over bytes, chained from `hash` (the pipelines' fixed-state hashes).
    static uint64 hashBytes(uint64 hash, const void* data, size_t size);
    template<typename T> static uint64 hashValue(uint64 hash, const T& value) { return hashBytes(hash, &value, sizeof(T)); }

    // Set by Renderer::applyUboLocks around reloadShaders: only the UBO declaration changed.
    static inline bool s_uboOnlyReload = false;
    static inline uint32 s_pipelinesKept = 0;
    static inline uint32 s_pipelinesRebuilt = 0;
    // Debug-utils name of a pipeline built from this file: the file name only.
    static oc::string debugName(const oc::string& debugFilePath);
    // Appends the defines that make a variant ("A B=1 C") to out, skipping names already there.
    static void appendDefineList(oc::string& out, const oc::vector<ShaderDefine>& defines);

    vk::ShaderModule getModule() const { return m_shaderModule; }

private:

    vk::ShaderModule m_shaderModule;
};