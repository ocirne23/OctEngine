module;

#ifndef _MSC_VER
#include <cstdio> // stdout: no macro crosses `import std`
#endif
#include <cstdlib>

module RendererVK;

import Core;
import Core.Log;
import File; // disk access only through FileSystem
import Core.Windows;
import :Aftermath;

//*********************************************************
//
// Copyright (c) 2019-2025, NVIDIA CORPORATION. All rights reserved.
//
//  Permission is hereby granted, free of charge, to any person obtaining a
//  copy of this software and associated documentation files (the "Software"),
//  to deal in the Software without restriction, including without limitation
//  the rights to use, copy, modify, merge, publish, distribute, sublicense,
//  and/or sell copies of the Software, and to permit persons to whom the
//  Software is furnished to do so, subject to the following conditions:
//
//  The above copyright notice and this permission notice shall be included in
//  all copies or substantial portions of the Software.
//
//  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
//  THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
//  FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
//  DEALINGS IN THE SOFTWARE.
//
//*********************************************************


// std:: to_string overloads for the Aftermath types. They stay std:: (not oc::): callers reach them by qualified lookup into std.
namespace std
{
    template<typename T>
    inline std::string to_hex_string(T n)
    {
        std::stringstream stream;
        stream << std::setfill('0') << std::setw(2 * sizeof(T)) << std::hex << n;
        return stream.str();
    }

    inline std::string to_string(GFSDK_Aftermath_Result result)
    {
        return std::string("0x") + to_hex_string(static_cast<uint32_t>(result));
    }

    inline std::string to_string(const GFSDK_Aftermath_ShaderDebugInfoIdentifier& identifier)
    {
        return to_hex_string(identifier.id[0]) + "-" + to_hex_string(identifier.id[1]);
    }

    inline std::string to_string(const GFSDK_Aftermath_ShaderBinaryHash& hash)
    {
        return to_hex_string(hash.hash);
    }
} // namespace std

inline bool operator<(const GFSDK_Aftermath_ShaderDebugInfoIdentifier& lhs, const GFSDK_Aftermath_ShaderDebugInfoIdentifier& rhs)
{
    if (lhs.id[0] == rhs.id[0])
    {
        return lhs.id[1] < rhs.id[1];
    }
    return lhs.id[0] < rhs.id[0];
}

inline bool operator<(const GFSDK_Aftermath_ShaderBinaryHash& lhs, const GFSDK_Aftermath_ShaderBinaryHash& rhs)
{
    return lhs.hash < rhs.hash;
}

inline bool operator<(const GFSDK_Aftermath_ShaderDebugName& lhs, const GFSDK_Aftermath_ShaderDebugName& rhs)
{
    return strncmp(lhs.name, rhs.name, sizeof(lhs.name)) < 0;
}

inline oc::string  AftermathErrorMessage(GFSDK_Aftermath_Result result)
{
    switch (result)
    {
    case GFSDK_Aftermath_Result_FAIL_DriverVersionNotSupported:
        return "Unsupported driver version - requires an NVIDIA R495 display driver or newer.";
    default:
        return oc::fromStd("Aftermath Error 0x" + std::to_hex_string(result));
    }
}

// Exits the process on an Aftermath failure.
#ifdef _WIN32
#define AFTERMATH_CHECK_ERROR(FC)                                                                       \
[&]() {                                                                                                 \
    GFSDK_Aftermath_Result _result = FC;                                                                \
    if (!GFSDK_Aftermath_SUCCEED(_result))                                                              \
    {                                                                                                   \
        MessageBoxA(0, AftermathErrorMessage(_result).c_str(), "Aftermath Error", MB_OK);               \
        exit(1);                                                                                        \
    }                                                                                                   \
}()
#else
#define AFTERMATH_CHECK_ERROR(FC)                                                                       \
[&]() {                                                                                                 \
    GFSDK_Aftermath_Result _result = FC;                                                                \
    if (!GFSDK_Aftermath_SUCCEED(_result))                                                              \
    {                                                                                                   \
        printf("%s\n", AftermathErrorMessage(_result).c_str());                                         \
        fflush(stdout);                                                                                 \
        exit(1);                                                                                        \
    }                                                                                                   \
}()
#endif
const oc::string dumpFolder = "Local/";

