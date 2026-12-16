export module RendererVK:ShaderDatabase;

import Core;
import :Aftermath;

// Shader lookup for the Aftermath crash decoder.
export class ShaderDatabase
{
public:
    ShaderDatabase();
    ~ShaderDatabase();

    void Initialize(bool applicationUsesStrippedShaders);

    // A REGISTERED variant is read back from its cache file and written to Local/CrashShaders/<source>.<hash>.spv.
    bool FindShaderBinary(const GFSDK_Aftermath_ShaderBinaryHash& shaderHash, oc::vector<uint8_t>& shader) const;

    // Any variant compiled or loaded by Shader::GLSLtoSPV: hash -> its cache file. Any thread; no-op without Aftermath.
    static void registerVariant(oc::span<const unsigned int> spirv, const oc::string& cachePath, const oc::string& debugFilePath);
    // Writes every registered variant into folder as <source>.<hash>.spv. Main thread.
    static uint32 writeAllVariants(const oc::string& folder);

    bool FindShaderBinaryWithDebugData(const GFSDK_Aftermath_ShaderDebugName& shaderDebugName, oc::vector<uint8_t>& shader) const;

    void AddShaderBinaryWithDebugInfo(const char* strippedShaderFilePath, const char* shaderFilePath);

private:

    void AddShaderBinary(const char* shaderFilePath);

    static bool ReadFile(const char* filename, oc::vector<uint8_t>& data);

    oc::map<GFSDK_Aftermath_ShaderBinaryHash, oc::vector<uint8_t>> m_shaderBinaries;

    oc::map<GFSDK_Aftermath_ShaderDebugName, oc::vector<uint8_t>> m_shaderBinariesWithDebugInfo;
};