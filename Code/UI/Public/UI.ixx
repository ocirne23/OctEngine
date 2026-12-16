export module UI;

import Core;
import Core.Rect;
import Core.Camera;
import Core.glm;
import Core.SDL;
import Entity;
import Threading;
import UI.Gizmo;

#ifdef _MSC_VER // clang: UI.fwd's global-module `class UI` clashes with the definition below
import UI.fwd;
#endif
export import :MainMenu;
export import :ChatPanel;
import :AssetBrowser;
import :SceneView;
import :PropertiesPanel;
import :EntityEditor;
import :AnimationEditor;
import :OutputLog;
import :TweakPanel;
import :ProfilerPanel;
import :MemoryPanel;
import :GameHudOverlay;
import Script;
import :ScriptEditor;

import RendererVK;

export class UI final
{
public:

    UI() { m_mainMenu.setChatPanel(&m_chat); }
    UI(const UI&) = delete;

    void initialize();
    // Data-heavy panel work on jobs (no ImGui). Call early in the frame, after input.update; update() joins it. Optional.
    void prepare();
    void renderImGuiToSnapshot(); // end of the widget-pass job: ImGui::Render + double-buffered snapshot
    // MAIN THREAD ONLY, once per frame, before JobSystem::kickPostUpdateJobs(). Runs the SDL half of the ImGui frame
    // (thread-affine) and QUEUES updateJob. rootEntities and camera are captured BY REFERENCE: they must outlive the join.
    void update(const oc::vector<EntityPtr>& rootEntities, const Camera& camera, double deltaSec);
    // The widget pass: the body of the job update() queues. Joined at the top of the next frame; its outputs are read after the join.
    void updateJob(const oc::vector<EntityPtr>& rootEntities, const Camera& camera, double deltaSec);
    // Main thread, after the join: work the panels collected that must not run on a worker (see UI CONTEXT).
    void flushMainThreadWork();

    Entity* getSelectedEntity() const { return m_sceneView.getSelected(); }

    // ---- Transform gizmo ----
    // Non-owning. The app owns the gizmo; its GizmoController detaches itself in its destructor.
    void setGizmo(IGizmo* gizmo) { m_gizmo = gizmo; }
    IGizmo* getGizmo() const { return m_gizmo; }

    bool isViewportGrabbed() const { return m_isViewportGrabbed; }
    bool isViewportFocused() const { return m_isViewportFocused; }
    // True while the Script Editor (or a child) holds ImGui focus. Input's shortcut gate checks it.
    bool isScriptEditorFocused() const { return m_scriptEditorOpen && m_scriptEditor.hasFocus(); }
    bool hasViewportGainedFocused() const { return m_hasViewportGainedFocus; }
    const Rect& getViewportRect() const { return m_viewportRect; }

    // Merged drain of every panel's queued changes into ONE vector. An empty frame allocates nothing.
    oc::vector<EntityChange> takeEntityChanges()
    {
        oc::vector<EntityChange> changes;
        m_sceneView.takeChanges(changes);
        if (!m_viewportChanges.empty())
        {
            changes.insert(changes.end(), oc::make_move_iterator(m_viewportChanges.begin()), oc::make_move_iterator(m_viewportChanges.end()));
            m_viewportChanges.clear();
        }
        m_assetBrowser.takeChanges(changes);
        m_entityEditor.takeChanges(changes);
        m_animationEditor.takeChanges(changes);
        m_propertiesPanel.takeChanges(changes);
        return changes;
    }

    // Script paths saved in the Script Editor this frame, for (re)compile + hot-reload.
    oc::vector<oc::string> takeScriptReloadRequests()
    {
        return m_scriptEditor.takeReloadRequests();
    }

    void handleKeyEvent(SDL_Event evt);