static GpuCrashTracker::MarkerMap s_emptyMarkerMap;
GpuCrashTracker::GpuCrashTracker()
	: m_initialized(false)
	, m_mutex()
	, m_shaderDebugInfo()
	, m_shaderDatabase()
	, m_markerMap(s_emptyMarkerMap)
{
}

GpuCrashTracker::GpuCrashTracker(const MarkerMap& markerMap)
    : m_initialized(false)
    , m_mutex()
    , m_shaderDebugInfo()
    , m_shaderDatabase()
    , m_markerMap(markerMap)
{
}

GpuCrashTracker::~GpuCrashTracker()
{
    if (m_initialized)
    {
        Aftermath::DisableGpuCrashDumps();
    }
}

void GpuCrashTracker::Initialize(bool applicationUsesStrippedShaders)
{
    if (!Aftermath::load())
    {
        printf("Aftermath: GFSDK_Aftermath_Lib.x64.dll not found, GPU crash dumps disabled\n");
        return;
    }

    m_shaderDatabase.Initialize(applicationUsesStrippedShaders);

    // DeferDebugInfoCallbacks: shader debug info arrives only at a crash, just before the dump callback.
    AFTERMATH_CHECK_ERROR(Aftermath::EnableGpuCrashDumps(
        GFSDK_Aftermath_Version_API,
        GFSDK_Aftermath_GpuCrashDumpWatchedApiFlags_Vulkan,
        GFSDK_Aftermath_GpuCrashDumpFeatureFlags_DeferDebugInfoCallbacks,
        GpuCrashDumpCallback,
        ShaderDebugInfoCallback,
        CrashDumpDescriptionCallback,
        ResolveMarkerCallback,
        this));

    m_initialized = true;
}

void GpuCrashTracker::OnCrashDump(const void* pGpuCrashDump, const uint32_t gpuCrashDumpSize)
{
    printf("GpuCrashTracker::OnCrashDump\n");
    std::lock_guard<std::mutex> lock(m_mutex);

    WriteGpuCrashDumpToFile(pGpuCrashDump, gpuCrashDumpSize);
}

void GpuCrashTracker::OnShaderDebugInfo(const void* pShaderDebugInfo, const uint32_t shaderDebugInfoSize)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    GFSDK_Aftermath_ShaderDebugInfoIdentifier identifier = {};
    AFTERMATH_CHECK_ERROR(Aftermath::GetShaderDebugInfoIdentifier(
        GFSDK_Aftermath_Version_API,
        pShaderDebugInfo,
        shaderDebugInfoSize,
        &identifier));

    oc::vector<uint8_t> data((uint8_t*)pShaderDebugInfo, (uint8_t*)pShaderDebugInfo + shaderDebugInfoSize);
    m_shaderDebugInfo[identifier].swap(data);

    WriteShaderDebugInformationToFile(identifier, pShaderDebugInfo, shaderDebugInfoSize);
}

void GpuCrashTracker::OnDescription(PFN_GFSDK_Aftermath_AddGpuCrashDumpDescription addDescription)
{
    addDescription(GFSDK_Aftermath_GpuCrashDumpDescriptionKey_ApplicationName, "OctEngine");
#ifdef _DEBUG
    addDescription(GFSDK_Aftermath_GpuCrashDumpDescriptionKey_ApplicationVersion, "Debug");
#else
    addDescription(GFSDK_Aftermath_GpuCrashDumpDescriptionKey_ApplicationVersion, "Release");
#endif

    if (!m_commandLine.empty())
    {
        oc::string clPrefixed = oc::string("CommandLine: ") + m_commandLine;
        addDescription(GFSDK_Aftermath_GpuCrashDumpDescriptionKey_UserDefined + 3, clPrefixed.c_str());
    }
}

