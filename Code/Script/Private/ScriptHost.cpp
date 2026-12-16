module;
#ifdef SCRIPTS_STATIC
#include "ScriptAPI.h"
#endif
#ifndef _MSC_VER
// Linux: no run-time script compile (MSVC only); scripts come in through SCRIPTS_STATIC.
#include <cstdlib>
#include <sys/wait.h>
#endif
module Script;

import Core;
import Core.Windows;
import Core.Log;
import File;

#ifdef SCRIPTS_STATIC
// Meyers singleton: constructed before any registrar runs, whatever the cross-TU init order.
struct StaticScriptFns { void* fns[OC_SCRIPT_ENTRY_COUNT] = {}; };

static oc::unordered_map<oc::string, StaticScriptFns>& staticScriptRegistry()
{
    static oc::unordered_map<oc::string, StaticScriptFns> reg;
    return reg;
}

static const StaticScriptFns* findStaticEntries(const oc::string& path)
{
    auto& reg = staticScriptRegistry();
    if (auto it = reg.find(path); it != reg.end())
        return &it->second;
    oc::string norm = path;
    for (char& c : norm) if (c == '\\') c = '/';
    for (auto& [k, v] : reg)
    {
        oc::string nk = k;
        for (char& c : nk) if (c == '\\') c = '/';
        if (norm == nk || oc::endsWith(norm, nk) || oc::endsWith(nk, norm))
            return &v;
    }
    return nullptr;
}

extern "C" void ocRegisterScriptEntry(const char* scriptPath, int kind, void* fn)
{
    if (scriptPath && fn && kind >= 0 && kind < OC_SCRIPT_ENTRY_COUNT)
        staticScriptRegistry()[scriptPath].fns[kind] = fn;
}
#endif

namespace
{