    // ---- Main menu ----
    // While active, the widget pass draws only the menu. main() polls takeMainMenuAction() after the join.
    void setMainMenuActive(bool active) { m_mainMenu.setActive(active); }
    bool isMainMenuActive() const { return m_mainMenu.isActive(); }
    void setEditorPanels(bool enabled) { m_mainMenu.setEditorPanels(enabled); } // the escape menu's editor "Debug panels"
    void setMainMenuHostEndpoint(oc::string endpoint) { m_mainMenu.setHostEndpoint(oc::move(endpoint)); }
    void setMainMenuHostNote(oc::string note) { m_mainMenu.setHostNote(oc::move(note)); }
    void setMainMenuStatus(oc::string status) { m_mainMenu.setStatus(oc::move(status)); } // front-page line (disconnect reasons)
    MainMenuAction takeMainMenuAction() { return m_mainMenu.takeAction(); }
    // Lobby page: main pushes a view each frame and polls the button actions.
    void openMainMenuLobby() { m_mainMenu.openLobby(); }
    bool isMainMenuLobbyOpen() const { return m_mainMenu.isLobbyOpen(); }
    void setMainMenuLobbyView(const LobbyView& view) { m_mainMenu.setLobbyView(view); }
    LobbyAction takeMainMenuLobbyAction() { return m_mainMenu.takeLobbyAction(); }
    // Escape menu. main owns the open state and applies the polled action (Resume / ExitToMenu / Quit).
    void setEscapeMenuOpen(bool open) { m_mainMenu.setEscapeOpen(open); }
    bool isEscapeMenuOpen() const { return m_mainMenu.isEscapeOpen(); }
    EscapeMenuAction takeEscapeMenuAction() { return m_mainMenu.takeEscapeAction(); }
    // Shared game pause (see MainMenu): main mirrors the pause state each frame.
    void setGamePaused(bool paused) { m_mainMenu.setGamePaused(paused); }
    void setEscapeOffersPause(bool offers) { m_mainMenu.setEscapeOffersPause(offers); }
    // Text chat, in the lobby page and as the game-layout overlay. main pushes the view when the log changed.
    void setChatView(ChatView view) { m_chat.setView(oc::move(view)); }
    oc::string takeChatOutgoing() { return m_chat.takeOutgoing(); }
    void clearChat() { m_chat.clear(); }
    // Game layout (co-op/PvP): the widget pass draws no editor panels. Main thread, pre-kick window: the pass reads it on the job.
    void setGameLayout(bool game)
    {
        if (game && !m_gameLayout)
            m_gameLayoutFocusPending = true; // hand the game viewport ImGui focus on its first frame
        m_gameLayout = game;
    }
    bool isGameLayout() const { return m_gameLayout; }

private:

    void renderFullscreenViewport(float left); // widget pass: the game layout's viewport window (see updateJob)

    bool m_isViewportGrabbed = false;
    bool m_isViewportFocused = false;
    bool m_hasViewportGainedFocus = false;
    bool m_scriptEditorOpen = false;
    // prepare gating: which data-heavy panels were open last frame
    bool m_profilerOpen = false;
    bool m_memoryOpen = false;
    bool m_logOpen = false;
    bool m_contentOpen = false;
    bool m_gameLayout = false;             // see setGameLayout
    bool m_gameLayoutFocusPending = false; // focus the game viewport window on the layout's first frame
    JobCounter m_prepareCounter; // updateJob waits on it before ImGui::NewFrame
    Rect m_viewportRect = Rect();
    oc::vector<EntityChange> m_viewportChanges;

    // Hierarchy selection into the Script Editor. Acts only on selection CHANGES, hence the tracking pointer.
    Entity*     m_scriptSelectionTracked = nullptr;
	IGizmo* m_gizmo = nullptr; // non-owning, see setGizmo
	AssetBrowser    m_assetBrowser;
	SceneView       m_sceneView;
	PropertiesPanel m_propertiesPanel;
	EntityEditor    m_entityEditor;
	AnimationEditor m_animationEditor;
	OutputLog       m_outputLog;
	TweakPanel      m_tweakPanel;
	ProfilerPanel   m_profilerPanel;
	MemoryPanel     m_memoryPanel;
	ScriptEditor    m_scriptEditor;
	GameHudOverlay  m_gameHudOverlay;
	ChatPanel       m_chat;
	MainMenu        m_mainMenu;
};

export namespace Globals
{
// Destructs before World and the other entity-holding globals: the panels hold EntityPtrs and EntityChange queues (InitSeg.h).
OC_INIT_SEG(OC_SEG_UI)
    UI ui;
}