void GpuCrashTracker::OnResolveMarker(const void* pMarkerData, const uint32_t markerDataSize, PFN_GFSDK_Aftermath_ResolveMarker resolveMarker)
{
    for (auto& map : m_markerMap)
    {
        const auto& foundMarker = map.find((uint64_t)pMarkerData);
        if (foundMarker != map.end())
        {
            const oc::string& foundMarkerData = foundMarker->second;
            resolveMarker(foundMarkerData.data(), (uint32_t)foundMarkerData.length());
            return;
        }
    }
}

void GpuCrashTracker::WriteGpuCrashDumpToFile(const void* pGpuCrashDump, const uint32_t gpuCrashDumpSize)
{
    GFSDK_Aftermath_GpuCrashDump_Decoder decoder = {};
    AFTERMATH_CHECK_ERROR(Aftermath::GpuCrashDump_CreateDecoder(
        GFSDK_Aftermath_Version_API,
        pGpuCrashDump,
        gpuCrashDumpSize,
        &decoder));

    GFSDK_Aftermath_GpuCrashDump_BaseInfo baseInfo = {};
    AFTERMATH_CHECK_ERROR(Aftermath::GpuCrashDump_GetBaseInfo(decoder, &baseInfo));

    uint32_t applicationNameLength = 0;
    AFTERMATH_CHECK_ERROR(Aftermath::GpuCrashDump_GetDescriptionSize(
        decoder,
        GFSDK_Aftermath_GpuCrashDumpDescriptionKey_ApplicationName,
        &applicationNameLength));

    oc::vector<char> applicationName(applicationNameLength, '\0');

    AFTERMATH_CHECK_ERROR(Aftermath::GpuCrashDump_GetDescription(
        decoder,
        GFSDK_Aftermath_GpuCrashDumpDescriptionKey_ApplicationName,
        uint32_t(applicationName.size()),
        applicationName.data()));

    // Aftermath can report a crash twice: the count keeps the file names unique.
    static int count = 0;
    const oc::string baseFileName =
        oc::string(applicationName.data())
        + "-"
        + oc::to_string(baseInfo.pid)
        + "-"
        + oc::to_string(++count);

    const oc::string crashDumpFileName = dumpFolder + baseFileName + ".nv-gpudmp";
	printf("Crash dump file: %s", crashDumpFileName.c_str());
    FileSystem::writeFileBytes(crashDumpFileName,
        oc::span<const uint8>((const uint8*)pGpuCrashDump, gpuCrashDumpSize), /*allowMainThread*/ true);

    // Local/CrashShaders: the search path Nsight Graphics uses for the dump's shader hashes.
    ShaderDatabase::writeAllVariants(dumpFolder + "CrashShaders");
    uint32_t jsonSize = 0;
    AFTERMATH_CHECK_ERROR(Aftermath::GpuCrashDump_GenerateJSON(
        decoder,
        GFSDK_Aftermath_GpuCrashDumpDecoderFlags_ALL_INFO,
        GFSDK_Aftermath_GpuCrashDumpFormatterFlags_NONE,
        ShaderDebugInfoLookupCallback,
        ShaderLookupCallback,
        ShaderSourceDebugInfoLookupCallback,
        this,
        &jsonSize));
    oc::vector<char> json(jsonSize);
    AFTERMATH_CHECK_ERROR(Aftermath::GpuCrashDump_GetJSON(
        decoder,
        uint32_t(json.size()),
        json.data()));

    const oc::string jsonFileName = crashDumpFileName + ".json";
    // Without the terminating NUL.
    FileSystem::writeFileBytes(jsonFileName,
        oc::span<const uint8>((const uint8*)json.data(), json.size() - 1), /*allowMainThread*/ true);

    AFTERMATH_CHECK_ERROR(Aftermath::GpuCrashDump_DestroyDecoder(decoder));

    writeCrashArchive(baseFileName);
}