    int runProcess(const oc::string& cmdLine)
    {
#ifndef _MSC_VER
        const int status = std::system(cmdLine.c_str());
        return status == -1 ? -1 : WEXITSTATUS(status);
#else
        STARTUPINFOA si{}; si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        oc::vector<char> buffer(cmdLine.begin(), cmdLine.end());
        buffer.push_back('\0');
        if (!CreateProcessA(nullptr, buffer.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
            return -1;
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        return (int)code;
#endif
    }

    oc::string readTextFile(const oc::string& path)
    {
        return FileSystem::readFileStr(path, /*allowMainThread*/ true);
    }

    // Key by the resolved absolute path: one script arrives both relative (prefab) and absolute (editor). A second
    // key would leave the panel and the owning entity on different modules, so a recompile never reaches the entity.
    oc::string cacheKey(const oc::string& path)
    {
        const oc::string resolved = FileSystem::weaklyCanonicalPath(FileSystem::absolutePath(path, true), true);
        return resolved.empty() ? FileSystem::absolutePath(path, true) : resolved;
    }

    struct PdbScan
    {
        int                   maxSerial = -1;
        oc::vector<oc::string> files;
    };

    // Program PDBs "<stem>.<serial>.pdb"; the compiler's "<stem>.building.pdb" is not one.
    PdbScan scanPdbs(const oc::string& dir, const oc::string& stem)
    {
        PdbScan out;
        const oc::string prefix = stem + ".";
        oc::vector<FileSystem::DirEntry> entries;
        FileSystem::listDirectory(dir, entries, /*allowMainThread*/ true);
        for (const FileSystem::DirEntry& entry : entries)
        {
            if (entry.isDirectory || entry.extension != ".pdb")
                continue;
            const oc::string& name = entry.name;
            if (name.size() < prefix.size() + 5)
                continue;
            if (name.compare(0, prefix.size(), prefix) != 0)
                continue;
            const oc::string mid = name.substr(prefix.size(), name.size() - prefix.size() - 4);
            int serial = 0;
            bool digits = !mid.empty();
            for (char c : mid) { if (c < '0' || c > '9') { digits = false; break; } serial = serial * 10 + (c - '0'); }
            if (!digits)
                continue;
            out.files.push_back(entry.path);
            if (serial > out.maxSerial) out.maxSerial = serial;
        }
        return out;
    }
}

void ScriptHost::sweepPendingPdbs()
{
    oc::erase_if(pendingPdbDeletes, [](const oc::string& p)
    {
        FileSystem::remove(p, /*allowMainThread*/ true);
        return !FileSystem::exists(p, true); // removed (or already gone) -> stop tracking it
    });
}

void ScriptHost::retirePdbs(const oc::string& dir, const oc::string& stem, const oc::string& keep)
{
    const oc::string keepName = FileSystem::filename(keep);
    for (const oc::string& p : scanPdbs(dir, stem).files)
    {
        if (FileSystem::filename(p) == keepName)
            continue;
        FileSystem::remove(p, /*allowMainThread*/ true);
        if (FileSystem::exists(p, true))
        {
            bool tracked = false;
            for (const oc::string& q : pendingPdbDeletes) if (q == p) { tracked = true; break; }
            if (!tracked) pendingPdbDeletes.push_back(p);
        }
    }
}

// vcvars64.bat path, found once and cached. Empty when no toolchain is found.
const oc::string& ScriptHost::findVcvars()
{
    if (!vcvarsPath.empty()) return vcvarsPath;

    char pfBuffer[512];
    const DWORD len = GetEnvironmentVariableA("ProgramFiles(x86)", pfBuffer, sizeof(pfBuffer));
    const oc::string programFiles = (len > 0 && len < sizeof(pfBuffer)) ? oc::string(pfBuffer, len) : oc::string("C:\\Program Files (x86)");
    const oc::string vswhere = programFiles + "\\Microsoft Visual Studio\\Installer\\vswhere.exe";
    if (FileSystem::exists(vswhere, /*allowMainThread*/ true))
    {
        const oc::string outDir = FileSystem::join(FileSystem::rootPath(), "Local/Scripts");
        FileSystem::createDirectories(outDir, true);
        const oc::string outFile = FileSystem::join(outDir, "vswhere.out");

        const oc::string inner = "\"" + vswhere + "\" -latest -prerelease -products * -property installationPath > \"" + outFile + "\"";
        runProcess("cmd.exe /c \"" + inner + "\"");

        oc::string installPath = readTextFile(outFile);
        while (!installPath.empty() && (installPath.back() == '\r' || installPath.back() == '\n' || installPath.back() == ' ' || installPath.back() == '\t'))
            installPath.pop_back();

        if (!installPath.empty())
        {
            const oc::string vcvars = installPath + "\\VC\\Auxiliary\\Build\\vcvars64.bat";
            if (FileSystem::exists(vcvars, true)) { vcvarsPath = vcvars; return vcvarsPath; }
        }
    }

    const char* const fallbacks[] = {
        "C:\\Program Files\\Microsoft Visual Studio\\18\\Insiders\\VC\\Auxiliary\\Build\\vcvars64.bat",
        "C:\\Program Files\\Microsoft Visual Studio\\2022\\Enterprise\\VC\\Auxiliary\\Build\\vcvars64.bat",
        "C:\\Program Files\\Microsoft Visual Studio\\2022\\Professional\\VC\\Auxiliary\\Build\\vcvars64.bat",
        "C:\\Program Files\\Microsoft Visual Studio\\2022\\Community\\VC\\Auxiliary\\Build\\vcvars64.bat",
    };
    for (const char* candidate : fallbacks)
        if (FileSystem::exists(candidate, true)) { vcvarsPath = candidate; return vcvarsPath; }

    Log::error("Script: could not locate vcvars64.bat (vswhere found nothing and no fallback path exists)");
    return vcvarsPath;
}

bool ScriptHost::compile(const oc::string& sourcePath, const oc::string& pdbPath, oc::string& outDll, oc::string& outErrors)
{
    const oc::string& vcvars = findVcvars();
    if (vcvars.empty()) { outErrors = "MSVC toolchain not found (see log)"; return false; }

    const FileSystem::AllowMainThreadIO allowIo;
    const oc::string assetsDir = FileSystem::rootPath();
    const oc::string outDir = FileSystem::join(assetsDir, "Local/Scripts");
    const oc::string repoDir = FileSystem::parentPath(assetsDir);
    const oc::string includeDir = FileSystem::join(repoDir, "Code/Script/Public");
    const oc::string glmInclude = FileSystem::join(repoDir, "Dependencies/Include");
    FileSystem::createDirectories(outDir);

    if (!FileSystem::exists(sourcePath)) { outErrors = "Script source not found: " + sourcePath; return false; }

    const oc::string stem = FileSystem::stem(sourcePath);
    const oc::string base = stem + ".building";
    const oc::string dllPath = FileSystem::join(outDir, base + ".dll");
    const oc::string objPath = FileSystem::join(outDir, base + ".obj");
    const oc::string compPdb = FileSystem::join(outDir, base + ".pdb");
    const oc::string logPath = FileSystem::join(outDir, "build.log");
    const oc::string batPath = FileSystem::join(outDir, "_build.bat");
    const oc::string srcAbs = FileSystem::absolutePath(sourcePath);

    oc::string bat;
    bat += "@echo off\r\n";
    bat += "call \"" + vcvars + "\" >nul 2>&1\r\n";
    bat += "cl /nologo /LD /std:c++20 /Zc:preprocessor /MD /Od /Zi /EHsc /arch:AVX2 /wd4100 /DSCRIPT_BUILD";
    bat += " /I\"" + includeDir + "\"";
    bat += " /I\"" + glmInclude + "\"";
    bat += " /FI\"" + FileSystem::join(includeDir, "ScriptAPI.h") + "\"";
    bat += " /Fo\"" + objPath + "\"";
    bat += " /Fd\"" + compPdb + "\"";
    bat += " /Fe\"" + dllPath + "\"";
    bat += " /Tp\"" + srcAbs + "\"";
    bat += " /link /DEBUG /INCREMENTAL:NO /PDB:\"" + pdbPath + "\"";
    bat += " > \"" + logPath + "\" 2>&1\r\n";
    if (!FileSystem::writeFileStr(batPath, bat))
    {
        outErrors = "Could not write build script: " + batPath;
        return false;
    }

    const int code = runProcess("cmd.exe /c \"" + batPath + "\"");

    for (const char* ext : { ".obj", ".lib", ".exp", ".pdb" })
    {
        FileSystem::remove(FileSystem::join(outDir, base + ext));
    }

    if (code != 0)
    {
        const oc::string log = readTextFile(logPath);
        outErrors = log.empty() ? ("compiler exited with code " + oc::to_string(code)) : log;
        FileSystem::remove(dllPath); // drop any half-written temp DLL
        return false;
    }
    outDll = dllPath;
    return true;
}

oc::string ScriptHost::scriptDllPath(const oc::string& sourcePath) const
{
    return FileSystem::join(FileSystem::join(FileSystem::rootPath(), "Local/Scripts"),
        FileSystem::stem(sourcePath) + ".dll");
}

bool ScriptHost::loadDll(CachedScript& slot, const oc::string& dll)
{
    HMODULE m = LoadLibraryA(dll.c_str());

    void* update = m ? (void*)GetProcAddress(m, "Update") : nullptr;
    void* onSpawn = m ? (void*)GetProcAddress(m, "OnSpawn") : nullptr;
    void* onDestroy = m ? (void*)GetProcAddress(m, "OnDestroy") : nullptr;
    void* onEvent = m ? (void*)GetProcAddress(m, "OnEvent") : nullptr;
    void* onPhysicsEvent = m ? (void*)GetProcAddress(m, "OnPhysicsEvent") : nullptr;

    if (!update && !onSpawn && !onDestroy && !onEvent && !onPhysicsEvent) { if (m) FreeLibrary(m); return false; }
    if (slot.module) FreeLibrary((HMODULE)slot.module);
    slot.module = m;
    slot.dllPath = dll;
    slot.entries.dllPath = dll;
    slot.entries.update = update;
    slot.entries.onSpawn = onSpawn;
    slot.entries.onDestroy = onDestroy;
    slot.entries.onEvent = onEvent;
    slot.entries.onPhysicsEvent = onPhysicsEvent;
    slot.entries.faulted = false;
    slot.entries.dataSize = 0;
    if (auto sizeFn = (uint32(*)())GetProcAddress(m, "ScriptDataSize"))
        slot.entries.dataSize = sizeFn();
    slot.entries.dataLayoutId = 0;
    if (auto layoutFn = (uint32(*)())GetProcAddress(m, "ScriptDataLayoutId"))
        slot.entries.dataLayoutId = layoutFn();
    slot.entries.dataFields = nullptr;
    slot.entries.numDataFields = 0;
    using ScriptDataFieldsPtr = const void* (*)(int*);
    if (auto fieldsFn = (ScriptDataFieldsPtr)GetProcAddress(m, "ScriptDataFields"))
        slot.entries.dataFields = fieldsFn(&slot.entries.numDataFields);
    slot.entries.requiredComponents = 0;
    if (auto reqFn = (uint32(*)())GetProcAddress(m, "ScriptRequiredComponents"))
        slot.entries.requiredComponents = reqFn();

    const auto oldEventNames = oc::move(slot.entries.eventNames);

    slot.entries.eventNames.clear();
    if (auto countFn = (int(*)())GetProcAddress(m, "ScriptEventCount"))
    {
        if (auto nameFn = (const char* (*)(int))GetProcAddress(m, "ScriptEventName"))
        {
            const int count = countFn();
            slot.entries.eventNames.reserve(count > 0 ? count : 0);
            for (int i = 0; i < count; ++i)
                slot.entries.eventNames.emplace_back(nameFn(i));
        }
    }

    // Null in DslCompiler's check-compile.
    if (m_scriptLoadedCallback)
        m_scriptLoadedCallback(&slot.entries, oldEventNames);

    return true;
}

const ScriptModule* ScriptHost::getOrLoad(const oc::string& path, bool forceRecompile)
{
    const oc::string key = cacheKey(path);
    const std::lock_guard lock(m_loadMutex);

    auto it = scripts.find(key);
    if (it != scripts.end() && !forceRecompile)
        return &it->second.entries;

    ProfileScope profileScope("Script compile", EProfileCategory::Script);

#ifdef SCRIPTS_STATIC
    // Cooked build: resolved from the compiled-in registry; forceRecompile does nothing here.
    if (const StaticScriptFns* e = findStaticEntries(path))
    {
        CachedScript& slot = scripts.emplace(key, CachedScript{}).first->second;
        slot.entries.scriptPath     = path;
        slot.entries.onSpawn        = e->fns[OC_SCRIPT_ON_SPAWN];
        slot.entries.update         = e->fns[OC_SCRIPT_UPDATE];
        slot.entries.onDestroy      = e->fns[OC_SCRIPT_ON_DESTROY];
        slot.entries.onEvent        = e->fns[OC_SCRIPT_ON_EVENT];
        slot.entries.onPhysicsEvent = e->fns[OC_SCRIPT_ON_PHYSICS_EVENT];
        slot.entries.dataSize       = e->fns[OC_SCRIPT_DATA_SIZE] ? reinterpret_cast<unsigned int(*)()>(e->fns[OC_SCRIPT_DATA_SIZE])() : 0;
        slot.entries.dataLayoutId   = e->fns[OC_SCRIPT_DATA_LAYOUT_ID] ? reinterpret_cast<unsigned int(*)()>(e->fns[OC_SCRIPT_DATA_LAYOUT_ID])() : 0;
        slot.entries.dataFields = nullptr;
        slot.entries.numDataFields = 0;
        if (e->fns[OC_SCRIPT_DATA_FIELDS])
            slot.entries.dataFields = reinterpret_cast<const void* (*)(int*)>(e->fns[OC_SCRIPT_DATA_FIELDS])(&slot.entries.numDataFields);
        slot.entries.requiredComponents = e->fns[OC_SCRIPT_REQUIRED_COMPONENTS] ? reinterpret_cast<unsigned int(*)()>(e->fns[OC_SCRIPT_REQUIRED_COMPONENTS])() : 0;
        slot.entries.eventNames.clear();
        if (void* ec = e->fns[OC_SCRIPT_EVENT_COUNT]; ec && e->fns[OC_SCRIPT_EVENT_NAME])
        {
            auto nameFn = reinterpret_cast<const char*(*)(int)>(e->fns[OC_SCRIPT_EVENT_NAME]);
            for (int i = 0, n = reinterpret_cast<int(*)()>(ec)(); i < n; ++i)
                slot.entries.eventNames.emplace_back(nameFn(i));
        }
        if (m_scriptLoadedCallback)
            m_scriptLoadedCallback(&slot.entries, {});
        Log::info("Static script resolved from the compiled-in registry: " + path);
        return &slot.entries;
    }
    Log::error("Static script not found in the compiled-in registry (rebuild App-Scripts after adding/renaming a .scr?): " + path);
    return nullptr;
#else

    if (!forceRecompile && it == scripts.end())
    {
        const oc::string dll = scriptDllPath(path);
        const int64 srcTime = FileSystem::lastWriteTimeSec(path, /*allowMainThread*/ true);
        const int64 dllTime = FileSystem::lastWriteTimeSec(dll, true);
        if (srcTime != 0 && srcTime == dllTime)
        {
            CachedScript& slot = scripts.emplace(key, CachedScript{}).first->second;
            slot.entries.scriptPath = path;
            if (loadDll(slot, dll))
            {
                Log::info("Script unchanged; loaded cached DLL: " + path);
                return &slot.entries;
            }
            scripts.erase(key); // cached DLL was unusable; fall through and recompile
        }
    }

    it = scripts.find(key);

    // A serial above every "<stem>.<N>.pdb" on disk: a name the debugger still holds must never be reused (LNK1201).
    const oc::string outDir = FileSystem::parentPath(scriptDllPath(path));
    const oc::string stem = FileSystem::stem(path);
    int serial = scanPdbs(outDir, stem).maxSerial + 1;
    if (it != scripts.end() && it->second.pdbSerial + 1 > serial)
        serial = it->second.pdbSerial + 1;
    const oc::string pdbPath = FileSystem::join(outDir, stem + "." + oc::to_string(serial) + ".pdb");

    oc::string tempDll, errors;
    if (!compile(path, pdbPath, tempDll, errors))
    {
        Log::error("Script compile failed (" + path + "):\n" + errors);
        if (forceRecompile)
            pushCompileReport(path, false, false, errors);
        if (it != scripts.end()) return &it->second.entries;
        ScriptModule* scriptModule = &scripts.emplace(key, CachedScript{}).first->second.entries;
        scriptModule->scriptPath = path;
        return scriptModule;
    }

    CachedScript& slot = (it != scripts.end()) ? it->second : scripts.emplace(key, CachedScript{}).first->second;
    slot.entries.scriptPath = path;
    if (slot.module) { FreeLibrary((HMODULE)slot.module); slot.module = nullptr; }

    const oc::string finalDll = scriptDllPath(path);
    FileSystem::remove(finalDll, /*allowMainThread*/ true);
    if (!FileSystem::rename(tempDll, finalDll, true))
    {
        FileSystem::remove(tempDll, true);
        Log::error("Script: could not place DLL (" + finalDll + ")");
        if (forceRecompile)
            pushCompileReport(path, false, false, "could not place DLL " + finalDll);
        slot.entries = ScriptModule{}; slot.dllPath.clear();
        return &slot.entries;
    }

    FileSystem::copyLastWriteTime(path, finalDll, /*allowMainThread*/ true);

    if (!loadDll(slot, finalDll))
    {
        Log::info("Script: DLL load failed, no exported symbols (" + finalDll + ")");
        if (forceRecompile)
            pushCompileReport(path, false, false, "it compiled, but exports no entry points");
        FileSystem::remove(finalDll, /*allowMainThread*/ true);
        slot.entries = ScriptModule{}; slot.dllPath.clear();
        retirePdbs(outDir, stem, pdbPath);
        sweepPendingPdbs();
        return &slot.entries;
    }

    retirePdbs(outDir, stem, pdbPath);
    slot.pdbPath = pdbPath;
    slot.pdbSerial = serial;
    sweepPendingPdbs();

    Log::info("Script loaded: " + path);
    if (forceRecompile)
        pushCompileReport(path, true, false, {});
    return &slot.entries;
#endif
}

void ScriptHost::handleScriptReloadRequests(const oc::vector<oc::string>& paths)
{
    if (paths.empty())
        return;
    ProfileScope profileScope("Script Reloads", EProfileCategory::Script);
    for (const oc::string& path : paths)
    {
#ifdef SCRIPTS_STATIC
        startCompileCheck(path);
#else
        getOrLoad(path, true);
#endif
    }
}

void ScriptHost::pushCompileReport(const oc::string& path, bool success, bool rebuildNeeded, const oc::string& errors)
{
    const std::lock_guard lock(m_reportMutex);
    m_compileReports.push_back(ScriptCompileReport{ path, success, rebuildNeeded, errors });
}

oc::vector<ScriptCompileReport> ScriptHost::takeCompileReports()
{
    const std::lock_guard lock(m_reportMutex);
    oc::vector<ScriptCompileReport> reports = oc::move(m_compileReports);
    m_compileReports.clear();
    return reports;
}

bool ScriptHost::isCompileCheckRunning()
{
    const std::lock_guard lock(m_reportMutex);
    return m_compileCheckRunning;
}

void ScriptHost::startCompileCheck(const oc::string& path)
{
    const std::lock_guard lock(m_reportMutex);
    if (m_compileCheckRunning)
    {
        m_compileCheckPending = path;
        return;
    }
    // The worker clears the flag under this lock as its last act, so a thread seen as not running has nothing left to do.
    if (m_compileCheckThread.joinable())
        m_compileCheckThread.join();
    m_compileCheckRunning = true;
    m_compileCheckThread = std::thread(&ScriptHost::runCompileChecks, this, path);
}

void ScriptHost::runCompileChecks(oc::string path)
{
    for (;;)
    {
        const oc::string outDir = FileSystem::join(FileSystem::rootPath(), "Local/Scripts");
        const oc::string checkPdb = FileSystem::join(outDir, FileSystem::stem(path) + ".check.pdb");
        oc::string dll, errors;
        const bool success = compile(path, checkPdb, dll, errors);
        if (!dll.empty())
            FileSystem::remove(dll);
        FileSystem::remove(checkPdb);
        if (!success)
            Log::error("Script compile failed (" + path + "):\n" + errors);

        const std::lock_guard lock(m_reportMutex);
        m_compileReports.push_back(ScriptCompileReport{ path, success, success, errors });
        if (m_compileCheckPending.empty())
        {
            m_compileCheckRunning = false;
            return;
        }
        path = oc::move(m_compileCheckPending);
        m_compileCheckPending.clear();
    }
}

void ScriptHost::unloadAll()
{
    const oc::string outDir = FileSystem::join(FileSystem::rootPath(), "Local/Scripts");
    for (auto& [path, script] : scripts)
    {
        if (script.module) FreeLibrary((HMODULE)script.module);
        if (!script.dllPath.empty()) FileSystem::remove(script.dllPath, /*allowMainThread*/ true);
        retirePdbs(outDir, FileSystem::stem(path), oc::string());
    }
    scripts.clear();
    sweepPendingPdbs();
}

ScriptHost::ScriptHost() {}
ScriptHost::~ScriptHost()
{
    if (m_compileCheckThread.joinable())
        m_compileCheckThread.join();
    unloadAll();
}