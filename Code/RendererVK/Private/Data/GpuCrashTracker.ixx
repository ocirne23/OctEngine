export module RendererVK:GpuCrashTracker;

import Core;
import Core.Windows;
import :Aftermath;
import :ShaderDatabase;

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


// GPU crash dump tracking through the Nsight Aftermath API (see CONTEXT.md, GPU crash dumps).
export class GpuCrashTracker
{
public:
    // Four frames of app-managed marker history.
    const static unsigned int c_markerFrameHistory = 4;
    typedef oc::array<oc::map<uint64_t, oc::string>, c_markerFrameHistory> MarkerMap;

    GpuCrashTracker();
    GpuCrashTracker(const MarkerMap& markerMap);
    ~GpuCrashTracker();

    void Initialize(bool applicationUsesStrippedShaders);

    // Command line for the crash dump description; may be set before Initialize().
    void SetCommandLine(const oc::string& commandLine) { m_commandLine = commandLine; }

private:

    void OnCrashDump(const void* pGpuCrashDump, const uint32_t gpuCrashDumpSize);
    void OnShaderDebugInfo(const void* pShaderDebugInfo, const uint32_t shaderDebugInfoSize);
    void OnDescription(PFN_GFSDK_Aftermath_AddGpuCrashDumpDescription addDescription);
    void OnResolveMarker(const void* pMarkerData, const uint32_t markerDataSize, PFN_GFSDK_Aftermath_ResolveMarker resolveMarker);

    void WriteGpuCrashDumpToFile(const void* pGpuCrashDump, const uint32_t gpuCrashDumpSize);
    void writeCrashArchive(const oc::string& baseFileName);
    void WriteShaderDebugInformationToFile(
        GFSDK_Aftermath_ShaderDebugInfoIdentifier identifier,
        const void* pShaderDebugInfo,
        const uint32_t shaderDebugInfoSize);

    void OnShaderDebugInfoLookup(
        const GFSDK_Aftermath_ShaderDebugInfoIdentifier& identifier,
        PFN_GFSDK_Aftermath_SetData setShaderDebugInfo) const;

    void OnShaderLookup(
        const GFSDK_Aftermath_ShaderBinaryHash& shaderHash,
        PFN_GFSDK_Aftermath_SetData setShaderBinary) const;

    void OnShaderSourceDebugInfoLookup(
        const GFSDK_Aftermath_ShaderDebugName& shaderDebugName,
        PFN_GFSDK_Aftermath_SetData setShaderBinary) const;

    // Static Aftermath callback wrappers (pUserData is this).
    static void GpuCrashDumpCallback(
        const void* pGpuCrashDump,
        const uint32_t gpuCrashDumpSize,
        void* pUserData);

    static void ShaderDebugInfoCallback(
        const void* pShaderDebugInfo,
        const uint32_t shaderDebugInfoSize,
        void* pUserData);

    static void CrashDumpDescriptionCallback(
        PFN_GFSDK_Aftermath_AddGpuCrashDumpDescription addDescription,
        void* pUserData);

    static void ResolveMarkerCallback(
        const void* pMarkerData,
        const uint32_t markerDataSize,
        void* pUserData,
        PFN_GFSDK_Aftermath_ResolveMarker resolveMarker);

    static void ShaderDebugInfoLookupCallback(
        const GFSDK_Aftermath_ShaderDebugInfoIdentifier* pIdentifier,
        PFN_GFSDK_Aftermath_SetData setShaderDebugInfo,
        void* pUserData);

    static void ShaderLookupCallback(
        const GFSDK_Aftermath_ShaderBinaryHash* pShaderHash,
        PFN_GFSDK_Aftermath_SetData setShaderBinary,
        void* pUserData);

    static void ShaderSourceDebugInfoLookupCallback(
        const GFSDK_Aftermath_ShaderDebugName* pShaderDebugName,
        PFN_GFSDK_Aftermath_SetData setShaderBinary,
        void* pUserData);

    bool m_initialized;

    mutable std::mutex m_mutex; // guards m_shaderDebugInfo

    oc::map<GFSDK_Aftermath_ShaderDebugInfoIdentifier, oc::vector<uint8_t>> m_shaderDebugInfo;

    ShaderDatabase m_shaderDatabase;

    const MarkerMap& m_markerMap;

    oc::string m_commandLine;
};