void GpuCrashTracker::writeCrashArchive(const oc::string& baseFileName)
{
    const oc::string logName = baseFileName + ".log";
    oc::string log;
    for (const Log::Message& message : Log::getMessages())
    {
        const char level = message.level == Log::Level::Verbose ? 'V' : message.level == Log::Level::Info ? 'I'
            : message.level == Log::Level::Warning ? 'W' : 'E';
        log += oc::format("[{}] {}\n", level, message.text);
    }
    FileSystem::writeFileStr(dumpFolder + logName, log, /*allowMainThread*/ true);

    // Relative to Local/; no wildcards (Windows tar expands none).
    oc::string entries = oc::format("\"{0}.nv-gpudmp\" \"{0}.nv-gpudmp.json\" \"{1}\" CrashShaders", baseFileName, logName);
    for (const auto& debugInfo : m_shaderDebugInfo)
        entries += oc::format(" \"shader-{}.nvdbg\"", oc::fromStd(std::to_string(debugInfo.first)));
    const oc::string local = FileSystem::resolve(dumpFolder);
#ifdef _MSC_VER
    const oc::string archive = FileSystem::resolve(dumpFolder + "GpuCrash-" + baseFileName + ".zip");
    const oc::string command = oc::format("tar -a -c -f \"{}\" -C \"{}\" {}", archive, local, entries); // -a: zip by the suffix
#else
    const oc::string archive = FileSystem::resolve(dumpFolder + "GpuCrash-" + baseFileName + ".tar.gz");
    const oc::string command = oc::format("tar -czf \"{}\" -C \"{}\" {}", archive, local, entries);
#endif
    const int result = std::system(command.c_str());
    printf("GpuCrashTracker: crash archive %s (%s)\n", archive.c_str(), result == 0 ? "written" : "tar FAILED");
    if (result != 0)
        return; // the loose files stay
    FileSystem::remove(dumpFolder + baseFileName + ".nv-gpudmp", /*allowMainThread*/ true);
    FileSystem::remove(dumpFolder + baseFileName + ".nv-gpudmp.json", /*allowMainThread*/ true);
    FileSystem::remove(dumpFolder + logName, /*allowMainThread*/ true);
    FileSystem::removeAll(dumpFolder + "CrashShaders", /*allowMainThread*/ true);
    for (const auto& debugInfo : m_shaderDebugInfo)
        FileSystem::remove(dumpFolder + "shader-" + oc::fromStd(std::to_string(debugInfo.first)) + ".nvdbg", /*allowMainThread*/ true);
}

void GpuCrashTracker::WriteShaderDebugInformationToFile(
    GFSDK_Aftermath_ShaderDebugInfoIdentifier identifier,
    const void* pShaderDebugInfo,
    const uint32_t shaderDebugInfoSize)
{
    const oc::string filePath = dumpFolder + "shader-" + oc::fromStd(std::to_string(identifier)) + ".nvdbg";

    FileSystem::writeFileBytes(filePath,
        oc::span<const uint8>((const uint8*)pShaderDebugInfo, shaderDebugInfoSize), /*allowMainThread*/ true);
}

void GpuCrashTracker::OnShaderDebugInfoLookup(
    const GFSDK_Aftermath_ShaderDebugInfoIdentifier& identifier,
    PFN_GFSDK_Aftermath_SetData setShaderDebugInfo) const
{
    auto i_debugInfo = m_shaderDebugInfo.find(identifier);
    if (i_debugInfo == m_shaderDebugInfo.end())
    {
        return;
    }

    setShaderDebugInfo(i_debugInfo->second.data(), uint32_t(i_debugInfo->second.size()));
}

// With stripped shader binaries, Aftermath needs both the stripped and the unstripped binary.
void GpuCrashTracker::OnShaderLookup(
    const GFSDK_Aftermath_ShaderBinaryHash& shaderHash,
    PFN_GFSDK_Aftermath_SetData setShaderBinary) const
{
    oc::vector<uint8_t> shaderBinary;
    if (!m_shaderDatabase.FindShaderBinary(shaderHash, shaderBinary))
    {
        return;
    }

    setShaderBinary(shaderBinary.data(), uint32_t(shaderBinary.size()));
}

