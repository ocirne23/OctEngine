export module UI:AssetBrowser;

import Core;
import Entity;

export class AssetBrowser
{
public:

	AssetBrowser() {}
	void initialize();
	// Refresh stale directory listings. No ImGui: UI::prepare runs it on a job.
	void prepare();
	void render();

	void selectFile(const oc::string& path); // navigate to the file's folder and select it

	const oc::string& getSelectedPath() const { return m_selectedPath; }
	bool hasSelection() const { return !m_selectedPath.empty(); }

	// Appends into the frame's merged drain (UI::takeEntityChanges); clear() keeps this panel's capacity.
	void takeChanges(oc::vector<EntityChange>& out)
	{
		if (m_changes.empty())
			return;
		out.insert(out.end(), oc::make_move_iterator(m_changes.begin()), oc::make_move_iterator(m_changes.end()));
		m_changes.clear();
	}

	// Script open / create requests (.dsl), drained by UI into the Script Editor.
	oc::string takeScriptOpenRequest()   { return oc::move(m_scriptOpenRequest); }

	// Text (.txt) files: the UI drains this and drives the Text Editor panel.
	oc::string takeTextOpenRequest() { return oc::move(m_textOpenRequest); }

	// .pre files: the UI drains this and drives the Entity Editor panel.
	oc::string takeEntityEditRequest() { return oc::move(m_entityEditRequest); }

	// .clip files to edit, and model files / .anm to import animations from: the UI drains these into the Animation Editor.
	oc::string takeAnimationEditRequest() { return oc::move(m_animationEditRequest); }
	oc::string takeAnimationImportRequest() { return oc::move(m_animationImportRequest); }

private:

	// Cached directory listings (Panels.md: The listing cache). Re-scanned at most every RescanIntervalSec, on the prepare job,
	// and only while the panel is in use (m_active).
	struct DirEntryInfo
	{
		oc::string path;
		oc::string name;
		oc::string extension;
		bool isDirectory = false;
		uint64 size = 0;       // files only, cached at scan time
		// Grid caption, fitted to displayWidth (fitting is too costly per frame).
		oc::string display;
		float displayWidth = -1.0f;
	};
	struct DirListing
	{
		oc::vector<DirEntryInfo> entries; // directories first, then by name - the draw order
		bool hasSubDirs = false;
		double lastScanSec = -1.0;
		uint64 touchedFrame = 0; // last frame a render actually read this listing
	};
	static constexpr double RescanIntervalSec = 1.0;

	DirListing& listing(const oc::string& dir); // cached; scans inline if unseen
	static void scanDirectory(const oc::string& dir, DirListing& out);
	void invalidateListings(); // after the browser itself creates/renames something

	void renderToolbar();
	void renderDirectoryTree(const oc::string& dir);
	void renderContentGrid();
	void renderContentList();
	void acceptPrefabDrop();
	void renderOverwritePopup();
	void renderCyclePopup();
	void renderRenamePopup();
	void renderNewAssetContextMenu();
	void queueSavePrefab(Entity* root, const oc::string& path);
	void renderContextMenu(const oc::string& p);
	oc::string makeUniqueAssetPath(const char* stem, const char* ext) const;
	void navigateTo(const oc::string& path);
	void navigateUp();

	bool isWithinRoot(const oc::string& path) const;

	oc::string m_rootPath;
	oc::string m_currentPath;
	oc::string m_selectedPath;

	oc::vector<EntityChange> m_changes;          // prefab saves queued for the app to drain
	oc::string           m_scriptOpenRequest;     // script the user asked to open/create (drained by UI)
	oc::string           m_textOpenRequest;       // .txt the user asked to open (drained by UI)
	oc::string           m_entityEditRequest;       // .pre the user asked to edit (drained by UI)
	oc::string           m_animationEditRequest;    // .clip the user asked to edit (drained by UI)
	oc::string           m_animationImportRequest;  // model file / .anm to import animations from (drained by UI)
	EntityPtr             m_pendingSaveRoot;       // entity awaiting overwrite confirmation (kept alive)
	oc::string m_pendingSavePath;       // target .pre for the pending save
	bool                  m_openOverwritePopup = false;
	bool                  m_openCyclePopup     = false;

	oc::string m_renameTarget;          // file/folder awaiting rename
	bool                  m_openRenamePopup = false;
	char                  m_renameBuf[256] = {};

	oc::unordered_map<oc::string, DirListing> m_dirCache; // keyed by path string; node-stable refs
	uint64 m_frame = 0;
	bool m_active = false; // the Content window was focused or hovered last frame (gates rescans)

	char  m_searchBuf[256] = {};
	float m_leftPaneWidth  = 220.0f;
	float m_iconSize       = 72.0f;
	bool  m_listView       = false;
};