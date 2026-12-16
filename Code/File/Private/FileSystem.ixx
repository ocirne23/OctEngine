export module File:FileSystem;

import File.fwd;

import Core;

import :NativeFile;

class PackFile;

// THE filesystem seam: all engine IO goes through here (<filesystem> and <fstream> are not exported from Core).
// MAIN-THREAD POLICY: every IO call asserts on the main thread. Blocking work there declares AllowMainThreadIO
// or passes `allowMainThread`. The scope is thread_local: a fiber that parks inside it resumes without it, so keep it
// tight around the call, never around a job wait.
// Pure PATH helpers (bottom) are string math with no thread rule.
export OC_FWD_ATTACH class FileSystem final
{
public:

    // Picks the root that relative paths resolve against (see Packs.md). Main thread, at startup.
    static bool initialize(bool mountExecutablePacks = true);

    // True when Assets/ is the root.
    static bool assetsFolderIsRoot();

    // The root as an absolute path, '/' separated, no trailing '/'.
    static oc::string rootPath();
    // Absolute path (a relative one is relative to the root), for an API outside FileSystem (child process, third-party loader).
    static oc::string resolve(oc::string_view path);

    // The folder of the running executable, '/' separated, no trailing '/'.
    static oc::string executableDir();

    // Declares the enclosing scope as allowed to block on IO from the main thread.
    class AllowMainThreadIO final
    {
    public:
        AllowMainThreadIO();
        ~AllowMainThreadIO();
        AllowMainThreadIO(const AllowMainThreadIO&) = delete;
        AllowMainThreadIO& operator=(const AllowMainThreadIO&) = delete;
    };

    // True on the thread that called initialize(). Lets a caller branch (queue to a job) instead of blocking.
    static bool isMainThread();

    // The main-thread assert, for File's own readers that stream through std::ifstream.
    static void assertIoThread(bool allowMainThread = false);

    // ---- reads / writes ----

    static oc::string readFileStr(const oc::string& path, bool allowMainThread = false);
    static bool readFileBytes(const oc::string& path, oc::vector<uint8>& out, bool allowMainThread = false);
    // Writes (creating/truncating, and creating the file's folder when missing). Returns false if the file could not be opened/written.
    static bool writeFileStr(const oc::string& path, const oc::string& content, bool allowMainThread = false);
    static bool writeFileBytes(const oc::string& path, oc::span<const uint8> data, bool allowMainThread = false);

    // ---- queries + mutations (all touch the disk) ----

    static bool exists(const oc::string& path, bool allowMainThread = false);
    static bool isDirectory(const oc::string& path, bool allowMainThread = false);
    static bool isRegularFile(const oc::string& path, bool allowMainThread = false);
    static uint64 fileSize(const oc::string& path, bool allowMainThread = false); // 0 when missing
    // Seconds since the file clock's epoch - only ever compared/stored, never formatted.
    static int64 lastWriteTimeSec(const oc::string& path, bool allowMainThread = false);
    // The same in file clock ticks (std::filesystem::file_time_type's duration), what the cooked caches stamp.
    static int64 lastWriteTimeTicks(const oc::string& path, bool allowMainThread = false);

    struct FileStat
    {
        uint64 size = 0;       // files only
        int64 mtimeTicks = 0;  // file clock ticks; 0 for packed directories
        bool isDirectory = false;
    };
    // Existence, size and mtime in ONE lookup. False when the path does not exist.
    static bool stat(const oc::string& path, FileStat& out, bool allowMainThread = false);
    static bool createDirectories(const oc::string& path, bool allowMainThread = false);
    static bool remove(const oc::string& path, bool allowMainThread = false);
    static uint64 removeAll(const oc::string& path, bool allowMainThread = false);
    static bool rename(const oc::string& from, const oc::string& to, bool allowMainThread = false);
    // Stamps `to` with `from`'s modification time.
    static bool copyLastWriteTime(const oc::string& from, const oc::string& to, bool allowMainThread = false);
    static bool copyFile(const oc::string& from, const oc::string& to, bool overwrite, bool allowMainThread = false);

    struct DirEntry
    {
        oc::string path;      // full path as listed
        oc::string name;      // filename component
        oc::string extension; // ".ext", empty for directories without one
        bool isDirectory = false;
        uint64 size = 0;       // files only
    };
    // Unsorted; false when the directory could not be read (out is cleared either way).
    static bool listDirectory(const oc::string& dir, oc::vector<DirEntry>& out, bool allowMainThread = false);
    static bool listDirectoryRecursive(const oc::string& dir, oc::vector<DirEntry>& out, bool allowMainThread = false);

    // The process's working directory: only for a path the user typed in a shell. Everything else is relative to the root.
    static oc::string currentPath(bool allowMainThread = false);
    // Resolve against the root / symlinks (canonical requires the path to exist).
    static oc::string absolutePath(const oc::string& path, bool allowMainThread = false);
    static oc::string canonicalPath(const oc::string& path, bool allowMainThread = false);
    static oc::string weaklyCanonicalPath(const oc::string& path, bool allowMainThread = false);
    static oc::string relativePath(const oc::string& path, const oc::string& base = oc::string(),
        bool allowMainThread = false);

    // ---- pure PATH math (no disk access, callable anywhere) ----

    static oc::string join(oc::string_view a, oc::string_view b);
    static oc::string parentPath(oc::string_view path);
    static oc::string filename(oc::string_view path);
    static oc::string stem(oc::string_view path);
    static oc::string extension(oc::string_view path);      // ".ext" (with the dot), lowercase-preserving
    static oc::string replaceExtension(oc::string_view path, oc::string_view ext);
    static oc::string normalize(oc::string_view path);      // lexically normal, forward slashes
    // Pure string math, no disk access (relativePath() resolves the disk). Use this per frame.
    static oc::string lexicallyRelative(oc::string_view path, oc::string_view base);
    static bool isAbsolute(oc::string_view path);
    static bool pathEquals(oc::string_view a, oc::string_view b); // separator- and case-insensitive (Windows)

    // ---- packs ----

    // Mounts a .dat pack. Higher priority wins; equal priority: the later mount wins. mountPoint: the Assets-relative
    // folder the pack root appears at ("" = Assets/). A left-out priority or mountPoint = the value the pack was built with.
    // Any thread, but not while reads of the same pack run.
    static constexpr int32 DISK_PRIORITY_DEFAULT = 0;
    static constexpr int32 PACK_PRIORITY_DEFAULT = 100;
    static bool mountPack(const oc::string& packPath, oc::optional<int32> priority = {},
        oc::optional<oc::string> mountPoint = {}, bool allowMainThread = false);
    // Mounts every .dat in dir (not recursive) with its built-in priority and mount point. Returns the count.
    static uint32 mountPacksIn(const oc::string& dir, bool allowMainThread = false);
    static bool unmountPack(const oc::string& packPath);
    static void unmountAll();
    static void setDiskPriority(int32 priority);
    // false = the loose files under Assets/ are not read (pack only). Files this process wrote stay readable.
    static void setDiskEnabled(bool enabled);
    static bool isDiskEnabled();

    struct MountInfo
    {
        oc::string packPath;   // empty for the disk
        oc::string mountPoint;
        int32 priority = 0;
        uint32 fileCount = 0;
        uint64 packBytes = 0;
        uint64 deadBytes = 0;  // reclaimable by a full rewrite
        bool isDisk = false;
        bool enabled = true;
    };
    static oc::vector<MountInfo> mounts(); // highest priority first

    enum class ESource : uint8 { Missing, Disk, Pack };
    // Which mount serves path; outPackPath receives the pack's path for ESource::Pack.
    static ESource sourceOf(const oc::string& path, oc::string* outPackPath = nullptr, bool allowMainThread = false);

private:
    FileSystem() {};
    ~FileSystem() {};
};

// Positional byte-range reads of one file from a pack or the disk, from any thread. A packed reader keeps its pack mapped until close.
export class FileReader final
{
public:

    FileReader() = default;
    ~FileReader() { close(); }
    FileReader(FileReader&& other) noexcept;
    FileReader& operator=(FileReader&& other) noexcept;
    FileReader(const FileReader&) = delete;
    FileReader& operator=(const FileReader&) = delete;

    bool open(const oc::string& path, bool allowMainThread = false);
    void close();

    bool isOpen() const { return m_open; }
    bool isPacked() const { return m_pack != nullptr; }
    uint64 size() const { return m_size; }

    bool read(uint64 offset, void* dst, uint64 bytes) const;
    bool readAll(oc::vector<uint8>& out) const;
    // The whole file without a copy. Empty for a file on the disk.
    oc::span<const uint8> view() const;

private:

    oc::shared_ptr<const PackFile> m_pack;
    uint32 m_key = 0;
    const uint8* m_data = nullptr;   // packed: the whole file
    oc::vector<uint8> m_decompressed;
    NativeFile m_native;              // disk
    uint64 m_size = 0;
    bool m_open = false;
};