void GpuCrashTracker::OnShaderSourceDebugInfoLookup(
    const GFSDK_Aftermath_ShaderDebugName& shaderDebugName,
    PFN_GFSDK_Aftermath_SetData setShaderBinary) const
{
    oc::vector<uint8_t> shaderBinary;
    if (!m_shaderDatabase.FindShaderBinaryWithDebugData(shaderDebugName, shaderBinary))
    {
        return;
    }

    setShaderBinary(shaderBinary.data(), uint32_t(shaderBinary.size()));
}

void GpuCrashTracker::GpuCrashDumpCallback(
    const void* pGpuCrashDump,
    const uint32_t gpuCrashDumpSize,
    void* pUserData)
{
    GpuCrashTracker* pGpuCrashTracker = reinterpret_cast<GpuCrashTracker*>(pUserData);
    pGpuCrashTracker->OnCrashDump(pGpuCrashDump, gpuCrashDumpSize);
}

void GpuCrashTracker::ShaderDebugInfoCallback(
    const void* pShaderDebugInfo,
    const uint32_t shaderDebugInfoSize,
    void* pUserData)
{
    GpuCrashTracker* pGpuCrashTracker = reinterpret_cast<GpuCrashTracker*>(pUserData);
    pGpuCrashTracker->OnShaderDebugInfo(pShaderDebugInfo, shaderDebugInfoSize);
}

void GpuCrashTracker::CrashDumpDescriptionCallback(
    PFN_GFSDK_Aftermath_AddGpuCrashDumpDescription addDescription,
    void* pUserData)
{
    GpuCrashTracker* pGpuCrashTracker = reinterpret_cast<GpuCrashTracker*>(pUserData);
    pGpuCrashTracker->OnDescription(addDescription);
}

void GpuCrashTracker::ResolveMarkerCallback(
    const void* pMarkerData,
    const uint32_t markerDataSize,
    void* pUserData,
    PFN_GFSDK_Aftermath_ResolveMarker resolveMarker)
{
    GpuCrashTracker* pGpuCrashTracker = reinterpret_cast<GpuCrashTracker*>(pUserData);
    pGpuCrashTracker->OnResolveMarker(pMarkerData, markerDataSize, resolveMarker);
}

void GpuCrashTracker::ShaderDebugInfoLookupCallback(
    const GFSDK_Aftermath_ShaderDebugInfoIdentifier* pIdentifier,
    PFN_GFSDK_Aftermath_SetData setShaderDebugInfo,
    void* pUserData)
{
    GpuCrashTracker* pGpuCrashTracker = reinterpret_cast<GpuCrashTracker*>(pUserData);
    pGpuCrashTracker->OnShaderDebugInfoLookup(*pIdentifier, setShaderDebugInfo);
}

void GpuCrashTracker::ShaderLookupCallback(
    const GFSDK_Aftermath_ShaderBinaryHash* pShaderHash,
    PFN_GFSDK_Aftermath_SetData setShaderBinary,
    void* pUserData)
{
    GpuCrashTracker* pGpuCrashTracker = reinterpret_cast<GpuCrashTracker*>(pUserData);
    pGpuCrashTracker->OnShaderLookup(*pShaderHash, setShaderBinary);
}

void GpuCrashTracker::ShaderSourceDebugInfoLookupCallback(
    const GFSDK_Aftermath_ShaderDebugName* pShaderDebugName,
    PFN_GFSDK_Aftermath_SetData setShaderBinary,
    void* pUserData)
{
    GpuCrashTracker* pGpuCrashTracker = reinterpret_cast<GpuCrashTracker*>(pUserData);
    pGpuCrashTracker->OnShaderSourceDebugInfoLookup(*pShaderDebugName, setShaderBinary);
}