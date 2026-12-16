export module UI:MainMenu;

import Core;
import Core.glm;
import Core.Rect;
import Settings.Tweaks;
import :ChatPanel;

// Start screen shown when App.exe launches without a mode. The widget pass only records the choice; main polls
// takeAction() after the post-update join and performs the mode start.
export struct MainMenuAction
{
	enum class EType : uint8
	{
		None,
		StartCoop,    // --game --coop equivalent
		StartPvp,     // --game
		StartSandbox, // the engine testbed (no game)
		StartScenario, // --game --coop --scenario <scenarioPath> equivalent (offline single player)
		Quit,
	};
	EType type = EType::None;
	bool host = false;         // start as a listen server (windowed --server)
	oc::string connectAddress; // !host: "ip[:port]" to join; empty = offline single player
	oc::string scenarioPath;   // StartScenario: the save to load (relative to Assets/, as --scenario)
};

// ---- Lobby (pre-game screen) ----
// Copied by main from the Procedural preview (UI cannot import Procedural).
export struct LobbyPreviewImage
{
	uint32 width = 0;
	uint32 height = 0;
	uint32 generation = 0;
	oc::vector<uint32> rgba; // RGBA8, row-major, row 0 = most negative Z
	float extentKm = 0.0f;   // the world span the map covers (both axes), for the caption
	float tileWorldSizeM = 0.0f; // one full-detail tile's side in world metres (the seeding unit)
};

export struct LobbyWorldView
{
	enum class EPreview : uint8 { Idle, LoadingModels, Generating, Ready, Failed };
	uint32 terrainSeed = 0;
	EPreview preview = EPreview::Idle;
	float previewProgress = 0.0f;       // Generating: rows done / rows
	oc::string previewStatus;           // LoadingModels / Failed: the generator's status line
	oc::shared_ptr<const LobbyPreviewImage> image; // null until a preview is ready
	bool seeded = false;
	bool seededSettled = false;
	float seededProgress = 0.0f;        // tiles done / tiles total
	oc::string seededStatus;            // "Loading terrain models...", "Tiles 12 / 64 (20 on disk)"
	glm::vec2 seededPick = glm::vec2(0.5f); // the pick the world was seeded at (the page's marker)
	// Footprint on the map, normalized 0..1.
	bool seededAreaValid = false;
	glm::vec2 seededAreaMin = glm::vec2(0.0f);
	glm::vec2 seededAreaMax = glm::vec2(0.0f);
};

// UI-side snapshot of the lobby, rebuilt every frame by main (setLobbyView). The widget pass only draws it and
// records a LobbyAction.
export struct LobbyView
{
	struct Player
	{
		uint32 clientId = 0;
		uint8 team = 0; // PvP pick (0-based; the page shows it 1-based)
		bool ready = false;
		bool isSelf = false;
	};
	oc::vector<Player> players;
	bool valid = false;   // client: false until the first lobby-state event arrived ("Connecting...")
	bool hosting = false; // show the host-endpoint block (what other clients dial)
	bool coop = false;
	bool localReady = false;
	uint8 localTeam = 0;
	int numTeams = 2;     // PvP: the host's "Number of teams" (2..8); 1 in co-op (no team picking)
	int pvpMap = 0;       // PvP: the host's arena pick, an index into pvpMapNames
	oc::vector<const char*> pvpMapNames; // the Game layer's arena names (string literals)
	bool allReady = false;
	bool countdownActive = false;
	float countdownRemaining = 0.0f;
	// Local (offline) lobby: no roster; Start launches at once. Carries the world block.
	bool local = false;
	LobbyWorldView world;
};

export struct LobbyAction
{
	// Leave: back to the main menu.
	enum class EType : uint8
	{
		None, ToggleReady, Start, SetTeam, SetNumTeams, SetPvpMap, Leave,
		GeneratePreview, // local: preview the terrain seed (terrainSeed)
		SeedWorld,       // local: build the full-detail world at the picked spot (pickU/pickV)
		UnseedWorld,     // local: drop the seeded world (back to the flat default)
	};
	EType type = EType::None;
	uint8 team = 0;     // SetTeam: the local player's pick (0-based)
	int numTeams = 2;   // SetNumTeams (host only)
	int pvpMap = 0;     // SetPvpMap (host only): index into LobbyView::pvpMapNames
	uint32 terrainSeed = 0; // GeneratePreview
	float pickU = 0.5f;     // SeedWorld: the picked spot on the preview (0..1, u right, v down)
	float pickV = 0.5f;
	float areaSizeM = 1024.0f; // SeedWorld: the playable area's side, world metres
};

// ---- Escape menu (Esc overlay in every running mode and the lobby; never over the main menu) ----
export enum class EscapeMenuAction : uint8 { None, Resume, ExitToMenu, Quit, Pause, Unpause };

export class MainMenu final
{
public:

	void setActive(bool active)
	{
		m_active = active;
		if (active) // reactivation always lands on the front page
		{
			m_settingsOpen = false;
			m_lobbyOpen = false;
		}
	}
	bool isActive() const { return m_active; }
	bool isLobbyOpen() const { return m_active && m_lobbyOpen; }

