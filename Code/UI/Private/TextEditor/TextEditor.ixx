export module UI:TextEditor;

import Core;

// Plain-text (.txt) editor panel. Compiled but not wired into UI yet (see Panels.md).
export class TextEditor
{
public:

	void render();

	// Queues an open or new request behind the unsaved-changes guard.
	void requestOpen(const oc::string& path);
	void requestNew();

	bool isDirty() const { return m_hasDoc && m_text != m_baselineText; }
	const oc::string& path() const { return m_path; }

private:

	void renderToolbar();
	void renderUnsavedPopup();
	void renderSaveAsPopup();

	void doOpen(const oc::string& path);
	void doNew();
	void save();      // writes to m_path if set, else opens the Save As popup
	void saveAs(const oc::string& path);

	bool        m_hasDoc = false; // false until New/Open - lets the toolbar/text area gate on "no document open"
	oc::string m_path;           // empty until first save/open
	oc::string m_text;
	oc::string m_baselineText;   // text at last load/save, for dirty-tracking

	enum class PendingSwitch { None, New, OpenPath };
	PendingSwitch m_pendingSwitch = PendingSwitch::None;
	oc::string   m_pendingSwitchPath;
	bool          m_openUnsavedPopup = false;

	bool m_openSaveAsPopup = false;
	char m_saveAsBuf[256] = "NewText";

	float m_fontScale = 1.0f; // Ctrl+scroll zoom
};
