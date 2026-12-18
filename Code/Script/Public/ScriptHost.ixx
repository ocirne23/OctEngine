export module Script;

import Core;

// The DSL subsystem: data model, autocomplete rules, engine-exposure registry, save/load and the C++ transpiler. No UI dependency.
export import :DSL;
export import :ScriptLang;
export import :ScriptBindings;
export import :ScriptLoader;
export import :Transpiler;

// Compiled script DLL: raw entry-point pointers, typed void* to stay independent of ScriptAPI.h. The caller (Entity) casts them.
// A null `update` marks a script that failed to compile.
export struct ScriptModule
{
    oc::string dllPath;
    oc::string scriptPath;
    // Do not cache these pointers: they are swapped on reload.
    void* onSpawn = nullptr;   // ScriptInitFn
    void* update = nullptr;    // ScriptUpdateFn
    void* onDestroy = nullptr; // ScriptShutdownFn
    void* onEvent = nullptr;   // ScriptOnEventFn
    void* onPhysicsEvent = nullptr; // ScriptOnPhysicsEventFn
    uint32 dataSize = 0;       // persistent ScriptData size (0 = none)
    uint32 dataLayoutId = 0;   // hash of ScriptData's layout: a reload that changes it cannot reuse an existing block
    // The exposed ScriptData fields (an OcScriptField array, void* as above). Valid only while this module is loaded.
    const void* dataFields = nullptr;
    int numDataFields = 0;
    uint32 requiredComponents = 0; // EComponentID bitmask (0 = none), from ScriptRequiredComponents()
	oc::vector<oc::string> eventNames; // in the order the script declared them

	// Set when an entry point hardware-faults (Entity's SEH-guarded invokers). Entry-point gates skip a faulted module;
	// the next successful reload clears it. A benign race: plain bool.
	mutable bool faulted = false;

	// Global EventKey -> this script's OnEvent index. Rebuilt by ScriptEventManager on every reload.
	mutable oc::unordered_map<uint32, int> eventKeyToIndex;
};

export typedef void(*ScriptLoadedCallback)(const ScriptModule* script, const oc::vector<oc::string>& oldEventNames);

// Compiles scripts to DLLs with the installed MSVC toolchain, cached by path. Extension-agnostic (.dsl, .scr). Knows nothing about the engine.
export struct ScriptCompileReport
{
    oc::string path;
    bool success = false;
    bool rebuildNeeded = false; // cooked build: it compiles, and only a rebuild of App runs it
    oc::string errors;          // cl's whole output on a failure
};

#ifndef _MSC_VER // clang: a friend may not name another module's class
export class ScriptEventManager;
#endif

export class ScriptHost final
{
public:

    ScriptHost();
    ~ScriptHost();

    // The cached module for `path`, compiled on first use or when forced. On failure the previous build is kept; the pointer is stable until shutdown().
    const ScriptModule* getOrLoad(const oc::string& path, bool forceRecompile = false);
    // A save's request. Hot-reload build: a forced getOrLoad on main. Cooked build (SCRIPTS_STATIC): only a compile check, on a background thread.
    void handleScriptReloadRequests(const oc::vector<oc::string>& paths);
    // Forced rebuilds and checks since the last call, oldest first. Any thread.
    oc::vector<ScriptCompileReport> takeCompileReports();
    bool isCompileCheckRunning();

	void setCurrentScriptPath(const oc::string& path) { m_currentScriptPath = path; }
	void reloadCurrentScript() { if (!m_currentScriptPath.empty()) getOrLoad(m_currentScriptPath, true); }

private:

    void sweepPendingPdbs();
    void retirePdbs(const oc::string& dir, const oc::string& stem, const oc::string& keep);
    const oc::string& findVcvars();
    bool compile(const oc::string& sourcePath, const oc::string& pdbPath, oc::string& outDll, oc::string& outErrors);
    oc::string scriptDllPath(const oc::string& sourcePath) const;
    // Defined here: the `scripts` map needs it complete (EASTL instantiates pair<const K, V> eagerly).
    struct CachedScript
    {
        ScriptModule entries;
        void*        module = nullptr; // HMODULE
        oc::string   dllPath;
        oc::string   pdbPath;          // program PDB of the loaded build
        int          pdbSerial = -1;   // monotonic build counter; next build uses pdbSerial+1 for a fresh PDB name
    };
    bool loadDll(CachedScript& slot, const oc::string& dll);
    void unloadAll();
    void pushCompileReport(const oc::string& path, bool success, bool rebuildNeeded, const oc::string& errors);
    void startCompileCheck(const oc::string& path);
    void runCompileChecks(oc::string path); // the worker: this path, then whatever was asked for meanwhile

private:

    ScriptHost(const ScriptHost&) = delete;
    ScriptHost& operator=(const ScriptHost&) = delete;

    friend class ScriptEventManager;

    ScriptLoadedCallback m_scriptLoadedCallback = nullptr;

    // Parallel spawns serialize their cache miss here. Module pointers are stable (node-based map): cached callers read without the lock.
    std::mutex m_loadMutex;
    oc::string vcvarsPath;
    oc::unordered_map<oc::string, CachedScript> scripts;  // keyed by canonical source path
    oc::vector<oc::string> pendingPdbDeletes;             // superseded PDBs the debugger still holds; retried later

	oc::string m_currentScriptPath;                        // the script the editor panel is currently editing (F6 recompiles it)

    std::mutex m_reportMutex;                              // guards everything below but the thread object
    oc::vector<ScriptCompileReport> m_compileReports;
    // One check at a time (cl's temp files and log are shared); a save during one replaces the waiting one.
    bool m_compileCheckRunning = false;
    oc::string m_compileCheckPending;
    std::thread m_compileCheckThread;
};

export namespace Globals
{
OC_INIT_SEG(OC_SEG_SCRIPT_HOST)
    ScriptHost scriptHost;
}