	// Shown in place of the address field while hosting. Main upgrades it to the external IP when the lookup lands.
	void setHostEndpoint(oc::string endpoint) { m_hostEndpoint = oc::move(endpoint); }
	// Dim line under the endpoint. Empty = none.
	void setHostNote(oc::string note) { m_hostNote = oc::move(note); }
	// Front-page status line, cleared by the next mode pick. Empty = none.
	void setStatus(oc::string status) { m_status = oc::move(status); }

	// Main thread, after the widget-pass join. Returns None when nothing was clicked.
	MainMenuAction takeAction()
	{
		MainMenuAction action = oc::move(m_action);
		m_action = MainMenuAction{};
		return action;
	}

	// ---- Lobby page ----
	void openLobby()
	{
		m_lobbyOpen = true;
		m_settingsOpen = false;
		m_terrainSeedEditInit = false;
		m_previewPicked = false;
		m_mapZoom = 1.0f;
		m_mapCenter = glm::vec2(0.5f);
		m_mapPressed = false;
	}
	// UI's chat widget, drawn embedded in the lobby page (non-owning; set once by UI's ctor).
	void setChatPanel(ChatPanel* chat) { m_chat = chat; }
	void setLobbyView(const LobbyView& view) { m_lobbyView = view; } // main thread, every frame while open
	LobbyAction takeLobbyAction()
	{
		const LobbyAction action = m_lobbyAction;
		m_lobbyAction = LobbyAction{};
		return action;
	}

	// ---- Escape menu ----
	// Written by main only. The widget pass renders the overlay and records the button press.
	void setEscapeOpen(bool open)
	{
		if (open && !m_escapeOpen)
			m_escapeFocusPending = true; // focus the overlay once, on the opening frame
		m_escapeOpen = open;
	}
	bool isEscapeOpen() const { return m_escapeOpen; }
	EscapeMenuAction takeEscapeAction()
	{
		const EscapeMenuAction action = m_escapeAction;
		m_escapeAction = EscapeMenuAction::None;
		return action;
	}
	// Editor and Game layouts add the "Debug panels" and "Pause profiler" checkboxes.
	enum class EEscapeLayout : uint8 { Lobby, Editor, Game };
	void renderEscape(EEscapeLayout layout);
	// Shared game pause, written by main every frame. offersPause adds the "Pause game" button.
	void setEscapeOffersPause(bool offers) { m_escapeOffersPause = offers; }
	void setGamePaused(bool paused) { m_gamePaused = paused; }
	bool isGamePaused() const { return m_gamePaused; }
	void renderPausedBox(); // no-op unless paused
	// "Debug panels" state, one per layout. Game (default off): the left debug section. Editor (default on): the docked panels.
	bool debugPanelsEnabled() const { return m_debugPanels; }
	bool editorPanelsEnabled() const { return m_editorPanels; }
	void setEditorPanels(bool enabled) { m_editorPanels = enabled; } // main, before the first widget pass (--fullscreen)

	// fullRect: the whole window. Changed settings vars are collected into deferredCallbacks.
	void render(const Rect& fullRect, oc::vector<const TweakVar*>& deferredCallbacks);

private:

	void renderMain();
	void renderSettings(oc::vector<const TweakVar*>& deferredCallbacks);
	void renderLobby();
	void renderLobbyWorld(); // the local lobby's right-hand column: seed, preview map, Seed world
	void uploadPreviewImage(const LobbyPreviewImage& image); // (re)fills the ImGui texture

	bool m_active = false;
	bool m_settingsOpen = false;
	bool m_lobbyOpen = false;
	bool m_host = false;
	int m_settingsSection = 0;
	char m_address[64] = "";   // client address input, "ip[:port]"
	char m_scenarioPath[128] = "Scenarios/coop-base.txt"; // "Load scenario": the save it loads
	oc::string m_hostEndpoint; // what the host displays ("203.0.113.7:27888" once external resolved)
	oc::string m_hostNote;     // dim line under it (LAN address / lookup status)
	oc::string m_status;       // front-page status line, see setStatus
	MainMenuAction m_action;
	ChatPanel* m_chat = nullptr; // see setChatPanel
	LobbyView m_lobbyView;
	LobbyAction m_lobbyAction;
	// World block widget state. The pick stays page-local until Seed world sends it.
	int m_terrainSeedEdit = 1337;
	bool m_terrainSeedEditInit = false;
	bool m_previewPicked = false;
	glm::vec2 m_previewPick = glm::vec2(0.5f);
	uint32 m_previewUploadedGeneration = 0;
	int m_areaSizeIdx = 1; // index into the page's playable-area size table
	float m_mapZoom = 1.0f;
	glm::vec2 m_mapCenter = glm::vec2(0.5f);
	bool m_mapPressed = false; // left button went down over the map
	bool m_mapDragged = false; // moved past the drag threshold, so the release is not a pick
	int m_teamsEdit = 2; // host's "Number of teams" slider, committed on release (SetNumTeams)
	bool m_teamsEditActive = false;
	bool m_escapeOpen = false;
	bool m_escapeFocusPending = false; // focus the overlay windows on the OPENING frame only
	bool m_debugPanels = false;        // "Debug panels" checkbox (game layout's left-side section)
	bool m_editorPanels = true;        // "Debug panels" checkbox (editor layout's docked panels)
	bool m_escapeOffersPause = false;  // a game runs: the escape menu shows "Pause game"
	bool m_gamePaused = false;         // the shared pause is on: the PAUSED box shows
	EscapeMenuAction m_escapeAction = EscapeMenuAction::None;
};
